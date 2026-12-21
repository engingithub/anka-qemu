mod vector;
mod frames;
mod q04;
mod q05;
use anka::anka64::{
    core::{Anka64Core, StepResult},
    desc::{Format, INSNS},
    fabric::Fabric,
    isa::{Asm64, Cond, R0, R1, R2, decode},
    state::{AgentId, ObjectKind, Permissions},
};
use std::{
    collections::HashSet,
    fs::File,
    io::{self, Write},
};

fn main() -> io::Result<()> {
    let mut patterns = File::create("anka64.decode")?;
    let mut manifest = File::create("isa.tsv")?;
    let mut handlers = File::create("handlers.inc")?;
    let mut cases = File::create("vectors.txt")?;
    let mut names = HashSet::new();
    let mut codes = HashSet::new();
    writeln!(
        manifest,
        "opcode\tname\tformat\toperands\tsemantics\tmemory\tflags"
    )?;
    for d in INSNS {
        assert!(d.opcode < 64 && codes.insert(d.opcode));
        let id = d.name.to_ascii_uppercase();
        assert!(
            id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') && names.insert(id.clone())
        );
        let (fields, values) = match d.format {
            Format::R => ("rd:4 rs1:4 rs2:4 func:14", "a->rd,a->rs1,a->rs2,a->func"),
            Format::I => ("rd:4 rs1:4 imm:s18", "a->rd,a->rs1,a->imm,0"),
            Format::B => ("cond:4 off:s22", "a->cond,a->off,0,0"),
            Format::S => ("imm:26", "a->imm,0,0,0"),
        };
        writeln!(patterns, "{id} {:06b} {fields}", d.opcode)?;
        writeln!(
            manifest,
            "{:02x}\t{}\t{:?}\t{:?}\t{:?}\t{:?}\t{:?}",
            d.opcode, d.name, d.format, d.operands, d.semantics, d.mem, d.flags
        )?;
        writeln!(
            handlers,
            "static bool trans_{id}(DisasContext *ctx, arg_{id} *a) {{ *ctx = (DisasContext){{{},{{{values}}}}}; return true; }}",
            d.opcode
        )?;
    }
    // Deliberately test field extraction before Anka's operand legality checks.
    for opcode in 0..64u32 {
        for low in [
            0, 1, 0x1ffff, 0x20000, 0x1fffff, 0x200000, 0x1555555, 0x3ffffff,
        ] {
            let word = opcode << 26 | low;
            let d = decode(word);
            let (op, fields) = if !codes.contains(&(opcode as u8)) {
                assert!(d.is_illegal());
                (-1, [0; 4])
            } else {
                assert_eq!(d.desc.opcode as u32, opcode);
                let fields = match d.desc.format {
                    Format::R => [
                        d.rd as i64,
                        d.rs1 as i64,
                        d.rs2 as i64,
                        (word & 0x3fff) as i64,
                    ],
                    Format::I => [d.rd as i64, d.rs1 as i64, d.imm, 0],
                    Format::B => [d.rd as i64, d.imm, 0, 0],
                    Format::S => [d.imm, 0, 0, 0],
                };
                (opcode as i32, fields)
            };
            writeln!(
                cases,
                "{word:08x} {op} {} {} {} {}",
                fields[0], fields[1], fields[2], fields[3]
            )?;
        }
    }
    println!("{} Anka64 instruction descriptors", codes.len());
    let mut a = Asm64::new();
    a.movi(R0, 0);
    a.movi(R1, 1);
    a.movi(R2, 11);
    let start = a.here();
    a.add(R0, R0, R1);
    a.addi(R1, R1, 1);
    a.cmp(R1, R2);
    a.bcc(Cond::Ne, start - a.here());
    a.halt();
    let bytes = a.to_bytes();
    std::fs::write("sum.bin", &bytes)?;
    let (steps, value, fault) = reference(&bytes, &mut File::create("reference.tsv")?)?;
    assert_eq!((steps, value, fault), (44, 55, None));
    println!("Rust reference halted after {steps} steps, r0 = {value}");
    q04::generate()?;
    q05::generate()?;
    let mut exit = Asm64::new();
    exit.movi(1, 42);
    exit.movi(0, anka::anka64::os::SYS_EXIT as i32);
    exit.trap(0);
    std::fs::write("exit42.anka",exit.to_bytes())?;
    // Exceed both legacy scheduler and board limits using real guest work.
    let mut long = Asm64::new();
    long.movi(R2, 45_000);
    let start = long.here();
    long.subi(R2, R2, 1);
    long.cmpi(R2, 0);
    long.bcc(Cond::Ne, start - long.here());
    long.movi(R1, 42);
    long.movi(R0, anka::anka64::os::SYS_EXIT as i32);
    long.trap(0);
    std::fs::write("long-exit42.anka", long.to_bytes())?;
    frames::generate()
}

