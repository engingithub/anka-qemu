"""Differential K3 replay for the independent TCG board."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

FILES = Path(__file__).resolve().parents[2] / 'anka-cranelift/docs/evidence/k3'
DIGESTS = {
    'kernel.bin': '580a997815a2c95f4ee0b066aa9257c1fe83e9d6431b79439b1f6b9ffe2a4c20',
    'init.bin': 'f721e56d6373068f4bb06d43bbd2b28eb92d21051083f1b47d7b0072fe1ec80f',
    'reference.tsv': '192363ed58c8274edea31338f3e7d4721754d5687a04cb24fe744e9e28a49bf0',
    'cases.txt': '3687a6ac2b891308001300a747fd82b4e046378ce957868561b02da93c2a2ca1',
}


def pinned(name):
    data = (FILES / name).read_bytes()
    if hashlib.sha256(data).hexdigest() != DIGESTS[name]:
        raise SystemExit(f'K3 input changed: {name}')
    return data


def run(exe, row, kernel):
    mode, sys, length, r1, r5, used, revoke, payload, _ = row
    desc = [0, 1, 44, 0, 0, 392, 48, 1]
    if mode:
        i, v = [(0, 1), (1, 0), (2, 0), (3, 44), (4, 500),
                (5, 40), (6, 40), (6, 500), (7, 0)][mode - 1]
        desc[i] = v
    settings = dict(SUPERVISOR=kernel, VECTOR=408, CODE_SIZE=44, ENTRY=0,
                    R0=sys, R1=r1, R4=length, R5=r5, USED=used, REVOKE=revoke,
                    R8=payload, R9=0)
    settings.update({f'BOOT{i}': v for i, v in enumerate(desc)})
    env = {k: v for k, v in os.environ.items() if not k.startswith('ANKA_')}
    env.update({'ANKA_' + k: str(v) for k, v in settings.items()})
    return subprocess.run([exe, '-M', 'anka64-linked', '-cpu', 'anka64', '-accel',
                           'tcg', '-display', 'none', '-nodefaults', '-kernel',
                           FILES / 'init.bin'], env=env, text=True, timeout=10,
                          capture_output=True)


def replay(exe):
    rom, user = pinned('kernel.bin'), pinned('init.bin')
    cases = pinned('cases.txt').decode().splitlines()
    refs = pinned('reference.tsv').decode().splitlines()
    rows = {}
    if len(cases) != len(refs):
        raise SystemExit("K3 trace count mismatch")
    for case, ref in zip(cases, refs):
        name, *values = case.split()
        key, status, result, output, path = ref.split()
        rows[name] = row = list(map(int, values))
        p = run(exe, row, FILES / 'kernel.bin')
        lines = p.stdout.splitlines()
        pcs = list(map(int, path.split(',')))
        terminal = (f'EXIT 24 {len(pcs)} {result} {row[4]}' if status == '1'
                    else f'STOP {status}')
        steps = [line.split() for line in lines if line.startswith('STEP ')]
        other = [line for line in lines if not line.startswith('STEP ')]
        if (name != key or p.returncode or len(steps) != len(pcs) or
                other != ([] if output == '-' else ['UART ' + output]) + [terminal]):
            raise SystemExit(f'{name}: {terminal}, got {lines[-4:]} {p.stderr}')
        for i, (pc, step) in enumerate(zip(pcs, steps)):
            image, off = (rom, pc - 0x4000) if pc >= 0x4000 else (user, pc)
            word = int.from_bytes(image[off:off+4], 'little')
            if (int(step[1]) != pc or int(step[2], 16) != word or
                    (i+1 < len(pcs) and int(step[3]) != pcs[i+1])):
                raise SystemExit(f'{name} step {i}: expected {pc:x} {word:x}, got {step}')
        print('PASS K3', name, len(pcs), terminal, output)
    with tempfile.TemporaryDirectory() as tmp:
        image = Path(tmp) / 'mutant.bin'
        for off in (408, 1600):
            image.write_bytes(rom[:off] + bytes(4) + rom[off+4:])
            p = run(exe, rows['write8'], image)
            if (p.returncode != 1 or 'UART' in p.stdout or 'EXIT' in p.stdout or
                    f'FAULT pc={16384+off} ' not in p.stderr):
                raise SystemExit(f'K3 control at {off}: {p.stderr}')
            print('PASS K3 no output on invalid instruction at', hex(16384+off))
    for name in DIGESTS:
        pinned(name)
