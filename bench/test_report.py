"""Exercise benchmark failure paths without invoking Cargo or QEMU."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import run


class Gates(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        out = patch.object(run, "OUT", self.root)
        out.start()
        self.addCleanup(out.stop)
        self.file = self.root / "compile-main.profile.0.tsv"
        self.good = ("op\tmovi\t2\nfabric\tfetch\t2\t8\t1\t40\n"
                     "fabric\tread\t1\t8\t1\t50\nsubmit\ttotal\t3\n")
        self.file.write_text(self.good)

    def test_fetch_must_cover_execution(self):
        self.file.write_text(self.good.replace("movi\t2", "movi\t1"))
        with self.assertRaisesRegex(RuntimeError, "coverage"):
            run.profile("compile-main", 0)

    def test_unobserved_transactions_rejected(self):
        self.file.write_text(self.good.replace("total\t3", "total\t4"))
        with self.assertRaisesRegex(RuntimeError, "coverage"):
            run.profile("compile-main", 0)

    def test_tcg_count_must_match_movi_frequency(self):
        with self.assertRaisesRegex(RuntimeError, "dispatch count"):
            run.report([dict(task="compile-main", steps=2, movi=1)], ["qemu"], 1)

    def test_artifact_and_metadata_differences_rejected(self):
        for suffix in ("", ".meta"):
            for name in ("ref", "reference.1"):
                for ext in ("", ".meta"):
                    (self.root / ("compile-main." + name + ext)).write_bytes(b"same")
            (self.root / ("compile-main.reference.1" + suffix)).write_bytes(b"different")
            with patch.object(run, "invoke", return_value=0):
                with self.assertRaisesRegex(RuntimeError, "differs"):
                    run.measure("compile-main", "reference", 1)


if __name__ == "__main__":
    unittest.main()
