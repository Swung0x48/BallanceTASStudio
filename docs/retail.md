# Retail playback

Retail playback (design.md 11 and 17, phase 3) plays a record in the original game: `Player.exe` (BallancePlayer, the
player BML+ supports) with the 2002 `physics_RT.dll`, driven by the Studio through a BML+ mod, BTStudioIO. The mod
publishes the same trace records, events and pictures as the headless engines, so Compare, the Map and the Dashboard
read a retail run like any trace. `docs/retail-design.md` is the design and the build plan (its section 9 lists the
steps S0 to S10).

**Status.** Steps S0 and S1 are built: the contract header `proto/bts_retail.h`, the development copies
(`scripts/retail_copy.py`) and the mod BTStudioIO (`mod/`). The core module, the CLI and the GUI are not built yet;
`btstudio retail` still exits with code 3 and the GUI's Retail items read "phase 3". This file grows with each step;
its sections below say which step fills them.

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
| hooks | the time manager's PreProcess (in `CK2.dll`) and the input manager's (in `Dx5InputManager.dll`) both swapped and called once per tick in all 20 587 frames and the 3 tail ticks (no hook error) |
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
build answers the LOAD with LOADED `ok` 0 and the open error about 1.1 s after the start (2.8 s on the first start of
a fresh copy); S1's build sent no LOADED in 30 s.

BML+'s own HS (`bml_hs`) read 0 at the end of the tail, where `meta.json` has 1452 from 0.3.12; the HS readout is S5's.
BML+ 0.3.14 rewrites `ModLoader/Configs/BML.cfg` in its own format on its first start (the values, `UnlockFrameRate 1`
and `Overclock 0` among them, are kept).

## Not yet written

- The core API and `btstudio retail` (S2, S3).
- The 11.2 gate and its results (S4).
- Live playback, pictures, the GUI and verify against headless (S6 to S9).
