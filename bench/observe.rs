// Compiled into the private profiling snapshot only. One synchronous tool per process.
use super::{
    desc,
    state::{AccessKind, MemoryRequest},
};
use std::{cell::RefCell, io::Write, time::Instant};

#[derive(Default, Copy, Clone)]
struct Cost {
    calls: u64,
    bytes: u64,
    samples: u64,
    elapsed: u128,
}
struct Profile {
    histogram: [u64; 64],
    costs: [Cost; 4],
    submitted: u64,
    rng: u64,
}
thread_local! {
    static PROFILE: RefCell<Profile> = RefCell::new(Profile{
        histogram:[0;64], costs:[Cost::default();4], submitted:0,
        rng:std::env::var("PERF_SEED").unwrap().parse().unwrap()
    });
}
pub fn instruction(op: u8) {
    PROFILE.with_borrow_mut(|p| p.histogram[op as usize] += 1);
}
pub fn submission() {
    PROFILE.with_borrow_mut(|p| p.submitted += 1);
}
pub struct Sample(usize, Instant);
impl Drop for Sample {
    fn drop(&mut self) {
        let ns = self.1.elapsed().as_nanos();
        PROFILE.with_borrow_mut(|p| {
            let c = &mut p.costs[self.0];
            c.elapsed += ns;
            c.samples += 1;
        });
    }
}
pub fn transaction(req: &MemoryRequest) -> Option<Sample> {
    let k = match req.kind {
        AccessKind::Fetch => 0,
        AccessKind::Read => 1,
        AccessKind::Write => 2,
        AccessKind::Atomic => 3,
    };
    let sample = PROFILE.with_borrow_mut(|p| {
        let c = &mut p.costs[k];
        c.calls += 1;
        c.bytes += req.length;
        // Seed changes per run to avoid sampling a periodic guest loop.
        p.rng ^= p.rng << 13;
        p.rng ^= p.rng >> 7;
        p.rng ^= p.rng << 17;
        p.rng & 31 == 0
    });
    sample.then(|| Sample(k, Instant::now()))
}
pub fn save(name: &str) {
    PROFILE.with_borrow(|p| {
        let mut f = std::fs::File::create(format!("{name}.tsv")).unwrap();
        for (op, n) in p.histogram.iter().enumerate() {
            if *n != 0 {
                writeln!(f, "op\t{}\t{n}", desc::by_opcode(op as u8).unwrap().name).unwrap();
            }
        }
        for (kind, c) in ["fetch", "read", "write", "atomic"]
            .into_iter()
            .zip(p.costs)
        {
            writeln!(
                f,
                "fabric\t{kind}\t{}\t{}\t{}\t{}",
                c.calls, c.bytes, c.samples, c.elapsed
            )
            .unwrap();
        }
        writeln!(f, "submit\ttotal\t{}", p.submitted).unwrap();
    })
}
