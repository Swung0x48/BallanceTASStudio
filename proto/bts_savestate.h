/*
 * bts_savestate.h - savestates over the engine contract (bts_proto.h). Plain C, little-endian. docs/savestates.md
 * describes the design and the engine side.
 *
 * A savestate is the whole world of one engine process between two frames: state s is taken after frame s - 1's trace
 * record and events were published and before input frame s is read, so it depends on input frames [0, s) only.
 * Restoring s puts the engine back there; the next frame it plays is s. States live in the memory of the engine
 * process that took them and never travel: they cannot be saved to disk or moved to another process.
 *
 * This header adds a capability on top of protocol 3 of bts_proto.h, which it leaves unchanged: one HELLO flag bit,
 * four messages and their payloads. It is a separate file so that BTS_PROTO_VERSION and bts_proto.h (which the retail
 * mod's build id hashes) do not move. The engine build copies it beside bts_proto.h and hashes it into the engine
 * build id (engine/build/build_engine.py).
 *
 * Versioning: BTS_SAVESTATE_VERSION changes whenever a layout or meaning here changes. CONFIG carries it;
 * proto/README.md lists the versions.
 *
 * Every struct has a fixed size, checked at compile time in C and in C++ (below). Fields are naturally aligned,
 * padding is explicit, and nothing depends on the compiler's packing.
 */
#ifndef BTS_SAVESTATE_H
#define BTS_SAVESTATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_SAVESTATE_VERSION 1u

/* ------------------------------------------------------------------------------------------------------------ */
/* Capability                                                                                                    */
/* ------------------------------------------------------------------------------------------------------------ */

/*
 * A bit of bts_msg_hello.engine_flags, beside bts_engine_flags (bits 0-3). Set by the x87-soft engines (with and
 * without drawing); the 2002-physics engine and the retail mod never set it. The core sends the messages of this
 * header only to an engine that set it, and only between runs: after LOADED and before the first RUN, or after a
 * DONE and before the next RUN. During a run an engine reads only CANCEL and BYE and drops any other message
 * unanswered, so a RESTORE sent during a run is lost; outside a run it logs and ignores a type it does not know.
 */
#define BTS_ENGINE_SAVESTATES (1u << 4)

/* ------------------------------------------------------------------------------------------------------------ */
/* Messages                                                                                                      */
/* ------------------------------------------------------------------------------------------------------------ */

/* Message types 0x0300..0x03FF are savestate messages: outside bts_proto.h's 0x0001..0x01FF and the retail range
 * 0x0200..0x02FF of bts_retail.h. 0x03xx below 0x0380 go from the engine to the core, from 0x0380 on from the core
 * to the engine. */
#define BTS_MSG_SAVESTATE_FIRST 0x0300u
#define BTS_MSG_SAVESTATE_LAST 0x03FFu

enum bts_savestate_msg_type {
    /* engine -> core */
    BTS_MSG_SAVED = 0x0301,             /* bts_msg_saved + dropped_count x int64_t: a state was taken. Also sent
                                           during a run, after the trace record of frame s - 1 was published */
    BTS_MSG_RESTORED = 0x0302,          /* bts_msg_restored: the answer to every RESTORE */

    /* core -> engine, between runs only */
    BTS_MSG_SAVESTATE_CONFIG = 0x0381,  /* bts_msg_savestate_config: no answer */
    BTS_MSG_RESTORE = 0x0382            /* bts_msg_restore: answered by RESTORED */
};

enum bts_savestate_config_flags {
    BTS_SS_VERIFY = 1u << 0             /* after every restore, capture again and compare with the stored state; a
                                           difference answers LOST (the core sets it by default) */
};
#define BTS_SS_KNOWN_FLAGS 0x1u

/*
 * CONFIG: how the engine keeps states. An engine keeps no state until it gets a CONFIG with interval_ms > 0, so a
 * core that never sends one sees the engine exactly as without this header. A later CONFIG replaces the earlier one
 * (from the next run on); interval_ms 0 drops every state held and takes no more. A CONFIG with another version, a
 * reserved field not 0 or a flag outside BTS_SS_KNOWN_FLAGS is ignored as a whole (the engine logs a warning and
 * keeps its previous configuration); there is no answer either way. An engine without the capability logs and ignores
 * it.
 */
