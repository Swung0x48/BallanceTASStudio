# Retail playback

Retail playback (design.md 11 and 17, phase 3) plays a record in the original game: `Player.exe` (BallancePlayer, the
player BML+ supports) with the 2002 `physics_RT.dll`, driven by the Studio through a BML+ mod, BTStudioIO. The mod
publishes the same trace records, events and pictures as the headless engines, so Compare, the Map and the Dashboard
read a retail run like any trace. `docs/retail-design.md` is the design and the build plan (its section 9 lists the
steps S0 to S10).

**Status.** Steps S0 to S3 and S8a are built: the contract header `proto/bts_retail.h`, the development copies
(`scripts/retail_copy.py`), the mod BTStudioIO (`mod/`), the core's retail module with its C API (the copy check,
the mod's install, and a handle that plays a whole record in the game; `docs/core.md` "Retail"), the command line
(`btstudio retail check`, `install`, `uninstall`, `play`; docs/cli.md) and the comparison of a retail run with a
headless run (`btstudio retail play --verify`). Step S4, the first gate of retail playback (`scripts/gate_retail.py`),
was run on 2026-12-08 and **passes: 32 of 32 judged records, each 3 of 3 runs** (section "The first gate" below). Step
S5 fills the rest of the trace record (the IVP clock and PSIs, the ball's IVP core and contacts, the camera, the small
score balls in flight) and reads the game's own HS at the end of a run (section "Full trace fields and HS"). Step S6
plays a record paced after a playhead with the game's own pictures: seeks, edits ahead of the game without a new
game, a new game for an edit or a seek behind it with the replayed frames checked, and pictures read back from the
game's device at 960 x 720 (section "Live playback and pictures"). Step S7 shows it in the GUI: the Game View's source
"Original game" (also the menu Original game and the toolbar button) plays the record paced after the playhead with
the game's own pictures, says in English and Chinese what the game is doing, offers the ways out of a refusal, and
keeps the run's result and trace for the windows of S8b (docs/gui.md "Game View: the original game"; section "The
Game View (S7)" below). This file grows with each step; its sections below say which step fills them.

## The wire

The mod speaks protocol 3 of `proto/bts_proto.h` unchanged: the same control pipe, the same shared block (input
frames in, 392-byte trace records and events out) and the same view block for pictures. What retail adds is in
`proto/bts_retail.h`, which the engine build does not hash, so the engine build ids do not move (proto/README.md).

### Launch contract

The core starts `<copy>/Bin/Player.exe` with no arguments, with the working directory `<copy>/Bin` and a hidden
window, and passes everything through the environment:

| Variable (`bts_retail.h` macro) | Meaning |
|---|---|
| `BTS_RETAIL_PIPE` (`BTS_RETAIL_ENV_PIPE`) | bare pipe name; the mod opens `\\.\pipe\<name>`. Unset: the mod installs no hook, edits no script, writes nothing and logs one line, so a game started by hand is the plain game. |
| `BTS_RETAIL_SHM` (`BTS_RETAIL_ENV_SHM`) | the shared block, mapped read-write; magic, `proto_version` 3 and the 392-byte record size are checked |
| `BTS_RETAIL_VIEW_SHM` (`BTS_RETAIL_ENV_VIEW_SHM`) | optional view block (`BTS_VIEW_VERSION` 1); absent: nothing is drawn during a run |
| `BTS_RETAIL_PARENT_PID` (`BTS_RETAIL_ENV_PARENT_PID`) | the core's process id; the mod ends the game when that process is gone |
| `BTS_RETAIL_OPTIONS` (`BTS_RETAIL_ENV_OPTIONS`) | comma list: `keep_focus` (no foreground hand-back), `sound` (do not mute), `no_bound_read` (diagnosis: leave the bounded read at RVA 0x28E1 off), `draw_every=N` (diagnosis, no macro: with a view block also draw and read back every N-th frame; the core's `BTS_RETAIL_DRAW_ALL` sends N = 1) |
| `BTS_RETAIL_NOFOCUS_EVENT` (no macro: between `os_win.cpp` and `mod/nofocus/nofocus.c`) | hidden starts of the 32-bit game only: the name of the event the focus guard's DLL sets once its hook is in place ("The focus guard" below); the mod does not read it |

### Messages

| Message | In retail |
|---|---|
| HELLO | sent from the mod's `OnLoad`: `engine_flags` = `BTS_ENGINE_RETAIL \| BTS_ENGINE_PHYS2002`, `pointer_bits` 32, `build` names the mod build and the BML+ SDK, `physics_sha256` is the copy's `physics_RT.dll` |
| LOAD | awaited in `OnLoad` (at most 30 s), so the legacy edit is known before any script loads; field rules below |
| LOADED | `ok` 1 at the main menu, once the level can be started; `level_bytes` 0. `ok` 0 with the reason when the mod refuses: a LOAD it cannot honour, a shared block that does not open, a failed menu check (wrong `physics_RT.dll`, a missing game object) or an exception in a start-up hook. With no LOAD within 30 s nothing is sent |
| RUN | the first RUN starts the level; later RUNs continue, as with an engine |
| CANCEL, BYE | as with an engine; BYE exits the game, and the core kills the process after 3 s. During a run any other message is logged and dropped, as an engine does |
| DONE | as with an engine; `trace_hash` is the engines' FNV-1a over frame and ball matrix, so retail and headless hashes agree when the ball agrees |
| LOG | the mod's lines (also written to the copy's `ModLoader.log`) |
| LEVEL | not sent; the Studio takes level data from its headless session |
| RETAIL_RESULT (0x0201, retail only) | `bts_retail_result`, right before every DONE: the SR tail, the SR at LevelFinish, BML+'s own SR and HS, the HS fields, the checks the mod counts (delta mismatches, FPU restores, keyboard blocks), the IVP values of a cold process read at frame 0, and timings |

Messages 0x0200 to 0x02FF are retail-only; an engine never sends them.

LOAD in retail (the core never sends a value the mod refuses):

