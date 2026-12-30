# Ballance TAS Studio — design

Status: design of 2026-12-07, with phase 1 built. Section 19 lists, per item of 8.1, 8.2, 8.6, 9, 13 and 17, what
is built, partial, not built or deferred to phase 2, with a pointer to the document that says so. Where a section
below disagrees with section 19 or with `docs/engine.md`, `core.md`, `cli.md`, `gui.md`, those win; the text of 8 and
9 is otherwise the original design.

Ballance TAS Studio is an editor, simulator and analysis tool for Ballance TAS records. A GUI and a CLI sit on one core
library and reach it only through a C API. The core simulates a record headlessly in about a second per level, caches
every frame's game state, and turns that cache into a timeline, a top-down route map, a live dashboard, a game view and
comparisons against other records. On Windows it can also play the record in the retail game, with the game's picture
shown inside the Studio.

## 1. Decisions

| Topic | Decision |
|---|---|
| Simulation rate | The rate is the TAS frame rate: the delta written into each `.tas` frame, given as a multiple of the 132 Hz physics tick (66 = 0.5x, 132 = 1x, 264 = 2x, 396 = 3x, 528 = 4x). It changes the trajectory. Playback speed (how fast the result is shown) is a separate setting and never changes the result. |
| Physics backends | x87-soft source physics on every platform. The original 2002 `physics_RT.dll` only on Windows, in an x86 engine process. |
| Engine placement | The core library runs engines as child processes (one level run per process, about 460 MB each); it never links an engine in. |
| Timeline performance | Scrubbing reads a per-frame cache and never re-simulates. An edit re-simulates from the edit point, cancelling the run it replaces, and results stream in as they are computed. A run replays from frame 0, or with snapshots on continues from the newest snapshot at or before the edit (docs/snapshots.md; on by default). |
| Engine source | The commits that the submodule reCK2 pins: BallanceMMO and the libraries. This repository holds only patches and build scripts, applied to a copy. |
| Retail mod | A new BML+ mod in this repository, written for the latest BML+. |
| GUI | Cross-platform (Windows, macOS, Linux): SDL3, OpenGL 3, Dear ImGui (docking branch), ImPlot. |
| Game picture | No separate game window. The picture shows in a dockable ImGui window. |

## 2. Terms and conventions

- **Frame**: one entry of a `.tas` record, holding a delta and the key states. Frame indices count from 0 (index 0 is
  the first frame after PreLoadLevel, as in TASSupport legacy mode). Event numbers use n = index + 1, as in Ballrain's
  `state-spec.md`.
- **Tick / PSI**: one physics step, at a fixed interval. With 132 fps deltas (f32(1000/132) = 7.5757575 ms) each
  frame holds exactly one PSI; at 264 fps every second frame holds one, and at 66 fps a frame holds two. The relation,
  measured in Ballrain's `state-spec.md`, is: physics time advances by the smoothed delta (ms) × 0.002, and a PSI is
  1/66 s of physics time, so 7.576 ms of game time is one PSI. "132 Hz tick" in this document means one PSI per
  7.576 ms of game time.
- **Rate**: frames per second of game time, which is 1000 / delta(ms). A rate whose PSI ratio is not whole (for
  example 240) is allowed but flagged in the UI.
- **Game time** is the sum of frame deltas. **SR time** follows the BML+ SR timer rule (Ballrain's `headless.md` §3,
  point 8). **HS** is Points + Lives × LifeBonus + the level bonus (100 × the level number), plus 20 for each small score
  ball still flying to the ball at the finish (the engine counts them per frame, docs/engine.md 3.2).
- **Coordinates**: the game is left-handed. Top-down views draw x to the right and z upward and never flip z. "Left"
  and "right" in text mean the player's view.
- **Chinese UI text** uses the Ballance community terms (盘点, 小节, 飞船, 变球器, 分数球, 生命球, 机关, 钢轨, 死亡区…),
  following Ballrain's `docs/terminology.md`. English is the source language for UI strings and docs.

## 3. Architecture

```
 ┌──────────────┐   ┌──────────────┐
 │ GUI          │   │ CLI / REPL   │        skills/  (agent instructions for the CLI)
 │ (ImGui)      │   │ (JSON out)   │
 └──────┬───────┘   └──────┬───────┘
        │ C API (bts_*)    │
 ┌──────┴──────────────────┴──────────────────────────────────────────────┐
 │ libbtstudio  (shared library, C++20 inside, C ABI outside)             │
 │  tas I/O · project · edit model + undo · rate model · scheduler ·       │
 │  trace cache · level data · analysis/compare · engine pool · view feed  │
 └──────┬──────────────────────┬───────────────────────────┬───────────────┘
        │ control pipe +       │                           │ control pipe +
        │ shared memory        │                           │ shared memory
 ┌──────┴─────────┐  ┌─────────┴──────────┐   ┌────────────┴──────────────┐
 │ bts-engine     │  │ bts-engine         │   │ Player.exe (retail, hidden│
 │ compute (×N)   │  │ render (bgfx)      │   │ window) + BTStudioIO mod  │
 │ x87-soft or    │  │ x87-soft           │   │ Windows only              │
 │ 2002 DLL (x86) │  │                    │   │                           │
 └────────────────┘  └────────────────────┘   └───────────────────────────┘
```

- **libbtstudio** holds all logic. The GUI and CLI contain no simulation, file-format or analysis code; anything the
  GUI can do, the C API can do, and so can the CLI.
- **bts-engine** is the headless host built from the pinned BallanceMMO tree plus this repository's patches and host
  source. It comes in three builds:
  - `bts-engine` (x64 / arm64; x87-soft physics; NULL rasterizer), used for compute;
  - `bts-engine-render` (the same physics with the bgfx rasterizer), used for the game view;
  - `bts-engine-x86` (Windows x86, which can load the 2002 DLL; NULL or bgfx rasterizer).
- **BTStudioIO** is a BML+ mod for the retail game. It plays a record, publishes state in the same trace schema, and
  publishes the back buffer.

Engine processes never write anywhere except a scratch directory the core gives them, and they exit when their control
pipe closes. The core starts and stops only the processes it launched and tracks their PIDs, so it never kills by
process name.

## 4. Repository layout

```
CMakeLists.txt, CMakePresets.json
core/            libbtstudio (include/btstudio/btstudio.h = the C API; src/)
gui/             btstudio-gui (SDL3 + OpenGL 3 + ImGui docking + ImPlot)
cli/             btstudio (one-shot commands and the REPL)
engine/          bts-engine host sources (host_main.cpp, protocol, trace writer, level export, render feed)
engine/patches/  patches applied to a copy of the pinned BallanceMMO tree
engine/build/    scripts that copy the tree, apply the patches and build the three engine flavours
mod/             BTStudioIO (BML+ mod, Windows x86)
proto/           the wire and shared-memory layouts shared by core, engine and mod (plain C headers)
third_party/     submodules: reCK2 (which pins the engine), imgui (docking), implot, SDL3, miniz, yyjson, doctest
skills/          agent instructions for the CLI (one directory per task)
docs/            this file and the format, protocol and gate documents
tests/           offline unit tests; gate scripts that need a game copy
```

