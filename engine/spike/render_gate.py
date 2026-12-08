#!/usr/bin/env python3
"""Render spike gate (docs/render-spike.md, Q2): run the render build of the host in batch mode on reference records
with rendering on, and check that its outputs are byte-equal to another build's batch run of the same records.

    python engine/spike/render_gate.py --exe RENDER_ENGINE --root GAME --reference DIR --same-as GATE_DIR --out DIR
        [--only A,B] [-j N] [-- ENGINE_ARGS...]

ENGINE_ARGS go to the engine after the batch arguments (default: --render 1280x720). GATE_DIR is a gate_host.py
output directory (for example runtime/gate/x64, the x64soft NULL-rasterizer build): GATE_DIR/<record>/ holds
trace.bin, events.bin, level.bin and trace.txt. The raw input comes from the reference record.tas (tas_raw.unpack).
A record passes when the run exited 0, its log names the bgfx driver, and all four files are byte-equal. On a
difference, compare_records.py's field report is printed. Writes OUT/<record>/ and OUT/summary.json.
"""
import argparse
import concurrent.futures as cf
import json
import re
import subprocess
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from compare_records import compare  # noqa: E402
from read_trace import read_trace  # noqa: E402
from tas_raw import unpack  # noqa: E402

FILES = ("trace.bin", "events.bin", "level.bin", "trace.txt")


def run_one(exe, root, rec_dir, same_dir, out, extra):
    meta = json.loads((rec_dir / "meta.json").read_text())
    dest = out / rec_dir.name
    dest.mkdir(parents=True, exist_ok=True)
    for f in FILES + ("done.json",):
        (dest / f).unlink(missing_ok=True)
    raw = dest / "record.raw"
    raw.write_bytes(unpack((rec_dir / "record.tas").read_bytes()))
    cmd = [exe, "--studio-host", "--batch", "--tas", str(raw), "--level", str(meta["level"]), "--root", root,
           "--out", str(dest), "--trace-text", str(dest / "trace.txt"), *extra]
    with open(dest / "host.log", "w") as log:
        rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=7200).returncode
    text = (dest / "host.log").read_text(errors="replace")
    driver = re.search(r"render: driver '([^']*)'", text)
    stats = re.findall(r"render: (\d+) frames, Render\(\) ([\d.]+) ms, read-back ([\d.]+) ms", text)
    done = json.loads((dest / "done.json").read_text()) if (dest / "done.json").exists() else {}
    ref = same_dir / rec_dir.name
    equal = {f: (dest / f).exists() and (ref / f).exists() and (dest / f).read_bytes() == (ref / f).read_bytes()
             for f in FILES}
    r = {"record": rec_dir.name, "rc": rc, "driver": driver.group(1) if driver else None, "equal": equal,
         "frames": done.get("frames_played"), "fps": done.get("frames_per_second"),
         "run_seconds": done.get("run_seconds"), "trace_hash": done.get("trace_hash"),
         "render_stats": stats[-1] if stats else None}
    r["pass"] = rc == 0 and bool(r["driver"]) and "bgfx" in r["driver"] and all(equal.values())
    if not equal["trace.bin"] and (dest / "trace.bin").exists() and (ref / "trace.bin").exists():
        r["fields"] = compare(read_trace(ref / "trace.bin"), read_trace(dest / "trace.bin"))
    return r


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("--same-as", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--only")
    ap.add_argument("-j", type=int, default=2)
    ap.add_argument("extra", nargs="*", help="engine arguments (after --)")
    a = ap.parse_args()
    extra = a.extra or ["--render", "1280x720"]
    exe = str(Path(a.exe).resolve())
    recs = sorted(d for d in a.reference.iterdir() if (d / "meta.json").exists())
    if a.only:
        want = set(a.only.split(","))
        recs = [d for d in recs if d.name in want]
    a.out.mkdir(parents=True, exist_ok=True)
    results = []
    with cf.ThreadPoolExecutor(a.j) as pool:
        futures = {pool.submit(run_one, exe, a.root, d, a.same_as, a.out, extra): d for d in recs}
        for f in cf.as_completed(futures):
            r = f.result()
            results.append(r)
            eq = " ".join(f"{k}={'=' if v else 'DIFF'}" for k, v in r["equal"].items())
            print(f"{'PASS' if r['pass'] else 'FAIL'} {r['record']:<26} rc={r['rc']} {eq} frames={r['frames']} "
                  f"fps={r['fps']} driver={r['driver']} stats={r['render_stats']}", flush=True)
            if "fields" in r:
                for k, d in sorted(r["fields"]["fields"].items())[:12]:
                    print(f"    {k}: {d['records']} records differ, first frame {d['first_frame']}: {d['a']} / {d['b']}")
    results.sort(key=lambda r: r["record"])
    (a.out / "summary.json").write_text(json.dumps(results, indent=1, default=str))
    passed = sum(r["pass"] for r in results)
    print(f"RENDER-GATE {passed}/{len(results)} byte-equal to {a.same_as} with {' '.join(extra)}")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
