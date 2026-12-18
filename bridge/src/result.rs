use anka::anka64::state::*;

#[repr(C)]
#[derive(Default, Debug, PartialEq)]
pub struct AfFault {
    agent: u64,
    domain: u64,
    transaction: u64,
    object: u64,
    generation: u64,
    offset: u64,
    length: u64,
    pc: u64,
    privilege: u32,
    width: u32,
    kind: u32,
    reason: u32,
    has_generation: u32,
    has_pc: u32,
    has_transaction: u32,
    reserved: u32,
}
#[repr(C)]
#[derive(Default, Debug, PartialEq)]
pub struct AfResult {
    pub status: u32,
    reserved: u32,
    pub value: u64,
    fault: AfFault,
}

pub const INVALID: u32 = 2;
pub const DENIED: u32 = 3;
pub const INTERNAL: u32 = 4;
pub fn error(status: u32) -> AfResult {
    AfResult {
        status,
        ..Default::default()
    }
}
pub fn ok(value: u64) -> AfResult {
    AfResult {
        value,
        ..Default::default()
    }
}
pub fn accepted(success: bool) -> AfResult {
    if success { ok(0) } else { error(DENIED) }
}

pub fn fault(f: &FaultRecord, has_transaction: bool) -> AfResult {
    use FaultReason::*;
    // Keep these codes independent of Rust enum layout. Exhaustive matches
    // force a review when Anka adds a fault or access kind.
    let reason = match f.reason {
        NoCapability => 1,
        StaleGeneration => 2,
        WrongPermission => 3,
        InvalidObject => 4,
        TranslationFault => 5,
        AlignmentFault => 6,
        ControlFlowViolation => 7,
        IllegalInstruction => 8,
        DivideByZero => 9,
        ArithmeticOverflow => 10,
        ArithmeticShift => 11,
        ArithmeticOperandKind => 12,
        LengthMismatch => 13,
        InvalidSpan => 14,
    };
    AfResult {
        status: 1,
        fault: AfFault {
            agent: f.agent.0,
            domain: f.domain.0,
            transaction: f.transaction.0,
            object: f.object.0,
            generation: f.generation.map_or(0, |g| g.0),
            offset: f.offset,
            length: f.length,
            pc: f.pc.unwrap_or_default(),
            privilege: match f.privilege {
                Privilege::User => 0,
                Privilege::Supervisor => 1,
            },
            width: f.width.bytes() as u32,
            kind: match f.kind {
                AccessKind::Fetch => 1,
                AccessKind::Read => 2,
                AccessKind::Write => 3,
                AccessKind::Atomic => 4,
            },
            reason,
            has_generation: f.generation.is_some() as u32,
            has_pc: f.pc.is_some() as u32,
            has_transaction: has_transaction as u32,
            reserved: 0,
        },
        ..Default::default()
    }
}
