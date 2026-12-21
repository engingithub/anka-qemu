// Exercise the same host/session protocol without running a QEMU process.
use super::*;
pub fn run() {
    let id = af_application_open().value;
    assert_ne!(id, 0);
    af_kernel_word(id, 0);
    let mut d = af_kernel_next(id, 0, 0, 0, 0, 0);
    let mut steps = 0;
    let mut native = 0;
    let limit = limits::policy().unwrap().board.tool_steps;
    while d.status == 1 {
        assert!(steps < limit, "tool step limit {limit}");
        let rd = af_kernel_dest(d.word);
        let value = if rd < 16 {
            native += 1;
            anka::anka64::isa::decode(d.word).imm as u64
        } else {
            0
        };
        d = af_kernel_next(id, d.ticket, d.pc, d.word, rd, value);
        steps += 1;
    }
    assert_eq!(d.status, 2);
    af_kernel_close(id);
    println!("steps={steps} tcg={native}");
}
