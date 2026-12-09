#!/usr/bin/env python3
"""Savestate gates of the engine host (batch mode): captures are read only, and a run continued from a restored state
equals the straight run.

    python engine/tools/gate_savestate.py --exe ENGINE --root GAME --reference DIR --out DIR
        [--records A,B] [--interval MS] [--seed N] [--shards N] [-j N] [--against DIR] [--compare SUMMARY]
        [--witness] [--engine-args "ARGS"] [--pictures [--render-size WxH]] [--budget MB]
        [--g4 [--edits N] [--edit-frames N] [--stale-control] [--no-stale]]
        [--ipc [--ipc-restores N] [--exe-x86 ENGINE]]

Per record (REFERENCE/<record>/record.tas and meta.json):
  off            a straight run without savestates
  on             the same run keeping a state every --interval ms of game time (no restore)
  witness        (--witness) the `on` run with the witness taken at every state as well
  read only      trace.bin, events.bin, level.bin and done.json's run fields of `on` (and `witness`) byte-equal to
                 `off`; inside the process the witness changes nothing (every capture taken again after it is equal) and
                 is reproducible (taken twice with nothing between, it is equal); with --against (a gate_host.py or
                 gate_savestate.py output, DIR/<record>/ or DIR/<record>/off/), `off` equal to that run
  continuations  --ss-gate: every state restored once in a seeded shuffled order and played to the end, compared in
                 the process with the straight run (records, events, end), plus a state restored twice and a restore
                 forward; at every later state frame the continuation's state is compared with the straight run's, and
                 with --witness the witness right after each restore and at every later state frame. The states are
                 split over --shards processes per record, each of whose straight run must equal `off` and keep as many
                 states as `on`; every restore that differs or loses the engine is run again alone in a fresh process.
  edits          (--g4) edited continuations: per record --edits seeded edits (a key of the arrows held or released
                 for --edit-frames frames from a seeded frame k at or after the first state), each played as --ss-edit
                 (the record to its end, then a restore of the newest state at or before k and the edited record to
                 its end) and compared with a run of the edited record from frame 0 without savestates: trace.bin,
                 events.bin, level.bin and done.json's run fields byte-equal. The restore must be of the newest state
                 at or before k and must have dropped exactly the states after k; the process's own run of the record
                 (OUT/record/) must equal `off`. An edit changes the run when the from-0 trace differs from `off`'s at
                 or after k; at least one edit per record must. Plus the stale-state case (--ss-edit-stale): an early
                 state restored, the record played to P, an edit at k > P written ahead of the playhead, the edited
                 record played to Q > k, a restore at or before the first state held after Q, and the edited record
                 played to its end, compared with its run from 0; the second restore must have dropped every state
                 after k and restored one at or before k. With --stale-control the stale case runs again with
                 --ss-keep-stale (no state dropped): it must differ on at least one record, or the case proves nothing.
  store          with --budget MB, every run keeps at most MB megabytes of states; the store's history (ss_states.json
                 store_log) is replayed by this script: each state dropped for the budget must be the one whose removal
                 leaves the smallest gap between its neighbours (ties: the older), never the oldest or the newest, and
                 the states held at the end must be the ones the replay holds. The largest gap between kept states is
                 reported per record.
  ipc            (--ipc) the same through the engine's control stream and shared block (proto/bts_savestate.h), as
                 the core drives it, one engine process per record: CONFIG, the straight run (records, events, level
                 blob and DONE equal to `off`; the SAVED messages, their sizes and budget drops equal to the store of
                 `on`); --ipc-restores seeded states restored after the run ended (RESTORED names the state, the block's
                 trace_count, frames_consumed and event_bytes are the state's) and played to the end equal to `off`;
                 a restore forward (refused or played equal); the stale-state case and the edits of --g4 (an edit
                 rewrites the input from its first changed frame k, and its RESTORE drops the states after the lowest
                 changed frame since the last restore and restores the newest state at or before k), each played to
                 the end equal to a run of its input from frame 0; a RESTORE before the first state (REFUSED, the
                 block's counters unchanged, the next RUN refused) and a RESTORE that succeeds after it. A second
                 process with --ss-test lose: a RUN without CONFIG (no SAVED), CONFIG, the run to the end, then a
                 RESTORE answered LOST, the next RUN and RESTORE refused, and exit code 0 at BYE. With --exe-x86 (the
                 x86p2002 engine, its default physics) a third: no savestate bit, CONFIG ignored, RESTORE answered
                 REFUSED "this engine keeps no savestates", and the next RUN equal to that engine's batch run.
A record passes only with at least one state; every state must have exactly one `each` restore, and every restore
whose continuation was found equal must have compared every frame after its state and every kept state after it.
Pictures (--pictures, the render build only): the gate processes draw into a hidden window (--render-size, default
960x720) the frames of a seeded list: for each of their states s, frame s (the first frame played after the restore),
a frame 1-40 frames later and one 600-12 000 frames later (at most the run's last frame). The straight run keeps its
pictures in memory; each continuation draws the listed frames from its state on and compares them with the straight
run's byte for byte. Its count must equal the straight pictures at or after the state. A restore whose run is
otherwise equal but whose pictures differ is picture_differs; the differing pictures (restored, straight, a mask)
are saved under <process>/pictures/, and the first played restore of a process saves its first equal ones as a sample.
Outcomes of a restore: pass (played to the end, everything equal), restored (verified, not played: the first half of a
restore forward), differs (records, events or end), state_differs, witness_differs, picture_differs, refused (nothing
changed), lost, not_run (after a lost engine in the same process). A restore forward (kind `forward`) may be refused:
the later state holds an object the earlier world has not made yet; such refusals are counted apart and do not fail
the gate. Any other refusal does.
Writes OUT/<record>/{off,on,gate_<k>,alone_<i>,edit_<i>,plain_<i>,stale,plain_stale,stale_keep}/ and OUT/summary.json
(one entry per restore, sorted, so a later run can be compared with --compare). Exit 0 when every check passes.
"""
import argparse
import concurrent.futures as cf
import json
import random
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from tas_raw import unpack  # noqa: E402

RECORD_FORMAT = "<qfIdddIHHBBBBiiiiI12f3d4d3f3f3f3fff" + "II3f3fff" * 4
NAMES = ("frame delta_ms keys game_time_ms sr_ms ivp_time psi_count psis_this_frame flags ball_type contact_count "
         "contact_total followers sector points lives life_bonus ball_name").split()
GROUPS = [("ball_matrix", 12), ("ivp_pos", 3), ("ivp_quat", 4), ("velocity", 3), ("angular_velocity", 3),
          ("camera_pos", 3), ("camera_dir", 3), ("camera_yaw", 1), ("reserved", 1)]
for _c in range(4):
    GROUPS += [(f"contact{_c}.other", 1), (f"contact{_c}.kind", 1), (f"contact{_c}.normal", 3),
               (f"contact{_c}.point", 3), (f"contact{_c}.pressure", 1), (f"contact{_c}.gap", 1)]


