import struct
import unittest

import nop


ISA = {1: "add", 50: "call", 56: "ret", 57: "trap", 62: "halt", 63: "nop"}


def image(*ops):
    return b"".join(struct.pack("<II", op << 26, 63 << 26) for op in ops)


def run_trace(code, *offsets):
    nop.layout(code)
    records = [(1, 4096 + off, 1, 1, len(code), off, struct.unpack_from("<I", code, off)[0])
               if off is not None else (1, 8192, 2, 1, 4096, 0, 62 << 26)
               for off in offsets]
    return nop.trace(records, code, ISA)


class Attribution(unittest.TestCase):
    def test_return_lands_on_call_padding(self):
        _, sites, slots = run_trace(image(50, 62, 56), 0, 16, 4, 8)
        self.assertEqual(sites, {(4, "call", "return"): 1})
        self.assertEqual(slots["ret"], 1)

    def test_trap_resume_and_fallthrough(self):
        _, sites, _ = run_trace(image(57, 1, 62), 0, None, 4, 8, 12, 16)
        self.assertEqual(sites, {(4, "trap", "trap-resume"): 1, (12, "add", "fallthrough"): 1})

    def test_wrong_return_site_rejected(self):
        with self.assertRaisesRegex(ValueError, "arrival"):
            run_trace(image(50, 50, 56), 0, 16, 12)

    def test_unknown_layout_rejected(self):
        for code in (image(63), image(1)[:-1], bytes(8)):
            with self.assertRaisesRegex(ValueError, "slots|layout"):
                nop.layout(code)

    def test_word_mismatch_and_external_nop_rejected(self):
        for size, word in [(8, 62), (4096, 63)]:
            with self.assertRaisesRegex(ValueError, "word|outside"):
                nop.trace([(1, 0, 1, 1, size, 0, word << 26)], image(1), ISA)

    def test_ccb_function_span(self):
        data = struct.pack("<QQQQ56x", 24, 5, 3, 16)
        self.assertEqual(nop.symbols(b"\nint foo(){}", data, 24)[16], ("foo", 2))
        with self.assertRaisesRegex(ValueError, "function"):
            nop.symbols(b"\nint 123(){}", data, 24)
