# libbtstudio — the core library

The core holds all of the Studio's logic: `.tas` I/O, the project file, the edit model with undo, the engine client,
the scheduler, the trace store, level data, analysis, comparison and the map renderer. The CLI and the GUI reach it
only through the C API in `core/include/btstudio/btstudio.h` (design.md §5). This file describes the API's shape, the
threading and ownership rules, the scheduler's behaviour and the file formats. The header documents every call.

## Layout

| File | Content |
|---|---|
| `include/btstudio/btstudio.h` | the C API (C ABI only; includes `proto/bts_proto.h` for the trace record, event, level and key definitions) |
| `src/api.cpp` | the C boundary: argument checks, exceptions to status codes, views |
| `src/tas.*` | legacy `.tas` and raw frames |
| `src/project.*` | records, edit operations and undo, markers, map marks, colour rules, the project file |
| `src/quirks.*` | the table of the engine's accuracy switches and their LOAD bits |
| `src/settings.*` | the per-user settings file |
| `src/setup.*`, `src/hash.*` | engine resolution, the game folder check, readiness, the probe; SHA-256 and MD5 |
| `src/os.hpp`, `src/os_win.cpp`, `src/os_posix.cpp` | child processes (the engines'; the game's with spawn options and a job object), the control channel, shared memory |
| `src/engine.*` | one engine process and its worker thread |
| `src/session.*` | the scheduler |
| `src/trace.*` | the column store, events, channels |
| `src/level.*` | the level blob and the floor lookup |
| `src/compare.*` | distance alignment, metrics, splits |
| `src/map.*` | the top-down map, PNG output |
| `src/view.*` | the game view: render engines, pictures, previews, the check against the trace |
| `src/retail.*`, `src/retail_verify.cpp` | retail playback: the game copy check, the mod's install, the handle that plays a record in the original game |

## API shape

- **Status codes**: every call returns `bts_status` (`BTS_OK` = 0, errors negative). `bts_last_error()` gives the
  message of the last failure on the calling thread (a thread-local, not a per-handle message as design.md §5.1
  sketched; one function serves every handle type). `bts_status_name` gives the code's identifier (`"BTS_E_ARG"`),
  which the CLI prints as its error code. `BTS_E_CANCELLED` is never returned by a call; it names a cancelled run.
- **Options structs** start with `struct_size`. The core copies `min(struct_size, sizeof)` bytes into a zeroed struct,
  so an older, shorter struct still works and zero always means "the default".
- **Version**: `BTS_API_VERSION` is 2. Release 1.0 had 1; 2 renamed every `savestate` name of the API to `snapshot`
  (`bts_snapshot_info`, `bts_session_snapshots`, `bts_session_snapshot_frames`, `BTS_SNAPSHOT_CHECK_*`, the options'
  `snapshot_*` fields) with no change of layout or behaviour, and the old names are gone, in the API, the CLI's
  options and the setting names alike. A change that breaks a caller raises the number; a
  struct that grows keeps working through `struct_size`. The protocol with the engines (`proto/`) keeps its names.
- **Handles**: `bts_project`, `bts_session`, `bts_trace`, `bts_level`, `bts_comparison`, `bts_view`. Projects, sessions, standalone
  traces (`bts_trace_create`, `bts_trace_copy`), parsed levels (`bts_level_parse`) and comparisons are freed by their `_close` / `_free`
  call. A session's traces and levels belong to the session.
- **Records** have an integer id (`bts_record_id`, stable for the life of the project object) and a unique name (the
  `id` string of the project file).
- **Channels** are named by strings (`"speed"`, `"pos.x"`, `"contact0.pressure"`, `"key.up"`);
  `bts_channel_count` / `bts_channel_at` list them. Raw channels are the trace fields (vectors split into `.x .y .z
  (.w)`, the matrix into `.0`…`.11`); fields whose validity flag is clear read as NaN.
- **Level functions** are `bts_level_object_at` / `bts_level_mesh_at`, because `bts_level_object` and
  `bts_level_mesh` are type names in `bts_proto.h`.

## Ownership and threading

- The core owns everything it returns. A view (pointer + count) stays valid until the next call that changes the same
  object: an edit of the record for frames, clips and rate runs; `bts_session_poll`, `bts_session_simulate` and an
  edit, undo or redo of the record for a session's trace; `bts_session_poll` for notice texts; the next list call for
  marker, map-mark and colour-rule lists; the next render on the thread for the map's RGBA buffer.
- A project and its sessions are used from one thread at a time (the "API thread"). The library never calls back.
- Each engine has a worker thread. It launches the process, speaks the control protocol, polls the shared counters and
  collects records, events, logs and the level blob into a locked inbox. Only the worker reads and writes the pipe.
  The API thread writes only the input area of the shared block (start of a run, edits ahead of the playhead) and
  `cancel_run_id`.
- `bts_session_poll` (and `bts_session_simulate`) merges the inboxes into the traces on the API thread, so a trace is
  never written while the caller reads it. `bts_session_wait` sleeps until an engine has output, or until a run is due
  that the next poll can give an engine: the pool has room, or a live run there has caught up and the poll releases it.
  A due run that must wait for a running engine to finish wakes it through that engine's output.
- The user settings are process-wide and guarded by a mutex.
- The setup calls (engine resolution, the game folder check, readiness) may be called from any thread; a probe handle
  from one thread at a time ("Engines and setup").

## Engine processes (design 8.2)

The core starts an engine as

```
<engine> --studio-host --pipe NAME --shm NAME [--root GAME] [extra args from bts_session_options]
```

This is the host's own command line (`engine/host/studio_host.h`).

