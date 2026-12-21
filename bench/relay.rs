// Included only in the bench snapshot. Keep architectural PCs and Fabric accesses
// in the original core. The QEMU translation cache gets disjoint page offsets.
use super::{
    core::{
        Anka64Core,
        dispatch::{Completion, Instruction},
    },
    fabric::Fabric,
    state::*,
};
use std::cell::RefCell;
type Consumer = Box<dyn FnMut(Instruction) -> Completion + Send>;
struct Session {
    process: Option<ProcessKey>,
    send: Consumer,
    mirror_bytes: u64,
    pages: Vec<(u64, ObjectId, Generation, u64)>,
}
thread_local! { static SESSION:RefCell<Option<Session>>=const {RefCell::new(None)}; }
pub fn start(send: Consumer, mirror_bytes: u64, _stage_steps: u64) {
    SESSION.with_borrow_mut(|s| {
        assert!(
            s.replace(Session {
                process: None,
                send,
                mirror_bytes,
                pages: Vec::new()
            })
            .is_none()
        )
    });
}
pub fn scheduled(key: ProcessKey) {
    SESSION.with_borrow_mut(|s| s.as_mut().unwrap().process = Some(key));
}
pub fn issue(core: &Anka64Core, fabric: &Fabric, word: u32) -> Completion {
    SESSION.with_borrow_mut(|s| {
        let s = s.as_mut().expect("benchmark session");
        let (object, offset) = core
            .address_map
            .resolve_range_single_entry(core.pc, 4)
            .unwrap();
        let obj = &fabric.objects[&object];
        assert_eq!(obj.state, ObjectState::Sealed);
        let generation = obj.generation;
        let supervisor = core.privilege == Privilege::Supervisor;
        let trap_vector = s.mirror_bytes;
        let pc = if supervisor {
            assert_eq!(core.pc, core.trap_vector);
            assert_eq!(
                super::isa::decode(word).desc.semantics,
                super::desc::Sem::Halt
            );
            trap_vector
        } else {
            let key = (core.context_identity(), object, generation, offset >> 12);
            let page = s.pages.iter().position(|p| *p == key).unwrap_or_else(|| {
                s.pages.push(key);
                s.pages.len() - 1
            });
            assert!((page as u64) < trap_vector / 4096);
            (page as u64) * 4096 + (offset & 4095)
        };
        (s.send)(Instruction {
            process: s.process.unwrap(),
            pc,
            word,
            object,
            generation,
            offset,
            trap_vector,
            code_size: trap_vector,
            supervisor,
        })
    })
}