def field_offsets():
    """(offset, name) of every field of a trace record, from its struct format."""
    names = list(NAMES) + [n for n, k in GROUPS for _ in range(k)]
    out, at, i = [], 0, 0
    fmt = RECORD_FORMAT[1:]
    j = 0
    while j < len(fmt):
        k = j
        while fmt[k].isdigit():
            k += 1
        count = int(fmt[j:k]) if k > j else 1
        code = fmt[k]
        size = struct.calcsize("<" + code)
        for _ in range(count):
            if code == "x":
                out.append((at, "pad"))
                at += size
                continue
            out.append((at, names[i]))
            i += 1
            at += size
        j = k + 1
    return out


OFFSETS = field_offsets()


def field_at(byte):
    if byte is None or byte < 0:
        return None
    name = None
    for at, n in OFFSETS:
        if at > byte:
            break
        name = n
    return name


def run_engine(exe, root, raw, level, out, extra, timeout=3600):
    out.mkdir(parents=True, exist_ok=True)
    for f in ("done.json", "trace.bin", "events.bin", "level.bin", "ss_gate.json", "ss_states.json", "ss_edit.json"):
        (out / f).unlink(missing_ok=True)
        (out / "record" / f).unlink(missing_ok=True)
    cmd = [exe, "--studio-host", "--batch", "--tas", str(raw), "--level", str(level), "--root", root, "--out", str(out)]
    with open(out / "host.log", "w") as log:
        rc = subprocess.run(cmd + extra, stdout=log, stderr=subprocess.STDOUT, timeout=timeout).returncode
    return rc


def done_fields(d):
    keys = ("end_reason", "frames_played", "finish_frame", "sr_ms", "trace_hash", "error", "sr_at_finish",
            "sr_tail_frames")
    return {k: d.get(k) for k in keys}


def same_outputs(a, b):
    """Names of the outputs that differ between two run folders (done.json: the run fields only)."""
    bad = [f for f in ("trace.bin", "events.bin", "level.bin")
           if not (a / f).exists() or not (b / f).exists() or (a / f).read_bytes() != (b / f).read_bytes()]
    try:
        if done_fields(json.loads((a / "done.json").read_text())) != done_fields(json.loads((b / "done.json").read_text())):
            bad.append("done.json")
    except (OSError, ValueError):
        bad.append("done.json")
    return bad


KEY_BITS = (1, 2, 4, 8)   # up, down, left, right
FRAME = struct.Struct("<fI")


def edit_raw(raw, k, length, bit):
    """The raw record with `bit` of the keys set (held) or cleared (released) on frames [k, k + length): the opposite of
    its value at frame k, so frame k is the first changed frame."""
    b = bytearray(raw)
    n = len(b) // 8
    _, keys_k = FRAME.unpack_from(b, 8 * k)
    hold = not (keys_k & bit)
    for f in range(k, min(n, k + length)):
        d, keys = FRAME.unpack_from(b, 8 * f)
        FRAME.pack_into(b, 8 * f, d, (keys | bit) if hold else (keys & ~bit))
    return bytes(b), hold


def ball_frames(events, first, end):
    """The frames in [first, end) with the ball under the player's control (between BALLNAV on and off events, before a
    game over), from a run's events.bin: an edit there reaches the ball."""
    data = events.read_bytes() if events.exists() else b""
    out, on, at, i = [], None, first, 0
    while i + 32 <= len(data):
        size, kind, frame, a = struct.unpack_from("<IIqi", data, i)
        i += max(size, 32)
        if kind == 9:   # game over: nothing after it changes
            end = min(end, frame)
        elif kind == 11 and a == 1 and on is None:
            on = frame
        elif kind == 11 and a == 0 and on is not None:
            out += range(max(on + 1, first), min(frame, end))
            on = None
    if on is not None:
        out += range(max(on + 1, first), end)
    return [f for f in out if f < end]


def trace_records(path):
    """The records of a trace.bin with their input keys (bytes 12-15, an echo of the input) blanked."""
    data = path.read_bytes() if path.exists() else b""
    return [data[i:i + 12] + b"\0\0\0\0" + data[i + 16:i + 392] for i in range(32, len(data), 392)] if data else []


def changed_after(a, b, k):
    """True when the game's response differs between two runs at or after frame k: any trace field but the echoed
    input keys, or a different length."""
    ra, rb = trace_records(a / "trace.bin"), trace_records(b / "trace.bin")
    return len(ra) != len(rb) or ra[k:] != rb[k:]


def replay_store(report):
    """Replays the store's history (ss_states.json store_log) with the budget rule; returns the problems found."""
    budget = report.get("budget_bytes", 0)
    held, problems, engine_drops, predicted, replaced = {}, [], [], [], 0
    for kind, frame, size in report.get("store_log", []):
        if kind == "c":
            replaced += frame in held
            held[frame] = size
            while budget and len(held) > 2 and sum(held.values()) > budget:
                fs = sorted(held)
                best = None
                for i in range(1, len(fs) - 1):
                    gap = fs[i + 1] - fs[i - 1]
                    if best is None or gap < best[0]:
                        best = (gap, fs[i])
                predicted.append(best[1])
                del held[best[1]]
        elif kind == "b":
            engine_drops.append(frame)
        elif kind == "a":
            for f in [f for f in held if f > frame]:
                del held[f]
    if engine_drops != predicted:
        first = next((i for i, (x, y) in enumerate(zip(engine_drops, predicted)) if x != y),
                     min(len(engine_drops), len(predicted)))
        problems.append(f"budget drops differ from the rule at drop {first}: engine {engine_drops[first:first + 3]},"
                        f" rule {predicted[first:first + 3]} ({len(engine_drops)} / {len(predicted)} drops)")
    if sorted(held) != report.get("frames"):
        problems.append(f"states held {len(report.get('frames', []))}, the rule holds {len(held)}")
    if budget and report.get("total_bytes", 0) > budget and len(held) > 2:
        problems.append(f"over the budget at the end: {report.get('total_bytes')} > {budget}")
    return problems, len(engine_drops), replaced