| Field | Rule |
|---|---|
| `level` | 1..13 |
| `boot_ticks`, `offset_ticks`, `reset_frame`, `movement_check`, `screen_modes` | negative (the game's own) |
| `seed` | 0 (the cold process's `IVP_RAND_SEED`) |
| `LEGACY_EDIT` | either; honoured |
| `RESET_PRECISION` off; `ORIG_RANDOM` and `EXTRA_X87` on | what the retail game does |
| `DEFAULT_MAT` | either; ignored |
| `EXPORT_LEVEL` | refused |
| `ball_order` | empty |
| `sr_tail_max` | honoured (0 = 32) |

### Frames

Frame 0 is the first tick after BML+'s `OnPreLoadLevel`. In every frame the mod sets the frame's delta after the
time manager's PreProcess and writes the frame's keys into the input manager's keyboard state buffer after its
PreProcess; the game then runs its own behaviour graph and physics. The physics clock is reset after frame 0's
physics step, as TASSupport and BallrainIO do. Events are taken and applied in the order the headless host uses, so
event frames and SR agree with the engines. After LevelFinish the SR tail runs with the LevelFinish frame's delta
and no keys. `docs/retail-design.md` section 5 has the step-by-step sequence and section 10 the rules with their
sources.

## Game copies

The Studio never plays in a game folder it was not given, and changes a copy only by installing or removing
`ModLoader/Mods/BTStudioIO.bmodp`, after asking (S2, S3; the GUI's setup wizard installs it at Finish into the
folder its page names, after saying so on that page with a switch: docs/gui.md "Setting up the original game"). A copy needs BallancePlayer, the 2002 `physics_RT.dll`,
BML+ and `Bin/Player.ini` with `FullScreen=0`; BallrainIO, TASSupport and BallanceTAS must not be installed in it.
`retail install` refuses a copy with one of them, or with a BML+ release other than the mod build's, so the mod is not
put where it would not load or could not play (retail-fixall0). It does not refuse a folder by its path: a game
folder with the matching BML+ and no such mod is accepted, whatever it is used for. The game itself rewrites
`Bin/Player.ini` (the same bytes), `ModLoader/ImGui.ini` and `ModLoader/Configs/BML.cfg` (BML+; the same bytes at the
starts the independent check compared) at every start, so their file times change while the Studio writes none of them; the logs
(`ModLoader/ModLoader.log`, `Bin/Player.log`, `Bin/AngelScript.log`) are rewritten too.

### Development copies

For development and the gate, `scripts/retail_copy.py` makes copies of a game folder:

```
python scripts/retail_copy.py --from GAME --out runtime/retail/copy-0314 --bml-runtime BML_RUNTIME [--mod FILE] [--dry-run]
python scripts/retail_copy.py --from GAME --out runtime/retail/copy-0312
```

- `GAME` is read only. The copy leaves out the logs and state of earlier runs (crash dumps, `Player.log`,
  `ModLoader.log`, ...) and `BallrainIO.bmodp`; the plan lists every file left out.
- `--bml-runtime` is an extracted BML+ release (checked against its `SHA256SUMS.txt` first); its `BMLPlus.dll`,
  `AngelScript.dll` and fonts replace the source's. Without it the copy keeps the source's BML+, which is how the
  0.3.12 diagnosis copy is made.
- `--mod` installs a mod build. `--dry-run` prints the plan and writes nothing. `--install COPY --mod FILE` puts a
  new build into an existing copy (see "Installing into a development copy" below).
- `<out>.copy.json`, beside the copy, records the source, the loader version and hash and the mod build.
- Refused: an `--out` inside `--from` or inside `runtime/game`, an `--out` that is not empty, a source whose
  `Player.exe` is running.
- The script writes `<out>.partial` (renamed to `<out>` at the end) and `<out>.copy.json`, nothing else. Links in
  the source (symbolic links, junctions) are not followed; the plan lists them as left out.

One `Player.exe` runs per copy; more copies let the gate run records in parallel.

## The mod: BTStudioIO

`mod/` is a standalone 32-bit project. The root `CMakeLists.txt` does not include it, so the ordinary build never
needs BML+ or the Virtools SDK. `mod/src/shell_imod.cpp` is the only file that includes BML+ headers; the other files
use plain CK calls (`docs/retail-design.md` 3.1 lists the files).

### Building

```
python mod/build/build_mod.py --sdk 0314 [--out DIR] [--jobs N]     # BML+ 0.3.14, the default target
python mod/build/build_mod.py --sdk 0312 [--out DIR]                 # BML+ 0.3.12, the diagnosis arm
```

| Variable | Meaning |
|---|---|
| `BTS_BML_SDK_0314`, `BTS_BML_SDK_0312` | the extracted BML+ SDK roots (the folders holding `include/BML` and `lib/cmake/BML`) |
| `VIRTOOLS_SDK_PATH` | the Virtools SDK 2.1 root (`Include`, `Lib`, `CMake`); both SDKs' `BMLConfig.cmake` need it |
| `BTS_VCVARS` | optional: `vcvarsamd64_x86.bat`; by default the newest Visual Studio with the x86 tools, found by `vswhere` |
| `BTS_NINJA` | optional: `ninja.exe`; by default the one the Visual Studio environment puts on `PATH` |

The output folder (default `runtime/mod/<sdk>`) gets `BTStudioIO.bmodp`, `BTStudioIO_start.exe`,
`BTStudioIO_nofocus.dll` (the hidden start's focus guard, below), `BUILD_ID`, `RECIPE`, `build/` and `tmp/` (TMP and
TEMP of the compiler). The guard's two files are not installed into a copy: the Studio finds them beside the mod
file it resolves. The build is Release only, with `/d1trimfile:` for every source and SDK folder and
`/PDBALTPATH:%_PDB%`, so the binary holds no path of the build machine. The build id is
`btsio-<sdk>-<8 hex>`; the hex is a hash of the recipe version and the files the mod and the guard are built from (`mod/`,
`proto/bts_proto.h`, `proto/bts_retail.h`, `engine/host/x86p2002/ivp2002.h`), so both SDK arms of one source tree
share it. The id names the sources, not the bytes: the link is not reproducible (a rebuild of the same sources had
other bytes from the PE header on), so what a copy holds is judged by its sha256 against the mod file (`retail check`,
the play's preflight), not by the id. After the build the script checks the binary and fails on any problem:

- `dumpbin /exports` shows `BMLEntry` and `BMLExit`;
- `dumpbin /dependents` lists only `CK2.dll`, `VxMath.dll`, `BMLPlus.dll`, the x86 VC++ runtime (`vcruntime140.dll`,
  `msvcp140.dll`), the API sets and `kernel32`, `user32`, `bcrypt`, `advapi32`;
- a byte scan (ASCII and UTF-16) finds no drive path, no user-profile path and none of the repository, build and SDK
  folders;
- the guard: `dumpbin /dependents` lists only `kernel32` and `user32` (the C runtime is linked statically), and the
  same byte scan is clean.

The build never touches `engine/` outputs and does not change any engine build id: `build_engine.py` does not hash
`mod/` or `proto/bts_retail.h`.

### Installing into a development copy

```
python scripts/retail_copy.py --install runtime/retail/copy-0314 --mod runtime/mod/0314/BTStudioIO.bmodp [--dry-run]
```

`--install` writes only `ModLoader/Mods/BTStudioIO.bmodp` and the `mod` entry of the copy's `.copy.json` (build id,
sha256, time). It refuses a folder inside `runtime/game`, a folder the script did not make, and a copy whose
`Player.exe` is running. `--mod` on a new copy (`--from ... --out ...`) still installs at creation.

### What the mod does

Without `BTS_RETAIL_PIPE` the mod writes one line to `ModLoader.log`
(`BTStudioIO <version> <build id>: inert (no BTS_RETAIL_PIPE)`) and does nothing else: no hook, no script edit, no
focus change. With it, the mod follows `docs/retail-design.md` section 5: HELLO from `OnLoad`, LOAD awaited there,
LOADED at the main menu, the level started on the first RUN, then per frame the injected delta (time manager
PreProcess), the keys (input manager PreProcess), the physics clock reset after frame 0, the records and events, the
SR tail after LevelFinish, RESULT and DONE. Its log lines go to the core as LOG messages and to the copy's
`ModLoader.log`.

S1 fills the record fields the 11.2 gate reads: frame, delta, keys, game time, SR, the flags, the ball's type and
matrix, sector, points, lives and life bonus. S5 fills the rest that the game can give and reads the HS at the end of
each run ("Full trace fields and HS" below). S6 draws the frames a paced run asks for and reads their pictures back
("Live playback and pictures" below); a batch run draws nothing.

### First live result (S1)

One record, SR01 (`SR01_1_14_457_264`, level 1, legacy edit on), played three times in `copy-0314` (BallancePlayer
0.3.8.0, BML+ 0.3.14): twice with a first build and once with the final one, which adds the flush of the tail
ticks' events (the first build left the two events of the tail out of the block). A test driver stood in for the
core (S2): it creates the pipe and the shared block as `core/src/engine.cpp` does, starts `Player.exe` hidden in
`<copy>/Bin`, answers HELLO with LOAD and LOADED with RUN (`STOP_AT_FINISH | STOP_AT_GAMEOVER`), and ends with BYE.
The hook checks a run makes: one time hook and then one input hook per tick (a second call of either, an input hook
before the time hook, or a tick without one of them ends the run with an error).

| Check | Result |
|---|---|
| legacy edit | the first `Set Position` deleted in `Ball_Explosion_Wood`, `_Paper` and `_Stone` (SR01 has no death, so the edit had no effect on this run) |
| without the Studio's environment | the inert line in `ModLoader.log`, the main menu reached, the game closed by WM_CLOSE with exit code 0; no dialog |
| hooks | the time manager's PreProcess (in `CK2.dll`) and the input manager's (in `Dx5InputManager.dll`) both swapped; no hook error in the 20 587 frames and the 3 tail ticks. What a run checks: in a playing tick a second time hook without an input hook between, a second input hook, an input hook before the time hook, or an `OnProcess` without both; in a tail tick only that both ran (no twice check there), and a time, input, time sequence within one playing tick is not caught |
| LevelFinish | frame 20 587, as `meta.json` |
| SR | final 74446.96898698807 and at LevelFinish 74439.39322948456, both bit-equal to `meta.json`; 3 tail frames, as `meta.json` |
| ball trace | 20 483 reference lines (n 104 to 20 586) all equal to the run's |
| events | LEVEL_START, BALL_CHANGE, CAMNAV, BALLNAV, 3 SECTOR and LEVEL_FINISH at the reference's frames; the final build's event area (11 events, the two of the tail included) is byte-equal to the headless engine's `events.bin` for this record |
| records against headless | equal on all 20 587 records in frame, delta, keys, game time, SR, sector, points, lives, life bonus, ball type and matrix, and the flags BALL, INGAME, PAUSED, FINISHED, SR_RUNNING (the fields S1 fills) |
| trace hash | `9457cc005e379549`, the same as the headless engines' for this record |
| repeat | the records of all three runs byte-equal; the events of the two first-build runs byte-equal |
| cold values at frame 0 | movement check 4, IVP seed 3560118427 |
| other | 0 delta mismatches, 0 keyboard-block frames; LOADED about 1.8 s after the start, the 20 587 frames in about 2 s |

The table is S1's build (`btsio-0314-8515fc74`). The review fixes that followed (build `btsio-0314-52093bdc`: the
refusal answers and the exception wrappers above) played SR01 once more in a fresh copy, with records and events
byte-equal to the final S1 run's and the same trace hash. Started with a shared block name that does not exist, that
build answers the LOAD with LOADED `ok` 0 and the open error about 1.1 s after the start; S1's build sent no LOADED in
30 s. (An intermediate build, `btsio-0314-787371ef`, answered after 2.8 s on the first start of a fresh copy.)

BML+'s own HS (`bml_hs`) read 0 at the end of the tail, where `meta.json` has 1452 from 0.3.12; the HS readout is S5's.
BML+ 0.3.14 rewrites `ModLoader/Configs/BML.cfg` in its own format on its first start (the values, `UnlockFrameRate 1`
and `Overclock 0` among them, are kept).

## The core (S2)

`core/src/retail.*` starts `Player.exe` of a game copy hidden, with the working directory `Bin`, the launch contract's
environment, no inherited handle and in a job object that ends the game with the Studio; it sends LOAD as table 4.3
composes it, RUN the moment LOADED comes, takes RESULT and DONE, and ends the process by its PID on a stall, before
LOADED at once, after DONE 3 s after BYE. It checks a copy (the player, `Player.ini`, the 2002 DLLs, BML+ and its
`BML.cfg`, the mod's build, mods that also drive the game) and installs or removes only
`ModLoader/Mods/BTStudioIO.bmodp`. `docs/core.md` "Retail" describes the API, the rules and the messages; the tests
run against a fake player (`tests/test_retail.cpp`).

A record longer than 131 072 frames is refused: `Player.exe` is a 32-bit process without LARGE_ADDRESS_AWARE and maps
the whole shared block, about 61 MB at that length (assumption: that fits beside the game; HS12, 65 243 frames, is the
longest reference). The mod's `SharedBlock::open` (`mod/src/channel.cpp`) checks the block's magic, version and
record size, and since S5 also every offset and capacity of its header against the mapped size, before the first
access (`mod/src/shm_layout.hpp`); a block that does not fit is answered with LOADED `ok` 0.

The stall rule (review of S2): a batch run owes its DONE until it comes, so the stall clock (20 s, `stall_timeout_ms`)
also runs after the last record, while the game plays its SR tail and reads its results. A game that hangs there, or
sits in a hidden dialog, is ended by its PID like one that stops mid-record (`Engine::run_engine`; the test "a game
that stops after its last record" with the fake player's `hang_before_done`). Before the fix such a run stayed
FAST_FORWARD until the handle was closed; SR01 did not meet it only because its record has 3 input frames past
LevelFinish. A failed retail run leaves no folder in the scratch directory (the game writes nothing there).

Narrower than the copy check: the run's preflight refuses a missing `Player.exe`, a running game of the copy, a
missing or other build of the mod, a conflicting mod and `FullScreen` other than 0, but not `Overclock` on, a BML+
release the mod was not built for or wrong game files. `btstudio retail play` runs the copy check first (S3, below), and
so does the GUI before a game handle's first game and before a run to the end (docs/gui.md; the GUI's fix 1 after
check 1, which found a GUI game playing with `Overclock` on).

`bts_retail_open` refused a picture size until S6 (`BTS_E_UNSUPPORTED`; a size that is not 4:3 stays `BTS_E_ARG`); a
batch run still draws no picture.

### First run through the core (S2)

SR01 (`SR01_1_14_457_264`, level 1, legacy edit on) once in `runtime/retail/copy-0314` (BallancePlayer 0.3.8.0, BML+
0.3.14) with the mod build `btsio-0314-52093bdc` installed by `retail_copy.py --install`, through `bts_retail_open`,
`bts_retail_set_target(..., BTS_RETAIL_TO_END)` and `bts_retail_wait` (the opt-in case "retail live" of
`tests/test_retail.cpp`):

| Check | Result |
|---|---|
| end | FINISH; LevelFinish at frame 20 587, 20 587 records, 3 tail frames, as `meta.json` |
| SR | final 74446.96898698807 and at LevelFinish 74439.39322948456, both bit-equal to `meta.json` |
| ball trace | the 20 483 reference lines with n up to LevelFinish all equal to the run's |
| trace hash | `9457cc005e379549` |
| records | byte-equal to the driver run of the same build (review fix 1) and to S1's final run; against the headless x64 trace the first difference is in the fields the mod does not fill yet (IVP clock and PSIs, the IVP and camera flags, the camera) |
| events | 11, equal in frame, kind and values to the headless engine's `events.bin` |
| cold values, checks | movement check 4, IVP seed 3560118427; 0 delta mismatches, 0 keyboard-block frames; menu wait 19 ms |
| times | start to LOADED 2.86 s on the core's clock (the mod: HELLO 0.8 ms and LOADED 1.63 s after its start); RUN to frame 0 0.18 s; the 20 587 frames in 1.95 s (10 545 frames/s); start to DONE 5.0 s; close (BYE, the exit) 0.68 s |
| process | exited after BYE; no `Player.exe` of the copy left |
| copy check | `copy-0314` against the same mod build, read only, afterwards: `ok` 1 over 47 items; player 0.3.8.0, BML+ 0.3.14+a630008 (supported), the installed mod `btsio-0314-52093bdc` (found in the binary: no `BUILD_ID` beside it in a copy), 1440 x 1080, FullScreen 0, SkipOpening 1, Overclock 0, no other mod |
| window | no visible window of the game in 81 samples (every 50 ms or so) |
| foreground | **fault**: a window of the game (hidden) held the foreground in 8 of the 81 samples (the samples of this run carry no times; the live case now records the first and the last). The mod hands the foreground back from `OnLoad` and every 100 ms; the steal is the one `docs/retail-design.md` 6 "Focus" expected, and the options listed there are still open |

Two more runs of the same case and build, the S2 review's and after its fixes (records and events byte-equal to the
run above, SR and finish frame the same), each with the samples timed from the start:

| Run | Samples | Game in front | Core: start to LOADED | Mod: OnLoad to LOADED | Mod's start (difference) |
|---|---|---|---|---|---|
| review | 97 | 9, one stretch 1075 to 1571 ms | 3155 ms | 1811 ms | about 1344 ms |
| after the fixes | 82 | 8, one stretch 890 to 1325 ms | 2871 ms | 1769 ms | about 1102 ms |

The mod's clock starts in `OnLoad` (`mod/src/player.cpp` `Player::start`), so the game takes the foreground about
0.2 to 0.27 s before the mod exists, and loses it again about 0.22 s after the mod's start (1325 - 1102 and
1571 - 1344 ms). The core's LOADED time runs from the spawn, the samples from just before `bts_retail_set_target`
(its preflight included, at most 14 and 31 ms here: the samples' first MENU came at 2885 and 3186 ms), so on the
samples' clock the mod starts a little later still, which only widens the gap. A hook installed by the
mod cannot cover that first part; see `docs/retail-design.md` 6 "Focus". To settle before the gate's starts (S4).

## The command line (S3) and verify (S8a)

`btstudio retail check`, `install`, `uninstall` and `play` (docs/cli.md "retail") reach the game through the core's
C API only. `btstudio check` has a `retail` entry: the copy check, and with `--probe` the game started to its main
menu (a one-frame record whose run is held back) and asked to exit; it does not count toward check's exit status.

Rules of `retail play`:

- **The copy check first.** A run is refused when a required item of the copy check is missing or not usable as it
  is (full screen, Overclock, another BML+ release than the mod's, the mod missing or another build, a conflicting
  mod, a missing game file). A required file with another hash (`physics_RT.dll`, `VxMath.dll`, the game files) is a
  warning: the game plays with the copy's files, `physics_RT.dll` is checked again by the mod when the game starts, and
  `--verify` shows the effect. This closes the gap S2 left (the run's own preflight did not look at Overclock, the BML+
  release or the game files).
- **Quirks.** The game takes the record's legacy edit and nothing else; the other quirk options set the record for
  the headless side of `--verify`.
- **A verify difference is a result.** The command exits 0 with `verify.equal` false; it fails only when the game's
  run or the headless run did not complete.
- **The handle is closed on every way out** (an error, `--timeout`), so no game of the copy is left running.

`bts_retail_verify_traces` (`core/src/retail_verify.cpp`) compares the valid frames both traces hold:

| Group | Compared |
|---|---|
| ball (judged) | per frame the BALL flag and, where both have a ball, the 12 floats of `ball_matrix` bit for bit; a frame only one run played counts as a difference. `first_ball_difference` is its n; `max_position_error` the largest distance between the two balls |
| LevelFinish (judged) | the trace's finish frame, else its first LEVEL_FINISH event |
| SR (judged) | the final SR (tail included) and the SR of each run's LevelFinish record, bit for bit |
| secondary (reported) | `delta_ms`, `keys`, `game_time_ms`, `ball_type` (with a ball in both), `sector`, `points`, `lives`, `life_bonus`, `sr_ms`, the flags INGAME, PAUSED, FINISHED and SR_RUNNING; where both records have BTS_TF_IVP also `ivp_time` and `psis_this_frame` (not frame 0's: the clock before the reset), `psi_count`, `ivp_pos`, `ivp_quat`, `velocity`, `angular_velocity`, and (since S5) the AIRBORNE bit, `contact_total`, `contact_count` and each stored contact's `kind`, `pressure` and `gap`. `first_other_difference` is the n of the first frame with one, `other_field` its name |
| not compared | the camera, the contacts' `normal`, `point` and `other`, `ball_name`, `followers` (an older engine writes 0), the IVP and CAMERA flag bits, the reserved fields |

Each secondary field counts only where both records hold it, so a retail run whose mod fills no IVP fields yet is
not reported different on them. Unit tests on synthetic traces: `tests/test_retail_verify.cpp` (equal runs, one ulp
of the ball at a frame, -0 in the matrix, a ball on one side only, a run one frame shorter, LevelFinish one frame off,
the SR at LevelFinish one ulp off, a finished run against an unfinished one, the camera, contacts and frame 0's clock
ignored, the IVP fields only where both have them, the order of the secondary fields, a smaller struct).

### First runs through the command line

`runtime/retail/copy-0314` (BallancePlayer 0.3.8.0, BML+ 0.3.14+a630008) with the mod build `btsio-0314-52093bdc`
installed (the same bytes as the S2 runs'), the headless side on the x86p2002 engine `bts-x86p2002-ba5ba279-7af79aa6`
with the game folder of the headless engines. Three starts of the game in all.

| Run | Result |
|---|---|
| `retail check` | 0.36, 0.19 and 0.15 s for the command (three runs, no game started); `ok`, 47 items; player 0.3.8.0, BML+ 0.3.14+a630008 (supported), the mod installed (`btsio-0314-52093bdc`), 1440 x 1080, FullScreen 0, SkipOpening 1, Overclock 0, no other mod, no game running |
| `retail play` SR01_1_14_457_264 (level 1, 264 fps) `--verify --trace-text --raw --events` | FINISH; LevelFinish 20 587, 20 587 records, 3 tail frames; SR 74446.96898698807 and at LevelFinish 74439.39322948456, both bit-equal to `meta.json` and to the LevelFinish record's `sr_ms`; trace text: the 20 483 reference lines with n up to LevelFinish all equal; events equal to `events.txt` in 6 of 6 kinds (gate_host's mapping); hash `9457cc005e379549`; the records byte-equal to S2's run; verify against phys2002: equal over 20 587 frames, no secondary difference, hash equal; cold values 4 / 3560118427; 0 delta mismatches, 0 keyboard blocks; menu wait 24 ms |
| `retail play` SR11_2_00_382_132 (level 11, 132 fps: 4 ball changes, 8 extra points, an extra life, 3 pauses) same options | FINISH; LevelFinish 16 775, 3 tail frames; SR 120371.21097326279 and at LevelFinish 120356.05945825577, both bit-equal to `meta.json`; trace text 16 660 of 16 660 reference lines equal; events 9 of 9 kinds equal (ball changes, extra points, the extra life, pauses, sectors, BallNav and CamNav included); hash `4af268b601063f2c`; verify against phys2002: equal over 16 775 frames, no secondary difference; cold values; 0 mismatches; menu wait 1 ms |
| `check --probe --copy` | the game reached its main menu in 3.23 s, BYE ended it (the mod's log: `exit: BYE`), 4.37 s in all |
| times | SR01: the command 5.31 s; the game's start to its main menu 2.69 s, the level load 0.19 s, the run 1.96 s (10 506 frames/s), the headless run alongside 1.49 s. SR11: 5.95 s; 2.85 s, 0.24 s, 2.42 s (6 927 frames/s), headless 1.57 s |
| windows | a read-only sampler (every 50 ms, started about 0.3 s before each command, times on its own clock, so not comparable one to one with S2's times from `bts_retail_set_target`): no window of the game visible in 111, 123 and 103 samples; **the focus fault again**: the game's hidden window held the foreground in 8, 10 and 10 samples, one stretch each, 1329-1687, 1385-1846 and 1789-2248 ms on the sampler's clock (`docs/retail-design.md` 6 "Focus", still open) |
| processes | no `Player.exe` left after each command |

Install and uninstall on real copies (retail-fixall0, after install gained its refusals; no game started):

| Copy | Result |
|---|---|
| `runtime/game`, plans only (no `--yes`) | with the 0.3.14 build: `Refused: the game copy's BML+ is 0.3.12+6c9a693, and this build of the mod is made for BML+ 0.3.14: it would not load there.`; with the 0.3.12 build: `Refused: the game copy has mods that also drive the game's input: BallrainIO.bmodp; ...` |
| a mirror of `runtime/game` (`retail_copy.py`, BallrainIO put back), `--yes` | both builds refused, exit 1 (`BTS_E_NOT_READY`); before and after snapshots of its 431 files equal |
| a clean copy with BML+ 0.3.14, `--yes` | install: only `ModLoader/Mods/BTStudioIO.bmodp` new (112 128 bytes), `changed` true; uninstall: the 434 files as before, sizes, times and hashes |
| the same copy, `retail check --mod` a rebuild of the same sources (same id, other bytes) | `bad`: "a rebuild with the same id btsio-0314-52093bdc but other bytes, not the Studio's file: install it again"; `retail play` refuses with the same words before any start |

## The first gate (S4)

`scripts/gate_retail.py` plays every reference record in a development copy of the game through
`btstudio retail play` and judges it as `scripts/gate_reference.py` judges the headless engines:

```
python scripts/gate_retail.py --cli BTSTUDIO --copies runtime/retail/copy-0314 --reference "$BTS_REFERENCE_DIR" \
    --out runtime/<step>/gate [--repeat 3] [--mod MOD] [--headless HEADLESS_GATE_DIR] [--only A,B] \
    [--run-delay-ms N] [--timeout S] [--compare EARLIER/summary.json]
```

- **Judged** (the 32 records not in `engine/tools/gate_simtool.py` `NOT_JUDGED`), per run: the LevelFinish frame,
  the final SR and the SR at LevelFinish equal `meta.json` as doubles, and every reference `trace.txt` line with
  n up to LevelFinish equals the run's line. A record passes when more than half of its runs pass (2 of 3); the gate
  passes when every judged record passes (exit code 0 only then).
- **Reported, not judged:** the events per kind against `events.txt` (`engine/tools/gate_host.py` `compare_events`,
  by event number n), the SR tail frames, the frames against `executed_frames`, HS against `meta.json` (`hs`, and
  `hs` minus 20 per follower against `hs_mod`), delta mismatches, keyboard blocks, the cold values at frame 0
  (4 and 3560118427), whether the repeats' records are byte-equal (sha256 of the raw records), the game's windows
  (a read-only sample every 50 ms: visible, in the foreground), and with `--headless` (a `gate_reference.py
  --backend phys2002` output folder) the first n where the headless run's ball trace differs from the run's.
- **Safety:** it refuses `runtime/game` (or a folder inside it) and a copy whose `Player.exe` runs; one worker per
  copy plays one record at a time; after each run no `Player.exe` of the copy may be left (the gate stops and names
  the PID, it never kills one). It stops on a run that never reached the mod's HELLO (a crash at start), on two failed
  runs in a row, on a visible game window and on a change of the mod build, the BML+ or the player version. Each run
  gets a fresh `--config-dir`, and `BTS_ENGINE`, `BTS_GAME_ROOT` and `BTS_REFERENCE_DIR` are removed from its
  environment.
- **Output:** `<out>/<record>/run<k>/` (the CLI's JSON, the trace text, the events, its log; the raw records of the
  first run, and of a later run only when they differ) and `<out>/summary.json` (the pinned mod build, BML+ and
  player versions, every run, every record). `--compare` prints per record what changed against an earlier summary.

### Result of 2026-12-08

`runtime/retail/copy-0314`: BallancePlayer 0.3.8.0, BML+ 0.3.14+a630008, the mod `btsio-0314-52093bdc` (the build
of the committed `mod/` tree; the installed file byte-equal to the `--mod` file). Headless side for the last column:
`gate_reference.py --backend phys2002` with the engine `bts-x86p2002-ba5ba279-7af79aa6` (CLI = batch 37/37, retail
32/32 judged). 37 records x 3 runs, one copy, serially: 111 starts of the game, 1 002 s in all.

**The first gate passes.** Summary line: `mod btsio-0314-52093bdc; BML+ 0.3.14+a630008; Player 0.3.8.0; retail
32/32 judged (LevelFinish 32, SR 32, ball trace 32); events 32/32; HS 0/32 (not read); cold values 37/37; runs
equal 37/37; PASS 32/32 judged`.

| Record | Lv | Result | End | Frames | LevelFinish | SR final (ms) | Ball lines | Events (kinds) | Repeats | Headless phys2002 |
|---|---|---|---|---|---|---|---|---|---|---|
| HS01_4736_1_32_258 | 1 | PASS 3/3 | finish | 23 430 | 23 430 | 92187.49648332596 | 23 326: all equal | 9/9 | byte-equal | equal |
| HS01_4738_1_31_317 | 1 | PASS 3/3 | finish | 23 250 | 23 250 | 91324.99651622772 | 23 146: all equal | 9/9 | byte-equal | equal |
| HS01_4740_1_30_344 | 1 | PASS 3/3 | finish | 25 372 | 25 372 | 90329.54459309578 | 25 268: all equal | 9/9 | byte-equal | equal |
| HS01_4741_1_29_696 | 1 | PASS 3/3 | finish | 25 149 | 25 149 | 89681.81732654572 | 25 045: all equal | 9/9 | byte-equal | equal |
| HS02_5874_2_02_751 | 2 | PASS 3/3 | finish | 30 840 | 30 840 | 122779.16198301315 | 30 735: all equal | 9/9 | byte-equal | equal |
| HS02_5885_1_57_481 | 2 | PASS 3/3 | finish | 32 504 | 32 504 | 117462.12009191513 | 32 399: all equal | 9/9 | byte-equal | equal |
| HS03_4906_1_56_934 | 3 | PASS 3/3 | finish | 29 497 | 29 497 | 116958.32887172699 | 29 388: all equal | 9/9 | byte-equal | equal |
| HS04_6925_2_27_295 | 4 | PASS 3/3 | finish | 39 793 | 39 793 | 147295.45314073563 | 39 685: all equal | 8/8 | byte-equal | equal |
| HS04_6925_2_27_295_esc | 4 | PASS 3/3 | finish | 40 917 | 40 917 | 147295.45314073563 | 40 809: all equal | 9/9 | byte-equal | equal |
| HS05_5046_2_26_749 | 5 | PASS 3/3 | finish | 36 195 | 36 195 | 146762.49440145493 | 36 080: all equal | 9/9 | byte-equal | equal |
| HS06_5156_2_31_949 | 6 | PASS 3/3 | finish | 41 492 | 41 492 | 151958.33188414574 | 41 383: all equal | 9/9 | byte-equal | equal |
| HS07_5008_2_35_802 | 7 | PASS 3/3 | finish | 42 694 | 42 694 | 155818.18033218384 | 42 589: all equal | 9/9 | byte-equal | equal |
| HS08_5721_3_09_448 | 8 | PASS 3/3 | finish | 52 566 | 52 566 | 189522.7254652977 | 52 456: all equal | 9/9 | byte-equal | equal |
| HS09_6170_2_04_662 | 9 | not judged (0/3 equal) | gameover | 13 736 | - | - | 13 632: differ from n 7565 | 9/9 | byte-equal | from n 7565 |
| HS10_5523_2_48_443 | 10 | PASS 3/3 | finish | 46 496 | 46 496 | 168481.0589993 | 46 386: all equal | 9/9 | byte-equal | equal |
| HS11_6040_2_59_745 | 11 | PASS 3/3 | finish | 49 489 | 49 489 | 179803.02858829498 | 49 374: all equal | 9/9 | byte-equal | equal |
| HS12_9670_4_24_849 | 12 | PASS 3/3 | finish | 65 243 | 65 243 | 264724.98990154266 | 65 101: all equal | 9/9 | byte-equal | equal |
| HS13_8484_4_17_833 | 13 | not judged (0/3 equal) | gameover | 47 555 | - | - | 54 437: differ from n 35831 | 3/10 | byte-equal | from n 35831 |
| SR01_1_14_457_264 | 1 | PASS 3/3 | finish | 20 587 | 20 587 | 74446.96898698807 | 20 483: all equal | 6/6 | byte-equal | equal |
| SR01_1_15_797_240 | 1 | PASS 3/3 | finish | 19 048 | 19 048 | 75795.83044195175 | 18 944: all equal | 7/7 | byte-equal | equal |
| SR01_1_16_726_240 | 1 | PASS 3/3 | finish | 19 441 | 19 441 | 76724.99707317352 | 19 337: all equal | 7/7 | byte-equal | equal |
| SR02_1_28_992_264 | 2 | PASS 3/3 | finish | 24 394 | 24 394 | 88977.27187871933 | 24 289: all equal | 6/6 | byte-equal | equal |
| SR02_1_33_070_240 | 2 | PASS 3/3 | finish | 23 170 | 23 170 | 93079.16311597824 | 23 065: all equal | 7/7 | byte-equal | equal |
| SR03_1_36_884_264 | 3 | PASS 3/3 | finish | 26 481 | 26 481 | 96867.4233186245 | 26 372: all equal | 8/8 | byte-equal | equal |
| SR03_1_46_066_240 | 3 | not judged (3/3 equal) | gameover | 18 909 | - | - | 18 801: all equal | 6/6 | byte-equal | equal |
| SR03_1_50_730_264 | 3 | PASS 3/3 | finish | 30 135 | 30 135 | 110708.33227753639 | 30 026: all equal | 8/8 | byte-equal | equal |
| SR04_2_04_431_264 | 4 | PASS 3/3 | finish | 33 750 | 33 750 | 124405.3018438816 | 33 642: all equal | 8/8 | byte-equal | equal |
| SR05_2_10_850_264 | 5 | PASS 3/3 | finish | 35 451 | 35 451 | 130821.96844935417 | 35 336: all equal | 8/8 | byte-equal | equal |
| SR06_1_29_838_264 | 6 | PASS 3/3 | finish | 24 622 | 24 622 | 89825.7567191124 | 24 513: all equal | 8/8 | byte-equal | equal |
| SR06_1_36_163_132 | 6 | PASS 3/3 | finish | 13 205 | 13 205 | 96159.08999204636 | 13 096: all equal | 8/8 | byte-equal | equal |
| SR06_1_36_602_132 | 6 | PASS 3/3 | finish | 13 263 | 13 263 | 96598.48392724991 | 13 154: all equal | 8/8 | byte-equal | equal |
| SR07_2_05_840_264 | 7 | PASS 3/3 | finish | 34 119 | 34 119 | 125814.39273953438 | 34 014: all equal | 8/8 | byte-equal | equal |
| SR08_1_59_626_264 | 8 | not judged (3/3 equal) | gameover | 14 745 | - | - | 14 636: all equal | 7/7 | byte-equal | equal |
| SR09_1_29_321_264 | 9 | not judged (0/3 equal) | finish | 24 481 | 24 481 | - | 18 246: differ from n 12284 | 3/8 | byte-equal | from n 12284 |
| SR10_2_24_432_264 | 10 | PASS 3/3 | finish | 39 148 | 39 148 | 144428.02892565727 | 39 038: all equal | 7/7 | byte-equal | equal |
| SR11_2_00_382_132 | 11 | PASS 3/3 | finish | 16 775 | 16 775 | 120371.21097326279 | 16 660: all equal | 9/9 | byte-equal | equal |
| SR12_2_12_823_240 | 12 | PASS 3/3 | finish | 32 753 | 32 753 | 132854.1615986824 | 32 611: all equal | 7/7 | byte-equal | equal |

"Ball lines" is the number of reference lines with n up to LevelFinish (to the last line for a record without
LevelFinish) and the first one that differs in every run; "Headless phys2002" is the first n where the headless run's
trace differs from the retail run's (over all lines). The SR at LevelFinish equals `sr_double_at_levelfinish` on all
32 judged records in every run.

Over the 111 runs:

| Check | Result |
|---|---|
| runs | 111 ended, none failed; no `Player.exe` of the copy left after any run |
| repeats | the 3 runs of every record byte-equal in their raw records (37/37), so no second outcome appeared on BML+ 0.3.14 (HS13 has more than one on 0.3.12, below) |
| SR tail | 3 frames in every finished run, as `meta.json` |
| frames | equal to `executed_frames` on 35 records; SR09 and HS13 below |
| events | all kinds equal on the 32 judged records and on SR03_1_46_066_240, SR08 and HS09; SR09 and HS13 below |
| HS | not judged: the mod reads no HS yet (`hs` null in every run; `bml_hs` 0); the HS readout is S5's |
| mod checks | 0 delta mismatches, 0 keyboard-block frames, 0 FPU restores |
| cold values | movement check 4 and IVP seed 3560118427 at frame 0 in all 111 runs |
| times | a run (start of the CLI to its exit) 5.2 to 21.7 s, mean 8.4 s; the game's start to its main menu 2.59 to 5.17 s (mean 2.96); the level load 0.18 to 0.44 s; the frames at 3 489 to 11 827 frames/s (mean 7 662); menu wait 1 to 31 ms. The slowest runs were the first repeat's long HS records (HS08 21.7 s at 3 489 frames/s, its other two runs faster), while other projects' jobs ran on the machine |
| windows | no game window visible in 14 967 samples; **the focus fault**: the game's hidden window held the foreground in 7 to 11 samples of every start (882 in all, about 0.35 to 0.55 s per start) |

**The three records that differ are not judged**, and they differ for the same reason in all three runs. Their
outcomes are known to depend on the order of the game's CK objects (docs/engine.md 9.2 and 9.4: the number of
display modes and the Default Mat move them, and only them, in the headless engines). A short arm in
`runtime/retail/copy-0312` (the same player and machine, BML+ 0.3.12+6c9a693, the mod `btsio-0312-52093bdc` built
from the same tree; one run each of SR09, HS09 and the control, five of HS13: one in S4, four in the independent
check `retail-verify0`) separates the loader from the mod:

| Record (not judged) | BML+ 0.3.14 (the gate) | BML+ 0.3.12 (the arm) | Headless phys2002 |
|---|---|---|---|
| SR09_1_29_321_264 | leaves the reference at n 12 284 and finishes the level: LevelFinish 24 481, SR 89306.817330122 (the record's name says 1:29.321), 3 tail frames; the reference's 4 deaths and GameOver (18 350) do not happen | equal to the reference on all 18 246 lines, GameOver at 18 350, events 8/8 kinds | equal to the reference, GameOver at 18 350 |
| HS09_6170_2_04_662 | leaves the reference at n 7 565, GameOver at 13 736 as the reference; events 9/9 kinds | equal to the reference on all 13 632 lines | leaves the reference, and the 0.3.14 run, at n 7 565 |
| HS13_8484_4_17_833 | leaves the reference at n 35 831, GameOver at 47 555 (the reference: 54 551), the same in 4 of 4 runs (3 in the gate, 1 in the check) | **not single-valued**, 5 runs with 4 endings: 2 equal to the reference on every line, GameOver at 54 551, events 10/10 kinds, the raw records byte-equal to each other (sha256 `da87aca4...`); 3 leave it at n 42 749 and then end three ways: the end of the input (63 280 frames, no LevelFinish; S4's run, which parts from the headless run at n 44 835), LevelFinish at 63 278, GameOver at 54 441 | leaves it at n 42 749; LevelFinish at 63 278 |
| SR01_1_14_457_264 (control) | PASS 3/3 | PASS; the raw records byte-equal to the 0.3.14 runs' | equal |

So BML+ 0.3.12 reproduces the recordings (made on 0.3.12) on SR09 and HS09 and 0.3.14 does not. HS13 is
reproduced on 0.3.12 in 2 of 5 runs and never on 0.3.14 (0 of 4): on 0.3.12 it has a branch point at n 42 749 that a
run takes or not, and the branch is a second outcome (the headless engine takes it too), while 0.3.14 leaves the
recording earlier, at n 35 831, every time. SR09 and HS09 rest on one run each on 0.3.12. Why a run on 0.3.12 takes
the branch at n 42 749 or not is not explained (**assumption**, not measured: something that varies from start to
start, as the heap-ordered ball contacts of section 14 of `docs/retail-design.md` do). The two arms share the
player, the machine, the game files and the mod's sources (two builds, one per SDK). The explanation of the
difference between the loaders, an **assumption** not measured directly: BML+ 0.3.14 creates a different number of CK objects before or during the level than 0.3.12 (it
edits scripts with `Behavior::Edit`, adds its own objects), which moves the CK ids, the behaviour order and so these
id-sensitive records, as 28 display modes with the Default Mat move HS13 to n 35 831 in the headless engine
(docs/engine.md 9.2), the same n as on 0.3.14 here. None of the 32 judged records is affected. These differences are
the game's, not the Studio's: a retail run on BML+ 0.3.14 is the retail truth for that loader.

**The delayed-RUN arm** (`--run-delay-ms 10000 --repeat 1`, the six records of the view-rule row in `docs/engine.md` 11.4, taken as the render gate's window set:
SR01_1_14_457_264, HS04_6925_2_27_295, SR06_1_36_163_132, HS09_6170_2_04_662, HS11_6040_2_59_745,
SR08_1_59_626_264): the game waited 10 034 to 10 066 ms at its main menu; all six runs' raw records are byte-equal to
the gate's, with the same judged result and the same cold values (`--compare`: 6/6 the same). A held start at the
menu changed nothing on these records.

Not run: the gate on `copy-0312` as a whole (only the four records above: once each, HS13 five times); more than one copy at a time
(the gate supports it; one copy keeps one `Player.exe` on the machine); records with an edit, or with
`--legacy-edit off`; HS (S5); a drawn or paced run (S6). The focus fault was fixed afterwards (the next section).

## The focus guard (step retail-focus)

**The fault.** At about 300 hidden starts before this step, a window of the game that was never visible held the
foreground for 0.3 to 0.6 s. Some series stole at every start, some at no start.

**Diagnosis.** The tool was a read-only sampler (`runtime/retail-focus/focus_sampler.py`, not tracked). Every 10 ms
it logged the foreground window (handle, class, title by `InternalGetWindowText`, process, thread, visible, owner)
and `GetLastInputInfo`. A WinEvent hook, run out of context, logged `EVENT_SYSTEM_FOREGROUND` and the game's
window events. It used `btstudio check --probe` starts on `copy-0314`.

| Finding | Numbers |
|---|---|
| the window | always the game's main window (class `Ballance`, hidden, main thread), created about 0.13 to 0.17 s after the start; no splash window; the game's other windows (IME, OLE, `CicMarshalWnd`, `MSCTFIME UI`, GDI+ on a second thread) never take it |
| the stretch | one per start, 29 to 32 samples at 10 ms (0.45 s), starting 0.92 to 1.13 s after the start; it ends when the mod's hand-back runs. While the stretch lasts, the user's window (the foreground before the start) has lost the keyboard |
| the call | logged by a diagnostic build of the guard DLL: at about 0.8 s the game calls `SetFocus` on its hidden main window (`HCBT_SETFOCUS`). Windows then moves the foreground, then asks `HCBT_ACTIVATE`. About 0.5 s later there is a second activation without `SetFocus` (`HCBT_ACTIVATE` at 1.3 to 1.8 s) |
| what decides it | the age of the process chain that starts the game, not the game. Each series began from a fresh call of this step's shell. Its first starts stole, and none stole after about 30 to 36 s: 8 of 10 then 0, 8 of 15 then 0, poll only 6 of 12 then 0, 12 s pauses 2 of 6, a 40 s wait before the first start 0 of 2. No user input fell into any of these starts. The foreground before was always the same editor window, which is not an ancestor of the launcher. Even in starts that did not steal, `EVENT_SYSTEM_FOREGROUND` fired for the `Ballance` window at about 0.92 s: the game makes the same request every time, and only Windows' grant differs. **Assumption** (Windows' documented rule, not traced in the kernel): the game may set the foreground when the process that started it may, and in this environment the launcher's right lapses about 30 s after its own start. The S4 gate, which stole at every start for 30 minutes, was probably started under a launcher that kept the right (not measured) |

**Measures tried.**

| Measure | Result |
|---|---|
| a `WH_CBT` hook on the game's main thread, set by the 64-bit core (the hook procedure would run in the Studio) | `SetWindowsHookEx` succeeded 18 to 63 ms after the resume (error 87 before the thread had a window queue). It got 0 callbacks, and the game still stole (26 to 44 samples, 3 starts). Dropped |
| a `WH_CBT` hook inside the game refusing `HCBT_ACTIVATE` (Ballrain's no-focus launcher) | no window of the game was ever in front, but the foreground was **empty** (no window) from about 1.0 s until the game exited at about 2.5 s, in 4 of 4 starts: the user's window had lost the keyboard to none. Not enough |
| the same, also refusing `HCBT_SETFOCUS` | the empty stretch moved to the second activation (about 1.3 to 1.6 s until the exit). Not enough |
| the same plus `LockSetForegroundWindow(LSFW_LOCK)` in the game before its first window | the user's window kept the foreground through both activations. Chosen |
| the game on its own desktop (`CreateDesktop`, `STARTUPINFO.lpDesktop`) | not run. Ballrain recorded it as unusable (`ballrain/instances.py`, `hidden_startupinfo`): off the input desktop Direct3D reports no HAL device and Player.exe exits with "No render driver found", so it is a dead end for pictures |

**The measure.** A hidden start of a 32-bit game (`Bin/Player.exe` with the I386 machine type) goes like this:

1. The core creates the game suspended in its job, as before.
2. It runs `BTStudioIO_start.exe <pid> <tid> <dll>` (x86, in the same job, at most 10 s).
3. The helper first loads `BTStudioIO_nofocus.dll` as an image without running it. A missing, damaged or 64-bit
   file fails there (exit code 7), before the game has run anything.
4. The helper queues `LoadLibraryW` of the DLL as an APC on the game's main thread.
5. The core resumes the game and waits until the DLL sets the event named by `BTS_RETAIL_NOFOCUS_EVENT` (a variable
   the core adds to the game's environment).
6. The game's main thread runs the APC during the loader's start-up, before `WinMain`. `DllMain` calls
   `LockSetForegroundWindow(LSFW_LOCK)`, which fails harmlessly when the game may not set the foreground. It then
   sets a `WH_CBT` hook on that thread alone (hmod NULL) that refuses `HCBT_ACTIVATE`, and sets the event.

If the helper cannot run, the core ends the game before it ever ran, and the run fails: "the game could not be
started hidden without taking the keyboard focus: ...". If the event does not come within 10 s, the core ends the
game, and the message says that the game ran without the guard meanwhile. The guard is found beside the resolved
mod file. Without it, a hidden start is refused before anything starts (`BTS_E_NOT_READY`, "the mod's folder has no
BTStudioIO_start.exe ... Use a complete build of the mod, or start the game visible"). A visible start
(`--visible`, `BTS_RETAIL_VISIBLE`) uses no guard, and nor does a 64-bit stand-in such as the tests' fake player.
Sources: `mod/nofocus/`; `os::SpawnOptions::focus_start` / `focus_hook`.

The mod's own hand-back (`focus.cpp`, from `OnLoad` and every 100 ms) stays. With the guard the game never holds
the foreground, so the hand-back finds nothing to do.

**Why it does not depend on who is in front.** The lock and the hook run inside the game, on its main thread, before
its first window. Nothing the launcher does or holds is involved: not the Studio, not its terminal, and not whether
any of them is the foreground process.
- When the game may set the foreground, which is the case that steals, the lock succeeds and none of its calls can
  move the foreground.
- When it may not, it cannot take the foreground anyway.

The case "the Studio is the foreground process when it starts the game" (a GUI button, a CLI in a terminal in front)
**was not run**: testing it would take the maintainer's foreground. In the batches below the launcher held the
foreground right, which is what that case gives the game.

**Result, final build** (core of this step, mod `btsio-0314-408e60d2`):

| Check | Result |
|---|---|
| guarded hidden starts | 57 `check --probe` starts in 13 batches, each batch from a fresh call. 55 were confirmed live: right after the start the sampler could still take and release the foreground lock, so the launcher chain still held the right. 16 743 samples at 10 ms: 0 with a game window in front, 0 with an empty foreground, 0 foreground changes without user input, 0 with a visible game window; 57 of 57 probes reached the main menu |
| controls | each batch ended with one start of the HEAD core (no guard) from the same sampler process. 11 of 13 stole (20 to 111 samples). The 2 that did not came after the launcher's right had lapsed (the machine ran slowly then): the sampler could not take the lock after them, and they had no guard |
| an earlier build (`btsio-0314-b460f890`, the same DLL source, the helper without its DLL check) | 60 starts in 12 batches, all 60 live: 13 493 samples, 0 faults of any kind; 12 of 12 controls stole (30 to 35 samples) |
| the lock | positive control, one guarded `play --run-delay-ms 6000` from a fresh call: 4 s in, the sampler's `LSFW_LOCK` failed, because the game held the lock; after the exit it succeeded. After 115 of the 117 guarded starts the sampler could take the lock, so the game's lock had ended with the game. The other 2 came 31.3 and 31.7 s after the sampler's start, when its right had lapsed: the unguarded control after each could not lock either, and the next batch's first start could |
| records | `gate_retail.py --compare runtime/retail-s4/gate1/summary.json` on 8 records of 8 levels (SR01 to SR06, HS07, HS10), 3 runs each, on the final build: GATE PASS, 8/8 judged, runs equal 8/8. The raw records are byte-equal to S4's (`--compare`: 8/8 "the same"; no field changed). 4 189 window samples: 0 game-foreground, 0 empty-foreground, 0 visible. The same on `btsio-0314-b460f890` (2 723 samples) |
| failure paths, live | a helper that is not a program: the game ends before it ran, after 0.14 s, with the message above (Windows error 216). A guard DLL that is not a library: before the DLL check, the 10 s wait ended the game; with the check it ends before it ran (0.4 s, "... is not a 32-bit library that can be loaded"). No `Player.exe` was left after either |
| tests | `ctest` passes. New case: a hidden start of a 32-bit `Player.exe` is refused without the guard beside the mod, and a visible start does not ask for it. The stall, crash and kill-before-LOADED cases pass unchanged. They use the 64-bit fake player, so the guard itself is not exercised offline |
| pictures | throwaway capture build of the mod (`runtime/retail-focus/capsrc`, not tracked): a post-sprite callback of the game's render context, `DumpToMemory` of the back buffer at the main menu. With the guard: 1440 x 1080, 32 bpp, 226 colours. Without it (HEAD core): byte-equal frames. The frames show the BML+ banner on black: the menu's own 3D scene was not yet drawn in the 60 to 250 frames before the run, with or without the guard |
| cost | the same session, final build: the probe's start to main menu (`load_ms`) was 2 542 to 11 100 ms (median 3 320) in the 57 guarded starts, and 2 748 to 23 867 ms (median 4 034) in the 13 controls. The controls always ran last in a batch, on a machine that slowed at times. The gate's start to main menu (`launch_s`) was 2.42 to 8.12 s (median 2.81). So the guard adds no cost that shows above this machine's noise. Its own step (one helper process, the DLL check and the APC, the event wait) was not timed separately |

**This step's own runs took the foreground.** The diagnosis and the controls were made while the maintainer worked
at the machine:
- 51 recorded starts held the foreground for about 0.3 to 0.6 s each, and one for 1.1 s: 28 diagnostic starts and
  the spike, and 23 controls. A further start of the spike went unrecorded (its sampler failed).
- 8 starts of the hook-only variants left the foreground empty for about 1.5 s each.
- The sampler took and released the foreground lock about 130 times, for microseconds each.
- No window of the game was ever visible.

**Not covered.**
- The lock lasts as long as the game. Meanwhile Windows does not let other programs bring themselves to the front.
  The user's own Alt key or click still switches windows and lifts the lock, as Windows documents (not measured
  here).
- The guard covers the game's main thread. No other thread of the game created a top-level window that could be
  activated.
- A guard DLL that maps but fails in `DllMain` lets the game run for up to 10 s without it before it is ended (not
  run).
- The game on BML+ 0.3.12 (`copy-0312`). Its guard build exists (`btsio-0312-408e60d2`, built offline: imports and
  path scan clean). It was not installed or run, and `copy-0312` still holds `btsio-0312-52093bdc`, so a hidden
  start there is refused until the new build is installed.
- If the user clicks or presses Alt before the game's `SetFocus` (about 0.8 s after the start), Windows lifts the
  lock. If the game may still set the foreground then, it would leave the foreground empty, as in the hook-only
  measure above (not run).
- With two guarded games at once, the second presumably cannot take the lock while the first holds it. It is
  unprotected if the first ends before the second's activations (not run; the retail module starts one game per
  copy).
- A GUI start and a start while the user types (S6, S7).

## Full trace fields and HS (S5)

The mod fills every field of the trace record the headless 2002 engine fills that the game can give, and reads the
game's HS at the end of each run. Mod build **`btsio-0314-3c55f0ef`** (the 0.3.12 arm `btsio-0312-3c55f0ef` builds;
not run), run on 2026-12-08 in `runtime/retail/copy-0314` (BallancePlayer 0.3.8.0, BML+ 0.3.14+a630008).

### What the record holds now

At F5 of each frame (after the game's behaviours and physics), as `Host::fill` in the headless host:

| Field | In retail |
|---|---|
| `ivp_time`, `psi_count`, `psis_this_frame` | the 2002 DLL's clock (`current_time`, `time_of_last_psi`); PSIs counted from the clock read at frame 0's time hook, and from 0 after frame 0's clock reset |
| `ivp_pos`, `ivp_quat`, `velocity`, `angular_velocity`, `BTS_TF_IVP` | the ball's IVP core, found among the awake movable objects or the root cluster's objects, as the host finds it |
| `contact_total`, `contact_count`, contacts' `kind`, `pressure`, `gap`, `BTS_TF_AIRBORNE` | the ball's friction contacts; the kind from the level's physics groups and the partner's name |
| contacts' `normal`, `point` | **zero**: the host copies them with contact observers patched into the DLL, which the retail game does not have (design 2, "Image patches"; S5b) |
| `ball_name`, contacts' `other` | **`0xFFFFFFFF`**: name indices into the level blob, which retail does not send |
| `camera_pos`, `camera_dir`, `camera_yaw`, `BTS_TF_CAMERA` | `InGameCam`, the direction to its target, the `Cam_OrientRef` yaw |
| `followers` | small score balls in flight: the visible small balls of every score ball whose touched ball is hidden (the host's count, Ballrain's criterion) |

None of this allocates memory while the game plays (fixed members, the context's own id lists), so the new fields
add no allocation to the game's heap (design 3.1 "S5 as built", and the A/B below); the code of the earlier steps
(the event list, the name lookups, the log lines) still allocates as before.

The HS readout, at the end of every run right before RESULT (after a LevelFinish that is when the SR tail ends, the
frame the counter stops, as Ballrain's rule reads it): `points`, `lives`, `life_bonus` (`Energy` row 0), `level_bonus`
(`AllLevel` column 6 of the current level), `followers`, and `hs` = points + 20 × followers + lives × life bonus +
level bonus. The mod logs the HS and the time from its last record to DONE.

Also in this step:
- `SharedBlock::open` checks the shared block's header against the mapped size (`mod/src/shm_layout.hpp`, unit test
  "retail: the mod refuses a shared block whose areas lie outside it").
- `retail check` on a folder without BML+ reports `bml_cfg` missing ("BML+ is not installed, so it has no settings
  yet") instead of OK (unit test in "retail: the copy check"; a CLI run on an empty folder gives `missing`).
- `bts_retail_verify_traces` also compares the AIRBORNE bit, the contact counts and each stored contact's kind,
  pressure and gap, and leaves frame 0's `psis_this_frame` out (unit test "retail verify: the ball's contacts are
  compared where both runs have IVP fields").
- `mod/build/build_mod.py`'s path scan skips the `.reloc` section: a build had relocation offsets that read as
  `T:\:t:`, which is not a path.
- `scripts/gate_retail.py`: `--verify-engine`/`--verify-game-root`, per-field comparisons of the raw records with the
  headless run's and the earlier gate's, the SR at LevelFinish of RESULT against the LevelFinish record's own
  `sr_ms`, the small balls against `meta.json`, the time to DONE, and "runs equal" without frame 0's clock (design 9,
  "S5 as built").

### Result of 2026-12-08

`scripts/gate_retail.py --repeat 3 --mod <the build> --verify-engine <final4 x86p2002 engine> --verify-game-root
runtime/game --headless <gate_reference.py --backend phys2002 output> --compare runtime/retail-s4/gate1/summary.json`
on all 37 records: 111 starts of the game, one at a time, 1 390 s. The headless side is the engine
`bts-x86p2002-ba5ba279-4eb67969` (`runtime/engine/final4`) with the game folder `runtime/game`; its reference run
(`gate_reference.py --backend phys2002`, the records compared per field below) gave CLI = batch 37/37 and retail
32/32.

**The gate passes.** Summary line: `mod btsio-0314-3c55f0ef; BML+ 0.3.14+a630008; Player 0.3.8.0; retail 32/32 judged
(LevelFinish 32, SR 32, ball trace 32); events 32/32; HS 32/32 (small balls 32/32); SR record 32/32; verify 32/32
judged; cold values 37/37; runs equal 37/37; PASS 32/32 judged; GATE PASS`.

**1. The judged result is S4's.** `--compare` against S4's gate (`runtime/retail-s4/gate1`): on all 37 records the
pass, the LevelFinish frame, both SRs, the ball trace, the events, the SR tail and the cold values are the same; only
the raw records' hashes changed, and on 37 of 37 records only in the fields this step fills (the IVP clock and PSIs,
the IVP, AIRBORNE and CAMERA bits, the IVP core, the contacts, the camera, `followers`). Every byte S4's mod filled
(frame, delta, keys, game time, SR, the BALL, INGAME, PAUSED, FINISHED and SR_RUNNING bits, ball type and matrix,
sector, points, lives, life bonus, `ball_name`, `reserved1`) is equal on every frame of every record. Per field on
three records (the frames that differ from S4's records and the first n; **bold**: filled since this step):

| Field | SR01_1_14_457_264 (20 587 records) | SR11_2_00_382_132 (16 775 records) | HS01_4736_1_32_258 (23 430 records) |
|---|---|---|---|
| `frame` | equal | equal | equal |
| `delta_ms` | equal | equal | equal |
| `keys` | equal | equal | equal |
| `game_time_ms` | equal | equal | equal |
| `sr_ms` | equal | equal | equal |
| **`ivp_time`** | 20 587 from n 1 | 16 775 from n 1 | 23 430 from n 1 |
| **`psi_count`** | 20 582 from n 6 | 16 772 from n 4 | 23 426 from n 5 |
| **`psis_this_frame`** | 10 253 from n 1 | 16 348 from n 4 | 12 597 from n 5 |
| `flags.BALL` | equal | equal | equal |
| **`flags.IVP`** | 19 654 from n 934 | 15 267 from n 519 | 22 573 from n 858 |
| **`flags.AIRBORNE`** | 6 756 from n 934 | 9 723 from n 519 | 8 080 from n 858 |
| `flags.INGAME` | equal | equal | equal |
| `flags.PAUSED` | equal | equal | equal |
| `flags.FINISHED` | equal | equal | equal |
| `flags.SR_RUNNING` | equal | equal | equal |
| **`flags.CAMERA`** | 20 587 from n 1 | 16 775 from n 1 | 23 430 from n 1 |
| `flags.other` | equal | equal | equal |
| `ball_type` | equal | equal | equal |
| **`contact_count`** | 12 898 from n 987 | 5 544 from n 554 | 14 493 from n 908 |
| **`contact_total`** | 12 898 from n 987 | 5 544 from n 554 | 14 493 from n 908 |
| **`followers`** | equal | 1 163 from n 4 311 | 12 519 from n 6 654 |
| `sector` | equal | equal | equal |
| `points` | equal | equal | equal |
| `lives` | equal | equal | equal |
| `life_bonus` | equal | equal | equal |
| `ball_name` | equal | equal | equal |
| `ball_matrix` | equal | equal | equal |
| **`ivp_pos`** | 19 654 from n 934 | 15 267 from n 519 | 22 573 from n 858 |
| **`ivp_quat`** | 19 654 from n 934 | 15 267 from n 519 | 22 573 from n 858 |
| **`velocity`** | 19 654 from n 934 | 15 267 from n 519 | 22 573 from n 858 |
| **`angular_velocity`** | 19 601 from n 987 | 15 164 from n 554 | 22 523 from n 908 |
| **`camera_pos`** | 20 587 from n 1 | 16 775 from n 1 | 23 430 from n 1 |
| **`camera_dir`** | 20 587 from n 1 | 16 775 from n 1 | 23 430 from n 1 |
| **`camera_yaw`** | 20 587 from n 1 | 16 775 from n 1 | 23 430 from n 1 |
| `reserved1` | equal | equal | equal |
| **`contacts[0].other`** | 12 898 from n 987 | 5 544 from n 554 | 14 493 from n 908 |
| **`contacts[0].kind`** | 12 841 from n 987 | 5 506 from n 554 | 14 412 from n 908 |
| **`contacts[0].normal`** | equal | equal | equal |
| **`contacts[0].point`** | equal | equal | equal |
| **`contacts[0].pressure`** | 11 093 from n 1 010 | 3 896 from n 566 | 12 743 from n 933 |
| **`contacts[0].gap`** | 12 898 from n 987 | 5 544 from n 554 | 14 493 from n 908 |
| `contacts[1..3].*` | as `contacts[0]`, on fewer frames (`normal`, `point` equal) | same | same |

The contacts' normal and point stay zero, as in S4's records. The three runs of a record are equal except in record
0's `ivp_time` and `psis_this_frame` (below), so "runs equal" now compares the records without those two (37/37).

**2. Retail against headless (`retail play --verify`, every run).** On the 32 judged records all 96 runs are equal on
the ball (the BALL flag and the matrix bit for bit on every frame), the LevelFinish frame, the SR at LevelFinish, the
final SR and the trace hash. SR03_1_46_066_240 and SR08_1_59_626_264 (not judged, GameOver) are equal too; SR09, HS09
and HS13 differ where their ball traces leave the headless run (S4's finding: the loader's). Per field over the raw
records (a passing run of each judged record against the headless run's records):

| Field | Differs | Reason |
|---|---|---|
| `ball_name`, contacts' `other` | every frame with a ball or a contact | retail sends no level blob: `0xFFFFFFFF` (design 4.2) |
| contacts' `normal`, `point` | every stored contact | zero in retail: no contact observers (design 2; S5b) |
| `ivp_time`, `psis_this_frame` | record 0 only (`psis_this_frame` on some records) | frame 0 runs on the clock before the reset: in retail the menu's physics clock (1.63 to 3.50 s in the 160 runs of this step's builds), in the host 6.54 s after its boot ticks (all 37 records); record 0's PSI count depends on that clock's phase. Two starts of the game differ there too |
| `camera_pos`, `camera_dir` | from some n on, on 25 of 32 judged records; `camera_yaw` equal | Ballrain's known camera residual (design.md 8.6, "about 7e-4"); the largest here are larger: position 0.0049 and direction 1.3e-4 (HS12), 0.0042 (SR04), 0.0021 (SR12), the rest at most 0.0016 world units |
| `points` | 18 single frames on 15 of 32 judged records | retail takes a 500 ms point off one frame after the host, then both agree (docs/engine.md "Points one frame late in retail at exact multiples of 500 ms", which counts the same 18 frames on 15 records against the recordings); at every such frame retail is one point higher and the frames on both sides are equal |
| `followers` | while small balls fly | the final4 engine writes 0; against the final5 x64soft engine, which counts them (`bts-x64soft-ba5ba279-bd37c8d6`, `gate_reference.py --backend x87soft`), equal on every frame of the 35 records whose ball follows the headless run |

Every other field is equal bit for bit on every frame of the 32 judged records: `ivp_time` and `psis_this_frame` after
frame 0, `psi_count`, `ivp_pos`, `ivp_quat`, `velocity`, `angular_velocity`, the IVP, AIRBORNE and CAMERA bits,
`contact_total`, `contact_count`, and each contact's `kind`, `pressure` and `gap`. No field differs outside the list
above. On the not-judged SR09 the velocity parts one frame before the ball matrix (n 12 283, the last bit of one
component, the position still equal), which is where that record's divergence starts. `verify`'s first secondary
difference is `points` on the 15 records above and none on the other judged records.

**3. HS.** On all 32 judged records, which all finish their level, the game's HS equals `meta.json` `hs` in all 3 runs,
and the small balls in flight equal `hs_followers` (0 to 27). The records that do not finish their level: the readout
is where the run ended, and the mod's `hs` there is the formula on the values read, with the level bonus, which the
game awards only at a level's end (**assumption**), so it is not a score the game shows. The core therefore reports
`hs` as `null` (-1) unless the level was finished, as the references' `meta.json` `hs` is `null` on these records; the
parts are still reported (retail-fix-b0; the table's `hs field` column is the mod's sum as S5 measured it):

| Record | End | Points | Lives | Level bonus | Small balls | `hs` field | BML+'s HS |
|---|---|---|---|---|---|---|---|
| SR03_1_46_066_240 | GameOver, n 18 909 | 873 | 0 | 300 | 0 | 1173 | 873 |
| SR08_1_59_626_264 | GameOver, n 14 745 | 919 | 0 | 800 | 0 | 1719 | 919 |
| HS09_6170_2_04_662 | GameOver, n 13 736 | 2321 | 0 | 900 | 0 | 3221 | 2321 |
| HS13_8484_4_17_833 | GameOver, n 47 555 | 3395 | 0 | 1300 | 0 | 4695 | 3395 |
| SR09_1_29_321_264 | LevelFinish, n 24 481 (its recording ends in GameOver; S4) | 921 | 4 | 900 | 0 | 2621 | 0 |

BML+'s own HS (`bml_hs`) reads 0 after a LevelFinish and the points at a GameOver on BML+ 0.3.14.

Per record (HS and verify over the 3 runs; "DONE" is the largest time in ms from the last record to DONE, from the mod's
line in the copy's log):

| Record | Lv | Result | End | HS (retail) | meta `hs` | small balls (meta) | verify (judged: ball, LevelFinish, SR) | first other difference | DONE after last record |
|---|---|---|---|---|---|---|---|---|---|
| HS01_4736_1_32_258 | 1 | PASS 3/3 | finish | 4736 | 4736 | 12 (12) | 3/3 equal | none | 1.1 |
| HS01_4738_1_31_317 | 1 | PASS 3/3 | finish | 4738 | 4738 | 12 (12) | 3/3 equal | none | 0.9 |
| HS01_4740_1_30_344 | 1 | PASS 3/3 | finish | 4740 | 4740 | 12 (12) | 3/3 equal | none | 1.2 |
| HS01_4741_1_29_696 | 1 | PASS 3/3 | finish | 4741 | 4741 | 12 (12) | 3/3 equal | none | 0.6 |
| HS02_5874_2_02_751 | 2 | PASS 3/3 | finish | 5874 | 5874 | 24 (24) | 3/3 equal | none | 2.1 |
| HS02_5885_1_57_481 | 2 | PASS 3/3 | finish | 5885 | 5885 | 24 (24) | 3/3 equal | points n 28 419 | 0.6 |
| HS03_4906_1_56_934 | 3 | PASS 3/3 | finish | 4906 | 4906 | 0 (0) | 3/3 equal | none | 1.3 |
| HS04_6925_2_27_295 | 4 | PASS 3/3 | finish | 5765 | 5765 | 8 (8) | 3/3 equal | points n 27 832 | 0.6 |
| HS04_6925_2_27_295_esc | 4 | PASS 3/3 | finish | 6925 | 6925 | 0 (0) | 3/3 equal | points n 28 612 | 1.0 |
| HS05_5046_2_26_749 | 5 | PASS 3/3 | finish | 5046 | 5046 | 0 (0) | 3/3 equal | points n 35 538 | 1.4 |
| HS06_5156_2_31_949 | 6 | PASS 3/3 | finish | 5156 | 5156 | 18 (18) | 3/3 equal | points n 28 300 | 1.2 |
| HS07_5008_2_35_802 | 7 | PASS 3/3 | finish | 5008 | 5008 | 0 (0) | 3/3 equal | points n 28 161 | 1.7 |
| HS08_5721_3_09_448 | 8 | PASS 3/3 | finish | 5721 | 5721 | 12 (12) | 3/3 equal | points n 28 861 | 0.8 |
| HS09_6170_2_04_662 | 9 | not judged (0/3 equal) | gameover | 3221 | - | 0 (-) | 0/3 equal | ivp_pos n 7 565 | 0.0 |
| HS10_5523_2_48_443 | 10 | PASS 3/3 | finish | 5523 | 5523 | 6 (6) | 3/3 equal | points n 28 772 | 1.0 |
| HS11_6040_2_59_745 | 11 | PASS 3/3 | finish | 6040 | 6040 | 6 (6) | 3/3 equal | points n 28 203 | 0.7 |
| HS12_9670_4_24_849 | 12 | PASS 3/3 | finish | 9670 | 9670 | 27 (27) | 3/3 equal | points n 36 022 | 1.4 |
| HS13_8484_4_17_833 | 13 | not judged (0/3 equal) | gameover | 4695 | - | 0 (-) | 0/3 equal | ivp_pos n 35 831 | 0.1 |
| SR01_1_14_457_264 | 1 | PASS 3/3 | finish | 1552 | 1552 | 0 (0) | 3/3 equal | none | 1.1 |
| SR01_1_15_797_240 | 1 | PASS 3/3 | finish | 1849 | 1849 | 0 (0) | 3/3 equal | none | 1.7 |
| SR01_1_16_726_240 | 1 | PASS 3/3 | finish | 1847 | 1847 | 0 (0) | 3/3 equal | none | 0.6 |
| SR02_1_28_992_264 | 2 | PASS 3/3 | finish | 1622 | 1622 | 0 (0) | 3/3 equal | none | 1.3 |
| SR02_1_33_070_240 | 2 | PASS 3/3 | finish | 1813 | 1813 | 0 (0) | 3/3 equal | none | 0.8 |
| SR03_1_36_884_264 | 3 | PASS 3/3 | finish | 2106 | 2106 | 0 (0) | 3/3 equal | none | 2.0 |
| SR03_1_46_066_240 | 3 | not judged (3/3 equal) | gameover | 1173 | - | 0 (-) | 3/3 equal | none | 0.0 |
| SR03_1_50_730_264 | 3 | PASS 3/3 | finish | 1978 | 1978 | 0 (0) | 3/3 equal | points n 27 833 | 1.0 |
| SR04_2_04_431_264 | 4 | PASS 3/3 | finish | 2791 | 2791 | 0 (0) | 3/3 equal | points n 27 832 | 0.8 |
| SR05_2_10_850_264 | 5 | PASS 3/3 | finish | 3098 | 3098 | 4 (4) | 3/3 equal | points n 27 839 | 0.8 |
| SR06_1_29_838_264 | 6 | PASS 3/3 | finish | 2540 | 2540 | 6 (6) | 3/3 equal | none | 1.0 |
| SR06_1_36_163_132 | 6 | PASS 3/3 | finish | 2767 | 2767 | 6 (6) | 3/3 equal | none | 1.0 |
| SR06_1_36_602_132 | 6 | PASS 3/3 | finish | 2546 | 2546 | 0 (0) | 3/3 equal | none | 1.5 |
| SR07_2_05_840_264 | 7 | PASS 3/3 | finish | 2788 | 2788 | 0 (0) | 3/3 equal | points n 27 829 | 1.1 |
| SR08_1_59_626_264 | 8 | not judged (3/3 equal) | gameover | 1719 | - | 0 (-) | 3/3 equal | none | 0.0 |
| SR09_1_29_321_264 | 9 | not judged (0/3 equal) | finish | 2621 | - | 0 (-) | 0/3 equal | velocity n 12 283 | 1.3 |
| SR10_2_24_432_264 | 10 | PASS 3/3 | finish | 2311 | 2311 | 0 (0) | 3/3 equal | points n 27 944 | 0.9 |
| SR11_2_00_382_132 | 11 | PASS 3/3 | finish | 2979 | 2979 | 0 (0) | 3/3 equal | none | 1.0 |
| SR12_2_12_823_240 | 12 | PASS 3/3 | finish | 2754 | 2754 | 6 (6) | 3/3 equal | none | 0.7 |

Over the 111 runs: at most 2.1 ms from the last record to DONE (the core's stall timeout is 20 s); 0 delta mismatches,
0 keyboard-block frames, 0 FPU restores; cold values 37/37; menu wait 1 to 31 ms; the game's start to its main menu
2.48 to 20.4 s (median 3.56), the level load 0.20 to 0.57 s, 1 253 to 9 331 frames/s (mean 5 290; other projects'
engines ran on the machine during this gate); no game window visible and none in the foreground in 20 865 samples, the
foreground never empty. Over all of this step's 286 starts (the smoke run's 4, gate1's 111, the A/B's 60 and
gate2's 111): 43 833 samples, no game window in the foreground, none visible, the foreground never empty.

Per record against headless (the fields of the table above that do not differ on every frame; the run whose records
were compared):

| Record | run | camera max position / direction | points frames (n) | other known | unexplained | followers vs final5 | outside the readout vs S4 |
|---|---|---|---|---|---|---|---|
| HS01_4736_1_32_258 | 1 | - | - | - | none | equal | none |
| HS01_4738_1_31_317 | 1 | 0.000366 / 8.56e-06 from n 6 590 | - | - | none | equal | none |
| HS01_4740_1_30_344 | 1 | 0.000305 / 7.29e-06 from n 7 011 | - | - | none | equal | none |
| HS01_4741_1_29_696 | 1 | 1.53e-05 / 2.98e-07 from n 7 127 | - | - | none | equal | none |
| HS02_5874_2_02_751 | 1 | 0.000916 / 1.94e-05 from n 12 390 | - | - | none | equal | none |
| HS02_5885_1_57_481 | 1 | 0.000305 / 5.36e-06 from n 13 598 | 1 frames: n 28419 | - | none | equal | none |
| HS03_4906_1_56_934 | 1 | - | - | - | none | equal | none |
| HS04_6925_2_27_295 | 1 | 0.000977 / 2.36e-05 from n 7 287 | 1 frames: n 27832 | - | none | equal | none |
| HS04_6925_2_27_295_esc | 1 | 0.000977 / 2.36e-05 from n 7 287 | 1 frames: n 28612 | - | none | equal | none |
| HS05_5046_2_26_749 | 1 | 0.000282 / 7.12e-06 from n 31 244 | 1 frames: n 35538 | - | none | equal | none |
| HS06_5156_2_31_949 | 1 | 0.00159 / 4.1e-05 from n 3 000 | 1 frames: n 28300 | - | none | equal | none |
| HS07_5008_2_35_802 | 1 | 0.000217 / 4.89e-06 from n 19 715 | 1 frames: n 28161 | - | none | equal | none |
| HS08_5721_3_09_448 | 1 | 0.00061 / 1.25e-05 from n 3 885 | 2 frames: n 28861, 46057 | - | none | equal | none |
| HS09_6170_2_04_662 | 1 | 0.000107 / 1.91e-06 from n 5 609 | - | after the ball differs: 23 fields | none | [5, 9021] | none |
| HS10_5523_2_48_443 | 1 | 1.53e-05 / 2.94e-07 from n 3 572 | 2 frames: n 28772, 45984 | - | none | equal | none |
| HS11_6040_2_59_745 | 1 | 0.00101 / 7.81e-06 from n 45 015 | 2 frames: n 28203, 45988 | - | none | equal | none |
| HS12_9670_4_24_849 | 1 | 0.00488 / 0.000125 from n 23 688 | 1 frames: n 36022 | - | none | equal | none |
| HS13_8484_4_17_833 | 1 | 0.00061 / 1.48e-05 from n 6 362 | - | after the ball differs: 28 fields | none | [2888, 36150] | none |
| SR01_1_14_457_264 | 1 | 0.000671 / 1.88e-05 from n 6 310 | - | - | none | equal | none |
| SR01_1_15_797_240 | 1 | - | - | - | none | equal | none |
| SR01_1_16_726_240 | 1 | 0.000122 / 3.39e-06 from n 6 660 | - | - | none | equal | none |
| SR02_1_28_992_264 | 1 | - | - | - | none | equal | none |
| SR02_1_33_070_240 | 1 | - | - | - | none | equal | none |
| SR03_1_36_884_264 | 1 | - | - | - | none | equal | none |
| SR03_1_46_066_240 | 1 | - | - | - | none | equal | none |
| SR03_1_50_730_264 | 1 | - | 1 frames: n 27833 | - | none | equal | none |
| SR04_2_04_431_264 | 1 | 0.00415 / 0.00011 from n 10 807 | 1 frames: n 27832 | - | none | equal | none |
| SR05_2_10_850_264 | 1 | 0.000332 / 9.42e-06 from n 30 540 | 1 frames: n 27839 | - | none | equal | none |
| SR06_1_29_838_264 | 1 | 0.000641 / 1.56e-05 from n 3 015 | - | - | none | equal | none |
| SR06_1_36_163_132 | 1 | 0.000244 / 4.65e-06 from n 1 620 | - | - | none | equal | none |
| SR06_1_36_602_132 | 1 | 0.000244 / 4.69e-06 from n 1 620 | - | - | none | equal | none |
| SR07_2_05_840_264 | 1 | 0.000359 / 8.61e-06 from n 14 679 | 1 frames: n 27829 | - | none | equal | none |
| SR08_1_59_626_264 | 1 | 0.000107 / 1.64e-06 from n 9 565 | - | - | none | equal | none |
| SR09_1_29_321_264 | 1 | 0.000122 / 2.65e-06 from n 2 844 | - | after the ball differs: 27 fields | none | equal | none |
| SR10_2_24_432_264 | 1 | 0.000122 / 2.21e-06 from n 13 573 | 1 frames: n 27944 | - | none | equal | none |
| SR11_2_00_382_132 | 1 | 0.000488 / 1.42e-05 from n 2 529 | - | - | none | equal | none |
| SR12_2_12_823_240 | 1 | 0.00214 / 5.2e-05 from n 11 708 | - | - | none | equal | none |

**The first build and the A/B.** A first build of this step (`btsio-0314-d96c10f2`) did the same work with a vector,
strings, a set and maps, as the host does. Its gate (the same options, `runtime/retail-s5/gate1`) failed:
SR06_1_36_602_132 took its known second outcome (it leaves the recording at n 10 368, design 10) in runs 1 and 3
(1/3), and HS10_5523_2_48_443 its own (n 40 478) in run 1 (2/3, a pass); everything else was as above, 31/32 judged.
Before, S4's gate had SR06_1_36_602_132 in the recording 3 of 3, and HS10_5523_2_48_443 9 of 9 (S4's 3 and the focus
step's two gates of 3). Retail's ball-pair order follows heap
addresses, so the mod's allocations were the suspect, and the final build allocates nothing in a frame. An A/B on the
two records (`runtime/retail-s5/ab`: S4's mod code `btsio-0314-408e60d2`, `d96c10f2` and `3c55f0ef`, two alternating
blocks of 5 runs of each record per build, the gate's options) then gave **60 of 60 runs in the recording**, for all
three builds alike, and the copy did not change between runs (its `Database.tdb` and settings files unchanged). So the
first build's second outcomes are not explained by that build; what made those three runs take them is not known
(**assumption**: something that varies with the machine's state from start to start, as the heap order of design 14
does). The final gate ran both records in the recording 3 of 3.

**Cost.** No cost of the new fields was separated from the machine's load. gate1 (`d96c10f2`) ran at a mean of
7 625 frames/s, S4's gate at 7 662. In the A/B the fastest run of each record was about the same for the three
builds (HS10: 7 283, 7 141, 7 351 frames/s for S4's code, `d96c10f2`, `3c55f0ef`; SR06_1_36_602: 7 045, 6 839,
7 003), while `3c55f0ef`'s medians were lower (6 636 and 5 839 against 7 084 and 6 767 for `d96c10f2`) with slow
outliers down to 3 366; it ran last in both blocks, and gate2's mean of 5 290 frames/s came while other projects'
engines ran. Not measured: the same builds on an idle machine.

Not run: a gate of the final build on `copy-0312` (its 0.3.12 arm is built only); records with an edit or with
`--legacy-edit off`; a paced or drawn run (S6); a run that stops at the end of its input and is continued by a later
RUN (the HS readout then looks `AllLevel` up by name mid-level: one allocation); the contact observers (S5b); a full
Linux build (the touched core files pass `g++ -fsyntax-only`).

## Live playback and pictures (S6)

The retail handle follows a playhead as the Game View's render engine does (`docs/core.md`, "Paced playback";
`docs/retail-design.md` 7, "S6 as built"). Mod build **`btsio-0314-cb05ee2f`** (the 0.3.12 arm `btsio-0312-cb05ee2f`
builds, imports and path scan clean; not run), run on 2026-12-08 in `runtime/retail/copy-0314` (BallancePlayer
0.3.8.0, BML+ 0.3.14+a630008, `Player.ini` 1440 x 1080).

### What is built

- **The mod** draws only the frame the view block names as the target. Every other frame skips its render, as the
  references did. A drawn frame's picture is read back from the game's own back buffer (`DumpToMemory` in a
  post-sprite callback, after the 3D scene, the HUD and the sprites, as BallrainIO's capture) at the Player's size. It
  is converted to RGBA8 (alpha 255, row 0 at the top: the render engine's layout, which the Game View takes) and
  scaled into the block's size, 960 x 720 here, with a box filter. A `Player.ini` that is not 4:3 gets black bars.
  Only then is the frame stored as played. The x87 control word and MXCSR's control bits are read before a drawn
  frame's render and put back at the next frame's time hook (`fpu_restores` counts the restores). The read-back buffer
  (`VirtualAlloc`) and the callback are set up at the main menu, so a drawn frame allocates nothing. Without a view
  block (a batch run) none of this exists. A paced game waiting for its next frame delivers the messages sent to it
  every 100 ms (S1's paced input wait), and after a paced run its ended wait does the same. The core asks an ended
  game to exit at once today, so that second wait lasts only until BYE; it is there for a front end that keeps the
  game.
- **The core** paces the game. It writes the target into the view block, then releases the input up to it, and the
  game waits there.
  - A target ahead of the game is released to. An edit ahead of the game is written into its input, with no new game.
  - An edit or a target behind the game starts one new game once both have been still for 400 ms. The new game plays
    the unchanged frames again with rendering off, and they are compared with the earlier run's (`prefix_difference`).
  - The last 16 pictures are kept by frame, so short steps back need no game.
  - The hang rule is the view's. A pause of any length is not a hang. A game that owes frames and plays none for the
    hang timeout is ended.
- **The command line** has a paced run for tests: `retail play --at LIST | --every N`, `--pictures DIR`,
  `--pause-ms N`, `--size WxH`, `--draw-all` (`docs/cli.md`).

Offline (`tests/test_retail.cpp`, the fake player with synthetic pictures; `ctest` 2/2):
- a seek forward and an edit ahead keep one game, and the fake drew exactly the targets (`100,400,1200`), then
  FOLLOW;
- an edit behind starts one new game after the settle time, which draws only its target and passes the prefix
  check; a short step back within the cache needs no game, one past it does;
- a new game that differs (the fake's frames depend on its process from frame 500) reports `prefix_difference` 500;
- a pause of 2.5 s with a hang timeout of 1 s is not a hang, while a game that stops at frame 300 with frames owed is
  FAILED ("made no progress for 1 s (at frame 299)") and its process ends;
- a target past the run's end shows the last frame, drawn by one more game, as EXACT | OLD, and that game's events
  (an SR tail event past the last record included) are not added a second time;
- the mod's conversion (`mod/src/picture.hpp`) directly: size, row order, RGBA from 32- and 16-bit pixels, and the
  letterbox of a 16:9 and a 5:4 source.

### The batch gate on the S6 build

`scripts/gate_retail.py` with S5's options (`--verify-engine` the final4 x86p2002 engine, `--headless` S5's
`gate_reference.py` output) and `--compare runtime/retail-s5/gate2/summary.json`, 37 records x 3 runs, about 22 min:
`mod btsio-0314-cb05ee2f; ... retail 32/32 judged (LevelFinish 32, SR 32, ball trace 32); events 32/32; HS 32/32 (small
balls 32/32); SR record 32/32; verify 32/32 judged; cold values 37/37; runs equal 37/37; PASS 32/32 judged; GATE PASS`.
Against S5's gate, on all 37 records the judged values, events, tail and cold values are the same. The raw records
differ only in record 0's `ivp_time` (37 records) and `psis_this_frame` (12), which hold the menu's physics clock and
differ from one start to the next (S5); every other byte of every record is equal. Window samples (every 50 ms): 0 of
19 228 with a game window in front, 0 visible, the foreground never empty. The gate's command line was built before
the step's last two core changes: the paced preflight's order and the SR tail events of a new game. Both lie in the
paced path, which a batch run does not enter. The S6c runs used that build too; the SR06 events check, the HS12
repeats and `ctest` used the final one.

### S6a: launch, load, fast-forward, relaunch

Paced runs through `retail play --at`: a first target, then two targets behind the game, each a new game. Times are
on the Studio's clock (`pictures[].seconds`: from the seek until the game was there with the picture).

| Record | Target | Game | Seconds | Start to main menu | Fast-forward |
|---|---|---|---|---|---|
| SR06_1_36_163_132 | 12 000 | 1st | 4.40 | 2.39 s | 6 811 frames/s |
| | 6 000 (behind) | 2nd | 4.77 | 2.56 s | 6 968 frames/s |
| | 3 000 (behind) | 3rd | 4.45 | 2.64 s | 6 231 frames/s |
| HS12_9670_4_24_849 | 60 000 | 1st | 10.83 | 2.38 s | 7 339 frames/s |
| | 30 000 (behind) | 2nd | 7.86 | 2.59 s | 7 596 frames/s |
| | 10 000 (behind) | 3rd | 5.28 | 2.64 s | 7 611 frames/s |

- A relaunch costs its frames at about 6 200 to 7 600 frames/s plus about 3.9 s fixed (3.91 to 3.97 s in the four
  relaunches: the seconds less the fast-forward): the 0.4 s settle, the old game's exit, the start to the main menu
  (2.4 to 2.6 s) and the level load (0.20 to 0.22 s, the mod's clock). These are figures of a machine with little
  other load. The independent check (retail-verify-b1) saw 15.3 s for HS05's relaunch to frame 14 000 while other
  projects loaded the machine, not broken down; retail-fix-b1's batch runs took 5.4 to 30.8 s from the game's start to
  its main menu while the machine's CPU read 100 % busy, 2.8 to 5.2 s ten minutes later. Since retail-fix-b1 every
  exit also waits 250 ms ("The exit sound").
- Each relaunch's remainder (SR06 to 6 000: 4.77 - 0.4 - 2.56 - 0.2 - 0.86 = about 0.75 s) is the old game's exit. That
  is the exit after BYE (S2 measured 0.68 s). A kill would come only after 3 s. The old game's log is overwritten by
  the next start, so this was not read from it.
- The prefix check ran on every new game (6 000 and 3 000 frames of SR06, 30 000 and 10 000 of HS12 compared): no
  difference.
- No window was visible, and none took the foreground or left it empty: 261 and 529 samples.
- Both records then played on to LevelFinish (13 205 and 65 243), as the batch run.

### S6b: pictures, the game against the headless render engine

Six frames of three records:
- read back from the game: `retail play --at ... --pictures`, 1440 x 1080 scaled to 960 x 720;
- drawn by the render engine: `runtime/engine/final4/render`, `bts-render-ba5ba279-b9773960`, batch `--render
  960x720 --view-frames`, D3D11.

The two are different renderers. Both draw only the target after skipping the frames before it (the render engine
turns its cameras on every tick).

| Record, frame | What it shows | Mean abs. difference (R, G, B levels) | Pixels > 8 / > 32 levels off |
|---|---|---|---|
| SR01_1_14_457_264, 400 | level start: the start platform, its four flames, the spawn spark, HUD 1000 | 2.5, 2.2, 3.1 | 12.8 % / 2.3 % |
| SR01_1_14_457_264, 15 000 | mid-level: the ball on a wooden bridge with a rail, beside a stone track, HUD 894 | 2.3, 2.0, 1.7 | 5.7 % / 1.3 % |
| SR01_1_14_457_264, 20 586 | the LevelFinish frame: the ball in the finish cage, HUD 852 | 3.0, 2.5, 2.1 | 8.4 % / 2.3 % |
| SR03_1_46_066_240, 2 000 | a death: the ball falling past the track, HUD 991, 3 lives | 42.4, 79.9, 36.2 | 99.9 % / 99.5 % |
| SR03_1_46_066_240, 18 908 | GameOver's frame: the ball falling, no lives left, HUD 873 | 0.5, 0.5, 0.5 | 1.2 % / 0.4 % |
| HS04_6925_2_27_295_esc, 10 720 | mid-level after the record's Esc presses, ball by a pipe, HUD 2466 | 1.3, 1.3, 1.3 | 4.4 % / 1.1 % |

What differs, from the pictures and their difference images (`runtime/retail-s6/s6b`):
- **The BML+ banner.** "BML Plus 0.3.14" at the top centre is in every retail picture and not in the render
  engine's: the game copy runs BML+.
- **The edges.** Every edge differs by a pixel or so: the game draws at 1440 x 1080 and the picture is scaled down,
  where the render engine draws at 960 x 720. The HUD digits differ for the same reason.
- **Effects drawn per render.** At frame 400 the start platform's flames and the blue spawn spark differ in shape,
  the per-render animation `docs/engine.md` 11.4 describes.
- **The death at SR03 frame 2 000** is the one large difference. The game's picture shows the ball falling against
  a clear pink and purple sky. The render engine's is washed out almost to white, like a fade. A second game run
  that drew and read back every frame up to 2 000 (`--at 2000 --draw-all`) shows the same clear sky as the seek, ball
  and HUD in the same place. So the game shows no such fade at this frame whether or not it drew the frames before.
  Why the render engine's picture is white was not investigated (open for the Game View, S7).
- Colours, the HUD, the ball's position and the camera agree otherwise. The mean levels of the six pairs agree within
  about 1 level, except the death frame.
- **The HUD's score is one frame late.** The picture of frame f shows the trace's `points` of frame f − 1: SR01 has
  999 points from frame 1 067 and its HUD shows 999 from 1 068; SR11 has 1 042 from 4 310 and its HUD (with the score
  box's glow) from 4 311 (retail pictures of frames 1 066-1 068 and 4 309-4 311 against the raw records; the
  independent check saw the same in the final5 render engine's pictures). A Game View that labels a picture with the
  record's points at f differs from the picture's HUD at every score change.

### S6c: pacing and drawing change no record

Six records of six levels: the first of the render gate's window set, a record with deaths and a GameOver, the
Esc record, level 6, level 11 and level 12. Each was played three times on the same mod build:
- a batch run;
- a **paced** run: `--every 500 --pause-ms 300 --size 960x720`, a seek to every 500th frame with its picture, the
  game held 0.3 s at each, which is three message peeks of its wait;
- a **draw-all** run: `--draw-all`, every frame drawn and read back at 960 x 720.

The raw records were compared with the batch run's, as the gate's "runs equal" compares them (record 0's `ivp_time`
and `psis_this_frame` left out).

| Record | Lv | Frames | End | Paced: targets, games, s | Paced = batch | Draw-all: frames drawn, FPU restores, frames/s | Draw-all = batch |
|---|---|---|---|---|---|---|---|
| SR01_1_14_457_264 | 1 | 20 587 | LevelFinish | 41, 1, 20 | yes | 20 587, 0, 83 | yes |
| SR03_1_46_066_240 (deaths) | 3 | 18 909 | GameOver | 56, 2, 28 | yes | 18 909, 0, 79 | yes |
| HS04_6925_2_27_295_esc | 4 | 40 917 | LevelFinish | 97, 2, 50 | yes | 40 917, 0, 60 | yes |
| SR06_1_36_163_132 | 6 | 13 205 | LevelFinish | 26, 1, 14 | yes | 13 205, 0, 68 | yes |
| HS11_6040_2_59_745 | 11 | 49 489 | LevelFinish | 114, 2, 59 | yes | 49 489, 0, 77 | yes |
| HS12_9670_4_24_849 | 12 | 65 243 | LevelFinish | 130, 1, 58 | 2 of 3 (below) | 65 243, 0, 64 | yes |

- **Drawing changes no record.** Every frame of all six runs was drawn, and the records equal the batch run's
  everywhere but record 0's clock. The FPU words never had to be restored: 0 restores over 208 350 drawn frames.
  That is, Direct3D 8 left the x87 control word and MXCSR's control bits as they were (also 0 in every paced run).
- **Pacing: 5 of 6 records equal on the first paced run; HS12 equal 2 of 3.**
  - The paced runs of SR01, SR03, HS04, SR06 and HS11 equal the batch runs.
  - The paced runs with 2 games (SR03, HS04, HS11) are records whose input goes on past their end. Their last
    targets lay past the end, so the handle started one more game to draw the end frame. That game played the whole
    run again with rendering off, and its records were compared with the first game's: no difference on 18 909,
    40 917 and 49 489 frames.
  - HS12's first paced run left the recording at n 30 271, between the targets 30 000 and 30 500, about 270 frames
    after a hold. Its ball, IVP core and contacts differ from there. It then never finished the level and played to
    its last input frame (65 252 records). In the batch run a second contact begins at exactly that n, and its kind
    is BALL: a ball-ball contact, the heap-ordered class of design 18 (`docs/retail-design.md` 10).
  - Repeats on the final build: the same form (`--every 500 --pause-ms 300`) twice, and a paced run without holds,
    all equal the batch run; so did a second batch run. S6a's paced HS12 run (`--at 60000,30000,10000`, three games)
    equals it as well. So the hold form is 2 of 3, and paced HS12 runs are 4 of 5.
  - HS12 is not a known second-outcome record. The batch gates had it equal to the recording in 12 of 12 runs:
    S4's, both of S5's and this step's, 3 runs each.
  - The cause is unknown. One run in five does not show that pacing causes it, and does not rule that out: an A/B of
    paced against batch HS12 runs is due before S7.
  - S6a's paced SR06 run equals the batch run too.
- **The run's rates.** Draw-all ran at 60 to 83 frames/s (33 to 56 in the independent check, with other projects'
  load), about 12 to 17 ms a frame for render, read-back and scaling of a 1440 x 1080 picture; a skipped frame costs about 0.14 ms (6 000 to 10 000 frames/s). Each paced
  target took about 0.06 s from the seek to its picture when it was 500 frames ahead (HS12's last targets).
- **Events of a paced run with a new game.** SR06 batch against `--at 12000,6000 --events` (a second game for the
  target behind the first; the final core): the events files are byte-equal and the records equal the batch run's.
  This shows that the new game's prefix events are not added twice. The SR tail's events, which come after the last
  record, are kept out of the trace on a new game that replays them; the fake player's past-the-end case tests
  that.
- **Messages while the game is held.** A paced SR01 run held 6 s at frame 5 000. During the hold, `WM_NULL` was sent
  12 times to the game's hidden main window (class `Ballance`) with `SendMessageTimeoutW`, a 2 s timeout and
  `SMTO_ABORTIFHUNG` (`runtime/retail-s6/pump.py`; a message, not input). All 12 were answered, in 7.3 to 41 ms, so a
  paused game does not block other programs' sent messages. The run then finished as usual. 221 window samples: no
  fault.
- **Windows.** S6's own runs outside the gate: 34 command runs with 42 game starts and 3 render-engine runs, 66 868
  samples. No game window was visible, none was in front, and the foreground was never empty. With the gate's 111
  starts (19 228 samples): 153 hidden starts and no foreground fault. No visible run was made.

### Sound

A paced run is muted like a batch run, and the mod decides it: the CK sound manager's listener gain is set to 0 unless
`BTS_RETAIL_OPTIONS` holds `sound` (the handle's `BTS_RETAIL_SOUND`; neither the CLI nor these runs set it). Pacing
and pictures do not change that. S6 assumed the game was therefore silent; it was not at its exit, which
retail-fix-b1 measured and fixed ("The exit sound" below). While the game waits at a target it runs no frame, so no
new sound starts; the sounds already playing go on, at volume 0.

### Not run

- the GUI (S7);
- a paced run on BML+ 0.3.12 (`copy-0312` still holds `btsio-0312-52093bdc`);
- an edit ahead of or behind the game in the real game (the CLI has no edit; the fake-player tests cover both);
- FOLLOW in the real game;
- a hang of the real game;
- `poll(headless)` (`headless_difference` stays -1);
- an offline test of the CLI's paced options (they ran live only);
- a full Linux build (the touched core, CLI and test files pass `g++ -fsyntax-only`).

## The exit sound and the independent check (retail-fix-b1)

The independent check of the focus guard, S5 and S6 (retail-verify-b1) found one fault and seven smaller points. Mod
build `btsio-0314-c42b5261` (and `btsio-0312-c42b5261`, built, not run), installed in `runtime/retail/copy-0314`.

### The exit sound

The check read the game's audio with a WASAPI logger every 20 ms (every audio session of the default output device: its
volume and its own peak meter, and the device's peak meter): in 8 of 8 games the game's session volume went from 1.0 to
0.0 about 1 s after the start, and back to 1.0 at the exit, where one or two reads showed the session at 0.02 to 0.20
and the device at 0.013 to 0.17 while every other session read 0. A copy of its logger, read only, measured this step:

- **What the mute is.** The listener gain of 0 is the game's Windows audio session volume. The game's sounds keep
  playing behind it (the session's own meter, which is taken before the volume, reads up to 1.7 during a run), and the
  game, closing, sets the volume back to where it was while they still play. Control, S6's mod (`btsio-0314-cb05ee2f`)
  in a fresh copy: the device read 0.11 at the exit (3 reads), the session 0.17 at volume 1. Whether anyone could hear
  it was not tested: the device meter is taken before the speakers' volume.
- **Stopping every sound is not enough.** A build that stopped every playing `CKWaveSound` at the exit: in 3 of 13 games
  the device still read 0.017 to 0.084 at the exit. With a 1.5 s wait after the stop (a diagnosis build), the session
  meter showed a decaying tail for 1.7 s after the stop on SR06 (0.17 down to 0.015), 1.2 s on SR11, none on SR03:
  copies of sounds that the sound manager plays and no `CKWaveSound` holds.
- **The fix.** At every exit a muted game stops every playing `CKWaveSound`, pauses the sound manager (`OnCKPause`, what
  a paused context does; it stops the copies too) and waits 250 ms before `ExitGame`; every frame the game runs before
  it closes does the stop and the pause again (`mod/src/player.cpp` `stop_sounds`). With the pause the session meter
  read 0 from at most 0.15 s after it (2 of 2 diagnosis games). The mute itself now comes right after the pipe connects,
  before the LOAD wait: a game that refuses its LOAD still reaches its menu, unmuted before.
- **The final build** (`btsio-0314-c42b5261`): in a fresh copy, 14 games (9 batch runs ending in LevelFinish on levels
  1, 6 and 11 or in GameOver on level 3, a paced run with a target behind the game (2 games), a paced run held 1 s at a
  target, 2 `check --probe` starts that exit at the main menu): 0 of 6 262 device reads above 0, the session at 0 at
  every restore of the volume, and its last sound at least 0.31 s before it. In `runtime/retail/copy-0314` (the gate
  below, 109 of its 111 games seen by the logger, and the past-the-end run, 2 games) the device meter proves nothing,
  since the volume there comes back to about 0 (the next point); the session's own meter read 0 at every restore and
  for at least 0.31 s before it.
- **Cost.** Every exit takes 250 ms more, after DONE: no record changes (the gate below).
- **Windows keeps a session volume per executable path.** In `runtime/retail/copy-0314` every game's session started at
  volume 0.0000153 (about -96 dB), not 1.0: all 111 sessions seen there (109 of the gate's 111 games, the 2 of the
  past-the-end run); in the fresh copy all 14 started at 1.0. So that copy's `Player.exe` keeps a volume of about 0 from
  a game before this step (the gate's first game already started at it). **Assumption** (not run): a game that ends
  without its own close (killed by the core after BYE, the mod's own end 2 s after `ExitGame`, a crash) leaves the
  volume it had, 0, for the next start of that path. The Studio does not change it: the per-process session setting is
  the one the design rules out (Windows remembers it per path). A muted run does not care; a run with the `sound` option
  on that copy would be silent. Windows' volume mixer shows it per application.

### The other points

| Point | Verdict | Change |
|---|---|---|
| `ctest` failed once in four runs in "a copy whose game runs is refused and left alone": the test read the fake player's file before the fake had written it | real (older than the steps) | the test waits until the fake has written its last line (`pid`) |
| `bts_retail_wait` returned OK while `bts_retail_poll` said LAUNCHING (an ended paced run whose game for the last frame waited for the old game's exit) | real | `wait` does not return on an ended run while a new game is due (`pending_` as `relaunch_`); the fake player's new `exit_ms` knob makes the old game exit after the settle time in the past-the-end test, which now checks the state after every OK |
| An edit behind took 15.3 s to reach frame 14 000 on HS05 (the docs: about 3.9 s plus 6 200 to 7 600 frames/s) | not a fault shown: the machine was loaded, the time was not broken down | the docs call their figures a lightly loaded machine's and give the loaded ones |
| Draw-all at 33 to 56 frames/s (the docs: 60 to 83, `cli.md` about 80) | the same | the same |
| `run 1 ended (reason 1)` in `ModLoader.log` | real | the line names the end (`level finished`, `game over`, `the input ran out`, ...) |
| `render` says "is not available yet"; the GUI's Retail text says "not available yet" | real for the CLI | the CLI says what `render` does not do and points to `retail play --at FRAME --pictures DIR`; its help says "not available". The GUI and `README.md` are outside this step's files and still say "not available yet" |
| The check's own sampler had gaps up to 6.8 s in its first session | a limit of the check, not of the Studio | none |

`wait`'s fix, live: SR03 paced to frames 5 000 and 28 000 with pictures (`retail play --at 5000,28000 --pictures`; the
run ends in GameOver at n 18 909): the second target's picture is frame 18 908 (old), drawn by a second game, and the
command waited for it (12.1 s).

### The gate on this build

`scripts/gate_retail.py`, 37 records x 3 in `runtime/retail/copy-0314`, verify on final5 x86p2002, compared with S6's
gate1: GATE PASS, 32/32 judged 3/3, events 32/32, HS 32/32 (small balls 32/32), the SR record 32/32, verify 32/32, cold
values 37/37, repeats equal 37/37. Every record's first run is byte-equal to S6's gate1 from record 1 on; record 0
differs in `ivp_time` on all 37 and `psis_this_frame` on 15, the menu's clock, which differs between starts anyway.
S6's gate1 is the reference because S5 filled new fields in every record; against S4's gate1 every record differs
from frame 0, and S5 and S6 each reported S4's fields unchanged.
Windows: 24 575 samples, no game in front, the foreground never empty; the past-the-end run and the 14 fresh-copy games
had no window in front, none visible, the foreground never empty (12 909 samples).

### Not run (retail-fix-b1)

- a game that refuses its LOAD (that it is now muted is read from the code);
- a game ended without its own close (the core's kill, the mod's own end, a crash), so the cause of the copy's kept
  volume is an assumption;
- the `sound` option; BML+ 0.3.12 (`btsio-0312-c42b5261` was built, not installed);
- the GUI; a full Linux build (the touched core, CLI and test files pass `g++ -fsyntax-only`);
- a listening test: whether the exit sound was audible before is not known.

## The Game View (S7)

The GUI drives the paced handle of S6 through the C API only (`gui/app.cpp`, `gui/windows/game_view.cpp`); no mod
change, and two core changes after the step's review (below). Its checks are in docs/gui.md ("Checks of the original game"). Live, hidden, in the step's own copy with
`btsio-0314-c42b5261`: SR01 at frames 3, 400, 15 000 and 20 586, each the game's own picture at the playhead with its
HUD (frame 3: the level's fade-in, black but for the BML+ banner); at 20 586 the run ends with the reference's
LevelFinish, SR and HS. These ran here for the first time in the real game: an edit ahead of the game (no new game),
an edit behind it (one new game, whose run then went to GameOver at n 9 853: the edit held Shift for 50 frames),
a source switch that closed the game (1.29 s) and opened a new one, and FOLLOW: 3 s of playback from 15 000, the
picture 5 frames behind the playhead. 11 game starts, no game window visible or in front in 10 424 window samples;
once, 1.6 s after a game's start, the foreground was empty for one sample while the user switched to their own
Studio window through the taskbar (docs/gui.md gives the sequence). The fake player gained two knobs (`digits`, `gameover_at`) and
`tests/test_retail.cpp` a paced GameOver case.

After S7's review: the App closes the handle on a thread of its own (`bts_retail_close` joins the game's exit, up to
3 s) and opens the next only once it has finished; the copy check and the install run off the UI thread; the new
game's reason is named from what started it. Two core changes: `bts_retail_get_result` is `BTS_E_NOT_READY` from an
edit of frames the run played until the new game for it has ended, so a paced run's result is always the current
version's (before, the ended run's result was given again until the new game started); and the records the running
game still sends after an edit behind it, for frames from the edit on, are no longer taken into the trace (the
picture can come before the last records; those records made the new game report DID NOT REPEAT at the edit's
frame, offline in 3 of 4 runs of an edit made right after a picture). docs/gui.md "Checks after the
review of the original game".

## Setting up the original game in the GUI (S9)

The setup wizard's page "Original game" and Settings → Original game choose the game copy and the mod, show the
copy check (`bts_retail_copy_check`) item by item with what to do, and install or remove the mod with the plan shown
first and a confirmation (docs/gui.md, "Setting up the original game"). They make no game copy (see "Development
copies" above) and start no game, except the Settings button that hands the Game View the original game. Outside
Windows both say that the original game needs Windows. No core change.

## The game's trace beside the headless one in the GUI (S8b)

A record played to its end in the original game (Records → "Play to the end in the original game", or the Game View's
game once its run ended at LevelFinish or GameOver) keeps the game's trace beside its headless one in the GUI, and the
GUI verifies it against the record's headless trace with `bts_retail_verify_traces` (Records, Compare, a Timeline
mark; docs/gui.md "The original game's trace beside the headless one"). One core addition: `bts_trace_copy`, a
standalone copy of a trace with its run end, so the GUI can keep the game's trace after the game's handle has closed
(a copy made with `bts_trace_create` has no final SR or TraceHash, which the verify compares). No mod change.

Live, hidden, in the step's own copy with `btsio-0314-c42b5261` (BML+ 0.3.14), the record a copy of
`SR01_1_14_457_264`, four game starts with the window sampler running: played to the end from Records, the game's
run ended at LevelFinish (frame 20 586, SR 1:14.446, HS 1552) and was equal to the headless run on the final5 x64soft
engine and, after a backend switch in the same run, on the final5 x86p2002 engine: the ball bit for bit on all 20 587
frames, LevelFinish, the SR, the TraceHash and the other fields the verify compares (twice, the second time on the
final build); Compare with the headless trace against the game's (two clicks) gave a Δt of +0.000 at every split; the
Game View's paced game at frame 20 586 ended at LevelFinish, its trace was taken and was equal too. The game was never
in front and no game window was visible (1 434, 978, 1 033 and 1 889 samples); no game process was left. Checks: docs/gui.md "Checks of the original game's trace".

## Not yet written

- S10 (docs, skills, package), and the optional S5b and S5c.
