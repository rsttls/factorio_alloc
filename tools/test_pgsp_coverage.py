import struct
import tempfile
import unittest
from pathlib import Path

from pgsp_coverage import coverage


def profile(path, *entries, build=b"test"):
    # Mirror the C layout independently, with one hot slot per arena.
    header = struct.pack("<IIII64s", 0x50475350, 2, len(entries), 0, build)
    table, maps = bytearray(), bytearray()
    for symbol, ranked, slots in entries:
        offset = 80 + 32 * len(entries) + len(maps)
        table.extend(struct.pack("<QIIIII4x", symbol, 64, len(slots), 1, ranked, offset))
        maps.extend(struct.pack(f"<{len(slots)}I", *slots))
    path.write_bytes(header + table + maps)
    return path


class CoverageTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.a, self.b, self.c = (Path(directory.name) / x for x in "abc")

    def test_compare_ordinals_across_reordered_arenas(self):
        profile(self.a, (1, 2, [0, 1, 2, 3]), (2, 1, [0]))
        profile(self.b, (2, 1, [0]), (1, 2, [2, 0, 1, 3]))
        profile(self.c, (1, 3, [0, 2, 1, 3]), (2, 1, [1, 0]), (3, 1, [0]))
        self.assertEqual(coverage(self.a, self.b, self.c),
                         dict(matched=1, later_arenas=3, active=3, later_active=5,
                              baseline_cold=1, candidate_cold=1, recovered=1, lost=1))

    def test_recovered_warm_slot_and_excluded_cold_slot(self):
        profile(self.a, (1, 1, [1, 0, 2]))
        profile(self.b, (1, 2, [1, 2, 0]))
        profile(self.c, (1, 2, [0, 2, 1]))
        result = coverage(self.a, self.b, self.c)
        self.assertEqual(result["baseline_cold"], 2)
        self.assertEqual(result["candidate_cold"], 0)
        self.assertEqual(result["recovered"], 2)
        self.assertEqual(result["lost"], 0)

    def test_incompatible_inputs(self):
        entry = (1, 1, [0])
        profile(self.a, entry)
        profile(self.b, entry)
        profile(self.c, entry, build=b"other")
        with self.assertRaisesRegex(ValueError, "build IDs"):
            coverage(self.a, self.b, self.c)
        profile(self.c, entry, entry)
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            coverage(self.a, self.b, self.c)
        profile(self.c, (2, 1, [0]))
        with self.assertRaisesRegex(ValueError, "no later-active"):
            coverage(self.a, self.b, self.c)
        self.c.write_bytes(self.c.read_bytes()[:-1])
        with self.assertRaisesRegex(ValueError, "offsets"):
            coverage(self.a, self.b, self.c)
        for slots in ([1, 1], [0, 2]):
            profile(self.c, (1, 1, slots))
            with self.assertRaisesRegex(ValueError, "permutation"):
                coverage(self.a, self.b, self.c)
