/*
 * bts_retail.h - what the BTStudioIO retail mod adds to the engine contract (bts_proto.h). Plain C, little-endian.
 * docs/retail.md describes the use; docs/retail-design.md sections 4 and 5 are the design.
 *
 * The mod speaks protocol 3 of bts_proto.h unchanged, over the same pipe and shared block as an engine. This header
 * holds only what retail needs on top: the environment the core starts Player.exe with, and the retail-only
 * messages. It is a separate file because the engine build ids hash bts_proto.h (engine/build/build_engine.py); a
 * retail change must not move them.
 *
 * Versioning: BTS_RETAIL_VERSION changes whenever a layout or meaning here changes. The RESULT payload carries it;
 * proto/README.md lists the versions.
 */
#ifndef BTS_RETAIL_H
#define BTS_RETAIL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BTS_RETAIL_VERSION 1u

/* ------------------------------------------------------------------------------------------------------------ */
/* Launch contract: the environment of Player.exe (no command line; working directory <copy>/Bin)               */
/* ------------------------------------------------------------------------------------------------------------ */

/* Bare pipe name; the mod opens \\.\pipe\<name>. Unset: the mod installs nothing and stays inert. */
#define BTS_RETAIL_ENV_PIPE "BTS_RETAIL_PIPE"
/* Name of the shared block (bts_shm_header), mapped read-write. */
#define BTS_RETAIL_ENV_SHM "BTS_RETAIL_SHM"
/* Optional name of the view block (bts_view_header). Absent: nothing is drawn during a run. */
#define BTS_RETAIL_ENV_VIEW_SHM "BTS_RETAIL_VIEW_SHM"
/* The core's process id, decimal. The mod ends its process when that process is gone. */
#define BTS_RETAIL_ENV_PARENT_PID "BTS_RETAIL_PARENT_PID"
/* Comma list of the BTS_RETAIL_OPT_* words below. */
#define BTS_RETAIL_ENV_OPTIONS "BTS_RETAIL_OPTIONS"

#define BTS_RETAIL_OPT_KEEP_FOCUS "keep_focus"        /* no foreground hand-back */
#define BTS_RETAIL_OPT_SOUND "sound"                  /* do not mute */
#define BTS_RETAIL_OPT_NO_BOUND_READ "no_bound_read"  /* diagnosis: leave Player's RVA 0x28E1 read alone */

/* ------------------------------------------------------------------------------------------------------------ */
/* Retail-only messages                                                                                         */
/* ------------------------------------------------------------------------------------------------------------ */

/* Message types 0x0200..0x02FF are retail-only. The core's engine client hands them to the retail module; an engine
 * never sends them. */
#define BTS_MSG_RETAIL_FIRST 0x0200u
#define BTS_MSG_RETAIL_LAST 0x02FFu

enum bts_retail_msg_type {
    BTS_MSG_RETAIL_RESULT = 0x0201   /* bts_retail_result, mod -> core, right before every DONE */
};

typedef struct bts_retail_result {
    uint32_t version;            /* BTS_RETAIL_VERSION */
    uint32_t run_id;
    int32_t sr_tail_frames;      /* tail frames run after LevelFinish (meta.json sr_tail_frames) */
    int32_t level_finished;      /* 1 when the run saw LevelFinish */
    double sr_at_finish;         /* SR after the LevelFinish frame's events, ms (meta sr_double_at_levelfinish) */
    double bml_sr_ms;            /* BML+'s own SR timer (IBML::GetSRScore), for comparison only */
    int32_t points;              /* the next five at the end of the tail; -1 unread */
    int32_t lives;
    int32_t life_bonus;
    int32_t level_bonus;
    int32_t followers;
    int32_t hs;                  /* points + 20 x followers + lives x life_bonus + level_bonus (meta hs); -1 unread */
    int32_t bml_hs;              /* IBML::GetHSScore (meta hs_bml) */
    uint32_t delta_mismatches;   /* frames whose GetLastDeltaTime after the frame was not the injected delta, bitwise */
    uint32_t fpu_restores;       /* drawn frames after which the x87 control word or MXCSR had to be restored */
    uint32_t frames_drawn;
    double ms_to_hello;          /* the four times on the mod's clock, from OnLoad */
    double ms_to_loaded;
    double ms_load;
    double ms_run;
    uint32_t key_blocked_frames; /* frames where BML+ held a keyboard block while the mod wrote or checked the keys */
    uint32_t movement_check_0;   /* IVP next_movement_check read at frame 0 before the clock reset (cold process: 4) */
    uint32_t rand_seed_0;        /* IVP_RAND_SEED read at frame 0 before the reset (cold process: 3560118427) */
    uint32_t menu_wait_ms;       /* how long the mod waited at the main menu for the first RUN */
    uint32_t reserved[2];
} bts_retail_result;             /* 128 bytes */

#ifdef __cplusplus
} /* extern "C" */

static_assert(sizeof(bts_retail_result) == 128, "bts_retail_result");
#endif

#endif /* BTS_RETAIL_H */
