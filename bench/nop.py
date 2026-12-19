"""P2.2. Attribute compact instructions and remaining NOPs to CC_B functions."""
from collections import Counter
from bisect import bisect_right
import csv
import json
import os
import re
import shutil
import struct
import subprocess
import sys

sys.dont_write_bytecode = True
from prepare import HERE, OUT, ROOT, snapshot, replace, build
from run import TASKS, BIN, provenance, sha

DIR = OUT / "nop"
TOOLS = {"stage3": "ankacc2_stage3.c", "ankald": "ankald.c"}
SOURCE = DIR / "anka/userspace/system/compiler"
TRACE = struct.Struct("<6QI")


def instrument():
    src = snapshot("nop")
    shutil.copyfile(HERE / "nop_trace.rs", src / "observe.rs")
    with (src / "mod.rs").open("a") as f:
        f.write("\npub mod observe;\n")
    anchor = "fn execute_fetched(&mut self, fabric: &mut Fabric, word: u32) -> StepResult {"
    replace(src / "core.rs", anchor, anchor + "\n        super::observe::instruction(self, fabric, word);")
    anchor = "let raw_lit_pos = read_ws((WS_LIT_POS - LAYOUT_WS) as u64);"
    replace(src / "dev_compiler.rs", anchor, anchor + """
    for (tool, file) in [("stage3", "ankacc2_stage3.c"), ("ankald", "ankald.c")] {
        if std::env::var_os("NOP_SYMBOLS").is_none() ||
            std::fs::read(format!("anka/userspace/system/compiler/{file}")).unwrap() != source {
            continue;
        }
        assert!(function_count <= tables.functions());
        let mut data = out_pos.to_le_bytes().to_vec();
        data.extend(kernel.fabric.read_physical(table_phys + TABLE_HEADER, function_count * 80));
        std::fs::write(format!("anka/{tool}.symbols"), data).unwrap();
    }""")
    build("nop")


def execute(*args, **env):
    inherited = {k: v for k, v in os.environ.items() if k not in ("NOP_TRACE", "NOP_SYMBOLS")}
    with (DIR / (args[0] + ".log")).open("w") as log:
        subprocess.run([BIN / "nop", *args], cwd=DIR, check=True, timeout=300,
                       stdout=log, stderr=subprocess.STDOUT, env=dict(inherited, **env))


def capture():
    instrument()
    execute("bootstrap", DIR / "anka", NOP_SYMBOLS="1")
    for tool in TOOLS:
        compare(tool + ".bin")
    for task in TASKS:
        execute(task, task + ".ref", NOP_TRACE=task + ".trace")
        compare(task + ".ref")
        compare(task + ".ref.meta")


def compare(name):
    if sha(OUT / name) != sha(DIR / name):
        raise ValueError(f"Different P2 artifact {name}")


def layout(code):
    if not code or len(code) % 4:
        raise ValueError("Expected complete 32-bit instructions")
    return len(code) // 4, sum(w >> 26 == 63 for w, in struct.iter_unpack("<I", code))


def module_code(data):
    if data[:8] != b"ANKAOM1\0" or len(data) < 112 or struct.unpack_from("<Q", data, 8)[0] != 4:
        raise ValueError("Expected TC143 AOM v4")
    start, size = struct.unpack_from("<QQ", data, 32)
    end = start + size
    aligned = (end + 7) & ~7
    if start != 112 or size % 4 or aligned > len(data) or any(data[end:aligned]):
        raise ValueError("Invalid AOM code range or alignment gap")
    return data[start:end]


def symbols(source, data, size):
    # CC_B addfunc records source byte span and byte entry in 80-byte rows.
    if struct.unpack_from("<Q", data)[0] != size:
        raise ValueError("Tool contains data beyond the recorded code extent")
    result = {0: ("<startup>", 0)}
    for start, length, entry in struct.iter_unpack("<QQQ56x", data[8:]):
        name = source[start:start+length]
        if not (len(name) == length and re.fullmatch(rb"[A-Za-z_]\w*", name)
                and source[start+length:].lstrip().startswith(b"(")
                and max(result) < entry < size and entry % 4 == 0):
            raise ValueError(f"Bad CC_B function record {start}, {length}, {entry}")
        result[entry] = (name.decode("ascii"), source.count(b"\n", 0, start) + 1)
    if len(result) == 1:
        raise ValueError("Empty CC_B function table")
    return result