fn reference(
    bytes: &[u8],
    trace: &mut File,
) -> io::Result<(usize, u64, Option<anka::anka64::state::FaultReason>)> {
    reference_case(bytes, trace, None)
}

fn reference_case(
    bytes: &[u8],
    trace: &mut File,
    data_test: Option<(&str, usize)>,
) -> io::Result<(usize, u64, Option<anka::anka64::state::FaultReason>)> {
    let mut f = Fabric::new(0x100000);
    let text = f.alloc_object("text", bytes.len() as u64, ObjectKind::Memory);
    assert!(f.place_object(text, 0));
    assert!(f.initialize_object(text, 0, bytes));
    assert!(f.seal_object(text));
    let dom = f.create_domain();
    f.grant(dom, text, 0, bytes.len() as u64, Permissions::RX)
        .expect("grant RX");
    let mut cpu = Anka64Core::new(AgentId(0), dom);
    cpu.address_map.add(0, bytes.len() as u64, text);
    let data = q05::map_data(&mut f, &mut cpu);

    writeln!(
        trace,
        "step\tpc_before\tpc_after\tregisters_after\tzncv\tresult"
    )?;
    let zncv = |f: anka::anka64::core::Flags| (f.z, f.n, f.c, f.v);
    for i in 1..=2048 {
        let pc = cpu.pc;
        let before = (cpu.r, zncv(cpu.flags));
        let snapshot = data_test.map(|_| f.read_physical(0x10000, 4096).to_vec());
        let result = cpu.step(&mut f);
        let outcome = match &result {
            StepResult::Fault(e) => {
                // Fabric faults may omit the optional PC. The CPU must retain it.
                if data_test.is_none() || e.pc.is_some() {
                    assert_eq!(e.pc, Some(pc));
                }
                if let Some(page) = snapshot {
                    assert_eq!(page, f.read_physical(0x10000, 4096));
                }
                assert_eq!(cpu.pc, pc);
                assert_eq!(cpu.r, before.0);
                assert_eq!(zncv(cpu.flags), before.1);
                format!("{:?}", e.reason)
            }
            _ => format!("{result:?}"),
        };
        let flags = &cpu.flags;
        writeln!(
            trace,
            "{i}\t{pc}\t{}\t{:?}\t{}{}{}{}\t{outcome}",
            cpu.pc, cpu.r, flags.z as u8, flags.n as u8, flags.c as u8, flags.v as u8
        )?;
        if let Some((name, revoke_after)) = data_test {
            if i == revoke_after {
                f.revoke(data);
            }
            if !matches!(result, StepResult::Continue) && revoke_after == 0 {
                std::fs::write(
                    format!("q05/{name}.rust.data"),
                    f.read_physical(0x10000, 4096),
                )?;
            }
        }
        match result {
            StepResult::Continue => (),
            StepResult::Halted => return Ok((i, cpu.r[0], None)),
            StepResult::Fault(e) => return Ok((i, cpu.r[0], Some(e.reason))),
        }
    }
    panic!("step limit exceeded")
}
