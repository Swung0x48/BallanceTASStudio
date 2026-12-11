/*
 * bts_proto.h - the contract between libbtstudio (the core) and an engine process (bts-engine, later the
 * BTStudioIO retail mod). Plain C, little-endian, shared by every side. docs/design.md sections 8.2 and 9.
 *
 * Two channels per engine:
 *   1. A control stream: a named pipe (Windows) or a Unix socket, carrying framed messages
 *      (bts_msg_header, then `length` payload bytes).
 *   2. One shared-memory block, created by the core before it launches the engine. The engine maps it by the
 *      name given on its command line (--shm NAME). It holds the input frames the engine plays, the per-frame
 *      trace records the engine writes, and the event records the engine writes.
 *
 * Every struct below has a fixed size checked with static asserts. Fields are naturally aligned, padding
 * is explicit, and nothing depends on the compiler's packing.
 *
 * Versioning: BTS_PROTO_VERSION changes whenever any layout or meaning here changes. HELLO carries it, and the core
 * refuses an engine with another version. The view block (below) is versioned on its own by BTS_VIEW_VERSION, which
 * the render engine checks when it maps the block. proto/README.md lists the versions.
 */
#ifndef BTS_PROTO_H
#define BTS_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_PROTO_VERSION 5u

/* ------------------------------------------------------------------------------------------------------------ */
/* Control stream                                                                                               */
/* ------------------------------------------------------------------------------------------------------------ */

typedef struct bts_msg_header {
    uint32_t type;    /* bts_msg_type */
    uint32_t length;  /* payload bytes that follow */
} bts_msg_header;

enum bts_msg_type {
    /* engine -> core */
    BTS_MSG_HELLO = 0x0001,     /* bts_msg_hello: sent once, right after the engine connects */
    BTS_MSG_LOADED = 0x0002,    /* bts_msg_loaded: answer to LOAD */
    BTS_MSG_LEVEL = 0x0003,     /* a level blob (BTS level format, below), with BTS_LOAD_EXPORT_LEVEL: sent during the
                                   first RUN, at the end of the frame that completed the level (about frame 23), before
                                   that frame's trace record is published; never before LOADED */
    BTS_MSG_DONE = 0x0004,      /* bts_msg_done: a run ended (finished, stopped, cancelled or failed) */
    BTS_MSG_LOG = 0x0005,       /* bts_msg_log: one log line (the engine's and the host's lines, warnings included) */
    BTS_MSG_PIECE = 0x0006,     /* bts_msg_piece: a collision piece a stored contact touched, the first time this engine
                                   process meets it (a record may name a piece before its message arrives) */

    /* core -> engine */
    BTS_MSG_LOAD = 0x0101,      /* bts_msg_load: boot the engine and load a level */
    BTS_MSG_RUN = 0x0102,       /* bts_msg_run: play input frames from the shared block */
    BTS_MSG_CANCEL = 0x0103,    /* bts_msg_cancel: stop the run at the next frame boundary */
    BTS_MSG_BYE = 0x0104        /* no payload: exit */
};

enum bts_engine_flags {
    BTS_ENGINE_X87_SOFT = 1u << 0,     /* source physics, x87 arithmetic emulated */
    BTS_ENGINE_PHYS2002 = 1u << 1,     /* the original 2002 physics_RT.dll */
    BTS_ENGINE_RENDER = 1u << 2,       /* a real rasterizer (bgfx); phase 2 */
    BTS_ENGINE_RETAIL = 1u << 3        /* the retail game with the BTStudioIO mod; phase 3 */
};

typedef struct bts_msg_hello {
    uint32_t proto_version;      /* BTS_PROTO_VERSION */
    uint32_t engine_flags;       /* bts_engine_flags */
    uint32_t pointer_bits;       /* 32 or 64 */
    uint32_t reserved;
    char build[128];             /* e.g. "bts-engine x87soft bmmo ba5ba279 patches 1a2b3c4d" (NUL-terminated) */
    char physics_sha256[72];     /* hex sha256 of the 2002 DLL in use, or "" (the core checks it for PHYS2002) */
} bts_msg_hello;

/* The accuracy switches (docs/engine.md 10) are the bits marked "quirk"; each one's default is noted. The engine
 * refuses a LOAD with a bit it does not know. */
