//! Bootstrap the real guest linker and export independent all-Rust traces.
use anka::anka64::{
    core::dispatch::Completion,
    desc::Sem,
    dev_compiler::{bootstrap_extended_ccb, compile_c_with_extended_ccb},
    dev_runner::{
        DeveloperExecutionAuthority, DevelopmentRunConfig, run_development_modules_stepped,
    },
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
        DevelopmentRunConfig {
            quantum: 32,
            max_rounds: 4096,
            dispatch_limit: 131072,
            ..Default::default()
        },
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
