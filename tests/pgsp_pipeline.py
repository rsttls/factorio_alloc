"""Cross-language PGSP fixture, including invalid plans with valid CRCs."""

import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent / "tools"))

from pgsp_plan import compile_plan, HEADER, SURFACE, REFERENCE
from pgsp_solve import solve


def fixture(mode, **settings):
    env = {k: v for k, v in os.environ.items() if not k.startswith("FA_")}
    env.update(LD_PRELOAD=os.environ.get("FA_TEST_LIB_PATH", str(ROOT / "build/libfa_test.so")),
               FA_FORCE_INIT="1",
               FA_STATS="1", FA_POOL_GB="-1", **settings)
    proc = subprocess.run([ROOT / "build/pgsp", "--pipeline", str(mode)], env=env,
                          stderr=subprocess.PIPE, text=True)
    sys.stderr.write(proc.stderr)
    proc.check_returncode()
    return proc.stderr


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "train.pgsp"
        plan = Path(tmp) / "plan"
        recording = dict(FA_PGSP_START="1", FA_PGSP_END="3", FA_PGSP_CHILDREN="0",
                         FA_PGSP_TRACE="3", FA_PGSP_STRIDE="1")
        fixture(0, FA_CB_OPT="0", FA_PGSP_RECORD=str(path), **recording)
        data = path.read_bytes()
        log = Path(str(path) + ".trace").read_bytes()
        # No GOOCB symbol in this fixture. A requested state hint must drop
        # out, and output-only hints also need CPU support.
        cases = [  # mode, profile, write mask, effective profile, allowed effective masks
            (1, 0, 0, 0, (0,)),
            (2, 0, 0, 0, (0,)),
            (3, 2, 3, 0, (0,)),
            (2, 1, 0, 1, (0,)),
            (2, 2, 3, 2, (0, 2)),
            (2, 3, 0, 3, (0,)),
            (2, 4, 2, 4, (0, 2)),
            (2, 5, 4, 0, (0,)),
            (2, 0, 1, 0, (0,)),
            (2, 0, 3, 0, (0, 2)),
        ]
        for mode, profile, writes, expected, masks in cases:
            candidate = Path(tmp) / f"cb{mode}-{profile}-{writes}.pgsp"
            stats = fixture(0, FA_CB_OPT=str(mode), FA_CB_PROFILE=str(profile),
                            FA_CB_PREFETCHW=str(writes),
                            FA_PGSP_RECORD=str(candidate), **recording)
            if not any(f"cbprof={expected} cbw={mask}(" in stats for mask in masks):
                raise AssertionError(f"unexpected CB settings for {candidate.name}")
            if candidate.read_bytes() != data or Path(str(candidate) + ".trace").read_bytes() != log:
                raise AssertionError(f"{candidate.name} changed the profile or control visits")
        fixture(3, FA_PGSP_RECORD=str(path))
        if path.read_bytes() != data:
            raise AssertionError("exiting before a load replaced the existing profile")
        if solve(data, log) != (data, []):
            raise AssertionError("solver displaced primary walk")
        valid = compile_plan(data, log, mode="all")
        plan.write_bytes(valid)
        settings = dict(FA_PGSP_REPLAY=str(path), FA_SCOUT_PLAN=str(plan))
        for mode in ("1", "2"):
            fixture(1, FA_SCOUT=mode, **settings)
        fixture(2, FA_SCOUT="3", **settings)
        ref = HEADER.size + SURFACE.size
        for offset, value in [(4, 0), (HEADER.size, 999), (ref, 1), (ref + 4, 256),
                              (ref + 8, 999), (ref + REFERENCE.size + 8, 0)]:
            bad = bytearray(valid)
            struct.pack_into("<I", bad, offset, value)
            struct.pack_into("<I", bad, 16, zlib.crc32(bad[HEADER.size:]))
            plan.write_bytes(bad)
            fixture(2, FA_SCOUT="1", **settings)
        plan.write_bytes(valid[:-1])
        fixture(2, FA_SCOUT="1", **settings)


if __name__ == "__main__":
    main()
