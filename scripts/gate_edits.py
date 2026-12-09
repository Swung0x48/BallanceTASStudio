#!/usr/bin/env python3
"""Edits through savestates, checked against runs from frame 0, on the CLI path: for every reference record, one
`btstudio repl` session with savestates on simulates the record and applies seeded edits one after another; after each
edit a fresh `btstudio` process with savestates off simulates the edited record from frame 0. Both must agree.

    python scripts/gate_edits.py --cli BTSTUDIO --engine ENGINE --game-root GAME --reference DIR --out DIR
        [--backend x87soft|phys2002] [-j N] [--only A,B] [--seed N] [--edits N] [--edit-frames N]
        [--savestates SECONDS] [--savestate-budget MB] [--no-verify]

DIR (--reference) holds one directory per record with record.tas and meta.json (its level). The record is copied into
OUT first: the session edits only the copy.
The session (savestates on): open, sim, then per edit: edit --set-keys, wait, trace --raw, events and (unless
--no-verify, and on the phys2002 backend, which keeps no savestates) verify, the re-check from frame 0 that the
session can also run by itself; it ends before the next edit, so no check runs beside a timed edit.
An edit: a key of the arrows (up, down, left, right) held or released for --edit-frames frames (default 50) from a
seeded frame k with the ball under the player's control (between the BALLNAV on and off events of the current trace,
before a game over), at or after the first savestate when there is one: the opposite of the key's value at frame k, so
k is the first changed frame. Edits add up: edit i changes the record as edits 0..i-1 left it.
The check (savestates off): `btstudio edit` writes each edited version to a file (compared byte for byte with the
script's own model of the edit), and a fresh `btstudio repl --savestates off` opens it, simulates it from frame 0 and
writes its raw trace and events.
Required on every edit: the raw traces byte for byte, the events, and the run summary (state, end reason, frames,
finish frame, SR, Energy, HS, deaths, TraceHash, error) equal; no determinism notice and no determinism error in the
session; a lost restore, or a check from frame 0 that differs or cannot run, fails the edit. A restore the engine
refused, or a replay from frame 0 for another reason, is counted, not failed: the product replays then by design.
Reported per record: the edits that continued from a savestate, the edits replayed from frame 0 with the reason, and
the two wall times of each edit (the session's, from the edit to the end of its run; the fresh process's run, engine
start included).
Writes OUT/<record>/ (edit_<i>/session.bin, session_events.json, <record>.tas, off.bin, off_events.json) and
OUT/summary.json; prints one row per edit and one per record; exit 0 only when every edit passes.
"""
import argparse
import concurrent.futures as cf
import json
import random
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "engine" / "tools"
sys.path.insert(0, str(TOOLS))
from tas_raw import unpack  # noqa: E402

KEYS = {"up": 1, "down": 2, "left": 4, "right": 8}   # the bits of the arrows in a record's frames
FRAME = struct.Struct("<fI")
SUMMARY_KEYS = ("state", "end_reason", "frames", "record_frames", "finish_frame", "sr_ms", "sr_f32_ms", "points",
                "lives", "life_bonus", "followers", "hs_headless", "hs_collected", "hs_pending", "deaths", "trace_hash",
                "error", "engine_build")
FAIL_REASONS = ("lost", "fault")   # a restore whose own check failed, a check that found a difference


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
        try:
            return self.p.wait(120)
        except subprocess.TimeoutExpired:
            self.p.kill()   # our own child, by its handle
            return self.p.wait()


def control_frames(events, first, end):
    """The frames in [first, end) with the ball under the player's control: between BALLNAV on and off events, before
    a game over (the CLI's events list)."""
    out, on = [], None
    for e in events:
        if e["kind"] == "game_over":
            end = min(end, e["frame"])
        elif e["kind"] == "ballnav" and e["a"] == 1 and on is None:
            on = e["frame"]
        elif e["kind"] == "ballnav" and e["a"] == 0 and on is not None:
            out += range(max(on + 1, first), min(e["frame"], end))
            on = None
    if on is not None:
        out += range(max(on + 1, first), end)
    return [f for f in out if f < end]


