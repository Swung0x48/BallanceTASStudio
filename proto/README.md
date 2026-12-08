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

It came without a protocol bump: no control message, no LOAD or RUN field and no byte of `bts_shm_header` or the trace
record changed, so the engines that do not draw run exactly as before, and a bump would only make the core refuse
them. A render engine built before the picture mode refuses `--view-shm` at start ("unknown arguments"), and the
core's failure message quotes that line.

## bts_retail.h

`bts_retail.h` is what the retail mod (BTStudioIO, in the retail game's `Player.exe`) adds to `bts_proto.h`: the
environment the core starts `Player.exe` with (`BTS_RETAIL_ENV_*`, `BTS_RETAIL_OPT_*`), the retail-only message range
0x0200..0x02FF and `bts_retail_result` (`BTS_MSG_RETAIL_RESULT`, 128 bytes, sent right before every DONE). The mod
otherwise speaks protocol 3 of `bts_proto.h` unchanged. It is a separate file because the engine build ids hash
`bts_proto.h` and nothing else of this folder (docs/engine.md); a retail change must not rebuild the engines. It is
plain C (`tests/c_header.c` includes it and checks the size in C). docs/retail.md describes its use.

`BTS_RETAIL_VERSION` changes whenever a layout or meaning in this header changes; `bts_retail_result.version`
carries it.

| Retail version | Change |
|---|---|
| 1 | First version. |
