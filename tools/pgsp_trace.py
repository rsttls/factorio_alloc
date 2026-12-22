"""Read the bounded PGT1 visit log emitted alongside a manual PGSP profile."""

import struct
import zlib

HEADER = struct.Struct("<4sIII")
VISIT = struct.Struct("<IIHHBBBB")
SIGNATURE = 0xffff
EOL_LISTS = 256


def visits(profile, arenas, trace):
    if len(trace) < HEADER.size:
        raise ValueError("truncated trace header")
    magic, crc, count, checksum = HEADER.unpack_from(trace)
    payload = memoryview(trace)[HEADER.size:]
    if magic != b"PGT1" or not 0 < count <= 2**24 or len(payload) != count * VISIT.size:
        raise ValueError("invalid PGT1 visit count or format")
    if crc != zlib.crc32(profile) or checksum != zlib.crc32(payload):
        raise ValueError("trace checksum or training profile mismatch")
    last = 0
    for v in VISIT.iter_unpack(payload):
        ordinal, pos, entry, consumer, surface, sample, wave, minimum = v
        if not 1 <= sample <= 8 or sample < last or consumer > 260 or wave > 5 or minimum > wave:
            raise ValueError("invalid visit phase")
        last = sample
        if (consumer < EOL_LISTS) != bool(surface) or pos >= 4_000_000:
            raise ValueError("invalid visit position or surface")
        if entry == SIGNATURE:
            if not surface or pos or wave or not ordinal:
                raise ValueError("invalid surface signature")
        elif (entry >= len(arenas) or ordinal >= arenas[entry].count or
              arenas[entry].slots[ordinal] >= arenas[entry].ranked):
            raise ValueError("visit outside ranked arena")
        yield v