Game copies, caches, logs and local notes go under `runtime/`, which is ignored by git.

## 5. Core library

### 5.1 C API conventions

- Plain C: opaque handles (`bts_project*`, `bts_session*`, `bts_trace*`, …), `int32_t` status codes
  (`BTS_OK`, `BTS_E_IO`, `BTS_E_FORMAT`, `BTS_E_ENGINE`, `BTS_E_CANCELLED`, `BTS_E_BUSY`, …), and
  `bts_last_error(handle)` for the message text. All strings are UTF-8. Every path argument is a UTF-8 path, converted to
  wide characters on Windows inside the core.
- `bts_api_version()` and a struct-size field on every options struct let the GUI, CLI and library check that they
  match.
- **Memory ownership**: the core owns everything it returns. Arrays come back as views (pointer + count) that stay
  valid until the next call that changes the same object, or until an explicit `bts_*_release`.
- **Threading**: a project is used from one thread at a time. Simulation, engine I/O and video decoding run on core
  threads. Results arrive through a poll call (`bts_session_poll`) that returns a list of change notices (trace range
  ready, run finished, engine error, view frame ready). The GUI polls once per UI frame; the CLI polls in its wait loop.
  There are no callbacks into the GUI from core threads.
- **Undo** lives in the core, so the CLI and GUI share one history.

### 5.2 Modules

| Module | Responsibility |
|---|---|
| `tas` | Legacy `.tas` read and write (§6.1); raw frame files; validation |
| `project` | The project file (§6.2): records, markers, colour rules, comparison set, settings |
| `edit` | Key tracks as runs, every edit operation, the rate model, undo/redo (§7) |
| `engine` | Engine process pool: launch, handshake, control, shared memory, crash handling (§8.2) |
| `scheduler` | Turns edits into runs: invalidation, cancellation, priorities, streaming (§8.3) |
| `trace` | The per-frame state cache and its queries (§9) |
| `level` | Static level data from the engine: meshes, floors, rails, objects (§9.3) |
| `analysis` | Derived channels (speed, g, contact state, splits), colour mapping, comparison (§12) |
| `view` | Game-view frames from the render engine or the retail game (§10) |
| `retail` | Game copies, launching Player.exe, the BTStudioIO channel (§11) |

### 5.3 API sketch

```c
/* library */
uint32_t     bts_api_version(void);
bts_status   bts_init(const bts_init_options*);            /* engine binaries, scratch dir, log level */

/* project and records */
bts_status   bts_project_new(const bts_project_options*, bts_project** out);
bts_status   bts_project_open(const char* path, bts_project** out);
bts_status   bts_project_save(bts_project*, const char* path);
bts_status   bts_record_import_tas(bts_project*, const char* tas_path, int32_t level, bts_record_id* out);
bts_status   bts_record_export_tas(bts_project*, bts_record_id, const char* tas_path);

/* editing (each call is one undo step unless inside bts_edit_begin/end) */
bts_status   bts_edit_set_keys(bts_project*, bts_record_id, int64_t first, int64_t count, uint32_t mask, uint32_t value);
bts_status   bts_edit_insert_frames(bts_project*, bts_record_id, int64_t at, int64_t count, const bts_frame* src);
bts_status   bts_edit_delete_frames(bts_project*, bts_record_id, int64_t first, int64_t count);
bts_status   bts_edit_move_run(bts_project*, bts_record_id, uint32_t key, int64_t run_start, int64_t delta, int32_t mode);
bts_status   bts_edit_set_rate(bts_project*, bts_record_id, int64_t first, int64_t count, double rate, int32_t resample);
/* also: bts_edit_copy, bts_edit_paste, bts_edit_undo, bts_edit_redo, bts_marker_* */

/* simulation */
bts_status   bts_session_open(bts_project*, const bts_session_options*, bts_session** out);   /* backend, game root */
bts_status   bts_session_simulate(bts_session*, bts_record_id, int32_t priority);
bts_status   bts_session_poll(bts_session*, bts_notice* out, int32_t max, int32_t* count);
bts_status   bts_session_cancel(bts_session*, bts_record_id);

/* trace and level */
bts_status   bts_trace_get(bts_session*, bts_record_id, bts_trace** out);        /* the newest complete-or-partial trace */
int64_t      bts_trace_frames_ready(const bts_trace*);
bts_status   bts_trace_frame(const bts_trace*, int64_t index, bts_frame_state* out);
bts_status   bts_trace_channel(const bts_trace*, bts_channel, int64_t first, int64_t count, double* out);
bts_status   bts_trace_events(const bts_trace*, int64_t first, int64_t count, bts_event_view* out);
bts_status   bts_level_get(bts_session*, int32_t level, bts_level** out);

/* analysis */
bts_status   bts_compare(bts_session*, bts_record_id a, bts_record_id b, const bts_compare_options*, bts_comparison** out);

/* game view and retail (superseded: the built view API is bts_view_open(options), bts_view_set_target and
   bts_view_poll, see 10.4 and docs/core.md "Game view") */
bts_status   bts_view_open(bts_session*, const bts_view_options*, bts_view** out);  /* source: render engine or retail */
bts_status   bts_view_seek(bts_view*, bts_record_id, int64_t frame);
bts_status   bts_view_play(bts_view*, double speed);
bts_status   bts_view_latest_frame(bts_view*, bts_image_view* out);               /* RGBA8, width, height, stride, frame */
```

The exact list is fixed in phase 1; the game view lines above are the first sketch, kept for the record. The CLI is a thin layer over these calls: it uses nothing the GUI does not have.

## 6. Files

### 6.1 Legacy `.tas`

This is the format TASSupport reads in `LegacyMode 1`, as Ballrain's `ballrain/tas.py` documents it:

- a little-endian u32 holding the uncompressed byte count, followed by a zlib stream;
- uncompressed: 8-byte frames, each a little-endian f32 `delta` (ms) and a little-endian u32 `keys`;
- key bits: 0 up, 1 down, 2 left, 3 right, 4 shift, 5 space, 6 q, 7 esc, 8 enter;
- every frame carries its own delta, so a record can change rate partway through.

When reading, the Studio checks that the header equals the decompressed length, that the length is a multiple of 8,
and that nothing follows the stream. It writes with zlib level 9 (the `0x78 0xDA` header every known record has).
Unknown key bits are kept and shown, but cannot be edited. A test checks the header; if miniz does not write
`0x78 0xDA` at level 9, the Studio uses zlib instead. TASSupport does not require the header, so this only keeps
output files the same as existing ones. TASSupport's newer non-legacy format is out of scope until
someone asks for it.

