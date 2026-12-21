//! Raw board data, return authority, and rejected unadmitted frames.
use super::*;
use anka::anka64::state::{FaultReason, ObjectId};
use std::fs;

pub(super) fn map_data(f: &mut Fabric, cpu: &mut Anka64Core) -> ObjectId {
    let data = f.alloc_object("data", 4096, ObjectKind::Memory);
    assert!(f.place_object(data, 0x10000));
    for (offset, len, perm) in [
        (
            0,
            4032,
            Permissions(Permissions::RW.0 | Permissions::ATOMIC.0),
        ),
        (4032, 32, Permissions::RW),
        (4064, 32, Permissions::READ),
    ] {
        f.grant(cpu.domain, data, offset, len, perm)
            .expect("board grant");
    }
    cpu.address_map.add(0x8000, 4096, data);
    data
}

fn setup() -> Asm64 {
    let mut a = Asm64::new();
    a.movi(1, 0x8000);
    a.movi(2, -1);
    a.movi(3, 0x12345);
    a.cmp(3, 2);
    a
}

pub fn generate() -> io::Result<()> {
    use FaultReason::*;
    fs::create_dir_all("q05")?;
    let mut manifest = File::create("q05/cases.tsv")?;
    let mut case = |name: &str,
                    mut a: Asm64,
                    expected: Option<FaultReason>,
                    revoke: usize|
     -> io::Result<()> {
        a.halt();
        let bytes = a.to_bytes();
        fs::write(format!("q05/{name}.bin"), &bytes)?;
        let mut trace = File::create(format!("q05/{name}.rust.tsv"))?;
        let (steps, _, reason) = reference_case(&bytes, &mut trace, Some((name, revoke)))?;
        assert_eq!(reason, expected, "{name}");
        let outcome = reason.map_or_else(|| "Halted".to_string(), |r| format!("{r:?}"));
        writeln!(manifest, "{name}\t{steps}\t{outcome}\t{revoke}")
    };

    let mut a = setup();
    a.st(2, 1, 0);
    a.stb(3, 1, 1);
    a.sth(3, 1, 3);
    a.ldb(4, 1, 7);
    a.ldh(5, 1, 6);
    a.ld(6, 1, 0);
    a.xchg(3, 1, 0);
    a.ld(7, 1, 0);
    a.addi(1, 1, 16);
    a.st(6, 1, -7);
    a.ld(8, 1, -7);
    a.sth(2, 1, -1);
    a.ldh(9, 1, -1);
    a.stb(7, 1, -8);
    a.ldb(10, 1, -8);
    a.xchg(1, 1, 0);
    a.ld(0, 0, 0x8010);
    a.movi(1, 0x8000);
    a.ld(1, 1, 0);
    case("mixed-width", a, None, 0)?;

    let mut a = setup();
    for offset in (0..4032).step_by(8) {
        a.st(3, 1, offset);
        a.addi(3, 3, -1);
    }
    a.xchg(2, 1, 4024);
    a.ld(0, 1, 4024);
    case("fill", a, None, 0)?;

    let mut a = setup();
    a.st(3, 1, 4032);
    a.stb(2, 1, 4063);
    a.ldb(4, 1, 4095);
    a.ldh(5, 1, 4094);
    a.ld(6, 1, 4088);
    a.ld(7, 1, -32768); // exact subtraction reaches readable sealed text
    a.ldh(8, 1, -32768);
    a.ldb(9, 1, -32768);
    case("boundaries", a, None, 0)?;

    for (name, op) in [
        ("ldb", Asm64::ldb as fn(&mut Asm64, u8, u8, i32)),
        ("stb", Asm64::stb),
        ("ldh", Asm64::ldh),
        ("sth", Asm64::sth),
        ("ld", Asm64::ld),
        ("st", Asm64::st),
        ("xchg", Asm64::xchg),
    ] {
        // Without the check, MAX + 1 reaches text and MAX + 0x8001
        // reaches writable data. Seed that location to expose stray writes.
        for (suffix, base, delta) in [
            ("overflow", 2, 1),
            ("overflow-data", 2, 0x8001),
            ("underflow", 0, -1),
        ] {
            let mut a = setup();
            a.st(2, 1, 0);
            op(&mut a, 3, base, delta);
            case(
                &format!("address-{name}-{suffix}"),
                a,
                Some(TranslationFault),
                0,
            )?;
        }
    }

    type Emit = fn(&mut Asm64);
    let denied: &[(&str, Emit, FaultReason)] = &[
        ("sealed-write", |a| a.st(2, 1, -32768), WrongPermission),
        ("sealed-exchange", |a| a.xchg(3, 1, -32768), WrongPermission),
        ("readonly", |a| a.stb(3, 1, 4095), WrongPermission),
        ("partial-half", |a| a.sth(3, 1, 4063), WrongPermission),
        ("partial-double", |a| a.st(3, 1, 4060), WrongPermission),
        ("split-read", |a| a.ld(3, 1, 4028), WrongPermission),
        ("no-atomic", |a| a.xchg(3, 1, 4032), WrongPermission),
        ("partial-exchange", |a| a.xchg(3, 1, 4031), WrongPermission),
        ("past-end", |a| a.ldh(3, 1, 4095), TranslationFault),
        ("unmapped", |a| a.ld(3, 1, 4096), TranslationFault),
    ];
    for &(name, emit, reason) in denied {
        let mut a = setup();
        a.st(2, 1, 4056);
        emit(&mut a);
        case(name, a, Some(reason), 0)?;
    }
    for (name, op) in [
        ("revoked-load", Asm64::ld as fn(&mut Asm64, u8, u8, i32)),
        ("revoked-store", Asm64::st),
        ("revoked-exchange", Asm64::xchg),
    ] {
        let mut a = setup();
        a.st(2, 1, 0);
        let step = a.here() as usize;
        op(&mut a, 3, 1, 0);
        case(name, a, Some(StaleGeneration), step)?;
    }

    let mut a = setup();
    a.call(2);
    a.halt();
    a.st(14, 1, 0);
    a.call(3);
    a.ld(14, 1, 0);
    a.ret();
    a.movi(0, 42);
    a.ret();
    case("nested-call", a, None, 0)?;
    let mut a = setup();
    a.bcc(Cond::Al, 3);
    a.movi(0, 7);
    a.ret();
    a.call(-2);
    case("backward-call", a, None, 0)?;
    let mut a = setup();
    a.movi(14, 4);
    a.ret();
    case("forged-return", a, Some(ControlFlowViolation), 0)?;
    let mut a = setup();
    a.call(2);
    a.halt();
    a.movi(14, 0);
    a.ret();
    case("wrong-link", a, Some(ControlFlowViolation), 0)?;
    let mut a = setup();
    a.call(2);
    a.ret();
    a.ret();
    case("return-replay", a, Some(ControlFlowViolation), 0)?;

    let pointer: &[(&str, Emit)] = &[
        ("pmov", |a| a.pmov(0, 2)),
        ("padd", |a| a.padd(0, 2, 3)),
        ("pload", |a| a.pload(0, 2, 0)),
        ("pstore", |a| a.pstore(0, 2, 0)),
        ("pread", |a| a.pread(0, 2, 8)),
        ("pwrite", |a| a.pwrite(0, 2, 1)),
        ("pframe", |a| a.pframe(0)),
        ("plocal", |a| a.plocal(0, 0)),
        ("punframe", Asm64::punframe),
        ("pfunc", |a| a.pfunc(1)),
        ("pcall", Asm64::pcall),
        ("parg", |a| a.parg(0, 0)),
        ("pva", |a| a.pva(0, 2, 0)),
    ];
    for &(name, emit) in pointer {
        let mut a = setup();
        emit(&mut a);
        case(name, a, Some(ControlFlowViolation), 0)?;
    }
    let mut a = setup();
    a.punframe();
    *a.words_mut().last_mut().unwrap() |= 1;
    case("bad-frame-encoding", a, Some(IllegalInstruction), 0)?;
    Ok(())
}
