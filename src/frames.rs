//! Canonical v7 manifests and independent full-core reference runs.
use super::*;
use anka::anka64::state::{AgentKind, CoreId, EventCause, FaultReason, Privilege};
use std::fs;

fn emit(
    name: &str,
    a: Asm64,
    split: Option<u64>,
    expected: Result<u64, FaultReason>,
) -> io::Result<()> {
    emit_scheduled(name, a, split, expected, 0, 0)
}

fn emit_scheduled(
    name: &str,
    a: Asm64,
    split: Option<u64>,
    expected: Result<u64, FaultReason>,
    timer: usize,
    device: usize,
) -> io::Result<()> {
    let code = a.to_bytes();
    let len = code.len() as u64;
    let mut words = vec![1345400887u64, 7, len, 1 + u64::from(split.is_some())];
    let mut start = 0;
    for end in split.into_iter().chain([len]) {
        // A byte-addressable local followed by one aligned pointer slot.
        words.extend([start, end, 32, 2, 0, 16, 8, 1, 16, 16, 16, 3]);
        start = end;
    }
    // Frame-only v7 images have no literals, static objects or static references.
    words.extend([0, 0, 0]);
    let meta: Vec<_> = words.into_iter().flat_map(u64::to_le_bytes).collect();
    let path = format!("frames/{name}");
    fs::write(format!("{path}.bin"), &code)?;
    fs::write(format!("{path}.frames"), &meta)?;
    let mut trace = File::create(format!("{path}.rust.tsv"))?;
    writeln!(
        trace,
        "step\tpc_before\tpc_after\tregisters_after\tzncv\tpairs\tframes\treturns\tsupervisor\tenabled\tevents\tcause\tresume\tpending\tresult"
    )?;
    let mut f = Fabric::new(0x100000);
    let dom = f.create_domain();
    let mut c = Anka64Core::new(AgentId(0), dom);
    f.register_agent(c.agent, AgentKind::Cpu(CoreId(0)), dom);
    let mut image = code.clone();
    image.resize(code.len().next_multiple_of(8), 0);
    image.extend_from_slice(&meta);
    let size = image.len() as u64;
    assert!(size <= vector::BASE);
    let text = f.alloc_object("text", size, ObjectKind::Memory);
    assert!(f.place_object(text, 0));
    assert!(f.initialize_object(text, 0, &image));
    assert!(f.seal_object(text));
    f.grant(dom, text, 0, len, Permissions::RX).unwrap();
    c.address_map.add(0, size, text);
    let stack = f.alloc_object("stack", 4096, ObjectKind::Memory);
    assert!(f.place_object(stack, 0x10000));
    f.grant(dom, stack, 0, 4096, Permissions::RW).unwrap();
    c.address_map.add(0x8000, 4096, stack);
    c.admit_frame_image(&mut f, &code, &meta, 0x8000, 0x9000)
        .unwrap();
    vector::install(&mut f, &mut c).unwrap();
    for i in 1..=512 {
        let pc = c.pc;
        let prior = (
            c.r,
            [c.flags.z, c.flags.n, c.flags.c, c.flags.v],
            c.frame_observation(),
            c.return_stack.len(),
        );
        let stack_bytes = f.read_physical(0x10000, 4096).to_vec();
        let result = c.step(&mut f);
        if matches!(&result, StepResult::Continue) && c.pc != split.unwrap_or(len) - 4 {
            if i == timer {
                c.post_timer_interrupt();
            }
            if i == device {
                c.post_device_interrupt();
            }
            c.deliver_pending();
        }
        let (mask, depth) = c.frame_observation().unwrap_or_default();
        let (cause, resume) = c.event_frames.last().map_or((0, 0), |e| {
            let id = match e.cause {
                EventCause::Syscall => 1,
                EventCause::TimerInterrupt => 2,
                EventCause::DeviceInterrupt => 3,
            };
            (id, e.return_pc)
        });
        let pending = c.pending.timer as u8 + 2 * c.pending.device as u8;
        let flags = c.flags;
        let status = match &result {
            StepResult::Continue => "Continue".to_owned(),
            StepResult::Fault(e) => format!("{:?}", e.reason),
            StepResult::Halted => panic!("HALT in admitted image"),
        };
        writeln!(
            trace,
            "{i}\t{pc}\t{}\t{:?}\t{}{}{}{}\t{mask}\t{depth}\t{}\t{}\t{}\t{}\t{cause}\t{resume}\t{pending}\t{status}",
            c.pc,
            c.r,
            flags.z as u8,
            flags.n as u8,
            flags.c as u8,
            flags.v as u8,
            c.return_stack.len(),
            (c.privilege == Privilege::Supervisor) as u8,
            c.interrupts_enabled as u8,
            c.event_frames.len()
        )?;
        if let StepResult::Fault(e) = result {
            assert_eq!(expected, Err(e.reason), "{name} at {pc}");
            assert_eq!(pc, c.pc);
            assert_eq!(
                prior,
                (
                    c.r,
                    [c.flags.z, c.flags.n, c.flags.c, c.flags.v],
                    c.frame_observation(),
                    c.return_stack.len()
                )
            );
            assert_eq!(stack_bytes, f.read_physical(0x10000, 4096));
            return Ok(());
        }
        if c.pc == split.unwrap_or(len) - 4 && depth == 0 && c.return_stack.is_empty() {
            assert_eq!(expected, Ok(c.r[0]), "{name}");
            assert_eq!(c.r[15], 0x9000);
            return Ok(());
        }
    }
    panic!("no exit for {name}");
}

