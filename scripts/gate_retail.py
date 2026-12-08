#!/usr/bin/env python3
"""The first gate of retail playback (docs/retail-design.md 9, "The 11.2 gate"): every reference record is played in
the original game through `btstudio retail play` and judged as scripts/gate_reference.py judges the headless engine.

    python scripts/gate_retail.py --cli BTSTUDIO --copies DIR[,DIR...] --reference DIR --out DIR
        [--repeat 3] [--only A,B] [--mod FILE] [--headless DIR] [--run-delay-ms N] [--timeout S] [--compare SUMMARY]

DIR (--reference) holds one directory per record: record.tas, meta.json, trace.txt and events.txt (the retail
recordings). Each copy is a development copy of the game with the mod installed (scripts/retail_copy.py); one worker
per copy plays one record at a time, so each copy runs at most one Player.exe. runtime/game is refused.

Judged (the records not in engine/tools/gate_simtool.py NOT_JUDGED, 32), per run, as gate_reference.py check_one:
  the LevelFinish frame equals meta.json, the final SR and the SR at LevelFinish equal meta.json as doubles, and
  every reference trace.txt line with n <= LevelFinish equals the run's line (one way: the run's extra lines, and its
  line at n = LevelFinish, are not judged). A record passes when more than half of its runs pass (2 of 3); the gate
  passes when every judged record passes, and only then is the exit code 0.
Reported, never judged: events per kind against events.txt (engine/tools/gate_host.py compare_events), the SR tail
  frames, frames against executed_frames, HS (null while the mod reads none), delta mismatches, keyboard blocks, the
  cold values at frame 0 (4 and 3560118427), whether the repeats' records are byte-equal, the game's windows (visible,
  foreground) sampled every 50 ms, and with --headless (a gate_reference.py output directory, --backend phys2002) the
  first line where the headless run's ball trace differs from this run's.

Safety: a copy whose Player.exe already runs is refused; after every run no Player.exe of the copy may be left (the
gate stops and names the PID; it never kills one); a run that never reached the game's HELLO (a crash at start, for
example d3d8.dll under an overlay hook), two failed runs in a row on one copy, a visible game window or a change of
the mod build, the BML+ or the player version stops the gate. Every run gets a fresh --config-dir under OUT, and
BTS_ENGINE, BTS_GAME_ROOT and BTS_REFERENCE_DIR are removed from its environment.

Writes OUT/<record>/run<k>/ (result.json, trace.txt, events.json, cli.log; trace.raw of the first run, and of a
later run only when its records differ from the first run's) and OUT/summary.json; --compare prints, per record,
what changed against an earlier summary.json.
"""
import argparse
import concurrent.futures as cf
import ctypes
import ctypes.wintypes as w
import datetime
import hashlib
import json
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "engine" / "tools"))
from compare_traces import load  # noqa: E402
from gate_host import compare_events  # noqa: E402
from gate_simtool import NOT_JUDGED  # noqa: E402

COLD = (4, 3560118427)   # next_movement_check and IVP_RAND_SEED of a freshly started game (docs/engine.md)


# ---- processes and windows of a copy's Player.exe (read only) ----

class ProcessEntry(ctypes.Structure):
    _fields_ = [("dwSize", w.DWORD), ("cntUsage", w.DWORD), ("th32ProcessID", w.DWORD),
                ("th32DefaultHeapID", ctypes.c_void_p), ("th32ModuleID", w.DWORD), ("cntThreads", w.DWORD),
                ("th32ParentProcessID", w.DWORD), ("pcPriClassBase", ctypes.c_long), ("dwFlags", w.DWORD),
                ("szExeFile", ctypes.c_wchar * 260)]


def same_path(a, b):
    return os.path.normcase(os.path.abspath(a)) == os.path.normcase(os.path.abspath(b))


def image_of(pid):
    k32 = ctypes.windll.kernel32
    h = k32.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return ""
    try:
        buf = ctypes.create_unicode_buffer(32768)
        n = w.DWORD(32768)
        return buf.value if k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)) else ""
    finally:
        k32.CloseHandle(h)


