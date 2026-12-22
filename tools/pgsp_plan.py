"""Compile an EOL hint stream for a specific PGSP v2 replay layout."""

import argparse
from array import array
from collections import defaultdict
import heapq
from pathlib import Path
import struct
import zlib

from pgsp_format import HEADER as PROFILE_HEADER, ENTRY, parse, write_new
from pgsp_trace import SIGNATURE, EOL_LISTS, visits

HEADER = struct.Struct("<4sIIII")
SURFACE = struct.Struct("<I256I")
REFERENCE = struct.Struct("<III")
MAX_HINTS = 1 << 22
MAX_SURFACES = 64


def check_layout(data, layout, arenas):
    if data == layout:
        return arenas
    target = parse(layout, invert=False)
    if len(arenas) != len(target):
        raise ValueError("different layout table")
    # Require the identical header, arena table, tier membership and build.
    end = PROFILE_HEADER.size + ENTRY.size * len(arenas)
    if data[:end] != layout[:end]:
        raise ValueError("different layout metadata")
    for a, b in zip(arenas, target):
        if any((x < a.hot) != (y < a.hot) or (x < a.ranked) != (y < a.ranked)
               for x, y in zip(a.slots, b.slots)):
            raise ValueError("layout changes PGSP tiers")
    return target


def compile_plan(data, trace, layout=None, mode="residual"):
    if layout is None:
        layout = data
    arenas = parse(data, invert=False)
    target = check_layout(data, layout, arenas)
    signatures = defaultdict(lambda: [0] * EOL_LISTS)
    first = defaultdict(dict)
    # A tag identifies a recurring surface, list and traversal wave. Keep
    # only one tag per slot to bound storage for high fan-in children.
    tags = {}
    last = 0
    for ordinal, pos, entry, consumer, surface, sample, wave, _ in visits(data, arenas, trace):
        if not surface:
            continue
        last = sample
        if entry == SIGNATURE:
            counts = signatures[sample, surface]
            if counts[consumer]:
                raise ValueError("duplicate list signature")
            counts[consumer] = ordinal
            continue
        if wave > 1 or (mode == "children" and wave == 0):
            continue
        slot = target[entry].slots[ordinal]
        tag = (surface << 9) | (consumer << 1) | wave
        if sample == 1:
            streams = first[surface]
            if consumer not in streams:
                streams[consumer] = (array("I"), array("I"))
            stream = streams[consumer][wave]
            if stream and stream[-3] > pos:
                raise ValueError("out-of-order list positions")
            stream.extend((pos, (entry << 1) | wave, slot))
            if entry not in tags:
                tags[entry] = array("I", [0]) * arenas[entry].ranked
        elif entry in tags:
            tags[entry][slot] = (sample << 17) | tag
    if last < 2:
        raise ValueError("need two sampled EOL walks to confirm recurring visits")

    refs = []
    surfaces = bytearray()
    for surface in sorted(first):
        counts = signatures[1, surface]
        check = signatures[last, surface]
        if sum(counts) < 128 or sum(abs(x - y) for x, y in zip(counts, check)) * 4 > sum(counts):
            continue
        start = len(refs)
        # Merge the two ordered passes without a tuple per visit in RAM.
        # Ties put the parent first and retain its observed child order.
        streams = first.pop(surface)
        for consumer, (parents, children) in sorted(streams.items()):
            previous = {}
            rows = heapq.merge(struct.iter_unpack("<III", parents), struct.iter_unpack("<III", children),
                               key=lambda v: v[0])
            for pos, key, slot in rows:
                entry, wave = key >> 1, key & 1
                expected = (last << 17) | (surface << 9) | (consumer << 1) | wave
                if tags[entry][slot] != expected or pos >= counts[consumer]:
                    continue
                prev = previous.get(key)
                previous[key] = slot
                if prev == slot or (mode == "residual" and prev is not None and slot == prev + 1):
                    continue
                if len(refs) >= MAX_HINTS:
                    raise ValueError("plan exceeds hint limit, select a sparser mode")
                refs.append((entry << 64) | (slot << 32) | len(refs))
        if len(refs) != start:
            surfaces.extend(SURFACE.pack(len(refs), *counts))
    count = len(surfaces) // SURFACE.size
    if count > MAX_SURFACES:
        raise ValueError("plan exceeds surface limit")
    if not count:
        return None
    # Sort the reverse index for slab lookup. The third field retains
    # traversal order. Absolute addresses never leave the process.
    refs.sort()
    body = surfaces
    for ref in refs:
        body.extend(REFERENCE.pack(ref >> 64, (ref >> 32) & 0xffffffff, ref & 0xffffffff))
    return HEADER.pack(b"PGH1", zlib.crc32(layout), count, len(refs), zlib.crc32(body)) + body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("trace", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--layout", type=Path, help="replay candidate derived from the training file")
    parser.add_argument("--mode", choices=("residual", "all", "children"), default="residual")
    args = parser.parse_args()
    try:
        layout = args.layout.read_bytes() if args.layout else None
        plan = compile_plan(args.profile.read_bytes(), args.trace.read_bytes(), layout, args.mode)
        if not plan:
            print("No stable surface. No output written.")
            return
        write_new(args.output, plan)
        _, crc, surfaces, hints, _ = HEADER.unpack_from(plan)
        print(f"surfaces={surfaces} hints={hints} profile_crc={crc:08x}")
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