### 6.2 Project file (`.btsproj`, JSON)

```jsonc
{
  "format": 1,
  "settings": { "backend": "x87soft", "default_rate": 264, "playback_speed": 1.0, "view": { "display_rate": 60 } },
  "records": [
    { "id": "main", "level": 1, "tas": "main.tas", "colour": "#e0a030",
      "ball_order": "ckid", "notes": "", "cuts": [[0, 5750]] }   // cuts: clip splits, [key bit, frame], optional
  ],
  "markers":  [ { "record": "main", "frame": 5120, "name": "spiral entry", "colour": "#40c0ff" } ],
  "map_marks": [ { "level": 1, "pos": [12.5, 3.0, -40.0], "name": "jump", "kind": "keypoint" } ],
  "compare":  { "reference": "main", "others": ["wr"] },
  "colour_rules": [ { "channel": "speed", "palette": "viridis", "range": [0, 40] } ]
}
```

- The frames stay in `.tas` files next to the project. The project never holds a second copy of the frames, so a
  `.tas` opened alone works the same way (the Studio then makes an in-memory project).
- Paths are stored relative to the project file. The game root is a per-machine absolute path, so it lives in the user
  settings file, not in the project (§13).

### 6.3 Cache files

The trace (§9) lives in memory. With `--cache-dir` (on by default in the GUI, under `runtime/`) it is also written as
`<hash of record + backend + engine build>.btstrace` (zstd frames), so reopening a project shows its routes without
simulating. A cache is used only when its key matches exactly.

## 7. Editing model

### 7.1 What is stored

The record is the frame array: deltas and key bits. Everything the timeline shows is derived from it:

- **Key tracks**: one track per key (up, down, left, right, shift, space, plus q, esc and enter, collapsed by
  default). A run of frames where the key is held is a **clip**, like a clip in a video editor.
- **Rate track**: runs of equal delta, shown as segments labelled with the rate (for example "264 · 2 frames/PSI").
- **Markers**: named frames stored in the project; they also appear on the map at the ball's position for that frame.
- **Event lane** (read-only, from the trace): checkpoints, deaths, respawns, ball changes, ExtraPoint, level finish, PSI
  boundaries when zoomed in.

The user's "keyframes" are handled two ways. Markers are the keyframes of the timeline. The clip edges, where a key
changes state, are the editable keyframes of each track.

### 7.2 Operations

- **Select** by range, track or clip, with multi-select. Selections snap to frames and optionally to PSI boundaries,
  markers, events or other clip edges.
- **Paint** key state with the mouse or with the keyboard (hold a key while the playhead advances).
- **Drag** clips or clip edges. There are two modes, as in a video editor:
  - **overwrite**: the move changes only that key's states, and the length of the record stays the same;
  - **ripple**: frames are inserted or removed, so every key and every later frame shifts.
- **Cut, copy and paste** of a frame range across all tracks or a subset of tracks. Pasting into a range with a
  different rate asks to keep frames or keep game time (see below).
- **Insert and delete frames** (ripple).
- **Change rate**: set a range's delta. Two options:
  - **keep frames**: deltas change and key runs stay as frame counts, so game time changes;
  - **keep game time**: key runs are resampled so every key edge lands at the nearest frame of the new rate. This is
    lossy when the rate drops, and the dialog shows how many edges moved and by how much.
  The 2002 delta smoothing (m = (3m + delta) / 4) means a rate change takes about 5–6 frames to settle; the rate track
  marks that span.
- **Zoom and scroll**: from the whole level down to single frames. At high zoom each frame is a cell; at low zoom clips
  are drawn merged.
- **Undo and redo**: every operation is a command object in the core, with an unbounded history per session.

### 7.3 Editing while the record plays

The engine reads frame inputs from shared memory as it reaches them (§8.2). An edit **ahead** of the playhead therefore
takes effect without a restart. An edit **behind** the playhead invalidates the frames from that point (§8.3). In
headless mode the engine re-simulates from frame 0, or with snapshots on from the newest snapshot at or before the
edit (docs/snapshots.md), and the view rejoins the playhead. In the retail game the run restarts and fast-forwards with
rendering skipped (§11.3).

## 8. Simulation

### 8.1 The engine host

`bts-engine` is built from the pinned BallanceMMO x87-soft tree (pinned at `63b47785`; Ballrain pins `ba5ba279`) plus `engine/` and
`engine/patches/`. It runs a level exactly as SimTool's `--tas` mode does:

1. Boot: 400 fixed ticks to the main menu.
2. TASSupport legacy edit: remove the first `Set Position` in `Ball_Explosion_Wood/Paper/Stone`.
3. Load the level, then run 34 hidden fixed ticks, so that frame 0 lines up with the retail frame 0.
4. Each frame: write the delta into the time manager, write the 9 keys into the `Keyboard` array cells, then
   `CKContext::Process`.
5. After frame 0, reset the physics clock: IVP time 0, next PSI at 1/66 s, the smoothed delta, `next_movement_check` 4,
   and IVP seed 3560118427.
6. Do not reset x87 precision on level load. Use CRT `rand()` seed 1. Order ball-ball contact pairs by CK id by
   default; `ball_order` can be set per record (`ckid`, `retail:<seed>`, `table:…`; see Ballrain `headless.md` §3.1).

Steps 1–6 are SimTool's defaults and arguments, which the host reuses rather than copies. The host adds:

- the control protocol and shared memory (§8.2);
- the trace writer (§9), which reads the same CK and IVP fields Ballrain's agent reads, including contact pressure from
  `IVP_BMMO_State::cp_pressure` and the contact normals cached on the contact point (built; the fields and their
  sources are in `docs/engine.md` 3). Ballrain found many zero pressure readings while the ball is clearly in
  contact, for example in the level 1 spiral, so the dashboard shows pressure as measured and does not smooth it;
- level export (§9.3);
- in `bts-engine-render`, the bgfx rasterizer, an off-screen render target and back-buffer readback (§10).

For the 2002 backend the x86 build loads the retail `physics_RT.dll`: it checks the sha256, maps the DLL, fills its
imports with shims over the static engine, and registers it as the `physics_RT` plugin. IVP fields are then read from
DLL memory at known offsets. That loader and those offsets existed in Ballrain (`headless/src/phys2002.*`,
`BallrainIO/src/Ivp2002.h`, patch 0003) and are ported into `engine/` (`engine/host/x86p2002/`,
`engine/patches/x86p2002/`) from Ballrain commit `fc40c8e` (built; `docs/engine.md` 8).

### 8.2 Process protocol

