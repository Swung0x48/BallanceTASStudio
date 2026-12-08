---
name: sim-and-inspect
description: Simulate a Ballance TAS record headlessly with btstudio and read its result, trace channels and events (finish frame, SR, headless HS, TraceHash, ball position and speed, checkpoints, deaths). Use to check what a .tas does, to get numbers for a frame range, or to confirm a record still finishes.
---

# Simulate a record and inspect it

Use this when you need the outcome of a `.tas` (does it finish, at which frame, with which SR), the state at some
frames, or its events. Full reference: `docs/cli.md`.

## Setup

- The engine and the game copy come from `--engine EXE` / `--game-root DIR`, else `BTS_ENGINE` / `BTS_GAME_ROOT`, else
  the user settings (`btstudio settings engine.x87soft EXE`), else (the engine only) the one bundled in a package
  beside the core library. `btstudio check --json` says what resolves and whether the game copy passes. On this
  repository's machines the paths are in `runtime/notes/` (not in git); never copy them into committed files.
- Every simulating command needs `--level N` (1..13).
- Always pass `--json` and read the one JSON object on stdout: `{"ok", "command", "result", "error"}`.

## Commands

```sh
btstudio info run.tas --json                       # no simulation: frames, rates, key usage
btstudio sim run.tas --level 1 --json              # one run: the run summary
btstudio events run.tas --level 1 --json           # sector, death, respawn, ball_change, level_finish, ...
btstudio trace run.tas --level 1 --fields pos,speed,sector --from 5000 --to 5200 --json
btstudio trace run.tas --level 1 --fields pos,speed --every 66 --csv run.csv --json   # large ranges: write CSV
btstudio channels --json                           # every field name trace accepts
```

## What to read

`sim` → `result`:

| Field | Use |
|---|---|
| `state`, `end_reason` | `complete` + `finish` = the level was finished; `input` = the record ran out first |
| `finish_frame` | event number n of LevelFinish (index + 1); `null` if not finished |
| `sr_ms`, `sr` | the SR when `finish_frame` is set |
| `hs_headless`, `hs_collected`, `hs_pending`, `followers`, `points`, `lives`, `life_bonus` | headless score at the last frame: `hs_headless` = `hs_collected` (points + lives × life_bonus + 100 × level) + `hs_pending` (20 × `followers`, the small score balls still in flight), as the game counts it at the level end |
| `deaths` | deaths during the run |
| `trace_hash` | 16 hex digits; the same record on the same `engine_build` must give the same hash |
| `determinism_errors`, `notices` | must be 0 / empty; anything else is a finding |
| `wall_s` | time for the run, engine launch included |

`trace` → `result.fields` names the columns (`frame` first) and `result.rows` holds `[frame, v1, v2, ...]`; NaN is
`null` (for example ball fields before the ball exists). Frames count from 0; ranges `--from A --to B` are A..B−1.

## Judging success

- The command succeeded when `ok` is true and the exit code is 0. Exit 1 = failed (read `error.message`; for a run,
  `result.error` and `result.frames` show where it stopped), 2 = wrong arguments, 3 = not available yet.
- A record "works" when `state` is `complete`, `end_reason` is `finish` and `deaths` is what you expect.
- Comparing two runs of the same thing: equal `trace_hash` and `engine_build`. A different hash on the same build is
  a determinism bug: report it with the record and the first differing frame (compare `trace` output to find it).

## Rules

- **Say "headless HS".** It counts the small score balls in flight as the game does and equals the game's HS on
  the finished reference records; a run in the game is the proof. An engine that does not count the small balls
  gives `hs_pending` 0, and then the HS can be lower than the game's.
- Never kill processes by name (`Player.exe`, `BallanceMMOSimTool`, `python` run for other projects). The core stops
  only the engines it started; if btstudio itself hangs, stop that btstudio process by its PID.
- Run long batches in the background.
- Nothing private in committed files: no absolute local paths, user names, host names, keys or tokens. Paths in
  btstudio's JSON are absolute; strip them before quoting output in docs or commits.
