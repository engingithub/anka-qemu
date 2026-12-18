//! Test-only deterministic pause between translation and commit.
use super::*;

#[unsafe(no_mangle)]
pub extern "C" fn af_test_prepare(
    id: u64,
    ctx: u64,
    obj: u64,
    offset: u64,
    length: u64,
    value: u64,
) -> AfResult {
    machine(id, |m| {
        let Some(cpu) = m.cpus.get(&ctx) else {
            return error(INVALID);
        };
        let req = MemoryRequest {
            context: cpu.access,
            object: ObjectId(obj),
            offset,
            length,
            width: Width::Double,
            kind: AccessKind::Write,
        };
        let idx = m.fabric.submit(req, Some(value.to_le_bytes().to_vec()));
        m.fabric.advance(idx);
        m.fabric.advance(idx);
        let tx = m.fabric.transaction(idx);
        if let Some(f) = &tx.fault {
            return fault(f, true);
        }
        if tx.state != TxState::Prepared {
            return error(INTERNAL);
        }
        let ticket = handle();
        m.pending.insert(ticket, idx);
        ok(ticket)
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_test_commit(id: u64, ticket: u64) -> AfResult {
    machine(id, |m| {
        let Some(idx) = m.pending.remove(&ticket) else {
            return error(INVALID);
        };
        m.fabric.advance(idx);
        let tx = m.fabric.transaction(idx);
        if let Some(f) = &tx.fault {
            return fault(f, true);
        }
        if tx.state != TxState::Committed {
            return error(INTERNAL);
        }
        ok(tx.id.0)
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn af_test_peek(id: u64, base: u64) -> AfResult {
    machine(id, |m| match m.fabric.try_read_physical(base, 8) {
        Some(b) => ok(scalar(b)),
        None => error(INVALID),
    })
}