pub fn generate() -> io::Result<()> {
    use FaultReason::*;
    fs::create_dir_all("frames")?;
    for (name, timer, device) in [
        ("trap", 0, 0),
        ("masked", 8, 8),
        ("timer", 5, 0),
        ("device", 0, 6),
    ] {
        let mut a = Asm64::new();
        a.pframe(0);
        a.plocal(2, 0);
        a.movi(12, 42);
        a.pwrite(12, 2, 8);
        a.call(4);
        a.pread(0, 2, 8);
        a.punframe();
        a.ret();
        let split = a.here() as u64 * 4;
        a.pframe(1);
        a.cmp(12, 12);
        a.trap(7);
        a.pread(12, 2, 8);
        a.addi(12, 12, 1);
        a.pwrite(12, 2, 8);
        a.punframe();
        a.ret();
        emit_scheduled(name, a, Some(split), Ok(43), timer, device)?;
    }
    let mut a = Asm64::new();
    a.pframe(0);
    a.plocal(2, 0);
    a.plocal(4, 1);
    a.movi(12, 8);
    a.padd(6, 2, 12);
    a.pstore(6, 4, 0);
    a.pload(8, 4, 0);
    a.pmov(10, 8);
    a.movi(12, 42);
    a.pwrite(12, 10, 8);
    a.call(4);
    a.pread(0, 6, 8);
    a.punframe();
    a.ret();
    let split = a.here() as u64 * 4;
    a.pframe(1);
    a.pread(12, 8, 8);
    a.addi(12, 12, 1);
    a.pwrite(12, 8, 8);
    a.punframe();
    a.ret();
    emit("nested", a, Some(split), Ok(43))?;

    let mut a = Asm64::new();
    a.pframe(0);
    a.plocal(2, 0);
    a.movi(12, 3);
    for width in [1, 2, 4, 8] {
        a.pwrite(12, 2, width);
        a.pread(0, 2, width);
    }
    a.subi(12, 12, 1);
    a.bcc(Cond::Ne, -9);
    a.punframe();
    a.ret();
    emit("widths", a, None, Ok(1))?;

    let mut a = Asm64::new();
    a.pframe(0);
    a.call(4);
    a.pread(0, 2, 1);
    a.punframe();
    a.ret();
    let split = a.here() as u64 * 4;
    a.pframe(1);
    a.plocal(2, 0);
    a.movi(12, 7);
    a.pwrite(12, 2, 1);
    a.punframe();
    a.ret();
    emit("retired", a, Some(split), Err(ControlFlowViolation))?;

    type Body = fn(&mut Asm64);
    let cases: &[(&str, Body, Result<u64, FaultReason>)] = &[
        (
            "same-low",
            |a| {
                a.mov(2, 2);
                a.pread(0, 2, 1);
            },
            Err(ControlFlowViolation),
        ),
        (
            "same-high",
            |a| {
                a.mov(3, 3);
                a.pread(0, 2, 1);
            },
            Err(ControlFlowViolation),
        ),
        (
            "numeric-copy",
            |a| {
                a.mov(4, 2);
                a.mov(5, 3);
                a.pread(0, 4, 1);
            },
            Err(ControlFlowViolation),
        ),
        ("tag-div", |a| a.div(0, 2, 0), Err(ArithmeticOperandKind)),
        ("tag-add", |a| a.addv(0, 0, 3), Err(ArithmeticOperandKind)),
        (
            "cleared",
            |a| {
                a.movi(3, 5);
                a.addv(0, 3, 3);
            },
            Ok(10),
        ),
        (
            "bounds",
            |a| {
                a.movi(12, 15);
                a.padd(4, 2, 12);
                a.pwrite(0, 4, 2);
            },
            Err(ControlFlowViolation),
        ),
        (
            "slot",
            |a| {
                a.plocal(4, 1);
                a.pstore(2, 4, 1);
            },
            Err(ControlFlowViolation),
        ),
        (
            "skip-exit",
            |a| a.bcc(Cond::Al, 2),
            Err(ControlFlowViolation),
        ),
    ];
    for &(name, body, result) in cases {
        let mut a = Asm64::new();
        a.pframe(0);
        a.plocal(2, 0);
        a.movi(12, 9);
        a.pwrite(12, 2, 1);
        body(&mut a);
        a.punframe();
        a.ret();
        emit(name, a, None, result)?;
    }
    Ok(())
}