def players_of(exe):
    """PIDs of running processes whose image is exactly this Player.exe (another copy's games are not matched)."""
    k32 = ctypes.windll.kernel32
    k32.CreateToolhelp32Snapshot.restype = ctypes.c_void_p
    snap = k32.CreateToolhelp32Snapshot(2, 0)   # TH32CS_SNAPPROCESS
    pids = []
    e = ProcessEntry()
    e.dwSize = ctypes.sizeof(ProcessEntry)
    ok = k32.Process32FirstW(ctypes.c_void_p(snap), ctypes.byref(e))
    while ok:
        if e.szExeFile.lower() == "player.exe" and same_path(image_of(e.th32ProcessID), exe):
            pids.append(e.th32ProcessID)
        ok = k32.Process32NextW(ctypes.c_void_p(snap), ctypes.byref(e))
    k32.CloseHandle(ctypes.c_void_p(snap))
    return pids


class WindowSampler(threading.Thread):
    """Every 50 ms: is a window of one of the copies' Player.exe visible, or in the foreground. Read only."""

    def __init__(self, exes):
        super().__init__(daemon=True)
        self.exes = [os.path.normcase(os.path.abspath(e)) for e in exes]
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.counts = {}   # exe -> [samples, foreground, visible]
        self.cache = {}

    def mine(self, hwnd):
        pid = w.DWORD()
        ctypes.windll.user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value not in self.cache:
            self.cache[pid.value] = os.path.normcase(image_of(pid.value))
        img = self.cache[pid.value]
        return img if img in self.exes else None

    def run(self):
        u32 = ctypes.windll.user32
        proc = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
        while not self.stop.wait(0.05):
            visible = set()

            def cb(hwnd, _):
                if u32.IsWindowVisible(hwnd):
                    img = self.mine(hwnd)
                    if img:
                        visible.add(img)
                return True

            u32.EnumWindows(proc(cb), 0)
            fg = u32.GetForegroundWindow()
            front = self.mine(fg) if fg else None
            with self.lock:
                for e in self.exes:
                    c = self.counts.setdefault(e, [0, 0, 0])
                    c[0] += 1
                    c[1] += front == e
                    c[2] += e in visible
            if len(self.cache) > 4096:   # pids are reused; keep the cache small and fresh
                self.cache.clear()

    def take(self, exe):
        """[samples, foreground, visible] since the last take for this copy."""
        with self.lock:
            return self.counts.pop(os.path.normcase(os.path.abspath(exe)), [0, 0, 0])


# ---- one run ----

class Stop(Exception):
    """A condition that ends the whole gate (no further game is started)."""


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def play(a, copy, rec_dir, meta, dest):
    """One `btstudio retail play`; returns the CLI's JSON object (or a stand-in when it printed none)."""
    shutil.rmtree(dest, ignore_errors=True)   # never judge a run on an earlier run's files
    dest.mkdir(parents=True)
    cmd = [a.cli, "--json", "--config-dir", str(dest / "cfg"), "--timeout", str(a.timeout), "retail", "play",
           str(rec_dir / "record.tas"), "--level", str(meta["level"]), "--copy", str(copy),
           "--raw", str(dest / "trace.raw"), "--trace-text", str(dest / "trace.txt"),
           "--events", str(dest / "events.json")]
    if a.mod:
        cmd += ["--mod", a.mod]
    if a.run_delay_ms:
        cmd += ["--run-delay-ms", str(a.run_delay_ms)]
    env = {k: v for k, v in os.environ.items() if k.upper() not in ("BTS_ENGINE", "BTS_GAME_ROOT", "BTS_REFERENCE_DIR")}
    env["TMP"] = env["TEMP"] = str(a.tmp)
    t0 = time.monotonic()
    with open(dest / "cli.log", "w") as log:
        try:
            p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=log, text=True, encoding="utf-8", env=env,
                               timeout=a.timeout + 60)
            out, rc = p.stdout, p.returncode
        except subprocess.TimeoutExpired:
            out, rc = "", None
    seconds = time.monotonic() - t0
    (dest / "result.json").write_text(out or "")
    try:
        reply = json.loads(out.strip().splitlines()[-1])
    except (ValueError, IndexError):
        reply = {"ok": False, "result": None, "error": {"code": "no_reply", "message": f"exit {rc}, no JSON"}}
    reply["_rc"], reply["_seconds"] = rc, round(seconds, 2)
    return reply


