#!/usr/bin/env python3
"""Score batch runs' events against the retail events.txt (render spike, docs/render-spike.md): for each run directory,
per judged record, whether the events agree with retail (gate_host.py's comparison, all kinds) and the ExtraPoint
counts, plus the headless HS against meta.json's hs_bml.

    python engine/spike/events_vs_retail.py --reference DIR RUN_DIR [RUN_DIR...]
"""
import argparse
import json
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from gate_host import compare_events, read_events  # noqa: E402
from gate_simtool import NOT_JUDGED  # noqa: E402
from read_trace import read_trace  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("runs", nargs="+", type=Path)
    a = ap.parse_args()
    recs = sorted(d for d in a.reference.iterdir() if (d / "meta.json").exists() and d.name not in NOT_JUDGED)
    print(f"{'record':<26} " + " ".join(f"{r.name[:22]:>22}" for r in a.runs))
    totals = [[0, 0] for _ in a.runs]
    for rec in recs:
        meta = json.loads((rec / "meta.json").read_text())
        cells = []
        for i, run in enumerate(a.runs):
            d = run / rec.name
            if not (d / "events.bin").exists():
                cells.append(f"{'-':>22}")
                continue
            done = json.loads((d / "done.json").read_text())
            last_n = (done.get("frames_played") or 0) + (done.get("sr_tail_frames") or 0)
            ev = compare_events(read_events(d / "events.bin"), rec / "events.txt", last_n)
            ok = all(v["equal"] for v in ev.values())
            xp = ev.get("EXTRA_POINT", {"host": 0, "retail": 0, "retail_only": []})
            last = read_trace(d / "trace.bin")[-1]
            hs = last["points"] + last["lives"] * last["life_bonus"]
            totals[i][0] += ok
            totals[i][1] += hs == meta.get("hs_bml")
            cells.append(f"{'ok' if ok else 'DIFF'} xp {xp['host']}/{xp['retail']} hs{'=' if hs == meta.get('hs_bml') else '!'}".rjust(22))
        print(f"{rec.name:<26} " + " ".join(cells))
    print(f"{'events equal / HS equal':<26} " + " ".join(f"{t[0]}/{len(recs)} {t[1]}/{len(recs)}".rjust(22) for t in totals))


if __name__ == "__main__":
    main()
