# The engine host (x64 x87-soft, and x86 with the 2002 physics_RT.dll)

The Studio's engine is BallanceMMO's headless SimTool (at the commit `third_party/reCK2` pins) plus a host that
plays one level per process with SimTool `--tas`'s frame scheme and writes one `bts_trace_record` per input frame,
the events and the level blob of `proto/bts_proto.h` (design sections 8.1, 8.2, 8.6, 9). Sections 1-7 describe the
host on the x64 x87-soft build; section 8 the Windows x86 build `x86p2002`, which runs the same host on the original
2002 `physics_RT.dll` (or, with an option, on the source physics).

## 1. Build

```sh
source runtime/notes/build_env.sh                       # local paths, not in git
python engine/build/fetch_sources.py                     # the pinned sources, into third_party/engine
python engine/build/build_engine.py --flavour x64soft    # about 10 minutes from scratch
python engine/build/build_engine.py --flavour x64soft --reuse-src   # after editing engine/host only (73 s here)
python engine/build/build_engine.py --flavour x64soft --plain       # SimTool as pinned: the reference
python engine/build/build_engine.py --flavour x86p2002   # Windows x86 with the 2002 DLL (section 8)
```

**Versions.** The submodule `third_party/reCK2` is the engine's one pin. Its `sdk/inputs.txt` names the commit of
BallanceMMO and of every library, and `sdk/patches/order.txt` the patches reCK2 adds to them; nothing in this
repository repeats either. The table also names a commit of this repository, for the player reCK2 builds itself: the
recipe here does not read that line and takes the working tree. x64soft and render run the scripts with reCK2, which is
compiled from the submodule. x86p2002 has CK2's own script classes: it takes the versions, and of the patches those
that every engine has. `--plain` takes the versions only.

The script exports the pinned commits with `git archive` out of the clones in `third_party/engine` into
`runtime/engine/<flavour>/src`, applies `engine/patches/common/*.diff`, reCK2's and `engine/patches/<flavour>/*.diff`,
copies `engine/host/*`, `engine/host/<flavour>/*` and `proto/bts_proto.h` into `BallanceMMOServer/sim/`, and builds
`BallanceMMOSimTool` with the sim-only x87 SOFT recipe. `--reuse-src` copies the host files again but does not
re-apply the patches; it is refused (exit 5) when the patches differ from those `OUT/src` was made with
(`OUT/src_patches.txt`), so the build id never names patches the binary does not contain. A failing `vcvarsall`
ends the script with `VCVARS-FAILED` (exit 4). Output: `runtime/engine/x64soft/build/BallanceMMOServer/BallanceMMOSimTool.exe`.

**Build id.** `bts-<flavour>[-plain]-<BallanceMMO commit, 8 hex>-<hash, 8 hex>` is compiled in, reported by HELLO and
written to `OUT/BUILD_ID`. The hash covers the script's `RECIPE_VERSION`, the commits of SDL, of every pinned input and (x64soft, render) of reCK2, the patches,
the host files and `proto/bts_proto.h`, and on macOS also `engine/patches/sdl-macos/` (below). It does not cover the
compiler and its version, the vcpkg packages, the environment or the platform, and it does not see uncommitted changes
inside `third_party/SDL`: the same tree gives the same id on Windows and Linux. The BallanceMMO commit stays the third field because `core/src/view.cpp`
`commit_of()` reads it there; the recipe and SDL went into the last field. Ids made before recipe 2 (for example
`bts-x64soft-ba5ba279-1105411b`) hashed the patches and host files only.

**No machine path in the engine (recipe 2).** SDL is compiled in place from `third_party/SDL`
(`FETCHCONTENT_SOURCE_DIR_BMMO_SDL3`), not exported, so three folders hold sources: `OUT/src`, `OUT/build` and
`third_party/`. The script passes, through `CMAKE_C_FLAGS_INIT`, `CMAKE_CXX_FLAGS_INIT` and
`CMAKE_EXE_LINKER_FLAGS_INIT` (which CMake puts in front of its own defaults, so `/DWIN32 /D_WINDOWS /GR /EHsc` stay):