def judge(rec_dir, meta, dest, reply):
    """The judged checks of one run, as gate_reference.py check_one, plus the reported fields."""
    s = reply.get("result") or {}
    r = {"ok": reply.get("ok"), "rc": reply["_rc"], "seconds": reply["_seconds"],
         "error": (reply.get("error") or {}).get("message") if not reply.get("ok") else None}
    for k in ("state", "end_reason", "frames", "record_frames", "finish_frame", "sr_ms", "sr_at_finish",
              "sr_tail_frames", "hs", "followers", "bml_hs", "trace_hash", "delta_mismatches", "key_blocked_frames",
              "fpu_restores", "movement_check_0", "rand_seed_0", "menu_wait_ms", "launch_s", "level_load_s", "run_s",
              "frames_per_second", "wall_s", "engine_build", "mod_build", "bml_version", "player_version"):
        r[k] = s.get(k)
    if s.get("error"):
        r["error"] = s["error"]
    finish = meta.get("levelfinish_frame")
    r["finish_ok"] = r["finish_frame"] == finish
    r["sr_ok"] = (r["sr_ms"] == meta.get("sr_double_final") and r["sr_at_finish"] == meta.get("sr_double_at_levelfinish")
                  ) if finish else None
    retail = load(rec_dir / "trace.txt")
    mine = load(dest / "trace.txt") if (dest / "trace.txt").exists() else {}
    until = finish or (max(retail) if retail else None)
    keys = sorted(k for k in retail if until is None or k <= until)
    first = next((k for k in keys if mine.get(k) != retail[k]), None)
    r.update(lines=len(keys), first_difference=first, missing=first is not None and first not in mine)
    r["pass"] = (r["state"] == "ended" and first is None and len(keys) > 0 and r["finish_ok"]
                 and r["sr_ok"] is not False)

    # Reported only.
    r["tail_ok"] = r["sr_tail_frames"] == meta.get("sr_tail_frames")
    r["frames_ok"] = r["frames"] == meta.get("executed_frames")
    r["cold"] = (r["movement_check_0"], r["rand_seed_0"]) == COLD
    hs = r["hs"]
    r["hs_ok"] = None if hs is None or meta.get("hs") is None else hs == meta["hs"]
    r["hs_mod_ok"] = None if hs is None or r["followers"] is None or meta.get("hs_mod") is None else \
        hs - 20 * r["followers"] == meta["hs_mod"]
    events = []
    if (dest / "events.json").exists():
        try:
            events = json.loads((dest / "events.json").read_text(encoding="utf-8"))["events"]
        except (ValueError, KeyError):
            events = []
    ev = [(e["kind"].upper(), e["n"], e["a"], e["b"], e["text"]) for e in events]
    kinds = compare_events(ev, rec_dir / "events.txt", 10 ** 9)
    r["events"] = {k: v for k, v in kinds.items() if not v["equal"]}
    r["event_kinds"], r["event_kinds_equal"] = len(kinds), sum(v["equal"] for v in kinds.values())
    r["raw_sha256"] = sha256(dest / "trace.raw") if (dest / "trace.raw").exists() else None
    return r, mine


def headless_difference(a, name, mine):
    """First n where the headless run's ball trace (gate_reference.py's cli.trace.txt) differs from this run's."""
    if not a.headless:
        return None
    path = a.headless / name / "cli.trace.txt"
    if not path.exists():
        return "missing"
    hl = load(path)
    keys = sorted(set(hl) | set(mine))
    return next((k for k in keys if hl.get(k) != mine.get(k)), None)


# ---- the gate ----

