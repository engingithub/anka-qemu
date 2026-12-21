//! Development-only kernel sessions. The worker owns the sole Kernel and
//! retains its scheduler stack while a single fetched instruction is pending.
use super::*;
use anka::anka64::{
    core::dispatch::{Completion, Instruction},
    desc::Sem,
    dev_runner::{self, DeveloperExecutionAuthority, DevelopmentRunReport},
    dev_shell::{DeveloperIngressAuthority, DevelopmentArtifactLoader, DevelopmentMode},
    isa::{Asm64, decode},
    os::ProcessResult,
    placement::PhysicalPlacementManager,
};
use std::{
    sync::mpsc::{Receiver, Sender, channel},
    thread::{self, JoinHandle},
};

type Consumer = Box<dyn FnMut(Instruction) -> Completion + Send>;
// A bounded sequence of length-prefixed byte strings, guest linker first.
// The final alignment padding is outside the payload of every module.
fn application(
    bytes: &[u8],
    input: Option<&[u8]>,
    resume: Consumer,
) -> Result<DevelopmentRunReport, String> {
    let mut rest = bytes
        .strip_prefix(b"ANKAQM01")
        .ok_or("application header")?;
    let mut read_u32 = || -> Option<usize> {
        let (n, tail) = rest.split_at_checked(4)?;
        rest = tail;
        Some(u32::from_le_bytes(n.try_into().ok()?) as usize)
    };
    let policy = limits::policy()?;
    let max_modules = policy.board.max_modules as usize;
    // Each part needs a four-byte length and at least one byte of payload.
    let count = read_u32()
        .filter(|&n| n >= 2 && n - 1 <= max_modules && n <= (bytes.len() - 12) / 5)
        .ok_or("application count")?;
    let lengths = (0..count)
        .map(|_| read_u32())
        .collect::<Option<Vec<_>>>()
        .ok_or("lengths")?;
    let mut parts = Vec::new();
    for size in lengths {
        if size == 0 {
            return Err("empty application input".into());
        }
        let (part, tail) = rest.split_at_checked(size).ok_or("truncated application")?;
        parts.push(part);
        rest = tail;
    }
    if rest.len() > 3 || rest.iter().any(|b| *b != 0) {
        return Err("application padding".into());
    }
    let authority = dev_runner::DeveloperInputAuthority::provision();
    let console = match input {
        Some(bytes) => dev_runner::ConsoleInput::Image(&authority, bytes),
        None => dev_runner::ConsoleInput::Absent,
    };
    dev_runner::run_development_console_stepped(
        &DeveloperIngressAuthority::provision(),
        &DeveloperExecutionAuthority::provision(),
        parts[0],
        &parts[1..],
        policy.app,
        console,
        resume,
    )
}

fn run(bytes: &[u8], consumer: Option<Consumer>) -> Result<DevelopmentRunReport, String> {
    let mut f = Fabric::new(0x400000);
    let mut pm = PhysicalPlacementManager::new(0x10000, 0x80000).map_err(|e| format!("{e:?}"))?;
    let mut loader = DevelopmentArtifactLoader::new(DevelopmentMode::Development);
    let key = loader
        .import_bytecode_buffer(
            &DeveloperIngressAuthority::provision(),
            &mut f,
            &mut pm,
            "child",
            bytes,
        )
        .map_err(|e| format!("{e:?}"))?;
    let authority = DeveloperExecutionAuthority::provision();
    let cfg = limits::policy()?.app;
    let report = match consumer {
        None => dev_runner::run_registered_artifact_with_config(
            loader.registry(),
            Some(&authority),
            &mut f,
            &mut pm,
            "child",
            cfg,
        ),
        Some(resume) => dev_runner::run_registered_stepped(
            loader.registry(),
            &authority,
            &mut f,
            &mut pm,
            "child",
            cfg,
            resume,
        ),
    }
    .map_err(|e| format!("{e:?}"))?;
    if report.artifact != key
        || report.process_slots_observed < 2
        || !f.domains.is_empty()
        || pm.allocated_count() != 1
        || loader
            .registry()
            .resolve_current(&f, "child")
            .map(|a| a.key)
            != Ok(key)
    {
        return Err("kernel lifecycle invariant failed".into());
    }
    Ok(report)
}

