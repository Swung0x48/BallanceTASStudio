# btstudio — the command line

`btstudio` is the Studio's command line (design.md §14). It is a thin layer over the core's C API
(`core/include/btstudio/btstudio.h`, docs/core.md) and uses nothing the GUI does not have. Source: `cli/`.

```
btstudio info <file.tas>
btstudio sim <file.tas> --level N
btstudio trace <file.tas> --level N --fields pos,speed,... [--from A] [--to B] [--every K] [--csv OUT]
btstudio trace <file.tas> --level N --raw OUT [--from A] [--to B] [--every K]
btstudio events <file.tas> --level N
btstudio edit <file.tas> [--set-keys A:B up=1,shift=0] [--insert AT:COUNT] [--delete A:B]
              [--rate A:B 264 [--keep-time]] [-o out.tas]
btstudio compare <ref.tas> <other.tas> --level N [--splits] [--delta-curve OUT.csv]
btstudio map <file.tas> --level N --png OUT [--colour CHANNEL] [--width PX]
btstudio render ...        not available (frames: retail play --at FRAME --pictures DIR)
btstudio retail check|install|uninstall [--copy DIR] [--mod FILE] [--yes]
btstudio retail play <file.tas> --level N [--copy DIR] [--verify] [--raw OUT] [--trace-text OUT] [--events OUT]
                     [--at LIST | --every N] [--pictures DIR] [--pause-ms N] [--size WxH] [--draw-all]
btstudio project <sub> FILE.btsproj ...
btstudio channels
btstudio quirks
btstudio settings [KEY [VALUE]] [--unset KEY]
btstudio check [--backend B] [--probe] [--level N] [--copy DIR] [--mod FILE]
btstudio states <file.tas> --level N
btstudio verify <file.tas> --level N
btstudio repl
btstudio help
```

## Common rules