def worker(a, copy, jobs, results, sampler, state):
    exe = Path(copy) / "Bin" / "Player.exe"
    failed_in_row = 0
    while not state["stop"]:
        try:
            rec_dir, meta, k = jobs.get_nowait()
        except queue.Empty:
            return
        left = players_of(exe)
        if left:
            raise Stop(f"{copy}: Player.exe of the copy already runs (PID {', '.join(map(str, left))}); not started")
        dest = a.out / rec_dir.name / f"run{k}"
        sampler.take(exe)
        reply = play(a, copy, rec_dir, meta, dest)
        for _ in range(100):   # the CLI closes its handle before it exits; the game may take a moment to go
            left = players_of(exe)
            if not left:
                break
            time.sleep(0.1)
        samples, front, visible = sampler.take(exe)
        r, mine = judge(rec_dir, meta, dest, reply)
        r.update(record=rec_dir.name, run=k, copy=str(copy), window_samples=samples, foreground_samples=front,
                 visible_samples=visible, headless_difference=headless_difference(a, rec_dir.name, mine))
        with state["lock"]:
            first = results.get(rec_dir.name, {}).get(1)
            if k > 1 and first and first.get("raw_sha256") and first["raw_sha256"] == r["raw_sha256"]:
                (dest / "trace.raw").unlink()   # the same bytes as run 1's: keep one copy (the hash is kept)
                (dest / "trace.txt").unlink()
            results.setdefault(rec_dir.name, {})[k] = r
            pin = state.setdefault("pin", {key: r[key] for key in ("mod_build", "bml_version", "player_version")
                                           if r[key]})
            changed = [key for key in pin if r[key] and r[key] != pin[key]]
        print(run_line(r), flush=True)
        if left:
            raise Stop(f"{copy}: a Player.exe of the copy is still running 10 s after the run (PID "
                       f"{', '.join(map(str, left))}); stop it by its PID before the next gate")
        if visible:
            raise Stop(f"{copy}: a window of the game was visible in {visible} samples")
        if changed:
            raise Stop(f"{copy}: {', '.join(changed)} changed during the gate ({pin} before)")
        if not r["engine_build"]:
            raise Stop(f"{copy}: the game never reached the mod's HELLO ({r['error']}); look for a crash at start "
                       "(an overlay hook crashes d3d8.dll) before running again")
        failed_in_row = failed_in_row + 1 if r["state"] != "ended" else 0
        if failed_in_row >= 2:
            raise Stop(f"{copy}: two failed runs in a row ({r['error']})")


def run_line(r):
    diff = "equal" if r["first_difference"] is None else \
        f"n {r['first_difference']}{' missing' if r['missing'] else ''}"
    sr = "-" if r["sr_ok"] is None else ("=" if r["sr_ok"] else f"{r['sr_ms']}/{r['sr_at_finish']}")
    return (f"  {'pass' if r['pass'] else 'FAIL'} {r['record']:<26} run {r['run']} {str(r['end_reason']):<8} "
            f"{str(r['frames']):>6} fin {'-' if r['finish_frame'] is None else r['finish_frame']:>6} SR {sr:<3} "
            f"trace {diff:<12} "
            f"events {r['event_kinds_equal']}/{r['event_kinds']} tail {r['sr_tail_frames']} "
            f"cold {'y' if r['cold'] else 'n'} fg {r['foreground_samples']}/{r['window_samples']} "
            f"{r['seconds']:.1f}s{'  ' + str(r['error']) if r['error'] else ''}")


def record_result(name, meta, runs, repeat):
    judged = name not in NOT_JUDGED
    passed = sum(r["pass"] for r in runs.values())
    hashes = {r["raw_sha256"] for r in runs.values()}
    ok = passed * 2 > repeat
    majority = [k for k, r in runs.items() if r["pass"] == ok]
    out = {"record": name, "level": meta["level"], "judged": judged, "note": NOT_JUDGED.get(name, ""),
           "runs": len(runs), "passed": passed, "pass": ok if judged else None,
           "outside_majority": {k: r["first_difference"] for k, r in runs.items() if k not in majority},
           "runs_equal": len(hashes) == 1 and None not in hashes and len(runs) == repeat,
           "finish_ok": all(r["finish_ok"] for r in runs.values()),
           "sr_ok": all(r["sr_ok"] for r in runs.values()) if meta.get("levelfinish_frame") else None,
           "trace_ok": all(r["first_difference"] is None for r in runs.values()),
           "first_difference": sorted({r["first_difference"] for r in runs.values()} - {None}),
           "events_ok": all(not r["events"] for r in runs.values()),
           "tail_ok": all(r["tail_ok"] for r in runs.values()),
           "frames_ok": all(r["frames_ok"] for r in runs.values()),
           "hs_ok": None if any(r["hs_ok"] is None for r in runs.values()) else all(r["hs_ok"] for r in runs.values()),
           "cold": all(r["cold"] for r in runs.values()),
           "delta_mismatches": sum(r["delta_mismatches"] or 0 for r in runs.values()),
           "key_blocked_frames": sum(r["key_blocked_frames"] or 0 for r in runs.values()),
           "headless_difference": sorted({str(r["headless_difference"]) for r in runs.values()}),
           "foreground_samples": sum(r["foreground_samples"] for r in runs.values()),
           "window_samples": sum(r["window_samples"] for r in runs.values()),
           "seconds": [r["seconds"] for r in runs.values()]}
    return out


