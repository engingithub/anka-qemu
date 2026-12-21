// Only compiled in the private fixed-point VM. Every guest fetch, authority
// check and writeback stays in Anka. Only MOVI has a context-free result.
use super::{
    core::{
        Anka64Core,
        dispatch::{Completion, Instruction},
    },
    desc::Sem,
    fabric::Fabric,
    isa::decode,
    state::*,
};
use std::{cell::RefCell, collections::HashMap, time::Instant};
type Consumer = Box<dyn FnMut(Instruction) -> Completion + Send>;
struct Session {
    process: Option<ProcessKey>,
    send: Consumer,
    mirror_bytes: u64,
    stage_steps: u64,
    slots: HashMap<u32, u64>,
    values: HashMap<u32, Completion>,
    stage: &'static str,
    start: Instant,
    steps: u64,
    tcg: u64,
    hits: u64,
    tickets: u64,
    strict: bool,
    fail: Option<String>,
}
thread_local! { static SESSION:RefCell<Option<Session>>=const {RefCell::new(None)}; }
pub fn start(send: Consumer, mirror_bytes: u64, stage_steps: u64) {
    SESSION.with_borrow_mut(|s| {
        assert!(
            s.replace(Session {
                process: None,
                send,
                mirror_bytes,
                stage_steps,
                slots: HashMap::new(),
                values: HashMap::new(),
                stage: "",
                start: Instant::now(),
                steps: 0,
                tcg: 0,
                hits: 0,
                tickets: 0,
                strict: std::env::var_os("POINT_STRICT").is_some(),
                fail: std::env::var("POINT_FAIL").ok(),
            })
            .is_none()
        )
    });
}
pub fn scheduled(key: ProcessKey) {
    SESSION.with_borrow_mut(|s| s.as_mut().unwrap().process = Some(key));
}
pub fn stage(name: &'static str) {
    SESSION.with_borrow_mut(|s| {
        let s = s.as_mut().unwrap();
        if !s.stage.is_empty() {
            assert!(s.tickets > 0 && s.steps > 0);
            let mut usage = std::mem::MaybeUninit::uninit();
            // getrusage writes the complete structure on success.
            let peak = unsafe {
                assert_eq!(libc::getrusage(libc::RUSAGE_SELF, usage.as_mut_ptr()), 0);
                usage.assume_init().ru_maxrss
            };
            eprintln!(
                "POINT {} {} {} {} {} {} {} {}",
                s.stage,
                s.steps,
                s.tcg,
                s.hits,
                s.steps - s.tcg - s.hits,
                s.tickets,
                s.start.elapsed().as_millis(),
                peak
            );
        }
        s.stage = name;
        s.start = Instant::now();
        s.steps = 0;
        s.tcg = 0;
        s.hits = 0;
        s.tickets = 0;
        s.values.clear();
        s.process = None;
        if !name.is_empty() {
            eprintln!("BEGIN {name}");
        }
    });
}
pub fn issue(core: &Anka64Core, fabric: &Fabric, word: u32) -> Completion {
    SESSION.with_borrow_mut(|state| {
        let s = state.as_mut().unwrap();
        assert!(!s.stage.is_empty());
        s.steps += 1;
        assert!(s.steps <= s.stage_steps);
        if s.steps == 1 && s.fail.as_deref() == Some(s.stage) {
            panic!("injected failure at {}", s.stage);
        }
        let movi = decode(word).desc.semantics == Sem::Movi;
        // Never memoize a stateful operation. Yield on the first instruction
        // and at least every 4096 steps, even inside an all-Rust loop.
        if !s.strict && (s.steps - 1) % 4096 != 0 {
            if !movi {
                return Completion::Rust;
            }
            if let Some(value) = s.values.get(&word) {
                s.hits += 1;
                return *value;
            }
        }
        let (object, offset) = core
            .address_map
            .resolve_range_single_entry(core.pc, 4)
            .unwrap();
        let obj = &fabric.objects[&object];
        assert_eq!(obj.state, ObjectState::Sealed);
        let supervisor = core.privilege == Privilege::Supervisor;
        let trap_vector = s.mirror_bytes;
        // Each distinct word owns one immutable translation slot. The same
        // virtual address may contain different code in different generations.
        let pc = if supervisor {
            assert_eq!(core.pc, core.trap_vector);
            assert_eq!(decode(word).desc.semantics, Sem::Halt);
            trap_vector
        } else {
            let next = s.slots.len() as u64 * 4;
            let pc = *s.slots.entry(word).or_insert(next);
            assert!(pc < trap_vector);
            pc
        };
        let reply = (s.send)(Instruction {
            process: s.process.expect("missing process"),
            pc,
            word,
            object,
            generation: obj.generation,
            offset,
            trap_vector,
            code_size: trap_vector,
            supervisor,
        });
        s.tickets += 1;
        if movi {
            assert!(matches!(reply, Completion::Movi { .. }));
            s.tcg += 1;
            if !s.strict {
                s.values.insert(word, reply);
            }
        }
        reply
    })
}