enum bts_load_flags {
    BTS_LOAD_LEGACY_EDIT = 1u << 0,      /* quirk: TASSupport legacy mode's Ball_Explosion_* edit (default on) */
    BTS_LOAD_RESET_PRECISION = 1u << 1,  /* quirk: BMMO's per-level x87 precision reset (default off) */
    BTS_LOAD_ORIG_RANDOM = 1u << 2,      /* quirk: the engine's own Random blocks (default off) */
    BTS_LOAD_EXPORT_LEVEL = 1u << 3,     /* send the level blob after LOADED */
    BTS_LOAD_EXTRA_X87 = 1u << 4,        /* quirk: TT Extra in the 2002 TT_Gravity_RT.dll's x87 arithmetic (default on) */
    BTS_LOAD_DEFAULT_MAT = 1u << 5       /* quirk: the render manager's Default Mat is made at load (default on) */
};
#define BTS_LOAD_KNOWN_FLAGS 0x3Fu

/* Every int field: a negative value means "the engine's default" (SimTool --tas defaults). */
typedef struct bts_msg_load {
    int32_t level;               /* 1..13 */
    int32_t boot_ticks;          /* default 400 */
    int32_t offset_ticks;        /* hidden fixed ticks between Load Level and frame 0; default 34 */
    int32_t reset_frame;         /* physics clock reset before this frame; default 1 */
    int32_t movement_check;      /* next_movement_check at the reset; default 4 */
    uint32_t seed;               /* ivp_rand seed at the reset; 0 = default 3560118427 */
    uint32_t load_flags;         /* bts_load_flags */
    uint32_t sr_tail_max;        /* frames after LevelFinish to wait for CounterInactive; 0 = default */
    /* A short LOAD is answered with LOADED ok = 0. An engine loads one level: a second LOAD is refused (ok = 0) and
     * changes nothing. */
    int32_t screen_modes;        /* quirk: rows of the ScreenModes list, 1..1024; default 18, the NULL rasterizer's
                                    modes one row each (docs/engine.md 10); 0 is refused */
    uint32_t reserved;
    char ball_order[128];        /* "ckid" (default, also when empty), "reverse", "perm:<seed>", "table:...", "retail:<seed>" */
} bts_msg_load;

typedef struct bts_msg_loaded {
    uint32_t ok;                 /* 1 = loaded */
    uint32_t level_bytes;        /* 0: the blob is not complete at LOADED; BTS_MSG_LEVEL comes during the first RUN */
    char error[256];
} bts_msg_loaded;

enum bts_run_flags {
    BTS_RUN_STOP_AT_FINISH = 1u << 0,   /* end after LevelFinish and its SR tail */
    BTS_RUN_STOP_AT_GAMEOVER = 1u << 1, /* end at GameOver */
    BTS_RUN_WAIT_FOR_INPUT = 1u << 2    /* at the end of the written input, wait for more instead of ending */
};

/* A short RUN is answered with a DONE (run_id 0, BTS_END_ERROR). Any run id, 0 included, is valid. */
typedef struct bts_msg_run {
    uint32_t run_id;
    uint32_t run_flags;          /* bts_run_flags */
    int64_t end_frame;           /* exclusive; < 0 = until the input or the stop condition ends the run */
} bts_msg_run;

typedef struct bts_msg_cancel {
    uint32_t run_id;
    uint32_t reserved;
} bts_msg_cancel;

enum bts_end_reason {
    BTS_END_INPUT = 0,           /* the input frames ran out */
    BTS_END_FINISH = 1,          /* LevelFinish (+ SR tail) */
    BTS_END_GAMEOVER = 2,
    BTS_END_END_FRAME = 3,       /* reached end_frame */
    BTS_END_CANCELLED = 4,
    BTS_END_ERROR = 5
};

/*
 * The SR tail (as in Ballrain's agent and BallrainIO): after LevelFinish the engine keeps running frames with the
 * last delta and no keys until the SR counter goes inactive (at most sr_tail_max frames, default 32). Tail frames
 * consume no input frame and write no trace record; they only advance the SR timer, so sr_ms includes them.
 * The run with BTS_RUN_STOP_AT_FINISH therefore ends with trace_count == frames_played == finish_frame.
 */
