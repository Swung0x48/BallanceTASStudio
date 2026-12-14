/* Ballance TAS Studio: the ghost balls of a Game View (docs/engine.md 11.5, docs/gui.md "Compare workspace").
 *
 * The Compare workspace's Game View draws the reference's own run and every compared record's ball as a ghost: the
 * player ball's mesh, translucent, lit in the record's route colour with its own texture faintly over it, at the pose
 * the record has at the Compare playhead. The core writes the ghosts into this block; the render engine draws them
 * into the picture of the frame it shows from a render callback, with no object made or moved (the materials are put
 * back after each draw), so ghosts change nothing a trace or a snapshot holds.
 *
 * The block lies in the view block (bts_proto.h, bts_view_header) right after the header, at
 * BTS_VIEW_GHOST_OFFSET; the picture slots come after it. A view block without it (an older core) has no magic
 * there: the engine draws no ghosts. Its own header, apart from bts_proto.h, so the mod for the original game
 * (whose build id hashes bts_proto.h) is not touched.
 *
 * Version 2 adds the Game View's own camera (camera, yaw, pitch, distance, pos): the picture is seen from a camera
 * turned about the ball from the game camera's place, or placed freely, while the game's camera itself does not move
 * (render patch 0002's viewpoint hook; docs/engine.md 11.6).
 *
 * Protocol:
 *  - core: seq odd while it writes ghosts, count, the camera and serial; even again after. serial names what it wrote
 *    (a hash of the ghosts and the camera; 0: no ghost and the game's camera): another serial is another picture.
 *  - engine: draws the ghosts read under an even, unchanged seq. Before it publishes a picture into slot i it writes
 *    the serial it drew with into slot_serial[i]. While it waits (for input during a run, or for the next message
 *    after one) with the target at its last played frame and the serial changed since it drew that frame, it draws
 *    that frame again with the new ghosts.
 */
#ifndef BTS_VIEW_GHOSTS_H
#define BTS_VIEW_GHOSTS_H

#include "bts_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_VIEW_GHOST_MAGIC 0x54534847u /* "GHST" */
#define BTS_VIEW_GHOST_VERSION 2u
#define BTS_VIEW_GHOSTS 8                 /* ghosts at most */
#define BTS_VIEW_CAMERA_GAME 0u
#define BTS_VIEW_CAMERA_ORBIT 1u
#define BTS_VIEW_CAMERA_FREE 2u
/* The block's offset in the view block: the header's size rounded up to 64 bytes. */
#define BTS_VIEW_GHOST_OFFSET ((sizeof(bts_view_header) + 63u) & ~(size_t)63u)

typedef struct bts_view_ghost {
    uint32_t ball_type;          /* bts_ball_type; 0: none (an empty place) */
    uint32_t colour;             /* 0xRRGGBB: the colour the ghost is lit in */
    float matrix[12];            /* the ball's world matrix as bts_trace_record.ball_matrix: rows 0..3, columns 0..2 */
} bts_view_ghost;                /* 56 bytes */

typedef struct bts_view_ghost_block {
    uint32_t magic;              /* BTS_VIEW_GHOST_MAGIC */
    uint32_t version;            /* BTS_VIEW_GHOST_VERSION */
    uint64_t seq;                /* core: odd while it writes */
    uint64_t serial;             /* core: the ghosts' serial (0: none) */
    uint32_t count;              /* core: ghosts in use, at most BTS_VIEW_GHOSTS */
    uint32_t engine_reads;       /* engine: 1 once it reads this block (an engine that does not leaves it 0) */
    bts_view_ghost ghosts[BTS_VIEW_GHOSTS];
    /* The Game View's own camera, BTS_VIEW_CAMERA_*. ORBIT: the game camera's place turned about the ball by yaw
     * (degrees about the world's up; + turns the view to the right) and pitch (degrees, + looks down more steeply), its
     * distance to the ball times distance; the view direction turns with it. FREE: a camera at pos looking along yaw
     * (degrees, 0 = +z, 90 = +x) and pitch (degrees below the horizontal), distance unused. GAME: the game's camera. */
    uint32_t camera;
    float yaw, pitch, distance;
    float pos[3];
    uint32_t reserved;
    uint64_t slot_serial[BTS_VIEW_SLOTS];  /* engine: the serial each slot's picture was drawn with */
} bts_view_ghost_block;          /* 528 bytes */

#ifdef __cplusplus
} /* extern "C" */
static_assert(sizeof(bts_view_ghost) == 56, "bts_view_ghost");
static_assert(sizeof(bts_view_ghost_block) == 528, "bts_view_ghost_block");
#endif

#endif
