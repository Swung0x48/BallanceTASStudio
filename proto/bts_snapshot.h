/*
 * bts_snapshot.h - snapshots over the engine contract (bts_proto.h). Plain C, little-endian. docs/snapshots.md
 * describes the design and the engine side.
 *
 * A snapshot is the whole world of one engine process between two frames: state s is taken after frame s - 1's trace
 * record and events were published and before input frame s is read, so it depends on input frames [0, s) only.
 * Restoring s puts the engine there; the next frame it plays is s.
 *
 * The engine keeps its snapshots in its memory: they live and die with the process, one engine cannot use another's, and
 * a frame names one. Nothing of a snapshot's content crosses the pipe.
 *
 * This header adds to protocol 3 of bts_proto.h, which it leaves unchanged: HELLO flag bits, messages and their
 * payloads. It is a separate file so that BTS_PROTO_VERSION and bts_proto.h (which the retail
 * mod's build id hashes) do not move. The engine build copies it beside bts_proto.h and hashes it into the engine
 * build id (engine/build/build_engine.py).
 *
 * Versioning: BTS_SNAPSHOT_VERSION changes whenever a layout or meaning here changes. CONFIG carries it;
 * proto/README.md lists the versions.
 *
 * Every struct has a fixed size, checked at compile time in C and in C++ (below). Fields are naturally aligned,
 * padding is explicit, and nothing depends on the compiler's packing.
 */
#ifndef BTS_SNAPSHOT_H
#define BTS_SNAPSHOT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_SNAPSHOT_VERSION 4u

/*
 * A bit of bts_msg_hello.engine_flags: this engine takes the BTS_MSG_SNAP_* messages. The core sends them only to an
 * engine that set it, and only between runs (after LOADED and before the first RUN, or after a DONE and before the
 * next RUN). It takes the first snapshot as soon as the level has started and then one every interval of game time.
 * Bit 4 is an old one's.
 */
#define BTS_ENGINE_SNAPSHOTS_HELD (1u << 5)

enum bts_snap_msg_type {
    /* engine -> core */
    BTS_MSG_SNAP_SAVED = 0x0311,        /* bts_msg_snap_saved: a snapshot was taken, during a run */
    BTS_MSG_SNAP_RESTORED = 0x0312,     /* bts_msg_snap_restored: the answer to every SNAP_RESTORE */
    BTS_MSG_SNAP_USAGE = 0x0313,        /* bts_msg_snap_usage: the answer to SNAP_CONFIG and to SNAP_DROP */
    /* core -> engine, between runs only */
    BTS_MSG_SNAP_CONFIG = 0x0391,       /* bts_msg_snap_config */
    BTS_MSG_SNAP_RESTORE = 0x0392,      /* bts_msg_snap_restore */
    BTS_MSG_SNAP_DROP = 0x0393          /* bts_msg_snap_drop */
};

enum bts_snap_config_flags {
    BTS_SNAP_VERIFY = 1u << 0           /* after every restore take the world again and compare: a difference answers
                                           LOST. It about doubles a restore's time */
};
#define BTS_SNAP_KNOWN_FLAGS 0x1u

/*
 * CONFIG: an engine keeps no snapshots until one asks for them. A later one replaces it: another interval counts from
 * the current game time, a smaller budget drops snapshots at once, interval 0 drops all. One that comes before LOAD
 * holds from the load on and is answered after LOADED. One of another version is ignored with a log line.
 */
typedef struct bts_msg_snap_config {
    uint32_t version;            /* BTS_SNAPSHOT_VERSION */
    uint32_t interval_ms;        /* game time between snapshots; 0: keep none */
    uint64_t budget_bytes;       /* the most this engine's snapshots may take; 0: the engine's own bound, 512 MiB. Over it
                                    the one goes whose neighbors are then the closest together; the first and the
                                    newest stay */
    uint32_t flags;              /* bts_snap_config_flags */
    uint32_t reserved;           /* 0 */
} bts_msg_snap_config;           /* 24 bytes */

