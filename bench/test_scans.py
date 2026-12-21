import struct
import unittest

from scans import unused_records, zero_words


class UnusedTypeSlots(unittest.TestCase):
    def fixture(self, argc):
        data = bytearray(112+40+560)
        struct.pack_into("<8sQ16xQQ", data, 0, b"ANKAOM1\0", 4, 112, 0)
        struct.pack_into("<QQ", data, 96, 112, 0)
        struct.pack_into("<8s4Q", data, 112, b"ANKATY1\0", 4, 600, 0, 1)
        struct.pack_into("<Q", data, 152+72, argc)
        return data

    def test_active_records_excluded(self):
        self.assertEqual(list(unused_records(self.fixture(0))), [328, 424, 520, 616])
        self.assertEqual(list(unused_records(self.fixture(3))), [616])
        self.assertFalse(list(unused_records(self.fixture(4))))

    def test_invalid_arity_or_extent(self):
        for data in (self.fixture(5), self.fixture(0)[:-1]):
            with self.assertRaises(ValueError):
                list(unused_records(data))

    def test_word_predicate_rejects_each_lane(self):
        self.assertTrue(zero_words(bytes(96)))
        for byte in range(96):
            record = bytearray(96)
            record[byte] = 128
            self.assertFalse(zero_words(record))
        for n in (95, 97):
            with self.assertRaises(ValueError):
                zero_words(bytes(n))
