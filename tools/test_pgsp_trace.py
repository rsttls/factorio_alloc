import unittest
import zlib

from pgsp_format import parse
from pgsp_trace import HEADER, SIGNATURE, VISIT, visits
from test_pgsp_project import profile


def trace(data, rows):
    payload = b"".join(VISIT.pack(*row) for row in rows)
    return HEADER.pack(b"PGT1", zlib.crc32(data), len(rows), zlib.crc32(payload)) + payload


class TraceTest(unittest.TestCase):
    def test_validate(self):
        data = profile((10, [2, 1, 0]))
        arenas = parse(data)
        rows = [(3, 0, SIGNATURE, 7, 1, 1, 0, 0), (1, 2, 0, 7, 1, 1, 1, 0),
                (2, 0, 0, 259, 0, 2, 4, 0)]
        log = trace(data, rows)
        self.assertEqual(list(visits(data, arenas, log)), rows)
        for invalid in [log[:7], log[:-1], log + b"x", trace(data + b"x", rows),
                        log[:-1] + b"x", trace(data, rows[::-1])]:
            with self.assertRaises(ValueError):
                list(visits(data, arenas, invalid))
        for i, bad in enumerate((5, 4000000, 1, 270, 0, 0, 6, 2)):
            row = list(rows[1])
            row[i] = bad
            with self.assertRaises(ValueError):
                list(visits(data, arenas, trace(data, [row])))