- **Control channel**: a named pipe on Windows and a Unix socket elsewhere. Messages are length-prefixed
  (`u32 type, u32 length, payload`): HELLO (engine build, backend, physics hash, protocol version), LOAD (level, frame
  scheme overrides, ball order), RUN (from frame, to frame or end, stop conditions), CANCEL, SEEK_POSE (render only),
  RENDER (render only), STATUS, BYE.
- **Shared memory**, one block per engine, created by the core:
  - **input frames**: the whole frame array plus a generation counter per 4096-frame page. The engine reads a frame
    when it reaches it and checks that its page generation is not newer than the run's, so an edit ahead of the
    playhead is picked up and an edit behind it is detected;
  - **trace ring**: the fixed-size frame records of §9.1, written by the engine and consumed by the core;
  - **event ring**: the variable-size events;
  - **video ring** (render and retail only): three RGBA8 images with frame numbers.
- An engine that stops answering is killed by its PID after a timeout. Its partial trace is kept, marked as ending
  early, and the error appears in the UI and the CLI.

### 8.3 Scheduler

- Each record has a **current version** (an edit counter) and at most one run per backend.
- An edit at frame k makes every trace frame ≥ k stale. The stale part keeps showing, dimmed, until new frames replace
  it, so the map does not blink.
- The new run starts from the newest usable start point at or before k: frame 0, or with snapshots on the newest
  snapshot at or before k (docs/snapshots.md 10). Frames before k that the run passes through are checked against the
  cache. A mismatch there is an engine determinism bug, so it is reported and never ignored.
- While the user drags, a new edit cancels the running run and starts again. Runs are debounced at about 30 ms; tests
  in phase 1 tune this value.
- **Priorities**: the record being edited, then records the view or dashboard is showing, then comparison records,
  then everything else. The pool runs up to N engines (default: physical cores − 2, at most 8) and reuses idle
  processes. A process runs one level, so it is relaunched after each run, which Ballrain measured at about 0.3 s
  (here: 0.20-0.26 s from launch to LOADED, `docs/engine.md` 6). A spare engine is kept booted so that launch time stays hidden.

### 8.4 Expected speed (measured: `docs/engine.md` 6)

Ballrain measured these figures on other machines and with other load:

| Configuration | Frames per second |
|---|---|
| `--tas` without observations, x86, PC under load | about 20 000–22 000 |
| prefix replay, arm64 Mac, x87-soft | about 30 000 |
| per-frame observations, 2002 DLL, x86 | about 4 000 |
| per-frame observations, x87-soft, x86 | about 2 400 |

A full level is 12 000–25 000 frames at 132–264 fps and about 50 000 at 528 fps. The trace writer copies a small
fixed record (§9.1) rather than a full Ballrain observation, so the target is close to the `--tas` figures: about one
second for a 264 fps level. Phase 1 measured it (`docs/engine.md` 6): the host runs as fast as plain SimTool, 4 700 to
10 600 frames per second on x64 x87-soft here, so a 264 fps level takes 2 s (level 1) to 13.5 s (level 12), and the
one-second estimate does not hold on the development PC.

### 8.5 Snapshots (phase 2)

The x87-soft tree already captures and restores the whole world (IVP, physics_RT and script state) in BMMO's session
mode (`--savestate-check`). Phase 2 wires the same capture into the host's `--tas` frame scheme:

- keep one snapshot every S frames (default: every 2 s of game time), up to a memory budget;
- restore the newest one at or before an edit, then run forward;
- **gate**: for every reference record, a run started from each snapshot must give a trace identical, bit for bit, to
  the straight run. Snapshots are off until that gate passes.

The 2002 backend has no snapshots. It always replays from frame 0.

Built differently: the premise above does not describe BallanceMMO's code (its snapshot captures the physics fully and
the scripts only for its own short rollback). `docs/snapshots.md` replaces this plan: the design, its gates and what
was built. Snapshots are in the engine, the core, the CLI, the GUI and the Game View, gated on the product's engines,
and on by default (the user setting `snapshots`, a state every 2 s of game time).

### 8.6 Determinism and verification

- **TraceHash**: an FNV-1a 64 hash over every frame's int64 frame number and 48-byte ball CK matrix
  (`docs/engine.md` 3). It is not Ballrain's HASH (that one hashes `n = i + 1` as u32 and skips the finish frame),
  so Ballrain's published values cannot be compared. The same record on the same engine build gives the same hash
  every time. Example: SR01_1_14_457_264 gives `9457cc005e379549` on build `bts-x64soft-ba5ba279-535005ae` (x64soft, default quirks).
- **Reference gate** (needs a game copy and reference data; run by script). The reference TAS records and their retail
  ball traces are not in any repository. The user supplies a directory (`BTS_REFERENCE_DIR`), for example a copy of
  Ballrain's tas-v1 data set. Ballrain's gate covered 7 level-1 and level-6 records field by field and 24 more for
  levels 2–12. The checks on each backend:
  - **primary**: the ball trajectory (PSI pose) equals the retail trace on every frame, and the LevelFinish frame and
    SR equal the retail results;
  - **secondary**: TraceHash is stable from run to run. Ballrain's published values (for example
    SR01_1_14_457_264 `3bf0b490e7cf7acb`) use another hash and are not compared;
  - **host against SimTool**: the Studio host, with its hooks and trace writer on, gives the same ball trajectory as
    plain SimTool `--tas` on the same build, on every record. Ballrain saw its agent mode leave `--tas` by 1 ulp on
    SR09 at frame 12284 on both backends, for an unknown reason (§18);
  - **render build**: the same trajectory as the NULL-rasterizer build. If rendering changed the trajectory, the view
    would show something other than what was simulated;
  - **2002 build**: the same checks. Level 9 was an exception in this design (§18); the crash is fixed (`docs/engine.md` 8.5), so it is no longer excepted.
- **Known non-physics differences** that Ballrain lists for both headless backends: camera matrices to about 7e-4,
  decorative objects, some rotating mechanism bodies, and score-ball follower timing. In this project's engines the
  small balls in flight match the game on every frame of the 32 finished reference records, and the headless final HS
  (with them) equals the game's on all 32 (docs/engine.md 3.2). The UI labels HS from a headless run as "headless HS";
  a retail run is the proof.

## 9. Game state

### 9.1 Per-frame record (the trace)

Fixed size (about 300 bytes), written by the engine and stored in the core as columns:

| Group | Fields |
|---|---|
| Time | frame index, delta, game time, SR time, PSI count, PSIs this frame, IVP time |
| Ball | active ball type, CK matrix (position and rotation), IVP position and quaternion at the PSI, velocity, angular velocity, delta velocity |
| Contact | contact count, up to 4 contacts: other object id, kind (floor, rail, stopper, wood, mechanism…), normal, point, friction pressure; airborne flag |
| Camera | Cam_OrientRef yaw (quarter and off-quarter angle), camera position and target |
| Score | Points, Lives, LifeBonus, current HS, sector, checkpoints lit |
| Keys | the keys actually applied this frame |
| Bodies (sparse) | moving bodies whose matrix changed this frame: id + matrix (used by the map and by pose rendering, §10.3) |

