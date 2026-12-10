#!/usr/bin/env python3
"""Snapshots as files, across engine processes (batch mode; docs/snapshots.md, "The store").

    python engine/tools/gate_snapshot_files.py --exe ENGINE [--exe-b ENGINE] --root GAME --reference DIR --out DIR
                                               [--records A,B] [--every N] [--interval MS] [-j N]

Per record (REFERENCE/<record>/record.tas and meta.json):
  A      one process plays the record, taking a state every --interval ms of game time and one at the first frame the
         first-state rule allows, and writes every state as a file (--ss-export): OUT/<record>/states/.
  B      for every N-th state after the first (--every), a fresh process plays only to its own first state, reads A's
         file of that state, restores it, verifies, and plays the record to its end (--ss-cold-import). It never
         played the frames between, so nothing of them comes from its own memory.
  equal  B's run equals A's: the run fields of done.json (the trace hash covers every frame), events.bin, and every
         trace record from the restored frame on.
  chain  B writes the states it took after the restore as files too, and a third fresh process C restores one of
         them (the middle one) the same way and plays to the end: C's run must equal A's as well. (The files of B and
         A for the same frame are not compared byte for byte: objects the game makes after a restore hold bytes it
         never sets, such as face normals no one computes, and those differ between processes.)

Exit 0 when every restore is equal and every chain holds. OUT/summary.json has one row per restore; the runs of a
restore that was equal are removed again (--keep keeps them). The reference
folder is only read (each record.tas is unpacked into OUT).
"""
import argparse
import collections
import concurrent.futures
import json
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from tas_raw import unpack  # noqa: E402

RUN_FIELDS = ("end_reason", "frames_played", "finish_frame", "sr_ms", "trace_hash", "error", "sr_at_finish",
              "sr_tail_frames")


def engine(exe, root, raw, level, out, interval, extra):
    out.mkdir(parents=True, exist_ok=True)
    cmd = [exe, "--studio-host", "--batch", "--tas", str(raw), "--level", str(level), "--root", root, "--out", str(out),
           "--snapshots", f"{interval:g}", "--ss-cold", "1"] + extra
    with open(out / "host.log", "w") as log:
        return subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=3600).returncode


def play_a(a, ref, out, record):
    o = out / record
    (o / "states").mkdir(parents=True, exist_ok=True)
    raw = o / "record.raw"
    raw.write_bytes(unpack((ref / record / "record.tas").read_bytes()))
    level = json.loads((ref / record / "meta.json").read_text())["level"]
    rc = engine(a.exe, a.root, raw, level, o / "a", a.interval, ["--ss-export", str(o / "states")])
    frames = sorted(int(p.stem.split("_")[1]) for p in (o / "states").glob("state_*.snap"))
    return record, rc, level, frames