typedef struct bts_msg_done {
    uint32_t run_id;
    int32_t end_reason;          /* bts_end_reason */
    int64_t frames_played;       /* input frames executed (== trace records written; tail frames not included) */
    int64_t finish_frame;        /* event number n = index + 1 of the frame with LevelFinish, or -1 */
    double sr_ms;                /* SR timer (BML+ rule, double sum incl. the tail frames), or -1 */
    /* also: sr_tail_frames is not sent; the SR at LevelFinish is the last trace record's sr_ms */
    uint64_t trace_hash;         /* FNV-1a 64 over (frame index, ball CK matrix) of every trace record */
    char error[256];
} bts_msg_done;

/* BTS_MSG_PIECE: a convex collision piece (an IVP ledge) in its object's own space: point_count points (3 floats
 * each), then triangle_count triangles (3 uint16 point indices each), the points numbered in the order the piece's
 * triangles first name them. id is FNV-1a 64 over everything after the id, so a piece has one id in every process. */
typedef struct bts_msg_piece {
    uint64_t id;
    uint32_t point_count;
    uint32_t triangle_count;
} bts_msg_piece;                 /* 16 bytes + 12 x point_count + 6 x triangle_count */

typedef struct bts_msg_log {
    int32_t level;               /* 0 debug, 1 info, 2 warn, 3 error */
    uint32_t length;             /* text bytes that follow (no NUL) */
} bts_msg_log;

/* ------------------------------------------------------------------------------------------------------------ */
/* Shared memory                                                                                                 */
/* ------------------------------------------------------------------------------------------------------------ */

#define BTS_SHM_MAGIC 0x4D535442u   /* "BTSM" */
#define BTS_INPUT_PAGE_FRAMES 4096u

/* One legacy .tas frame. */
typedef struct bts_input_frame {
    float delta_ms;
    uint32_t keys;               /* bit 0 up, 1 down, 2 left, 3 right, 4 shift, 5 space, 6 q, 7 esc, 8 enter */
} bts_input_frame;

enum bts_key_bits {
    BTS_KEY_UP = 1u << 0, BTS_KEY_DOWN = 1u << 1, BTS_KEY_LEFT = 1u << 2, BTS_KEY_RIGHT = 1u << 3,
    BTS_KEY_SHIFT = 1u << 4, BTS_KEY_SPACE = 1u << 5, BTS_KEY_Q = 1u << 6, BTS_KEY_ESC = 1u << 7,
    BTS_KEY_ENTER = 1u << 8
};

/*
 * Layout: [bts_shm_header][input frames][input page generations][trace records][event bytes].
 * Offsets are from the start of the block and 64-byte aligned. The core fills the header and the input; the
 * engine only reads them and writes the trace, the events and the counters marked "engine".
 *
 * Synchronisation (all counters are 64-bit, accessed with acquire/release atomics):
 *  - input_count (core): frames [0, input_count) are valid. The core raises it after writing the frames.
 *  - page generation (core), one uint32 per BTS_INPUT_PAGE_FRAMES frames: a seqlock. The core makes it odd before
 *    rewriting frames of that page and even again after. The engine reads a frame only when the generation was
 *    even and unchanged across the read.
 *  - frames_consumed (engine): the engine has read the input of frames [0, frames_consumed). An edit at
 *    frame k is "ahead of the playhead" when k >= input_count before the write, or k > frames_consumed both before and
 *    after the write (the engine raises frames_consumed after its read, so frame frames_consumed may be in flight).
 *  - trace_count (engine): trace records [0, trace_count) are complete. Record i is the state after input
 *    frame i was executed. The engine raises it after writing a record.
 *  - event_bytes (engine): event bytes [0, event_bytes) hold complete events.
 * The engine stops with BTS_END_ERROR if the trace or event area would overflow.
 */
typedef struct bts_shm_header {
    uint32_t magic;              /* BTS_SHM_MAGIC */
    uint32_t proto_version;      /* BTS_PROTO_VERSION */
    uint64_t total_size;

    uint64_t input_offset;
    uint64_t input_capacity;     /* frames */
    uint64_t pagegen_offset;     /* uint32 per page */
    uint64_t trace_offset;
    uint64_t trace_capacity;     /* records */
    uint32_t trace_record_size;  /* sizeof(bts_trace_record) */
    uint32_t reserved0;
    uint64_t event_offset;
    uint64_t event_capacity;     /* bytes */
    uint8_t pad0[48];

    /* counters, each on its own 64-byte line (offset 128 onward) */
    uint64_t input_count;         uint8_t pad1[56];   /* core */
    uint64_t frames_consumed;     uint8_t pad2[56];   /* engine */
    uint64_t trace_count;         uint8_t pad3[56];   /* engine */
    uint64_t event_bytes;         uint8_t pad4[56];   /* engine */
    uint64_t cancel_run_id;       uint8_t pad5[56];   /* core: run id + 1 stops that run at the next frame; 0 none */
} bts_shm_header;