### 9.2 Events

Checkpoint (sector start), death, respawn, ball change (trafo), Physicalize and release, ExtraPoint and extra life
pickup, CamNav and BallNav on/off, pause, LevelFinish, GameOver, and engine warnings. Each has a frame and a payload.

### 9.3 Level data

The engine exports these once per level and engine build, and the core caches them:

- floor meshes with their physics class (floor, rail, stopper, wood, …) and the triangles the physics collides with;
- rails as polylines (rail-edge view) and terrain heights for the top-down map;
- placed objects: spawn, checkpoints, respawn points, airship, score balls, extra lives, trafos, fans, prop balls,
  mechanisms, and death zones (DepthTestCubes);
- sector membership of each object.

The engine reads all of this from the level it loaded, so it matches the simulated world. The Ballistics `.nmo`
exporter is not needed, though Ballistics route files can be imported as reference lines (§12.3).

## 10. Game view inside the Studio

### 10.1 Sources

| Source | Platforms | Use |
|---|---|---|
| `bts-engine-render` (Ballanced engine, bgfx rasterizer: OpenGL, D3D11/12, Vulkan or Metal) | all | headless playback and scrubbing |
| retail Player.exe with BTStudioIO | Windows | retail playback and verification |

Neither source shows a window. The render engine draws to an off-screen target (a hidden SDL window if bgfx needs
one).

**Not yet shown to work (feasibility spike at the start of phase 2, or earlier):**

- `DumpToMemory` on the bgfx rasterizer;
- a render build with the x87-soft game math (BallanceMMO's CMake builds only the NULL-rasterizer headless variant);
- hidden or off-screen rendering on macOS and Linux.

If off-screen readback through CK fails, the fallback is to read bgfx's frame buffer directly (`bgfx::readTexture` or
`requestScreenShot`) inside the host. The retail game is started with `SW_HIDE`, as Ballrain does, and the mod hands focus back to the user's window.

### 10.2 Frame transport

The source reads back each rendered frame (`CKRenderContext::DumpToMemory` in a post-sprite render callback, after the
3D scene, the interface and sprites are drawn) into the shared-memory video ring. The core hands the newest frame to
the GUI, which uploads it to a GL texture and draws it with `ImGui::Image` in a dockable **Game View** window. A
1080p frame is about 8 MB, which is enough for display at 60 fps. Zero-copy GPU sharing (D3D11 shared handles,
IOSurface, dma-buf) is a later optimisation, not a phase goal. The picture size is a user setting (`view.size`), 4:3
only, the game's shape.

### 10.3 Exact and posed frames

- **Exact**: during playback the render engine simulates and renders every frame, so the picture is the game's own.
- **Posed**: while scrubbing, the render engine does not simulate. It loads the level once, then for frame k sets the
  ball, the moving bodies and the camera from the trace (§9.1) and renders. This is instant, but particles, score-ball
  follower animation and other script-driven effects are approximate. The view shows a "posed" badge.
- When scrubbing stops, the view asks for an exact frame. Without snapshots it is got by replaying to k with rendering
  off; with them the render engine restores its newest snapshot at or before k and plays from there
  (docs/snapshots.md 11). The exact picture then replaces the posed one.

### 10.4 Built and planned (2026-12-07)

Built (docs/engine.md 11, docs/core.md "Game view", docs/gui.md):

- The render engine's picture mode: the `render` flavour plays the record as an ordinary IPC run, the core paces it
  through `input_count`, and only the target frame is drawn and read back (the rasterizer's screenshot from a
  post-sprite callback, not `DumpToMemory`, render-spike 4.1) into a second shared block, `bts_view_header`.
- Exact frames as in 10.3: playback draws the frame the playhead asks for; a seek forward plays on with drawing off; a
  seek back replays from the load with drawing off (phase 1, no snapshots), on a booted spare engine.
- Posed previews while the exact frame is on its way: the engine that has gone past the target turns into a poser
  (a process that has posed cannot simulate again). Ball and camera only; moving bodies, the HUD and effects are the
  poser's own frame's, and the picture is labelled PREVIEW.
- The picture is checked: the render run's trace against the session's trace of the same version, every field
  (`camera_dir` too, since protocol 3 the same with and without drawing), marked when it differs. The render run
  gets the record's accuracy switches (LOAD), so a record with display-mode rows 5 is drawn from its own run.