def trace(records, code, isa):
    counts, sites, hits = Counter(), Counter(), Counter()
    mapping = prev = None
    interrupted = False
    returns = []
    for ctx, pc, obj, gen, size, offset, word in records:
        op = isa[word >> 26]
        counts[op] += 1
        if size != len(code):
            if op == "nop":
                raise ValueError("Unattributed NOP outside tool image")
            interrupted = True
            continue
        key = ctx, obj, gen, pc - offset
        if mapping is None:
            mapping = key
        if (key != mapping or offset % 4 or offset + 4 > size or
                struct.unpack_from("<I", code, offset)[0] != word):
            raise ValueError(f"Unexpected tool mapping or word at {offset:#x}")
        hits[offset] += 1
        if prev and prev[1] == "ret":
            if not returns or returns.pop() != offset:
                raise ValueError(f"Wrong return arrival at {offset:#x}")
            edge = "return"
        elif prev == (offset-4, "trap") and interrupted:
            edge = "trap-resume"
        elif prev and prev[0] + 4 == offset and not interrupted:
            edge = "fallthrough"
        else:
            edge = "entry-or-transfer"
        if op == "call":
            returns.append(offset + 4)
        if op == "nop":
            sites[offset, edge] += 1
        prev, interrupted = (offset, op), False
    if returns or not hits or prev[1] == "ret":
        raise ValueError("Incomplete tool execution")
    return counts, sites, hits


def report():
    with (ROOT / "baseline.tsv").open() as f:
        isa = {int(r["opcode"], 16): r["name"] for r in csv.DictReader(f, delimiter="\t")}
    with (OUT / "instructions.csv").open() as f:
        baseline = list(csv.DictReader(f))
    tables = {"sites": [], "functions": [], "summary": []}
    for task in TASKS:
        tool = "ankald" if task == "link" else "stage3"
        code = (DIR / (tool + ".bin")).read_bytes()
        words, static = layout(code)
        source = (SOURCE / TOOLS[tool]).read_bytes()
        sym = symbols(source, (DIR / f"anka/{tool}.symbols").read_bytes(), len(code))
        entries = list(sym)
        counts, sites, hits = trace(TRACE.iter_unpack((DIR / (task+".trace")).read_bytes()), code, isa)
        if counts != Counter({r["opcode"]: int(r["count"]) for r in baseline if r["task"] == task}):
            raise ValueError(f"P2 opcode counts differ for {task}")
        functions, nops = Counter(), Counter()
        for offset, count in hits.items():
            functions[entries[bisect_right(entries, offset)-1]] += count
        for (offset, edge), count in sites.most_common():
            entry = entries[bisect_right(entries, offset)-1]
            name, line = sym[entry]
            nops[entry] += count
            tables["sites"].append(dict(task=task, tool=tool, offset=hex(offset), function=name,
                                        definition_line=line, arrival=edge, hits=count))
        for entry, count in functions.most_common():
            name, line = sym[entry]
            tables["functions"].append(dict(task=task, tool=tool, entry=hex(entry), function=name,
                                            definition_line=line, steps=count, nops=nops[entry]))
        artifact = (DIR / (task+".ref")).read_bytes()
        if task == "link":
            size = json.loads((DIR / "link.ref.meta").read_text())[1]
            if not 0 < size <= len(artifact):
                raise ValueError("Invalid linked code size")
            output = artifact[:size]
        else:
            output = module_code(artifact)
        output_words, output_nops = layout(output)
        row = dict(task=task, tool=tool, static_words=words, static_nops=static, symbols=len(sym)-1,
                   steps=sum(counts.values()), other_steps=sum(counts.values())-sum(hits.values()),
                   nops=counts["nop"], unique_sites=len({s[0] for s in sites}),
                   output_words=output_words, output_nops=output_nops)
        tables["summary"].append(row)
        print(row)
    for key, rows in tables.items():
        with (DIR / (key+".csv")).open("w", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0]) if rows else
                                    ["task","tool","offset","function","definition_line","arrival","hits"])
            writer.writeheader()
            writer.writerows(rows)


def check_inputs():
    if not (OUT / "run.json").exists():
        raise SystemExit("Run python3 -B bench/run.py --rust-only first")
    info = json.loads((OUT / "run.json").read_text())
    if provenance() != info["anka_digest"] or any(
        sha((HERE if name.endswith(".c") else OUT) / name) != digest
        for name, digest in info["sha256"].items()
    ):
        raise SystemExit("Inputs changed. Refresh P2 with python3 -B bench/run.py --rust-only")


if __name__ == "__main__":
    check_inputs()
    capture()
    check_inputs()
    report()