enum Event {
    Issue(Instruction),
    Done(Result<DevelopmentRunReport, String>),
}
struct Worker {
    reply: Sender<Completion>,
    events: Receiver<Event>,
    thread: JoinHandle<()>,
}
impl Worker {
    fn start(bytes: Vec<u8>, linked: bool, input: Option<Vec<u8>>) -> std::io::Result<Self> {
        let (reply, rx) = channel();
        let (tx, events) = channel();
        let thread = thread::Builder::new()
            .name("anka-kernel".into())
            .stack_size(8 << 20)
            .spawn(move || {
                let send = tx.clone();
                let resume: Consumer = Box::new(move |instruction| {
                    if send.send(Event::Issue(instruction)).is_err() {
                        return Completion::Cancel;
                    }
                    rx.recv().unwrap_or(Completion::Cancel)
                });
                let report = if linked {
                    application(&bytes, input.as_deref(), resume)
                } else {
                    run(&bytes, Some(resume))
                };
                let _ = tx.send(Event::Done(report));
            })?;
        Ok(Self {
            reply,
            events,
            thread,
        })
    }
    fn close(self) -> bool {
        drop(self.reply);
        drop(self.events);
        self.thread.join().is_ok()
    }
}

#[repr(C)]
#[derive(Default, Debug, Clone, Copy)]
pub struct Dispatch {
    ticket: u64,
    pc: u64,
    vector: u64,
    object: u64,
    generation: u64,
    slot: u64,
    value: u64,
    incarnation: u32,
    word: u32,
    supervisor: u32,
    status: u32,
}
const ISSUE: u32 = 1;
const EXIT: u32 = 2;
const PROTECTION: u32 = 3;
const SUPERVISOR: u32 = 4;

#[derive(Default)]
struct Session {
    image_limit: usize,
    console_limit: usize,
    linked: bool,
    input: Option<Vec<u8>>,
    output: Option<Vec<u8>>,
    image: Vec<u8>,
    worker: Option<Worker>,
    pending: Option<Dispatch>,
}
static SESSIONS: LazyLock<Mutex<HashMap<u64, Session>>> = LazyLock::new(Default::default);

#[unsafe(no_mangle)]
pub extern "C" fn af_kernel_open() -> AfResult {
    open(false)
}
#[unsafe(no_mangle)]
pub extern "C" fn af_application_open() -> AfResult {
    open(true)
}
fn open(linked: bool) -> AfResult {
    catch_unwind(|| {
        let Ok(policy) = limits::policy() else {
            return error(INVALID);
        };
        let Ok(mut sessions) = SESSIONS.lock() else {
            return error(INTERNAL);
        };
        let id = handle();
        sessions.insert(
            id,
            Session {
                image_limit: if linked {
                    policy.board.bundle_bytes as usize
                } else {
                    4096
                },
                console_limit: policy.board.console_bytes as usize,
                linked,
                ..Default::default()
            },
        );
        ok(id)
    })
    .unwrap_or_else(|_| error(INTERNAL))
}
#[unsafe(no_mangle)]
pub extern "C" fn af_kernel_word(id: u64, word: u32) -> AfResult {
    catch_unwind(|| {
        let Ok(mut sessions) = SESSIONS.lock() else {
            return error(INTERNAL);
        };
        let Some(s) = sessions.get_mut(&id) else {
            return error(INVALID);
        };
        if s.worker.is_some() || s.image.len() >= s.image_limit {
            return error(DENIED);
        }
        s.image.extend_from_slice(&word.to_le_bytes());
        ok(0)
    })
    .unwrap_or_else(|_| error(INTERNAL))
}
// 256 declares an explicit stream before any bytes, distinguishing EOF
// from absent authority. No mutable input remains once the worker starts.
#[unsafe(no_mangle)]
pub extern "C" fn af_application_input(id: u64, byte: u32) -> AfResult {
    catch_unwind(|| {
        let Ok(mut sessions) = SESSIONS.lock() else {
            return error(INTERNAL);
        };
        let Some(s) = sessions.get_mut(&id) else {
            return error(INVALID);
        };
        if !s.linked || s.worker.is_some() {
            return error(DENIED);
        }
        match (&mut s.input, byte) {
            (None, 256) => s.input = Some(Vec::new()),
            (Some(bytes), 0..=255) if bytes.len() < s.console_limit => bytes.push(byte as u8),
            _ => return error(DENIED),
        }
        ok(0)
    })
    .unwrap_or_else(|_| error(INTERNAL))
}