- `--pipe` names the control channel the core created; the core is the server and the engine connects. On Windows it
  is the bare pipe name `bts-<pid>-<n>`, and the engine adds `\\.\pipe\`. Elsewhere it is a Unix socket path in the
  scratch directory.
- `--shm` is the shared-memory name: `Local\bts-<pid>-<n>` (`CreateFileMapping`) on Windows, `/bts-<pid>-<n>`
  (`shm_open`) elsewhere.
- On POSIX both names are unlinked once the engine has sent HELLO.
- The engine runs in its own scratch directory, under the session's scratch directory. It is the working directory
  rather than an argument, because the host passes unknown arguments to SimTool's parser. The engine's stdout and
  stderr go to `engine.log` there. The directory is removed when the engine ends cleanly and kept when it fails; the
  error names it. Because of this working directory, the session makes the engine path, the game root and the scratch
  directory absolute when it opens.
- Handshake: HELLO (protocol version, now 3 (proto/README.md), and backend flag checked; for a 2002
  engine also `physics_sha256` against the 2002 DLL's hash), LOAD (the record's quirks as `load_flags` bits and
  `screen_modes`, plus `BTS_LOAD_EXPORT_LEVEL` while the session has no data for that level; the record's
  `ball_order`), LOADED. The engine
  then waits for RUN. The level blob comes as LEVEL: the host sends LOADED with `level_bytes` 0 and LEVEL during the
  first RUN, before frame 0's record (docs/engine.md 2.3); the fake engine does the same. An engine that has the blob
  at LOADED may announce it with `level_bytes` and send it next; the core then waits for it before it counts the
  engine as loaded.
- The shared block holds `input_capacity` frames rounded up to whole 4096-frame pages: the record plus 16384 frames of
  headroom (at least 65536), with an equal trace capacity and 8 MB of events.
- During a run the worker copies new trace records and events as `trace_count` and `event_bytes` advance, and handles
  LOG and DONE. If the process exits or closes the pipe, the records already written are kept and the run ends with
  `BTS_END_ERROR` ("engine exited with code N during the run, after K frames"). N is in hex when it is a Windows
  exception code (0xC0000005 is an access violation). The message adds "no game root was given" when an engine started
  without `--root` exits before HELLO. If neither `trace_count` nor `event_bytes` moves for `stall_timeout_ms` (default 20 s)
  while input is outstanding, a cancel is pending or a batch run (no `BTS_RUN_WAIT_FOR_INPUT`) has not sent DONE, the
  core kills the process by its own handle or PID, keeps the partial trace and reports the stall. The stall clock starts again whenever the engine owes nothing, so a live run may
  wait for input for any time. Nothing is ever killed by name.
- An engine runs one level. An engine that keeps snapshots (HELLO sets `BTS_ENGINE_SNAPSHOTS`,
  proto/bts_snapshot.h) and was configured with an interval serves several runs: after each DONE it waits for a
  CONFIG, a RESTORE or the next RUN. Every other engine is sent BYE after its run, as before. Either way, a retired
  engine that does not exit within 3 s is killed by its handle or PID, and an engine retired before it has loaded
  (still starting, connecting or loading) is killed at once.
- Every run given to an engine ends with one DONE, made by the core with `BTS_END_ERROR` when the engine failed first.

### Edits ahead of the playhead

An edit of a running record changes frames `[k, new_count)`. The core writes them into the input area when:

- the input does not shrink (the proto only lets `input_count` rise);
- it fits `input_capacity`;
- before the write and again after it, either `k > frames_consumed` or `k >=` the old `input_count`.

The host publishes `frames_consumed` after it has read a frame, so the frame at `frames_consumed` may be in flight.
That is why the condition is stricter than the proto's `k >= frames_consumed`. Frames at or past the old
`input_count` could never have been read, so appending to a live run that waits at the end of its input stays ahead.

The write is a seqlock. Every touched page generation is made odd, the frames are written, `input_count` is raised,
and the generations are made even again (all sequentially consistent). When the write succeeds the run carries on with
the new version and `BTS_NOTICE_EDIT_AHEAD` is posted. Otherwise the run is cancelled and restarted. The fake engine
reads in the host's order.

### Snapshots in the engine client

`Engine` speaks proto/bts_snapshot.h with an engine that advertises it, and sends nothing of it to any other.

- `configure(interval_ms, budget_bytes)` is sent as CONFIG by the worker once the engine has loaded and is between runs
  (before its first RUN, or after a DONE). With interval 0 the engine keeps nothing and the core forgets its states.
  The core always sets `BTS_SS_VERIFY`: the engine checks every restore.
- SAVED (also during a run) keeps the list of states the engine holds: the frame and its size, minus the budget drops
  it lists. `state_frames()` and `state_bytes()` read it.
- `restore(frame_max, drop_after)` is asynchronous: it only queues the RESTORE, and returns false when the engine is not
  between runs (its last DONE not yet taken, a restore outstanding, failed, lost, or never configured). The worker sends
  it and waits for RESTORED with the run's stall limit; no answer in time kills the process. The worker waits for the
  answer to the RESTORE it sent; a restore asked again right after that answer was taken ends the wait, and the
  worker sends it next. The answer arrives through `take()` as `EngineOutput::restored`: ok, refused, lost, or failed
  (no answer, the engine ended, or an answer that does not fit the question). After ok the trace and event counters
  start again at the state, and the next `start_run` writes the whole input and plays from there. The states after
  `drop_after` are dropped from the core's list when the RESTORE is queued, as the engine drops them whatever the
  outcome.
- `mark_stale(k)` / `drop_after_for()` keep rule 1 of docs/snapshots.md 7: the lowest first changed frame of every edit
  since the engine's last RESTORE; the next RESTORE carries it as `drop_after`. `write_ahead` does not mark: the Game
  View also uses it to release unchanged frames.

## Scheduler (design 8.3)

- A session follows a record once `bts_session_simulate` has been called for it. `bts_session_cancel` stops the run and
  the following.
- **Version**: each record has a version raised by every frame change, including undo and redo, and by a change of its
  level, ball order or quirks (which restarts its runs from frame 0, see Undo). A trace keeps `valid_frames`: frames
  `[0, valid_frames)` belong to the record's current version, and frames past it are stale. Stale frames and events keep
  showing until a new run replaces them.
- **An edit at frame k**:
  - if a run is going and the edit is ahead of its playhead, the edit goes into the shared block. `valid_frames` still
    drops to k (`BTS_NOTICE_INVALIDATED`), and the run takes its frames from k on instead of checking them;
  - otherwise the run's engine is retired (with snapshots it stays the record's home, below), `valid_frames` drops
    to k (`BTS_NOTICE_INVALIDATED`), and a new run is due after the debounce (default 30 ms). Edits arriving faster
    than the debounce restart the run only once;
  - an edit past the end of a run that stopped at LevelFinish or GameOver changes nothing and starts nothing.
- **Runs** replay from frame 0, or with snapshots continue from the newest snapshot at or before the edit
  (below). Every frame below the run's start-time `valid_frames` (or below an edit made
  ahead of it since) is compared with the cache field by field: fields whose validity flag is clear and contact slots
  past `contact_count` are skipped. A difference raises `BTS_NOTICE_DETERMINISM` with the frame and the first differing
  field (once per run). It is counted in `determinism_errors` / `first_mismatch`, and the trace takes the new run's
  data. It is never ignored.
- **Priority**: the record edited last goes first, then by priority (`EDITING` < `VIEW` < `COMPARE` < `BACKGROUND`),
  then by record id. Up to `pool_size` runs go at once (default: physical cores − 2, between 1 and 8). There is no
  preemption, except that a live run which has caught up gives its engine back when queued work needs one (one at a
  time: none while another run is already ending).
- **Spare engine**: when a scheduling pass starts runs, the session keeps one more engine launched, handshaken and
  LOADed with the level, ball order and quirks (the load key) of the first-ranked run it started, with room for that run's input (one launch
  per pass; each `bts_session_simulate` call is a pass of its own). The next run with that key, usually the same record
  after an edit, takes it and skips the launch and the boot.
- **Live runs** (`BTS_SIM_LIVE`, `BTS_RUN_WAIT_FOR_INPUT`) never end at the end of the input. `BTS_NOTICE_CAUGHT_UP`
  is posted each time they reach it, and they wait for frames appended or edited ahead.
- **End of a run**: INPUT, FINISH, GAMEOVER or END_FRAME for the current version gives `COMPLETE`, and stale frames
  past the end are dropped. An ERROR gives `FAILED`; the partial trace is kept and the run is not retried
  automatically. A CANCELLED run that had played every frame (a released live run) counts as `COMPLETE`.
- **Snapshots** (docs/snapshots.md "The store" and 10; on by default, settings below). A snapshot is a file in the
  store folder (`core/src/snapstore.*`; loose in its world's folder while a record of the world is open, in the
  record's pack, one zstd file, while it is closed), named by what it is valid for: the world (the engine executable, the game
  files, the backend, what the record loads), the frame and a hash of the input before it. A session with snapshots
  on tells every engine it starts for a record the interval (`snapshot_interval_ms`, else the setting `snapshots`)
  and the folder. The engine writes a file per state and reports it; the session names it and writes the trace
  records since the snapshot before beside it. The 2002-physics backend and an engine without the capability get
  no snapshot message; with snapshots off the core sends none at all.
- **Home engines.** The engine that played a record stays its home after FINISH, GAMEOVER, the end of the input or a
  cancel: an engine with the record's level loaded, which need not load again. It is retired after an error, a lost
  restore, a change of the record's load key, the record's removal, a snapshot fault, or when more than
  `snapshot_homes` (default 2) idle homes are kept (the least recently used goes). It does not hold the record's
  snapshots: any engine restores them.
- **Where a run starts.** The newest snapshot of the store that fits the record's input at or before the trace's
  `valid_frames` v is restored and the run plays from there: on the home engine when it is alive and large enough,
  else on the spare or a new engine, which loads the level and plays its first frames before it restores. On OK at
  s the session posts `BTS_NOTICE_RESTORED` (first = s, code = µs) and starts the run with
  `BTS_NOTICE_RUN_STARTED` first = s; frames [s, v) are checked. With no fitting snapshot the run plays from frame
  0. An edit needs nothing told to an engine: the snapshots after its first changed frame no longer fit.
- **A record's first simulation** reads the trace up to the record's last stored snapshot from the store (the trace
  files beside the snapshots, as far as they join without a gap), restores that snapshot and plays only what
  follows; the events before the state come with the restore. So a record simulated in an earlier session, or one
  that begins like another, is not played from frame 0.
- **An edit behind the playhead** cancels the run and waits for its DONE without merging anything of it (no
  RUN_FINISHED); the engine stays home, and the files it wrote on the old frames are removed. After the debounce the
  run restarts as above. A refused, lost or unanswered restore posts `BTS_NOTICE_RESTORE_REFUSED` (first = v, code =
  `bts_restore_failure`, text = the reason), retires the engine, removes a refused or lost snapshot from the store
  and replays from frame 0 at once. An edit while a RESTORE is outstanding discards its answer the same way.
- **Checks of a run that continued from a snapshot.** (1) Frames [s, v) field by field as for every run, and their
  events in order against the cached events of those frames (only for such runs; a run from frame 0 skips them as
  before). (2) The engine's verify: a LOST answer. (3) The DONE's TraceHash against the core's FNV over the trace's
  frames [0, frames played). (4) The re-check from frame 0: once the pool is idle, a COMPLETE version that a restored
  run made is played again from frame 0 on a fresh engine that never gets a CONFIG, one at a time, and compared on every
  frame, every event, the frame count, the end reason (not for a trace a released live run completed), the LevelFinish
  frame, the SR and the TraceHash. It gives its engine to any run that needs one and starts again later; an edit of the
  record cancels it. `bts_session_verify` asks for it as soon as the pool has room, whatever made the trace. A
  difference found by any check posts `BTS_NOTICE_DETERMINISM` with code 1, turns snapshots off for that record for
  the rest of the session (`bts_snapshot_info.enabled` 0), makes the trace stale from the frame found (from s for
  checks 1 and 3) and replays the record from frame 0, whose run checks the frames before. A re-check that cannot run
  (its engine fails) posts a warning log line and is not tried again for that version.
- **Busy.** `bts_session_busy` counts runs and restores, not the automatic re-check, so a wait loop does not wait for
  background work. The pool counts runs, restores under way and the re-check; idle homes hold memory only.
- **An inspector's view.** `bts_session_get_info` gives what the session read when it opened: the backend, the
  engine, the game folder and the scratch folder as resolved, the pool size and whether a spare is kept, and the
  snapshot interval, the idle homes, the store folder, the size it is held to and what it holds now (interval 0
  when the session keeps none). A
  setting changed since then is not in it. `bts_session_engines(session, out, capacity, count)` lists the engine
  processes now as `bts_engine_state`: the role (a run, an idle home, the spare, the re-check, one retired and still
  ending), the activity (starting, loading, playing, restoring, waiting, ended; `Engine::activity`), the record and
  the level, the process id, for a run or a re-check how far the engine has played (as of the last poll) and the
  record's length, the
  snapshots it has written and their bytes, the process's private memory (`os::process_memory`: private bytes on Windows,
  the resident set on Linux, 0 on macOS) and the build string. `bts_view_engines` does the same for a game view's
  exact, spare and preview engines. Each call asks the operating system for every process's memory: a few times a
  second, not every frame. Nothing here changes a run.
- **What is stored.** `bts_session_snapshots` reports per record whether snapshots are in use, the store's
  snapshots that fit its input now (count, bytes with their trace files, first and last frame), the restores and
  refusals of this session, the last restore's frame and time, the last refusal's reason and the check from frame
  0. `bts_session_snapshot_frames(session, record, frames, capacity, count)` lists their frames, ascending: exactly
  what the next restore chooses from. It is empty when the session keeps no snapshots, the backend keeps none, the
  record was never simulated, nothing stored fits its input, or a fault turned the record's snapshots off. `*count` is always the number of such states; the first
  `min(*count, capacity)` are written, so a call with `capacity` 0 and `frames` NULL gives the size, and a count above
  the capacity says how large a buffer to pass. `BTS_E_ARG` for a NULL `count`, a negative `capacity`, or a NULL
  `frames` with a capacity above 0. After an edit behind the playhead the list holds no frame past the edit until the
  continued run takes states there again; after an edit ahead of the playhead it leaves out the states past that edit,
  which the engine still holds, until its next restore. `bts_snapshot_info.states` counts what the engine holds, so it
  can be larger than this list.
- **Tests.** `tests/test_snapshot.cpp` runs the session's snapshots against the fake engine's restore model
  (docs/snapshots.md 9, "Who follows"): every path above, each fault case ending with a trace equal to the replay from
  frame 0 and snapshots off for the record.

## Trace store (design 9)

- Each field of `bts_trace_record` (`reserved*` excepted) is a column of its own, stored as packed bytes per frame.
  Raw channels are named as the fields; `followers` has its own description, the others read "trace field".
  `bts_trace_frame` rebuilds a whole record.
- Events are kept in two lists: current events, and stale ones at frames past `valid_frames`.
  `bts_trace_event` lists both sorted by frame and flags the stale ones.
- Derived channels are computed over the whole trace on first use and cached until the trace changes.
- `bts_trace_copy` makes a standalone copy of any trace: its records, events and run end (state, version,
  `finish_frame`, `sr_ms`, `trace_hash`, end reason, error, engine build), without level data (the copy may outlive the
  session whose levels the source points at). It keeps a trace beyond its owner: the GUI keeps the original game's
  trace this way after the game's handle has closed (docs/gui.md, "The original game's trace beside the headless one").
  `bts_trace_create` cannot stand in for it: it takes records and events but no run end, and
  `bts_retail_verify_traces` compares the final SR and the TraceHash.

## Derived channels (design 12.1)

| Channel | Definition |
|---|---|
| `pos.x/y/z` | ball position, row 3 of the CK world matrix; NaN before the level places the ball (frames before the first BALL_CHANGE event, where the engine already reports the level's ball at the origin) |
| `speed`, `hspeed`, `vspeed` | from the IVP velocity (units per physics second; physics time runs at twice game time, design §2) |
| `accel_long`, `accel_lat`, `accel_vert` | velocity change between consecutive PSI frames divided by the change of `ivp_time`, in u/s² (per physics second, as the speed), on three axes: along the horizontal velocity (+ = gaining horizontal speed), across it in the horizontal plane (+ = to the right of the travel) and vertical (+ = up, -20 in free fall: the game's gravity for every ball); the first two are NaN while the ball has no horizontal speed. One PSI's change, so a bounce or a contact impulse is a spike of tens of u/s² for one PSI. Held between PSIs, NaN while the ball has no physics object |
| `accel.x`, `accel.y`, `accel.z` | the same velocity change in world axes (y up; `accel.y` is `accel_vert`), held between PSIs, NaN while the ball has no physics object |
| `heading` | degrees of horizontal travel, 0 = +z, 90 = +x |
| `spin`, `spin.x/y/z` | the ball's angular velocity in rad/s per physics second (as the speed): `angular_velocity` (the IVP core's `rot_speed`, in the core's own axes) turned into world axes by `ivp_quat` (world = q · v · q*); `spin` is its size. Checked on HS01_4736: the core's axes are the CK matrix rows (within the last PSI's lag), and a ball rolling on a level floor gives velocity = ω × (2 · up), the rolling of a radius 2 ball. Rolling straight ahead the vector points to the right of the travel; seen from its tip the ball turns clockwise (the game's world is left-handed). NaN while the ball has no physics object |
| `spin_heading`, `spin_tilt` | the rotation axis (the direction of the angular velocity): its horizontal direction in degrees, 0 = +z, 90 = +x, as `heading` (NaN when the axis is within 0.001 rad/s of vertical), and its angle above the horizontal, + = up (NaN while the ball does not turn) |
| `distance` | sum of frame-to-frame ball movement, skipping jumps (below) |
| `height` | touching something under the ball: the distance from the centre to the lowest contact point under it (about the ball's radius 2.0). A contact is under the ball when its point lies below the centre by at least a quarter of its distance from it (**assumption**: a judgment that keeps ridden rails, 0.35 and more on SR01, and drops side contacts, up to 0.24 on HS04). Otherwise, from the level data (NaN without it): the centre above the highest floor, wood or rail triangle on the vertical line below it, at most 0.5 above the centre. Where that line meets nothing (between two rails, past a floor edge), the ball as a sphere of radius 2.0 dropped straight down: `y - y_t + 2`, with y_t the highest centre height, at most `y + 0.5`, at which it first touches a walkable triangle's face, edge or vertex. NaN when no walkable triangle is under the ball's footprint: over a gap or the death zone, and on SR01's finish platform, which the level data does not export as walkable |
| `contact` | 0 airborne, else the first contact's `bts_contact_kind`, whose `BTS_CONTACT_UNKNOWN` is 0 too (SR01's finish platform, `PE_Balloon_Platte01/02`, has no known kind); NaN while the ball has no physics object |
| `pressure` | sum of the stored contacts' friction pressure, as measured (not smoothed); NaN while the ball has no physics object |
| `hs` | points + lives × life_bonus + the level bonus, 100 × the level number: what the score box holds, with the lives and the level bonus; the small score balls in flight are `hs_pending` |
| `hs_pending` | 20 × `followers`, the trace field the engine fills with the small score balls in flight (docs/engine.md 3.2; 0 from an engine that does not count them). Each adds 20 points when it reaches the ball; those that have not arrived two frames after the next checkpoint vanish without points, and those still in flight at LevelFinish count in the game's final score |
| `hs_total` | `hs + hs_pending`: the HS as the game counts it at the level end. On the 32 finished reference records it equals `meta.json` `hs` at the last frame (and `hs` equals `hs_mod`) |
| `hs_glow` | the game's score box glow, 0..1. With E the frame of the latest EXTRA_POINT event at or before the frame (current and stale events alike) and e = `game_time_ms`(f) − `game_time_ms`(E − 1) (`game_time_ms`(f) when E = 0): 1 − e / 500 while e < 500 − 0.001 ms, else 0; 0 before the first event. The game's `Gameplay_Energy` script shows the glow sprite at each Extrapoint message and fades it out linearly over 500 ms of game time (time based, so pauses count), and a new message restarts it at full. Measured on 3 305 exact render pictures of SR06, SR11 (132 fps), HS01 (240 fps) and HS04_esc (264 fps): 57 events, 2 335 frames judged, none shown wrong (one too faint to judge by eye); lit for 65, 119 and 131 frames at 132, 240 and 264 fps. The 0.001 ms margin: at 132 fps 66 deltas sum to 500 within rounding, where the game's glow is hidden or below 1e-6. A pickup that gives no event (the game's block still re-arming) does not restart the glow, in the game as here. Not measured: a death or a checkpoint during a glow, the LevelFinish tail, levels other than 1, 4, 6 and 11 |
| `psi_phase` | up to 132 fps: the PSIs the frame ran; above: frames since the last frame that ran a PSI (1 on that frame, up to fps / 132). **Assumption**: the cycle counts from the last PSI frame, not from the physics timer's own phase |
| `camera_quarter` | `camera_yaw`'s nearest quarter turn, 0..3 (the dashboard's Q0..Q3); NaN without a camera. **Assumption**: the camera turns in quarter turns (SR01's yaw takes three values, each within 2e-6 rad of a quarter turn) |
| `sector_time_ms` | `sr_ms` minus `sr_ms` at the last SECTOR event at or before the frame (0 before the first one); NaN while the SR timer has not started |
| `key.<name>` | 1 while the key is held |

**Jumps.** A step of more than one unit into a frame where the ball has no physics object (`BTS_TF_IVP` clear) is a
jump: the game put the ball somewhere, as at a checkpoint after a death (the teleport comes with the camera's fly-back,
hundreds of frames before the RESPAWN event). The game's own moves of a ball without physics, such as a trafo drawing
the ball in, stay part of the route: they are under 0.1 unit per frame (level 2's trafo, measured). Distance, the map
and the comparison all break the route at jumps (`bts_trace::jumped`).

### Forces

`acc.<term>.x/y/z` (u/s², the speed's units per physics second, world axes): the split of the ball's acceleration in its last PSI from the record's forces block
(docs/engine.md 2.2), held on the frames between PSIs, NaN without a PSI before it or without physics.

| Term | Value |
|---|---|
| `total` | the speed change since the last PSI frame over the physics time between them |
| `gravity` | the record's `gravity` |
| `keys`, `other` | `push_keys`, `push_other` x `inv_mass` / `psi_dt` |
| `damping` | the speed before the PSI x (`damp_scale` - 1) / `psi_dt`; one PSI in the frame only |
| `contact` | `total` - the four above: what the friction and collision solver did; one PSI in the frame only. A bounce that ends inside the PSI is here though the frame ends with no contact |
| `normal`, `friction` | `contact` along and across the contact's normal; one contact only |

With two or more PSIs in a frame (below 66 fps) each PSI damps a speed the trace does not hold, so damping and the
contacts are NaN there. Without the forces block (the 2002 engine) everything but `total` is NaN.

### Custom maps

A record's custom map (`Record::map`: the file's absolute path and its sha256 when it was chosen;
`bts_record_set "map"`, undoable, a new version) goes into the load key: its engines start with `--map FILE` and load
it into the level's place (the pinned engine's step CMAP: the level loader's file prefix pointed at a copy named as
the slot's file). The level data is kept by level and map hash, the snapshot world takes the hash, so two maps in one
slot never share engines, states or level data. The project file keeps it per record as `"map": {"file": relative
path, "sha256": hex}`. `map_state` checks the file when its size or time moved: missing or changed, and `simulate`
refuses the record until its file is chosen again (the hash then is the new content's). The original game refuses a
custom map.

### Collision pieces

The engines send each collision piece once per process (`BTS_MSG_PIECE`); the session keeps them by id
(`bts_piece_get`) and appends each new one to `pieces.bin` in the snapshot folder ("BTPC", the payload's length, the
payload), which the next session reads back, so a trace read from the store finds its pieces. An entry whose id is not
its hash, or a torn tail (two processes may append), ends the reading. A record may name a piece before its message
arrives. The record's pieces are trace fields: `pieceN.id_lo` and `id_hi` (the 64-bit id in two halves, exact as
channels), `feature`, `index`, `matrix`.

## The SR clock

`sr_ms` (trace records, `bts_trace_info`) is the SR timer as BML+ counts it: from the frame the level's Counter becomes
active, the sum in double of the frame deltas the timer counted (`BTS_TF_SR_RUNNING`), plus the tail frames after
LevelFinish, which consume no input and repeat the last delta. It equals retail's double SR bit for bit on every record
compared (docs/engine.md 8). The CLI and the GUI show it as `m:ss.mmm` truncated to whole milliseconds, as BML+ 0.3.12
does: SR01_1_14_457_264 reads 1:14.446.

Record names and older timers (BML+ 0.3.8 and earlier) carry a float32 timer, which drifts from the double sum as the
float rounds each added delta: `bts_trace_sr_f32` sums the same deltas in float32, the tail frames added one by one
(their count is the double SR gained after the last record divided by its delta, rounded; the engine does not send it).
SR01 reads 1:14.457 there, its name. The float32 sum equals retail's float32 sum on all 32 records compared; truncated,
it gives the record's name on 29 of 33 records (the other four differ by 1 to 79 ms, unexplained).

## Comparison (design 12.3)

- The two traces must be of the same level when both levels are known (else `BTS_E_ARG`).
- **Clock**: every time of a comparison is the record's SR timer (`sr_ms`) from its SR start (the first SR_START
  event) on, so a pause or a death (the timer stands still until the respawn) does not count. Before the SR start it is
  game time shifted to meet the timer, so it is negative there. A trace without an SR start uses game time.
- The reference line is the reference's ball positions. Frames where the ball stands still (the same position as the
  frame before) are merged into one vertex, which keeps the time the ball arrived and the time it left. A jump, or a
  step across frames without a position, adds no arc length, and the segment into it is never a match (the distance
  channel and the map break there too). A segment spanning more than 64 grid cells (only a line that keeps
  `BTS_TF_IVP` across a teleport has one) is left out of the rejoin grid to bound its cost.
- Each frame of the other record is projected onto it by a nearest-segment search that starts at the previous match
  and looks at most `window` units ahead (default 30). The projection only moves forward, so the windowed search never
  jumps back across a loop or ahead to a later pass of the same place.
- If no segment in the window lies within `diverge_distance` (default 4), the frame is flagged `diverged`: its `s` is
  held, and Δt and the speed difference are NaN. The search then looks for the first reference segment ahead of the
  window that lies within `diverge_distance` (a 3D grid of reference segments). This is where a shortcut rejoins. The
  rejoin is not bounded, so a reference that passes the same spot twice (a re-run after a respawn, a route that
  crosses itself within `diverge_distance`) can capture a diverged record on its later pass.
- Metrics per frame: arc length `s`, Δt = t_other − t_ref(s), lateral offset (horizontal, + = right of the travel
  direction), speed difference, and the distance between the balls at the same time (undefined where the reference's
  timer stands still, as it has no one position then). On a vertex where the reference stood still, t_ref is the
  moment of its stay closest to t_other, so two balls waiting at the same place (the spawn before BallNav) have
  Δt = 0, and Δt grows only once the reference has left.
- Splits: the first sector event of each sector in either trace, markers given as reference frames (located on the
  other record by `s`), and LevelFinish. They are ordered by the reference's time, and the gain is the change of delta
  since the previous split. The finish of a run that completed at LevelFinish takes the run's SR, which the timer's
  tail after LevelFinish (frames with no trace record) completes, so the finish delta is the SR delta. Δt at the last
  frame can differ from it by that tail.

## Map

`bts_map_render` and `bts_map_render_png` draw from above: x to the right, z upward (row 0 is the largest z; z is
never flipped).

- Floors and wood keep the highest surface per pixel, shaded by height. Rails are drawn light. Death zones are red
  outlines and objects are coloured dots.
- Each route is solid or coloured through a palette (`viridis`, `turbo`, `diverging`, `grey`) over a given or automatic
  range, by a channel or by values given per frame (`bts_map_route.values`, for example a comparison's Δt put at its
  frames). No legend is drawn; the GUI shows one.
- Jumps (see the derived channels) are not drawn as lines.
- The automatic bounds are the walkable meshes and the routes' positions.
- PNGs are written with miniz's PNG writer.

## Files

- **Legacy `.tas`** (design 6.1): `u32` length, then a zlib stream of 8-byte frames. Reading checks that the header
  equals the decompressed length, that the length is a multiple of 8 and that nothing follows the stream. Writing uses
  miniz at level 9, which gives the `78 DA` header (a test checks it). Unknown key bits are kept and reported in
  `bts_record_info.unknown_keys`. Raw frame files (8 bytes per frame, no header) can be imported and exported. A
  `.tas` holds at most 2^25 frames, so record creation, imports and every edit refuse to go past that (`BTS_E_RANGE`)
  and a project always saves. Every delta is finite and >= 0: a `.tas` or raw file holding a NaN, infinite or negative
  delta is refused (`BTS_E_FORMAT`), and so are such frames given to `bts_edit_set_frames` / `bts_edit_insert_frames`
  (`BTS_E_ARG`). A zero delta is kept, and there is no other range, because TASSupport plays whatever the file holds.
  A new rate must give a positive, finite delta.
- **Project file** (`.btsproj`, design 6.2): JSON written with yyjson. `settings` holds the four known keys, as nested
  objects (`view.display_rate` becomes `"view": {"display_rate": …}`) and the numbers as numbers (whole ones as
  integers); other keys are dropped (so are an older file's `view.width` and `view.height`: the picture size is the user
  setting `view.size`, 4:3 only). Values are checked on open as on `bts_project_set_setting`, and so is each record's level (0..13, the
  rule `bts_record_create`, the imports and `bts_record_set` apply, so a saved project always opens again); a
  marker past the end of its record (a `.tas` shortened outside the Studio) moves to the last frame.
  `records[].tas` is relative to the project file, computed from canonical paths so that a drive letter or folder in
  another case does not write an absolute path. Saving writes the `.tas` of every changed record first. A record
  without a path gets `<name>.tas` beside the project, or `<name>-2.tas`, … when that file exists or another record
  uses it, and keeps the path only once the file is written. Two records never share a `.tas` (paths compared
  canonically): importing a file another record uses leaves the new record without a path, so it gets one on save;
  `bts_record_set` `tas` refuses a file another record uses (`BTS_E_ARG`); and a save first gives a record whose file an
  earlier record also names (a project file written by hand) a path of its own. Record names therefore never contain
  `, / \ : * ? " < > |` or control characters: imports and `bts_record_create` replace them with `_`, renames refuse
  them. Markers, map marks, `compare` (exposed as the settings `compare.reference` and `compare.others`, whose names
  follow renames and drop removed records, and the GUI's alignment of the Compare workspace: `compare.align`,
  `compare.fold_pauses`, `compare.anchors.kinds`, `compare.anchors.off` and `compare.anchors.manual`, whose pairs follow renames and go with a
  removed record) and `colour_rules` round-trip. Each record has `quirks`, an object with
  every settable quirk by id (a switch as `true` / `false`, a count as an integer); a file without it, or without a
  quirk, gets the defaults (projects written before the quirks open unchanged), and an unknown or locked id, a wrong
  type or a value out of range is refused (`BTS_E_FORMAT`): a run must not silently differ from the one saved.