/* ------------------------------------------------------------------------------------------------------------ */
/* Trace record: the state after one input frame                                                                */
/* ------------------------------------------------------------------------------------------------------------ */

#define BTS_TRACE_CONTACTS 4
/* The version of bts_trace_record's layout, which trace.bin's header names (docs/engine.md 2.2). It changes only with
 * the record, so trace files stay byte-equal across protocol versions that leave the record alone. */
#define BTS_TRACE_RECORD_VERSION 3u

enum bts_trace_flags {
    BTS_TF_BALL = 1u << 0,           /* a player ball exists; ball fields are valid */
    BTS_TF_IVP = 1u << 1,            /* IVP core fields (pos, quat, vel, ang_vel) are valid */
    BTS_TF_AIRBORNE = 1u << 2,       /* the player ball has no contact */
    BTS_TF_INGAME = 1u << 3,         /* BallNav active (the player has control) */
    BTS_TF_PAUSED = 1u << 4,
    BTS_TF_FINISHED = 1u << 5,       /* LevelFinish happened at or before this frame */
    BTS_TF_SR_RUNNING = 1u << 6,     /* the SR timer counted this frame */
    BTS_TF_CAMERA = 1u << 7,         /* camera fields are valid */
    BTS_TF_FORCES = 1u << 8          /* the forces block is valid (source physics; the 2002 DLL leaves it zero) */
};

enum bts_ball_type { BTS_BALL_NONE = 0, BTS_BALL_WOOD = 1, BTS_BALL_STONE = 2, BTS_BALL_PAPER = 3, BTS_BALL_OTHER = 255 };

enum bts_contact_kind {
    BTS_CONTACT_UNKNOWN = 0, BTS_CONTACT_FLOOR = 1, BTS_CONTACT_RAIL = 2, BTS_CONTACT_STOPPER = 3,
    BTS_CONTACT_WOOD = 4, BTS_CONTACT_MODULE = 5, BTS_CONTACT_BALL = 6
};

typedef struct bts_trace_contact {
    uint32_t other;              /* index into the level blob's object names, or 0xFFFFFFFF if unknown */
    uint32_t kind;               /* bts_contact_kind */
    float normal[3];             /* world, pointing from the ball to the other object */
    float point[3];              /* world */
    float pressure;              /* friction pressure (now_friction_pressure); 0 is a real reading, see design 8.1 */
    float gap;
} bts_trace_contact;             /* 40 bytes */

/* The feature of a collision piece a contact touches (IVP's synapse status). */
enum bts_piece_feature { BTS_PIECE_NONE = 0, BTS_PIECE_POINT = 1, BTS_PIECE_EDGE = 2, BTS_PIECE_TRIANGLE = 3 };

typedef struct bts_trace_piece {
    uint64_t id;                 /* the piece (bts_msg_piece.id); 0: none (a ball partner, the 2002 DLL, the mod) */
    uint16_t feature;            /* bts_piece_feature */
    uint16_t index[3];           /* the touched feature's points in the piece: 1, 2 or 3 of them */
    float matrix[12];            /* the partner object's world matrix, rows 0..3, columns 0..2 (world = point x M) */
} bts_trace_piece;               /* 64 bytes */

