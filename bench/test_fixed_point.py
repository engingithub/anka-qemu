"""Exercise C03.15 acceptance checks without a compiler bootstrap."""
from pathlib import Path
import json
import tempfile
import unittest
from unittest.mock import patch

import fixed_point as fp


class Acceptance(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / "tools").mkdir()
        for name in ("seed", "linker"):
            (self.root / "tools" / name).write_bytes(name.encode())
        source = patch.object(fp, "provenance", return_value="original")
        self.addCleanup(source.stop)
        self.source = source.start()
        (self.root / "inputs.json").write_text(json.dumps(fp.identities(self.root)))

    def test_profile_identity(self):
        config = self.root / "board.conf"
        config.write_text("version=1\nstage_steps=100\n")
        with patch.dict(fp.os.environ, ANKA_QEMU_CONFIG=str(config)):
            (self.root / "inputs.json").write_text(json.dumps(fp.identities(self.root)))
            fp.check_inputs(self.root)
            config.write_text("version=1\nstage_steps=200\n")
            with self.assertRaisesRegex(ValueError, "profiles"):
                fp.check_inputs(self.root)
        with self.assertRaisesRegex(ValueError, "profiles"):
            fp.check_inputs(self.root)

    def test_source_and_seed(self):
        fp.check_inputs(self.root)
        self.source.return_value = "changed"
        with self.assertRaisesRegex(ValueError, "anka"):
            fp.check_inputs(self.root)
        self.source.return_value = "original"
        (self.root / "tools/seed").write_bytes(b"other compiler")
        with self.assertRaisesRegex(ValueError, "seed"):
            fp.check_inputs(self.root)

    def test_each_stage_required(self):
        lines = [f"POINT {stage} 8 1 2 5 2 0 1024" for stage in fp.FULL]
        lines.append(f"Anka64 KERNEL EXIT code=0 steps={2*len(fp.FULL)} tcg={len(fp.FULL)}")
        fp.check_log("\n".join(lines), fp.FULL)
        for i, name in enumerate(fp.FULL):
            with self.subTest(name=name), self.assertRaises(ValueError):
                fp.check_log("\n".join(lines[:i] + lines[i+1:]), fp.FULL)
        with self.assertRaises(ValueError):
            fp.check_log("\n".join(lines), fp.FULL, strict=True)
        lines[0], lines[1] = lines[1], lines[0]
        with self.assertRaises(ValueError):
            fp.check_log("\n".join(lines), fp.FULL)

    def test_no_silent_fallback(self):
        row = "POINT seed 3 1 0 2 3 0 1024\nAnka64 KERNEL EXIT code=0 steps=3 tcg=1"
        fp.check_log(row, ["seed"], strict=True)
        for invalid in (row.replace("tcg=1", "tcg=0"), row.replace("steps=3", "steps=0"),
                        row.replace("code=0", "code=1"), row + "\n" + row):
            with self.assertRaises(ValueError):
                fp.check_log(invalid, ["seed"])

    def test_exact_bytes_and_geometry(self):
        a, b = self.root / "ref", self.root / "candidate"
        a.mkdir()
        b.mkdir()
        for name in fp.ARTIFACTS:
            (a / name).write_bytes(b"abc")
            (b / name).write_bytes(b"abc")
        fp.compare(a, b, fp.ARTIFACTS)
        for name in fp.ARTIFACTS:
            for mutation in (b"", b"ab", b"abd", b"abcd"):
                (b / name).write_bytes(mutation)
                with self.subTest(name=name), self.assertRaises(ValueError):
                    fp.compare(a, b, fp.ARTIFACTS)
            (b / name).write_bytes(b"abc")


if __name__ == "__main__":
    unittest.main()
