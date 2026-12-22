"""Compare two PGSP v2 profiles against a later recording of the same save."""

import argparse
import struct
from pathlib import Path

from pgsp_format import HEADER, parse


def read_profile(path):
    data = path.read_bytes()
    arenas = parse(data, invert=False)
    return HEADER.unpack_from(data)[4], {
        (a.site, a.size): (a.ranked, a.slots.cast("B")) for a in arenas
    }


def coverage(baseline, candidate, later):
    profiles = [read_profile(path) for path in (baseline, candidate, later)]
    if len({build for build, _ in profiles}) != 1:
        raise ValueError("profiles have different build IDs")
    a, b, observed = [arenas for _, arenas in profiles]
    matched = active = cold_a = cold_b = recovered = lost = 0
    for key in a.keys() & b.keys() & observed.keys():
        (na, sa), (nb, sb), (nc, sc) = a[key], b[key], observed[key]
        if len(sa) != len(sb) or len(sa) != len(sc):
            continue  # Different ordinal counts make a comparison less reliable.
        matched += 1
        # The map is indexed by allocation ordinal. Targets below ranked_cnt
        # include both hot and warm slots, independent of their internal order.
        maps = [struct.iter_unpack("<I", slots) for slots in (sa, sb, sc)]
        for (x,), (y,), (z,) in zip(*maps):
            if z >= nc:
                continue
            active += 1
            cold_a += x >= na
            cold_b += y >= nb
            recovered += x >= na and y < nb
            lost += x < na and y >= nb
    if not active:
        raise ValueError("no later-active ordinals in comparable arenas")
    return dict(matched=matched, later_arenas=len(observed), active=active,
                later_active=sum(n for n, _ in observed.values()),
                baseline_cold=cold_a, candidate_cold=cold_b, recovered=recovered, lost=lost)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "candidate", "later"):
        parser.add_argument(name, type=Path)
    try:
        result = coverage(**vars(parser.parse_args()))
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print("Matched {matched}/{later_arenas} arenas and {active}/{later_active} later-active ordinals".format(**result))
    for label in ("baseline", "candidate"):
        cold = result[label + "_cold"]
        print(f"{label} classified {cold} as cold ({cold / result['active']:.3%})")
    print("Candidate recovered {recovered} and lost {lost}".format(**result))