def row(x, runs, headless_given):
    r1 = runs[min(runs)]
    tag = ("PASS" if x["pass"] else "FAIL") if x["judged"] else "-   "
    trace = "equal" if x["trace_ok"] else "n " + ",".join(map(str, x["first_difference"]))
    sr = "-" if x["sr_ok"] is None else ("=" if x["sr_ok"] else "differs")
    # Printing only (summary.json keeps the values, which --compare reads): "-" where there is nothing to compare.
    fin = "-" if r1["finish_frame"] is None and x["finish_ok"] else "=" if x["finish_ok"] else str(r1["finish_frame"])
    headless = "/".join("equal" if d == "None" else d for d in x["headless_difference"]) if headless_given else "-"
    return (f"{tag} {'j' if x['judged'] else '-'} {x['record']:<26} {x['passed']}/{x['runs']} {str(r1['end_reason']):<8} "
            f"{str(r1['frames']):>6} fin {fin:>6} SR {sr:<7} "
            f"trace {trace:<10} events {'=' if x['events_ok'] else 'differ'} tail {'=' if x['tail_ok'] else 'differs'} "
            f"cold {'y' if x['cold'] else 'n'} repeats {'equal' if x['runs_equal'] else 'DIFFER'} "
            f"headless {headless}{'  ' + x['note'] if x['note'] else ''}")


