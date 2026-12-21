//! Bootstrap the real guest linker and export independent all-Rust traces.
#[path = "../bridge/src/limits.rs"]
mod limits;
use anka::anka64::{
    core::dispatch::Completion,
    desc::Sem,
    dev_compiler::{bootstrap_extended_ccb, compile_c_with_extended_ccb},
    dev_runner::{DeveloperExecutionAuthority, run_development_modules_stepped},
    dev_shell::DeveloperIngressAuthority,
    isa::decode,
    os::ProcessResult,
};
use std::{fs, io::Write};
include!(concat!(env!("CARGO_MANIFEST_DIR"), "/fixtures.rs"));

fn reference(linker: &[u8], name: &str, modules: &[&[u8]], fault: bool) {
    let base = format!("applications/{name}");
    for (index, module) in modules.iter().enumerate() {
        fs::write(format!("{base}-{index}.aom"), module).unwrap();
    }
    let mut trace = std::io::BufWriter::new(fs::File::create(format!("{base}.trace")).unwrap());
    let report = run_development_modules_stepped(
        &DeveloperIngressAuthority::provision(),
        &DeveloperExecutionAuthority::provision(),
        linker,
        modules,
        limits::policy().unwrap().app,
        move |i| {
            let backend = if decode(i.word).desc.semantics == Sem::Movi {
                "tcg"
            } else {
                "rust"
            };
            writeln!(trace, "pc={} word={:08x} backend={backend}", i.pc, i.word).unwrap();
            Completion::Rust
        },
    )
    .unwrap();
    assert_eq!(
        report.child_result,
        if fault {
            ProcessResult::ProtectionFault
        } else {
            ProcessResult::Exited(42)
        },
        "{name}"
    );
    assert!(report.byte_output.is_empty());
    println!("{name} {} {fault}", modules.len());
}

fn main() {
    let p = limits::policy().unwrap_or_else(|e| {
        eprintln!("{e}");
        std::process::exit(1)
    });
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--limits")) {
        println!("quantum={}", p.app.quantum);
        println!("max_rounds={}", p.app.max_rounds);
        println!("dispatch_limit={}", p.app.dispatch_limit);
        println!("socket_dispatch_limit={}", p.app.socket_dispatch_limit);
        println!("virtual_limit={}", p.app.virtual_limit);
        println!("supervisor_stack_size={}", p.app.supervisor_stack_size);
        println!("child_stack_size={}", p.app.child_stack_size);
        println!("max_modules={}", p.board.max_modules);
        println!("bundle_bytes={}", p.board.bundle_bytes);
        println!("console_bytes={}", p.board.console_bytes);
        println!("mirror_bytes={}", p.board.mirror_bytes);
        println!("diagnostic_steps={}", p.board.diagnostic_steps);
        println!("kernel_steps={}", p.board.kernel_steps);
        println!("tool_steps={}", p.board.tool_steps);
        println!("stage_steps={}", p.board.stage_steps);
        return;
    }
    let source = fs::read(std::env::args_os().nth(1).expect("ankald.c")).unwrap();
    let compiler = bootstrap_extended_ccb().expect("extended CC_B");
    let image = compile_c_with_extended_ccb(&compiler, &source).expect("compile ankald");
    fs::write("ankald.bin", &image.bytes).unwrap();
    fs::create_dir_all("applications").unwrap();
    for (label, name) in [
        ("stage3/external_shared_definition", "tc140-shared"),
        ("abi2/literal backing remains read-only", "tc140-readonly"),
    ] {
        let case = tc140::CASES.iter().find(|c| c.label == label).unwrap();
        reference(&image.bytes, name, case.modules, case.fault);
    }
    for label in [
        "stage3/static_alias",
        "abi2/invalid_bool",
        "stage3/static_alias_switch",
        "stage3/complete",
    ] {
        let case = tc142::CASES.iter().find(|c| c.name == label).unwrap();
        reference(
            &image.bytes,
            &label.replace('/', "-"),
            case.modules,
            case.fault,
        );
    }
    for label in [
        "stage3/local_callback",
        "stage3/fixed_16",
        "stage3/variadic_scalars",
        "stage3/expired_cursor",
    ] {
        let case = tc144::CASES.iter().find(|c| c.name == label).unwrap();
        reference(
            &image.bytes,
            &label.replace('/', "-"),
            case.modules,
            case.fault,
        );
    }
}
