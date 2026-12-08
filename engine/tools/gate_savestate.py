#!/usr/bin/env python3
"""Savestate gates of the engine host (batch mode): captures are read only, and a run continued from a restored state
equals the straight run.

    python engine/tools/gate_savestate.py --exe ENGINE --root GAME --reference DIR --out DIR
        [--records A,B] [--interval MS] [--seed N] [--shards N] [-j N] [--against DIR] [--compare SUMMARY]
        [--witness] [--engine-args "ARGS"]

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
A record passes only with at least one state; every state must have exactly one `each` restore, and every restore
whose continuation was found equal must have compared every frame after its state and every kept state after it.
Outcomes of a restore: pass (played to the end, everything equal), restored (verified, not played: the first half of a
restore forward), differs (records, events or end), state_differs, witness_differs, refused (nothing changed), lost,
not_run (after a lost engine in the same process).
Writes OUT/<record>/{off,on,gate_<k>,alone_<i>}/ and OUT/summary.json (one entry per restore, sorted, so a later run
can be compared with --compare). Exit 0 when every check passes.
"""
import argparse
import concurrent.futures as cf
import json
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
    for f in ("done.json", "trace.bin", "events.bin", "level.bin", "ss_gate.json", "ss_states.json"):
        (out / f).unlink(missing_ok=True)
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
    a = ap.parse_args()
    exe, root, out = str(Path(a.exe).resolve()), str(Path(a.root).resolve()), Path(a.out).resolve()
    ref = Path(a.reference)
    records = [r for r in a.records.split(",") if r]
    out.mkdir(parents=True, exist_ok=True)
    interval = ["--savestates", f"{a.interval:g}"]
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

    restores = []
    if not a.no_g1:
        jobs = {}
        for r in records:
            n = g0[r]["states"]
            for k in range(min(a.shards, n)):
                idx = ",".join(str(i) for i in range(k, n, a.shards))
                extra = interval + witness + engine_args + ["--ss-gate", str(a.seed + k), "--ss-states", idx]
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
                extra = interval + witness + engine_args + ["--ss-gate", str(a.seed + 100 * round_), "--ss-states", ",".join(map(str, sorted(idx)))]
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
                extra = interval + witness + engine_args + ["--ss-gate", str(a.seed), "--ss-states", str(i)]
                alone[(x["record"], i)] = pool.submit(run_engine, exe, root, raws[x["record"]],
                                                      meta[x["record"]]["level"], out / x["record"] / f"alone_{i}", extra)
        for (r, i), job in alone.items():
            job.result()
            p = out / r / f"alone_{i}" / "ss_gate.json"
            first = json.loads(p.read_text())["restores"][0] if p.exists() else {"outcome": "crash"}
            for x in restores:
                if x["record"] == r and x["kind"] == "each" and x["frame"] == states_of[r][i]:
                    x["alone"] = first["outcome"]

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
                        x["outcome"] not in ("pass", "state_differs", "witness_differs"):
                    continue
                want_states = sum(1 for f in frames if f > x["frame"])
                if x.get("states_compared") != want_states or x.get("compared_frames") != played_frames - x["frame"]:
                    bookkeeping.append(f"{r} {x['kind']} {x['frame']}: compared {x.get('compared_frames')} frames of"
                                       f" {played_frames - x['frame']}, {x.get('states_compared')} states of {want_states}")
        for line in bookkeeping:
            print(f"bookkeeping: {line}", flush=True)
    counts = {}
    for x in restores:
        counts[x["outcome"]] = counts.get(x["outcome"], 0) + 1
    # Counted over the restores that were played to the end (a `restored` step is verified but not played):
    #   continuation_equal  the records, events and end equal the straight run's (pass, state_differs, witness_differs)
    #   states_equal        and every later state as well (pass, witness_differs)
    #   witness_equal       and, with --witness, the witness as well (pass)
    played = [x for x in restores if x["outcome"] not in ("restored", "refused", "lost", "not_run")
              and not str(x["outcome"]).startswith("crash")]
    continuations = {"restores": len(restores), "played": len(played),
                     "continuation_equal": sum(x["outcome"] in ("pass", "state_differs", "witness_differs") for x in played),
                     "states_equal": sum(x["outcome"] in ("pass", "witness_differs") for x in played),
                     "witness_equal": sum(x["outcome"] == "pass" for x in played),
                     "restored_not_played": counts.get("restored", 0), "refused": counts.get("refused", 0),
                     "lost": counts.get("lost", 0), "differs": counts.get("differs", 0),
                     "not_run": counts.get("not_run", 0)}
    summary = {"interval_ms": a.interval, "seed": a.seed, "read_only": g0, "continuations": continuations,
               "bookkeeping": bookkeeping,
               "outcomes": counts, "gate_processes": shard_checks if not a.no_g1 else {}, "restores": restores}
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    for r in records:
        mine = [x for x in restores if x["record"] == r]
        c = {}
        for x in mine:
            c[x["outcome"]] = c.get(x["outcome"], 0) + 1
        print(f"continuations {r}: {len(mine)} restores {c}")
        g2 = {}
        for x in mine:
            if x["outcome"] == "state_differs":
                d = "state: " + x.get("state_difference", "?")[:160]
                g2[d] = g2.get(d, 0) + 1
            if x["outcome"] == "witness_differs":
                d = "witness: " + x.get("witness_difference", "?")[:240]
                g2[d] = g2.get(d, 0) + 1
        for d, n in sorted(g2.items(), key=lambda kv: -kv[1]):
            print(f"  {n} restores, first difference {d}")
        for x in mine:
            if x["outcome"] not in ("pass", "restored", "state_differs", "witness_differs"):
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
        all(x["outcome"] in ("pass", "restored") for x in restores)
    print(f"read only {'PASS' if all(e['pass'] for e in g0.values()) else 'FAIL'};"
          f" bookkeeping {'OK' if not bookkeeping else f'{len(bookkeeping)} problems'};"
          f" gate processes {'equal to off' if processes_ok else 'DIFFER'}; continuations {continuations};"
          f" outcomes {counts}; {'ALL PASS' if ok else 'NOT ALL PASS'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