typedef struct bts_msg_savestate_config {
    uint32_t version;            /* BTS_SAVESTATE_VERSION */
    uint32_t interval_ms;        /* game time between states: a state at the first frame boundary at which the summed
                                    deltas reach the next multiple of it (none before the level is built); 0 = keep none
                                    and drop all */
    uint64_t budget_bytes;       /* states held by this engine at most; over it the engine drops the state whose removal
                                    leaves the smallest gap between its neighbours (ties: the older one; never the
                                    oldest or the newest) and reports it in the next SAVED; 0 = no limit */
    uint32_t flags;              /* bts_savestate_config_flags */
    uint32_t reserved;           /* 0 */
} bts_msg_savestate_config;      /* 24 bytes */

/*
 * SAVED: the engine took state `frame`. A capture at a frame that already holds a state replaces it. dropped_count
 * int64_t frames follow the struct: the states the budget removed since the last SAVED (states removed by a RESTORE's
 * drop_after or by a CONFIG are not listed). count and total_bytes describe what is held after the capture and the
 * drops.
 */
typedef struct bts_msg_saved {
    int64_t frame;               /* s: the state just taken */
    uint64_t bytes;              /* its size */
    uint64_t total_bytes;        /* all states held, after the drops */
    uint32_t count;              /* states held, after the drops */
    uint32_t capture_us;         /* the capture's wall time, microseconds */
    uint32_t dropped_count;      /* frames that follow */
    uint32_t reserved;
} bts_msg_saved;                 /* 40 bytes, then dropped_count x int64_t */

/*
 * RESTORE: put the engine back to the newest state at or before frame_max. The engine first drops every state after
 * drop_after (none when drop_after is negative), whatever the outcome, and only then chooses the state. Before a
 * RESTORE the core may rewrite any input frame and lower input_count: between DONE and the next RUN the input area
 * belongs to the core (the page seqlock of bts_shm_header still applies). A RESTORE to a state after the engine's
 * current frame (forward) is allowed and may be refused.
 */
typedef struct bts_msg_restore {
    int64_t frame_max;           /* restore the newest state at or before it */
    int64_t drop_after;          /* applied first: drop every state after this frame; negative = drop none */
    uint32_t flags;              /* 0 */
    uint32_t reserved;           /* 0 */
} bts_msg_restore;               /* 24 bytes */

enum bts_restore_outcome {
    /* The engine is at state s = frame. trace_count = frames_consumed = s, and event_bytes in the shared block equals
     * RESTORED's event_bytes (the events of frames before s). The next RUN plays from frame s, also after a run that
     * ended with FINISH or GAMEOVER; its DONE (frames_played, trace_hash, sr_ms, finish_frame) covers the whole run
     * from frame 0. The render engine sets the view block's engine_frame to s - 1, so engine_frame may go down. */
    BTS_RESTORE_OK = 0,
    /* No world state changed. From an engine with the capability (no state at or before frame_max, a state the check
     * cannot prove right, a run that ended with ERROR): the engine is still where its last run stopped, on input the
     * core may since have rewritten, so it refuses every RUN (DONE with BTS_END_ERROR) until a RESTORE answers OK.
     * From an engine without the capability: the reason is "this engine keeps no savestates", nothing is locked, and
     * its next RUN proceeds as if no RESTORE had come. */
    BTS_RESTORE_REFUSED = 1,
    /* The restore failed after it began to change the world, or its verify differed: the world is undefined. The
     * engine refuses every RUN and every RESTORE from now on and touches the world no more: at BYE it exits without
     * tearing the level down. The core retires it, and treats its death like the death of an idle engine. */
    BTS_RESTORE_LOST = 2
};

typedef struct bts_msg_restored {
    uint32_t outcome;            /* bts_restore_outcome */
    uint32_t restore_us;         /* the restore's wall time with its verify, microseconds */
    int64_t frame;               /* s on OK, else -1 */
    uint64_t event_bytes;        /* OK: the event area's length at s; else 0 */
    uint32_t states_held;        /* states held after drop_after (and, on OK, after the restore) */
    uint32_t reserved;
    char reason[256];            /* REFUSED or LOST: why, NUL-terminated; OK: "" */
} bts_msg_restored;              /* 288 bytes */

/* ------------------------------------------------------------------------------------------------------------ */
/* Size checks (C and C++: a negative array size fails to compile)                                               */
/* ------------------------------------------------------------------------------------------------------------ */

typedef char bts_savestate_config_size_check[sizeof(bts_msg_savestate_config) == 24 ? 1 : -1];
typedef char bts_saved_size_check[sizeof(bts_msg_saved) == 40 ? 1 : -1];
typedef char bts_restore_size_check[sizeof(bts_msg_restore) == 24 ? 1 : -1];
typedef char bts_restored_size_check[sizeof(bts_msg_restored) == 288 ? 1 : -1];

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BTS_SAVESTATE_H */
