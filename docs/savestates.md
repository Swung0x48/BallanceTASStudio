# Savestates for the x87-soft TAS engine — design

Status: design of 2026-12-08; the engine side in batch mode (step S1) is built and gated on five records, section
"Built". Where the first version of this design and the code disagreed, the text below follows the code. It replaces
the plan in `docs/design.md` 8.5 and 10.3, whose premise ("the x87-soft tree already captures and restores the whole
world") does not describe the code: BallanceMMO's savestate captures the physics fully and the scripts only for its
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
| Default | Off, behind a switch, until the full gate (13) passes on the build that ships | The maintainer's rule (design 8.5). |
| Flavours | x64soft and render get savestates (the Game View uses them only after the picture gate G6). x86p2002 has none: it does not advertise them and answers a restore with a refusal | The 2002 DLL's state is not reachable. |
| Protocol | No change of `BTS_PROTO_VERSION`. The savestate messages live in a new header `proto/bts_savestate.h` (or `engine/host/bts_savestate.h`, question 1), versioned on its own like `bts_retail.h` and the view block, and are used only with an engine that advertises them in HELLO (question 1) | The retail mod checks the protocol version in the shared block and in HELLO (`mod/src/channel.cpp`, `mod/src/player.cpp`) and its build id hashes `proto/bts_proto.h` (`mod/build/build_mod.py`); a bump or an edit of that file would force the mod's rebuild and re-gate in the middle of the retail work. |
| One engine change | One host and header change, one rebuild of all three flavours, one re-gate | Every engine build id hashes the patches, `engine/host/*` and the proto headers the host compiles (`engine/build/build_engine.py`, `host_files`); doing it twice re-gates twice. |

## 2. What the evidence says

**BallanceMMO's savestate** (`BallanceMMOCommon/include/physics/physics_savestate.hpp`, format 3): `get_savestate`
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

Carrier: **blob** = BallanceMMO's physics savestate; **raw** = copied data members (by CK id, through the access
patch, 8.1, or public members); **API** = public calls; **chunk** = a type's own save function; **handler** =
hand-written; **host** = Studio host members; **check** = compared at restore and refused on a difference (not
restored); **live** = left as it is, not compared. Phase: the restore phase of 6.3 (X first, T teardown, C CK, P
physics, E final raw write, H host). Spike: whether the spike carried it in its identical runs.

