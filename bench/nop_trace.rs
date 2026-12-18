// Installed only in the P2.1 snapshot. No guest memory transactions.
use super::{core::Anka64Core, fabric::Fabric};
use std::{
    cell::RefCell,
    fs::File,
    io::{BufWriter, Write},
};

thread_local! {
    static TRACE: RefCell<Option<BufWriter<File>>> = RefCell::new(
        std::env::var_os("NOP_TRACE").map(|p| BufWriter::new(File::create(p).unwrap())));
}
pub fn instruction(core: &Anka64Core, fabric: &Fabric, word: u32) {
    TRACE.with_borrow_mut(|out| {
        if let Some(file) = out {
            let (id, offset) = core
                .address_map
                .resolve_range_single_entry(core.pc, 4)
                .unwrap();
            let object = &fabric.objects[&id];
            for value in [
                core.context_identity(),
                core.pc,
                id.0,
                object.generation.0,
                object.size,
                offset,
            ] {
                file.write_all(&value.to_le_bytes()).unwrap();
            }
            file.write_all(&word.to_le_bytes()).unwrap();
        }
    });
}
pub fn save(_: &str) {
    TRACE.with_borrow_mut(|out| out.take().unwrap().flush().unwrap());
}
