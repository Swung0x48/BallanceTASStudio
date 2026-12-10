---
name: edit-and-resim
description: Edit a Ballance TAS record (set or release keys on a frame range, insert or delete frames, change the frame rate) and re-simulate it with btstudio, one-shot or in the REPL with undo. Use for trying input changes, iterative searches over edits, or rewriting a .tas.
---

# Edit a record and re-simulate it

Use this to change a `.tas` and see the effect. For a single change, the one-shot `edit` and `sim` are enough. For a
search over many edits use the REPL: it keeps the engines booted (including a spare), the traces and the undo history,
so each try costs about one run. Full reference: `docs/cli.md`.

## Edit operations

Ranges `A:B` are frames A..B−1 (`A:` = to the end). Several operations in one command apply in order, as one undo
step; if one fails, none is applied.

| Operation | Effect |
|---|---|
| `--set-keys A:B up=1,shift=0` | keys: up, down, left, right, shift, space, q, esc, enter; 1 = held, 0 = released |
| `--insert AT:COUNT` | COUNT empty frames before AT (delta of the frame before) |
| `--delete A:B` | remove frames |
| `--rate A:B 264` | set the rate (fps; delta = f32(1000/rate)); add `--keep-time` to keep key edges at their game time |

## One-shot

```sh
cp run.tas try.tas                                  # never edit a reference record in place
btstudio edit try.tas --set-keys 1200:1260 left=1 --json          # no -o: try.tas is rewritten
btstudio edit run.tas --rate 0: 264 --keep-time -o run264.tas --json
btstudio sim try.tas --level 1 --json
```

Read `result.ops[]` (for `--rate`: `edges_moved`, `edges_lost`, `max_shift_ms` say how lossy the resampling was),
`frames_after`, `game_time_ms_after` and `written`.

## REPL loop

```sh
btstudio repl --json < commands.txt      # or drive stdin line by line from a program
```

```
open try.tas --level 1
sim
edit --set-keys 1200:1260 left=1
wait
undo
wait
save
quit
```

- The first line of output is the `repl` object (ready). Then exactly one JSON object per command line (none for
  blank, `#` and `quit` lines).
- After `sim`, the session follows the record: an edit, `undo` or `redo` that changes played frames restarts the run
  from the newest savestate at or before the edit (the REPL keeps savestates by default: the setting `savestates`,
  else every 2 s of game time), or from frame 0 when there is none, with `--savestates off` and on the phys2002
  backend. `wait` returns `result.records[]`, the run summaries of the new version (same fields as `sim`; with
  savestates, `run_start` says where the run started and why).
- `settings KEY VALUE` never restarts the engines: when it changes something the open session read (an engine, a
  game folder, `pool_size`, `scratch_dir`, a savestate setting), the result has a `note` and the session goes on
  as it was; `restart` closes it, and the next `sim` starts the engines with the new settings.
- `seek FRAME` gives every channel at one frame; `trace`, `events`, `compare` work on record names of the open project.
- Nothing is written until `save` (the project and changed `.tas`), or `edit ... -o FILE`.

## Judging success

- Each line's `ok` is true. A run that did not complete gives `ok` false with the summary in `result`.
- An edit took effect when the new summary differs (`trace_hash`, `finish_frame`, `sr_ms`); `undo` + `wait` must give
  back the earlier `trace_hash` exactly.
- `determinism_errors` must stay 0. The re-run's frames before the edit point are checked against the cached trace; a
  mismatch (`first_mismatch`, a `determinism` notice) is an engine bug to report with the record and frame, never to
  work around.
- An edit after LevelFinish changes nothing in the run (the run already stopped there).

## Rules

- **Say "headless HS"**: it equals the game's HS on the finished reference records; a run in the game is the proof.
- Never kill processes by name. Engines are stopped by the core, by PID; stop only a btstudio process you started.
- Work on copies: reference records (`runtime/reference/`) are read-only.
- Nothing private in committed files (absolute paths, user and host names, keys, tokens).
