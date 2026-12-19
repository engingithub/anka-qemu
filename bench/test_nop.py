import struct
import unittest

import nop


ISA = {1: "add", 50: "call", 56: "ret", 57: "trap", 62: "halt", 63: "nop"}


def image(*ops):
    return b"".join(struct.pack("<I", op << 26) for op in ops)


def run_trace(code, *offsets):
    nop.layout(code)
    records = [(1, 4096 + off, 1, 1, len(code), off, struct.unpack_from("<I", code, off)[0])
               if off is not None else (1, 8192, 2, 1, 4096, 0, 62 << 26)
               for off in offsets]
    return nop.trace(records, code, ISA)


class Attribution(unittest.TestCase):
    def test_compact_return_without_nops(self):
        counts, sites, hits = run_trace(image(50, 62, 56), 0, 8, 4)
        self.assertFalse(sites)
        self.assertEqual(counts["nop"], 0)
        self.assertEqual(hits, {0: 1, 4: 1, 8: 1})

    def test_explicit_nop_after_call(self):
        _, sites, _ = run_trace(image(50, 63, 62, 56), 0, 12, 4, 8)
        self.assertEqual(sites, {(4, "return"): 1})

    def test_trap_resume_and_fallthrough(self):
        _, sites, _ = run_trace(image(57, 63, 63, 62), 0, None, 4, 8, 12)
        self.assertEqual(sites, {(4, "trap-resume"): 1, (8, "fallthrough"): 1})

    def test_wrong_return_site_rejected(self):
        with self.assertRaisesRegex(ValueError, "arrival"):
            run_trace(image(50, 50, 56, 62), 0, 8, 12)

    def test_compact_layout(self):
        self.assertEqual(nop.layout(image(63, 1, 62)), (3, 1))
        for code in (b"", image(1)[:-1]):
            with self.assertRaisesRegex(ValueError, "32-bit"):
                nop.layout(code)

    def test_module_gap_is_not_code(self):
        data = bytearray(120)
        struct.pack_into("<8sQ16xQQ", data, 0, b"ANKAOM1\0", 4, 112, 4)
        data[112:116] = image(62)
        self.assertEqual(nop.module_code(data), image(62))
        for at in [8, 116]:
            bad = data.copy()
            bad[at] = 2
            with self.assertRaises(ValueError):
                nop.module_code(bad)

    def test_word_mismatch_and_external_nop_rejected(self):
        for size, word in [(4, 62), (4096, 63)]:
            with self.assertRaisesRegex(ValueError, "word|outside"):
                nop.trace([(1, 0, 1, 1, size, 0, word << 26)], image(1), ISA)

    def test_ccb_function_span(self):
        data = struct.pack("<QQQQ56x", 24, 5, 3, 12)
        self.assertEqual(nop.symbols(b"\nint foo(){}", data, 24)[12], ("foo", 2))
        with self.assertRaisesRegex(ValueError, "function"):
            nop.symbols(b"\nint 123(){}", data, 24)
