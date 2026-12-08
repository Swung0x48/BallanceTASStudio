#!/usr/bin/env python3
"""Compare two batch runs' trace.bin record by record and field by field.

    python engine/tools/compare_records.py DIR_A DIR_B [--json]

Prints, for every field that differs anywhere, how many records differ and the first differing frame with both
values; contacts are compared per stored contact and sub-field (contacts.normal, ...). Records are matched by index;
a different record count is reported. Exit code 0 when every record is equal.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from read_trace import read_trace  # noqa: E402


def flat(r):
    out = {k: v for k, v in r.items() if k != "contacts"}
    for i, c in enumerate(r["contacts"]):
        for k, v in c.items():
            out[f"contacts.{k}"] = out.get(f"contacts.{k}", ()) + ((i, v),)
    return out


def compare(a, b):
    diffs = {}
    for ra, rb in zip(a, b):
        fa, fb = flat(ra), flat(rb)
        for k in sorted(set(fa) | set(fb)):
            if fa.get(k) != fb.get(k):
                d = diffs.setdefault(k, {"records": 0, "first_frame": ra["frame"],
                                         "a": fa.get(k), "b": fb.get(k)})
                d["records"] += 1
    return {"records_a": len(a), "records_b": len(b), "fields": diffs}


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("a", type=Path)
    ap.add_argument("b", type=Path)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()
    r = compare(read_trace(args.a / "trace.bin"), read_trace(args.b / "trace.bin"))
    if args.json:
        print(json.dumps(r, default=str))
    else:
        print(f"records {r['records_a']} / {r['records_b']}")
        for k, d in r["fields"].items():
            print(f"  {k:<22} {d['records']:>7} records, first frame {d['first_frame']}: {d['a']} / {d['b']}")
        if not r["fields"]:
            print("  every field equal")
    sys.exit(0 if not r["fields"] and r["records_a"] == r["records_b"] else 1)