- **Global options**, accepted by every command, before or after the command name:
  - `--json` prints one JSON object per command (below);
  - `--engine EXE` sets the engine executable;
  - `--game-root DIR` sets the game copy;
  - `--backend x87soft|phys2002` picks the backend (default: the project's `backend` setting, else `x87soft`);
  - `--timeout SECONDS` bounds a wait for runs (default: none; the core's own load and stall timeouts still end a hung
    engine). On a timeout the runs are cancelled and the command fails with `BTS_E_TIMEOUT` and `result` `null`. It
    also bounds each probe of `check --probe` (below);
  - `--config-dir DIR` sets the directory of the user settings file (command line only, not on a REPL line);
  - `--snapshots off|on|SECONDS` keeps snapshots while a record plays: the whole world every SECONDS of game time
    (`on` = 2 s; 0.001 to 3600). After an edit behind the playhead the run continues from the newest snapshot at or
    before the edit instead of from frame 0 (docs/snapshots.md). Default in the REPL and for the one-shot `states`
    and `verify`: the user setting `snapshots`, else on (2 s). Every other one-shot command keeps no snapshots
    unless the option is given, whatever the setting: it plays each record once and exits, so the states would cost
    their capture time and memory for no later edit. Only the x87soft backend keeps snapshots; `phys2002` always
    plays from frame 0;
  - `--snapshot-budget MB` is the size the snapshot folder is held to (1 to 1048576; default: the setting
    `snapshot_budget_mb`, else 1024). Snapshots are files in that folder (the setting `snapshot_dir`, else
    `snapshots` in the settings' folder; one packed file per record while no session has it open), kept between runs
    of the program: a record simulated before, or one that
    begins like another, continues from them, also in its first run (docs/snapshots.md, "The store"). Over the
    size, the ones used longest ago are removed.
- **Engine and game root**: `--engine` / `--game-root`, else the environment variables `BTS_ENGINE` /
  `BTS_GAME_ROOT`, else the user settings `engine.<backend>` / `game_root.<backend>` (`btstudio settings`), else, for
  the engine, the one bundled beside the core library (docs/core.md "Engine resolution"). When a command fails and
  the backend is not set up (no engine resolves, no game folder, or one that fails the check), its error message ends
  with a pointer to `btstudio check` and the setting that is missing: `engine.<backend>`, `game_root.<backend>` or
  both (for example `(phys2002 is not set up: see btstudio check; set it with btstudio settings game_root.phys2002
  DIR)` when the bundled engine resolves).
- **Ranges** `A:B` are frames A to B − 1 (B excluded, as in a Python slice). `A:` runs to the end and `:B` starts at 0.
  Frame indices count from 0, and event numbers are n = index + 1 (design §2).
- **Levels**: `--level N` (1..13) is required by every command that simulates. A record's level comes from the project
  when it has one. `--map FILE.nmo` on the same commands runs a custom map in level N's place (it decides the start
  ball, the sky, the music and the level bonus); the record keeps it, as the project keeps it (docs/core.md, "Custom
  maps").
- **Quirks** (the engine's accuracy switches, docs/engine.md 10; `btstudio quirks` lists them): every command that
  takes `--level` also takes `--<id> VALUE` for each quirk that is not locked, with the id's underscores written as
  dashes. A switch takes `on`, `off`, `true`, `false`, `1` or `0`; a count a whole number in its range.

  | Option | Default | Effect |
  |---|---|---|
  | `--legacy-edit on\|off` | on | TASSupport legacy mode's edit of the trafo explosion scripts |
  | `--reset-precision on\|off` | off | BallanceMMO's x87 precision reset at the level load |
  | `--orig-random on\|off` | off | the engine's own Random blocks (x87soft only) |
  | `--extra-x87 on\|off` | on | the score ball's small balls in the 2002 DLL's x87 arithmetic |
  | `--default-mat on\|off` | on | the render manager's Default Mat made at load |
  | `--screen-modes N` | 18 | rows of the display-mode list, 1..1024 |

  The option sets the record's quirk before the command runs it: in a one-shot command for that run, in the REPL as
  an edit of the record (undoable, kept for later commands and saved with the project). A value out of range fails
  with `BTS_E_ARG`, a locked quirk or a value that is not a number or a switch word is a usage error.
- **Simulation**: a command that needs a trace simulates the record's current version (from frame 0, or after an edit
  from a snapshot, below) and waits for the run. A one-shot command starts one engine per record and no spare. Runs
  stop at LevelFinish, plus the SR timer's tail frames.
- **Snapshots.** With snapshots on, a run checks itself: the frames a continued run plays again up to the edit are
  compared with the cached trace, and the engine checks its own restore. A difference, or a restore the engine
  refused, lost or did not answer, makes the record play again from frame 0 by itself; a difference also turns
  snapshots off for that record for the rest of the session and shows as a `determinism` notice. Nothing is needed
  from the user. With snapshots off (`--snapshots off`, the setting `off`, or a one-shot command other than
  `states` and `verify` without the option), the commands' results are as without this option: the run summary has
  no `run_start` or `snapshots` field.
- **Headless HS.** `hs_headless` is the score as the game counts it at the level end, at the last frame of a
  headless run: `hs_collected` (Points + Lives × LifeBonus + the level bonus, 100 × the level number) plus
  `hs_pending` (20 for each small score ball still flying to the ball). It is the game's final HS when the run
  finished the level and its trace agrees with the game (every finished reference record does); a run in the original
  game is the proof (design §8.6). An engine that does not count the small balls gives `hs_pending` 0.
- **Processes**: the core starts and stops only the engines it launched, by their own handle or PID.

### Exit codes

| Code | Meaning |
|---|---|
| 0 | the command succeeded |
| 1 | the command failed: a file, format or core error, a run that did not complete (engine error, crash, stall, cancel), or a timeout |
| 2 | usage error: unknown command or option, missing or malformed argument |
| 3 | not available (`render`) |

The REPL itself exits 0 at end of input or `quit`; each command's own outcome is in its `ok` field.

### JSON output

With `--json` every command prints exactly one line on stdout:

```json
{"ok": true, "command": "sim", "result": {...}, "error": null}
{"ok": false, "command": "sim", "result": null, "error": {"code": "BTS_E_ENGINE", "message": "..."}}
```

- `error.code` is the name of the core's status code (`bts_status_name`: `BTS_E_ARG`, `BTS_E_IO`, `BTS_E_FORMAT`,
  `BTS_E_ENGINE`, `BTS_E_CANCELLED`, `BTS_E_NOT_FOUND`, `BTS_E_RANGE`, `BTS_E_TIMEOUT`, …), `usage`, `not_available`,
  `not_ready` (`check`, `retail check`), `mismatch` (`verify`: the record played again from frame 0 differs from its
  trace), `confirm` (`retail install` and `uninstall` without `--yes`) or `internal`. `error.message` is the core's
  message (`bts_last_error`) or the CLI's.
- When a run ended without completing (engine error, crash, stall, cancel), `result` still holds what is known (the
  run summary below), so a partial trace's frame count and the engine's error are both visible. After a `--timeout`
  it is `null`.
- `btstudio --json` with no command prints one object with `command` `""` and a `usage` error.
- NaN and infinite values are written as `null`. `trace_hash` is a 16-digit hex string. Paths are absolute.

Without `--json` the same result is printed as indented `key: value` text, lists of flat objects as tables, and
errors as `error: CODE: message` on stderr.

## Commands

### info

`btstudio info <file.tas>` reads a record without simulating it.

| Field | Meaning |
|---|---|
| `record`, `tas`, `level` | record name (the file stem), absolute path, level (0 = unknown) |
| `frames`, `game_time_ms` | frame count and the sum of the deltas |
| `rates[]` | `{rate, delta_ms, frames, runs}` per distinct delta, in order of first use; `rate` = 1000 / delta, rounded to 3 decimals |
| `rate_changes` | number of rate runs − 1 |
| `keys[]` | `{key, frames, clips, first}` for up, down, left, right, shift, space, q, esc, enter: frames held, clips (runs), first held frame (`null` if never) |
| `unknown_keys` | key bits above enter found anywhere (kept, not editable) |

### sim

`btstudio sim <file.tas> --level N` runs the record once. The result is the **run summary**, which `compare` and the
REPL's `wait` also use:

| Field | Meaning |
|---|---|
| `record`, `tas`, `level`, `backend` | what was run |
| `quirks` | the record's quirks by id: a switch as `true` / `false`, a count as a number |
| `engine_build` | the engine's HELLO build string (BallanceMMO commit and patch hash) |
| `state` | `complete`, `failed`, `cancelled`, `stale`, `running` or `empty` |
| `end_reason` | `finish`, `input` (the input ran out), `gameover`, `end_frame`, `cancelled`, `error` |
| `frames` | trace frames (the record's frames played) |
| `record_frames` | frames in the record |
| `finish_frame` | event number n of LevelFinish (`null` if the level was not finished) |
| `sr_ms`, `sr` | SR timer after the run (BML+ rule) as a double and as `m:ss.mmm` (truncated); `null` if never started. It is the SR only when `finish_frame` is set; otherwise it is the timer where the input ran out |
| `sr_f32_ms`, `sr_f32` | the same run's SR on a float32 timer (`bts_trace_sr_f32`, docs/core.md "The SR clock"), the value record names usually carry; `null` unless the level was finished |
| `points`, `lives`, `life_bonus` | Energy at the last frame |
| `followers` | small score balls in flight at the last frame (0 from an engine that does not count them) |
| `hs_headless` | `hs_collected + hs_pending`: the HS as the game counts it at the level end (the final HS when `finish_frame` is set) |
| `hs_collected` | points + lives × life_bonus + 100 × level at the last frame (the channel `hs`) |
| `hs_pending` | 20 × `followers` (the channel `hs_pending`) |
| `deaths` | death events |
| `trace_hash` | the engine's TraceHash (FNV-1a over frame and ball matrix, docs/engine.md §3); `null` unless complete |
| `determinism_errors`, `first_mismatch` | frames of a re-run that differed from the cached trace before the edit point, and the first one; never ignored |
| `error` | the engine or run error, `""` if none |
| `wall_s` | seconds from the start of the run(s) to the end of the wait, engine launch and boot included |
| `run_start` | with snapshots on: how the record's last run in this session started, `null` before its first run: `from_frame` (0, or the frame of the snapshot it continued from), `from_snapshot`, `restore_ms` (the restore's time, `null` for a run from frame 0), `reason` (why a run from frame 0 did not continue from a snapshot, `null` when it did) and `reason_text`. A record's first run in a session continues from a snapshot too when the folder holds one that fits it. Reasons: `first_run` (the record's first run in the session, and no stored snapshot fits it), `off` (snapshots are off for the record: the session, the backend, or an earlier difference or restore that could not be put back), `no_state` (no stored snapshot at or before the edit), `refused`, `lost`, `no_answer` (the restore did not happen; `reason_text` gives the engine's reason), `fault` (a check found the continued run wrong; `reason_text` says where) |
| `snapshots` | with snapshots on: `enabled` (the record keeps and uses snapshots now), `states`, `bytes`, `oldest_frame`, `newest_frame` (`null` if none), `restores` and `refusals` in this session, `last_restore_frame`, `last_restore_ms`, `last_refusal` (the reason, `""` if none), `check` (the check from frame 0 of the current version: `none`, `pending`, `passed`, `fault`) |
| `notices[]` | `{kind, frame, text}`: `engine_error`, `determinism`, `restore_refused` (frame = the frame asked for, text = the reason), and engine `warning` / `error` log lines |

### trace

`btstudio trace <file.tas> --level N --fields F1,F2,... [--from A] [--to B] [--every K] [--csv OUT]` simulates and
prints channels for frames A to B − 1 (default: all), every K-th frame.

- A field is a channel name (`btstudio channels`: raw trace fields such as `ivp_pos.x`, `contact0.pressure`,
  `ball_matrix.9`, and derived channels such as `speed`, `accel_lat`, `height`, `hs`, `key.up`), or a group prefix:
  `pos` = `pos.x,pos.y,pos.z`, `velocity` = `velocity.x,…`, `contact0` = every `contact0.*` channel.
- `--from` above `--to`, a negative `--from` or `--every` below 1 is a usage error, found before anything runs; a
  range past the end of the trace fails with `BTS_E_RANGE`.
- Result: `record`, `fields` (the column names, `frame` first), `from`, `to`, `every`, `row_count`, and either
  `rows` (arrays `[frame, v1, v2, …]`) or, with `--csv`, `csv` (the file written: a header line, then one line per
  row; NaN is an empty cell; numbers are the shortest text that reads back to the same double).
- `--raw OUT` writes the whole records instead (no `--fields` needed): one 392-byte `bts_trace_record` (bts_proto.h)
  per row, back to back, with no header. The reserved fields read 0. Result: `raw` (the file written) instead of
  `csv` / `rows`. It is for comparing a run byte for byte, for example with the engine's batch `trace.bin`
  (`scripts/gate_reference.py`).

### events

`btstudio events <file.tas> --level N` simulates and lists the events: `record`, `events[]` with
`{frame, n, kind, a, b, text}`. Kinds: `level_start` (a = level), `sector` (a = new sector), `death` (a = lives left),
`respawn`, `ball_change` (a = new, b = old ball type), `extra_point` (a = points added since the last one), `extra_life` (a = lives),
`level_finish`, `game_over`, `pause`, `ballnav`, `camnav` (a = 1 on, 0 off), `sr_start`, `warning` (text).

### edit

`btstudio edit <file.tas> OPS... [-o out.tas]` applies the operations in the order given, as one undo step, and writes
the record. **Without `-o` the input file is rewritten.** With `-o` and no operations the record is written unchanged.

| Operation | Effect |
|---|---|
| `--set-keys A:B up=1,shift=0` | sets or releases keys on frames A..B−1 (up, down, left, right, shift, space, q, esc, enter) |
| `--insert AT:COUNT` | inserts COUNT frames before frame AT, with no keys and the delta of the frame before |
| `--delete A:B` | deletes frames A..B−1 |
| `--rate A:B RATE` | sets the delta of frames A..B−1 to f32(1000 / RATE); key runs keep their frame counts |
| `--keep-time` | with `--rate`: key edges move to the nearest frame of the new rate, so game time is kept (lossy when the rate drops) |

Each range is read against the record as the earlier operations left it. If one operation fails, none is applied
and the undo and redo history stay as they were (`bts_edit_abort`).
Result: `record`, `ops[]` (each with `op`, its range, and for `rate` the core's report: `mode`, `old_frames`,
`new_frames`, `old_time_ms`, `new_time_ms`, `edges`, `edges_moved`, `edges_lost`, `max_shift_ms`), `frames_before`,
`frames_after`, `game_time_ms_before`, `game_time_ms_after`, `written` (path or `null`), `undo_steps`.

### compare

`btstudio compare <ref.tas> <other.tas> --level N [--splits] [--delta-curve OUT.csv]` simulates both records (in
parallel when the pool allows) and aligns `other` to the reference by distance along the reference's route
(design §12.3, docs/core.md).

| Field | Meaning |
|---|---|
| `reference`, `other` | the two run summaries |
| `sr_delta_ms` | SR(other) − SR(reference); negative = other is faster; `null` unless both runs finished |
| `finish_delta_frames` | finish frame of other − reference; `null` unless both runs finished |
| `curve` | `samples`, `diverged_frames` (frames farther than 4 units from the reference line), `dt_final_ms` (the last defined Δt), `dt_min_ms`, `dt_max_ms`, `lateral_max` (largest offset from the reference line), `gap_max` (largest distance between the balls at the same time) |
| `splits[]` (with `--splits`) | `{kind, sector, name, frame_ref, frame_other, time_ref_ms, time_other_ms, delta_ms, gain_ms}`; kinds `sector`, `marker` (the reference's project markers), `finish`; gain < 0 = other gained |
| `delta_curve` | with `--delta-curve`: the CSV written, columns `frame,s,time_ms,dt_ms,lateral,speed_diff,gap,diverged`, one row per frame of other |

Δt = t_other(s) − t_ref(s): negative means other is ahead at that point of the route. Δt is undefined (null / empty)
where the routes diverge. All times (`time_ms`, `time_ref_ms`, `time_other_ms`) are each record's SR timer, so pauses
and the wait from a death to the respawn do not count; before the SR start they are game time, negative. The finish
split's `delta_ms` equals `sr_delta_ms` when both runs finished (docs/core.md, Comparison).

### map

`btstudio map <file.tas> --level N --png OUT [--colour CHANNEL] [--width PX]` simulates and draws the top-down map
(x to the right, z upward) with the route, solid or coloured by a channel. Result: `record`, `level`, `png`, `colour`,
`frames`.

### render

Not available: `render` fails with exit code 3 and `error.code` = `not_available`; its message points to
`retail play --at FRAME --pictures DIR`, which saves the original game's picture of a frame.

### retail

`btstudio retail` plays a record in the original game: `Player.exe` of a game copy with BML+ and the mod BTStudioIO,
started hidden (docs/retail.md). Windows only; elsewhere the commands that start or change a copy fail with
`BTS_E_UNSUPPORTED`.

```
btstudio retail check [--copy DIR] [--mod FILE]
btstudio retail install [--copy DIR] [--mod FILE] [--yes]
btstudio retail uninstall [--copy DIR] [--yes]
btstudio retail play <file.tas> --level N [--copy DIR] [--mod FILE] [--verify] [--raw OUT] [--trace-text OUT]
                     [--events OUT] [--visible] [--keep-focus] [--run-delay-ms N]
                     [--at LIST | --every N] [--pictures DIR] [--pause-ms N] [--size WxH] [--draw-all]
```

- **The game copy** is `--copy DIR`, else the user setting `retail.copy`. It is a Ballance folder the user prepared:
  BallancePlayer, BML+, the 2002 `physics_RT.dll` and `Bin/Player.ini` with `FullScreen=0`. The Studio changes it
  only by installing or removing `ModLoader/Mods/BTStudioIO.bmodp`.
- **The mod** is `--mod FILE`, else the setting `retail.mod`, else the one beside the core library
  (`mod/BTStudioIO.bmodp`), the engine rule of docs/core.md.

**check** reads the copy and changes nothing. Result: `copy`, `ok` (every required item is OK), `player_version`,
`bml_version`, `bml_supported` (the BML+ release the mod is built for), `mod_state` (`missing`, `installed` = the
resolved build byte for byte, `other_build`), `mod_build`, `other_mods[]`, `conflicts[]` (mods that also drive the
game: BallrainIO, TASSupport, BallanceTAS), `width`, `height`, `fullscreen`, `skip_opening` (from `Bin/Player.ini`;
`null` when not set), `running_pid` (a `Player.exe` of this copy that runs now, else `null`), `items[]` (`id`,
`path`, `required`, `state`: `ok`, `missing`, `wrong_hash` or `bad`, `detail`) and `mod` (the resolved mod, as
`check`'s `engine` object). Exit 0 when `ok`; otherwise 1 with `error.code` `not_ready`, the whole result, and a
message naming each required item that is not OK.

**install** and **uninstall** ask first. Without `--yes` the result is the plan (`copy`, `plan`: the text of what
would change, `changed` `false`), nothing changes, and the command exits 1 with `error.code` `confirm`. With `--yes`
the plan is carried out and `changed` says whether the copy changed (installing the build that is already there
byte for byte writes nothing). Both touch only
`ModLoader/Mods/BTStudioIO.bmodp`, and both are refused (`BTS_E_BUSY`) while a `Player.exe` of the copy runs.
Install is also refused, and its plan ends with a `Refused:` line saying why, when the mod would be of no use in the
copy: no `ModLoader/Mods` folder or no `BuildingBlocks/BMLPlus.dll` (`BTS_E_NOT_FOUND`: BML+ is not installed), a BML+
that is not the release this build of the mod is made for (it would not load), or a mod that also drives the game
(BallrainIO, TASSupport, BallanceTAS: `BTS_E_NOT_READY`, as `play` refuses it). Installing the build that is already
there byte for byte writes nothing and is not refused for these.

**play** runs the copy check first. It refuses the run (exit 1, `BTS_E_NOT_READY`, the copy check as `result`) when
a required item is missing or not usable as it is: no player, full screen, `Tweak.Overclock` on in `BML.cfg`,
another BML+ release than the mod's, the mod not installed or another build of it, a mod that also drives the game,
a missing game file. A required file with another hash is only a warning (`copy_warnings`), with the warnings of
`Player.ini` (not 4:3, `SkipOpening=0`) and a problem with the record's own level file: the game plays with the
copy's own files, the game checks `physics_RT.dll` itself when it starts, and `--verify` shows what a file changes.
Then the game starts hidden, plays the whole record and stops at LevelFinish (after the SR timer's tail frames), at
GameOver or at the end of the input. The game takes only the legacy edit (`--legacy-edit`) from the record's quirks;
the other quirk options act on the headless run of `--verify`.

| Field | Meaning |
|---|---|
| `record`, `tas`, `level`, `legacy_edit` | what was played |
| `copy`, `player_version`, `bml_version`, `mod_build` | the game copy |
| `engine_build` | the mod's build string, as the game started it |
| `state` | `ended` or `failed` |
| `end_reason` | as `sim`: `finish`, `gameover`, `input`, `error`, ... |
| `frames`, `record_frames` | frames played (records written), frames in the record |
| `finish_frame` | event number n of LevelFinish, `null` if the level was not finished |
| `sr_ms`, `sr` | the SR timer at the end (tail frames included), as a double and as `m:ss.mmm` (truncated) |
| `sr_at_finish` | the SR timer after the LevelFinish frame |
| `sr_tail_frames` | frames the SR timer ran after LevelFinish |
| `points`, `lives`, `life_bonus`, `level_bonus`, `followers`, `hs` | the game's own HS at the end of the run and its parts: `hs` = points + 20 × followers (small score balls still flying to the ball) + lives × life_bonus + level_bonus, read where the run ended (after a LevelFinish, when the SR timer's tail ends, as the end screen counts it); `null` for a part the mod could not read, and `hs` is `null` when the level was not finished (the level bonus is awarded only at a level's end; the parts are still given) |
| `bml_hs` | BML+'s own HS counter |
| `trace_hash` | the run's TraceHash (FNV-1a over frame and ball matrix, as the engines'); `null` unless `ended` |
| `delta_mismatches`, `key_blocked_frames`, `fpu_restores` | the mod's checks: frames whose delta the game did not keep, frames where BML+ held the keyboard, picture frames after which the FPU state was restored; 0 in a good run |
| `movement_check_0`, `rand_seed_0`, `cold_start` | the physics values read at frame 0, and whether they are a freshly started game's (4 and 3560118427), as when the references were recorded |
| `menu_wait_ms` | how long the game waited at its main menu for the run |
| `launch_s` | from the start of `Player.exe` to its main menu (the Studio's clock) |
| `level_load_s`, `run_s`, `frames_per_second` | the mod's clock: the level load (to frame 0), the frames to the end, frames per second of `run_s` |
| `wall_s` | from the start of the game to the end of the run |
| `error` | why the run failed, `""` otherwise |
| `copy_warnings[]` | the copy check's warnings that concern this run |
| `raw`, `trace_text`, `events` | the files written |
| `verify` | with `--verify`, below |

- `--raw OUT`: every record, 392 bytes each (`bts_trace_record`), as `trace --raw` writes them.
- `--trace-text OUT`: the SimTool `--tas-trace` line of every record with a ball: `n Ball_Wood m0 ... m11`, n = frame
  + 1, each matrix float as `%.9g`, `\n` line ends; the form of the reference `trace.txt` files, so a run is compared
  line by line. The run also has a line at n = LevelFinish, which the references do not.
- `--events OUT`: the object `btstudio events` prints (`record`, `events[]`), one line of JSON.
- The files are written also when the run fails, with the frames it played.
- `--verify` runs the same record headless on `--backend` (default here `phys2002`, the physics the game has) while
  the game plays, with `--engine` and `--game-root` as on every command, and compares the two runs
  (`bts_retail_verify_traces`, docs/retail.md). `verify`: `backend`; `equal` (the ball, LevelFinish and both SR
  values equal); `frames_compared`; `first_ball_difference` (n of the first frame whose ball differs bitwise: its
  presence or one of the 12 matrix floats, or the first frame only one run played; `null`); `max_position_error`
  (world units); `finish_equal`, `sr_equal`, `hash_equal`; `first_other_difference` and `other_field` (the first
  frame and field where a secondary field differs: input, ball type, sector, Energy, SR, the state flags, and the IVP
  fields and the ball's contacts (`airborne`, `contact_total`, `contact_count`, `contact_kind`, `contact_pressure`,
  `contact_gap`) where both runs have them; `null`; docs/retail.md lists the differences that are known and why); `headless` (the headless run's summary, as `sim`). A difference is a
  result, not a failure: the command exits 0. It fails (exit 1) when the headless run did not complete.
- A run that did not end normally (the game crashed, stalled, or refused the run) fails the command: exit 1,
  `BTS_E_ENGINE`, the message says what happened and what to look at, and `result` holds what is known (`state`
  `failed`, the frames played). The core's own refusals come before the game starts: `BTS_E_BUSY` (the copy's
  `Player.exe` runs), `BTS_E_NOT_READY`, `BTS_E_NOT_FOUND`, `BTS_E_RANGE` (more than 131 072 frames). On `--timeout` the
  game is stopped and the command fails with `BTS_E_TIMEOUT` and `result` `null`.
- `--visible` shows the game window (to see a dialog it shows), `--keep-focus` stops the mod from handing the
  foreground back, and `--run-delay-ms N` holds the run N ms at the main menu (diagnosis only; the recordings never
  waited there).

**A paced run** (`--at`, `--every` or `--draw-all`) drives the game the way the Game
View will (docs/core.md "Retail", "Paced playback"); it exists for tests of pacing and pictures:

- `--at LIST` (frames, comma separated, in the order given) or `--every N` (frames N, 2N, ...): the targets. The game
  is sought to each in turn (`bts_retail_set_target` without `BTS_RETAIL_TO_END`) and the command waits until it is
  there (and its picture, with pictures). A target behind the game starts a new game, which plays the frames before
  it again with rendering off. After the targets the record's last frame is the target, and the run ends at
  LevelFinish or GameOver as a batch run does; a record with neither stops at its last frame (`end_reason` `input`).
- `--pause-ms N`: the game is held N ms at each target (it waits for its next frame meanwhile).
- `--pictures DIR`: each target's picture, read back from the game, as `DIR/frame_<n>.png`.
- `--size WxH`: the picture size, 4:3 (default 960x720); the game's own size (`Bin/Player.ini`) is scaled to it.
  Without `--pictures`, `--size` or `--draw-all` a paced run draws nothing.
- `--pictures` and `--pause-ms` need `--at` or `--every`, and `--size` needs one of `--at`, `--every`, `--draw-all`;
  otherwise the command is a usage error (exit 2) rather than a batch run that ignores them.
- `--draw-all`: the game also draws and reads back every frame, not only the targets (`BTS_RETAIL_DRAW_ALL`, a
  diagnosis: drawing must not change a record). Slow: about 80 frames/s on the development machine with little other load, 33 to 56 under load.
- The result is a batch run's, plus `paced`: `targets`, `pause_ms`, `picture_size` (`null` without pictures),
  `draw_all`, `launches` (games started), `last_fast_forward_fps` (frames per second of the last game's way to its
  first target, on the Studio's clock), `prefix_difference` (the frame where a new game differed from the earlier one
  over the frames both played, `null`) and `pictures[]` (per target: `target`, `seconds` from the seek until the game
  was there, `launches` so far, `launch_s` and `fast_forward_fps` of the game that got there, `frame` and `old` of the picture
  then shown, `file`).
- `launch_s` and the mod's times (`level_load_s`, `run_s`, `frames_per_second`) are the last game's; a paced game's
  `run_s` includes its waits.

```
$ btstudio retail play SR01_1_14_457_264.tas --level 1 --verify --trace-text sr01.txt
...
state: ended
end_reason: finish
frames: 20587
finish_frame: 20587
sr_ms: 74446.96898698807
sr: 1:14.446
sr_at_finish: 74439.39322948456
sr_tail_frames: 3
trace_hash: 9457cc005e379549
cold_start: true
launch_s: 2.6880491
run_s: 1.9595494
frames_per_second: 10506
verify:
  backend: phys2002
  equal: true
  frames_compared: 20587
  ...
```

### project

One-shot form `btstudio project SUB FILE.btsproj ARGS...` opens the project, applies the change and saves it (the
project file and any `.tas` whose frames changed). In the REPL, `project SUB ARGS...` works on the open project and
`save` writes it.

| Sub-command | Effect |
|---|---|
| `new FILE` | creates an empty project file |
| `show` | prints the project |
| `add TAS [--level N] [--name NAME]` | adds a record (the same file twice is one record) |
| `remove RECORD` | removes a record |
| `record RECORD key=value...` | sets record properties: `name` (none of `, / \ : * ? " < > \|`), `level`, `colour` (`#rrggbb`), `ball_order`, `notes`, `tas`, and `quirk.ID` (a quirk, as the options above); `level`, `colour`, `ball_order` and quirks are undoable |
| `setting KEY [VALUE]` | shows or sets a project setting: `backend` (`x87soft` or `phys2002`), `default_rate` (a positive number), `playback_speed` (0 = unlimited), `view.display_rate` (Game View pictures per second; 0 = every picture), `compare.reference`, `compare.others`. The Game View's picture size is not a project setting: it is the user setting `view.size`, 4:3 only |
| `marker-add RECORD FRAME NAME [--colour #rrggbb]` | adds a marker (undoable) |
| `marker-remove ID` | removes a marker |

Every sub-command prints the project: `path`, `dirty`, `settings`, `records[]` (`name`, `level`, `frames`,
`game_time_ms`, `colour`, `ball_order`, `quirks`, `modified`, `tas`, `notes`), `markers[]` (`id`, `record`, `frame`, `name`,
`colour`), `map_marks[]`, `colour_rules[]`, `undo_steps`, `redo_steps`.

### channels

`btstudio channels` lists every trace channel: `channels[]` with `{name, unit, derived, description}`.

### quirks

`btstudio quirks` lists the engine's accuracy switches from the core's table: `quirks[]` with `{id, name, kind
(switch or count), default, min, max, locked, backends[], locked_reason, description, basis}`. Locked ones are listed
for completeness and cannot be set.

### settings

The user settings (per machine, never in a project; docs/core.md). `btstudio settings` lists them, `settings KEY`
shows one, `settings KEY VALUE` sets and saves one, `settings --unset KEY` removes one (one of these per line). Keys: `game_root.x87soft`,
`game_root.phys2002`, `engine.x87soft`, `engine.phys2002`, `pool_size`, `scratch_dir`, `language`,
`engine.render` and `view.size` (the GUI's Game View), `ui.scale` (the GUI's interface scale, 0.75 to 2),
`time_unit` (`game` or `physics`: the second the GUI's speeds and accelerations are shown per), `key.*`,
`snapshots` (seconds of game time between
snapshots, or `off`; unset or `on`: 2), `snapshot_budget_mb` (the size the snapshot folder is held to), `snapshot_dir` (the folder; default `snapshots` in the
settings' folder), `snapshot_homes` (idle engines kept with a record's level loaded, default 2). Result: `path` (the settings file), `version` (the version the file is marked with, "" when none; docs/core.md), `values`, and in a REPL with an open session `note` when the line
changed a setting the session read when it opened (the session keeps what it started with until `restart`).

### check

`btstudio check [--backend B] [--probe] [--level N]` says whether the Studio can run here (docs/core.md "Engines and
setup"). For each backend (`x87soft`, `phys2002`) it gives `ready` (the core's `bts_backend_ready`), `problems` (one
string per reason when not ready), `engine` (`path`, `source`: `option`, `setting`, `bundled` or `none`, `exists`,
`build_id` of a bundled engine, and of the retail mod whatever its source, `setting`, `bundled_path`), `game_root`, and when a game folder is set
`game_check_ok` and `game_check[]` (`id`, `path`, `required`, `state`: `ok`, `missing` or `wrong_hash`, `detail`). A
game folder that does not exist (or is a file) is one reason, not every file missing: `problems` says
`the game folder DIR does not exist`, `game_check_error` the core's message, and `game_check[]` is empty.
`--probe` starts each backend's engine once (`bts_probe_*`: HELLO, LOAD of level `--level`, default 1, LOADED, BYE)
and adds `probe` (`state`, `level`, `engine_build`, `proto_version`, `physics_sha256` for phys2002, `load_ms`,
`total_ms`, and on failure `error` and `log_tail`). A probe still running after `--timeout` seconds is cancelled
(state `cancelled`, `error` naming the timeout); without `--timeout` only the core's load timeout (120 s) ends it.
`render` is the Game View's engine (resolved, and probed with `--probe` on the game folder given by `--game-root` or
`BTS_GAME_ROOT` whatever the backend, as the GUI's Game View does, else `game_root.x87soft`); it does not count toward
the exit status. `usable` is `ready`, and with `--probe` also a probe that reached LOADED.

`retail` is the original game (`btstudio retail`): `mod` (the resolved mod, `--mod` else the setting `retail.mod`),
and for the copy `--copy`, else the setting `retail.copy`, the fields of `retail check` (with `problems`, the
required items that are not OK). Without a copy it says so in `problems` and `copy` is `null`. With `--probe` and a
copy that can play, the game is started hidden to its main menu and asked to exit (`probe`: `state` `ok`, `failed` or
`cancelled`, `level`, `engine_build`, `load_ms` from the start to the main menu, `total_ms` with the exit, and
`error`); a copy that cannot play is not started. `usable` is that the copy can play, and with `--probe` also that the
probe reached the main menu. It never counts toward the exit status.

`--engine` and `--game-root` (and `BTS_ENGINE`, `BTS_GAME_ROOT`) apply to the backend `--backend` names, else to
`x87soft`, as on every command. Exit status 0 only when `x87soft` is usable, and with `--backend` also that backend;
otherwise 1 with the error code `not_ready` and the whole result. The message names each backend that counts and is
not usable with only what it lacks, for example `not usable: x87soft (set it with btstudio settings game_root.x87soft
DIR)` when the bundled engine resolves, or `x87soft (its probe failed: see backends.x87soft.probe)`.

```
$ btstudio check --probe
backends:
  x87soft:
    ready: true
    engine:
      path: .../engine/x64soft/BallanceMMOSimTool.exe
      source: bundled
      build_id: bts-x64soft-ba5ba279-bd37c8d6
    ...
    probe:
      state: ok
      engine_build: bts-engine x87soft bts-x64soft-ba5ba279-bd37c8d6
      proto_version: 3
      load_ms: 348
```

### states

`btstudio states <file.tas> --level N` simulates the record and lists the snapshots its engine holds (none when
`--snapshots off` or the setting `off` turns them off, and none on the 2002 backend); in the
REPL, `states [RECORD]` reports the session's record as it is now, without running anything. Result: `record`,
`interval_s` (the game time between snapshots the session asks for, `null` when off; the 2002 backend is asked too
and keeps none: `enabled` false, `states` 0), then the fields of the summary's `snapshots`
object, `frames` (the frames of the states an edit could continue from now, ascending: the states the record's engine
holds, without those after an edit not yet replayed; `[]` when none) and `run_start`.

### verify

`btstudio verify <file.tas> --level N` (in the REPL `verify [RECORD]`) plays the record's current version again from
frame 0 on a fresh engine that keeps no snapshots and compares every frame, every event and the run's end with its
trace (`bts_session_verify`). The record is simulated first when its trace is not there or not current. With
snapshots on, a REPL session also makes this check by itself, when it is idle, after a run that continued from a
snapshot; `verify` asks for it at once and waits for it (`--timeout` bounds the wait).

| Field | Meaning |
|---|---|
| `record`, `frames`, `trace_hash` | the record and its trace after the check |
| `check` | `passed`, or `fault` when the check, or one the session made by itself while `verify` waited, found a difference |
| `difference` | `{frame, text}`: the first difference found, `null` if none |
| `wall_s` | seconds from the command to its result |
| `snapshots` | as in the run summary |

Exit 0 when the check passed. A difference fails the command (exit 1, `error.code` `mismatch`, the result as above):
the record was then played again from frame 0, its snapshots are off for the rest of the session, and the trace the
result reports is that replay's. A check that could not run (its engine failed) fails with `BTS_E_ENGINE`. With
snapshots off, or on the `phys2002` backend (which keeps no snapshots), the command fails with `BTS_E_UNSUPPORTED`.

## The REPL

`btstudio repl [global options]` reads one command per line from stdin and keeps one project, one session (its
engines, a booted spare engine, the traces) and the undo history between lines. Words are split on blanks; `"..."` or
`'...'` group words (no escapes, so Windows paths stay as typed). Empty lines and lines starting with `#` are skipped.
`quit` or `exit` ends it. With `--json`, the REPL first prints the object of the `repl` command itself (`result`
`null`), which tells a driving program that it is ready; then one object per command line (none for blank, `#` and
`quit` lines). Output is flushed after every command.

- **Records**: where a one-shot command takes a `.tas` file, a REPL command takes a record name of the open project or a
  `.tas` file (imported into the open project the first time, the same record afterwards). With no record argument
  it acts on the **current record**: the last one named, opened or imported.
- Every one-shot command works in the REPL, and these are REPL-only:

| Command | Effect | Result |
|---|---|---|
| `open FILE.btsproj` or `open FILE.tas [--level N]` | closes the open project and session and opens this one | the project (as `project show`) |
| `save [FILE.btsproj]` | writes the project and every changed `.tas`; a project opened from a `.tas` (no project file, no FILE) writes only the changed `.tas` files (their `modified` flag stays set: the project itself was not saved) | the project, plus `written[]` (the `.tas` files written when there is no project file) |
| `seek FRAME [RECORD]` | one frame of the trace | `record`, `frame`, `events[]` at that frame, `values` (every channel) |
| `undo`, `redo` | one step of the edit history | `undone` / `redone` (the step's label), `undo_steps`, `redo_steps` |
| `wait [RECORD...]` | waits until no run is going or due | `records[]`: run summaries of the records named, or of every record the session has simulated |
| `status [RECORD...]` | where each run is now, without waiting | `busy` (a run or a restore is going or due), `records[]`: run summaries (without `wall_s`) of the records named, or of every record the session has simulated |
| `engines` | what the session runs with and its engine processes now (it takes what the engines have sent first, as `status` does); opens no session | `session` (`null` without one): `backend`, `engine`, `game_root`, `scratch_dir`, `pool_size`, `spare`, `snapshots` (`interval_s`, `null` when the session keeps none; `budget_mb`, the size the snapshot folder is held to; `stored_mb` and `stored`, what the folder holds now, for every record; `dir`, the folder; `homes`), as the session read them when it opened. `engines[]`: `role` (`run`, `home`: idle with a record's level loaded, `spare`, `check`: the check from frame 0, `ending`), `activity` (`starting`, `loading`, `playing`, `restoring`, `waiting`, `ended`), `record` (its name, or `null`), `level`, `pid`, `frame` and `frames` (a run or a check: how far the engine has played and the record's length; else `null`), `states`, `state_mb`, `memory_mb` (the process's private memory; `null` where the system does not tell), `build` |
| `restart` | closes the session: its engines stop, its traces and snapshots go with it, and the next run starts the engines with the settings as they are now | `closed` (whether a session was open) |

- **Edits re-simulate.** After `sim`, the session follows the record: an `edit`, `undo` or `redo` that changes frames
  the engine has already played restarts the run (debounced): from frame 0, or with snapshots on from the newest
  snapshot at or before the first changed frame. The old trace stays as stale frames until the new run replaces them.
  `wait` (or any command that needs the trace) returns the new result; its `run_start` says where the run started and,
  when it started at frame 0, why. An edit past
  the LevelFinish of a finished run changes nothing and starts nothing. A new level (`--level N`, or `project record`
  with `level=` or `ball_order=`) makes the whole trace stale, so the next command that needs it runs the record
  again.
- The re-run's frames before the edit point are checked against the cached trace; a difference shows as
  `determinism_errors` / `first_mismatch` and a `determinism` notice, and is a bug to report.
- Global options given on a REPL line stay in force for later lines. Changing `--engine`, `--game-root`, `--backend`
  (or the project's `backend` setting), `--snapshots` or `--snapshot-budget` closes the session and opens a new one;
  its traces and snapshots are lost. So do `open` and `project new`.
- A `settings` line never restarts the engines. The session reads its engine, the game folder, `pool_size`,
  `scratch_dir` and the snapshot settings (`snapshots`, `snapshot_budget_mb`, `snapshot_homes`) when it opens;
  a line that changes what a session would read of them while one is open is saved, leaves the session alone and
  says so in its result's `note`. The values are compared as the engines read them, and only those the session
  reads count: a row of the other backend, a row an option overrides (`--engine`, `--game-root`, `--snapshots`,
  `--snapshot-budget`), a snapshot row on a 2002 session, or a value put back to what the session started with
  has no note. Until the engines restart, the commands keep reporting what the open session
  does (`states`' `interval_s`, the summary's `run_start` and `snapshots`). `restart` closes the session (result:
  `closed`, whether one was open): its engines stop, its traces and snapshots are lost, and the next run opens a
  session with the settings as they are now.

Example (an agent's edit-and-resimulate loop):

```
$ btstudio repl --json --engine ENGINE --game-root GAME
open run.tas --level 1
sim
edit --set-keys 20000:20100 right=1
wait
undo
wait
quit
```

With snapshots (the REPL reads a line whose first word starts with `#` as a comment, so a comment takes a line of its
own):

```
$ btstudio repl --json --snapshots on --engine ENGINE --game-root GAME
open run.tas --level 1
sim
edit --set-keys 20000:20100 right=1
# run_start: the snapshot's frame and the restore's time, or frame 0 and why
wait
# the check from frame 0: passed
verify
quit
```

## Reference gate through the CLI

`scripts/gate_reference.py` runs the design 8.6 reference gate on the path a user or agent takes: for every record in
`BTS_REFERENCE_DIR` it drives `btstudio repl --json` (`open`, `sim`, `trace --raw`, `events`, so every check reads one
run through the core, the control pipe and the shared block) and also runs the same engine in batch mode
(`--studio-host --batch --stop-at-gameover`, the stop rules the core's runs use).

```
python scripts/gate_reference.py --cli build/x64/bin/btstudio --engine ENGINE --game-root "$BTS_GAME_ROOT" \
    --reference "$BTS_REFERENCE_DIR" --out runtime/gate/cli-x64 [--backend phys2002] [-j 3] [--snapshots 2]
```

`--snapshots off|on|SECONDS` is given to every `btstudio repl` the gate starts, so the CLI's runs keep snapshots while
they play (without it each REPL runs with its own empty settings folder, so with the default: snapshots on). The checks
are the same: a run that keeps snapshots must still equal the batch run. Each record's entry in `summary.json` keeps
the run summary's `snapshots` block, so a reader can see that states were kept.

- **CLI = batch** (every record): every trace record byte for byte and the same count, the run summary (end reason, frames, finish frame, SR, TraceHash), the events, and the ball trace
  written as SimTool `--tas-trace` lines byte for byte against the batch `trace.txt`.
- **Retail** (judged records, as in `engine/tools/gate_simtool.py`): the LevelFinish frame, the final SR and the SR
  at LevelFinish equal `meta.json`, and the ball trace equals the retail `trace.txt` through LevelFinish. The SR tail
  frame count is not checked here: the core does not receive it (`bts_msg_done` has no field for it); the engine's
  own gate checks it (docs/engine.md section 5).
- Headless HS is shown in two columns and not judged: `hs_collected` against `hs_mod`, the recording mod's points +
  lives × life bonus + level bonus, and `hs_headless` (with the small score balls in flight) against `hs`, the game's
  final score. The last line counts the judged records that finish with each part equal.

Result, 2026-12-07, Windows x64, engine `bts-x64soft-ba5ba279-535005ae` (protocol 3): **CLI = batch 37/37; retail 32/32 judged
(LevelFinish 32, SR 32, ball trace 32)**. Not judged, all equal to batch: HS09 and HS13 differ from retail from n 7565
and n 42749 (their playback environments); SR03_1_46_066_240, SR08 and SR09 end with the GameOver event at n 18909,
14745 and 18350, the frames of the GameOver lines in their retail `events.txt`. Headless HS differs from `hs_bml` on
HS02_5885, HS03, HS04, HS05, HS10 and HS12, as in the engine gate. With `--backend phys2002` and engine
`bts-x86p2002-ba5ba279-42fcd085`: **CLI = batch 37/37, retail 32/32 judged** (LevelFinish 32, SR 32, ball trace
32); the two level 9 records end with GameOver at n 18350 (SR09) and 13691 (HS09) (docs/engine.md 8.5). A first run from frame 0 has no cached prefix, so this gate cannot see a determinism error; the edit
loop below can.

Result, 2026-12-08, with the small score balls counted (engine `bts-x64soft-ba5ba279-bd37c8d6`): **CLI = batch 37/37;
retail 32/32 judged (LevelFinish 32, SR 32, ball trace 32)**; HS on the 32 judged records that finish: collected =
`hs_mod` 32, total = `hs` 32. The same CLI with engine `bts-x64soft-ba5ba279-90fbb035`, which writes no count: CLI =
batch 37/37, retail 32/32, collected = `hs_mod` 32, total = `hs` 16 (the 16 that end with no small ball in flight).

Measured on the same machine (other projects' processes running):

- `btstudio sim` of SR01_1_14_457_264 (level 1, 264 fps, 20 587 frames), one-shot, engine launch and boot included:
  2.39-2.94 s for the process, `wall_s` 2.14-2.60 s (5 runs; one disturbed run 4.44 s). The engine alone in batch
  mode, run by itself: 2.25-2.35 s for the process, of which 0.20 s boot and 1.81-1.90 s run (3 runs).
- In the REPL, after `sim` (a spare engine is booted): an edit that moves a key run at frame 10 940, then `wait`:
  1.47-1.49 s (3 times; the edited run ends in GameOver at 16 633 frames; frames before 10 940 byte-equal to the
  cache, determinism errors 0, and the whole run byte-equal to a batch run of the edited record); `undo`, then `wait`
  (the full 20 587 frames again, the original TraceHash): 1.91-2.01 s.

Result, 2026-12-09, Windows x64, the engines of the snapshot protocol (`bts-x64soft-ba5ba279-41699a95`,
`bts-x86p2002-ba5ba279-c4f70c2b`), `pool_size` 1: **PASS 37/37 (CLI = batch 37/37; retail 32/32 judged; HS collected =
`hs_mod` 32, total = `hs` 32)** with snapshots off, the same with snapshots on (a state every 2 s; every record's
first run kept states, 27-121 per record, 2 269 in all; that run gave the CLI its snapshots through a wrapper, before
the script had `--snapshots`), and the same on `--backend phys2002` (no state kept). The script's own `--snapshots
2` then ran on SR01_1_14_457_264 and HS09_6170_2_04_662: PASS 2/2 (38 and 28 states kept), PASS 2/2 without it.

## Edits through snapshots

`scripts/gate_edits.py` checks the snapshots on the path a user or agent takes. For every record of a reference
folder (copied first: the session edits only the copy), one `btstudio repl --snapshots SECONDS` session (default 2)
simulates the record and applies `--edits` seeded edits one after another (default 3): an arrow key held or released
for `--edit-frames` frames (default 50) from a seeded frame with the ball under the player's control in the current
trace (between the BALLNAV on and off events, before a game over), at or after the first snapshot, the opposite of
the key's value there. After each edit the session waits, writes its raw trace and events and runs `verify`; then a
fresh `btstudio repl --snapshots off` simulates the edited record (written by `btstudio edit`, and compared byte for
byte with the script's own model of the edit) from frame 0.

```
python scripts/gate_edits.py --cli build/x64/bin/btstudio --engine ENGINE --game-root "$BTS_GAME_ROOT" \
    --reference "$BTS_REFERENCE_DIR" --out runtime/gate/edits [--only A,B] [--seed N] [--edits N] [-j 1]
```

- **Required on every edit**: the raw traces byte for byte, the events, and the run summary (state, end reason,
  frames, finish frame, SR, Energy, HS, deaths, TraceHash, error, engine build) equal; no determinism notice or error
  added in the session; no lost restore and no difference found by a check; `verify` passed (`--no-verify` leaves it
  out). A restore the engine refused, or a replay from frame 0 for another reason, is counted, not failed.
- **Reported** per edit: where the run started (the snapshot's frame and the restore's time, or frame 0 and why), the
  session's time from the edit to the end of its run, and the fresh process's run from frame 0 (engine start and boot
  included); per record the edits continued from a snapshot and the replays from frame 0 by reason. One record at a
  time by default (`-j`): a session keeps up to three engines (its record's, a booted spare and the check from frame 0).

Result, 2026-12-10, the engines of the snapshot store (`bts-x64soft-ba5ba279-14b8ba71`): seed 1, 6 records of 6
levels, 3 edits each: 18 of 18 equal, all continued from a snapshot file of the store, `verify` passed 18 of 18;
`gate_reference.py` on the same engines PASS 37/37 (x64soft) and 6/6 (`--backend phys2002`, 6 records).

Result, 2026-12-09, Windows x64, engine `bts-x64soft-ba5ba279-41699a95`, snapshots every 2 s, `pool_size` 1, the
session's default budget: **seed 1, all 37 references, 3 edits each: 111 of 111 edits equal, all 111 continued from a
snapshot, `verify` passed 111 of 111; seed 2, 8 records of 8 levels: 24 of 24, the same; seed 3 after a later fix
of the core's restore wait, all 37: 111 of 111, the same**. No determinism notice, no
replay from frame 0. The first changed frames reach 938-63 068 (seed 1) and the states restored 481-62 881, at most 915
frames before the edit; the restores took 18.3 ms median and 70.3 ms at most (seed 1, two records at a time). On the
2002 backend (`bts-x86p2002-ba5ba279-c4f70c2b`, 12 edits on 2 records over two runs) every edit replayed from frame 0
with the reason `off` and was equal.

Edit to complete in one session (`pool_size` 1, from `edit` to the end of its run; the same edit replayed from frame 0
for comparison, trace hashes equal; other jobs on the machine):

| Record | Edit at | Continued from | With snapshots | Replayed from frame 0 |
|---|---|---|---|---|
| SR01_1_14_457_264 | 3 243 | 3 169 | 0.856 s | 1.225 s |
| SR01_1_14_457_264 | 11 385 | 11 089 | 0.675 s | 2.398 s |
| SR01_1_14_457_264 | 20 214 | 20 065 | 0.326 s | 3.320 s |
| HS12_9670_4_24_849 | 6 342 | 6 241 | 1.248 s | 3.443 s |
| HS12_9670_4_24_849 | 31 704 | 31 681 | 1.159 s | 7.671 s |
| HS12_9670_4_24_849 | 54 249 | 54 241 | 1.869 s | 19.125 s |