- **User settings**: `settings.json` in `%APPDATA%/BallanceTASStudio`, `~/Library/Application Support/BallanceTASStudio`
  or `$XDG_CONFIG_HOME` (or `~/.config`)`/BallanceTASStudio`, or the directory given to `bts_init`. It is a flat JSON
  object of strings. Keys: `game_root.<backend>`, `engine.<backend>`, `pool_size`, `scratch_dir`,
  `language`, `engine.render` and `view.size` (the game view's render engine and the GUI's picture size), `ui.scale`
  (the GUI's interface scale, a factor from 0.75 to 2; the core only stores it), `time_unit` (`game` or `physics`,
  the second the GUI shows speeds and accelerations per; the core only stores it),
  `key.<action>`, and the snapshot keys `snapshots` (seconds of game time between states, or `off`; unset, empty
  and `on` are 2; any other value that is not a positive number is off), `snapshot_budget_mb` (the size the snapshot folder is held to,
  default 1024), `snapshot_dir` (the folder; default `snapshots` in the settings' folder) and `snapshot_homes` (idle
  engines kept with a level loaded, default 2). `bts_session_options.snapshot_interval_ms`
  (milliseconds; -1 off) and `snapshot_budget_mb` override the first two; 0 means the setting. A file that does not
  parse is never written over: every settings call fails with
  `BTS_E_FORMAT` (naming the file) until it is fixed. `bts_config_dir` names the directory even then, for a front end's own files.
  The file also holds `version`, the TAS Studio version that made it or last migrated it (not a setting:
  `bts_settings_set` refuses it). A save keeps the mark and a new file gets the program's own, so an older program's
  file stays older until `bts_settings_migrate` (every value kept, the mark moved to this version) or
  `bts_settings_clear` (the file deleted, the settings empty; also while the file does not parse). `bts_settings_version`
  gives the mark and the file against this program: no file, current, older (files of 1.9.1 and earlier have no mark)
  or newer, the versions compared number by number. The GUI asks at start which of the two to do with an older file.
