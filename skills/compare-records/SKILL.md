---
name: compare-records
description: Compare two Ballance TAS records of the same level with btstudio - SR and finish-frame difference, time delta along the route, sector splits, lateral offset, where the routes diverge - and draw a route map. Use to tell which of two records is faster and where time is gained or lost.
---

# Compare two records

`compare` simulates both records and aligns the second ("other") to the first ("reference") by distance along the
reference's route, so the time delta is measured at the same place, not at the same time. Full reference:
`docs/cli.md`, method: `docs/core.md` (Comparison).

## Commands

```sh
btstudio compare ref.tas other.tas --level 1 --splits --json
btstudio compare ref.tas other.tas --level 1 --delta-curve delta.csv --json   # per-frame curve to a file
btstudio map other.tas --level 1 --png other.png --colour speed --json        # route map, coloured by a channel
```

In the REPL (records by name, the reference's project markers become extra split points):

```
open ref.tas --level 1
sim other.tas --level 1
compare ref other --splits
```

## What to read

| Field | Meaning |
|---|---|
| `reference`, `other` | the two run summaries (`finish_frame`, `sr_ms`, `trace_hash`, ...) |
| `sr_delta_ms` | SR(other) − SR(reference); negative = other faster; `null` unless both finished |
| `finish_delta_frames` | finish frame difference; `null` unless both finished |
| `curve.dt_final_ms` | Δt at the last aligned frame |
| `curve.dt_min_ms`, `curve.dt_max_ms` | the most other was ahead (negative) and behind |
| `curve.diverged_frames` | frames of other farther than 4 units from the reference line (a different route); Δt is undefined there |
| `curve.lateral_max`, `curve.gap_max` | largest offset from the reference line; largest ball distance at the same SR time |
| `splits[]` | per sector start (checkpoint), marker and finish: `time_ref_ms`, `time_other_ms`, `delta_ms`, `gain_ms` (negative = other gained in that section) |

The `--delta-curve` CSV has `frame,s,time_ms,dt_ms,lateral,speed_diff,gap,diverged`, one row per frame of other;
empty cells are undefined values. Plot `dt_ms` against `s` for the racing "delta bar".

## Judging the result

- Both summaries must be `state` `complete`; otherwise `ok` is false and the error names the record.
- Which is faster: `sr_delta_ms` when both finished. Where: the `splits[]` row with the largest |`gain_ms`|, then the
  curve around it.
- A large `diverged_frames` means a different route (a shortcut, a fall): read Δt only at the splits there.
- Records of different levels cannot be compared; both use the one `--level`.

## Rules

- **Say "headless HS"** when comparing scores: it equals the game's HS on the finished reference records, and a run
  in the game is the proof.
- Never kill processes by name; stop only a btstudio process you started, by PID.
- Nothing private in committed files: no absolute paths (btstudio's JSON has them), user or host names, keys, tokens.
