//! Serialized Q02 host bridge. No C pointers enter Rust.
mod control;
#[cfg(feature = "diagnostics")]
mod diagnostics;
mod frames;
mod kernel;
mod limits;
mod result;

use anka::anka64::{core::AddressMap, fabric::Fabric, state::*};
use result::*;
use std::{
    collections::HashMap,
    panic::catch_unwind,
    sync::{
        LazyLock, Mutex,
        atomic::{AtomicU64, Ordering},
    },
};

struct Cpu {
    frames: frames::Profile,
    access: AccessContext,
    map: AddressMap,
    returns: Vec<ReturnAuthority>,
    ranges: Vec<std::ops::Range<u64>>,
}
struct Machine {
    fabric: Fabric,
    bytes: u64,
    cpus: HashMap<u64, Cpu>,
    #[cfg(feature = "diagnostics")]
    pending: HashMap<u64, usize>,
}

// Process-wide handles are never reused, even when a machine is destroyed.
static MACHINES: LazyLock<Mutex<HashMap<u64, Machine>>> = LazyLock::new(Default::default);
fn handle() -> u64 {
    static NEXT: AtomicU64 = AtomicU64::new(1);
    NEXT.fetch_update(Ordering::Relaxed, Ordering::Relaxed, |n| n.checked_add(1))
        .expect("handle exhaustion")
}
fn registry(
    f: impl FnOnce(&mut HashMap<u64, Machine>) -> AfResult + std::panic::UnwindSafe,
) -> AfResult {
    // A panic poisons the lock. Subsequent calls fail closed.
    catch_unwind(|| match MACHINES.lock() {
        Ok(mut machines) => f(&mut machines),
        Err(_) => error(INTERNAL),
    })
    .unwrap_or_else(|_| error(INTERNAL))
}
fn machine(id: u64, f: impl FnOnce(&mut Machine) -> AfResult + std::panic::UnwindSafe) -> AfResult {
    registry(|all| match all.get_mut(&id) {
        Some(m) => f(m),
        None => error(INVALID),
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn af_version() -> u32 {
    5
}

#[unsafe(no_mangle)]
pub extern "C" fn af_limits() -> limits::Limits {
    match limits::policy() {
        Ok(p) => p.board,
        Err(e) => {
            eprintln!("Anka profile: {e}");
            limits::Limits::default()
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn af_create(bytes: u64) -> AfResult {
    registry(|all| {
        if !(1..=1 << 30).contains(&bytes) {
            return error(INVALID);
        }
        let id = handle();
        all.insert(
            id,
            Machine {
                fabric: Fabric::new(bytes as usize),
                bytes,
                cpus: HashMap::new(),
                #[cfg(feature = "diagnostics")]
                pending: HashMap::new(),
            },
        );
        ok(id)
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_destroy(id: u64) -> AfResult {
    registry(|all| {
        if all.remove(&id).is_some() {
            ok(0)
        } else {
            error(INVALID)
        }
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_domain(id: u64) -> AfResult {
    machine(id, |m| ok(m.fabric.create_domain().0))
}
#[unsafe(no_mangle)]
pub extern "C" fn af_context(id: u64, domain: u64, privilege: u32) -> AfResult {
    machine(id, |m| {
        let domain = DomainId(domain);
        if !m.fabric.domains.contains_key(&domain) {
            return error(INVALID);
        }
        if m.cpus
            .values()
            .any(|c| c.access.domain == domain && c.frames.active())
        {
            return error(DENIED);
        }
        let privilege = match privilege {
            0 => Privilege::User,
            1 => Privilege::Supervisor,
            _ => return error(INVALID),
        };
        let ctx = handle();
        let agent = AgentId(ctx);
        m.fabric
            .register_agent(agent, AgentKind::Cpu(CoreId(ctx)), domain);
        m.cpus.insert(
            ctx,
            Cpu {
                frames: frames::Profile::default(),
                access: AccessContext {
                    agent,
                    domain,
                    privilege,
                },
                map: AddressMap::new(),
                returns: Vec::new(),
                ranges: Vec::new(),
            },
        );
        ok(ctx)
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_close_context(id: u64, ctx: u64) -> AfResult {
    machine(id, |m| {
        // Protected stacks and scope state live until machine destruction.
        if m.cpus.get(&ctx).is_some_and(|cpu| cpu.frames.active()) {
            return error(DENIED);
        }
        let Some(cpu) = m.cpus.remove(&ctx) else {
            return error(INVALID);
        };
        m.fabric.agents.remove(&cpu.access.agent);
        ok(0)
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_object(id: u64, base: u64, size: u64) -> AfResult {
    machine(id, |m| {
        if size == 0 || base.checked_add(size).is_none_or(|end| end > m.bytes) {
            return error(INVALID);
        }
        let Some(obj) = m.fabric.try_alloc_object("q02", size, ObjectKind::Memory) else {
            return error(INTERNAL);
        };
        if !m.fabric.place_object(obj, base) {
            m.fabric.objects.remove(&obj);
            return error(DENIED);
        }
        ok(obj.0)
    })
}
fn width(n: u32) -> Option<Width> {
    match n {
        1 => Some(Width::Byte),
        2 => Some(Width::Half),
        4 => Some(Width::Word),
        8 => Some(Width::Double),
        _ => None,
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn af_initialize(id: u64, obj: u64, offset: u64, n: u32, value: u64) -> AfResult {
    machine(id, |m| {
        if width(n).is_none() {
            return error(INVALID);
        }
        accepted(m.fabric.initialize_object(
            ObjectId(obj),
            offset,
            &value.to_le_bytes()[..n as usize],
        ))
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_seal(id: u64, obj: u64) -> AfResult {
    machine(id, |m| accepted(m.fabric.seal_object(ObjectId(obj))))
}
#[unsafe(no_mangle)]
pub extern "C" fn af_revoke(id: u64, obj: u64) -> AfResult {
    machine(id, |m| {
        if !m.fabric.objects.contains_key(&ObjectId(obj)) {
            return error(INVALID);
        }
        m.fabric.revoke(ObjectId(obj));
        ok(0)
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_grant(
    id: u64,
    domain: u64,
    obj: u64,
    offset: u64,
    len: u64,
    bits: u32,
) -> AfResult {
    machine(id, |m| {
        if bits == 0 || bits & !15 != 0 || len == 0 {
            return error(INVALID);
        }
        let Some(perms) = Permissions::from_bits_checked(bits.into()) else {
            return error(INVALID);
        };
        accepted(
            m.fabric
                .grant(DomainId(domain), ObjectId(obj), offset, len, perms)
                .is_some(),
        )
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_map(id: u64, ctx: u64, obj: u64, va: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        if cpu.frames.active() {
            return error(DENIED);
        }
        let Some(object) = m.fabric.objects.get(&ObjectId(obj)) else {
            return error(INVALID);
        };
        let Some(end) = va.checked_add(object.size) else {
            return error(INVALID);
        };
        if cpu.ranges.iter().any(|r| va < r.end && r.start < end) {
            return error(DENIED);
        }
        cpu.ranges.push(va..end);
        cpu.map.add(va, object.size, ObjectId(obj));
        ok(0)
    })
}

fn scalar(bytes: &[u8]) -> u64 {
    let mut value = [0; 8];
    value[..bytes.len()].copy_from_slice(bytes);
    u64::from_le_bytes(value)
}

fn access(id: u64, ctx: u64, pc: u64, va: u64, n: u32, kind: AccessKind, value: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get(&ctx) else {
            return error(INVALID);
        };
        if cpu.frames.active() && kind != AccessKind::Fetch {
            return error(DENIED);
        }
        let Some(width) = width(n) else {
            return error(INVALID);
        };
        let context = cpu.access;
        let length = width.bytes();
        let local_fault = |reason| {
            fault(
                &FaultRecord {
                    agent: context.agent,
                    domain: context.domain,
                    privilege: context.privilege,
                    transaction: TransactionId(0),
                    object: ObjectId(0),
                    generation: None,
                    offset: va,
                    width,
                    length,
                    kind,
                    pc: Some(pc),
                    reason,
                },
                false,
            )
        };
        if kind == AccessKind::Fetch && va & 3 != 0 {
            return local_fault(FaultReason::AlignmentFault);
        }
        // Match Anka scalar_request before submitting any Fabric transaction.
        let Some((object, offset)) = cpu.map.resolve_range_single_entry(va, length) else {
            return local_fault(FaultReason::TranslationFault);
        };
        let req = MemoryRequest {
            context,
            object,
            offset,
            width,
            length,
            kind,
        };
        let payload = || value.to_le_bytes()[..n as usize].to_vec();
        let outcome = match kind {
            AccessKind::Fetch | AccessKind::Read => m.fabric.execute_read(req).map(|b| scalar(&b)),
            AccessKind::Write => m.fabric.execute_write(req, payload()).map(|_| 0),
            AccessKind::Atomic => m
                .fabric
                .execute_atomic_xchg(req, payload())
                .map(|b| scalar(&b)),
        };
        match outcome {
            Ok(v) => ok(v),
            Err(mut f) => {
                f.pc = Some(pc);
                fault(&f, true)
            }
        }
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_fetch(id: u64, ctx: u64, pc: u64) -> AfResult {
    access(id, ctx, pc, pc, 4, AccessKind::Fetch, 0)
}
#[unsafe(no_mangle)]
pub extern "C" fn af_load(id: u64, ctx: u64, pc: u64, va: u64, n: u32) -> AfResult {
    access(id, ctx, pc, va, n, AccessKind::Read, 0)
}
#[unsafe(no_mangle)]
pub extern "C" fn af_store(id: u64, ctx: u64, pc: u64, va: u64, n: u32, value: u64) -> AfResult {
    access(id, ctx, pc, va, n, AccessKind::Write, value)
}
#[unsafe(no_mangle)]
pub extern "C" fn af_exchange(id: u64, ctx: u64, pc: u64, va: u64, value: u64) -> AfResult {
    access(id, ctx, pc, va, 8, AccessKind::Atomic, value)
}

#[cfg(test)]
mod tests;

/// Classify rejected encodings without misreporting valid future instructions.
#[unsafe(no_mangle)]
pub extern "C" fn af_is_illegal(word: u32) -> u32 {
    anka::anka64::isa::decode(word).is_illegal() as u32
}
