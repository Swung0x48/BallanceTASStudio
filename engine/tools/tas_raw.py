#!/usr/bin/env python3
"""Unpack a legacy .tas record into raw 8-byte frames (f32 delta ms, u32 keys), the input SimTool --tas reads.

    python engine/tools/tas_raw.py RECORD.tas OUT.raw
"""
import struct
import sys
import zlib
from pathlib import Path


def unpack(data: bytes) -> bytes:
    if len(data) < 8:
        raise ValueError("too short for a legacy .tas")
    (size,) = struct.unpack_from("<I", data)
    d = zlib.decompressobj()
    payload = d.decompress(data[4:]) + d.flush()
    if len(payload) != size or size % 8 or d.unused_data:
        raise ValueError(f"bad legacy .tas: header {size}, payload {len(payload)}, trailing {len(d.unused_data)}")
    return payload


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    Path(sys.argv[2]).write_bytes(unpack(Path(sys.argv[1]).read_bytes()))