typedef struct bts_trace_record {
    int64_t frame;               /* input frame index i (event number = i + 1) */
    float delta_ms;              /* the delta executed */
    uint32_t keys;               /* the keys executed */
    double game_time_ms;         /* sum of deltas up to and including this frame */
    double sr_ms;                /* SR timer after this frame (BML+ rule); -1 before the timer starts */
    double ivp_time;             /* physics clock after this frame */
    uint32_t psi_count;          /* PSIs since the clock reset */
    uint16_t psis_this_frame;
    uint16_t flags;              /* bts_trace_flags */

    uint8_t ball_type;           /* bts_ball_type */
    uint8_t contact_count;       /* contacts stored (<= BTS_TRACE_CONTACTS) */
    uint8_t contact_total;       /* contacts the ball had (may exceed the stored count) */
    uint8_t followers;           /* small score balls in flight after this frame (capped at 255); 0 from older engines */
    int32_t sector;              /* current sector (1-based), 0 if unknown */
    int32_t points;              /* Energy: points */
    int32_t lives;               /* Energy: lives */
    int32_t life_bonus;          /* Energy: points per extra life at the end */
    uint32_t ball_name;          /* index into the level blob's object names, or 0xFFFFFFFF */

    float ball_matrix[12];       /* CK world matrix, rows 0..3, columns 0..2 (as SimTool --tas-trace prints) */
    double ivp_pos[3];           /* IVP core position at the last PSI */
    double ivp_quat[4];          /* x, y, z, w */
    float velocity[3];           /* IVP core speed */
    float angular_velocity[3];   /* IVP core rot_speed */

    float camera_pos[3];         /* world position of the in-game camera */
    float camera_dir[3];         /* world forward direction of the in-game camera: unit vector from it to its target */
    float camera_yaw;            /* Cam_OrientRef yaw, radians */
    float reserved1;

    bts_trace_contact contacts[BTS_TRACE_CONTACTS];

    /* The terms of the ball's speed change in one PSI (record version 2; valid with BTS_TF_FORCES). IVP runs them in
     * this order: the speed is damped (x damp_scale), the controllers' pushes are added (x inv_mass), then gravity
     * (x psi_dt); the friction and collision solver comes after, so with one PSI in the frame the contact term is what
     * is left of the speed change. Read at the end of the frame: the controllers that acted in its PSI. */
    float push_keys[3];          /* summed world force of the SetPhysicsForce controllers of Gameplay_Ingame (the keys) */
    float push_other[3];         /* the other SetPhysicsForce controllers on the ball (fans, ...) */
    float inv_mass;              /* IVP core get_inv_mass() */
    float damp_scale;            /* the speed factor of the PSI's damping (speed_damp_factor, + 0.1 when slow) */
    float gravity[3];            /* the environment's gravity, u/s^2 */
    float psi_dt;                /* physics seconds per PSI */

    /* Per stored contact (record version 3): the collision piece of the partner it touches (BTS_MSG_PIECE), the
     * feature of the piece the ball touches, and the partner object's world matrix at the PSI. */
    bts_trace_piece pieces[BTS_TRACE_CONTACTS];
} bts_trace_record;

/* ------------------------------------------------------------------------------------------------------------ */
/* View block: the render engine's pictures for the Game View (docs/engine.md 11)                               */
/* ------------------------------------------------------------------------------------------------------------ */
/*
 * A second shared block, created by the core and named by the render engine's --view-shm option. The run itself is
 * the ordinary IPC run (LOAD, RUN with BTS_RUN_WAIT_FOR_INPUT); the core paces it through input_count.
 * Layout: [bts_view_header][slot 0 pixels][slot 1 pixels], each slot width * height * 4 bytes of RGBA8 (alpha 255),
 * row 0 at the top, at the slot's offset (64-byte aligned).
 * Version: BTS_VIEW_MAGIC and BTS_VIEW_VERSION in the header; the engine refuses another block (proto/README.md).
 *  - target (core): after the tick of this frame the engine draws and publishes a picture. The core writes it before
 *    it raises input_count past it. Other frames are not drawn (the camera turn Render() makes is still done).
 *  - mode (core): BTS_VIEW_MODE_POSE makes the engine stop simulating at its next tick and serve pose requests until
 *    quit: pose_record written, then pose_seq raised; the engine answers with a picture flagged POSED and sets
 *    pose_done to that pose_seq. The core writes pose_record only while pose_done == pose_seq.
 *  - quit (core): the engine exits at once (also from the pose loop, which reads nothing else).
 *  - core_beat (core): raised at every poll; a posing engine exits when it has not moved for 60 s.
 *  - published (engine): pictures published so far; the newest is in slot (published - 1) % BTS_VIEW_SLOTS. A slot's
 *    seq is odd while the engine writes it; the core copies a slot only when seq was even and unchanged across the copy.
 * Counters are accessed with acquire / release atomics.
 */
#define BTS_VIEW_MAGIC 0x57565442u /* "BTVW" */
#define BTS_VIEW_VERSION 3u
#define BTS_VIEW_SLOTS 2

