//! Identical input buffers for uninstrumented, profiling and QEMU runs.
use anka::anka64::{ankald::run_ankald, dev_compiler::compile_c_to_aom_stage3};
use std::{fs, time::Instant};

pub fn run(task: &str, output: &str) {
    let (image, inputs) = match task {
        "compile-main" => ("stage3.bin", vec![include_bytes!("main.c").to_vec()]),
        "compile-transform" => ("stage3.bin", vec![include_bytes!("transform.c").to_vec()]),
        "link" => (
            "ankald.bin",
            vec![
                fs::read("compile-main.ref").unwrap(),
                fs::read("compile-transform.ref").unwrap(),
            ],
        ),
        _ => panic!("unknown workload {task}"),
    };
    let tool = fs::read(image).unwrap();
    let slices: Vec<_> = inputs.iter().map(Vec::as_slice).collect();
    let start = Instant::now();
    let (bytes, meta) = if task == "link" {
        let linked = run_ankald(&tool, &slices, "main").expect("guest ankald");
        (
            linked.bytes,
            [
                linked.entry,
                linked.code_size,
                linked.lit_start,
                linked.process_slots_observed as u64,
            ],
        )
    } else {
        let module = compile_c_to_aom_stage3(&tool, slices[0]).expect("guest AnkaCC2 stage 3");
        (
            module.bytes,
            [0, 0, 0, module.process_slots_observed as u64],
        )
    };
    let ns = start.elapsed().as_nanos();
    assert!(!bytes.is_empty());
    fs::write(output, &bytes).unwrap();
    fs::write(format!("{output}.meta"), format!("{meta:?}")).unwrap();
    fs::write(format!("{output}.ns"), ns.to_string()).unwrap();
}