- A target past the run's end (LevelFinish or GameOver) shows the run's last frame, and the status says so.
- 4:3 only (the game's shape), letterboxed.
- Windows D3D11 checked. Linux: tried once in WSL2 with WSLg (engine.md 11.4): the picture came through the GUI on
  X11, drawn by Mesa's CPU Vulkan; no Linux desktop with a GPU was tried. macOS untested.

Built later: snapshots for seeks back (docs/snapshots.md 11; with snapshots on, a seek back restores the render
engine's newest snapshot at or before the target). Planned: posing moving bodies (needs them in the trace, 9.1); retail
playback (11); the offscreen frame buffer read-back without a stall (render-spike 4.1); macOS (untested); a display
server-less Linux (render-spike 6.2).

## 11. Retail playback (BTStudioIO)

### 11.1 The mod

The mod targets the latest BML+ API (`BML/Mod.hpp`, `BML::Context`) and runs in the 2004 retail Player.exe with the
2002 physics DLL. It reimplements TASSupport legacy-mode playback:

- per frame, set the time-manager delta and write the raw key states into the `Keyboard` array;
- reset the physics clock one tick after start;
- apply the same `Ball_Explosion_*` edit.

It reads frames from the shared-memory input block (so edits ahead of the playhead apply live) and writes the trace and
event rings in the §9 schema, using the 2002 DLL offsets ported from BallrainIO. Video capture and the focus hand-back
also follow BallrainIO.

### 11.2 First gate

BML+ changed a lot after 0.3.12, and all of Ballrain's retail references were recorded on 0.3.12 with TASSupport. The
mod's first gate is therefore to replay the reference TAS set and reach the same LevelFinish frame, SR and trajectory
as those references, before any other retail feature is built on it.

### 11.3 Restarting after an edit behind the playhead

The retail game has no snapshot. Phase 3 relaunches Player.exe (about 3 s by Ballrain's numbers) and fast-forwards to
the edit point with rendering skipped and the frame rate unlocked. The mod does its own render skip; it does not rely
on TASSupport. Ballrain measured prefix replay in the retail game at about 12 000 frames/s; the Studio measures its
own figure. Reloading the level inside one process needs the script-state restore that
BallrainIO does for `LOADS > 1`; that is a later step.

Game copies are prepared by the user. The Studio only reads a copy's `Bin`, `BuildingBlocks` and `ModLoader`
directories and installs its mod there after asking.

## 12. Analysis

### 12.1 Derived channels

All channels are computed from the trace in the core and cached per trace version: speed (3D and horizontal),
longitudinal and lateral acceleration in g (relative to the velocity direction), vertical speed, height above the
terrain, heading, distance travelled, airborne or contact state, contact pressure, camera quarter, key state, ball type,
and sector.

### 12.2 Route colour coding

The map colours each route by one channel: speed, time delta to the reference, acceleration, contact state (ground,
rail, air), key state, ball type, sector or PSI phase. The palette and range come from the project's colour rules, and
the legend is always shown.

### 12.3 Comparison

- **Alignment by distance**: the reference route is the polyline of the reference record's ball positions. Each frame
  of another record is projected onto it with a windowed nearest-segment search that only moves forward (it never jumps
  back across a loop), which gives the arc length s. Where the two routes diverge (a shortcut), the projection is
  flagged and the time delta is shown only at shared checkpoints until the routes meet again.
- **Metrics**: time delta Δt(s) = t_B(s) − t_A(s) (the racing "delta bar"), lateral offset from the reference line,
  speed difference at the same s, distance between the balls at the same game time, and split times at each sector
  start (checkpoint events), at markers and at the finish (SR and HS).
- **Charts** (ImPlot):
  - Δt over distance;
  - speed of both records over distance;
  - lateral offset;
  - a split table with gain and loss per sector, with the best sector times across loaded records highlighted;
  - on the map, both routes, with the compared record coloured by Δt.
- **Reference lines** can also come from Ballrain benchmark reference lines or from Ballistics route files (`L01.npz`)
  for distance alignment, even when they have no time data.

## 13. GUI

ImGui docking. Every panel is a dockable window, and layouts are saved per user.

| Window | Content |
|---|---|
| Timeline | key tracks, rate track, markers, event lane, playhead, zoom and scroll, selection, clip drag (overwrite or ripple), context menu |
| Frame Inspector | the selected frame: delta, keys (editable), all trace fields |
| Game View | the embedded picture (§10), with source choice, a posed/exact badge and the playback controls |
| Map | top-down level: floors shaded by height, rails, objects (score balls, extra lives, trafos, checkpoints, mechanisms, death zones), routes with colour coding, the ball and the camera direction at the playhead, markers and map marks (click to add), hover for the frame |
| Dashboard | VBOX-style gauges: speed, g-circle, heading, height, SR timer, HS, points, lives, ball type, sector and split, keys pressed, contact state and pressure, rate and PSI phase, frame and game time |
| Compare | record pickers and the §12.3 charts and split table |
| Records | records in the project, their backend, status, SR and HS, and colour |
| Settings | the global settings below |
| Log | core and engine messages |

**Global settings**:

- **project settings**: backend (x87-soft, or 2002 on Windows); default rate for new frames (66, 132, 264, 396, 528, or
  custom); playback speed (0.25x to unlimited, as a multiple of game time); the Game View's display rate; ball order;
  colour rules.
  In a TAS the game renders once per frame, so there is no render frame rate separate from the TAS rate. "Frame rate"
  in the settings is the display rate of the Game View: at most this many pictures per second of wall time are shown,
  and the rest are skipped;
- **user settings**: game root per backend, engine pool size, UI language (English or Chinese), key bindings, the
  render engine, and the Game View's picture size (4:3 only, 640x480 to 1440x1080, the game's shape).

Game version: the supported game is the 2004 retail Player.exe with its 2002 physics DLL and the original 13 levels.
The game root is checked without starting an engine (`core.md` "The game folder check"): the files the engine opens
under it, required when the engine refuses to load or every run differs without them; for the 2002 backend also
`physics_RT.dll` and the retail `VxMath.dll` by sha256, which the engine itself refuses otherwise; and the level files
by md5 against BallanceMMO's table of the original levels, reported but not required, since a changed or missing level
file affects only that level's runs. A probe loads one level to prove a configuration. The engines ship beside the
core library and are found without a setting (`core.md` "Engine resolution"); the GUI leads a new user through the
game folder while the x87-soft backend cannot run. Custom maps are out of scope (§15).

## 14. CLI and skills

`btstudio` has two forms. One-shot commands exit with a status code. `btstudio repl` keeps a session alive, with its
engines, cache and undo history, and reads one command per line. Every command takes `--json`. JSON output is one
object per command, with `ok`, `result` and `error`.

```
btstudio info <file.tas>                             frames, rates, keys summary, length in game time
btstudio sim <file.tas> --level N [--backend x87soft|phys2002] [--game-root DIR]
                                                     run once; print SR, HS (headless), finish frame, TraceHash
btstudio trace <file.tas> --level N --fields ball.pos,speed,... [--from A --to B] [--every K] [--csv OUT]
btstudio events <file.tas> --level N
btstudio edit <file.tas> --set-keys A:B up=1,shift=0 | --insert A:COUNT | --delete A:B | --rate A:B 264 [--keep-time]
              [-o out.tas]
btstudio compare <a.tas> <b.tas> --level N [--splits] [--delta-curve OUT.csv]
btstudio map <file.tas> --level N --png OUT [--colour speed]
btstudio render <file.tas> --level N --frame K --png OUT [--exact]
btstudio retail play <file.tas> --level N --copy DIR [--verify]
btstudio project <cmd> ...                           project-file operations (markers, records, settings)
btstudio check [--backend B] [--probe]               engines, game folders and a test load; exit 0 when x87-soft runs
```

In the REPL, `open`, `sim`, `seek`, `edit`, `undo`, `compare` and `wait` act on the open project. This is the mode
agents use for iterative searches.

`skills/` holds one directory per task, each with a `SKILL.md`: `sim-and-inspect`, `edit-and-resim`, `compare-records`,
`render-frames`, `retail-verify`, `build-engine`. Each one states the commands, the JSON fields, how to judge success,
and the rules (say "headless HS"; never kill processes by name; nothing private in committed files).

## 15. Build, platforms and dependencies

| Part | Windows | macOS | Linux |
|---|---|---|---|
| GUI, CLI, core | x64 (MSVC) | arm64 / x64 (Apple clang) | x64 (gcc / clang) |
| bts-engine, bts-engine-render (x87-soft) | x64 | arm64 / x64 | x64 |
| bts-engine-x86 (2002 DLL) | x86 | — | — |
| BTStudioIO, retail playback | x86 | — | — |

- C++20, CMake with presets, Ninja. Third-party code as submodules in `third_party/`: imgui (docking), implot, SDL3,
  miniz (zlib streams), yyjson, zstd (from the BallanceMMO tree), doctest.
- The engine builds copy the pinned BallanceMMO tree, apply `engine/patches/` and build with the BallanceMMO
  toolchain requirements (vcpkg is needed on Windows only for the parts the sim build uses). Ballrain's build notes
  (`headless/README.md`, `build_win.ps1`, `build_mac.sh`) are the starting point.
- Build outputs carry the BallanceMMO commit and a patch hash in their version string. The HELLO message reports it,
  and caches are keyed by it.

## 16. Testing

- **Offline unit tests** (no game, no engine): `.tas` round trips and corrupt-file rejection; every edit operation
  and its undo; rate resampling; the run-length key model; trace columns; channel derivation; the distance alignment on
  synthetic routes (loops, shortcuts); JSON output of every CLI command.
- **Engine tests** (need a built engine and a game copy, via `BTS_GAME_ROOT`): the §8.6 gate, the trace-versus-cache
  check of §8.3, streaming and cancellation under rapid edits, crash recovery.
- **Retail tests** (Windows, need a prepared copy): the §11.2 gate.
- **GUI**: a smoke test that opens a project, runs a simulation and saves a screenshot of every window.

## 17. Phases

| Phase | Deliverables | Done when |
|---|---|---|
| 1. Core, CLI, headless | repository skeleton; `.tas` I/O; edit model with undo; BallanceMMO submodule and patches; `bts-engine` (x87-soft) and `bts-engine-x86` (2002 DLL, Windows); process protocol; scheduler with replay from 0; trace and level export; CLI `info / sim / trace / events / edit / compare / map`; skills `sim-and-inspect`, `edit-and-resim`, `compare-records`; an early spike on the §10.1 render questions | the reference gate passes on both backends (level 9 was to be excepted on 2002; it is not, see 19); a full level simulates in measured time; the edit, resim and compare loop works from the CLI |
| 2. GUI, game view, snapshots | ImGui shell and every §13 window; `bts-engine-render` with posed and exact frames; render-build gate; ImPlot comparison; x87-soft snapshots with their gate (§8.5) | the render build matches the NULL build on every reference record; snapshot runs match straight runs; scrubbing and editing feel instant on a full level |
| 3. Retail | BTStudioIO on the latest BML+; retail playback, live edits ahead of the playhead, relaunch and fast-forward for edits behind it; retail game view | the §11.2 gate passes |

## 18. Risks and open questions

- **Rendering and physics**: if bgfx or the GPU driver changed the FPU control word, the 2002 backend (hardware x87)
  could diverge. x87-soft is software arithmetic and does not depend on it. The render gate covers both.
- **Speed**: the one-second figure is an estimate from other machines. If engine launch dominates, phase 1 keeps
  booted processes at the main menu.
- **The latest BML+** may time frames differently from 0.3.12; the §11.2 gate decides.
- **Hooks against plain `--tas`**: in Ballrain, agent mode (event hooks and field readers) left SimTool `--tas` by 1 ulp
  on SR09 at frame 12284, on both backends, for an unknown reason. The Studio host adds the same kind of hooks, so the
  §8.6 host-against-SimTool check covers every record, SR09 included. If a divergence appears, `--tas` is the
  reference and the host is wrong.
- **Game copies and reference data**: Ballrain's game copies are in use by its training and are read-only here. The
  Studio needs its own game copy (under this repository's `runtime/` or a user path) and the reference records
  (§8.6).
- **The 2002 backend crashes on level 9** (HS09 and SR09 in Ballrain, inside a Physicalize; not explained) —
  **resolved in phase 1**: the cause is Physicalize's 12-byte legacy local read into an int, and an image patch plus
  `0005-physicalize-legacy-local.diff` bound the read; both level 9 records run to their end (`docs/engine.md` 8.5).
  `docs/core.md` and the core's error message still say "a known crash" (stale there).
- **Ball-ball contact order** follows heap addresses in retail, so it varies per process: a retail run of level 1 can
  differ from the headless run when prop balls touch. The per-record `ball_order` setting and its labels make this
  visible; it is not hidden.
- **Ballrain code** (the 2002 loader and offsets, the field readers, the capture code) is ported into this repository
  with its source file and commit noted in a comment (default taken 2026-12-07; a shared submodule was the other
  option).
- **Local data** (default taken 2026-12-07): the engine is tested against a copy of the retail game and the reference
  records with their retail traces, both under `runtime/` (not in git; `BTS_GAME_ROOT`, `BTS_REFERENCE_DIR`). Retail
  playback (phase 3) will need a game copy of its own that the Studio may install its mod into.
- **Custom maps** are out of scope for now. Open question: are they wanted later?
- **Public repository**: commits must not contain machine paths, host names, user names, keys, tokens or player data.
  These stay under `runtime/`, which git ignores.

## 19. Phase 1 against this design

Status as of 2026-12-07, from `docs/engine.md`, `core.md`, `cli.md` and `gui.md`. "Built": works as designed.
"Partial": built with a stated difference. "Not built": phase 1 does not have it. "Phase 2" and "phase 3": deferred
by section 17.

**Accuracy quirks.** Built: the engine's accuracy patches and LOAD flags are switches per record (`docs/engine.md`
10, `core.md` "Quirks"), set from the CLI's `--<quirk>` options or the GUI's Accuracy window; each change is an
undoable edit. This document only points there.

### 19.1 The engine host (8.1)

| Item | State | Pointer |
|---|---|---|
| Boot of 400 ticks, TASSupport legacy edit, load, 34 hidden ticks, per-frame delta and keys, clock reset after frame 0, seed and `rand()` rules | built, reusing SimTool's own defaults and arguments | engine.md 2.1, 2.2 |
| Ball-ball contact order | partial: `ckid` only; other values are refused at LOAD | engine.md 7 |
| `bts-engine` x87-soft (x64) | built (`build_engine.py --flavour x64soft`) | engine.md 1 |
| `bts-engine-x86` with the 2002 DLL | built as flavour `x86p2002` (Windows x86), ported from Ballrain `fc40c8e`; level 9 works | engine.md 8 |
| Trace writer (CK and IVP fields, pressure, contact normals) | built, with the field differences listed in 19.3 | engine.md 3 |
| Level export | built, with the limits in 19.3 | engine.md 4 |
| `bts-engine-render` (bgfx, off-screen target, read-back) | built as the `render` flavour's picture mode: an ordinary IPC run paced by the core, drawn into a hidden SDL window only at the target frame and read back into the view block; posing for previews. The spike's options stay for diagnostics | engine.md 11; render-spike.md |
| Display-mode and CK-id determinism | built (not in the original design): patches 0003, 0004 | engine.md 9 |

### 19.2 The process protocol (8.2)

| Item | State | Pointer |
|---|---|---|
| Control channel, length-prefixed messages | built: named pipe on Windows, Unix socket elsewhere (the POSIX paths compile but have not been run). The message set is HELLO, LOADED, LEVEL, DONE, LOG from the engine and LOAD, RUN, CANCEL, BYE to it | engine.md 2.3, proto/bts_proto.h |
| STATUS, SEEK_POSE, RENDER | changed: no messages; the view block carries the frame to draw (`target`) and the pose requests (`mode`, `pose_record`, `pose_seq`). STATUS: not in `bts_proto.h`, no reason given | proto/bts_proto.h; engine.md 11 |
| Shared block: input frames with a generation counter per 4096-frame page | built (seqlock, edits ahead of the playhead) | core.md "Edits ahead of the playhead" |
| Trace ring, event ring | partial: a fixed-capacity trace area and event area with counters, not rings; capacity is the record plus 16384 frames of headroom (at least 65536) | core.md "Engine processes" |
| Video ring | changed: the view block's two picture slots under a seqlock; only the frames asked for are drawn | engine.md 11.1 |
| LEVEL follows LOADED | changed: the level is complete only some frames into the run, so LEVEL comes during the first RUN, before frame 0's record, and LOADED carries `level_bytes` 0 (protocol 3 makes this the rule) | engine.md 2.3, proto/README.md |
| Stalled engine killed by PID, partial trace kept and marked | built (20 s default stall timeout; BYE then kill after 3 s) | core.md "Engine processes" |

### 19.3 Determinism and verification (8.6)

| Item | State | Pointer |
|---|---|---|
| TraceHash | built, over the int64 frame and the ball matrix, not Ballrain's HASH, so Ballrain's published values cannot be compared (8.6) | engine.md 3 |
| Primary gate: trajectory equals retail, LevelFinish and SR equal retail | built (GATE R, B: 32 of 32 judged records), on both backends | engine.md 5, 5.1, 8.4 |
| Host against SimTool | built (GATE A, 37 of 37, with a plain SimTool build). The 1 ulp difference of Ballrain's agent mode on SR09 was not seen | engine.md 5, 5.1 |
| Render build against the NULL build | built: byte-equal on 37 of 37 records (no window) and on the 6 window records (drawing, `--lookat-only`), `camera_dir` included since protocol 3; scripted by the spike's `render_gate.py`, not part of the product gate | render-spike.md 3; engine.md 9.3 |
| 2002 build | built; level 9 is not excepted (fixed). Ball-ball contact order follows CK ids, not heap addresses, so a retail run can differ when prop balls touch | engine.md 8.4, 8.5 |
| Not-judged records | 5 of 37 are reported only (their retail playback environments differ); the other 32 are judged | engine.md 5 |
| Final HS | built: headless HS with the small score balls in flight, equal to the game's on the 32 finished reference records; labelled headless HS | cli.md; core.md |

### 19.4 Game state (9, 9.1, 9.2)

| Item | State | Pointer |
|---|---|---|
| Time, ball (type, CK matrix, IVP pose, velocity, angular velocity), contacts (up to 4, kind, normal, point, pressure, gap), airborne flag, keys, sector, Points, Lives, LifeBonus | built | engine.md 3 |
| Ball delta velocity | not built | |
| Camera: yaw, position, direction | partial: `Cam_OrientRef` yaw (radians), the in-game camera's position, and `camera_dir`, the direction from the camera to its target (the same with and without drawing); no target position. `camera_quarter` is a derived channel | engine.md 3; core.md "Derived channels" |
| Score: current HS and checkpoints lit | partial: HS is derived in the core from Points, Lives, LifeBonus and the small score balls in flight (`followers`), with the score box glow (`hs_glow`); no checkpoint-lit field (sector only) | core.md "Derived channels" |
| Sparse moving bodies | not built (phase 2, for posed frames and the map) | render-spike.md 9, items 10-11 |
| Events: checkpoint, death, respawn, ball change, ExtraPoint, extra life, CamNav and BallNav, pause, LevelFinish, GameOver, SR start, level start | built | engine.md 3.1 |
| Events: Physicalize and release | not built | |
| Events: engine warnings | built as LOG lines (`BTS_MSG_LOG`, the host's and engine's log reach the core), not as events | proto/bts_proto.h |
| Level data (9.3): floor, rail, stopper and death-zone meshes, placed objects and sector membership | partial: meshes and objects are exported; sector is known only for objects that come from the PH, checkpoint and reset-point arrays (death zones, player balls and meshes have sector 0); rails are exported as meshes, not polylines, and no terrain-height or separate physics-triangle list is described in engine.md 4 (assumption: not exported) | engine.md 4 |
| Trace cache files (6.3) | not built: no cache directory setting, nothing is written | core.md "Not done yet" |

### 19.5 GUI (13) and phases 2 and 3 (17)

| Item | State | Pointer |
|---|---|---|
| Timeline, Frame Inspector, Map, Dashboard, Compare, Records, Settings, Log | built (Timeline's snap is one toggle; some Compare and Map details listed there) | gui.md; gui.md "Not done yet" |
| Game View | built: the render engine's exact picture at the playhead, posed previews while it replays, 4:3, checked against the trace; no retail source | gui.md; core.md "Game view" |
| Compare: align by game time, reference lines imported from a file | not built | gui.md "Not done yet" |
| Snapshots (8.5) | built, on by default: after an edit a run continues from the newest snapshot at or before it, and the Game View seeks back by restoring; gated on the product's engines | snapshots.md; core.md "Scheduler", "Game view"; cli.md; gui.md "Snapshots" |
| Posed and exact frames, render-build gate in the product (10) | partial: exact frames and posed previews are built (ball and camera only: moving bodies are not in the trace, so a preview's bodies are another frame's); a seek back replays from the load, or with snapshots on restores the render engine; the product check is the view's comparison of the render run with the session's trace | design 10.4; engine.md 11 |
| Retail playback and BTStudioIO (11) | phase 3, not started (`btstudio retail` is a stub) | cli.md |
| CLI `info`, `sim`, `trace`, `events`, `edit`, `compare`, `map`, `project`, `channels`, `quirks`, `settings`, `check`, `repl` | built; `render` and `retail` print "not available yet" | cli.md |
| Skills `sim-and-inspect`, `edit-and-resim`, `compare-records` | built | `skills/` |
| Game root check by the hashes of `physics_RT.dll` and the level files (13) | built: `bts_game_check` lists the files the engine opens (from its code and a file-removal experiment), with the sha256 of the 2002 `physics_RT.dll` and `VxMath.dll` (required for phys2002; the engine and the core's HELLO check still refuse them too) and the md5 of the 13 level files (reported, not required); `bts_backend_ready` and `btstudio check` use it | core.md "The game folder check"; cli.md "check" |
| Bundled engines (not in the original design) | built: one engine rule (option, setting, `engine/<flavour>/` beside the core library) for sessions, the Game View and the probe; the probe (HELLO, LOAD, LOADED, BYE) proves a configuration | core.md "Engine resolution", "The probe" |
