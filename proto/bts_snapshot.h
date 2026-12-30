/*
 * bts_snapshot.h - snapshots over the engine contract (bts_proto.h). Plain C, little-endian. docs/snapshots.md
 * describes the design and the engine side.
 *
 * A snapshot is the whole world of one engine process between two frames: state s is taken after frame s - 1's trace
 * record and events were published and before input frame s is read, so it depends on input frames [0, s) only.
 * Restoring s puts the engine there; the next frame it plays is s.
 *
 * There are two ways to keep one, each with a HELLO bit and messages of its own: in the engine's memory (first below)
 * and as files (after it).
 *
 * As a file: the engine that takes one writes it into the store folder its CONFIG names and says so with
 * SAVED; the core owns the folder (it names the files, counts them and removes them) and a RESTORE names the file to
 * read. A file can be restored by any engine process of the same build that has loaded the same level with the same
 * options and whose input frames [0, s) are the ones the snapshot was taken on, whether or not it took the snapshot
 * and wherever it is in the record: the core alone knows which files fit a record. Nothing of a snapshot's content
 * crosses the pipe.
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

#define BTS_SNAPSHOT_VERSION 3u

/* ------------------------------------------------------------------------------------------------------------ */
/* Snapshots an engine holds in its memory (version 3)                                                           */
/* ------------------------------------------------------------------------------------------------------------ */

/*
 * A bit of bts_msg_hello.engine_flags: this engine takes the BTS_MSG_SNAP_* messages. The core sends them only to an
 * engine that set it, and only between runs (after LOADED and before the first RUN, or after a DONE and before the
 * next RUN). They have nothing to do with the messages about files further down, which belong to
 * BTS_ENGINE_SNAPSHOTS: no engine sets both bits.
 *
 * The snapshots live and die with the engine process, one engine cannot use another's, and a frame names one. The
 * engine takes the first as soon as the level has started and then one every interval of game time.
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

/* ============================================================================================================ */
/* Everything below is about snapshots in files, unchanged since version 2. No engine offers it any more, and it   */
/* goes when the core has moved to the messages above (bts_restore_outcome stays).                                */
/* ============================================================================================================ */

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
#define BTS_ENGINE_SNAPSHOTS (1u << 4)

/* ------------------------------------------------------------------------------------------------------------ */
/* Messages                                                                                                      */
/* ------------------------------------------------------------------------------------------------------------ */

/* Message types 0x0300..0x03FF are snapshot messages: outside bts_proto.h's 0x0001..0x01FF and the retail range
 * 0x0200..0x02FF of bts_retail.h. 0x03xx below 0x0380 go from the engine to the core, from 0x0380 on from the core
 * to the engine. */
#define BTS_MSG_SNAPSHOT_FIRST 0x0300u
#define BTS_MSG_SNAPSHOT_LAST 0x03FFu

enum bts_snapshot_msg_type {
    /* engine -> core */
    BTS_MSG_SAVED = 0x0301,             /* bts_msg_saved: a state was taken and its file written. Also sent during a
                                           run, after the trace record of frame s - 1 was published */
    BTS_MSG_RESTORED = 0x0302,          /* bts_msg_restored: the answer to every RESTORE */
    /* core -> engine, between runs only */
    BTS_MSG_SNAPSHOT_CONFIG = 0x0381,   /* bts_msg_snapshot_config: no answer */
    BTS_MSG_RESTORE = 0x0382            /* bts_msg_restore: answered by RESTORED */
};

enum bts_snapshot_config_flags {
    BTS_SS_VERIFY = 1u << 0             /* after every restore, capture again and compare with the file's state; a
                                           difference answers LOST (the core sets it by default) */
};
#define BTS_SS_KNOWN_FLAGS 0x1u

#define BTS_SNAPSHOT_STORE_CHARS 1024
#define BTS_SNAPSHOT_NAME_CHARS 64

/*
 * CONFIG: whether and where the engine takes states. An engine takes none until it gets a CONFIG with interval_ms
 * above 0 and a store folder, so a core that never sends one sees the engine exactly as without this header. A later
 * CONFIG replaces the earlier one (from the next run on); interval_ms 0 takes no more. A CONFIG with another version,
 * a reserved field not 0, a flag outside BTS_SS_KNOWN_FLAGS, or a store or tag that is not NUL-terminated is ignored
 * as a whole (the engine logs a warning and keeps its previous configuration); there is no answer either way. An
 * engine without the capability logs and ignores it.
 *
 * The first state of a load is special: the engine takes it at the first frame boundary after the level has started,
 * whatever the interval, and keeps it to itself (no file, no SAVED). Every later state is stored as its difference to
 * that one, so two engines exchange files only if their first states are equal, which they are when they played the
 * same input up to it; a file says which first state it is stored against, and a RESTORE of another one is refused.
 */
