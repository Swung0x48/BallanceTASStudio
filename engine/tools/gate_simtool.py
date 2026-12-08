#!/usr/bin/env python3
"""Run plain SimTool --tas on every reference record and compare its ball trace with the retail trace.

    python engine/tools/gate_simtool.py --exe SIMTOOL --root GAME --reference DIR --out DIR [-j N] [--only NAME,...]

DIR (--reference) holds one directory per record: record.tas, meta.json (level, levelfinish_frame) and trace.txt
(the retail ball trace). The comparison covers event numbers up to the retail LevelFinish frame (or the end of the
retail trace). Writes OUT/<record>.trace, OUT/<record>.log and OUT/summary.json, prints one line per record.
"""
import argparse
import concurrent.futures as cf
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from compare_traces import compare, load  # noqa: E402
from tas_raw import unpack  # noqa: E402

# Records whose playback environment is not the plain 2002 game (see docs/engine.md): reported, never judged.
NOT_JUDGED = {
    "HS09_6170_2_04_662": "environment replaces physics modules",
    "HS13_8484_4_17_833": "playback environment lost",
    "SR09_1_29_321_264": "playback environment lost",
    "SR03_1_46_066_240": "needs a second playback",
    "SR08_1_59_626_264": "Env_B record",
}


def run_one(exe, root, rec_dir, out):
    meta = json.loads((rec_dir / "meta.json").read_text())
    name = rec_dir.name
    raw = out / f"{name}.raw"
    raw.write_bytes(unpack((rec_dir / "record.tas").read_bytes()))
    trace = out / f"{name}.trace"
    with open(out / f"{name}.log", "w") as log:
        rc = subprocess.run([exe, "--tas", str(raw), "--level", str(meta["level"]), "--root", root,
                             "--tas-trace", str(trace)], stdout=log, stderr=subprocess.STDOUT, timeout=1800).returncode
    retail = load(rec_dir / "trace.txt")
    until = meta.get("levelfinish_frame") or (max(retail) if retail else None)
    r = compare(load(trace), retail, until)
    finish = None
    for line in (out / f"{name}.log").read_text(errors="replace").splitlines():
        if line.startswith("tas: Level_Finish at frame"):
            finish = int(line.split("frame")[1].split(";")[0])
    r.update(record=name, rc=rc, finish_frame=finish, retail_finish=meta.get("levelfinish_frame"),
             judged=name not in NOT_JUDGED, note=NOT_JUDGED.get(name, ""))
    # SimTool sees Level_Finish as a message one frame before BML+'s event number (SR06: 13204 vs 13205), so
    # the finish frame is reported, not judged; the ball trace through the retail finish is the criterion.
    r["pass"] = r["first_difference"] is None and r["common"] > 0
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--only")
    a = ap.parse_args()
    a.out = a.out.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    recs = sorted(p for p in a.reference.iterdir() if (p / "meta.json").exists())
    if a.only:
        keep = set(a.only.split(","))
        recs = [p for p in recs if p.name in keep]
    results = []
    with cf.ThreadPoolExecutor(a.j) as pool:
        exe = str(Path(a.exe).resolve())
        for r in pool.map(lambda p: run_one(exe, a.root, p, a.out), recs):
            results.append(r)
            tag = "PASS" if r["pass"] else ("fail" if r["judged"] else "n/j ")
            print(f"{tag} {r['record']:<28} finish {r['finish_frame']} / {r['retail_finish']}  "
                  f"first diff {r['first_difference']}  {r['note']}", flush=True)
    (a.out / "summary.json").write_text(json.dumps(results, indent=1))
    judged = [r for r in results if r["judged"]]
    print(f"judged {sum(r['pass'] for r in judged)}/{len(judged)} pass; not judged {len(results) - len(judged)}")


if __name__ == "__main__":
    main()
