#!/usr/bin/env python3
"""Run the Studio engine host in batch mode on every reference record and check it (docs/engine.md).

    python engine/tools/gate_host.py --exe ENGINE --root GAME --reference DIR --out DIR [--plain DIR] [--same-as DIR]
        [--physics source|2002] [-j N] [--only A,B] [-- ENGINE_ARGS...]

A gate counts a run only if it exited 0 and done.json names the physics asked for (--physics, default source; the
engine gets --physics only when it is given). Runs that did not exit 0 are counted in the summary line; they fail
the exit code through GATE A / X (every record) and GATE R / B (judged records).
GATE A (every record, with --plain): the host's text trace equals plain SimTool's --tas-trace output (written by
gate_simtool.py) line for line, through the end of plain's trace. On a finished record the host has one line more:
the BML+ LevelFinish frame, one after the frame SimTool stops at. Any other extra or missing line is a failure.
GATE X (every record, with --same-as): the host's text trace is byte-equal to the trace.txt of another gate_host.py
run (DIR/<record>/trace.txt), for example the x86 build in source mode against the x64 build.
GATE R (judged records): the host's ball trace equals the retail trace.txt on every retail line through meta.json's
levelfinish_frame, and the host has every one of those lines.
GATE B (judged records): the LevelFinish frame, the SR at LevelFinish, the final SR and the SR tail equal meta.json,
and the events agree with the retail events.txt (reported per kind; not judged records are reported only).
ENGINE_ARGS go to every run after the batch arguments, for example the accuracy switches (docs/engine.md 10).
GATE A and GATE R judge the default switches; with others they report what the switches change.
Writes OUT/<record>/ (the host's outputs), OUT/summary.json, and prints one line per record.
"""
import argparse
import concurrent.futures as cf
import json
import struct
import subprocess
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from compare_traces import load  # noqa: E402
from gate_simtool import NOT_JUDGED  # noqa: E402
from read_trace import RECORD, TRACE_HEADER, record  # noqa: E402
from tas_raw import unpack  # noqa: E402

EVENT = struct.Struct("<IIqiiII")
EV_NAMES = {1: "LEVEL_START", 2: "SECTOR", 3: "DEATH", 4: "RESPAWN", 5: "BALL_CHANGE", 6: "EXTRA_POINT",
            7: "EXTRA_LIFE", 8: "LEVEL_FINISH", 9: "GAME_OVER", 10: "PAUSE", 11: "BALLNAV", 12: "CAMNAV",
            13: "SR_START", 100: "WARNING"}
# retail events.txt name -> the host's (kind, a or None)
RETAIL = {"StartLevel": ("LEVEL_START", None), "PreCheckpoint": ("SECTOR", None), "BallOff": ("DEATH", None),
          "ActiveBallChanged": ("BALL_CHANGE", None), "ExtraPoint": ("EXTRA_POINT", None),
          "PreLifeUp": ("EXTRA_LIFE", None), "LevelFinish": ("LEVEL_FINISH", None), "GameOver": ("GAME_OVER", None),
          "PauseLevel": ("PAUSE", 1), "UnpauseLevel": ("PAUSE", 0), "BallNavActive": ("BALLNAV", 1),
          "BallNavInactive": ("BALLNAV", 0), "CamNavActive": ("CAMNAV", 1), "CamNavInactive": ("CAMNAV", 0)}


def read_events(path):
    data = Path(path).read_bytes()
    out, at = [], 0
    while at + EVENT.size <= len(data):
        size, kind, frame, a, b, tl, _ = EVENT.unpack_from(data, at)
        text = data[at + EVENT.size:at + EVENT.size + tl].decode("utf-8", "replace")
        out.append((EV_NAMES.get(kind, str(kind)), frame + 1, a, b, text))   # event number n = index + 1
        at += size
    return out


def compare_lines(host_path, plain_path):
    host = Path(host_path).read_text().splitlines() if Path(host_path).exists() else []
    plain = Path(plain_path).read_text().splitlines()
    first = next((i for i, (h, p) in enumerate(zip(host, plain)) if h != p), None)
    r = {"plain_lines": len(plain), "host_lines": len(host), "first_difference": None, "extra": host[len(plain):]}
    if first is not None:
        r["first_difference"] = {"line": first + 1, "plain": plain[first], "host": host[first]}
    elif len(host) < len(plain):
        r["first_difference"] = {"line": len(host) + 1, "plain": plain[len(host)], "host": None}
    return r