// An index equal to the completed output length returns the EOF sentinel.
#[unsafe(no_mangle)]
pub extern "C" fn af_application_output(id: u64, index: u32) -> AfResult {
    catch_unwind(|| {
        let Ok(sessions) = SESSIONS.lock() else {
            return error(INTERNAL);
        };
        let Some(s) = sessions.get(&id) else {
            return error(INVALID);
        };
        let Some(bytes) = &s.output else {
            return error(DENIED);
        };
        if index as usize > bytes.len() {
            return error(DENIED);
        }
        ok(bytes.get(index as usize).map_or(256, |b| u64::from(*b)))
    })
    .unwrap_or_else(|_| error(INTERNAL))
}

#[unsafe(no_mangle)]
pub extern "C" fn af_kernel_close(id: u64) -> AfResult {
    catch_unwind(|| {
        let session = SESSIONS.lock().ok().and_then(|mut all| all.remove(&id));
        let Some(s) = session else {
            return error(INVALID);
        };
        if s.worker.is_some_and(|w| !w.close()) {
            return error(INTERNAL);
        }
        ok(0)
    })
    .unwrap_or_else(|_| error(INTERNAL))
}

#[unsafe(no_mangle)]
pub extern "C" fn af_kernel_halt() -> u32 {
    let mut a = Asm64::new();
    a.halt();
    a.words_mut()[0]
}
#[unsafe(no_mangle)]
pub extern "C" fn af_kernel_dest(word: u32) -> u32 {
    let d = decode(word);
    if d.desc.semantics == Sem::Movi && !d.is_illegal() {
        u32::from(d.rd)
    } else {
        16
    }
}