- **Project settings** (btstudio.h): `playback_speed` 0 means unlimited and `view.display_rate` 0 every picture; the
  other numbers are positive.

## Undo

Every operation is a command made of primitive changes:

- a **splice**: frames `[at, at + n)` replaced by m frames, trimmed to the part that really differs, so `at` is the
  first changed frame (the scheduler's k);
- a **marker set**: a marker before and after;
- a **quirk set**: a record's quirks before and after;
- a **property set**: a record's level, colour and ball order before and after (`bts_record_set` of those three);
- a **map mark set**: a map mark before and after (added or removed).

Undo applies the inverse changes in reverse order. Markers move with insertions and deletions. A marker inside a
deleted range goes to the cut, and a marker inside a keep-game-time rate change keeps its game time. Colour rules,
settings and the record's name, notes and .tas path are not in the history. `bts_edit_merge_last` joins the newest
step to the one before it (one undo step for an edit made of several calls, such as a key paint). `bts_edit_rate_report`
is `bts_edit_set_rate`'s dry run: the same report and errors, nothing changed. Removing a record drops the history steps that
touch it; inside an open group it is refused (`BTS_E_BUSY`). `bts_edit_abort` undoes the open group's changes and
closes it without touching the undo or redo steps (a cancelled drag, a failed CLI `edit`). A marker update that
changes nothing is not a step.

The score ball facing option (`view_update`) defaults to on, including for
older project files. It participates in the load key and in both simulation
and Game View snapshot identities.

A record's level, ball order and quirks are not frames, but a run depends on them: changing any of them raises the
record's version, so a session re-simulates it from frame 0 (a running engine never takes the change ahead of its
playhead, and an engine is reused only for runs with its own level, ball order and quirks). A change of the level or the
ball order (`bts_record_set`, labels `level` and `ball order`) and a quirk change (`bts_record_quirk_set`, label
`quirk <id>`) are edits, so undo restores them and the next run gives the earlier TraceHash again. A colour change is
an edit too but changes no run.

## Quirks

`bts_quirk_count` / `bts_quirk_at` list the engine's accuracy switches (docs/engine.md 10) from one table in
`src/quirks.cpp`: id, English and Chinese label, kind (switch or count), default, range, the backends it applies to,
and for a locked one the reason, with a one-line description and basis each, so a front end builds its panel from the
data. `bts_record_quirk_get` / `bts_record_quirk_set` read and set a record's value; a locked quirk reads 1 and cannot
be set. The defaults are the engine's default run (every reference gate result is with them). The CLI's run summary
and `project show` print a record's quirks. TraceHash is the engine's and covers only the ball's CK matrix, so two
settings that leave the ball alone (the score-ball arithmetic moves only Points and ExtraPoint events) can give one
TraceHash; the record version and the load key still keep their runs apart.

## Game view (design 10)