def compare_with(path, records):
    """Per record, what differs from an earlier summary.json (pass, the judged values, the cold values, the records'
    bytes); the number of runs may differ (the delayed-RUN arm plays each record once against the gate's three)."""
    old = {x["record"]: x for x in json.loads(Path(path).read_text())["records"]}
    keys = ("pass", "finish_ok", "sr_ok", "trace_ok", "first_difference", "events_ok", "tail_ok", "cold", "raw_sha256")
    print(f"against {path}:")
    same = 0
    for x in records:
        o = old.get(x["record"])
        if o is None:
            print(f"  {x['record']}: not in the earlier summary")
            continue
        d = [f"{k} {o.get(k)} -> {x.get(k)}" for k in keys if o.get(k) != x.get(k)]
        same += not d
        if d:
            print(f"  {x['record']}: " + "; ".join(d))
    print(f"  {same}/{len(records)} records the same")
    return same == len(records)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", required=True, help="btstudio executable")
    ap.add_argument("--copies", required=True, help="development copies of the game, comma separated")
    ap.add_argument("--reference", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--repeat", type=int, default=3)
    ap.add_argument("--only")
    ap.add_argument("--mod", help="the mod file the copies must hold (default: the CLI's rule)")
    ap.add_argument("--headless", type=Path, help="a gate_reference.py output directory (--backend phys2002)")
    ap.add_argument("--run-delay-ms", type=int, default=0, help="hold every run at the main menu (the delayed-RUN arm)")
    ap.add_argument("--timeout", type=int, default=300, help="seconds per run")
    ap.add_argument("--compare", type=Path, help="an earlier summary.json to compare with")
    a = ap.parse_args()
    if os.name != "nt":
        sys.exit("gate_retail.py runs on Windows only")
    a.out = a.out.resolve()
    a.cli = str(Path(a.cli).resolve())
    a.mod = str(Path(a.mod).resolve()) if a.mod else None
    a.headless = a.headless.resolve() if a.headless else None
    game = (ROOT / "runtime" / "game").resolve()
    copies = [Path(c).resolve() for c in a.copies.split(",") if c]
    for c in copies:
        if c == game or game in c.parents:
            sys.exit(f"refused: {c} is runtime/game or inside it; the gate plays only in development copies")
        if not (c / "Bin" / "Player.exe").is_file():
            sys.exit(f"refused: {c} has no Bin/Player.exe")
        if players_of(c / "Bin" / "Player.exe"):
            sys.exit(f"refused: a Player.exe of {c} is running")
    recs = sorted(p.resolve() for p in a.reference.iterdir() if (p / "meta.json").exists())
    if a.only:
        keep = set(a.only.split(","))
        recs = [p for p in recs if p.name in keep]
        if len(recs) != len(keep):
            sys.exit(f"--only names records that are not in {a.reference}")
    a.out.mkdir(parents=True, exist_ok=True)
    a.tmp = a.out / "tmp"
    a.tmp.mkdir(exist_ok=True)
    metas = {p.name: json.loads((p / "meta.json").read_text()) for p in recs}

    jobs = queue.Queue()
    for k in range(1, a.repeat + 1):   # every record once before any repeat: a fault shows early
        for p in recs:
            jobs.put((p, metas[p.name], k))
    results, state = {}, {"stop": False, "lock": threading.Lock()}
    sampler = WindowSampler([c / "Bin" / "Player.exe" for c in copies])
    sampler.start()
    started = datetime.datetime.now(datetime.timezone.utc)
    t0 = time.monotonic()
    stopped = None
    print(f"{len(recs)} records x {a.repeat} on {len(copies)} cop{'y' if len(copies) == 1 else 'ies'}", flush=True)
    with cf.ThreadPoolExecutor(len(copies)) as pool:
        futures = [pool.submit(worker, a, c, jobs, results, sampler, state) for c in copies]
        for f in cf.as_completed(futures):
            try:
                f.result()
            except Stop as e:
                state["stop"] = True
                stopped = str(e)
                print(f"GATE STOPPED: {e}", flush=True)
    sampler.stop.set()

    records = []
    print("     j record                     runs end      frames  finish     SR       ball trace (n<=fin)")
    for p in recs:
        runs = results.get(p.name)
        if not runs:
            continue
        x = record_result(p.name, metas[p.name], runs, a.repeat)
        x["raw_sha256"] = sorted({r["raw_sha256"] for r in runs.values()} - {None})
        records.append(x)
        print(row(x, runs, a.headless is not None), flush=True)
    judged = [x for x in records if x["judged"]]
    finished = [x for x in records if metas[x["record"]].get("levelfinish_frame")]
    pin = state.get("pin", {})
    complete = not stopped and len(records) == len(recs) and all(x["runs"] == a.repeat for x in records)
    gate_pass = complete and all(x["pass"] for x in judged)
    line = (f"mod {pin.get('mod_build')}; BML+ {pin.get('bml_version')}; Player {pin.get('player_version')}; retail "
            f"{sum(bool(x['pass']) for x in judged)}/{len(judged)} judged (LevelFinish "
            f"{sum(x['finish_ok'] for x in judged)}, SR {sum(bool(x['sr_ok']) for x in judged)}, ball trace "
            f"{sum(x['trace_ok'] for x in judged)}); events {sum(x['events_ok'] for x in judged)}/{len(judged)}; HS "
            f"{sum(bool(x['hs_ok']) for x in finished)}/{len(finished)}"
            f"{' (not read)' if all(x['hs_ok'] is None for x in finished) else ''}; cold values "
            f"{sum(x['cold'] for x in records)}/{len(records)}; runs equal {sum(x['runs_equal'] for x in records)}/"
            f"{len(records)}; PASS {sum(bool(x['pass']) for x in judged)}/{len(judged)} judged; "
            f"{'GATE PASS' if gate_pass else 'GATE FAIL'}")
    print(line)
    fg = sum(x["foreground_samples"] for x in records)
    print(f"windows: {sum(x['window_samples'] for x in records)} samples, game in the foreground in {fg}; "
          f"{time.monotonic() - t0:.0f} s in all")
    summary = {"format": 1, "date_utc": started.strftime("%Y-%m-%dT%H:%M:%SZ"), "pin": pin, "repeat": a.repeat,
               "run_delay_ms": a.run_delay_ms, "stopped": stopped, "gate_pass": gate_pass, "line": line,
               "records": records,
               "runs": {n: {str(k): r for k, r in sorted(rs.items())} for n, rs in sorted(results.items())}}
    (a.out / "summary.json").write_text(json.dumps(summary, indent=1))
    if a.compare:
        compare_with(a.compare, records)
    return 0 if gate_pass else 1


if __name__ == "__main__":
    sys.exit(main())
