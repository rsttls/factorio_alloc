"""Reorder unranked PGSP v2 slots using an independently ranked arena."""

import argparse
from pathlib import Path
import struct

from pgsp_format import parse, write_new

MIN_RANKED = 512
MAX_DELTA = 64
BLOCK = 1024


def global_match(src, dst):
    # Align the ends of the allocation sequences. Count exact successive
    # ranks after filtering out missing targets. Check alternate transitions
    # separately so a repeating stride cannot account for all the evidence.
    delta = dst.count - src.count
    hits = [0, 0]
    jumps = 0
    prev = None
    for i in src.order:
        j = i + delta
        if j < 0 or dst.slots[j] >= dst.ranked:
            continue
        if prev is not None and dst.slots[prev] + 1 == dst.slots[j]:
            hits[dst.slots[prev] % 2] += 1
            jumps += abs(j - prev) > 1
        prev = j
    if jumps >= 128 and min(hits) * 20 >= 9 * (dst.ranked - 1):
        return [(0, dst.count, delta)]
    return []


def local_offset(src, order):
    # A destination traversal filtered to one ordinal block should be an
    # increasing subsequence of source ranks. Use disjoint pairs, keeping
    # every fourth pair out of the offset search for independent validation.
    pairs = [(a, b) for a, b in zip(order[::2], order[1::2]) if abs(a - b) > 1]
    if len(pairs) < 48:
        return None
    train = [p for i, p in enumerate(pairs) if i % 4]
    check = pairs[::4]

    def agrees(sample, delta):
        remaining = len(sample) // 10
        for a, b in sample:
            x, y = a - delta, b - delta
            if (0 <= x < src.count and 0 <= y < src.count and
                    src.slots[x] < src.slots[y] < src.ranked):
                continue
            remaining -= 1
            if remaining < 0:
                return False
        return True

    matches = [d for d in range(-MAX_DELTA, MAX_DELTA + 1)
               if agrees(train[:16], d) and agrees(train, d)]
    if len(matches) == 1 and agrees(check, matches[0]):
        return matches[0]
    return None


def local_match(src, dst):
    blocks = {}
    for j in dst.order:
        blocks.setdefault(j // BLOCK, []).append(j)
    spans = []
    anchors = 0
    for block in sorted(blocks):
        order = blocks[block]
        delta = local_offset(src, order)
        if delta is None:
            continue
        # Interpolate only between confirming ranked endpoints. A shift at
        # a boundary must never consume the same source ordinal twice.
        confirmed = [j for j in order if 0 <= j - delta < src.count and
                     src.slots[j - delta] < src.ranked]
        lo, hi = min(confirmed), max(confirmed) + 1
        if spans and lo - delta < spans[-1][1] - spans[-1][2]:
            return []
        spans.append((lo, hi, delta))
        anchors += len(confirmed)
    return spans if anchors >= MIN_RANKED else []


def cold_order(src, dst, spans):
    # Sort by source traversal even if the loader alternates between blocks.
    if len(spans) == 1 and spans[0][:2] == (0, dst.count):
        delta = spans[0][2]
        return [i + delta for i in src.order
                if 0 <= i + delta < dst.count and dst.slots[i + delta] >= dst.ranked]
    cold = []
    for lo, hi, delta in spans:
        cold.extend((src.slots[j - delta], j) for j in range(lo, hi)
                    if dst.slots[j] >= dst.ranked and src.slots[j - delta] < src.ranked)
    return [j for _, j in sorted(cold)]


def project(data, piecewise=True):
    arenas = parse(data)
    out = bytearray(data)
    reports = []
    for dst in arenas:
        if min(dst.ranked, dst.count - dst.ranked) < MIN_RANKED:
            continue
        matches = []
        for src in arenas:
            if src.ranked <= dst.ranked + MIN_RANKED or abs(src.count - dst.count) > MAX_DELTA:
                continue
            spans = global_match(src, dst)
            if not spans and piecewise:
                spans = local_match(src, dst)
            if spans:
                matches.append((src, spans))
                if len(matches) > 1:
                    break
        if len(matches) != 1:
            continue
        src, spans = matches[0]
        cold = cold_order(src, dst, spans)
        targets = sorted(dst.slots[j] for j in cold)
        moved = 0
        for j, slot in zip(cold, targets):
            if slot != dst.slots[j]:
                struct.pack_into("<I", out, dst.offset + 4 * j, slot)
                moved += 1
        if moved:
            offsets = sorted({d for _, _, d in spans})
            reports.append(f"{src.label()} -> {dst.label()}  offsets={offsets}  "
                           f"spans={len(spans)}  selected={len(cold)}  moved={moved}")
    return out, reports


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", nargs="?", type=Path, help="new file, omit to inspect only")
    parser.add_argument("--global-only", action="store_true", help="disable local offset fitting")
    args = parser.parse_args()
    try:
        result, reports = project(args.input.read_bytes(), not args.global_only)
        if not reports:
            print("No changes. No output written.")
            return
        print(*reports, sep="\n")
        if args.output:
            parse(result, invert=False)
            write_new(args.output, result)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
