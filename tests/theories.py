"""Run Anka's existing Fabric contracts without changing either source tree."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

anka = Path(sys.argv[1])
root = Path(os.environ.get("KLEIS_ROOT", anka.parent / "kleis")).expanduser().resolve()
cli = os.environ.get("KLEIS_BIN") or shutil.which("kleis") or "~/.cargo/bin/kleis"
cli = os.path.expanduser(cli)
if not (root / "stdlib/prelude.kleis").is_file():
    sys.exit("Set KLEIS_ROOT to a Kleis checkout containing stdlib/prelude.kleis")

suites = {
    "anka110_interactive_console": 92,
    "anka110_interactive_console_false_witnesses": 92,
    "anka108_application_run": 29,
    "anka108_application_run_false_witnesses": 19,
    "anka108_typed_input": 116,
    "anka108_typed_input_false_witnesses": 88,
    "anka108_typed_syscall_io": 113,
    "anka108_typed_syscall_io_false_witnesses": 86,
    "anka110_static_storage": 31,
    "anka110_static_storage_false_witnesses": 31,
    "anka110_union_access": 28,
    "anka110_union_access_false_witnesses": 28,
    "anka110_union_copy": 25,
    "anka110_union_copy_false_witnesses": 25,
    "anka110_union_layout": 25,
    "anka110_union_layout_false_witnesses": 25,
    "anka110_union_locale_resources": 21,
    "anka110_union_locale_resources_false_witnesses": 21,
    "anka110_locale_handles": 24,
    "anka110_locale_handles_false_witnesses": 24,
    "anka110_locale_selection": 29,
    "anka110_locale_selection_false_witnesses": 29,

    "anka107_pointer_events": 30,
    "anka107_pointer_events_false_witnesses": 30,
    "anka_interrupts": 48,
    "anka_block_device": 66,
    "anka110_checked_addressing": 67,
    "anka110_checked_addressing_false_witnesses": 67,
    "anka107_pointer_encoding": 49,
    "anka107_pointer_encoding_false_witnesses": 49,
    "anka107_pointer_frames": 56,
    "anka107_pointer_frames_false_witnesses": 56,
    "anka110_cpu_division": 127,
    "anka110_cpu_division_false_witnesses": 127,
    "anka64_state_invariants": 35,
    "anka64_memory_model": 13,
    "anka107_byte_transactions": 41,
    "anka107_byte_transactions_false_witnesses": 36,
}
with tempfile.TemporaryDirectory(dir=Path.cwd()) as temp:
    # Some Kleis versions resolve stdlib imports against the process directory.
    (Path(temp) / "stdlib").symlink_to(root / "stdlib", target_is_directory=True)
    for name, minimum in suites.items():
        source = anka / "theories" / (name + ".kleis")
        negative = name.endswith("_false_witnesses")
        titles = re.findall(r'^\s*example\s+"([^"]+)"', source.read_text(), re.M)
        run = subprocess.run(
            [cli, "test", str(source)], cwd=temp,
            env=dict(os.environ, KLEIS_ROOT=str(root)),
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        log = Path(name + ".log")
        log.write_text(run.stdout)
        passed = re.findall(r"^✅ (.+)$", run.stdout, re.M)
        failed = re.findall(r"^❌ (.+)$", run.stdout, re.M)
        disproved = re.findall(r"^❌ (.+)\n\s*Assertion disproved by Z3\.", run.stdout, re.M)
        mixed = {"anka_interrupts": 2, "anka_block_device": 3}.get(name, 0)
        if mixed:
            positive, witnesses = titles[:-mixed], titles[-mixed:]
            summary = f"{len(positive)}/{len(titles)} examples passed ({mixed} failed)"
            valid = (run.returncode == 1 and passed == positive
                     and all(t.startswith(f"FALSE-{i}:") for i, t in enumerate(witnesses, 1))
                     and disproved == witnesses and failed == witnesses + [summary])
        elif negative:
            summary = f"0/{len(titles)} examples passed ({len(titles)} failed)"
            valid = (run.returncode == 1 and not passed and disproved == titles
                     and failed == titles + [summary])
        else:
            valid = (run.returncode == 0 and not failed
                     and passed == titles + [f"{len(titles)} examples passed"])
        if not valid or len(titles) < minimum:
            sys.exit(f"{name}: unexpected outcome, see {log.resolve()}")
        print(f"{name}: {len(titles)-len(disproved)} passed, {len(disproved)} explicitly disproved")
