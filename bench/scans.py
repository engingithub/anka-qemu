"""P2.4 selection evidence only. No guest code or validation changes."""
from bisect import bisect_right
from collections import Counter
import csv
import shutil
import subprocess
import tempfile
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
import compare
import nop
import run


def unused_records(data):
    """Inspect the two known successful AOM fixtures, never admit an image."""
    nop.module_code(data)
    reloc, count = struct.unpack_from("<QQ", data, 96)
    header = reloc + 48 * count
    if data[header:header+8] != b"ANKATY1\0" or header+40 > len(data):
        raise ValueError("Missing ATY1 header")
    version, size, definitions, functions = struct.unpack_from("<4Q", data, header+8)
    first = header + 40
    if (header % 8 or version != 4 or size != len(data)-header or definitions
            or first + functions*560 != len(data)):
        raise ValueError("Expected aligned function-only ATY1 v4 fixtures")
    for base in range(first, len(data), 560):
        argc, = struct.unpack_from("<Q", data, base+72)
        if argc > 4:
            raise ValueError("Invalid function arity")
        for slot in range(argc+1, 5):
            yield base + 80 + slot*96


def zero_words(record):
    if len(record) != 96:
        raise ValueError("Expected one complete unused type record")
    return all(word == 0 for word, in struct.iter_unpack("<Q", record))


def checks(out):
    records = []
    for task in run.TASKS[:2]:
        data = (out/(task+".ref")).read_bytes()
        for offset in unused_records(data):
            record = data[offset:offset+96]
            if offset % 8 or any(record) or not zero_words(record):
                raise ValueError("Unexpected unused type record")
            for bit in range(96*8):
                bad = bytearray(record)
                bad[bit//8] ^= 1 << (bit%8)
                if zero_words(bad) != (not any(bad)):
                    raise ValueError("Byte and word predicates disagree")
            records.append(dict(task=task,offset=offset,single_bit_cases=768))
    if not records:
        raise ValueError("No unused records exercised")
    return records


def calls(folder):
    with (folder/"functions.csv").open() as f:
        symbols = {int(row["entry"],16):row["function"] for row in csv.DictReader(f)
                   if row["task"] == "link"}
    entries = sorted(symbols)
    totals, steps = Counter(), Counter()
    previous = active = None
    for *_, pc, word in nop.TRACE.iter_unpack((folder/"link.trace").read_bytes()):
        entry = entries[bisect_right(entries,pc)-1]
        if symbols[entry] == "rb":
            if pc == entry:
                if previous is None or previous[2] != 0x32 or active is not None:
                    raise ValueError("Unexpected rb entry")
                active = previous[:2]
                totals[active] += 1
            if active is None:
                raise ValueError("Missing rb entry")
            steps[active] += 1
        elif active is not None:
            if previous[2] != 0x38 or pc != active[1]+4:
                raise ValueError("Expected leaf rb return to caller")
            active = None
        previous = symbols[entry], pc, word >> 26
    if active or not totals:
        raise ValueError("Missing or incomplete rb calls")
    return [dict(caller=name, call_offset=hex(pc), calls=count, rb_steps=steps[name,pc])
            for (name,pc),count in totals.most_common()]


def rejection_checks(out, records):
    # Corrupt only private copies. A generic failure or guest fault is insufficient.
    with tempfile.TemporaryDirectory(dir=out) as temp:
        work = Path(temp)
        for name in ("ankald.bin", "compile-main.ref", "compile-transform.ref"):
            shutil.copyfile(out/name, work/name)
        command = [run.BIN/"reference", "link", "result"]
        subprocess.run(command, cwd=work, timeout=15, check=True)
        for suffix in ("", ".meta"):
            if (work/("result"+suffix)).read_bytes() != (out/("link.ref"+suffix)).read_bytes():
                raise RuntimeError("Control link changed")
        for record in records:
            path = work/(record["task"]+".ref")
            data = bytearray(path.read_bytes())
            for index in range(record["offset"], record["offset"]+96):
                data[index] ^= 128
                path.write_bytes(data)
                data[index] ^= 128
                proc = subprocess.run(command, cwd=work, timeout=15, capture_output=True)
                if not proc.returncode or b"guest ankald: LinkerRejected(2)" not in proc.stderr:
                    raise RuntimeError(f"Unexpected linker result at {index}: {proc.stderr[-300:]}")
            path.write_bytes(data)
            record["guest_rejections"] = 96


def main():
    compare.clean_env()
    compare.validate("compact")
    nop.OUT, nop.BIN = run.OUT, run.BIN
    nop.DIR = run.OUT/"nop"
    nop.SOURCE = nop.DIR/"anka/userspace/system/compiler"
    nop.capture()
    nop.report()
    compare.validate("compact")
    records = checks(run.OUT)
    rows = calls(nop.DIR)
    if sum(r["calls"] for r in rows if r["caller"]=="tvalid") != 96*len(records):
        raise ValueError("Revisit tvalid attribution for changed fixtures")
    rejection_checks(run.OUT, records)
    run.table("unused.csv", records)
    run.table("callers.csv", rows)
    print(rows[0], len(records), "unused records")


if __name__ == "__main__":
    main()
