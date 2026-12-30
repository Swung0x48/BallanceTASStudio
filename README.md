# Ballance TAS Studio

An editor, simulator and analysis tool for *Ballance* TAS records (legacy `.tas`, as TASSupport plays them). The core
library simulates a record headlessly with the original game's logic and physics in a few seconds per level, keeps
every frame's game state, and turns it into traces, events, comparisons and a top-down route map. A command line and
a GUI sit on the same C API.

## Design

- **One core, two front ends.** `libbtstudio` (C API, `core/`) owns records, projects, the edit model with undo, the
  engine pool and scheduler, traces, events, level data, comparison and map rendering. The CLI `btstudio` and the GUI
  `btstudio-gui` only call that API.
- **Headless engines from the real game code.** An engine is BallanceMMO's SimTool, built from pinned sources
  with the patches in `engine/patches/` and the Studio's host (`engine/host/`). It runs the retail game's scripts and
  levels from your game copy. Two physics backends: x87-soft (x64, any platform) and the original 2002
  `physics_RT.dll` (Windows x86). The core talks to engines over a small wire format (`proto/bts_proto.h`): a control
  pipe and a shared memory block for inputs, trace records and events.
- **Edits re-simulate.** Every edit is an undoable change; the scheduler re-runs the record from the newest
  snapshot at or before the edit (from frame 0 when there is none or snapshots are off) and keeps edits ahead of
  the playhead live. TraceHash identifies a run's ball trajectory.
- **Accuracy quirks.** The engine's accuracy fixes (display-mode count, score-ball arithmetic, the render manager's
  default material) are switches per record, so a record can be simulated as a given retail setup plays it.

The full design is [docs/design.md](docs/design.md); section 19 lists what is built against it.

## Status

- **Works:** `.tas` I/O, projects, editing with undo, both engine backends, traces, events, level data, comparison,
  maps, the CLI with a REPL, and the GUI (Timeline, Frame Inspector, Dashboard, Map, Compare, Records, Settings,
  Accuracy, Log; English or Chinese). The x64 x87-soft and the x86 2002 engines reproduce retail's finish frame, SR
  and ball trajectory on all 32 judged reference records and match plain SimTool on all 37
  ([docs/engine.md](docs/engine.md) 5).
- **Game View:** the game's picture at the playhead, drawn by the render engine flavour and checked against the
  session's trace ([docs/engine.md](docs/engine.md) 11). While a seek back replays from the load, a preview poses the
  ball and the camera only; moving bodies are another frame's.
- **Playback in the original game (Windows):** `btstudio retail check | install | play` starts a
  development copy of the game hidden and muted, without taking the keyboard focus, and plays a record in it
  through the BML+ mod BTStudioIO (`mod/`, built from source). The run gives trace records, events and HS in the
  headless engines' format (a few fields differ by design), can be compared with a headless run (`--verify`), and
  can be played paced with the game's own pictures (`--at`, `--every`, `--pictures`);
  [docs/retail.md](docs/retail.md). In the GUI the Game View can show the original game's own pictures at the
  playhead (source "Original game"); Settings and the set-up wizard check a game copy item by item and install
  the mod; a record played to the end in the game keeps the game's trace, and Records, Compare and the Timeline
  show whether it equals the headless one ([docs/gui.md](docs/gui.md)).
- **Compare workspace**: the reference and the records compared with it on one playhead: every route on one map,
  one picture with the compared balls in it as ghosts in their colours, the force analysis, full dashboards and
  timelines side by side, and the curves. The records share the game time (pauses folded out if you choose), or meet at
  anchors (checkpoints, ball changes, the finish, frames you mark) where the faster one waits, so its wait shows what
  it gained. Several `.tas` files can be dropped or imported at once.
- **Force analysis window**: the ball turned as it is (its mesh as a wire frame), in a view you turn (a view cube, a
  drag), with the forces on it as arrows, its rotation (axis, rate and sense), the collision meshes around it and what
  its contacts touch; several can be open. The dashboard shows the spin rate and the axis's direction too.
- **Custom maps**: a record can run a custom map (`.nmo`) in a level's place; importing a `.tas` asks whether it is an
  original level or a custom map. A map file that went missing or changed is marked until it is chosen again.
- **Snapshots** (on by default, a state every 2 s of game time; Settings or `--snapshots`): after an edit the
  record continues from the newest snapshot at or before the edit instead of from frame 0, and the Game View seeks
  back the same way. Snapshots are files in one folder that every engine writes and restores and that is kept
  between sessions (held to a size, the ones used longest ago removed first), so a record opened again, or one
  that begins like another, is not simulated from its start ([docs/snapshots.md](docs/snapshots.md)).
- **Platforms:** Windows is the main platform; the core, CLI and GUI also build and pass their tests on Linux and on
  macOS (Apple silicon, macOS 13.3 or later). The render engine was tried on Linux only in WSL2 (WSLg, X11, a CPU
  renderer): the Game View picture works there. On macOS it draws with Metal. Playing in the original game is
  Windows only.
- **Setup:** a package carries its engines (`engine/` beside the core library, found without any setting;
  [docs/packaging.md](docs/packaging.md)); a setup wizard in the GUI asks for what is missing, first of all your game
  folder; `btstudio check` tells the same on the command line.