`bts_view_open` / `bts_view_set_target` / `bts_view_poll` / `bts_view_close` give pictures of one record from the
render engine (the `render` flavour's picture mode, docs/engine.md 11). The GUI's Game View is the only user.

- **Open.** The render engine is found by the engine rule ("Engine resolution": `engine_path`, the setting
  `engine.render`, the bundled `engine/render/`), the game folder is `game_root.x87soft`;
  the picture is 4:3, the game's shape (960 x 720 by default; another shape is `BTS_E_ARG`). A missing engine is
  `BTS_E_NOT_FOUND` with
  the path in the message (with the setting and the bundled path when none resolves). Nothing starts before the first target, and the view does not keep the project or the
  session: each call takes the one it needs.
- **Processes.** Each render engine is an `Engine` (the session's client: HELLO, LOAD with the record's level, quirks
  and ball order, a live RUN) plus a view block, started with `--render WxH --view-shm NAME`. They are paced by the
  view, so they have no stall timeout; they are stopped by quit, BYE and their handle. Instead the view fails the
  exact engine when it owes frames (its input runs past the next frame and no DONE came) and its frame has not moved
  for 60 s of polling (`hang_timeout_ms`; a driver or display server that hangs). The clock runs only while frames are
  owed, so an engine waiting at its target for any time is not hung, and each poll adds at most 1 s, so a view that
  was not polled (a hidden tab, a suspended machine) is not failed for the gap. At most three live at once:
  the exact engine, a booted spare (launched once the exact engine has delivered, used by the next restart) and a
  poser.
- **A target** (record, frame, `BTS_VIEW_FOLLOW` while playing). Never waits.
  - ahead of the exact engine: the target goes into its view block and its input is raised to target + 1;
  - at or behind it: a new run from the load (the spare if it has the same load key), whose input stops at the target.
    The old engine turns into the poser if previews are on, none exists and its ball is in play (`BTS_TF_INGAME`);
    otherwise it is retired;
  - another record, level, quirks or ball order (or other frames under the same record id and version, as in another
    project opened at the same address): everything restarts. An edit (a new version) restarts the run, and
    the pictures and pose records from the first changed frame on are dropped (refused); earlier ones stay;
  - a target the engine played past without its picture (moved while it played) is replayed.
- **Previews.** After a restart, and for a jump of more than 600 frames ahead, the poser renders the target from a
  trace record: the render runs' own records when they reach it, else the session's trace. Both are posed as they are:
  since protocol 3 `camera_dir` is the direction to the camera's target in every build, the direction `Render()` turns
  the camera to. One pose at a time; the picture is flagged `BTS_VIEW_PREVIEW`.
- **Pictures.** The newest published picture of each engine is copied at each poll. Exact pictures of the current
  version are kept by frame (16 by default; the one furthest from the target goes first), so going back to a frame
  seen before is immediate. The poll returns the target's exact picture; while following, the engine's newest one
  within 64 frames behind the playhead (playback draws the target it was given while the playhead moves on); else the
  target's preview; else the last picture shown, flagged `BTS_VIEW_OLD`.
- **Bodies** (`proto/bts_view_probe.h`, docs/engine.md 11.7). `bts_view_pick(view, frame, x, y)` asks the exact
  engine which physics body lies under pixel (x, y) of the exact picture of `frame`; it is refused at once
  (`BTS_VIEW_PICK_FAILED` with the reason) when that picture is not cached for the ghosts set now, the engine does not
  stand at its frame, or the engine does not read the probe block. `bts_view_pick_result` gives the answer once the
  engine has written it (it answers while it waits at that picture; a moved engine answers `BTS_PICK_STALE`): a
  mechanism (a body that moves), the player ball, a fixed body or nothing, with the object's CK id and name. A new
  exact engine (a restart), or no answer within 2 s, makes a pending pick fail. A preview (posed) picture has no
  reports. `bts_view_set_watch` names up to 4 objects; they are written to
  every engine of the view and hashed into the ghost serial, so a change draws the target again, and each exact
  picture then carries a `bts_view_body` per watch, copied with the picture and kept with it in the cache: the body's
  motion, contacts, the split of its acceleration and its joints (`bts_view_joint`: hinge, ball joint, slider, fixed
  or spring, with its points, axis, limits or a spring's values).
- **Scripts** (`proto/bts_view_script.h`, docs/engine.md 11.8). `bts_view_script_request(view, kind, arg)` asks the
  exact engine for the scripts of an object (or of the world: arg 0) or a script's graph; it is refused at once
  (`BTS_VIEW_SCRIPT_FAILED` with the reason) when there is no exact engine, it is still starting, or it does not read
  the script block. `bts_view_script_result` gives the JSON answer once the
  engine has written it (a new exact engine, or no answer within 5 s, fails it); one request at a time, a new one
  replaces the one pending. `bts_view_set_script_watch` names up to 16 scripts; they are written to every engine of the
  view and hashed into the ghost serial, and each exact picture then carries the watched scripts' activity and
  parameter values, copied with the picture (only the entries the engine filled: a few kB to some tens of kB, where
  the block's state has room for 0.7 MB) and kept with it in the cache; `bts_view_script_state_get` gives that of the
  picture of the last poll (`bts_view_script_activity`: the counts and pointers to the arrays as long as they are filled).
  `bts_view_body_get` reads the one of the picture the last poll returned (`BTS_E_NOT_FOUND`: not watched then, a
  preview, an engine without the block); `bts_view_body_shape` the collision shape the exact engine wrote (copied and
  kept per object). The objects are the render engine's: the id is the CK object's in its world, the same in every
  engine that loads the record the same way.
- **Identity.** The render run's own trace records are compared frame by frame with the session's trace of the same
  record version, every field, `camera_dir` included (`bts_trace::differs`). The first difference, or render and trace
  engine builds of different BallanceMMO commits, sets `mismatch_frame` / `mismatch_field`, and exact pictures from
  that frame on are flagged `BTS_VIEW_MISMATCH`. A picture past the session's valid frames is `BTS_VIEW_UNCHECKED`.
  The render engine is x87-soft. Against a phys2002 session the one known difference is left out: `ivp_time` of the
  frames before the physics clock reset (frame 0; the core always sends the default `reset_frame` 1), the clock
  before the reset, which differs on all 37 reference records while every other field is equal (docs/engine.md 8.4).
  Every other field of frame 0, and every field of later frames, is still compared. The check belongs to the session
  passed to `bts_view_poll`: a different session (each has a serial, so one opened at a freed address is still
  another), or none, starts it over (`mismatch_frame` back to -1, every frame compared again). So the GUI needs no
  extra call after a restart or a backend switch, as long as each poll passes the session in use.
- **Past the end.** When the run stops at LevelFinish or GameOver before the target, the run's last frame (its last
  trace record) is known and drawn instead: the target's picture is the last frame's exact one, flagged
  `BTS_VIEW_EXACT | BTS_VIEW_OLD` (replayed once to that frame when the run that found the end went past it undrawn).
  After LevelFinish the engine plays the SR tail, ticks with no trace record while the SR timer still runs (at most
  32 by default, `studio_host.cpp` `kDefaultSrTail`), and draws a target that falls among them. Those pictures could
  never be checked against a trace, so they are dropped once the end is known and refused after it: every target
  after the last record is `PAST_END` the same way. Before, SR01_1_14_457_264 (20 590 frames, last record 20 586)
  gave targets 20 588 and 20 589 an exact picture that stayed unchecked for good, while an HS01 record, whose input
  goes on thousands of frames past LevelFinish, was past the tail and came to `PAST_END`.
- **Past the finish** (`bts_view_options.past_finish`): the view's runs leave out `BTS_RUN_STOP_AT_FINISH` and play
  the input past LevelFinish as any other frames (a GameOver still ends them), with a trace record each, so a frame
  after the finish has its own exact picture (unchecked past the session's trace, which ends at the finish). The GUI
  opens such a view on a copy of the record with frames appended for the score tally ("Play after the finish" in
  docs/gui.md); `bts_view_records` gives the tally's points and lives.
- **Status**: `STARTING`, `SEEKING` (per mille of the way to the frame to draw), `READY`, `PAST_END` (the target is
  after the run's end; the picture is the last frame's, or none when that replay gave none), `FAILED` with the reason:
  the engine's own when it gave one in the view block, else the core's error and the engine log's last `render:` line
  (or its last line: an engine without the picture mode stops at `--view-shm` with "unknown arguments"). A new record
  or version retries, and so does the next seek (a target change without `BTS_VIEW_FOLLOW`); after a hang any target
  change retries, playback included (a retry can fail again only after another 60 s). The failed engine is retired,
  not turned into the poser.
  `last_seek_ms` is the wall time from the last target change to its exact picture.
  `event` says the view's last start of a run toward a frame and why (a new or the spare engine, or a restore from a
  snapshot; after another record, an edit, a target behind the engine, a target passed without its picture, a failed
  or refused restore, a restore that differed from the trace, a retried failure, the run's end), `event_serial` is
  raised with each: the GUI's log (docs/gui.md).
- **Snapshots** (docs/snapshots.md 11; on by default). `bts_view_open` reads the settings `snapshots`,
  `snapshot_budget_mb`, `snapshot_homes` and `pool_size`: with snapshots on, every render engine it starts is
  configured with that interval and one engine's share of the budget, `min(256 MB, budget / (pool + 1 + homes))`, as a
  session's engines are. A changed setting takes effect at the next `bts_view_open` (in the GUI an open Game View keeps
  what it opened with until the user restarts the engines, while a session is open). Then:
  - a seek back (a target at or behind the exact engine's frame, a target past a run that ended at LevelFinish or
    GameOver, the replay of a target the engine passed undrawn), and a seek forward of more than 600 frames to a target
    whose newest state lies more than 600 frames past the engine's frame inside the frames already played, restore the
    exact engine instead of replaying from the load, when it holds a state at or before the target (and before every
    edit since its last restore, and inside the records the view holds of this version). The view cancels the run
    (an engine stopped at LevelFinish or GameOver needs no cancel), waits for its DONE, sends RESTORE (frame_max = the
    target at that moment, drop_after = the engine's `stale_from`), and on OK at s starts a run with the input up to
    the target, drawing only the target. Nothing the old run sends after the seek is shown; `set_target` during the
    restore only moves the target, and the run from s goes to the target current when the answer comes.
  - An answer whose state lies after the target (it moved back meanwhile), after an edit made while the RESTORE was on
    its way, or past the records the view holds, is not played from: the view asks again. Every failure (no state, a
    refusal (a refused restore forward is first asked again at the engine's own frame, below), a lost restore, no
    answer within 10 s or the hang timeout if shorter, an engine that died or ended with an error) retires the engine
    and replays from the load as without snapshots: the user sees the same picture later, never a wrong one and never
    a failure. An engine that dies while it waits after a run that ended at LevelFinish or GameOver keeps its picture;
    the next seek replays.
  - **An edit** (a new version of the same record) keeps the exact engine: its `stale_from` is lowered to the first
    changed frame k, its records are cut at k, and a run that has not read frame k yet is given the changed frames
    and goes on (an edit ahead of the playhead). Otherwise the target is reached by a restore to a state at or before
    k, or by a replay. Another record, level, quirks or ball order retires both engines as before.
  - **A refused restore forward.** The engine may refuse a restore to a state past its own frame (an object of the
    later state not made yet). The refusal changed nothing but locks the engine's runs until a restore succeeds, so
    the view asks once more, with frame_max = the engine's own frame (its last played frame + 1): a restore backward or
    in place, from which the run plays forward to the target. Only when that fails too the engine is retired and the
    target replayed from the load.
  - **Fail closed for pictures.** A render run that continued from a state is checked against the session's trace like
    any other. When it differs in the frames it wrote (at or after the lowest state that engine continued from), the
    view does not go on showing it: its pictures (and preview) from that state on are dropped, the target is replayed
    from the load, and the view restores nothing for that record for the rest of its life. It also restores nothing
    for a record whose snapshots the session has turned off after a fault. A difference in a run from the load is
    shown as before (DIFFERS FROM TRACE).
  - **The poser.** Every seek back that a state of the exact engine serves restores it in place, the first one too.
    Only a seek back replayed by a new engine hands the old one over as the poser (previews on, no poser yet, its
    ball in play).
  - **A new engine** (the view opened, a record shown, a seek back with no state of the exact engine) continues from
    the newest stored state at or before the target whose records before it are known without playing: the traces
    the store keeps beside its states (the view packs a record's states with them when it shows another record or
    closes, so a later run of the program has them too), or the poser's records. A far seek forward inside those
    records restores as well. Any failure replays from the load once (docs/snapshots.md 11).
  - **Records.** A restore keeps the records the view holds past the state (they are of the same version) and the run
    from s writes over them; the check compares only records below what the current run has written (or what lay
    before its state), and goes back to s at each restore, so a run from a state is checked frame by frame against the
    session's trace like any other.
  - `last_seek_ms` covers the cancel, the restore and the run from the state.
- `bts_view_records` gives the records of the current version the view's render engine has played: the current
  run's, and, when that run continued from a snapshot, the records before its state and those of earlier runs past
  it that it has not played again yet (tests and checks).

Measured in the GUI (Windows, D3D11, 960 x 720, other processes on the machine, a booted spare): a seek back in
SR01_1_14_457_264 (20 590 frames) from 15 000 to 5 000 took 0.61-1.31 s and from 20 000 to 19 000 2.0 s; in
HS04_6925_2_27_295 (47 818 frames, LevelFinish at 39 793) from 39 500 to 38 500 6.0 s and then to 20 000 4.3 s; in
HS11_6040_2_59_745 (49 489 frames) from 49 000 to 47 000 7.9 s. A seek replays at about 4 500-7 800 frames per
second; the preview arrives within a few UI frames. With snapshots on (2 s, the engines of
docs/snapshots.md's product gate, 960 x 720, no previews, one view at a time) the median seek back took 86 ms on
SR01_1_14_457_264, 109 ms on SR06_1_36_163_132, 118 ms on HS04_6925_2_27_295_esc and 212 ms on HS12_9670_4_24_849,
against 1 456, 1 542, 2 996 and 5 811 ms replaying from the load. (The numbers before these are from the game-view
step's build,
`bts-render-ba5ba279-b4f7dde3`.) The merged build (`bts-render-ba5ba279-bb22fa45`, GUI screenshot runs, the machine
otherwise quiet): SR01 from the start to 15 000 1.56-1.58 s, then back to 5 000 0.56 s; HS04 to 30 000 4.4-4.5 s;
HS04 to 45 000, past its LevelFinish, the last frame 39 792 after 5.4-5.6 s; the UI frame with an exact picture shown
0.81 ms mean, 0.77 median, 2.15 max (1600 x 1000, 2 211 frames).

## Engines and setup

`src/setup.*` (with `src/hash.*` for SHA-256 and MD5). It answers four questions a front end asks before it can work:
which engine would start, whether a game folder has what the engine opens, whether a backend can run, and whether a
configuration really loads a level. The GUI's setup wizard and `btstudio check` (docs/cli.md) use the same calls.

### Engine resolution

One rule finds every engine the core starts (`resolve_engine`; sessions, the Game View, the probe, and through them the
CLI and the GUI):

1. the explicit path: an options struct's `engine_path` (the CLI's `--engine` or `BTS_ENGINE`, the GUI's `--engine` /
   `--render-engine`);
2. the setting `engine.<kind>` (`engine.x87soft`, `engine.phys2002`, `engine.render`) when it is not empty;
3. the bundled engine `<dir>/engine/<flavour>/BallanceMMOSimTool[.exe]`, flavour `x64soft`, `x86p2002` or `render`
   for the kinds `x87soft`, `phys2002` and `render`.

`<dir>` is the directory of the file that holds the core's code: on Windows the module that contains
`os::module_dir` (`GetModuleHandleExW` with `GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS`, so `btstudio.dll`), elsewhere
`dladdr` on the same function (`libbtstudio.so` / `.dylib`). If the module cannot be named, the executable's own
directory is used (`/proc/self/exe`, `_NSGetExecutablePath`): a static build has the core inside the executable. The
working directory and `argv[0]` are never used, so the CLI finds its engines from any directory.

An empty setting means "the bundled one". The core never writes the bundled path into the settings. A setting or
option that names a missing file still wins (the file is reported missing); only an empty setting falls through. A
bundled engine may have a `BUILD_ID` text file beside it (`engine/<flavour>/BUILD_ID`); its first line is reported.
Every path is made absolute, because engines run in their scratch directories.

`bts_engine_resolve` reports the path, the source (option, setting, bundled or none), whether the file exists, the
setting's key, the bundled path looked at (also when nothing is there) and the build id. `bts_engine_bundled_path`
gives only the bundled path, for messages. When nothing resolves, `bts_session_open` and `bts_view_open` fail with
`BTS_E_NOT_FOUND` and a message naming the setting and the bundled path. A session whose engine resolves to a missing
file still opens; its runs fail with the spawn error (as before). The Game View refuses a missing file at open.

### The bundled layout

The same on every platform (the package step assembles it):

```
btstudio-gui[.exe]  btstudio[.exe]  btstudio.dll | libbtstudio.so | libbtstudio.dylib
engine/x64soft/BallanceMMOSimTool[.exe]  BUILD_ID     x87-soft
engine/render/BallanceMMOSimTool[.exe]   BUILD_ID     x87-soft with pictures (the Game View)
engine/x86p2002/BallanceMMOSimTool.exe   BUILD_ID     Windows only: the 2002 physics_RT.dll backend
```

No game file is shipped; the user's own game folder is a setting. On Windows the engines need the MSVC runtime
(`dumpbin /dependents` of the gated builds: `MSVCP140.dll`, `VCRUNTIME140.dll`, and on x64 `VCRUNTIME140_1.dll`;
the x86 engine needs the x86 ones), installed or beside each exe.

### The game folder check

`bts_game_check(root, kind, ...)` lists the files the engine opens under `--root`, without starting it. A root that
does not exist, or is a file, is `BTS_E_NOT_FOUND` with one message (`the game folder does not exist: DIR`, `the game
folder is a file: DIR`) rather than every item missing; the GUI shows that text. Each item has
a stable id, its path relative to the root (the spelling found on disk), whether it is required, and a state: OK,
missing, or wrong hash. The overall `ok` is 1 when every required item is OK. Required means the backend cannot run as
the game does without it: the engine refuses to load, or every run differs. The other items are needed by one level
only, or by no run. The table is `kItems` in `src/setup.cpp`.

| Items | Required | Source |
|---|---|---|
| `base.cmo` | yes | the composition: the engine refuses a root without it, `third_party/BallanceMMO/BallanceMMOServer/sim/headless_engine.cpp:126-131` (`composition = "base.cmo"`, `headless_engine.hpp:29`) |
| `Database.tdb` | yes | opened with `fopen` by TT_LoadDatabase (`submodule/Ballanced/Source/BuildingBlocks/TT_DatabaseManager_RT/DatabaseManager.cpp:171`) under the name a script gives TT_SetDatabaseProperties (`Behaviors/SetDatabaseProperties.cpp:65-77`); the engine's log shows it as `<root>/Database.tdb`. Without it the load fails (experiment below) |
| `3D Entities/` `Gameplay.nmo`, `Menu.nmo`, `Sound.nmo`, `Language.nmo` | yes | loaded by the composition's scripts through the data paths `root` and `root/3D Entities` (`headless_engine.cpp:182-183`). Without any one the load fails (experiment) |
| `3D Entities/` `Balls.nmo`, `Levelinit.nmo`, `Camera.nmo`, `AnimTrafo.nmo`, `MenuLevel.nmo`, `Musicfiles.nmo` | yes | the same paths; without any one the run still goes, but its trace differs from the complete folder's (experiment). `Balls.nmo` and `Levelinit.nmo` are also named by the engine (`physics_world.cpp:1362`, `headless_engine.cpp:507`) |
| `3D Entities/PH` (the folder) | yes | the level's placeable objects; without the folder the trace differs (experiment). The single files inside were not tested one by one |
| `BuildingBlocks/physics_RT.dll`, sha256 `e72e4afc…` | phys2002 | the x86 engine loads `GAME/BuildingBlocks/physics_RT.dll` (`engine/host/studio_host.cpp:74`) and refuses any other file (`engine/host/x86p2002/phys2002.cpp:566-569`); the core's own copy of the hash is `kPhys2002Sha256` (`core/src/engine.hpp`), checked against HELLO |
| `Bin/VxMath.dll`, sha256 `bd17dddb…` | phys2002 | the retail file beside the DLL's folder, hash-checked before it is loaded (`phys2002.cpp:572-579`, hash `engine/host/x86p2002/phys2002.h:35`) |
| `3D Entities/Level/Level_01.NMO` … `Level_13.NMO`, md5 each | no (one level each) | the level is loaded from the `AllLevel` array's file name under `3D Entities\Level\` (`headless_engine.cpp:457-470`; the names are the retail copy's); the md5s are BallanceMMO's `original_map_hashes` (`third_party/BallanceMMO/BallanceMMOCommon/include/entity/map.hpp:49-63`). A missing level file does not fail the engine: the run goes on with no level (experiment) |
| `3D Entities/Tutorial.nmo`, `Text/Tutorial1.txt` … `Tutorial4.txt` | no (level 1) | without them level 1's trace differs and level 2's does not (experiment) |
| `Bin` (folder) | no (x87soft, render) | the engine's working directory, else the root (`headless_engine.cpp:145-146`); no difference without it (experiment) |
| `Textures`, `Sounds` (folders) | no | bitmap and sound paths (`headless_engine.cpp:184-187`); no trace difference without them (experiment). Assumption: the Game View's pictures need `Textures` (not tested) |

Not listed: everything else in a retail folder (`Player.exe`, the other DLLs, `Plugins`, `Managers`, `RenderEngines`,
`ModLoader`, `Intro.nmo`): the headless engine links the game's code statically, and a folder of `base.cmo`,
`Database.tdb`, `3D Entities` and `Text` alone gives a level 1 trace byte-equal to the whole folder's.

The experiment (2026-12-07): batch runs of the gated `x64soft` engine (`bts-x64soft-ba5ba279-1105411b`), level 1 (and
level 2 for `Text`, `Tutorial.nmo`, `Camera.nmo` and `Musicfiles.nmo`), 300 idle frames at 66 fps, on copies of a
retail folder with one entry left out, `trace.bin` compared with the whole folder's run (deterministic: the same in
three runs). The `x86p2002` engine loaded `base.cmo`, `Database.tdb`, `3D Entities`, `Bin/VxMath.dll` and
`BuildingBlocks/physics_RT.dll` alone, and failed without the last two.

**Case.** `base.cmo` is found by `std::filesystem::is_regular_file` (`headless_engine.cpp:128`) and `Database.tdb` by
`fopen`: both by their exact names, which matter on case-sensitive file systems (the spelling `Database.tdb` is the
one in the engine log's "Error when opening file" line of a folder without it). Everything else is found as CK finds it: off
Windows, `CKPathManager` tries the exact name and then each path component ignoring ASCII case
(`submodule/Ballanced/Source/CK2/src/CKPathManager.cpp:79-141, 144-171`); the check does the same and reports the
spelling it found. For `Text/*.txt` this is an assumption (how they are opened was not traced). Windows file names
ignore case anyway.

The check reads and hashes files: about 20 MB with the level files' MD5s. The required items alone read at most the
two 2002 DLLs.

### Ready or not

`bts_backend_ready(options, info)` takes a `bts_session_options` (backend, `engine_path`, `game_root`, read the way
`bts_session_open` reads them) and says whether that backend can run: the engine resolves and exists, a game folder is
given or set, and it passes the required items of the check. Otherwise `problems` has a bit per reason and `message` a
line per problem, naming the setting, the bundled path, and the missing or wrong files (a folder that is not there is
`BTS_READY_GAME_ROOT_BAD` with the one line `the game folder DIR does not exist`). It takes any backend, so the GUI
can ask about the project's backend (phys2002 included), not only x87-soft. A run that failed before its first frame
(an engine that exited before it connected, tested; an engine refused at HELLO takes the same path in `Engine`, by
reading) is a trace in state `BTS_TRACE_FAILED` with 0 frames, `end_reason` `BTS_END_ERROR` and the reason in
`bts_trace_info.error`, so it can be told from a record never simulated. The GUI shows its setup wizard when the
x87-soft answer (after its command-line options) is "not ready"; `btstudio check` exits by the same answer. Other CLI
commands add a pointer to `btstudio check` and the missing setting (`engine.<backend>`, `game_root.<backend>` or
both) to their error when it is "not ready".

### The probe

`bts_probe_start` starts the resolved engine of a kind with the game folder, as a session would (the same `Engine`
class and messages: HELLO, LOAD of level 1 unless asked otherwise, with the record defaults, LOADED), then sends BYE.
Its result: the state (running, ok, failed, cancelled), HELLO's build string and protocol version, `physics_sha256`
(the 2002 DLL's hash for phys2002), the time to LOADED and to the engine's end, and on failure the error and the last
20 lines of the engine's log. The engine runs in the scratch directory of sessions (setting `scratch_dir`, else
`<temp>/btstudio`), never in the game folder; a failed probe keeps its directory and log, as a failed session engine
does. No game folder, no engine or a missing engine file end the probe at once (FAILED with the reason), so the caller
has one path. The load timeout (`load_timeout_ms`, default 120 s) covers launch to LOADED.

Measured (2026-12-07, Windows, the gated engines, the retail folder): LOADED after 212-348 ms for `x64soft` and
`x86p2002`, 257-641 ms for `render`; 360-770 ms in all to the engine's exit.

**Threads.** `bts_engine_resolve`, `bts_engine_bundled_path`, `bts_game_check` and `bts_backend_ready` may be called
from any thread: they read the settings under the settings lock and touch no project; their strings are thread-local
until the same call on that thread. A probe's engine runs on its own core thread (the `Engine` worker). A probe handle
is used from one thread at a time, any thread: `bts_probe_poll` never waits, so the GUI polls it once per UI frame;
`bts_probe_wait` blocks up to a timeout (the CLI). `bts_probe_cancel` never waits: an engine that has not loaded is
killed at once. `bts_probe_close` does not wait once the probe has ended; on a running probe it cancels it and may
wait up to about 3 s for an engine that had loaded to take its BYE. So a UI cancels, polls until the state is not
RUNNING, then closes.

## Retail

`src/retail.*` (with `src/retail_verify.cpp`): a record played in the original game, `Player.exe` (BallancePlayer)
of a game copy with BML+ and the mod BTStudioIO (`docs/retail.md`; the design is `docs/retail-design.md`). Windows
only: elsewhere every call of the section returns `BTS_E_UNSUPPORTED` (new status, -13), except the copy check and the
install plan, which only read files. Two paths are built: the batch run, the whole record to LevelFinish or GameOver
(`BTS_RETAIL_TO_END`), and paced playback after a playhead with the game's own pictures (a target without
`BTS_RETAIL_TO_END`, `BTS_RETAIL_FOLLOW` while playing; "Paced playback" below).
`bts_retail_verify_traces` compares a retail trace with a headless one (`src/retail_verify.cpp`; the rules are in
`docs/retail.md`).

### The mod and the copy

The mod resolves as engine kind `BTS_ENGINE_KIND_RETAIL` (3) by the engine rule: the option (`mod_path`), else the
setting `retail.mod`, else `<dir>/mod/BTStudioIO.bmodp` beside the core, whose `mod/BUILD_ID` is reported. The game
copy is the option or the setting `retail.copy`; `bts_game_check(copy, BTS_ENGINE_KIND_RETAIL, ...)` and
`bts_retail_copy_check` check it (read only):

| Item | Required | Rule |
|---|---|---|
| `player_exe` `Bin/Player.exe` | yes | present; its FileVersion is reported |
| `player_ini` `Bin/Player.ini` | yes | present; `Language` reported (assumption: the player reads this file, not the root's) |
| `fullscreen` | yes | `FullScreen=0` (state BAD otherwise): a hidden start of a full-screen game is not supported |
| `picture_shape` | no | `Width` x `Height` 4:3, else BAD (pictures are letterboxed) |
| `skip_opening` | no | `SkipOpening=0` is BAD (the intro plays at every start) |
| `vxmath_dll`, `physics_rt_dll` | yes | the retail sha256s, as the 2002 backend checks them |
| `bmlplus_dll` `BuildingBlocks/BMLPlus.dll` | yes | its FileVersion is the release the mod build was made for (`btsio-0314-...` needs 0.3.14) |
| `bml_cfg` `ModLoader/Configs/BML.cfg` | yes | `Tweak` `Overclock` 0 (it rewires spawn and respawn delays); a missing file is BML+'s default, off, where `BuildingBlocks/BMLPlus.dll` exists, and missing where it does not (no loader, no default); `FixLifeBallFreeze` and `UnlockFrameRate` reported |
| `mod` `ModLoader/Mods/BTStudioIO.bmodp` | yes | byte-equal to the resolved mod (`mod_state` 1), else BAD (`mod_state` 2, the installed build id named, or "a rebuild with the same id ... but other bytes" when the ids are equal: the mod's binary is not byte-reproducible, its link time stamp differs) or MISSING |
| `conflict_ballrainio`, `conflict_tassupport`, `conflict_ballancetas` | yes | no such `.bmodp` / `.bmod` in `ModLoader/Mods` (they also drive the input) |
| the x87-soft items | as there | the game files of the table above, the level md5s reported |

`BTS_GAME_ITEM_BAD` (3) is the new state for "present but not usable as it is"; its `detail` says why and what to do.
`bts_retail_copy_info` adds the versions, `bml_supported`, the mod's state and build, the other mods and the conflicts
(one file name per line), the `Player.ini` values and `running_pid`: a `Player.exe` of this copy that runs now, found
by a Toolhelp snapshot and each candidate's image path compared with `fs::equivalent` (8.3 names and links do not
fool it). The mod's build id is the first line of `BUILD_ID` beside the file, else the `btsio-<sdk>-<hex>` string the
binary carries for its HELLO.

`bts_retail_install_plan` returns the text a front end shows before it asks: the file copied, its target, whether it
is new, already this build, or replaces a named build, "Nothing else in the copy changes", and a refusal line
("Refused: ...") when the install would be refused, or ("Refused now: ...") while its `Player.exe` runs.
`bts_retail_install` refuses, with the plan's reason, a copy the mod would be useless in: no `ModLoader/Mods` or no
`BuildingBlocks/BMLPlus.dll` (`BTS_E_NOT_FOUND`: BML+ is not installed), a BML+ that is not the release the mod build
was made for (it would not load), or a mod that also drives the input, which a run refuses (`BTS_E_NOT_READY`); and,
while a `Player.exe` of the copy runs, `BTS_E_BUSY`. When the copy already holds the same bytes nothing is written and
only the running game refuses. It writes only `ModLoader/Mods/BTStudioIO.bmodp` (through a temporary file and a
rename) and `bts_retail_uninstall` removes only it, refused only while a `Player.exe` of the copy runs. Neither guards
any particular folder by its path: installing into the user's own copy is the feature (`docs/retail-design.md` 15);
the refusals above keep the mod out of a folder that runs another input mod or another BML+.

### The launch

`Engine` serves the game as it serves an engine, with `EngineSpec::launch` `retail`: no command line, the pipe and the
shared block named in the environment (`BTS_RETAIL_PIPE`, `BTS_RETAIL_SHM`, added by the worker, which alone knows the
names), and the `SpawnOptions` form of `os::spawn`:

- the working directory `<copy>/Bin`;
- this process's environment with `BTS_RETAIL_PARENT_PID` (the core's process id), `BTS_RETAIL_OPTIONS`
  (`keep_focus`, `sound` from the flags, and `draw_every=1` for `BTS_RETAIL_DRAW_ALL` in a paced run with pictures)
  put in place of any variable of the same name, case ignored, and `BTS_RETAIL_VIEW_SHM` naming the view block of a
  paced run with pictures, else removed (a batch run has no view block);
- `STARTF_USESHOWWINDOW` with `SW_HIDE` (`BTS_RETAIL_VISIBLE`: `SW_SHOWNORMAL`), so the game's first `ShowWindow`
  hides;
- no inherited handle (`bInheritHandles` FALSE, no redirected output), `CREATE_NEW_PROCESS_GROUP`;
- created suspended, put in a job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, then resumed: no instant of the
  game's life is outside the job. The job handle lives in the `Process` and is not inheritable, so destroying the
  `Process`, or the end of the Studio's process, ends the game. The mod's parent watch is the second guard;
- a hidden start of a 32-bit `Player.exe` uses the focus guard (`SpawnOptions::focus_start`, `focus_hook`;
  `EngineSpec` passes them through). The guard is `BTStudioIO_start.exe` and `BTStudioIO_nofocus.dll` beside the
  resolved mod file; without them the start is refused before anything runs. The steps:
  - While the game is still suspended, the helper (in the same job, at most 10 s) checks the DLL and queues its
    load on the game's main thread.
  - The game is resumed, and the core waits up to 10 s for the DLL's event (`BTS_RETAIL_NOFOCUS_EVENT`, added to
    the game's environment).
  - The DLL locks the foreground from inside the game and refuses every activation of its main thread's windows, so
    the hidden game cannot take the keyboard focus, whichever process started it.
  - A failed helper ends the game before it ran. A missing event ends it after 10 s.
  - `BTS_RETAIL_VISIBLE` and a 64-bit executable (the tests' fake player) use no guard.
  - Details and measurements: `docs/retail.md`, "The focus guard".

HELLO must carry `BTS_ENGINE_RETAIL` and the 2002 `physics_sha256`. Messages 0x0200 to 0x02FF go to
`EngineOutput::extra` in order (the handle reads `BTS_MSG_RETAIL_RESULT` from there). A LOADED `ok` 0 fails the run with
"the mod BTStudioIO refused the run: <the mod's reason>". The engine client's own reads never block: `Engine::pump`
peeks the pipe (`PeekNamedPipe`) and reads only what is there, and writes are overlapped I/O on the server end, so
no read is pending while it writes (the rule the mod's synchronous pipe needs).

### The handle

`bts_retail_open` checks that the copy is a folder and that the mod resolves and exists; nothing starts. A picture
size (for paced runs) must be 4:3 (`BTS_E_ARG` otherwise); 0 x 0 means no pictures.
`bts_retail_set_target(..., BTS_RETAIL_TO_END)` checks the record (level 1..13, not empty, at most
`kRetailMaxFrames` = 131 072 frames: `BTS_E_RANGE`), then the copy's preflight, then starts the game:

1. `Bin/Player.exe` exists (`BTS_E_NOT_FOUND`);
2. no `Player.exe` of the copy runs (`BTS_E_BUSY`, naming its process id; it is left alone);
3. the installed mod is byte-equal to the resolved one (`BTS_E_NOT_READY`, naming both builds, or saying the copy
   holds a rebuild with the same id but other bytes);
4. no conflicting mod (`BTS_E_NOT_READY`, naming the files);
5. `Player.ini` does not ask for full screen (`BTS_E_NOT_READY`).

A refusal is also the handle's FAILED state with the same text. The LOAD is the retail one (`retail_load_key`,
`docs/retail-design.md` 4.3): the record's level and legacy edit, `ORIG_RANDOM`, `EXTRA_X87` and `DEFAULT_MAT` on,
`RESET_PRECISION` off, every int field and `screen_modes` -1, seed 0, no ball order, `sr_tail_max` 0. The run is given
to the `Engine` at once, so its worker sends RUN (`STOP_AT_FINISH | STOP_AT_GAMEOVER`, the whole record written) the
moment LOADED comes; `run_delay_ms` (tests and diagnosis) holds it. The shared block is sized for the record
(`kRetailMaxFrames` bounds it at about 61 MB, because `Player.exe` is 32-bit without LARGE_ADDRESS_AWARE and maps the
whole block; assumption: that fits beside the game). The same record, version and key again change nothing; another
starts a new game once the old one's process has ended (one `Player.exe` per copy).

`bts_retail_poll` takes the output: records into the handle's `bts_trace`, events, the mod's log lines, RESULT. States:
LAUNCHING (to LOADED), MENU (LOADED, no record yet: the level loads), FAST_FORWARD (records come; `progress` per mille
of the record), ENDED (DONE with any reason but ERROR), FAILED. `last_launch_ms` is the core's time from the start to
LOADED, `last_fast_forward_fps` the frames over the mod's `ms_run`. `bts_retail_wait` blocks in 20 ms slices until
ENDED or FAILED. `bts_retail_trace` is the run's trace (owned by the handle; `engine_build`, `finish_frame`, `sr_ms`,
`trace_hash` and `end_reason` from DONE). `bts_retail_get_result` merges DONE and RESULT; it is `BTS_E_NOT_READY`
until the run ended. (The design called it `bts_retail_result`, which is the wire struct's name in `bts_retail.h`.)
The trace goes with the handle (another record, a new batch run, close); `bts_trace_copy` keeps it.
Its `hs` is -1 unless the level was finished: the mod's sum adds the level bonus, which the game awards only at a
level's end, and the references' `meta.json` `hs` is null after a GameOver; the parts are given either way.

Timeouts and failures (the engine rules): the load timeout (default 120 s) covers start, HELLO and LOADED; the stall
rule (default 20 s) ends a run that makes no progress (no record, no event) while it owes something, by
`TerminateProcess` on its own handle, and the text names the PID. A batch run (no `BTS_RUN_WAIT_FOR_INPUT`, the only
kind retail makes) owes its DONE until it comes, so a game that hangs after its last record (in the SR tail, or in a
hidden dialog before RESULT) is ended too; a live run owes only the records of the input written and may wait for
input for any time. A process that exits is reported with its exit code (hex for exception codes) and the frames
played. A failed retail run's scratch folder is removed (it is empty). The handle adds, in the user's terms: the waits
("the mod BTStudioIO did not answer within ...", "the game did not reach its main menu within ..."); the core's checks
of what the mod sent (another protocol version, a message too short or too long, the end of another run, counters past
the shared block) as "the mod BTStudioIO in the game copy ...; install the mod that came with this Studio into the
copy again"; when the mod never answered, the hints (BML+ loading the mod, a visible start to see a
dialog, an overlay such as RivaTuner Statistics Server crashing d3d8 at the start); the mod's last log line; the crash
dump `Bin/crash-<pid>.dmp` of that PID if one appeared; and the copy's `ModLoader/ModLoader.log`. After DONE the worker
sends BYE and ends the process by its handle 3 s later if it has not exited; before LOADED it is ended at once.
`bts_retail_close` waits for that (the `Engine` destructor).

### Paced playback

A target without `BTS_RETAIL_TO_END` plays the record paced, as `bts_view` plays it with the render engine (`view.cpp`
is the model; `docs/retail-design.md` 7):

- **The run.** RUN carries `BTS_RUN_WAIT_FOR_INPUT | STOP_AT_FINISH | STOP_AT_GAMEOVER` with the input up to the
  target (target + 1 frames); the game plays them with rendering off and waits at the end of its input. With a picture
  size the game also gets a view block (`bts_view_header`, the render engine's, named in `BTS_RETAIL_VIEW_SHM`). The
  core writes the target into it first, then releases the input up to it (`Engine::write_ahead`), so the game never
  passes a target without drawing it. The mod draws only that frame, reads the picture back from the game's back
  buffer at the Player's size, scales it into the block's size (4:3, letterboxed when `Player.ini` is not) and
  publishes it, then the frame as played (`docs/retail.md`, "Live playback and pictures"). The engine client's stall
  rule is off for a paced run; the handle's hang rule replaces it.
- **Another record** (or its level or legacy edit) starts a new game and a new trace, once the old game has exited.
- **A target ahead** of the game is released to; a target that is in the picture cache (16 exact pictures by frame,
  the one furthest from the target dropped first) is shown at once.
- **An edit** at frame k (a new version) drops the pictures from k on and marks the trace stale from k
  (`bts_trace::invalidate`). When k lies ahead of what the game has read (`write_ahead`'s rule) it is written into the
  game's input and the game plays on: `message` reads "edit applied ahead of the game at frame k" until the next
  edit or the next game (an edit that needs a new game clears it; a failure's reason is never replaced by it).
- **A relaunch** comes for an edit or a target behind the game (not in the cache), for a target the ended run did not
  draw, and for a target past the run's end, whose last frame is then drawn once by a new game (shown EXACT | OLD). It
  waits until the record and the target have been still for 400 ms (`RetailSpec::settle_ms`), so a drag or a scrub
  starts one game when it stops; a target that comes back ahead of the running game on the same version cancels a
  relaunch that was only for a target. The old game is asked to exit; the new one starts when it has.
- **The prefix check.** A new game of the same record plays the frames the trace already holds for this version
  again. They are compared with the trace (`bts_trace::differs`, frame 0's `ivp_time` and `psis_this_frame` left out:
  that clock is the menu's), not taken; their events are not added again. At the first difference
  `prefix_difference` is that frame and the new game's records and events replace the trace from there. Retail is not
  single-valued (`docs/retail-design.md` 10): the difference is a fact about the game, not a failure.
- **The hang rule** is the view's: the clock runs only after LOADED, while the game owes frames (input released past
  the frame after the last one played) and has not ended, and each poll adds at most 1 s; past `hang_timeout_ms`
  (default 60 s) the run is FAILED ("the game made no progress for N s (at frame f) and was ended") and the game is
  asked to exit, then ended by its handle. A paused playhead owes nothing, so a pause of any length is not a hang;
  the game meanwhile delivers the messages sent to it every 100 ms. After a failure a seek, or after a hang any target,
  starts a new game; playback (`BTS_RETAIL_FOLLOW`) does not.
- **Status.** LAUNCHING (also while a relaunch is due), MENU, FAST_FORWARD (towards `fast_forward_to`, `progress` per
  mille of the way), PLAYING (at the target, waiting), ENDED (DONE: LevelFinish or GameOver), FAILED. `engine_frame` is
  the last frame played (the view block's frame, or the records). The picture: the target's (EXACT); for a target
  past the end the last frame's (EXACT | OLD); while following, the newest picture at most 64 frames behind (EXACT);
  else the last one shown (EXACT | OLD). `last_fast_forward_fps` is the last game's frames to its first target over the
  time from its first record, on the core's clock. `bts_retail_wait` also returns when the target is reached: its
  record is in the trace and, with pictures, its picture is there. A game that is due (a new one after an edit or a
  target behind the game, or the one that draws the last frame) is not an end: `bts_retail_wait` keeps waiting while
  `bts_retail_poll` says LAUNCHING, also while the old game still exits (retail-fix-b1; it returned there before).
- **The trace** stays the handle's across the new games of one record. After an edit behind the running game, the
  records and events it still sends for frames from the edit on (the target's picture comes straight from the view
  block and can arrive before its last records) are the old version's and are not taken; the new game plays them (S7
  fix; before, they were taken and marked valid, and the new game reported a difference at the edit's frame).
- **Result.** `bts_retail_get_result` is ready once a game of the record ended (DONE); a paced run that stops at its
  last frame without LevelFinish or GameOver has none. An edit of frames the ended (or still running) game played
  takes the result away (`BTS_E_NOT_READY`) until the new game for it has ended: that run's result is the earlier
  version's (S7 fix; before, the ended run's result was given again until the new game started). `frames_per_second` is the frames over the mod's `ms_run`,
  which includes the waits.
- `BTS_RETAIL_DRAW_ALL` (tests and diagnosis) makes the mod draw and read back every frame of a paced run with
  pictures (its option `draw_every=1` in `BTS_RETAIL_OPTIONS`).

Tests: `tests/test_retail.cpp` against `bts_fake_player`, `tests/fake_engine/main.cpp` built with `BTS_FAKE_PLAYER`
and copied to `Bin/Player.exe` (and, for its version resource, `BuildingBlocks/BMLPlus.dll`) of a synthetic copy. The
fake reads the environment, enforces table 4.3, refuses (LOADED `ok` 0) a start that is not hidden or not in its own
folder, and writes what it saw. With a view block it draws as the fake render engine (the target frame's synthetic
picture, every pixel (f & 255, f >> 8 & 255, 0, 255)) and lists the frames it drew. The paced cases: a seek forward
and an edit ahead keep one game, pictures only at the targets, FOLLOW; an edit behind starts one new game after the
settle time, which draws only its target and passes the prefix check, a short step back within the cache needs no
game, a step back past it does; a new game that differs (the fake's `jitter_from`) says where; a pause longer than
the hang timeout is not a hang, a game that stops while it owes frames is ended; a target past the end shows the last
frame drawn by one more game. The mod's picture conversion (`mod/src/picture.hpp`, header-only) is tested directly:
size, row order, RGBA from 32- and 16-bit pixels, the letterbox of a 16:9 and a 5:4 source. A case that plays SR01 in
the real game is skipped unless asked for (`--test-case="retail live*" --no-skip` with the `BTS_RETAIL_LIVE_*`
variables; see the file).

## Not done yet

- §6.3 trace cache files (`.btstrace`, zstd): not built; there is no cache directory setting until there is one.
- Retail playback (§11): the comparison with the headless session in `bts_retail_poll` (`headless_difference`), and a
  spare game on a second copy. Retail has no snapshots, so a seek back replays from the level's start, as the game
  view does without them (§8.5).
- Reference lines from Ballrain benchmarks or Ballistics route files: `bts_trace_create` can carry a line, but no
  importer exists.
