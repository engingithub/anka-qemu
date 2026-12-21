use anka::anka64::{
    ankald::{AnkaldLinkedImage, run_ankald},
    cc2_fixed_point::{Cc2FixedPointError, linked_compilers_identical, witness_cc2_fixed_point},
    dev_compiler::{bootstrap_extended_ccb, compile_c_to_aom_stage3, compile_c_with_extended_ccb},
    dev_runner::DeveloperExecutionAuthority,
    os::ProcessResult,
    source_bundle::{SourceBundle, SourceBundleMember},
    userspace_rebuild::{RebuildError, rebuild_application},
};
use std::{fs, path::Path};

fn save(dir: &Path, name: &str, image: &AnkaldLinkedImage) {
    fs::write(dir.join(name), &image.bytes).unwrap();
    fs::write(
        dir.join(format!("{name}.geometry")),
        format!(
            "{} {} {} {}\n",
            image.entry,
            image.code_size,
            image.lit_start,
            image.bytes.len()
        ),
    )
    .unwrap();
}

pub fn run(task: &str, output: &str) {
    let dir = Path::new(output);
    let src = Path::new(env!("ANKA_SRC")).join("userspace/system/compiler");
    let read = |name| fs::read(src.join(name)).unwrap();
    let compiler = read("ankacc2_stage3.c");
    if task == "tools" {
        let ccb = bootstrap_extended_ccb().unwrap();
        for (name, file) in [("seed", "ankacc2_stage3.c"), ("linker", "ankald.c")] {
            let tool = compile_c_with_extended_ccb(&ccb, &read(file)).unwrap();
            fs::write(dir.join(name), tool.bytes).unwrap();
        }
        return;
    }
    if task == "small" {
        let seed = fs::read("tools/seed").unwrap();
        let ld = fs::read("tools/linker").unwrap();
        let mut modules = Vec::new();
        for (name, source) in [
            ("main.aom", &include_bytes!("main.c")[..]),
            ("transform.aom", &include_bytes!("transform.c")[..]),
        ] {
            super::stage(name);
            let module = compile_c_to_aom_stage3(&seed, source).unwrap();
            fs::write(dir.join(name), &module.bytes).unwrap();
            modules.push(module.bytes);
        }
        super::stage("link");
        save(
            dir,
            "small",
            &run_ankald(&ld, &[&modules[0], &modules[1]], "main").unwrap(),
        );
        return;
    }
    assert_eq!(task, "full");
    let auth = DeveloperExecutionAuthority::provision();
    let mut witness =
        witness_cc2_fixed_point(Some(&auth), &compiler, &read("ankapp.c"), &read("ankald.c"))
            .unwrap();
    assert_ne!(witness.cc2_1_key.object, witness.cc2_2_key.object);
    assert_eq!(witness.effective_source_bytes, compiler.len());
    assert_eq!(witness.aom_1, witness.aom_2);
    assert!(linked_compilers_identical(&witness.cc2_1, &witness.cc2_2));
    assert_eq!(witness.seed.bytes, fs::read("tools/seed").unwrap());
    eprintln!("Published {witness:?}");
    fs::write(dir.join("one.aom"), &witness.aom_1).unwrap();
    fs::write(dir.join("two.aom"), &witness.aom_2).unwrap();
    save(dir, "one", &witness.cc2_1);
    save(dir, "two", &witness.cc2_2);
    let name = "/main.c";
    // Direct process entry has no caller. Only the helper may return via RET.
    let bundle = SourceBundle::new(
        name,
        [SourceBundleMember::new(name, b"int helper(){return 40;}int main(){return syscall(0,helper()+2,0,0);}int tail(){return 7;}\n".to_vec()).unwrap()],
    )
    .unwrap();
    super::stage("rebuild");
    let mut app = rebuild_application(&witness, &bundle, Some(&auth)).unwrap();
    super::stage("execute");
    let report = app.run(Some(&auth)).unwrap();
    assert_eq!(report.child_result, ProcessResult::Exited(42));
    witness.cc2_1.bytes[0] ^= 1;
    assert!(matches!(
        rebuild_application(&witness, &bundle, Some(&auth)),
        Err(RebuildError::Producer(
            Cc2FixedPointError::PublicationIdentityChanged
        ))
    ));
    witness.cc2_1.bytes[0] ^= 1;
    witness.cc2_2.entry ^= 4;
    assert!(matches!(
        rebuild_application(&witness, &bundle, Some(&auth)),
        Err(RebuildError::Producer(
            Cc2FixedPointError::PublicationIdentityChanged
        ))
    ));
    eprintln!("PASS rebuilt program exit 42, modified bytes and entry rejected");
    fs::write(dir.join("exit"), b"42\n").unwrap();
}
