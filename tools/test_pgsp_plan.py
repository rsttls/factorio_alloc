import unittest
import zlib

from pgsp_plan import compile_plan, HEADER, REFERENCE, SURFACE
from pgsp_trace import SIGNATURE
from test_pgsp_project import profile
from test_pgsp_trace import trace


class PlanTest(unittest.TestCase):
    def setUp(self):
        self.data = profile((12, list(range(10))), (12, list(range(10))))
        self.rows = []
        for sample in (1, 2):
            self.rows.append((150, 0, SIGNATURE, 7, 1, sample, 0, 0))
            self.rows.extend((v, i, 0, 7, 1, sample, 0, 0) for i, v in enumerate([2, 3, 0, 1]))
            self.rows.extend((v, i, 1, 7, 1, sample, 1, 1) for i, v in enumerate([4, 1, 2]))
        self.rows.append((9, 0, 1, 256, 0, 2, 3, 1))

    def unpack(self, mode, layout=None):
        log = trace(self.data, self.rows)
        plan = compile_plan(self.data, log, layout, mode)
        magic, crc, n, hints, check = HEADER.unpack_from(plan)
        self.assertEqual((magic, crc, n), (b"PGH1", zlib.crc32(layout or self.data), 1))
        self.assertEqual(check, zlib.crc32(plan[HEADER.size:]))
        surface = SURFACE.unpack_from(plan, HEADER.size)
        self.assertEqual((surface[0], surface[8]), (hints, 150))
        refs = list(REFERENCE.iter_unpack(plan[HEADER.size + SURFACE.size:]))
        self.assertEqual(refs, sorted(refs))
        self.assertEqual(sorted(r[2] for r in refs), list(range(hints)))
        return [(e, s) for e, s, _ in sorted(refs, key=lambda x: x[2])]

    def test_interleave_and_filter(self):
        self.assertEqual(self.unpack("all"), [(0, 2), (1, 4), (0, 3), (1, 1), (0, 0), (1, 2), (0, 1)])
        self.assertEqual(self.unpack("residual"), [(0, 2), (1, 4), (1, 1), (0, 0)])
        self.assertEqual(self.unpack("children"), [(1, 4), (1, 1), (1, 2)])
        self.rows.pop(-2)
        self.assertEqual(self.unpack("children"), [(1, 4), (1, 1)])

    def test_layout_compatibility(self):
        layout = profile((12, list(range(10))), (12, [0, 2, 1, 3, 4, 5, 6, 7, 8, 9]))
        self.assertEqual(self.unpack("children", layout), [(1, 4), (1, 2), (1, 1)])
        with self.assertRaisesRegex(ValueError, "tiers"):
            self.unpack("all", profile((12, list(range(10))), (12, list(reversed(range(10))))))
        with self.assertRaisesRegex(ValueError, "metadata"):
            self.unpack("all", layout.replace(b"example", b"changed"))

    def test_unstable_surface(self):
        self.rows[8] = (42, 0, SIGNATURE, 7, 1, 2, 0, 0)
        self.assertIsNone(compile_plan(self.data, trace(self.data, self.rows)))
