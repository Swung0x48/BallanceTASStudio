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
was run on 2026-12-08 and **passes: 32 of 32 judged records, each 3 of 3 runs** (section "The first gate" below). The
GUI is not built yet; its Retail items read "phase 3". This file grows with each step; its sections below say which
step fills them.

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
| `BTS_RETAIL_OPTIONS` (`BTS_RETAIL_ENV_OPTIONS`) | comma list: `keep_focus` (no foreground hand-back), `sound` (do not mute), `no_bound_read` (diagnosis: leave the bounded read at RVA 0x28E1 off) |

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
`ModLoader/Mods/BTStudioIO.bmodp`, after asking (S2, S3). A copy needs BallancePlayer, the 2002 `physics_RT.dll`,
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

The output folder (default `runtime/mod/<sdk>`) gets `BTStudioIO.bmodp`, `BUILD_ID`, `RECIPE`, `build/` and `tmp/`
(TMP and TEMP of the compiler). The build is Release only, with `/d1trimfile:` for every source and SDK folder and
`/PDBALTPATH:%_PDB%`, so the binary holds no path of the build machine. The build id is
`btsio-<sdk>-<8 hex>`; the hex is a hash of the recipe version and the files the mod is built from (`mod/`,
`proto/bts_proto.h`, `proto/bts_retail.h`, `engine/host/x86p2002/ivp2002.h`), so both SDK arms of one source tree
share it. After the build the script checks the binary and fails on any problem:

- `dumpbin /exports` shows `BMLEntry` and `BMLExit`;
- `dumpbin /dependents` lists only `CK2.dll`, `VxMath.dll`, `BMLPlus.dll`, the x86 VC++ runtime (`vcruntime140.dll`,
  `msvcp140.dll`), the API sets and `kernel32`, `user32`, `bcrypt`, `advapi32`;
- a byte scan (ASCII and UTF-16) finds no drive path, no user-profile path and none of the repository, build and SDK
  folders.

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
matrix, sector, points, lives and life bonus. The IVP fields, the camera, the contacts and the HS fields of RESULT
(-1) come with S5; pictures (the view block is not mapped) with S6.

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
longest reference). The mod's `SharedBlock::open` (`mod/src/channel.cpp`) still checks only the block's magic,
version and record size, not its offsets and capacities against the mapped size; the core is the block's only
producer and bounds it as above. The check is open for the next step that changes `mod/` (S5).

The stall rule (review of S2): a batch run owes its DONE until it comes, so the stall clock (20 s, `stall_timeout_ms`)
also runs after the last record, while the game plays its SR tail and reads its results. A game that hangs there, or
sits in a hidden dialog, is ended by its PID like one that stops mid-record (`Engine::run_engine`; the test "a game
that stops after its last record" with the fake player's `hang_before_done`). Before the fix such a run stayed
FAST_FORWARD until the handle was closed; SR01 did not meet it only because its record has 3 input frames past
LevelFinish. A failed retail run leaves no folder in the scratch directory (the game writes nothing there).

Narrower than the copy check: the run's preflight refuses a missing `Player.exe`, a running game of the copy, a
missing or other build of the mod, a conflicting mod and `FullScreen` other than 0, but not `Overclock` on, a BML+
release the mod was not built for or wrong game files. `btstudio retail play` runs the copy check first (S3, below).

`bts_retail_open` refuses a picture size (`BTS_E_UNSUPPORTED`; a size that is not 4:3 stays `BTS_E_ARG`): a batch run
draws no picture.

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
| secondary (reported) | `delta_ms`, `keys`, `game_time_ms`, `ball_type` (with a ball in both), `sector`, `points`, `lives`, `life_bonus`, `sr_ms`, the flags INGAME, PAUSED, FINISHED and SR_RUNNING; where both records have BTS_TF_IVP also `ivp_time` (not frame 0's: the clock before the reset), `psi_count`, `psis_this_frame`, `ivp_pos`, `ivp_quat`, `velocity`, `angular_velocity`. `first_other_difference` is the n of the first frame with one, `other_field` its name |
| not compared | the camera, the contacts, `ball_name`, the AIRBORNE, IVP and CAMERA flag bits, the reserved fields |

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
`--legacy-edit off`; HS (S5); a drawn or paced run (S6). The focus fault is not fixed (`docs/retail-design.md` 6
"Focus").

## Not yet written

- Live playback, pictures, the GUI and the GUI's verify (S6 to S9).