def edit_raw(raw, k, length, bit):
    """The raw frames with `bit` set (held) or cleared (released) on frames [k, k + length): the opposite of its value
    at frame k."""
    b = bytearray(raw)
    n = len(b) // FRAME.size
    _, keys_k = FRAME.unpack_from(b, FRAME.size * k)
    hold = not keys_k & bit
    for f in range(k, min(n, k + length)):
        d, keys = FRAME.unpack_from(b, FRAME.size * f)
        FRAME.pack_into(b, FRAME.size * f, d, (keys | bit) if hold else (keys & ~bit))
    return bytes(b), hold


def cli_once(a, args, cfg, log):
    """One one-shot btstudio command with its own settings directory; its JSON reply."""
    p = subprocess.run([a.cli, "--json", "--config-dir", str(cfg)] + args, stdout=subprocess.PIPE, stderr=log, text=True, encoding="utf-8",
                       timeout=600)
    return json.loads(p.stdout.splitlines()[-1]) if p.stdout.strip() else {"ok": False, "error": {"code": "exit",
                                                                                                    "message": str(p.returncode)}}


def common_args(a, cfg):
    return ["--engine", a.engine, "--game-root", a.game_root, "--backend", a.backend, "--config-dir", str(cfg)]


def fresh_run(a, tas, level, dest, log):
    """The edited record from frame 0 in a fresh process with savestates off: (sim reply, raw trace, events, seconds)."""
    repl = Repl([a.cli, "repl", "--json", "--savestates", "off"] + common_args(a, dest / "cfg-off"), log)
    try:
        opened = repl(f'open "{tas}" --level {level}')
        if not opened["ok"]:
            return opened, b"", None, 0.0
        t0 = time.monotonic()
        sim = repl("sim")
        seconds = time.monotonic() - t0
        trace = repl(f'trace --raw "{dest / "off.bin"}"')
        events = repl("events")
        raw = (dest / "off.bin").read_bytes() if trace["ok"] else b""
        return sim, raw, events, seconds
    finally:
        repl.close()


