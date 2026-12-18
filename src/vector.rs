//! Fixed diagnostic supervisor code shared by the board and the reference runner.
use anka::anka64::{core::Anka64Core, fabric::Fabric, isa::Asm64, state::*};

pub const BASE: u64 = 0x1000;
pub fn words() -> [u32; 3] {
    let mut a = Asm64::new();
    // Deliberately destroy one pointer lane, LR, and the arithmetic flags.
    a.movi(2, -1);
    a.addi(14, 2, 2);
    a.eret();
    a.words_mut().as_slice().try_into().unwrap()
}

pub fn install(f: &mut Fabric, c: &mut Anka64Core) -> Option<ObjectId> {
    let bytes: Vec<_> = words().into_iter().flat_map(u32::to_le_bytes).collect();
    let len = bytes.len() as u64;
    let object = f.try_alloc_object("supervisor", len, ObjectKind::Memory)?;
    if !f.place_object(object, BASE)
        || !f.initialize_object(object, 0, &bytes)
        || !f.seal_object(object)
    {
        return None;
    }
    f.grant(c.domain, object, 0, len, Permissions::RX)?;
    c.address_map.add(BASE, len, object);
    c.trap_vector = BASE;
    Some(object)
}
