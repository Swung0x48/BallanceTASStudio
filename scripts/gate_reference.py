#!/usr/bin/env python3
"""The reference gate through the CLI path (design 8.6, 16): every reference record is simulated by `btstudio`
(the REPL: open, sim, trace --raw, events, so every check reads one run) and compared with the engine's batch run of
the same record and with the retail results.

    python scripts/gate_reference.py --cli BTSTUDIO --engine ENGINE --game-root GAME --reference DIR --out DIR
        [--backend x87soft|phys2002] [-j N] [--only A,B] [--snapshots off|on|SECONDS]

DIR (--reference) holds one directory per record: record.tas, meta.json, trace.txt (the retail ball trace).
Per record:
  batch   ENGINE --studio-host --batch ... --stop-at-gameover (the stop rules the core's runs use). The CLI run must
          equal it: every trace record byte for byte and the same count, the run summary (end reason, frames, finish
          frame, SR, TraceHash), the events, and the ball trace text (the CLI's records written as SimTool
          --tas-trace lines) byte for byte against the batch trace.txt.
  retail  (judged records) the LevelFinish frame, the final SR and the SR at LevelFinish (the last record's sr_ms)
          equal meta.json, and the ball trace equals the retail trace.txt on every retail line through LevelFinish.
          The SR tail frame count is not checked: the core does not receive it (bts_msg_done has no field for it).
Judged and not judged as in engine/tools/gate_simtool.py. CLI = batch is required on every record.
Headless HS is shown, never judged, in two parts: the collected score (points + lives x life_bonus + 100 x level)
against meta's hs_mod, and the total with the small score balls still in flight (20 each) against meta's hs, the
game's final score.
--snapshots is given to every `btstudio repl` (default: not given, so the CLI's own default, on with the fresh
config folder each record gets): the CLI run then keeps snapshots while it plays and must still equal the batch run;
the run summary's snapshots block is kept in the record's summary entry (`snapshots`).
Writes OUT/<record>/ and OUT/summary.json, prints one row per record; exit 0 only when every required check passes.
"""
import argparse
import concurrent.futures as cf
import json
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "engine" / "tools"
sys.path.insert(0, str(TOOLS))
from compare_traces import load  # noqa: E402
from gate_host import read_events  # noqa: E402
from gate_simtool import NOT_JUDGED  # noqa: E402
from read_trace import RECORD, TRACE_HEADER, record  # noqa: E402
from tas_raw import unpack  # noqa: E402

BALL_NAMES = {1: "Ball_Wood", 2: "Ball_Stone", 3: "Ball_Paper"}   # bts_ball_type -> the CK name SimTool prints
END_NAMES = {0: "input", 1: "finish", 2: "gameover", 3: "end_frame", 4: "cancelled", 5: "error"}
BTS_TF_BALL = 1


