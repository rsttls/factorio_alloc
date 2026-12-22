"""Small deterministic tests for the standalone v2 profile transformer."""

import random
import struct
import unittest

from pgsp_format import ENTRY, HEADER, parse
from pgsp_project import project


def profile(*streams):
    data = bytearray(HEADER.pack(0x50475350, 2, len(streams), 0, b"example"))
    offset = len(data) + len(streams) * ENTRY.size
    maps = bytearray()
    for k, (count, order) in enumerate(streams):
        ranked = len(order)
        keep = set(order)
        perm = order + [i for i in range(count) if i not in keep]
        slots = [0] * count
        for slot, i in enumerate(perm):
            slots[i] = slot
        data.extend(ENTRY.pack(1+k, 16*(k+1), count, ranked//2, ranked, offset+len(maps)))
        maps.extend(struct.pack(f"<{count}I", *slots))
    return bytes(data + maps)


def sample(delta=11, shuffle=True):
    # Both active and unobserved objects appear in the source traversal.
    order = list(range(32, 1740))
    if shuffle:
        random.Random(12).shuffle(order)
    observed = [i+delta for i in order[::2]]
    return (1800, order), (1800+delta, observed)


class TestProject(unittest.TestCase):
    def test_exact_projection(self):
        for delta in (-11, 0, 11):
            a, b = sample(delta)
            data = profile(a, b)
            out, reports = project(data)
            self.assertEqual(len(reports), 1)
            self.assertEqual(out, project(data)[0])
            self.assertEqual((out, []), project(out))
            before, after = parse(data)[1], parse(out)[1]
            self.assertEqual(data[:before.offset], out[:before.offset])
            self.assertEqual(len(data), len(out))
            selected = [i+delta for i in a[1][1::2]]
            self.assertEqual(sorted(before.slots[i] for i in selected),
                             [after.slots[i] for i in selected])
            for i in set(range(b[0])) - set(selected):
                self.assertEqual(before.slots[i], after.slots[i])

    def test_local_offsets_and_unobserved_gap(self):
        order = list(range(4096))
        random.Random(37).shuffle(order)
        observed = [j for i in order for j in [i + (7 if i < 2048 else 15)]
                    if 24 <= j % 1024 < 1000 and j % 2 == 0 and j // 1024 != 1]
        data = profile((4096, order), (4111, observed))
        self.assertEqual(project(data, False), (data, []))
        out, reports = project(data)
        self.assertIn("offsets=[7, 15]", reports[0])
        before, after = parse(data)[1], parse(out)[1]
        cold = [j for i in order for j in [i + (7 if i < 2048 else 15)]
                if 24 < j % 1024 < 998 and j % 2 and j // 1024 != 1]
        self.assertEqual(sorted(before.slots[i] for i in cold), [after.slots[i] for i in cold])
        for j in set(range(4111)) - set(cold):
            self.assertEqual(before.slots[j], after.slots[j])

    def test_local_fit_spans_entire_shorter_destination(self):
        order = list(range(1056))
        random.Random(8).shuffle(order)
        observed = [i for i in order if (i < 1022 and i % 2 == 0) or i == 1023]
        data = profile((1056, order), (1024, observed))
        out, reports = project(data)
        self.assertIn("offsets=[0]", reports[0])
        self.assertEqual(list(parse(out)[1].order), observed)
        self.assertEqual(len(data), len(out))

    def test_reject_held_out_disagreement(self):
        from pgsp_project import local_offset
        order = list(range(1024))
        random.Random(37).shuffle(order)
        src = parse(profile((1024, order)))[0]
        self.assertEqual(local_offset(src, order), 0)
        for i in range(0, 1024, 8):
            order[i], order[i + 1] = order[i + 1], order[i]
        self.assertIsNone(local_offset(src, order))

    def test_no_guessing(self):
        a, b = sample()
        for data in (profile(), profile(a), profile(a, b, a),
                     profile(*sample(shuffle=False)), profile(*sample(65)),
                     profile(a, (b[0], b[1][::-1])), profile(a, (b[0], b[1][:20]))):
            self.assertEqual((data, []), project(data))

    def test_malformed(self):
        orig = profile(*sample())
        cases = [orig[:5], orig[:-1], b"BAD!" + orig[4:]]
        for pos, value in [(4, 3), (8, 99999), (HEADER.size+16, 2000),
                           (HEADER.size+24, 0), (HEADER.size+ENTRY.size+24, HEADER.size+2*ENTRY.size),
                           (HEADER.size+2*ENTRY.size, 9999)]:
            data = bytearray(orig)
            struct.pack_into("<I", data, pos, value)
            cases.append(data)
        cases.append(orig[:-4] + orig[-8:-4])
        for data in cases:
            with self.assertRaises(ValueError):
                project(data)


if __name__ == "__main__":
    unittest.main()