typedef struct bts_snap_usage {
    uint64_t total_bytes;        /* all snapshots held */
    uint64_t budget_bytes;       /* the bound in force */
    uint32_t count;              /* snapshots held */
    uint32_t dropped_count;      /* those dropped for the budget since the last message with a usage. Their frames
                                    (int64_t each, in the order they went) follow the message's struct */
} bts_snap_usage;                /* 24 bytes */

typedef struct bts_msg_snap_usage {
    bts_snap_usage usage;
} bts_msg_snap_usage;            /* 24 bytes, then usage.dropped_count x int64_t */

typedef struct bts_msg_snap_saved {
    int64_t frame;               /* s: taken before input frame s is played */
    uint64_t bytes;
    uint32_t save_us;            /* its wall time, microseconds */
    uint32_t reserved;
    bts_snap_usage usage;        /* with this one */
} bts_msg_snap_saved;            /* 48 bytes, then usage.dropped_count x int64_t */

/*
 * RESTORE: go back (or ahead) to the newest snapshot at or before `frame`. Answered by RESTORED, whose outcome is
 * one of bts_restore_outcome:
 *   OK       the engine is at RESTORED's frame s, trace_count = frames_consumed = s, and the event area holds the
 *            events of every frame before s. The next RUN plays from frame s, also after a run that ended with
 *            FINISH or GAMEOVER, and its DONE covers the whole run from frame 0. The render engine sets the view block's
 *            engine_frame to s - 1.
 *   REFUSED  nothing has changed: the engine is where it was and can play on.
 *   LOST     the restore failed after it had begun: the world is undefined. The engine refuses every RUN and every
 *            RESTORE from now on, holds no snapshots, and at BYE exits without tearing the level down.
 */
typedef struct bts_msg_snap_restore {
    int64_t frame;
} bts_msg_snap_restore;          /* 8 bytes */

enum bts_restore_outcome {
    BTS_RESTORE_OK = 0,
    BTS_RESTORE_REFUSED = 1,
    BTS_RESTORE_LOST = 2
};

typedef struct bts_msg_snap_restored {
    uint32_t outcome;            /* bts_restore_outcome */
    uint32_t restore_us;         /* the wall time with the check, microseconds */
    int64_t frame;               /* s on OK, else -1 */
    uint64_t event_bytes;        /* OK: the event area's length at s; else 0 */
    char reason[256];            /* REFUSED or LOST: why, for the user, NUL-terminated; OK: "" */
} bts_msg_snap_restored;         /* 280 bytes */

/*
 * DROP: the input was edited, and input frame first_changed is the first one that differs. Every snapshot of a later
 * frame goes. The snapshot of first_changed itself stays, since it was taken before that frame was played. The engine
 * is not moved: when it has played first_changed, the core sends a RESTORE before the next RUN.
 */
typedef struct bts_msg_snap_drop {
    int64_t first_changed;       /* negative: drops nothing, and asks for the usage */
} bts_msg_snap_drop;             /* 8 bytes */

typedef char bts_snap_config_size_check[sizeof(bts_msg_snap_config) == 24 ? 1 : -1];
typedef char bts_snap_usage_size_check[sizeof(bts_msg_snap_usage) == 24 ? 1 : -1];
typedef char bts_snap_saved_size_check[sizeof(bts_msg_snap_saved) == 48 ? 1 : -1];
typedef char bts_snap_restore_size_check[sizeof(bts_msg_snap_restore) == 8 ? 1 : -1];
typedef char bts_snap_restored_size_check[sizeof(bts_msg_snap_restored) == 280 ? 1 : -1];
typedef char bts_snap_drop_size_check[sizeof(bts_msg_snap_drop) == 8 ? 1 : -1];

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BTS_SNAPSHOT_H */