enum bts_view_mode { BTS_VIEW_MODE_PLAY = 0, BTS_VIEW_MODE_POSE = 1 };
enum bts_view_picture_kind { BTS_VIEW_PIC_EXACT = 1, BTS_VIEW_PIC_POSED = 2 };

typedef struct bts_view_slot {
    uint64_t seq;                /* engine: odd while the slot is written */
    int64_t frame;               /* the input frame the picture shows (POSED: the pose record's frame) */
    uint32_t width;
    uint32_t height;
    uint32_t kind;               /* bts_view_picture_kind */
    uint32_t reserved;
    uint64_t offset;             /* core: the pixels, from the start of the block */
    double render_ms;            /* engine: Render() plus read-back of this picture */
} bts_view_slot;                 /* 48 bytes */

typedef struct bts_view_header {
    uint32_t magic;              /* BTS_VIEW_MAGIC */
    uint32_t version;            /* BTS_VIEW_VERSION */
    uint64_t total_size;
    uint32_t width;              /* core: the picture size; the engine's --render size must be the same */
    uint32_t height;
    uint8_t pad0[40];

    /* core -> engine (offset 64) */
    int64_t target;              /* -1: none */
    uint32_t mode;               /* bts_view_mode */
    uint32_t quit;
    uint64_t pose_seq;
    uint64_t core_beat;
    uint8_t pad1[32];

    /* engine -> core (offset 128) */
    uint32_t attached;           /* the engine mapped the block (POSIX: the core may unlink the name) */
    uint32_t failed;             /* the engine cannot render; error says why */
    int64_t engine_frame;        /* the last frame ticked, -1 before frame 0 */
    uint64_t published;
    uint64_t pose_done;
    uint8_t pad2[32];

    bts_view_slot slots[BTS_VIEW_SLOTS];   /* offset 192 */
    char error[160];             /* engine, NUL-terminated */
    bts_trace_record pose_record;          /* core (offset 448) */
} bts_view_header;

/* ------------------------------------------------------------------------------------------------------------ */
/* Events: variable-size, 8-byte aligned records in the event area                                              */
/* ------------------------------------------------------------------------------------------------------------ */

enum bts_event_kind {
    BTS_EV_LEVEL_START = 1,      /* a = level */
    BTS_EV_SECTOR = 2,           /* a = new sector (a checkpoint was lit) */
    BTS_EV_DEATH = 3,            /* a = lives left */
    BTS_EV_RESPAWN = 4,
    BTS_EV_BALL_CHANGE = 5,      /* a = new bts_ball_type, b = old */
    BTS_EV_EXTRA_POINT = 6,      /* a = points added since the last EXTRA_POINT event (two pickups of one frame give
                                    one event; a countdown tick in the same frame lowers it by 1) */
    BTS_EV_EXTRA_LIFE = 7,       /* a = lives now */
    BTS_EV_LEVEL_FINISH = 8,
    BTS_EV_GAME_OVER = 9,
    BTS_EV_PAUSE = 10,           /* a = 1 paused, 0 resumed */
    BTS_EV_BALLNAV = 11,         /* a = 1 on, 0 off */
    BTS_EV_CAMNAV = 12,          /* a = 1 on, 0 off */
    BTS_EV_SR_START = 13,
    BTS_EV_WARNING = 100         /* text; not sent by bts-engine (its warnings are BTS_MSG_LOG lines) */
};

typedef struct bts_event {
    uint32_t size;               /* whole record incl. text, multiple of 8 */
    uint32_t kind;               /* bts_event_kind */
    int64_t frame;               /* input frame index during which it happened */
    int32_t a;
    int32_t b;
    uint32_t text_length;        /* bytes of UTF-8 text after this struct (no NUL) */
    uint32_t reserved;
} bts_event;                     /* 32 bytes + text, padded to 8 */

/* ------------------------------------------------------------------------------------------------------------ */
/* Level blob (BTS_MSG_LEVEL payload)                                                                           */
/* ------------------------------------------------------------------------------------------------------------ */
/*
 * [bts_level_header]
 * [names: name_count entries, each uint32 byte length + UTF-8 bytes, no NUL; total names_bytes]
 * [objects: object_count x bts_level_object]
 * [meshes: mesh_count x bts_level_mesh, each followed by vertex_count x float[3] (world) and
 *  triangle_count x uint32[3]]
 * Names are referenced by index everywhere (trace ball_name, contact other, objects, meshes).
 */
