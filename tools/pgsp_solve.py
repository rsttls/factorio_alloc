"""Find a common placement for PGSP arenas visited by competing consumers."""

import argparse
from array import array
from collections import Counter, defaultdict
from pathlib import Path
import struct

from pgsp_format import parse, write_new
from pgsp_trace import SIGNATURE, visits
from pgsp_project import project

WINDOW = 65536


def collect(data, arenas, trace):
    # Keep compact slot streams. The same object may be visited in several
    # waves, but its final minimum wave determines the ONLY legal slot set.
    groups = defaultdict(dict)
    seen = {}
    last = 0
    for ordinal, _, entry, consumer, surface, sample, wave, minimum in visits(data, arenas, trace):
        last = sample
        if entry == SIGNATURE:
            continue
        arena = arenas[entry]
        slot = arena.slots[ordinal]
        if entry not in seen:
            seen[entry] = bytearray([255]) * arena.ranked
        if seen[entry][slot] not in (255, minimum):
            raise ValueError("conflicting minimum waves for one ordinal")
        seen[entry][slot] = minimum
        group = groups[entry, slot >= arena.hot, minimum]
        key = sample, surface, consumer, wave
        if key not in group:
            group[key] = array("I")
        seq = group[key]
        if not seq or seq[-1] != slot:
            seq.append(slot)
    if last < 2:
        raise ValueError("need at least two sampled ticks including a validation tick")
    return groups, last


def weight(wave):
    # Favor the latency-sensitive primary EOL walk, then its children and
    # primary control/transport visits, then the remaining manager walks.
    return (4, 3, 3, 2, 1, 1)[wave]


def path_order(nodes, edges):
    # Merge directed path endpoints, strongest edges first. Only the head
    # and tail of each path need bookkeeping. Joining a tail back to its own
    # head would form a cycle and is rejected.
    heads = {v: v for v in nodes}  # tail -> head
    tails = heads.copy()          # head -> tail
    successor = {}
    for a, b in sorted(edges, key=lambda e: (-edges[e], e)):
        if a not in heads or b not in tails or heads[a] == b:
            continue
        h, t = heads.pop(a), tails.pop(b)
        tails[h], heads[t] = t, h
        successor[a] = b
    for v in sorted(tails):
        yield v
        while v in successor:
            v = successor[v]
            yield v


def propose(streams, last, ranked):
    # Bound graph workspace on million-object arenas. Never join across an
    # omitted window. The acceptance score still includes all boundary edges.
    windows = defaultdict(dict)
    for key, seq in streams.items():
        if key[0] == last:
            continue
        prev = None
        for slot in seq:
            region = slot // WINDOW
            if prev != region:
                runs = windows[region]
                if key not in runs:
                    runs[key] = array("I")
                run = runs[key]
                if run:
                    run.append(0xffffffff)
                prev = region
            run.append(slot)
    mapping = array("I", range(ranked))
    for runs in windows.values():
        if len({k[1:] for k in runs}) < 2:
            continue
        edges = Counter()
        owners = {}
        shared = False
        for (_, surface, consumer, wave), seq in runs.items():
            phase = surface, consumer, wave
            w = weight(wave)
            prev = 0xffffffff
            for v in seq:
                if v != 0xffffffff:
                    if owners.setdefault(v, phase) != phase:
                        shared = True
                    if prev != 0xffffffff:
                        edges[prev, v] += w
                prev = v
        if not shared:
            continue
        for old, new in zip(path_order(owners, edges), sorted(owners)):
            mapping[old] = new
    return mapping


def score(streams, mapping, size, last):
    # Score the delta, separately for training and held-out data. Distances
    # use bytes, since slab alignment and physical pages are unknown offline.
    gains = [0, 0]
    primary = [0, 0]

    def value(d):
        return (8 if d == 1 else 4 if d == -1 else 0) + 2 * (abs(d) * size < 4096) + (
            abs(d) * size < 16384)

    for (sample, _, _, wave), seq in streams.items():
        holdout = int(sample == last)
        gain = 0
        prev = seq[0]
        for v in seq:
            if v != prev:
                gain += value(mapping[v] - mapping[prev]) - value(v - prev)
            prev = v
        gains[holdout] += weight(wave) * gain
        if wave == 0:
            primary[holdout] += gain
    return gains, primary


def solve(data, trace, project_cold=False):
    arenas = parse(data)
    groups, last = collect(data, arenas, trace)
    out, reports = project(data) if project_cold else (bytearray(data), [])
    for (entry, warm, wave), streams in sorted(groups.items()):
        if len({k[1:] for k in streams if k[0] < last}) < 2:
            continue
        arena = arenas[entry]
        mapping = propose(streams, last, arena.ranked)
        gains, primary = score(streams, mapping, arena.size, last)
        if min(gains) <= 0 or min(primary) < 0:
            continue
        moved = 0
        for slot, target in enumerate(mapping):
            if slot != target:
                struct.pack_into("<I", out, arena.offset + 4 * arena.order[slot], target)
                moved += 1
        tier = "warm" if warm else "hot"
        reports.append(f"{arena.label()} {tier} wave={wave} moved={moved} "
                       f"training_delta={gains[0]} validation_delta={gains[1]}")
    return out, reports


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("trace", type=Path)
    parser.add_argument("output", nargs="?", type=Path)
    parser.add_argument("--project", action="store_true", help="also project cold ordinals from the original profile")
    args = parser.parse_args()
    try:
        out, reports = solve(args.profile.read_bytes(), args.trace.read_bytes(), args.project)
        if not reports:
            print("No changes. No output written.")
            return
        print(*reports, sep="\n")
        if args.output:
            parse(out, invert=False)
            write_new(args.output, out)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
