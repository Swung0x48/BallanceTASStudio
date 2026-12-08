#!/usr/bin/env python3
"""Compare two ball traces in SimTool --tas-trace text form ("<event number> <ball name> <12 floats>" per line).

    python engine/tools/compare_traces.py A.txt B.txt [--until N] [--json]

Lines are matched by event number. Equal means the same ball name and the same 12 numbers as text, which for
%.9g output means the same float32 values. Prints the first differing event number, or "equal".
"""
import argparse
import json
import sys


def load(path):
    rows = {}
    with open(path) as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 14:
                rows[int(parts[0])] = (parts[1], tuple(float(x) for x in parts[2:14]))
    return rows


def compare(a, b, until=None):
    keys = sorted(set(a) & set(b))
    if until is not None:
        keys = [k for k in keys if k <= until]
    first = None
    max_pos = 0.0
    for k in keys:
        if a[k] != b[k]:
            if first is None:
                first = k
            if a[k][0] == b[k][0]:
                max_pos = max(max_pos, max(abs(x - y) for x, y in zip(a[k][1][9:], b[k][1][9:])))
    return {"common": len(keys), "first_difference": first, "max_position_difference": max_pos,
            "a_last": max(a) if a else None, "b_last": max(b) if b else None}


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--until", type=int)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()
    r = compare(load(args.a), load(args.b), args.until)
    if args.json:
        print(json.dumps(r))
    else:
        print("equal" if r["first_difference"] is None else f"differs from {r['first_difference']}", r)
    sys.exit(0 if r["first_difference"] is None else 1)