#define BTS_LEVEL_MAGIC 0x4C535442u   /* "BTSL" */

typedef struct bts_level_header {
    uint32_t magic;              /* BTS_LEVEL_MAGIC */
    uint32_t version;            /* 1 */
    int32_t level;
    uint32_t name_count;
    uint32_t names_bytes;
    uint32_t object_count;
    uint32_t mesh_count;
    uint32_t reserved;
} bts_level_header;

enum bts_object_kind {
    BTS_OBJ_OTHER = 0,
    BTS_OBJ_SPAWN = 1,           /* PS_Levelstart */
    BTS_OBJ_CHECKPOINT = 2,      /* PC_TwoFlames */
    BTS_OBJ_RESET_POINT = 3,     /* PR_Resetpoint */
    BTS_OBJ_AIRSHIP = 4,         /* PE_Balloon / level end */
    BTS_OBJ_EXTRA_POINT = 5,     /* score ball */
    BTS_OBJ_EXTRA_LIFE = 6,
    BTS_OBJ_TRAFO_WOOD = 7,
    BTS_OBJ_TRAFO_STONE = 8,
    BTS_OBJ_TRAFO_PAPER = 9,
    BTS_OBJ_FAN = 10,
    BTS_OBJ_PROP_BALL = 11,      /* P_Ball_* */
    BTS_OBJ_MODULE = 12,         /* P_Modul_*: mechanisms */
    BTS_OBJ_DEATH_ZONE = 13,     /* DepthTestCubes */
    BTS_OBJ_PLAYER_BALL = 14     /* Ball_Wood / Ball_Stone / Ball_Paper */
};

typedef struct bts_level_object {
    uint32_t name;               /* name index */
    uint32_t kind;               /* bts_object_kind */
    int32_t sector;              /* 0 if unknown */
    uint32_t reserved;
    float matrix[12];            /* CK world matrix at level start, rows 0..3, columns 0..2 */
    float bbox_min[3];           /* world bounding box */
    float bbox_max[3];
} bts_level_object;              /* 88 bytes */

enum bts_mesh_class {
    BTS_MESH_OTHER = 0, BTS_MESH_FLOOR = 1, BTS_MESH_RAIL = 2, BTS_MESH_STOPPER = 3, BTS_MESH_WOOD = 4,
    BTS_MESH_DEATH_ZONE = 5,
    BTS_MESH_BALL = 6            /* a player ball's mesh (named as the ball), vertices in the ball's local space */
};

typedef struct bts_level_mesh {
    uint32_t name;               /* name index */
    uint32_t mesh_class;         /* bts_mesh_class */
    int32_t sector;              /* 0 if unknown */
    uint32_t vertex_count;
    uint32_t triangle_count;
    uint32_t reserved;
} bts_level_mesh;                /* 24 bytes */

#ifdef __cplusplus
} /* extern "C" */

static_assert(sizeof(bts_msg_header) == 8, "bts_msg_header");
static_assert(sizeof(bts_msg_hello) == 216, "bts_msg_hello");
static_assert(sizeof(bts_msg_load) == 168, "bts_msg_load");
static_assert(sizeof(bts_msg_loaded) == 264, "bts_msg_loaded");
static_assert(sizeof(bts_msg_run) == 16, "bts_msg_run");
static_assert(sizeof(bts_msg_done) == 296, "bts_msg_done");
static_assert(sizeof(bts_input_frame) == 8, "bts_input_frame");
static_assert(sizeof(bts_trace_contact) == 40, "bts_trace_contact");
static_assert(sizeof(bts_event) == 32, "bts_event");
static_assert(sizeof(bts_level_header) == 32, "bts_level_header");
static_assert(sizeof(bts_level_object) == 88, "bts_level_object");
static_assert(sizeof(bts_level_mesh) == 24, "bts_level_mesh");
static_assert(sizeof(bts_trace_piece) == 64, "bts_trace_piece");
static_assert(sizeof(bts_trace_record) == 696, "bts_trace_record");
static_assert(sizeof(bts_msg_piece) == 16, "bts_msg_piece");
static_assert(sizeof(bts_shm_header) == 448, "bts_shm_header");
static_assert(sizeof(bts_view_slot) == 48 && sizeof(bts_view_header) == 1144, "bts_view_header");
#endif

#endif /* BTS_PROTO_H */