def text_lines(raw):
    """SimTool --tas-trace's lines for the records that have a ball, as the host's --trace-text writes them."""
    out = []
    for i in range(len(raw) // RECORD.size):
        r = record(RECORD.unpack_from(raw, i * RECORD.size))
        if r["flags"] & BTS_TF_BALL:
            out.append(f"{r['frame'] + 1} {BALL_NAMES.get(r['ball_type'], '?')}" +
                       "".join(" %.9g" % v for v in r["ball_matrix"]) + "\n")
    return "".join(out)


def first_record_difference(a, b):
    """(frame, [fields]) of the first differing record of two raw record arrays, or None."""
    for i in range(min(len(a), len(b)) // RECORD.size):
        x, y = a[i * RECORD.size:(i + 1) * RECORD.size], b[i * RECORD.size:(i + 1) * RECORD.size]
        if x != y:
            rx, ry = record(RECORD.unpack_from(x)), record(RECORD.unpack_from(y))
            return i, [k for k in rx if rx[k] != ry[k]] or ["reserved bytes"]
    return None


class Repl:
    """btstudio repl --json, one command per line; every reply is one JSON line."""

    def __init__(self, args, log):
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, text=True,
                                  encoding="utf-8")
        self.read()   # the repl's own ready object

    def read(self):
        line = self.p.stdout.readline()
        if not line:
            raise RuntimeError(f"btstudio repl ended (exit {self.p.wait()})")
        return json.loads(line)

    def __call__(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self.read()

    def close(self):
        try:
            self.p.stdin.write("quit\n")
            self.p.stdin.close()
        except OSError:   # the REPL is already gone
            pass
        return self.p.wait(60)


def run_batch(a, rec_dir, level, dest):
    raw = dest / "record.raw"
    raw.write_bytes(unpack((rec_dir / "record.tas").read_bytes()))
    out = dest / "batch"
    out.mkdir()
    cmd = [a.engine, "--studio-host", "--batch", "--tas", str(raw), "--level", str(level), "--root", a.game_root,
           "--out", str(out), "--trace-text", str(out / "trace.txt"), "--stop-at-gameover"]
    if a.backend == "x87soft":
        cmd.append("--interpret")   # the batch run has no prepared script code; it makes its own
    with open(out / "host.log", "w") as log:
        rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=1800).returncode
    done = json.loads((out / "done.json").read_text()) if (out / "done.json").exists() else {}
    trace = (out / "trace.bin").read_bytes()[TRACE_HEADER.size:] if (out / "trace.bin").exists() else b""
    events = read_events(out / "events.bin") if (out / "events.bin").exists() else []
    text = (out / "trace.txt").read_text() if (out / "trace.txt").exists() else ""
    return rc, done, trace, events, text


def run_cli(a, rec_dir, level, dest):
    """The CLI's run: (sim reply, raw records, events reply)."""
    with open(dest / "cli.log", "w") as log:
        ss = ["--snapshots", a.snapshots] if a.snapshots else []
        repl = Repl([a.cli, "repl", "--json"] + ss + ["--engine", a.engine, "--game-root", a.game_root,
                     "--backend", a.backend, "--config-dir", str(dest / "cfg")], log)
        try:
            opened = repl(f'open "{rec_dir / "record.tas"}" --level {level}')
            if not opened["ok"]:
                return opened, b"", None
            sim = repl("sim")
            if not sim["ok"]:
                return sim, b"", None
            trace = repl(f'trace --raw "{dest / "cli.bin"}"')
            events = repl("events")
            if not trace["ok"]:
                return trace, b"", events
            return sim, (dest / "cli.bin").read_bytes(), events
        finally:
            repl.close()


def check_one(a, rec_dir):
    meta = json.loads((rec_dir / "meta.json").read_text())
    name, level = rec_dir.name, meta["level"]
    dest = a.out / name
    shutil.rmtree(dest, ignore_errors=True)   # never judge a run on an earlier run's files
    dest.mkdir(parents=True)
    t0 = time.monotonic()
    sim, raw, events = run_cli(a, rec_dir, level, dest)
    cli_seconds = time.monotonic() - t0
    rc, done, braw, bevents, btext = run_batch(a, rec_dir, level, dest)
    s = sim.get("result") or {}
    r = {"record": name, "level": level, "judged": name not in NOT_JUDGED, "note": NOT_JUDGED.get(name, ""),
         "cli_ok": sim["ok"], "cli_error": sim.get("error"), "state": s.get("state"), "end_reason": s.get("end_reason"),
         "frames": s.get("frames"), "record_frames": s.get("record_frames"), "finish_frame": s.get("finish_frame"),
         "sr_ms": s.get("sr_ms"), "trace_hash": s.get("trace_hash"), "hs_headless": s.get("hs_headless"),
         "hs_collected": s.get("hs_collected"), "hs_pending": s.get("hs_pending"),
         "determinism_errors": s.get("determinism_errors"), "engine_build": s.get("engine_build"),
         "wall_s": s.get("wall_s"), "cli_seconds": round(cli_seconds, 2), "batch_rc": rc,
         "snapshots": s.get("snapshots")}
    (dest / "cli.trace.txt").write_text(text_lines(raw))

    # CLI against batch: the same engine build, the same input, the same stop rules.
    diff = first_record_difference(raw, braw)
    summary_diff = [k for k, mine, theirs in (
        ("end_reason", s.get("end_reason"), END_NAMES.get(done.get("end_reason"))),
        ("frames", s.get("frames"), done.get("frames_played")),
        ("finish_frame", s.get("finish_frame"), None if done.get("finish_frame", -1) < 0 else done["finish_frame"]),
        ("sr_ms", s.get("sr_ms"), None if done.get("sr_ms", -1) < 0 else done["sr_ms"]),
        ("trace_hash", s.get("trace_hash"), done.get("trace_hash"))) if mine != theirs]
    ev = [(e["kind"].upper(), e["n"], e["a"], e["b"], e["text"]) for e in (events or {}).get("result", {}).get("events", [])]
    r.update(batch_frames=len(braw) // RECORD.size, records_equal=raw == braw and len(raw) > 0,
             first_record_difference=diff, summary_difference=summary_diff, events_equal=events is not None and ev == bevents,
             events=len(ev), batch_events=len(bevents), text_equal=text_lines(raw) == btext and btext != "")
    r["batch_equal"] = (sim["ok"] and rc == 0 and r["records_equal"] and not summary_diff and r["events_equal"]
                        and r["text_equal"])

    # CLI against retail.
    last = record(RECORD.unpack_from(raw, len(raw) - RECORD.size)) if raw else None
    r["sr_at_finish"] = last["sr_ms"] if last and s.get("finish_frame") is not None else None
    r["retail_finish"] = meta.get("levelfinish_frame")
    r["retail_sr"] = meta.get("sr_double_final") if meta.get("levelfinish_frame") else None
    r["retail_sr_at_finish"] = meta.get("sr_double_at_levelfinish") if meta.get("levelfinish_frame") else None
    r["retail_hs_mod"] = meta.get("hs_mod")
    r["retail_hs"] = meta.get("hs")
    r["finish_ok"] = s.get("finish_frame") == r["retail_finish"]
    r["sr_ok"] = r["sr_ms"] == r["retail_sr"] and r["sr_at_finish"] == r["retail_sr_at_finish"] \
        if r["retail_finish"] else None
    retail = load(rec_dir / "trace.txt")
    mine = load(dest / "cli.trace.txt")
    until = meta.get("levelfinish_frame") or (max(retail) if retail else None)
    keys = sorted(k for k in retail if until is None or k <= until)
    first = next((k for k in keys if mine.get(k) != retail[k]), None)
    r.update(retail_lines=len(keys), retail_first_difference=first, retail_missing=first is not None and first not in mine)
    r["retail_ok"] = sim["ok"] and first is None and len(keys) > 0 and r["finish_ok"] and r["sr_ok"] is not False
    r["pass"] = r["batch_equal"] and (not r["judged"] or r["retail_ok"])
    return r


def row(r):
    def same(x, y):
        return "=" if x == y else f"{x}/{y}"
    if r["records_equal"] and not r["summary_difference"] and r["events_equal"] and r["text_equal"]:
        batch = "equal"
    elif r["first_record_difference"]:
        f, fields = r["first_record_difference"]
        batch = f"frame {f}: {','.join(fields[:3])}"
    else:
        batch = ",".join(r["summary_difference"] + [k for k in ("records_equal", "events_equal", "text_equal")
                                                    if not r[k]]) + f" ({r['frames']}/{r['batch_frames']})"
    retail = "equal" if r["retail_first_difference"] is None else \
        f"n {r['retail_first_difference']}{' missing' if r['retail_missing'] else ''}"
    sr = "-" if r["retail_sr"] is None else ("=" if r["sr_ok"] else f"{r['sr_ms']}/{r['retail_sr']}")
    tag = "PASS" if r["pass"] else "FAIL"
    end = r["end_reason"] if r["state"] == "complete" else (r["state"] or "error")
    return (f"{tag} {'j' if r['judged'] else '-'} {r['record']:<26} {end:<8} {str(r['frames']):>6} "
            f"{same(r['finish_frame'], r['retail_finish']):>13} {sr:>5} {retail + ' ' + str(r['retail_lines']):>12}  "
            f"{batch:<22} {same(r['hs_collected'], r['retail_hs_mod']):>11} {same(r['hs_headless'], r['retail_hs']):>11} "
            f"{r['wall_s'] or 0:6.2f}"
            f"{'  ' + r['note'] if r['note'] else ''}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", required=True, help="btstudio executable")
    ap.add_argument("--engine", required=True, help="engine executable (BallanceMMOSimTool with the Studio host)")
    ap.add_argument("--game-root", required=True)
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--backend", choices=["x87soft", "phys2002"], default="x87soft")
    ap.add_argument("-j", type=int, default=3, help="records at a time (each REPL keeps a spare engine booted)")
    ap.add_argument("--only")
    ap.add_argument("--snapshots", help="off, on or SECONDS, given to every btstudio repl (default: not given)")
    a = ap.parse_args()
    a.out = a.out.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    a.cli, a.engine = str(Path(a.cli).resolve()), str(Path(a.engine).resolve())
    a.game_root = str(Path(a.game_root).resolve())
    recs = sorted(p.resolve() for p in a.reference.iterdir() if (p / "meta.json").exists())
    if a.only:
        keep = set(a.only.split(","))
        recs = [p for p in recs if p.name in keep]
    print("     j record                     end      frames  finish cli/ret    SR  retail n<=fin  "
          "CLI vs batch           collected       total wall_s", flush=True)
    results = []
    with cf.ThreadPoolExecutor(a.j) as pool:
        for r in pool.map(lambda p: check_one(a, p), recs):
            results.append(r)
            print(row(r), flush=True)
    (a.out / "summary.json").write_text(json.dumps(results, indent=1))
    judged = [r for r in results if r["judged"]]
    builds = sorted({r["engine_build"] for r in results if r["engine_build"]})
    print(f"engine {', '.join(builds)}; CLI = batch {sum(r['batch_equal'] for r in results)}/{len(results)}; "
          f"retail {sum(r['retail_ok'] for r in judged)}/{len(judged)} judged (LevelFinish "
          f"{sum(r['finish_ok'] for r in judged)}, SR {sum(bool(r['sr_ok']) for r in judged)}, ball trace "
          f"{sum(r['retail_first_difference'] is None for r in judged)}); PASS {sum(r['pass'] for r in results)}/{len(results)}")
    finished = [r for r in judged if r["retail_finish"] and r["retail_hs"] is not None]
    print(f"HS (not judged), {len(finished)} judged records that finish: collected = hs_mod "
          f"{sum(r['hs_collected'] == r['retail_hs_mod'] for r in finished)}, total = hs "
          f"{sum(r['hs_headless'] == r['retail_hs'] for r in finished)}")
    return 0 if all(r["pass"] for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