def compare_events(host_events, retail_path, last_n):
    """Per kind: retail and host event numbers (with a for the kinds that have one), up to the host's last frame."""
    lines = Path(retail_path).read_text().splitlines()
    # The retail run stopped at GameOver or the SR tail; the host plays on to the end of the input.
    last_n = min([last_n] + [int(x.split()[0]) for x in lines if x.split()[1:2] == ["RunEnd"]])
    retail = Counter()
    for line in lines:
        parts = line.split()
        if len(parts) >= 2 and parts[1] in RETAIL and int(parts[0]) <= last_n:
            kind, a = RETAIL[parts[1]]
            retail[(kind, int(parts[0]), a)] += 1
    host = Counter()
    for kind, n, a, _, _ in host_events:
        if any(k == kind for k, _ in RETAIL.values()) and n <= last_n:
            host[(kind, n, a if kind in ("PAUSE", "BALLNAV", "CAMNAV") else None)] += 1
    out = {}
    for kind in sorted({k for k, _, _ in retail} | {k for k, _, _ in host}):
        r = sorted(k[1:] for k in (retail - host).elements() if k[0] == kind)
        h = sorted(k[1:] for k in (host - retail).elements() if k[0] == kind)
        out[kind] = {"retail": sum(v for k, v in retail.items() if k[0] == kind),
                     "host": sum(v for k, v in host.items() if k[0] == kind),
                     "retail_only": r, "host_only": h, "equal": not r and not h}
    return out


def compare_retail(host_path, retail_path, until):
    """The first retail event number <= until whose line the host lacks or differs on, or None."""
    host = load(host_path) if Path(host_path).exists() else {}
    retail = load(retail_path)
    keys = sorted(k for k in retail if until is None or k <= until)
    first = next((k for k in keys if host.get(k) != retail[k]), None)
    return {"retail_lines": len(keys), "first_difference": first,
            "missing": first is not None and first not in host}


