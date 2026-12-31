# Snapshots

A snapshot is the whole state of the game between two frames. After an edit the run continues from the newest snapshot
at or before the edit, and a seek in the Game View goes to the newest one at or before the target; without them both
play the record from frame 0. They are on by default.

The first design and everything that was built on it until 2026-12-30 (snapshots as files in a folder, packed while a
record was closed) are in this file's history.

## Where they live

In the memory of the engine process that took them, and nowhere else. They go with the process. The record the Game View
shows has one engine for the timeline and the pictures (docs/core.md, "One engine"), so one set of them.

Taking one and putting it back is reCK2's job (`CKSnapshotManager`; reCK2's `docs/snapshots.md`). It holds the scripts,
the objects, the physics and, in the render engine, what the pictures depend on. The Studio adds its own state: the next
input frame, the clock, the event cursor, the score, the ball and level marks, the record's run and `rand`.
`engine/host/studio_saves.*` decides when one is taken and which one goes.

- **When.** The first as soon as the level is ready (frame 142 on SR01), then one every 2 s of game time. One that is due
  while objects wait for their deletion is taken on the next frame.
- **Memory.** 512 MiB in each engine by default. Over it, the snapshot goes whose two neighbors are then the closest
  together; on a tie the earlier one. The first and the newest stay, so the rest spread over the whole record.
- **Which input.** The snapshot of frame `s` was taken before frame `s` was played and depends on the input frames
  `[0, s)`. An edit whose first changed frame is `k` drops the snapshots after `k` and keeps the one of `k`.
- **A restore** is checked before anything changes, and verified afterwards by taking the state again and comparing.
  *Refused*: the engine is where it was. *Lost*: it failed later, and the engine is of no more use.

The 2002 physics and the original game keep none: there every edit and every seek back plays from frame 0.

The messages are in `proto/bts_snapshot.h` (`BTS_MSG_SNAP_*`) and explained in `proto/README.md`.

## The rule for edits

An engine never holds a snapshot that has consumed an input frame the record no longer has.

- `Engine::input_changed(k)` forgets the frames after `k` at once and sends SNAP_DROP `k`, after the open run if there is
  one. Every edit of a record calls it on each engine that holds snapshots of the record.
- An edit ahead of a running engine is written into its input without stopping it, but only when the engine holds no
  snapshot after `k`. It can hold one when the run went back to an earlier frame and has not come to `k` again. Then the
  run is canceled, the snapshots are dropped, and the engine restores and plays on.
- A change of the level, the ball order, the map or an accuracy switch starts another engine.

## The session

- **Home engines.** The engine that played a record stays its home after the run, with the level loaded and its
  snapshots. `snapshot_homes` (default 2) idle ones are kept; past that the one not used for the longest goes, and its
  snapshots with it.
- **A run** starts on the home engine at its newest snapshot at or before the trace's valid frames
  (`BTS_NOTICE_RESTORED`, then `BTS_NOTICE_RUN_STARTED` with that frame). Without one it starts from frame 0, on the
  spare engine if there is one. That is the case for a record's first run, for an edit before the first snapshot, when
  the home engine ended or was let go, and when the record grew past the room the engine has for its input.
- **An edit behind the playhead** cancels the run. Nothing of it is merged, and its engine stays home.
- **Refused, lost or no answer** (`BTS_NOTICE_RESTORE_REFUSED`): the engine goes, and the record plays from frame 0 at
  once. After a lost one the record keeps no more snapshots in this session.

## The Game View

When it shares the timeline's engine, the session restores for both (docs/core.md, "One engine"). With an engine of its
own (Compare, a playback while the timeline is incomplete, after a failure):

- A target behind the engine, or more than 600 frames ahead with a snapshot more than 600 frames ahead, restores and
  plays to the target. Only the target is drawn.
- A target before the engine's first snapshot is played by another engine from frame 0. The engine with the snapshots
  is set aside until then and taken back for the next target they serve. One engine at most is set aside, and an edit or
  another record closes it.
- An edit cuts the engine's snapshots as above. The picture is then reached by a restore.
- Any failure plays the target from the load once: the picture comes later, never a wrong one.
- The play after the finish (docs/gui.md) has an engine of its own, which plays the record from frame 0 first and keeps
  no snapshots.

## Checks

A run that continued from a snapshot is checked, and a difference turns the record's snapshots off for the session
(`BTS_NOTICE_DETERMINISM` with code 1), makes the trace stale from the frame found and plays the record from frame 0:

1. the frames between the snapshot and the edit, field by field against the trace, and their events;
2. the engine's own comparison after the restore;
3. the TraceHash of the whole run against the trace;
4. once the engines are idle, also for a trace that a render engine made from frame 0: the record played from frame 0 on a fresh engine without snapshots, compared on every
   frame, every event and the end. `bts_session_verify` asks for it at once; it gives way to any run.

The Game View's pictures come from runs that are compared with the trace on every frame. After a difference it restores nothing more for the record.

## Settings

| Setting | Meaning |
|---|---|
| `snapshots` | seconds of game time between two, or `off`; default 2 |
| `snapshot_memory_mb` | the most they take in each engine, in MB; default 512 |
| `snapshot_homes` | idle engines kept with their snapshots; default 2 |

A session and a view read them when they open. The budget counts the bytes of the snapshots; the process grows by more
than that. HS12 (65 243 frames) has 136 snapshots of 245 MB, and its timeline engine takes 463 MB of private memory,
against some 70 MB without snapshots.

**Old files.** TAS Studio 1.12 and earlier kept snapshots as files in `snapshots` beside the settings, or in the folder
of the setting `snapshot_dir`. Nothing reads them any more. `bts_old_snapshots_size` and `bts_old_snapshots_clear` find
them by their names and touch no other file; the dialog after an upgrade and the Settings window offer to delete them.
The old size (`snapshot_budget_mb`) is not carried over.

## Gates

- `tests/test_snapshot.cpp` and `tests/test_view.cpp`: the paths above against the fake engine.
- `scripts/gate_edits.py` (docs/cli.md): seeded edits through the CLI on real engines, each compared with a run from
  frame 0.
- `engine/tools/gate_snapshot.py`: one engine in batch mode restores every snapshot in a shuffled order and plays on; every
  record, event and picture must equal the straight run's. A picture after a restore is taken after a draw from another
  place, so that one that depends on earlier draws fails. With `--witness`, a second look at the world that does not use
  the service (each object's own `Save`, matrices, order lists, bodies) is compared as well. `--ss-edit*` does the same
  with edits. The options are listed in `engine/host/studio_host.h`; `--host-args` gives options to every run, and batch
  runs need `--interpret` or a script library.
- `engine/tools/drive_host.py`: the messages, and with `--view` the picture after a restore.
