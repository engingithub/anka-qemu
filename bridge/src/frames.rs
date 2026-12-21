//! The admitted core owns all tags, stack scopes and return authority.
//! TCG supplies one scalar result per guarded instruction, never a pointer.
#[path = "../../src/vector.rs"]
mod vector;
use super::*;
use anka::anka64::{
    core::{Anka64Core, Flags, StepResult},
    desc::Sem,
    isa::decode,
};

#[derive(Default)]
pub(super) struct Profile {
    metadata: Vec<u8>,
    code: Vec<u32>,
    handler: [u32; 3],
    core: Option<Box<Anka64Core>>,
    pending: Option<(u8, u64)>,
}
impl Profile {
    pub(super) fn active(&self) -> bool {
        self.core.is_some()
    }
    fn matches(&self, pc: u64, word: u32) -> bool {
        let Some(c) = self.core.as_ref() else {
            return false;
        };
        if self.pending.is_some() || !pc.is_multiple_of(4) || c.pc != pc {
            return false;
        }
        match c.privilege {
            Privilege::User => {
                c.event_frames.is_empty() && self.code.get((pc / 4) as usize) == Some(&word)
            }
            Privilege::Supervisor => {
                !c.event_frames.is_empty()
                    && !c.interrupts_enabled
                    && pc
                        .checked_sub(vector::BASE)
                        .and_then(|n| self.handler.get((n / 4) as usize))
                        == Some(&word)
            }
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn af_frame_metadata(id: u64, ctx: u64, word: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        let p = &mut cpu.frames;
        if p.active() || p.metadata.len() >= 65536 {
            return error(DENIED);
        }
        p.metadata.extend_from_slice(&word.to_le_bytes());
        ok(0)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn af_frame_admit(id: u64, ctx: u64, len: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        // Fabric preflight_local_frame_exclusion requires a private domain.
        if m.fabric
            .agents
            .values()
            .any(|a| a.domain == cpu.access.domain && a.id != cpu.access.agent)
            || cpu.frames.active()
            || cpu.access.privilege != Privilege::User
            || !cpu.returns.is_empty()
            || !(4..=4096).contains(&len)
            || !len.is_multiple_of(4)
        {
            return error(DENIED);
        }
        let Some((object, offset)) = cpu.map.resolve_range_single_entry(0, len) else {
            return error(DENIED);
        };
        let mut bytes = Vec::new();
        for at in (0..len).step_by(4) {
            let req = MemoryRequest {
                context: cpu.access,
                object,
                offset: offset + at,
                width: Width::Word,
                length: 4,
                kind: AccessKind::Fetch,
            };
            let Ok(b) = m.fabric.execute_read(req) else {
                return error(DENIED);
            };
            bytes.extend_from_slice(&b);
        }
        let code: Vec<_> = bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect();
        // Reserve the vector page outside the user image. No user alias.
        if cpu
            .ranges
            .iter()
            .any(|r| r.start < 0x2000 && r.end > vector::BASE)
        {
            return error(DENIED);
        }
        let mut core = Anka64Core::new(cpu.access.agent, cpu.access.domain);
        core.address_map = cpu.map.clone();
        if core
            .admit_frame_image(&mut m.fabric, &bytes, &cpu.frames.metadata, 0x8000, 0x9000)
            .is_err()
        {
            return error(DENIED);
        }
        if vector::install(&mut m.fabric, &mut core).is_none() {
            return error(INTERNAL);
        }
        cpu.frames.handler = vector::words();
        cpu.frames.code = code;
        cpu.frames.core = Some(Box::new(core));
        ok(0x9000)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn af_frame_special(word: u32) -> u32 {
    (control::af_requires_frame(word) != 0
        || matches!(
            decode(word).desc.semantics,
            Sem::Call | Sem::Ret | Sem::Trap
        )) as u32
}

#[repr(C)]
#[derive(Default)]
pub struct FrameStep {
    result: AfResult,
    regs: [u64; 16],
    mask: u32,
    depth: u32,
    returns: u32,
    finished: u32,
    flags: u32,
    supervisor: u32,
    enabled: u32,
    events: u32,
    cause: u32,
    pending: u32,
    resume: u64,
}

impl FrameStep {
    fn observe(&mut self, core: &Anka64Core) {
        let (mask, depth) = core.frame_observation().unwrap_or_default();
        self.regs = core.r;
        self.mask = mask.into();
        self.depth = depth as u32;
        self.returns = core.return_stack.len() as u32;
        let f = core.flags;
        self.flags = (f.z as u32) * 8 + (f.n as u32) * 4 + (f.c as u32) * 2 + f.v as u32;
        self.supervisor = (core.privilege == Privilege::Supervisor) as u32;
        self.enabled = core.interrupts_enabled as u32;
        self.events = core.event_frames.len() as u32;
        self.pending = core.pending.timer as u32 + 2 * core.pending.device as u32;
        if let Some(top) = core.event_frames.last() {
            self.resume = top.return_pc;
            self.cause = match top.cause {
                EventCause::Syscall => 1,
                EventCause::TimerInterrupt => 2,
                EventCause::DeviceInterrupt => 3,
            };
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn af_vector_word(index: u32) -> u32 {
    vector::words()
        .get(index as usize)
        .copied()
        .unwrap_or_default()
}

// Both entry points serialize all state changes and return only observations.
fn transition(
    id: u64,
    ctx: u64,
    op: impl FnOnce(&mut Profile, &mut Fabric, &mut FrameStep) -> AfResult,
) -> FrameStep {
    let mut out = FrameStep::default();
    out.result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let Ok(mut machines) = MACHINES.lock() else {
            return error(INTERNAL);
        };
        let Some(m) = machines.get_mut(&id) else {
            return error(INVALID);
        };
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        op(&mut cpu.frames, &mut m.fabric, &mut out)
    }))
    .unwrap_or_else(|_| error(INTERNAL));
    out
}

// Only the board posts sources. Anka owns arbitration, masking and the saved PC.
#[unsafe(no_mangle)]
pub extern "C" fn af_frame_irq(id: u64, ctx: u64, pc: u64, sources: u32) -> FrameStep {
    transition(id, ctx, |p, _, out| {
        let Some(core) = p.core.as_mut() else {
            return error(DENIED);
        };
        if sources > 3 || p.pending.is_some() || core.pc != pc {
            return error(DENIED);
        }
        if sources & 1 != 0 {
            core.post_timer_interrupt();
        }
        if sources & 2 != 0 {
            core.post_device_interrupt();
        }
        core.deliver_pending();
        out.observe(core);
        ok(core.pc)
    })
}

// The immutable admitted bytes must agree with the translation mirror.
// step performs the single live Fabric fetch and executes the protected op.
#[unsafe(no_mangle)]
pub extern "C" fn af_frame_step(id: u64, ctx: u64, pc: u64, word: u32) -> FrameStep {
    transition(id, ctx, |p, fabric, out| {
        if !p.matches(pc, word) || (pc < vector::BASE && af_frame_special(word) == 0) {
            return error(DENIED);
        }
        let core = p.core.as_mut().unwrap();
        let before = (
            core.pc,
            core.r,
            core.frame_observation(),
            core.return_stack.len(),
        );
        match core.step(fabric) {
            StepResult::Fault(f) => {
                if before
                    != (
                        core.pc,
                        core.r,
                        core.frame_observation(),
                        core.return_stack.len(),
                    )
                {
                    return error(INTERNAL);
                }
                return fault(&f, f.transaction.0 != 0);
            }
            StepResult::Halted => return error(INTERNAL),
            StepResult::Continue => {}
        }
        out.observe(core);
        // The diagnostic caller provides no root RET authority.
        out.finished = (out.depth == 0
            && out.events == 0
            && core.return_stack.is_empty()
            && decode(word).desc.semantics == Sem::PointerUnframe
            && p.code
                .get(core.pc as usize / 4)
                .is_some_and(|&w| decode(w).desc.semantics == Sem::Ret))
            as u32;
        ok(core.pc)
    })
}

// Fetch before checking operand tags. Return 16 for no destination.
#[unsafe(no_mangle)]
pub extern "C" fn af_frame_prepare(id: u64, ctx: u64, pc: u64, word: u32) -> AfResult {
    if pc >= vector::BASE {
        return error(INVALID);
    }
    let fetched = af_fetch(id, ctx, pc);
    if fetched.status != 0 {
        return fetched;
    }
    if fetched.value != u64::from(word) {
        return error(INVALID);
    }
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        let p = &mut cpu.frames;
        if !p.matches(pc, word) {
            return error(INVALID);
        }
        let c = p.core.as_ref().unwrap();
        let d = decode(word);
        let mut next = pc + 4;
        let rd = match d.desc.semantics {
            Sem::CheckedDiv | Sem::CheckedRem | Sem::CheckedInteger(_) => {
                let mask = c.frame_observation().unwrap().0;
                if [d.rs1, d.rs2]
                    .iter()
                    .any(|&r| r < 12 && mask & (1 << (r / 2)) != 0)
                {
                    return error(DENIED);
                }
                d.rd
            }
            Sem::Alu(_) | Sem::Mov | Sem::Movi | Sem::Lea => d.rd,
            Sem::Cmp | Sem::Nop => 16,
            Sem::Branch => {
                if c.flags.test(d.cond) {
                    next = (pc as i64 + d.imm * 4) as u64;
                }
                16
            }
            _ => return error(INVALID),
        };
        p.pending = Some((rd, next));
        ok(rd.into())
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn af_frame_commit(
    id: u64,
    ctx: u64,
    next: u64,
    value: u64,
    flags: u32,
) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        let p = &mut cpu.frames;
        let Some((rd, target)) = p.pending else {
            return error(DENIED);
        };
        if target != next || flags > 15 {
            return error(DENIED);
        }
        p.pending = None;
        let c = p.core.as_mut().unwrap();
        if rd < 16 {
            c.write_register(rd as usize, value);
        }
        c.flags = Flags {
            z: flags & 8 != 0,
            n: flags & 4 != 0,
            c: flags & 2 != 0,
            v: flags & 1 != 0,
        };
        c.pc = next;
        ok(c.frame_observation().unwrap().0.into())
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use anka::anka64::isa::Asm64;

    #[test]
    fn frame_authority_and_scalar_commits_are_bound_to_context_and_pc() {
        let id = af_create(0x20000).value;
        let domain = af_domain(id).value;
        let ctx = af_context(id, domain, 0).value;
        let shared = af_context(id, domain, 0).value;
        let other = af_context(id, af_domain(id).value, 0).value;
        let mut a = Asm64::new();
        a.pframe(0);
        a.plocal(2, 0);
        a.mov(3, 3);
        a.punframe();
        a.ret();
        let words = a.words_mut();
        let metadata = [1345400887u64, 7, 20, 1, 0, 20, 16, 1, 0, 8, 8, 1, 0, 0, 0];
        let text = af_object(id, 0, 24 + 8 * metadata.len() as u64).value;
        for (i, &word) in metadata.iter().enumerate() {
            assert_eq!(af_initialize(id, text, 24 + 8 * i as u64, 8, word), ok(0));
        }
        for (i, &w) in words.iter().enumerate() {
            assert_eq!(af_initialize(id, text, i as u64 * 4, 4, w.into()), ok(0));
        }
        assert_eq!(af_seal(id, text), ok(0));
        assert_eq!(af_grant(id, domain, text, 0, 20, 5), ok(0));
        assert_eq!(af_map(id, ctx, text, 0), ok(0));
        let stack = af_object(id, 0x10000, 4096).value;
        assert_eq!(af_grant(id, domain, stack, 0, 4096, 3), ok(0));
        assert_eq!(af_map(id, ctx, stack, 0x8000), ok(0));
        for n in metadata {
            assert_eq!(af_frame_metadata(id, ctx, n), ok(0));
        }
        assert_eq!(af_frame_admit(id, ctx, 20), error(DENIED));
        assert_eq!(af_close_context(id, shared), ok(0));
        assert_eq!(af_frame_admit(id, ctx, 20), ok(0x9000));
        assert_eq!(af_context(id, domain, 0), error(DENIED));
        assert_eq!(af_close_context(id, ctx), error(DENIED));
        assert_eq!(af_frame_admit(id, ctx, 20), error(DENIED));
        assert_eq!(af_frame_metadata(id, ctx, 0), error(DENIED));
        assert_eq!(af_map(id, ctx, stack, 0x9000), error(DENIED));
        assert_eq!(af_load(id, ctx, 0, 0x8000, 1), error(DENIED));
        assert_eq!(control::af_call(id, ctx, 0), error(DENIED));
        assert_eq!(af_frame_step(id, other, 0, words[0]).result, error(DENIED));
        assert_eq!(af_frame_step(id, ctx, 0, words[1]).result, error(DENIED));
        assert_eq!(af_frame_step(id, ctx, 0, words[0]).result, ok(4));
        assert_eq!(af_frame_step(id, ctx, 0, words[0]).result, error(DENIED));
        let local = af_frame_step(id, ctx, 4, words[1]);
        assert_eq!((local.result, local.mask, local.depth), (ok(8), 2, 1));
        // Timer entry suspends the live tagged pair and the active frame.
        let [first, second, eret] = vector::words();
        assert_eq!(
            af_frame_step(id, ctx, vector::BASE + 8, eret).result,
            error(DENIED)
        );
        assert_eq!(af_frame_irq(id, ctx, 4, 1).result, error(DENIED));
        let irq = af_frame_irq(id, ctx, 8, 1);
        assert_eq!(irq.result, ok(vector::BASE));
        assert_eq!(
            (irq.cause, irq.resume, irq.mask, irq.depth, irq.enabled),
            (2, 8, 0, 0, 0)
        );
        assert_eq!(
            af_frame_step(id, ctx, vector::BASE, first).result,
            ok(vector::BASE + 4)
        );
        assert_eq!(
            af_frame_step(id, ctx, vector::BASE + 4, second).result,
            ok(vector::BASE + 8)
        );
        assert_eq!(
            af_frame_step(id, other, vector::BASE + 8, eret).result,
            error(DENIED)
        );
        // Model a corrupted public header. The private image must remain intact.
        let change_resume = |pc| {
            machine(id, |m| {
                let c = m.cpus.get_mut(&ctx).unwrap().frames.core.as_mut().unwrap();
                c.event_frames.last_mut().unwrap().return_pc = pc;
                ok(0)
            })
        };
        assert_eq!(change_resume(12), ok(0));
        assert_eq!(
            af_frame_step(id, ctx, vector::BASE + 8, eret).result.status,
            1
        );
        assert_eq!(change_resume(8), ok(0));
        let restored = af_frame_step(id, ctx, vector::BASE + 8, eret);
        assert_eq!(restored.result, ok(8));
        assert_eq!(
            (
                restored.mask,
                restored.depth,
                restored.enabled,
                restored.events
            ),
            (2, 1, 1, 0)
        );
        assert_eq!(restored.regs, local.regs);
        assert_eq!(
            af_frame_step(id, ctx, vector::BASE + 8, eret).result,
            error(DENIED)
        );
        assert_eq!(af_frame_prepare(id, ctx, 8, words[2]), ok(3));
        assert_eq!(af_frame_commit(id, other, 12, 0, 0), error(DENIED));
        assert_eq!(af_frame_commit(id, ctx, 16, 0, 0), error(DENIED));
        assert_eq!(af_frame_commit(id, ctx, 12, local.regs[3], 0), ok(0));
        assert_eq!(af_frame_commit(id, ctx, 12, 0, 0), error(DENIED));
        assert_eq!(af_frame_step(id, ctx, 12, words[3]).finished, 1);
        assert_eq!(af_destroy(id), ok(0));
        assert_eq!(af_frame_step(id, ctx, 0, words[0]).result, error(INVALID));
    }
}