def run_one(exe, root, rec_dir, plain_dir, same_dir, physics, out, extra=()):
    meta = json.loads((rec_dir / "meta.json").read_text())
    name = rec_dir.name
    dest = out / name
    dest.mkdir(parents=True, exist_ok=True)
    raw = plain_dir / f"{name}.raw" if plain_dir else None
    if not raw or not raw.exists():
        raw = dest / "record.raw"
        raw.write_bytes(unpack((rec_dir / "record.tas").read_bytes()))
    # a crashed run must not be judged on an earlier run's files
    for f in ("done.json", "trace.txt", "trace.bin", "events.bin", "level.bin"):
        (dest / f).unlink(missing_ok=True)
    cmd = [exe, "--studio-host", "--batch", "--tas", str(raw), "--level", str(meta["level"]), "--root", root,
           "--out", str(dest), "--trace-text", str(dest / "trace.txt")]
    with open(dest / "host.log", "w") as log:
        rc = subprocess.run(cmd + (["--physics", physics] if physics else []) + list(extra),
                            stdout=log, stderr=subprocess.STDOUT, timeout=1800).returncode
    done = json.loads((dest / "done.json").read_text()) if (dest / "done.json").exists() else {}
    physics_ok = rc == 0 and done.get("physics") == (physics or "source")
    finished = done.get("end_reason") == 1
    r = {"record": name, "rc": rc, "judged": name not in NOT_JUDGED, "note": NOT_JUDGED.get(name, ""),
         "physics": done.get("physics"), "physics_sha256": done.get("physics_sha256"), "physics_ok": physics_ok}
    if plain_dir:
        a = compare_lines(dest / "trace.txt", plain_dir / f"{name}.trace")
        # The one allowed extra line: the BML+ finish frame, numbered as done.json's finish_frame.
        allowed = [done.get("finish_frame")] if finished else []
        extra_ok = [int(line.split()[0]) for line in a["extra"]] == allowed
        r.update(gate_a=physics_ok and a["first_difference"] is None and extra_ok and a["plain_lines"] > 0,
                 lines=a["plain_lines"], host_lines=a["host_lines"], first_difference=a["first_difference"],
                 extra_lines=len(a["extra"]))
    if same_dir:
        mine, theirs = dest / "trace.txt", same_dir / name / "trace.txt"
        same = mine.exists() and theirs.exists() and mine.read_bytes() == theirs.read_bytes()
        x = compare_lines(mine, theirs) if theirs.exists() else {"first_difference": "no trace", "host_lines": 0}
        r.update(gate_x=physics_ok and same, same_first_difference=x["first_difference"],
                 same_lines=x.get("plain_lines"), same_host_lines=x["host_lines"])
    rr = compare_retail(dest / "trace.txt", rec_dir / "trace.txt", meta.get("levelfinish_frame"))
    r.update(gate_r=physics_ok and rr["first_difference"] is None and rr["retail_lines"] > 0,
             retail_lines=rr["retail_lines"], retail_first_difference=rr["first_difference"],
             retail_missing=rr["missing"])
    r.update({
         "end_reason": done.get("end_reason"), "frames_played": done.get("frames_played"),
         "finish_frame": done.get("finish_frame"), "retail_finish": meta.get("levelfinish_frame"),
         "sr_ms": done.get("sr_ms"), "retail_sr": meta.get("sr_double_final"),
         "sr_at_finish": done.get("sr_at_finish"), "retail_sr_at_finish": meta.get("sr_double_at_levelfinish"),
         "tail": done.get("sr_tail_frames"), "retail_tail": meta.get("sr_tail_frames"),
         "trace_hash": done.get("trace_hash"), "frames_per_second": done.get("frames_per_second"),
         "boot_seconds": done.get("boot_seconds")})
    # Headless HS (BML+'s Points + Lives x LifeBonus) of the last record: reported, not judged (design 8.6).
    data = (dest / "trace.bin").read_bytes() if (dest / "trace.bin").exists() else b""
    if len(data) >= TRACE_HEADER.size + RECORD.size:
        last = record(RECORD.unpack_from(data, len(data) - RECORD.size))
        r["hs"] = last["points"] + last["lives"] * last["life_bonus"]
    r["retail_hs"] = meta.get("hs_bml")
    last_n = (done.get("frames_played") or 0) + (done.get("sr_tail_frames") or 0)
    r["events"] = compare_events(read_events(dest / "events.bin"), rec_dir / "events.txt", last_n) \
        if (dest / "events.bin").exists() else {}
    if meta.get("levelfinish_frame"):
        r["gate_b_finish"] = done.get("finish_frame") == meta["levelfinish_frame"]
        r["gate_b_sr"] = (done.get("sr_ms") == meta.get("sr_double_final") and
                          done.get("sr_at_finish") == meta.get("sr_double_at_levelfinish") and
                          done.get("sr_tail_frames") == meta.get("sr_tail_frames"))
    else:   # GameOver records: no finish, and the host plays the whole input (SimTool's scheme)
        r["gate_b_finish"] = done.get("finish_frame") == -1
        r["gate_b_sr"] = None
    r["gate_b_events"] = all(v["equal"] for v in r["events"].values())
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("--plain", type=Path, help="gate_simtool.py's output directory (GATE A)")
    ap.add_argument("--same-as", type=Path, help="another gate_host.py output directory (GATE X)")
    ap.add_argument("--physics", choices=["source", "2002"], help="passed to the engine and required in done.json")
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--only")
    ap.add_argument("extra", nargs="*", help="engine arguments (after --)")
    a = ap.parse_args()
    a.out = a.out.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    recs = sorted(p for p in a.reference.iterdir() if (p / "meta.json").exists())
    if a.only:
        keep = set(a.only.split(","))
        recs = [p for p in recs if p.name in keep]
    exe = str(Path(a.exe).resolve())
    results = []
    with cf.ThreadPoolExecutor(a.j) as pool:
        plain = a.plain.resolve() if a.plain else None
        same = a.same_as.resolve() if a.same_as else None
        for r in pool.map(lambda p: run_one(exe, a.root, p, plain, same, a.physics, a.out, a.extra), recs):
            results.append(r)
            ev = ",".join(k for k, v in r["events"].items() if not v["equal"]) or "events equal"
            tags = [] if r["physics_ok"] else [f"rc {r['rc']} physics {r['physics']}"]
            if plain:
                tags.append(f"A-{'PASS' if r['gate_a'] else 'FAIL'} lines {r['lines']}" +
                            ("" if r["first_difference"] is None else f" first diff line {r['first_difference']['line']}"))
            if same:
                tags.append(f"X-{'PASS' if r['gate_x'] else 'FAIL'}" +
                            ("" if r["same_first_difference"] is None else f" first diff {r['same_first_difference']}"))
            tags.append(f"R-{'PASS' if r['gate_r'] else 'FAIL'} {r['retail_lines']}" +
                        ("" if r["retail_first_difference"] is None else
                         f" first diff {r['retail_first_difference']}{' (missing)' if r['retail_missing'] else ''}"))
            print(f"{r['record']:<24} {' | '.join(tags)} | finish {r['finish_frame']}/{r['retail_finish']} SR {r['sr_ms']}/{r['retail_sr']}"
                  f" tail {r['tail']}/{r['retail_tail']} HS {r.get('hs')}/{r['retail_hs']} | {ev}{' (not judged)' if not r['judged'] else ''}",
                  flush=True)
    (a.out / "summary.json").write_text(json.dumps(results, indent=1))
    judged = [r for r in results if r["judged"]]
    print((f"GATE A {sum(r['gate_a'] for r in results)}/{len(results)}; " if a.plain else "") +
          (f"GATE X {sum(r['gate_x'] for r in results)}/{len(results)}; " if a.same_as else "") +
          f"GATE R {sum(r['gate_r'] for r in judged)}/{len(judged)} (judged); "
          f"GATE B finish {sum(bool(r['gate_b_finish']) for r in judged)}/{len(judged)}, "
          f"SR {sum(bool(r['gate_b_sr']) for r in judged if r['gate_b_sr'] is not None)}/"
          f"{sum(r['gate_b_sr'] is not None for r in judged)}, "
          f"events {sum(r['gate_b_events'] for r in judged)}/{len(judged)} (judged records); "
          f"runs not exiting 0: {', '.join(r['record'] for r in results if r['rc'] != 0) or 'none'}")
    # Events are reported, not judged (docs/engine.md section 7).
    ok = (all(r["gate_a"] for r in results) if a.plain else True) and \
        (all(r["gate_x"] for r in results) if a.same_as else True) and \
        all(r["gate_r"] and r["gate_b_finish"] and r["gate_b_sr"] is not False for r in judged)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
