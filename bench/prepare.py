"""Generate isolated build inputs. Only files below anka-qemu/build/perf-compact are patched."""
from pathlib import Path
import json
import os
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
OUT = ROOT / "build/perf-compact"
ANKA = Path(os.environ.get("ANKA_SRC", ROOT.parent / "anka")).expanduser().resolve()


def replace(path, anchor, new):
    text = path.read_text()
    if text.count(anchor) != 1:
        raise RuntimeError(f"Review changed instrumentation site in {path.name}: {anchor}")
    path.write_text(text.replace(anchor, new))


def snapshot(name):
    dst = OUT / name / "anka"
    # Fresh copies, never patch symlinks, hard links, or the upstream worktree.
    if dst.exists():
        shutil.rmtree(dst)
    dst.mkdir(parents=True)
    for file in ["Cargo.toml", "LICENSE"]:
        shutil.copyfile(ANKA / file, dst / file)
    for folder in ["src","userspace","config","scripts","theories"]:
        shutil.copytree(ANKA / folder, dst / folder,
                        ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    return dst / "src/anka64"


def instrument():
    a = snapshot("profile")
    shutil.copyfile(HERE / "observe.rs", a / "observe.rs")
    with (a / "mod.rs").open("a") as f:
        f.write("\npub mod observe;\n")
    anchor = "fn execute_fetched(&mut self, fabric: &mut Fabric, word: u32) -> StepResult {"
    replace(a / "core.rs", anchor, anchor+"\n        super::observe::instruction((word >> 26) as u8);")
    path = a / "fabric.rs"
    anchor = "let id = TransactionId(self.next_tx_id);"
    replace(path, anchor, "super::observe::submission();\n        "+anchor)
    for fn in ["execute_read","execute_cpu_read","execute_write","execute_atomic_xchg"]:
        text = path.read_text()
        at = text.index("fn "+fn+"(")
        opening = text[at:text.index("{", at)+1]
        replace(path, opening, opening+"\n        let _perf = super::observe::transaction(&request);")


def build(name, *, main="main.rs", locked=False):
    out = OUT / name
    out.mkdir(exist_ok=True)
    src = ANKA if name=="reference" else out / "anka"
    manifest = f'''[workspace]
[package]
name="anka-perf-{name}"
version="0.1.0"
edition="2024"
[features]
observe=[]
diagnostics=[]
[dependencies]
anka={{path={json.dumps(str(src))},features=["qemu-kernel"]}}
'''
    if name=="relay":
        manifest += '''[lib]
name="perf_bridge"
path="bridge/lib.rs"
crate-type=["staticlib","rlib"]
[[bin]]
name="handoff"
path="handoff.rs"
'''
    else:
        manifest += f'''[[bin]]
name="{name}"
path="../../../bench/{main}"
'''
    (out / "Cargo.toml").write_text(manifest)
    command = ["cargo","build","--release","--offline","--manifest-path",str(out/"Cargo.toml")]
    if locked:
        lock = (ROOT / "bridge/Cargo.lock").read_text()
        (out / "Cargo.lock").write_text(lock.replace("anka-qemu-export", f"anka-perf-{name}"))
        command.append("--locked")
    if name in ("profile", "nop"):
        command.extend(["--features","observe"])
    log = out/"build.log"
    with log.open("w") as f:
        result = subprocess.run(command,cwd=OUT,env=dict(os.environ,CARGO_TARGET_DIR=str(OUT/"target")),
                                stdout=f,stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f"Cargo failed, see {log}")


def relay(*, source="relay.rs", workload="work.rs"):
    a = snapshot("relay")
    shutil.copyfile(HERE/source, a/"relay.rs")
    with (a/"mod.rs").open("a") as f:
        f.write("\npub mod relay;\n")
    anchor = "// 3. Execute (semantic dispatch)"
    replace(a/"core.rs",anchor,'''// The normal Rust execution path retains traps, memory and non-MOVI instructions.
        let perf_value = match super::relay::issue(self,fabric,word) {
            super::core::dispatch::Completion::Rust => {
                assert_ne!(insn.desc.semantics, Sem::Movi);
                None
            }
            super::core::dispatch::Completion::Movi{rd,value} => {
                assert_eq!(insn.desc.semantics, Sem::Movi);
                assert_eq!((rd,value),(insn.rd,insn.imm as u64));
                Some(value)
            }
            super::core::dispatch::Completion::Cancel => panic!("cancelled benchmark"),
        };
        '''+anchor)
    replace(a/"core.rs","Sem::Movi => { self.write_register(insn.rd as usize, insn.imm as u64); }",
            "Sem::Movi => { self.write_register(insn.rd as usize, perf_value.unwrap()); }")
    anchor="_ => self.processes[idx].core.step(&mut self.fabric),"
    replace(a/"os.rs",anchor,"""_ => {
                    super::relay::scheduled(ProcessKey{slot:idx,generation:self.processes[idx].generation});
                    self.processes[idx].core.step(&mut self.fabric)
                },""")
    b=OUT/"relay/bridge"
    shutil.copytree(ROOT/"bridge/src",b,dirs_exist_ok=True)
    replace(b/"frames.rs", '"../../src/vector.rs"',json.dumps(str(ROOT/"src/vector.rs")))
    replace(b/"lib.rs","mod kernel;", "pub mod kernel;")
    # The guest compiler and linker have a different report type than an application.
    kernel=b/"kernel.rs"
    replace(kernel,"enum Event {","enum Event {\n    ToolDone,")
    replace(kernel,"let report = if linked {",'''if linked {
                    let board = limits::policy().unwrap().board;
                    anka::anka64::relay::start(resume, board.mirror_bytes, board.stage_steps);
                    work::run(&std::env::var("PERF_TASK").unwrap(), &std::env::var("PERF_OUTPUT").unwrap());
                    let _ = tx.send(Event::ToolDone);
                    return;
                }
                let report = if linked {''')
    replace(kernel,'''let report = if linked {
                    application(&bytes, input.as_deref(), resume)
                } else {
                    run(&bytes, Some(resume))
                };''','''let report = run(&bytes,Some(resume));''')
    replace(kernel,'Event::Done(Ok(report)) => {','''Event::ToolDone => Some(Dispatch{status:EXIT,..Default::default()}),
            Event::Done(Ok(report)) => {''')
    (OUT/"relay/handoff.rs").write_text('fn main(){perf_bridge::kernel::handoff::run();}\n')
    with kernel.open("a") as f:
        f.write(f'\n#[path={json.dumps(str(HERE/"handoff.rs"))}] pub mod handoff;\n')
        f.write(f'\n#[path={json.dumps(str(HERE/workload))}] mod work;\n')


def qemu():
    # Relink a private executable with the board and translator rebuilt from the
    # current Ninja commands. Leave normal QEMU objects, limits and ABI intact.
    cwd=ROOT/"build/qemu-out"
    ninja=ROOT/"build/venv/bin/ninja"
    commands=subprocess.check_output([str(ninja) if ninja.exists() else "ninja",
        "-t","commands","qemu-system-anka64"],cwd=cwd,text=True).splitlines()
    import shlex
    link=next(shlex.split(c) for c in commands if " -o qemu-system-anka64-unsigned " in c or " -o qemu-system-anka64 " in c)
    exe=OUT/"qemu-system-anka64-perf"
    link[link.index("-o")+1]=str(exe)
    archive,=[arg for arg in link if arg.endswith("/libanka_fabric.a")]
    link[link.index(archive)]=str(OUT/"target/release/libperf_bridge.a")
    for source in ["hw/anka64/test.c","target/anka64/translate.c"]:
        cmd,=[shlex.split(c) for c in commands if c.endswith("/"+source) and " -c " in c]
        src=(cwd/cmd[-1]).resolve()
        if src.read_bytes()!=(ROOT/"qemu/overlay"/source).read_bytes():
            raise RuntimeError("Stale QEMU overlay. Run ./build.sh first.")
        copy=OUT/src.name
        shutil.copyfile(src,copy)
        if source.endswith("test.c"):
            replace(copy,"d.pc != d.vector + 16","d.pc >= d.value")
            replace(copy,"bytes + code_pages + 16, d.word","bytes + d.pc, d.word")
            replace(copy,"limits.kernel_steps","limits.tool_steps")
        obj=cmd[cmd.index("-o")+1]
        new=str(copy)+".o"
        link[link.index(obj)]=new
        cmd[-1]=str(copy)
        for flag,value in [("-o",new),("-MQ",new),("-MF",new+".d")]:
            if flag in cmd:
                cmd[cmd.index(flag)+1]=value
        subprocess.run(cmd+["-I"+str(src.parent)],cwd=cwd,check=True)
    subprocess.run(link,cwd=cwd,check=True)


PROFILE_KEYS = ("ANKA_APPLICATION_RUN_CONFIG", "ANKA_QEMU_CONFIG", "ANKA_COMPILER_RUN_CONFIG",
                "ANKA_COMPILER_MEMORY_CONFIG")


def clean_environment(prefixes):
    """Keep operator profiles across cwd changes, discard instrumentation overrides."""
    for key in list(os.environ):
        if key in PROFILE_KEYS:
            if not os.environ[key]:
                raise ValueError(f"{key} needs a file")
            os.environ[key] = str(Path(os.environ[key]).resolve(strict=True))
        elif key.startswith(prefixes):
            del os.environ[key]