def largest_gap(frames):
    return max((b - a for a, b in zip(frames, frames[1:])), default=0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--reference", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--records", default="SR01_1_14_457_264,SR09_1_29_321_264,HS01_4736_1_32_258,HS12_9670_4_24_849")
    ap.add_argument("--interval", type=float, default=2000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--shards", type=int, default=2, help="gate processes per record")
    ap.add_argument("-j", type=int, default=6)
    ap.add_argument("--against", help="compare the off runs with this earlier gate output")
    ap.add_argument("--compare", help="an earlier summary.json: list the restores whose outcome changed")
    ap.add_argument("--no-g1", action="store_true", help="the read-only runs only, no continuations")
    ap.add_argument("--witness", action="store_true", help="a read-only run with the witness on, and the witness "
                    "compared in every continuation")
    ap.add_argument("--engine-args", default="", help="more engine arguments for the gate processes (negative "
                    "controls)")
    ap.add_argument("--budget", type=float, default=0, help="keep at most this many megabytes of states in every run"
                    " with states (the store's rule is checked in each)")
    ap.add_argument("--g4", action="store_true", help="edited continuations and the stale-state case")
    ap.add_argument("--edits", type=int, default=3, help="seeded edits per record (--g4)")
    ap.add_argument("--edit-frames", type=int, default=50, help="frames each edit changes (--g4)")
    ap.add_argument("--stale-control", action="store_true", help="also the stale-state case with no state dropped,"
                    " which must differ on at least one record")
    ap.add_argument("--no-stale", action="store_true", help="--g4 without the stale-state case")
    ap.add_argument("--pictures", action="store_true", help="the gate processes draw a seeded list of frames and "
                    "compare every continuation's pictures with the straight run's (the render build only)")
    ap.add_argument("--render-size", default="960x720", help="the picture size with --pictures")
    ap.add_argument("--ipc", action="store_true", help="the restores, edits and refusals through the control stream")
    ap.add_argument("--ipc-restores", type=int, default=4, help="seeded states each --ipc process restores")
    ap.add_argument("--exe-x86", help="with --ipc: the x86p2002 engine, whose restores must be refused")
    a = ap.parse_args()
    exe, root, out = str(Path(a.exe).resolve()), str(Path(a.root).resolve()), Path(a.out).resolve()
    ref = Path(a.reference)
    records = [r for r in a.records.split(",") if r]
    out.mkdir(parents=True, exist_ok=True)
    interval = ["--savestates", f"{a.interval:g}"] + (["--savestate-budget", f"{a.budget:g}"] if a.budget else [])
    witness = ["--ss-witness"] if a.witness else []
    engine_args = a.engine_args.split()
    modes = ("off", "on", "witness") if a.witness else ("off", "on")
    pool = cf.ThreadPoolExecutor(max_workers=a.j)

    meta, raws = {}, {}
    for r in records:
        meta[r] = json.loads((ref / r / "meta.json").read_text())
        raws[r] = out / r / "record.raw"
        raws[r].parent.mkdir(parents=True, exist_ok=True)
        raws[r].write_bytes(unpack((ref / r / "record.tas").read_bytes()))

    # read only: off and on
    jobs = {(r, m): pool.submit(run_engine, exe, root, raws[r], meta[r]["level"], out / r / m,
                                [] if m == "off" else interval + (witness if m == "witness" else []))
            for r in records for m in modes}
    g0 = {}
    for r in records:
        rc_off, rc_on = jobs[(r, "off")].result(), jobs[(r, "on")].result()
        bad = same_outputs(out / r / "off", out / r / "on")
        entry = {"rc_off": rc_off, "rc_on": rc_on, "on_vs_off": bad}
        if a.witness:
            rc_w = jobs[(r, "witness")].result()
            wbad = same_outputs(out / r / "off", out / r / "witness")

            # the states themselves inside the process: every capture taken again after the witness must be equal
            # (state bytes are not comparable between processes: the physics blob holds its environment's identity)
            p = out / r / "witness" / "ss_states.json"
            report = json.loads(p.read_text()) if p.exists() else {}
            changed, unstable = report.get("witness_changed_world"), report.get("witness_unstable")
            entry["witness_objects"], entry["witness_skipped"] = report.get("witness_objects"), report.get("witness_skipped")
            if changed != 0:
                wbad.append(f"witness changed the world ({changed})")
            if unstable != 0:
                wbad.append(f"witness not reproducible ({unstable}: {report.get('witness_instability', '')[:200]})")
            entry.update(rc_witness=rc_w, witness_vs_off=wbad)
            bad = bad + [f"witness:{x}" for x in wbad]
        if a.against:
            other = Path(a.against) / r
            other = other / "off" if (other / "off").exists() else other
            entry["off_vs_against"] = same_outputs(out / r / "off", other)
        states = json.loads((out / r / "on" / "ss_states.json").read_text()) if (out / r / "on" / "ss_states.json").exists() else {}
        entry["states"] = states.get("states", 0)
        entry["state_bytes_total"] = states.get("total_bytes")
        entry["capture_ms_mean"] = states.get("capture_ms_mean")
        entry["capture_ms_max"] = states.get("capture_ms_max")
        entry["last_state"] = states.get("last_state")
        for m in modes:
            d = json.loads((out / r / m / "done.json").read_text()) if (out / r / m / "done.json").exists() else {}
            entry[f"fps_{m}"] = d.get("frames_per_second")
            entry[f"trace_hash_{m}"] = d.get("trace_hash")
        if not entry["states"]:
            bad.append("no state kept")
        entry["pass"] = rc_off == 0 and rc_on == 0 and entry.get("rc_witness", 0) == 0 and not bad and \
            not entry.get("off_vs_against")
        g0[r] = entry
        print(f"read only {r}: {'PASS' if entry['pass'] else 'FAIL'} off {entry['trace_hash_off']} on {entry['trace_hash_on']}"
              f" differing {bad + entry.get('off_vs_against', [])}; {entry['states']} states,"
              f" {entry['state_bytes_total']} bytes, capture {entry['capture_ms_mean']} ms mean;"
              + (f" witness saved {entry['witness_objects']} objects, left out {entry['witness_skipped']};"
                 if a.witness else "") +
              f" {entry['fps_off']} / {entry['fps_on']} frames/s", flush=True)

    def picture_args(r, idx):
        """The picture options of a gate process restoring the states with these indices (empty without --pictures)."""
        if not a.pictures:
            return []
        p = out / r / "on" / "ss_states.json"
        frames = json.loads(p.read_text())["frames"] if p.exists() else []
        d = out / r / "off" / "done.json"
        last = json.loads(d.read_text()).get("frames_played", 1) - 1 if d.exists() else 0
        want = set()
        for i in idx:
            s = frames[i]
            rng = random.Random(f"{a.seed}:{r}:{s}")
            near, far = s + rng.randint(1, 40), s + rng.randint(600, 12000)
            want.update(f for f in (s, near, min(far, last)) if s <= f <= last)
        return ["--render", a.render_size, "--view-frames", ",".join(str(f) for f in sorted(want)), "--ss-pictures"]

    restores = []
    if not a.no_g1:
        jobs = {}
        for r in records:
            n = g0[r]["states"]
            for k in range(min(a.shards, n)):
                idx = ",".join(str(i) for i in range(k, n, a.shards))
                extra = interval + witness + engine_args + picture_args(r, range(k, n, a.shards)) + \
                    ["--ss-gate", str(a.seed + k), "--ss-states", idx]
                jobs[(r, k)] = pool.submit(run_engine, exe, root, raws[r], meta[r]["level"], out / r / f"gate_{k}", extra)
        shard_checks = {}
        for (r, k), job in sorted(jobs.items()):
            rc = job.result()
            # the gate process's own straight run must be the `off` run, with as many states as `on`
            bad = same_outputs(out / r / "off", out / r / f"gate_{k}")
            sp = out / r / f"gate_{k}" / "ss_states.json"
            n = json.loads(sp.read_text()).get("states") if sp.exists() else None
            if n != g0[r]["states"]:
                bad.append(f"states {n} / {g0[r]['states']}")
            if a.witness and a.pictures and sp.exists():   # the drawing straight run's own witness checks
                rep = json.loads(sp.read_text())
                if rep.get("witness_changed_world") != 0 or rep.get("witness_unstable") != 0:
                    bad.append(f"witness changed the world {rep.get('witness_changed_world')}, not reproducible"
                               f" {rep.get('witness_unstable')}")
            shard_checks[f"{r} gate_{k}"] = bad
            if bad:
                print(f"gate process {r} gate_{k}: its straight run differs from off: {bad}", flush=True)
            path = out / r / f"gate_{k}" / "ss_gate.json"
            got = json.loads(path.read_text()) if path.exists() else {"restores": []}
            if not path.exists():
                restores.append({"record": r, "shard": k, "kind": "process", "frame": -1, "outcome": f"crash rc {rc}"})
            for x in got["restores"]:
                x.update(record=r, shard=k, field=field_at(x.get("first_differing_byte")))
                restores.append(x)
        states_of = {}
        for r in records:
            p = out / r / "on" / "ss_states.json"
            states_of[r] = json.loads(p.read_text())["frames"] if p.exists() else []
        # a lost restore ends its process: the states it left are run in a fresh one, until none is left (at most 19
        # rounds; a state still not run after them keeps its not_run entry, which fails the gate)
        for round_ in range(1, 20):
            left = {}
            for x in restores:
                if x["outcome"] == "not_run" and x["kind"] == "each" and not x.get("rerun"):
                    left.setdefault(x["record"], []).append(states_of[x["record"]].index(x["frame"]))
                    x["rerun"] = True
            if not left:
                break
            jobs = {}
            for r, idx in left.items():
                extra = interval + witness + engine_args + picture_args(r, idx) + \
                    ["--ss-gate", str(a.seed + 100 * round_), "--ss-states", ",".join(map(str, sorted(idx)))]
                jobs[r] = pool.submit(run_engine, exe, root, raws[r], meta[r]["level"], out / r / f"rerun_{round_}", extra)
            for r, job in jobs.items():
                job.result()
                path = out / r / f"rerun_{round_}" / "ss_gate.json"
                for x in (json.loads(path.read_text())["restores"] if path.exists() else []):
                    if x["kind"] == "each":
                        x.update(record=r, shard=f"rerun_{round_}", field=field_at(x.get("first_differing_byte")))
                        restores.append(x)
        restores = [x for x in restores if not (x["outcome"] == "not_run" and x.get("rerun"))]
        # every restore whose continuation differs or that lost the engine, once more alone in a fresh process
        alone = {}
        for x in restores:
            if x["outcome"] in ("differs", "lost") and x["kind"] == "each" and x["frame"] in states_of[x["record"]]:
                i = states_of[x["record"]].index(x["frame"])
                extra = interval + witness + engine_args + picture_args(x["record"], [i]) + \
                    ["--ss-gate", str(a.seed), "--ss-states", str(i)]
                alone[(x["record"], i)] = pool.submit(run_engine, exe, root, raws[x["record"]],
                                                      meta[x["record"]]["level"], out / x["record"] / f"alone_{i}", extra)
        for (r, i), job in alone.items():
            job.result()
            p = out / r / f"alone_{i}" / "ss_gate.json"
            first = json.loads(p.read_text())["restores"][0] if p.exists() else {"outcome": "crash"}
            for x in restores:
                if x["record"] == r and x["kind"] == "each" and x["frame"] == states_of[r][i]:
                    x["alone"] = first["outcome"]

    gaps = {}
    for r in records:
        p = out / r / "on" / "ss_states.json"
        if p.exists():
            rep = json.loads(p.read_text())
            frames_on = rep["frames"]
            d = out / r / "off" / "done.json"
            played = json.loads(d.read_text()).get("frames_played", 0) if d.exists() else 0
            gaps[r] = {"states": len(frames_on), "bytes": rep.get("total_bytes"), "budget_drops": len(rep.get("dropped_for_budget", [])),
                       "largest_gap": largest_gap(frames_on), "first": frames_on[0] if frames_on else None,
                       "tail": played - frames_on[-1] if frames_on else None}

    def make_plan(r):
        """The record's seeded edits (edit_<i>.raw) and stale-state case (edit_stale.raw), as --g4 plays them."""
        frames_on = gaps.get(r, {}).get("first")
        d = out / r / "off" / "done.json"
        played = json.loads(d.read_text()).get("frames_played", 0) if d.exists() else 0
        raw = raws[r].read_bytes()
        first = frames_on if frames_on is not None else played
        # an edit's first frame: a frame with the ball under control, at or after the first state
        where = ball_frames(out / r / "off" / "events.bin", first, played - 1) or list(range(first, max(first + 1, played - 1)))
        plan = []
        for i in range(a.edits):
            rng = random.Random(f"{a.seed}:{r}:edit:{i}")
            k = rng.choice(where)
            bit = rng.choice(KEY_BITS)
            data, hold = edit_raw(raw, k, a.edit_frames, bit)
            path = out / r / f"edit_{i}.raw"
            path.write_bytes(data)
            plan.append({"name": f"edit_{i}", "k": k, "key": bit, "hold": hold, "raw": path, "args": []})
        if not a.no_stale:
            rng = random.Random(f"{a.seed}:{r}:stale")
            span = max(1, (played - first) // 3)
            on_frames = json.loads((out / r / "on" / "ss_states.json").read_text())["frames"]
            found = False
            live = set(where)
            for _ in range(1000):
                A = rng.randrange(first, first + span)
                P = A + rng.randrange(1, 600)
                k = P + rng.randrange(1, 600)
                Q = k + a.edit_frames + rng.randrange(1, 600)
                if k in live and Q < max(where) and any(f > Q for f in on_frames):
                    found = True
                    break
            bit = rng.choice(KEY_BITS)
            data, hold = edit_raw(raw, k, a.edit_frames, bit)
            path = out / r / "edit_stale.raw"
            path.write_bytes(data)
            args = ["--ss-edit-stale", f"{A},{P},{Q}"]
            plan.append({"name": "stale", "k": k, "key": bit, "hold": hold, "raw": path, "args": args,
                         "stale": [A, P, Q], "planned": found})
            if a.stale_control:
                plan.append({"name": "stale_keep", "k": k, "key": bit, "hold": hold, "raw": path,
                             "args": args + ["--ss-keep-stale"], "stale": [A, P, Q], "control": True})
        return plan

    plans = {r: make_plan(r) for r in records} if a.g4 or a.ipc else {}
    g4 = {}
    if a.g4:
        jobs = {}
        for r in records:
            plan = plans[r]
            for e in plan:
                jobs[(r, e["name"])] = pool.submit(
                    run_engine, exe, root, raws[r], meta[r]["level"], out / r / e["name"],
                    interval + ["--ss-edit", str(e["raw"]), "--ss-edit-from", str(e["k"])] + e["args"])
                plain = "plain_" + e["name"].replace("edit_", "").replace("stale_keep", "stale")
                if (r, plain) not in jobs:
                    jobs[(r, plain)] = pool.submit(run_engine, exe, root, e["raw"], meta[r]["level"], out / r / plain, [])
                e["plain_dir"] = plain
        for r in records:
            entries = []
            for e in plans[r]:
                rc = jobs[(r, e["name"])].result()
                rc_plain = jobs[(r, e["plain_dir"])].result()
                run_dir, plain_dir = out / r / e["name"], out / r / e["plain_dir"]
                problems = []
                if rc != 0:
                    problems.append(f"rc {rc}")
                if rc_plain != 0:
                    problems.append(f"from-0 rc {rc_plain}")
                bad = same_outputs(run_dir, plain_dir)
                if bad:
                    problems.append(f"differs from the run from 0: {bad}")
                own = same_outputs(run_dir / "record", out / r / "off")
                if own:
                    problems.append(f"the process's run of the record differs from off: {own}")
                sp = run_dir / "ss_edit.json"
                info = json.loads(sp.read_text()) if sp.exists() else {}
                steps = [x for x in info.get("steps", []) if x.get("step") == "restore"]
                held = info.get("states_after_record", [])
                k = e["k"]
                entry = {"edit": e["name"], "k": k, "key": e["key"], "hold": e["hold"], "stale": e.get("stale"),
                         "outputs_equal": not bad, "changed": changed_after(plain_dir, out / r / "off", k),
                         "restores": [{x2: x.get(x2) for x2 in ("frame_max", "drop_after", "frame", "outcome",
                                                                  "restore_ms", "verify_ms", "reason")}
                                      | {"dropped": len(x.get("dropped", [])), "dropped_frames": x.get("dropped", [])}
                                      for x in steps]}
                if not steps or any(x.get("outcome") != "ok" for x in steps):
                    problems.append("restore " + "; ".join(f"{x.get('outcome')}: {x.get('reason')}" for x in steps) if steps
                                    else "no restore")
                elif "stale" not in e:
                    want = max((f for f in held if f <= k), default=None)
                    if steps[0]["frame"] != want:
                        problems.append(f"restored state {steps[0]['frame']}, the newest at or before {k} is {want}")
                    if sorted(steps[0].get("dropped", [])) != [f for f in held if f > k]:
                        problems.append("the states dropped are not those after the edit")
                else:
                    second = entry["restores"][-1]
                    entry["second_restore"] = second.get("frame")
                    entry["stale_state_restored"] = second.get("frame", -1) > k
                    # the second restore must have had stale states to drop: some taken on the record after Q
                    stale_held = [f for f in second.get("dropped_frames", []) if f > e["stale"][2]]
                    entry["stale_states_dropped"] = len(stale_held)
                    if not e.get("planned", True):
                        problems.append("no stale plan fits the record (Q before the end with a state after it)")
                    if not e.get("control"):
                        if not stale_held:
                            problems.append("the second restore dropped no state taken after Q: nothing stale was held")
                        if second.get("drop_after") != k:
                            problems.append(f"second restore dropped after {second.get('drop_after')}, not {k}")
                        if second.get("frame", k + 1) > k:
                            problems.append(f"second restore took state {second.get('frame')} after the edit {k}")
                entry["problems"] = problems
                entry["pass"] = not problems
                entries.append(entry)
                print(f"edit {r} {e['name']}: k {k} key {e['key']} {'held' if e['hold'] else 'released'}"
                      f"{' stale ' + str(e.get('stale')) if 'stale' in e else ''}: restores "
                      f"{[(x['frame_max'], x['drop_after'], x['frame'], x['outcome']) for x in entry['restores']]};"
                      f" {'equal' if not bad else 'DIFFERS ' + str(bad)} to the run from 0;"
                      f" changed the run: {entry['changed']}; {'PASS' if entry['pass'] else 'FAIL ' + str(problems)}",
                      flush=True)
            plain_edits = [x for x in entries if x["edit"].startswith("edit_")]
            changed = sum(1 for x in plain_edits if x["changed"])
            g4[r] = {"edits": entries, "edits_changing_the_run": changed,
                     "pass": all(x["pass"] for x in entries if not x["edit"] == "stale_keep") and
                     (changed > 0 or not plain_edits)}
            if plain_edits and not changed:
                print(f"edit {r}: no edit changed the run", flush=True)
        control = [x for r in records for x in g4[r]["edits"] if x["edit"] == "stale_keep"]
        # the control proves the case only by a continuation that was restored, played and differs (a refused
        # restore forward of a stale state shows nothing)
        # (and only where the edit changed the game's response: a stale state then holds the record's response)
        control_failed = [x for x in control if not x["outputs_equal"] and x["restores"] and x["changed"] and
                          all(y["outcome"] == "ok" for y in x["restores"])]
        g4_ok = all(v["pass"] for v in g4.values()) and (not a.stale_control or bool(control_failed))
        print(f"edits: {sum(1 for v in g4.values() if v['pass'])}/{len(g4)} records pass;"
              f" {sum(v['edits_changing_the_run'] for v in g4.values())} of"
              f" {sum(1 for v in g4.values() for x in v['edits'] if x['edit'].startswith('edit_'))} edits changed the run"
              + (f"; stale control (no state dropped) failed on {len(control_failed)} of {len(control)} records"
                 f" ({'as required' if control_failed else 'NOT FAILING: the stale case proves nothing'})"
                 if a.stale_control else ""), flush=True)
    else:
        g4_ok = True

    ipc = {}
    if a.ipc:
        import drive_host as dh   # noqa: E402 (the protocol client: Block, Stream, Engine)

        def frames_of(path):
            data = Path(path).read_bytes()
            return [data[i:i + 8] for i in range(0, len(data), 8)]

        def outputs(d):
            """trace records (without the file header), events, level blob and done.json's run fields of a batch run."""
            d = Path(d)
            dj = json.loads((d / "done.json").read_text()) if (d / "done.json").exists() else {}
            tb = (d / "trace.bin").read_bytes()[32:] if (d / "trace.bin").exists() else b""
            return (tb, (d / "events.bin").read_bytes() if (d / "events.bin").exists() else b"",
                    (d / "level.bin").read_bytes() if (d / "level.bin").exists() else b"", dj)

        END = {0: "input", 1: "finish", 2: "gameover", 3: "end_frame", 4: "cancelled", 5: "error"}

        def done_equal(done, dj):
            return (done["end"] == END.get(dj.get("end_reason")) and done["frames_played"] == dj.get("frames_played")
                    and done["finish_frame"] == dj.get("finish_frame") and done["trace_hash"] == dj.get("trace_hash")
                    and struct.pack("<d", done["sr_ms"]) == struct.pack("<d", dj.get("sr_ms", -1.0)))

        run_flags = dh.STOP_AT_FINISH
        budget_bytes = int(a.budget * 1024 * 1024)

        def ipc_record(r):
            checks = []

            def check(label, ok, detail=""):
                checks.append({"check": label, "pass": bool(ok), "detail": str(detail)[:300]})
                return ok

            d = out / r / "ipc"
            d.mkdir(parents=True, exist_ok=True)
            level = meta[r]["level"]
            record = frames_of(raws[r])
            off = outputs(out / r / "off")
            rep = json.loads((out / r / "on" / "ss_states.json").read_text())
            run_id = [0]

            def plain(e):
                """The batch run of an edit plan's input from frame 0 (made by --g4 or here)."""
                pd = out / r / ("plain_" + e["name"].replace("edit_", ""))
                if not (pd / "done.json").exists():
                    run_engine(exe, root, e["raw"], level, pd, [])
                return outputs(pd)

            def equal_to(eng, want, done, label):
                tb, ev, lv, dj = want
                bad = [n for n, x, y in (("records", eng.block.trace(), tb), ("events", eng.block.events(), ev),
                                         ("level blob", eng.level, lv)) if x != y]
                if not done_equal(done, dj):
                    bad.append(f"DONE {done} / {done_fields(dj)}")
                return check(label, not bad, bad)

            def run(eng, end_frame=-1):
                run_id[0] += 1
                return eng.run(run_id[0], run_flags, end_frame)

            # ---- the main process
            eng = dh.Engine(exe, root, f"{r}-main", record, d, name=f"bts-gate-{r}")
            entry = {"restores": []}
            try:
                check("HELLO has the savestate bit", eng.savestates, eng.engine_flags)
                ok, err = eng.load(level)
                if not check("LOAD", ok, err):
                    raise RuntimeError(err)
                eng.config(a.interval, budget_bytes)
                done = run(eng)
                equal_to(eng, off, done, "straight run equal to off")
                # the SAVED messages are the store of `on`: its captures with their bytes, and its budget drops
                caps = [(f, b) for kind, f, b in rep.get("store_log", []) if kind == "c"]
                check("SAVED frames and sizes equal the batch store's captures", [(x[0], x[1]) for x in eng.saved] == caps,
                      f"{len(eng.saved)} SAVED, {len(caps)} captures")
                check("SAVED budget drops equal the batch store's", [f for x in eng.saved for f in x[5]] ==
                      rep.get("dropped_for_budget", []))
                held = set()
                for x in eng.saved:
                    held.add(x[0])
                    held -= set(x[5])
                check("states held after the run equal the batch run's", sorted(held) == rep.get("frames"),
                      f"{len(held)} / {len(rep.get('frames', []))}")
                cur, stale_from = record, None

                def restore(frame_max, drop_after, what, want=None, played_want=None, forward=False):
                    """RESTORE (then the run to the end compared with played_want); returns the outcome."""
                    nonlocal held, stale_from
                    expect_held = {f for f in held if drop_after < 0 or f <= drop_after}
                    expect = max((f for f in expect_held if f <= frame_max), default=None) if want is None else want
                    res = eng.restore(frame_max, drop_after)
                    stale_from = None
                    held = expect_held
                    k = eng.counters()
                    item = {"what": what, "frame_max": frame_max, "drop_after": drop_after, **res}
                    entry["restores"].append(item)
                    check(f"{what}: states held after drop_after", res["states_held"] == len(held),
                          f"{res['states_held']} / {len(held)}")
                    if res["outcome"] == "refused" and forward:
                        item["direction"] = "forward"
                        return "refused"
                    if not check(f"{what}: restored the newest state at or before {frame_max}",
                                 res["outcome"] == "ok" and res["frame"] == expect,
                                 f"{res['outcome']} {res['frame']} (want {expect}) {res['reason']}"):
                        return res["outcome"]
                    s = res["frame"]
                    check(f"{what}: the block's counters are state {s}'s", k["trace_count"] == s and
                          k["frames_consumed"] == s and k["event_bytes"] == res["event_bytes"] ==
                          dh.event_bytes_before(off[1] if played_want is None else played_want[1], s), k)
                    if played_want is not None:
                        done = run(eng)
                        equal_to(eng, played_want, done, f"{what}: the run from state {s} to the end")
                        for x in eng.saved:   # captures of this run (a frame captured again replaces its state)
                            held.add(x[0])
                            held -= set(x[5])
                        eng.saved.clear()
                    return res["outcome"]

                def switch(new, name, k_first=None):
                    """The core's edit: the input rewritten from its first changed frame k, stale_from lowered."""
                    nonlocal cur, stale_from
                    k = next((i for i, (x, y) in enumerate(zip(cur, new)) if x != y), min(len(cur), len(new)))
                    if k_first is not None:
                        check(f"{name}: first changed frame {k_first}", k == k_first, k)
                    eng.write_input(k, new[k:], len(new))
                    cur = new
                    stale_from = k if stale_from is None else min(stale_from, k)
                    return k

                eng.saved.clear()
                rng = random.Random(f"{a.seed}:{r}:ipc")
                picks = sorted(rng.sample(sorted(held), min(a.ipc_restores, len(held))))
                rng.shuffle(picks)
                for s in picks:
                    restore(s, -1, f"restore {s}", s, off)
                if len(held) > 1:   # a restore forward: the first state, then (unplayed) the last one
                    hs = sorted(held)
                    restore(hs[0], -1, f"restore {hs[0]} (before the forward one)", hs[0])
                    if restore(hs[-1], -1, f"restore forward {hs[-1]}", hs[-1], off, forward=True) == "refused":
                        restore(hs[0], -1, f"restore {hs[0]} again after the refused forward one", hs[0], off)
                plan = {e["name"]: e for e in plans[r]}
                if "stale" in plan:   # the stale-state case, as --ss-edit-stale plays it
                    e = plan["stale"]
                    A, P, Q = e["stale"]
                    want = plain(e)
                    restore(A, -1, "stale case: restore at or before A")
                    done = run(eng, P)
                    check("stale case: the record played to P", done["end"] == "end_frame" and done["frames_played"] == P, done)
                    k = switch(frames_of(e["raw"]), "stale case", e["k"])
                    done = run(eng, Q)
                    check("stale case: the edited record played to Q", done["end"] == "end_frame" and
                          done["frames_played"] == Q, done)
                    for x in eng.saved:
                        held.add(x[0])
                        held -= set(x[5])
                    eng.saved.clear()
                    T = min((f for f in held if f > Q), default=None)
                    stale = [f for f in held if f > Q]
                    check("stale case: states taken on the record after Q are held", bool(stale), stale[:3])
                    if T is not None:
                        restore(T, stale_from, f"stale case: restore at or before {T} dropping after {k}", None, want)
                for i in range(a.edits):
                    e = plan.get(f"edit_{i}")
                    if not e:
                        continue
                    if cur != record:   # back to the record first (an edit as well), so each edit starts from it
                        k = switch(record, f"back to the record before {e['name']}")
                        restore(k, stale_from, f"back to the record before {e['name']} (first change {k})", None, off)
                    want = plain(e)
                    k = switch(frames_of(e["raw"]), e["name"], e["k"])
                    restore(k, stale_from, f"{e['name']} (k {k})", None, want)
                # a RESTORE with no state at or before its frame: refused, nothing changed, the next RUN refused
                before = eng.counters()
                first = min(held)
                res = eng.restore(first - 1, -1)
                entry["restores"].append({"what": "refused", **res})
                check("RESTORE before the first state refused", res["outcome"] == "refused" and res["frame"] == -1 and
                      res["states_held"] == len(held), res)
                check("nothing changed in the block", eng.counters() == before, eng.counters())
                done = run(eng)
                check("the next RUN refused", done["end"] == "error" and eng.counters() == before, done["error"])
                last = cur
                want = outputs(out / r / "off") if last == record else None
                if want is None:
                    want = plain(next(e for e in plans[r] if frames_of(e["raw"]) == last))
                restore(len(last), -1, "a RESTORE that succeeds after the refusal", max(held), want)
                check("exit code 0 at BYE", eng.bye() == 0)
            except Exception as ex:   # noqa: BLE001 (a protocol failure is a failed check)
                check("session", False, repr(ex))
            finally:
                eng.close()

            # ---- a lost engine (--ss-test lose)
            eng = dh.Engine(exe, root, f"{r}-lost", record, d, name=f"bts-gate-{r}", args=["--ss-test", "lose"])
            try:
                eng.load(level)
                P = rep["frames"][0] + 1 if rep.get("frames") else 1000
                done = run(eng, P)
                check("lost process: a RUN before CONFIG takes no state", not eng.saved and done["end"] == "end_frame", done)
                eng.config(a.interval, budget_bytes)
                done = run(eng)
                equal_to(eng, off, done, "lost process: its two runs equal off")
                check("lost process: states taken after CONFIG", bool(eng.saved), len(eng.saved))
                mid = sorted(x[0] for x in eng.saved)[len(eng.saved) // 2] if eng.saved else 0
                res = eng.restore(mid, -1)
                entry["lost"] = res
                check("lost process: RESTORE answered LOST", res["outcome"] == "lost" and res["frame"] == -1, res)
                done = run(eng)
                check("lost process: the next RUN refused", done["end"] == "error", done["error"])
                res = eng.restore(mid, -1)
                check("lost process: the next RESTORE answered LOST", res["outcome"] == "lost", res["reason"])
                eng.config(a.interval, budget_bytes)
                check("lost process: exit code 0 at BYE (no teardown)", eng.bye() == 0)
            except Exception as ex:   # noqa: BLE001
                check("lost process", False, repr(ex))
            finally:
                eng.close()

            # ---- the x86p2002 engine: no savestates
            if a.exe_x86:
                x86_off = out / r / "off_x86"
                if not (x86_off / "done.json").exists():
                    run_engine(str(Path(a.exe_x86).resolve()), root, raws[r], level, x86_off, [])
                eng = dh.Engine(str(Path(a.exe_x86).resolve()), root, f"{r}-x86", record, d, name=f"bts-gate-{r}")
                try:
                    check("x86p2002: no savestate bit in HELLO", not eng.savestates, eng.engine_flags)
                    eng.load(level)
                    eng.config(a.interval, budget_bytes)
                    res = eng.restore(1000, -1)
                    entry["x86"] = res
                    check("x86p2002: RESTORE refused, this engine keeps no savestates",
                          res["outcome"] == "refused" and res["reason"] == "this engine keeps no savestates", res)
                    done = run(eng)
                    equal_to(eng, outputs(x86_off), done, "x86p2002: the next RUN equals its batch run")
                    check("x86p2002: no SAVED", not eng.saved)
                    check("x86p2002: exit code 0 at BYE", eng.bye() == 0)
                except Exception as ex:   # noqa: BLE001
                    check("x86p2002 process", False, repr(ex))
                finally:
                    eng.close()
            entry["checks"] = checks
            entry["pass"] = all(c["pass"] for c in checks)
            return entry

        jobs = {r: pool.submit(ipc_record, r) for r in records}
        for r in records:
            ipc[r] = jobs[r].result()
            bad = [c for c in ipc[r]["checks"] if not c["pass"]]
            rs = ipc[r]["restores"]
            print(f"ipc {r}: {'PASS' if ipc[r]['pass'] else 'FAIL'}: {len(ipc[r]['checks'])} checks, {len(bad)} failing;"
                  f" restores {sum(x['outcome'] == 'ok' for x in rs)} ok,"
                  f" {sum(x['outcome'] == 'refused' and x.get('direction') == 'forward' for x in rs)} refused forward,"
                  f" {sum(x['outcome'] == 'refused' and x.get('direction') != 'forward' for x in rs)} refused (asked),"
                  f" {sum(x['outcome'] == 'lost' for x in rs)} lost", flush=True)
            for c in bad:
                print(f"  FAIL {c['check']}: {c['detail']}", flush=True)
    ipc_ok = all(v["pass"] for v in ipc.values())

    # the store's rule in every run that kept states (the edited runs included)
    store = {}
    for r in records:
        for p in sorted((out / r).glob("*/ss_states.json")):
            problems, drops, replaced = replay_store(json.loads(p.read_text()))
            store[f"{r}/{p.parent.name}"] = {"budget_drops": drops, "replaced": replaced, "problems": problems}
            if problems:
                print(f"store {r}/{p.parent.name}: {problems}", flush=True)
    store_ok = not any(v["problems"] for v in store.values())

    restores.sort(key=lambda x: (x["record"], x.get("kind", ""), x.get("frame", -1), str(x.get("shard", 0))))
    # bookkeeping: one `each` restore per state, and every played restore compared all it had to
    bookkeeping = []
    if not a.no_g1:
        for r in records:
            frames = states_of[r]
            each = {}
            for x in restores:
                if x["record"] == r and x.get("kind") == "each":
                    each[x["frame"]] = each.get(x["frame"], 0) + 1
            wrong = sorted(f for f in set(frames) | set(each) if each.get(f, 0) != 1 or f not in frames)
            if wrong:
                bookkeeping.append(f"{r}: {len(wrong)} states without exactly one each-restore (first {wrong[:5]})")
            d = out / r / "off" / "done.json"
            played_frames = json.loads(d.read_text()).get("frames_played", 0) if d.exists() else 0
            for x in restores:
                # a continuation found equal must have compared everything (one that differs may stop at the first
                # difference; the first half of a restore forward is not played)
                if x["record"] != r or x.get("kind") == "forward_from" or \
                        x["outcome"] not in ("pass", "state_differs", "witness_differs", "picture_differs"):
                    continue
                want_states = sum(1 for f in frames if f > x["frame"])
                if x.get("states_compared") != want_states or x.get("compared_frames") != played_frames - x["frame"]:
                    bookkeeping.append(f"{r} {x['kind']} {x['frame']}: compared {x.get('compared_frames')} frames of"
                                       f" {played_frames - x['frame']}, {x.get('states_compared')} states of {want_states}")
                # with --pictures: every straight picture at or after the state compared, and at least one
                if a.pictures and (x.get("pictures_compared") is None or x.get("pictures_compared") != x.get(
                        "pictures_expected") or not x.get("pictures_compared")):
                    bookkeeping.append(f"{r} {x['kind']} {x['frame']}: compared {x.get('pictures_compared')} pictures"
                                       f" of {x.get('pictures_expected')}")
        for line in bookkeeping:
            print(f"bookkeeping: {line}", flush=True)
    counts = {}
    for x in restores:
        x["direction"] = "forward" if x.get("kind") == "forward" else "backward"
        counts[x["outcome"]] = counts.get(x["outcome"], 0) + 1
    # A restore forward may be refused (the later state holds an object the earlier world has not made yet): counted
    # apart. A refused backward, repeated or chained restore is a failure.
    refused_forward = sum(x["outcome"] == "refused" and x["direction"] == "forward" for x in restores)
    refused_backward = sum(x["outcome"] == "refused" and x["direction"] != "forward" for x in restores)
    # Counted over the restores that were played to the end (a `restored` step is verified but not played):
    #   continuation_equal  the records, events and end equal the straight run's (pass, state_differs, witness_differs)
    #   states_equal        and every later state as well (pass, witness_differs)
    #   witness_equal       and, with --witness, the witness as well (pass)
    #   pictures_equal      and, with --pictures, every picture as well (pass)
    played = [x for x in restores if x["outcome"] not in ("restored", "refused", "lost", "not_run")
              and not str(x["outcome"]).startswith("crash")]
    continuations = {"restores": len(restores), "played": len(played),
                     "continuation_equal": sum(x["outcome"] in ("pass", "state_differs", "witness_differs",
                                                                "picture_differs") for x in played),
                     "states_equal": sum(x["outcome"] in ("pass", "witness_differs", "picture_differs") for x in played),
                     "witness_equal": sum(x["outcome"] in ("pass", "picture_differs") for x in played),
                     "restored_not_played": counts.get("restored", 0), "refused": counts.get("refused", 0),
                     "refused_forward": refused_forward, "refused_backward": refused_backward,
                     "lost": counts.get("lost", 0), "differs": counts.get("differs", 0),
                     "not_run": counts.get("not_run", 0)}
    if a.pictures:
        continuations["pictures_equal"] = sum(x["outcome"] == "pass" for x in played)
        continuations["pictures_compared"] = sum(x.get("pictures_compared") or 0 for x in played)
        continuations["pictures_differing"] = sum(x.get("pictures_differing") or 0 for x in played)
    summary = {"interval_ms": a.interval, "seed": a.seed, "budget_mb": a.budget, "read_only": g0,
               "continuations": continuations, "store": store, "gaps": gaps, "edits": g4, "ipc": ipc,
               "bookkeeping": bookkeeping,
               "outcomes": counts, "gate_processes": shard_checks if not a.no_g1 else {}, "restores": restores}
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    for r in records:
        mine = [x for x in restores if x["record"] == r]
        c = {}
        for x in mine:
            c[x["outcome"]] = c.get(x["outcome"], 0) + 1
        print(f"continuations {r}: {len(mine)} restores {c}")
        if a.pictures:
            pm = [x for x in mine if x.get("pictures_expected") is not None]
            print(f"  pictures: {sum(x.get('pictures_compared') or 0 for x in pm)} compared over {len(pm)} played"
                  f" restores, {sum(x.get('pictures_differing') or 0 for x in pm)} differing, first differing"
                  f" {[(x['frame'], x.get('first_differing_picture')) for x in pm if x.get('pictures_differing')][:6]}")
        g2 = {}
        for x in mine:
            if x["outcome"] == "state_differs":
                d = "state: " + x.get("state_difference", "?")[:160]
                g2[d] = g2.get(d, 0) + 1
            if x["outcome"] == "witness_differs":
                d = "witness: " + x.get("witness_difference", "?")[:240]
                g2[d] = g2.get(d, 0) + 1
            if x["outcome"] == "picture_differs":
                d = f"picture: {x.get('pictures_differing')} of {x.get('pictures_compared')} differ"
                g2[d] = g2.get(d, 0) + 1
        for d, n in sorted(g2.items(), key=lambda kv: -kv[1]):
            print(f"  {n} restores, first difference {d}")
        for x in mine:
            if x["outcome"] not in ("pass", "restored", "state_differs", "witness_differs", "picture_differs"):
                print(f"  {x['kind']} state {x['frame']}: {x['outcome']} {x.get('reason', '')}"
                      f" first frame {x.get('first_differing_frame')} field {x.get('field')} end {x.get('end_difference')}"
                      f" alone {x.get('alone')}")
    if a.compare:
        old = {(x["record"], x.get("kind"), x.get("frame"), x.get("shard")): x["outcome"]
               for x in json.loads(Path(a.compare).read_text())["restores"]}
        for x in restores:
            key = (x["record"], x.get("kind"), x.get("frame"), x.get("shard"))
            if old.get(key) != x["outcome"]:
                print(f"CHANGED {key}: {old.get(key)} -> {x['outcome']}")
    processes_ok = a.no_g1 or not any(shard_checks.values())
    ok = all(e["pass"] for e in g0.values()) and processes_ok and not bookkeeping and \
        all(x["outcome"] in ("pass", "restored") or (x["outcome"] == "refused" and x["direction"] == "forward")
            for x in restores) and store_ok and g4_ok and ipc_ok
    print(f"read only {'PASS' if all(e['pass'] for e in g0.values()) else 'FAIL'};"
          f" bookkeeping {'OK' if not bookkeeping else f'{len(bookkeeping)} problems'};"
          f" gate processes {'equal to off' if processes_ok else 'DIFFER'}; continuations {continuations};"
          f" outcomes {counts}; store {'OK' if store_ok else 'RULE BROKEN'};"
          f" refused forward {refused_forward}, refused backward {refused_backward};"
          f" edits {'PASS' if g4_ok else 'FAIL'}{'' if a.g4 else ' (not run)'};"
          f" ipc {'PASS' if ipc_ok else 'FAIL'}{'' if a.ipc else ' (not run)'}; {'ALL PASS' if ok else 'NOT ALL PASS'}")
    for r, g in gaps.items():
        print(f"states {r}: {g['states']} kept, {g['bytes']} bytes, {g['budget_drops']} dropped for the budget,"
              f" largest gap {g['largest_gap']} frames, first {g['first']}, end {g['tail']} frames after the last")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
