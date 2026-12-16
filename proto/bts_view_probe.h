/* Ballance TAS Studio: picking and watching bodies in a Game View (docs/engine.md 11.7, docs/gui.md "Force analysis").
 *
 * The Force analysis window analyses the player ball by default; its aim button lets the user click a mechanism in
 * the Game View's picture and analyse that body instead. Both go through the render engine that drew the picture: it
 * stands at the picture's frame with the whole world, so a pick is answered from the very scene clicked, and the
 * bodies watched are reported with every picture it publishes. Nothing here moves or makes an object, and nothing
 * reaches the trace or a snapshot: the render engine only reads.
 *
 * The block lies in the view block (bts_proto.h, bts_view_header) after the ghost block, at BTS_VIEW_PROBE_OFFSET.
 * A view block without it (an older core) has no magic there, and an engine that does not read it leaves
 * engine_reads 0: the core then answers every pick as unsupported. Its own header, so the build ids of the simulation
 * engines (which never read it) and the mod are not touched.
 *
 * Protocol:
 *  - watches (core): seq odd while it writes watch[]; even again after. A watch is a CK object id of the render
 *    engine's world (0: none). The core folds the watches into the ghost block's serial, so a change draws the target
 *    again as a change of the ghosts does (bts_view_ghosts.h).
 *  - bodies (engine): before it publishes a picture into slot i (inside the slot's odd seq) it writes bodies[i][k],
 *    the report of watch[k] at that picture's frame, read under an even, unchanged seq: its motion, contacts, the
 *    split of its acceleration, and its joints (the constraints and springs of the physics that hold it).
 *  - shapes (engine): the collision shape of watch[k] in shapes[k], written once per watched object (shape seq odd
 *    while it writes). Points are in the body's core space: the report's matrix places them.
 *  - pick (core): pick_frame, pick_extras (the ghost serial of the picture clicked), pick_x, pick_y, then pick_seq
 *    raised. (engine): while it waits at its last played frame, it answers: pick_kind, pick_object, pick_name, then
 *    pick_done = pick_seq. A pick whose frame or serial is not the picture it stands at is answered BTS_PICK_STALE.
 */
#ifndef BTS_VIEW_PROBE_H
#define BTS_VIEW_PROBE_H

#include "bts_view_ghosts.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_VIEW_PROBE_MAGIC 0x45425250u /* "PRBE" */
#define BTS_VIEW_PROBE_VERSION 2u
#define BTS_VIEW_WATCHES 4                /* bodies watched at most (one per Force analysis window) */
#define BTS_VIEW_BODY_CONTACTS 4          /* contacts reported per body */
#define BTS_VIEW_BODY_JOINTS 8            /* joints and springs reported per body */
#define BTS_VIEW_SHAPE_POINTS 4096
#define BTS_VIEW_SHAPE_TRIANGLES 8192
/* The block's offset in the view block: after the ghost block, rounded up to 64 bytes. */
#define BTS_VIEW_PROBE_OFFSET ((BTS_VIEW_GHOST_OFFSET + sizeof(bts_view_ghost_block) + 63u) & ~(size_t)63u)

/* What a pick hit (the nearest physics body on the ray through the pixel). */
enum bts_view_pick_kind {
    BTS_PICK_NOTHING = 0,     /* no physics body under the pixel */
    BTS_PICK_MECHANISM = 1,   /* a body that moves (a mechanism's part, a box, a stone ball ...) */
    BTS_PICK_BALL = 2,        /* the player's ball */
    BTS_PICK_FIXED = 3,       /* a body that never moves (a floor, a rail, a stopper ...) */
    BTS_PICK_STALE = 4        /* the engine no longer stands at the picture clicked */
};

enum bts_view_body_flags {
    BTS_BODY_FOUND = 1u << 0,    /* the object exists in the engine's world */
    BTS_BODY_PHYSICS = 1u << 1,  /* it has a physics body at this frame (else nothing below is valid) */
    BTS_BODY_ASLEEP = 1u << 2,   /* the physics has put it to rest (it is not simulated until something wakes it) */
    BTS_BODY_TOTAL = 1u << 3,    /* acc_total is known (the speed at the PSI frame before is known) */
    BTS_BODY_SPLIT = 1u << 4,    /* acc_damping and acc_contact are known (one PSI in the frame and the speed before
                                    it known) */
    BTS_BODY_SPHERE = 1u << 5,   /* the body is a sphere of `radius` (no shape) */
    BTS_BODY_MOVABLE = 1u << 6   /* it moves (not a fixed body) */
};

/* What holds a body to another (or to the world): a constraint of the physics, classified by its axes, or a spring. */
enum bts_view_joint_kind {
    BTS_JOINT_OTHER = 0,     /* a constraint of another shape (its axes in no pattern below) */
    BTS_JOINT_HINGE = 1,     /* the point held, one rotation free or limited (about axis) */
    BTS_JOINT_BALL = 2,      /* the point held, every rotation free (a ball joint) */
    BTS_JOINT_SLIDER = 3,    /* every rotation held, one direction free or limited (along axis) */
    BTS_JOINT_FIXED = 4,     /* every axis held */
    BTS_JOINT_SPRING = 5     /* a spring between two points */
};