- MSVC: `/d1trimfile:<OUT>\src\ /d1trimfile:<OUT>\build\ /d1trimfile:<REPO>\third_party\` on C and C++, so a
  `__FILE__` becomes `submodule\Ballanced\...` or `SDL\src\...`, and `/PDBALTPATH:%_PDB%` on the link, so the exe
  names its `.pdb` by file name only. In `OUT/build_steps.bat` the arguments are quoted by the C runtime's rules and
  `%` is written `%%`.
- GCC and Clang: `-ffile-prefix-map=<REPO>=. -ffile-prefix-map=<OUT>=.` (the last matching map wins, so `OUT` inside the
  repository is mapped by its own entry) and `-DCMAKE_SKIP_RPATH=ON`: the pinned recipe sets the RUNPATH
  `:$ORIGIN:lib:../lib`, whose empty first entry makes the loader search the working directory first.
- Linux: also `-static-libstdc++ -static-libgcc`, so the engine needs glibc only.
- macOS: the prefix maps also in `CMAKE_<C|CXX>_FLAGS_<CONFIG>_INIT`, because bgfx's CMake replaces `CMAKE_CXX_FLAGS`
  with `-ObjC++` on Apple (the render flavour's Metal renderer would otherwise keep its `__FILE__`s), and
  `CMAKE_OSX_DEPLOYMENT_TARGET` 13.3, the programs' own oldest macOS (otherwise the build machine's version).
  These flags exist only on macOS and came with its first engine, so they did not raise `RECIPE_VERSION`.

macOS: SDL 3.2 cannot link without video there (its dummy tray leaves macOS to the Cocoa tray, which SDL compiles only
with video), so on macOS the script exports `third_party/SDL` into `OUT/sdl`, applies `engine/patches/sdl-macos/*.diff`
(the dummy tray stands in when Cocoa video is off) and builds that copy. The macOS id therefore differs from the
Windows and Linux id of the same tree. It needs the Xcode command line tools, CMake 3.24 or newer, Ninja and
Python 3.9 or newer (macOS's own Python 3.9 has no tarfile `data` filter; the script uses it where there is one).

Basis, x64soft on Windows (2026-12-08, `runtime/engine/final3/x64soft`, 173 s at `--jobs 8`): the engine holds no
path of the repository (the final2 build held 4: the `.pdb` path, an IVP `__FILE__` and two SDL `__FILE__`s); its
RSDS record names `BallanceMMOSimTool.pdb`; every per-edge FLAGS, DEFINES, INCLUDES and LINK_FLAGS value of
`build.ninja` (11 340 values) equals final2's once the three trims and `/PDBALTPATH` are removed, and all 1 582 FLAGS
lines carry the trims; `btstudio sim --json` gives final2's trace hash, finish frame and SR on 8 reference records.
The render (186 s) and x86p2002 (192 s) engines were built the same way and hold no repository path either. All
three recipe-2 engines (`bts-x64soft-ba5ba279-d52a3ee4`, `bts-render-ba5ba279-037907d3`,
`bts-x86p2002-ba5ba279-7af79aa6`) then passed the gates of section 5 (all but `drive_host.py`, which could not run,
5.1) and the checks of 11.4, and compute byte for byte what the final2 engines compute (section 5.1). On Linux the same recipe was built and run end to end in the container
(docs/packaging.md "Linux").

Flags given as `*_FLAGS_INIT` are read only at the first configure of a build directory. `OUT/recipe.txt` records the
recipe `OUT/build` was configured with; a run whose recipe differs, or an `OUT/build` without the stamp (made before
recipe 2), is refused with `RECIPE-CHANGED` (exit 6): delete `OUT/build` or choose another `--out`. Raise
`RECIPE_VERSION` whenever these flags change.

Linux needs GCC 13 or newer (GCC 11 refuses BallanceMMO's `-fexcess-precision=standard` for C++) and CMake 3.24 or
newer, and no `BTS_*` variable; the engine needs no package beyond the programs' (scripts/linux/Dockerfile).

`git apply` runs with `GIT_CEILING_DIRECTORIES` set: the output directory sits inside this repository, and without
the ceiling git finds this repository and silently skips every path of the patch.

`engine/patches/common/0001-studio-host-entry.diff`: a `--studio-host`
entry in `sim_tool.cpp`'s `main` that runs SimTool's own `parse()` on the arguments (so `--root`, `--level`,
`--boot-ticks`, `--tas` and every `--tas-*` flag keep SimTool's meaning and defaults) and hands them, with SimTool's
`apply_tas_legacy_edit`, to the host; and the CMake line adding the host sources to `BallanceMMOSim`.

TT Extra (the score ball and its six small balls, `TT_Gravity_RT/Behaviors/Extra.cpp`) computes as the 2002
`TT_Gravity_RT.dll` does, on the x87 model like the other `VX_X87_GAME` routines, with the 2002
`Vx3DMatrixFromRotation` in `VxMathX87Game.cpp` (section 7). This was common patch `0002` until 2026-12-24 and is in the
pinned tree since `63b47785`; the number is not used again.

`engine/patches/common/0003-null-display-modes.diff` and `0004-default-mat-at-load.diff` keep the game's CK ids
independent of what is linked into the engine and of whether it draws (section 9): `TT List ScreenModes` lists the
NULL rasterizer's display modes whatever driver it is asked for, and the render manager's "Default Mat" is made when
the composition is loaded.

`engine/patches/common/0005-physicalize-legacy-local.diff`: the source physics' Physicalize reads at most an int's
bytes of its local 2, which the paper ball's block on every level holds as a 12-byte vector (sections 8.5, 9.5).

`engine/patches/common/0006-studio-quirk-switches.diff` makes TT Extra's x87 form (once `0002`), `0003` and `0004` switchable per run (section
10). BallanceMMO's `engine_options` has `screen_mode_rows`, `extra_x87` and `default_mat_at_load`. `create()` (patch `0004`) puts the first two
on the context's TT Interface Manager (`TTStudioSwitches`), where both `TT List ScreenModes` copies and TT Extra read
them, and `finish_load` makes the Default Mat only when the third is on. The compiled code of the three patches stays.

`engine/patches/common/0007-crash-dump-dir.diff`: the crash reporter's minidump goes to a directory the host sets
(`set_crash_dump_dir`) instead of the working directory, which is `GAME/Bin` once the engine has loaded. The host sets
the batch output directory, or in IPC mode the working directory the core starts it in (the core's scratch
directory), before anything else; the game copy is never written.

`engine/patches/common/0008-tassupport-menu-exit.diff`: `headless_engine::load_level` loads the level as the retail
player does (TASSupport, BallrainIO, the Studio's mod), not with the "Load Level" message alone: it also sends
"Menu_Load" to `All_Sound`, hides `M_BlackScreen` and activates Menu_Main's "Exit" block, which closes the main menu
(section 2.4). It is a common patch because it changes the game's script state in every flavour; the gates showed
no change of the trace, the events or the level (5.1).

`engine/patches/common/0009-studio-savestate-access.diff` gives the snapshot code (`docs/snapshots.md`) access to
the run-time state it copies: `friend` declarations in the CK2 and render classes and in TT_Toolbox's time manager,
whose members are protected, functions beside the particle emitters and the Calculator that save and restore them, and
two members of CK2's object manager that put an object back at its number. It changes no behavior. BallanceMMO has the
state of the null input and sound managers, the friend for the tick count and the forced `studio_rand.h`, which sends
every `rand()` of the game's libraries to a per-engine generator equal to the UCRT's.

`engine/patches/common/0010-studio-snapshot-portable.diff` is what a snapshot needs to be read by another engine
process (`docs/snapshots.md`, "The store"): a `friend` in `CKMessage`, so a restore makes a frame's messages again from
their fields, and the Calculator's node export, which writes a float node's float and no longer the other bytes of its
union (they were whatever the memory held, so two processes exported different bytes for one expression). Neither
changes what the game computes.

`engine/patches/common/0012-utf8-code-page.diff` adds `engine/host/studio_utf8.manifest` to the SimTool executable
on MSVC: the engine process's code page is UTF-8 (`activeCodePage`, Windows 10 1903 and later). The engine reads its
arguments as narrow strings and the game's code (the path manager, the level and data loads, the 2002 DLL's load)
opens files through narrow strings, so before this a game folder whose name the system's code page cannot hold (a
Chinese folder on a Western system, a Korean one on a Chinese system) reached the engine as question marks: "game root
does not contain base.cmo", and for the 2002 physics "sha256 none". The core always passed the path whole (UTF-16 on
the command line). With the manifest the narrow strings are UTF-8 and such a path works (`native_to_utf8`, which reads
the path arguments, converts from that code page). Other platforms are unchanged (their paths are UTF-8 already).

The impact system's push limit (section 7) was patch `0011` from 2026-12-16 until the same day's move into the
pinned tree: source-physics `bmmo-x87-soft` 96f294d (CKBuildingBlocks 15ffead, Ballanced 899db89, BallanceMMO
x87-soft `275831ae`). There the source physics' impact system ends as the 2002 physics_RT.dll's does (RVA
0x243FD-0x2442B): it stops after its 5001st push, not its 5000th, and deletes the mindist whose impact started it,
which the reconstruction kept.

The pin moved once more, to BallanceMMO x87-soft `2ef2a9cc` (source-physics `bmmo-x87-soft` 2f33d87, CKBuildingBlocks
a4609d4, Ballanced 5b22bd9): three compares of the x87 physics and two of TT Extra's plain form now send a NaN the way
the 2002 DLLs do; every ordered compare decides as before. The builds listed in the build records below are from
`275831ae`; no product engine was built from this pin.

The pin moved to BallanceMMO x87-soft `63b47785` on 2026-12-24 (source-physics `bmmo-x87-soft` 6aaf7d7, VxMath
`bmmo-x87-soft` 5cfd380, CKBuildingBlocks b7c20ab, Ballanced 52f56ec). The x87 arithmetic of the physics and of VxMath
comes from libx87 (`VxMath/deps/libx87`; one copy is built for both), and on 64-bit targets the physics computes in
hardware double where a certificate shows that the stored result is the x87 model's, and in the model otherwise. No
result changes. This was the last pin of BallanceMMO alone. Since then `third_party/reCK2` names the versions
(recipe 3). The CMake cache variable `IVP_X87_CERTIFICATES=CHECK` builds an engine that computes both and stops at a
difference; `OFF` builds the model only.

Host sources (`engine/host/`): `studio_host.h` (arguments, entry, IPC functions), `studio_host.cpp` (the run, the
readers, the level blob, batch and IPC modes), `studio_ipc.cpp` (named pipe or Unix socket, shared block mapping),
`studio_saves.h/.cpp` (the snapshots held in memory through reCK2's service: when one is taken and which one goes),
`studio_snapshot.h/.cpp` and `studio_ck_state.h/.cpp` (the older snapshot system, for comparison, and the gate's
witness), `studio_rand.h/.cpp` and
`studio_rand_state.h` (the `rand` redirect). The snapshot files are compiled out of x86p2002.

The snapshot protocol (`proto/bts_snapshot.h`, `docs/snapshots.md` 9) is in every flavour's hash: `build_engine.py`
copies the header beside `bts_proto.h` into the build. The gated engines with it are those of section 5.1.

## 2. Running the host

```sh
ENGINE=runtime/engine/x64soft/build/BallanceMMOServer/BallanceMMOSimTool.exe
python engine/tools/tas_raw.py RECORD.tas RECORD.raw
$ENGINE --studio-host --batch --tas RECORD.raw --level N --root GAME --out DIR [--trace-text FILE] [--stop-at-gameover]
$ENGINE --studio-host --pipe NAME --shm NAME --root GAME
```

`--studio-host` must be the first argument. `--physics source|2002` chooses the physics (section 8.2; the x64 build
has only `source`). Any other argument is SimTool's (`--boot-ticks`, `--tas-offset`, `--tas-reset-frame`, `--tas-movement-check`,
`--tas-seed`, `--tas-no-legacy`, `--tas-reset-precision`, `--tas-orig-random`). The host's own `--screen-modes N`,
`--no-extra-x87` and `--no-default-mat` set the other accuracy switches (section 10). The engine changes its working
directory to `GAME/Bin`; the host makes its own output paths absolute first. It exits with `_Exit` after the run
(one level per process, no engine teardown). Logs go to stderr.

### 2.1 The frame scheme (run_tas, verbatim)

`set_random_patch`, the boot ticks (400), the legacy edit (`Ball_Explosion_*`'s first `Set Position`), no x87
precision reset at the load, `load_level` (with the main menu closed as retail does, 2.4; run_tas sends only
"Load Level"), the hidden offset ticks (34), the keyboard codes from the `Keyboard`
array, then per frame: before frame `reset_frame` (1) the physics clock reset (IVP time 0, next PSI 1/66 s,
`next_movement_check` 4, `ivp_srand(3560118427)`, the manager's delta), the frame's delta into the time manager,
the 9 keys into the keyboard state, one tick; after the tick `All_Gameplay->SetAsWaitingForMessages()` as run_tas
calls it. The host adds only reads, plus `srand(1)` after the engine is created (CKStartUp seeds `rand()` with
`time()`; the ball does not depend on it, the decorations do; design 8.1 step 6). It checks that the physics
environment has the product's CK-id ball-pair key; `ball_order` other than `ckid` is refused (not implemented).

### 2.2 Batch mode

Plays the whole raw file with `BTS_RUN_STOP_AT_FINISH` (plus `BTS_RUN_STOP_AT_GAMEOVER` with `--stop-at-gameover`)
and writes into `--out DIR`:

| File | Content |
|---|---|
| `trace.bin` | a 32-byte header, then `count` records of `sizeof(bts_trace_record)` (392) bytes, record i = frame i |
| `events.bin` | the event records exactly as in the shared block's event area (`bts_event` + text, 8-byte aligned) |
| `level.bin` | the level blob (the `BTS_MSG_LEVEL` payload); empty if the level never completed |
| `done.json` | the `bts_msg_done` fields (`trace_hash` as 16 hex digits), plus `sr_at_finish`, `sr_tail_frames`, `boot_seconds`, `run_seconds`, `frames_per_second`, `physics`, `physics_sha256`, `quirks` (the switches asked for; `screen_modes` -1 is the default) and what the load did: `screen_mode_rows` (the rows `TT List ScreenModes` wrote) and `default_mat_present` |
| `--trace-text FILE` | SimTool `--tas-trace`'s text, written from the records: `<n> <ball name> <12 x %.9g>` for every record with a ball |

`trace.bin` header (little-endian):

| Offset | Type | Field |
|---|---|---|
| 0 | char[8] | `BTSTRACE` |
| 8 | u32 | version, 1 |
| 12 | u32 | `BTS_TRACE_RECORD_VERSION`, 1 (the record layout's version, not the protocol's) |
| 16 | u32 | record size, 392 |
| 20 | u32 | reserved, 0 |
| 24 | u64 | record count |

`engine/tools/read_trace.py` reads all three files.

### 2.3 IPC mode

The core creates the control stream (Windows: a byte-mode named pipe `\\.\pipe\NAME`; elsewhere a listening Unix
socket at the path NAME) and the shared block (Windows: a named file mapping; elsewhere `shm_open(NAME)`), then
launches the engine. The engine connects, maps the block (checking magic, version and record size), sends HELLO
(`proto_version` 3, `BTS_ENGINE_X87_SOFT`, 64-bit, `build` = `bts-engine x87soft <build id>`; the x86 build with the
2002 DLL: section 8.2), and serves:

- **LOAD**: boot and load the level (negative fields and `seed` 0 keep SimTool's defaults; the quirk bits of
  `load_flags` and `screen_modes` set the accuracy switches of section 10). LOADED `ok` 1, or 0 with the error (a
  second LOAD, a level outside 1..13, a flag outside `BTS_LOAD_KNOWN_FLAGS`, `screen_modes` 0 or above 1024, a ball
  order other than `ckid`, an engine error, a LOAD shorter than `bts_msg_load`). A refused LOAD changes nothing:
  the SR tail and the level export are taken only from a LOAD that loads. **LOADED never carries the level**
  (`level_bytes` 0): the level is not complete until some frames into it (section 4). With `BTS_LOAD_EXPORT_LEVEL`
  the engine sends `BTS_MSG_LEVEL` during the first RUN, between the end of the frame that completed it (frame 20-23
  on the 13 levels) and the publication of that frame's trace record, as bts_proto.h (version 3) and the fake
  engine have it.
- **RUN**: plays from the engine's current frame (a later RUN continues where the last one stopped) until the input
  ends, `end_frame`, LevelFinish (+ the SR tail) with `STOP_AT_FINISH`, GameOver with `STOP_AT_GAMEOVER`, or a cancel.
  Frame i is read when `i < input_count`, under the page seqlock (the generation must be even and unchanged across
  the copy); `frames_consumed` is raised after each read, so the frame at `frames_consumed` may be in flight: an edit
  is ahead of the playhead when it starts at or past the old `input_count`, or past `frames_consumed` both before and
  after the write (`core/src/engine.cpp` `write_ahead`). A page whose generation stays odd for 4096 reads is left
  for a millisecond and tried again after the cancel and BYE checks, so a core that died in the middle of a write
  does not hold the engine. A RUN shorter than `bts_msg_run` is answered with DONE (run id 0, ERROR). With `WAIT_FOR_INPUT` the engine polls every millisecond
  at the end of the written input. Records go to the trace area (`trace_count` raised after each), events to the
  event area (`event_bytes`). DONE follows. After a FINISH, GAMEOVER or ERROR end, a RUN answers DONE with ERROR.
- **CANCEL** (on the stream, or `cancel_run_id` = run id + 1 in the block, so run id 0 is valid): checked before
  every frame and while waiting.
- **LOG**: the engine's log lines (the random-block patch, the legacy edit's links, the load and level-blob lines)
  go to the core as `BTS_MSG_LOG` level 1 besides stderr. SimTool's own `fprintf` lines (`tas: legacy: no script`)
  reach only the engine log.
- **Snapshots** (x64soft and render; `proto/bts_snapshot.h`, `docs/snapshots.md` 9): HELLO sets
  `BTS_ENGINE_SNAPSHOTS`; CONFIG and RESTORE are served between runs; SAVED is sent during a run after each
  capture; RESTORED answers every RESTORE. x86p2002 answers RESTORE with REFUSED "this engine keeps no snapshots"
  and ignores CONFIG. With `--ss-test` (alone) an IPC engine takes the test switches of `docs/snapshots.md` 8.4.
- **BYE**, or the stream closing: exit.

During a run only CANCEL and BYE are read from the stream; anything else is dropped (a RESTORE or CONFIG sent during
a run too). Outside a run a message of
an unknown type is answered with a LOG warning. The engine blocks while a large
message (LEVEL, about 0.4-1.7 MB) waits in the stream, so the core must read the stream all the time.

### 2.4 The level load

`headless_engine::load_level` (patch `0008`, section 1) writes the level number into `CurrentLevel`, then does the
four steps of TASSupport's level load, the same steps and order as the Studio's mod (`mod/src/player.cpp`,
`Player`'s autoload) and BallrainIO:

1. "Load Level" to the level object (the event handler's owner);
2. "Menu_Load" to the `All_Sound` group;
3. `M_BlackScreen` hidden;
4. Menu_Main's "Exit" block activated: its first sub-behaviour named "Exit" with one input and no output
   (`FindFirstBB(Menu_Main, "Exit", false, 1, 0)` in the mod), which hides the main menu's buttons and deactivates
   Menu_Main.

The load fails before step 1 when the block or `M_BlackScreen` is missing, as the mod's load does. Before the patch
the engine did step 1 only (SimTool's `run_tas`), so Menu_Main kept running under the level: its Keyboard block
reads the arrow keys, Return and Esc, and on Esc its other "Exit" block runs "YesNo ?", which opens Menu_YesNo's
"Do you want to quit the game?" page. In a record that pauses, the picture then showed that page together with the
pause menu (Menu_Pause), and the render module hid the main menu's 2D frames during `Render()` as a stopgap
(render-spike 2.2, 5.4). With the patch only the pause page shows, with `M_BlackScreen` behind it as Menu_Pause
shows it; the stopgap is gone. A state dump of HS04_6925_2_27_295_esc (a diagnostic build) shows it: at frame 0
Menu_Main is inactive and its buttons hidden; at frame 10601 (paused) Menu_Pause is the only menu script active.

The trace, the events and the level of the 37 reference records are byte-equal before and after the patch in every
flavour (5.1). That is measured, not guaranteed: the patch changes the script state. No reference record presses
Return, so Menu_Main's Return path under a level, which the patch removes, was not exercised before or after.

## 3. The trace record

Every field is read after the frame's tick, by read-only calls (no `GetPhysicsObject`, which counts calls: the
host looks the ball up in `CKIpionManager::m_PhysicsObjects`). Ball and contact readers follow Ballrain's agent
(`headless/src/ballrain_agent.cpp`, commit `fc40c8e`).

| Field | Meaning and source |
|---|---|
| `frame`, `delta_ms`, `keys` | the input frame index and what was played |
| `game_time_ms` | sum of the played deltas (double) |
| `sr_ms` | the SR timer after the frame (section 3.1), -1 before it first runs |
| `ivp_time` | `IVP_Environment::get_current_time()` |
| `psi_count` | `round(time_of_last_psi x 66)`, 0 before the clock reset |
| `psis_this_frame` | the increase of that count over the frame (frame 0: in the pre-reset clock) |
| `flags` | BALL: `CurrentLevel[0][1]` holds a ball; IVP: it has a physics object; AIRBORNE: no friction contact; INGAME: BallNav is on (events); PAUSED: between PauseLevel and UnpauseLevel; FINISHED: from the LevelFinish frame on; SR_RUNNING; CAMERA: `InGameCam` exists |
| `ball_type` | from the ball's name (`Ball_Wood` 1, `Ball_Stone` 2, `Ball_Paper` 3) |
| `contact_count`, `contact_total` | stored contacts (at most 4) and all friction contacts of the ball |
| `sector` | `IngameParameter[0][1]` ("Activate Sector") |
| `points`, `lives`, `life_bonus` | `Energy[0][0]`, `[0][1]`, `[0][5]` |
| `followers` | the small score balls in flight: visible `P_Extra_Point_Ball1..6<nnn>` of every instance whose `P_Extra_Point_Ball0<nnn>` is hidden (section 3.2), at most 255 |
| `ball_name` | the ball's name in the level blob's names, `0xFFFFFFFF` before the blob exists (frames before 20-23) |
| `ball_matrix` | the ball's CK world matrix, rows 0..3, columns 0..2: exactly what `--tas-trace` prints |
| `ivp_pos`, `ivp_quat` | the ball core's `pos_world_f_core_last_psi`, `q_world_f_core_last_psi` (x, y, z, w) |
| `velocity`, `angular_velocity` | the core's `speed`, `rot_speed` |
| `camera_pos` | `InGameCam`'s world matrix row 3 |
| `camera_dir` | the unit vector from `InGameCam` to its target (`CKCamera::GetTarget`, the entity the camera scripts move), the direction `Render()`'s `LookAt` turns the camera to (render-spike 3.3); read only, so engines that draw and engines that do not record the same value. With no target, the camera's z axis. Before protocol 3 it was the z axis, which only drawing turns |
| `camera_yaw` | `atan2(z.x, z.z)` of `Cam_OrientRef`'s world z axis (radians; the quarters are 0, ±pi/2, pi) |
| `contacts[i].other` | the partner entity's name in the names table (via the friction synapse's partner object) |
| `contacts[i].kind` | FLOOR / RAIL / STOPPER: member of `Phys_Floors` / `Phys_FloorRails` / `Phys_FloorStopper`; MODULE: name contains `Modul` (`P_Modul_*`, `Modul17_*`); BALL: `Ball_*`, `P_Ball_*`; WOOD: the wooden box `P_Box_*`; else UNKNOWN (for example the airship's `PE_Balloon_*` parts). Wooden floors are FLOOR. |
| `contacts[i].normal`, `.point` | the contact point's caches `surf_normal_ws`, `last_contact_point_ws` (`IVP_BMMO_State`), the normal flipped where needed so that it points from the ball to the partner |
| `contacts[i].pressure`, `.gap` | `now_friction_pressure`, `last_gap_len` |
| `push_keys`, `push_other` (record version 2) | the summed `m_Force` (world) of every `SetPhysicsForce` block whose target is the ball and that holds a controller (`bmmo::physics::force_block_get`), split by the block's root script: `Gameplay_Ingame` (the keys) or any other (fans, ...). The blocks are listed once with the level blob. IVP pushes `m_Force` once per PSI (`async_push_core`): the speed change is `m_Force x inv_mass` |
| `inv_mass` | the ball core's `get_inv_mass()` |
| `damp_scale` | the factor `global_damp_core` multiplies the speed by in a PSI: `speed_damp_factor` (+ 0.1 while `movement_state >= IVP_MT_SLOW`) x the PSI time, `1 - t` below 0.25, else `exp(-t)`, computed in double (the engine's x87 rounding is not repeated) |
| `gravity`, `psi_dt` | the environment's `get_gravity()` and `get_delta_PSI_time()` |
| `pieces[i]` (record version 3) | the contact's partner synapse (`IVP_Synapse_Friction`): its edge's compact ledge (the convex collision piece the contact is on), the id of that piece (`BTS_MSG_PIECE`), the touched feature by the synapse's status (point, edge, triangle) with its point indices, and the partner object's world matrix at the PSI: its core's `m_world_f_core_last_psi` times core-from-object (`q_core_f_object`, `shift_core_f_object`), computed in double by the host, no IVP code run. None for a ball partner (all balls share one dummy edge) |

Not filled: `reserved1`. The level blob's `WOOD` mesh class is never used (no group marks wooden floors apart).
The forces block (`push_keys` to `psi_dt`) and its flag `FORCES` are filled with the source physics only; the 2002 DLL
leaves them zero. In a PSI the gravity controller damps the speed, commits the pushes the force controllers queued
(they run first, at a higher priority) and adds gravity; the friction and collision solver runs after it. So with one
PSI in the frame the speed after it is `damp_scale x v0 + (push_keys + push_other) x inv_mass + gravity x psi_dt + the
contacts' part`, which the core splits (docs/core.md, "Forces"). Checked on SR01 at 264 fps (one PSI every second
frame): the keys' push of every airborne PSI is 0.43 / 1.9 per held arrow key along the camera's axes (a diagonal is
two pushes), and the part left for the contacts in the air has a median of 3e-5 u/s². Gravity is (0, -20, 0) for
every ball: `Set Physics Globals` declares (0, -9.81, 0) and the game's script gives it -20 (with a time factor of 2,
so a physics second is half a game second); IVP adds it to the speed whatever the mass.

Collision pieces (`BTS_MSG_PIECE`): a concave mesh is physicalized one ledge per face (`AddConcaveSurface`), so a
floor's or a rail's piece is the one triangle the ball touches; a convex one (modules, props, the paper ball) is one
ledge, its hull. The host numbers a ledge's points in the order its triangles first name them and hashes the points and
indices, so a piece has the same id in every process and after a restore; each engine process sends a piece the first
time it meets it. Measured on SR01, SR09, HS04 and HS08: floors and rails 3 points, modules 6 to 16, wooden boxes 8,
the prop balls 157; every contact point lies on its touched feature within 6e-5 u of its gap on floors and rails (a
face's normal along the contact's), within 0.12 u on moving modules.

A custom map: `--map FILE` (UTF-8, made absolute) is the engine's `map_file`: the pinned engine loads the file into
the LOAD's level slot instead of the slot's own `Level_NN.NMO` (BallanceMMO step CMAP), so the slot still decides the
start ball, the sky, the music and the level bonus. Checked with BallanceMMO's mechanism arena in level 1's place on
both physics engines: the ball starts at the arena's spawn (-20, 3.65, 15).

The level blob ends with the three player balls' meshes (`BALL` class, named `Ball_Wood`, `Ball_Stone`,
`Ball_Paper`), vertices in the ball's own space: the wire frame the GUI turns by `ball_matrix`. The paper ball's
Physicalize hull is its mesh `Ball_Paper_Mesh`, the one exported (the engine says so in its log); the wood and stone
balls collide as spheres of radius 2.

**TraceHash** (`done.trace_hash`): FNV-1a 64 over every record's `frame` (int64, 8 bytes) and `ball_matrix`
(48 bytes, zeros without a ball). It is not Ballrain's HASH (that one hashes `n = i + 1` as u32 and skips the finish
frame), so the values differ from Ballrain's published ones. Two runs of all 37 records gave the same 37 hashes.

### 3.1 Events and the SR timer

The events are the ones BML+ 0.3.12's hooks report, read from the blocks those hooks sit behind (no block is
inserted):

- **Wait Message blocks** (Gameplay_Events: Checkpoint reached, Game Over, Level_Finish; Gameplay_Energy: Life_Up,
  Ball Off, Extrapoint; Gameplay_Ingame's CamNav On/Off and BallNav On/Off: the four nav messages). The message
  manager activates the block's output at the end of frame k; the hook runs when the script processes that output.
  The host reports the event in the frame whose tick consumed the output (`IsOutputActive(0)` true before, false
  after): frame k + 1, or the first frame after an unpause if the script was paused (a checkpoint reached during a
  pause is reported at UnpauseLevel + 1, as retail does), and a block still re-arming catches nothing (two
  Extrapoint messages of one frame are one event).
- **Switch On Message blocks** (Event_handler on Level: Pause Level, Unpause Level, Start Level; Gameplay_Energy:
  Counter active, Counter inactive). The block reads its owner's last-frame messages while it runs in frame k + 1,
  so a message delivered at the end of frame k is an event of frame k + 1 if the block and its script are active
  after frame k.

| Event | From | `a`, `b` |
|---|---|---|
| LEVEL_START | Start Level | level |
| SECTOR | Checkpoint reached (PreCheckpoint) | the sector after the frame |
| DEATH | Ball Off (BallOff) | the Lives cell at that frame (lives drop 2 s later, at Sub Life) |
| RESPAWN | the first BallNav on after a death | |
| BALL_CHANGE | Gameplay_Ingame's `ActiveBall` local changed (ActiveBallChanged) | new type, old type |
| EXTRA_POINT | Extrapoint | the points added since the last EXTRA_POINT event: the rises of the Points cell, counted from the first Counter active (the Points cell rises in the frame before the event's, and two pickups of one frame give one event); 100 or 20 per ball, 99 or 19 when a countdown tick falls in the same frame |
| EXTRA_LIFE | Life_Up (PreLifeUp) | lives after the frame |
| LEVEL_FINISH, GAME_OVER | Level_Finish, Game Over | |
| PAUSE | Pause Level 1, Unpause Level 0 | |
| BALLNAV, CAMNAV | the nav Wait Messages | 1 on, 0 off |
| SR_START | the SR timer's first running frame | |

`event.frame` is the input frame index; tail frames (below) continue the count past the last record.

**SR** (BML+ 0.3.12, Ballrain's `Agent::Event` / `AfterTick`): Counter active and Unpause Level start the timer,
Counter inactive and Pause Level stop it; after the frame's events, a running timer adds the time manager's last
delta as a double. `done.sr_ms` is the timer at the end of the run; `sr_at_finish` (batch) is the value of the
LevelFinish frame's record.

**LevelFinish and the SR tail**: SimTool `--tas` sees the Level_Finish message after frame k and stops there
(printing k + 1); BML+'s hook runs in frame k + 1, so the host's `finish_frame` is k + 2 (SR06_1_36_163_132:
SimTool 13204, host and retail 13205) and the host plays that frame. With `STOP_AT_FINISH` it then runs tail
frames (the last delta, no keys, no records, no input consumed) while the timer runs, at most `sr_tail_max` (32):
all 32 finished references end after 3, like retail.

### 3.2 Small score balls in flight (`followers`)

Touching a score ball adds 100 to Points in that frame and hides its ball `P_Extra_Point_Ball0<nnn>`; its six small
balls `P_Extra_Point_Ball1..6<nnn>` then fly after the player ball, and each one that arrives is hidden in the frame
Points rises by 20 (Ballrain `docs/state-spec.md` 2.9, `docs/benchmarks.md` "HS 读数"). `followers` counts, after the
frame, the visible small balls of every instance whose ball 0 is hidden, as Ballrain's `Agent::CountFollowers`
(`headless/src/ballrain_agent.cpp`) does; an instance without a ball 0 counts none. The rule needs no history, so
the count of a frame is a function of that frame's scene.

The host finds the objects by name (`P_Extra_Point_Ball<k>` with k 0..6 and an empty or three-digit instance suffix,
Ballrain's `ParseFollowerName`) among all 3D entities; they are `CKSprite3D`s. The list is a cache, found again
whenever the number of 3D entities (all classes) changes or a cached id no longer names an object of the same name
(CK reuses the ids of deleted objects), so it is rebuilt from the scene alone and nothing in it needs a snapshot.
On the 37 reference records the instances exist from the level load on and none appears or vanishes later: as many
instances, the template's included, as the sector with the most score balls has in the level blob (3-7), reused
sector by sector; the last rebuild comes at frame 112-150, and the name scan finds exactly the objects of Ballrain's
watched groups (`All_P_Extra*`, `P_Extra*`) at every rebuild.

What the game does with them (x64soft, all 37 records, per-frame checks of the trace and the events):

- **Checkpoints**: two frames after the SECTOR event every small ball still in flight is hidden with no points.
  HS04_6925_2_27_295 loses 14, 12, 30 and 2 at frames 10832, 17475, 24968 and 33171 (SECTOR at 10830, 17473, 24966,
  33169): 58, as Ballrain measured. 12 SR records lose 5-18 at 14 more checkpoints, each also two frames after the
  SECTOR event.
- **Pause**: the balls keep flying and are collected. HS04_6925_2_27_295_esc pauses five times with 14, 12, 30, 2 and
  8 small balls in flight (the 58 the original record loses and the 8 it finishes with), and all 66 arrive during
  the pauses, each fall with +20 per ball.
- **Death** (one case in the data set, a record not judged): HS09_6170_2_04_662 has 18 in flight at its first death.
  They stay in flight, uncollected, then vanish with no points two frames after the life is taken off (242 frames,
  1.0 s, after BallOff). Retail does the same: 18 from BallOff at n = 8784 to n = 9025, 0 at 9026, Points unchanged;
  the host does it 5 frames earlier, as its whole death sequence on this record (5.1). That the sector's reset hides
  them is an inference from retail's Unphysicalize lines at 9026, not checked further.
- **LevelFinish**: the balls in flight still arrive and score, so the final HS is Points + 20 x `followers` + Lives x
  LifeBonus + LevelBonus at the end of the SR tail (Ballrain's definition, the reference meta.json `hs`).

Results (builds `bts-x64soft-ba5ba279-bd37c8d6`, `bts-render-ba5ba279-0b70c1e8` and `bts-x86p2002-ba5ba279-5db8de66`,
2026-12-08; the counts below are x64soft's): against Ballrain's retail per-frame count (BallrainIO 0.3.1's SCOR,
`runtime/datasets/tas-v1/<record>/raw.npz`, observation n against the record of frame n - 1) the count is equal on
every frame of the 32 finished records (1 011 269 frames) and of SR03_1_46_066_240, SR08_1_59_626_264 and
SR09_1_29_321_264; HS09_6170_2_04_662 differs on the 5 frames of its earlier death (above), HS13_8484_4_17_833 from
43940 on, after its ball divergence (42749). The last record of every finished record has the meta.json `hs_followers`
count and gives meta.json `hs` exactly with the formula above, on all 32 (meta.json `hs_followers_at_hook` is the same
count on all 32: no small ball arrived in an SR tail). Before the TT Extra patch (section 7) the headless HS differed
on 6 of the judged HS records; with it and this count every finished record's final HS equals retail's. The byte
changes no other output: on all 37 records `trace.bin` with byte 51 masked, `events.bin`, `level.bin`, the text trace
and `done.json` (timings aside) are byte-equal to those of the builds before it (5.1), for x64soft, render, and x86p2002 with
the source physics and with the 2002 DLL, and the count is the same in all four. Cost: section 6.

### 3.3 A level left and one entered again in one run

A record can leave the level from the pause menu and enter one again from the main menu (the same level or another).
The game deletes the level's objects then, and CK gives their ids to the objects made next, so the host keeps no answer
under a CK id alone: a named object's kept id is taken only while that object still has the class and the name
(`Host::cached`), a contact's name and kind are worked out anew for every contact, the 2002 DLL's partner pointers are
looked up in the live objects, and the SetPhysicsForce blocks are listed again after a later Start Level and after a
restore. Until 2026-12-22 these were kept by id: in the second level the floor, rail and stopper groups' ids belonged
to other objects, which were read as groups, so every contact with them had a wrong kind and, depending on what the
memory held, the engine crashed (`CKBeObject::IsInGroup` under `contact_kind`).

What stays the first level's: the level blob is sent once, so the names are its names (an object of another level whose
name it does not hold has `other` 0xFFFFFFFF), and LEVEL_START's `a` is the level the run was loaded with.

## 4. The level blob

The level file is loaded a few frames after frame 0, and Gameplay_Init fills the `PH` array over the next frames;
its level start and end rows come last (level 1: PH grows at frames 11, 20, 23). The blob is made at the end of the
first frame whose PH holds both a `PS_Levelstart` and a `PE_Levelende` row (frame 23 on level 1, 20 on levels 2-13).
A development check that rebuilt it at frame 400 on all 37 records found the same objects and meshes except the
active player ball's matrix (it is placed at the spawn later), and one more name (a HUD life ball).

- **Names**: every 3D entity's name at that frame (deduplicated by string; the game's Latin-1 bytes converted to
  UTF-8). The trace refers to these by index.
- **Objects**: one per PH row (its sector, its placed matrix; the row's template entity names it and gives the
  bounding box: `PS_Levelstart` SPAWN, `PE_Levelende` AIRSHIP, `P_Extra_Point`, `P_Extra_Life`, `P_Trafo_*`,
  `P_Ball_*` PROP_BALL, `P_Modul_18` FAN, other `P_Modul_*` MODULE, the rest OTHER: `P_Box`, `P_Dome`); one per
  `Checkpoints` row (CHECKPOINT, sector = row + 2, the sector it starts); one per `ResetPoints` row (RESET_POINT
  `ResetPoint_NN`, sector = row + 1); the `DepthTestCubes` members (DEATH_ZONE, world bounding box); `Ball_Wood`,
  `Ball_Stone`, `Ball_Paper` (PLAYER_BALL, matrix at that frame: not the spawn). Only the arrays know sectors, so
  death zones, player balls and all meshes have sector 0 (unknown).
- **Meshes**: the members of `Phys_Floors` (FLOOR), `Phys_FloorRails` (RAIL), `Phys_FloorStopper` (STOPPER) and
  `DepthTestCubes` (DEATH_ZONE): world-space vertices (`Vx3DMultiplyMatrixVector` of the current mesh by the world
  matrix) and the mesh's faces.

Level 1 by hand: 4 sectors, so 3 checkpoints (PC_TwoFlames at -18.7/-379.1, 147.4/-710.5, 342.0/-830.6) and 4 reset
points (the first one at the spawn, 54.1, 17.7, -153.1); 11 extra points, 4 extra lives, 3 wood and 2 stone trafos,
19 prop balls, 2 P_Modul_01 and 1 P_Modul_34, 6 boxes and 1 dome, no fan; the airship at 731.8, -13.4, -873.7
(SR01_1_14_457_264 finishes at 730.3, -15.6, -873.8); 3 death zones (Quader01-03); 19 floor and 17 rail meshes,
no stopper. 64 objects, 39 meshes, 352 names.

| Level | Objects | Meshes (floor / rail / stopper / death zone) | Fans | Modules |
|---|---|---|---|---|
| 1 | 64 | 19 / 17 / 0 / 3 | 0 | 3 |
| 2 | 77 | 29 / 10 / 1 / 3 | 12 | 4 |
| 3 | 69 | 18 / 17 / 1 / 4 | 3 | 8 |
| 4 | 91 | 28 / 9 / 1 / 4 | 4 | 2 |
| 5 | 72 | 21 / 21 / 1 / 5 | 3 | 14 |
| 6 | 69 | 37 / 14 / 1 / 3 | 13 | 3 |
| 7 | 80 | 20 / 14 / 1 / 4 | 7 | 25 |
| 8 | 101 | 23 / 15 / 1 / 3 | 6 | 25 |
| 9 | 112 | 22 / 10 / 1 / 4 | 14 | 38 |
| 10 | 124 | 21 / 10 / 1 / 3 | 15 | 37 |
| 11 | 122 | 26 / 20 / 1 / 3 | 10 | 43 |
| 12 | 138 | 26 / 32 / 1 / 5 | 26 | 15 |
| 13 | 125 | 26 / 19 / 1 / 9 | 19 | 16 |

(Level 2's 12 fans are 3 placements in sector 3 and 9 in sector 5, the 9 pooled copies P_Modul_18_MF..MF008.)

## 5. Gates

```sh
source runtime/notes/build_env.sh
python engine/tools/gate_simtool.py --exe runtime/engine/x64soft-plain/build/BallanceMMOServer/BallanceMMOSimTool.exe \
    --root "$BTS_GAME_ROOT" --reference "$BTS_REFERENCE_DIR" --out runtime/gate/plain
python engine/tools/gate_host.py --exe runtime/engine/x64soft/build/BallanceMMOServer/BallanceMMOSimTool.exe \
    --root "$BTS_GAME_ROOT" --reference "$BTS_REFERENCE_DIR" --plain runtime/gate/plain --out runtime/gate/x64 -j 6
python engine/tools/drive_host.py --exe runtime/engine/x64soft/build/BallanceMMOServer/BallanceMMOSimTool.exe \
    --root "$BTS_GAME_ROOT" --tas runtime/gate/plain/SR06_1_36_163_132.raw --level 6 \
    --batch runtime/gate/x64/SR06_1_36_163_132
```

- A gate counts a run only if it exited 0 and `done.json` names the physics asked for (`--physics`, default
  `source`); the summary line lists the runs that did not exit 0. They fail `gate_host.py`'s exit code through
  GATE A and X on every record, through GATE R and B on judged records only.
- **GATE A** (every record, `--plain`): the host's text trace equals plain SimTool's `--tas-trace` line for line
  through the end of plain's trace (with every field of the record being read); the only extra line allowed is the
  BML+ finish frame on finished records.
- **GATE R** (judged records): the host's ball trace equals the retail `trace.txt` on every retail line through
  meta.json's `levelfinish_frame`, and the host has every one of those lines (a run that stopped early fails).
- **GATE X** (every record, `--same-as DIR`): the text trace is byte-equal to another `gate_host.py` run's
  (section 8.4).
- **GATE B** (judged records): `finish_frame`, `sr_ms` (final, as a double), `sr_at_finish` and the SR tail equal
  meta.json's `levelfinish_frame`, `sr_double_final`, `sr_double_at_levelfinish` and `sr_tail_frames`; the events are
  compared with events.txt per kind (StartLevel, PreCheckpoint, BallOff, ActiveBallChanged, ExtraPoint, PreLifeUp,
  LevelFinish, GameOver, Pause/Unpause, BallNav and CamNav on/off) up to the retail run's end.
- Not judged against retail (reported only; gate_simtool.py's NOT_JUDGED): HS09_6170_2_04_662 (its playback
  environment replaces physics modules), HS13_8484_4_17_833 and SR09_1_29_321_264 (playback environment lost),
  SR03_1_46_066_240 (needs a second playback), SR08_1_59_626_264 (an Env_B record). GATE A covers them too.
- **drive_host.py**: four IPC sessions (five on an engine with snapshots, six with `--view WxH`; `docs/snapshots.md`
  13, G3) against the batch run of the same record: the straight run (records, events
  and level blob byte-equal), an edit ahead of the playhead (frames from K on written wrong, `input_count` K,
  `WAIT_FOR_INPUT`; once the engine waits at K they are rewritten under the seqlock and `input_count` raised: equal
  to the batch run), a CANCEL at frame 3000 (DONE cancelled, the records written equal the batch prefix), and a RUN
  to `end_frame` 3000 followed by a second RUN to the finish (equal to the batch run), with a LOAD of ball order
  `reverse` before and a second LOAD after (both refused), and HELLO's physics flag and sha256 against the batch
  run's `done.json`. Session 2 runs with the record's length as `end_frame`, so a record that ends with its input
  (HS09) ends; the second RUN of session 4 may end with the input as well.
- `compare_records.py DIR_A DIR_B` compares two runs' `trace.bin` field by field (section 8.4).
- `gate_snapshot_files.py` (`docs/snapshots.md`, "The store") is the gate of snapshots as files: one process plays
  a record and writes every state (`--ss-export`), a fresh process plays only to its first state, restores a file
  and plays to the end (`--ss-cold-import DIR --ss-cold-frame F`), and a third restores a state the second took;
  both runs must equal the first's.
- `gate_snapshot.py` (`docs/snapshots.md` 13) runs the snapshot gates in batch mode: read only (snapshots off,
  on, and with the witness, byte-equal; `--against DIR` compares the `off` runs with an earlier gate output) and the
  continuations (`--ss-gate` in several processes per record, `--shards`, `--seed`; `--witness`; `--engine-args` for
  the negative controls; `--compare SUMMARY` lists the restores whose outcome changed), the edited continuations
  (`--g4`: per record seeded edits, each played as a restore and the edited input from there and compared with a run
  of the edited record from frame 0, plus the stale-state case; `--edits`, `--edit-frames`, `--stale-control`,
  `--no-stale`), the state budget (`--budget MB`: every run keeps at most MB of states, and the store's history is
  replayed against its thinning rule) and, in the render flavour, the pictures (`--pictures [--render-size WxH]`:
  the gate processes draw a seeded list of frames into the hidden window, and every continuation's pictures must be
  byte-equal to the straight run's). The engine's batch options for it (`--snapshots`, `--snapshot-budget`,
  `--ss-gate`, `--ss-states`, `--ss-witness`, `--ss-dump`, `--ss-edit RAW` with `--ss-edit-from K` and
  `--ss-edit-stale A,P,Q[,T]`, `--ss-pictures`, `--rand-selftest` and the test switches `--ss-capture-at`,
  `--ss-omit`, `--ss-corrupt`, `--ss-test`, `--ss-keep-stale`, `--ss-keep-render`; `--snapshot-system` chooses between
  reCK2's snapshots and the older system) are listed in
  `engine/host/studio_host.h` and `docs/snapshots.md` 8.4; they are refused in IPC mode (except `--ss-test` alone)
  and by x86p2002. Its verdict counts restores forward that are refused apart and fails on any other refusal, a
  lost, differing, unplayed or crashed restore. (Its `--ipc` mode went with the engine-held store: the messages are
  `drive_host.py`'s, another process's files `gate_snapshot_files.py`'s.)

### 5.1 Latest results

Builds from the pin `63b47785` (section 1: libx87, the certified double arithmetic, TT Extra in the pinned tree)
`bts-x64soft-63b47785-8e355dc8`, `bts-x86p2002-63b47785-82fbbaa0` and `bts-render-63b47785-2ac110b0`, 2026-12-24.
`gate_host.py` against the builds below, run the same day: x64soft, x86 source, x86 with the 2002 DLL and render (every
fifth frame drawn at 640x480 with `--view-probe-test --view-script-test`) `trace.bin`, `events.bin` and `level.bin`
byte-equal on 37/37, GATE X 37/37, GATE R 32/32, GATE B 32/32; 16/16 pictures byte-equal; SR06's snapshot gate on
x64soft and render: 50 restores, 49 pass, 1 restored, 0 differ on each. Not built or run: the macOS engines.

Builds with the level caches checked (3.3) `bts-x64soft-275831ae-d410c4a2`, `bts-x86p2002-275831ae-1d1f812a` and
`bts-render-275831ae-c29a848a`, 2026-12-22: they replace the builds below as the product's engines. `gate_host.py`
against the old builds' runs of the same day, as below: x64soft, x86 source, x86 with the 2002 DLL and render byte-equal
on 37/37, GATE X 37/37, GATE R 32/32, GATE B 32/32; 16/16 pictures byte-equal; SR06's snapshot gate on x64soft
and render (every fifth frame drawn): 50 restores, 49 pass, 1 restored, 0 differ on each.
A level left and one entered again: six records (SR01 to frame 6 000 or SR12 to 6 000, out by the pause menu, then
level 1, 2, 5 or 6 from the main menu; one that restarts the level twice) on all four engine and physics pairs: 24 runs,
no crash, x64soft, x86 source and render byte-equal; the old x64soft build crashes on the one that enters level 2 and on
the one that plays level 6. Contacts of the second level whose name the blob holds: all of the mesh's own kind (the old
build: none of 1 298). Level 6 entered second and played with SR06's keys up to its first fan: the fan's `push_other`
from the same frame of the level as in a fresh run (1 766), 57 frames against 56; the old build reads none, and apart
from the kinds and that force its trace is byte-equal to the new one's. Snapshots: `--ss-gate` on three of the records:
every restore across the level load is refused (on the level 2 record every restore) and none differs. The macOS builds of the same
source, `bts-x64soft-275831ae-efd43507` and `bts-render-275831ae-3edffe4c`: the 37 references and seven leave-and-enter
records byte-equal to the Windows x64soft build's.

Builds with patch `0012` (section 1, the UTF-8 process code page) `bts-x64soft-275831ae-52aa73be`,
`bts-x86p2002-275831ae-5b110cb2` and `bts-render-275831ae-6f6ef556`, 2026-12-21: they replace `...-ac635513`,
`...-1ce18a75` and `...-aab40fdd` as the product's engines. `gate_host.py` against the old x64soft build's run of the
same day: x64soft, x86 source and render (every fifth frame drawn at 640x480 with `--view-probe-test
--view-script-test`) `trace.bin`, `events.bin` and `level.bin` byte-equal on 37/37, GATE X 37/37, GATE R 32/32,
GATE B 32/32; x86 with the 2002 DLL against the old x86 build's 2002 run: the same, 37/37; the pictures of frames
1 500, 3 000, 6 000 and 9 000 of SR02, SR05, SR09 and HS12, old render build against new: 16/16 byte-equal. SR01 from
a game folder named in Hangul on a GBK system (the old builds: "game root does not contain base.cmo", "sha256 none")
with each engine and physics: the same trace and events as from the ASCII folder. Not rerun: the snapshot gates,
anything on Linux or macOS (the manifest is Windows only; the host file is in every flavour's hash, so a new macOS
build gets a new id with the same code).

The render build `bts-render-275831ae-25aaa788`, 2026-12-16 (script block version 2: the parameters' values come with
every picture, 11.8), the same gate as below on it: 37/37 byte-equal with every fifth frame reading every script's
graph, activity and values, GATE X 37/37, GATE R 32/32, GATE B 32/32; 16/16 pictures byte-equal with and without the
tests; SR06's snapshot gate the same with and without them (24 622 frames, TraceHash c10b0c9c4699e916, 46 states;
50 restores, 49 pass, 1 restored, 0 differ).

The render build `bts-render-275831ae-1d4502dc`, 2026-12-16 (`runtime/engine/store10`; the Script debugger's look into
the scripts, 11.8; superseded the same day by the build above): `gate_host.py` drawing every fifth frame at 640x480 with `--view-probe-test --view-script-test`
(every moving body reported and every script's graph, values and activity read on each frame drawn) against store9's
x64soft run made the same day: `trace.bin`, `events.bin` and `level.bin` byte-equal on 37/37, GATE X 37/37, GATE R
32/32, GATE B 32/32; the pictures of frames 1 500, 3 000, 6 000 and 9 000 of SR02, SR05, SR09 and HS12, with and
without both tests: 16/16 byte-equal; SR06's snapshot gate with and without them: the same straight run (24 622
frames, TraceHash c10b0c9c4699e916, 46 states) and the same gate (50 restores, 49 pass, 1 restored, 0 differ).

The render build `bts-render-275831ae-ceb66fe7`, 2026-12-16 (`runtime/engine/store10`; a body's joints in its report,
probe version 2, 11.7): `gate_host.py` drawing every fifth frame at 640x480 with `--view-probe-test` (every moving
body reported, joints included) against store9's x64soft run made the same day: `trace.bin`, `events.bin` and
`level.bin` byte-equal on 37/37, GATE X 37/37, GATE R 32/32, GATE B 32/32; the pictures of frames 1 500, 3 000, 6 000
and 9 000 of SR02, SR05, SR09 and HS12, with and without the test: 16/16 byte-equal; SR06's snapshot gate with and
without the test: the same straight run (24 622 frames, TraceHash c10b0c9c4699e916, 46 states) and the same gate (50
restores, 49 pass, 1 restored, 0 differ).

The render build `bts-render-275831ae-5073ca35`, 2026-12-16 (`runtime/engine/store10`; picks and watches of bodies,
11.7), with store9's x64soft and x86p2002 builds, whose ids the change leaves as they are: `gate_host.py` on the render
build (NULL and drawing every fifth frame at 640x480 with `--view-probe-test`) against store9's x64soft run:
`trace.bin`, `events.bin` and `level.bin` byte-equal on 37/37, GATE X 37/37, GATE R 32/32, GATE B 32/32. Not rerun: as
below.

Builds from BallanceMMO x87-soft `275831ae` (patch `0011` moved into the pinned tree, section 1)
`bts-x64soft-275831ae-ac635513`, `bts-render-275831ae-76ef58e3` and `bts-x86p2002-275831ae-1ce18a75`, 2026-12-16
(`runtime/engine/store9`): they replace the store8 builds below as the product's engines. `gate_host.py` on x64soft,
render NULL, x86 source and x86 2002, each against store8's run of the same flavour: `trace.bin`, `events.bin` and
`level.bin` byte-equal on 37/37, GATE X 37/37, GATE R 32/32, GATE B finish, SR and events 32/32. Not rerun: as below.

Builds with patch `0011` (section 7, the impact system's push limit) `bts-x64soft-ba5ba279-c2e44a3c`,
`bts-render-ba5ba279-774b238a` and `bts-x86p2002-ba5ba279-2c771f99`, 2026-12-16 (`runtime/engine/store8`): they
replace the builds `bts-x64soft-ba5ba279-ac635513`, `bts-render-ba5ba279-460e21d4` and
`bts-x86p2002-ba5ba279-1ce18a75` (store7, the same sources without `0011`) as the product's engines. `gate_host.py` on
x64soft, render NULL, x86 source and x86 2002, each against store7's run of the same flavour: `trace.bin`,
`events.bin` and `level.bin` byte-equal on 37/37, GATE X 37/37, GATE R 32/32, GATE B finish, SR and events 32/32. Not
rerun on these builds: `scripts/gate_reference.py` (it reads the records as 392 bytes and fails on today's 696-byte
records, older than this change), `drive_host.py`, the snapshot gates of `docs/snapshots.md` 13 on the 37 records,
GATE A, anything on Linux or macOS.

Builds with the snapshot store (`docs/snapshots.md`, "The store"; snapshot version 2)
`bts-x64soft-ba5ba279-14b8ba71`, `bts-render-ba5ba279-36263ec8` and `bts-x86p2002-ba5ba279-479d28b9`,
2026-12-10 (`runtime/engine/store1`, the final host sources on the kept source trees): they replace the builds below as
the product's engines. (A first form of the same day, `...-9da86f4a`, `...-7579c3aa` and `...-ba992c7e`, compressed
each snapshot file; these write them plain, read them through a mapping and take the folder's path as UTF-8.) Patch `0010` is new (section 1); every id changed with the host
files and `proto/bts_snapshot.h`. `scripts/gate_reference.py` through the CLI: PASS 37/37 on x64soft (CLI = batch
37/37, retail 32/32 judged, HS 32/32), PASS 6/6 on x86p2002 with `--backend phys2002` (6 records); `drive_host.py` on
SR01: x64soft 37/37, render 50/50 with `--view`, x86p2002 22/22. The snapshot gates on these engines are in
`docs/snapshots.md`, "The store", Gates. Not rerun on these builds: `gate_host.py` (GATE R, B and the byte-equality
with earlier builds; the CLI = batch and retail results above stand in for it on x64soft only), GATE A, GATE X,
`events_vs_retail.py`, anything on Linux.

Builds with snapshots over the protocol (`docs/snapshots.md`, steps S3a to S6) `bts-x64soft-ba5ba279-41699a95`,
`bts-render-ba5ba279-a2aef565` and `bts-x86p2002-ba5ba279-c4f70c2b`, 2026-12-09, fresh builds (`runtime/engine/final6`):
they replace the builds with the `followers` count below as the product's engines. The patches did not change; every id
changed because the host files and `proto/bts_snapshot.h` are in every flavour's hash. x64soft and render set the
snapshot bit in HELLO (engine_flags 17), x86p2002 does not (2). With snapshots off, `gate_host.py` (exit 0 on each) on
x64soft, render NULL, x86 source and x86 2002: GATE R 32/32, GATE B finish 32/32, SR 32/32, events 32/32, and against
the runs of the builds below `trace.bin` (with the `followers` byte), `events.bin`, `level.bin` and `done.json`'s run
fields byte-equal on 37/37 on each of the four; the generator self-test is equal on the x64 and the x86 build.
`scripts/gate_reference.py` through the CLI: PASS 37/37 (CLI = batch 37/37, retail 32/32 judged; HS collected = `hs_mod`
32, total = `hs` 32) on x64soft with snapshots off and with them on (a state every 2 s; that run gave the CLI its
snapshots through a wrapper, the script's own `--snapshots` option came after it and ran on two records), and on
x86p2002 with `--backend phys2002`; not run on render. `drive_host.py` on SR01_1_14_457_264: x64soft 35/35 checks,
render 35/35, x86p2002 (2002 physics) 22/22, its snapshot session included. The snapshot gates of `docs/snapshots.md`
13 on these engines (compute: every state of all 37 references, the edited continuations and the IPC mode on all 37;
render: read only on 37, continuations and pictures on 8) and the checks of 11.4 pass; the results are in
`docs/snapshots.md`, section "Built". Not rerun on these builds: GATE A against plain SimTool and GATE X (the
byte-equality with the builds below stands for both), `events_vs_retail.py`, the render engine's snapshot and
picture gates on Linux (the Linux results of these engines are in `docs/snapshots.md`, "Built").

Builds with the `followers` count (section 3.2) `bts-x64soft-ba5ba279-bd37c8d6`, `bts-x86p2002-ba5ba279-5db8de66`
and `bts-render-ba5ba279-0b70c1e8`, 2026-12-08, fresh builds (`runtime/engine/final5`): they replace the builds with
patch `0008` below. Every id changed because `proto/bts_proto.h` and the common host file are in every flavour's
hash. No repository path in any of the three engines. `gate_host.py` (exit 0 on each) on x64soft, render NULL, x86
source and x86 2002: GATE R 32/32, GATE B finish 32/32, SR 32/32, events 32/32. Against the runs of the builds below,
on each of the four: `trace.bin` with byte 51 (`followers`) masked, `events.bin`, `level.bin`, the text trace and
`done.json` (timings aside) byte-equal on 37/37, and the count is the same in all four on 37/37; against the real
game's per-frame count it is equal on every frame of the 32 finished records (3.2). `scripts/gate_reference.py`
through the CLI: PASS 37/37 (CLI = batch 37/37, retail 32/32 judged; HS collected = `hs_mod` 32, total = `hs` 32) on
x64soft, on x86p2002 with `--backend phys2002` and on render. Not rerun on these builds: GATE A against plain SimTool
and GATE X (the byte-equality with the builds below stands for both), `events_vs_retail.py`.

Builds with patch `0008` (section 2.4) `bts-x64soft-ba5ba279-90fbb035`, `bts-x86p2002-ba5ba279-4eb67969` and
`bts-render-ba5ba279-b9773960`, 2026-12-08, fresh builds (`runtime/engine/final4`): they replace the recipe-2 builds
below. Every id changed because `0008` is a common patch; the host change of the same step (the menu stopgap
removed, 11.2) is in the render flavour's host files only. No repository path in any of the three engines.
`gate_host.py` (exit 0 on each): x64soft GATE A 37/37, GATE R 32/32, GATE B finish 32/32, SR 32/32, events 32/32;
x86 source and render NULL the same plus GATE X 37/37 and byte-equal to x64soft on 37/37; x86 2002 GATE A, R and B
the same. `events_vs_retail.py`: 32/32 events and HS equal on each. Against the recipe-2 builds' runs (final3) the
four runs and x64soft with `--screen-modes 5` are byte-equal on 37/37 (`trace.bin`, `events.bin`, `level.bin`): the
patch changed no output of the simulation. `scripts/gate_reference.py` through the CLI (built from commit
`3542403`): PASS 37/37 (CLI = batch 37/37, retail 32/32 judged) on x64soft, on x86p2002 with `--backend phys2002`
and on render; against final3's runs the summary fields are equal and the batch and CLI files byte-equal on 37/37
for each flavour. The checks of 11.4 pass (drawing every tick 6/6, the view draw rule 6/6, 4/4 identical pictures in
3 processes, SR08 with `--screen-modes 5`), and the 16 pictures of those view runs are pixel-identical to final3's;
the pictures that change are the pause menu's (11.4).

Recipe 2 builds (section 1, the path trims) `bts-x64soft-ba5ba279-d52a3ee4`, `bts-x86p2002-ba5ba279-7af79aa6` and
`bts-render-ba5ba279-037907d3`, 2026-12-08: they replace the gated final2 builds `bts-x64soft-ba5ba279-1105411b`,
`bts-x86p2002-ba5ba279-7357b36c` and `bts-render-ba5ba279-bb22fa45`, built from the same sources with only the
trims and `/PDBALTPATH` added. `gate_host.py` (exit 0 on each): x64soft GATE A 37/37, GATE R 32/32, GATE B finish
32/32, SR 32/32, events 32/32; x86 source and render NULL the same plus GATE X 37/37 and byte-equal to x64soft on
37/37; x86 2002 GATE A, R and B the same, equal to x64soft except `ivp_time` of frame 0's record (as before).
`events_vs_retail.py`: 32/32 events and HS equal on each. The same four runs, and x64soft with `--screen-modes 5`,
made the same day with the final2 engines: `trace.bin`, `events.bin` and `level.bin` byte-equal on 37/37 in all
five. `scripts/gate_reference.py` through the CLI: PASS 37/37 (CLI = batch 37/37, retail 32/32 judged) on x64soft,
on x86p2002 with `--backend phys2002` and on render; against the same runs with the final2 engines and the same CLI,
the summary fields (trace hash, finish frame, SR, end reason, frames) are equal and the batch and CLI files
(`trace.bin`, `events.bin`, `level.bin`, the trace texts) byte-equal on 37/37 for each flavour. The checks of 11.4
pass as well (drawing every tick 6/6, the view draw rule 6/6, 4/4 identical pictures in 3 processes, SR08 with
`--screen-modes 5`), and the 12 pictures of the view runs are byte-equal to those of the final2 render engine. Not
re-run: `drive_host.py`, which fails the same way on the final2 and the recipe-2 engines (the engine refuses its
shared block as "not a version 3 block"; the script writes `PROTO = 2` into the block's header, while the host
requires protocol 3; fixed with the snapshot protocol, whose builds above pass it), and the comparison of
`--screen-modes 5 --no-default-mat` with the earlier verify runs, whose outputs no longer exist.

Protocol 3 builds `bts-x64soft-ba5ba279-535005ae`, `bts-x86p2002-ba5ba279-42fcd085` and
`bts-render-ba5ba279-855f13f5`, 2026-12-07, fresh builds, default quirks (`gate_host.py` exit 0 on each):
x64soft **GATE A 37/37, GATE R 32/32; GATE B finish 32/32, SR 32/32, events 32/32**; x86 source and render NULL
the same plus GATE X 37/37 and byte-equal to x64soft on 37/37 (camera fields included); x86 2002 GATE A 37/37,
R 32/32, B 32/32/32, equal to x64soft except `ivp_time` of frame 0's record on every record (as before
protocol 3). Against the protocol 2 builds' outputs every record differs only in `camera_dir`, ExtraPoint's `a`
and the 9 finish platform meshes appended to `level.bin` (37/37 on each flavour). `events_vs_retail.py`: 32/32
events and HS equal on each. The render build with a window (`--render-off`, `--lookat-only`, drawing) is
byte-equal to x64soft on the 6 window records. SR01_1_14_457_264's TraceHash is `9457cc005e379549`.

Builds `bts-x64soft-ba5ba279-fd3222d7` (with `0003` and `0004`, section 9) and `bts-x64soft-ba5ba279-01b880da`
(also `0005`, 9.5) give outputs byte-equal to those of `b9d470fc` below on all 37 records, so the table holds for
them.

Build `bts-x64soft-ba5ba279-b9d470fc` (with the TT Extra patch, section 7), 2026-12-07 (`gate_host.py` exit 0):
**GATE A 37/37, GATE R 32/32; GATE B finish 32/32, SR 32/32, events 32/32**; headless HS equal to retail on all 16
judged HS records. Against the run of build `8f7bba21` (before the patch) `level.bin` and the text traces are
byte-equal on all 37 records, and `compare_records.py` finds only `points` different (on the 18 HS records and SR04,
SR05, SR07); `events.bin` differs in the ExtraPoint events only. drive_host.py on SR06_1_36_163_132 and on
HS01_4736_1_32_258: PASS. The GATE A and TraceHash statements of the earlier builds hold, since the traces are
unchanged: TraceHash: the 37 hashes equal those of an earlier build's run. `--stop-at-gameover` on SR03_1_46_066_240,
SR08_1_59_626_264 and SR09_1_29_321_264 (build `8f7bba21`): end reason GAMEOVER at 18909, 14745 and 18350, retail's
GameOver frames, with retail's SR.

| Record | Judged | GATE A (plain lines) | Finish host / retail | SR host = retail | Tail | HS host / retail | Events differing from retail (host / retail count, first retail-only / host-only frame) |
|---|---|---|---|---|---|---|---|
| HS01_4736_1_32_258 | yes | PASS (23418 + 1) | 23430 / 23430 | yes | 3 / 3 | 4396 / 4396 | none |
| HS01_4738_1_31_317 | yes | PASS (23238 + 1) | 23250 / 23250 | yes | 3 / 3 | 4398 / 4398 | none |
| HS01_4740_1_30_344 | yes | PASS (25360 + 1) | 25372 / 25372 | yes | 3 / 3 | 4400 / 4400 | none |
| HS01_4741_1_29_696 | yes | PASS (25137 + 1) | 25149 / 25149 | yes | 3 / 3 | 4401 / 4401 | none |
| HS02_5874_2_02_751 | yes | PASS (30831 + 1) | 30840 / 30840 | yes | 3 / 3 | 5194 / 5194 | none |
| HS02_5885_1_57_481 | yes | PASS (32495 + 1) | 32504 / 32504 | yes | 3 / 3 | 5205 / 5205 | none |
| HS03_4906_1_56_934 | yes | PASS (29488 + 1) | 29497 / 29497 | yes | 3 / 3 | 4606 / 4606 | none |
| HS04_6925_2_27_295 | yes | PASS (39784 + 1) | 39793 / 39793 | yes | 3 / 3 | 5205 / 5205 | none |
| HS04_6925_2_27_295_esc | yes | PASS (40908 + 1) | 40917 / 40917 | yes | 3 / 3 | 6525 / 6525 | none |
| HS05_5046_2_26_749 | yes | PASS (36186 + 1) | 36195 / 36195 | yes | 3 / 3 | 4546 / 4546 | none |
| HS06_5156_2_31_949 | yes | PASS (41483 + 1) | 41492 / 41492 | yes | 3 / 3 | 4196 / 4196 | none |
| HS07_5008_2_35_802 | yes | PASS (42685 + 1) | 42694 / 42694 | yes | 3 / 3 | 4308 / 4308 | none |
| HS08_5721_3_09_448 | yes | PASS (52557 + 1) | 52566 / 52566 | yes | 3 / 3 | 4681 / 4681 | none |
| HS09_6170_2_04_662 | no | PASS (31762) | -1 / - | 38962.499 / 39149.999 | 0 / 0 | 2322 / - | BALLNAV 14/14 (8784 / 8779); CAMNAV 8/8 (8784 / 8779); DEATH 4/4 (8784 / 8779); GAME_OVER 1/1 (13736 / 13691) |
| HS10_5523_2_48_443 | yes | PASS (46487 + 1) | 46496 / 46496 | yes | 3 / 3 | 4403 / 4403 | none |
| HS11_6040_2_59_745 | yes | PASS (49480 + 1) | 49489 / 49489 | yes | 3 / 3 | 4820 / 4820 | none |
| HS12_9670_4_24_849 | yes | PASS (65234 + 1) | 65243 / 65243 | yes | 3 / 3 | 7930 / 7930 | none |
| HS13_8484_4_17_833 | no | PASS (63269 + 1) | 63278 / - | 257708.324 / 201158.326 | 3 / 0 | 6984 / - | BALLNAV 21/30 (44804 / 51260); BALL_CHANGE 7/6 (- / 51859); CAMNAV 1/12 (44804 / -); DEATH 0/6 (44804 / -); EXTRA_LIFE 3/2 (- / 45578); EXTRA_POINT 90/65 (- / 43942); GAME_OVER 0/1 (54551 / -); SECTOR 4/3 (- / 52448) |
| SR01_1_14_457_264 | yes | PASS (20575 + 1) | 20587 / 20587 | yes | 3 / 3 | 1452 / 1452 | none |
| SR01_1_15_797_240 | yes | PASS (19036 + 1) | 19048 / 19048 | yes | 3 / 3 | 1749 / 1749 | none |
| SR01_1_16_726_240 | yes | PASS (19429 + 1) | 19441 / 19441 | yes | 3 / 3 | 1747 / 1747 | none |
| SR02_1_28_992_264 | yes | PASS (24385 + 1) | 24394 / 24394 | yes | 3 / 3 | 1422 / 1422 | none |
| SR02_1_33_070_240 | yes | PASS (23161 + 1) | 23170 / 23170 | yes | 3 / 3 | 1613 / 1613 | none |
| SR03_1_36_884_264 | yes | PASS (26472 + 1) | 26481 / 26481 | yes | 3 / 3 | 1806 / 1806 | none |
| SR03_1_46_066_240 | no | PASS (28230) | -1 / - | 63187.498 / 63187.498 | 0 / 0 | 873 / - | none |
| SR03_1_50_730_264 | yes | PASS (30126 + 1) | 30135 / 30135 | yes | 3 / 3 | 1678 / 1678 | none |
| SR04_2_04_431_264 | yes | PASS (33741 + 1) | 33750 / 33750 | yes | 3 / 3 | 2391 / 2391 | none |
| SR05_2_10_850_264 | yes | PASS (35442 + 1) | 35451 / 35451 | yes | 3 / 3 | 2518 / 2518 | none |
| SR06_1_29_838_264 | yes | PASS (24613 + 1) | 24622 / 24622 | yes | 3 / 3 | 1820 / 1820 | none |
| SR06_1_36_163_132 | yes | PASS (13196 + 1) | 13205 / 13205 | yes | 3 / 3 | 2047 / 2047 | none |
| SR06_1_36_602_132 | yes | PASS (13254 + 1) | 13263 / 13263 | yes | 3 / 3 | 1946 / 1946 | none |
| SR07_2_05_840_264 | yes | PASS (34110 + 1) | 34119 / 34119 | yes | 3 / 3 | 2088 / 2088 | none |
| SR08_1_59_626_264 | no | PASS (43573) | -1 / - | 40287.878 / 40287.878 | 0 / 0 | 919 / - | none |
| SR09_1_29_321_264 | no | PASS (30324) | -1 / - | 53962.121 / 53962.121 | 0 / 0 | 992 / - | none |
| SR10_2_24_432_264 | yes | PASS (39139 + 1) | 39148 / 39148 | yes | 3 / 3 | 1311 / 1311 | none |
| SR11_2_00_382_132 | yes | PASS (16766 + 1) | 16775 / 16775 | yes | 3 / 3 | 1879 / 1879 | none |
| SR12_2_12_823_240 | yes | PASS (32744 + 1) | 32753 / 32753 | yes | 3 / 3 | 1434 / 1434 | none |

Not judged records: the SR column gives host / retail. Events are compared up to the retail run's end. "+ 1": the host's extra BML+ finish-frame line. HS13_8484_4_17_833 finishes in the host (63278) where the retail run ended in GameOver; HS09_6170_2_04_662's deaths and GameOver come 5-45 frames earlier than retail's (its retail environment replaced physics modules).

## 6. Speed

Measured on the development PC (Windows 11, MSVC RelWithDebInfo, build `6186fff6`, whose per-frame code is the final
one's; other projects' processes running), one process at
a time, three runs each (frames per second of the run loop: the host's with every trace field, events and the SR
tail; plain SimTool's `--tas` line):

| Record | Frames | Host (all fields) | Plain SimTool `--tas` |
|---|---|---|---|
| SR01_1_14_457_264 (264 fps) | 20 587 | 10 400-10 640 | 9 940-10 240 |
| SR06_1_36_163_132 (132 fps) | 13 205 | 5 170-5 380 | 4 890-5 290 |
| HS12_9670_4_24_849 (264 fps) | 65 243 | 4 680-5 000 | 4 700-4 890 |

The host is as fast as plain SimTool: the readers cost less than the run-to-run noise. A 264 fps level takes 2 s
(level 1) to 13.5 s (level 12) here, so the design's one-second estimate (8.4) does not hold on this machine.
Boot to LOADED (engine start, base.cmo, 400 boot ticks, level load, 34 hidden ticks): 0.20-0.26 s in batch
(`boot_seconds`), 0.22-0.24 s from process launch to LOADED over IPC (drive_host.py).

The x86 build (section 8), measured the same way later the same day, with the x64 host again as the baseline of that
session (builds `bts-x86p2002-ba5ba279-27540137` and `bts-x64soft-ba5ba279-8f7bba21`, host frames per second, all
fields):

| Record | x86, 2002 DLL | x86, source physics | x64, source physics |
|---|---|---|---|
| SR01_1_14_457_264 | 23 260-23 890 | 7 500-7 690 | 11 580-11 740 |
| SR06_1_36_163_132 | 15 870-16 980 | 3 420-3 440 | 5 900-5 930 |
| HS12_9670_4_24_849 | 12 410-15 970 (one run 7 770, its boot 0.81 s: disturbed) | 3 070-3 200 | 5 380-5 470 |

The 2002 DLL (hardware x87 arithmetic) runs 2-3 times as fast as the x64 x87-soft build; the x87-soft source physics
on x86 runs at about 0.6 times the x64 speed. Boot to LOADED in batch: 0.175-0.185 s with the 2002 DLL (the sha256
check included), 0.23-0.25 s with the source physics on x86.

The TT Extra patch (section 7) runs the score balls' arithmetic on the x87 model every frame. Measured the same way
(two runs each, alternating, other agents' processes running), x64 host frames per second before / after the patch
(builds `8f7bba21` / `b9d470fc`): SR01_1_14_457_264 10 040-10 220 / 9 110-9 270, HS12_9670_4_24_849 4 480-4 670 /
3 740-4 290, so about 8-15 % slower.

The `followers` count (section 3.2) costs less than the run-to-run noise. HS12_9670_4_24_849 (65 243 frames), final4
builds against `bts-x64soft-ba5ba279-bd37c8d6` / `bts-x86p2002-ba5ba279-5db8de66`, alternating, one process at a time,
other jobs' processes running: x64 4 runs each 3 810-5 401 / 4 257-5 379 frames per second (without the first,
disturbed pair: 5 068-5 401 / 5 101-5 379); x86 with the 2002 DLL 3 runs each 11 713-13 541 / 13 019-13 440.

## 7. Known limits

- **ExtraPoint and Points (fixed, 2026-12-07).** Before the TT Extra patch the ExtraPoint events differed from retail
  on all 16 judged HS records and on SR04, SR05, SR07, and the headless HS on 6 of the 16 (by 20-40). The host's
  event reporting was not the cause: compared with Ballrain's retail per-frame observations of the same records
  (`runtime/datasets/tas-v1/<record>/raw.npz`, SCOR points and WTCH positions of the watched `P_Extra_Point*`
  objects), the Points cell itself changed on other frames, and the small balls were elsewhere.
  - Mechanism (level scripts, SimTool `--dump-script`): `P_Extra_Point_MF Script` drives one TT Extra block
    (TT_Gravity_RT.dll). While the player is within 80 units (TT Scaleable Proximity) its six small balls orbit the
    score ball, each frame rotated by Rotationspeed x time about a fixed axis and put back at radius 2. Within the
    activation distance the block outputs Activated (+100 through Send Message Extrapoint), the balls fly away for
    1 s, then each is pulled towards `Ball_Pos_Frame` with Force, Damping 0.95 and is collected (Hit, +20) once its
    squared distance is at most `Extra_Points CollDistance` (4).
  - First departure (HS01_4736_1_32_258): every small ball of instance 001 is equal to retail until frame 5778
    (observation n = 5779), its first orbit step, where retail and host move it the same distance in opposite
    directions (Ball1001 x: retail -177.6951, host -177.6118, from -177.6535). The other instances depart at their
    own first orbit step (6090, 7192, 7257).
  - Cause: the 2002 `VxMath.dll` `Vx3DMatrixFromRotation` (RVA 0x1AF90) is the transpose of the inline one in the
    Ballanced VxMath (its m[0][1] is xy(1-c) - z s), so the reimplementation turned the balls the other way; the
    phase at activation, and so the whole follow path and the collection frames, differed. Below that, the rest of
    the 2002 arithmetic: the axis normalised by `VxVector::Normalize` (RVA 0x2C00), which on an SSE CPU scales by
    `rsqrtss` of the squared length; fsin / fcos and the products as in the DLL; and in TT_Gravity_RT.dll the idle
    step (0x10002400: length on the stack, x and y times 1/length stored before doubling), the fly-away step
    (0x10002870), the follow step and the collection test (0x10002A50, 0x10002360: the squared distance compared on
    the stack) and the force spread at initialisation (0x10001AC0), each read from the DLL with capstone.
  - Fix: common patch `0002`, in the pinned tree since `63b47785` (section 1), runs those steps as the DLL does on the IVP x87
    model under `VX_X87_GAME`, so only the headless engine changes; the generic `Vx3DMatrixFromRotation` is left as
    it is for its other callers (below).
  - Assumption: `rsqrtss` gives different bits on different CPU vendors, so retail's own orbits depend on the CPU.
    The patch uses an Intel CPU's values for TT Extra's six fixed axes (0x3F7FF000 for squared length 1, 0x3F800800
    for the other two lengths). Basis: with them the first orbit step of HS01_4736_1_32_258 equals retail's WTCH
    bits; with an exact normalisation (scale 1) it differs by about one float step at that frame.
  - Result (build `b9d470fc`): the small balls' positions equal retail's WTCH bit for bit on every observation of
    HS01_4736_1_32_258 through n = 23429 (a diagnostic build; the last observation, n = 23430, differs for the two
    instances still following the ball, not examined: Ballrain may take it after the SR tail frames); ExtraPoint
    events equal retail on 32 of 32 judged records (13 before); headless HS equal on 16 of 16 judged HS records (10
    before); the Points cell equal to retail's on every frame on
    17 of 32 judged records (11 before; the rest is the next item). Not judged: HS09_6170_2_04_662's 22 ExtraPoint
    events now equal retail's; HS13_8484_4_17_833's are equal up to its ball divergence at 42749. Traces, level blob
    and the other events are unchanged (5.1). Cost: one host run is about 8-15 % slower (section 6).
- **The impact system's push limit (fixed, 2026-12-16).** A record on a custom map (New World, level 5's place, 72 469
  frames) split from the 2002 DLL at frame 68 379 with the ball's own state equal up to then: it landed on one of the
  stone balls of sector 6, which were elsewhere. All thirteen stone balls drop into cradles of two rails
  (`A_Stopper_.013`) when the sector starts and differed from frame 67 995, the first landing. The landing's impact
  system (`IVP_Impact_System::init_and_solve_impact_system`) pushes the wedged ball from rail to rail until its limit,
  and the last push decides which way the ball leaves. Logged in both physics, the first 10 015 contact values of that
  frame (`calc_coll_distance`) were equal; then the reconstruction stopped one push earlier. The 2002 DLL tests
  `sum_of_pushes > 5000` and then deletes the start mindist (a virtual delete of its first argument, which the
  reconstruction's signature lacks); the reconstruction tested `>= 5000` and kept the mindist (its comment: the caller
  retains ownership). Fix: patch `0011`, since moved into the pinned tree (section 1). Result: the record's ball trace on all 72 469 frames, its events and
  its SR timer at the end (597 691.64 ms) are now the 2002 DLL's on x64soft and in the x86 build's source physics; a
  snapshot gate across the landing (`--ss-gate`, the 17 states from frame 66 481 to 70 321) restores and continues
  equal to the straight run. The 37 reference records do not change: their outputs are byte-equal before and after
  (5.1).
- **Points one frame late in retail at exact multiples of 500 ms** (not fixed). On 15 of the 32 judged records Points
  differ from retail's on 1 or 2 frames, never in events or HS: the host takes a time point off one frame before
  retail. `Gameplay_Energy`'s Timer subtracts the next threshold from TT_Timer's elapsed time and tests the result
  `>=` against the Test block's B operand, which is not connected. Replaying the host's float sum of the frame
  deltas, every one of these frames (18 over the 15 records) is a frame where elapsed minus threshold is exactly 0
  (for example 102000.0 - 102000.0), and no other decrement differs. The 2002 `Logics.dll` Test (RVA 0x3A80) reads
  an operand only when it has a source and never initialises its two float slots, so retail compares against
  whatever is on the stack there; Ballanced's Test starts both at 0 and fires. Measured on 2026-12-30
  (`docs/retail-differences.md` 1): retail's slot holds the preceding subtraction block's object pointer, a tiny
  positive value as a float, on every one of the about 940,000 executions over 30 records, so the outcome is stable
  in ordinary play and flips only when the path of execution changes (single-stepping). Not changed. Effect:
  one frame of Points, one point lower than retail's, after which both agree again.
- The other 19 call sites of the Ballanced `Vx3DMatrixFromRotation` (CK3dEntity::Rotate, CKCamera, Rotate Around
  Object, the mesh modifiers, ParameterOperations, PMS Meshdeform...) were not compared with the 2002 binaries. If
  their 2002 counterparts use the transposed 2002 function too, they may turn the other way here; no ball trace
  shows it (GATE R), and Ballrain's camera and decoration residuals (`docs/headless.md` 7.1) were not re-checked.
- `ball_order` other than `ckid` is refused at LOAD.
- LEVEL is sent during the first RUN, not after LOADED (section 2.3).
- The level blob's player-ball matrices are taken before the ball is placed; `ball_name` is `0xFFFFFFFF` in the
  records before the blob exists.
- Contact pressure reads 0 on part of the contacts while the ball clearly touches (Ballrain's FRCP finding; 2 130 of
  13 506 stored contacts on SR01_1_14_457_264); it is reported as read.
- The Unix socket and POSIX shared memory paths compile into the host and the driver but have not been run (only
  Windows was tested). The block's `cancel_run_id` path is implemented but only the CANCEL message was tested.
- Snapshots are not part of this host yet.
- The x86 build's limits are in section 8.6.

## 8. The x86 build with the 2002 physics_RT.dll (`x86p2002`)

Design 8.1's last paragraph: a Windows x86 build of the same host that runs the retail 2002 `physics_RT.dll`
(sha256 `e72e4afc…`) in place of the source physics. The CK side (scripts, matrices, cameras, BuildingBlocks) stays
the Ballanced sources, as in the x64 build. Ported from Ballrain at commit `fc40c8e`: `headless/patches/0003-hlwin-phys2002.diff`,
`headless/src/phys2002.cpp` / `.hpp`, `BallrainIO/src/Ivp2002.h` and the 2002 readers of `headless/src/ballrain_agent.cpp`
(Ballrain `headless/README.md` "Windows x86", `docs/headless.md` 13).

### 8.1 Build and files

`python engine/build/build_engine.py --flavour x86p2002` (needs `BTS_VCPKG_INSTALLED_X86`; vcvars `amd64_x86`), the
same sim-only x87 SOFT recipe for x86. Output: `runtime/engine/x86p2002/build/BallanceMMOServer/BallanceMMOSimTool.exe`,
build id `bts-x86p2002-<BallanceMMO commit>-<hash>`.

- `engine/patches/x86p2002/0001-phys2002-dll.diff` (after the common patch): CMake adds `sim/phys2002.cpp` and
  `BTS_PHYS2002_HOST` to `BallanceMMOSim`; `headless_engine.cpp` registers the 2002 DLL as the `physics_RT` static
  plugin instead of the source one when the host selected it, sets the x87 to 24-bit precision at context creation
  (the state Player.exe's D3D8 device leaves; the DLL raises it to 64 bits at its first hull) and accepts the DLL's
  manager; `headless_engine::physics()` and `CKIpionManager::GetManager` return null while the DLL is loaded (the
  manager under that GUID is the DLL's, another class); `CK3dEntity::GetOrientation` normalises with the x87
  Normalize of the 2002 CK2_3D (the DLL's Set Physics Hinge calls it; the source physics does not, and the source
  mode's traces are byte-equal to x64's, 8.4). Ballrain's `sim_tool.cpp` hunks (SimTool `--tas` on the DLL) are not
  ported: plain SimTool in this build runs the source physics.
- `engine/host/x86p2002/` (copied for this flavour only): `phys2002.h` / `.cpp` (loader, image patches, readers),
  `ivp2002.h` (the DLL's memory layout).

### 8.2 Choosing the physics, HELLO

- `--physics 2002`, the default of this build: `GAME/BuildingBlocks/physics_RT.dll` (made absolute). Its sha256 must
  be the 2002 file's; any other file, or none, fails the load (batch: exit 1, `phys2002: <path> has sha256 <x>, want
  e72e4afc…` or `<unreadable>`; IPC: LOADED `ok` 0 with that error). There is no fallback to the source physics.
- `--physics source`: the source x87-soft physics in the same binary. The x64 build has only that (`--physics 2002`
  there: exit 2).
- HELLO: `BTS_ENGINE_PHYS2002` (else `BTS_ENGINE_X87_SOFT`), `pointer_bits` 32, `build` `bts-engine phys2002 <build
  id>`, `physics_sha256` the sha256 of the file at that path, computed before HELLO, so a core sees a wrong file
  before it sends LOAD; the core refuses a PHYS2002 engine whose `physics_sha256` is not the 2002 file's. `--root` is
  made absolute at the start, so a relative root gives the same path (and `done.json` the same hash) after the
  engine has changed into `GAME/Bin`.
- The retail `GAME/Bin/VxMath.dll`, whose `VxQuaternion::FromMatrix` the DLL is given, is hash-checked like the DLL
  before it is loaded (sha256 `bd17dddb…`, the retail file; assumption: every retail copy has this one). A contact
  partner read from the DLL's memory is used only if it is one of the context's live 3D entities. Batch `done.json` gains `physics` (`2002` / `source`) and `physics_sha256`, also on x64.

### 8.3 What the 2002 mode does differently

- **Loader** (Ballrain's): sha256 check, `LoadLibraryEx(DONT_RESOLVE_DLL_REFERENCES)`, the import table filled by
  hand (CK2 / VxMath names to thiscall shims over the static Ballanced CK2 and VxMath, `VxQuaternion::FromMatrix` to
  the retail `Bin/VxMath.dll`, MSVCRT and KERNEL32 to the system DLLs), DllMain, registration. The mapped image is
  patched after its original bytes are checked (the file is never changed): the ball-pair compare at RVA 0x164C1
  calls a CK-id key (as the source build's `bmmo_ball_order_key`; other ball orders are refused as on x64), and
  three read-only observers at the contact point's `recalc_friction_s_vals` exit, constructor exit and destructor
  entry copy the contact normal and point, which the 2002 contact point does not keep; and Physicalize's read of its
  local 2 (RVA 0x28E1) calls a shim that copies at most 4 bytes (8.5, not in Ballrain's loader). Left out of Ballrain's
  loader: the selection by environment variables, the switchable key, and the rollback of a failed load (the
  process ends instead).
- **Frame scheme**: run_tas's, with Ballrain's hl-win differences: no BMMO script patch (`set_random_patch` off: its
  blocks would reach the source manager), and the clock reset written into the DLL's memory (TASSupport's OnStart:
  base time, current time, last and next PSI, plus `next_movement_check` 4, `IVP_RAND_SEED` and the manager's delta).
- **Trace fields from the DLL's memory** (SEH-guarded reads, nothing called inside the DLL): `ivp_time` and the PSI
  count from the environment; the ball core's `pos_world_f_core_last_psi`, `q_world_f_core_last_psi`, `speed` and
  `rot_speed`; the friction contacts (partner via the other synapse's object's `client_data`, `now_friction_pressure`
  at +0x54, `last_gap_len` at +0x58, normal and point from the observers' copy, zero if there is none).
- **The ball's IVP object**: among the manager's movable objects (Ballrain's `FindBallReal2002`), else by walking
  the root cluster (Ballrain's `WalkCluster2002`) from `IVP_Environment::static_object`. The movable vector holds
  awake objects only, so with the vector alone (the first version) the IVP fields were missing on frames where the
  source physics has them: a few frames while the ball is placed at the level start (HS10_5523_2_48_443: 6 records, the first
  frame 909), the frame a trafo's new ball is physicalized (HS03_4906_1_56_934: 3 frames, the first at the ball
  change at 10338), and 2 529 frames of SR03_1_46_066_240 where the ball sleeps. `static_object` (+0x30) is not in Ballrain's tables: it is the 13th pointer of `IVP_Environment`
  in the IVP source, and the record comparison in 8.4 confirms it. Ballrain's agent instead caches the object and
  drops the cache from its Physicalize hook; the host has no hook, and a freed object can keep `client_data` ==
  ball for some frames, so it keeps no cache.

### 8.4 Gates

Build `bts-x86p2002-ba5ba279-db43527f` (with the level 9 fix, 8.5), 2026-12-07; `gate_host.py --plain` with
`--physics source --same-as` an x64 run of build `8f7bba21` (5.1; its outputs byte-equal to the 5.1 run's on all 37
records) and with `--physics 2002`; `compare_records.py` per record.

- **Source mode against x64**: GATE A 37/37, GATE X 37/37 (text traces byte-equal), and `trace.bin` (records),
  `events.bin` and `level.bin` byte-equal to the x64 run on all 37 records; GATE R 32/32, GATE B finish 32/32, SR
  32/32, events 13/32 (`gate_host.py` exit 0).
- **2002 mode against retail**: GATE A 37/37, GATE R 32/32 (every judged record's ball trace equals the retail trace
  through LevelFinish, every line present), GATE B finish 32/32, SR 32/32 (final, at LevelFinish, the tail), events
  13/32 with the same ExtraPoint differences as x64 (section 7); `gate_host.py` exit 0, every run exited 0. Not
  judged: SR03_1_46_066_240, SR08_1_59_626_264 and SR09_1_29_321_264 equal retail to its end (SR09: all 18 246
  retail lines, past the paper respawn at n = 14436, and retail's SR); HS13_8484_4_17_833 differs from 42749 and
  HS09_6170_2_04_662 from 7565, as on x64. The 35 records other than level 9 give `trace.bin`, `events.bin` and
  `level.bin` byte-equal to the earlier build `27540137`'s.
- **2002 records against source mode** (all 37): every field of every record is equal except `ivp_time` of frame 0
  (the clock before the reset, for example 6.5427082208916545 against 6.5427082083188); `events.bin`, `level.bin`
  and TraceHash are equal. So the 2002 DLL and the x87-soft physics give the same records on this data set,
  contacts and the level 9 paper respawns included.
- **CLI** (`scripts/gate_reference.py --backend phys2002`, docs/cli.md) on the two level 9 records: CLI = batch 2/2,
  both ending with GameOver (SR09 at n 18350, HS09 at 13691) as on x64.
- **drive_host.py** on SR06_1_36_163_132, both modes and x64: PASS (16 checks; HELLO flags 2 with sha256
  `e72e4afc…` / flags 1 with none, 32-bit). It needs a record that
  finishes: on SR09 its edit run (`STOP_AT_FINISH | WAIT_FOR_INPUT`) waits for input after the last frame, as
  section 2.3 says, and the driver times out.
- **Refusals**: a root whose `physics_RT.dll` is another file: batch exit 1 with the sha256 error; over IPC, HELLO
  carries `BTS_ENGINE_PHYS2002` and that file's sha256 and LOADED is `ok` 0 with the error. No file: the same with
  `<unreadable>`.
- **With the TT Extra patch** (section 7; build `bts-x86p2002-ba5ba279-5fcad645`, against the x64 build `b9d470fc`):
  source mode GATE A 37/37, GATE X 37/37, `trace.bin` and `events.bin` byte-equal to x64 on all 37, GATE R 32/32,
  GATE B finish, SR and events 32/32; 2002 mode GATE A 37/37, GATE R 32/32, GATE B finish, SR and events 32/32,
  `events.bin` and `level.bin` byte-equal to x64 on all 37 and every record equal to x64's except frame 0's
  `ivp_time` (all 37); drive_host.py PASS in both modes. Both gates exited 0 with every run exiting 0 (the level 9 fix, 8.5,
  is in this build).

### 8.5 Level 9: Physicalize's legacy local

Before the fix both level 9 records crashed with the 2002 DLL, as in Ballrain (`docs/headless.md` 13.3):
SR09_1_29_321_264 in frame index 14435, HS09_6170_2_04_662 in 9744, each at the first paper-ball respawn ("physicalize
new Ball", Ball_Paper branch), with an access violation reading 0x10 in `CKBehavior::Execute` (CKBehavior.cpp:389,
`m_Context` of a null `this`). The cause, read from the DLL's code with capstone and from the crash minidumps:

- `Gameplay_Ingame`'s New Ball / "physicalize new Ball" holds the one Physicalize instance with the old three-local
  layout: Convex Count, Ball Count, Shift Mass Center (a 12-byte vector, 0,0,0). The 2002 prototype declares four
  (Convex Count, Ball Count, Concave Count, Shift Mass Center). CK2 loads the instance's locals as saved and only
  renames local 2 to "Concave Count"; nothing converts it (Ballanced `CKBehavior::HierarchyPostLoad`).
- The 2002 Physicalize (RVA 0x26B0) reads local 2 into an int kept in its own argument slot (`lea eax, [esp+78h]`,
  `call GetLocalParameterValue` at RVA 0x28E1; the slot is the `CKBehaviorContext &` above the return address).
  `CKParameter::GetValue` copies the parameter's size, 12 bytes, so 8 bytes land in the caller's frame.
- In this engine the caller is Ballanced's `CKBehavior::ExecuteFunction`; those 8 bytes are its pushed cookie and
  its saved `edi`, and `CKBehavior::Execute` keeps `this` in `edi` (MSVC x86 build). `Execute` resumes with
  `edi` = 0 and faults at `mov eax, [edi+10h]`, Execute+0x108. The minidump of the gate's SR09 crash shows `edi` = 0 with `esi` intact.
- Retail: the measured basis is SR09's retail trace, which the fixed 2002 run equals on all 18 246 lines,
  including those after the paper respawn (8.4). Assumption: retail `CK2.dll` also keeps the 12-byte local (only
  Ballanced's load code was read); if it converted the local, the DLL would read Concave Count 0 all the same. In
  the reference runs (Player.exe with BML+, BallrainIO 0.3.1) BML+'s Physicalize hook calls the DLL: in the game
  copy's `BMLPlus.dll` the 8 extra bytes are the hook's pushed cookie (popped into `ecx`) and its saved `edi`,
  which the retail `CK2.dll` `ExecuteFunction` does not read before restoring its own, so there the overflow has no
  visible effect. Assumption: the reference copies had the same BML+ build as this game copy. Not checked: retail
  without BML+, where by the same arithmetic the 8 bytes would land on retail `ExecuteFunction`'s saved `edi` and
  `esi`.

The fix (`engine/host/x86p2002/phys2002.cpp`, image patch at RVA 0x28E1 after its 5 original bytes are checked): the
call goes to a shim that copies at most 4 bytes, the first ones of the value, so the DLL reads what the full copy
gives it (Concave Count 0; Shift Mass Center read from the missing local 3 fails and stays 0,0,0; Convex Count stays
1) and nothing outside its frame is written. Ballrain instead migrates the block to four locals in its Physicalize hook
(`docs/headless.md` 13.4); that creates a CK object at run time, which retail does not, and is not used here.
After the fix both records run to their end (30 332 and 31 770 records) and equal the source mode run field for
field (8.4). The source physics' Physicalize (Ballanced, every build) made the same 12-byte copy into its int
without crashing; `0005-physicalize-legacy-local.diff` bounds it the same way (9.5).

### 8.6 Limits of the x86 build

- Only Physicalize's local 2 read is bounded (8.5). Other reads of a legacy local by the 2002 DLL's blocks were not
  surveyed; none shows on the 37 records.
- `static_object`'s offset comes from the IVP source layout, not from a probe of the retail game; only the agreement
  of the records (8.4) supports it.
- Contact partners are taken from `client_data` without checking that the entity is alive, as the x64 host does.
- With the 2002 DLL the first frame's `ivp_time` (before the clock reset) differs from the source physics' (8.4).

## 9. Determinism: CK ids

A run's outcome depends on the input, the engine's sources and the game files, and on nothing in the process around
the game. The render spike found an exception: the render build with the NULL rasterizer and nothing drawn differed
from the x64soft build, so the outcome depended on what was linked into the binary (docs/render-spike.md 3). The cause
is the number of display modes the game sees, through the CK ids; it is fixed by
`engine/patches/common/0003-null-display-modes.diff`. Drawing moved the ids too, through the render manager's
"Default Mat"; `0004-default-mat-at-load.diff` fixes that. A sanitizer pass on Linux confirmed that the difference
does not depend on memory layout and found one latent memory error in the game logic, fixed by
`0005-physicalize-legacy-local.diff` without changing any output (9.5).

### 9.1 The display-mode count moves every later CK id

- At the first tick, base.cmo's `Default Level` script lists the display modes of render driver 0 into the
  `ScreenModes` array (`TT List ScreenModes`) and then adds a parameter column, `Not 4:3?` (`Array Insert Column`).
  `CKDataArray::InsertColumn` creates one `CKParameterOut` per row. They are destroyed later without
  `CK_DESTROY_FREEID`, and `CKObjectManager::UnRegisterObject` puts an id back on the free stack only with that flag:
  every row uses up one CK id for good.
- Driver 0 is the first hardware driver. The x64soft and x86p2002 builds have only the NULL rasterizer: 9 resolutions
  x 16 and 32 bits, 18 rows. The render build lists the bgfx driver first: without a window (SDL video not started)
  its 5 fallback resolutions, 5 rows; with a window the monitors' modes plus those, 28 rows on the development PC.
  Retail lists the modes of the player's D3D8 driver, so there is no single retail value.
- Every id taken fresh after that point moves by the difference; ids taken from the free stack do not. So the ids'
  values and their order change: on SR08_1_59_626_264, of 50 055 object registrations paired between the x64soft and
  the render build (5 rows), 42 266 had moved by 13, 7 768 kept their id and 21 moved otherwise; at engine tick 448
  (frame 13, the level load) the two runs already create objects in another order.
- How the ids reach the physics was observed, not proven by taking it away. `CKBehaviorManager` adds the objects
  activated in a frame from `m_BeObjectNextFrame` (an `XSHashTable` keyed by CK id, whose hash is the id) in that
  table's order, and sorts its list by priority with `XDeterministicQSort`, Ballanced's copy of the MSVC `qsort`,
  which is not stable. So objects of equal priority can run in an order that follows their ids. On SR08 (one dump)
  after frame 2513 the scripts of `P_Modul_30_MF`, `P_Modul_18_MF`, `P_Extra_Point_MF`, `P_Extra_Point_MF001`,
  `P_Modul_29_MF` and `P_Modul_01_MF` stood in another order in that list; at frame 2514 `P_Modul_41001`'s world
  matrix differed by one float step, and the ball parted at frame 7170. (The CK-id ball-pair key, section 2.1,
  and the level blob's entity order also follow the ids.)

How it was found: per-tick fingerprints of every CK object (id, name, class), every 3D entity's matrix and the CRT
`rand()` state, written by an instrumented copy of the exported tree, part first in the id-to-name map during the boot
ticks, with the same object count and the same `rand()` calls; a log of every object registration then shows the
x64soft build creating 18 unnamed parameters at the first tick where the render build creates 5, from
`ArrayInsertColumn.cpp`. The `rand()` calls only part after the ball has (frame 7197), and every target the two builds
share is compiled with the same flags and defines, so neither the CRT `rand()` state nor a different math path is the
cause.

Proof (all byte comparisons cover `trace.bin`, `events.bin` and `level.bin` of the 37 reference records):

| Run | Compared with | Byte-equal |
|---|---|---|
| render build, no window (5 rows), current tree before the fix | x64soft (18 rows) | 33/37: the ball on SR08 (from frame 7170) and HS09 (from 7564), one contact normal on HS07 (2 records) and SR09 (1 record) |
| the same, the bgfx driver's list replaced by the NULL rasterizer's 18 modes | x64soft | **37/37** |
| the same with a window (`--render 1280x720 --render-off`) | x64soft | **37/37** |
| x64soft with the NULL rasterizer's list cut to 5 modes, SR08 | render build, no window | equal |
| x64soft before `0002-tt-extra-x87.diff` (build `8f7bba21`), list cut to 5 modes | the same build with 18 | 33/37 |

So the mode count alone decides the difference, in either binary. The render spike's and its verify's larger count
(23 of 37 records differing, ExtraPoint events on 20) compared the render build, which had `0002-tt-extra-x87.diff`,
with a run of the x64soft build before that patch (`8f7bba21`): 21 of those records are the patch's own change of the
Points and ExtraPoint events (5.1), and SR08 and SR09 the mode count's.

### 9.2 Fix

- `0003-null-display-modes.diff`: `TT List ScreenModes` (the BuildingBlocks block and the copy the boot hotfix
  installs, `Player/src/Hotfix.cpp`) lists the modes of the NULL rasterizer, the software driver every Studio engine
  has, whatever driver it is asked for. The x64soft and x86p2002 builds see what they saw before (their only driver is
  that one), so their outputs do not change; the render build now sees the same 18 rows with or without a window and
  on any machine. Assumption: the retail runs of the reference records had an id layout that gives the same outcome
  as 18 rows. 18 is an assumed, consistent choice, not a measured one: GATE R passes 32/32 with 5, 18 and 28 rows
  (and 28 with the Default Mat), so the judged records do not choose. Only not-judged records separate the counts,
  and they disagree: the not-judged SR03, SR08 and SR09 equal retail to their last retail line with 18 rows; with
  5 rows SR08 leaves the retail trace at frame 7171. Against it: the not-judged HS09 (its
  retail environment replaced physics modules) equals retail to its end with 28 rows and the Default Mat, and leaves
  it at 7565 with 18; HS13 leaves it at 42749 with 18 and at 35831 with 28 and the Default Mat.
- `0004-default-mat-at-load.diff`: the render manager's "Default Mat" is made in `finish_load`, before the
  composition's first `Render()`. The composition load's `ClearAll` deletes the one made at start-up, and
  `GetDefaultMaterial()` makes a new one at the first draw of a mesh without a material, so a build that draws had one
  CK object more, from a moment that depends on what is drawn. Retail does the same as that lazy path in Ballanced's
  reading of `CK2_3D` (`RCKRenderManager`: made in the constructor, forgotten in `PreClearAll`, made again in
  `GetDefaultMaterial()`); since retail draws every frame, its Default Mat comes at its first such draw, which was not
  measured. Assumption: neither its moment nor its presence matters for the outcome of the reference records. Basis:
  with 18 rows the x64soft outputs with it made at load are byte-equal to those without it on the 37 records (9.3).
  The basis is narrow: in the render build before the fix (28 rows, a window) the same object moved HS09, HS13 and
  SR09, though made during the boot ticks or at load gave the same result.
- `ListDriver` still lists two drivers in the render build (bgfx and NULL) against one; it creates no CK object per
  row and changes no output on the 37 records.

### 9.3 Results

Builds `bts-x64soft-ba5ba279-fd3222d7`, `bts-x86p2002-ba5ba279-4cd1c5e3` and `bts-render-ba5ba279-83a61016` (both new
patches), fresh exports, 2026-12-07. "Byte-equal" covers `trace.bin`, `events.bin` and `level.bin` of all 37 records.

| Run | Compared with | Result |
|---|---|---|
| x64soft | x64soft before the fix (`b9d470fc`) | byte-equal 37/37; `gate_host.py`: GATE A 37/37, R 32/32, B 32/32 (finish, SR, events) |
| x86p2002, `--physics source` | x64soft | byte-equal 37/37; GATE A 37/37, X 37/37, R 32/32, B 32/32 |
| x86p2002, `--physics 2002` | x64soft | every record equal except frame 0's `ivp_time` (37/37, as in 8.4); events and level blob byte-equal; GATE A 37/37, R 32/32, B 32/32 |
| render, no window (NULL rasterizer) | x64soft | byte-equal 37/37 (before the fix: 33/37) |
| render, window, nothing drawn (`--render-off`) | x64soft | byte-equal 37/37 |
| render, window, only the target-camera turn (`--lookat-only`) | x64soft | `camera_dir` differs on 37/37, nothing else |
| render, drawing every tick at 1280x720 | x64soft | `camera_dir` differs on 37/37, nothing else |
| render, drawing every tick | `--lookat-only` | byte-equal 37/37 |
| `scripts/gate_reference.py`, x64soft | | PASS 37/37: CLI = batch 37/37, retail 32/32 (LevelFinish, SR, ball trace); the same with `b9d470fc` before the fix |
| `scripts/gate_reference.py --backend phys2002`, x86p2002 | | PASS 37/37: CLI = batch 37/37, retail 32/32 (no x86p2002 build of this tree without the fix was run) |

Against retail (`engine/spike/events_vs_retail.py`): events and headless HS equal on 32/32 judged records in every
run above, as before the fix. No reference outcome of the x64soft or x86p2002 builds changed. Repeatability: a second
drawing run of SR08_1_59_626_264, HS09_6170_2_04_662, HS13_8484_4_17_833 and HS04_6925_2_27_295_esc was byte-equal
to the first, and SR06_1_36_163_132 drawn three times gave byte-equal traces and pictures (docs/render-spike.md
3.5). `camera_dir` was the only difference drawing made: `Render()` turns target cameras (render-spike 3.3), which a
build that does not draw never does. Since protocol 3 `camera_dir` is the direction to the camera's target, read
without turning anything, and drawing changes no field (section 3).

### 9.4 Limits

- The behaviour manager's order still follows the CK ids, as in retail (where the 2002 `CK2.dll` keeps the same
  table and sort, assumed from Ballanced). Anything that creates or skips one CK object before or during a level
  (another block, a host or engine change, a different composition) can change the outcome of some records; run the
  gates after any such change.
- Retail's own outcomes then depend on the player's display-mode count, which may differ from 18. Not measured: the
  reference records' retail machines are unknown, and SR08 agrees with retail with 18 rows but not with 5.
- The sensitivity is record-specific: on the pre-fix render build, 5 rows moved 4 records (SR08, HS09, HS07, SR09),
  28 rows (a window on the development PC) moved one contact normal on HS11 only, and 28 rows with the Default Mat
  moved HS09, HS13, SR09 and HS11 (docs/render-spike.md 3.2).
- `TT Change Screen Mode` still takes driver 0's mode by the index the list gives; in the render build that is the
  bgfx driver's list, so a run that changes the screen mode may differ there; no output of the 37 records does.

### 9.5 Sanitizer findings

An AddressSanitizer and UndefinedBehaviorSanitizer build of the x64soft and render flavours ran on Linux (gcc, the
tree before `0003` and `0004`, all 37 records). It reproduced the difference between the two flavours exactly: the
same 4 records, frames and values as on Windows. Each flavour's outputs were byte-equal with and without the
sanitizers and to the Windows MSVC build's on all 37 records, and with glibc's heap perturbation on the three records
it was tried on (SR08, HS09, HS07). By tick 17 the render build's CK ids were 13 lower, which is 18 - 5
display-mode rows (9.1). So the difference is a function of what the code does, not of memory layout, the heap or
the compiler. None of the sanitizer reports is its cause.

| Report | Verdict | Basis |
|---|---|---|
| UBSan: invalid `ExtraState` value 7 in TT Extra's `ExecuteExtra`, on the frame its ON input activates it | Retail does the same; not changed | See below |
| ASan: 12-byte write into an `int` in Physicalize (`GetLocalParameterValue(2, &concaveCount)`), level 9 paper ball | Real and latent; fixed by `0005-physicalize-legacy-local.diff`; no output changes | See below |
| UBSan: signed overflow in `IVP_MM_CMP::calc_hash_index` (a hash of two pointers) | Benign; not changed | See below |
| UBSan: misaligned loads and stores in `VxTimeProfiler`, `CKStateChunk::ConvertFromBuffer` and `DatabaseManager::Load` | Benign; not changed | x86 and x64 allow them, and ARM64 allows them for plain loads. The profiler only measures time. |

A later AddressSanitizer and UndefinedBehaviorSanitizer build of x64soft with the snapshot host (gcc,
RelWithDebInfo, captures and restores on SR01, HS01 and HS09, the host before the named collision surfaces of
`docs/snapshots.md` 4b) reported nothing in the host files or in the code patch `0009` adds. In older engine code it also
reported, besides the rows above: an alloc-dealloc mismatch during the composition load (`CKFileObject::CleanData`
frees with `delete[]` a chunk `CreateCKStateChunk` made with `new`) and a null source to `memcpy` in
`CKStateChunk.cpp`. Not changed: a fix there would be a patch of its own.

The x64soft engine of the snapshot protocol (`bts-x64soft-ba5ba279-41699a95`, the same id as the Windows build; GCC
in the Linux build image, RelWithDebInfo, `-fsanitize=address,undefined -fno-sanitize=vptr`, ASan in recover mode,
leak detection off) ran the continuation gate with the witness on SR01_1_14_457_264, HS09_6170_2_04_662 and
HS11_6040_2_59_745 (3 gate processes each: 195 restores, 183 played and equal everywhere, 9 restored, 3 refused
forward, none lost or differing; read only on 3/3) and `gate_snapshot.py --ipc` on the same three (247 of 247
checks: restores, the stale-state case and edits through the control stream, a refused and a lost restore, the lost
engine exiting 0 at BYE without teardown). This was also the first run of `drive_host.py`'s POSIX path (a Unix
socket and POSIX shared memory). AddressSanitizer reported nothing. UndefinedBehaviorSanitizer reported only the
locations already listed above, in every process: TT Extra's `ExtraState` 7 (`Extra.cpp:919`), the IVP hash overflow
(`ivp_mindist.cxx:455`), the misaligned loads and stores in `VxTimeProfilerSDL3.cpp`, `CKStateChunk.cpp` (1424, 1533)
and `DatabaseManager.cpp:320`, and the null source of a `memcpy` in `CKStateChunk.cpp:1388`. Nothing in the host
files, in the code patch `0009` adds, or in the protocol code.

**TT Extra.** CK has one `CKBehaviorContext`, inside the `CKContext` (offset 0x1C0 in the retail `CK2.dll`).
- The retail `CKBehavior::ExecuteFunction` (0x240048C4) passes that struct to the building block's function.
- The retail `CKBehavior::CallCallbackFunction` (0x240049AE) writes `Behavior`, `CallbackMessage` and `CallbackArg`
  into the same struct and does not restore them. Ballanced's two functions do the same.
- The retail `TT_Gravity_RT.dll` Extra (0x10001640) passes the context pointer to ActivateExtra (0x10002030), then to
  ExecuteExtra (0x10002310). ExecuteExtra reloads `Behavior` from it, reads that behaviour's local 4 and runs the
  idle, activated or hit step for 0, 1 or 2, else nothing.
- ActivateExtra's `scene->Activate(script, TRUE)` runs the reset callbacks of the small balls' scripts. So on that
  frame ExecuteExtra reads the local 4 of the last behaviour called back (on SR08 a TT particle system's, value 7;
  by the prototype's declaration order its `Particle Rendering` setting) and runs no step. Assumption: retail's
  `CKScene::Activate` and the particle block's callback mask, which were not read, call back as Ballanced's do.

Passing the Extra's own behaviour down, as the report suggested, would run the state machine one frame earlier than
retail does. Retail agreement supports the assumption: ExtraPoint events equal retail on 32/32 judged records, and
the small balls equal retail's watched positions bit for bit (7).

**Physicalize.** This is the legacy local of 8.5. Local 2 of `Gameplay_Ingame`'s paper-ball Physicalize is a 12-byte
vector, and the full copy into the `int` wrote 8 more bytes into the block's frame.
- The bytes are 4-11 of the stored vector: zeros on level 9 (read in a debugger), and on every level by
  BallanceMMO's census of the block; not measured here on the other levels. Where they land depends on the
  compiler's frame layout. In the builds tested they changed nothing: the level 9 records equal retail's trace past the paper respawn
  (8.4), and equal the 2002 DLL's run field for field. A layout that put them on `convexCount` or `fixed` would
  change the paper ball.
- The report's second point is wrong. The mass-centre shift is not uninitialised: `VxVector()` sets (0,0,0), and the
  read of the missing local 3 fails and leaves it there.
- `0005` reads only the first `sizeof(int)` bytes of a larger local 2 (`GetConcaveCount`, used by the block and by
  its settings callback). This is the rule the x86 build's shim gives the 2002 DLL (8.5), whose runs equal retail on
  SR09 through all 18 246 retail lines.

**IVP hash.** `IVP_Diff_Hash` uses the hash only as the start of a linear probe.
- `check_element` compares keys exactly.
- The found elements are moved to the front of the vector in lookup order.
- So no result depends on which bucket a key lands in.
- The overflow is undefined behaviour in the language; MSVC and gcc wrap it.
- The outputs were byte-equal across MSVC, glibc and ASan heaps, whose addresses all differ.

Results, builds `bts-x64soft-ba5ba279-01b880da`, `bts-render-ba5ba279-d81e0ea1` and `bts-x86p2002-ba5ba279-1c15127b`
(`0001`-`0005`, fresh exports), 2026-12-07. "Byte-equal" covers `trace.bin`, `events.bin` and `level.bin` of all 37
records.

| Run | Compared with | Result |
|---|---|---|
| x64soft | x64soft `fd3222d7` and `b9d470fc` | byte-equal 37/37; `gate_host.py` GATE A 37/37, X 37/37, R 32/32, B 32/32 (finish, SR, events) |
| render, no window (NULL rasterizer) | x64soft `01b880da` | byte-equal 37/37; GATE A 37/37, X 37/37, R 32/32, B 32/32 |
| x86p2002, `--physics source` | x64soft `01b880da` | byte-equal 37/37; GATE A 37/37, X 37/37, R 32/32, B 32/32 |
| x86p2002, `--physics 2002` | x86p2002 `4cd1c5e3`, `--physics 2002` | byte-equal 37/37; against x64soft, every record is equal except frame 0's `ivp_time` (8.4); GATE A 37/37, R 32/32, B 32/32 |
| `scripts/gate_reference.py`, x64soft | | PASS 37/37: CLI = batch 37/37, retail 32/32 |
| `scripts/gate_reference.py --backend phys2002`, x86p2002 | | PASS 37/37: CLI = batch 37/37, retail 32/32 |

`events_vs_retail.py` gives 32/32 for events and 32/32 for headless HS on all four batch runs. No reference outcome
moved. An ASan and UBSan build of x64soft with `0001`-`0005` (Linux, gcc) ran HS09_6170_2_04_662 and
SR09_1_29_321_264, the two records that reach the paper ball's Physicalize. The stack-buffer-overflow is gone (the
build without `0005` reported it on SR09), the UBSan reports are those of the table above, and the outputs are
byte-equal to the Windows x64soft run's.

Not covered:
- The sanitizer runs had UBSan's `vptr` check off: it needs type information that `CKInterfaceManager` does not have.
- No MemorySanitizer run was made, so uninitialised stack reads are not covered.
- x86p2002 had no sanitizer run.
- The render flavour with `0003`-`0005` was not rebuilt on Linux. With `0005`, only x64soft on the two level 9
  records ran under the sanitizers.

## 10. Accuracy switches (quirks)

Every behaviour of the engine that changes a run's outcome against plain pinned SimTool or against retail, and is a
choice rather than the game itself, is listed here. The ones with a meaningful alternative are switches a record
sets (a "quirk"); the others are locked on with the reason, or are not quirks. The core's table
(`core/src/quirks.cpp`, `bts_quirk_at`) carries the same list with a one-line description and basis each, for the
GUI and `btstudio quirks`. The defaults are the default run: every gate result in this document before this section
is with them.

### 10.1 Switches

| Id | Default | What it does | Basis of the default; what is assumption | Set by |
|---|---|---|---|---|
| `legacy_edit` | on | Before the level loads, the first `Set Position` of `Ball_Explosion_Wood`, `_Paper` and `_Stone` is deactivated and its links go to one Nop, so the old ball's pieces are never physicalized (TASSupport legacy mode's `OnLoadScript`, SimTool's `apply_tas_legacy_edit`). | SimTool `--tas`'s default; the reference records pass with it (5.1). Off is the game without TASSupport's legacy mode. | `BTS_LOAD_LEGACY_EDIT`; `--tas-no-legacy` |
| `reset_precision` | off | The x87 model is reset to 24-bit precision at every level load, as BallanceMMO's hosts do. | Off is the 2002 game: 24 bits until the process's first hull, then 64 (BallanceMMO's TASX notes, `set_reset_precision_on_load`). | `BTS_LOAD_RESET_PRECISION`; `--tas-reset-precision` |
| `orig_random` | off | Keeps the engine's own `Random` blocks in the trafo explosion scripts instead of BallanceMMO's deterministic one (BallanceMMO design 9.10). The 2002 backend never patches them, so the switch applies to the source physics only. | Off is SimTool `--tas`'s default; the reference records pass with it. | `BTS_LOAD_ORIG_RANDOM`; `--tas-orig-random` |
| `view_update` | on in Studio | Turn the small score balls toward the camera every step, even without a picture. | The original game does this when drawing. Rounding can change the next position and, in an extreme case, the pickup frame. Off is faster. | Source engine only. `BTS_LOAD_VIEW_UPDATE` or `--view-update on` / `off` |
| `extra_x87` | on | TT Extra (the score ball's six small balls) computes as the 2002 `TT_Gravity_RT.dll`'s x87 code on the x87 model (section 7); off runs the Ballanced float code, the engine before `0002`. | The DLL read with capstone; ExtraPoint events equal retail on 32/32 judged records on, 13/32 off (section 7). Assumption: the retail machines had Intel CPUs, whose `rsqrtss` the orbit axes use. | `BTS_LOAD_EXTRA_X87`; `--no-extra-x87` |
| `default_mat` | on | The render manager's Default Mat is made when the composition loads (`0004`); off makes it only at the first draw of a mesh without a material, so never in an engine that does not draw. | Assumption: retail makes it at its first draw, which was not measured (9.2). On and off are byte-equal at 18 rows on the 37 records (the quirk switches' gate runs, 37 records, 2026-12-07). | `BTS_LOAD_DEFAULT_MAT`; `--no-default-mat` |
| `screen_modes` | 18 | Rows of the `ScreenModes` list that `TT List ScreenModes` writes (`0003`, 9.1). Each row uses up one CK id, so the count moves every later id and the order of equal-priority scripts. | Retail lists the player's own D3D8 driver modes, so the count is per machine and unknown for the reference records (9.4). 18, the NULL rasterizer's list, keeps SR08 on retail to its last line; 5 loses it at 7171; 28 with the Default Mat follows HS09 to its end, which 18 leaves at 7565 (9.2). 1..1024. | `screen_modes` in LOAD; `--screen-modes N` |

How the rows are made: the qualifying modes of the NULL rasterizer (9 resolutions x 16 and 32 bits, 18 rows) are
listed as before, and the block writes the count asked for, taking row r from mode `r mod 18`: fewer rows are the
first ones, more rows repeat the list from its start, so every row names a real mode (`TT Change Screen Mode` takes a
row's mode index). Assumption: only the count matters, not the rows' resolutions. Basis: rows 5 here equal the render
build's 5 bgfx fallback modes and rows 28 the development PC's 28 monitor modes on all 37 records (the quirk switches' gate runs, 37 records, 2026-12-07). After the
boot the `ScreenModes` array holds fewer rows (4 at 18; the boot scripts' later steps, not examined), but the ids
are used up when the column is added.

The switches reach the game per context, not through process globals: the host sets `engine_options`
(`screen_mode_rows`, `extra_x87`, `default_mat_at_load`, `0006`), `headless_engine::create` copies the first two to
the context's TT Interface Manager (`TTStudioSwitches`), where both copies of `TT List ScreenModes` and TT Extra read
them through `InterfaceManager::GetManager(context)`, and `finish_load` reads the third. The block also writes the
rows it listed back (`listedRows`), and batch `done.json` reports it as `screen_mode_rows`, with
`default_mat_present` (whether the Default Mat exists after the load), so a run shows that its switches took effect.

### 10.2 Locked on

| Id | What it does | Why it cannot be off |
|---|---|---|
| `physicalize_bounded_read` (source physics) | `0005`: Physicalize reads only the first 4 bytes of the paper ball's legacy 12-byte local 2 (9.5). | Off writes 8 bytes past an int on Physicalize's stack frame: undefined behaviour whose effect depends on the compiler's frame layout. The 2002 DLL with the same bound equals retail on SR09's 18 246 lines; no output moved (9.5). |
| `phys2002_bounded_read` (2002 DLL) | The image patch at RVA 0x28E1: the 2002 Physicalize's read of local 2 copies at most 4 bytes (8.5). | Off crashes the 2002 DLL at the first paper ball respawn on level 9 (8.5). |
| `crt_seed` | `srand(1)` after the engine starts (2.1). | Retail seeds `rand()` with the clock, which no run can repeat. The ball does not depend on it; decorations do. |

### Batch view policy

Studio stores `view_update` per record, default on. This applies to the source
physics engine and its Game View. The 2002 backend and the original game
keep their own behavior. The standalone batch default follows the requested
needs. Camera, picture or sound enables the update. Pure replay, simulation
and nothing leave it off and take the `nothing` library. Request `random`
explicitly when a simulation needs the shared sequence alone.
`--view-update on` or `--view-update off` overrides that default.

With the update enabled the camera follows its target and the score
sprites keep their child particle bounds. Supply at least the
`camera+random` libraries. A headless trace can skip the other sprite
bases. A picture or a reusable picture snapshot keeps them.
The shared headless engine uses the public CK2 view and sprite methods for undrawn frames.

### 10.3 Not quirks

- **Ball order** (`ball_order`, a record property, design 8.1): the ball pairs are ordered by CK id, in the source
  physics by `bmmo_ball_order_key`, in the 2002 DLL by the compare hooked at RVA 0x164C1. Other orders are refused at
  LOAD (not implemented).
- **The frame scheme** (2.1: 400 boot ticks, 34 offset ticks, the clock reset before frame 1 with
  `next_movement_check` 4 and seed 3560118427, `All_Gameplay->SetAsWaitingForMessages()` after each tick): SimTool
  `--tas`'s replay of TASSupport. LOAD has fields for them, but a record does not set them; changing them replays
  another game, not the same one more or less accurately.
- **The SR tail** (`sr_tail_max`, 32 frames): a measurement rule (BML+'s SR timer), which changes `sr_ms` and no
  frame of the trace.
- **The 2002 backend's reproduction of Player.exe** (8.1, 8.3): the x87 at 24-bit precision at context creation,
  `CK3dEntity::GetOrientation` normalising with the 2002 CK2_3D's x87 code, the read-only contact observers. They
  define that backend; no alternative has a basis.
- **The game side of plain SimTool** (`VX_X87_GAME` in VxMath, CK2_3D and TT_Toolbox, the boot hotfixes, the null
  managers): the pinned SimTool itself, the reference the host is gated against (GATE A).
- **Drawing** (the render build, render-spike): `Render()` turns target cameras; since protocol 3 no trace field reads
  the turned orientation (9.3). It is a property of the render mode, not of a record.
- **Not implemented**: the 2002 `Logics.dll` Test with an unconnected operand (section 7; retail's value is now
  measured, `docs/retail-differences.md` 1 says what a switch would be) and
  the 19 other callers of `Vx3DMatrixFromRotation` (section 7: not compared with the 2002 binaries). The second
  has no measured retail value to switch to; the first has one and is not a switch yet.

## 11. The picture mode (render flavour, the Game View)

The `render` flavour (docs/render-spike.md) has a picture mode for the GUI's Game View (design 10). The engine plays
the record as an ordinary IPC run (section 2.3) and draws only the frames the core asks for. Code:
`engine/host/render/studio_view.cpp`, which uses the spike module `studio_render.cpp` for `Render()`, the screenshot
read-back and the camera turn. `studio_host.cpp` is unchanged. The run is the record's: LOAD carries
its level, ball order and accuracy switches (section 10) like any other run.

### 11.1 Options and the view block

```sh
$ENGINE --studio-host --pipe NAME --shm NAME --root GAME --render 960x720 --view-shm VIEW     # what the core starts
$ENGINE --studio-host --batch ... --render 960x720 --view-frames 5000,15000 --view-dir DIR    # the same draw rule, PNGs
```

- `--view-shm NAME` maps a second shared block the core created, `bts_view_header` in `proto/bts_proto.h`: the
  picture size, the target frame, the mode, the quit flag and the core's heartbeat (written by the core); the engine's
  frame, the published count and two picture slots (written by the engine). Each slot is RGBA8 with alpha 255, row 0
  at the top, under a seqlock. `--render WxH` must give the block's size. The block has its own magic and
  `BTS_VIEW_VERSION` (1), which the engine checks; the protocol version stays 3 (proto/README.md). An engine without
  the picture mode stops at `--view-shm` ("unknown arguments"), and the core's message quotes that line.
- `--view-frames LIST` (batch): draw and save only these frames as `DIR/frame_<i>.png` (`--view-dir`, default the
  working directory at start-up). `--view-draw-every N` also draws every N-th frame without reading it back (a
  diagnostic for 11.3). `--view-ghost-test` draws 8 ghosts at the player ball in every frame drawn (11.5).

### 11.2 The draw rule

- Boot and hidden ticks (before frame 0) are not drawn (render-spike 9, recommendation 6).
- After frame i's tick, the engine draws and reads back only when i is the target. It then publishes the picture and
  stores i as its frame. On all other ticks, including boot, the host runs
  `UpdateViewWithoutDrawing` when enabled. A drawn tick calls `Render` alone.
  Both paths aim the camera before orienting visible score balls. The trace
  continues to report the direction to the target.
- When the run stops at LevelFinish or GameOver, the stopping frame's tick is followed by its after-tick hook like any
  other, so the core can draw the run's last frame by naming it as the target (a target past the end shows it).
- The core paces the run: it writes the target first, then raises `input_count` to target + 1. The engine waits at the
  end of its input (`BTS_RUN_WAIT_FOR_INPUT`), so playback, stepping and jumps forward are the same path.
- The read-back is the rasterizer's screenshot, requested from a post-sprite callback (render-spike 4.1), converted
  to RGBA. The frame-rate limit is off around `Render()`. Around every draw the root node's listed transparent
  objects get a fixed draw stamp (before: not seen in this draw; after: seen in the last one), because the render
  context's own draw count restarts every wall-clock second, so what a draw keeps does not depend on the time since
  the last draw (a snapshot restore can then put the list back; `docs/snapshots.md` item 23c). Nothing is hidden for the picture: the 2D frames are drawn
as the game's scripts show them (the main menu is closed at the load, 2.4; until patch `0008` the main menu's `M_*`
entities were hidden as in the spike).
- On Linux, when `WAYLAND_DISPLAY` is set and `SDL_VIDEO_DRIVER` is not, the engine uses X11 (XWayland) if `DISPLAY`
  is set; with Wayland alone it fails with a message (render-spike 6.2: the hidden window hangs on Wayland).

### 11.3 Posing

With `mode` = `BTS_VIEW_MODE_POSE` the engine stops simulating at its next tick and serves pose requests until quit:
the core writes a trace record, the engine sets the ball (the other ball types hidden), `InGameCam`, its target and the
sky box from it (render-spike 7), renders and publishes the picture as POSED. Moving bodies, the HUD and script
animations stay as they are in that process. A posing process never simulates again. It exits on quit, or when the
core's heartbeat has not moved for 60 s.

### 11.4 Gates (2026-12-07, builds `bts-render-ba5ba279-bb22fa45`, `bts-x64soft-ba5ba279-1105411b`, `bts-x86p2002-ba5ba279-7357b36c`, 960x720, D3D11)

Nothing masked: `camera_dir` is compared like every other field.

On 2026-12-08 the recipe-2 rebuild with path trims (`bts-render-ba5ba279-037907d3`,
`bts-x64soft-ba5ba279-d52a3ee4`, `bts-x86p2002-ba5ba279-7af79aa6`, section 1) replaced these ids. It was compared
with them byte for byte (section 5.1). On it the rows "render without a window, and x86 source physics, against
x64soft", "render with a window, drawing every tick", "the view draw rule", "SR08_1_59_626_264 with
`--screen-modes 5`" and "the same frame in 3 processes" were re-run with the same results; the batch runs of the view
rule ran at 4 860-9 640 frames/s. The first row was replaced by the comparison with final2, and the Linux row was not
re-run.

| Check | Result |
|---|---|
| The picture-mode builds' default runs against the builds before it (x64soft, x86p2002 with source and 2002 physics, render without a window) | byte-equal 37/37 each (trace, events, level): the picture mode changed no output |
| Render without a window, and x86 source physics, against x64soft | byte-equal 37/37 each; GATE A, X, R, B as in section 5 |
| Render with a window, drawing every tick at 1280x720 (`render_gate.py`, 6 records) | byte-equal 6/6 |
| The view draw rule (only the target frames drawn) against x64soft: SR01_1_14_457_264, HS04_6925_2_27_295, SR06_1_36_163_132, HS09_6170_2_04_662, HS11_6040_2_59_745, SR08_1_59_626_264 | 6/6 byte-equal |
| SR08_1_59_626_264 with `--screen-modes 5`, frames 7000, 7171, 20000 and 32983 drawn, against x64soft with `--screen-modes 5` | byte-equal (the run reaches LevelFinish at 32 984, where 18 rows give game over at 14 745) |
| The same frame in 3 processes: SR01 frames 5000 and 15000, HS04 frames 12004 and 30000 | 4/4 identical pixels |
| Replay speed with drawing off (batch, two or three runs beside each other) | 4 800-9 300 frames/s |
| Linux (WSL2 Arch, gcc, WSLg; the same patched tree built natively, `WAYLAND_DISPLAY` set, so the engine chose X11; bgfx on Vulkan, which is Mesa's CPU renderer there): SR01 frames 5000 and 15000 | trace, events and level byte-equal to the Windows x64soft run; pictures not equal to D3D11's (26 % and 30 % of the pixels differ, by up to 89 and 48 levels, where render-spike 6.2 found 1-3 levels at 1280x720; the difference was not investigated); the Linux GUI showed frame 15000 EXACT and checked, 5.3 s after it was asked for |

On 2026-12-08 patch `0008` and the removal of the menu stopgap (2.4, 11.2) replaced the ids again
(`bts-render-ba5ba279-b9773960`, `bts-x64soft-ba5ba279-90fbb035`, `bts-x86p2002-ba5ba279-4eb67969`). On them the rows
above were re-run except the Linux row, with the same results (5.1; the batch runs of the view rule ran at
4 426-9 650 frames/s); the view runs' 16 pictures are also pixel-identical to the previous build's. Only frames with a menu page changed:
HS04_6925_2_27_295_esc drawn at 13 frames with both render engines, the run byte-equal between them, the pictures
identical at frames 0, 10590, 10599, 10720 and 10722 and different at 10600, 10601, 10650, 10719, 17030, 24700,
31400 and 40200. Before, frame 10600 showed Menu_Main's "Do you want to quit the game?" page alone and the pause
frames showed it over the pause buttons; now 10600 shows no page (the pause page opens at 10601), the pause frames
show the pause page alone with `M_BlackScreen` behind it, and 10719 (the record's second Esc) the pause buttons alone
without the dark band (why the band is gone on that frame was not examined). The
Game View of `btstudio-gui` (commit `3542403`) shows the same at 10590, 10600, 10601, 10700, 10720, 17030 and the
last frame 40916, and SR01's frame 400, all EXACT; outside the pause frames the picture area is pixel-identical to
final3's. The other states, drawn with both render engines in the batch view rule, give byte-equal runs and
pixel-identical pictures (17/17): SR01 frames 120-230 (the fade-in and the tutorial box), 400, 700, 1000, 1500, 3000
and LevelFinish 20587; SR03 deaths 1828-2451 and GameOver 18909; SR08 14700 and GameOver 14745. Not checked: the dark band against a retail picture (none was found); it follows the scripts (Menu_Pause
shows `M_BlackScreen`).

On 2026-12-09 the snapshot protocol replaced the ids again (`bts-render-ba5ba279-a2aef565`,
`bts-x64soft-ba5ba279-41699a95`, `bts-x86p2002-ba5ba279-c4f70c2b`, 5.1). On them, with snapshots off: render without a
window against x64soft 37/37 byte-equal (through `gate_host.py`'s runs), drawing every tick at 1280x720 on 6 records
6/6 byte-equal to x64soft (SR01_1_14_457_264, HS04_6925_2_27_295, SR06_1_36_163_132, HS09_6170_2_04_662,
HS11_6040_2_59_745, SR08_1_59_626_264, the view rule's records), the view draw rule on the same 6 records 6/6
byte-equal with 2 pictures each, SR08 with `--screen-modes 5` byte-equal to x64soft's (LevelFinish at 32 984), the
same frame in 3 processes 4/4 pixel-identical, and HS04_6925_2_27_295_esc's 13 menu frames plus 17 other states (SR01
120-230, 400-3000 and 20587, SR03's deaths and GameOver, SR08 14700 and 14745) 30/30 pixel-identical to the previous
render engine (commit `0c8390e`), its 4 runs byte-equal. Not re-run: the Linux row and the replay-speed row.

The game-view step measured, on its build: frame 15000 of SR01 1 pixel 1 level off when only the target is drawn
against every frame or every third frame drawn, frame 5000 identical in all three (not re-run here).

The pictures therefore depend very slightly on which earlier frames were drawn (render-spike 5.2's per-`Render()`
animation): playback, which draws every target, and a seek, which draws one frame, can differ by a pixel.

### 11.6 The Game View's own camera (2026-12-14)

The Game View can draw its pictures from a camera of its own (`bts_view_set_camera`; docs/gui.md "The Game View's
picture source"). ORBIT: the game camera's place turned about the ball by a yaw (degrees about the world's up) and a
pitch (degrees about the camera's right, cut where the view would look more than 80° down or up), its distance to
the ball scaled (0.2 to 8); the view's axes turn with it, so the ball stays where the game camera had it in the
picture (the GUI's 90° turns are ORBIT at quarter turns). FREE: a camera at a world position looking along a heading
(0 = +z, 90 = +x) and a pitch below the horizontal, no roll (right = up x forward, left-handed); the GUI moves the
position with the ball while it follows. The core writes it into the ghost block (version 2,
`proto/bts_view_ghosts.h`) and hashes it into the serial with the ghosts, so a change draws the target again (in place
while the engine waits there, 11.5).

- A free or orbit view temporarily detaches the viewpoint, sets its
  pose using the public context and reattaches the game camera after the
  picture. With no game camera the previous viewpoint matrix is restored.
  The current renderer uses OpenGL and reads a finished frame through
  `DumpToMemory`. The older bgfx measurements below describe the original
  experiments. The `shot-async` diagnostic now reads only requested frames.
- Drawing from elsewhere can make the render keep other drawing state (objects drawn for the first time build their
  render groups, the transparent list differs), which is picture-only state of the same kind any turn of the game
  camera gives; no run depends on it.
- **Check (`--view-camera-test YAW,PITCH,DISTANCE`).** In batch mode every frame drawn is seen from that camera. The 37
  reference records with `--render 640x480 --view-draw-every 5 --view-ghost-test --view-camera-test 70,30,2.5` gave
  `trace.bin`, `level.bin` and `events.bin` byte-equal to the x64soft engine's on 37/37.
- **Why not a camera object (2026-12-15).** BML+'s TravelMode (and mods like it) makes a camera of its own
  (`CreateObject(CKCID_CAMERA)`), attaches the viewpoint to it and back to `InGameCam` afterwards, leaving `InGameCam`
  alone. The diagnostic `--view-camera-object` draws the own camera that way: one camera object made at the first such
  draw, placed as the hook places the viewpoint, with the game camera's FOV, aspect and planes (the picture matches the
  hook's). The 37 reference records with `--render 640x480 --view-draw-every 5 --view-camera-test 70,30,2.5
  --view-camera-object` (the object made at frame 0) against the x64soft engine: the ball, the clocks, the forces, the
  camera, every event, LevelFinish, the SR and its tail equal on 37/37 (GATE R and B pass), but `level.bin` and
  `trace.bin` differ on 37/37: the level blob has one name more (`BtsViewCam`), so the contacts' `other` indices of the
  names after it moved (equal on 37/37 when read as names), and on HS13_8484_4_17_833 two `P_Modul_25` bridge and hinge
  pairs came out in the other order in the blob (the objects made after the camera got other CK ids). The world sees
  the object: its ids, its names, the order of what is made after it. The hook makes nothing and keeps all three files
  byte-equal, so the Game View keeps the hook. Not checked with the object: snapshots (a state taken with it restored
  into an engine without it, or the reverse), and a camera made in the middle of a run.

### 11.5 Ghost balls (2026-12-13)

The Compare workspace shows one picture: the reference's run, with every compared record's ball drawn into it as a
ghost (docs/gui.md, "Compare workspace"). The core writes up to 8 ghosts (ball type, colour, world matrix) into a
block of the view block (`proto/bts_view_ghosts.h`, proto/README.md); an engine that does not read it draws none.

- **Drawing.** Around each picture (a target frame, a pose, and the redraw below) the engine adds a render-context
  post-render callback (after the transparent objects, before the 2D sprites, so the HUD stays on top) and removes it
  after the render. For each ghost the callback takes the current mesh of the player ball of the ghost's type
  (`Ball_Wood`, `Ball_Stone`, `Ball_Paper`, the hidden ones included), sets the ghost's matrix as the world
  transformation and renders the mesh twice with alpha blending (source alpha, inverse source alpha): a colour pass
  with no texture, the ghost's colour as diffuse (alpha 0.6), half of it as ambient and 0.4 of it as emissive, so
  the ball is lit in that colour and keeps its shape; then a grain pass with the materials' own colours and texture
  at alpha 0.25, so the ball's pattern (its type) still shows. Then it puts every material field back. A first
  build multiplied the materials' colours by the ghost's: over the brown wood texture and the orange sky the blue and
  the green ghosts looked alike. No object is made, shown, hidden or moved. A mesh drawn with other materials builds
  other render groups and texture channels in it (and a hidden ball's mesh, never drawn, gets them for the first
  time), so the callback keeps each ghost mesh's picture record (the snapshot's mesh record) before its first ghost
  and writes it back after the last, as a restore does (`BtsCkAccess::mesh_keep`, `mesh_put_back`); a record that
  cannot be written back stops the engine.
- **Why not copies.** A first build copied the three balls 8 times at frame 0 (as the SpiritTrail mod does), hidden
  and shown only for a picture. The copies alone changed the world: the level blob gained their 24 names (moving
  name indices, so the contacts' `other` in the trace), and with the names left out, the game's own later copies
  (the `PC_TwoFlames` flames from level 6 on) came out in another order in the blob. The callback makes nothing.
- **Pictures and ghosts.** The engine writes the ghosts' serial it drew with beside each slot; the core counts a
  picture as the frame's exact one only when that serial is the one set now, so a change of the ghosts draws the
  target again.
- **Redraw in place.** While the engine waits for input during a run, or for the next message after a run, it checks
  the block every millisecond: when the target is the frame it last played and the ghosts changed since it drew that
  frame (or it has not drawn it), it draws that frame again and publishes it. The core waits for that picture (at
  most 2 s, then a restore or replay as without ghosts) instead of seeking, so moving the playhead while the reference
  waits at an anchor or past its end moves only the ghosts, at the cost of one render.
- **Checks (`--view-ghost-test`).** In batch mode this draws 8 ghosts at the player ball (each ball type) on every frame
  drawn. The 37 reference records, run with `--render 640x480 --view-draw-every 5 --view-ghost-test`, gave
  `trace.bin`, `level.bin` and `events.bin` byte-equal to the x64soft engine's on 37/37. The state of HS01_4741 at
  frame 10033 (`--ss-dump`, drawing every fifth frame) with ghosts and without: equal in every part except those that
  differ between two runs without ghosts as well (entities, 2D entities, particles, the 2D derived rects, the
  allocator, and the parameters of TT GetMemoryStatus); before the mesh put-back its meshes part was 51 KB larger.
  `--ss-gate 7` with ghosts: SR06_1_29_838_264 49 played and equal, 0 lost; HS01_4741 gives the same counts with ghosts
  as without (its later states differ in TT Sky when every fifth frame is drawn, ghosts or not). In the GUI, on one
  config folder: the Edit Game View restored states the Compare view had stored and the reverse (frames 14 785,
  20 593, 21 649, 23 761), each picture EXACT with no mismatch.

### 11.7 Bodies: picks and watches (2026-12-16)

The Force analysis window can analyse a mechanism instead of the player ball: the user clicks it in the Game View's
picture (docs/gui.md, "Force analysis"). The render engine that drew the picture answers, through a block of the view
block (`proto/bts_view_probe.h`, proto/README.md), and reads only.

- **Pick.** At every exact picture the engine keeps the viewpoint's world matrix after the draw (the own camera's when
  the hook placed it, 11.6), the attached camera's field of view and back plane and the render size. A pick casts the
  ray through the pixel's place with that lens (the field of view across the width, square pixels, as the render
  context's own Pick) and tests it against the mesh of every entity that has a physics body (`CKIpionManager`'s
  object table; `CK3dEntity::RayIntersection` in world space), and takes the nearest hit: the player ball
  (`Ball_*`), a mechanism (a body whose core is not `physical_unmoveable`), a fixed body (a floor, a rail ...), or
  nothing. The render context's `Pick` is not used: its object extents are filled only by draws with the update flag,
  and it reads the attached camera, not the hook's viewpoint. The engine answers only while it waits at its last played
  frame and that is the picture clicked (frame and ghost serial); otherwise the answer is STALE.
- **Watches.** Each exact picture carries a report per watched object: its core's matrix (`m_world_f_core_last_psi`,
  rows the core's axes, the last row its centre of mass), speed, spin in world axes, mass, sphere radius (`IVP_Ball`),
  whether it moves and sleeps (`movement_state` NOT_SIM or later), its contacts (the friction synapses, as the
  ball's: the other object's name and kind by the host's rule, the normal turned away from the centre, the pressure),
  and the terms of its last PSI frame as the ball's (docs/core.md "Forces"): the total from the body's speed at the
  last two PSI frames, gravity (0 for a body at rest), the pushes of its SetPhysicsForce blocks, the damping and the
  rest (contacts, joints, springs). The engine keeps every moving body's speed at the last two PSI frames each tick, so
  the total of a body picked just now is known; after a restore it is known again from the second PSI frame. Its
  collision shape (every terminal ledge of its surface, points in the core's space) is written once per object.
- **Joints** (probe version 2). The report lists the body core's controllers (`controllers_of_core`) that hold it:
  each `IVP_Constraint_Local` (Set Physics Hinge, Ball Joint and Slider make these) and each `IVP_Actuator_Spring`
  (Set Physics Spring). A constraint's axis types, limits and fixing systems are private members; the engine takes
  member pointers to them through an explicit template instantiation (which may name private members) and only reads.
  Its kind comes from the axes it holds (3 translations and 2 rotations: hinge; 3 translations and no rotation: ball
  joint; 2 translations and 3 rotations: slider; all six: fixed; else another), its points are the origins of the
  two fixing systems (`m_Rfs_f_Rcs`, `m_Afs_f_Acs`, from each core's space into the world by `m_world_f_core_last_psi`),
  the free axis a row of the reference object's rotation system (its own `rot` when it has one) or translation
  system, and a limited axis' borders the limits. A spring's ends are its anchors' core positions in the world, with
  its length without force, constant and damping. The other body is named by its entity. All of it is plain double
  arithmetic on the matrices' elements: no IVP routine runs, so nothing the simulation computes with is touched.
  The probe test lists each body's joints on the frames it saves: on the 13 levels' SR references (and HS13) at frames
  2 000, 6 000, 12 000 and 20 000 it found hinges (the bridges' planks, the seesaws, the plate chains of `P_Modul_29`,
  `P_Modul_41`, the balloon platform's ropes), sliders (`P_Modul_34`'s push stones, the balloon platform's slide, one
  with limits), ball joints (`P_Modul_26`'s sack and rope) and springs (the balloon platform, `Modul17_Dreharme`,
  `P_Modul_03_Floor`), and no fixed or other constraint. In the GUI the bridge of SR02 at frame 11 400 shows one hinge
  to `FixCube` along the plank's edge, and the balloon platform at frame 24 380 a slider and a spring to `PE_Box_slide`
  (11.04 u long, 15.00 without force) and five hinges.
- **Build id.** The code is in `engine/host/render/studio_view.cpp`, and only the render flavour hashes
  `bts_view_probe.h`: the x64soft and x86p2002 ids, and with them the users' snapshots, stay. The file defines
  `IVP_PORTABLE_BMMO` before the IVP headers, as the IVP libraries and the host library are compiled (engine change #5
  changes a layout under it); SimTool's own target does not get the macro.
- **A pick's wait.** The core fails a pick the engine has not answered within 2 s (it no longer waits at the
  picture: its run ended without snapshots, or it moved on).
- **Check (`--view-probe-test`).** In batch mode every frame drawn reports every moving body (and writes its shape) and
  picks the picture's centre. The 37 reference records with `--render 640x480 --view-draw-every 5 --view-probe-test` gave
  `trace.bin`, `level.bin` and `events.bin` byte-equal to the x64soft engine's on 37/37 (the centre picks named floors,
  rails, the player ball and nothing; 0 to 12 moving bodies a frame). The pictures of frames 1 500, 3 000, 6 000 and
  9 000 of SR02, SR05, SR09 and HS12 at 960x720, with and without the test: 16/16 byte-equal, and the traces too.
  `--snapshots 2000 --ss-gate 7` on SR06_1_29_838_264 drawing every fifth frame, with and without the test: the same
  straight run (24 622 frames, TraceHash c10b0c9c4699e916, 46 states) and the same gate (50 restores, 49 pass, 1
  restored, 0 differ, 0 state or witness differences, 0 refused or lost). In the GUI on SR02_1_28_992_264 at frame
  11 400: a click on the bridge plank the ball rolls over named `P_Modul_25_Bridge` (its contact with the ball
  reported, the terms 4.4 total, 20.0 gravity, 2.8 damping, 15.2 contacts and joints), a click on the floor named
  `A02_Floor_01` as fixed. **Edges (`--view-pick-test X,Y;...`**, batch mode: those pixels picked at every frame
  drawn, the three nearest hits printed): on SR02 at frame 11 400 (960x720), the railing near the right edge at
  (936, 60) and (945, 70) and near the left edge at (36, 197) named `A02_Geländer_01` and `_02`, the brick border
  between them at (940, 64) the floor, each as the picture's pixel there shows, so the lens holds to the edges. Not
  checked: a 2002 project (its Game View is x87-soft as always), a mechanism made of
  several bodies, the Mac build.

### 11.8 Scripts (2026-12-16)

The Script debugger (docs/gui.md) shows the level's Virtools scripts as their behavior graphs with each frame's
activity. The render engine answers through a block of the view block (`proto/bts_view_script.h`, proto/README.md)
and reads only (`engine/host/render/studio_view_scripts.inl`).

- **Read only.** Flags (`CKBehavior::GetFlags`, `CKBehaviorIO::IsActive`), links' runtime bits and parameter buffers.
  A value is read with `GetReadDataPtr(FALSE)` from the parameter (an input: from its real source), never with
  `GetValue`, `GetStringValue` or `GetInputParameterObject`, which compute an operation's output again when it is
  one (`CKParameterOut::Update`: a Random operation would draw from the generator); a block's target likewise, from
  its target parameter's buffer, not `GetTarget`. A value is turned into text by the engine from the buffer: numbers,
  angles (degrees), percentages, vectors, colours, strings, an object by its name, enumerations and flags by the
  parameter manager's descriptions, anything else by its size. A link's runtime bits are protected members of
  `CKBehaviorLink`, read through a member pointer taken as the joints' are (11.7).
- **Activity.** `CKBEHAVIOR_EXECUTEDLASTFRAME` is set when a behavior runs and cleared at the behavior manager's next
  `PreProcess`, so after a tick it marks what ran during that frame; `CKBEHAVIOR_ACTIVE` what stays active.
  `CKBL_OLD_TRIGGERED_THIS_FRAME` is cleared and set again each time a graph parses its links, so it counts only when
  the link's graph ran this frame; `CKBL_OLD_IN_DELAYED_LIST` marks a link waiting out its delay (the frames left:
  `GetActivationDelay`). The watched scripts' state is written with each exact picture (none with a posed one), with
  every parameter's value as text (records of an id, flags, a length and the text, at most 512 KiB; the parameters
  as the graph lists them: each input's real source, each output, local parameter and operation parameter).
- **Requests**, answered at the end of every tick and while the engine waits at its last played frame, as JSON:
  - LIST (arg: an object, 0: the world): `{"object","scripts":[{"id","name","owner","owner_id","active","behaviors",
    "relation"}]}`; relation `own` (the object's scripts), `targets` (a script with a block whose target is the
    object) or `all`.
  - GRAPH (arg: a script): `{"script","behaviors":[{"id","parent","name","proto","graph","flags","target","ins":[[id,
    name]],"outs":[[id,name]],"pins":[[id,name,type,source]],"pouts":[[id,name,type,[destinations]]],"locals":[[id,
    name,type,setting]],"links":[[id,from,to,delay]],"ops":[[id,name,pin1,pin2,pout]]}]}`, every behavior of the
    script depth first, the root first; flags is the behavior's CK flags as an unsigned 32-bit number; a pin's
    source is its direct source or the input it shares, a link goes from its "in" IO (a block's output or the graph's
    input) to its "out" IO, with its initial delay.
- **Check (`--view-script-test`).** In batch mode every frame drawn lists the world's scripts, builds every script's
  graph, and reads every script's activity and values 16 scripts at a time as a picture carries them; on the frames
  saved it prints the sizes. On SR02_1_28_992_264: 142 scripts, 4 765 behaviors, 6 891 links; the graphs 2.2 MB
  together, the largest 158 kB (Gameplay_Tutorial); the values of 16 scripts at most 82 kB; about 9 ms a frame for
  all of it (HS12: 172 scripts, 5 088 behaviors, 11 to 19 ms).
- **Gate.** 5.1 (`bts-render-275831ae-1d4502dc`, then `25aaa788` with the values in the pictures): with
  `--view-script-test` on every fifth frame the 37 records' traces,
  events and level data are byte-equal to the x64soft engine's, the pictures with and without it too, and SR06's
  snapshot gate is the same. In the GUI (SR02 and HS08) the bridge's script (`P_Modul_25 script`, through a pick of
  the plank: "acts on it"), the swing's (`P_Modul_08_MF Script`: its nested graph "Physicalize and Swing" ran at frame
  43 000 of HS08-5753) and the sacks' (`P_Modul_26_MF Script`, nested "Swing": Delayer, Sequencer and two
  SetPhysicsForce blocks with their values) were drawn with their activity and values. Not seen: a link waiting out a
  delay at the end of a frame (the tests counted none), a script larger than 2 MiB.
