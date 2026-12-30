# Snapshots for the x87-soft TAS engine — design

Name: a snapshot was called a savestate until release 1.0. Everything says snapshot now, the protocol
(`proto/bts_snapshot.h`), the engine host's files and its batch options included; 1.0's spellings are not taken. The
pinned BallanceMMO tree keeps its own names (`get_savestate`, `physics_savestate_*`), and so do the engine patches.

**Since 2026-12-10 a snapshot is a file in a store folder that every engine restores and that is kept between
sessions: section "The store" below describes it and says which of the earlier sections it replaces** (7, the
in-process store; 9, the protocol's fields; the homes and the stale-state rules of 10 and 11).

**Since 2026-12-30 the x64 engines keep snapshots in their memory with reCK2's snapshot service: section "In the
engine's memory" just below.** The core still speaks only the messages about files and gets the answer that these
engines keep none, so until it learns the new messages the programs play every record from frame 0. The older system
stays in the engines behind `--snapshot-system studio`, for comparison in batch runs only; the store and everything
after it describe that one.

Status: design of 2026-12-08, built through step S7 (2026-12-09): the engine side in batch mode and over the
protocol, the core, the CLI, the GUI and the Game View, gated on the engines `bts-x64soft-ba5ba279-41699a95`,
`bts-render-ba5ba279-a2aef565` and `bts-x86p2002-ba5ba279-c4f70c2b` (section "Built"); the store of 2026-12-10 (the
section after the decisions) on `bts-x64soft-ba5ba279-14b8ba71`, `bts-render-ba5ba279-36263ec8` and
`bts-x86p2002-ba5ba279-479d28b9`. Snapshots are on by default
(a state every 2 s of game time; step S7). Where the first version of this design and the code
disagreed, the text below follows the code. It replaces
the plan in `docs/design.md` 8.5 and 10.3, whose premise ("the x87-soft tree already captures and restores the whole
world") does not describe the code: BallanceMMO's snapshot captures the physics fully and the scripts only for its
own short rollback (section 2). Everything below rests on the pinned BallanceMMO tree (`ba5ba279`), the Ballanced CK2
sources inside it, the Studio's host (`engine/host/`), the core as of commit `74b30f1`, one feasibility spike (26
restore pairs on 4 records, a throw-away host copy kept under `runtime/`, not in git) and two reviews of a first
version of this document. Paths under `third_party/BallanceMMO/` are written from that folder; Ballanced paths start
at `Source/`. A statement not checked in code or by a run is marked **assumption**; a statement a reviewer read in
code and this design did not re-open is marked **(review)**.

Terms. A **state s** is the whole world between frames: taken after frame s - 1's record and events were published
and before input frame s is read; it depends on input frames [0, s) only. **Restore s** puts the engine back there;
the next frame it plays is s. **Straight run**: the same record played from frame 0 without a restore. A **home
engine** is the engine process that holds a record's states.

## 1. Decisions

| Topic | Decision | Reason |
|---|---|---|
| Where states live | In the engine process that took them, in memory, never on disk or the wire | The physics blob refuses an environment it was not captured in (`physics_savestate_restore.cpp`, "captured in another environment"); CK objects are addressed by id and pointer, so a state is only meaningful in its own process. |
| Carrier | Five parts: BallanceMMO's IVP blob; raw copies of CK run-time data members (by CK id); hand-written handlers for heap state behind block locals; the physics bookkeeping (bodies, PreSimulate queue, force and joint blocks); the host's own members | The only combination the spike ran identical to the end (25 of 26 pairs, section 2). |
| CKStateChunk | Not the carrier of live object state. Used for two narrow jobs: comparing values of parameter types that own heap memory (2D Curve and Floor, through the type's own save function; a change refuses the restore, section 3), and, in the gate only, an independent detector of state the carrier missed (13, G2b) | Section 3: memory-mode `Save` leaves out run state, several `Load`s are unsafe on a live object, measured 16.7 MB and 24-28 ms per state, six classes change or crash the continuation by themselves. `Save` alone does not write the object, so it can serve as a read-only witness. |
| Restore order | x87 control first; then every step that runs engine code (block resets, unphysicalize, destroy, the CK pass, revive, force and joint images, queue rebuild, globals, `set_savestate`); then a final raw write that no API call follows (entities, render and behaviour manager lists, behaviour and object flags, the allocator) | The API calls the restore needs (`SetParent`, `SetWorldMatrix`, physicalize) overwrite matrices, flags and lists they touch (section 6.3); the spike's measured order is kept and only the raw tail is added after it. |
| Object set | Ids are part of the state: the CK id allocator is restored, objects born after s are destroyed, the only objects re-created are data-array parameter cells and the TT Simple Shadow material (at their old ids). Any other difference refuses the restore before anything is touched | CK ids decide behaviour order and the ball-pair key (`docs/engine.md` 9); the pause menu destroys and remakes 10 parameter cells on every pause (section 5). |
| Fail closed | A restore is (1) checked without touching the world, (2) applied, (3) verified by capturing again and comparing with the stored state. A refusal at (1) changes no world state; a failure at (2) or (3) makes the engine unusable. In both cases the core retires the engine and replays from frame 0 | Salvage after a failed physics restore runs on but is not exact (`physics_savestate_restore.cpp`, salvage); the spike saw crashes and heap corruption at (2). |
| Interval | One state per 2 s of game time (264, 480 or 528 frames at 132, 240, 264 fps); none before the level is built | The maintainer's default; section 5.6 for the first state. |
| Budget | Per engine 256 MB of states by default, lowered by the core so that all engines together stay under the session budget (7); over the budget the state whose removal leaves the smallest gap goes first. The numbers are fixed after S1 measures a complete state | 0.66-0.79 MB per state measured for the spike's subset; the complete state is larger (7). |
| Default | On (a state every 2 s of game time), behind a switch (the user setting `snapshots`, the CLI's `--snapshots`, Settings in the GUI) that turns them off | The maintainer's rule (design 8.5): off until the full gate (13) passed on the engines that ship (section "Built"), then on in its own commit (step S7). With snapshots off the core sends no snapshot message and every behaviour is as before. |
| Flavours | x64soft and render get snapshots; the Game View uses them for seeks (the picture gate G6 passed in step S2). x86p2002 has none: it does not advertise them and answers a restore with a refusal, and a refused restore forward stays refused (the caller plays forward or replays) | The 2002 DLL's state is not reachable. |
| Protocol | No change of `BTS_PROTO_VERSION`. The snapshot messages live in a new header `proto/bts_snapshot.h` (the maintainer's answer to question 1), versioned on its own like `bts_retail.h` and the view block, and are used only with an engine that advertises them in HELLO | The retail mod checks the protocol version in the shared block and in HELLO (`mod/src/channel.cpp`, `mod/src/player.cpp`) and its build id hashes `proto/bts_proto.h` (`mod/build/build_mod.py`); a bump or an edit of that file would force the mod's rebuild and re-gate in the middle of the retail work. |
| One engine change | One host and header change, one rebuild of all three flavours, one re-gate | Every engine build id hashes the patches, `engine/host/*` and the proto headers the host compiles (`engine/build/build_engine.py`, `host_files`); doing it twice re-gates twice. |

## In the engine's memory: reCK2's snapshots (2026-12-30)

One service saves the world for every program that uses reCK2: `CKSnapshotManager` (`reck2/CKSnapshotManager.h`, in
reCK2's `docs/snapshots.md`). It holds the scripts, the objects, the physics and, for the render engine, the pictures'
state. The Studio adds one support to it, `Studio Host State`: the next input frame, the clock, the event cursor, the score,
the ball and level marks, the record's run and `rand`. `engine/host/studio_saves.h/.cpp` only decides when a snapshot
is taken and which one goes.

- **When.** The first as soon as the level is ready (frame 142 on SR01), then one every 2 s of game time. One that is
  due while objects wait for their deletion is taken on the next frame.
- **Budget.** The bytes the service reports for all snapshots of this engine, 512 MiB by default. Over it, the snapshot
  goes whose two neighbors are then the closest together; on a tie the earlier one. The first and the newest stay.
- **Which frames.** The snapshot of frame `s` was taken before frame `s` was played and depends on the input frames
  `[0, s)`. An edit whose first changed frame is `k` therefore drops the snapshots after `k` and keeps the one of `k`.
- **A jump** goes to the newest snapshot at or before the wanted frame. The service checks everything before it changes
  anything: a refusal names the reason and leaves the world as it was. When a load fails after that, or the world taken
  again differs from the snapshot, the engine is lost: it refuses every later run and restore, drops its snapshots and
  leaves the process without tearing the level down.
- **Lifetime.** Nothing is written to a file. The timeline's engine and the Game View's are two processes, and each
  keeps its own.
- **Messages.** `proto/bts_snapshot.h`, version 3 (`proto/README.md`): HELLO's `BTS_ENGINE_SNAPSHOTS_HELD` and
  `BTS_MSG_SNAP_*`. An engine that keeps snapshots this way does not set `BTS_ENGINE_SNAPSHOTS`; it logs and ignores a
  CONFIG about files and refuses their RESTORE.
- **Batch.** `--snapshots MS`, `--snapshot-budget MB` and the gate's `--ss-gate`, `--ss-states`, `--ss-witness`,
  `--ss-edit*` and `--ss-pictures` work with both systems. The options about parts, files and faults on purpose
  (`--ss-omit`, `--ss-corrupt`, `--ss-export`, `--ss-census`, `--ss-cold*`, `--ss-dump`, `--ss-keep-render`) belong to
  the older one. Batch runs need `--interpret` or a script library, as without snapshots.

The gates are those of section 13. `gate_snapshot.py` takes the engine's options for every run in `--host-args`, and
one of its edits always starts at a snapshot's own frame. `drive_host.py` checks the messages, and with `--view` the
picture after a jump, once with ghosts and a freely placed camera.

## The store: snapshots as files, shared by every engine, kept between sessions (2026-12-10)

Until here a snapshot lived in the engine process that took it: each engine held its own, another engine could not use
them, and they were gone with the process. Now a snapshot is a file in one folder. Every engine of every session
writes its snapshots there and restores from there, whichever engine wrote them; the folder outlives the program, so a
record opened again is not played from frame 0; a record that is closed has its snapshots in one compressed file; and
the folder is held to a size by removing what was used longest ago. This section is the design as built. Of the
sections below it replaces 7 (the store inside the engine, the per-engine budget), the fields of 9 (see
`proto/bts_snapshot.h` and `proto/README.md`, snapshot version 2), and in 10 and 11 the rules that follow from states
belonging to one engine: the home engine as the only one that can restore, `drop_after` and the stale mark, the
budget's thinning in the engine. What a state holds (4, 5), how it is captured, checked, applied and verified (6), the
checks of a continued run (10) and the gates' rules stay.

### Loose files while a record is open, one pack while it is closed

While a record is open each of its snapshots is a file of its own, as the engine wrote it, uncompressed. A snapshot
is written once and never changed, so a file each needs no allocator and no lock between the processes that write
and read at the same time; removing one is removing a file; a write that is cut short is one file that does not
parse. An engine reads a file through a mapping (`studio_ipc::mapped_file`): the bytes it reads are the system's
file cache, in memory once however many engines read them. The mapping lasts for the read only, since everything a
state keeps is copied out of it, so no file stays open or mapped and any file can be removed at any time. The handle
counts of the program and of its engines stay the same while 135 snapshots are written (measured).

When the record is closed (its session ends) the snapshots its input fits, their trace files and the level's surface
files become one file, the record's pack: one zstd stream (level 1, long-distance matching, a 16 MB window) over the
files' bytes, the surfaces first, then the snapshots in the order of their frames. Neighbouring snapshots are mostly
the same bytes a few megabytes apart, and that is what the long matcher finds. The loose files of a world go when no
session or view uses the world any more. Opening a record (its first simulation in a session) unpacks every pack of
its world that holds a snapshot its input fits, into loose files again.

The folder is `<settings folder>/snapshots` unless the setting `snapshot_dir` or `bts_session_options.snapshot_dir`
names another; its path may hold any characters (the core names it in UTF-8 and the engine opens it as such). In it:

| File | Written by | Holds |
|---|---|---|
| `<world>-<slot>.pack` | the core, when a record is closed | a header, the table of its files (name, size), one zstd stream of their bytes |
| `<world>/` | | a world's loose files, while a session or a view uses the world: |
| `<world>/<world>-<frame>-<input>.snap` | an engine (as `<tag>-<n>.snap`, then renamed by the core) | the build id, the state (6.2) with the names of its objects made after the first state, and the births its world has seen |
| `<world>/<world>-<frame>-<input>.trc` | the core | the trace records of the frames from the snapshot before this one up to it, deflated |
| `<world>/surface-<hash>-<size>.bin` | an engine | one collision surface's bytes, named by their hash: the snapshots of a level share them |

On the longest reference (HS12, 65 243 frames, 135 snapshots) an open record is 358 MB in 355 files: 135 snapshots
of 2.55 MB, 135 trace files of 0.07 MB and the level's 85 surfaces, 4.1 MB together. Closed it is one file of
19.5 MB, written in about 0.25 s. (Compressing each snapshot alone, the form before this one, gave 95 MB in 355
files; with the surfaces in every file and no compression it was 886 MB.)

The slot is the pack's place: a hash of the record's `.tas` path, or of its name when it has no file, so a record
has one pack. It carries no meaning. What a pack's snapshots are valid for is in their names (the next point), a
record takes what fits it from every pack of its world, and two records that share a slot (the same name and no
file) take the pack from each other, which costs the one that lost it a replay of what they do not share. A close
writes the pack only when it would differ from the one there, and removes it when no snapshot fits the record any
more.

A close keeps what fits the record then. The snapshots of an input the record no longer has (those after an edit's
frame) stay loose while the record is open, so an undo finds them, and go with the loose files. A program that ends
without closing leaves its loose files and no new pack; the next session takes them as they are and packs them at
its close. A pack that is cut short serves the files that unpack whole.

### What a snapshot is valid for is its name

`world`: a hash of the engine executable (its path, size and time), the game files (the names, sizes and times of
the game folder's top files and of `3D Entities`), the backend, the extra engine arguments, and what the record
loads (level, ball order, quirks). `frame`: s. `input`: a hash of the input frames [0, s). A record fits a snapshot
when all three are its own, so:

- nothing is ever invalidated. An edit at frame k changes the input hash of every frame after k: the snapshots
  after k no longer fit the record, the ones at or before k still do, and nothing is told to any engine;
- two records with the same beginning (a record and its edited copy, the same `.tas` in two projects) share the
  snapshots of that beginning;
- another engine build, another game folder or changed game files fit nothing, and the file itself names its build:
  an engine refuses another build's.

The core is the only index (`core/src/snapstore.*`): it scans the folder once per process and folder, and asks it
"which snapshots fit this input" by hashing the input once. An engine never looks into the folder.

### Any engine restores any file

A file holds no address. What a state held that only its own process could read was given another form (the list is
in "Check: a snapshot read by another process" at the end): messages and sound sources are made again from the
state's parts, render callbacks are written as what they are, the physics blob travels without its environment
identity, the birth log travels in the file, handle values are left out (a handled block is reset and made again
from its image), and a restore forward makes the objects the game made after the level's start.

A state is stored as its difference to the engine's first state. In store mode every engine takes that first state
at the first frame boundary after the level has started, whatever the interval, and keeps it to itself; two engines
that played the same input up to there have equal first states, and a file says which one it is stored against.
RESTORE on an engine that has just loaded therefore plays the level's first frames itself (114 to 309 on the
references), takes its first state, and then restores the file.

### The core's side

- **A run's states.** The engine reports each file it wrote (SAVED). The core names it by the record's world, the
  frame and the input before it, and writes the trace records since the snapshot before it beside it. A run whose
  input is no longer the record's (an edit behind the playhead cancelled it) leaves files that fit nothing: they are
  removed.
- **A run's start** (`bts_session::start`). The newest snapshot that fits the record at or before the trace's valid
  frames is restored and the run plays from there: on the record's home engine if it is alive (it has the level
  loaded), else on a spare or a new engine, which loads the level first. The home engines are now only that: engines
  kept with a level loaded (`snapshot_homes`), not the holders of the states.
- **A record's first simulation.** The store may hold its snapshots from an earlier session, or from another record
  with the same beginning. The trace up to the last snapshot whose trace files join without a gap is read from the
  store, that snapshot is restored (its events come with it: the engine publishes the events of every frame before
  the state), and only the frames after it are played. On HS12 this takes 1.0 to 1.2 s for the whole command
  (engine start, level load, restore, the last frames) against 12.7 s played from frame 0.
- **A restore that does not succeed.** A refused or lost snapshot is removed from the store, and the next run of the
  record plays from frame 0 once (not the next older snapshot at once: a refusal may be the engine's, not the
  file's). A lost restore turns the record's snapshots off for the session, as before.
- **The Game View** uses the same store through its render engine. Its files are its own: the world's hash holds the
  executable (and a custom map's hash, as the session's does), and a file names its engine build, which another
  build refuses, so a render engine's and a pool engine's snapshots never fit each other. Like a session, the view
  keeps the trace records since the state before beside each state, unpacks a record's pack when it shows the record
  and packs the record's states when it shows another or closes, so a later view, also in a later run of the
  program, continues from them (section 11).

### The folder's size

`snapshot_budget_mb` (default 1024) is the size of the folder, packs and loose files together, for all records and
sessions. An open record takes many times its pack (HS12: 358 MB against 19.5 MB), so the default holds two long
records open at once and some fifty of HS12's length closed. Over the size, what was used longest ago goes:

- a pack goes whole, unless a session or view uses its world; its record then plays from frame 0 again;
- loose snapshots go one at a time. Looking up a record's snapshots marks them all as used at that moment. Where
  several were last used together (one record's), the one goes whose loss leaves the smallest gap between its
  neighbours, never the first or the last of them: what stays is spread over the record. The trace records of a
  snapshot that goes are joined to those of the snapshots whose trace started at it, so the trace up to a later
  snapshot stays whole, as long as the two trace files together (as stored, deflated) are smaller than that
  snapshot's file; a folder too small for a record's trace keeps snapshots and lets trace go. A snapshot being restored is not removed.

Nothing in the folder that is not the store's is touched: the scan reads the packs and the worlds' folders and
removes only half-written packs and, inside a world's folder, files no snapshot belongs to.

### Gates (2026-12-10)

Engines `bts-x64soft-ba5ba279-14b8ba71`, `bts-render-ba5ba279-36263ec8` and `bts-x86p2002-ba5ba279-479d28b9`,
built from the final host sources on the kept source trees, Windows x64. (The engines of the form before this
one, with a compressed file per snapshot and no pack, `...-9da86f4a`, `...-7579c3aa` and `...-ba992c7e`, passed the
same gates with the same counts.)

- `engine/tools/gate_snapshot_files.py` (one process plays a record and writes every state; a fresh process plays
  to its first state, restores one file and plays to the end; a third restores a state the second took): x64soft,
  all 37 references, every 4th state: 586 of 586 restores equal to the straight run from the state to the end
  (records, events, end), 581 chains equal. The 5 restores without a chain are of a record's last state, after
  which the second process takes none. Render, 3 records, every 6th state: 23 of 23, 23 chains.
- `engine/tools/gate_snapshot.py` (the gates of 13 in one process, the engine's own store in memory): x64soft, 6
  records of 6 levels with `--g4 --edits 2`: read only equal, 484 restores (472 played to the end and equal, 12
  restored and not played, the first half of a restore forward; none refused, lost or differing), 12 edits and 6
  stale cases equal to their runs from frame 0. Render with `--pictures` on SR01: 46 restores, 44 played and
  equal, 1 328 pictures compared, none differing.
- `engine/tools/drive_host.py` on SR01, the messages of version 2: x64soft 37 of 37 checks (a second engine
  process restoring the first's file among them), render 50 of 50 with the view session, x86p2002 22 of 22 (no
  snapshot bit, a RESTORE refused).
- Through the program, each record in a fresh folder that is packed when its session ends:
  `scripts/gate_reference.py` on x64soft, all 37: PASS 37/37 (CLI = batch 37/37, retail 32/32 judged, HS 32/32); on
  x86p2002 with `--backend phys2002`, 6 records: PASS 6/6. `scripts/gate_edits.py`, 6 records, 3 edits each: 18 of
  18 equal, all 18 continued from a stored snapshot, `verify` passed on each.
- The test suite (the fake engine speaks version 2): a folder holds loose files while a session is open and one
  pack after it closed; a later session unpacks it, gets its trace from it and plays only what follows; a pack that
  nothing changed is not written again; a record of the same name takes the slot; the loose files stay while a
  second session uses the world; a folder left by a program that did not close; a pack cut in half; eviction of
  loose snapshots; a refused, a lost and an unanswered restore. The reason table's check passes.
- By hand, HS12 through the CLI, the machine otherwise idle: the first session 14.65 s (12.5 s with snapshots off:
  about 14 ms a snapshot and 0.25 s for the pack), leaving one file of 19.5 MB; a later process 1.25 to 1.43 s
  (unpack, restore of frame 64 801 in 235 ms with the level's first frames, the last frames played), the same
  TraceHash. With a compressed file per snapshot the later process took 0.98 s: unpacking the whole record costs
  about 0.3 s here. A folder whose path holds Chinese characters and a space: the same (before this, the engine
  could not open such a folder and kept no snapshot, silently).
- The GUI, hidden, twice on one folder with seeks to 9 000, 3 000, 8 000 and 2 000: every picture exact; after
  each run the folder holds the record's pack alone (5.3 MB for SR01; the view's files are gone with the view); the
  second run continued SR01 from the stored snapshot of frame 20 065 (0.13 s against 2.62 s).
- Linux (the build image; GUI and tests on, zstd built in; no engine): builds without errors and the test suite
  passes twice, its temporary folder on the container's disk.
- Not run: the engines and their gates on Linux (no Linux engine of this version was built); `gate_snapshot.py` on
  the other 31 records and the render gates beyond the records named; the removal of a pack for size (the tests'
  snapshots are too small to fill a folder with packs); two programs on one folder.

### Not built

- The render engine and the pool engines share no file, and removing the build check would not make them. A trial
  (2026-12-10, SR01, a copy of each file stamped with the reader's build id, three states per direction): x64soft to
  render with and without a rasterizer, render to x64soft from both, and a drawing render engine to the same
  executable without a rasterizer are all refused, "the snapshot is stored against another first state": the object
  table, the class lists or the set of objects with pictures at the first state differ between the flavours and
  between drawing and not drawing, and a state is a difference to that first state. The states differ too: at frame
  20 065 a drawing engine's holds 3.99 MB against 1.49 MB, of which 2.5 MB is mesh geometry only a drawing engine
  changes (`meshes` 2 529 110 bytes against 24 512; `render_lists` 1 178 against 698). What the two engines do share
  is the input and the trace: the Game View checks every record its engine plays against the session's.
- The 2002 backend keeps no snapshots, as before.
- A snapshot costs more to take than when it stayed in the engine's memory: it is written (about 14 ms each on HS12
  against 7.5 ms), and a close packs (0.25 s for HS12).
- Opening a record unpacks its whole pack, not only the snapshot the run continues from: 0.3 s for HS12.
- A record removed from its project while the session is open is not packed; its loose snapshots go with the rest.
- The pack of a record whose file was renamed or deleted stays until the folder's size removes it.
- Two programs using one folder at the same time do not know of each other: one that closes removes the loose
  files of a world the other still uses. The other's next restore is refused and its record plays from frame 0.
- At startup with older settings, the GUI offers to delete all store files in the old settings' snapshot folder.
  Before any session opens, `bts_snapshot_store_size` and `bts_snapshot_store_clear` use the names of packs, loose
  snapshots, traces, surfaces and their temporary files. They skip links and leave unrelated files alone.
  A file that cannot be deleted stays, and the GUI logs the error and continues. Only playback rebuilds snapshots.

## 2. What the evidence says

**BallanceMMO's snapshot** (`BallanceMMOCommon/include/physics/physics_savestate.hpp`, format 3): `get_savestate`
/ `set_savestate` capture and restore the whole IVP environment and part of physics_RT (clock, gravity, delta, IVP
seed, the deterministic `Random` state used by the patched Random blocks, the movable list, every core, synapse,
contact, friction system, mindist and time event, and each physicalized entity's world matrix). It is compiled into
the Studio's engines (`-DBMMO_PHYSICS_PORTABLE_MATH=ON` in `build_engine.py`, so `IVP_PORTABLE_BMMO` and IVP's friend
declarations are present) and `studio_host.cpp` already includes `physics_savestate_internal.hpp`. Its restore never
creates or destroys a body, refuses any PreSimulate-queue difference even in lenient mode, keeps the time factor live,
writes a physicalized entity's CK world matrix only where it differs from the record
(`physics_savestate_restore.cpp:1809-1835`), and refuses another environment. The script half
(`game/script_replay.hpp`) captures only the mechanism scripts, three data-array cells, five behaviour flags, IO bits
and non-opaque parameter bytes, and cannot clear an in-flight delayed link. It was built to rewind at most 48 ticks
and replay to the present; a TAS restore goes back any distance and stays.

**The spike** (a copy of `engine/host/`, batch mode, capture after frame A, restore after frame B, play to the end,
compare every record and event from A + 1 with the straight run):

| Carrier | Result |
|---|---|
| a: physics blob only | No-op (A = B) identical, and a fresh capture after the restore equals the saved blob byte for byte. Any window: the first differing frame is A + 1 (game time, SR, points, camera); the ball stays identical on SR01 5000:5200. A window over the SR start (500:1000): `set_savestate` refuses ("the PreSimulate queue differs"). |
| c: `CKSaveObjectState` of every object | No-op crashes in the continuation (class 2dEntity). 95 saves fault. 51 644 chunks, 16 712 800 bytes, capture 24-28 ms, restore 43-45 ms. |
| d (best): raw CK run-time data + handlers + bodies + queue + blob + host members | 25 of 26 pairs identical to the end on SR01, SR09, HS01 and HS12: open rolling, checkpoints and sector changes, extra points and lives, both trafo directions, death and respawn, pause, the SR start, jumps of 16 000 and 10 000 frames. The 26th (SR01 50:1000, A before the level is built) crashes inside the restore. |

Measured cost of d: blob 76-90 KB and raw CK data 572 580 bytes (level 1) / 699 884 bytes (level 12) per state;
capture 7.0 ms (51 739 objects) and 8.9 ms (63 424 objects); restore 6.2 and 7.9 ms. A capture every 528 frames on
SR01 gives 8 795-8 874 frames/s against 9 733-10 372 without (same trace hash `9457cc005e379549`), about 10-15 %.

What the spike did **not** carry, read from its code: each graph's delayed-link list (`BehaviorGraphData::m_Links`),
group and scene membership, the physics time factor and gravity, the null input manager's key edges, the sound state,
the CRT `rand()` state, `headless_engine::ticks_`, 2D entities and materials, the behaviour manager's executed list,
the render manager's moved list, the inverse world matrices and boxes of entities, and every object created or
destroyed between A and B (it only counted them). It restored entities through the API (`SetParent`, `SetFlags`,
`SetMoveableFlags`, `SetLocalMatrix`, then `SetWorldMatrix` where the world differed) and revived bodies with two
`SetWorldMatrix` calls around the physicalize; section 6.3 shows why both leave residue. The trace did not show these
gaps in 25 runs; a state dump at frame 7950 after 7700:7900 still differed from the straight run's in 91 lines
(hit-sound block parameters, link old flags, `VX_MOVEABLE` cache bits on floors, the sky entity's flag). The design
carries all of them or refuses (section 4), and the gate compares states and an independent witness, not only traces
(13).

## 3. CKStateChunk and the engine's own save and load (the maintainer's question)

**Answer: no, not for the state of live objects. Yes, narrowly: for parameter values that own heap memory, and as a
read-only witness in the gate.**

What the engine offers. `CKSaveObjectState(obj, flags)` is `obj->Save(nullptr, flags)` and `CKReadObjectState(obj,
chunk)` is `obj->Load(chunk, nullptr)` (`CK2/src/CKGlobals.cpp`): no `PreSave`, no `PostLoad`, no id remap. A scene's
initial conditions are the same call with `CK_STATESAVE_ALL` (`CKScene.cpp`, and `TT_Toolbox_RT/Behaviors/SaveIC.cpp`),
and the game's "Restore IC" / "TT Restore IC" blocks are `CKReadObjectState` of those chunks
(`Narratives/Behaviors/RestoreIC.cpp`, `TT_Toolbox_RT/Behaviors/RestoreIC.cpp`). So ICs carry exactly what the chunks
carry. The game uses them at a level reset for entity pose, visibility and materials only; script state is reset with
"Activate Script (reset)" and arrays by Set Cell (read in BallanceMMO's level-reset notes, not run here).

What a memory-mode chunk carries, class by class (read in code; Ballanced `Source/CK2/src`, `RenderEngine/src`):

| Class | Save without a file | Load into a live object | Evidence that it matters |
|---|---|---|---|
| CKObject | visibility bits only | safe | |
| CKBeObject | attributes only; scripts, priority, waiting flag only with a file | attributes added since are never removed | |
| CKBehavior | visibility, sub-behaviour chunks, a graph's local parameters; for a building block it returns before its locals (the memory-mode branch, `CKBehavior.cpp:1692`); no flags, no IO bits, no delayed links | loads in place and fires `CKM_BEHAVIORREADSTATE` on every behaviour | |
| CKBehaviorLink | delay and initial delay, IO ids; not the old flags | takes itself off its input IO's link list; only `PostLoad` puts it back, and nothing calls it | no-op changes points at frame 5026 |
| CKParameterOut | the value | `SetValue` → `DataChanged` copies the value into every destination | no-op changes `camera_pos` at 5001 |
| CKDataArray | every cell | `DataDelete(TRUE)` frees every row and makes new parameter cells with new ids | 64 parameters missing after a round trip |
| CKScene | its object list (no dynamic or private objects) | `RemoveAllObjects` drops every descriptor and its IC | no-op: sector stays 2 at 11755 |
| RCK3dEntity / 3dObject | the world matrix as float rows | recomputes the local matrix from the parent's inverse | no-op: `camera_dir` 1 ulp off at 5008 |
| CK2dEntity | flags, rects, material, parent | not read fully | no-op crashes the continuation |
| any static object | a reference to a dynamic object is written as 0 (`CKStateChunk.cpp`, `WriteObject`) | | the level builder's copies are dynamic |

No chunk carries any manager: the behaviour manager's object order, executed list and next-frame table, message waits
and last-frame messages, the time manager, the id allocator, the input state, the sound minions, `rand()`.

Where chunks are still the right tool:

1. A parameter whose type has a `CreateDefaultFunction`, `DeleteFunction` or `SaveLoadFunction`
   (`CKParameterTypeDesc`, `CK2/include/CKDefines.h`) owns memory its raw bytes only point to. Its value is captured
   by the type's `SaveLoadFunction` into a `CKStateChunk` and restored by the same function, written into the
   parameter's own buffer without `SetValue` (so no propagation). The type census (S1) found these types with a create
   or delete function and a save function: Collection (`CKPGUID_OBJECTARRAY`), 2D Curve, Floor and the four
   dependency-option types; State Chunk cannot be made at all. As built, none of them is restored from a chunk: a
   collection is carried as its id list and written back into its own array (its type's load did not give the value
   back through a chunk made from a buffer); 2D Curve and Floor values are captured through their save function and
   compared, and a change since the state refuses the restore (no run has shown their load to be exact); dependency
   options are settings whose values (flags and per-class options) are checked, and a change refuses the restore. The
   dependency-option and structure save functions cannot be called at all: `CKDependenciesSaver` and `CKStructSaver`
   make their chunk with `CreateCKStateChunk(nullptr)`, which picks the copying overload and reads a null chunk
   (`CK2/src/CKCallbackFunctions.cpp:465`, `:744`); this is the cause of the spike's 95 save faults. A structure's
   bytes are the ids of its member parameters: plain.
2. In the gate, `CKSaveObjectState(o, CK_STATESAVE_ALL)` of every object, hashed (also per identifier section of the
   chunk, so a difference names the section), compared between the straight run and a continuation at the same frame
   in the same process (G2b), together with a hand-written dump of every 3D entity's members and scene-graph node
   (pointers as CK ids). It sees world matrices, attributes, data arrays, scene lists, link delays and mesh data through
   code this design did not write, so it can catch an item missing from the inventory. A fixed structural rule leaves
   out: parameters of the unsaveable types (above), the address and buffer locals (`POINTER`, `VOIDBUF`) of blocks
   the opaque table calls handled (their handler carries what they point at in its own part of the comparison form),
   objects whose save reaches an unsaveable parameter, and behaviours (a building block's memory save holds no run
   state; a graph's holds its sub-behaviours' and locals' chunks). Every other address or buffer parameter is
   witnessed. The skipped count is reported per run (`witness_skipped` in `ss_states.json`).
   - **Not read only as found.** `CKSaveObjectState` of a 3D entity sets a bit of `m_3dEntityFlags` (0x00100000 on
     TT_Sky_Entity at its first save); the witness puts each entity's flags back after its save.
   - **Not reproducible as found.** A chunk pads a string or buffer to whole DWORDs, and `CKStateChunk::CheckSize`
     grows its buffer with `new int[]` without clearing it, so the padding held heap bytes; TT Sky's On path filled its
     struct without clearing it, so its projection matrix held stack bytes. Two witnesses of one world differed on 55-63
     ids. Patch 0009 zeroes both (8.1). The witness is now taken twice at every kept capture and must be equal
     (`witness_unstable`), and every capture is taken again after the witness and must be equal
     (`witness_changed_world`): the state bytes are not comparable between processes (the blob holds its
     environment's identity, and the entity, 2D and particle parts hold bytes that differ between two processes for one
     record), so G0's "the witness
     changes nothing" is checked inside the process.

## 4. State inventory

Carrier: **blob** = BallanceMMO's physics snapshot; **raw** = copied data members (by CK id, through the access
patch, 8.1, or public members); **API** = public calls; **chunk** = a type's own save function; **handler** =
hand-written; **host** = Studio host members; **check** = compared at restore and refused on a difference (not
restored); **live** = left as it is, not compared. Phase: the restore phase of 6.3 (X first, T teardown, C CK, P
physics, E final raw write, H host). Spike: whether the spike carried it in its identical runs.

| # | Item | Owner (file) | Carrier | Phase | Basis | Spike |
|---|---|---|---|---|---|---|
| 1 | IVP environment: clock, cores, synapses, contacts, friction, mindists, time events, units, overlap tree, caches, IVP seed, BMMO `Random` state, movable list, physicalized entities' world matrices | `physics_savestate_*.cpp` | blob | P5 | blob identical after a no-op; every identical pair | yes |
| 2 | Time factor and gravity | `CKIpionManager` | API `get/set_physics_globals` (bridge v28) | P4 | the blob keeps the factor live (`restore.cpp` clock step) and asserts the gravity in strict mode; the pause sets factor 0. On SR01 the write never changes anything (factor 0.002, gravity (0, -20, 0) throughout), so it is exercised by a test switch (`--ss-test globals@...`, 8.4): with both changed between frames 6000 and 10000, every state restores equal with the witness, and without the write a state inside the window loses the engine (gravity: the blob's strict check; the factor alone: the verify) | no |
| 3 | PreSimulate queue | `CKIpionManager` | API `callbacks_get` / `callbacks_rebuild` | P3 | refused restore without it (SR01 500:1000) | yes |
| 4 | Body set: bodies born after s, bodies dead since s | physics_RT, Physicalize blocks | handler: `unphysicalize`; revive by `physicalize(name, recipe, group)` from a birth log of the physics event log's `recipe` entries. The event-log listener is installed after the boot and before `load_level`, so every level body's recipe is known (the spike installed it after the load) | T2, P1 | 21 destroyed and 4 revived on SR01 2000:18000, 36 destroyed on HS12 30000:40000, identical; the listener left the trace hash unchanged (installed after the load; the earlier install point is checked by G0). Physicalize creates no CK object (no `CreateObject` or `CopyObject` in `BuildingBlocks/physics_RT`, grep), so P1 leaves the allocator alone. The body set is compared sorted: `m_PhysicsObjects`' order is its hash layout, and the game only finds, counts and clears it. A body alive at s and now whose life began after s (a sector reset, a ball changed back) is another life: it is taken away and made again from the state's birth. The event log keeps at most 256 KB and is drained every tick of the level build; the birth log is never cut (a restore forward needs it) | yes |
| 4b | Named collision surfaces: the physics' cache of compiled surfaces by a Physicalize's surface name (`m_CollisionSurfaces`, owned through `m_CollisionSurfaceOwners`) | `CKIpionManager` (public members) | handler: per name a birth has used, the compact surface's bytes, shared between the states that hold the same bytes; a surface's identity is its bytes, compared byte for byte (`surface_live`, `same_surface_bytes`): a capture compares the live bytes with those the name had at the last capture and labels (FNV-1a) and copies only bytes it has not seen, the check of a restore compares the state's bytes with the live surface, and two states compare their bytes; at T2b a name the cache gained after s is dropped (`RemoveCollisionSurface`), and a name whose surface is gone or another is made again from the state's bytes as Physicalize adds one it built (`IVP_SurfaceManager_Polygon`, `AddCollisionSurface`), before P1's Physicalize finds it by name; refused at the check when a body the restore leaves alive names a surface that changed, or a body it makes again names one made after s; compared | T2b | `CKIpionManager::Physicalize` looks the surface up by name and builds it only on a miss, from the scale of the entity's local matrix as it stands then (`PhysicsScaleFromMatrix`), so a surface built at another frame differs in the last bits of its vertices. Measured: HS11_6040_2_59_745 with the up arrow held on frames 6558-6607 turns wood to paper at 7735 (the record at 7715); restored at state 6337 from a world that had made `Ball_Paper` at 7716, the paper ball kept the cached surface of 7716 and the run differed from its run from 0 at 7783 (`ball_matrix`), the physics blob equal at 7736 and the paper ball's contact distances different in the last bits at 7762; with the drop it is byte-equal, and so is HS02_5885_1_57_481's edit at 12864 (the paper ball made at 14187). Restores forward need the state's bytes: a body made again from its birth builds other bytes when the cache held the surface of an earlier life (HS09, measured: the verify found the difference). The compact surface holds offsets, no pointers (`ivp_compact_surface.hxx`). Names: the surface names of the birth log's recipes; `Physicalize` is the only caller of `AddCollisionSurface` in physics_RT (grep), and every Physicalize is a birth. The FNV-1a is only a label: the pool's key and the text of `--ss-dump` | no |
| 5 | Blocks that acquired an IVP handle since s | physics_RT blocks (Set Physics Slider, Ball Joint, Hinge, SetPhysicsForce) | handler: `CKM_BEHAVIORRESET` before the bodies go, also on a spring, joint or force block whose handle is the state's but whose body the restore takes away or makes again (made again at P2). A spring or constraint whose body is already gone went with it: only its address is cleared. Handler blocks whose handle address changed are reset; handles are compared by block id | T1 | without it 0xC0000374 heap corruption (SR01 7700:7900, SR09 2200:2500, HS12 30000:40000); a force controller outlives its body's core detached (`PhysicsForce.cpp`, `core_is_going_to_be_deleted_event` only clears `m_Core`), so writing the stored force into it left the new core without its controller and `set_savestate` refused ("no live controller") | yes (measured fix, not derived) |
| 6 | Force controllers, joint constraints, springs | physics_RT blocks | API `force_block_get/set`, `joint_block_get/set`, images kept in the state (not in `script_replay`'s ledger of 8). A constraint made again is last among its cores' controllers, so its place (`order[]` of the joint image) is put back with `joint_blocks_order` after the joints are made; a joint holding the same constraint whose order differs only because others were made again is left to that call. Set Physics Spring keeps an `IVP_Actuator_Spring`, not an `IVP_Constraint`, so BallanceMMO's joint image is empty for it: accessors in `SetPhysicsSpring.cpp` (`BtsSpringGet / Release / Make`, patch 0009) carry its values and both anchors in object and core space, and a spring made again gets its anchors written back raw | P2 | spike; S1: restores made 150-153 springs again and continued equal; without the order call a restore was lost on "joint blocks" | yes |
| 7 | CK time manager: `m_MainTickCount`, `m_PlayTime`, `m_DeltaTime`, `m_Paused`, `m_TimeScaleFactor`, the limits | `CKTimeManager` (protected) | raw. `m_LastTime`, `m_CurrentTime`, `m_DeltaTimeFree` and the chronos: **live**, not compared | C1 | `PreProcess` sets `m_CurrentTime` from `m_StartupChrono` and `m_DeltaTimeFree` from it (`CKTimeManager.cpp:92-96`): wall clock. The clamped `m_DeltaTime` is the frame's delta because the engine sets min = max delta every tick (`headless_engine.cpp`, `tick`). `GetAbsoluteTime` is `m_PlayTime` (`CKTimeManager.h:121`) | partly |
| 8 | TT_Toolbox TimeManager `m_Timing`, `m_Time` | `TT_Toolbox_RT/TimeManager.h` | raw: `m_Timing` has no getter, so patch 0009 adds `friend class BtsCkAccess;` to the header | C1 | without it: points 970 vs 969 at 5001, `Elapsed Time` 757.6 ms off | yes (raw) |
| 9 | Behaviour `m_Flags` (whole word, `EXECUTEDLASTFRAME` included), last execution time, IO flags | `CKBehavior`, `CKBehaviorIO` (protected) | raw; behaviour flags written again at E | C3, E | spike part b; `EXECUTEDLASTFRAME` must agree with item 19's executed list (`CKBehavior.cpp:353-355`, `:2412-2415`; `CKBehaviorManager.cpp:213-220`). Last execution times are 0 while profiling is off (`CKContext.cpp`, `m_ProfilingEnabled = FALSE` at init) | yes (flags) |
| 10 | Link delay, initial delay, old flags | `CKBehaviorLink` (protected) | raw | C3 | spike part b | yes |
| 11 | Each graph's delayed-link list, in order | `BehaviorGraphData::m_Links` (`CKBehavior.cpp`, `CheckIOsActivation`) | raw, as link ids | C3 | a link flagged `CKBL_OLD_IN_DELAYED_LIST` but missing from the list never fires again (read in code) | **no** |
| 12 | Parameter values, fixed-size plain types (no create, delete, copy or save function) | `CKParameter` | raw bytes, `memcpy` into the existing buffer (no `SetValue`) | C4 | spike part b; BMMO's "script restore must not SetValue" | yes |
| 13 | Variable-size plain types (strings) | `CKParameter` | raw bytes; the buffer resized through the base `CKParameter::SetValue` only when the size differs | C4 | spike | yes |
| 14 | Types that own heap memory | `CKParameterTypeDesc` functions | Collection: its id list, written back into its own array; 2D Curve and Floor: their save function, a change since s refuses; dependency options: checked, a change refuses (section 3, point 1) | C4 | the type census (S1) | **no** |
| 15 | Opaque locals (`POINTER`, `VOIDBUF`) and the heap state behind them (`OBJECTARRAY` and `2DCURVE` are the heap types of item 14, not opaque) | blocks | by prototype, from a fixed table: **handled** (items 5, 6, 16, 32a-e, and the Calculator: it parses its expression into a node stack behind a local address and parses again only when its input differs from the parsed string it keeps, so a restore parses again where it changes that string, accessor `BtsCalculatorParse`, and the node stack is in the comparison form as values, `BtsCalculatorNodes`); **constant** (Op, Text Display, TT_TextureSine: their opaque bytes, addresses included, are in the comparison form and a change refuses the restore). A block of a prototype not in the table holding a set opaque local makes the state unrestorable (taken, marked, refused at restore) | — | census of blocks holding a set opaque local on the four records: Op 507, Particle Systems 47, Set Physics Hinge 16, SetPhysicsForce 9, Text Display 7, Calculator 6, Set Physics Slider 2, TT Extra 2, Set Physics Spring, TT Simple Shadow, TT Sky, TT_TextureSine 1 each (SR01). The Calculator was first called constant; the witness found it holding a later expression's node stack after a restore | partly |
| 16 | TT Extra small-ball list (previous positions decide pickups) | `TT_Gravity_RT/Behaviors/Extra.cpp` local "Smallballlist" | handler through accessor functions the access patch adds to `Extra.cpp` (the struct is private to that file); the list is carried whole, whatever its length (read in code: a fixed bound of 64 nodes would have lost the engine on a longer list), as are the contact manager's records (item 32d; read in code: a bound of 256 would have ended the run; no reference reached either bound) | C6 | without it "Couldn't execute the Extra" | yes (layout mirror) |
| 17 | BeObject waiting flag, priority, last execution time, last-frame messages | `CKBeObject` (protected) | raw; messages kept by reference (`AddRef`) | C5 | spike part m/b; Switch On Message reads them | yes |
| 18 | Message manager: wait lists per type, messages received this frame, last-frame objects | `CKMessageManager` (protected) | raw; a null wait list and an empty one are the same state | C5 | spike part m | yes |
| 19 | Behaviour manager: active object order `m_BeObjects`, next-frame table `m_BeObjectNextFrame`, executed list `m_Behaviors` | `CKBehaviorManager` (public members, `CKBehaviorManager.h:77-79`) | raw, by id | E | spike part a (order and table); order follows ids (`docs/engine.md` 9.1). `m_Behaviors` is not scratch at the capture point: `Execute` pushes a behaviour and sets its `EXECUTEDLASTFRAME` only when the bit is clear, and `PreProcess` clears the bit only on the list's members, so a stale bit from another timeline would never clear | order: yes; executed list: **no** |
| 20 | CK id allocator, class lists, dynamic list | `CKObjectManager` (public members) | raw | E | section 5 | **no** |
| 21 | Objects born since s / dead since s | `CKObjectManager`, `CKContext` | section 5 | T3, C2 | spike census: pause rebuilds `Menu_Pause_ShowHide`'s 10 parameter cells; life HUD copies, a shadow material | counted only |
| 22 | Data arrays: rows, cells, parameter cells (by id) | `CKDataArray` (public matrix) | raw; parameter cells per 12-14; a missing cell re-created at its old id (it first takes its old id off the free list and gets the array as its owner). `SetElementStringValue(null)` keeps the string, so an unset cell is freed directly; `AddRow` makes cells the restore destroys when the state does not hold them. A column whose type owns memory (a delete function) or is opaque marks the state unrestorable (none seen); a data array whose columns changed refuses at the check | C2 | spike part r | yes, without ids |
| 23a | 3D entity hierarchy: parent, children in order | `RCK3dEntity` (public members, `RenderEngine/include/RCK3dEntity.h`) | API `SetParent(p, TRUE)` only where the parent differs (keeps the scene-graph links right), in two passes (every such entity detached, then attached: `SetParent` refuses a cycle, which a one-pass order can meet); then each `m_Children` array whose order differs written raw | C7 | `SetParent` appends the child at the end of the new parent's list, so the order is not restored by the call; the game reparents piece frames at a ball's first explosion and in the tutorial (review) | no |
| 23b | 3D entities: `m_LocalMatrix`, `m_WorldMatrix`, `m_InverseWorldMatrix`, `m_MoveableFlags`, `m_3dEntityFlags`, the three boxes, `m_RenderExtents`; the scene-graph node's `m_Flags`, `m_Bbox`, `m_ChildToBeParsedCount`, `m_Priority`, `m_MaxPriority`, and the order of every node's children and of the root node's (`RCKRenderManager::m_SceneGraphRootNode`, the top-level entities: without it `m_Index` of a top-level entity differed at later states); `m_CurrentMesh` is compared, not written (a change loses the engine) | `RCK3dEntity`, `CKSceneGraphNode` (public) | raw, every 3D entity, after the physics | E | `SetLocalMatrix` and `SetWorldMatrix` clear `UPTODATE`, `WORLDALIGNED`, `INVERSEWORLDMATVALID`, set `HASMOVED` and add to the moved list (`CK3dEntity.cpp:2104-2119`, `:2173-2183`); `SetWorldMatrix` on a parented entity re-derives the local from the parent's inverse (`:2122-2129`), measured by BallanceMMO to round (`physics_savestate_restore.cpp:1816-1830`, `P_Modul_25_Bridge001`); `WorldPositionChanged` patches only the translation of a valid cached inverse in plain float (`:2263-2284`), while a fresh inverse is the x87-model `Vx3DInverseMatrix` (`:2788-2799`, `VxMath/src/VxMathX87Game.cpp`), so the cached inverse cannot be recomputed; it is read by `InverseTransform` and parent-relative locals | API only, residue seen |
| 23c | Render manager: moved list `m_MovedEntities` (order), last-frame entity list `m_Entities`; the root node's transparent-object list (`m_TransparentObjects`, by entity id, in order) and every scene-graph node's draw stamp `m_TimeFpsCalc` that is not 0 | `RCKRenderManager` (public, `RCKRenderManager.h:98`), `CKSceneGraph.h` | raw, by id | E | `PostProcess` sets `RESERVED2` on the list's members and `CleanMovedEntities` clears `HASMOVED` only on them (`CKRenderManager.cpp:346-351`, `:824-838`); the bits of 23b and this list must agree. The last-frame matrices are written by `SaveLastFrameMatrix` at the next `PreProcess` before any read (**assumption**, not read). The transparent list outlives a draw: a node seen again keeps its place, new ones are appended, and the next draw sorts with ties left in that order and drops the nodes it did not see (`CKSceneGraph.cpp`, `AddTransparentObject`, `SortTransparentObjects`); each listed node's `INTRANSPARENTLIST` flag is in its node scalars (23b), so the list must be the state's. Empty in the headless engine (read in code, not reached by a measured difference) | **no** |
| 24 | 2D entities (HUD): flags, rects, material, parent; the vertex and source rects `m_VtxPos`, `m_SrcRect` | `CK2dEntity` | raw where public, else API, then compared; the vertex and source rects are carried and written back but left out of the comparison form: only `UpdateExtents` writes them when the entity is drawn, and the constructor leaves them unset (`RenderEngine/src/CK2dEntity.cpp`), so a life-ball copy made again holds other bytes. A 2D entity whose homogeneous rect was made or dropped refuses at the check | C7, E | picture only (**assumption**); within RenderEngine the rects are read by `Pick` and the render path only, so that nothing in a headless run reads them is an **assumption** | **no** |
| 25 | Picture state the game changes at run time: materials (colours, texture ids, blend, filter, shade and fill modes, flags, alpha reference; the render callback compared, a change refuses), lights, cameras (lens, aspect, clip planes, target: the in-game target camera's lens section changes in play), textures (current slot, transparent colour, bitmap flags), scene environment (background, ambient, fog), meshes (flags, bounds, vertices, colours, faces, lines, weights, the material channels with their texture coordinates, and what drawing keeps in the mesh: its material groups by material, the active texture channels, each channel's face list; a geometry change, i.e. other vertex, colour, face, line or weight counts, refuses) | `RCKMaterial`, `RCKLight`, `RCKTargetLight`, `RCKCamera`, `RCKTargetCamera`, `RCKMesh` (friends, patch 0009), `CKScene`, `CKBitmapData` | raw by id. The engine keeps every object's picture record once, from its first state (the baseline, 3.7-4.4 MB on the four records), and a state keeps only the records that differ from it (SR01 24.5 KB of meshes, HS12 46.6 KB at the last state). Drawing changes a mesh's structure (G6, render flavour): TT Simple Shadow's pre-render callback adds and removes its material as a channel on the floors under the ball (`SimpleShadow.cpp`), and the first draw builds the material groups (`RCKMesh::CreateRenderGroups`: groups pruned, faces' material indices renumbered, channel face lists dropped). A mesh whose channels are not the state's gets them again through `RemoveChannel` / `AddChannel` (which keep the faces' channel masks); groups that are not the state's are made again as a loaded mesh holds them and, when the state's mesh was built for drawing, built again with `CreateRenderGroups` from the state's faces, then the record is written again; a build that does not give the state's groups loses the engine. Where the groups are the state's, their vertex copies are taken again (`CKVBuffer::Update`); the mesh's hardware buffer is marked for rebuilding, and a texture whose record is written loses its copy in video memory (`FreeVideoMemory`; the next draw uploads the state's slot). A mesh's material channels have no bound of their own: the stored count must fit the stored record (the bound of 16 channels the first build had, which refused every restore of a level with a mesh of more channels, had no basis and is gone) | C7 (after the shadow materials are made again; the material made again at its id is named in its class list at once, so the picture pass reaches it) | used blocks: Set Light Color (65 uses), Set Prelit Color (39), Texture Scroller (26), Set Current Slot, Set Fog (39), Set Background Color (review, from the blocks census); the reproducible witness found cameras, meshes' vertex section and flags, materials' data section and a light differing after restores without this item. Carried in every flavour so one capture serves both; its render-only effect in the render flavour is checked by G6. Measured in the render flavour with drawing before the fixes: the old structure check refused every restore across a mesh's first draw ("the geometry of the mesh A01_Floor_03_Mesh changed after the state", SR01) and across a shadow channel (A01_Floor_01_02_Mesh); a shadow material made again kept no texture because the picture pass did not see it (HS12 state 44641 lost on "materials: id 63464 TT_SimpleShadow Material") | **no** |
| 25b | Render callbacks of render objects (3D and 2D entities) and meshes: pre-render, render and post-render callbacks (function, argument, temporary flag) and whether a container exists at all | `RCKRenderObject::m_Callbacks` (protected: read through a member pointer of a derived class), `RCKMesh::m_RenderCallbacks`, `m_SubMeshCallbacks` | raw comparison of function and argument addresses (states never leave the process); where they differ the object's callbacks go (`RemoveAllCallbacks`, which also drops their temporary entries from the render manager) and the state's are added again through the container's own calls | C7 | a particle system shows its particles by adding its drawing as a post-render callback of its entity (`GeneralParticleSystem.cpp`, `ShowParticles`), and a render object without a mesh is drawn, its extents and frustum flags updated, only while it has a container (`RCK3dEntity::IsToBeRendered`); without it, SR01 restores before a checkpoint left `PC_TwoFlames_Flame_SmallB`'s render extents and node flags different at every later state (G2, render flavour with drawing) | **no** |
| 25c | Render contexts: ambient light, fog (mode, start, end, density, colour) and the attached camera, kept by the context's rendered scene and set by scripts directly (Set Fog, Set As Active Camera); the context's three callback containers (pre-render, which also holds the post-render callbacks drawn before the transparent objects; post-render; post-sprite), permanent and temporary entries | `RCKRenderContext` (`m_RenderedScene`, `m_PreRenderCallBacks`, `m_PostRenderCallBacks`, `m_PostSpriteRenderCallBacks`) | API getters and setters (`AttachViewpointToCamera` where the camera differs; the viewpoint's members are written again at E); the containers, whose class is not reachable from the host (its header needs the render engine's sources), are found through the render manager's public record of temporary callbacks: a probe is added to each as a temporary callback and taken away again at once; where one differs its callbacks go and the state's are added again through the container's own calls | C7 | measured: a permanent post-sprite callback present at SR03_1_46_066_240 state 1921 and removed later by the scripts stayed missing after a restore, and the first 1-3 pictures after restores to 1921, 3841 and 5281 differed in every pixel (up to 64 levels; SR08_1_59_626_264 the same at 10033, 11617, 13201), equal once this part was added. The fog, the ambient light and the attached camera were added first and did not change that result: carried by reading only | **no** |
| 26 | Group members, in order, and each BeObject's group bits | `CKGroup`, `CKBeObject::m_Groups` | API `Clear` + `AddObject` in order, then compared | C7 | Object Create of the Trafos and LifeBalls groups (Gameplay scripts) | **no** |
| 27 | Scene: descriptor flags; membership | `CKScene` (protected `m_SceneObjects`) | raw flags; membership: check, objects born since s left out | C7 | spike part s (flags) | flags only |
| 28 | Attributes: each BeObject's attribute list in order, and each attribute type's object lists in order | `CKAttributeManager` (`m_AttributeInfos`, lists through `GetAttributeListPtr` / `GetGlobalAttributeListPtr`), `CKBeObject::m_Attributes` | check, as ordered lists with the objects born since s removed (they leave at T3); the attribute parameters' values are item 12 | — | Gameplay_Ingame uses Set Attribute and Objects With Attribute Iterator (review), which iterates the per-type list, so order matters; refuse until the gate shows the need to restore | **no** |
| 29 | Object flags (`m_ObjectFlags`) | `CKObject` | raw | E | spike part o; API calls of phases T to P touch them | yes |
| 30 | Null input manager: keys, previous keys, toggled | `BallanceMMOServer/sim/null_managers.cpp` (private, anonymous namespace) | accessor functions the access patch adds | C8 | Key Event blocks read edges; the host writes only the keys | **no** |
| 31 | Sound: each `CKWaveSound`'s `m_State` (paused bit included), `m_CurrentTime`, `m_FadeTime`, `m_FinalGain`, positions and data counters; each null source's playing flag and position; the minion list `CKSoundManager::m_Minions` (original source, time stamp, the duplicated source's state) | `CK2/include/CKWaveSound.h:201-219`, `CKSoundManager.h:298` (protected), `null_managers.cpp` | raw for the wave sounds; the null manager's accessors read and write its sources and, as a subclass, `m_Minions`: at restore every live minion is released and the stored list rebuilt by duplicating the original source and writing the stored source state | C8 | Wave Player reads `IsPaused` to choose its outputs and runs in P_Modul MF scripts, Levelinit_build and Ball_LightningSphere (review); a null source's `playing` never clears unless stopped (`null_managers.cpp`, `Play`), so minions are never released by `ProcessMinions` (`CKSoundManager.cpp:93-102`); the minion time stamp is `GetAbsoluteTime` = `m_PlayTime`, deterministic, so it is compared. No ball effect shown (**assumption**) | **no** |
| 32a | Particle emitters: scalars and particle pools (list links stored as indices) | `TT_ParticleSystems_RT/ParticleEmitter.*`, `GeneralParticleSystem.cpp` | handler, every flavour (about half of a state: 1.10 MB of HS12's 2.37 MB). The CK objects the subclasses point at (`CurveEmitter::m_Curve`, `ObjectEmitter::m_Shape`) are copied as addresses: an object alive at a state is alive at the same address at the restore (the object-set check), so the address names the same object | C6 | emission draws `rand()` in the behaviour function, not the render callback (`ParticleEmitter.cpp` `AddParticles` uses `rand` / `RANDNUM`), so an emitter left live changes the number of draws and with it every later `rand` consumer. Each particle is copied whole with its padding set to zero (the 4 bytes before `prev` and the 4 at the end on 64-bit targets): a struct copy need not carry padding, and under clang it does not (2026-12-13, below) | **no** |
| 32b | TT Simple Shadow: its struct (material id, texture id, zoom, floors) and its material | `TT_Gravity_RT/Behaviors/SimpleShadow.cpp` | handler: struct by value; when the live struct is not the one of s, `CKM_BEHAVIORRESET` (which removes the floor channels, destroys the material and frees the struct), then a new struct with the stored values and a material made as the block makes it and moved to its old id (5.4) at C2, the struct at C6; floor mesh channels in the render flavour | T1, C2, C6 | the block makes "TT_SimpleShadow Material" each time its input 0 fires (the spike saw it born in 8 windows, e.g. HS12 8800:8950) | **no** |
| 32c | PhysicsCollDetection: the listener's last hit time `m_Time` and its attached body | `physics_RT/Behaviors/PhysicsCollisionDetection.cpp` | handler: `m_Time`; where the attachment differs, the handler makes the listener again (a body taken away and made again takes its listener with it) | C6, P2 | `m_Time` gates the hit outputs; the spike's 7950 dump differed in hit-sound parameters | **no** |
| 32d | PhysicsContinuousContact: each body's `PhysicsContactData` (delays, group outputs) | `PhysicsContinuousContact.cpp`, `PhysicsContact.*` | handler | C6 | as 32c; drives sounds only (**assumption**, BallanceMMO's IVP snapshot design) | **no** |
| 32e | TT Sky, TT_TextureSine | `TT_Toolbox_RT` | TT Sky: a handler in every flavour (accessor in `Sky.cpp`: its struct by ids; a sky made after the state goes at T3, and the struct is written back in place, because the render callbacks hold its address). TT_TextureSine: none needed; its buffer is the mesh's texture coordinates at attach time (constant, compared as an opaque block, item 15), its time is a plain local, and the coordinates it writes are in the mesh records (item 25) | C6 | picture only (**assumption**); `BtsSkySet` was not triggered by any run (no restore made a sky go) | **no** |
| 33 | `rand()` state | `engine/host/studio_rand.cpp` (8.2): the game's call sites are redirected to `bts_rand`, whose state is a member of the engine's `Host` | host | H2 | Gameplay_Blitz, Music_Manager, Random Switch, the parameter operations' random functions and particles draw from it (`Logics/Behaviors/Random.cpp`, `RandomSwitch.cpp`, `Managers/ParameterOperations/ParameterOperationFunctions.cpp`, `ParticleEmitter.cpp`); the UCRT state has no getter | **no** |
| 34 | x87 control (precision, rounding; the explicit flag) | `ivp_utility/ivu_x87.cxx` thread-locals | API `IVP_X87_Control::current()` / `set()` | X | first, because phases T to P run x87-model code (`VxMathX87Game.cpp`, `CKIpionManager.cpp`); the explicit flag has no getter in the soft build (`ivu_x87.cxx:34`) but `ResetGamePrecision` sets it through `set()` at the level load (`CKIpionManager.cpp:423-437`), so it is set whenever a state exists | yes (restored last) |
| 35 | `headless_engine::ticks_` | `headless_engine.hpp` (private) | written through a friend the access patch adds (8.1) | H2 | the render frame number is `ticks() - g_frame0 - 1` (`render/studio_view.cpp`, `after_tick`) | **no** |
| 36 | Host counters and event baselines: `frame_`, `event_frame_`, `last_delta_`, `game_time_`, `sr_`, the SR and status flags, `finish_index_`, `clock_reset_`, `psi_before_`, `points_before_`, `extra_gain_`, `pending_`, `waits_[].active`, `active_ball_id_`, `hash_`, `ball_name_`, the event bytes' length, the birth log up to s, the level blob's `level_`, `name_index_` (so a restore never changes what `name_index` answers) | `engine/host/studio_host.cpp` | host | H1 | spike carrier b; the level blob rule of 5.6 | yes (counters) |
| 37 | Host caches: the ids of named objects (`Host::cached` takes one only while it still names that object), the SetPhysicsForce block list, the score balls | `studio_host.cpp` | the list and the score balls are found again, the ids checked at every use | H1 | CK gives a gone object's id to the next object made, so an id alone proves nothing after a level is left and one is entered again (`docs/engine.md` 3.3) | — |
| 38 | IPC state: shared-block counters `trace_count`, `frames_consumed`, `event_bytes`, the publication offset `published_`, the run loop's `ended` | `studio_host.cpp` (`shared_block`, `run_ipc`) | lowered to s and to the saved event length; `ended` cleared on success | H3 | section 9 | — |

Not carried, with the reason:

- The hull memo of engine change #24 (convex surfaces by their full inputs: the scale's bytes, the x87 precision and
  rounding, the meshes' vertices): a memo copy is byte-equal to a fresh build of the same inputs (BallanceMMO engine
  change #24, measured there on 144 repeats), so a memo entry made after the state changes nothing. The named
  surface cache is item 4b.
- TT Interface Manager arrays and command queue: constant in a level; the queue drains every tick (**assumption**).
- Files: `Database.tdb` is written only after LevelFinish; no state is taken after it.
- BMMO's trafo bridge: its callbacks are off in `--tas` (**assumption**).
- `m_BehaviorIterators` and the graph iterator index: rebuilt every frame, 0 between frames (`CKBehavior.cpp:366-376`,
  review).
- `m_SingleObjectActivities`: filled only at load (review). Particle emitter objects: made at `CKM_BEHAVIORLOAD`
  (review). PostSimulate callbacks: no game block registers one (review). `PhysicsObject::m_FrictionCount` /
  `m_FrictionTime`: written, never read (review). `hk_Math::hk_random_seed`: only `random_unit_vec` draws from it and
  nothing calls that (review). Statics of blocks the game does not use (perlin, Noise, TT Chrono): not in the census.
- `CKBehaviorManager::m_CurrentBehavior` and the context's profile statistics: written before they are read inside a
  frame (**assumption**).
- A scene's initial conditions (written by TT Save IC and Set IC through `CKScene::SetObjectInitialValue`, by
  `CKScene::AddObject` for an object added with the internal-IC flag; read by Restore IC, TT Restore IC, TT Restore
  Dynamic IC, Gauge, the mesh modifiers and a scene's launch, `CKScene::Init`): not carried, **checked**. The gate's
  census (with the witness) found TT Restore IC executing after the first state on all 37 references and Restore IC
  on 34 (what triggers them was not traced), and TT Save IC, the only writer the levels hold, never executing after the first state. A state
  keeps the identity of every scene object's chunk (its address and size, hashed in id order; `ck_state::
  initial_conditions`): `SetObjectInitialValue` replaces a chunk and deletes the old one only after the new one exists,
  so a written chunk has another address, and a restore refuses when the identity differs once the objects born since
  are left out. Not covered: an object removed from a scene and added again whose new chunk lands at the old address
  with the old size (**assumption** that this does not happen in play; no reference removes a scene object).
- Render caches: a mesh's hardware buffer (marked for rebuilding after a write), the material groups' primitives and
  vertex copies (built again or taken again, item 25), a texture's copy in video memory (dropped after a write, item
  25), material sprite batches (rebuilt every draw, **assumption**). The render context's draw count, which restarts
  every wall-clock second, is not carried: in the render flavour the listed transparent nodes' stamps are set before
  and after every draw so the count is never compared with a stamp of an earlier draw (`BtsCkAccess::before_render`,
  `after_render`; item 23c).
- Structure: script graphs, links between parameters, the legacy edit made before the level. Nothing in the game
  rewires them during play (**assumption**; item 20's census, the verify and G2b would see a change).

## 5. The object set and CK ids

The allocator (`CKObjectManager::RegisterObject`): an id comes from `m_FreeObjectIDs` (popped from the back) or from
`++m_ObjectCount`; `UnRegisterObject` returns an id to the free list only with `CK_OBJECT_FREEID`. Ids decide
behaviour order and the ball-pair key, so after a restore the next object made must get the id it got in the straight
run.

Measured churn (spike census, every run): objects **born** inside a window: life HUD copies
(`Interface_Life_Kugel00N` 2dEntity and its material, `Object Copy` in Gameplay_Energy), `TT_SimpleShadow Material`,
unnamed parameter outs, and between frames 50 and 1000 the level's own `TT_Sky` mesh and entity and the `Trafos` and
`LifeBalls` groups. Objects **destroyed**: only parameter outs, 9-10 per pause. The state dumps at HS12 9500 and 9750
show which: `Menu_Pause_ShowHide`, a 5-row data array with two parameter columns, holds ids 24560-24569 before a
pause and 63468-63477 after it, with the same values. The pause menu clears and refills the array, so every pause
burns 10 ids, and the spike's restores across a pause left the allocator 10 ids ahead (the trace did not show it).

Rules:

1. **Identity is the id, the class and a structural fingerprint**, never the address: for a parameter its type (and
   its size only for fixed-size types: a string's length changes at run time), for a data array its column formats,
   for a behaviour its prototype and its IO and parameter counts. Basis: a restore keeps only states taken on input the
   record still has (7), and the same input makes the same objects at the same ids, so an object re-made at its id
   (by a replay, after a restore forward, or by 5.4) is that object. The fingerprint catches an id freed with
   `CK_OBJECT_FREEID` and taken by something else (no case seen).
2. **Census.** A state records, per live id, the class and the fingerprint; the allocator's `m_ObjectCount` (the last
   id, inclusive), `m_FreeObjectIDs`, the class lists `m_ClassLists` and `m_DynamicObjects` in order. To keep it
   small, an engine keeps one immutable baseline census (the first state's) shared by all its states, and each state
   stores only the ids added and removed against it. `m_DeferredDeletions` must be empty at a capture (else no state
   is taken at that frame and the next frame is tried).
3. **Born since s** (a live id not in the census, or in it with another class or fingerprint): destroyed at restore
   phase T3, all in one `CKContext::DestroyObjects` call, after the block resets (which destroy their own objects,
   32b) and the body teardown. Data-array cells that point at a born parameter are set to 0 at T0, before the destroy,
   so nothing reads a freed object (C2 writes every cell again). Allowed classes: those the spike saw born (2dEntity,
   Material, Mesh, 3dEntity, Group, ParameterOut); any other class refuses at the check. No `FREEID` is needed: the
   allocator is overwritten at E.
4. **Dead since s**: data-array parameter cells are re-created by the array handler (item 22): a parameter out of the
   column's type is created, moved to its old id (`m_Objects[old] = p`, `p->m_ID = old`, the fresh slot cleared;
   `m_ID` and `m_Objects` are public in Ballanced), its value written, and put in its cell. The shadow material is
   re-made the same way (32b). Every other dead object refuses the restore at the check, before anything changes. In
   a restore forward (the state is later than the world, by its tick count) such an object has not been made yet, and
   the refusal says so.
5. **Allocator** (E, after every create and destroy of the restore): `m_ObjectCount`, `m_FreeObjectIDs`,
   `m_ClassLists`, `m_DynamicObjects` set to the census. The verify (6.3) compares the whole census. Before the CK
   pass makes any object (a row's cells, a cell or shadow material before it moves to its old id), the next id is set
   past the state's last id (the id table grown as `RegisterObject` grows it) and the free list emptied, so nothing the
   restore makes takes an id of the state's. Without it 6 of the 111 restores forward on the 37 references (HS09 and SR10)
   lost the engine ("the parameter ... of the state is gone"); with it all 6 play to the end equal. The mechanism, read
   in code and not traced: a restore forward's live allocator is behind the state's, so a row's new cell or a cell
   made before its move can take an id the state holds for another parameter. Moving an object to its old id
   refuses an occupied slot or one past the table.
6. **First state.** No state before the level's start-up has settled: the first capture is at the first interval
   mark after the host has made the level blob (frames 20-23), seen `LEVEL_START` and then seen the camera navigation
   switched on (`CAMNAV` 1; `Host::camera_on_`, set only after `LEVEL_START`). On the 37 references the camera comes on
   10 frames after `LEVEL_START` on levels 2-13 and 36-206 frames after it on level 1 (input-dependent there), so the
   rule changes no state frame at the default 2 s (the first mark is frame 265, 481 or 529). It decides the first
   state whenever the first interval mark passes before the camera comes on: `LEVEL_START` is at 386-583 ms of game
   time on the 240 and 264 frames/s references and at 811-856 ms on the 132 frames/s ones, so at 500 ms the rule
   without the camera would have taken the first frame after `LEVEL_START` on a 132 frames/s record (SR06_1_36_163_132:
   frame 108, computed), a state a measured run refuses (below).
   Basis (S2, measured; test states of `--ss-capture-at`, each restored from the end of the run and played to its end
   with the witness, on SR01_1_14_457_264, whose `LEVEL_START` is frame 102 and camera frame 141):
   - The level's start-up scripts still change the world after `LEVEL_START`. During frame 105 they give the three
     balls (`Ball_Wood`, `Ball_Stone`, `Ball_Paper`) the attribute `TrafoType` (dumps of states 50 to 120, the
     attribute lists of item 28). Attribute lists are checked, not restored, so a state at 105 or earlier is refused
     by any world that has passed frame 105 ("the attributes of an object changed after the state"): states 50 and
     105, 3 restores each, all refused.
   - States at 106, 107, 109 and 111 continue equal in every record and event but are not exact: every later state
     differs from the straight run's in the sky (`TT_Sky_Mesh`'s vertices and `TT_Sky_Entity`'s render extents; which
     of the two differs first varies between repeated restores of one state). States at 113, 115, 125, 133, 140 and
     145 pass with every later state equal. The sky's state in these frames is a gap of the restore (item 32e /
     25), not closed here; the rule keeps every state after it.
   - The same on level 6 (SR06_1_36_163_132, 132 frames/s, `LEVEL_START` 107, camera 117): a state at 108 is refused
     (attributes), states at 112 and 116 continue equal but every later state differs in the sky; at 500 ms the rule
     takes 118, and all 200 states of that run continued equal with every later state equal (witness off).
   - Per level, one record each (HS01-HS13), a state at the first frame after the camera came on (the earliest the
     rule takes: 114-151) restored once and twice and played to the end with the witness: 13 of 13 pass, every later
     state and witness equal. With a state every 20 ms (and a 64 MB budget) the first state of each of these records
     is exactly that frame.
   - Step 1's result for the frame-50 state (restored and verified, continuation different from frame 53 in points)
     is the same attribute: that build neither carried nor checked attribute lists, so the restore into the world of
     the end kept the three `TrafoType` entries, Gameplay_Ingame's Objects With Attribute Iterator failed (the log's
     "Error(Execution)") and points differed. The state at 50 is otherwise exact: restored into a world that has not
     passed frame 105 (the record cut to its first 100 frames, then the whole record played on from the restore with
     `--ss-edit`), the run is byte-equal to the straight run (`trace.bin`, `events.bin`, `level.bin`).
   - The spike's crash (SR01 50:1000) is still **not located**; it was not reproduced on S1's or this build.

## 6. The host's capture and restore, frame-exactly

### 6.1 Where

In `run()` (`engine/host/studio_host.cpp`), at the top of the frame loop, when `host.frames()` reaches the next mark
and the level is not finished: after frame s - 1's `play`, `publish` (trace record written, events flushed, LEVEL sent)
and before `next(s)` reads input frame s. Batch and IPC share `run()`, so both modes capture at the same frames. A live
run waiting for input captures before it waits. No state is taken after LevelFinish (the SR tail is not a frame) or
after an ERROR end.

### 6.2 Capture (read only; order fixed so the bytes are canonical)

Capture reads members, never getters that compute lazily: `GetInverseWorldMatrix` sets `INVERSEWORLDMATVALID` and
computes the inverse when it is not valid (`CK3dEntity.cpp:2788-2799`), so calling it would change the world.

1. H: host members (item 36), the `rand` state, the x87 control, `ticks_`.
2. Census and allocator (item 20).
3. Managers: CK time manager, TT TimeManager, behaviour manager lists, message manager lists, render manager lists,
   input and sound state.
4. One pass over the per-class lists (not over all 51-63 k ids; the spike's 7-9 ms is mostly that walk,
   **assumption**): behaviours (+ graph delayed-link lists), IOs, links, BeObjects, parameters (plain bytes;
   collections as id lists, 2D curves and floors through their save function), data arrays, 3D entities with their
   scene-graph nodes, 2D entities, picture state (item 25), groups, scenes, attributes, object flags.
5. Handlers: TT Extra lists, particle emitters, TT Simple Shadow structs, contact listeners and contact data, the set
   of blocks holding a set opaque local (by prototype, item 15), force and joint images.
6. Physics: PreSimulate queue, body list, the named collision surfaces (item 4b: per name its compact surface's
   bytes, shared between states; bytes already seen at the last capture are compared, not hashed again), physics
   globals, then the blob (`get_savestate`).

**The comparison form.** Every part except the blob is written as canonical bytes that hold no address (except the
render callbacks of items 25b and 25c, kept as function and argument addresses: a state never leaves its process): objects by
id, messages by content (type, sender id, receiver id, the ids of their parameters), lists in their order, floats as
their bits. Items marked live are not in it. The same form serves the verify (6.3) and the gate's state comparison
(G2), and `--ss-dump` prints it. The messages themselves are kept alive in the state with `AddRef` for the restore;
nothing in a state points into memory a restore frees. A state is never modified by a restore, so it can be restored
any number of times.

### 6.3 Restore

**Check (nothing changes).** Refuse, with a reason, when: no state at or before the asked frame; the census difference
has a dead object other than a data-array parameter cell or a shadow material, or a born object of a class not allowed
(5.3); a body to revive has no birth recipe; the state is marked unrestorable (item 15); a heap-owning parameter
changed since s and its type has no save function; the attribute lists or scene membership differ once the objects
born since s are left out (items 27, 28); a data array's columns changed (22); a 2D entity's homogeneous rect was made
or dropped (24); a spring's stored address lost its body (6); the bytes of a constant opaque block changed (15); a
dependency option changed (14); a mesh's structure or a material's render callback changed (25); the record's input
needs more frames than the shared block holds; the engine has ended in an ERROR or a lost restore; a named collision
surface changed since s and a body the restore leaves alive names it, or one made after s is named by a body the
restore makes again (4b); when a named collision surface changed since s, every body of the state must have a known
birth (the surface it names is read from its birth's recipe): a body without one refuses the restore, since it may use
the changed surface. (A collision
listener whose attachment differs is made again by its handler, not refused.) Five conditions the apply checks again
are refused here as well, before anything changes, because no step of the apply can change them: the number of
message types (types are only ever added), a behaviour's input and output counts and whether it is a graph (no
restore step makes or drops an IO), a 3D entity's scene-graph node made or dropped and its `m_CurrentMesh` (no step
sets either; a born mesh it points at is destroyed at T3, which the state's id then does not name), and a stored
hierarchy that is not a tree or names a missing parent or a place under a place (the only cases in which
`SetParent` refuses, `RCK3dEntity::SetParent`, `RCK2dEntity::SetParent`). The scene objects' initial conditions are checked as well (their chunks' identity, 4, "Not carried"): a
changed one refuses. The apply sets the parents in two passes,
every entity whose parent differs first detached and then attached, so a stored tree is reachable from any live
hierarchy without a step meeting a cycle. The apply-time checks stay as a backstop and lose the engine if one ever
fires; a test switch (`--ss-test tamper`, 8.4) proves each refusal with the stored field altered and the world
unchanged.

**Apply.**

| Phase | Step |
|---|---|
| X | x87 control (item 34). |
| T0 | Set to 0 every data-array cell that points at a parameter born since s (5.3). |
| T1 | Mute the physics event log. `CKM_BEHAVIORRESET` on every block that holds a set `POINTER` local now and held none at s, except TT Extra (handled at C6), and on every TT Simple Shadow whose struct is not the one of s (32b). Run before the CK pass (the spike ran it after the CK part): a reset may write the block's own flags and outputs, which C3-C4 then overwrite. |
| T2 | `unphysicalize` every body alive now and not at s. |
| T2b | Drop every named collision surface the cache gained after s and every one that is not the state's (`RemoveCollisionSurface`; no body uses it once T2 has run), and make the state's surfaces the cache lacks again from the state's bytes; a surface made after s is built by the game's next Physicalize of its name, as in the straight run (4b). |
| T3 | Destroy the objects born since s that are still there (5.3). |
| C1 | CK time manager (the deterministic fields of item 7); TT TimeManager. |
| C2 | Data arrays: row counts, cells, parameter cells (re-created at old ids where dead, 5.4); TT Simple Shadow materials made again at their ids, before the BeObjects. |
| C3 | Behaviours (flags, IO flags), links (delays, old flags), graph delayed-link lists. |
| C4 | Parameter values (12-14). |
| C5 | BeObjects (waiting, priority, last execution time, last-frame messages; cleared on BeObjects that had none), message manager lists. |
| C6 | TT Extra lists (freed and rebuilt only where they differ); particle emitters; TT Simple Shadow structs; collision listener times and contact data; TT Sky; the Calculator's expression parsed again where it changed (15). |
| C7 | Hierarchy (23a); 2D entities; picture state (25, after the shadow materials of C2); groups; scene descriptor flags. |
| C8 | Input manager keys and edges; sound (item 31). |
| P1 | Revive every body alive at s and gone now: entity to its birth matrix, `physicalize(name, recipe, group)`, entity back (the matrices, flags and lists this disturbs are written again at E). |
| P2 | Force and joint images. |
| P3 | `callbacks_rebuild` with the scope of the live and the stored entries' owner scripts. |
| P4 | `set_physics_globals` (time factor, gravity), so the blob's clock step recomputes the physics delta from the right factor. |
| P5 | `set_savestate` with `SAVESTATE_STRICT` (the spike ran lenient; strict should pass once P1-P4 made the body set equal, **assumption** checked by the gate). Drain and unmute the event log. The birth log is never cut: a restore forward needs the births after s (item 4, the birth log). |
| E | Final raw write, no API call after it: every 3D entity's matrices, flags, boxes, node scalars and children order, and the root node's children order (23b); 2D entities' vertex and source rects (24); the render manager's lists (23c); the behaviour manager's three lists (19), every behaviour's `m_Flags` (9) and the IO flags (a contact handler's cleanup activates outputs); object flags (29); the allocator, class lists and dynamic list (20). |
| H1 | Host members; clear the id-keyed caches, `entity_count_` = -1. |
| H2 | `rand` state, `ticks_`. |
| H3 | (IPC) `frames_consumed` = `trace_count` = s, `event_bytes` and the publication offset = the saved event length, `ended` = false. |

Why E exists. The spike restored entities through `SetParent`, `SetFlags`, `SetMoveableFlags`, `SetLocalMatrix(TRUE)`
and `SetWorldMatrix(TRUE)` where the world differed, and revived bodies with `SetWorldMatrix` before and after the
physicalize. Each matrix call clears the cache bits and sets `HASMOVED` right after `SetMoveableFlags` wrote the
stored ones, a world write on a parented entity re-derives its local with rounding, a local write on a parent
re-derives every child's local from a freshly computed inverse (`CK3dEntity.cpp:2195-2203`), and the blob skips every
entity whose world already equals its record (`physics_savestate_restore.cpp:1831`), so nothing repaired the local.
That is the `VX_MOVEABLE` residue of the spike's 91-line dump. Writing the members raw after every API step leaves
nothing for a later call to disturb, and the blob's own world matrices equal E's (both were captured at s).

**Verify.** Capture again (6.2) and compare with the stored state: the CK part and the host part in the comparison
form byte for byte, the blob with `diff_savestate` (same environment, so its identity field is equal). Equal: the
restore succeeded. Different, or any failure in X-H3: the world is no longer exact; the engine answers `LOST` and
refuses every later RUN and RESTORE. Cost: one capture, 7-9 ms (spike figures). With a configuration that turns the
verify off (a CONFIG without `BTS_SS_VERIFY`) the capture and comparison are skipped; the core sets the flag by
default.

## 7. The in-process store and memory

- **Interval.** `interval_ms` of game time (default 2000): a state at the first frame boundary at which the summed
  deltas reach the next multiple. Deterministic in the input, so a continuation after an edit takes its states at the
  frames the edited record dictates.
- **Validity.** State s depends on input frames [0, s). An edit whose first changed frame is k leaves every state with
  s ≤ k valid and makes every later one stale. An engine that was restored backward holds states ahead of its
  playhead (the Game View's seeks do this by design, and a session restore below k does too), so an edit ahead of the
  playhead (`Engine::write_ahead`) can make stored states stale although the engine has not read those frames, and
  the engine is not told. Three rules close this, fail closed:
  1. per engine the core keeps `stale_from`, the lowest first changed frame of every edit since that engine's last
     RESTORE, `write_ahead` edits included (none: +∞);
  2. every RESTORE carries `drop_after = min(k, stale_from)` (a seek without an edit: `stale_from`, -1 only when it is
     +∞), and the engine applies it before choosing the state; every new run on a home engine starts with a RESTORE
     (also after a user cancel or a FINISH), so no run continues from a world whose later states were not filtered;
  3. a capture at a frame that already holds a state replaces it.

  Built (S2), engine side: `engine_states::drop_after(frame)` drops every state after `frame` (none when it is
  negative) and returns their frames; `engine_states::restore(frame_max, drop_after)` calls it first, whatever the
  outcome (also on a refused or a lost engine), then chooses the newest state at or before `frame_max`. Rule 3 is the
  capture's own (`capture_now`). The core's half (rules 1 and 2) is played in batch by `--ss-edit` (8.4), which keeps
  `stale_from` as rule 1 says and passes `drop_after = min(k, stale_from)` to that call; the protocol step calls the
  same function with RESTORE's `drop_after`. Every change of the store is logged in order (`store_log` in
  `ss_states.json`: kept captures with their bytes, budget drops, `drop_after`, restores), and the gate replays the log
  with the rules of this section (13, G4).
- **Size.** Measured for the spike's subset: 0.66 MB (level 1) to 0.79 MB (level 12) per state. The complete state adds
  the census diff, groups, 2D entities, picture state, scene membership, the executed and moved lists and the sound
  state; the shared baseline census alone is 51 739-63 424 ids at 6-16 bytes each (0.3-1.0 MB, once per engine, an
  estimate). Measured since (section "Built"): a complete state is 1.49-2.37 MB at the end of the gate's records, the
  baseline 3.7-4.4 MB once per engine; at 2 s the references hold 27-135 states, HS12 135 states and 311.9 MB. With
  the named collision surfaces (4b, step S2) a state is 1.48-2.38 MB and HS12's 135 states 312.7 MB; the surfaces'
  bytes are shared between states and counted with the baseline, which is 4.6-14.8 MB per engine on the 37 references.
- **Per-engine budget** (`budget_bytes`, default 256 MB, lowered by the core, below). Over the budget, drop the state
  whose removal makes the smallest gap between its neighbours (ties: the older one); never the newest and never the
  oldest. Reason: the cost of a restore is the frames replayed after it, bounded by the largest gap, so even spacing
  keeps the worst case low. Each drop is reported (SAVED's dropped list). Measured in S2 (the gate replays every
  run's store history with this rule, 8.4, 13): at 256 MiB only HS12 (115 states kept, 20 dropped) and HS13 (121
  kept, 10 dropped) of the 37 references thin, both to a largest gap of 960 frames (two 2 s marks at 240 frames/s);
  every other reference keeps every state, largest gap one interval (264, 480 or 528 frames). With equal gaps the
  tie rule drops the oldest first, so a thinned engine keeps its early states at the wider spacing and its late ones
  at the interval. At 20 MiB SR01 keeps 14 of 38 states (largest gap 2 112 frames); at a state every 20 ms and 64 MiB
  the 13 level records keep 29-43 states each after 2 796-13 533 drops (on the build before the surfaces of 4b, not
  run again). Every budget drop of every run with a budget (over 105 000) was the state the rule names, and in the budget runs gated with restores (SR01 at 20 MiB, HS12 and
  HS13 at 256 MiB, witness on) every kept state restored and played on equal.
- **What an engine costs.** Private bytes 50.1-50.2 MB (SR01) and up to 74.2 MB (HS12), measured. The shared block
  commits capacity × 400 bytes (8 input + 392 trace) plus 8 MiB of events: about 41-47 MB for HS12 (capacity rounded
  to 4096-frame pages from the record length plus 16 384 frames of headroom, `Engine::Engine`, `bts_session::start`;
  computed, resident only where touched). So a kept idle home engine costs about 90-120 MB before any state.
- **Session budget** (core, the setting `snapshot_budget_mb`, default 1 GB for states): the core sends each engine
  `min(256 MB, session budget / (pool size + 1 + max_home))` (`bts_session`'s `engine_budget_`; the Game View's render
  engine gets the same share), so 8 compute engines, the render engine and 2 idle homes get about 93 MB each by default;
  the per-engine thinning keeps each engine inside its share, except that an engine never drops its oldest or its newest
  state, so with a very small budget the states can hold more than it (and the commit is more than the states, below).
  Idle home engines are kept up to `max_home` (default 2) and retired least recently used first; at the defaults the
  worst case is 8 running engines + 2 idle homes + the render engine, about 11 × 120 MB fixed + 1 GB of states ≈ 2.3 GB
  (computed). Measured (the product gate, HS12_9670_4_24_849, pool 1, the 1 024 MB default, so a share of 256 MB): the
  home engine held 115 states, 255.9 MB as the budget counts them, and committed 427.7 MB (private bytes), about 362 MB
  above the 65.5 MB of the running engine of a run without states, so an engine's commit grows by about 1.4 times the
  state bytes the budget counts (why is not measured). By that factor four engines at their full share would commit
  about 1.44 GB more than without states (4 × 256 MB × 1.41), about 1.7 GB in all with their base, against a 1 024 MB
  setting (a calculation; memory with more than one engine at its full share was not measured). The budget rule is
  unchanged.
- **Cost.** Capture 5.8 ms (SR01) to 8.1 ms (HS12) per complete state with one engine running: about 7 % of HS12's
  throughput at one state per 2 s; SR01's runs vary more than the difference (section "Built", step S1). With the
  named collision surfaces (4b) 7.5-7.9 ms (SR01) and 11.1-11.3 ms (HS12), about 12 % of HS12's throughput (step S2;
  the same runs on the engine before them: 5.2-5.4 and 7.4-7.6 ms). Step S3a made a surface's identity a byte
  comparison with the bytes the name had at the last capture, hashing only new bytes: on the engines that ship
  (`41699a95`), with no other engine on the machine, a capture costs SR01 5.50-5.68 ms and HS12 7.55-7.71 ms mean (one
  first HS12 run 9.62 ms), against 7.52-7.67 and 10.92-11.01 ms on step S2's engine in the same window, about 27 % and
  30 % less; in batch mode (the timing runs), the speed with snapshots off is unchanged within the noise and the
  baseline too (6.30 MB on SR01, 8.49 MB on HS12: the surfaces' bytes are still kept once per engine). In IPC mode (the
  product) the engine keeps its store's birth log from the load and reads its event log every frame also with
  snapshots off; that cost was not measured.

## 8. Engine-side changes

### 8.1 Patches (each recorded in `engine/patches/` with its reason)

`engine/patches/common/0009-studio-savestate-access.diff` (the next free number after
`0008-tassupport-menu-exit.diff`). It changes no behaviour except the `rand` redirect, whose generator equals the
UCRT's (8.2), and two places that left bytes as the memory gave them and now zero them: `CKStateChunk::CheckSize`
clears the part of a grown buffer it has not written (a string's or buffer's padding to a whole DWORD), and TT Sky's
On path clears its struct before filling it (its projection matrix is written by the pre-render callback before the
post-render callback reads it). No reader of those bytes exists; both made the witness unreproducible (3, point 2).
The patch header gives every hunk's reason:

- `friend class BtsCkAccess;` in `CKBehavior` (and `BehaviorGraphData` if it is not public), `CKBehaviorLink`,
  `CKBehaviorIO`, `CKBeObject`, `CKMessageManager`, `CKTimeManager`, `CKParameter`, `CKScene` (the protected members
  of items 7-11, 17-18, 27), the TT TimeManager (`TT_Toolbox_RT/TimeManager.h`, item 8), `RCK2dEntity`, and the
  picture classes of item 25 (`RCKMaterial`, `RCKLight`, `RCKTargetLight`, `RCKCamera`, `RCKTargetCamera`,
  `RCKMesh`). Not needed for `RCK3dEntity`, `CKSceneGraphNode`, `RCKRenderManager`,
  `CKBehaviorManager`, `CKObjectManager`, `CKAttributeManager`, `CKWaveSound`: their members are public
  (`RCK3dEntity.h:16`, `RCKRenderManager.h:14`, `CKBehaviorManager.h:31`). Replaces the spike's `#define private
  public`, which reached data only (MSVC mangles the access specifier into function names).
- `friend class BtsHostAccess;` in `headless_engine` (for `ticks_`), placed beside the private members and not near
  `ticks()`: `render/0001` has a hunk whose context is the `ticks()` accessor and would no longer apply.
- In `null_managers.cpp`: `null_input_state_get/set` and `null_sound_state_get/set` (keys, previous, toggled; per
  source playing and position; the minion list, reachable from the `null_sound_manager` subclass).
- In `TT_Gravity_RT/Behaviors/Extra.cpp`: `tt_extra_list_get/set(CKBehavior*, ...)` (nodes as ball id, position,
  force, flag; built with the file's own `new` / `delete`).
- The same kind of get / set pair, in the file that owns the private struct, for the particle emitter
  (`ParticleEmitter.*`), TT Simple Shadow (`SimpleShadow.cpp`, struct and the material made as the block makes it),
  the collision listener's `m_Time` (`PhysicsCollisionDetection.cpp`), `PhysicsContactData`
  (`PhysicsContinuousContact.cpp`), TT Sky (`Sky.cpp`), Set Physics Spring (`SetPhysicsSpring.cpp`, item 6) and the
  Calculator (`Calculator.cpp`: parse again, read the node stack; item 15). TT_TextureSine needs none (32e).
- CMake (in `BallanceMMOServer/CMakeLists.txt`, beside patch 0001's source line): the new host sources
  (`studio_snapshot.cpp`, `studio_ck_state.cpp`, `studio_rand.cpp`) in `BallanceMMOSim`; the `RenderEngine/include`
  and `TT_Toolbox_RT` include directories for `studio_ck_state.cpp`; the forced include of `studio_rand.h` (8.2) on
  `CK2Static`, `ParameterOperationsStatic` and every `<module>Static` of the building-block list (the targets are
  named `3DTransStatic` and `CollisionStatic`, not after their folders) in
  `cmake/BallancedHeadless.cmake` (`/FI` on MSVC, `-include` elsewhere), added after the targets exist (policy CMP0079
  is already set there).
- Nothing in `CKIpionManager.h` or `RenderEngine/src/CK3dEntity.cpp`, which `x86p2002/0001` patches.

Patch order is plain `git apply -p1` with no fuzz, common before flavour (`build_engine.py`, `patch_list`). Checked
in a fresh export at every build of this work: common 0001-0009 then `render/0001` apply and build, and common
0001-0009 then `x86p2002/0001` apply and build. The patch is LF only; `git apply` matches it against the CRLF sources
of the BallanceMMO tree.

### 8.2 The `rand` redirect

The engines link the dynamic UCRT, which defines `rand`: a definition of `rand` in the executable does not link
(LNK2005, measured by a review with a three-file test). Instead, the game's call sites are renamed at compile time:

- `engine/host/studio_rand.h`: includes `<stdlib.h>` (and `<cstdlib>` in C++) first, declares `extern "C" int
  bts_rand(void)` and `void bts_srand(unsigned)`, adds them to `std` with `using`, then `#define rand bts_rand` and
  `#define srand bts_srand`. Forced into the Ballanced targets above, so their calls, `std::rand` included, go to
  `bts_rand`; nothing else in the process is renamed.
- `engine/host/studio_rand.cpp`, built in every flavour: `bts_rand` / `bts_srand` with MSVC's generator (`state =
  state * 214013 + 2531011; return (state >> 16) & 0x7fff`). The state lives in the active `Host`, reached through a
  thread-local pointer the host sets on its game thread; a thread with no host uses a thread-local state seeded 1, as
  the UCRT's is. `Host::load` calls `bts_srand(1)` where it calls `std::srand(1)` today.
- Measured with a copy of that layout (a static library compiled with the forced include, C and C++ call sites, linked
  `/MD` x64 against an executable defining `bts_rand`): it links with no warning, every call reaches `bts_rand`, and
  the generator equals the UCRT's `rand` over 10^6 draws after the same seed. A plain `/Drand=bts_rand` also links but
  with LNK4217 warnings (the `dllimport` declaration in `<stdlib.h>` is renamed too), so it is not used.
- Equal sequence: with every game call site renamed together, the stream after `bts_srand(1)` is the UCRT's stream
  after `srand(1)`, so x86p2002 and the gated x64soft runs keep their outputs (G0 checks the traces; the sequence
  itself by the generator test, run again x86 in S1). `GetSecureGuid` (`CK2/src/CKContext.cpp:805-810`) draws at
  plugin registration, before the host seeds, and is renamed with CK2.
- Linux and macOS: the generator replaces glibc's (question 2). On GNU ld the host object that calls `bts_srand` is
  linked before the building-block archives, so their references resolve (the GCC builds link and run, section
  "Built").

### 8.3 Host files

| File | Content |
|---|---|
| `engine/host/studio_snapshot.h/.cpp` (new) | the store, the host half, the physics half (bodies, birth log, queue, globals, blob), the restore sequence and the verify; per engine, held by `Host`; compiled out under `BTS_PHYS2002_HOST` |
| `engine/host/studio_ck_state.h/.cpp` (new) | `BtsCkAccess`: the CK half (items 7-31), the census and the allocator; compiled out under `BTS_PHYS2002_HOST` |
| `engine/host/studio_rand.h/.cpp` (new) | 8.2; every flavour |
| `engine/host/studio_rand_state.h` (new) | the host's side of the redirect: binds the engine's state word to the game thread |
| `engine/host/studio_host.cpp/.h` | the capture point in `run()` (a lost engine ends the run with an error), the host half (`save_host` / `load_host`), the batch options, the in-process gate, the states report, the rand self-test; later (S3a) the IPC messages (in every flavour: x86p2002 answers a restore with `REFUSED`, "this engine keeps no snapshots"), `shared_block::rewind(s, event_bytes)`, `Host` accessors |
| `engine/host/render/studio_view.cpp` | after a restore, `engine_frame` = s - 1 in the view block; the picture handlers' registration |

### 8.4 Batch options (gate and diagnostics; not used by the core)

Built (listed in `engine/host/studio_host.h`): `--snapshots MS` (a state every MS ms of game time), `--snapshot-budget
MB` (the thinning of 7; without it batch keeps every state, the 256 MB default belongs to the core's CONFIG), `--ss-gate
SEED` (G1-G2b in the process: every state restored once in a shuffled order, plus a state restored twice, a chained
restore and a restore forward; `OUT/ss_gate.json`), `--ss-states LIST` (only these state indices; an index past the last
state or a malformed item refuses the run), `--ss-witness` (G2b), `--ss-dump F` (the comparison form of the state at
frame F in hex, the physics bookkeeping, the blob's size and hash; no state there ends the run with an error),
`--rand-selftest` (8.2), and the test switches `--ss-capture-at F` (a state before the first-state rule allows),
`--ss-omit PARTS` (part names as in `ss_states.json`; parts a restore does not write, `objects`, `allocator`,
`attributes`, `opaque_blocks`, `2d_derived`, `dependency_options`, are refused) and `--ss-corrupt` (every restore moves
the ball core one ulp, writes the CK members back and stores the physics part again into the state, so the verify passes
and the continuation must differ), and `--ss-test LIST` (";"-separated: `globals@F=K/T` sets, before frame F of every
run through it, the gravity to K times its value and the physics time factor to T, so that states differ in the globals
the restore writes at P4; `omit-globals` leaves that write out, a negative control; `tamper` makes the first restore
first run the check on the state with each of five stored fields altered, the message-type count, a behaviour's input
count, a 3D entity's parent made its own, its current mesh and its scene-graph node flag, prints whether each was
refused for its own reason, and compares a capture after them with one before). With the witness on, the engine also
prints the initial-condition blocks the level holds at the first state and each such prototype the first time one
executes after it (4, not carried). Refused in IPC mode, except `--ss-test` given alone (the states then come from the
core's CONFIG), and by x86p2002 (exit 2). Every run with states writes `OUT/ss_states.json` (frames, sizes by part,
capture times, the baseline, budget drops, the type census, the witness's checks and its saved and skipped objects, and
`store_log`: every kept capture with its bytes, every state dropped for the budget, every `drop_after` and every
restore, in order, so a reader can replay the store's rules). `--ss-dump F` also writes `OUT/ss_dump_F_names.txt` (every
object's id, class and name, and every attribute type's name, as the world holds them at the end of the run), since the
dump names objects by id only. A restore that fails after its check loses the engine: the run ends with "a snapshot
restore failed (...); this engine can no longer be used", exit 1. A lost engine is not torn down at the end of a batch
run either: the process exits without destroying the world (a world whose restore failed may hold half-made objects).

Edited continuations (G4), built in S2: `--ss-edit RAW` plays the record to its end with states on, then restores
the newest state at or before the edit's first changed frame k, dropping every state after k first (7), and plays
the edited record RAW from there to its end. `OUT/` then holds the edited run's `trace.bin`, `events.bin`,
`level.bin` and `done.json` (the run fields cover the whole run from frame 0, so they are comparable with a run of
RAW from frame 0), `OUT/record/` the record's own run, and `OUT/ss_edit.json` every restore (asked frame,
`drop_after`, outcome, the state restored, the states dropped) and every play. `--ss-edit-from K` names k (default:
the first frame RAW differs from the record; RAW must equal the record before k, or the run is refused with exit 2).
`--ss-edit-stale A,P,Q[,T]` scripts the stale-state case instead: restore the newest state at or before A (a seek, no
edit), play the record to frame P, write the edit at k > P ahead of the playhead (the caller's `stale_from` becomes k;
the engine is not told), play the edited record to Q > k, restore the newest state at or before T (a seek: `drop_after`
= `stale_from` = k; T by default the first state held after Q, which was taken on the record before the edit) and
play the edited record to its end. The batch code keeps `stale_from` as rule 7.1 has the core keep it and passes
`drop_after` to the same `engine_states::restore(frame_max, drop_after)` a later protocol step calls. The test switch
`--ss-keep-stale` passes no `drop_after`, so the stale case restores a stale state (G5's control for it). A refused
or lost restore in a continuation ends the run with exit 1 and writes no edited outputs. `--ss-edit` is refused with
`--ss-gate` and `--trace-text`.

Pictures (G6), render flavour: `--ss-pictures` (with `--ss-gate` and `--render WxH --view-frames LIST`) keeps the
straight run's pictures of the listed frames in memory; every continuation draws the listed frames from its state on
and compares them byte for byte, a restore whose run is otherwise equal but whose pictures differ is
`picture_differs`, and the differing pictures are saved as PNG beside `OUT/ss_gate.json`. The test switch
`--ss-keep-render LIST` (`groups`, `vertices`, `textures`) leaves what drawing derives from the picture state as it
is after a restore, so the picture comparison must find it; `--ss-omit render_context` and `--ss-omit
render_callbacks` leave out those parts.

## 9. Protocol: `proto/bts_snapshot.h`

`BTS_PROTO_VERSION` stays 3 and `proto/bts_proto.h` is not edited. The snapshot messages are a capability in their
own header, like `bts_retail.h` (question 1). `BTS_SNAPSHOT_VERSION` 1 changes whenever a layout or meaning in this
header changes. `engine/build/build_engine.py` gains the header in `host_files` (one line: copied into the build and
hashed into the build id); `tests/c_header.c` includes it and checks the sizes in C; `proto/README.md` gets a section.
The header is `proto/bts_snapshot.h` (the maintainer's answer to question 1): `engine/build/build_engine.py` adds it
to `host_files` after `bts_proto.h`, so it is copied beside it into the engine build and hashed into every engine
build id; the core reaches it through the `bts_proto` include directory. Besides the four messages it defines the
range 0x0300..0x03FF (engine to core below 0x0380, core to engine from 0x0380 on) and `BTS_SS_KNOWN_FLAGS`. A CONFIG
has no answer: an engine keeps no state before a CONFIG with `interval_ms` > 0, and ignores a CONFIG with another
version, a reserved field not 0 or an unknown flag (with a warning line), keeping its previous configuration.
`budget_bytes` 0 means no limit; a negative `drop_after` drops nothing. A LOST engine touches the world no more and
exits at BYE without tearing the level down.

- **Capability.** `BTS_ENGINE_SNAPSHOTS = 1u << 4`, a bit of HELLO's `engine_flags`, set by x64soft and render engines.
  x86p2002 and the retail mod never set it. The core sends the messages below only to an engine that set it, and only
  between runs (after LOADED or after DONE): the host reads only CANCEL and BYE during a run (`run_ipc`, the `stop`
  lambda) and logs and drops unknown types outside one.
- **Message types** (outside 0x0001-0x01FF of `bts_proto.h` and the retail range 0x0200-0x02FF):

| Type | Value | Direction | Payload |
|---|---|---|---|
| `BTS_MSG_SAVED` | 0x0301 | engine → core, also during a run | `bts_msg_saved` + `dropped_count` × `int64_t` |
| `BTS_MSG_RESTORED` | 0x0302 | engine → core | `bts_msg_restored` |
| `BTS_MSG_SNAPSHOT_CONFIG` | 0x0381 | core → engine, between runs | `bts_msg_snapshot_config` |
| `BTS_MSG_RESTORE` | 0x0382 | core → engine, between runs | `bts_msg_restore` |

- **Layouts** (naturally aligned, padding explicit, sizes checked by array typedefs whose size is negative when a
  size is wrong, in C and in C++):

```c
typedef struct bts_msg_snapshot_config {   /* 24 bytes */
    uint32_t version;            /* BTS_SNAPSHOT_VERSION */
    uint32_t interval_ms;        /* game time between states; 0 = keep none (and drop all) */
    uint64_t budget_bytes;       /* per engine; over it the engine thins its states */
    uint32_t flags;              /* BTS_SS_VERIFY (1): verify every restore (on by default) */
    uint32_t reserved;
} bts_msg_snapshot_config;

typedef struct bts_msg_saved {              /* 40 bytes, then dropped_count x int64_t frames */
    int64_t frame;               /* the state just taken (s) */
    uint64_t bytes;              /* its size */
    uint64_t total_bytes;        /* all states held */
    uint32_t count;              /* states held */
    uint32_t capture_us;
    uint32_t dropped_count;      /* states dropped by the budget since the last SAVED */
    uint32_t reserved;
} bts_msg_saved;

typedef struct bts_msg_restore {            /* 24 bytes */
    int64_t frame_max;           /* restore the newest state at or before it */
    int64_t drop_after;          /* first: drop every state after it (always applied); -1 none */
    uint32_t flags;              /* reserved, 0 */
    uint32_t reserved;
} bts_msg_restore;

enum bts_restore_outcome { BTS_RESTORE_OK = 0, BTS_RESTORE_REFUSED = 1, BTS_RESTORE_LOST = 2 };

typedef struct bts_msg_restored {           /* 288 bytes */
    uint32_t outcome;            /* bts_restore_outcome */
    uint32_t restore_us;
    int64_t frame;               /* s on OK, else -1 */
    uint64_t event_bytes;        /* the event area's length after an OK restore */
    uint32_t states_held;        /* after drop_after */
    uint32_t reserved;
    char reason[256];            /* NUL-terminated; why REFUSED or LOST */
} bts_msg_restored;
```

- **Meanings under the capability.** `drop_after` is applied whatever the outcome, before the state is chosen. REFUSED
  from an engine with the capability: no world state changed (the engine is still at the frame its last run stopped at,
  on input the core may since have rewritten), so the engine refuses every RUN until a RESTORE succeeds; the session
  does not send one and retires it (10); the Game View asks once more after a refused restore forward (11). An engine
  without the capability (x86p2002, or a RESTORE sent by mistake) answers REFUSED with the reason "this engine keeps no
  snapshots", changes nothing and locks nothing: its next RUN proceeds as today. LOST: the engine refuses every RUN and
  RESTORE. OK: the engine is at s; `trace_count` = `frames_consumed` = s and `event_bytes` = RESTORED's `event_bytes`
  (the events up to frame s - 1; the host puts back its events from the state and writes the whole event area again); a
  RUN after OK is allowed after FINISH and GAMEOVER ends; DONE's `frames_played`, `trace_hash`, `sr_ms` and
  `finish_frame` cover the whole run from frame 0 (the host half restores them). Between DONE and the next RUN the input
  area belongs to the core, which may rewrite any frame and lower `input_count` (still under the page seqlock). In the
  render engine, `engine_frame` in the view block may go down after an OK restore; the view block's own version does not
  change, because only a core that sent the RESTORE can see it.
- **Built, engine side** (step S3a; `engine/host/studio_host.cpp` `run_ipc`). The x64soft and render engines set
  `BTS_ENGINE_SNAPSHOTS` in HELLO and create the store at LOAD, with the birth log listening before the level's
  bodies are made, but take no state until a CONFIG with `interval_ms` > 0 (a CONFIG that comes before LOAD is applied
  at the load). With no CONFIG the engine keeps no state, sends no SAVED and its records, events and level blob are
  byte-equal to an engine without this header. CONFIG: another interval than before makes the next state due at the
  next multiple of it after the current game time, the same interval keeps the mark it had (a state put off until the
  level is ready stays due); a lower budget thins the held states at once by the rule of section 7, and those drops go
  out with the next SAVED; interval 0 drops every state; a CONFIG with another version, a reserved field not 0, an
  unknown flag or a short payload is ignored with a warning LOG line; a lost engine ignores CONFIG. SAVED is sent from
  the capture point at the top of the frame loop, after frame s - 1's record and events were published. RESTORE:
  `drop_after` first (also on a refused or lost engine), then `engine_states::restore`; on OK the host rewinds the
  shared block: the event area is written again from the state's events (the state holds them: a restore forward of
  the frames the engine last played has events the area did not hold), `event_bytes` and the publication offset are
  their length, `trace_count` and `frames_consumed` are s; a run that ended with FINISH or GAMEOVER is no longer ended.
  REFUSED (no state at or before `frame_max`, a check refusal, a short RESTORE, flags or reserved not 0, no level
  loaded, or a last run that ended with ERROR) locks every RUN, answered DONE with ERROR "a restore was refused; this
  engine plays again only after a restore succeeds", until a RESTORE answers OK. LOST locks every RUN and every
  RESTORE (answered LOST, "an earlier restore failed (...)") and CONFIG; at BYE or when the stream closes a lost engine
  exits 0 without destroying its world (no teardown of physics objects that may be half made). x86p2002 answers every
  RESTORE with REFUSED "this engine keeps no snapshots", `states_held` 0, changes nothing and locks nothing (the next
  RUN plays as before), and logs and ignores CONFIG. `restore_us` covers the restore, its verify and the rewind. A RUN
  continues from the engine's current frame (as before), after a restore from s; a RUN after a run that ended with
  FINISH, GAMEOVER or ERROR is refused unless an OK restore came between (FINISH and GAMEOVER).
- **Who follows.** `core/src/engine.*` (the messages, 10). `tests/fake_engine/main.cpp` is the core's test engine for
  it: its whole world is a struct, and a state is a copy of it taken while it plays, at the frames the interval of game
  time gives, thinned under the CONFIG's budget by the smallest-gap rule; it answers CONFIG and RESTORE as the engine
  does (drop_after first, a refusal locks its runs, a lost restore locks runs and restores, a RUN after a run that
  ended the level is refused unless a restore came between) and sets the view block's `engine_frame` to s - 1 in the
  render mode. Its switches refuse a restore, refuse a restore forward, lose one, answer late (the timeout), die while
  idle, keep no states, make a continued run wrong in its frames from a given frame on, in its TraceHash alone or in
  one event, and send log lines right after each RESTORED (a test of the core's restore wait); every snapshot message
  it receives is a debug log line, so a test sees what the core sent. `tests/c_header.c` checks the sizes in C;
  `engine/tools/drive_host.py` writes protocol 3 (it wrote 2 before) and has the snapshot sessions (13, G3). The
  retail mod and its docs do not change.

## 10. The core's run model

**Engine** (`core/src/engine.*`):

- Serves several RUN / DONE pairs: the worker loops back to waiting for a run after DONE instead of returning; DONE is
  checked against the current run id; `start_run` on a failed engine is never called for a home (the session checks
  `failed` first).
- `restore(frame_max, drop_after)` does not wait: it queues RESTORE and returns (false when the engine is not between
  runs), and the answer comes through `take()` as `EngineOutput::restored` (ok, refused, lost, or failed: no answer,
  the engine ended, or an answer that does not fit the question). The worker sends it and waits for RESTORED with the
  same hang limit as a run's stall clock (no answer within it kills the engine); a restore asked again right after
  that answer was taken ends the wait, and the worker sends it next. The poll of a session or of the Game View
  therefore never blocks on a restore. `configure(interval, budget)` sends CONFIG once the engine is between runs.
  `state_frames()` is the list kept from SAVED (minus the budget drops each SAVED lists); there is no separate DROPPED
  message. Every real edit lowers the engine's `stale_from` through `Engine::mark_stale`; `write_ahead` does not do
  it, since the Game View also uses it to release unchanged frames.
- After an OK restore: `seen_records_` = s, `seen_event_bytes_` = RESTORED's `event_bytes`, so the next output starts
  at s; output taken from the engine and not yet merged is dropped first (below).
- `idle()` keeps its meaning (never given a run: a spare); a home engine between runs answers `between_runs()`.
- A home engine that dies while idle is marked failed (today's "exited while idle" path, `Engine::run_worker`) without a
  notice; the session finds it at the next edit and falls back silently.
- The input capacity is fixed at creation (`Engine::Engine`); a record that grew past it cannot continue in the engine
  (the check of 6.3 also refuses it).

**Session** (`core/src/session.*`):

- **Home engine.** `Tracked` keeps the engine that played the record (`home`) between runs. `finish_run` no longer
  retires an engine that ended with FINISH, GAMEOVER, INPUT or a user CANCEL and holds states; it retires it after
  ERROR, a lost restore, a load-key change of the record (its states are another key's) or when `max_home` is
  exceeded. A live run released after it caught up keeps its engine as home.
- **An edit at k behind the playhead** (debounced edits: k is the minimum of their first changed frames):
  1. if the home engine is running: cancel it and wait for its DONE. Its output is not merged at all: records and
     events it played may be on the old input, and `merge` would put them and `advance_valid` past them. The DONE does
     not go through `finish_run` (no RUN_FINISHED notice, as today's retire sends none) and does not retire the
     engine;
  2. `t.trace->invalidate(k)` as today, then the restore target is `v = t.trace->valid` (≤ k; `invalidate` keeps
     `count`, so stale records past `valid` remain and must not be compared);
  3. if the home engine is usable and `state_frames()` has a state at or before v: rewrite its input from k to the new
     end and set `input_count`, send RESTORE (frame_max v, drop_after min(k, `stale_from`), 7); on OK at s start a run with `check_limit =
     v` and `first = s`; RUN_STARTED's `first` becomes s (0 without a restore; `btstudio.h` documents it);
  4. otherwise, or on REFUSED, LOST, a timeout or a dead process: retire the home engine and replay from 0 as today
     (the spare); the replaying engine becomes the new home.
- **Determinism checks** (replace the prefix-only check):
  1. frames [s, v) compared with the cache field by field as today, and their events too (today events below
     `check_limit` are skipped in `merge`; they become compared in order against the cached events of those frames);
  2. the engine's verify (6.3);
  3. DONE's `trace_hash` against the core's own FNV over its cached records [0, end);
  4. a sampled re-check: when the pool is idle, a COMPLETE version reached through a restore is replayed from 0 on a
     fresh engine with snapshots off at `BACKGROUND` priority and compared on every frame, every event and DONE; any
     edit cancels it. A mismatch raises `BTS_NOTICE_DETERMINISM` marked as a snapshot fault and turns snapshots
     off for that record for the rest of the session.
- **Config.** Each engine of a backend with the flag gets CONFIG after LOADED (interval from the setting, budget from
  7). An engine without the flag gets nothing and is used as today.
- **Pool.** A running home engine counts as today; an idle one holds memory only, at most `max_home` of them.

Built (steps S3b and S4) as described, with an asynchronous restore (`Engine::restore` above): the session posts
`BTS_NOTICE_RESTORED` on OK and `BTS_NOTICE_RESTORE_REFUSED` (first = the frame asked for, code =
`bts_restore_failure`: refused 1, lost 2, no answer 3) on any other answer, and a snapshot fault is
`BTS_NOTICE_DETERMINISM` with code 1. A refused, lost or unanswered restore retires the engine and replays from frame
0 at once; a home that died, a record that grew past the engine's input, or no state at or before v replay from frame
0 without a notice. The re-check of point 4 is also `bts_session_verify`, its result the `check` field of
`bts_snapshot_info` (none, pending, passed, fault); it gives its engine to any run that needs one, and a re-check
that cannot run posts a warning line and is not tried again for that version. `bts_session_busy` counts runs and
restores, not the re-check. The details are in `docs/core.md` ("Snapshots in the engine client", "Scheduler").

## 11. The Game View

The render engine keeps states like a compute engine; the Game View uses them for seeks back and far seeks forward (the
picture gate G6 passed in step S2). With snapshots off the view sends no CONFIG and seeks back by replay
as before. The view reads the settings `snapshots`, `snapshot_budget_mb`, `snapshot_homes` and `pool_size` when it
opens (`bts_view_open`) and gives its render engine one engine's share of the budget, as a session does (7); the GUI
keeps an open Game View on what it opened with until the user restarts the engines, while a session is open (the
engines never restart by themselves for a changed setting: docs/gui.md, Settings → User). In `core/src/view.cpp`:

- **Seek back to t, or forward more than one interval inside the range already played**, when the exact engine has a
  state at or before t: cancel its run and wait for DONE (or take its done state: an engine that ended with FINISH or
  GAMEOVER can still restore; one that ended with ERROR cannot, and `start` from the load is used as today); RESTORE
  (frame_max t, drop_after = the engine's `stale_from`, 7); on OK at s: lower its input to t + 1 (`input_count` = t + 1, `released` = t + 1;
  `release_to` only raises it today), write the target t, start a run with drawing off until t; the host writes
  `engine_frame` = s - 1 at the restore, so `engine_frame` and `drain` agree. On REFUSED or LOST: `start(t)` from the
  load as today. As built, "forward more than one interval" is a target more than 600 frames past the engine's frame
  whose newest state lies more than 600 frames past it (`kFarAhead`, the distance after which a jump gets a preview),
  and the "range already played" is the records the view holds of this version.
- **A refused restore forward** (built). The engine may refuse a restore to a state past its own frame (an object of the
  later state not made yet). The refusal changed nothing but locks the engine's runs until a restore succeeds, so the
  view asks once more, with frame_max = the engine's own frame (its last played frame + 1): a restore backward or in
  place, from which the run plays forward to the target. Only when that fails too is the engine retired and the target
  replayed from the load. Every other failure (no state, a lost restore, no answer within 10 s or the hang timeout if
  shorter, an engine that died or ended with an error) retires the engine and replays from the load: the user sees the
  same picture later, never a wrong one. An answer whose state lies after the target (it moved back meanwhile), after
  an edit made while the RESTORE was on its way, or past the records the view holds, is not played from: the view asks
  again.
- **Fail closed for pictures** (built). A render run that continued from a state is checked against the session's
  trace like any other. When it differs in the frames it wrote (at or after the lowest state that engine continued
  from), the view does not go on showing it: its pictures (and preview) from that state on are dropped, the target is
  replayed from the load, and the view restores nothing for that record for the rest of its life. It also restores
  nothing for a record whose snapshots the session has turned off after a fault.
- **An edit** (also ahead of the playhead): lowers the exact engine's `stale_from`; the next RESTORE carries it.
- **Records.** `drain` keeps the view's records `[0, s)` and appends from s (today it drops records that do not start
  at the end); `check` rewinds `checked_` to at most s. As built (step S6): the view keeps the records past s too, as
  long as they are of the current version, and writes over them from s; its check compares only the records below the
  end of what the current run wrote (or what lay before its state), so records an earlier run left past the state are
  compared again only once the current run has written them again. Without this the check could pass the earlier
  run's record of a frame and then miss the current run's (the view track's negative control: a stale state restored
  at 1453 drew its frame while the check had already passed the earlier, right record). An edit cuts the records at
  its frame. `bts_view_records` therefore gives the records of the current version the render engine has played: the
  current run's and, when that run continued from a state, the records before its state and those of earlier runs
  past it that it has not played again yet.
- **Where a poser comes from.** A poser is made only from the exact engine when a seek back is replayed by a new
  engine (`start`). Every seek back that a state of the exact engine serves restores it in place, the first one too
  (until 2026-12-12 the first seek back still made the poser and replayed from the load; a new engine boots and loads
  for about 1 s, a restore takes about 0.1 s). A record switch retires both.
- **A new engine** (the view opened, a record shown, a seek back with no state of the exact engine at or before it)
  first gets the records known without playing them (`known_records`): the traces kept beside the store's states,
  chained from frame 0, or the poser's records when they reach further. It restores the newest stored state at or
  before the target that they reach instead of playing from the load (`start_from_state`; a refusal or any failure
  replays from the load once), and a far seek forward inside them restores too (`restore_point` counts them). A
  restore takes the records before its state from them (`take_known`); the run's check against the session's trace
  covers them like any other records.
- **Cost.** About 8 ms of restore plus up to one interval of frames at 4 500-7 800 frames/s, under 0.13 s at 528
  frames (the first estimate). Measured in the product gate (the final engines, 960 x 720, no previews, one view at a
  time): the median seek back took 86 ms on SR01, 109 ms on SR06, 118 ms on HS04_6925_2_27_295_esc and 212 ms on HS12
  with snapshots, against 1 456, 1 542, 2 996 and 5 811 ms replaying from the load. The render engine's states are
  larger than a compute engine's (below), so its share of the budget keeps fewer of them on a long record (in the
  integrator's run a seek on HS12 to 2 129 started from the state at 481). A far seek forward whose restore forward
  is refused is served by the retry from an early state and costs about as much as a replay from the load (HS12 20.8
  s against 20.9 s); its pictures are right.
- **Pictures after a restore** (G6). The render engine's pictures after a restore equal the straight run's when the
  same frames are drawn after the state; drawing keeps history of its own (a mesh's draw counter, its render groups,
  the transparent list), which the state carries (items 23c, 25, 25b, 25c), so a seek's picture still depends on which
  frames were drawn before it, as without restores (`docs/engine.md` 11.4). In the render build the transparent
  objects a draw keeps no longer depend on the wall-clock time between draws (`BtsCkAccess::before_render`,
  `after_render`), which can change a picture against builds before it where two draws were a second or more apart.
- **States with drawing are larger.** A drawn mesh's record differs from the first state's from its first draw on, so
  every state stores it in full: at the end of the G6 records the mesh part is 1.9-5.2 MB per state with drawing
  against 22-78 KB without (HS13: 893 MB for 131 states in a drawing gate process). A smaller form (the drawing's
  counters apart from the geometry) is not built.

## 12. CLI and GUI

- **API** (`btstudio.h`): `bts_session_options` (struct-size versioned) gains `snapshot_interval_ms` (0 = the setting;
  -1 off) and `snapshot_budget_mb` (0 = the setting). New `bts_session_snapshots(session, record,
  bts_snapshot_info*)` (struct-size versioned: enabled, states held, bytes, oldest and newest frame, restores, last
  restore frame and ms, refusals, last refusal reason, the check from frame 0), so `bts_trace_info` keeps its layout;
  `bts_session_snapshot_frames(session, record, frames, capacity, count)` lists the frames of the states an edit
  could continue from now; `bts_session_verify` asks for the re-check of 10. New notices: `BTS_NOTICE_RESTORED` (first
  = s, code = restore µs), `BTS_NOTICE_RESTORE_REFUSED` (first = the frame asked for, code = `bts_restore_failure`:
  refused 1, lost 2, no answer 3; text = the reason; a replay from 0 follows). A snapshot fault is
  `BTS_NOTICE_DETERMINISM` with code 1. RUN_STARTED's `first` is documented as the start frame.
- **Settings** (`core/src/settings.cpp`, flat keys): `snapshots` (seconds of game time between states, or `off`;
  unset, empty and `on` are 2; any other value that is not a positive number is off), `snapshot_budget_mb` (default 1024, the session's state
  budget), `snapshot_homes` (default 2).
- **CLI** (`cli/commands.cpp`, `docs/cli.md`): global `--snapshots off|on|SECONDS` (on = 2 s; 0.001 to 3600) and
  `--snapshot-budget MB` (1 to 1048576); the run summary gains `run_start` (where the record's last run started and,
  for a run from frame 0, why: `first_run`, `off`, `no_state`, `no_engine`, `refused`, `lost`, `no_answer`, `fault`)
  and `snapshots`; `states` lists what is held, with the frames; `verify` asks for the re-check from frame 0 and
  waits for it; the REPL's `status` says where each run is without waiting. The option's default is the setting in
  the REPL and for the one-shot `states` and `verify`; any other one-shot command keeps no snapshots unless the
  option is given (it plays each record once).
  `scripts/gate_edits.py` checks edits through snapshots on the CLI path, and `scripts/gate_reference.py
  --snapshots` runs the reference gate with snapshots on.
- **GUI** (`docs/gui.md`, "Snapshots"): Settings, User (`gui/windows/settings.cpp`, after "Engine processes"): a
  Snapshots switch, the interval in seconds of game time and the memory in MB, each with a tooltip saying what it does
  and costs. The run status (`App::status`, shown by `gui/shell.cpp`) says where a run after an edit started
  ("continued from frame 5 809", or "replayed from frame 0: " and why) and, when idle, the states held ("states 21 ·
  30 MB"); its tooltip gives the record's states, the runs continued and replayed, the check from frame 0 and the last
  restore's time. A snapshot fault is a warning bar that stays until dismissed, and snapshots are off for that
  record until the engines restart. The Timeline has a snapshot bar: green where an edit continues from a snapshot,
  red where it replays from the start. The Game View uses the same settings (11).

## 13. Gates

All run by `engine/tools/gate_snapshot.py` (new) against the 37 references (`BTS_REFERENCE_DIR`), one engine process
per record, 6-8 jobs, TMP and TEMP in the run folder.

1. **G0 regression.** With snapshots off, and with captures on (every 2 s, no restore), and with the witness on,
   `trace.bin`, `events.bin`, `level.bin` and `done.json`'s run fields byte-equal to the gated engines' on 37/37, in
   all three flavours (x86p2002 with snapshots off only). Proves capture and witness are read only and the `rand`
   redirect changes nothing the trace shows. The state bytes themselves are compared inside the process only (3,
   point 2): with the witness on, every kept capture takes the witness twice (`witness_unstable` must be 0) and the
   state again after it (`witness_changed_world` must be 0). A record that keeps no state fails.
2. **G1 rule 8.5.** `--ss-gate SEED`: the straight run with captures, then every state restored once, in a seeded
   shuffled order, each run to the end and compared in the process with the straight run: every record and event byte
   for byte, and DONE's hash, finish frame, SR and SR tail. Plus per record: the first state restored twice, the last
   state restored and then an earlier one (chained), and a restore forward of the current frame. Reports per state the
   frames compared, births and deaths in its window, the bodies revived and destroyed, refusals with reasons, restore
   and verify time. The states are split over several gate processes per record; each process's own straight run
   must equal the `off` run and keep as many states as `on`, every state must have exactly one shuffled restore, and
   every played restore must have compared every frame after its state and every kept state after it. Outcomes:
   pass, restored (verified, not played: the first half of a restore forward), differs, state_differs,
   witness_differs, refused (nothing changed), lost, not_run (after a lost engine in the same process; run again, for at most 19 rounds, in a
   fresh one). Cost: 44.1 M frames over 2 434 states, 147 CPU-minutes at 5 000 frames/s, about 25 minutes on 6
   jobs, plus 2 434 restores (a formula over the 37 records, not a run). A failing state is re-run alone in a fresh
   process to separate a state fault from a chained one. Verdict (step S3a): a restore forward (kind `forward`) may be
   refused (the later state holds an object the earlier world has not made yet, question 9); such refusals are counted
   apart (`refused_forward` in the summary and the final line) and do not fail the gate; a refused backward, repeated
   or chained restore does, as lost, differing, not run and crashed ones do. Each restore entry carries its
   `direction`. The host's own exit code of a `--ss-gate` process counts a refused restore forward as allowed as well.
3. **G2 state equality.** In G1, at every later state frame the continuation captures again and compares with the
   straight run's stored state in the comparison form. Items marked live (the wall-clock fields of item 7) are not in
   the form. Any other difference fails unless it is on an exclusion list in this document with its basis. The list
   has one entry: the 2D entities' vertex and source rects (item 24), carried but not compared.
4. **G2b witness.** In G1, at the same frames, the hash of every object's `CKSaveObjectState(o, CK_STATESAVE_ALL)` (3,
   point 2) and a raw dump of every 3D entity's member block and scene-graph node (pointers written as CK ids) are
   compared between the straight run and the continuation. This is the detector that does not depend on the
   inventory: an item the inventory lacks shows here and not in G2. A difference fails, and the item is added to the
   inventory.
5. **G3 IPC.** `drive_host.py` gains a session: CONFIG, a run cancelled at 3 000, RESTORE 2 000, the run to the end,
   byte-equal to batch; a RESTORE after FINISH; a RESTORE with no state (REFUSED, nothing changed, the next RUN
   refused); x86p2002 answering REFUSED to a RESTORE and its next RUN proceeding as before. Built (step S3a):
   `engine/tools/drive_host.py` (protocol 3) gains session 5 on an engine with the capability: CONFIG (2 s), a run
   cancelled at 3 000, RESTORE at or before 2 000 (the block's `trace_count`, `frames_consumed` and `event_bytes` are
   the state's), the run to the end byte-equal to the batch run; a RESTORE after FINISH; `input_count` lowered to s +
   100 and raised again; a RESTORE before the first state (REFUSED, the counters unchanged, the next RUN refused); a
   RESTORE that succeeds after it; a CONFIG without `BTS_SS_VERIFY`; a CONFIG with half the budget and one with
   interval 0; BYE, exit code 0. On x86p2002: CONFIG ignored, RESTORE refused with "this engine keeps no snapshots",
   the next RUN byte-equal to the batch run, no SAVED. Session 6 (`--view WxH`, render) checks `engine_frame` = s - 1
   after a restore and the picture drawn after it against a straight run's. `engine/tools/gate_snapshot.py --ipc`
   runs through the messages what the batch gate runs in process, one engine process per record driven as the core
   drives it: CONFIG and the straight run (records, events, level blob and DONE equal to `off`; the SAVED frames and
   sizes equal to the `on` run's store log), seeded restores played to the end (`--ipc-restores`, default 4), a restore
   forward, the stale-state case and the G4 edits, a RESTORE before the first state and one that succeeds after it; a
   second process with `--ss-test lose` (LOST answered, the next RUN and RESTORE refused, exit 0 at BYE); with
   `--exe-x86` a third process on x86p2002.
   With the store (2026-12-10, snapshot version 2) session 5 writes its states into a folder and names the file in
   each RESTORE; the budget's CONFIGs are gone, the RESTORE with no state asks for a file that is not there, and a
   second engine process that has only loaded the level restores a file the first wrote and plays to the end.
   `gate_snapshot.py --ipc` is removed: what it ran through the messages is run by `gate_snapshot_files.py`
   (another process's files), `drive_host.py` (the messages) and `scripts/gate_edits.py` (the edits, through the
   program).
6. **G4 edited continuations.** Per record 3 seeded edits (a key run changed for 50 frames at a seeded frame k): the
   engine plays the original, restores the newest state at or before k and plays the edited input (`--ss-edit`); the
   result must equal a batch run of the edited record from 0, byte for byte. This is the product's case, which rule
   8.5's same-input continuation does not cover. Plus per record the stale-state case of 7: play to the end, restore
   an early state, edit a frame ahead of the playhead while playing, play past it, restore a state between the edit
   and the old end (the rules must have dropped the stale ones, so the newest valid state at or before it is used),
   play to the end, and compare with a run of the edited record from 0. Run in batch with a scripted sequence and in
   G3's IPC session.

   Built in batch (S2; `gate_snapshot.py --g4`, engine options of 8.4). Per record the edit's first frame k is
   seeded among the frames with the ball under control (between BALLNAV on and off, before a game over, at or after
   the first state), and the key is one of the arrows, held for 50 frames where it was released at k or released where
   it was held, so k is the first changed frame and the edit reaches the ball. Each edit runs as `--ss-edit RAW
   --ss-edit-from k` and as a plain run of RAW from 0 without snapshots; `trace.bin`, `events.bin`, `level.bin` and
   `done.json`'s run fields must be byte-equal, the restore must be of the newest state at or before k and must have
   dropped exactly the states after k, and the process's own run of the record (`OUT/record/`) must equal the `off`
   run. An edit counts as changing the run when the from-0 trace differs from `off`'s at or after k in a field other
   than the echoed input keys; at least one of the three per record must. The stale case: A seeded in the first third
   of the record, P = A + 1-599, k = P + 1-599 (a frame with the ball under control), Q = k + 50 + 1-599 with a state
   after Q; T is the first state held after Q (one the record's own run took, made stale by the edit). It must equal
   its run from 0, and the second restore must have dropped every state after k (at least one of them taken after Q)
   and restored one at or before k. With the drop switched off (`--ss-keep-stale`, `--stale-control`) the second
   restore is a restore forward of the stale state; that control must give a continuation that differs from the run
   from 0 on at least one record whose edit changed the run (a refused restore forward shows nothing and is not
   counted). With `--budget MB` every run keeps at most MB of states and the gate replays each run's `store_log`: every
   budget drop must be the state the rule of 7 names, and the states held at the end must be the replay's.
7. **G5 negative controls.** `--ss-omit tt_time` must fail on SR01 (the spike: points 970 vs 969 at the first frame
   after a 5000:5200 restore); `--ss-omit entities` (E without 23b) must fail G1, G2 or G2b; `--ss-corrupt` (one ulp
   on the ball core, stored into the state, so the verify passes) must fail G1; `--ss-omit cameras` (or `meshes`)
   with the witness must be named by the witness, a control only the state comparison and the witness can see;
   `--ss-keep-stale` (no state dropped before a restore chooses) must make G4's stale case differ on at least one
   record. A gate that passes any of them is broken.
8. **G6 render.** The render flavour passes G0-G2b; then its pictures: for 6 records, frames drawn after a restore
   equal the straight run's pictures of the same frames byte for byte (batch `--view-frames`). As built:
   `gate_snapshot.py --pictures` (render build only) gives each gate process `--render 960x720`, `--ss-pictures` and a
   seeded `--view-frames` list: for each of its states s, frame s (the first frame played after the restore), one
   frame 1-40 frames later and one 600-12 000 frames later (at most the run's last frame). The straight run keeps its
   pictures in memory (the host takes them from the view instead of PNG files); every played continuation draws the
   listed frames from s on and compares each with the straight run's picture byte for byte. Its count must equal the
   straight pictures at or after s (bookkeeping), and a continuation otherwise equal whose pictures differ is
   `picture_differs`; the first differing picture of a restore is saved as PNG with the straight one and a mask, and
   each process saves the first equal pictures of its first played restore as a sample. Since the straight run and
   every continuation draw the same frames after s, history the drawing itself keeps (draw counters, render groups,
   the transparent list) is compared too, and it is state: items 23c, 25, 25b and 25c. Test switch:
   `--ss-keep-render groups,vertices,textures` leaves drawing's own caches as they are. Run on 8 records of 8 levels
   (SR01_1_14_457_264, HS12_9670_4_24_849, HS13_8484_4_17_833, SR03_1_46_066_240, HS04_6925_2_27_295_esc,
   SR06_1_36_163_132, SR08_1_59_626_264, SR11_2_00_382_132); results in "Built", step S2.
9. **Product checks** (10): the [s, v) comparison with events, the verify, the DONE hash, the sampled re-check from 0.
   As built they run in every session with snapshots on, and the tests of `tests/test_snapshot.cpp` make each of
   them catch a wrong continued run of the fake engine. On the CLI path, with the real engines:
   `scripts/gate_edits.py` (`docs/cli.md`, "Edits through snapshots": per record seeded edits through one session with
   snapshots on, each compared byte for byte with a fresh run of the edited record from frame 0, and the session's
   `verify` after each), and `scripts/gate_reference.py --snapshots SECONDS` (the reference gate with snapshots on
   in every CLI run; the CLI's runs must still equal the batch runs).

Not all 37 references are finished runs. Four of the five `gate_host.py` does not judge (`NOT_JUDGED` in
`engine/tools/gate_simtool.py`) lose every life and end with the input running out after the game over: HS09, SR09,
SR03_1_46_066_240 and SR08 (lives 3, 2, 1, 0, the last state a little before the game over, after which none is
taken). HS13 finishes. On these records every state is restored from the end of a run past the game over, so the
gate restores backward across deaths, the last life and the game over (92 of their 128 states lie before the last
lost life). Paths no reference reaches: a restart from the pause menu (Delete Dynamic Objects, Remove Attribute,
Object Delete in Event_handler), the tutorial, level exit, joint images (the spike set none). A restore across one of
them is not proven by the gate; G1's per-state report names what each window contained.

## 14. Steps

No package and no gated engine build between S1 and S3: S1 and S2 commits change the tree's engine id without a gate.
Built (section "Built"): S1 to S7; S1's gate also ran on SR11_2_00_382_132. S3a's one rebuild gave
the engines `bts-x64soft-ba5ba279-41699a95`, `bts-render-ba5ba279-a2aef565` and `bts-x86p2002-ba5ba279-c4f70c2b`,
gated as the product's engines (`docs/engine.md` 5.1). S3b to S6 were built side by side in separate tree copies,
plus a sixth track for the Timeline's snapshot bar, and merged without a conflict. The default switch of S7 came in its
own commit after that work.

| Step | Deliverable | Files owned | Gate | Needs |
|---|---|---|---|---|
| S1 | Engine-side round trip in batch mode: the inventory of section 4, the census and allocator, patch 0009, the `rand` redirect, the batch options, the witness; the parameter-type census; the size of a complete state | `engine/host/studio_snapshot.*`, `studio_ck_state.*`, `studio_rand.*`, `studio_host.cpp/.h` (batch only), `engine/patches/common/0009-*.diff`, `engine/tools/gate_snapshot.py` | the patch-order check of 8.1; G0 on 37 (x64soft); G1 + G2 + G2b + G5 on SR01_1_14_457_264, SR09_1_29_321_264, HS01_4736_1_32_258, HS12_9670_4_24_849 (every state); the generator test x86 and x64 | a non-gated `--out` under `runtime/` |
| S2 (built) | Full gate: G1, G2, G2b, G4, G5 on 37/37; fixes found there; the render picture handlers and G6 in a non-gated render build | as S1, `engine/host/render/*` | G0-G2b, G4-G6 | S1 |
| S3a (built) | Engine-side protocol: `proto/bts_snapshot.h` (or `engine/host/`, question 1), the host's IPC messages and counters, `studio_view.cpp`'s restore hook, `drive_host.py`, the `host_files` line of `build_engine.py`, `proto/README.md` section; then ONE rebuild of x64soft, x86p2002 and render into fresh folders and the full re-gate: `gate_host.py`, `gate_reference.py`, the checks of `docs/engine.md` 11.4, G0-G6 | `proto/bts_snapshot.h`, `proto/README.md` (one section), `engine/host/studio_host.cpp` (IPC), `engine/host/render/studio_view.cpp`, `engine/tools/drive_host.py`, `engine/build/build_engine.py` (one line) | all | S2 |
| S3b (built) | Core-side test support: the fake engine's restore model, `tests/c_header.c` | `tests/fake_engine/main.cpp`, `tests/c_header.c` | offline tests | S3a's header frozen; after the retail job's S2 (it gives the fake engine a retail mode) |
| S4 (built) | Core: home engines, restore, fallback, checks, pool, API, settings | `core/src/engine.*`, `core/src/session.*`, `core/src/api.cpp`, `core/include/btstudio/btstudio.h`, `core/src/settings.*`, `tests/test_session.cpp` | offline tests against the fake engine (edit at k with a state, without one, REFUSED, LOST, a timeout, death while idle, capacity exceeded, debounced edits, user cancel keeps the home); a CLI script on 8 records: edits at seeded frames, results equal to replays from 0 | S3b; after the retail job's S2 (same core files) |
| S5 (built) | CLI and GUI surface | `cli/commands.cpp`, `cli/main.cpp`, `tests/test_cli.cpp`, `docs/cli.md` (with S7); `gui/app.cpp`, `gui/shell.cpp`, `gui/windows/settings.cpp` | `tests/test_cli.cpp`; GUI screenshot runs | S4; CLI after the retail job's `cli/commands.cpp` steps in flight; GUI after the GUI repair |
| S6 (built) | Game View seek back | `core/src/view.*`, `tests/test_view.cpp` | the view checks of `docs/engine.md` 11.4 plus seeks back measured and checked against the straight pictures | S3a, S4 |
| S7 (built) | Docs and the default switch | `docs/snapshots.md` (this), `docs/design.md` 8.5, 10.3, 10.4, 19; `docs/engine.md` (new section), `docs/core.md`, `docs/cli.md`, `docs/gui.md` | the full gate's results recorded; the default flips in its own commit | S1-S6 |

Parallel work: S1 splits into the CK half (`studio_ck_state.*`, patch 0009's friend hunks and accessor hunks), the
physics and host half (`studio_snapshot.*`, `studio_rand.*`, the CMake hunk) and the gate script, joined in
`studio_host.cpp` by one owner. S3b and S4 can start against the fake engine once S3a has frozen the header, while
S3a's rebuild and re-gate run. S6 waits for S4's `Engine` changes.

Collisions with work in flight (from `docs/retail-design.md`'s step table and the GUI repair): the retail job's S2
edits `core/src/engine.hpp/.cpp`, `settings.cpp`, `btstudio.h`, `api.cpp`, `tests/fake_engine/main.cpp` and
`tests/CMakeLists.txt`; its S3, S8a and S9 edit `cli/commands.cpp`, `tests/test_cli.cpp` and `docs/cli.md`; its S7,
S8b and S9 edit `gui/app.cpp/.hpp`, `gui/shell.cpp`, `gui/windows/settings.cpp`; its S10 edits `docs/design.md`,
`docs/core.md`, `docs/gui.md`; its S0 edited `proto/README.md` and `tests/c_header.c`. The GUI repair edits `gui/*`.
At the time of writing the working tree also held, uncommitted: the retail S2 edits (`core/src/engine.*`,
`settings.cpp`, `setup.*`, `os*`, `btstudio.h`, `api.cpp`, new `core/src/retail*`, `tests/fake_engine/main.cpp`,
`tests/CMakeLists.txt`, `tests/test_retail.cpp`), and another job's engine change: a new
`engine/patches/common/0008-tassupport-menu-exit.diff` (the level load closes the main menu) with edits of
`engine/host/render/studio_view.cpp`, `studio_render.*` and `docs/engine.md`. That job moves every engine build id and
needs its own rebuild and re-gate.

Order: S1 and S2 build on the tree with that engine change included (their gates compare against engines built with
it, so they wait for it to be committed, or carry it in their non-gated build); they touch no file of the retail or GUI
work. S3a edits `engine/host/render/studio_view.cpp`, so it follows that engine job, and its one rebuild and re-gate
replaces a second one if the two land together (question 10). S3b and S4 follow the retail S2's merge; S5's CLI part
goes between the retail steps that hold `cli/commands.cpp`, its GUI part after the GUI repair; S7's edits of shared
docs come after the retail S10 or are merged with it. `proto/bts_proto.h`, `proto/bts_retail.h` and `mod/*` are not
touched by any step.

## 15. Questions for the maintainer

Answered for steps S3a to S6 (2026-12-09): questions 1, 3, 4, 6, 7 and 9 by the maintainer, as marked **Answer**; the
others are marked with what the work did (**As built**), which is not a decision.

1. **Protocol.** Recommendation: a new header `proto/bts_snapshot.h` with its own version, a HELLO capability bit,
   `BTS_PROTO_VERSION` unchanged, so the retail mod and its gate are untouched (its build id hashes `bts_proto.h`); it
   needs one line in `engine/build/build_engine.py`, a file outside the set this work was told it may change. Default
   without an answer: the same header at `engine/host/bts_snapshot.h` (copied and hashed by the existing glob, no
   script edit; the core includes it in place). Alternatives: (a) the same messages added to `bts_proto.h` without a version bump: no build-script
   change, but the mod's build id moves at its next build and the file's own rule ("changes whenever any layout or
   meaning here changes") is bent; (b) protocol 4: the mod rebuilt, reinstalled in the retail copies, `docs/retail.md`
   and `docs/retail-design.md` edited, the retail gate re-run, and S3a ordered after the retail gate (its S4).
   **Answer**: the recommendation. `proto/bts_snapshot.h` with its own version and a HELLO capability bit;
   `BTS_PROTO_VERSION` and `proto/bts_proto.h` do not change; `engine/build/build_engine.py` gets the one line that
   copies and hashes the header.
2. **`rand()` on Linux and macOS.** The redirect reproduces MSVC's generator everywhere, which changes the decoration
   randomness of the non-Windows engines (the ball does not use it, `docs/engine.md` 2.1). Recommendation and default:
   the same generator on every platform. **As built**: the same generator on every platform (the rand self-test
   passed on x64, x86 and Linux in step S2, and on the x64 and x86 engines that ship); snapshots are on by
   default everywhere.
3. **Budgets and interval.** Defaults: 2 s, 1 GB of states per session (about 93 MB per engine at pool 8 with 2 idle homes), 2 idle home
   engines. Recommendation: keep, and revisit after S1's size measurement. **Answer**: keep (2 s, 1 GB, 2 idle home
   engines).
4. **Eviction.** Even spacing (default) or keep the states near the last edits denser. Recommendation: even spacing.
   **Answer**: even spacing.
5. **Strictness of the gate.** Are G2 and G2b required to switch snapshots on, or only rule 8.5 (G1)? Recommendation
   and default: required, with an exclusion list that starts empty. **As built**: the continuation gates of this work
   ran the state comparison and the witness on every state of all 37 references (compute) and on 8 records
   (render) and passed; the edited continuations through IPC and the picture gate ran without the witness. The
   list holds item 24's one entry.
6. **Render pictures.** Snapshots for the Game View only after G6 (pictures byte-equal after a restore), or earlier
   with pictures after a restore labelled. Recommendation and default: after G6. **Answer**: G6 passed in step S2,
   and the Game View uses snapshots for its seeks (11).
7. **The background re-check.** Every restored COMPLETE version while idle (default), or on demand only. **Answer**:
   every restored complete version while idle, and on demand (`bts_session_verify`, the CLI's `verify`); the engine's
   verify after every restore stays on as well.
8. **Platforms.** Turn snapshots on per platform only after that platform's own G1 run. Recommendation and default:
   yes; Windows first. **As built**: the engines that ship are gated on Windows; on Linux the x64soft engine's
   snapshot gates ran on six records and the product's edits on two (section "Built"), and the render engine's
   snapshot and picture gates did not run there, so the Game View on Linux restores without a gate of its own;
   snapshots are on by default on every platform and no switch is per platform.
9. **Refusals the gate finds.** When G1 shows a class of object destroyed inside windows other than array cells and
   the shadow material, handle it (for example a chunk kept at destruction time) or accept the refusal and its replay
   from 0. Recommendation: decide on G1's counts. Counts (step S2, section "Built"): on the 37 references no restore
   backward is refused and 81 restores forward are (life-ball HUD copies and materials not made yet), so no class of
   backward refusal needs objects made again; making those objects would serve restores forward only. **Answer**:
   accept the refusals. x86p2002 keeps no snapshots and answers a restore with a refusal; refused restores forward
   stay refused, and the caller plays forward or replays (the session replays from frame 0, the Game View asks once
   more at its engine's own frame, 11).
10. **One rebuild with the menu-exit engine change.** Another job's common patch 0008 already moves every engine build
    id. Rebuild and re-gate once for both (S3a waits for it, or it waits for S3a), or twice? Recommendation: once, with
    S3a following the menu-exit change's commit; default: twice (no step waits for another job's gate). **As built**:
    the menu-exit change (patch 0008) was committed before this work, so S3a's one rebuild and re-gate covered both.

## 16. Risks

- State outside the inventory: G2b and the re-check from 0 are the defence; the spike's 91-line residue shows such
  state exists, and paths no reference reaches (13) are not covered.
- The spike's A = 50 crash is not located. The first-state rule now rests on measured changes after `LEVEL_START`
  (5.6: attributes and the sky), not on the crash; the sky's gap in those frames is open.
- Edited continuations rest on every cache a later Physicalize or build consults being restored: one such cache,
  the physics' named collision surfaces (4b), made edited continuations differ from their runs from 0 until it was
  carried; another cache of that kind would show only in G4 or the re-check from 0, not in a same-input continuation.
- The handle-block reset (item 5) is a measured fix; a block whose reset callback does more than free its handle could
  break a restore it is not measured on.
- Strict `set_savestate`, the final raw write E, the graph delayed-link lists, the allocator, groups, input edges,
  sound minions and `rand` are restored in every gate run; step S2's gate ran them on all 37 references.
- `CKSaveObjectState` as a witness was neither read only nor reproducible as first built (3, point 2); both are now
  checked at every kept capture. It still leaves out behaviours and the address locals of handled blocks.
- Refusals by object churn fall back to a replay from 0; frequent ones would make snapshots slow, not wrong.
- A stored state ahead of the playhead going stale after an edit ahead of it: closed by `stale_from` and `drop_after` (7), which live in the core; a core bug there restores old input silently past the verify, so G4's stale-state case and the re-check from 0 guard it.
- A complete state is 1.5-2.4 MB on the gate's records, and HS12 holds 312 MB of states at 2 s, over the 256 MB
  per-engine default: the budgets thin states to a coarser spacing than 2 s on long records (section "Built").
- Memory: about 90-120 MB per kept idle home engine before states, plus the session's state budget; an engine's
  commit grows by about 1.4 times the state bytes the budget counts (7, measured on HS12), so the budget understates
  what the states commit.
- Capture costs about 9 % of a straight run's speed on HS12 at one state per 2 s on the engines that ship (4 973-5 048
  frames/s against 5 450-5 503 without states, no other engine running, the first of four runs left out; the compute
  gate's timing in section "Built"), more under load; it was about
  12 % before the named collision surfaces' identity became a byte comparison.
- A restore forward (a later state into the world of an earlier frame) is refused when the later state holds an
  object the world has not made yet (a life-ball HUD copy, a material), since only data-array cells, shadow
  materials and named collision surfaces are made again; the core falls back to a replay.
- Patch 0009 touches many CK headers and block sources; a BallanceMMO bump must carry it, and it must keep applying
  under `render/0001` and `x86p2002/0001`.
- Every later change of `engine/host/*`, the patches or `proto/bts_snapshot.h` changes the engine ids and needs the
  gates of 13 again.
- The full gate takes about an hour for x64soft with the witness on 4 engines (measured in step S2) and must be
  rerun on every engine rebuild.

## Built

### Step S1: the engine side in batch mode

Step S1, the engine side in batch mode, is built: the inventory of section 4 with the corrections above, the census
and allocator, patch 0009, the `rand` redirect, the batch options of 8.4, the witness, and
`engine/tools/gate_snapshot.py`. Nothing the core or the user can reach uses it yet; the protocol (9) and everything
after it are later steps. The gated engines stay those of `docs/engine.md` 5.1; the tree's engine ids from this
commit on are not gated builds (14).

**Builds.** From the tree of this commit (2026-12-08, fresh builds, 8 jobs): `bts-x64soft-ba5ba279-543f47e7`,
`bts-x86p2002-ba5ba279-17c0c716`, `bts-render-ba5ba279-c5fdfd4d`; x64soft and render also with GCC in the Linux
build image, with the same ids. The build script's ids for the commit before it are
the gated `bd37c8d6`, `5db8de66`, `0b70c1e8`. Patch order: common 0001-0009 then `x86p2002/0001`, and common
0001-0009 then `render/0001`, apply in a fresh export and build.

**G0, snapshots off, every flavour.** `gate_host.py` on the 37 references: GATE R 32/32 and GATE B finish 32/32, SR
32/32, events 32/32 on x64soft, render, x86p2002 with the source physics and x86p2002 with the 2002 DLL, every run
exiting 0. Each of the four is byte-equal to the gated engine's run of the same backend on 37/37: `trace.bin` whole
(the `followers` byte included), `events.bin`, `level.bin`, `trace.txt` and `done.json`'s run fields.

**G0, captures and witness, x64soft, 37/37.** Snapshots off, on (a state every 2 s: 27 to 135 states per record,
2 299 in all, 4.19 GB) and on with the witness give `trace.bin`, `events.bin`, `level.bin` and `done.json`'s run
fields byte-equal to each other and to the gated x64soft engine's runs on 37 of 37. Inside the process the witness
changed nothing and was reproducible at every kept capture (`witness_changed_world` 0, `witness_unstable` 0 on all
37). It saved 47 149-58 062 objects per capture and left out 4 591-5 372 by its fixed rule.

**G1, G2, G2b on five records** (every state restored once in a shuffled order, seed 1, plus per gate process a state
restored twice, a chained restore and a restore forward; the witness on; SR01, SR09 and SR11 in 2 processes, HS01
and HS12 in 3):

| Record | States | Restores | Played, all equal (records, events, end, every later state, witness) | Restored, not played | Refused | Lost | Differ |
|---|---|---|---|---|---|---|---|
| SR01_1_14_457_264 | 38 | 46 | 44 | 2 | 0 | 0 | 0 |
| SR09_1_29_321_264 | 34 | 42 | 40 | 2 | 0 | 0 | 0 |
| SR11_2_00_382_132 | 63 | 71 | 67 | 2 | 2 | 0 | 0 |
| HS01_4736_1_32_258 | 48 | 60 | 54 | 3 | 3 | 0 | 0 |
| HS12_9670_4_24_849 | 135 | 147 | 141 | 3 | 3 | 0 | 0 |
| total | 318 | 366 | 346 | 12 | 8 | 0 | 0 |

Per state: 318 of 318 played to the end and equal everywhere. 14 988 later states compared, 0 differing in the
comparison form, 0 in the witness. Every state had exactly one shuffled restore, every equal continuation compared
every later frame and every kept later state, and every gate process's own straight run equals `off` with as many
states as `on`. Restores made 3 476 born objects go, 1 958 data-array cells again, revived 4 543 bodies, destroyed
7 841, reset 9 798 handle blocks, made 158 springs and parsed a Calculator's expression again 144 times (other runs
of the same gate reset 9 820 blocks or made 155 springs: a block is reset when the address its handle local holds
changed, `handle_blocks` in `studio_snapshot.cpp`, and heap addresses differ between runs; two identical runs of
the older base varied the same way; every outcome was the same). Restore median 6.7 ms, max 15.4 ms; verify median
32.4 ms, max 50.5 ms (witness on, 6 engines of this work and other jobs on the machine). Every outcome is the same
as on the older base's final build, restore by restore.

**Small score balls in flight.** The host's cache of score-ball objects is cleared by a restore and found again from
the restored scene. 109 of the 318 states were taken while small balls were in flight (`followers` > 0 in the
straight run's record of frame s - 1, up to 27; HS12 79, HS01 25, SR11 4, SR09 1); all 109 continuations are equal,
the record's `followers` byte included.

**Refusals.** All 8 are the restore forward of a gate process (a later state restored right after an earlier one),
refused before anything changed because an object of the later state has not been made yet in the world of the
earlier one: a life-ball HUD copy (2dEntity, HS01 id 24565 three times, HS12 id 24568 three times) and a Material (SR11
id 59100 twice). Only data-array cells and shadow materials are made again (5.4).

**G5 negative controls on SR01** (2 gate processes, every state; each must fail and does):

- `--ss-omit tt_time`: 44 of 44 played restores differ, each at its own state's frame (`points`).
- `--ss-omit entities` with the witness: 24 differ at their own frame, 14 lost ("a scene-graph node's children differ
  after the restore"), 8 not run; the witness at the restore names `Cam_OrientRef` first.
- `--ss-corrupt`: 40 of 40 played restores differ at their own frame (`ball_matrix`, `ivp_pos`, `ivp_quat`); one lost,
  the first state, which has no ball to move.
- `--ss-omit cameras` with the witness: every one of 46 restores is caught; the witness names exactly the omitted
  object at every restore ("36015 (Target Camera InGameCam) section 0x0fc00000"), and 42 of them also have later
  states differing.

**Gate script checks.** A record that keeps no state fails (SR01 with an interval longer than the record: "no state
kept"). A gate process with an extra state fails on its straight run and on the bookkeeping (11 problems named).

**Rand generator.** 3 seeds x 10^6 draws equal to the UCRT's on the 64-bit (x64soft) and the 32-bit (x86p2002) build.
x86p2002 refuses `--snapshots` (exit 2).

**Size.** A state at the end of the record: SR01 1.49 MB, SR09 1.87 MB, SR11 1.93 MB, HS01 1.62 MB, HS12 2.37 MB
(HS12: particles 1.10 MB, parameters 0.27, entities 0.19, behaviours 0.18, allocator 0.17, links 0.09, meshes 0.05,
arrays 0.05, sound 0.04, blob 0.10, physics bookkeeping 0.03). At 2 s: SR01 38 states 56.2 MB, SR09 34 / 63.5 MB,
SR11 63 / 116.3 MB, HS01 48 / 74.9 MB, HS12 135 / 311.9 MB, over the 256 MB per-engine default of 7. The baseline
(the first state's object table and picture records) adds 3.7-4.4 MB once per engine.

**Capture cost** (one engine of this work at a time, other jobs on the machine, two runs each): SR01 8 292-9 927
frames/s with snapshots off, 8 484-8 833 with a state every 2 s, capture 5.8-5.9 ms mean, 8.1 ms max; HS12 4 788-4 832
off, 4 449-4 484 on, capture 8.1 ms mean, 12.9 ms max. The trace hashes are equal off and on. Under the gate's load
(6-12 engines) a capture took 8.7-12.5 ms mean.

**Linux, and the fault it found.** The first GCC build restored nothing: the first restore of every gate process
ended in "stack smashing detected". The restore's check asked `CKBehavior::GetInputParameterObject(0)` of every
block holding a handle, and that engine function copies the input's value, whatever its type and size, into a
4-byte local; an input that is a vector or a string wrote past it. The MSVC builds made the same overwrite without
a visible effect. The host now reads the input only when its type is an object's and its size an id's
(`input_object` in `studio_snapshot.cpp`); every figure of this section is from the builds after that fix, except
the capture cost and the gate script's own failing cases, which were run on the build before it (the fix changes
one line of the restore's check and the self-test below). On Linux with the fixed build: `gate_host.py` with
snapshots off on x64soft and render, GATE R and GATE B 32/32 each, byte-equal on 37/37 to the Linux runs of the
commit before (which are byte-equal to the Windows runs); the gate with the witness on SR01, SR11 and HS12 (2 gate
processes each): read only equal, 236 of 236 states played and equal, 260 restores, 250 played and equal, 6
restored, 4 refused (the same restores forward), 0 lost or differing, 12 628 later states compared. The render
flavour was not run with captures on Linux. `--rand-selftest` compares with the C library's `rand()` only where
that is the UCRT; elsewhere it checks the first 8 draws after seed 1 against the UCRT's known values (glibc's
generator is another one), and passes on Linux.

**Before this commit (step S1 on the older base, engines of patch 0008 before the `followers` count).** The same gate
on the same four records (SR01, SR09, HS01, HS12) gave 255 of 255 states played and equal with the witness, 295
restores, 6 refused (the same forward restores), 0 lost or differing; a review added SR11 with 63 of 63; the read-only
run passed on 37/37 against that base's gated x64soft engine. On the way it found and fixed: a joint and a force
controller made again without their order or core, Set Physics Spring's actuator (no joint image), the scene-graph
children order, the witness's two sources of heap bytes, the Calculator's node stack, and the picture state and
cameras outside the first inventory. A state budget (`--snapshot-budget 20` on SR01: 14 of 38 states kept, 17 of 17
played restores equal) and `--ss-dump` were run there, and `--ss-omit meshes` was named by the witness at every
restore.

**Not run or not exercised.** Continuations on the other 32 references (S2's full gate); the render flavour
with captures (it keeps states but was run with snapshots off only; x86p2002 has none); the edited continuations, the IPC session and
the picture gate; intervals other than 2 s; `--ss-capture-at` outside the gate script's own failing case;
`--snapshot-budget`, `--ss-dump` and `--ss-omit meshes` on this base. Not run on this tree either, since no
program changed and the engines' output with snapshots off is byte-equal to the gated engines': GATE A against
plain SimTool, GATE X, `scripts/gate_reference.py` through the CLI, and ctest. Built but not triggered by any run: `BtsSkySet` (no restore made a sky go; the born classes were
2dEntity, Material and Parameter Out only) and the refusals for a constant block's bytes, a dependency option, a
mesh's structure, a material's render callback and a data-array column that owns memory (0 refusals for these
reasons). Paths no reference reaches (13) are not covered.

### Step S2: the full gate, edited continuations, pictures

Step S2 is built in batch mode, on the engine side only (the protocol and everything after it are later steps): the
full continuation gate on all 37 references with its fixes, check-time refusals for the conditions that used to lose
the engine during the apply, the named collision surfaces of the physics (4b), the edited continuations and the
store's `drop_after` (7, 8.4), a first-state rule that waits for the camera (5.6), the picture state of the render
flavour and the picture gate (G6), and the test switches `--ss-test`, `--ss-keep-stale`, `--ss-keep-render`. The
gated engines stay those of `docs/engine.md` 5.1; the tree's engine ids are not gated builds (14).

**Builds.** From this tree (2026-12-09, fresh builds, 6 jobs): `bts-x64soft-ba5ba279-5de1bfca`,
`bts-x86p2002-ba5ba279-1762bbbc`, `bts-render-ba5ba279-6656cbf5`; x64soft and render also with GCC in the Linux build
image, with the same ids. Patch order unchanged: common 0001-0009 then `x86p2002/0001`, and common 0001-0009 then
`render/0001`, applied in a fresh export.

**G0, snapshots off, every flavour.** `gate_host.py` on the 37 references: GATE R 32/32 and GATE B finish 32/32, SR
32/32, events 32/32 on x64soft, render, x86p2002 with the source physics and x86p2002 with the 2002 DLL, every run
exiting 0; each byte-equal to the gated engine's run of the same backend on 37/37 (`trace.bin` whole, `events.bin`,
`level.bin`, `done.json`'s run fields). On Linux: x64soft and render built with GCC: GATE R and GATE B 32/32 each,
byte-equal on 37/37 to the Linux runs of the commit before step S1.

**G0, captures and witness, 37/37.** x64soft and render (without a window): snapshots off, on (a state every 2 s,
2 299 states, 4.20 GB) and on with the witness byte-equal to each other and to the gated engine's runs on 37 of 37,
`witness_changed_world` and `witness_unstable` 0 everywhere; the witness saved 47 149-58 062 objects per capture and
left out 4 591-5 372.

**G1, G2, G2b on all 37 references** (x64soft; every state restored once in a shuffled order, seed 1, plus per gate
process a state restored twice and a restore forward; the witness on; 3 gate processes per record):

| Record | States | Restores | Played, all equal | Restored, not played | Refused backward | Refused forward | Lost | Differ |
|---|---|---|---|---|---|---|---|---|
| HS01_4736_1_32_258 | 48 | 60 | 54 | 3 | 0 | 3 | 0 | 0 |
| HS01_4738_1_31_317 | 48 | 60 | 54 | 3 | 0 | 3 | 0 | 0 |
| HS01_4740_1_30_344 | 48 | 60 | 54 | 3 | 0 | 3 | 0 | 0 |
| HS01_4741_1_29_696 | 47 | 59 | 53 | 3 | 0 | 3 | 0 | 0 |
| HS02_5874_2_02_751 | 64 | 76 | 70 | 3 | 0 | 3 | 0 | 0 |
| HS02_5885_1_57_481 | 61 | 73 | 67 | 3 | 0 | 3 | 0 | 0 |
| HS03_4906_1_56_934 | 61 | 73 | 67 | 3 | 0 | 3 | 0 | 0 |
| HS04_6925_2_27_295 | 75 | 87 | 81 | 3 | 0 | 3 | 0 | 0 |
| HS04_6925_2_27_295_esc | 77 | 89 | 83 | 3 | 0 | 3 | 0 | 0 |
| HS05_5046_2_26_749 | 75 | 87 | 81 | 3 | 0 | 3 | 0 | 0 |
| HS06_5156_2_31_949 | 78 | 90 | 84 | 3 | 0 | 3 | 0 | 0 |
| HS07_5008_2_35_802 | 80 | 92 | 86 | 3 | 0 | 3 | 0 | 0 |
| HS08_5721_3_09_448 | 99 | 111 | 105 | 3 | 0 | 3 | 0 | 0 |
| HS09_6170_2_04_662 | 28 | 40 | 37 | 3 | 0 | 0 | 0 | 0 |
| HS10_5523_2_48_443 | 88 | 100 | 94 | 3 | 0 | 3 | 0 | 0 |
| HS11_6040_2_59_745 | 93 | 105 | 99 | 3 | 0 | 3 | 0 | 0 |
| HS12_9670_4_24_849 | 135 | 147 | 141 | 3 | 0 | 3 | 0 | 0 |
| HS13_8484_4_17_833 | 131 | 143 | 137 | 3 | 0 | 3 | 0 | 0 |
| SR01_1_14_457_264 | 38 | 50 | 47 | 3 | 0 | 0 | 0 | 0 |
| SR01_1_15_797_240 | 39 | 51 | 48 | 3 | 0 | 0 | 0 | 0 |
| SR01_1_16_726_240 | 40 | 52 | 49 | 3 | 0 | 0 | 0 | 0 |
| SR02_1_28_992_264 | 46 | 58 | 55 | 3 | 0 | 0 | 0 | 0 |
| SR02_1_33_070_240 | 48 | 60 | 54 | 3 | 0 | 3 | 0 | 0 |
| SR03_1_36_884_264 | 50 | 62 | 56 | 3 | 0 | 3 | 0 | 0 |
| SR03_1_46_066_240 | 39 | 51 | 48 | 3 | 0 | 0 | 0 | 0 |
| SR03_1_50_730_264 | 57 | 69 | 63 | 3 | 0 | 3 | 0 | 0 |
| SR04_2_04_431_264 | 63 | 75 | 69 | 3 | 0 | 3 | 0 | 0 |
| SR05_2_10_850_264 | 67 | 79 | 73 | 3 | 0 | 3 | 0 | 0 |
| SR06_1_29_838_264 | 46 | 58 | 52 | 3 | 0 | 3 | 0 | 0 |
| SR06_1_36_163_132 | 50 | 62 | 56 | 3 | 0 | 3 | 0 | 0 |
| SR06_1_36_602_132 | 50 | 62 | 56 | 3 | 0 | 3 | 0 | 0 |
| SR07_2_05_840_264 | 64 | 76 | 70 | 3 | 0 | 3 | 0 | 0 |
| SR08_1_59_626_264 | 27 | 39 | 36 | 3 | 0 | 0 | 0 | 0 |
| SR09_1_29_321_264 | 34 | 46 | 43 | 3 | 0 | 0 | 0 | 0 |
| SR10_2_24_432_264 | 74 | 86 | 83 | 3 | 0 | 0 | 0 | 0 |
| SR11_2_00_382_132 | 63 | 75 | 69 | 3 | 0 | 3 | 0 | 0 |
| SR12_2_12_823_240 | 68 | 80 | 77 | 3 | 0 | 0 | 0 | 0 |
| total | 2 299 | 2 743 | 2 551 | 111 | 0 | 81 | 0 | 0 |

All 2 299 states and all 222 repeated restores played to the end equal everywhere (records, events, end, every later
state, the witness): 94 513 later states compared, none differing. No restore backward was refused or lost on any
record. Restores made 18 603 born objects go, 9 610 data-array cells again, revived 33 021 bodies, destroyed 63 457,
reset 81 636 handle blocks, made 771 springs, parsed 361 Calculator expressions again, dropped 757 named collision
surfaces the cache had gained after the state and made 15 again from the state's bytes (all 15 in restores forward).
Restore median 9.6 ms, max 81.2 ms; verify median 34.6 ms, max 158.9 ms (witness on, 4 engines). Every outcome equals
the same gate's run on the build before the named collision surfaces, restore by restore (`--compare`). HS08 and HS10
are from a second run of the same gate (the first one's gate processes of those two records ended in
`std::bad_alloc`).

On the engine of step S1 the same gate lost 6 restores forward (HS09 and SR10, "the parameter ... of the state is
gone"): before the restore makes any object, the next id now moves past the state's last id and the free list is
emptied (5, rule 5); all 6 play to the end equal.

**Refusals: 81, all restores forward**, 3 per record on 27 records, each refused before anything changed because the
state holds an object the earlier world has not made yet and a restore makes only data-array cells, shadow materials
and named collision surfaces again: a life-ball HUD copy (2dEntity id 24565 or 24568) on 16 of the 18 HS records (not
HS09, and not HS04_6925_2_27_295, whose restores forward meet a Material); a Material on HS04_6925_2_27_295 (56575),
SR02_1_33_070_240 (57778), SR03_1_36_884_264 and SR03_1_50_730_264 (56350), SR04 (56575), SR05 (53000), the three SR06
(56610; SR06_1_36_602_132 and SR06_1_36_163_132 three each), SR07 (56782), SR11 (59100). The product's restores are
backward; a forward one is a convenience the caller can replace by playing on, so these are left refused (question 9).

**Check-time refusals.** The message-type count, a behaviour's input and output counts, a 3D entity's scene-graph node
made or dropped and its current mesh, and a stored hierarchy that `SetParent` would refuse are refused before
anything changes (6.3). `--ss-test tamper` on SR01 (states 5, 20, 37, witness): each of the five altered fields
refused for its own reason, the world after the refused checks equal to the world before, and the 7 restores after
it 6 played equal and 1 restored. None of these refusals fired in the full gate.

**Physics globals.** `--ss-test "globals@6000=0.5/0.0015;globals@10000=2/0.002"` on SR01 changes the run (trace hash
22a37734c3bc331e against 9457cc005e379549); every state restores equal with the witness (27 restores: 26 played, 1
restored). With `omit-globals` the first state inside the window is lost at the blob's strict check ("the
environment's gravity differs"), states outside it pass (20 restores), and a change of the time factor alone is lost
at the verify ("physics globals").

**Named collision surfaces (4b).** Before this item an edited continuation could differ from its run from 0: on the
build before it HS11_6040_2_59_745 with the up arrow held on frames 6558-6607 differed at frame 7783 (and the G4 edit
of HS02_5885_1_57_481 at k 12864 failed on a build before the merge of this step). The paper ball the record's own run
had made after the state left its compiled surface in the cache, and the edited run's trafo found it instead of
building its own at its own frame. With the item both are byte-equal to their runs from 0, with the record cut at
every frame around the birth (HS11 at 7716 and 7717, HS02 at 12900, 14186, 14187 and 14188).

**G4, edited continuations, 37/37** (`--g4 --stale-control --budget 256`; per record 3 seeded edits and the
stale-state case): 111 of 111 edits byte-equal to a run of the edited record from frame 0, all 111 changing the run
after k; every restore of the newest state at or before k, having dropped exactly the states after k; every process's
own run of the record equal to `off`. Stale case 37 of 37 equal (the second restore dropped 11-106 states taken after
Q per record, 12-106 in all, and restored one at or before k). Control (`--ss-keep-stale`): the stale state restored
forward differs from the run from 0 on 36 records; on HS12 that restore forward is refused (a Material the earlier world has not made
yet), which proves nothing and is not counted. 1 755 captures replaced a state held at their frame (rule 3).

**Budget.** At 256 MB only HS12 (115 states kept, 20 dropped) and HS13 (121 kept, 10 dropped) thin, to a largest gap
of 960 frames; the other 35 keep every state (largest gap one interval: 264, 480 or 528 frames). The gate replayed
every store log (221 runs, 167 budget drops, 0 problems). `--budget 256 --witness` on HS12 and HS13, every kept state
restored once: 252 played restores equal everywhere, 8 restores forward refused, 6 of 6 edits and 2 of 2 stale cases
equal, 307 drops replayed without a problem. `--budget 20` on SR01: 14 of 38 states kept (largest gap 2 112 frames),
26 played restores equal with the witness, edits 3/3, stale case and control as required, 291 drops replayed.

**Intervals.** At 500 ms (SR01_1_14_457_264 155 states, SR01_1_15_797_240 158, SR06_1_36_163_132 200; first states
at frames 142, 139 and 118) 545 played restores equal, 12 restored, 4 refused (SR06's restores forward, a Material);
at 5 000 ms (15, 15, 20 states) 66 played equal, 6 restored, 2 refused (the same). Edits 9 of 9 and stale cases 3 of 3
equal at each interval; the controls differ. The witness was off in these runs.

**Render flavour.** With captures and the witness (no window), read only on 37/37 as for x64soft. The
continuation gate with the witness on 8 records of 8 levels (SR01_1_14_457_264, HS12_9670_4_24_849,
HS13_8484_4_17_833, SR03_1_46_066_240, HS04_6925_2_27_295_esc, SR06_1_36_163_132, SR08_1_59_626_264,
SR11_2_00_382_132; 3 gate processes each): 656 restores, 617 played and equal everywhere, 24 restored, 15 refused
(restores forward, the same objects as in x64soft), none lost or differing.

**Pictures (G6).** The same 8 records with `--pictures` (960x720, Direct3D 11, a seeded list of frames per gate
process): 617 played restores, all equal in records, events, end, every later state and 30 114 pictures, none
differing (SR01 987, HS12 10 068, HS13 9 884, SR03 1 190, HS04_esc 3 594, SR06 1 413, SR08 647, SR11 2 331); 24
restored, 15 refused forward. With the witness as well on SR03_1_46_066_240: 48 played restores equal, 1 190
pictures. Controls on SR03_1_46_066_240: leaving out the render contexts' part (25c) gives 3 restores
`picture_differs` (5 pictures) with everything else equal; leaving the material groups unbuilt gives 1 (the restore
forward, 9 pictures); leaving out the render callbacks (25b) gives 43 `state_differs` and 31 differing pictures;
leaving the vertex copies or the textures' video memory as they are shows no difference on that record.

**Negative controls on SR01** (as step S1 ran them; each must fail and does): `--ss-omit tt_time` 44 differ;
`--ss-omit entities` with the witness 24 differ, 14 lost, 8 not run; `--ss-corrupt` 40 differ, 1 lost, 4 not run;
`--ss-omit cameras` with the witness 42 state_differs and 4 witness_differs, the witness naming "36015 (Target Camera
InGameCam) section 0x0fc00000".

**Rand generator.** 3 seeds x 10^6 draws equal to the UCRT's on x64soft and x86p2002; on Linux the first 8 draws after
seed 1 equal the UCRT's known values.

**Linux.** With the GCC builds (same ids): `--rand-selftest` passes; the continuation gate with the witness on
SR01_1_14_457_264, SR11_2_00_382_132, HS12_9670_4_24_849, HS09_6170_2_04_662, HS01_4736_1_32_258 and
SR03_1_36_884_264 (3 gate processes each): read only on 6/6, 434 restores, 404 played and equal, 18 restored, 12
refused forward, every outcome equal to the Windows run's, restore for restore; G4 on the same 6 records: 18 of 18
edits equal to their runs from 0 and changing the run, 6 of 6 stale cases, the control differing on 5 (HS12's
restore forward refused), each edit's outcome equal to the Windows run's.

**Cost** (one engine of this step at a time; other jobs were running on the machine). Capture, two runs each: SR01 11
065 and 11 089 frames/s with snapshots off, 9 013 and 9 592 with a state every 2 s, capture 7.6 / 7.7 ms mean, 9.5 /
9.6 ms max; HS12 5 388 and 5 385 off, 4 721 and 4 720 on, capture 11.3 / 11.2 ms mean, 18.2 / 15.5 ms max; the trace
hashes equal off and on. Restore and verify in one gate process per record, no witness: SR01 restore 7.4 ms median,
11.2 ms max, verify 7.0 / 8.5 ms; HS12 restore 11.4 / 18.6 ms, verify 10.7 / 13.6 ms (peak private bytes of that HS12
process 530 MB, 547 MB with the engine before the surfaces). Render flavour, picture gate, one process per record:
SR01 restore 9.0 ms median, 17.5 ms max, the first picture after it drawn and read back in 6.8 / 36.5 ms (the same
frames in the straight run 3.6 / 24.2 ms); HS12 restore 11.6 / 25.9 ms, first picture 3.6 / 11.7 ms (straight 4.8 /
17.9 ms). (A first one-process x64soft gate of HS12 ended in `std::bad_alloc`; the figures are from its repeat.) The
named collision surfaces' hashing is about a third of a capture: the same runs on the engine before them gave SR01 5.2
/ 5.4 ms and HS12 7.4 / 7.6 ms per capture against 7.5 / 7.9 and 11.1 / 11.1 ms (about 7 % against 12 % of HS12's
speed at a state every 2 s), and the per-engine baseline grows with the surfaces' shared bytes: on the 37 references
from 2.9-6.3 MB to 4.6-14.8 MB (SR01 3.79 to 6.30 MB, HS12 4.36 to 8.49 MB). Pictures without a restore are
unchanged: SR01 frames 5000 and 15000 and HS04_6925_2_27_295 frames 12004
and 30000 drawn by this render build and by step S1's are byte-equal, traces equal.

**Not run or not exercised.** The core, the protocol (9) and everything after it. The render flavour's continuation
and picture gates on the other 29 references, and the witness beside the pictures on records other than SR03; the
render flavour's edited continuations; the sanitizer builds (ASan and UBSan in the Linux image; they ran on SR01, HS01
and HS09 on the build before the named collision surfaces, with no finding in the host files or in patch 0009's code);
`--ss-dump` was run once on SR01 (it writes the state, the names file and the collision surfaces' identities). Built
but not triggered by any run: the initial-conditions refusal, the 2D hierarchy refusal and the 2D parent loss, the
id-table growth during a restore, a named collision surface that changed under a body the restore leaves alive, a
state without a surface's bytes, the refusals for a constant block's bytes, a dependency option, a mesh's structure
and a material's render callback, and `BtsSkySet`. The store rule at a state every 20 ms (section 7's 105 000 drops
are from the build before the named collision surfaces). The render flavour with captures on Linux. Paths no reference
reaches (13) are not covered. 81 restores forward stay refused. A state taken between `LEVEL_START` + 4 and the
camera's coming on is not exact (5.6: the sky); the first-state rule keeps states out of that window.

### Steps S3a to S6: snapshots in the product

After an edit behind the playhead the core continues the record from the newest snapshot at or before the edit
instead of replaying it from frame 0, and the Game View seeks back by restoring its render engine. Built: the
protocol (`proto/bts_snapshot.h`, section 9) in the engine and the core, the session's home engines, restores and
checks (10), the Game View's restores (11), the CLI and GUI surface with the Timeline's snapshot bar (12), and the
scripts `scripts/gate_edits.py` and `scripts/check_restore_reasons.py`. Snapshots were off by default in this step
(on since step S7): with them off the core sends no snapshot message and every behaviour and every earlier test is
as before. The work ran in six tracks on copies of one tree (the engine, the core, the CLI, the GUI, the Game View,
the Timeline's bar), merged without a conflict (every merge a clean three-way merge), then built and gated as one.

**Engines** (2026-12-09, one rebuild of the three flavours from the merged tree): `bts-x64soft-ba5ba279-41699a95`,
`bts-render-ba5ba279-a2aef565`, `bts-x86p2002-ba5ba279-c4f70c2b`. The patches did not change; every id moved because
the host files and `bts_snapshot.h` are hashed into it. These are the product's gated engines from this step on
(`docs/engine.md` 5.1). x64soft and render set the snapshot bit in HELLO (engine_flags 17), x86p2002 does not (2).

**Engine side** (step S3a): the IPC messages and locks of section 9, the shared block's rewind, the render engine's
`engine_frame` after a restore (11), `drive_host.py`'s snapshot and view sessions and `gate_snapshot.py --ipc` (13,
G3), and the review points of step S2: the named collision surfaces compared as bytes (4b, the FNV-1a assumption
gone), a state body with no known birth refused when a surface changed, the test switch `--ss-test omit-surfaces`
(the repeatable negative control of 4b), no bound on a mesh's material channels, the gate's verdict by direction,
refusal reasons naming objects by name and id ("the current mesh of the entity (id 5) changed after the state", where
step S2 printed "?"), and a lost engine that is neither torn down nor touched again. On six records
(SR01_1_14_457_264, HS12_9670_4_24_849, HS09_6170_2_04_662, HS11_6040_2_59_745, HS02_5885_1_57_481,
SR11_2_00_382_132), on the same ids: `drive_host.py` sessions 1-4 byte-equal to the batch runs on the three flavours;
sessions 5 and 6 pass on x64soft (210 checks) and render (288, 960 x 720, each picture checked not blank); on
x86p2002 every RESTORE refused with "this engine keeps no snapshots" and the next RUN byte-equal to the batch run
(132 checks); `gate_snapshot.py --ipc` 526 of 526 checks on x64soft (90 restores OK, each played run equal to its
run from 0; 4 restores forward refused; 6 refusals asked for; 6 of 6 lost processes and 6 of 6 x86p2002 processes as
designed) and 496 of 496 on render. HS12 played over IPC without CONFIG at 5 271-5 348 frames/s against 5 303-5 367 on
step S2's engine (three runs each, alternating, no other engine on the machine): the birth log an IPC engine keeps
from its load costs well under 1 %. x64soft built with GCC, ASan and UBSan (the same id): the continuation gate with
the witness on SR01, HS09 and HS11 (195 restores, 183 played and equal, 9 restored, 3 refused forward) and the IPC mode
on the same three (247 of 247 checks), the first run of `drive_host.py`'s POSIX path; no report in the host files or
the protocol code (UBSan's other reports are the old ones of `docs/engine.md` 9.5).

**Core** (steps S3b and S4; `core/src/engine.*`, `session.*`, `api.cpp`, `settings.*`): the engine client's
snapshot messages and several runs per configured engine; home engines; the restore after an edit behind the
playhead with rules 1 and 2 of section 7 (`stale_from` on every edit, `drop_after` on every RESTORE, every run on a
home starting with a RESTORE); the four checks and the background re-check (10); the per-engine budget; the pool
accounting; the fixed input capacity; the API and the settings (12). `tests/test_snapshot.cpp` (19 cases against the
fake engine's restore model): an edit with a state at or before it (the restored trace equal to a replay from frame
0, record for record, event for event and in the run's end, twice on the same home engine), a run that finished the
level, an edit before every state, a refused, a lost and an unanswered restore, a home that died while idle, a record
grown past the engine's input, debounced edits, a user cancel that keeps the home, an edit ahead of the playhead after
a restore back (the next RESTORE carries its `drop_after`), an engine wrong after a restore caught by each of the four
checks, the re-check on request and its cancel by an edit, a small budget thinning, snapshots off by option and by
setting, an engine without the capability, the 2002 backend, and the four cases of `bts_session_snapshot_frames`.
Every fault case ends with a trace equal to the replay from frame 0 and snapshots off for the record. Not reachable
through the session alone: a stale state ahead of the playhead that is actually wrong (after a session restore with
`drop_after = min(k, stale_from)` no such state is held), so the stale case is tested by what the core sends; the Game
View's seeks are where it bites.

**CLI and GUI** (step S5; `docs/cli.md`, `docs/gui.md`): the CLI's `--snapshots` and `--snapshot-budget`, the run
summary's `run_start` and `snapshots`, `states`, `verify`, the REPL's `status`, and `scripts/gate_edits.py`; the GUI's
three Settings rows, the run status and its tooltip, the reasons a run replayed from frame 0, the fault's warning bar,
the log lines, and the Timeline's snapshot bar (`bts_session_snapshot_frames`). `scripts/check_restore_reasons.py`
(the ctest `restore_reasons`) reads every reason the engine's host files can give for a refused restore and fails when
the GUI's reason table has no entry for one: 41 reason texts, 26 entries, none missing.

**Game View** (step S6; `core/src/view.*`): seeks back and far seeks forward by restore, the retry after a refused
restore forward, fail closed for pictures, the records kept past a state (11). `tests/test_view.cpp`: a seek back with
a state and without one, 16 seeded seeks back and forward with every picture exact and the run checked against the
session's trace, a far seek forward, snapshots off and an engine without the capability, a refused, a lost and an
unanswered restore and an engine that died while it waited at LevelFinish (each a replay from the load with the right
picture), edits ahead of and behind the playhead and during a restore, a record switch, the poser rule, the retry after
a refused restore forward, a restored run that differs from the trace (replayed from the load, no restore after it), a
record the session turned snapshots off for, and a restore asked right after the last one's answer. Negative
controls (each made its test fail, then reverted): RESTORE without `drop_after` (the stale state at 1453 restored, a
mismatch at 1453), no new RESTORE after an answer made stale by an edit in flight, the retry switched off, the fail
closed switched off, the session's fault ignored.

**Tests on the final tree**: the full suite passed three times with nothing else of the step running (btstudio_tests
107 of 107 cases, 15 skipped; btstudio_cli_tests 13 of 13; restore_reasons passed) and once beside a load of 12 test
processes. One case failed once in the product gate (below) and is fixed.

**The repair.** The product gate saw "view: a refused restore forward is asked again at the engine's frame" fail
once in six suite runs (want 2 501 records, have 2 301: the view replayed from the load instead of retrying). The cause
was a race in the core's engine worker, not in the view: `Engine::do_restore` waited until `restore_waiting_` was false,
and a caller that took the answer and asked for the next restore at once (allowed once the answer is taken) set the
flag again before the worker looked, so the worker waited for an answer to a RESTORE it never sent, until the view's
10 s restore wait ran out. A build with trace lines reproduced it 3 times in 540 runs under load (the retry asked 38 µs
after the refusal was handed over, and never sent). The fix: the wait also ends when a RESTORE is pending again, and
the worker's loop sends it. A new case ("view: a restore asked right after the last one's answer is sent", the fake
engine's `--log-after-restore-kb 32768` holding the window open) fails 10 of 10 without the fix; with it the failed
case passed 600 of 600 under load (12 copies at once beside a full suite run). The session can reach the same race
(a restore cancelled while under way, then an immediate restore of that home engine; it would end at the stall limit,
20 s, and replay from frame 0); that path is read from the code and has no test. No engine or proto file changed, so
the engine ids stayed. After the repair `gate_edits.py` ran again on the repaired tree with the x64soft engine that
ships (all 37 references, seed 3, 3 edits each, a state every 2 s, `pool_size` 1): PASS 37/37, 111 of 111 edits equal
to their replay from frame 0, all 111 continued from a snapshot, every check from frame 0 passed. The other product
checks (`gate_reference.py`, the fallbacks, the Game View's seeks, the GUI shots) ran before the repair and were not
repeated.

**Compute engine gate** (x64soft and x86p2002 that ship, all 37 references, at most 10 engines of the gate at a time,
up to 28 on the machine): `gate_host.py` with snapshots off on x64soft, x86p2002 with the source physics and with the
2002 DLL: GATE R 32/32, GATE B 32/32 on each, every run exiting 0, byte-equal to the engines of the previous gated set
on 37/37 (`trace.bin` with the followers byte, `events.bin`, `level.bin`, `done.json`'s run fields); the generator
self-test equal on the 64-bit and 32-bit builds. The continuation gate with the witness, every state of all 37: 2 299
states, 2 743 restores, 2 551 played and equal (the continuation, every later state and the witness; 94 513 later
states compared), 111 restored without playing, 81 refused forward (3 on each of the same 27 records as in step S2),
0 refused backward, 0 lost, 0 differing, 0 not run, 0 crashes; the multiset of (record, kind, frame, shard, outcome)
equals step S2's, 2 743 against 2 743. Under that load restore took 12.0 ms median and 59.9 ms at most, verify 50.5 and
180.3 ms. G4 through IPC (`--g4 --stale-control --budget 256 --ipc --exe-x86`): 111 of 111 edits byte-equal to their
runs from 0, all 111 changing the run; the stale-state case 37 of 37; the control differs on 36 records (HS12's
restore forward is refused, as before); 221 store runs, 167 budget drops, 1 755 captures replacing a state, every edit
entry equal to step S2's; the IPC mode passes 37 of 37 (3 246 checks, 0 failing; on every record the lost process and
the x86p2002 process as designed). The budget: HS12 and HS13 at 256 MB with the witness as in step S2 (115 and 121
states kept, largest gap 960 frames; 252 played and equal, 8 restored, 8 refused forward; 6 of 6 edits, 2 of 2 stale
cases), SR01 at 20 MB 14 of 38 states kept, largest gap 2 112 frames. The negative controls fail as in step S2
(`--ss-omit tt_time`, `entities`, `cameras`, `--ss-corrupt`); `--ss-test omit-surfaces` on HS11_6040_2_59_745 (the up
arrow held on 6558-6607) makes the cut at 7717 and the whole record differ from frame 7783 while the cut at 7716 stays
equal, and without it all three equal the run from 0; the tamper switch refuses each of the five fields for its own
reason with the world unchanged; 18 option refusals refused (16 with exit 2; the two `--ss-states` refusals come after
the straight run, exit 1, as documented in 8.4); the first-state basis as in 5.6. Cost with one engine of this gate
running and no other engine on the machine (four runs each, alternating with step S2's engine): capture SR01 5.50-5.68
ms mean, HS12 7.55-7.71 ms (one first run 9.62 ms) against 7.52-7.67 and 10.92-11.01 ms; frames/s with snapshots off
unchanged within the noise; SR01 restore 5.42-5.58 ms median and 6.92-7.79 ms at most, verify 4.98-5.07 / 5.42-7.59
ms (quiet); HS12 restore 8.15-8.49 / 19.19-28.08 ms and verify 7.69-7.84 / 15.97-19.42 ms, with 3-15 other engines
running for part of each run, so the maxima are probably the load's. No crash outside the negative controls, no
`bad_alloc`. Logs: the step's `final/ga` folder (not in git).

**Render engine gate** (the render engine that ships, at most 6 engines of the gate at a time): `gate_host.py` with
snapshots off GATE R 32/32, GATE B 32/32, byte-equal to the previous gated set on 37/37; read only with the witness
37/37 (2 299 states). The continuation gate with the witness on the 8 records of G6: 656 restores, 617 played and equal,
24 restored, 15 refused forward, 0 refused backward, 0 differing, 0 lost, 0 not run, the outcome multiset equal to step
S2's. The picture gate on the same 8: 30 114 pictures compared, 0 differing, 0 missing (the counts per record those of
step S2). The picture controls on SR03_1_46_066_240 give step S2's counts (`--ss-omit render_context` 3
`picture_differs`, `--ss-keep-render groups` 1, `--ss-omit render_callbacks` 43 `state_differs`; vertices and textures
show no difference); the render checks of HS09 and SR10 (6 restores each: 5 played and equal, 1 restored) and the tamper
refusals as before. Pictures drawn without a restore are byte-equal to step S2's render engine's (SR01 frames 5000 and
15000, HS04_6925_2_27_295 frames 12004 and 30000). The checks of `docs/engine.md` 11.4 hold (below that section's
table). Through IPC, a restore and then drawing (`ipcview.py`, seed 7, 960 x 720): 12 of 12 seeded pairs on SR01 and
SR11 pixel-equal to a straight run's picture of the same frame, and `engine_frame` is s - 1 after every restore. Logs:
the step's `final/gb` folder.

**Product gate** (the tree before the repair, on the engines that ship): `gate_reference.py` (`docs/cli.md`) on all 37
with x87soft and snapshots off: PASS 37/37, CLI = batch 37/37, retail 32/32 judged; the same with snapshots on (a
state every 2 s; every first run kept states, 27-121 per record, 2 269 in all, at most 256 MB per record): PASS 37/37
with the same counts; phys2002: PASS 37/37, no state kept. `gate_edits.py` (a state every 2 s, `pool_size` 1, the
session's `verify` after every edit): seed 1, 37 records x 3 edits, 111 of 111 equal to their runs from frame 0, all
continued from a snapshot (first changed frame 938-63 068, state restored 481-62 881, at most 915 frames before the
edit; restore 18.3 ms median, 70.3 ms at most); seed 2, 8 records, 24 of 24; `verify` passed 135 of 135; no
determinism notice. Edit to complete, one session with `pool_size` 1, three seeded edits each, against the same edit
replayed from frame 0 (trace hashes equal 6 of 6):

| Record | Edit at | Continued from (restore) | With snapshots | Replay from frame 0 |
|---|---|---|---|---|
| SR01_1_14_457_264 | 3 243 | 3 169 (27.0 ms) | 0.856 s | 1.225 s |
| SR01_1_14_457_264 | 11 385 | 11 089 (27.0 ms) | 0.675 s | 2.398 s |
| SR01_1_14_457_264 | 20 214 | 20 065 (21.3 ms) | 0.326 s | 3.320 s |
| HS12_9670_4_24_849 | 6 342 | 6 241 (56.0 ms) | 1.248 s | 3.443 s |
| HS12_9670_4_24_849 | 31 704 | 31 681 (42.7 ms) | 1.159 s | 7.671 s |
| HS12_9670_4_24_849 | 54 249 | 54 241 (52.3 ms) | 1.869 s | 19.125 s |

(Two other gate agents ran on the machine during these timings.) Fallbacks, each equal to the edited record from
frame 0 with no notice to act on, 12 of 12: an idle home killed by its PID, then an edit (SR01, HS12: a replay from
frame 0, reason `no_engine`); an edit while the home runs (HS12, HS13: continued); ten quick edits (SR01, HS12:
continued from the lowest edit's state); an edit at frame 0 (SR01, HS12: `no_state`); an edit past the last state
(continued from it); a record grown past the engine's input capacity (50 000 frames inserted; a replay from frame 0,
`no_engine`). The background re-check started by itself after an edit, was cancelled by the next edit and passed on
the next version. The Game View on SR01, SR06_1_36_163_132, HS04_6925_2_27_295_esc and HS12 (six seeks back and one
far seek forward each, 960 x 720, no previews): 32 of 32 pictures byte-equal to a run from the load drawing only the
target, no mismatch in the view's check; the seeks back took 86, 109, 118 and 212 ms median with snapshots against
1 456, 1 542, 2 996 and 5 811 ms without; on SR06, HS04 and HS12 the far seek forward was refused forward and served by
the retry from an early state (SR06 3 087 ms against 3 312, HS12 20 810 against 20 889). 12 GUI screenshots in English
and Chinese with the real engines (Settings, the status and its tooltip, a continued run, the Timeline's bar, the Game
View), all looked at. Memory: section 7 (the 1.4 factor). Idle homes: with the default of 2, the least recently used
went when a third came. The test suite failed once in 3 runs (the repair above). Logs: the step's `final/gp` folder.

**Integration checks** (the merged tree before the repair, the same engine ids): 72 of 72 seeded x87-soft edits on 8
records of 8 levels (three runs, two seeds, 48 distinct edits; first changed frames 907-63 068, states restored
481-61 921) continued from a snapshot, each byte-equal to a replay from frame 0 and each passing the session's check
from frame 0; 12 of 12 phys2002 edits replayed from frame 0 (reason `off`) and equal; the Game View on SR06 and HS12,
16 of 16 pictures after seeks back and forward byte-equal to runs from the load (HS12's seek forward ended on the
state at 481 through the retry); a home engine killed while idle (2 of 2) gave a silent replay with the right result.
One fault was found and fixed there: after a home engine ended while idle the CLI gave the reason `no_state` although
states had been held; it now says `no_engine`. 30 GUI screenshots in both languages exited 0, 22 with the real
engines, a real lost restore included (`--ss-test lose`: the warning bar, the status "the snapshot could not be put
back", the replay from frame 0 equal to the same edit with snapshots off), and 8 with the fake engine (the warning
bars); 14 were looked at.

**The gate's snapshots option**: `scripts/gate_reference.py --snapshots 2` on SR01_1_14_457_264 and HS09_6170_2_04_662
with the x64soft engine that ships: PASS 2/2 (38 and 28 states kept), and PASS 2/2 without the option.

**Linux** (GCC 13 in the Linux build image in WSL, one container at a time). The x64soft and render engines built with
the Windows ids (`bts-x64soft-ba5ba279-41699a95`, `bts-render-ba5ba279-a2aef565`) and need only libc and libm; the rand
self-test passes. `gate_host.py` with snapshots off: GATE R and GATE B 32/32 on both, byte-equal on 37/37 to the Linux
runs of the previous gated engines. On SR01_1_14_457_264, SR11_2_00_382_132, HS12_9670_4_24_849, HS09_6170_2_04_662,
HS01_4736_1_32_258 and SR03_1_36_884_264 with x64soft: the continuation gate with the witness (3 shards) 434 restores,
404 played and equal, 18 restored, 12 refused forward, 0 refused backward, 0 lost, 0 differing, read only 6/6, every
restore's outcome equal to the Windows run; the edits, the stale case and the IPC mode (256 MB budget) 18 of 18 edits
equal to their runs from frame 0, the stale case 6/6, IPC PASS 6/6 (496 checks compared with Windows'; the x86p2002
process's checks do not exist on Linux), each lost engine exiting 0 at BYE. Linux states are 0.01-0.02 % smaller than
Windows' (SR01 56 347 023 bytes against 56 355 981) and equal the previous step's Linux bytes. The product: the tree as
gated did not build with GCC 13 (`core/src/session.hpp`, the constructor's default argument `Snapshots snapshots =
{}`, which GCC refuses inside the class that is not complete yet and MSVC accepts); the default argument is removed in
this commit (its one caller always passes the argument). With that change the product builds with the GUI, the test
suite passes 2 of 2 runs (btstudio_tests 95 cases run, the CLI tests, `restore_reasons`), and `gate_edits.py` (seed 1, a
state every 2 s, the core's default pool) passes on SR01 and HS12: 6 of 6 edits continued from a snapshot and equal to
their replays from frame 0, each seeded edit and each outcome equal to the Windows run. Those Linux product runs were
made on a copy of the gated tree with exactly this change; on Windows this commit's tree was built once more (MSVC x64,
the GUI and the tests on) and the suite passed once (107 cases, 15 skipped; the CLI's 13; `restore_reasons`). Known: in
the IPC mode's lose process on HS12_9670_4_24_849 the first difference is the last SAVED (frame 64 801): Linux holds 116
states and Windows 115. Both stores are over the 268 435 456-byte budget there and drop state 17 761; Windows' larger
states leave it 15 215 bytes over, so it also drops 18 721, while Linux is 27 913 bytes under. Both follow the budget
rule, and the first 133 SAVED messages are equal in frame, count and drops. In `gate_edits.py` HS12 held 41 states on
Linux against 115 in the product gate and two of its three edits continued from an earlier state (61 921 and 51 841
against 62 881 and 52 321); the product gate ran with pool 1, the Linux run with the default pool, whose smaller
per-engine share (section 7) would explain it; this was not measured. Not run on Linux: x86p2002 (it has no Linux
build), the render engine's snapshot and picture gates, the GUI (built, not started), `gate_edits.py` with pool 1, any
timing.

**Not run or not exercised.** No x86 build of the product; on Linux what the paragraph above lists. After the repair's
core change only `gate_edits.py` ran again on the real engines; the other product checks were not repeated (the change
touches only the restore wait, which the fake-engine suite covers). The render flavour in `gate_reference.py` and
`gate_edits.py`; the render flavour's edited continuations (`--g4`); the witness beside the pictures on records other
than SR03; the intervals of 500 and 5 000 ms on these engines; the Linux row and the replay-speed row of
`docs/engine.md` 11.4. Memory with more than one engine at its full share, or with a pool above 1. A refusal by the real
x64soft engine inside a session (none of the 318 edits gave one; a restore forward is refused only in the Game View's
far seeks); the view's fail-closed path on a real engine (no restored render run differed); the engine's refusal text
for HS12's refused seek forward (the view does not report it). In the GUI: the real x86p2002 engine, two faults stacked,
the warning bar beside the setup banner, the Game View together with a session fault. Built but not triggered by any
run: a CONFIG before LOAD, a CONFIG with a bad version or flags, a short RESTORE, a RESTORE with flags, a RESTORE after
a run that ended with ERROR, the rewind's refusal of a state whose events do not fit, a restore refused for a body
without a known birth while a surface changed. Known: the two past-end cases of `tests/test_view.cpp` (a fresh view
whose run finds the level's end before the target, then replays the last frame) gave no picture when they ran with
snapshots on (2 of 2 suite runs with snapshots on by default); the same case with the real render engine gave the last
frame's picture with snapshots on and off (SR01_1_14_457_264 at 20 588 and 20 589, HS04_6925_2_27_295 at 45 000, 3 of 3
each); that check waited up to 10 s for the picture after PAST_END (seen by reading it). The view was at fault; the
follow-up below corrects it. A refused far seek forward costs about as much as a replay from the load; an engine's
commit is about 1.4 times the state bytes the budget counts; a snapshot fault holds only until the engines restart (the
warning says so); an idle engine that ends less than 50 ms before an edit gets a RESTORE and the replay that follows
shows a notice instead of staying silent (the result is right); the repair's test holds its window open by timing, so a
much faster machine could let it miss the race (it cannot fail falsely); the batch negative control that leaves out the
data arrays (`--ss-omit arrays`, SR12_2_12_823_240) still ends its process with heap corruption after its first restore;
81 restores forward stay refused.

### Follow-up: corrections after the independent checks

Four independent checks (data, engine code, core code, text) read and ran the landed tree. This follow-up fixes the
three blockers they found and the Game View's past-end status, takes the cheap text points and corrects the text (the
rest is listed in its commit message). No engine or protocol file changed, so the engine ids stay
`bts-x64soft-ba5ba279-41699a95`, `bts-render-ba5ba279-a2aef565` and `bts-x86p2002-ba5ba279-c4f70c2b` (`--print-id` on
this tree) and the gated engines are unchanged.

- **A false snapshot fault (core).** The engine publishes a frame's trace record before that frame's events. A
  continued run's batch could end with the record of the frame just before the edit point while that frame's event
  was not published yet, and the session then reported the event as "did not come again": a fault, snapshots off for
  the record, the warning bar, although the run was right. The session now decides that check on DONE, or once a
  later record shows the events were published (`core/src/session.cpp`). The fake engine gained `--late-event-at F
  MS` (an event published MS ms after its frame's record), and the test "an event published after the record of the
  frame before the edit is no fault" failed 3 of 3 runs without the change and passed 30 of 30 with it.
- **The Game View past the run's end (view).** With snapshots on, a fresh view whose run found the level's end before
  the target replays the last frame by a restore. Until the run from the state began, the status already said PAST_END
  with no picture, because the finished run's `done` still stood (shown with the fake engine; on the real engine by
  reading, since the probe below ran only after the change). PAST_END without a picture now waits for that run
  (`core/src/view.cpp`). The two past-end cases of `tests/test_view.cpp` run with snapshots off and on: with snapshots
  on both failed in the one run made before the change, and the suite with snapshots on by default (the default switch
  applied to this tree) passed 2 of 2 runs. With the real render engine, a probe that records whether the first PAST_END
  already carries the picture gave yes in 6 of 6 (SR01_1_14_457_264 at 20 588 and 20 589, HS04_6925_2_27_295 at 45 000,
  snapshots off and on).
- **Text.** The REPL example of `docs/cli.md` put comments after commands, which the REPL reads as arguments; run as
  printed now (SR03_1_36_884_264, the x64soft engine), `wait` reported the run continued from the snapshot of frame
  19 537 and `verify` passed. The CLI's `verify` on the `phys2002` backend no longer tells the user to turn snapshots
  on, and `--snapshots abc` names the allowed values. The warning bar names the restarts as a change of the engine
  settings, the snapshot settings or the backend; screenshots with the fake engine in English and Chinese (the bar at
  display scale 1.5, two lines, nothing cut; the Chinese reason "它的快照已不存在") were looked at. Section 7's
  budget sentences, section 9's layout and restore wording, and the count of the integration's screenshots are
  corrected.

Checked on this tree (Windows x64, MSVC, the GUI and the tests on): the build with no warning outside third_party (the
full build with the default switch applied), the suite 3 of 3 runs (btstudio_tests 108 cases, 15 skipped; the CLI's 13;
`restore_reasons`), the three changed cases 30 of 30 runs more (logs kept), and `scripts/gate_edits.py` (seed 11, 3
edits each, a state every 2 s, the core's default pool, -j 2) on SR01_1_14_457_264, HS02_5885_1_57_481,
SR03_1_36_884_264, HS04_6925_2_27_295, SR06_1_29_838_264, SR08_1_59_626_264, SR09_1_29_321_264, HS10_5523_2_48_443,
SR11_2_00_382_132 and HS12_9670_4_24_849: PASS 10/10, 30 of 30 edits equal to their replay from frame 0, each continued
from a snapshot and each passing the check from frame 0. Not run: Linux, the engine gates (no engine file changed), the
GUI with the real engines.

### Step S7: snapshots on by default

The user setting `snapshots` reads as a state every 2 s of game time when it is not set (`core/src/settings.cpp`);
the GUI's Settings switch and run status and the CLI's `--snapshots` default follow the same rule (`gui/app.cpp`,
`gui/windows/settings.cpp`, `cli/commands.cpp`); `off` (the switch, `btstudio settings snapshots off`,
`--snapshots off`) turns them off, and with them off every behaviour is as before. The setting's values `on` and
empty read as the default too, in all four readers. Tests that assumed the old default set it now: the cases of
`tests/test_session.cpp` run with snapshots off, and the default cases of `tests/test_snapshot.cpp` and
`tests/test_cli.cpp` check that no setting, `on` and an empty value mean on and the setting `off` means off.
Nothing of the engines changed; their gates are those of the step above.

One-shot CLI commands: with the default on, every one-shot command that plays a record (`sim`, `trace`, `events`,
`compare`, `map`) kept snapshots while it played, paying their capture time (about 9 % on HS12, 16) and memory for
no later edit. A one-shot command other than `states` and `verify` now keeps none unless `--snapshots` is given,
whatever the setting (`follows_snapshot_setting` and the command table's `snapshots` column in
`cli/commands.cpp`, so a new command states which it is); the REPL, `states` and `verify` follow the setting as
before. `tests/test_cli.cpp`'s default case checks the one-shot `sim` without the option (no `run_start`, also with
the setting at a number), `states` and `verify` without it, and a REPL `sim` without it.

After the review of these commits: a `settings` line in the REPL that changes a snapshot setting closes the
session (the commands read the setting on every line and the session only when it opens, so they disagreed until
the REPL ended); the CLI's reader takes a number only below 1e9, as the core and the GUI do; the core clamps the
interval in milliseconds to 32 bits instead of overflowing above about 4.29e6 s; `tests/test_cli.cpp` checks the
empty value, 1e9 and the changed setting in a REPL.

Restarts on the user's word (the maintainer's rule: an option must not restart the engines by surprise). No change
of a setting restarts the engines by itself any more, the snapshot settings included. The GUI saves the change,
shows a line with a Restart engines button while what a session would read differs from what the running one read
(`App::engine_settings_changed`), and keeps the run status, the Timeline's bar and an open Game View on what the
session does until then. The REPL saves the change, says so in the `settings` result's `note`, keeps reporting the
interval its session asked for (`Context::session_snapshot_ms`), and has the command `restart` to close the
session. `tests/test_cli.cpp` checks the note, the kept session and `restart`.

### Check: a restore forward from the level's first frames (2026-12-10)

The question behind snapshots that outlive their process (stored in a file, used by another engine process, kept
between sessions): can an engine that has only just loaded the level take a snapshot of a later frame? A snapshot
lives in the process that took it, so the first check stays inside one process and asks only for the restore itself:
the world a fresh process would hold is approximated by restoring the earliest snapshot the first-state rule allows.

How. An engine copy outside the repository (the gated x64soft sources plus one batch option; not a product engine)
takes one more snapshot at the first frame the rule allows (frames 114 to 309 on the references) and then, for every
later snapshot of the record, restores that first one and at once restores forward to the later one, verifies, plays
to the end and compares with the straight run (records, events, end), as `--ss-gate` does.

Result on the 37 references (x64soft, a state every 2 s, 2336 snapshots): of 2299 forward restores, 1005 passed the
check and all 1005 played to the end equal to the straight run; none differed, none lost its engine. 1294 were
refused before anything changed, every one because the snapshot holds CK objects the game made after the level's
start, which the earlier world does not have and a restore cannot make. A second run whose check listed every such
object instead of stopping at the first: in all 1294 they are 2D entities and materials only, in pairs, one to four
pairs per snapshot. They are the life display's (named on three records: the 2D entities `Interface_Life_Kugel00N`
and a material `Interface_Life004`): on 36 records the number of pairs a snapshot lacks is the number of extra
lives gained before it (events PreLifeUp / PostLifeUp), and on HS13 one more pair appears after the first life lost
(PostSubLife). From the first such object of a record on, every later snapshot is refused; the 10 records with no
extra life (SR01 x3, SR02_1_28, SR03_1_46, SR08, SR09, SR10, SR12, HS09) had every snapshot restored. The check
ends at these objects, so what its later steps would say about those 1294 snapshots is not known.

What it says. A restore forward is exact wherever its check lets it through, and the first thing in its way on these
records is a pair of object classes the restore would have to make at their stored ids (it already does so for dead
data-array cells and shadow materials, 5.4). What it does not say: nothing was written to a file, so the parts of a
snapshot that are only valid in their process (the render callbacks' addresses, the initial-condition chunks'
identity, the handle blocks' values, the physics blob's environment field, the held messages) and the travelling
birth log are untested; and the world after a restore of the first snapshot is not a fresh process's in what a
snapshot does not carry.

### Check: a snapshot read by another process (2026-12-10)

The aim behind it (the maintainer's): every engine of a session, the pool's and the Game View's, uses one set of
snapshots, held once in a file and in memory, instead of each engine keeping its own. That needs a snapshot to be
bytes any engine process of the build can restore. This check built that in the engine copy outside the repository
(the gated x64soft sources plus the changes below; no product engine has them) and measured it.

How. Per record, process A plays it and writes every snapshot and its birth log to files. For a chosen snapshot a
fresh process B plays only to the first frame the first-state rule allows (114 to 309), takes its own first state
there, reads A's snapshot from the file, restores it, verifies, and plays the record to its end. B's run must
equal A's: the run fields of `done.json` (the trace hash covers every frame), `events.bin`, and every trace record
from the restored frame on. B has never played the frames between, so nothing of them can come from its own
memory. The in-process gate of the previous section was rerun on the same binary.

Result on the 37 references (x64soft, a state every 2 s):

| Run | Restores | Equal to the straight run | Refused | Differ or lost |
|---|---|---|---|---|
| another process, every fourth snapshot of every record | 586 | 586 | 0 | 0 |
| one process, every later snapshot from the first (as the previous section) | 2299 | 2299 (367 played to the end, 1932 restored and verified) | 0 | 0 |

A restore in process B took 59 ms before its verify (median; 98 ms at most). With the gate's witness on (the saved
state of every object, hashed: 47 161 objects on HS01), the one-process run on HS01, SR06 and HS13 (225 forward
restores, the life display's objects made in most) showed no witness difference at any restore.

What a snapshot held that only its own process could read, and what replaced it in the engine copy:

- **Held messages** (kept as objects with a reference): made again from what the parts say of them; the form gained
  the message's recipient, which it lacked.
- **Sound sources and minions** (kept as structs): read from the sound part; the fields the part does not carry are
  the live source's (they are fixed when a source is made).
- **Render callbacks** (function and argument addresses): the function as its distance from a function of the same
  executable; the argument as what it is: a CK object, a number (many callbacks take a block's id), what a block's
  pointer local points to (a particle system's emitter), a block local's own buffer (TT Sky's struct), a manager.
  Every callback argument of the 37 records is one of these.
- **Initial conditions** (a hash of chunk addresses): a hash of each chunk's size and checksum, computed once per
  chunk.
- **Constant opaque locals** (their bytes, addresses included; an Op block keeps its operation's function there):
  the state says whether each is set and how long; that the bytes are the ones the block first held is checked
  inside the process.
- **A Calculator's node stack**: a float node exported its whole union, whose other bytes are what was there before
  (they differed between processes); it exports the float.
- **Handle values** of blocks holding a physics handle: never equal to another process's, so every handled block is
  reset and made again from its image, as a block whose handle changed.
- **The physics blob**: restored as BallanceMMO's travelling blob (no environment identity).
- **The birth log**: travels with the snapshots; the restoring engine's own log is its beginning.
- **Objects made after the level's start** (the life display's 2D entities and materials, the refusals of the
  previous section): a restore forward makes them first, by class and name at their stored ids, in the scenes the
  state lists them in, an object the game had destroyed to free the id taken away first. A snapshot holds the names
  of its objects the first state did not have. Once they are made the world has changed, so a refusal after that
  loses the engine; none occurred.

What differs between two processes at the same frame and needs no change: a parameter of TT GetMemoryStatus (the
machine's free memory), render extents and 2D rects of entities never drawn, and other bytes the game never set;
a restore writes them as it writes any value, and the run is the same.

What it does not say. Nothing here is in the product: no shared store, no protocol, no core change. One snapshot
in four was restored in another process, not every one. Only x64soft was run: whether the render engine can
restore an x64soft snapshot (the Game View's engine sharing the pool's) is untested, and a callback's function is
stored relative to its own executable, so the two flavours cannot exchange a snapshot that holds one as it stands.
Restores from a world other than the level's first frames (a later frame of the record, another record of the
level) in another process were not run. A snapshot file of this check is 4.0 MB (median; 10.8 MB at most) against
1.5 to 2 MB in memory, because each file holds its collision surfaces whole; a store shares them. The pointer codes
are rebuilt for every capture and restore (an object table walk), which costs: a capture took 8.8 ms against the
gated engine's 5.7 ms on SR01 (mean of 38) and 11.7 ms against 7.5 ms on HS12 (mean of 135).

Not run on the changed binary: the standard gate (every state restored backward in a shuffled order, the repeat,
the edited continuations, the IPC session, the pictures); the cold runs replace its plan. The snapshots B takes
after restoring A's were not compared with A's later ones, and in a shared store that chain is the invariant: it
is the first check of the next step. A callback argument that fits none of the codes gets a number only its own
process can read and is not yet refused when another process reads the snapshot (none occurred), and a decoded
function address is not checked to lie in the executable. The engine copy keeps three tables for the whole process
(the first bytes of constant locals, the chunk checksums, the pointer codes) and was run in batch mode, one level
per process; in a product engine they belong to the engine's store and start again at a load.

### Game View: the first seek back and a later run (2026-12-12)

The view's states are packed with the record as a session's are, with their traces, and a new render engine
continues from them; every seek back a state serves restores in place (section 11). The view's world also holds a
custom map's hash now (before, a custom map's view states fitted the level's own world). Tests: two new view cases
(the first seek back restores, a view opened again continues from the record's pack) and the poser case changed (a seek back before the first
state replays and makes the poser); each harness has its own snapshot folder; `ctest` 3/3. Measured in the GUI
(hidden, HS01_4741_1_29_696, 960 x 720, the store4 engines), time from the target to its exact picture:

| | open at 17186 | first seek back, to 9000 | 16000 | 3000 | 12000 |
|---|---|---|---|---|---|
| before (v1.4.0) | 2.9 s | 1.3 to 2.5 s | 1.2 s | 0.08 s | |
| empty snapshot folder | 2.77 s | 0.05 s | 0.07 s | 0.07 s | 0.09 s |
| the record's pack from an earlier run | 1.26 to 1.51 s | 0.04 s | 0.07 s | 0.07 s | 0.10 s |

Every picture EXACT, with no mismatch against the session's trace. The 1.3 to 1.5 s of an open with a pack is the
render engine's start and load and the restore.

### Fix: particle padding (2026-12-13)

On macOS, with two or more records of a level open, a record opened again restored its snapshot in a new engine and
lost it: "the world after the restore differs from the state in particles: block 42341 pool 60, particle 28 byte 140
of 152" (HS01_4741_1_29_696 at 24 817; HS01_4740_1_30_344 at 25 345, particle 0), the record's snapshots then off.
Byte 140 of a stored particle is the 4-byte tail padding of `Particle` (144 bytes on 64-bit targets, the stored 152
with its two link indices). `BtsEmitterSave` took each particle with `Particle p = base[i]`, which Apple clang copies
member by member, so the stored padding was whatever the stack held ("Colo" in one capture), and the load's
`base[i] = p` did not write it either; the verify after a restore reads the particles again and found other bytes.
MSVC copies the whole struct, which hid it on Windows. Patch 0009 now copies each particle with `memcpy`, sets its two
padding gaps to zero (`BtsZeroParticlePadding`, from `offsetof`) when it saves, and writes it back with `memcpy` when it
loads, so a state's bytes no longer depend on memory. The build ids change (Windows store5: x64soft c41edc64, render
32cb2eb7, x86p2002 329180a9; macOS: x64soft f69306fa, render 07f81060). Checked: the macOS GUI with the fixed engines,
three HS01 records in one store over three runs of the program: every reopened record continued from its snapshot
(put back in 127-136 ms) with the same results and TraceHash as from frame 0; the Windows x64soft engine's traces of
all 37 reference records byte-equal to store4's.

## Review points not taken

- "`RCK3dEntity` is missing from the access patch's friend list": its members, and those of `CKSceneGraphNode` and
  `RCKRenderManager`, are public (`RCK3dEntity.h:16`, `RCKRenderManager.h:14`), so no friend is needed; what is
  needed is the `RenderEngine/include` directory on the host target (8.1).
- "The `-Drand=bts_rand` fallback must be the plan": the override of `rand` is dropped as the review showed, but a
  command-line define is not used either: it links only with LNK4217 warnings because it renames the `dllimport`
  declaration too. A forced-include header was measured to link clean (8.2).
- "S3 has to rebuild the mod, reinstall it and edit the retail docs": true for a protocol bump, which this version no
  longer makes (9, question 1); the bump stays an alternative with that cost.
- "Files dirty now" (`git status`), as evidence: the tree was clean at `74b30f1` early in this revision and dirty with
  other files later, so a snapshot is not a plan. The collision list is taken from the retail design's step table,
  the GUI repair and the last status seen (14), and includes every file the review named.
- "The minion set may be wall-clock": the minion time stamp is `GetAbsoluteTime`, which returns `m_PlayTime`
  (`CKTimeManager.h:121`), deterministic; the minions are carried and compared.
- "Each kept home engine costs about 120 MB": taken as an upper bound; the shared block is committed in full but
  resident only where touched (7).