impl Session {
    fn advance(
        &mut self,
        ticket: u64,
        pc: u64,
        word: u32,
        dest: u32,
        value: u64,
    ) -> Option<Dispatch> {
        if let Some(w) = &self.worker {
            let expected = self.pending?;
            if ticket != expected.ticket
                || pc != expected.pc
                || word != expected.word
                || dest != af_kernel_dest(word)
            {
                return None;
            }
            let reply = if dest < 16 {
                if value != decode(word).imm as u64 {
                    return None;
                }
                Completion::Movi {
                    rd: dest as u8,
                    value,
                }
            } else {
                Completion::Rust
            };
            self.pending = None;
            w.reply.send(reply).ok()?;
        } else {
            if ticket != 0 || self.image.is_empty() {
                return None;
            }
            self.worker = Some(
                Worker::start(
                    std::mem::take(&mut self.image),
                    self.linked,
                    self.input.take(),
                )
                .ok()?,
            );
        }
        match self.worker.as_ref()?.events.recv().ok()? {
            Event::Issue(i) => {
                let d = Dispatch {
                    ticket: handle(),
                    pc: i.pc,
                    vector: i.trap_vector,
                    object: i.object.0,
                    generation: i.generation.0,
                    slot: i.process.slot as u64,
                    incarnation: i.process.generation,
                    word: i.word,
                    supervisor: i.supervisor as u32,
                    status: ISSUE,
                    value: i.code_size,
                };
                self.pending = Some(d);
                Some(d)
            }
            Event::Done(Ok(report)) => {
                if self.linked && matches!(report.child_result, ProcessResult::Exited(_)) {
                    if report.byte_output.len() > self.console_limit {
                        eprintln!("Anka64 console output exceeds {} bytes", self.console_limit);
                        return None;
                    }
                    self.output = Some(report.byte_output);
                }
                let (status, value) = match report.child_result {
                    ProcessResult::Exited(code) => (EXIT, code),
                    ProcessResult::ProtectionFault => (PROTECTION, 0),
                    ProcessResult::SupervisorFault => (SUPERVISOR, 0),
                };
                Some(Dispatch {
                    status,
                    value,
                    ..Default::default()
                })
            }
            Event::Done(Err(reason)) => {
                eprintln!("Anka kernel: {reason}");
                None
            }
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn af_kernel_next(
    id: u64,
    ticket: u64,
    pc: u64,
    word: u32,
    dest: u32,
    value: u64,
) -> Dispatch {
    catch_unwind(|| {
        SESSIONS
            .lock()
            .ok()?
            .get_mut(&id)?
            .advance(ticket, pc, word, dest, value)
    })
    .ok()
    .flatten()
    .unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn console_requires_linked_session_and_explicit_bounded_stream() {
        let raw = af_kernel_open().value;
        assert_eq!(af_application_input(raw, 256), error(DENIED));
        assert_eq!(af_kernel_close(raw), ok(0));
        let id = af_application_open().value;
        assert_eq!(af_application_output(id, 0), error(DENIED));
        assert_eq!(af_application_input(id, 0), error(DENIED));
        assert_eq!(af_application_input(id, 256), ok(0));
        assert_eq!(af_application_input(id, 256), error(DENIED));
        for _ in 0..limits::policy().unwrap().board.console_bytes as usize {
            assert_eq!(af_application_input(id, 255), ok(0));
        }
        assert_eq!(af_application_input(id, 0), error(DENIED));
        assert_eq!(af_kernel_close(id), ok(0));
        assert_eq!(af_application_output(id, 0), error(INVALID));
    }
    fn image() -> Vec<u8> {
        let mut a = Asm64::new();
        a.movi(1, 42);
        a.movi(0, 0);
        a.trap(0);
        a.to_bytes()
    }
    fn start() -> (u64, Dispatch) {
        let id = af_kernel_open().value;
        for word in image().as_chunks::<4>().0 {
            assert_eq!(af_kernel_word(id, u32::from_le_bytes(*word)), ok(0));
        }
        (id, af_kernel_next(id, 0, 0, 0, 0, 0))
    }
    fn complete(id: u64, d: Dispatch) -> Dispatch {
        af_kernel_next(
            id,
            d.ticket,
            d.pc,
            d.word,
            af_kernel_dest(d.word),
            decode(d.word).imm as u64,
        )
    }
    #[test]
    fn reference_and_resumed_child_use_same_spawn_wait_and_teardown() {
        let bytes = image();
        let reference = run(&bytes, None).unwrap();
        assert_eq!(reference.child_result, ProcessResult::Exited(42));
        let (tx, rx) = channel();
        let resumed = run(
            &bytes,
            Some(Box::new(move |i| {
                tx.send(i).unwrap();
                Completion::Rust
            })),
        )
        .unwrap();
        assert_eq!(reference, resumed);
        let steps: Vec<_> = rx.iter().collect();
        assert_eq!(
            steps.iter().map(|i| i.pc).collect::<Vec<_>>(),
            [0, 4, 8, reference.child_layout.trap_vaddr]
        );
        assert!(steps.iter().all(|i| i.process == steps[0].process));
        assert_eq!(steps[3].word, af_kernel_halt());
        assert!(steps[3].supervisor);
        assert_eq!(
            run(&bytes, Some(Box::new(|_| Completion::Cancel)))
                .unwrap()
                .child_result,
            ProcessResult::ProtectionFault
        );
        assert_eq!(
            run(
                &bytes,
                Some(Box::new(|_| Completion::Movi { rd: 1, value: 43 }))
            )
            .unwrap()
            .child_result,
            ProcessResult::ProtectionFault
        );
    }
    #[test]
    fn tickets_are_single_use_and_wrong_results_cannot_advance() {
        let (id, first) = start();
        let (other, foreign) = start();
        assert_eq!(first.status, ISSUE);
        assert_eq!(complete(other, first).status, 0);
        assert_eq!(complete(id, foreign).status, 0);
        assert_eq!(af_kernel_close(other), ok(0));
        assert_eq!(complete(other, foreign).status, 0);
        assert_eq!(af_kernel_word(id, 0), error(DENIED));
        for (pc, word, dest, val) in [
            (4, first.word, 1, 42),
            (0, 0, 1, 42),
            (0, first.word, 0, 42),
            (0, first.word, 1, 43),
        ] {
            assert_eq!(
                af_kernel_next(id, first.ticket, pc, word, dest, val).status,
                0
            );
        }
        let second = complete(id, first);
        assert_eq!(second.pc, 4);
        assert_eq!(complete(id, first).status, 0);
        let trap = complete(id, second);
        let halt = complete(id, trap);
        assert_eq!(halt.pc, first.vector);
        let result = complete(id, halt);
        assert_eq!((result.status, result.value), (EXIT, 42));
        assert_eq!(complete(id, halt).status, 0);
        assert_eq!(af_kernel_close(id), ok(0));
    }
}
