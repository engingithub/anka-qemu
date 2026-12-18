//! Deterministic executable fixtures. Rust, not a second host arithmetic model,
//! supplies the expected register file and flags after every attempted step.
use super::*;
use anka::anka64::{desc::by_name, state::FaultReason};
use std::fs;

fn opcode(name: &str) -> u32 {
    (by_name(name).unwrap().opcode as u32) << 26
}

// R8..R15 hold zero, one, -1, MIN, MAX, 63, 64, and -3.
fn extremes() -> Asm64 {
    let mut a = Asm64::new();
    for (r, v) in [(8, 0), (9, 1), (10, -1), (13, 63), (14, 64), (15, -3)] {
        a.movi(r, v);
    }
    a.shl(11, 9, 13);
    a.subi(12, 11, 1);
    a
}

fn branches() -> Asm64 {
    let mut a = extremes();
    // Test all encodings, including the default-to-AL values 10..14.
    for cond in 0..16 {
        for (x, y) in [
            (8, 8),
            (9, 8),
            (8, 9),
            (10, 9),
            (9, 10),
            (11, 9),
            (12, 10),
            (11, 12),
        ] {
            a.cmp(x, y);
            a.words_mut().push(opcode("b") | (cond << 22) | 2);
            a.addi(0, 0, 1);
        }
    }
    a.halt();
    a
}

fn arithmetic() -> Asm64 {
    let mut a = extremes();
    for imm in [-131072, -131071, -1, 0, 1, 131070, 131071] {
        a.movi(0, imm);
        a.cmpi(0, imm);
        a.lea(1, 12, imm);
        a.addi(2, 12, imm);
        a.subi(3, 11, imm);
        // The current Rust assembler has no named immediate logic emitters.
        for op in ["andi", "ori", "xori"] {
            a.words_mut()
                .push(opcode(op) | (4 << 22) | (10 << 18) | (imm as u32 & 0x3ffff));
        }
    }
    for x in 8..16 {
        for y in 8..16 {
            a.add(0, x, y);
            a.sub(1, x, y);
            a.mul(2, x, y);
            a.and(3, x, y);
            a.or(4, x, y);
            a.xor(5, x, y);
            a.shl(6, x, y);
            a.shr(7, x, y);
            a.asr(0, x, y);
            a.cmp(x, y);
        }
    }
    a.nop();
    a.halt();
    a
}

fn checked() -> Asm64 {
    let mut a = extremes();
    for x in 8..16 {
        for y in 9..16 {
            a.cmp(11, 9);
            if !(x == 11 && y == 10) {
                a.div(0, x, y);
                a.rem(1, x, y);
            }
            a.udiv(2, x, y);
            a.urem(3, x, y);
        }
        for y in [8, 9, 13] {
            a.lslv(4, x, y);
            a.asrv(5, x, y);
            a.lsrv(6, x, y);
        }
        a.addv(7, x, 8);
        a.subv(7, x, 8);
        a.mulv(7, x, 9);
    }
    a.shlv(0, 9, 9);
    a.shlv(1, 12, 8);
    a.shlv(2, 8, 13);
    a.addv(3, 15, 9);
    a.subv(3, 3, 9);
    a.mulv(3, 3, 15);
    a.halt();
    a
}

fn aliases() -> Asm64 {
    let mut a = Asm64::new();
    for r in 0..16 {
        let s = (r + 1) % 16;
        a.movi(r, -9);
        a.movi(s, 3);
        a.div(r, r, s);
        a.rem(s, r, s);
        a.add(r, r, r);
        a.sub(s, r, s);
        a.mov(r, s);
        a.mov(r, r);
        a.addi(r, r, -1);
        a.mul(s, s, r);
        a.shl(r, s, r);
        a.xor(s, s, s);
    }
    a.halt();
    a
}

pub fn generate() -> io::Result<()> {
    use FaultReason::*;
    fs::create_dir_all("q04")?;
    let mut manifest = File::create("q04/cases.tsv")?;
    let mut case = |name: &str, a: Asm64, expected: Option<FaultReason>| -> io::Result<()> {
        let bytes = a.to_bytes();
        assert!(bytes.len() <= 4096);
        fs::write(format!("q04/{name}.bin"), &bytes)?;
        let mut trace = File::create(format!("q04/{name}.rust.tsv"))?;
        let (steps, _, reason) = reference(&bytes, &mut trace)?;
        assert_eq!(reason, expected, "unexpected Rust outcome in {name}");
        let outcome = reason.map_or_else(|| "Halted".to_string(), |f| format!("{f:?}"));
        writeln!(manifest, "{name}\t{steps}\t{outcome}")
    };
    case("conditions", branches(), None)?;
    case("arithmetic", arithmetic(), None)?;
    case("checked", checked(), None)?;
    case("alias", aliases(), None)?;
    for (op, x, y, reason) in [
        ("div", 9, 8, DivideByZero),
        ("rem", 10, 8, DivideByZero),
        ("udiv", 11, 8, DivideByZero),
        ("urem", 12, 8, DivideByZero),
        ("div", 11, 10, ArithmeticOverflow),
        ("rem", 11, 10, ArithmeticOverflow),
        ("addv", 12, 9, ArithmeticOverflow),
        ("addv", 11, 10, ArithmeticOverflow),
        ("subv", 11, 9, ArithmeticOverflow),
        ("subv", 12, 10, ArithmeticOverflow),
        ("mulv", 11, 10, ArithmeticOverflow),
        ("mulv", 12, 13, ArithmeticOverflow),
        ("shlv", 10, 8, ArithmeticOverflow),
        ("shlv", 9, 13, ArithmeticOverflow),
        ("shlv", 10, 14, ArithmeticShift),
        ("lslv", 9, 14, ArithmeticShift),
        ("asrv", 11, 10, ArithmeticShift),
        ("lsrv", 12, 14, ArithmeticShift),
    ] {
        let mut a = extremes();
        a.cmp(11, 9);
        // Alias the destination to the nonzero first operand.
        a.words_mut()
            .push(opcode(op) | (x << 22) | (x << 18) | (y << 14));
        a.halt();
        case(&format!("{op}-{x}-{y}"), a, Some(reason))?;
    }
    for op in [
        "div", "rem", "udiv", "urem", "addv", "subv", "mulv", "shlv", "lslv", "asrv", "lsrv",
    ] {
        let mut a = extremes();
        // Invalid func must win even over a zero divisor.
        a.words_mut()
            .push(opcode(op) | (9 << 22) | (9 << 18) | (8 << 14) | 1);
        case(&format!("illegal-{op}"), a, Some(IllegalInstruction))?;
    }
    let mut a = extremes();
    a.words_mut().push(0);
    case("illegal-opcode", a, Some(IllegalInstruction))?;
    Ok(())
}
