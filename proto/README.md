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

The trace record, the events and the level blob did not change in version 2.

The view block (`bts_view_header` and `bts_view_slot`: the render engine's pictures for the Game View,
docs/engine.md 11) is versioned on its own, by `BTS_VIEW_MAGIC` and `BTS_VIEW_VERSION` in its header, which the engine
checks when it maps the block named by `--view-shm`.

| View version | Change |
|---|---|
| 1 | First version, added in protocol 3. |

It came without a protocol bump: no control message, no LOAD or RUN field and no byte of `bts_shm_header` or the trace
record changed, so the engines that do not draw run exactly as before, and a bump would only make the core refuse
them. A render engine built before the picture mode refuses `--view-shm` at start ("unknown arguments"), and the
core's failure message quotes that line.