def compare_runs(a_dir, b_dir, frame):
    """What differs between A's run and a run that restored the state of `frame` and played on."""
    bad = []
    da, db = json.loads((a_dir / "done.json").read_text()), json.loads((b_dir / "done.json").read_text())
    bad += ["done." + k for k in RUN_FIELDS if da.get(k) != db.get(k)]
    if (a_dir / "events.bin").read_bytes() != (b_dir / "events.bin").read_bytes():
        bad.append("events")
    ta, tb = (a_dir / "trace.bin").read_bytes(), (b_dir / "trace.bin").read_bytes()
    size = struct.unpack_from("<I", ta, 16)[0]
    start = 32 + frame * size
    if len(ta) != len(tb):
        bad.append("trace length")
    elif ta[start:] != tb[start:]:
        first = next(i for i in range(start, len(ta)) if ta[i] != tb[i])
        bad.append("trace from frame %d" % ((first - 32) // size))
    return bad


def play_b(a, out, record, level, frame):
    o = out / record
    b = o / ("b_%d" % frame)
    t0 = time.time()
    (b / "states").mkdir(parents=True, exist_ok=True)
    rc = engine(a.exe_b or a.exe, a.root, o / "record.raw", level, b, a.interval,
                ["--ss-cold-import", str(o / "states"), "--ss-cold-frame", str(frame), "--ss-export", str(b / "states")])
    row = {"record": record, "frame": frame, "rc": rc, "seconds": round(time.time() - t0, 1)}
    try:
        cold = json.loads((b / "ss_cold.json").read_text())
    except (OSError, ValueError):
        row["outcome"] = "no_output"
        return row
    row.update(outcome=cold["outcome"], reason=cold["reason"], own=cold["own_first_state"],
               restore_ms=cold["restore_ms"], verify_ms=cold["verify_ms"], blocks_reset=cold["blocks_reset"])
    if cold["outcome"] != "restored":
        return row
    bad = compare_runs(o / "a", b, frame)
    # the chain: a third process restores a state B took after its restore
    later = sorted(int(p.stem.split("_")[1]) for p in (b / "states").glob("state_*.snap"))
    later = [f for f in later if f > frame]
    row["chain_frame"] = None
    if later:
        g = later[len(later) // 2]
        c = o / ("c_%d_%d" % (frame, g))
        engine(a.exe, a.root, o / "record.raw", level, c, a.interval,
               ["--ss-cold-import", str(b / "states"), "--ss-cold-frame", str(g)])
        row["chain_frame"] = g
        try:
            hop = json.loads((c / "ss_cold.json").read_text())
            if hop["outcome"] != "restored":
                bad.append("chain: the state of frame %d was %s: %s" % (g, hop["outcome"], hop["reason"][:160]))
            else:
                bad += ["chain: " + x for x in compare_runs(o / "a", c, g)]
        except (OSError, ValueError):
            bad.append("chain: no output")
    row["outcome"] = "differs" if bad else "equal"
    row["differences"] = bad
    if not bad and not a.keep:   # an equal restore's runs are of no further use, and the states are large
        shutil.rmtree(b, ignore_errors=True)
        if row["chain_frame"] is not None:
            shutil.rmtree(o / ("c_%d_%d" % (frame, row["chain_frame"])), ignore_errors=True)
    return row


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--exe-b", help="the engine of the restoring processes (default: --exe)")
    ap.add_argument("--root", required=True)
    ap.add_argument("--reference", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--records")
    ap.add_argument("--every", type=int, default=1)
    ap.add_argument("--interval", type=float, default=2000)
    ap.add_argument("-j", type=int, default=8)
    ap.add_argument("--keep", action="store_true", help="keep the output of the restores that were equal")
    a = ap.parse_args()
    ref, out = Path(a.reference), Path(a.out)
    records = sorted(p.name for p in ref.iterdir() if (p / "record.tas").exists())
    if a.records:
        records = [r for r in records if r in a.records.split(",")]
    rows, failed_a = [], []
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        jobs = []
        for record, rc, level, frames in pool.map(lambda r: play_a(a, ref, out, r), records):
            if rc or len(frames) < 2:
                failed_a.append(record)
                print(record, "A FAILED rc", rc, "states", len(frames), flush=True)
                continue
            picked = frames[1:][::a.every]   # the first state is where B starts
            jobs += [pool.submit(play_b, a, out, record, level, f) for f in picked]
        for j in jobs:
            rows.append(j.result())
    per = collections.defaultdict(collections.Counter)
    reasons = collections.Counter()
    chain = 0
    for r in rows:
        per[r["record"]][r["outcome"]] += 1
        chain += r.get("chain_frame") is not None
        if r["outcome"] in ("refused", "lost", "import_failed"):
            reasons[(r["outcome"], r["reason"][:120])] += 1
        if r["outcome"] == "differs":
            reasons[("differs", ", ".join(r["differences"])[:260])] += 1
    total = collections.Counter()
    for record in sorted(per):
        c = per[record]
        total.update(c)
        print("%-24s %s" % (record, "  ".join("%s %d" % kv for kv in sorted(c.items()))), flush=True)
    (out / "summary.json").write_text(json.dumps({"rows": rows, "total": total, "failed_a": failed_a}, indent=1))
    print("TOTAL", dict(total), "| chains (a third process restoring the second's state):", chain)
    for (kind, why), n in reasons.most_common(15):
        print("  %4d  %s: %s" % (n, kind, why))
    ok = not failed_a and rows and set(total) == {"equal"}
    print("GATE", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