- **Binaries** are not released yet. Build from source, or build a package for yourself
  ([docs/packaging.md](docs/packaging.md) lists what is open before a release).

The headless HS counts the small score balls still in flight, as the game does at the level end, and equals the
game's HS on the 32 finished reference records; a run in the game is still the proof (design §8.6).

## Install and first start

1. Get a package: none is published yet (see Status), so build one ([docs/packaging.md](docs/packaging.md)) or build
   from source (below). A package is a folder: unpack it anywhere.
2. Start `btstudio-gui`. While the x87-soft backend cannot run (no engine, no game folder, or a folder that fails the
   check), the setup wizard opens and asks for your game folder. You can leave it and reopen it later.
3. Your own *Ballance* copy is needed: the Studio ships no game file and only reads the folder you choose.

`btstudio check --probe` tests the same setup from the command line.

## Build

The core, the CLI and the tests (CMake ≥ 3.24, a C++20 compiler, Ninja):

```sh
git submodule update --init third_party/miniz third_party/yyjson third_party/zstd third_party/doctest
cmake -S . -B build/x64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo   # on Windows, from a VS x64 developer prompt
cmake --build build/x64                                             # -> build/x64/bin/btstudio
ctest --test-dir build/x64                                          # offline: fake engine, no game
```

The GUI is off by default (it also needs `third_party/SDL`, `third_party/imgui` and `third_party/implot`):

```sh
cmake -S . -B build/x64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBTS_BUILD_GUI=ON
cmake --build build/x64 --target btstudio-gui                      # -> build/x64/bin/btstudio-gui
```

The engine is built separately. `third_party/reCK2` pins it: reCK2 runs the scripts, and its `sdk/inputs.txt` names
the commit of BallanceMMO and of every library. `fetch_sources.py` puts them into `third_party/engine/` (not in git),
and the build works on an exported copy; see [docs/engine.md](docs/engine.md) 1 for the toolchain and the environment
variables:

```sh
git submodule update --init third_party/reCK2 third_party/SDL
python engine/build/fetch_sources.py                      # again whenever third_party/reCK2 has moved
python engine/build/build_engine.py --flavour x64soft     # x87-soft physics
python engine/build/build_engine.py --flavour x86p2002    # Windows x86, the 2002 physics_RT.dll
python engine/build/build_engine.py --flavour render      # x87-soft with pictures, for the Game View
# -> runtime/engine/<flavour>/build/BallanceMMOServer/BallanceMMOSimTool.exe
```

The engine and the programs are built so that no path of the build machine stays in them (docs/engine.md 1,
docs/packaging.md). The Linux package is built in a container from `scripts/linux/` (Ubuntu 22.04, GCC 13).

The install puts the programs, the core library, the engines, the runtime files they need, the licences, the
references and the skills into one folder to publish, and checks it (details in
[docs/packaging.md](docs/packaging.md)):

```sh
cmake -S . -B build/x64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBTS_BUILD_GUI=ON \
      -DBTS_ENGINE_DIR=runtime/engine -DBTS_INSTALL_ZIP=ON
cmake --build build/x64
cmake --install build/x64 --prefix out/BallanceTASStudio     # and out/BallanceTASStudio-<version>-<platform>.zip
```

Simulating needs a copy of the retail game (the 2004 `Player.exe` with its 2002 physics DLL and the 13 original
levels), prepared by you; the Studio only reads it.

## Run

```sh
export BTS_ENGINE=runtime/engine/x64soft/build/BallanceMMOServer/BallanceMMOSimTool.exe
export BTS_GAME_ROOT=/path/to/your/game/copy        # or --engine / --game-root, or `btstudio settings`

btstudio info run.tas
btstudio sim run.tas --level 1                      # finish frame, SR, headless HS, TraceHash
btstudio trace run.tas --level 1 --fields pos,speed --every 66 --csv run.csv
btstudio edit run.tas --set-keys 1000:1100 left=1 -o run2.tas
btstudio compare run.tas run2.tas --level 1 --splits
btstudio map run.tas --level 1 --png run.png --colour speed
btstudio repl --json                                # one command per line; keeps engines, traces and undo
```

The GUI opens a project or a record the same way: `btstudio-gui run.tas` (or `--engine` / `--game-root`, or the
Settings window). View → Accuracy sets the record's accuracy quirks (the CLI's `--<quirk>` options), each change an
undoable edit; a record with non-default quirks shows a QUIRKS badge in the toolbar and in Records.

Every command takes `--json` (one object per command: `ok`, `result`, `error`). Exit codes: 0 ok, 1 failed,
2 usage error, 3 not available. References: [docs/cli.md](docs/cli.md), [docs/gui.md](docs/gui.md),
[docs/core.md](docs/core.md), [docs/engine.md](docs/engine.md), [proto/README.md](proto/README.md). Agent
instructions for common tasks are in [skills/](skills/).

## Layout

`core/` the library and its C API · `cli/` btstudio · `gui/` btstudio-gui · `engine/` the engine host, patches and build script ·
`proto/` the core–engine wire format · `tests/` offline tests and the fake engine · `skills/` agent instructions ·
`docs/` design and reference · `third_party/` submodules · `runtime/` local data (not in git).

## License

BSD 3-Clause ([LICENSE](LICENSE)). Third-party components and their licenses: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
