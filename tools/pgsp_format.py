"""Validated little-endian PGSP v2 profiles shared by the offline tools."""

from array import array
from dataclasses import dataclass
import struct
import sys

HEADER = struct.Struct("<IIII64s")
ENTRY = struct.Struct("<QIIIII4x")


@dataclass
class Arena:
    site: int
    size: int
    count: int
    hot: int
    ranked: int
    offset: int
    slots: memoryview  # ordinal -> slot
    order: array       # ranked slot -> ordinal

    def label(self):
        return f"0x{self.site:x}/{self.size}B"


def parse(data, invert=True):
    if sys.byteorder != "little" or array("I").itemsize != 4:
        raise ValueError("requires little-endian 32-bit unsigned int")
    if len(data) < HEADER.size:
        raise ValueError("truncated header")
    magic, version, count, _, build = HEADER.unpack_from(data)
    if magic != 0x50475350 or version != 2 or not build[0]:
        raise ValueError("expected PGSP v2 with a build ID")
    table_end = HEADER.size + count * ENTRY.size
    if count > 8192 or table_end > len(data):
        raise ValueError("invalid arena table")
    arenas, keys, ranges = [], set(), []
    view = memoryview(data)
    for site, size, total, hot, ranked, off in ENTRY.iter_unpack(view[HEADER.size:table_end]):
        end = off + 4 * total
        if not site or not size or not total or not hot <= ranked <= total:
            raise ValueError("invalid arena metadata")
        if off < table_end or off % 4 or end > len(data):
            raise ValueError("invalid slot map offsets")
        if (site, size) in keys:
            raise ValueError("ambiguous arena key")
        keys.add((site, size))
        ranges.append((off, end))
        arenas.append(Arena(site, size, total, hot, ranked, off, view[off:end].cast("I"), None))
    ranges.sort()
    if any(left[1] > right[0] for left, right in zip(ranges, ranges[1:])):
        raise ValueError("overlapping slot maps")
    for arena in arenas:
        total, ranked = arena.count, arena.ranked
        order = array("I", [0]) * ranked if invert else None
        seen = bytearray(total)
        for ordinal, slot in enumerate(arena.slots):
            if slot >= total or seen[slot]:
                raise ValueError("expected a permutation of all ordinal indices")
            seen[slot] = 1
            if invert and slot < ranked:
                order[slot] = ordinal
        arena.order = order
    return arenas


def write_new(path, data):
    # Never overwrite the training input or a previous candidate.
    with path.open("xb") as f:
        f.write(data)