enum bts_view_joint_flags {
    BTS_JOINT_LIMITED = 1u << 0  /* lower and upper hold the free axis' limits (rad about a hinge, u along a slider) */
};

typedef struct bts_view_joint {
    uint32_t kind;               /* bts_view_joint_kind */
    uint32_t flags;              /* bts_view_joint_flags */
    char partner[48];            /* the other body's name (UTF-8, NUL-terminated, cut to fit; "" the world) */
    float anchor[3];             /* world: its point on this body (a constraint's fixing point, a spring's end) */
    float other[3];              /* world: its point on the other body (the same point while a constraint holds) */
    float axis[3];               /* world, unit: a hinge's axis, a slider's direction (else 0) */
    float lower, upper;          /* BTS_JOINT_LIMITED: the limits */
    float rest_length;           /* a spring: its length without force, u */
    float constant;              /* a spring: its constant, per u */
    float damping;               /* a spring: its damping */
} bts_view_joint;                /* 112 bytes */

typedef struct bts_view_body_contact {
    char partner[48];            /* the other object's name (UTF-8, NUL-terminated, cut to fit) */
    uint32_t kind;               /* bts_contact_kind of the other object */
    float normal[3];             /* world, pointing from the body to the other object */
    float point[3];              /* world */
    float pressure;              /* friction pressure */
} bts_view_body_contact;         /* 80 bytes */

/* A watched body at a picture's frame. The terms are the split of its acceleration in its last PSI, u/s² (per
 * physics second), world axes, as the ball's acc.* (docs/core.md "Forces"): total, gravity, push (its
 * SetPhysicsForce controllers), damping and contact (what is left: the contacts, and the joints and springs that
 * hold a mechanism). */
typedef struct bts_view_body {
    uint32_t object;             /* the CK object id watched; 0: none */
    uint32_t flags;              /* bts_view_body_flags */
    int64_t frame;               /* the picture's frame */
    float matrix[12];            /* world_f_core: rows 0..2 the core's axes, row 3 its centre of mass (world = local x M) */
    float velocity[3];           /* u/s, world */
    float spin[3];               /* rad/s, world */
    float acc_total[3];
    float acc_gravity[3];
    float acc_push[3];
    float acc_damping[3];
    float acc_contact[3];
    float mass;
    float radius;                /* BTS_BODY_SPHERE: the sphere's radius */
    uint32_t psis;               /* PSIs the frame ran */
    uint32_t contact_count;      /* contacts stored */
    uint32_t contact_total;      /* contacts the body has */
    char name[64];               /* the object's name (UTF-8, NUL-terminated, cut to fit) */
    bts_view_body_contact contacts[BTS_VIEW_BODY_CONTACTS];
    uint32_t joint_count;        /* joints stored */
    uint32_t joint_total;        /* joints and springs the body has */
    bts_view_joint joints[BTS_VIEW_BODY_JOINTS];
} bts_view_body;                 /* 1456 bytes */

typedef struct bts_view_shape {
    uint64_t seq;                /* engine: odd while it writes */
    uint32_t object;             /* whose shape this is (0: none yet) */
    uint32_t point_count;
    uint32_t triangle_count;
    uint32_t reserved;
    float points[BTS_VIEW_SHAPE_POINTS * 3];          /* the body's core space */
    uint16_t triangles[BTS_VIEW_SHAPE_TRIANGLES * 3];
} bts_view_shape;

typedef struct bts_view_probe_block {
    uint32_t magic;              /* BTS_VIEW_PROBE_MAGIC */
    uint32_t version;            /* BTS_VIEW_PROBE_VERSION */
    uint64_t seq;                /* core: odd while it writes watch[] */
    uint32_t watch[BTS_VIEW_WATCHES];
    uint32_t engine_reads;       /* engine: 1 once it reads this block */
    uint32_t reserved0;
    /* pick, core -> engine */
    uint64_t pick_seq;
    int64_t pick_frame;          /* the frame of the picture clicked */
    uint64_t pick_extras;        /* the ghost serial that picture was drawn with */
    float pick_x, pick_y;        /* picture pixels from its top left */
    /* pick, engine -> core */
    uint64_t pick_done;          /* the pick_seq answered */
    uint32_t pick_kind;          /* bts_view_pick_kind */
    uint32_t pick_object;        /* the body's CK object id (0: none) */
    char pick_name[64];          /* its name (UTF-8, NUL-terminated, cut to fit) */
    bts_view_body bodies[BTS_VIEW_SLOTS][BTS_VIEW_WATCHES];
    bts_view_shape shapes[BTS_VIEW_WATCHES];
} bts_view_probe_block;

#ifdef __cplusplus
} /* extern "C" */
static_assert(sizeof(bts_view_body_contact) == 80, "bts_view_body_contact");
static_assert(sizeof(bts_view_joint) == 112, "bts_view_joint");
static_assert(sizeof(bts_view_body) == 1456, "bts_view_body");
#endif

#endif
