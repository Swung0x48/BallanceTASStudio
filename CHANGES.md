# BallanceTASStudio for reCK2

`reck2` lets Studio replay recordings and check restored frames with reCK2. We compared it with our main line, Swung0x48/BallanceTASStudio `main` at [`5d8328fa9543`](https://github.com/Swung0x48/BallanceTASStudio/commit/5d8328fa95438762bb7c2608b4941cfeb9bc5c07) on 2026-12-30. The player needs downstream libraries. The general cleanup could go back to `main`, but we have kept it here while reCK2 is unfinished.

## Integration

| Change | Use and effect on game results |
| --- | --- |
| Engine build | `third_party/reCK2` replaces the BallanceMMO submodule. Its `sdk/inputs.txt` is the only list of versions, and `engine/build/fetch_sources.py` gets the sources. The x64 engines run scripts with reCK2. The 2002 engine keeps CK2's classes. The pinned CK2 gives the numbers of an array's freed parameters back, as the original CK2.dll does, and later objects get other numbers. Three recordings that are not judged against the original game play differently from that point: HS09, HS13 and SR08. SR08 ended where the original game ends before this change and no longer does. The other 34 keep the ball's path, the events and the finish; in 19 of them the order of names or the last digits of contact data differ. |
| Snapshot comparison | The gate's `--witness` compares worlds without the snapshot service, by the objects' own `Save`. The digest of the exported level is cached until the next export. `--whole` has each restore compared with a complete copy of the world, and a write without a mark refused. No effect on results. |
| Script adapter | BallanceMMO selects the behavior adapter with `CK_ENABLE_SCRIPT_ADAPTER`, off by default. With `RECK2_HOST_API_AVAILABLE`, Studio can export scripts for compilation, load libraries, wait for missing code or fall back to interpretation. These paths should agree on game results. |
| Memory of a world | physics_RT keeps all memory of a world in one region. The view lists the hull pieces of a body outside it, so looking on changes nothing a snapshot keeps. |
| Engine patches | The accuracy switches (0006) are a patch of this repository and apply to the commits that reCK2 pins. Their defaults leave results unchanged. Snapshots need no patch here. |
| Batch playback | Studio shares BallanceMMO's load edits. `--needs` selects graphics, sound, camera updates and random draws. Reduced runs aim to preserve ball motion, events and the finish. Omitted outputs can differ from the original game. |
| Load time | Studio applies BallanceMMO's own session patches, passes restored contacts their owner, disables lookup timing outside profiling and enables the convex cache. Optional stores reuse unpacked files and collision hulls. Valid entries should produce the same world. The player uses physics_RT's bounded read for old Physicalize data in place of a local patch. |
| View presentation | Each frame either draws or uses the shared public CK2 update. The render build uses the upstream OpenGL driver and public readback and viewpoint methods. When the script backend exposes only pending links the debugger cannot mark fired links. |
| Score ball facing | Studio defaults to turning score balls toward the camera each frame. The switch belongs to each record and its trace and snapshots. The 2002 backend and retail game do not use it. Batch simulation and replay default to skipping this work. |
| Snapshots | The x64 engines keep snapshots in memory with reCK2's service, which saves scripts, objects, physics and the picture. Studio adds its input position, events, score and random state, decides when one is taken and keeps them within a memory budget. A refused jump changes nothing and gives the reason. Checks compare resumed play with uninterrupted play. The timeline and the Game View jump to them by frame; nothing is written to disk, so a record opened again plays once from its start. Studio's own capture and restore are gone. |
| One engine | The record in the Game View is simulated by the render engine that draws it, so it has one engine and one set of snapshots instead of two. A second one runs only while a playback is ahead of an unfinished timeline. The first timeline of a record comes later than from the headless engine. Traces do not change: a headless engine plays each of them again once the engines are idle. |
| TT Simple Shadow | Script snapshots save the local buffer. Studio recreates a missing shadow material at its saved ID so restored floors can refer to it. |
| TT Extra | Restore the balls through the script parameters. This preserves their previous positions during flight without rebuilding a list. |
| Diagnostics | The CK2 reference takes the client, timeline and replay sets of `--needs` and writes states for comparison (`--export-states`, reCK2's `hosts/states`). Timings, behavior counts, activity logs, object dumps and kernel checks help locate replay differences. They should leave game results unchanged. |
| Several worlds | The simulation tool can play several movies at once, each on a thread of its own, and compares them with runs alone. The comparison leaves out what holds only for the process: free memory and the lifetimes of TT Extra's small balls. Studio itself does not use this yet. |

## General cleanup

- A paired run alternates worlds on one thread, keeping random draws and x87 precision separate so each plays as it would alone.
- Batch runs can skip unused frame data and exit after writing output. Android reports unsupported shared memory. Neither changes game rules.
- Studio no longer reads the snapshot files of older versions. The dialog after an upgrade shows their size and offers to delete them, and so does Settings. Projects and logs are not affected.