def check_one(a, rec_dir):
    meta = json.loads((rec_dir / "meta.json").read_text())
    name, level = rec_dir.name, meta["level"]
    dest = a.out / name
    shutil.rmtree(dest, ignore_errors=True)   # never judge a run on an earlier run's files
    dest.mkdir(parents=True)
    copy = dest / f"{name}.tas"
    shutil.copyfile(rec_dir / "record.tas", copy)
    model = unpack(copy.read_bytes())
    r = {"record": name, "level": level, "edits": [], "error": None}
    verify = not a.no_verify and a.backend == "x87soft"   # the 2002 physics keeps no savestates: nothing to verify
    log = open(dest / "cli.log", "w")
    on = ["--savestates", str(a.savestates)] + (["--savestate-budget", str(a.savestate_budget)] if a.savestate_budget else [])
    repl = Repl([a.cli, "repl", "--json"] + on + common_args(a, dest / "cfg-on"), log)
    try:
        opened = repl(f'open "{copy}" --level {level}')
        t0 = time.monotonic()
        sim = repl("sim") if opened["ok"] else opened
        r["first_run_s"] = round(time.monotonic() - t0, 3)
        if not sim["ok"]:
            r["error"] = f"the first run failed: {sim['error']}"
            return r
        s = sim["result"]
        r["frames"], r["engine_build"] = s["frames"], s["engine_build"]
        r["states_after_first_run"] = s.get("savestates", {}).get("states")
        current = copy
        events = repl("events")["result"]["events"]
        played, oldest = s["frames"], s.get("savestates", {}).get("oldest_frame")
        for i in range(a.edits):
            e = {"edit": i}
            r["edits"].append(e)
            # The edit: a seeded frame with the ball under control in the current trace, behind the playhead.
            first = oldest if oldest is not None else 0
            where = control_frames(events, first, played - 1) or control_frames(events, 0, played - 1) \
                or list(range(0, max(1, played - 1)))
            rng = random.Random(f"{a.seed}:{name}:edit:{i}")
            k = rng.choice(where)
            key = rng.choice(sorted(KEYS))
            model, hold = edit_raw(model, k, a.edit_frames, KEYS[key])
            count = min(a.edit_frames, len(model) // FRAME.size - k)
            ops = f"{k}:{k + count} {key}={1 if hold else 0}"
            e.update(k=k, key=key, hold=hold, frames=count)
            edir = dest / f"edit_{i}"
            edir.mkdir()
            # The edited version as a file, written by the CLI's own edit and checked against the model.
            target = edir / f"{name}.tas"
            w = cli_once(a, ["edit", str(current), "--set-keys"] + ops.split() + ["-o", str(target)], dest / "cfg-edit", log)
            if not w["ok"] or unpack(target.read_bytes()) != model:
                e["fail"] = f"the edited file differs from the edit asked for: {w.get('error')}"
                break
            current = target

            # The session: the edit, then its run (continued from a savestate, or from frame 0). The trace's count of
            # determinism errors so far: an edit is judged on what it adds.
            st = repl("status")
            errors = ((st.get("result") or {}).get("records") or [{}])[0].get("determinism_errors") or 0
            t0 = time.monotonic()
            ed = repl("edit --set-keys " + ops)
            wait = repl("wait") if ed["ok"] else ed
            e["session_s"] = round(time.monotonic() - t0, 3)
            if not wait["ok"]:
                e["fail"] = f"the session's run failed: {wait['error']}"
                break
            ws = wait["result"]["records"][0]
            start = ws.get("run_start") or {}
            e.update(from_savestate=bool(start.get("from_savestate")), from_frame=start.get("from_frame"),
                     restore_ms=start.get("restore_ms"), reason=start.get("reason"), reason_text=start.get("reason_text"),
                     session_wall_s=ws.get("wall_s"), states=ws.get("savestates", {}).get("states"),
                     determinism_errors=(ws.get("determinism_errors") or 0) - errors,
                     determinism=[n["text"] for n in ws.get("notices", []) if n["kind"] == "determinism"])
            trace = repl(f'trace --raw "{edir / "session.bin"}"')
            sev = repl("events")
            (edir / "session_events.json").write_text(json.dumps(sev.get("result"), indent=1))
            session_raw = (edir / "session.bin").read_bytes() if trace["ok"] else b""
            if verify:
                v = repl("verify")
                e["verify"] = (v.get("result") or {}).get("check") or (v.get("error") or {}).get("code")
                e["verify_s"] = (v.get("result") or {}).get("wall_s")
                if not v["ok"]:
                    e["verify_error"] = v["error"]["message"]

            # The check: the edited record from frame 0 in a fresh process without savestates.
            osim, off_raw, oev, off_s = fresh_run(a, target, level, edir, log)
            (edir / "off_events.json").write_text(json.dumps((oev or {}).get("result"), indent=1))
            os_ = osim.get("result") or {}
            e["off_s"] = round(off_s, 3)
            e["off_wall_s"] = os_.get("wall_s")
            e["summary_difference"] = [k2 for k2 in SUMMARY_KEYS if ws.get(k2) != os_.get(k2)]
            e["records_equal"] = session_raw == off_raw and len(session_raw) > 0
            e["events_equal"] = (sev.get("result") or {}).get("events") == ((oev or {}).get("result") or {}).get("events") \
                and sev["ok"] and oev is not None and oev["ok"]
            problems = []
            if not osim["ok"]:
                problems.append(f"the run from frame 0 failed: {osim['error']}")
            if not e["records_equal"]:
                problems.append("traces differ")
            if not e["events_equal"]:
                problems.append("events differ")
            if e["summary_difference"]:
                problems.append("summary differs: " + ",".join(e["summary_difference"]))
            if e["determinism_errors"] or e["determinism"]:
                problems.append(f"determinism errors {e['determinism_errors']}: " + "; ".join(e["determinism"]))
            if e["reason"] in FAIL_REASONS:
                problems.append(f"{e['reason']}: {e['reason_text']}")
            if verify and e["verify"] != "passed":
                problems.append(f"check from frame 0: {e['verify']} {e.get('verify_error', '')}".rstrip())
            if problems:
                e["fail"] = "; ".join(problems)
            # The next edit is chosen on this version's trace.
            events = (sev.get("result") or {}).get("events", [])
            played = ws["frames"]
            oldest = ws.get("savestates", {}).get("oldest_frame")
    except Exception as x:   # a REPL that ended, a reply that is not JSON: the record fails, the others go on
        r["error"] = f"{type(x).__name__}: {x}"
    finally:
        repl.close()
        log.close()
    edits = r["edits"]
    r["continued"] = sum(1 for e in edits if e.get("from_savestate"))
    reasons = {}
    for e in edits:
        if "from_savestate" in e and not e["from_savestate"]:
            reasons[e["reason"]] = reasons.get(e["reason"], 0) + 1
    r["replayed"] = reasons
    r["session_s"] = round(sum(e.get("session_s", 0) for e in edits), 3)
    r["off_s"] = round(sum(e.get("off_s", 0) for e in edits), 3)
    r["pass"] = r["error"] is None and len(edits) == a.edits and all("fail" not in e for e in edits)
    return r


def edit_row(name, e):
    if e.get("from_savestate"):
        how = f"savestate {e['from_frame']} ({e['restore_ms'] or 0:.1f} ms)"
    else:
        how = f"frame 0: {e.get('reason')}"
    return (f"  {'ok  ' if 'fail' not in e else 'FAIL'} {name:<26} edit {e['edit']} k {e['k']:>6} {e['key']:<5} "
            f"{'hold' if e['hold'] else 'free'}  {how:<34} session {e.get('session_s', 0):7.3f} s  "
            f"from 0 {e.get('off_s', 0):7.3f} s  check {e.get('verify', '-')}"
            f"{'  ' + e['fail'] if 'fail' in e else ''}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", required=True, help="btstudio executable")
    ap.add_argument("--engine", required=True, help="engine executable (BallanceMMOSimTool with the Studio host)")
    ap.add_argument("--game-root", required=True)
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--backend", choices=["x87soft", "phys2002"], default="x87soft")
    ap.add_argument("-j", type=int, default=1, help="records at a time (each session keeps up to 3 engines: its "
                    "record's, a booted spare and the check from frame 0)")
    ap.add_argument("--only")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--edits", type=int, default=3, help="edits per record")
    ap.add_argument("--edit-frames", type=int, default=50, help="frames each edit changes")
    ap.add_argument("--savestates", type=float, default=2, help="seconds of game time between savestates")
    ap.add_argument("--savestate-budget", type=int, default=0, help="MB of savestates of the session (default: the "
                    "core's)")
    ap.add_argument("--no-verify", action="store_true", help="no check from frame 0 in the session after each edit")
    a = ap.parse_args()
    a.out = a.out.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    a.cli, a.engine = str(Path(a.cli).resolve()), str(Path(a.engine).resolve())
    a.game_root = str(Path(a.game_root).resolve())
    recs = sorted(p.resolve() for p in a.reference.iterdir() if (p / "meta.json").exists())
    if a.only:
        keep = set(a.only.split(","))
        recs = [p for p in recs if p.name in keep]
    results = []
    with cf.ThreadPoolExecutor(a.j) as pool:
        for r in pool.map(lambda p: check_one(a, p), recs):
            results.append(r)
            for e in r["edits"]:
                print(edit_row(r["record"], e), flush=True)
            replayed = ", ".join(f"{k} {v}" for k, v in sorted(r["replayed"].items())) or "none"
            print(f"{'PASS' if r['pass'] else 'FAIL'} {r['record']:<26} continued {r['continued']}/{len(r['edits'])}, "
                  f"replayed from frame 0: {replayed}; session {r['session_s']:.3f} s, from 0 {r['off_s']:.3f} s"
                  f"{'  ' + r['error'] if r['error'] else ''}", flush=True)
    (a.out / "summary.json").write_text(json.dumps(results, indent=1))
    edits = [e for r in results for e in r["edits"]]
    builds = sorted({r.get("engine_build") for r in results if r.get("engine_build")})
    print(f"engine {', '.join(builds)}; seed {a.seed}; edits {len(edits)}, equal "
          f"{sum('fail' not in e for e in edits)}, continued from a savestate "
          f"{sum(1 for e in edits if e.get('from_savestate'))}; PASS {sum(r['pass'] for r in results)}/{len(results)}")
    return 0 if results and all(r["pass"] for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
