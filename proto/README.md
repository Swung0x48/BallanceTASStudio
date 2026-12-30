# proto

`bts_proto.h` is the contract between the core (libbtstudio) and an engine process: the control messages, the shared
block, the trace record, the events and the level blob. It is plain C, little-endian, with fixed struct sizes checked
by static asserts. The engine host (docs/engine.md) and the core (docs/core.md) both compile this one file.

## Versions

`BTS_PROTO_VERSION` changes whenever a layout or the meaning of a field changes. HELLO and the shared block's header
carry it; the core refuses an engine with another version, and the engine refuses a block of another version.

| Version | Change |
|---|---|
| 1 | First version. |
| 2 | The accuracy switches (docs/engine.md 10): `bts_msg_load` gains `screen_modes` (the display-mode row count, 1..1024, negative for the engine's default of 18) and a reserved word, 160 to 168 bytes; `bts_load_flags` gains `BTS_LOAD_EXTRA_X87` and `BTS_LOAD_DEFAULT_MAT`, and `BTS_LOAD_KNOWN_FLAGS`: the engine refuses a LOAD with any other bit, or with `screen_modes` 0 or above 1024. `BTS_TRACE_RECORD_VERSION` (1) names `bts_trace_record`'s layout, and the batch `trace.bin` header carries it instead of the protocol version, so trace files stay byte-equal across protocol versions that leave the record alone. |
| 3 | Meanings only, no layout change. `cancel_run_id` holds the run id + 1 (0: none), so run id 0 is a valid run. `camera_dir` is the unit vector from the in-game camera to its target (before: the camera's z axis, which only drawing turns). `BTS_EV_EXTRA_POINT`'s `a` is the points added since the last such event (before: the change of the event frame alone, usually 0). LEVEL comes during the first RUN and `bts_msg_loaded.level_bytes` is 0; a short LOAD or RUN gets an error answer; the engine's log lines reach the core as `BTS_MSG_LOG`; the core checks HELLO's `physics_sha256` for a 2002 engine. The level blob gains the finish platform's meshes (`PE_Balloon_Platform`, `PE_Balloon_Platte*`) as floors; its version stays 1. |
| 4 | `bts_trace_record` version 2, 392 to 440 bytes: the forces block at the end (`push_keys`, `push_other`, `inv_mass`, `damp_scale`, `gravity`, `psi_dt`; docs/engine.md 2.2) and the flag `BTS_TF_FORCES`, which the 2002 engine and the mod leave clear. The level blob gains the mesh class `BTS_MESH_BALL`: the three player balls' meshes, last, in their own space (its version stays 1). The view block is version 2 (its `pose_record` is the longer record). |
| 5 | `bts_trace_record` version 3, 440 to 696 bytes: `pieces[4]` (`bts_trace_piece`, 64 bytes each) at the end: per stored contact the collision piece its partner touches (an id, the touched feature: point, edge or triangle with its point indices, and the partner object's world matrix at the PSI); id 0 where there is none (a ball partner, the 2002 engine, the mod). New message `BTS_MSG_PIECE` (`bts_msg_piece` + points + triangles): a piece, the first time an engine process meets it; its id is FNV-1a 64 of the bytes after the id. The view block is version 3. |

`bts_view_update.h` extends LOAD for the source physics engine only.
Bit 6 requests the per-step camera and score-ball update. Older players
reject the unknown bit on LOAD. An absent bit retains the old simulation.
This is additive to protocol 5, with no layout change or different meaning
of existing flags. The core never sends this bit to a 2002 or retail player.

The trace record, the events and the level blob did not change in version 2.

`bts_trace_record.followers` (the small score balls in flight after the frame, docs/engine.md 3.2) took the byte
that was `reserved0`, without a protocol bump and with `BTS_TRACE_RECORD_VERSION` still 1: no offset, size or other
meaning changed, every engine before it wrote 0 there, and a bump would only make the core refuse the engines that
are otherwise the same. A record from such an engine, or from the retail mod while it does not fill the byte, reads
as "no small ball in flight": a reader cannot tell that 0 from a count.

The view block (`bts_view_header` and `bts_view_slot`: the render engine's pictures for the Game View,
docs/engine.md 11) is versioned on its own, by `BTS_VIEW_MAGIC` and `BTS_VIEW_VERSION` in its header, which the engine
checks when it maps the block named by `--view-shm`.

| View version | Change |
|---|---|
| 1 | First version, added in protocol 3. |
| 2 | Protocol 4: `pose_record` is the 440-byte record, the header 840 to 888 bytes. |
| 3 | Protocol 5: `pose_record` is the 696-byte record, the header 888 to 1 144 bytes. |

It came without a protocol bump: no control message, no LOAD or RUN field and no byte of `bts_shm_header` or the trace
record changed, so the engines that do not draw run exactly as before, and a bump would only make the core refuse
them. A render engine built before the picture mode refuses `--view-shm` at start ("unknown arguments"), and the
core's failure message quotes that line.

## bts_retail.h

`bts_retail.h` is what the retail mod (BTStudioIO, in the retail game's `Player.exe`) adds to `bts_proto.h`: the
environment the core starts `Player.exe` with (`BTS_RETAIL_ENV_*`, `BTS_RETAIL_OPT_*`), the retail-only message range
0x0200..0x02FF and `bts_retail_result` (`BTS_MSG_RETAIL_RESULT`, 128 bytes, sent right before every DONE). The mod
otherwise speaks protocol 3 of `bts_proto.h` unchanged. It is a separate file because the engine build ids hash
`bts_proto.h` and `bts_snapshot.h`, not this file (docs/engine.md); a retail change must not rebuild the engines. It is
plain C (`tests/c_header.c` includes it and checks the size in C). docs/retail.md describes its use.

`BTS_RETAIL_VERSION` changes whenever a layout or meaning in this header changes; `bts_retail_result.version`
carries it.

| Retail version | Change |
|---|---|
| 1 | First version. |

## bts_snapshot.h

`bts_snapshot.h` adds snapshots to protocol 3 without changing `bts_proto.h` or `BTS_PROTO_VERSION`: the HELLO
flag `BTS_ENGINE_SNAPSHOTS` (bit 4 of `engine_flags`), the message range 0x0300..0x03FF and four messages. A
snapshot is a file in a store folder: `BTS_MSG_SNAPSHOT_CONFIG` (0x0381, `bts_msg_snapshot_config`, 1072 bytes)
names the folder, the interval, a tag for the engine's file names and the verify after a restore; an engine takes no
state before it. The engine sends `BTS_MSG_SAVED` (0x0301, `bts_msg_saved`, 88 bytes: the frame, the bytes written
and the file's name) whenever it has written a state, also during a run, and `BTS_MSG_RESTORED` (0x0302,
`bts_msg_restored`, 288 bytes) in answer to every `BTS_MSG_RESTORE` (0x0382, `bts_msg_restore`, 80 bytes: the frame
and the name of the file to read, under whatever name the core has given it since). The core sends CONFIG and
RESTORE only to an engine that set the flag, and only between runs. A restore answers OK (the engine is at the
state's frame and the next RUN plays from there), REFUSED (nothing changed) or LOST (the engine is unusable); the
header states what each leaves behind. The x87-soft engines set the flag; the 2002-physics engine and the retail
mod do not, and the 2002-physics engine answers a RESTORE with REFUSED and changes nothing.

Any engine process of the same build restores a file, whichever engine wrote it and wherever the restoring engine
is in the record; one that has just loaded plays the level's first frames itself first. Which files fit a record
is the core's to know (docs/snapshots.md, "The store"); nothing of a snapshot's content crosses the pipe. The
engine build copies this header beside `bts_proto.h` and hashes it into the engine build id
(`engine/build/build_engine.py`), so a change here rebuilds the engines but not the retail mod. It is plain C
(`tests/c_header.c` includes it, and the header checks its sizes in C and in C++).

`BTS_SNAPSHOT_VERSION` changes whenever a layout or meaning in this header changes; `bts_msg_snapshot_config.version`
carries it.

| Snapshot version | Change |
|---|---|
| 1 | First version, added in protocol 3 (as `bts_savestate.h`): states in the memory of the engine that took them. |
| 2 | A snapshot is a file in a store folder. CONFIG names the folder and a file tag and has no budget; SAVED names the file and lists no drops; RESTORE names a file and its frame instead of a frame limit and a drop mark; RESTORED has no count of states held. Renamed from savestate: the file, `BTS_SNAPSHOT_VERSION`, `BTS_ENGINE_SNAPSHOTS`, `BTS_MSG_SNAPSHOT_*`, `bts_msg_snapshot_config`. |
| 3 | Snapshots in the engine's memory, beside the messages about files: `BTS_ENGINE_SNAPSHOTS_HELD` and the `BTS_MSG_SNAP_*` messages (0x0311-0x0313, 0x0391-0x0393), by frame, with a memory budget. No layout of version 2 changes. |

**Both kinds side by side.** An engine sets `BTS_ENGINE_SNAPSHOTS_HELD` or `BTS_ENGINE_SNAPSHOTS` in HELLO, never both.
No engine sets `BTS_ENGINE_SNAPSHOTS` any more: it logs and ignores a CONFIG about files and answers RESTORE with "this
engine keeps no snapshots". A core that knows only version 2 therefore plays every record from frame 0. Everything about
files goes from the header when the core uses the messages above.

What a core does with an engine that holds its own snapshots:

1. SNAP_CONFIG once, before or after LOAD: the interval, the memory budget (0: 512 MiB) and whether a restore is
   verified. The answer is SNAP_USAGE, after LOADED at the earliest.
2. During a run SNAP_SAVED comes with every snapshot: its frame and size, all that is held, and the frames that went for
   the budget.
3. The input is changed and frame `k` is the first that differs: SNAP_DROP `k` (answered by SNAP_USAGE). If the engine
   has played frame `k`, SNAP_RESTORE `k` and then RUN. The snapshot of frame `k` itself is still right.
4. SNAP_RESTORE `f` goes to the newest snapshot at or before `f`. After REFUSED the engine is where it was and can play
   on. After LOST it is of no more use, and a new one plays from frame 0.

## bts_view_ghosts.h

`bts_view_ghosts.h` adds ghost balls to the Game View's view block (`bts_view_header`, `BTS_VIEW_VERSION` 1) without
changing `bts_proto.h`: the Compare workspace draws the reference's run and every compared record's ball as a
ghost, the player ball's mesh, translucent, lit in the record's route colour with its own texture faintly over it
(docs/gui.md, "Compare workspace"). The core puts `bts_view_ghost_block` right after the view header, at
`BTS_VIEW_GHOST_OFFSET`, and the picture slots after it; the slot offsets in the header say where they are, so an
engine that does not know the block still finds its slots and draws no ghosts. The core writes up to
`BTS_VIEW_GHOSTS` (8) ghosts under a seqlock with a serial naming them; the engine sets `engine_reads`, draws the
ghosts into each picture from a render callback (no object is made or moved, so a trace and a snapshot are the same
with ghosts and without) and writes the serial it drew with beside each slot. A picture counts as the frame's exact
one only for the ghosts set now; while the engine waits at the target (for input, or between runs) it draws the frame
again when the ghosts change. docs/engine.md 11.5 has the engine's side. The engine build copies this header and
hashes it into the engine build id, like `bts_snapshot.h`. It is plain C (`tests/c_header.c` includes it and checks
the sizes in C).

`BTS_VIEW_GHOST_VERSION` changes whenever a layout or meaning in this header changes.

| Ghost version | Change |
|---|---|
| 1 | First version. |
| 2 | The Game View's own camera: `camera` (GAME, ORBIT, FREE), `yaw`, `pitch`, `distance`, `pos` after the ghosts (the block 528 bytes), hashed into `serial` with the ghosts. |

## bts_view_probe.h

`bts_view_probe.h` lets the Force analysis window analyse a body other than the player ball (docs/gui.md, "Force
analysis"): a pick names the physics body under a pixel of the Game View's exact picture, and the bodies watched are
reported with every exact picture. The core puts `bts_view_probe_block` after the ghost block, at
`BTS_VIEW_PROBE_OFFSET`, and the picture slots after it. Watches (up to `BTS_VIEW_WATCHES`, 4, CK object ids of the
render engine's world) are written under a seqlock and folded into the ghost block's serial, so a change draws the
target again as a change of the ghosts does. The engine writes each watched body's report (`bts_view_body`: its
core's matrix, speed, spin, contacts, the split of its last PSI's acceleration and its joints) into `bodies[slot]` inside the
slot's odd seq, and its collision shape once per object into `shapes` (its own seq). A pick is a request number the
core raises with the picture's frame, its ghost serial and the pixel; the engine answers while it waits at that very
picture (else `BTS_PICK_STALE`). An engine that does not read the block leaves `engine_reads` 0, and the core then
fails every pick at once. Only the render flavour hashes this header into its build id (engine/build/build_engine.py),
so the simulation engines' ids and the mod do not change with it. It is plain C (`tests/c_header.c`).

`BTS_VIEW_PROBE_VERSION` changes whenever a layout or meaning in this header changes.

| Probe version | Change |
|---|---|
| 1 | First version (2026-12-16). |
| 2 | A body's report lists its joints: `bts_view_joint` (hinge, ball joint, slider, fixed, spring; its points, axis, limits, a spring's values), `joint_count`, `joint_total` (2026-12-16). |

## bts_view_script.h

`bts_view_script.h` is the Script debugger's look into the render engine's Virtools scripts (docs/gui.md, "Script
debugger"; docs/engine.md 11.8). The core puts `bts_view_script_block` after the probe block, at
`BTS_VIEW_SCRIPT_OFFSET`, and the picture slots after it. A request (a request number the core raises with its kind
and argument) asks for the scripts of an object or of the world (LIST) or a script's graph (GRAPH); the engine
answers between two ticks and while it waits at its last played frame, as UTF-8 JSON in `answer` (at most
`BTS_VIEW_SCRIPT_ANSWER_BYTES`, 2 MiB; the largest graph of the 13 levels is 158 kB). Watches (up to
`BTS_VIEW_SCRIPT_WATCHES`, 16 script ids) are written under a seqlock and folded into the ghost block's serial, and
the engine writes the watched scripts' activity and values (`bts_view_script_state`: every behavior's flags and its
set inputs and outputs, every link that fired or waits out a delay, every parameter's value as text) into
`states[slot]` inside the slot's odd seq. An engine that
does not read the block leaves `engine_reads` 0, and the core then fails every request at once. Only the render
flavour hashes this header, as `bts_view_probe.h`. It is plain C (`tests/c_header.c`).

`BTS_VIEW_SCRIPT_VERSION` changes whenever a layout or meaning in this header changes.

| Script version | Change |
|---|---|
| 1 | First version (2026-12-16). |
| 2 | The parameters' values come with every picture's state (`value_bytes`, `values_cut`, `values[]`: records of an id, flags, a length and the text); the VALUES request and `BTS_SCRIPT_STALE` go, `req_frame` is reserved (2026-12-16). |
