# Retail playback (phase 3): implementation design

Status: design of 2026-12-08, first written against `cfe9374`, revised against HEAD `3059f30` after two code reviews.
Step S0 (section 9) is built: `proto/bts_retail.h`, `scripts/retail_copy.py`, `docs/retail.md`. Where S0 found the
code different from the text, the text below was corrected and says so ("S0:"). Step S1 (the mod, `mod/`) is built
and was run live on SR01 (`docs/retail.md`, "First live result"); its corrections say "S1:". Step S2 (the core's
launcher, copy check, install and batch handle, `core/src/retail.*`) is built and played SR01 once through the core
(`docs/retail.md`, "First run through the core"); its corrections say "S2:". Steps S3 (the CLI) and S8a (verify,
core and CLI) are built and played SR01 and SR11 through `btstudio retail play --verify` (`docs/retail.md`, "First runs
through the command line"); their corrections say "S3:" and "S8a:". Step S4 (`scripts/gate_retail.py`) ran the
11.2 gate on 2026-12-08 and it passes, 32 of 32 judged records with 3 of 3 runs each (`docs/retail.md`, "The first
gate"); its corrections say "S4:". Step S5 (the rest of the trace record's fields and the HS readout, in the mod)
is built and was gated on 2026-12-08 (`docs/retail.md`, "Full trace fields and HS"); its corrections say "S5:". Step
S6 (live playback and the picture: pacing, write-ahead, relaunch, the prefix check, the hang rule in the core; the
render decision, the picture read-back and the FPU words in the mod) is built and was run live (`docs/retail.md`,
"Live playback and pictures"); its corrections say "S6". Steps S7 (the Game View), S8b (the game's trace
beside the headless one) and S9 (the setup wizard's page and the Settings panel) are built; their notes say "S7 as
built", "S8b as built" and "S9 as built". The rest is not built. Read-only
inputs: `docs/design.md` (8, 10, 11, 17, 18, 19), `docs/engine.md`,
`proto/bts_proto.h`, `core/src/{engine,view,os_win,setup}.cpp`, `engine/host/studio_host.cpp`,
`engine/host/x86p2002/*`, `engine/build/build_engine.py`, `scripts/package.py`, `scripts/gate_reference.py`,
Ballrain's `BallrainIO/src`, `ballrain/instances.py` and `reference/TASSupport`, and the BML+ checkout at the tags
`v0.3.12`, `v0.3.14` and `main`. Statements that rest on a reading of code cite it. Statements that rest on nothing
measured are marked **assumption**. When the design was written nothing was run: no Player.exe was started and
nothing was built.

Another job has uncommitted edits (seen 2026-12-08) in `CMakeLists.txt`, `README.md`, `THIRD_PARTY_NOTICES.md`,
`docs/engine.md`, `docs/packaging.md`, `engine/build/build_engine.py` and `scripts/package.py`. No step of this design
edits the root `CMakeLists.txt`; the steps that edit the other files (S10) start from that job's commit.

## 0. What phase 3 is (design 11 and 17)

Design 17 has three phases. Phase 3 ("Retail") delivers four things:

- **BTStudioIO**, a new BML+ mod for the retail game. It plays a record in `Player.exe` and publishes the same trace
  records, events and pictures as the headless engines.
- **Retail playback driven by the Studio.** Edits ahead of the playhead apply live. An edit behind the playhead
  relaunches the game and fast-forwards to the edit point with rendering off.
- **The retail game picture in the Game View.** The game runs hidden.
- **Done when the 11.2 gate passes.** The mod replays the reference records and reaches the same LevelFinish frame,
  SR and ball trajectory as the references.

Section 11 adds detail:

- The mod reimplements TASSupport legacy playback: the per-frame delta and keys, the physics clock reset one tick
  after the start, and the `Ball_Explosion_*` edit.
- It reads frames from the shared input block and writes the trace and events in the 9 schema, using the 2002 DLL
  offsets.
- Video capture and the focus hand-back follow BallrainIO.
- The user prepares the game copies. The Studio installs its mod into a copy only after asking.

Today the GUI's Retail menu and toolbar segment are disabled and read "phase 3". The Game View's retail source
prints "Retail playback comes in phase 3". `btstudio retail` exits with code 3.

## 1. Facts that change the design text

These come from reading the files named. Section 12 lists them again as edits to `docs/design.md`.

1. **The player is BallancePlayer, not the 2004 Player.exe.**
   - `runtime/game/Bin/Player.exe` is "Ballance Player" 0.3.8.0 (Kakuty) with `Player.ini`. It is x86 and not
     LARGE_ADDRESS_AWARE (PE characteristics `0x10f`).
   - BML+ 0.3.12 and 0.3.14 support only BallancePlayer (0.3.14 `README.md`: "It does not support the original
     Ballance player"). BML+ `main` targets BallancePlayer 0.3.9.
   - Design 11.1 and 13 ("the 2004 retail Player.exe") are wrong for retail playback. The 2002 `physics_RT.dll` and
     the CK 2.1 DLLs are the same.
2. **The references were not recorded with TASSupport.**
   - Every `meta.json` names `BallrainIO 0.3.1` (36 records) or `0.3.2` (`HS01_4741`), in agent mode, one frame per
     action, with render skip, on BML+ 0.3.12, in Ballrain's copies `train-00..07`.
   - Ballrain links them to TASSupport through its M0 gate G0 (three TASSupport replays, majority).
   - So the 11.2 gate is judged against what BallrainIO 0.3.1 on BML+ 0.3.12 produced. That is the BallrainIO
     sequence ported here.
3. **Keys go into the input manager's keyboard state buffer, not into the `Keyboard` array.**
   - TASSupport (`TASSupport.cpp` `SetKeyboardState`) and BallrainIO (`BallrainIO.cpp` `SetKeyboardState`) write raw
     0/1 into `CKInputManager::GetKeyboardState()` after the input manager's PreProcess.
   - The `Keyboard` array only supplies the six key bindings.
4. **The BML+ frame structure that worried the scouts is already in the reference environment.**
   - BML+ 0.3.12 already moves `CKIpionManager::PostProcess` into `ModManager::PostProcess`, ahead of the mods'
     `OnProcess` (`v0.3.12:src/ModManager.cpp` `PhysicsPostProcess()`; `src/PhysicsHook.cpp`).
   - 0.3.12 also defers `CKInputManager::PostProcess` to the end of `ModManager::PostProcess`
     (`v0.3.12:src/InputHook.cpp`, `inputHook->Process()`).
   - 0.3.14 keeps both and inserts `ProcessVirtoolsFrame()` between the physics and `OnProcess`
     (`v0.3.14:src/Loader/ModManager.cpp`). It does not step IVP.
   - Both versions run BML timers (`Timer::ProcessAll`) immediately before broadcasting `IMod::OnProcess`
     (`v0.3.12:src/ModContext.cpp` `ModContext::OnProcess`; `v0.3.14:src/Loader/ModContext.cpp`).
   - So "the physics step moved" is not a difference between the references and 0.3.14. What 0.3.14 changes inside
     a frame is not known in full. The gate decides.
5. **"The latest BML+" names two different things.**
   - The newest release is `v0.3.14` (2026-11-01). It uses the IMod/IBML API that BallrainIO and TASSupport use.
   - `main` is 0.4.0. It is unreleased and has a new C ABI (`BML/Mod.hpp`, `BML::Context`, the names design 11.1
     uses). It has no IMod, IBML, InputHook or ScriptHelper, and no time or input write API. A mod that uses
     `BML::Engine` loads only into a loader built with the same compiler version and flags (`ModAbi.cpp`).
   - The two are not source-compatible. This design builds on 0.3.14 by default and keeps every BML call in one
     shell file (section 3.1). Question Q1 asks the maintainer to choose.
6. **`OnPreLoadLevel` runs in the middle of a tick, one tick before frame 0.**
   - BML+ calls it from a hook block inserted three blocks into the Load Level branch of the Event_handler script
     (`v0.3.12:src/EventHook.cpp` `RegisterBaseEventHandler`; `v0.3.14:src/Gameplay/GameEventHooks.cpp`,
     `Advance(root, loadLevel, 2)`). The time and input managers' PreProcess of that tick have already run.
   - The same tick's `ModManager::PostProcess` then runs the timers and `OnProcess`.
   - A 1-tick timer added there fires when `start + 1 <= tick` (`v0.3.12:include/BML/Timer.h`, normal TICK timer)
     with `start = GetMainTickCount()` at `AddTimer` (`ModContext::AddTimer`), so in the next tick's PostProcess,
     after that tick's physics step.
   - The first time-PreProcess after `OnPreLoadLevel` is therefore frame 0 (BallrainIO advances its index only in the
     input callback, `BallrainIO.cpp` `OnPreProcessInput`; the host's `reset_frame` 1 agrees).

## 2. Decisions

| Topic | Decision | Reason |
|---|---|---|
| Channel | The mod speaks protocol 3 of `proto/bts_proto.h` unchanged, over the same named pipe and shared block. Retail-only data goes in a new header, `proto/bts_retail.h` (section 4). | The core's `Engine` client, the trace layout, `write_ahead`, cancel and the view block all work unchanged. The flag `BTS_ENGINE_RETAIL` (1 << 3) is already defined for this (`proto/bts_proto.h`). |
| Engine rebuild | **None.** No change to `proto/bts_proto.h`, `engine/host/`, `engine/patches/` or `engine/build/`. | `build_engine.py` `main()` hashes `engine/host/*`, `engine/host/<flavour>/*` and `proto/bts_proto.h` (`host_files`), plus the patches and an id prefix, into every engine build id (`tree_hash`). A new `proto/bts_retail.h` is not in that list. The mod `#include`s `engine/host/x86p2002/ivp2002.h` in place and never edits it. The readers of `phys2002.cpp` are copied into `mod/`, with provenance, instead of being split out of the host. If the maintainer treats any `proto/` diff as a rebuild trigger, the header moves to `mod/include/bts_retail.h` (included by the core from there) with no other change. |
| BML+ target | **v0.3.14** (newest release) by default. All BML calls are confined to `mod/src/shell_imod.cpp` (section 3.1). The same sources also build against the 0.3.12 SDK for a diagnosis arm. | It is installable by users, its SDK and runtime are on disk (zips checked against `SHA256SUMS.txt`), it is the API family of the references, and the gate can start without a self-built loader. See Q1. |
| Core shape | A new core module `retail` with a handle `bts_retail`, shaped like `bts_view`. It is not a third session backend. | The session's pool, spare engine, 30 ms debounce restart and `check_limit` prefix check assume a cheap process (0.2 to 0.3 s). Retail allows one Player.exe per game copy (**assumption**: BML+ writes `ModLoader.log` and `Configs` inside the copy, and Ballrain's preflight refuses a second process per copy). A relaunch costs about 3 s (Ballrain `observations.md`). Pacing, targets, pictures and the restart decision already live in `bts_view`. The retail run's records become a `bts_trace`, so Compare, Map and Dashboard read it like any trace. |
| Hooks | Vtable slot swap on slot 5 (`PreProcess`) of `CKTimeManager` and `CKInputManager`, written in the mod. No MinHook. | TASSupport and BallrainIO use MinHook on the same slot-5 function (`TASHook.h`). A slot swap gives the same post-callback for the virtual call, needs no new third-party submodule, and is the technique BML+ itself uses (it slot-swaps `CKIpionManager::PostProcess`: `v0.3.12:src/PhysicsHook.cpp`, `v0.3.14:src/Hooks/PhysicsHook.cpp`). BML+ 0.3.12 and 0.3.14 patch other slots of the input manager's vtable but not `PreProcess`. **Assumption**: CK2 calls both managers' `PreProcess` through the vtable. Every run checks it: a frame whose time hook or input hook does not run exactly once ends the run with an error (5.2), and MinHook on the function is the fallback. |
| Events | The mod derives events as the headless host does: it watches the Wait Message and Switch On Message blocks behind BML+ 0.3.12's hooks (port of `Host::find_blocks`, `read_messages`, `after_tick`, `apply`). It does not use the BML event callbacks for events. | The host's events are proven equal to retail `events.txt` (engine.md: GATE B events 32/32). The method does not depend on how a newer BML+ times its hooks. Sampling points: 5.2 and 5.3. |
| Clock reset | TASSupport and BallrainIO's reset (`ResetPhysicsTime`): base time, current time, last PSI 0, next PSI 1/66, the manager's smoothed delta. It runs after frame 0's physics step and before frame 1. `next_movement_check` and `IVP_RAND_SEED` are not written; the mod reads them at frame 0 and reports them. | This is what produced the references (fact 6). A cold process already holds those two values (BallrainIO header; engine.md: 4 and 3560118427; the host writes them only because SimTool needs them). |
| Key reset at LevelFinish | Inside the LevelFinish frame the mod sets the six bound keys plus Q and Esc to idle (not Enter), from BML's `OnLevelFinish` callback, as BallrainIO `Stop` (`ResetKeyboardState`) and TASSupport `OnStop` do. | That is the reference environment. The host does not do it and still matches the final SR on 32/32 (engine.md GATE B), so the effect is at most on frames after LevelFinish; copying it costs one callback. |
| Image patches in Player.exe | The bounded read at RVA `0x28E1` (Physicalize's Concave Count) is on by default, after a byte check. The three contact observers are off in the first steps and come later behind a gate (S5b). The ball-pair key at RVA `0x164C1` is never applied. | `0x28E1` writes the same first 4 bytes the full copy writes and removes only the 8 bytes written outside the frame. Whether those 8 bytes were harmless in retail depended on BML+ 0.3.12's Physicalize hook frame (engine.md 8.5), which newer BML+ may change. The headless backends lock the same bound on (`quirks.cpp` `phys2002_bounded_read`). `0x164C1` changes ball-ball order, which is retail's own (design 18). See Q4. |
| Picture | The mod reads the back buffer in a post-sprite callback (`CKRenderContext::DumpToMemory`, as BallrainIO `Capture.cpp` does). It converts the picture to RGBA, top row first, and scales it with letterboxing into the view block's size. Only the view block's `target` frame is drawn. | The view block (`bts_view_header`, `BTS_VIEW_VERSION` 1) is reused unchanged, so the core's `copy_picture` works unchanged. The Player's own size comes from `Bin/Player.ini`, which the Studio does not edit. |
| Render and x87 | Around every drawn frame the mod saves the x87 control word and MXCSR before rendering. At the next frame's time-PreProcess hook it restores them, counting a restore when they changed. | The references never rendered during the level (BallrainIO skips render from PreLoadLevel on). If D3D8 changed the precision on a drawn frame, a drawn run would leave the references (design 18, first risk). Restoring the words makes a drawn run's FPU state equal to a skipped one's. Gate S6c checks the effect. |
| Frame rate | The mod sets `CK_FRAMERATE_FREE` at `OnLoad` and checks the time manager's limit option at every F1, setting it again when it differs. | BML+ 0.3.14 re-applies its `UnlockFrameRate` setting at level init (`v0.3.14:src/Mods/BMLMod.cpp`, `OnChange \| OnLevelInit`), which would cap a copy whose setting is 0 mid-run. This affects speed only: the injected delta wins over the real one. |
| Waits | A run without `BTS_RUN_WAIT_FOR_INPUT` (batch, the gate) waits with `WaitForMultipleObjects` only, as BallrainIO 0.3.1 did (`Agent.cpp` `AgentWaitAction`, the path without a banner frame). A paced run (`WAIT_FOR_INPUT`) also calls `PeekMessage(PM_NOREMOVE)` every 100 ms, as BallrainIO 0.3.5's play tool does. S1: the mod's pipe is a synchronous client handle (the host's `studio_ipc` form), which cannot be waited on, so every wait (LOAD, M1, the ended state, missing input) polls: `PeekNamedPipe`, the parent's handle and the block's counters, with `Sleep(1)` between. No message is peeked or dispatched in these waits, so a batch run still never pumps messages; only the paced input wait peeks every 100 ms. | `PeekMessage` delivers pending sent messages to the game's window procedure, which the references never did. A paced run needs it: a thread that never pumps blocks every broadcast `SendMessage` from other programs. Gate S6 checks that a paced run's records equal the batch run's. |
| Copy changes | The Studio writes only `ModLoader/Mods/BTStudioIO.bmodp`, and only after asking. Everything else (`Player.ini`, `BML.cfg`, the splash, other mods, BML+ itself) stays unchanged in content. retail-fixall0: the game itself rewrites `Bin/Player.ini` (the same bytes) and BML+ `ModLoader/ImGui.ini` and `ModLoader/Configs/BML.cfg` at every start, so their file times change (checked by the independent check's before/after snapshots of `copy-0314`). The frame-rate unlock and the mute are done in the mod through CK calls. S1: BML+ 0.3.14 itself rewrites `ModLoader/Configs/BML.cfg` in its own format on its first start in a copy that held 0.3.12's file (seen in `copy-0314`; the values, `UnlockFrameRate 1`, `Overclock 0` and `FixLifeBallFreeze 1` among them, were kept). The Studio does not cause it. | This is the maintainer's rule. A CLI cannot ask, so `retail install` prints the plan and changes nothing without `--yes`. |
| Inert mod | Without `BTS_RETAIL_PIPE` in its environment, the mod installs no hook, edits no script, writes nothing and logs one line. | A user who starts the game by hand sees the plain game. |

## 3. The mod: BTStudioIO

### 3.1 Files

```
mod/
  CMakeLists.txt            standalone x86 project (not added to the root CMakeLists)
  build/build_mod.py        configure + build + build id + path scan, like engine/build/build_engine.py
  src/
    shell.hpp               the interface the rest of the mod uses (no BML header)
    shell_imod.cpp          IMod/IBML shell for the BML+ 0.3.x SDKs: the only file that includes BML headers
    channel.hpp/.cpp        pipe client, shared block, view block, messages, parent watch, waits
    vhook.hpp/.cpp          vtable slot swap for PreProcess of the time and input managers
    player.hpp/.cpp         the run state machine and the per-frame sequence (section 5)
    events.hpp/.cpp         block lookup, baseline, message read, apply, SR, flags: port of the host (S1)
    record_basic.cpp        the record fields the 11.2 gate reads (S1)
    record_ivp.cpp          IVP fields, contacts, camera, PSI counts (S1 creates it as an empty function; S5 fills it)
    hs.cpp                  HS readout and followers (S5)
    ivp2002_read.hpp/.cpp   2002 DLL readers, clock read and reset, seed and movement-check read: from
                            engine/host/x86p2002/phys2002.cpp (S1 takes the clock part; S5 the rest)
    phys_patch.cpp          the RVA 0x28E1 bounded read, with byte check (site and bytes from phys2002.cpp kPatches;
                            the call target is rewritten for the retail CK2: a thiscall shim taking the retail
                            CKBehavior that copies at most 4 bytes of local 2; S1: like the host's
                            S_Behavior::GetLocalIntValue it reads GetDataSize, then GetLocalParameterValue or GetValue
                            into a buffer, then copies 4 bytes; the host's shim sits over the Ballanced classes and
                            cannot be reused)
    capture.cpp             back buffer -> view block (S6)
    fpu.cpp                 x87 control word and MXCSR save and restore (S6)
    focus.cpp               foreground hand-back (ported from BallrainIO.cpp ReturnForeground)
    version.hpp             BTS_MOD_VERSION
```

Provenance:
- Every ported function carries a comment naming its source file, function and commit: the Studio commit for
  Studio files; Ballrain's commit for BallrainIO and TASSupport.
- `events.cpp`, `record_*.cpp` and `ivp2002_read.cpp` are copies, not shared sources. Sharing them would move engine
  build ids.
- When the engines are next rebuilt for another reason, the host and the mod can move onto one shared source. This
  is follow-up F1, not part of phase 3.

`shell.hpp` is a small abstract interface:
- context;
- time manager;
- the original keyboard state buffer (`InputHook::oGetKeyboardState()` on 0.3.x), and whether BML holds a keyboard
  block (0.3.14 SDK `InputHook::IsBlocked(CK_INPUT_DEVICE_KEYBOARD)`, `InputHook::IsBlock()` where a 0.3.12 SDK
  lacks the per-device form; for the count in 5.2);
- render context;
- skip the next render (`IBML::SkipRenderForNextTick`);
- a tick timer (`IBML::AddTimer(CKDWORD, ...)`);
- exit the game (`IBML::ExitGame`);
- array, group, 2D entity and script by name;
- delete the first named building block of a script (`ScriptHelper::FindFirstBB` and `DeleteBB`; both exist in the
  0.3.12 and 0.3.14 SDK headers);
- log;
- the subset of BML callbacks the player uses: `OnLoad`, `OnUnload`, `OnLoadObject`, `OnLoadScript`, `OnProcess`,
  `OnPostStartMenu`, `OnPreLoadLevel`, `OnLevelFinish`, `OnPreResetLevel`, `OnPreExitLevel`.

A BML+ 0.4 shell, if Q1 chooses 0.4, is a new `shell_bml04.cpp` plus a CMake switch. Everything else is plain CK.

S5 as built (the code wins):
- `record_ivp.cpp` holds `IvpFields`, an object of the player (it keeps the PSI count of the previous record, whether
  the clock was reset, and the entity and contact-kind caches): the IVP clock and PSI counts, the camera, and with a
  ball that has a physics object its IVP core and friction contacts. `fill_ivp` is gone; `fill_basic` no longer
  touches IVP fields.
- `hs.cpp` holds `Followers` (the count of small score balls in flight, every frame and at the end) and `read_hs`
  (the HS readout). Not Ballrain's `AgentCountFollowers` as 9 says but the headless host's `Host::followers`, which is
  that function without BallrainIO's watched-group filter (all 3D entities named `P_Extra_Point_Ball<k><nnn>`): the
  two give the same count on the references (the host's gives `meta.json` `hs` on all 32 finished records,
  `docs/cli.md` "Reference gate through the CLI"), and retail and headless then count the same objects.
- `shm_layout.hpp` (new, header-only, no Windows or CK): the shared block's layout check `SharedBlock::open` runs
  before the first access (14, "32-bit address space"); the Studio's tests include it.
- `ivp2002_read.*` gained `read_ball` and `read_contacts` (phys2002.cpp's `find_ball`, `read_ball` and
  `read_contacts`, the last without the observers' normal and point).
- None of this allocates while the game plays (the earlier steps' code still does): `IvpFields` caches its objects by
  CK id in members, checks a contact partner by the id the pointer holds (`GetObject(id) == p`) instead of the host's
  set of entities, and does not cache contact kinds; `Followers` keeps its score balls in fixed arrays (256
  instances) and walks the context's per-class id lists. The reason is the heap: retail's ball-pair order follows
  `CK3dEntity` addresses (18), so the new fields should not move the game's later allocations. A first build
  (`btsio-0314-d96c10f2`) used a vector, strings, a set and maps as the host does; `docs/retail.md` has the A/B of the
  two, which found no difference at the rates measured.

S1 as built: `shell.hpp` also declares the callback interface the shell forwards (`Callbacks`, implemented by
`Player`). `record.hpp` declares the small free functions of `record_basic.cpp`, `record_ivp.cpp`, `phys_patch.cpp`
and `focus.cpp`; `events.hpp` also holds `Lookup` (objects by name with cached ids, the host's `cached`, `cell` and
`current_ball`). Not in S1: `hs.cpp`, `capture.cpp`, `fpu.cpp` (S5, S6). The unused record slots' `contacts[].other`
stay 0 as in the host's records (only `ball_name` is `0xFFFFFFFF`).

### 3.2 Build (32-bit MSVC, outside the ordinary build)

- `mod/CMakeLists.txt`:
  - `cmake_minimum_required(VERSION 3.24)`; a fatal error unless `CMAKE_SIZEOF_VOID_P == 4`.
  - `find_package(BML CONFIG REQUIRED)`, `BML_DIR` = `<SDK>/lib/cmake/BML`.
  - The Virtools SDK 2.1 is found differently per SDK (read from the two `BMLConfig.cmake` files):
    - **0.3.14:** `BMLConfig.cmake` puts its own `FindVirtoolsSDK.cmake` on `CMAKE_MODULE_PATH`; that module finds
      the SDK through `VIRTOOLS_SDK_PATH` (the variable or the environment).
    - **0.3.12:** `BMLConfig.cmake` calls a bare `find_dependency(VirtoolsSDK)` and ships no find module, so it needs
      `VirtoolsSDK_DIR=<Virtools SDK>/CMake` (the SDK's `VirtoolsSDKConfig.cmake`), which is what Ballrain's local
      build script passes.
    - `build_mod.py` passes both for either SDK, so one environment serves both arms.
  - 0.3.14: `bml_add_mod(BTStudioIO ...)`. The SDK's `BMLMod.cmake` exports `BMLEntry`/`BMLExit`, sets the `.bmodp`
    suffix and pins the MSVC runtime (`MultiThreadedDLL`) to the loader's.
  - 0.3.12: the SDK has no `BMLMod.cmake` (its `lib/cmake/BML` holds only `BMLConfig`, `BMLConfigVersion` and
    `BMLTargets*`). `mod/CMakeLists.txt` falls back to BallrainIO's form: a hand-made `SHARED` library linking `BML`,
    suffix `.bmodp`, `/EXPORT:BMLEntry /EXPORT:BMLExit`, the `/MD` runtime. S1: built (Release, the offline gate
    passes); it has not been run in a game.
  - Include directories: `../proto` and `../engine/host/x86p2002` (for `ivp2002.h` only).
  - Definitions: `BTS_MOD_BUILD_ID` (from the build script) and `BTS_BML_SDK_VERSION` (read from the SDK's version
    header) for the shell's few `#if`s.
  - Links `bcrypt` (sha256 of `physics_RT.dll`, as BallrainIO does). The mod also links the Virtools SDK's import
    libraries (`CK2.lib`, `VxMath.lib`) and `BML`'s, not only their headers.
- **The mod holds no path of the build machine** (the engines' rule, `build_engine.py` recipe):
  - `--config Release` only. No RelWithDebInfo, which would write the absolute `.pdb` path into the `.bmodp`.
  - `/d1trimfile:` on C and C++ for the source dir (`mod/`), the build dir, `proto/`, `engine/host/x86p2002/`, the BML
    SDK root and the Virtools SDK root (their headers are compiled in).
  - `/PDBALTPATH:%_PDB%` on `CMAKE_SHARED_LINKER_FLAGS_INIT` and `CMAKE_MODULE_LINKER_FLAGS_INIT` (the mod is a
    DLL; the engines' `CMAKE_EXE_LINKER_FLAGS_INIT` does not reach it).
  - A recipe stamp `MOD_RECIPE_VERSION` (1) in the build id and a `RECIPE` file beside the output listing the flags.
  - After the build, `build_mod.py` byte-scans the `.bmodp` (ASCII and UTF-16) for the repository root, the build
    dir, both SDK roots, the user profile folder and any `X:\` or `X:/` drive path. A hit fails the build.
- `mod/build/build_mod.py --sdk 0314|0312 [--out DIR] [--jobs N]`:
  - Environment: `BTS_BML_SDK_0314` / `BTS_BML_SDK_0312` (the SDK roots), `VIRTOOLS_SDK_PATH` (the Virtools SDK
    root; `VirtoolsSDK_DIR` is derived as `<root>/CMake`). `BTS_VCVARS` is optional, defaulting to the newest VS's
    `vcvarsamd64_x86.bat` found by `vswhere`. Only VS 18 (MSVC 14.51) is installed on the development machine, and
    the 0.3.14 release needs the x86 runtime 14.51 (its release notes). That is the same toolset, so the default
    fits.
  - Generator: Ninja under vcvars (VS ships `CMake/Ninja/ninja.exe`), as Ballrain's local build script does.
  - Output: `runtime/mod/<sdk>/BTStudioIO.bmodp`, `BUILD_ID`, `RECIPE` and `build/`.
  - Build id: `btsio-<sdk>-<8 hex>`. The hex is `tree_hash` over `mod/src/*`, `mod/CMakeLists.txt`,
    `mod/build/build_mod.py`, `proto/bts_proto.h`, `proto/bts_retail.h` and `engine/host/x86p2002/ivp2002.h`, with
    the recipe version as prefix and CRLF normalised as in `build_engine.py`.
  - It never writes outside `--out` (default `runtime/mod/<sdk>`). It never runs the engine build.
  - S1 as built: `BTS_NINJA` optionally names `ninja.exe` (default: the one on the Visual Studio environment's
    `PATH`); `--out` also gets `tmp/` (TMP and TEMP of the compiler). The build id's hash does not include the SDK, so
    the two arms of one tree share the hex and differ in the `<sdk>` field. The recipe stamp is `build/recipe.txt`
    (a build folder configured with another recipe is refused) and `RECIPE` beside the output names the flags
    without the machine's folders. The import check allows `CK2.dll`, `VxMath.dll`, `BMLPlus.dll`,
    `vcruntime140.dll`, `msvcp140.dll`, the API sets and `kernel32`, `user32`, `bcrypt`, `advapi32`; the S1 build
    imports `BMLPlus`, `CK2`, `bcrypt`, `user32`, `kernel32`, `msvcp140`, `vcruntime140` and the CRT API sets (no
    VxMath call yet).
- The root `CMakeLists.txt` does not change. The x64 core, CLI, GUI and tests never see BML+ or the Virtools SDK.
  The core's retail tests run against a fake player (section 9, S2).
- Packaging (S10): `scripts/package.py --mod runtime/mod/0314` copies `BTStudioIO.bmodp` and `BUILD_ID` to `mod/`
  beside the core library in the package, subject to Q11 (licences).
- `bts_engine_resolve(BTS_ENGINE_KIND_RETAIL)` finds the mod by the existing engine rule:
  - the option;
  - else the setting `retail.mod`;
  - else `<core dir>/mod/BTStudioIO.bmodp`.

As built (step retail-focus): the same project also builds the hidden start's focus guard, `BTStudioIO_start.exe`
and `BTStudioIO_nofocus.dll` (`mod/nofocus/`, x86, static C runtime, imports only `kernel32` and `user32`).
`build_mod.py` copies both beside `BTStudioIO.bmodp`, checks their imports, and runs the same path scan on them; its
build id hashes `mod/nofocus` too (section 6, "Focus, as built").

### 3.3 Development copies (never `runtime/game`)

`scripts/retail_copy.py --from GAME --out runtime/retail/copy-0314 [--bml-runtime DIR] [--mod FILE] [--dry-run]`
copies a game folder (read only) to `--out` and then changes only the copy.

Guards: it refuses an `--out` inside `--from` or inside `runtime/game`, an existing non-empty `--out`, and a
`--from` that has a running `Player.exe` (same preflight as 6). `--dry-run` prints the plan and writes nothing.

Not copied (logs and state of earlier runs, which would look like new ones):
- `Bin/crash-*.dmp`, `Bin/Player.log`, `Bin/AngelScript.log`, `Bin/probe/`;
- `ModLoader/ModLoader.log`, `ModLoader/CommandBar.history`, `ModLoader/ImGui.ini`, `ModLoader/Trails/`;
- `Bin/splash.bmp.off` if present (Ballrain's renamed splash; S0: a source holding only `splash.bmp.off`, as
  `runtime/game` does, gives a copy with no splash at all, which shows the same as the source).
Everything else is copied as it is, including `ModLoader/Configs` and the other DLLs in `ModLoader/Mods`, and empty
folders. S0: in `runtime/game` that also means `Bin/_marker_`, `BuildingBlocks/_marker_` (13 bytes each),
`Bin/errorTT_Player_CMO_Interface.csv` (a header line only), `BuildingBlocks/physics_RT.dll.retail` (the same bytes
as `physics_RT.dll`), `ModLoader/TASRecords/` and `ModLoader/Maps/`; none of them is a log of a run the mod would
mistake for its own (**assumption** for the `.csv`, which the player may append to).

Then, in the copy:
1. It leaves `ModLoader/Mods/BallrainIO.bmodp` out (S0: never copied, rather than removed afterwards). BallrainIO
   would also drive input, and its environment contract differs.
2. With `--bml-runtime` (the extracted `BMLPlus-v0.3.14.zip`, verified against `SHA256SUMS.txt` by the caller):
   - `BuildingBlocks/BMLPlus.dll`;
   - `BuildingBlocks/AngelScript.dll` (CKAngelScript 0.5.0, required by 0.3.14);
   - `ModLoader/Fonts/*`.
   It does not install the release's optional mods (CameraUtilities, DebugUtilities, TravelMode) or
   `Bin/Updater.exe`. Without `--bml-runtime` the copy keeps the loader of the source.
3. It installs the mod (`--mod`).
4. It writes `copy.json` (source, loader version and hash, mod build id, the excluded list) beside the copy, not
   inside it. S0: the file is `<out>.copy.json` (`runtime/retail/copy-0314.copy.json`), since the copies share one
   folder; it names the source relative to the repository and holds no machine path.

S0 additions: the copy is written to `<out>.partial` and renamed to `<out>` at the end, so a broken run never leaves
something that looks like a copy (a leftover `.partial` is refused until removed). It writes `<out>.partial` (then
`<out>`) and `<out>.copy.json`, both in `<out>`'s parent folder, and nothing else. retail-fix0: links in the source
(symbolic links, and junctions, which `os.walk` enters) are not followed and are listed as left out, so no file from
outside the source reaches a copy (`runtime/game` has none). The script only makes new
copies; to put a new mod build into a copy, make the copy again with `--mod` (a copy takes under a second on the
development disk) or use `btstudio retail install` once S3 has it. S1: the script also has
`--install COPY --mod FILE`, which writes only `ModLoader/Mods/BTStudioIO.bmodp` into a copy it made and updates
the sidecar's `mod` entry (build id, sha256, time), with the same guards (never inside `runtime/game`, never while the
copy's `Player.exe` runs, only a folder with its `.copy.json`). S1 installed its build into `copy-0314` this way.

`runtime/retail/copy-0312` is made without `--bml-runtime`, so it keeps `runtime/game`'s BML+ 0.3.12 loader
(`BMLPlus.dll` 0.3.12+6c9a693). It gets the mod built against the 0.3.12 SDK and is the diagnosis arm of S4. More
copies (`copy-0314-b`, ...) let the gate run records in parallel, one Player.exe per copy. `gate_retail.py` refuses
`runtime/game` as a copy.

### 3.4 Licences of what the mod is built from

Facts (no legal verdict):

| Input | Licence as found | In the mod |
|---|---|---|
| BML+ SDK 0.3.14 (headers with inline code; `BML` import library) | MIT, "Copyright (c) 2022 Gamepiaynmo and Kakuty" (the release's `LICENSE`, the checkout's `LICENSE`) | compiled in, links `BMLPlus.dll` |
| Virtools SDK 2.1 (reconstructed headers and import libraries `CK2.lib`, `VxMath.lib`), required by both SDKs' `BMLConfig.cmake` | its `README.md`: "for education and research purposes only. No commercial use of any kind is allowed." | compiled in (class layouts, inline functions), links the import libraries |
| TASSupport (`reference/TASSupport` in Ballrain, upstream doyaGu/BallanceMods `5452e112`) | MIT, "Copyright (c) 2024 kakuty" (its `LICENSE`, `PROVENANCE.md`) | ported functions |
| BallrainIO (Ballrain) | no top-level `LICENSE` file in the Ballrain repository; its `README.md` names none | ported functions |
| Ballrain `tools/nofocus` (`nofocus.c`, `nofocus_launch.c`) | as BallrainIO: no licence named | `mod/nofocus/start.c` and `nofocus.c` follow its shape: the suspended start, the `LoadLibraryW` APC, the thread `WH_CBT` hook refusing `HCBT_ACTIVATE`. The foreground lock, the DLL check and the event are the Studio's own |
| Studio code (`studio_host.cpp`, `phys2002.cpp`) | the Studio's own BSD-3 | ported functions |

What S10 must do (once Q11 is answered):
- `THIRD_PARTY_NOTICES.md` gains a section "BTStudioIO" listing the rows above; `package.py` `LICENSES` gains
  `BMLPlus.txt` (BML+ MIT) and `TASSupport.txt` (MIT), copied from the checkout and from Ballrain's snapshot.
- Ballrain's licence status: Ballrain has the same maintainer as this repository; so its owner can either add a licence file to Ballrain or relicense the ported parts into the Studio
  with a line in the notices.
- The Virtools SDK terms: three options, the maintainer chooses (Q11):
  1. Ship the mod in the package with a notice that the mod binary is built against the Virtools SDK 2.1 and its
     terms apply to the mod; the rest of the package stays BSD-3. This is what BML+ releases do (an MIT loader built
     against the same SDK), which is a precedent, not a clearance.
  2. Keep the mod out of the package; the Studio offers "Install the mod" only from a separate download or a local
     build.
  3. Build against another CK 2.1 header set with an open licence. Ballanced's CK2 headers (already in the package's
     `LICENSES`) describe Ballanced's classes, not the retail DLLs' layout, so this needs an ABI check per class used;
     not designed here.

### 3.5 Local inputs on the development machine

The design names environment variables only. The real paths go in `runtime/notes/` (not committed):
`BTS_BML_SDK_0314` (the extracted 0.3.14 Release SDK), `BTS_BML_SDK_0312` (a 0.3.12 SDK whose `Version.h` is
`0.3.12+6c9a693`, matching `runtime/game`'s loader), `BTS_BML_RUNTIME_0314` (the extracted 0.3.14 runtime),
`VIRTOOLS_SDK_PATH` (the Virtools SDK 2.1 checkout that Ballrain's local build script names; it lies on the system
drive, which the workflow rules forbid scanning, so it must be read from that note, not searched for).

## 4. The wire: protocol 3 plus `proto/bts_retail.h`

### 4.1 Launch contract (environment of Player.exe)

| Variable | Meaning |
|---|---|
| `BTS_RETAIL_PIPE` | bare pipe name; the mod opens `\\.\pipe\<name>` (the host's `studio_ipc::connect` rule: 50 tries, `WaitNamedPipe` 100 ms). Unset: the mod is inert. |
| `BTS_RETAIL_SHM` | name of the shared block (`Local\bts-...`), mapped read-write; magic, `proto_version` 3 and `trace_record_size` 392 are checked |
| `BTS_RETAIL_VIEW_SHM` | optional view block (`BTS_VIEW_MAGIC`, version 1); absent: nothing is ever drawn during a run |
| `BTS_RETAIL_PARENT_PID` | the core's process id; the mod ends its process when that process is gone |
| `BTS_RETAIL_OPTIONS` | comma list: `keep_focus` (no foreground hand-back), `sound` (do not mute), `no_bound_read` (diagnosis: leave RVA 0x28E1 alone) |

Command line: none. The working directory is `<copy>/Bin`. Section 6 describes the launch.

### 4.2 Messages (protocol 3)

| Message | Retail behaviour |
|---|---|
| HELLO (mod -> core) | Sent from `OnLoad`. Fields: `proto_version` 3; `engine_flags = BTS_ENGINE_RETAIL \| BTS_ENGINE_PHYS2002`; `pointer_bits` 32; `build` = `BTStudioIO <version> <build id>; BML+ SDK <x.y.z>` (127 bytes at most); `physics_sha256` = the sha256 of `../BuildingBlocks/physics_RT.dll` read from disk. `OnLoad` may come before the DLL is loaded (BallrainIO `VerifyPhysicsDll(false)`). At `OnPostStartMenu` the mod checks that the loaded `physics_RT.dll` module is that file; if not, it refuses with LOADED `ok` 0. |
| LOAD (core -> mod) | The mod blocks in `OnLoad` until LOAD arrives (at most 30 s), so the legacy edit is known before any script loads. Field rules: table 4.3. A refused LOAD gets LOADED `ok` 0 with the reason, and the mod stays inert until BYE. |
| LOADED (mod -> core) | `ok` 1 at the main menu: in the autoload timer, 2 ticks after `OnPostStartMenu` (5.1, M1), once the `Keyboard` array, `CurrentLevel`, the `Menu_Main` "Exit" block and the event blocks are found. `level_bytes` 0. Otherwise `ok` 0 with the missing item named. |
| RUN (core -> mod) | The first RUN releases the autoload. Its flags are honoured (`STOP_AT_FINISH`, `STOP_AT_GAMEOVER`, `WAIT_FOR_INPUT`), and `end_frame` is honoured. A later RUN continues from the current frame, as the host's does. After a FINISH, GAMEOVER or ERROR end, a RUN gets DONE ERROR "the level has ended". In every path of the first steps the core sends the first RUN as soon as LOADED arrives. |
| CANCEL, `cancel_run_id` | Checked before every frame and while waiting, as in the host. |
| DONE (mod -> core) | `frames_played` = records written; `finish_frame` = n of the LevelFinish frame (index + 1); `sr_ms` = the double SR including the tail; `trace_hash` = the host's FNV-1a over `frame` and `ball_matrix` (`studio_host.cpp` `fill`), so a retail hash equals a headless one when the ball records agree. |
| LOG (mod -> core) | The mod's lines. They also go to BML's `ModLoader.log` through the shell. |
| LEVEL | Not sent in the first steps. `BTS_LOAD_EXPORT_LEVEL` is refused, `ball_name` is `0xFFFFFFFF` (S1: `contacts[].other` stays 0, as in the host's records; 3.1), and the Studio takes level data from its headless session. A port of `Host::export_level` (S5c) is optional. |
| BYE (core -> mod) | The mod calls `ExitGame()` (BML). The core kills the process by its handle if it has not exited after 3 s (the existing `Engine::work` rule, which applies only after LOADED; before LOADED the core kills at once). |

### 4.3 LOAD fields in retail

| Field | Rule | Reason |
|---|---|---|
| `level` | honoured, 1..13 | |
| `boot_ticks`, `offset_ticks`, `reset_frame`, `movement_check` | must be negative, else refused | Retail has no boot or offset ticks; frame 0 is the first time-PreProcess after PreLoadLevel (fact 6); the reset is after frame 0; the movement check is the cold process's |
| `seed` | must be 0, else refused | the cold process's `IVP_RAND_SEED` |
| `LEGACY_EDIT` | honoured, on or off | the mod knows LOAD before any script loads |
| `RESET_PRECISION` | must be off | retail does not reset the precision |
| `ORIG_RANDOM` | must be on | retail runs its own Random blocks |
| `EXTRA_X87` | must be on | retail's TT_Gravity_RT is the x87 code |
| `DEFAULT_MAT` | accepted either way, ignored, logged | retail does what it does (**assumption** in `quirks.cpp`: at the first draw) |
| `EXPORT_LEVEL` | refused (first steps) | |
| `screen_modes` | must be negative | retail lists the driver's modes |
| `ball_order` | must be empty | retail order follows heap addresses |
| `sr_tail_max` | honoured (0 = 32) | |

The core never sends a refused value. `retail.cpp` builds the retail `LoadKey` from the record:
- `legacy_edit` from the record;
- `orig_random` 1, `extra_x87` 1, `default_mat` 1, `reset_precision` 0;
- `screen_modes` -1;
- `ball_order` "".

The record's own values for the other quirks are shown as "retail ignores" (section 8.2).

### 4.4 `proto/bts_retail.h` (new; not read by the engine build)

```c
#define BTS_RETAIL_VERSION 1u
/* Message types 0x0200..0x02FF are retail-only. The core's Engine client hands them to the retail module; an engine
 * never sends them. */
enum { BTS_MSG_RETAIL_RESULT = 0x0201 };   /* mod -> core, right before every DONE */

typedef struct bts_retail_result {
    uint32_t version;            /* BTS_RETAIL_VERSION */
    uint32_t run_id;
    int32_t sr_tail_frames;      /* tail frames run after LevelFinish (meta.json sr_tail_frames) */
    int32_t level_finished;
    double sr_at_finish;         /* SR after the LevelFinish frame's events (meta sr_double_at_levelfinish) */
    double bml_sr_ms;            /* BML+'s own SR timer (IBML::GetSRScore), for comparison only */
    int32_t points, lives, life_bonus, level_bonus, followers;   /* at the end of the tail (S5) */
    int32_t hs;                  /* points + 20 x followers + lives x life_bonus + level_bonus (meta hs); -1 unread */
                                 /* as built (retail-fix-b0): the mod sends the sum whatever the end; the core's
                                    bts_retail_run_result.hs is -1 unless level_finished, as meta hs is null after a
                                    GameOver */
    int32_t bml_hs;              /* IBML::GetHSScore (meta hs_bml) */
    uint32_t delta_mismatches;   /* frames whose GetLastDeltaTime at F5 was not the injected delta, bitwise */
    uint32_t fpu_restores;       /* drawn frames after which the x87 word or MXCSR had to be restored */
    uint32_t frames_drawn;
    double ms_to_hello, ms_to_loaded, ms_load, ms_run;   /* mod-side clock, from OnLoad */
    uint32_t key_blocked_frames; /* frames where BML held a keyboard block at F3 or F5 */
    uint32_t movement_check_0;   /* next_movement_check read at frame 0 before the reset (cold: 4) */
    uint32_t rand_seed_0;        /* IVP_RAND_SEED read at frame 0 before the reset (cold: 3560118427) */
    uint32_t menu_wait_ms;       /* how long M1 waited for the first RUN */
    uint32_t reserved[2];
} bts_retail_result;             /* static_assert in C++: 128 bytes */
```

The header also names the environment variables of 4.1 as string macros. `tests/c_header.c` includes it, so it
stays plain C. `proto/README.md` gets a section for it with its own version table.

S0 as built: the layout above is unchanged (one field per line). The enum is named `bts_retail_msg_type`; the range
is also given as `BTS_MSG_RETAIL_FIRST` / `BTS_MSG_RETAIL_LAST`; the variables are `BTS_RETAIL_ENV_PIPE`,
`_SHM`, `_VIEW_SHM`, `_PARENT_PID`, `_OPTIONS` and the option words `BTS_RETAIL_OPT_KEEP_FOCUS`, `_SOUND`,
`_NO_BOUND_READ`; `points` to `followers` are -1 when unread, like `hs`. `tests/c_header.c` also checks the 128
bytes in C, where the header's `static_assert` does not run.

S5: `points` to `hs` are read at the end of every run, whatever the end reason (after a LevelFinish that is when the
SR tail ends, the frame the counter stops, as Ballrain's "HS readout" rule reads it), right before RESULT. `hs` is -1
only when a part cannot be read as an int (`Energy` row 0 columns 0, 1 and 5; `AllLevel` column 6 of
`CurrentLevel[0][0]`).

## 5. The mod's frame-exact sequence

Notation: `i` is the mod's frame counter, the input frame index (design 2). BallrainIO's `m_FrameIndex` after its
input callback is `i + 1`, which is the label of its trace and events lines. The mod's records and events use `i`,
as the host's do. Text traces are written by the core with label `i + 1` (`gate_reference.py` `text_lines`).

Run states: `inert`, `menu` (after LOAD, before RUN), `armed` (from `OnPreLoadLevel` to the next time hook),
`playing`, `tail`, `ended`.

### 5.1 Start-up to frame 0

| # | Where | What |
|---|---|---|
| B1 | `OnLoad` | Read the environment. Without `BTS_RETAIL_PIPE` the mod goes inert. Otherwise: connect the pipe, map the block(s), open the parent process handle (SYNCHRONIZE), hash `physics_RT.dll`, send HELLO, wait for LOAD (table 4.3). Set the time manager's limit to `CK_FRAMERATE_FREE` (`CKTimeManager::ChangeLimitOptions`). Mute unless `sound`: `CKSoundManager::UpdateListenerSettings(CK_LISTENERSETTINGS_GAIN, s)` with `m_GlobalGain` 0 (the Virtools SDK has no master-volume call; **assumption**: the listener gain has no effect on game logic and the retail sound manager honours the flag; the gate covers the first part). Install the two slot-5 hooks; they do nothing until `armed`. Hand back the foreground (`focus.cpp`). |
| B2 | `OnLoadScript` | `Ball_Explosion_Wood`, `_Paper`, `_Stone`: delete the first `Set Position` if `LEGACY_EDIT` (BallrainIO `OnLoadScript`). `Gameplay_Ingame`: cache its local `ActiveBall`. |
| B3 | `OnLoadObject` | `3D Entities\Gameplay.nmo`: `CurrentLevel`. `3D Entities\Menu.nmo`: the `Keyboard` array and the `Menu_Main` "Exit" block (BallrainIO `OnLoadObject`). |
| B4 | `OnPostStartMenu` (first) | Check the loaded `physics_RT.dll` module (path and hash). Apply the `0x28E1` patch after its 5 bytes are checked. Find the event blocks (port of `Host::find_blocks`'s lookup only; they are in base.cmo's scripts). No block state is sampled here. `AddTimer(2ul, autoload)`, as BallrainIO `ScheduleAutoLoad` does. |
| M1 | the autoload timer (`Timer::ProcessAll` in `ModManager::PostProcess`, the same tick as BallrainIO's) | Send LOADED (`ok` 1). **Block here until RUN** (the pipe; BYE ends the game; parent gone ends the game; with no message peek, since the first RUN is never paced; S1: a poll with `Sleep(1)`, not `WaitForMultipleObjects`, see 2, "Waits"). Record `menu_wait_ms`. On RUN, do BallrainIO's autoload: `CurrentLevel[0][0] = level`; "Load Level" to the current level; "Menu_Load" to `All_Sound`; hide `M_BlackScreen`; `ActivateInput(0)` and `Activate()` on `Menu_Main`/"Exit". Blocking inside the timer keeps the number of menu ticks before the load the same as in the references, however late RUN comes; but the next menu tick then gets a real delta as long as the wait. The references never waited here, so the core sends RUN at once in every path of the first steps (4.2), and a spare (Q10) that would wait here must first pass the delayed-RUN arm of S4. |
| M2 | `OnPreLoadLevel` (mid-tick P, fact 6) | State := `armed`. Read the six key bindings from `Keyboard` (`AcquireKeyBindings`). Nothing else: no record, no reset, no sample, no index change. |
| P1 | `OnProcess` of tick P (state `armed`) | `SkipRenderForNextTick()` only, as BallrainIO does in this tick (its `m_Playing` is already true). A second `OnProcess` while still `armed` means the time hook did not run in the next tick: the run ends with ERROR "the time-manager PreProcess hook was not called" (the slot-5 assumption failed; MinHook is the fallback). |

S1 as built: a LOAD that is refused, a shared block that does not open, a missing LOAD after 30 s and a failed menu
check (B4, M1) all leave the mod in a `refused` state, with no script edit, and `OnProcess` only watches for BYE, a
closed pipe or a gone parent, which exit the game. Every case but the missing LOAD is answered with LOADED `ok` 0 and
the reason. A shared block that does not open (or does not map, or is not a protocol 3 block) is logged at once and
answered at the LOAD, which the mod still waits for (retail-fix0; S1's first build sent no LOADED there, so the core
saw only a load timeout; the headless host, for comparison, exits with code 2 and sends no LOADED). An exception in a
start-up hook after LOAD and before LOADED is answered the same way (5.5). A parent that goes away during the LOAD
wait ends the game ("the Studio's process is gone before LOAD"), as a closed pipe does. B4 also
refuses a loaded `physics_RT.dll` whose sha256 is not the 2002 DLL's (the raw offsets are valid for it only), and
M1 also checks `M_BlackScreen`. The hooks are installed in B1 after LOAD is taken; on SR01 the time manager's
original PreProcess was in `CK2.dll` and the input manager's in `Dx5InputManager.dll` (the mod logs both).
`ms_load` in RESULT is the time from the first RUN to frame 0's time hook, `ms_run` from there to RESULT.

retail-fix-b1 as built: the mute comes right after the pipe connects, before the LOAD wait, so a game that refuses its
LOAD (and still reaches its menu) is muted too. The listener gain turned out to be the game's Windows audio session
volume (measured: 1.0 to 0.0 about 1 s after the start, the session's own meter at up to 1.7 meanwhile), and the game
puts it back to 1.0 as it closes; 5.5 says what the exit does about that.

### 5.2 Every frame `i`

| # | Where | What |
|---|---|---|
| F1 | time-manager PreProcess hook, **before** calling the original | Restore the x87 word and MXCSR if the previous frame was drawn and changed them (S6). Set the limit option again if it is no longer `CK_FRAMERATE_FREE`. **If `armed`:** take the baseline (5.3, step 0): the Wait Message output states and `read_messages()` into `pending`; state := `playing`, `i := 0`; nothing is applied and no record is finished. **If `playing` and `i >= 1`:** finish record `i - 1` (5.3, steps 1 to 6), publish it (`trace_count = i`) with its events (`event_bytes`). Then the stop rules on frame `i - 1`: its events hold LevelFinish and `STOP_AT_FINISH` -> tail (5.4); GameOver and `STOP_AT_GAMEOVER` -> end; `end_frame` reached -> end; cancel or BYE -> end. "End" means RESULT, DONE, then `ended` (5.5). **If `tail`:** 5.4. |
| F2 | time-manager PreProcess hook, after the original | `playing`: read input frame `i` under the page seqlock (`shared_block::read`, as the host: generation even and unchanged) into a local copy `cur`; set `frames_consumed = i + 1`. If frame `i` is not written yet: with `WAIT_FOR_INPUT`, wait here (cancel, BYE, the parent, the 100 ms message peek of a paced run); without it, end with `BTS_END_INPUT`. Then `CKTimeManager::SetLastDeltaTime(cur.delta_ms)` (TASSupport `OnPreProcessTime`). Mark "time ran in this tick"; a second time hook in one tick without an input hook between ends the run with ERROR "time twice". |
| F3 | input-manager PreProcess hook, after the original | `playing`: zero all 256 entries of the original keyboard state buffer and write `cur.keys` (the copy taken at F2, never a second read of the block, so a `write_ahead` landing between F2 and F3 cannot pair one frame's delta with another's keys) as raw 0/1 into the six bound codes and `CKKEY_Q`, `CKKEY_ESCAPE`, `CKKEY_RETURN` (BallrainIO `SetKeyboardState`; legacy bits of `bts_input_frame`). If F2 did not run first in this tick, end with ERROR "input before time" (BallrainIO logs this case). Count `key_blocked_frames` when the shell reports a keyboard block. |
| F4 | behaviour graph, physics (moved into `ModManager::PostProcess` by BML+), BML timers | The game itself. If BML's `OnLevelFinish` fires while `playing`, the mod sets the six bound keys, Q and Esc to `KS_IDLE` in the buffer (BallrainIO `ResetKeyboardState`; Enter untouched) and does nothing else. |
| F5 | `OnProcess` (`ModManager::PostProcess`, after the physics PostProcess and the timers), only in a tick where F2 and F3 ran; an `OnProcess` while `playing` or `tail` in a tick where F2 or F3 did not run ends the run with ERROR naming the hook that was not called | Fill record `i`'s state fields (5.3), keeping `points` for F1. Keep `d_i = GetLastDeltaTime()` for the SR step at F1; if it is not bitwise `cur.delta_ms`, count a `delta_mismatches` (reported, never ignored). Count `key_blocked_frames` again. **If `i == 0`:** read `next_movement_check` and `IVP_RAND_SEED` (offsets as `phys2002.cpp` `reset_clock` writes them), then reset the physics clock (TASSupport form, section 2). Its effect equals BallrainIO's 1-tick timer, which ran in the same `ModManager::PostProcess` before `OnProcess` (fact 6): nothing in between reads or steps the IVP clock. The order inside this tick only makes record 0 carry the pre-reset clock, as the host's record 0 does (`Host::play` resets before tick 1). Then the render decision: draw only if a view block exists and `target == i` (the FPU words are saved, the frame renders, `capture.cpp` publishes it into a slot); otherwise `SkipRenderForNextTick()`. Set `engine_frame = i` in the view block. `i := i + 1`. |

S6 as built (`mod/src/player.cpp`, `capture.cpp`, `fpu.cpp`, `picture.hpp`; the code wins):
- **F1** begins, before anything else (the record, the SR sum, the state checks), with the FPU words of a drawn
  frame put back (`fpu_restore`), counted in `fpu_restores`. Only the x87 control word is loaded, and of MXCSR only
  its control bits (DAZ, the masks, rounding, FZ): its six sticky exception flags change with any code and steer
  nothing. A drawn frame whose post-sprite callback never came is reported then (the block's `failed`, "the game did
  not draw frame n") and its frame stored.
- **F5, the render decision:** draw when the view block's `target` is `i` (or, with the diagnosis option
  `draw_every=N`, when `i % N == 0`): read the words, remember the frame, count `frames_drawn`, and do not skip the
  render. Every other frame skips it and stores `engine_frame = i` at once. For a drawn frame `engine_frame` is stored
  **after** its picture is published, in the post-sprite callback, not at F5 as the table says: the core reads the
  frame first and must never see the frame without its picture (the render engine's order, `studio_view.cpp`).
- **The picture** (2, "Picture"): the post-sprite callback (`CKRenderContext::AddPostSpriteRenderCallBack`,
  registered at M1 only when a view block was given, removed at `OnUnload`) reads the back buffer with
  `DumpToMemory` (its format asked once), converts it to RGBA8 (alpha 255, row 0 at the top) from the pixel masks
  (16, 24 or 32 bits) and scales it into the block's size with a box filter, the source's shape kept and centred with
  black bars (`Letterbox`), then publishes it into the next slot under the slot's seqlock. The read-back buffer is
  allocated once at M1 with `VirtualAlloc` (the Player's size, 4 bytes a pixel, outside the game's heap) and the scale
  plan lives in fixed arrays, so a drawn frame allocates nothing. A block that does not open or does not fit its
  mapping is answered at LOAD with LOADED `ok` 0. Without a block nothing of this exists: no mapping, callback,
  buffer, FPU read or message peek, so a batch run is the S5 run.
- **The waits.** After a paced run (`WAIT_FOR_INPUT`) the ended and stopped waits (5.5) also peek messages every
  100 ms, as the paced input wait does: the Studio may hold an ended game for as long as the user looks at its last
  frame. M1's wait (no run yet) and every wait of a batch run still never peek.

### 5.3 Record fields, events and SR (port of the host)

The host's order per frame k is: tick k, `after_tick` (apply the codes read after tick k - 1, the Wait Message
transitions of tick k, `BALL_CHANGE`, SR), `fill(k)` (which also moves `points_before_` and `extra_gain_`),
`read_messages` (codes for frame k + 1) (`studio_host.cpp` `Host::play`, `after_tick`, `fill`). Before frame 0 it
takes the Wait Message states in `find_blocks` and calls `read_messages` ("delivered during the hidden ticks: events
of frame 0"). The mod reproduces this order, split between F5 of frame k and F1 of frame k + 1:

- **At F5 of frame k** (state fields, `Host::fill` verbatim except where noted):
  - `frame`, `delta_ms`, `keys` (from `cur`), `game_time_ms` (double sum);
  - ball = `CurrentLevel[0][1]`; `BTS_TF_BALL`, `ball_type`, `ball_matrix`;
  - `sector` = `IngameParameter[0][1]`; `points`, `lives`, `life_bonus` = `Energy[0][0]`, `[0][1]`, `[0][5]` (read
    only; the bookkeeping waits for F1);
  - camera fields: `InGameCam` position, the direction to its target, the `Cam_OrientRef` yaw;
  - IVP fields from `ivp2002_read` (S5): `ivp_time`, `psi_count` and `psis_this_frame` as `Host::fill` derives them,
    ball core position and quaternion, speed, rot_speed, friction contacts with partner kind, pressure and gap.
  - Contact normal and point stay zero until the observers come (S5b).
  - S1 fills only what the 11.2 gate reads: frame, delta, keys, game time, SR, flags, ball type and matrix, energy,
    sector.
- **At F1 of frame k + 1** (`Host::after_tick`, then the rest of `fill`, then `read_messages`):
  0. (frame 0 only, at F1 of frame 0, state `armed`) the baseline: the Wait Message output states and
     `read_messages()` into `pending`. These codes are frame 0's events and are applied at F1 of frame 1, step 1.
  1. apply the codes in `pending` (`Host::apply`);
  2. apply the Wait Message transitions since the previous sample (output active, then not: consumed in tick k);
  3. `BALL_CHANGE` from the `ActiveBall` local;
  4. if the SR timer runs, `sr += (double) d_k`;
  5. the points bookkeeping of `fill` with record k's `points` from F5: `extra_gain_ += points - points_before_`
     on a rise, `points_before_ = points` (after step 1, so `EXTRA_POINT` and `COUNTER_ON` see the same
     `points_before_` as in the host);
  6. record k's `sr_ms` and flags (`INGAME`, `PAUSED`, `FINISHED`, `SR_RUNNING`) from the applied events;
  7. `read_messages()` into `pending` (frame k + 1's codes).
  Event `frame` is k; tail frames continue the count.
- **Why F1 and not F5.** The host samples after `CKContext::Process` of frame k, the last point before frame k + 1.
  The earliest point the mod owns in frame k + 1 is the time-PreProcess hook before the original. At F5 the message
  manager's end-of-frame delivery may not have happened yet. **Assumption:** the time manager's PreProcess is the
  first manager PreProcess of a tick, or no manager PreProcess that runs before it changes a block's output, a "last
  frame message" or an `Energy` cell. The gate's event and SR comparison (S4) checks this.
- **S5 as built:** every field of `Host::fill` is filled at F5 except `ball_name` and a contact's `other` (no level
  blob: `0xFFFFFFFF`) and the contacts' normal and point (no observers: zero). As in the host, the clock, the PSI
  counts and the camera (`BTS_TF_CAMERA`) are filled with or without a ball, and the IVP core and contacts
  (`BTS_TF_IVP`, `BTS_TF_AIRBORNE` when the ball has no contact) when the ball's physics object is found.
  `psis_this_frame` counts from the clock read at frame 0's time hook (step 0, before the original), the host's read
  at the end of its load; after frame 0's reset it counts from 0 and `psi_count` runs (the host's `clock_reset_`).
  `followers` is counted at F5 too.
- **LevelFinish:** `finish_frame` = n of the frame whose events include Level_Finish (the host's `finish_index_`).
  Unlike BallrainIO, the mod **does** write that frame's record, as protocol 3 requires
  (`trace_count == frames_played == finish_frame`). The references have no ball line for that frame (BallrainIO's
  `Stop` clears `m_Playing` inside it, so its `OnProcess` writes nothing), so that record is never compared.

### 5.4 SR tail (after a LevelFinish frame with `STOP_AT_FINISH`)

As BallrainIO's `Phase::Tail` (`Agent.cpp` `AgentPreTime`, `AgentPreInput`, `AgentProcess`) and the host's `run`
loop (`studio_host.cpp`: `while (host.sr_running() && tail_frames < sr_tail)`):

- At the F1 that found LevelFinish in frame f's events: `sr_at_finish = sr` (after f's events and f's delta). If the
  SR timer no longer runs, end now with 0 tail frames. Otherwise state := `tail`.
- In each tail tick:
  - F2 sets `SetLastDeltaTime(delta_f)`, the LevelFinish frame's own delta (BallrainIO `m_LastDelta`, the host's
    `last_delta_`), and consumes no input.
  - F3 zeroes the buffer (no keys).
  - F5 skips render, writes no record, keeps `d`.
  - The next F1 applies that tick's events (steps 1 to 4, 7) and counts the tail frame. If the timer stopped
    (Counter inactive) or the count reached `sr_tail_max`, the tail ends.
- At the end: read the HS values (S5: plain reads, no wait; `docs/retail.md` gives the time from the last record to
  DONE), send RESULT and DONE (`BTS_END_FINISH`), state := `ended`. All 32 finished
  references end after 3 tail frames (`meta.json` `sr_tail_frames`).

### 5.5 Ended state, failures, exit

- **Ended:** every later time-PreProcess hook blocks as M1 does: the pipe for BYE or RUN (DONE ERROR) and the parent.
  The game stays frozen on its last frame, and the view block keeps the last picture. S1: this wait never peeks
  messages, in a paced run either (only the missing-input wait of F2 peeks every 100 ms, section 2 "Waits"); so a
  paced session held in the ended state does not pump messages for as long as it is held, which blocks other
  programs' broadcast `SendMessage` (for S6).
- **`OnPreResetLevel` / `OnPreExitLevel` while playing:** end with ERROR "the level was reset/exited". Nothing in a
  record should cause either.
- **Pipe closed or parent gone:** `ExitGame()`; if the process still runs 2 s later, `TerminateProcess` on its own
  handle (never another process).
- **Every exit of a muted game** (retail-fix-b1): before `ExitGame()` the mod stops every playing `CKWaveSound`,
  calls the sound manager's `OnCKPause` (the copies it plays of a sound belong to no `CKWaveSound`) and waits 250 ms;
  each frame the game runs before it closes does the stop and the pause again. Without it the game's sounds played on
  at volume 0 until the game, closing, put its session volume back to 1.0: a short burst at every exit (the
  independent check: 8 of 8 games, device meter 0.013 to 0.17). Measured in docs/retail.md, "The exit sound".
- **Unhandled C++ exception in a hook:** caught at the hook boundary, reported as DONE ERROR with the text.
  retail-fix0: every BML callback the mod acts in (`OnLoad`, `OnLoadScript`, `OnLoadObject`, `OnPostStartMenu`, the
  autoload timer, `OnPreLoadLevel`, `OnLevelFinish`, `OnPreResetLevel`, `OnPreExitLevel`, `OnProcess`'s run part)
  and both PreProcess hooks are wrapped. Not wrapped: `OnUnload` (it only removes the hooks) and `OnProcess`'s focus,
  refused and exiting branches (an exception there reaches BML+). In `armed`, `playing` or `tail` the exception ends
  the run (DONE ERROR). After a LOAD was taken and before LOADED went out it becomes LOADED `ok` 0 with the text (a
  block lookup that throws in `OnPostStartMenu` can no longer let the autoload send `ok` 1). Anywhere else (before
  LOAD; in `started`, between the first RUN and `OnPreLoadLevel`; in the ended states) it is only logged; in
  `started` the core then waits for frame 0 until its own timeout. **Assumption:** CK and BML calls report failures
  by return value, not by C++ exceptions, so these paths are left for allocation failures; a structured exception
  (an access violation) is not caught (`/EHsc`).
- **Messages during a run (for S2):** between frames and in the missing-input wait the mod reads the pipe only for
  CANCEL and BYE (`stop_requested`, as the host's run loop). Any other message, a RUN sent before the run's DONE for
  one, is dropped, never queued, as in the host's run loop (`studio_host.cpp` `run_ipc`, its `stop`); the mod also
  logs it ("message N during a run ignored"), the host does not. The core sends the next RUN only after DONE.

## 6. The core: launching, watching and stopping Player.exe

- **`os::spawn`** gains an options form, `SpawnOptions{cwd, env_add, show}`. For Player.exe:
  - `CreateProcessW` of `<copy>/Bin/Player.exe` with no arguments;
  - working directory `<copy>/Bin` (Ballrain's rule: started elsewhere the player shows "Failed to initialize
    player!");
  - the parent environment plus the `BTS_RETAIL_*` variables, as a `CREATE_UNICODE_ENVIRONMENT` block;
  - `CREATE_NEW_PROCESS_GROUP`, `bInheritHandles` FALSE and no `STARTF_USESTDHANDLES` (the pipe and the block are
    opened by name; the game writes no console output, and its log comes as LOG messages). The engines' launch keeps
    its log-handle inheritance and `CREATE_NO_WINDOW` unchanged;
  - `STARTF_USESHOWWINDOW` with `SW_HIDE`, so the game's first ShowWindow is a hide (Ballrain `instances.py`
    `launch_direct`); `BTS_RETAIL_VISIBLE` uses `SW_SHOWNORMAL` for diagnosis.
  The process is put in a job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, so it cannot outlive the Studio. The
  mod's parent watch is the second guard.
- **Preflight** (`retail.cpp`, nothing killed):
  1. `Bin/Player.exe` exists.
  2. No process whose image is this copy's `Player.exe` runs (Toolhelp snapshot plus
     `QueryFullProcessImageNameW`; read only; matched by this copy's full path, so Ballrain's games in other copies
     are not touched). If one does, refuse with its PID and leave it alone.
  3. The mod is installed and is the resolved build. Otherwise refuse and point to `retail install`.
- **`EngineSpec`** gains `launch` (`host` | `retail`), `cwd`, `env`, `hidden`. `Engine::run_engine` builds the
  host's command line only for `host`.
  - The HELLO check accepts `BTS_ENGINE_RETAIL` and checks `physics_sha256` against `kPhys2002Sha256` when the
    backend flag is PHYS2002 or RETAIL.
  - Messages 0x0200..0x02FF go into a new `EngineOutput::extra` list instead of "unknown engine message".
  - LOAD is unchanged; the retail `LoadKey` makes it retail-valid (4.3).
- **Timeouts:** `load_timeout_ms` 120 s covers launch, menu and LOADED (Ballrain: start-up about 1.5 s; the
  tas-v1 runs needed 4.1 to 6.1 s to start). A batch run keeps the 20 s stall rule. A paced run uses the view's hang
  rule as fixed in `43bf37e`: the stall clock runs only while frames are owed (released beyond `engine_frame + 1`),
  resets when the engine moves or owes nothing, and a poll adds at most 1 s to it. A paused playhead is never a hang.
- **Stop:** after LOADED, BYE, then the 3 s wait, then `TerminateProcess` on the handle; before LOADED, the handle is
  killed at once (`Engine::work`). Because one Player.exe runs per copy, the retail module launches the next process
  on a copy only after the previous one's handle has signalled exit.
- **Crash or dialog:** a hidden process can sit in a modal error dialog. The stall or load timeout ends it.
  - The failure text names the mod's last LOG line, `ModLoader/ModLoader.log` in the copy, the dump
    `Bin/crash-<pid>.dmp` of the failed PID if one appeared (**assumption**: the writer is BallancePlayer; BML+
    0.3.14's sources contain neither `crash-` nor `MiniDumpWriteDump`), and the `--visible` option.
  - The d3d8 crash at start caused by an overlay hook (BallanceMMO note: RTSS) shows as an exit before HELLO. The
    message says so.
- **Focus:** `SW_HIDE` alone does not stop the game taking the foreground (Ballrain `instances.py`: `SetFocus` after
  `ShowWindow`, the splash). Ballrain starts hidden games through a no-focus launcher by default (`launch_direct`
  calls `launch_nofocus` when built: the game created suspended, a DLL with a thread `WH_CBT` hook loaded first).
  The first steps rely on the mod's hand-back from `OnLoad` and every 100 ms (`focus.cpp`). S6a measures the time a
  relaunch holds the foreground. If it takes keystrokes from the Studio, the options are, in order: a thread
  `WH_CBT` hook installed by the mod at `OnLoad` (covers activations after the mod loads, no extra binary); the
  Studio's `LockSetForegroundWindow` around a launch (**assumption**: it blocks the new process's
  `SetForegroundWindow`; untested); a suspended start with an injected hook DLL as Ballrain's (another binary to
  build and ship).
- **Sound:** the mod mutes through the CK sound manager (5.1). The OS-level per-process mute (Ballrain `audio.py`)
  is not used: Windows remembers that setting per executable path, so it would persist on the user's own copy.
  retail-fix-b1: the listener gain is itself the game's session volume, which the game sets back to 1.0 as it closes
  (not persisted: every game's session starts at 1.0); the exit therefore silences the game first (5.5).

S2 as built:
- `os::spawn(exe, args, SpawnOptions)` with `SpawnOptions{cwd, env, hidden}`: `env` replaces variables of the same
  name (case ignored; the block sorted that way) and an empty value removes one, so the core passes
  `BTS_RETAIL_VIEW_SHM` empty for a batch run (a stale value in the Studio's own environment is not inherited). The
  child is created suspended, assigned to its job, then resumed; the job handle is owned by the `Process` (closing it
  ends the child). `os::processes_of(exe)` (Toolhelp plus `QueryFullProcessImageNameW`, compared with
  `fs::equivalent`), `os::file_version` (`GetFileVersionInfoW`; the core links `version`) and `os::current_pid` are
  new. POSIX: the spawn form throws `BTS_E_UNSUPPORTED`, the others return nothing.
- `EngineSpec` gains `launch` (`Launch::host` | `Launch::retail`), `cwd`, `env`, `hidden`. The worker adds
  `BTS_RETAIL_PIPE` and `BTS_RETAIL_SHM` itself (only it knows the names). The backend flag is `BTS_ENGINE_RETAIL`;
  the HELLO hash check runs for PHYS2002 or RETAIL. Texts: the subject is "the game" instead of "engine", no
  `(engine log: ...)` suffix and no "no game root was given" for retail, and LOADED `ok` 0 reads "the mod BTStudioIO
  refused the run: <reason>". `EngineOutput::extra` holds the retail messages in order; `Engine::pid()` is new.
- Preflight: also refuses a conflicting mod (Q5's default) and `FullScreen` other than 0 in `Bin/Player.ini`, before
  the start. The installed mod is "the resolved build" when it is byte-equal (sha256) to the resolved file.
- The core's reads never block on the pipe: `Engine::pump` peeks (`PeekNamedPipe`) and reads only what is there, and
  writes are overlapped on the server end, so no read is pending while it writes.
- Focus, measured once (SR01, `docs/retail.md`): no visible window, but a (hidden) window of the game held the
  foreground in 8 of 81 samples taken about every 50 ms from the start to DONE. The hand-back from `OnLoad` and every
  100 ms does not prevent it; the options above are open.
- S5, the DONE rule below: the SR tail is at most `sr_tail_max` ticks with no wait, and the HS readout is plain
  reads; the mod logs the time from its last record to DONE, and the gate reads it from the copy's `ModLoader.log`
  (the numbers are in `docs/retail.md`).
- Review of S2: the stall rule above was narrower in the code than here. The clock ran only while records were owed,
  so a batch run whose every input frame had its record and whose game then hung or sat in a dialog (the SR tail, the
  end of input, the RESULT reads) was never ended. Now a run without `WAIT_FOR_INPUT` owes its DONE until it comes
  (`Engine::run_engine`), as the "Crash or dialog" rule says. So the mod must send DONE within the stall timeout of
  its last record or event: the SR tail writes no record, and the HS readout (S5) and RESULT must fit there too. A
  failed retail run's scratch folder is removed (it is empty: the game writes nothing there).
- Review of S2, focus timed: two more SR01 runs put the game in front in one stretch each, 1075 to 1571 ms and 890
  to 1325 ms after the start, while the mod's own clock (started in `OnLoad`) places its start at about 1344 and
  1102 ms (the core's LOADED time minus the mod's `ms_to_loaded`). So the steal begins 0.2 to 0.27 s before the mod
  is loaded: the first option above, a hook installed by the mod, cannot cover that part. What is left is a
  Studio-side measure around the launch or the no-focus launcher. `LockSetForegroundWindow` works only for the
  foreground process (a CLI in a terminal is not one), so it cannot be tested from the test runner. To be settled
  before S4's starts.
- S4: not settled; the gate's 111 starts (and 14 more in its arms) were made with it. Every start held the
  foreground for 7 to 11 samples at 50 ms (882 of 14 967 samples in the gate), and no window of the game was ever
  visible. The machine's foreground lock timeout is not 0 (`SPI_GETFOREGROUNDLOCKTIMEOUT` reads 2147483647), so the
  foreground lock is in force and the steal is not explained by that setting. Still open, with the options above, before S6 relaunches the game while a
  user types.
- The independent check `retail-verify0`: in 15 gate starts the game held the foreground in 7 to 8 samples (about
  0.35 to 0.4 s) in 4 and in 0 samples in the other 11; in its other starts 6 to 8 samples each. No window was
  visible. So the steal does not happen at every start; what decides it is not known. Still open before S6.

Focus, as built (step retail-focus; the measurements are in `docs/retail.md`, "The focus guard"). Where this
corrects the text above, the code wins:
- **The cause.** The window is the game's main window (class `Ballance`, hidden, main thread). At about 0.8 s the
  game calls `SetFocus` on it, and about 0.5 s later it activates it again. The splash named above does not appear.
  The game makes the request at every start. Windows grants it when the game's process may set the foreground, and
  that depends on the process chain that started the game: in the measured series, the first starts within about
  30 s of the launcher's own start stole, and none after. That is what decided the earlier mixed series.
- **The options above.**
  - A hook installed by the mod comes too late (as measured in S2).
  - A thread `WH_CBT` hook set by the 64-bit core on the 32-bit game's thread is accepted by Windows but never
    called.
  - The Studio's `LockSetForegroundWindow` cannot be relied on, because the launcher is often not the foreground
    process.
  - A hook inside the game that only refuses `HCBT_ACTIVATE` is not enough. Windows moves the foreground before it
    asks the hook, so the foreground is left empty and the user's window still loses the keyboard. This corrects
    the reading of Ballrain's launcher as "never takes the foreground".
  - A separate desktop is a dead end: Ballrain recorded that Direct3D finds no HAL device off the input desktop.
- **The measure: the focus guard**, two x86 files built by `build_mod.py` beside the mod (`mod/nofocus/`):
  `BTStudioIO_start.exe` and `BTStudioIO_nofocus.dll`. `os::spawn` (`SpawnOptions::focus_start`, `focus_hook`, set
  by `retail.cpp` for a hidden start of a 32-bit `Player.exe`) creates the game suspended in its job, then:
  - It runs the helper. The helper checks that the DLL maps as a 32-bit image and queues `LoadLibraryW` of it as an
    APC on the game's main thread.
  - It resumes the game and waits up to 10 s for the event (`BTS_RETAIL_NOFOCUS_EVENT`) that the DLL sets.
  - On the main thread, before `WinMain`, the DLL calls `LockSetForegroundWindow(LSFW_LOCK)`, so the game's own
    focus calls cannot move the foreground. It then sets a thread `WH_CBT` hook (hmod NULL) that refuses
    `HCBT_ACTIVATE`.
  - A helper failure ends the game before it ran. A missing event ends it after 10 s.
  - Without the guard beside the mod, a hidden start is refused before anything starts.
  - `--visible` uses no guard.
  - The mod's hand-back stays, and has nothing left to do.
  - Nothing of the guard is installed into the copy.
- **Cost.**
  - One helper process at each start.
  - The foreground lock lasts as long as the game. Meanwhile other programs cannot bring themselves to the front,
    but the user's Alt key or click still can (Windows' rule, not measured here).
  - A new mod build id (the hash covers `mod/nofocus`). The mod's own code is unchanged, and its records are
    byte-equal to S4's.
- **Not covered:**
  - The Studio as the foreground process at the launch (not run: it would take the maintainer's foreground).
  - BML+ 0.3.12's copy (needs a guard build).
  - The guard on the fake player (it is 64-bit).

## 7. The core `retail` module and C API

New files: `core/src/retail.hpp/.cpp` (handle, launcher, pacing) and `core/src/retail_verify.cpp` (the pure verify).
Shared files touched: `btstudio.h` (one new section), `api.cpp` (wrappers), `engine.hpp/.cpp` (`EngineSpec`, HELLO
check, `extra`), `os.hpp`, `os_win.cpp`, `os_posix.cpp` (spawn options; POSIX returns `BTS_E_UNSUPPORTED` for hidden
or env launches it does not need), `setup.cpp`/`.hpp` (kind 3), `settings.cpp` (keys), `core/CMakeLists.txt` (the
two new sources). `view.*`, `api.cpp` and `btstudio.h` were changed by `43bf37e`; edits cite symbols, not lines.

S0: `bts_status` has no `BTS_E_UNSUPPORTED` today (its last code is `BTS_E_TIMEOUT` = -12). S2 adds it as
`BTS_E_UNSUPPORTED = -13`, with its name in `bts_status_name`, before anything below returns it.

```c
/* Retail (design 11, docs/retail.md). Windows only; elsewhere every call returns BTS_E_UNSUPPORTED. */
enum { BTS_ENGINE_KIND_RETAIL = 3 };      /* bts_engine_resolve: the mod file; bts_game_check: a retail copy */

typedef struct bts_retail_copy_info {     /* bts_retail_copy_check */
    uint32_t struct_size;
    int32_t ok;                           /* every required item OK and the mod installed as resolved */
    const char* player_version;           /* Bin/Player.exe FileVersion */
    const char* bml_version;              /* BuildingBlocks/BMLPlus.dll FileVersion */
    int32_t bml_supported;                /* 1: a version this mod build supports (its SDK's) */
    int32_t mod_state;                    /* 0 missing, 1 the resolved build, 2 another build */
    const char* other_mods;               /* other .bmodp files, one per line */
    const char* conflicts;                /* BallrainIO, TASSupport, BallanceTAS .bmodp: play is refused while present */
    int32_t width, height, fullscreen, skip_opening;   /* Bin/Player.ini */
    int64_t running_pid;                  /* a Player.exe of this copy, else 0 */
} bts_retail_copy_info;
BTS_API bts_status bts_retail_copy_check(const char* copy, const bts_game_item** items, int32_t* count,
                                         bts_retail_copy_info* info);
BTS_API bts_status bts_retail_install_plan(const char* copy, const char* mod_path, const char** text); /* no change */
BTS_API bts_status bts_retail_install(const char* copy, const char* mod_path);   /* only ModLoader/Mods/BTStudioIO.bmodp */
BTS_API bts_status bts_retail_uninstall(const char* copy);                       /* removes only that file */

typedef struct bts_retail bts_retail;
enum bts_retail_flags { BTS_RETAIL_VISIBLE = 1u << 0, BTS_RETAIL_KEEP_FOCUS = 1u << 1, BTS_RETAIL_SOUND = 1u << 2 };
typedef struct bts_retail_options {
    uint32_t struct_size;
    const char* copy;                     /* NULL = setting retail.copy */
    const char* mod_path;                 /* NULL = the engine rule for kind 3 */
    const char* scratch_dir;
    int32_t width, height;                /* pictures, 4:3; 0 = no view block (batch) */
    int32_t load_timeout_ms, stall_timeout_ms, hang_timeout_ms;   /* 0 = defaults (120 s, 20 s, 60 s) */
    int32_t run_delay_ms;                 /* test only: delay of the first RUN after LOADED (S4's delayed-RUN arm) */
    uint32_t flags;                       /* bts_retail_flags */
} bts_retail_options;
BTS_API bts_status bts_retail_open(const bts_retail_options* options, bts_retail** out);
BTS_API void bts_retail_close(bts_retail* retail);

enum bts_retail_target_flags {
    BTS_RETAIL_FOLLOW = 1u << 0,          /* playback: the target moves with the playhead */
    BTS_RETAIL_TO_END = 1u << 1           /* batch: release the whole record, no pacing, no pictures, to LevelFinish */
};
BTS_API bts_status bts_retail_set_target(bts_retail* retail, bts_project* project, bts_record_id record, int64_t frame,
                                         uint32_t flags);
enum bts_retail_state { BTS_RETAIL_IDLE, BTS_RETAIL_LAUNCHING, BTS_RETAIL_MENU, BTS_RETAIL_FAST_FORWARD,
                        BTS_RETAIL_PLAYING, BTS_RETAIL_ENDED, BTS_RETAIL_FAILED };
typedef struct bts_retail_status {
    uint32_t struct_size;
    int32_t state, progress;              /* progress: per mille of a fast-forward */
    int64_t target, engine_frame, fast_forward_to;
    const char* message;                  /* FAILED: why */
    const char* engine_build;             /* HELLO build */
    int32_t launches;                     /* processes started for this record so far */
    double last_launch_ms, last_fast_forward_fps;
    int64_t prefix_difference;            /* a relaunch's prefix differed from the previous retail run here, -1 */
    int64_t headless_difference;          /* first frame where the ball differs from the session's trace, -1 */
    const char* headless_field;
    /* picture as bts_view_status: rgba, width, height, stride, flags (EXACT | OLD), frame, serial */
    const uint8_t* rgba; int32_t width, height, stride; uint32_t flags; int64_t frame; uint64_t serial;
} bts_retail_status;
BTS_API bts_status bts_retail_poll(bts_retail* retail, bts_session* headless, bts_retail_status* out);
BTS_API bts_status bts_retail_wait(bts_retail* retail, int32_t timeout_ms);
BTS_API bts_status bts_retail_trace(bts_retail* retail, const bts_trace** out);   /* owned by the handle */
typedef struct bts_retail_run_result {
    uint32_t struct_size;
    int32_t end_reason; int64_t frames, finish_frame; double sr_ms, sr_at_finish; int32_t sr_tail_frames;
    int32_t points, lives, life_bonus, level_bonus, followers, hs, bml_hs; uint64_t trace_hash;
    uint32_t delta_mismatches, fpu_restores, key_blocked_frames, movement_check_0, rand_seed_0, menu_wait_ms;
    double ms_to_hello, ms_to_loaded, ms_run, frames_per_second;
    const char* error;
} bts_retail_run_result;
BTS_API bts_status bts_retail_result(bts_retail* retail, bts_retail_run_result* out);  /* NOT_READY until DONE */

typedef struct bts_retail_verify {        /* pure: retail trace against a headless trace of the same record */
    uint32_t struct_size;
    int64_t frames_compared;
    int64_t first_ball_difference;       /* n of the first frame whose BALL flag or ball_matrix differs, -1 */
    double max_position_error;           /* over the compared frames, world units */
    int32_t finish_equal, sr_equal, hash_equal;
    int64_t first_other_difference;      /* the next field group (sector, points, lives, ball_type, ivp pose) */
    const char* other_field;
} bts_retail_verify;
BTS_API bts_status bts_retail_verify_traces(const bts_trace* retail, const bts_trace* headless, bts_retail_verify* out);
```

S2 declares the whole section and writes every `api.cpp` wrapper. `bts_retail_verify_traces` is a stub returning
`BTS_E_UNSUPPORTED` in `retail_verify.cpp` until S8a. S8a: built (8.3 "S8a as built"); the comments of the struct's
fields in `btstudio.h` say n for both differences and name the secondary fields.

S2 as built (`core/include/btstudio/btstudio.h`, section "Retail"; the code wins):
- `bts_retail_result(...)` is `bts_retail_get_result(...)`: the design's name is the wire struct's
  (`proto/bts_retail.h`), and C has one namespace for both.
- `bts_retail_copy_check(copy, mod_path, items, count, info)` takes the mod to compare with; `info` may be NULL and
  gains `mod_build`. `bts_retail_status` gains a `reserved` int after `launches`; `bts_retail_run_result` gains
  `ms_load` and a `reserved` int; `bts_retail_verify` puts the three `*_equal` ints first. The copy and install calls
  read without Windows; the others return `BTS_E_UNSUPPORTED` there.
- `bts_game_item_state` gains `BTS_GAME_ITEM_BAD` (3) for the kind-3 items that are present but not usable (full
  screen, Overclock, another mod build, an unsupported BML+, a conflicting mod) and for warnings (not 4:3,
  `SkipOpening=0`, with `required` 0). The item ids are listed in `docs/core.md` "Retail". A missing `BML.cfg` is OK
  (BML+ 0.3.14's default is `Overclock` off, `GameplayTweaks::InitConfig`).
- `set_target`: `BTS_RETAIL_FOLLOW` returns `BTS_E_UNSUPPORTED` until S6; without `TO_END` it is `BTS_E_ARG`. A
  record above `kRetailMaxFrames` (131 072, section 14) or empty is `BTS_E_RANGE`, one without a level 1..13
  `BTS_E_ARG`; a preflight refusal is returned at once (`BTS_E_BUSY` copy in use, `BTS_E_NOT_READY` mod or copy not
  ready, `BTS_E_NOT_FOUND` no `Player.exe`) and is also the FAILED state's message. The same record, version and
  retail key again do nothing; another waits for the previous process to end, then starts.
- States as built: LAUNCHING to LOADED, MENU from LOADED to the first record, FAST_FORWARD while records come (batch),
  ENDED, FAILED. `bts_retail_poll`'s headless session is not read yet (S8a).
- Review of S2: `bts_retail_open` refuses a picture size other than 0 x 0 with `BTS_E_UNSUPPORTED` until S6 (one that
  is not 4:3 stays `BTS_E_ARG`); before, it was accepted and not used. The core's checks of what the mod sends (its
  protocol version, a message too short or too long, a DONE for another run, counters past the block) read, in the
  retail failure text, as faults of the mod in the game copy with "install the mod that came with this Studio" as the
  remedy, not in the engine's wording.

Behaviour of `set_target`, following `bts_view::set_target`:
- **Another record, or a level, legacy-edit or tail change:** retire the process and launch a new one.
- **The record's frames changed** (a new version): find the first changed frame `k` (`first_difference`).
  - If `k >= released` (input not yet written), or `k > frames_consumed` before and after the write, use
    `Engine::write_ahead`. The edit applies live. The status says "edit applied ahead of the game at k".
  - Otherwise retire, relaunch and fast-forward to the target. The trace is truncated to `k` and marked stale from
    `k` on.
- **Target moves forward:** `release_to(target)`, drawing only at the target (fast-forward with render skipped). A
  target more than one frame behind the engine also relaunches.
- **Relaunch rules** (retail replaces the session's 30 ms debounce, which assumes a cheap process):
  - A relaunch waits until the record version and the target have been unchanged for `retail_settle_ms`
    (default 400 ms). A drag edit or a backward scrub therefore starts one Player.exe when it stops, not one per UI
    frame.
  - While waiting, the old process is not retired if the pending target still lies ahead of it on the same version.
  - A newer target or version cancels a process still launching or loading (retire, then wait for its exit, then
    launch).
  - At most one process per copy exists at any time.
  - After a relaunch the core sends RUN as soon as LOADED arrives (5.1, M1); the pacing happens inside the level
    through `WAIT_FOR_INPUT`, where the delta is injected.
- **Target already played but not drawn** (behind `engine_frame`, not in the picture cache): this is a relaunch,
  as in the view. The picture cache keeps the last 16 exact pictures by frame, as `bts_view` does, so short
  backward steps within them need none.
- **`BTS_RETAIL_TO_END`:** the whole record is released at once with `STOP_AT_FINISH | STOP_AT_GAMEOVER`, no
  `WAIT_FOR_INPUT` and no view block. This is the CLI and gate path.
- **The retail trace:** a `bts_trace` built from the run's records and events by the trace module (`trace.hpp`),
  with `engine_build` = HELLO's build and `finish_frame`, `sr_ms`, `trace_hash` from DONE.
- **Prefix check:** when a relaunch replays a prefix the previous retail run of the same version already played,
  the records are compared, as `session.cpp` `merge` does with `check_limit`. A difference is a "retail
  differs from the previous retail run at n" notice, not an error. Retail is not single-valued (section 10).
- **`poll(headless)`:** calls `bts_retail_verify_traces` against the session's trace of the same record version
  (field subset, section 8.3) and fills `headless_difference`.
- **One process per copy:** a relaunch waits for the old process's exit. A second copy (`retail.copies`, later) can
  hold a booted spare at M1, as the view keeps one. That is not in the first steps (Q10).

S6 as built (`core/src/retail.cpp`, `docs/core.md` "Paced playback"; the code wins):
- A target without `BTS_RETAIL_TO_END` is paced, with or without `BTS_RETAIL_FOLLOW`; flags 0 is a seek. A paced run
  without a picture size has no view block and draws nothing (the tests and the CLI use it). `bts_retail_open`
  accepts a 4:3 size.
- RUN gets the input up to the target only (target + 1 frames), and the target is written before every release, so
  the game never passes an undrawn target: the view's "target passed without its picture" restart is not needed.
- The engine client's stall rule is off for paced runs (`kNoStall`, as for the view's engines); the handle runs the
  view's hang rule itself, only after LOADED and never once the run is done. A hang retires the game (BYE, its handle
  after 3 s) and the state is FAILED.
- The settle time also delays the relaunch for a target past the end (the last frame's picture): a caller that only
  wanted the run's end (the CLI) has its result before that game starts. A relaunch fired while FAILED clears it.
- `message` is not only FAILED's: after an edit applied ahead it holds "edit applied ahead of the game at frame k"
  until the next edit or the next game starts (an edit that needs a new game clears it at once); a failure's reason
  is never overwritten by it (retail-fix-b0: before, the note stayed through later relaunches and the run's end).
- The prefix check reads the trace itself, not a copy of the earlier run: at a relaunch the frames the trace holds
  for this version (`valid`) are the prefix; the new game's records below it are compared with `bts_trace::differs`
  (frame 0's `ivp_time` and `psis_this_frame` set to the trace's first) and not stored, and its events below it are not
  added again. A difference at n invalidates the trace from n and the new game's frames are taken from there.
  `prefix_difference` is a frame index (as `engine_frame` and `target`), not an n.
- `bts_retail_wait` also returns when a paced target is reached: its record is in the trace (records come through
  the engine client, pictures straight from the view block) and, with pictures, its picture is there.
  retail-fix-b1: an ended run with a new game due (the settle time, then the wait for the old game's exit) is not an
  end; `wait` returned OK during that exit while `poll` said LAUNCHING.
- `last_fast_forward_fps` of a paced game is its frames to its first target over the time from its first record, on
  the core's clock; `bts_retail_run_result.frames_per_second` is the frames over the mod's `ms_run` (waits included).
- `BTS_RETAIL_DRAW_ALL` (a new flag; `bts_retail_options` keeps its layout) is gate S6c's "every frame drawn": the
  mod's diagnosis option word `draw_every=1` (no macro in `bts_retail.h`, which this step does not change, as the
  focus step's event name).
- `bts_retail_poll`'s headless session is still not read (`headless_difference` -1).

Settings keys added to `kKeys`:
- `retail.copy`: the game copy.
- `retail.mod`: an explicit mod file; empty means the bundled one.

The picture size reuses `view.size`.

`bts_game_check(copy, BTS_ENGINE_KIND_RETAIL, ...)` items, all read only. Required unless marked:
- `Bin/Player.exe`, with its version reported;
- `Bin/Player.ini` (**assumption**: the player reads the `Player.ini` beside its executable; basis: Ballrain sets the
  capture size in `Bin/Player.ini` and gets that size, `skills/highlight-video`; the root `Player.ini` of
  `runtime/game` differs from it and looks like a leftover):
  - `FullScreen=0` required (a hidden fullscreen start is not supported; **assumption**);
  - `Width`/`Height` reported; not 4:3 is a warning;
  - `SkipOpening` reported; 0 is a warning ("the intro plays on every launch"; the references ran with 1;
    **assumption**: the intro changes only the menu ticks before the autoload, not frame 0);
  - `Language` reported;
- `Bin/VxMath.dll` sha256 `bd17dddb…`;
- `BuildingBlocks/physics_RT.dll` sha256 `e72e4afc…`;
- `BuildingBlocks/BMLPlus.dll`, version reported and supported;
- `ModLoader/Configs/BML.cfg`: `Tweak` `Overclock` must be 0 (0.3.14 `GameplayTweaks.cpp` `OverclockIngame` and
  `OverclockEnergy` rewire New Ball, Deactivate Ball and the energy Delayer, which moves spawn and respawn frames);
  `FixLifeBallFreeze` and `UnlockFrameRate` reported;
- `ModLoader/Mods/BTStudioIO.bmodp`, with state;
- the conflict files, which must be absent;
- the x87soft list of game files;
- the 13 level md5s, reported only.

## 8. What the user sees

### 8.1 CLI (first deliverable)

```
btstudio retail check   [--copy DIR]                 items, versions, mod state, conflicts, running PID
btstudio retail install [--copy DIR] [--mod FILE] [--yes]
                                                      without --yes: prints the plan, changes nothing, exit 1 with
                                                      error.code "confirm"; --yes copies the mod (refused while a
                                                      Player.exe of the copy runs)
btstudio retail uninstall [--copy DIR] [--yes]
btstudio retail play <file.tas> --level N [--copy DIR] [--legacy-edit on|off] [--verify]
                     [--raw OUT] [--trace-text OUT] [--events OUT] [--visible] [--keep-focus] [--run-delay-ms N]
```

`retail play`:
- Runs `bts_retail_set_target(..., last frame, TO_END)` and waits.
- Prints: end reason, frames, `finish_frame`, `sr_ms`, `sr_at_finish`, `sr_tail_frames`, the HS fields
  (`hs` "retail, final"), `trace_hash`, `delta_mismatches`, `key_blocked_frames`, `movement_check_0` and
  `rand_seed_0` (with "cold" when they are 4 and 3560118427), `menu_wait_ms`, `engine_build`, the copy's player and
  BML+ versions, `launch_s`, `loaded_s`, `run_s`, `frames_per_second`.
- `--raw` writes the 392-byte records, `--trace-text` the SimTool line format (`n Ball_X 12 x %.9g`, n = i + 1),
  `--events` the event list as `btstudio events` prints it.
- `--verify` (S8a) also runs the record on the configured headless backend (default `phys2002`) and adds the
  `bts_retail_verify` fields.
- `--run-delay-ms` is for the delayed-RUN arm only.
- retail-fixall0: `install` is refused (and its plan says why) without BML+, with a BML+ release other than the mod
  build's, or with a conflicting mod in the copy; not when the same bytes are already installed (nothing is
  written). Uninstall is never refused for these. A copy holding a rebuild of the same sources (same id, other bytes:
  the mod is not byte-reproducible) is named so instead of with the same id twice. The `mod` object's `build_id` is
  read from the mod file whatever its source (it was set only for a bundled mod).
- Exit codes: those of `cli.md`. Code 3 is retired for `retail`. The dispatcher's special case that calls
  `cmd_retail` with an empty `Args` before parsing (`cli/commands.cpp` `run_command`) goes; `retail` parses its
  subcommand and options like the other commands.

S3 as built (`cli/commands.cpp`, `docs/cli.md` "retail"; the code wins):
- `retail check` and `retail play` also take `--mod FILE` (the copy check compares the installed mod with it).
  `retail check` exits 1 with `error.code` `not_ready` when the copy is not `ok`; `install` and `uninstall` without
  `--yes` exit 1 with `confirm` and the plan as the result. The uninstall plan is composed by the CLI from the copy
  check (the core has no plan call for it).
- `retail play` runs the copy check first and refuses a run for a required item that is missing or `bad`; a required
  item with another hash is a warning (`copy_warnings`), with `Player.ini`'s warnings and the record's own level file.
  Without this the fake player's synthetic copy (made-up 2002 DLLs) could not be played in the tests, and the mod
  checks `physics_RT.dll` itself (B4).
- Quirk options are accepted: the game takes only the legacy edit, the others set the record for `--verify`'s
  headless run.
- The times are `launch_s` (the core's clock, spawn to LOADED), `level_load_s` (`ms_load`), `run_s` (`ms_run`),
  `frames_per_second` and `wall_s`, not `launch_s, loaded_s, run_s`; `hs` and its parts are `null` while the mod
  reads none (-1), and `cold_start` is the "cold" mark.
- `--events` writes the object `btstudio events` prints (one line of JSON).
- `--verify` runs the headless record while the game plays; a difference exits 0 (`verify.equal` false).
- `btstudio check` got its retail entry here, ahead of S9's CLI part: `--copy` and `--mod`, the copy check, and with
  `--probe` a start to LOADED and BYE through the retail handle (a one-frame record whose RUN is held back by
  `run_delay_ms`), with no new core call. It never counts toward check's exit status.

### 8.2 GUI (later steps)

- **Retail menu and toolbar segment:** "Play in retail" (Game View source := retail), "Verify against headless",
  "Install the mod…".
- **Game View with source Retail:** the picture comes from `bts_retail_poll`. Badges:
  - `RETAIL`;
  - `EXACT`, or `OLD` while a newer frame is on its way;
  - `≠ HEADLESS from n` (amber) when `headless_difference` ≥ 0.
  The status line follows the mockup:
  - "Starting the game…"
  - "Loading level 6"
  - "RETAIL · frame 4 410 · fast-forwarding to 9 650"
  - "Playing"
  - "Ended at LevelFinish, SR 1:36.159 (retail, final)"
  - "Failed: …"
  No posed previews: a seek shows the last exact picture flagged `OLD` until the new one comes.
- **Settings, Retail panel** (`docs/mockups/Settings.dc.html`):
  - the copy picker;
  - badges "BTStudioIO installed", "BML+ 0.3.14", "physics_RT.dll 2002 ✓";
  - Install, Play in retail and Verify buttons;
  - the "Last verify" table (ball trajectory frames, LevelFinish, SR, HS: headless `hs` (points + lives x life bonus
    + 100 x level, `3059f30`) against retail's final `hs`, which adds 20 per follower ball);
  - the text "Edits ahead of the playhead apply live. An edit behind it relaunches the game and fast-forwards with
    rendering off."
  - "retail ignores: screen modes 5, ball order ckid, …" when the record's quirks differ from retail's values.
- **Install dialog:** lists exactly the plan text. Confirm/Cancel; nothing else is changed.
- **Setup wizard:** a Windows-only "Retail (optional)" page after the 2002 page: pick a copy, run the check, offer
  the install. Skippable.
- **`btstudio check`:** a `retail` entry (check only; `--probe` launches the game to LOADED and BYE). It does not
  count toward the exit status.
- Every user-visible string is English and Chinese, through the GUI's existing string tables.

S7 as built (`gui/app.cpp`, `gui/windows/game_view.cpp`, `gui/shell.cpp`, `gui/main.cpp`; `docs/gui.md` "Game View:
the original game"; the code wins):
- The menu is "Original game" with "Play in the original game" (the Game View's source := the original game, and the
  Game View to the front) and "Show the headless render"; the toolbar's third workspace button is "Original game" and
  does the same. "Verify against headless" (S8b) and a menu item "Install the mod…" are not there: the install dialog
  (the plan text, Install, Cancel) opens from the Game View's refusal when the copy check says the mod is missing or
  another build, beside "Choose the game copy…" (sets `retail.copy`) and, for a copy in use, "Try again".
- The `bts_retail*` belongs to `App`, which drives it from `App::poll()` (not from the window, so a hidden tab does not
  stall it); it exists only while the source is the original game, a record is current and the Game View is open.
- Badges: no RETAIL badge (the source combo says it); EXACT, OTHER FRAME (the GUI's word for `OLD`, with "frame n ·
  older" on the picture) and NO PICTURE as for the render engine, and DID NOT REPEAT for `prefix_difference`. `≠
  HEADLESS` is not built: `bts_retail_poll` does not fill `headless_difference` (docs/core.md "Not done yet").
- The status lines are the user's words, not the mockup's: "Starting the game…", "Loading level N…", "Catching up to
  frame F: at frame G (P%)", "Frame F · the game's own picture", "Playing · the game's picture of frame G", the new
  game's reason (an edit behind the game, or a step back past the kept pictures), the run's end and a "Result:" line
  (end, SR, HS only when the level was finished, the parts), "The game stopped: <reason>", and a refusal as a heading by
  the core's status followed by the core's own text.
- Screenshot mode got a rule to end on (a paced game never ends): the capture and a script's `picture` line wait until
  the game's picture of the playhead is there, or the run ended, failed or was refused, at most `--timeout`; script
  lines `source`, `edit` and `timeout` were added, and the hidden window is not activatable.
- S7's live gate "the maintainer plays SR01 in the Game View" needs a visible window and was not run by the step; it ran
  hidden screenshot runs of SR01 in the real game instead (docs/gui.md "Checks of the original game").
- After S7's review: `bts_retail_close` joins the game's exit (up to 3 s), so the App closes the handle on a thread of
  its own and opens the next one only once that has finished (the UI never waits for the game); the copy check, the
  install plan and the install run off the UI thread too. The new game's reason is named from what started it in that
  UI frame, not kept from an earlier edit. Two core changes (`core/src/retail.cpp`, `retail.hpp`):
  `bts_retail_get_result` is `BTS_E_NOT_READY` from an edit of frames the run played until the new game for it has
  ended, and the records and events the running game still sends after an edit behind it, for frames from the edit
  on, are not taken into the trace (they made the new game report a difference at the edit's frame).
- Fix 1 (after check 1 of the GUI work, which played a copy with `Overclock` on in the Game View: the game's start
  does not look at it, and the run went to GameOver with the ball differing from frame 122): the App runs the copy
  check off the UI thread before a game handle's first game and before a run to the end, and refuses a copy as
  `btstudio retail play` does (`gui/copy_gate.hpp`: a required item missing or `bad`; another hash only warns in the
  CLI and is not refused). Install is offered only where the install would be taken (the BML+ release of the mod, no
  conflicting mod); a refusal of the check has "Check again"; a failed install is said in the view. No core change.

S9 as built (`gui/setup.cpp`, `gui/setup.hpp`, `gui/windows/settings.cpp`, `tests/test_setup.cpp`; docs/gui.md
"Setting up the original game"; the code wins):
- The wizard's page is "Original game", after the 2002 page and before Check, on every platform: outside Windows it is
  one line saying that playing in the original game needs Windows (the design had a Windows-only page). It has the
  copy field (prefilled from `retail.copy`, saved at Finish), a mod file field (saved only when chosen), the copy check
  item by item and Install / Remove, each with its plan in a dialog first. It has no test start: the page of 8.2 has
  none, and the start to the main menu is `btstudio check --probe` (built in S3).
- The Settings panel is a third tab, "Original game": the copy and the mod (the settings), the same check and buttons,
  and "Play in the original game" (S7's path: the Game View's source, then the Game View to the front). Not built
  there: the badges row of the mockup (the item lines say the same), the Verify button and the "Last verify" table
  (no verify in the GUI before S8b), and the "retail ignores" line on quirks.
- The removal has no core plan call; the GUI words its plan from the copy check, as the CLI does (S3). The install
  plan is the core's text, word for word.
- The GUI makes no game copy. It says in the user's terms how to make one (copy the game folder, BallancePlayer and
  the BML+ release the mod is made for, the 2002 `physics_RT.dll` in `BuildingBlocks`, a windowed 4:3 `Player.ini` with the
  intro skipped, then Install), each step one the copy check looks for; it names no document (S9 first pointed to
  docs/retail.md "Development copies", which no package ships and which describes a repository script; check 0 of
  the GUI work found that, and fix 0 replaced it).
- Fix 0 (after check 0): Install is greyed out, with a line saying why, where the core's install would refuse (no
  BML+, not the mod's release, a conflicting mod); Install and Remove wait while a game of the Studio runs, starts or
  closes (`App::game_running`), and no game opens or gets a target while any install or removal runs
  (`App::copy_job`), since the core refuses only once `Player.exe` runs. The Game View's install dialog reads the copy
  and the mod once, for the plan and the install.
- `btstudio check`'s retail entry was already complete (S3); the CLI is unchanged.
- One App member is new: `App::game_copy` (the Settings tab's `setup::GameCopy`); `App::setup_busy` also waits for it.

S8b as built (`gui/app.cpp/.hpp`, `gui/windows/records.cpp`, `compare.cpp`, `timeline.cpp`; docs/gui.md "The original
game's trace beside the headless one"; the code wins):
- The second trace identity is `TraceRef` (record + whether it is the original game's). The game's trace is kept by
  the App as a copy (`App::game_run`), not as the handle's: the handle's trace goes with the handle, which closes on a
  record or source switch, and one game runs at a time. The copy needs a core call that keeps the run's end (finish
  frame, SR, TraceHash), which `bts_retail_verify_traces` compares and `bts_trace_create` cannot carry: S8b adds
  `bts_trace_copy` (`btstudio.h`, `api.cpp`; test "retail: a copy of the game's trace keeps its run end after the
  handle closes and verifies as the trace"). It is an addition to the API, not a fix of a fault.
- The game's trace comes from "Play to the end in the original game" (Records' context menu; a batch handle of the
  App's own, `BTS_RETAIL_TO_END`, no pictures, hidden) or from the Game View's paced game once its run ended at
  LevelFinish or GameOver. A paced run whose input ran out has no run end and is not taken. One game at a time: the
  run to the end closes the Game View's game, which waits ("Waiting: the original game plays … to the end", a line
  added to `gui/windows/game_view.cpp`, outside the step's file list) and starts again afterwards.
- Not saved in the project (this design does not ask for it); kept across a backend switch and an engine restart;
  dropped with the record, another project and exit. Stale, and not verified, once the record's version moves.
- "Verify against headless" is not a menu item or a button: the verify runs by itself whenever the game's trace is not
  stale and the record's headless trace of the same version is complete, cached until either changes, and is shown in
  Records ("Game vs headless", a click moves the playhead to the first ball difference), in Compare (a "Verify:" line
  when the pair is a record's two traces) and in the Timeline (a "game ≠ headless" tag in the event lane). Equal means
  what `retail play --verify` means: the ball, LevelFinish and the SR.
- 8.3's divergence places: the Game View badge `≠ HEADLESS` is not built (`headless_difference` is still not filled);
  the Records flag is the "Game vs headless" column; the Timeline marker reads "game ≠ headless"; Compare puts the
  game's run against the headless run (the delta curve and splits of `bts_compare`). The hints of 8.3 (prop balls
  touching, the record's quirks, a known second outcome) are not built. The known differences that are not faults are
  said in the verify's tooltip and in Compare's tooltips for a game side, from docs/retail.md; a first secondary
  difference in `points` is said as the known one-frame-late point.
- The Settings panel's "Last verify" table and Verify button (S9's open item) are not built; the verify lives in
  Records and Compare.
- Tests: the GUI's reading of the verify is `gui/verify.hpp` (no ImGui), checked by the new `tests/test_game_trace.cpp`
  (one line in `tests/CMakeLists.txt`), which also checks `bts_trace_copy` on any platform; the fake player gained
  `headless_height`, `nudge_at` and `point_late_at`.

### 8.3 When retail and headless differ

- The two runs are compared on the **ball subset**:
  - the `BTS_TF_BALL` presence and the 12 floats of `ball_matrix`, bitwise, frame by frame;
  - the LevelFinish frame;
  - the SR at LevelFinish and the final SR.
  Then, reported as secondary: `ball_type`, sector, points, lives, IVP pose and velocities.
- **Not compared** (known differences):
  - frame 0's `ivp_time` (the clock before the reset);
  - camera fields (about 7e-4, design 8.6);
  - contact normal and point (zero in retail until S5b);
  - decorations;
  - `ball_name` and partner indices;
  - anything `rand()` drives.
- S5, measured (`docs/retail.md`, "Full trace fields and HS"): with every field filled, the retail records differ
  from the headless phys2002 records (engine `bts-x86p2002-ba5ba279-4eb67969`) on the judged records only in these,
  each with its reason:
  - `ball_name` and a contact's `other`: retail sends no level blob, so both are `0xFFFFFFFF`;
  - a contact's `normal` and `point`: zero in retail, which has no contact observers (S5b);
  - record 0's `ivp_time` and `psis_this_frame`: frame 0 runs on the clock before the reset, which in retail is the
    menu's real-time physics clock (1.63 to 3.50 s at frame 0 in 160 runs; 6.54 s in the host after its boot
    ticks), so the number of PSIs in frame 0 depends on that clock's phase; a repeat of the same record differs
    there too, and nowhere else;
  - the camera's position and direction from some frame on (`camera_yaw` equal): Ballrain's known residual
    ("camera matrices to about 7e-4", design.md 8.6); the largest differences measured are in `docs/retail.md` and
    reach a few thousandths of a world unit on some records, more than that figure;
  - `points` on single frames: retail takes a 500 ms point off one frame after the host, then both agree again
    (`docs/engine.md` "Points one frame late in retail at exact multiples of 500 ms": an unconnected Test operand
    the 2002 `Logics.dll` never initialises);
  - `followers` against an engine that does not count the small balls (final4 writes 0); against one that does
    (final5 x64soft) it is equal on every frame.
  Everything else the mod fills is equal bit for bit on every frame: the IVP clock and PSI counts after frame 0, the
  IVP core, the AIRBORNE, IVP and CAMERA bits, the contact counts, kinds, pressures and gaps. The design's list above
  is therefore extended by frame 0's `psis_this_frame` and by `points`; "decorations" and "anything `rand()`
  drives" are not in the record.
- S5, verify (`core/src/retail_verify.cpp`): the secondary groups also compare, where both records have BTS_TF_IVP,
  the AIRBORNE bit, `contact_total`, `contact_count` and each stored contact's `kind`, `pressure` and `gap`
  (`other_field` `airborne`, `contact_total`, `contact_count`, `contact_kind`, `contact_pressure`, `contact_gap`);
  frame 0's `psis_this_frame` is left out like its `ivp_time`. Still not compared: the camera, the contacts' normal,
  point and partner, `ball_name` and `followers` (an older engine writes 0). The `points` difference above is
  reported, as it is one (`other_field` `points` on the records that have it).
- S8a as built (`core/src/retail_verify.cpp`): the BALL flag and the matrix are compared where both runs have a
  ball, and a frame only one run played is a ball difference (n = the shorter run's frames + 1). LevelFinish is a
  trace's `finish_frame`, else its first LEVEL_FINISH event (a standalone trace has no run end; `compare.cpp` does the
  same). The SR at LevelFinish is each run's LevelFinish record's `sr_ms`, which equals RESULT's `sr_at_finish` (SR01
  and SR11 live). The secondary groups, in the order reported: `delta_ms`, `keys`, `game_time_ms`, `ball_type`,
  `sector`, `points`, `lives`, `life_bonus`, `sr_ms`, the flags INGAME, PAUSED, FINISHED and SR_RUNNING; with
  BTS_TF_IVP on both sides `ivp_time` (frame 0's left out), `psi_count`, `psis_this_frame`, `ivp_pos`, `ivp_quat`,
  `velocity`, `angular_velocity`. Not compared besides the list above: the AIRBORNE, IVP and CAMERA flag bits (the
  mod does not fill them yet). `first_other_difference` is an n, like `first_ball_difference`. Events are not part
  of the comparison (`bts_retail_verify` has no field for them; S4's gate compares them per kind).
- The retail run is the game's truth. Nothing is corrected or re-synced. The divergence frame shows in four places:
  - the Game View badge;
  - a marker in the Timeline's event lane ("retail ≠ headless");
  - the Records window's retail SR/HS with a "differs from headless" flag;
  - Compare, which can put the record's retail run against its headless run (delta curve and splits from
    `bts_compare`).
- The message names the known causes that apply, as hints, not verdicts:
  - "prop balls touch here" (a ball-ball contact in the frames before n: heap-ordered in retail, CK-id ordered in
    headless, design 18);
  - "the record's quirks differ from retail" (8.2);
  - "a 2002 second outcome is known for this record".
- Retail against retail: the prefix check (7) shows "this retail run differs from the previous one at n". A
  difference between two retail runs of the same input is a fact about the game, not an error of the Studio.

## 9. Steps, gates and order

"Live" gates launch Player.exe and are run by whoever implements the step, not by this workflow. "Offline" gates do
not launch Player.exe. Every step also passes the existing offline tests (`ctest`).

| Step | Builds (files) | Gate | Needs |
|---|---|---|---|
| **S0** Contract and dev copies | `proto/bts_retail.h`, `proto/README.md` (section), `tests/c_header.c` (include), `scripts/retail_copy.py`, `docs/retail.md` (wire and environment, from sections 4 and 5) | Offline: the core and tests build and pass. Engine build ids cannot move: for every commit `c` of S0, `git diff-tree --no-commit-id --name-only -r c` lists nothing under `proto/bts_proto.h`, `engine/host/`, `engine/patches/` or `engine/build/` (a check on S0's own commits, which other jobs' uncommitted or committed edits cannot fail). `retail_copy.py --dry-run --from runtime/game --out runtime/retail/copy-0314` prints the plan, including the excluded list, and writes nothing; `--out runtime/game/x` is refused. S0 was built without a commit (its workflow does not commit), so its run of the id check was `git status --short -- proto/bts_proto.h engine/host engine/patches engine/build` showing none of S0's files; the per-commit check applies when it is committed. | — |
| **S1** Mod core | `mod/CMakeLists.txt`, `mod/build/build_mod.py`, `mod/src/{shell.hpp, shell_imod.cpp, channel.*, vhook.*, player.*, events.*, record_basic.cpp, record_ivp.cpp (empty function), ivp2002_read.* (clock read and reset, seed and movement-check read), phys_patch.cpp, focus.cpp, version.hpp}` | Offline: `build_mod.py --sdk 0314` and `--sdk 0312` both build in Release; `dumpbin /exports` shows `BMLEntry` and `BMLExit`; `dumpbin /dependents` lists only `CK2.dll`, `VxMath.dll`, `BMLPlus.dll`, the x86 VC++ runtime (`vcruntime140.dll`, `msvcp140.dll` if used), `api-ms-win-crt-*` and system DLLs from `package.py`'s list; the path byte-scan of 3.2 is clean. Live: in `copy-0314`, without the environment, `ModLoader.log` has the "inert" line and the game plays normally (also shows that 0.3.14 loads in BallancePlayer 0.3.8.0 with no first-run UI). | S0 |
| **S2** Core launcher and batch handle | `core/src/os.hpp`, `os_win.cpp`, `os_posix.cpp`, `engine.hpp/.cpp`, new `retail.hpp/.cpp`, new `retail_verify.cpp` (stub), `setup.cpp`/`.hpp` (kind 3), `settings.cpp`, `btstudio.h` (the whole retail section of 7), `api.cpp` (all wrappers), `core/CMakeLists.txt`; tests: `tests/fake_engine/main.cpp` gains a retail mode built as `bts_fake_player` (reads `BTS_RETAIL_*`, sends RETAIL\|PHYS2002 and the 2002 hash string, enforces table 4.3, sends RESULT), new `tests/test_retail.cpp`, `tests/CMakeLists.txt` (the target and the test) | Offline: launch with env, cwd `Bin` and hidden window (the fake checks its cwd and environment); HELLO refusals (no RETAIL flag, wrong hash); the LOAD composition; RESULT; a crash; a stall killed by PID; kill before LOADED; the "copy in use" refusal; trace and result API; install plan, install and uninstall on a synthetic copy; `bts_game_check` kind 3 items (including `Overclock`, `SkipOpening`). | S0 |
| **S3** CLI | `cli/commands.cpp` (`retail check/install/uninstall/play`, the dispatcher line), `docs/cli.md`, `tests/test_cli.cpp` | Offline: `test_cli.cpp` cases against the fake player (JSON shape, `--yes`, output files, exit codes). | S2 |
| **S4** 11.2 gate (first deliverable) | `scripts/gate_retail.py` (below); results table into `docs/retail.md` | **Live:** `copy-0314`, 37 records × 3 runs, with the mod build id recorded; the delayed-RUN arm; the 0.3.12 diagnosis arm. | S1, S3 |
| **S5** Full trace fields | `mod/src/ivp2002_read.*` (the rest), `record_ivp.cpp`, `hs.cpp` (port of Ballrain `AgentSnapHs` / `AgentCountFollowers` and the benchmarks.md "HS readout" rule) | Offline: builds, path scan clean. Live: `retail play --verify` on the 37 records against `phys2002`. Every judged record is ball-equal, and the secondary fields equal except the known list (8.3). `hs` equals `meta.json` `hs` on the finished records. | S1 to build (in parallel with S2 to S4); its live gate needs S3 and S8a |
| S5b Contact observers (optional) | `mod/src/phys_patch.cpp` (the three observers ported) | Live: the gate of S4 still passes with them on, and contact normal and point equal the headless records. | S5, Q4 |
| S5c Level blob (optional) | `mod/src/level.cpp` (port of `Host::export_level`) | Live: the blob parses (`bts_level_parse`); names agree with headless except for entities that exist only in retail. | S5 |
| **S6** Live playback and picture | `core/src/retail.cpp` (pacing, write-ahead, relaunch, prefix check, hang rule), `tests/test_retail.cpp` (pacing cases), `mod/src/capture.cpp`, `mod/src/fpu.cpp`, `mod/src/player.cpp` (render decision, paced waits) | Offline: the fake player with synthetic pictures, as the fake engine draws: seek forward, edit ahead (no relaunch), edit behind (one relaunch, fast-forward to the target, pictures only at targets), a pause longer than the hang timeout is not a hang. Live S6a: relaunch plus fast-forward timing on SR06 and HS12 (launch, load, frames/s), and the time each relaunch holds the foreground. Live S6b: picture readback at the Player's size into 960×720. **Live S6c, picture and pacing gate:** 6 records (the render gate's window set) played with every frame drawn, and the same records played paced (waits with message peeks every few hundred frames), give records byte-equal to a skip-render batch run made with the same mod build (re-run, not S4's, if `mod/` changed since); `fpu_restores` is reported. | S4 |
| **S7** GUI Game View | `gui/windows/game_view.cpp`, `gui/app.cpp/.hpp` (a `bts_retail*` beside the view), `gui/shell.cpp` (menu, toolbar), `docs/gui.md` | Offline: screenshot mode with a synthetic copy and the fake player. Live: the maintainer plays SR01 in the Game View. | S6 |
| **S8a** Verify, core and CLI | `core/src/retail_verify.cpp`, new `tests/test_retail_verify.cpp` plus its line in `tests/CMakeLists.txt`, `cli/commands.cpp` (`retail play --verify`) | Offline: unit tests on synthetic traces (equal, one ulp off at n, missing ball, finish off by one, camera-only difference ignored). Live: `--verify` on the 37 records. | S2, S3 |
| **S8b** Verify in the GUI | `gui/windows/compare.cpp`, `gui/windows/timeline.cpp` (marker), `gui/windows/records.cpp`, `gui/app.cpp/.hpp` (a second trace identity per record: record + source) | Offline: screenshot mode with a synthetic retail trace. | S7, S8a |
| **S9** Wizard, Settings, check | GUI part: `gui/setup.cpp`/`.hpp` (page), `gui/windows/settings.cpp` (panel), `tests/test_setup.cpp`. CLI part: `cli/commands.cpp` (`check` retail entry) | Offline: `test_setup.cpp` kind-3 items; GUI screenshots of the page and the panel; `btstudio check` JSON with the retail entry. | S4 and S7 (GUI part: no GUI work before the 11.2 gate has a result; the page and panel call the core API, and the panel's Play in retail and Verify buttons drive the `bts_retail*` handle that S7 adds to `App`); S8a (CLI part, same file). The panel's "Last verify" table shows S8a's result once S8b has landed. |
| **S10** Docs, skills, package | `docs/retail.md` complete; `docs/design.md` (12 corrections, 19.5 rows); `docs/core.md`, `docs/gui.md`, `docs/packaging.md`; `skills/retail-verify/SKILL.md`; `scripts/package.py` (`--mod`; `is_binary` and the import loop extended to `.bmodp`; an x86 import allow-list for the mod: `CK2.dll`, `VxMath.dll`, `BMLPlus.dll` and the x86 VC++ runtime, all provided by the user's game copy and BML+'s required redistributable, never shipped; `FORBIDDEN_NAMES` gains `bts_fake_player*`); `THIRD_PARTY_NOTICES.md` and `LICENSES` (3.4) | Offline: the package contains `mod/BTStudioIO.bmodp` and `BUILD_ID` (or not, per Q11); `package.py`'s path scan and import check run on the `.bmodp` and pass; the privacy grep of the diff is clean. | Q11; the other job's commit of `package.py`, `packaging.md`, `THIRD_PARTY_NOTICES.md`; each step writes its own docs, S10 closes |

**Order.** S0 → S1 and S2 → S3 → **S4 (the 11.2 gate)** → S6 → S7 → S8b and S9 → S10. No GUI work (S7, S8b, S9's
GUI part) starts before S4 has a result.

**In parallel on separate files** (derived by file intersection):
- After S0: S1 (`mod/**`) and S2 (`core/**`, `tests/fake_engine/`, `tests/test_retail.cpp`, `tests/CMakeLists.txt`).
- After S1: S5's build (`mod/src/ivp2002_read.*`, `record_ivp.cpp`, `hs.cpp`) with S2, S3 and S4. S4 pins the mod
  build it gates by build id, so S5's edits do not change S4's runs.
- The S4 gate script (`scripts/gate_retail.py`) can be written during S3 against fake-player outputs.
- After S3: S8a (`retail_verify.cpp`, `test_retail_verify.cpp`, one line of `tests/CMakeLists.txt`, `--verify` in
  `commands.cpp`) with S4 and S6 (`retail.cpp`, `test_retail.cpp`, `mod/src/{capture,fpu,player}.cpp`).
- After S7: S9's GUI part (`gui/setup.*`, `gui/windows/settings.cpp`, `tests/test_setup.cpp`) with S8b.

**Serial, because they share a file:**
- `cli/commands.cpp`: S3, then S8a, then S9's CLI part.
- `gui/app.cpp/.hpp`: S7, then S8b.
- `core/src/retail.cpp`: S2, then S6. `tests/test_retail.cpp`: S2, then S6.
- `mod/src/player.cpp`: S1, then S6. `mod/src/ivp2002_read.*`: S1, then S5.
- `tests/CMakeLists.txt`: S2, then S8a.
- `btstudio.h`, `api.cpp`, `core/CMakeLists.txt`: S2 only; later steps implement in their own `.cpp`.

**The 11.2 gate.** `scripts/gate_retail.py --cli BTSTUDIO --copies DIR[,DIR...] --reference DIR --out DIR
[--repeat 3] [--only A,B] [--headless DIR] [--run-delay-ms N]`:
- **Runs:** per record and repeat, `btstudio retail play ... --json --raw --trace-text --events` on one copy per
  worker (one worker per copy, `--config-dir` fresh under `--out`). It refuses `runtime/game` as a copy.
- **Judged checks:** copied from `gate_reference.py` `check_one`. A run passes when all three hold:
  - `finish_frame == meta.levelfinish_frame`;
  - `sr_ms == meta.sr_double_final` and `sr_at_finish == meta.sr_double_at_levelfinish` (exact doubles);
  - every retail `trace.txt` line with n ≤ LevelFinish equals the run's text line (`compare_traces.load`). The check
    is one-directional, as in `gate_reference.py`: extra lines of the run are not judged, and the run's record of
    the LevelFinish frame has no reference line (5.3).
  Judged and not-judged follow `engine/tools/gate_simtool.py` `NOT_JUDGED` (32 judged).
- **Reported, not in PASS:**
  - `sr_tail_frames` against meta;
  - `frames` against `meta.executed_frames`;
  - events per kind against `events.txt` (the GATE B comparison of `gate_host.py`, labels minus 1);
  - `hs` against meta `hs`, and `hs` minus 20 × followers against `hs_mod`;
  - `delta_mismatches`, `key_blocked_frames`;
  - `movement_check_0` and `rand_seed_0` against the cold values 4 and 3560118427;
  - TraceHash equality across the repeats;
  - with `--headless` (a `gate_reference.py --backend phys2002` output directory), the first ball difference
    against the headless CLI trace.
- **Record PASS:** at least 2 of 3 runs pass (Ballrain's G0 rule). Runs outside the majority are listed with their
  first differing n.
- **Gate PASS:** every judged record passes. The exit code is 0 only then.
- **Summary line:** `mod <build>; BML+ <ver>; Player <ver>; retail N/32 judged (LevelFinish a, SR b, ball trace c);
  events d/32; HS e/32; cold values f/37; runs equal g/37; PASS x/37`.
- **Delayed-RUN arm** (reported, gates Q10's spare): 6 records (the render gate's window set) with
  `--run-delay-ms 10000`, once each, compared with the S4 runs: the same judged result and the same
  `movement_check_0` and `rand_seed_0`.
- **Diagnosis arm** (not part of the pass): the same gate on `copy-0312`.
  - If 0.3.12 passes and 0.3.14 fails, the difference is in BML+. The first differing frame and the events
    column point at it.
  - If both fail, the mod is wrong.

S4 as built (`scripts/gate_retail.py`, `docs/retail.md` "The first gate"; the code wins):
- Options beyond the list above: `--mod FILE` (passed to every run; the copy check compares the installed mod with
  it), `--timeout S` (per run, default 300), `--compare SUMMARY` (per record, what changed against an earlier
  `summary.json`: pass, the judged values, events, tail, the cold values and the raw records' sha256; the delayed-RUN
  arm is this with `--repeat 1 --run-delay-ms 10000`).
- The gate was run with one copy (`copy-0314`), serially, so the machine runs one game at a time; `--copies` still
  takes several, one worker each.
- Events are compared by event number n (the record index + 1) with the `events.txt` labels, through `gate_host.py`
  `compare_events` itself; "labels minus 1" above meant the same pairing.
- `--headless` reads `gate_reference.py`'s `cli.trace.txt` per record and reports the first n where it differs from
  the run's trace over all lines (not only up to LevelFinish).
- "Runs equal" is the sha256 of the raw records (all 392 bytes), stricter than TraceHash; the raw records of a repeat
  equal to the first run's are not kept.
- Added, all fail-closed: a read-only window sampler (every 50 ms: a visible window, the foreground) per run; the gate
  stops on a visible window, a run that never reached HELLO, two failed runs in a row on one copy, a `Player.exe` of
  the copy left 10 s after a run (named by PID, never killed), and a change of the mod build, the BML+ or the player
  version.
- The summary line ends with `GATE PASS` or `GATE FAIL`; HS reads "(not read)" while the mod reads none (S5).
- Result: PASS, 32/32 judged, every repeat byte-equal, events 32/32, cold values 37/37. The not-judged SR09, HS09 and
  HS13 differ from their references on 0.3.14; on 0.3.12 SR09 and HS09 (one run each) equal their references, and
  HS13 is not single-valued: in 5 runs (S4's and 4 of the independent check `retail-verify0`) 2 equal its reference
  and 3 leave it at n 42 749, where the headless engine also leaves it, and end three ways (end of input, LevelFinish
  63 278, GameOver 54 441); on 0.3.14 it leaves it at n 35 831 in 4 of 4 runs. The loader changes these
  CK-id-sensitive records (section 14). The delayed-RUN arm on the six records of the render
  gate's view-rule set (`docs/engine.md` 11.4, "the view draw rule") gave records byte-equal to the gate's (Q10).

S5 as built (`scripts/gate_retail.py`, `docs/retail.md` "Full trace fields and HS"; the code wins):
- `--verify-engine ENGINE --verify-game-root GAME`: every run is `retail play --verify` on that engine; the verify
  object is kept per run and counted in the summary line (`verify a/32 judged`).
- With `--headless`, besides the ball trace text, the raw records (`cli.bin` of `gate_reference.py`) are compared
  per field: every byte of `bts_trace_record` belongs to one named range, the flags are compared bit by bit, and for
  each field the gate keeps the number of frames that differ and the first n. With `--compare` the same against the
  earlier gate's first run, and the compare lines name the fields that changed and whether all of them are fields
  the mod fills since S5 (`IVP_READOUT_FIELDS`).
- Reported per run: the SR at LevelFinish of RESULT against the LevelFinish record's own `sr_ms` (`SR record a/b`),
  the small balls in flight against `meta.json` `hs_followers` (`HS a/b (small balls c/b)`), and the time from the
  last record to DONE, read from the mod's line in the copy's `ModLoader.log` (read only, never copied).
- "Runs equal" compares the raw records without record 0's `ivp_time` and `psis_this_frame` (frame 0 runs on the
  menu's physics clock, 8.3), and a repeat's raw records are kept only when they differ otherwise.
- The per-field tables of a record are those of its first passing run (run 1's when none passed).

## 10. Determinism rules in one place

| Rule | Basis |
|---|---|
| Frame 0 is the first time-PreProcess after `OnPreLoadLevel`; nothing of the run happens in the `OnPreLoadLevel` tick except the render skip | fact 6; BallrainIO `Start`, `OnPreProcessInput`, `OnProcess` |
| Delta: `SetLastDeltaTime` after the time manager's PreProcess; F5 checks it survived, bitwise | TASSupport `OnPreProcessTime`; BallrainIO `OnPreProcessTime`; the check is new |
| Keys: raw 0/1 from the F2 copy into the original keyboard state buffer after the input manager's PreProcess; the other 247 entries zeroed | TASSupport and BallrainIO `SetKeyboardState`; zeroing is new and equals the host (`tick_inputs` builds a zeroed buffer) and the references, where no key was typed |
| Six bound keys, Q and Esc idle inside the LevelFinish frame (Enter untouched) | BallrainIO `Stop` / TASSupport `OnStop` `ResetKeyboardState` |
| One time hook, then one input hook, per tick | BallrainIO's "input before time" check; the mod ends the run instead of logging (**assumption** that it never fires, as the references imply) |
| Physics clock reset after frame 0's physics step, before frame 1; no seed and no movement-check write; both values read and reported | TASSupport `ResetPhysicsTime`; BallrainIO `ResetPhysicsTime` and its 1-tick timer; host `reset_frame` 1 |
| Event baseline at frame 0's time hook; events of frame k applied at frame k + 1's time hook, before the points bookkeeping and the record's SR | host `load` (`find_blocks`, `read_messages`), `play`, `after_tick`, `fill` |
| SR: double sum of each frame's `GetLastDeltaTime` after its events while the counter runs; tail with the LevelFinish frame's delta, possibly 0 frames | BallrainIO `AgentProcess`, `AgentPreTime`; host `after_tick`, `run` |
| `Ball_Explosion_*`: first `Set Position` deleted | TASSupport `OnLoadScript`; BallrainIO `OnLoadScript`; host quirk `legacy_edit` |
| Autoload 2 ticks after PostStartMenu; RUN sent at once, wait inside that tick | BallrainIO `ScheduleAutoLoad`; TASSupport `OnPostStartMenu` |
| Batch waits without message peeks | BallrainIO 0.3.1 `AgentWaitAction` |
| Frame-rate free, render skipped while not drawing | the references ran with `UnlockFrameRate 1` (Ballrain `train-00` `BML.cfg`) and render skip (Ballrain `client.py`: `skip_render` defaults to on, giving `BALLRAIN_SKIP_RENDER=1`); the mod uses CK and BML calls instead of `BML.cfg` and re-applies the limit at F1 |
| `Tweak.Overclock` 0 | Ballrain `train-00`'s `BML.cfg` (`Overclock 0`, `FixLifeBallFreeze 1`, `UnlockFrameRate 1`; the other train copies not read) and `runtime/game`'s; checked (7) |
| FPU words restored after drawn frames | new; gate S6c (S6: no restore was ever needed, `docs/retail.md`) |
| A paced wait, and after a paced run its ended wait, deliver sent messages every 100 ms (`PeekMessage`, `PM_NOREMOVE`) | BallrainIO 0.3.5's play tool; gate S6c compares the records with a batch run's |
| The trace fields of S5 and the small-ball count allocate nothing in a frame (fixed members); the earlier steps' event list, name lookups and log lines still allocate | heap-ordered ball pairs (design 18); no effect of either form was measured (`docs/retail.md`, the A/B of S5) |
| Frame 0's physics clock is the menu's: record 0's `ivp_time` and `psis_this_frame` differ between starts | S5; a repeat compares the records without them (`gate_retail.py` "runs equal"), and so must S6's prefix check and S6c's byte-equal gate |
| `0x28E1` bounded read | engine.md 8.5; headless quirk `phys2002_bounded_read` locked on |
| Ball-ball order: retail's own (heap addresses) | design 18; never patched |
| `rand()`: retail's own clock seed | `quirks.cpp` `crt_seed`; the ball does not depend on it (design 8.1) |
| Retail is not single-valued: second outcomes (`SR06_1_36_602` about 1 in 39 at 10368, `SR10` 1 in 13 at 35388, `HS10` at 40478, BallanceMMO TAS notes) and heap-ordered ball contacts | hence repeats and a majority in the gate, and the prefix notice in playback |

## 11. Assumptions not verified by reading

S1's live run (SR01 twice on BML+ 0.3.14, `docs/retail.md`) supports the first three on that one record: every frame
had one time and one input hook call, the events and both SRs equal the reference, and the first ball line (n 104)
and the whole trace equal the reference, so frame 0 did not move. They stay assumptions for the other 36 records
until S4. S4: the 11.2 gate supports them on all 37 records on BML+ 0.3.14 (111 runs, no hook error; events equal on
the 32 judged records; the traces equal on 34 records, the three others differ for the loader's reason in 14).

- CK2 calls the time and input managers' `PreProcess` through the vtable (every run checks the hook counts).
- The time manager's `PreProcess` is the first manager `PreProcess` in a tick, or the ones before it change nothing
  the F1 sample reads (5.3).
- 0.3.14's `Behavior::Edit` hook for `OnPreLoadLevel` fires at the same point of the tick as 0.3.12's `InsertBB`
  hook.
- BallancePlayer reads `Bin/Player.ini`.
- One Player.exe per copy; no global single-instance mutex (Ballrain runs 8 copies at once).
- The listener gain mute has no effect on the game. (retail-fix-b1: it is the Windows session volume; the sounds
  still play behind it, which is why the exit silences them, 5.5.)
- The crash dumps `Bin/crash-<pid>.dmp` are written by BallancePlayer.

## 12. Corrections to `docs/design.md` (for S10)

- 11.1 and 13: "the 2004 retail Player.exe" becomes "BallancePlayer (the player BML+ supports) with the 2002
  `physics_RT.dll`".
- 11.1: "write the raw key states into the `Keyboard` array" becomes "into the input manager's keyboard state
  buffer, at the keys the `Keyboard` array binds".
- 11.1: "the latest BML+ API (`BML/Mod.hpp`, `BML::Context`)" becomes the answer to Q1.
- 11.2: "recorded on 0.3.12 with TASSupport" becomes "recorded on BML+ 0.3.12 by BallrainIO 0.3.1/0.3.2 (agent
  mode); Ballrain's G0 ties them to TASSupport".
- 18: "The latest BML+ may time frames differently": add that the physics and input PostProcess moves are already
  in 0.3.12 (fact 4).
- 19.5: rows for BTStudioIO and retail playback as the steps land.

## 13. Questions for the maintainer

Each question has a recommendation and the default taken if there is no answer.

- **Q1. Which "latest BML+"?** The v0.3.14 release (IMod API, installable, SDK on disk) or `main` 0.4.0
  (unreleased; the `BML/Mod.hpp` API design 11.1 names; a mod using `BML::Engine` must match the loader's exact
  compiler build, so the Studio would in practice ship its own loader build).
  - Recommendation and default: v0.3.14 now, with the shell split so a 0.4 shell is one file when 0.4 is released.
  - The gate must then be run again on 0.4.
- **Q2. Player:** design 11.1 and 13 say "the 2004 retail Player.exe", but BML+ runs only in BallancePlayer.
  - Recommendation and default: support the BallancePlayer that the installed BML+ supports (0.3.8.0 here, as in
    the references).
  - Correct the design text.
- **Q3. The 11.2 references** were made by BallrainIO 0.3.1/0.3.2 in agent mode on BML+ 0.3.12, not by TASSupport.
  - Recommendation and default: judge against them as they are (the headless gate uses the same set). Correct
    design 11.2's wording.
- **Q4. Image patches in Player.exe.**
  - Recommendation and default:
    - `0x28E1` bounded read on (diagnosis switch `no_bound_read`);
    - contact observers off until S5b, with contact normal and point zero in retail traces;
    - `0x164C1` never.
  - If no patch is wanted at all: level 9 records may crash or diverge on a newer BML+ (engine.md 8.5).
- **Q5. Conflicting mods in a user's copy** (BallrainIO, TASSupport, BallanceTAS).
  - Recommendation and default: refuse to play while one is present and tell the user which file. The Studio does
    not move or disable them.
  - Alternative: offer to move them to `ModLoader/Mods.disabled/` after a separate ask.
  - Other mods are listed as a warning only.
- **Q6. Splash screen:** a hidden start does not hide `Bin/splash.bmp`, so the splash flashes for about 0.5 to
  0.8 s on every relaunch (Ballrain).
  - Recommendation: an optional second install item, "rename splash.bmp to splash.bmp.off", asked separately.
  - Default: leave it; the splash flashes.
- **Q7. Player.ini size, fullscreen and intro.**
  - Recommendation and default: never edit `Player.ini`. Require `FullScreen=0`, warn when the size is not 4:3 or
    `SkipOpening` is 0, and letterbox the picture.
- **Q8. Gate repeats:** recommendation and default 3 runs per record, majority of 2.
  - Raise this if the first run shows flakes beyond the known second outcomes.
- **Q9. Sound:** recommendation and default muted through the CK sound manager during runs. A "Sound" toggle for
  live playback comes later. No OS-level mute (6).
- **Q10. Spare process on a second copy** to hide the about 3 s relaunch.
  - Recommendation: later (after S7), as the setting `retail.copies`, and only after the delayed-RUN arm agrees.
  - S4: the arm agrees on its six records (a 10 s hold at the menu, raw records byte-equal to the gate's runs).
  - Default: one copy, no spare.
- **Q11. Licences of the mod (3.4), before S10.**
  - Recommendation: option 1 (ship the mod with a notice that the Virtools SDK terms apply to that binary, plus the
    BML+ and TASSupport MIT notices), and a licence file for Ballrain (or a relicensing line) before any BallrainIO
    code ships.
  - Default without an answer: option 2; the package does not contain the mod, and S10 adds only the notices for
    what is shipped.

## 14. Risks

- **0.3.14 against 0.3.12 frame timing.** 0.3.14 adds `ProcessVirtoolsFrame()` between the physics and
  `OnProcess`, rewrites the event hooks with `Behavior::Edit` (`GameEventHooks.cpp`; the graph position of
  `OnPreLoadLevel` is the same, three blocks into the Load Level branch, but the firing point in the tick is not
  verified), and has many commits since 0.3.12.
  - Any change in when PreLoadLevel fires or in how many menu ticks pass moves frame 0, and so the whole trace.
  - The gate's first trace line (n 109 on SR06) and the LEVEL_START event show it at once. The 0.3.12 arm
    separates mod bugs from loader changes.
  - S4: on the 32 judged records 0.3.14 gives the references exactly (frame 0, the trace, the events, both SRs).
    It changes three not-judged records that are known to depend on the CK id order (`docs/engine.md` 9.2, 9.4):
    SR09 leaves its reference at n 12 284 and finishes the level, HS09 leaves it at n 7 565, HS13 at n 35 831 (4 of 4
    runs); on 0.3.12 in the same player SR09 and HS09 (one run each) equal their references to the end, and HS13
    equals its reference in 2 of 5 runs and leaves it at n 42 749 in the other 3, where the headless engine also
    leaves it, with three different endings (why a run takes that branch is not explained; **assumption**:
    something that varies between starts, as heap order does). **Assumption**: 0.3.14 makes a different number of CK objects than 0.3.12, which moves the
    ids; not measured. So retail outcomes are per loader as well as per machine, and a record whose outcome is
    id-sensitive can differ between a user's BML+ and the one it was recorded on.
- **The event sampling assumption** (5.3): if a manager's PreProcess ahead of the time manager changes block outputs
  or `Energy` cells, events or points shift by a frame. That would show in the events column while trajectories stay
  equal. The fallback is BML's own callbacks, as BallrainIO used them, with the same frame mapping.
- **0.3.14 not proven in BallancePlayer 0.3.8.0** (its README says only "BallancePlayer"); a first-run UI or dialog in
  a hidden window would show as a load timeout. S1's live gate shows it. S1: it loads; a hidden start reached the
  main menu in about 1.9 s with no dialog and no first-run UI, and closed with exit code 0 on WM_CLOSE.
- **BML+ 0.4.0, if chosen:**
  - no time or input write API, so `BML::Engine` and the exact-toolchain ABI gate apply;
  - SR timer in float32;
  - three build blockers here (VS 2022 generator, the Virtools SDK commit, minhook fetched over the network);
  - the user's copy would need a self-built loader.
- **Drawing and the FPU** (design 18, first risk, now in retail): D3D8 may change the x87 control word or MXCSR on a
  drawn frame. The restore in F1 and gate S6c cover it. A residual risk is a change inside a frame, during render
  callbacks the restore does not bracket. S6: over 208 350 frames drawn and read back (six records, every frame) no
  restore was needed, and the records equal the batch runs' (`docs/retail.md`, "S6c").
- **Level 9:** without `0x28E1` the 8-byte overflow lands wherever the current BML+ Physicalize hook frame puts it.
- **Blocking the game thread:**
  - the mod holds the main thread while it waits for RUN, for input or in the ended state;
  - a batch wait does not pump messages, as in the references; a paced wait peeks every 100 ms, which delivers sent
    messages to the game (S6c compares the records);
  - a wait at M1 gives the next menu tick a long real delta; the first steps never wait there long, and the
    delayed-RUN arm measures it before a spare is built;
  - D3D8 device loss after a long hold of a hidden window was not tested.
- **32-bit address space:** `Player.exe` is not LARGE_ADDRESS_AWARE, so it has 2 GB. The shared block is about
  34 MB at 65 536 frames, about 46 MB for HS12. A 1440×1080 view block adds about 12 MB. **Assumption:** this fits
  beside the game; S4 runs HS12. S5: `SharedBlock::open` now checks the header against the mapped size
  (`VirtualQuery`) before the first access: `total_size` within it, and every area (input, page generations, trace,
  events) after the header and inside `total_size`, in 64-bit arithmetic that cannot wrap; a block that fails is
  answered at LOAD with LOADED `ok` 0. retail-fix0 (review, for S2): nothing bounds the block yet. The mod maps the whole
  block (`MapViewOfFile` with size 0); a map that fails is now answered with LOADED `ok` 0 and the error (5.1), but a
  map that succeeds can still leave too little address space for the game. S2's core should give a retail block an
  upper size and refuse a record past it with its own message, instead of sizing it as for a 64-bit engine. S2: a
  retail run takes at most `kRetailMaxFrames` = 131 072 frames (`core/src/retail.hpp`; a block of about 61 MB: 400
  bytes a frame and the 8 MB event area; twice HS12); a longer record is refused with `BTS_E_RANGE` before anything
  starts. **Assumption:** 61 MB fits beside the game.
- **Hidden-window failures:**
  - error dialogs are invisible and show as timeouts;
  - an overlay hook (RTSS) crashes d3d8 at start;
  - focus stealing at launch: fixed by the focus guard (6, "Focus, as built"). Its lock keeps other programs from
    bringing themselves to the front while a hidden game runs.
- **Muting through the CK sound manager** is assumed to have no effect on the game. The gate covers it. It did not
  keep the game silent at its exit (retail-fix-b1, 5.5).
- **Copied host code drifts** (`events.cpp`, `record_*.cpp`, `ivp2002_read.cpp`). `--verify` against headless
  catches semantic drift on every run. F1 removes the copies at the next engine rebuild.
- **One process per copy** (**assumption**, from Ballrain's preflight): relaunches cost about 3 s plus the
  fast-forward (Ballrain: about 12 200 frames/s; the Studio's own figure comes from S6a). Edits behind the playhead
  are not instant.
- **Retail results vary between runs** (second outcomes, heap order). Users will see "retail differs from the
  previous retail run". The wording must make clear this is the game, not a fault.
- **Licences:** the Virtools SDK's non-commercial terms may keep the mod out of the BSD-3 package (Q11).
- **Privacy:** `ModLoader.log` and crash dumps in a copy hold machine paths and process ids. Gate outputs stay under
  `runtime/`; docs and tables quote record names and numbers only. The mod binary is byte-scanned for paths (3.2)
  and the package check covers `.bmodp` (S10).

## 15. Review points not taken

- **Guarding `retail install --copy runtime/game` in the product.** Not taken in the core or CLI as a path rule:
  installing into the user's own copy is the feature, and the product cannot know this repository's layout. Taken in
  the development scripts instead: `retail_copy.py` and `gate_retail.py` refuse `runtime/game` (3.3, 9).
  retail-fixall0 (the independent check failed install for writing into a mirror of `runtime/game` without a word):
  install now refuses, in the core, with the reason in its plan, a copy where the mod would be of no use: no BML+, a
  BML+ release other than the mod build's (it would not load), or a mod that also drives the input (a run refuses
  it). `runtime/game` holds BallrainIO and BML+ 0.3.12, so it is refused with either mod build. A folder with the
  matching BML+ and no such mod is still accepted whatever it is: the maintainer to confirm that this, and not a path
  guard, is the rule.
- **Clamping the menu-tick delta after a wait at M1.** Not taken: the references' menu deltas were real-time and
  never controlled, so a clamp value would have no basis. Instead the core never waits there in the first steps,
  RESULT reports `menu_wait_ms` and the cold values, and the delayed-RUN arm decides whether a spare may wait.
- **Leaving `engine/build` out of the S0 engine-id check.** Not taken: the check now runs on S0's own commits
  (`git diff-tree`), so other jobs' edits of `build_engine.py` cannot fail it, and `engine/build/` stays in the list
  because a change there by S0 would move build ids.