| # | Item | Owner (file) | Carrier | Phase | Basis | Spike |
|---|---|---|---|---|---|---|
| 1 | IVP environment: clock, cores, synapses, contacts, friction, mindists, time events, units, overlap tree, caches, IVP seed, BMMO `Random` state, movable list, physicalized entities' world matrices | `physics_savestate_*.cpp` | blob | P5 | blob identical after a no-op; every identical pair | yes |
| 2 | Time factor and gravity | `CKIpionManager` | API `get/set_physics_globals` (bridge v28) | P4 | the blob keeps the factor live (`restore.cpp` clock step); the pause sets factor 0 | no |
| 3 | PreSimulate queue | `CKIpionManager` | API `callbacks_get` / `callbacks_rebuild` | P3 | refused restore without it (SR01 500:1000) | yes |
| 4 | Body set: bodies born after s, bodies dead since s | physics_RT, Physicalize blocks | handler: `unphysicalize`; revive by `physicalize(name, recipe, group)` from a birth log of the physics event log's `recipe` entries. The event-log listener is installed after the boot and before `load_level`, so every level body's recipe is known (the spike installed it after the load) | T2, P1 | 21 destroyed and 4 revived on SR01 2000:18000, 36 destroyed on HS12 30000:40000, identical; the listener left the trace hash unchanged (installed after the load; the earlier install point is checked by G0). Physicalize creates no CK object (no `CreateObject` or `CopyObject` in `BuildingBlocks/physics_RT`, grep), so P1 leaves the allocator alone. The body set is compared sorted: `m_PhysicsObjects`' order is its hash layout, and the game only finds, counts and clears it. A body alive at s and now whose life began after s (a sector reset, a ball changed back) is another life: it is taken away and made again from the state's birth. The event log keeps at most 256 KB and is drained every tick of the level build; the birth log is never cut (a restore forward needs it) | yes |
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
| 16 | TT Extra small-ball list (previous positions decide pickups) | `TT_Gravity_RT/Behaviors/Extra.cpp` local "Smallballlist" | handler through accessor functions the access patch adds to `Extra.cpp` (the struct is private to that file) | C6 | without it "Couldn't execute the Extra" | yes (layout mirror) |
| 17 | BeObject waiting flag, priority, last execution time, last-frame messages | `CKBeObject` (protected) | raw; messages kept by reference (`AddRef`) | C5 | spike part m/b; Switch On Message reads them | yes |
| 18 | Message manager: wait lists per type, messages received this frame, last-frame objects | `CKMessageManager` (protected) | raw; a null wait list and an empty one are the same state | C5 | spike part m | yes |
| 19 | Behaviour manager: active object order `m_BeObjects`, next-frame table `m_BeObjectNextFrame`, executed list `m_Behaviors` | `CKBehaviorManager` (public members, `CKBehaviorManager.h:77-79`) | raw, by id | E | spike part a (order and table); order follows ids (`docs/engine.md` 9.1). `m_Behaviors` is not scratch at the capture point: `Execute` pushes a behaviour and sets its `EXECUTEDLASTFRAME` only when the bit is clear, and `PreProcess` clears the bit only on the list's members, so a stale bit from another timeline would never clear | order: yes; executed list: **no** |
| 20 | CK id allocator, class lists, dynamic list | `CKObjectManager` (public members) | raw | E | section 5 | **no** |
| 21 | Objects born since s / dead since s | `CKObjectManager`, `CKContext` | section 5 | T3, C2 | spike census: pause rebuilds `Menu_Pause_ShowHide`'s 10 parameter cells; life HUD copies, a shadow material | counted only |
| 22 | Data arrays: rows, cells, parameter cells (by id) | `CKDataArray` (public matrix) | raw; parameter cells per 12-14; a missing cell re-created at its old id (it first takes its old id off the free list and gets the array as its owner). `SetElementStringValue(null)` keeps the string, so an unset cell is freed directly; `AddRow` makes cells the restore destroys when the state does not hold them. A column whose type owns memory (a delete function) or is opaque marks the state unrestorable (none seen); a data array whose columns changed refuses at the check | C2 | spike part r | yes, without ids |
| 23a | 3D entity hierarchy: parent, children in order | `RCK3dEntity` (public members, `RenderEngine/include/RCK3dEntity.h`) | API `SetParent(p, TRUE)` only where the parent differs (keeps the scene-graph links right); then each `m_Children` array whose order differs written raw | C7 | `SetParent` appends the child at the end of the new parent's list, so the order is not restored by the call; the game reparents piece frames at a ball's first explosion and in the tutorial (review) | no |
| 23b | 3D entities: `m_LocalMatrix`, `m_WorldMatrix`, `m_InverseWorldMatrix`, `m_MoveableFlags`, `m_3dEntityFlags`, the three boxes, `m_RenderExtents`; the scene-graph node's `m_Flags`, `m_Bbox`, `m_ChildToBeParsedCount`, `m_Priority`, `m_MaxPriority`, and the order of every node's children and of the root node's (`RCKRenderManager::m_SceneGraphRootNode`, the top-level entities: without it `m_Index` of a top-level entity differed at later states); `m_CurrentMesh` is compared, not written (a change loses the engine) | `RCK3dEntity`, `CKSceneGraphNode` (public) | raw, every 3D entity, after the physics | E | `SetLocalMatrix` and `SetWorldMatrix` clear `UPTODATE`, `WORLDALIGNED`, `INVERSEWORLDMATVALID`, set `HASMOVED` and add to the moved list (`CK3dEntity.cpp:2104-2119`, `:2173-2183`); `SetWorldMatrix` on a parented entity re-derives the local from the parent's inverse (`:2122-2129`), measured by BallanceMMO to round (`physics_savestate_restore.cpp:1816-1830`, `P_Modul_25_Bridge001`); `WorldPositionChanged` patches only the translation of a valid cached inverse in plain float (`:2263-2284`), while a fresh inverse is the x87-model `Vx3DInverseMatrix` (`:2788-2799`, `VxMath/src/VxMathX87Game.cpp`), so the cached inverse cannot be recomputed; it is read by `InverseTransform` and parent-relative locals | API only, residue seen |
| 23c | Render manager: moved list `m_MovedEntities` (order), last-frame entity list `m_Entities` | `RCKRenderManager` (public, `RCKRenderManager.h:98`) | raw, by id | E | `PostProcess` sets `RESERVED2` on the list's members and `CleanMovedEntities` clears `HASMOVED` only on them (`CKRenderManager.cpp:346-351`, `:824-838`); the bits of 23b and this list must agree. The last-frame matrices are written by `SaveLastFrameMatrix` at the next `PreProcess` before any read (**assumption**, not read) | **no** |
| 24 | 2D entities (HUD): flags, rects, material, parent; the vertex and source rects `m_VtxPos`, `m_SrcRect` | `CK2dEntity` | raw where public, else API, then compared; the vertex and source rects are carried and written back but left out of the comparison form: only `UpdateExtents` writes them when the entity is drawn, and the constructor leaves them unset (`RenderEngine/src/CK2dEntity.cpp`), so a life-ball copy made again holds other bytes. A 2D entity whose homogeneous rect was made or dropped refuses at the check | C7, E | picture only (**assumption**); within RenderEngine the rects are read by `Pick` and the render path only, so that nothing in a headless run reads them is an **assumption** | **no** |
| 25 | Picture state the game changes at run time: materials (colours, texture ids, blend, filter, shade and fill modes, flags, alpha reference; the render callback compared, a change refuses), lights, cameras (lens, aspect, clip planes, target: the in-game target camera's lens section changes in play), textures (current slot, transparent colour, bitmap flags), scene environment (background, ambient, fog), meshes (flags, bounds, vertices, colours, faces, lines, weights, channels with their texture coordinates, the material groups' materials; a structure change, i.e. other counts, refuses) | `RCKMaterial`, `RCKLight`, `RCKTargetLight`, `RCKCamera`, `RCKTargetCamera`, `RCKMesh` (friends, patch 0009), `CKScene`, `CKBitmapData` | raw by id. The engine keeps every object's picture record once, from its first state (the baseline, 3.7-4.4 MB on the four records), and a state keeps only the records that differ from it (SR01 24.5 KB of meshes, HS12 46.6 KB at the last state). After a mesh write its vertex buffer is marked for rebuilding (render engines only) | C7 (after the shadow materials are made again) | used blocks: Set Light Color (65 uses), Set Prelit Color (39), Texture Scroller (26), Set Current Slot, Set Fog (39), Set Background Color (review, from the blocks census); the reproducible witness found cameras, meshes' vertex section and flags, materials' data section and a light differing after restores without this item. Carried in every flavour so one capture serves both; its render-only effect in the render flavour is checked by G6 | **no** |
| 26 | Group members, in order, and each BeObject's group bits | `CKGroup`, `CKBeObject::m_Groups` | API `Clear` + `AddObject` in order, then compared | C7 | Object Create of the Trafos and LifeBalls groups (Gameplay scripts) | **no** |
| 27 | Scene: descriptor flags; membership | `CKScene` (protected `m_SceneObjects`) | raw flags; membership: check, objects born since s left out | C7 | spike part s (flags) | flags only |
| 28 | Attributes: each BeObject's attribute list in order, and each attribute type's object lists in order | `CKAttributeManager` (`m_AttributeInfos`, lists through `GetAttributeListPtr` / `GetGlobalAttributeListPtr`), `CKBeObject::m_Attributes` | check, as ordered lists with the objects born since s removed (they leave at T3); the attribute parameters' values are item 12 | — | Gameplay_Ingame uses Set Attribute and Objects With Attribute Iterator (review), which iterates the per-type list, so order matters; refuse until the gate shows the need to restore | **no** |
| 29 | Object flags (`m_ObjectFlags`) | `CKObject` | raw | E | spike part o; API calls of phases T to P touch them | yes |
| 30 | Null input manager: keys, previous keys, toggled | `BallanceMMOServer/sim/null_managers.cpp` (private, anonymous namespace) | accessor functions the access patch adds | C8 | Key Event blocks read edges; the host writes only the keys | **no** |
| 31 | Sound: each `CKWaveSound`'s `m_State` (paused bit included), `m_CurrentTime`, `m_FadeTime`, `m_FinalGain`, positions and data counters; each null source's playing flag and position; the minion list `CKSoundManager::m_Minions` (original source, time stamp, the duplicated source's state) | `CK2/include/CKWaveSound.h:201-219`, `CKSoundManager.h:298` (protected), `null_managers.cpp` | raw for the wave sounds; the null manager's accessors read and write its sources and, as a subclass, `m_Minions`: at restore every live minion is released and the stored list rebuilt by duplicating the original source and writing the stored source state | C8 | Wave Player reads `IsPaused` to choose its outputs and runs in P_Modul MF scripts, Levelinit_build and Ball_LightningSphere (review); a null source's `playing` never clears unless stopped (`null_managers.cpp`, `Play`), so minions are never released by `ProcessMinions` (`CKSoundManager.cpp:93-102`); the minion time stamp is `GetAbsoluteTime` = `m_PlayTime`, deterministic, so it is compared. No ball effect shown (**assumption**) | **no** |
| 32a | Particle emitters: scalars and particle pools (list links stored as indices) | `TT_ParticleSystems_RT/ParticleEmitter.*`, `GeneralParticleSystem.cpp` | handler, every flavour (about half of a state: 1.10 MB of HS12's 2.37 MB). The CK objects the subclasses point at (`CurveEmitter::m_Curve`, `ObjectEmitter::m_Shape`) are copied as addresses: an object alive at a state is alive at the same address at the restore (the object-set check), so the address names the same object | C6 | emission draws `rand()` in the behaviour function, not the render callback (`ParticleEmitter.cpp` `AddParticles` uses `rand` / `RANDNUM`), so an emitter left live changes the number of draws and with it every later `rand` consumer | **no** |
| 32b | TT Simple Shadow: its struct (material id, texture id, zoom, floors) and its material | `TT_Gravity_RT/Behaviors/SimpleShadow.cpp` | handler: struct by value; when the live struct is not the one of s, `CKM_BEHAVIORRESET` (which removes the floor channels, destroys the material and frees the struct), then a new struct with the stored values and a material made as the block makes it and moved to its old id (5.4) at C2, the struct at C6; floor mesh channels in the render flavour | T1, C2, C6 | the block makes "TT_SimpleShadow Material" each time its input 0 fires (the spike saw it born in 8 windows, e.g. HS12 8800:8950) | **no** |
| 32c | PhysicsCollDetection: the listener's last hit time `m_Time` and its attached body | `physics_RT/Behaviors/PhysicsCollisionDetection.cpp` | handler: `m_Time`; where the attachment differs, the handler makes the listener again (a body taken away and made again takes its listener with it) | C6, P2 | `m_Time` gates the hit outputs; the spike's 7950 dump differed in hit-sound parameters | **no** |
| 32d | PhysicsContinuousContact: each body's `PhysicsContactData` (delays, group outputs) | `PhysicsContinuousContact.cpp`, `PhysicsContact.*` | handler | C6 | as 32c; drives sounds only (**assumption**, BallanceMMO's IVP savestate design) | **no** |
| 32e | TT Sky, TT_TextureSine | `TT_Toolbox_RT` | TT Sky: a handler in every flavour (accessor in `Sky.cpp`: its struct by ids; a sky made after the state goes at T3, and the struct is written back in place, because the render callbacks hold its address). TT_TextureSine: none needed; its buffer is the mesh's texture coordinates at attach time (constant, compared as an opaque block, item 15), its time is a plain local, and the coordinates it writes are in the mesh records (item 25) | C6 | picture only (**assumption**); `BtsSkySet` was not triggered by any run (no restore made a sky go) | **no** |
| 33 | `rand()` state | `engine/host/studio_rand.cpp` (8.2): the game's call sites are redirected to `bts_rand`, whose state is a member of the engine's `Host` | host | H2 | Gameplay_Blitz, Music_Manager, Random Switch, the parameter operations' random functions and particles draw from it (`Logics/Behaviors/Random.cpp`, `RandomSwitch.cpp`, `Managers/ParameterOperations/ParameterOperationFunctions.cpp`, `ParticleEmitter.cpp`); the UCRT state has no getter | **no** |
| 34 | x87 control (precision, rounding; the explicit flag) | `ivp_utility/ivu_x87.cxx` thread-locals | API `IVP_X87_Control::current()` / `set()` | X | first, because phases T to P run x87-model code (`VxMathX87Game.cpp`, `CKIpionManager.cpp`); the explicit flag has no getter in the soft build (`ivu_x87.cxx:34`) but `ResetGamePrecision` sets it through `set()` at the level load (`CKIpionManager.cpp:423-437`), so it is set whenever a state exists | yes (restored last) |
| 35 | `headless_engine::ticks_` | `headless_engine.hpp` (private) | written through a friend the access patch adds (8.1) | H2 | the render frame number is `ticks() - g_frame0 - 1` (`render/studio_view.cpp`, `after_tick`) | **no** |
| 36 | Host counters and event baselines: `frame_`, `event_frame_`, `last_delta_`, `game_time_`, `sr_`, the SR and status flags, `finish_index_`, `clock_reset_`, `psi_before_`, `points_before_`, `extra_gain_`, `pending_`, `waits_[].active`, `active_ball_id_`, `hash_`, `ball_name_`, the event bytes' length, the birth log up to s, the level blob's `level_`, `name_index_`, `name_of_` (so a restore never changes what `name_index` answers) | `engine/host/studio_host.cpp` | host | H1 | spike carrier b; the level blob rule of 5.6 | yes (counters) |
| 37 | Host caches keyed by CK id: `kind_of_`, `entities_` with `entity_count_` = -1, the cached block and parameter ids | `studio_host.cpp` | cleared | H1 | `live_entity` rebuilds `entities_` only when the 3D-entity count differs from `entity_count_` (`Host::live_entity`), so clearing the set without the count would read every contact partner as dead | — |
| 38 | IPC state: shared-block counters `trace_count`, `frames_consumed`, `event_bytes`, the publication offset `published_`, the run loop's `ended` | `studio_host.cpp` (`shared_block`, `run_ipc`) | lowered to s and to the saved event length; `ended` cleared on success | H3 | section 9 | — |

Not carried, with the reason:

- The surface name cache and hull memo #24: a memo copy was measured byte-equal to a fresh build (BallanceMMO engine
  change #24).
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
- A scene's initial conditions (written by TT Save IC, read by Restore IC): not carried. Only the witness would see a
  change (`CKScene::Save` writes the initial-value sub-chunks); none was seen, and whether the block runs in play is
  not checked (**assumption**).
- Render caches: a mesh's vertex buffer (marked for rebuilding after a write), material sprite batches, material
  groups' primitive lists.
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
   `m_ClassLists`, `m_DynamicObjects` set to the census. The verify (6.3) compares the whole census.
6. **First state.** No state before the level's build has settled and the level blob exists: the first capture is at
   the first interval mark after the host has made the level blob (frames 20-23) and seen `LEVEL_START`. Basis: SR01
   50:1000, the spike's one crash, has A before the level's bodies exist (38 blob objects, 0 cores) and 12 objects
   born in its window; every state at 500 or later ran. The crash is **not located**; two suspects, neither verified:
   the born objects left alive while the raw state was written back (the spike handled no object-set difference), and
   parameter bytes of heap-owning types written raw (item 14). The level blob is carried anyway (item 36), so the
   rule rests on the crash, not on the blob. That `LEVEL_START` comes after these births on every level is an
   **assumption** G1 checks (it reports births and refusals per state). S1 did not reproduce the crash: a test-only
   state at SR01 frame 50 (`--ss-capture-at`) restored and verified, but its continuation differed from frame 53; a
   state at 500 passed. This supports the rule on SR01 only.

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
6. Physics: PreSimulate queue, body list, physics globals, then the blob (`get_savestate`).

**The comparison form.** Every part except the blob is written as canonical bytes that hold no address: objects by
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
needs more frames than the shared block holds; the engine has ended in an ERROR or a lost restore. (A collision
listener whose attachment differs is made again by its handler, not refused.) Some conditions are found only while
applying and lose the engine instead of refusing: the message-type count, the behaviour IO count, the entity
hierarchy, a scene-graph node made or dropped, a changed `m_CurrentMesh`. None is silent; none occurred in the gates.

**Apply.**

| Phase | Step |
|---|---|
| X | x87 control (item 34). |
| T0 | Set to 0 every data-array cell that points at a parameter born since s (5.3). |
| T1 | Mute the physics event log. `CKM_BEHAVIORRESET` on every block that holds a set `POINTER` local now and held none at s, except TT Extra (handled at C6), and on every TT Simple Shadow whose struct is not the one of s (32b). Run before the CK pass (the spike ran it after the CK part): a reset may write the block's own flags and outputs, which C3-C4 then overwrite. |
| T2 | `unphysicalize` every body alive now and not at s. |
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
| P5 | `set_savestate` with `SAVESTATE_STRICT` (the spike ran lenient; strict should pass once P1-P4 made the body set equal, **assumption** checked by the gate). Drain and unmute the event log; cut the birth log at s. |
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
refuses every later RUN and RESTORE. Cost: one capture, 7-9 ms (spike figures).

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
- **Size.** Measured for the spike's subset: 0.66 MB (level 1) to 0.79 MB (level 12) per state. The complete state adds
  the census diff, groups, 2D entities, picture state, scene membership, the executed and moved lists and the sound
  state; the shared baseline census alone is 51 739-63 424 ids at 6-16 bytes each (0.3-1.0 MB, once per engine, an
  estimate). Measured since (section "Built"): a complete state is 1.49-2.37 MB at the end of the gate's records, the
  baseline 3.7-4.4 MB once per engine; at 2 s the references hold 27-135 states, HS12 135 states and 311.9 MB.
- **Per-engine budget** (`budget_bytes`, default 256 MB, lowered by the core, below). Over the budget, drop the state
  whose removal makes the smallest gap between its neighbours (ties: the older one); never the newest and never the
  oldest. Reason: the cost of a restore is the frames replayed after it, bounded by the largest gap, so even spacing
  keeps the worst case low. Each drop is reported (SAVED's dropped list).
- **What an engine costs.** Private bytes 50.1-50.2 MB (SR01) and up to 74.2 MB (HS12), measured. The shared block
  commits capacity × 400 bytes (8 input + 392 trace) plus 8 MiB of events: about 41-47 MB for HS12 (capacity rounded
  to 4096-frame pages from the record length plus 16 384 frames of headroom, `Engine::Engine`, `bts_session::start`;
  computed, resident only where touched). So a kept idle home engine costs about 90-120 MB before any state.
- **Session budget** (core, default 1 GB for states): the core sends each engine `min(setting, session budget /
  (pool size + 1 + max_home))`, so 8 compute engines, the render engine and 2 idle homes get about 93 MB each by
  default; the per-engine thinning keeps every engine inside it, so the sum stays under the session budget. Idle home engines are kept up to `max_home` (default 2) and retired least
  recently used first; at the defaults the worst case is 8 running engines + 2 idle homes + the render engine, about
  11 × 120 MB fixed + 1 GB of states ≈ 2.3 GB (computed).
- **Cost.** Capture 5.8 ms (SR01) to 8.1 ms (HS12) per complete state with one engine running: about 7 % of HS12's
  throughput at one state per 2 s; SR01's runs vary more than the difference (section "Built").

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
  (`studio_savestate.cpp`, `studio_ck_state.cpp`, `studio_rand.cpp`) in `BallanceMMOSim`; the `RenderEngine/include`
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
| `engine/host/studio_savestate.h/.cpp` (new) | the store, the host half, the physics half (bodies, birth log, queue, globals, blob), the restore sequence and the verify; per engine, held by `Host`; compiled out under `BTS_PHYS2002_HOST` |
| `engine/host/studio_ck_state.h/.cpp` (new) | `BtsCkAccess`: the CK half (items 7-31), the census and the allocator; compiled out under `BTS_PHYS2002_HOST` |
| `engine/host/studio_rand.h/.cpp` (new) | 8.2; every flavour |
| `engine/host/studio_rand_state.h` (new) | the host's side of the redirect: binds the engine's state word to the game thread |
| `engine/host/studio_host.cpp/.h` | the capture point in `run()` (a lost engine ends the run with an error), the host half (`save_host` / `load_host`), the batch options, the in-process gate, the states report, the rand self-test; later (S3a) the IPC messages (in every flavour: x86p2002 answers a restore with `REFUSED`, "this engine keeps no savestates"), `shared_block::rewind(s, event_bytes)`, `Host` accessors |
| `engine/host/render/studio_view.cpp` | after a restore, `engine_frame` = s - 1 in the view block; the picture handlers' registration |

### 8.4 Batch options (gate and diagnostics; not used by the core)

Built (listed in `engine/host/studio_host.h`): `--savestates MS` (a state every MS ms of game time),
`--savestate-budget MB` (the thinning of 7; without it batch keeps every state, the 256 MB default belongs to the
core's CONFIG), `--ss-gate SEED` (G1-G2b in the process: every state restored once in a shuffled order, plus a state
restored twice, a chained restore and a restore forward; `OUT/ss_gate.json`), `--ss-states LIST` (only these state
indices; an index past the last state or a malformed item refuses the run), `--ss-witness` (G2b), `--ss-dump F` (the
comparison form of the state at frame F in hex, the physics bookkeeping, the blob's size and hash; no state there ends
the run with an error), `--rand-selftest` (8.2), and the test switches `--ss-capture-at F` (a state before the
first-state rule allows), `--ss-omit PARTS` (part names as in `ss_states.json`; parts a restore does not write,
`objects`, `allocator`, `attributes`, `opaque_blocks`, `2d_derived`, `dependency_options`, are refused) and
`--ss-corrupt` (every restore moves the ball core one ulp, writes the CK members back and stores the physics part
again into the state, so the verify passes and the continuation must differ). Refused in IPC mode and by x86p2002
(exit 2). Every run with states writes `OUT/ss_states.json` (frames, sizes by part, capture times, the baseline,
budget drops, the type census, the witness's checks and its saved and skipped objects). `--ss-edit RAW --ss-edit-from
K` (G4) is S2's. A restore that fails after its check loses the engine: the run ends with "a savestate restore failed
(...); this engine can no longer be used", exit 1.

## 9. Protocol: `proto/bts_savestate.h`

`BTS_PROTO_VERSION` stays 3 and `proto/bts_proto.h` is not edited. The savestate messages are a capability in their
own header, like `bts_retail.h` (question 1). `BTS_SAVESTATE_VERSION` 1 changes whenever a layout or meaning in this
header changes. `engine/build/build_engine.py` gains the header in `host_files` (one line: copied into the build and
hashed into the build id); `tests/c_header.c` includes it and checks the sizes in C; `proto/README.md` gets a section.
That script is not among the files this work was told it may change (`engine/host/`, `proto/bts_proto.h`), so this
placement needs the maintainer's yes (question 1); without it the same header lives at `engine/host/bts_savestate.h`,
which the existing `host_files` glob already copies and hashes, and the core includes it in place, as the retail mod
includes `engine/host/x86p2002/ivp2002.h`.

- **Capability.** `BTS_ENGINE_SAVESTATES = 1u << 4`, a bit of HELLO's `engine_flags`, set by x64soft and render engines.
  x86p2002 and the retail mod never set it. The core sends the messages below only to an engine that set it, and only
  between runs (after LOADED or after DONE): the host reads only CANCEL and BYE during a run (`run_ipc`, the `stop`
  lambda) and logs and drops unknown types outside one.
- **Message types** (outside 0x0001-0x01FF of `bts_proto.h` and the retail range 0x0200-0x02FF):

| Type | Value | Direction | Payload |
|---|---|---|---|
| `BTS_MSG_SAVED` | 0x0301 | engine → core, also during a run | `bts_msg_saved` + `dropped_count` × `int64_t` |
| `BTS_MSG_RESTORED` | 0x0302 | engine → core | `bts_msg_restored` |
| `BTS_MSG_SAVESTATE_CONFIG` | 0x0381 | core → engine, between runs | `bts_msg_savestate_config` |
| `BTS_MSG_RESTORE` | 0x0382 | core → engine, between runs | `bts_msg_restore` |

- **Layouts** (naturally aligned, padding explicit, sizes by `static_assert`):

```c
typedef struct bts_msg_savestate_config {   /* 24 bytes */
    uint32_t version;            /* BTS_SAVESTATE_VERSION */
    uint32_t interval_ms;        /* game time between states; 0 = keep none (and drop all) */
    uint64_t budget_bytes;       /* per engine; over it the engine thins its states */
    uint32_t flags;              /* BTS_SS_VERIFY (1): verify every restore (on by default) */
    uint32_t reserved;
} bts_msg_savestate_config;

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

- **Meanings under the capability.** `drop_after` is applied whatever the outcome, before the state is chosen.
  REFUSED from an engine with the capability: no world state changed (the engine is still at the frame its last run
  stopped at, on input the core may since have rewritten), so the engine refuses every RUN until a RESTORE succeeds;
  the core does not send one and retires it (10). An engine without the capability (x86p2002, or a RESTORE sent by
  mistake) answers REFUSED with the reason "this engine keeps no savestates", changes nothing and locks nothing: its
  next RUN proceeds as today. LOST: the engine refuses
  every RUN and RESTORE. OK: the engine is at s; `trace_count` = `frames_consumed` = s and `event_bytes` = RESTORED's
  `event_bytes` (the events up to frame s - 1; the host truncates its own buffer and lowers its publication offset to
  it); a RUN after OK is allowed after FINISH and GAMEOVER ends; DONE's `frames_played`, `trace_hash`, `sr_ms` and
  `finish_frame` cover the whole run from frame 0 (the host half restores them). Between DONE and the next RUN the
  input area belongs to the core, which may rewrite any frame and lower `input_count` (still under the page seqlock).
  In the render engine, `engine_frame` in the view block may go down after an OK restore; the view block's own version
  does not change, because only a core that sent the RESTORE can see it.
- **Who follows.** `core/src/engine.*` (the messages, 10), `tests/fake_engine/main.cpp` (a restore model for the
  core's tests: it recomputes its records from the input, keeps a state list at every interval, and has switches to
  refuse, lose a restore, or die while idle), `tests/c_header.c`, `engine/tools/drive_host.py` (writes `PROTO = 2`
  today, `docs/engine.md` 5.1; fixed to 3 and given a savestate session). The retail mod and its docs do not change.

## 10. The core's run model

**Engine** (`core/src/engine.*`):

- Serves several RUN / DONE pairs: the worker loops back to waiting for a run after DONE instead of returning; DONE is
  checked against the current run id; `start_run` on a failed engine is never called for a home (the session checks
  `failed` first).
- `restore(frame_max, drop_after)` sends RESTORE between runs and waits for RESTORED with the same hang limit as a
  run's stall clock (a timeout retires the engine); `configure(interval, budget)` sends CONFIG. `state_frames()` is the
  list kept from SAVED and DROPPED.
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
     fresh engine with savestates off at `BACKGROUND` priority and compared on every frame, every event and DONE; any
     edit cancels it. A mismatch raises `BTS_NOTICE_DETERMINISM` marked as a savestate fault and turns savestates
     off for that record for the rest of the session.
- **Config.** Each engine of a backend with the flag gets CONFIG after LOADED (interval from the setting, budget from
  7). An engine without the flag gets nothing and is used as today.
- **Pool.** A running home engine counts as today; an idle one holds memory only, at most `max_home` of them.

## 11. The Game View

The render engine keeps states like a compute engine, used only after G6 (until then the view seeks back by replay as
today). In `core/src/view.cpp`:

- **Seek back to t, or forward more than one interval inside the range already played**, when the exact engine has a
  state at or before t: cancel its run and wait for DONE (or take its done state: an engine that ended with FINISH or
  GAMEOVER can still restore; one that ended with ERROR cannot, and `start` from the load is used as today); RESTORE
  (frame_max t, drop_after = the engine's `stale_from`, 7); on OK at s: lower its input to t + 1 (`input_count` = t + 1, `released` = t + 1;
  `release_to` only raises it today), write the target t, start a run with drawing off until t; the host writes
  `engine_frame` = s - 1 at the restore, so `engine_frame` and `drain` agree. On REFUSED or LOST: `start(t)` from the
  load as today.
- **An edit** (also ahead of the playhead): lowers the exact engine's `stale_from`; the next RESTORE carries it.
- **Records.** `drain` keeps the view's records `[0, s)` and appends from s (today it drops records that do not start
  at the end); `check` rewinds `checked_` to at most s.
- **Where a poser comes from.** Today a poser is made only from the exact engine on a seek back (`start`), and a record
  switch retires both. With restores in place that source disappears, so the first seek back after the exact engine
  starts still hands it over as the poser exactly as today (when it can pose), and later seeks back restore in place.
  A record switch retires both as today; the new record's first seek back again yields a poser. Previews for far jumps
  (`want_preview_`) therefore work from the second seek on, as they do today.
- **Cost.** About 8 ms of restore plus up to one interval of frames at 4 500-7 800 frames/s, under 0.13 s at 528
  frames (**assumption**: measured parts added, not measured as a whole).

## 12. CLI and GUI

- **API** (`btstudio.h`): `bts_session_options` (struct-size versioned) gains `savestate_interval_ms` (0 = the setting;
  -1 off) and `savestate_budget_mb` (0 = the setting). New `bts_session_savestates(session, record,
  bts_savestate_info*)` (struct-size versioned: enabled, states held, bytes, oldest and newest frame, last restore
  frame and ms, refusals, last refusal reason, verified state), so `bts_trace_info` keeps its layout. New notices:
  `BTS_NOTICE_RESTORED` (first = s, code = restore µs), `BTS_NOTICE_RESTORE_REFUSED` (text = reason; a replay from 0
  follows). RUN_STARTED's `first` documented as the start frame.
- **Settings** (`core/src/settings.cpp`, flat keys): `savestates` (seconds of game time between states, or `off`;
  default `off` until the full gate passes), `savestate_budget_mb` (default 1024, the session's state budget),
  `savestate_homes` (default 2).
- **CLI** (`cli/commands.cpp`): global `--savestates off|on|SECONDS` and `--savestate-budget MB`; `wait` and `status`
  print "restored from frame s (x ms)" or "replayed from frame 0 (restore refused: reason)"; `states [RECORD]` lists
  what is held; `verify [RECORD]` forces the re-check of 10. One-shot `sim` needs nothing.
- **GUI**: Settings, Simulation (`gui/windows/settings.cpp`, beside "Engine processes"): a Savestates switch (marked
  experimental until the gate passes), interval in seconds, budget in MB. The toolbar's run status (`run_status` in
  `gui/shell.cpp`, fed by `App::status`) gains "states 42 · 31 MB". A refused restore: one line in the run status
  ("replayed from frame 0: restore refused, an object destroyed after the state") and the log; a savestate fault: a
  warning that stays until dismissed, and savestates off for that record.

## 13. Gates

All run by `engine/tools/gate_savestate.py` (new) against the 37 references (`BTS_REFERENCE_DIR`), one engine process
per record, 6-8 jobs, TMP and TEMP in the run folder.

1. **G0 regression.** With savestates off, and with captures on (every 2 s, no restore), and with the witness on,
   `trace.bin`, `events.bin`, `level.bin` and `done.json`'s run fields byte-equal to the gated engines' on 37/37, in
   all three flavours (x86p2002 with savestates off only). Proves capture and witness are read only and the `rand`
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
   process to separate a state fault from a chained one.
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
   refused); x86p2002 answering REFUSED to a RESTORE and its next RUN proceeding as before.
6. **G4 edited continuations.** Per record 3 seeded edits (a key run changed for 50 frames at a seeded frame k): the
   engine plays the original, restores the newest state at or before k and plays the edited input (`--ss-edit`); the
   result must equal a batch run of the edited record from 0, byte for byte. This is the product's case, which rule
   8.5's same-input continuation does not cover. Plus per record the stale-state case of 7: play to the end, restore
   an early state, edit a frame ahead of the playhead while playing, play past it, restore a state between the edit
   and the old end (the rules must have dropped the stale ones, so the newest valid state at or before it is used),
   play to the end, and compare with a run of the edited record from 0. Run in batch with a scripted sequence and in
   G3's IPC session.
7. **G5 negative controls.** `--ss-omit tt_time` must fail on SR01 (the spike: points 970 vs 969 at the first frame
   after a 5000:5200 restore); `--ss-omit entities` (E without 23b) must fail G1, G2 or G2b; `--ss-corrupt` (one ulp
   on the ball core, stored into the state, so the verify passes) must fail G1; `--ss-omit cameras` (or `meshes`)
   with the witness must be named by the witness, a control only the state comparison and the witness can see. A gate
   that passes any of them is broken.
8. **G6 render.** The render flavour passes G0-G2b; then its pictures: for 6 records, frames drawn after a restore
   equal the straight run's pictures of the same frames byte for byte (batch `--view-frames`).
9. **Product checks** (10): the [s, v) comparison with events, the verify, the DONE hash, the sampled re-check from 0.

Paths no reference reaches (an **assumption** from their names: all 37 are finished runs): game over and the last life,
a restart from the pause menu (Delete Dynamic Objects, Remove Attribute, Object Delete in Event_handler), the tutorial,
level exit, joint images (the spike set none). A restore across one of them is not proven by the gate; G1's per-state
report names what each window contained.

## 14. Steps

No package and no gated engine build between S1 and S3: S1 and S2 commits change the tree's engine id without a gate.
S1 is built (section "Built"); its gate also ran on SR11_2_00_382_132.

| Step | Deliverable | Files owned | Gate | Needs |
|---|---|---|---|---|
| S1 | Engine-side round trip in batch mode: the inventory of section 4, the census and allocator, patch 0009, the `rand` redirect, the batch options, the witness; the parameter-type census; the size of a complete state | `engine/host/studio_savestate.*`, `studio_ck_state.*`, `studio_rand.*`, `studio_host.cpp/.h` (batch only), `engine/patches/common/0009-*.diff`, `engine/tools/gate_savestate.py` | the patch-order check of 8.1; G0 on 37 (x64soft); G1 + G2 + G2b + G5 on SR01_1_14_457_264, SR09_1_29_321_264, HS01_4736_1_32_258, HS12_9670_4_24_849 (every state); the generator test x86 and x64 | a non-gated `--out` under `runtime/` |
| S2 | Full gate: G1, G2, G2b, G4, G5 on 37/37; fixes found there; the render picture handlers and G6 in a non-gated render build | as S1, `engine/host/render/*` | G0-G2b, G4-G6 | S1 |
| S3a | Engine-side protocol: `proto/bts_savestate.h` (or `engine/host/`, question 1), the host's IPC messages and counters, `studio_view.cpp`'s restore hook, `drive_host.py`, the `host_files` line of `build_engine.py`, `proto/README.md` section; then ONE rebuild of x64soft, x86p2002 and render into fresh folders and the full re-gate: `gate_host.py`, `gate_reference.py`, the checks of `docs/engine.md` 11.4, G0-G6 | `proto/bts_savestate.h`, `proto/README.md` (one section), `engine/host/studio_host.cpp` (IPC), `engine/host/render/studio_view.cpp`, `engine/tools/drive_host.py`, `engine/build/build_engine.py` (one line) | all | S2 |
| S3b | Core-side test support: the fake engine's restore model, `tests/c_header.c` | `tests/fake_engine/main.cpp`, `tests/c_header.c` | offline tests | S3a's header frozen; after the retail job's S2 (it gives the fake engine a retail mode) |
| S4 | Core: home engines, restore, fallback, checks, pool, API, settings | `core/src/engine.*`, `core/src/session.*`, `core/src/api.cpp`, `core/include/btstudio/btstudio.h`, `core/src/settings.*`, `tests/test_session.cpp` | offline tests against the fake engine (edit at k with a state, without one, REFUSED, LOST, a timeout, death while idle, capacity exceeded, debounced edits, user cancel keeps the home); a CLI script on 8 records: edits at seeded frames, results equal to replays from 0 | S3b; after the retail job's S2 (same core files) |
| S5 | CLI and GUI surface | `cli/commands.cpp`, `cli/main.cpp`, `tests/test_cli.cpp`, `docs/cli.md` (with S7); `gui/app.cpp`, `gui/shell.cpp`, `gui/windows/settings.cpp` | `tests/test_cli.cpp`; GUI screenshot runs | S4; CLI after the retail job's `cli/commands.cpp` steps in flight; GUI after the GUI repair |
| S6 | Game View seek back | `core/src/view.*`, `tests/test_view.cpp` | the view checks of `docs/engine.md` 11.4 plus seeks back measured and checked against the straight pictures | S3a, S4 |
| S7 | Docs and the default switch | `docs/savestates.md` (this), `docs/design.md` 8.5, 10.3, 10.4, 19; `docs/engine.md` (new section), `docs/core.md`, `docs/cli.md`, `docs/gui.md` | the full gate's results recorded; the default flips in its own commit | S1-S6 |

Parallel work: S1 splits into the CK half (`studio_ck_state.*`, patch 0009's friend hunks and accessor hunks), the
physics and host half (`studio_savestate.*`, `studio_rand.*`, the CMake hunk) and the gate script, joined in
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

1. **Protocol.** Recommendation: a new header `proto/bts_savestate.h` with its own version, a HELLO capability bit,
   `BTS_PROTO_VERSION` unchanged, so the retail mod and its gate are untouched (its build id hashes `bts_proto.h`); it
   needs one line in `engine/build/build_engine.py`, a file outside the set this work was told it may change. Default
   without an answer: the same header at `engine/host/bts_savestate.h` (copied and hashed by the existing glob, no
   script edit; the core includes it in place). Alternatives: (a) the same messages added to `bts_proto.h` without a version bump: no build-script
   change, but the mod's build id moves at its next build and the file's own rule ("changes whenever any layout or
   meaning here changes") is bent; (b) protocol 4: the mod rebuilt, reinstalled in the retail copies, `docs/retail.md`
   and `docs/retail-design.md` edited, the retail gate re-run, and S3a ordered after the retail gate (its S4).
2. **`rand()` on Linux and macOS.** The redirect reproduces MSVC's generator everywhere, which changes the decoration
   randomness of the non-Windows engines (the ball does not use it, `docs/engine.md` 2.1). Recommendation and default:
   the same generator on every platform.
3. **Budgets and interval.** Defaults: 2 s, 1 GB of states per session (about 93 MB per engine at pool 8 with 2 idle homes), 2 idle home
   engines. Recommendation: keep, and revisit after S1's size measurement.
4. **Eviction.** Even spacing (default) or keep the states near the last edits denser. Recommendation: even spacing.
5. **Strictness of the gate.** Are G2 and G2b required to switch savestates on, or only rule 8.5 (G1)? Recommendation
   and default: required, with an exclusion list that starts empty.
6. **Render pictures.** Savestates for the Game View only after G6 (pictures byte-equal after a restore), or earlier
   with pictures after a restore labelled. Recommendation and default: after G6.
7. **The background re-check.** Every restored COMPLETE version while idle (default), or on demand only.
8. **Platforms.** Turn savestates on per platform only after that platform's own G1 run. Recommendation and default:
   yes; Windows first.
9. **Refusals the gate finds.** When G1 shows a class of object destroyed inside windows other than array cells and
   the shadow material, handle it (for example a chunk kept at destruction time) or accept the refusal and its replay
   from 0. Recommendation: decide on G1's counts.
10. **One rebuild with the menu-exit engine change.** Another job's common patch 0008 already moves every engine build
    id. Rebuild and re-gate once for both (S3a waits for it, or it waits for S3a), or twice? Recommendation: once, with
    S3a following the menu-exit change's commit; default: twice (no step waits for another job's gate).

## 16. Risks

- State outside the inventory: G2b and the re-check from 0 are the defence; the spike's 91-line residue shows such
  state exists, and paths no reference reaches (13) are not covered.
- The A = 50 crash is not located; the first-state rule avoids it without explaining it.
- The handle-block reset (item 5) is a measured fix; a block whose reset callback does more than free its handle could
  break a restore it is not measured on.
- Strict `set_savestate`, the final raw write E, the graph delayed-link lists, the allocator, groups, input edges,
  sound minions and `rand` are restored in every gate run, but only on the five records of S1's gate; the other 32
  references are S2's.
- `CKSaveObjectState` as a witness was neither read only nor reproducible as first built (3, point 2); both are now
  checked at every kept capture. It still leaves out behaviours and the address locals of handled blocks.
- Refusals by object churn fall back to a replay from 0; frequent ones would make savestates slow, not wrong.
- A stored state ahead of the playhead going stale after an edit ahead of it: closed by `stale_from` and `drop_after` (7), which live in the core; a core bug there restores old input silently past the verify, so G4's stale-state case and the re-check from 0 guard it.
- A complete state is 1.5-2.4 MB on the gate's records, and HS12 holds 312 MB of states at 2 s, over the 256 MB
  per-engine default: the budgets thin states to a coarser spacing than 2 s on long records (section "Built").
- Memory: about 90-120 MB per kept idle home engine before states, plus the session's state budget.
- Capture costs about 7 % of a straight run's speed on HS12 at one state per 2 s (section "Built"), more under load.
- A restore forward (a later state into the world of an earlier frame) is refused when the later state holds an
  object the world has not made yet (a life-ball HUD copy, a material), since only data-array cells and shadow
  materials are made again; the core falls back to a replay.
- Patch 0009 touches many CK headers and block sources; a BallanceMMO bump must carry it, and it must keep applying
  under `render/0001` and `x86p2002/0001`.
- S3a changes every engine build id; S3b-S7 collide with the retail and GUI work in flight (14).
- The full gate takes about 25-30 minutes per flavour (estimated) and must be rerun on every engine rebuild.

## Built

Step S1, the engine side in batch mode, is built: the inventory of section 4 with the corrections above, the census
and allocator, patch 0009, the `rand` redirect, the batch options of 8.4, the witness, and
`engine/tools/gate_savestate.py`. Nothing the core or the user can reach uses it yet; the protocol (9) and everything
after it are later steps. The gated engines stay those of `docs/engine.md` 5.1; the tree's engine ids from this
commit on are not gated builds (14).

**Builds.** From the tree of this commit (2026-12-08, fresh builds, 8 jobs): `bts-x64soft-ba5ba279-543f47e7`,
`bts-x86p2002-ba5ba279-17c0c716`, `bts-render-ba5ba279-c5fdfd4d`; x64soft and render also with GCC in the Linux
build image, with the same ids. The build script's ids for the commit before it are
the gated `bd37c8d6`, `5db8de66`, `0b70c1e8`. Patch order: common 0001-0009 then `x86p2002/0001`, and common
0001-0009 then `render/0001`, apply in a fresh export and build.

**G0, savestates off, every flavour.** `gate_host.py` on the 37 references: GATE R 32/32 and GATE B finish 32/32, SR
32/32, events 32/32 on x64soft, render, x86p2002 with the source physics and x86p2002 with the 2002 DLL, every run
exiting 0. Each of the four is byte-equal to the gated engine's run of the same backend on 37/37: `trace.bin` whole
(the `followers` byte included), `events.bin`, `level.bin`, `trace.txt` and `done.json`'s run fields.

**G0, captures and witness, x64soft, 37/37.** Savestates off, on (a state every 2 s: 27 to 135 states per record,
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
changed, `handle_blocks` in `studio_savestate.cpp`, and heap addresses differ between runs; two identical runs of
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
x86p2002 refuses `--savestates` (exit 2).

**Size.** A state at the end of the record: SR01 1.49 MB, SR09 1.87 MB, SR11 1.93 MB, HS01 1.62 MB, HS12 2.37 MB
(HS12: particles 1.10 MB, parameters 0.27, entities 0.19, behaviours 0.18, allocator 0.17, links 0.09, meshes 0.05,
arrays 0.05, sound 0.04, blob 0.10, physics bookkeeping 0.03). At 2 s: SR01 38 states 56.2 MB, SR09 34 / 63.5 MB,
SR11 63 / 116.3 MB, HS01 48 / 74.9 MB, HS12 135 / 311.9 MB, over the 256 MB per-engine default of 7. The baseline
(the first state's object table and picture records) adds 3.7-4.4 MB once per engine.

**Capture cost** (one engine of this work at a time, other jobs on the machine, two runs each): SR01 8 292-9 927
frames/s with savestates off, 8 484-8 833 with a state every 2 s, capture 5.8-5.9 ms mean, 8.1 ms max; HS12 4 788-4 832
off, 4 449-4 484 on, capture 8.1 ms mean, 12.9 ms max. The trace hashes are equal off and on. Under the gate's load
(6-12 engines) a capture took 8.7-12.5 ms mean.

**Linux, and the fault it found.** The first GCC build restored nothing: the first restore of every gate process
ended in "stack smashing detected". The restore's check asked `CKBehavior::GetInputParameterObject(0)` of every
block holding a handle, and that engine function copies the input's value, whatever its type and size, into a
4-byte local; an input that is a vector or a string wrote past it. The MSVC builds made the same overwrite without
a visible effect. The host now reads the input only when its type is an object's and its size an id's
(`input_object` in `studio_savestate.cpp`); every figure of this section is from the builds after that fix, except
the capture cost and the gate script's own failing cases, which were run on the build before it (the fix changes
one line of the restore's check and the self-test below). On Linux with the fixed build: `gate_host.py` with
savestates off on x64soft and render, GATE R and GATE B 32/32 each, byte-equal on 37/37 to the Linux runs of the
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
cameras outside the first inventory. A state budget (`--savestate-budget 20` on SR01: 14 of 38 states kept, 17 of 17
played restores equal) and `--ss-dump` were run there, and `--ss-omit meshes` was named by the witness at every
restore.

**Not run or not exercised.** Continuations on the other 32 references (S2's full gate); the render flavour
with captures (it keeps states but was run with savestates off only; x86p2002 has none); the edited continuations, the IPC session and
the picture gate; intervals other than 2 s; `--ss-capture-at` outside the gate script's own failing case;
`--savestate-budget`, `--ss-dump` and `--ss-omit meshes` on this base. Not run on this tree either, since no
program changed and the engines' output with savestates off is byte-equal to the gated engines': GATE A against
plain SimTool, GATE X, `scripts/gate_reference.py` through the CLI, and ctest. Built but not triggered by any run: `BtsSkySet` (no restore made a sky go; the born classes were
2dEntity, Material and Parameter Out only) and the refusals for a constant block's bytes, a dependency option, a
mesh's structure, a material's render callback and a data-array column that owns memory (0 refusals for these
reasons). Paths no reference reaches (13) are not covered.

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