typedef struct bts_msg_snapshot_config {
    uint32_t version;            /* BTS_SNAPSHOT_VERSION */
    uint32_t interval_ms;        /* game time between states: a state at the first frame boundary at which the summed
                                    deltas reach the next multiple of it (none before the level has started); 0 = take
                                    none */
    uint32_t flags;              /* bts_snapshot_config_flags */
    uint32_t reserved;           /* 0 */
    char store[BTS_SNAPSHOT_STORE_CHARS];   /* the store folder, UTF-8, NUL-terminated: it exists, and the engine
                                               writes its files there */
    char tag[BTS_SNAPSHOT_NAME_CHARS / 2];  /* how this engine's files begin: it writes <tag>-<n>.snap, n counting
                                               from 1. Letters, digits, '-' and '_'; unique among the engines that
                                               write into the folder at the same time; NUL-terminated */
} bts_msg_snapshot_config;      /* 1072 bytes */

/*
 * SAVED: the engine took state `frame` and wrote it as `file` in the store folder (the whole file is there: it is
 * written under another name and renamed). The file is the core's from here on: the engine never opens it again
 * unless a RESTORE names it, under whatever name the core has given it by then.
 */
typedef struct bts_msg_saved {
    int64_t frame;               /* s: the state just taken */
    uint64_t bytes;              /* the file's size */
    uint32_t capture_us;         /* the capture's wall time with the write, microseconds */
    uint32_t reserved;
    char file[BTS_SNAPSHOT_NAME_CHARS];   /* its name in the store folder, NUL-terminated */
} bts_msg_saved;                 /* 88 bytes */

/*
 * RESTORE: put the engine at the state the file holds. Before a RESTORE the core may rewrite any input frame and
 * lower input_count: between DONE and the next RUN the input area belongs to the core (the page seqlock of
 * bts_shm_header still applies), and frames [0, frame) of it must be the ones the snapshot was taken on.
 *
 * An engine that has not taken its first state yet (it has just loaded, or its runs so far ended before the level
 * started) first plays the input from where it is until it has one, publishing those frames as a run would, and then
 * restores; when the input ends before that, the restore is refused. The state may be before or after the engine's
 * current frame.
 */
typedef struct bts_msg_restore {
    int64_t frame;               /* s: the frame of the state in the file (the file says it too; another is refused) */
    uint32_t flags;              /* 0 */
    uint32_t reserved;           /* 0 */
    char file[BTS_SNAPSHOT_NAME_CHARS];   /* the file's name in the store folder, NUL-terminated */
} bts_msg_restore;               /* 80 bytes */

enum bts_restore_outcome {
    /* The engine is at state s = frame. trace_count = frames_consumed = s, and event_bytes in the shared block equals
     * RESTORED's event_bytes: the event area holds the events of every frame before s, also those of frames this
     * engine never played (they come with the snapshot). Trace records before s are the engine's own only as far as
     * it played them; the core keeps its own. The next RUN plays from frame s, also after a run that ended with
     * FINISH or GAMEOVER; its DONE (frames_played, trace_hash, sr_ms, finish_frame) covers the whole run from frame
     * 0. The render engine sets the view block's engine_frame to s - 1, so engine_frame may go down. */
    BTS_RESTORE_OK = 0,
    /* No world state changed beyond the frames played to reach the first state. From an engine with the capability
     * (a file that cannot be read, of another build or stored against another first state, a state the check cannot
     * prove right, a run that ended with ERROR): the engine is where it stopped, on input the core may since have
     * rewritten, so it refuses every RUN (DONE with BTS_END_ERROR) until a RESTORE answers OK. From an engine without
     * the capability: the reason is "this engine keeps no snapshots", nothing is locked, and its next RUN proceeds as
     * if no RESTORE had come. */
    BTS_RESTORE_REFUSED = 1,
    /* The restore failed after it began to change the world, or its verify differed: the world is undefined. The
     * engine refuses every RUN and every RESTORE from now on and touches the world no more: at BYE it exits without
     * tearing the level down. The core retires it, and treats its death like the death of an idle engine. */
    BTS_RESTORE_LOST = 2
};

typedef struct bts_msg_restored {
    uint32_t outcome;            /* bts_restore_outcome */
    uint32_t restore_us;         /* the restore's wall time with its verify (and the frames played to reach the first
                                    state), microseconds */
    int64_t frame;               /* s on OK, else -1 */
    uint64_t event_bytes;        /* OK: the event area's length at s; else 0 */
    uint64_t reserved;
    char reason[256];            /* REFUSED or LOST: why, NUL-terminated; OK: "" */
} bts_msg_restored;              /* 288 bytes */

/* ------------------------------------------------------------------------------------------------------------ */
/* Size checks (C and C++: a negative array size fails to compile)                                               */
/* ------------------------------------------------------------------------------------------------------------ */

typedef char bts_snapshot_config_size_check[sizeof(bts_msg_snapshot_config) == 1072 ? 1 : -1];
typedef char bts_saved_size_check[sizeof(bts_msg_saved) == 88 ? 1 : -1];
typedef char bts_restore_size_check[sizeof(bts_msg_restore) == 80 ? 1 : -1];
typedef char bts_restored_size_check[sizeof(bts_msg_restored) == 288 ? 1 : -1];

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BTS_SNAPSHOT_H */
