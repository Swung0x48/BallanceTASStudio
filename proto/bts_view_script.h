/* Ballance TAS Studio: the Script debugger's look into the render engine's scripts (docs/engine.md 11.8, docs/gui.md
 * "Script debugger").
 *
 * The Script debugger draws the level's Virtools scripts (their behavior graphs) and shows, frame by frame, which
 * building blocks ran, which are active, which inputs and outputs are set, which links fired or wait out a delay, and
 * what the parameters hold. The render engine that draws the Game View's picture answers: it stands at the picture's
 * frame with the whole world. Nothing here runs a block or a parameter operation, makes an object or writes a value:
 * the engine reads flags and parameter buffers only (a parameter operation's output is read as last computed, never
 * computed again), so nothing reaches the trace or a snapshot.
 *
 * The block lies in the view block after the probe block, at BTS_VIEW_SCRIPT_OFFSET. A view block without it (an
 * older core) has no magic there, and an engine that does not read it leaves engine_reads 0: the core then fails
 * every request at once. Its own header, so the build ids of the simulation engines and the mod are not touched.
 *
 * Protocol:
 *  - watches (core): seq odd while it writes watch[]; even again after. A watch is a script's CK object id (the root
 *    behavior of a script; 0: none). The core folds them into the ghost block's serial, so a change draws the target
 *    again (bts_view_ghosts.h).
 *  - states (engine): before it publishes a picture into slot i (inside the slot's odd seq) it writes states[i]: the
 *    activity of every behavior and link of the watched scripts at that picture's frame, and every parameter's value
 *    as text. A posed picture's is empty.
 *  - requests (core): req_kind, req_arg, then req_seq raised. (engine) between two ticks, and while it waits at its
 *    last played frame, it answers: status, answer_kind, answer_frame, answer_bytes and the answer's UTF-8 JSON text
 *    (docs/engine.md 11.8 gives its fields) in answer[], then done = req_seq.
 */
#ifndef BTS_VIEW_SCRIPT_H
#define BTS_VIEW_SCRIPT_H

#include "bts_view_probe.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_VIEW_SCRIPT_MAGIC 0x54504353u /* "SCPT" */
#define BTS_VIEW_SCRIPT_VERSION 2u
#define BTS_VIEW_SCRIPT_WATCHES 16           /* scripts watched at most */
#define BTS_VIEW_SCRIPT_BEHAVIORS 8192       /* behaviors in one picture's state at most */
#define BTS_VIEW_SCRIPT_LINKS 8192           /* links in one picture's state at most */
#define BTS_VIEW_SCRIPT_VALUE_BYTES (512u << 10)  /* one picture's parameter values at most */
#define BTS_VIEW_SCRIPT_ANSWER_BYTES (2u << 20)  /* the largest graph of the 13 levels is 158 kB */
/* The block's offset in the view block: after the probe block, rounded up to 64 bytes. */
#define BTS_VIEW_SCRIPT_OFFSET ((BTS_VIEW_PROBE_OFFSET + sizeof(bts_view_probe_block) + 63u) & ~(size_t)63u)

enum bts_view_script_request_kind {
    BTS_SCRIPT_LIST = 1,    /* arg: an object id: the scripts it owns and those with a block that targets it; 0: every
                               script of the world */
    BTS_SCRIPT_GRAPH = 2    /* arg: a script id: its behaviors, their inputs, outputs and parameters, links and
                               parameter operations (static) */
};

enum bts_view_script_status {
    BTS_SCRIPT_OK = 0,
    BTS_SCRIPT_NOT_FOUND = 2,  /* no such object or script in the engine's world */
    BTS_SCRIPT_TOO_BIG = 3     /* the answer did not fit answer[] */
};

enum bts_view_script_behavior_flags {
    BTS_SCRIPT_ACTIVE = 1u << 0,    /* active (it runs again next frame) */
    BTS_SCRIPT_EXECUTED = 1u << 1   /* it ran during this frame */
};

enum bts_view_script_value_flags {
    BTS_SCRIPT_VALUE_COMPUTED = 1u << 0  /* an operation's output, as last computed (never computed for the reading) */
};

enum bts_view_script_link_flags {
    BTS_SCRIPT_LINK_FIRED = 1u << 0,   /* it carried an activation during this frame */
    BTS_SCRIPT_LINK_WAITING = 1u << 1  /* an activation waits out its delay (delay: the frames left) */
};

typedef struct bts_view_script_behavior {
    uint32_t id;                 /* the behavior's CK object id */
    uint32_t flags;              /* bts_view_script_behavior_flags */
    uint32_t inputs;             /* bit i: input i is active (the first 32) */
    uint32_t outputs;            /* bit i: output i is active (the first 32) */
} bts_view_script_behavior;      /* 16 bytes */

typedef struct bts_view_script_link {
    uint32_t id;                 /* the link's CK object id */
    uint16_t flags;              /* bts_view_script_link_flags */
    int16_t delay;               /* BTS_SCRIPT_LINK_WAITING: the frames left */
} bts_view_script_link;          /* 8 bytes */

/* The watched scripts at a picture's frame: every behavior (the scripts' roots and every behavior in their graphs)
 * and every link of their graphs that fired or waits, in no fixed order (find them by id); and every parameter's
 * value: records of a uint32_t id (the parameter input, output or local's), a uint8_t bts_view_script_value_flags,
 * a uint8_t length and that many bytes of UTF-8 text (cut to 255 at a character's start), packed, little-endian. */
typedef struct bts_view_script_state {
    int64_t frame;               /* the picture's frame */
    uint32_t behavior_count;     /* stored */
    uint32_t link_count;
    uint32_t behavior_total;     /* in the watched scripts (more than stored: they did not fit) */
    uint32_t link_total;
    uint32_t value_bytes;        /* of values[] used */
    uint32_t values_cut;         /* 1: the values did not all fit */
    bts_view_script_behavior behaviors[BTS_VIEW_SCRIPT_BEHAVIORS];
    bts_view_script_link links[BTS_VIEW_SCRIPT_LINKS];
    unsigned char values[BTS_VIEW_SCRIPT_VALUE_BYTES];
} bts_view_script_state;

typedef struct bts_view_script_block {
    uint32_t magic;              /* BTS_VIEW_SCRIPT_MAGIC */
    uint32_t version;            /* BTS_VIEW_SCRIPT_VERSION */
    uint64_t seq;                /* core: odd while it writes watch[] */
    uint32_t watch[BTS_VIEW_SCRIPT_WATCHES];
    uint32_t engine_reads;       /* engine: 1 once it reads this block */
    uint32_t reserved0;
    /* request, core -> engine */
    uint64_t req_seq;
    uint32_t req_kind;           /* bts_view_script_request_kind */
    uint32_t req_arg;
    int64_t reserved1;
    /* answer, engine -> core */
    uint64_t done;               /* the req_seq answered */
    uint32_t status;             /* bts_view_script_status */
    uint32_t answer_kind;
    int64_t answer_frame;        /* the frame the engine stood at */
    uint64_t answer_bytes;       /* of answer[], no terminating NUL */
    bts_view_script_state states[BTS_VIEW_SLOTS];
    char answer[BTS_VIEW_SCRIPT_ANSWER_BYTES];
} bts_view_script_block;

#ifdef __cplusplus
} /* extern "C" */
static_assert(sizeof(bts_view_script_behavior) == 16, "bts_view_script_behavior");
static_assert(sizeof(bts_view_script_link) == 8, "bts_view_script_link");
#endif

#endif
