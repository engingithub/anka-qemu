mod work;
use anka::anka64::dev_compiler::{bootstrap_extended_ccb, compile_c_with_extended_ccb};
use std::{env, fs, time::Instant};
fn main() {
    let args: Vec<_> = env::args().collect();
    if args[1] == "bootstrap" {
        let start = Instant::now();
        let ccb = bootstrap_extended_ccb().expect("extended CC_B");
        for (name, file) in [("stage3", "ankacc2_stage3.c"), ("ankald", "ankald.c")] {
            let source = fs::read(format!("{}/userspace/system/compiler/{file}", args[2])).unwrap();
            let image = compile_c_with_extended_ccb(&ccb, &source).expect("guest tool bootstrap");
            fs::write(format!("{name}.bin"), image.bytes).unwrap();
        }
        println!("Bootstrap {:.3}s", start.elapsed().as_secs_f64());
    } else {
        work::run(&args[1], &args[2]);
        #[cfg(feature = "observe")]
        anka::anka64::observe::save(&args[2]);
    }
}
