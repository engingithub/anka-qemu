//! Trusted execution hooks for the single-core raw diagnostic profile.
use super::*;
use anka::anka64::{desc::Sem, fabric::AuthResult};

#[unsafe(no_mangle)]
pub extern "C" fn af_requires_frame(word: u32) -> u32 {
    matches!(
        anka::anka64::isa::decode(word).desc.semantics,
        Sem::PointerMove
            | Sem::PointerAdd
            | Sem::PointerLoad
            | Sem::PointerStore
            | Sem::PointerRead
            | Sem::PointerWrite
            | Sem::PointerFrame
            | Sem::PointerLocal
            | Sem::PointerUnframe
            | Sem::PointerFunction
            | Sem::PointerCall
            | Sem::PointerArgument
            | Sem::PointerVa
            | Sem::Eret // requires an outstanding event frame
    ) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn af_clear_returns(id: u64, ctx: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        if cpu.frames.active() {
            return error(DENIED);
        }
        cpu.returns.clear();
        ok(0)
    })
}

// TCG invokes this immediately after the CALL instruction fetch guard.
// Derive the identity and return target here, never from a guest register.
#[unsafe(no_mangle)]
pub extern "C" fn af_call(id: u64, ctx: u64, pc: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        if cpu.frames.active() {
            return error(DENIED);
        }
        let Some((object, offset)) = cpu.map.resolve_range_single_entry(pc, 4) else {
            return error(DENIED);
        };
        let Some(target) = pc.checked_add(4) else {
            return error(DENIED);
        };
        if pc & 3 != 0 {
            return error(DENIED);
        }
        let req = MemoryRequest {
            context: cpu.access,
            object,
            offset,
            width: Width::Word,
            length: 4,
            kind: AccessKind::Fetch,
        };
        let AuthResult::Authorized(generation) = m.fabric.authorize(&req) else {
            return error(DENIED);
        };
        cpu.returns.push(ReturnAuthority {
            code_object: object,
            generation,
            target,
        });
        ok(target)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn af_ret(id: u64, ctx: u64, lr: u64) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get_mut(&ctx) else {
            return error(INVALID);
        };
        if cpu.frames.active() {
            return error(DENIED);
        }
        let Some(top) = cpu.returns.last() else {
            return error(DENIED);
        };
        if top.target != lr
            || !m
                .fabric
                .objects
                .get(&top.code_object)
                .is_some_and(|obj| obj.generation == top.generation)
        {
            return error(DENIED);
        }
        cpu.returns.pop();
        ok(lr)
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn authority_is_context_local_single_use_and_generation_bound() {
        let id = af_create(4096).value;
        let d = af_domain(id).value;
        let c = af_context(id, d, 0).value;
        let other = af_context(id, d, 0).value;
        let text = af_object(id, 0, 64).value;
        assert_eq!(af_map(id, c, text, 0), ok(0));
        assert_eq!(af_call(id, c, 0), error(DENIED));
        assert_eq!(af_seal(id, text), ok(0));
        assert_eq!(af_grant(id, d, text, 0, 64, 5), ok(0));
        assert_eq!(af_call(id, c, 0), ok(4));
        assert_eq!(af_ret(id, other, 4), error(DENIED));
        assert_eq!(af_ret(id, c, 8), error(DENIED));
        assert_eq!(af_ret(id, c, 4), ok(4));
        assert_eq!(af_ret(id, c, 4), error(DENIED));
        assert_eq!(af_call(id, c, 4), ok(8));
        assert_eq!(af_clear_returns(id, c), ok(0));
        assert_eq!(af_ret(id, c, 8), error(DENIED));
        assert_eq!(af_call(id, c, 8), ok(12));
        assert_eq!(af_revoke(id, text), ok(0));
        assert_eq!(af_ret(id, c, 12), error(DENIED));
        assert_eq!(af_destroy(id), ok(0));
    }
}
