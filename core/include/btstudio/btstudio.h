/*
 * btstudio.h - the C API of libbtstudio, the Ballance TAS Studio core (docs/design.md section 5, docs/core.md).
 *
 * Conventions
 *  - Every call returns a bts_status (BTS_OK = 0, errors < 0) unless stated otherwise. bts_last_error() gives the
 *    message of the last failed call on the calling thread.
 *  - Strings are UTF-8, paths included (converted to wide characters on Windows inside the core).
 *  - Options structs start with struct_size; set it to sizeof(the struct). A zeroed field means "the default".
 *  - The core owns everything it returns. A returned pointer or array view stays valid until the next call that
 *    changes the same object (an edit of that record, a bts_session_poll for a trace, ...) or until the object is
 *    closed. Copy what you keep.
 *  - A project and the sessions opened on it are used from one thread at a time. Engines run on core threads;
 *    their results reach the caller only through bts_session_poll. There are no callbacks.
 *  - Frame indices count from 0. Event numbers are n = index + 1 where the design says so.
 *  - Colours are 0xRRGGBB.
 *
 * The engine wire format (trace records, events, level blob) is bts_proto.h; this header reuses its structs.
 */
#ifndef BTSTUDIO_H
#define BTSTUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "bts_proto.h"
#include "bts_view_probe.h"
#include "bts_view_script.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(BTSTUDIO_BUILD)
#    define BTS_API __declspec(dllexport)
#  else
#    define BTS_API __declspec(dllimport)
#  endif
#else
#  define BTS_API __attribute__((visibility("default")))
#endif

#define BTS_API_VERSION 3u

typedef int32_t bts_status;
enum {
    BTS_OK = 0,
    BTS_E_ARG = -1,            /* a bad argument (null pointer, unknown key, struct_size too small) */
    BTS_E_IO = -2,             /* a file or process could not be read, written or started */
    BTS_E_FORMAT = -3,         /* a file or message is malformed */
    BTS_E_ENGINE = -4,         /* the engine failed, crashed, timed out or has the wrong version */
    BTS_E_CANCELLED = -5,      /* not returned by a call: the code a report gives a cancelled run (BTS_TRACE_CANCELLED) */
    BTS_E_BUSY = -6,           /* not now (an edit group is open) */
    BTS_E_NOT_FOUND = -7,      /* no such record, marker, channel or level */
    BTS_E_NOT_READY = -8,      /* the data is not there yet (no trace, level not exported yet) */
    BTS_E_RANGE = -9,          /* a frame range outside the record */
    BTS_E_RATE_MISMATCH = -10, /* paste: the clipboard and the target have different rates; choose a mode */
    BTS_E_NOTHING = -11,       /* undo / redo with an empty history */
    BTS_E_TIMEOUT = -12,
    BTS_E_UNSUPPORTED = -13    /* not possible on this platform or in this version (retail playback off Windows) */
};

/* ---------------------------------------------------------------------------------------------------------------- */
/* Library                                                                                                          */
/* ---------------------------------------------------------------------------------------------------------------- */

BTS_API uint32_t bts_api_version(void);
/* The message of the last failed call on this thread ("" if none). Valid until the next failing call. */
BTS_API const char* bts_last_error(void);
/* The status's identifier: "BTS_OK", "BTS_E_ARG", ... ("BTS_E_UNKNOWN" for any other value). */
BTS_API const char* bts_status_name(bts_status status);

typedef struct bts_init_options {
    uint32_t struct_size;
    const char* config_dir;   /* directory of the user settings file; NULL = the platform's config directory
                                 (%APPDATA%/BallanceTASStudio, ~/Library/Application Support/BallanceTASStudio,
                                 $XDG_CONFIG_HOME/BallanceTASStudio or ~/.config/BallanceTASStudio) */
} bts_init_options;

/* Loads the user settings. Optional: the first call that needs settings does it with the defaults. */
BTS_API bts_status bts_init(const bts_init_options* options);

/* ---------------------------------------------------------------------------------------------------------------- */
/* User settings (per machine, never in a project): a JSON file in the config directory                             */
/* ---------------------------------------------------------------------------------------------------------------- */
/*
 * Keys:  game_root.x87soft, game_root.phys2002   game copy per backend (absolute path)
 *        engine.x87soft, engine.phys2002         engine executable per backend (empty: the bundled engine)
 *        engine.render, view.size                the Game View's render engine (empty: bundled) and picture size
 *        pool_size                               engines run at once (0 = physical cores - 2, at most 8)
 *        scratch_dir                             engine scratch directory (default: the system temp dir)
 *        language                                "en" or "zh"
 *        key.<action>                            key bindings, free form
 */
/* A malformed settings file is never replaced: until it parses, every settings call fails with BTS_E_FORMAT and
 * bts_settings_path returns "" (bts_last_error names the file). */
BTS_API const char* bts_settings_path(void);
/* The directory of the user settings file (bts_init's config_dir, else the platform's), also while the file does not
 * parse. Front ends keep their own per-user files there (the GUI's layout). */
BTS_API const char* bts_config_dir(void);
/* *value is NULL when the key is unset. */
BTS_API bts_status bts_settings_get(const char* key, const char** value);
/* value NULL removes the key. Unknown keys are refused (except key.*). Saved only by bts_settings_save. */
BTS_API bts_status bts_settings_set(const char* key, const char* value);
BTS_API bts_status bts_settings_save(void);
/* Enumerate set keys: index 0.. until BTS_E_NOT_FOUND. */
BTS_API bts_status bts_settings_at(int32_t index, const char** key, const char** value);

/* The settings file's version mark: the TAS Studio version (BTS_VERSION) that made the file or last migrated it. A save
 * keeps the mark; a new file gets this program's. *version is "" when the file has none (1.9.1 and earlier wrote none)
 * or there is no file; *state compares the file with this program. */
enum {
    BTS_SETTINGS_NO_FILE = 0, /* no settings file yet */
    BTS_SETTINGS_CURRENT = 1, /* marked with this version */
    BTS_SETTINGS_OLDER = 2,   /* marked with an older version, or not marked */
    BTS_SETTINGS_NEWER = 3    /* marked with a newer version */
};
BTS_API bts_status bts_settings_version(const char** version, int32_t* state);
/* Marks the settings file with this version and saves it. Every value is kept but the size of the old snapshot files. */
BTS_API bts_status bts_settings_migrate(void);
/* Deletes the settings file and empties the settings, also while the file does not parse (the next save makes a new
 * file). The directory's other files (a front end's, logs, snapshots) stay. */
BTS_API bts_status bts_settings_clear(void);

/* The snapshot files of version 1.12 and earlier, which nothing reads any more, in the folder its settings name (default:
 * snapshots in the config directory): measured, or deleted. Clear skips files it cannot delete and reports them through
 * BTS_E_IO and bts_last_error after trying the rest. */
BTS_API bts_status bts_old_snapshots_size(uint64_t* files, uint64_t* bytes);
BTS_API bts_status bts_old_snapshots_clear(void);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Engines and setup (docs/core.md "Engines and setup")                                                            */
/* ---------------------------------------------------------------------------------------------------------------- */
/*
 * Every engine the core starts (sessions, the Game View, the probe) is found by one rule:
 *   the explicit path (an options struct's engine_path)
 *   > the setting engine.<kind> when it is not empty
 *   > the bundled engine <directory of the core library>/engine/<x64soft|x86p2002|render>/BallanceMMOSimTool[.exe].
 * An empty setting means "the bundled one"; the core never writes the bundled path into the settings. The calls of
 * this section may be made from any thread (they read the settings under the settings lock and touch no project);
 * strings they return are thread-local and valid until the next call of the same function on that thread.
 */
enum bts_engine_kind {
    BTS_ENGINE_KIND_X87SOFT = 0,   /* the x87-soft backend (same value as BTS_BACKEND_X87SOFT) */
    BTS_ENGINE_KIND_PHYS2002 = 1,  /* the 2002 physics_RT.dll backend, Windows x86 (BTS_BACKEND_PHYS2002) */
    BTS_ENGINE_KIND_RENDER = 2,    /* the Game View's render engine (x87-soft with pictures) */
    BTS_ENGINE_KIND_RETAIL = 3     /* the original game: bts_engine_resolve finds the mod BTStudioIO (setting
                                      retail.mod, bundled <core dir>/mod/BTStudioIO.bmodp); bts_game_check checks a
                                      game copy (setting retail.copy). See "Retail" below. */
};
enum bts_engine_source {
    BTS_ENGINE_SOURCE_NONE = 0,     /* nothing resolves: no option, the setting empty, no bundled engine */
    BTS_ENGINE_SOURCE_OPTION = 1,   /* the explicit path */
    BTS_ENGINE_SOURCE_SETTING = 2,  /* the setting engine.<kind> */
    BTS_ENGINE_SOURCE_BUNDLED = 3   /* the engine beside the core library */
};

typedef struct bts_engine_info {
    uint32_t struct_size;
    int32_t kind;                /* bts_engine_kind */
    int32_t source;              /* bts_engine_source */
    int32_t exists;              /* 1 if path is a file */
    const char* path;            /* the engine the core would start, absolute; "" when source is NONE */
    const char* setting;         /* the setting's key, e.g. "engine.x87soft" */
    const char* bundled_path;    /* where the bundled engine is looked for, whether or not it is there ("" if the
                                    core's directory is unknown) */
    const char* build_id;        /* the first line of engine/<flavour>/BUILD_ID beside a bundled engine; for the retail
                                    mod, its id (BUILD_ID beside it, else the one in the file) whatever the source;
                                    "" otherwise */
} bts_engine_info;

/* Resolves the engine of a kind. engine_path is the explicit path (NULL or "" = none; a relative one is made absolute
 * against the working directory). A setting or option that names a missing file still resolves (exists = 0); only an
 * empty setting falls through to the bundled engine. Set out->struct_size first. */
BTS_API bts_status bts_engine_resolve(int32_t kind, const char* engine_path, bts_engine_info* out);
/* Where the bundled engine of a kind is looked for, whether or not it is there ("" for an unknown kind or when the
 * core's directory is unknown). For messages. */
BTS_API const char* bts_engine_bundled_path(int32_t kind);

/* The game folder check: the files the engine opens under its game folder (--root), with no engine started. */
enum bts_game_item_state {
    BTS_GAME_ITEM_OK = 0,
    BTS_GAME_ITEM_MISSING = 1,
    BTS_GAME_ITEM_WRONG_HASH = 2,  /* present, but not the retail file (detail names both digests) */
    BTS_GAME_ITEM_BAD = 3          /* a game copy (BTS_ENGINE_KIND_RETAIL): present but not usable as it is, or a file
                                      that must not be there; detail says why and what to do */
};
typedef struct bts_game_item {
    const char* id;              /* stable, e.g. "base_cmo", "physics_rt_dll", "level_01" */
    const char* path;            /* relative to the game folder, '/' separators: the spelling found on disk, else the
                                    retail one */
    int32_t required;            /* 1: the backend cannot run as the game does without it; 0: needed by one level only,
                                    or not needed by a run */
    int32_t state;               /* bts_game_item_state */
    const char* detail;          /* WRONG_HASH: "sha256 <found>, want <retail>" (or md5); "" otherwise */
} bts_game_item;
/* Checks a game folder for a kind (bts_engine_kind; the render engine needs what x87soft needs). game_root NULL = the
 * setting game_root.<backend> (render: game_root.x87soft); BTS_E_NOT_FOUND when that is empty, or when the folder
 * does not exist or is a file (the message says which and names it: one reason to show, not every item
 * missing). *ok is 1 when every required item is OK. The items (in a fixed order) are valid until the next bts_game_check on this thread. It reads
 * and hashes files (about 20 MB with the level files): call it off a thread that must stay responsive if that
 * matters. */
BTS_API bts_status bts_game_check(const char* game_root, int32_t kind, const bts_game_item** items, int32_t* count,
                                  int32_t* ok);

struct bts_session_options;  /* below, with sessions */

/* Why a backend cannot run (bts_ready_info.problems). */
enum bts_ready_problem {
    BTS_READY_NO_ENGINE = 1u << 0,        /* no engine resolves */
    BTS_READY_ENGINE_MISSING = 1u << 1,   /* the resolved engine file is not there */
    BTS_READY_NO_GAME_ROOT = 1u << 2,     /* no game folder is given or set */
    BTS_READY_GAME_ROOT_BAD = 1u << 3     /* a required item of the game folder check is not OK */
};
typedef struct bts_ready_info {
    uint32_t struct_size;
    int32_t ready;               /* 1: the engine resolves and exists, the game folder is set and passes the check */
    uint32_t problems;           /* bts_ready_problem bits; 0 when ready */
    int32_t engine_source;       /* bts_engine_source */
    const char* engine_path;     /* "" if none resolves */
    const char* game_root;       /* the game folder used, absolute; "" if none */
    const char* message;         /* why not ready, one problem per line (naming settings, paths and missing files);
                                    "" when ready */
} bts_ready_info;
/* Whether a session with these options could run: options->backend, engine_path and game_root are read the way
 * bts_session_open reads them (NULL options = the defaults: x87soft, both from the settings); the rest is ignored. The
 * check covers the required items only, so it reads at most the two 2002 DLLs (phys2002). The GUI's setup wizard and
 * `btstudio check` use this answer. Set out->struct_size first. */
BTS_API bts_status bts_backend_ready(const struct bts_session_options* options, bts_ready_info* out);

/* The probe: starts the resolved engine with the game folder, reads HELLO, LOADs one level until LOADED, then ends it
 * with BYE. It proves that a configuration really runs. The engine runs on a core thread; bts_probe_start returns at
 * once. A probe is used from one thread at a time (any thread); bts_probe_poll never waits. */
typedef struct bts_probe bts_probe;
typedef struct bts_probe_options {
    uint32_t struct_size;
    int32_t kind;                /* bts_engine_kind */
    const char* engine_path;     /* NULL = resolved by the engine rule */
    const char* game_root;       /* NULL = setting game_root.<backend> (render: game_root.x87soft) */
    const char* scratch_dir;     /* NULL = setting scratch_dir, else <temp>/btstudio (never the game folder) */
    int32_t level;               /* 0 = 1 */
    int32_t load_timeout_ms;     /* launch, HELLO and LOAD; 0 = 120000 */
    const char* const* engine_args;  /* extra arguments for the engine's command line */
    int32_t engine_arg_count;
} bts_probe_options;
enum bts_probe_state {
    BTS_PROBE_RUNNING = 0,
    BTS_PROBE_OK = 1,            /* LOADED came; the engine was sent BYE and has ended */
    BTS_PROBE_FAILED = 2,        /* error (and log_tail) say why */
    BTS_PROBE_CANCELLED = 3
};
typedef struct bts_probe_result {
    uint32_t struct_size;
    int32_t state;               /* bts_probe_state */
    int32_t kind;
    int32_t level;
    int32_t engine_source;       /* bts_engine_source */
    uint32_t proto_version;      /* HELLO's; 0 before HELLO */
    double load_ms;              /* from the start to LOADED; -1 if it never loaded */
    double total_ms;             /* from the start to the engine's end; -1 while running */
    const char* engine_path;     /* "" if none resolved */
    const char* engine_build;    /* HELLO's build string; "" before HELLO */
    const char* physics_sha256;  /* HELLO's physics_sha256 (the 2002 DLL's sha256 for phys2002); "" if none */
    const char* error;           /* FAILED: why; else "" */
    const char* log_tail;        /* FAILED: the last lines of the engine's log, if it wrote one; else "" */
} bts_probe_result;
/* Starts a probe. Fails only for bad arguments (BTS_E_ARG); a configuration that cannot run (no engine, no game
 * folder, a missing file) gives a probe that is FAILED at once with the reason. */
BTS_API bts_status bts_probe_start(const bts_probe_options* options, bts_probe** out);
/* Fills *out (set out->struct_size first). Strings are valid until the next poll or close of this probe. */
BTS_API bts_status bts_probe_poll(bts_probe* probe, bts_probe_result* out);
/* Blocks until the probe has ended, for at most timeout_ms. BTS_E_TIMEOUT if it is still running. */
BTS_API bts_status bts_probe_wait(bts_probe* probe, int32_t timeout_ms);
/* Stops the engine (killed at once before LOADED); the probe ends CANCELLED unless it had already loaded. Never
 * waits: poll until the state is no longer RUNNING. */
BTS_API void bts_probe_cancel(bts_probe* probe);
/* Frees the probe. Once its state is no longer RUNNING this does not wait; on a running probe it cancels it first and
 * may wait up to about 3 s for an engine that had loaded to exit (so cancel, poll until it ends, then close). */
BTS_API void bts_probe_close(bts_probe* probe);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Projects and records                                                                                             */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_project bts_project;
typedef int32_t bts_record_id;  /* > 0, stable for the life of the project object */

/* One legacy .tas frame (same layout as bts_input_frame). */
typedef struct bts_frame {
    float delta_ms;
    uint32_t keys;  /* BTS_KEY_* bits; unknown bits are kept */
} bts_frame;

BTS_API bts_status bts_project_new(bts_project** out);
/* Opens a .btsproj file and every .tas it names (paths relative to the project file). */
BTS_API bts_status bts_project_open(const char* path, bts_project** out);
/* 1 when the file had the score balls' arithmetic switched off in a record. That switch is gone: the record runs as with
 * it on and may play differently, which a front end tells the user. Such a project is dirty; once saved, its file no longer
 * has the switch. */
BTS_API int32_t bts_project_had_float_score_balls(const bts_project* project);
/* Writes the project file and every record whose frames changed since they were loaded or saved. path NULL = the
 * path it was opened from or last saved to. A record without a .tas path gets "<name>.tas" beside the project, or
 * "<name>-2.tas", ... when that file exists or another record uses it; the path is kept only once the file is written.
 * Two records never share a .tas: a record whose file an earlier record also names (a hand-written project file) gets a
 * new path the same way. */
BTS_API bts_status bts_project_save(bts_project* project, const char* path);
/* Closes the project. Every session on it must be closed first. */
BTS_API void bts_project_close(bts_project* project);
BTS_API const char* bts_project_path(const bts_project* project);  /* "" if never saved */
BTS_API int32_t bts_project_dirty(const bts_project* project);

/*
 * Project settings: backend ("x87soft" | "phys2002"), default_rate (fps, e.g. "264"), playback_speed (e.g. "1"; "0" =
 * unlimited: the playhead follows the newest frame simulated), view.display_rate (Game View pictures per second of
 * wall time; unset = 60, "0" = every picture), compare.reference (a record name),
 * compare.others (record names, comma-separated). Values are checked: backend is one of the two, the others are
 * positive numbers, playback_speed and view.display_rate may also be 0 (BTS_E_ARG otherwise). The compare names follow
 * record renames, and a removed record leaves them.
 */
BTS_API bts_status bts_project_get_setting(const bts_project* project, const char* key, const char** value);
BTS_API bts_status bts_project_set_setting(bts_project* project, const char* key, const char* value);

/* A record's custom map file as found now (bts_record_info.map_state). */
enum bts_map_state { BTS_MAP_NONE = 0, BTS_MAP_OK = 1, BTS_MAP_MISSING = 2, BTS_MAP_CHANGED = 3 };

typedef struct bts_record_info {
    bts_record_id id;
    const char* name;            /* unique in the project ("id" in the project file) */
    int32_t level;               /* 1..13, 0 = unknown */
    const char* tas_path;        /* absolute, "" if none */
    uint32_t colour;
    const char* ball_order;      /* "ckid" (default), "retail:<seed>", "table:..." (design 8.1) */
    const char* notes;
    int64_t frames;
    uint64_t version;            /* raised by every change of the frames (edits, undo, redo), the level, the ball
                                    order or a quirk: a trace of an older version is stale */
    double game_time_ms;         /* sum of the deltas */
    uint32_t unknown_keys;       /* key bits above BTS_KEY_ENTER present anywhere in the record */
    int32_t modified;            /* frames changed since loaded or saved */
    /* A custom map: a level file (.nmo) the engines load into the level slot instead of the slot's own file; the
     * slot still decides the start ball, the sky, the music and the level bonus. Set with bts_record_set "map". */
    const char* map_path;        /* absolute; "" = the original level */
    const char* map_hash;        /* sha256 (hex) of the file when it was chosen; "" without a map */
    int32_t map_state;           /* bts_map_state: is the file there with that content now (checked again when its
                                    size or time moved) */
    int32_t reserved;
} bts_record_info;

/* Reads a legacy .tas (design 6.1). The record's name is the file stem, made unique. The record keeps this file as its
 * .tas path, so bts_project_save rewrites it if the frames changed; set "tas" with bts_record_set to save elsewhere.
 * If another record of the project already uses the file, the new record has no path until bts_project_save gives it
 * one. level is 0..13 (BTS_E_ARG). BTS_E_FORMAT if the file is malformed or a delta is NaN, infinite or negative. */
BTS_API bts_status bts_record_import_tas(bts_project* project, const char* tas_path, int32_t level, bts_record_id* out);
/* Reads raw frames (8 bytes each, no header), as engine/tools/tas_raw.py writes them. Checked as
 * bts_record_import_tas checks a .tas. */
BTS_API bts_status bts_record_import_raw(bts_project* project, const char* raw_path, int32_t level, bts_record_id* out);
/* A new record of frame_count frames at the given rate (fps) with no keys. BTS_E_ARG if the rate's delta is not a
 * positive, finite float or level is not 0..13; BTS_E_RANGE past 2^25 frames, the most a .tas holds (no edit makes a
 * record longer).
 * Record names (here and on import) are made unique, and , / \ : * ? " < > | and control characters become _. */
BTS_API bts_status bts_record_create(bts_project* project, const char* name, int32_t level, int64_t frame_count,
                                     double rate, bts_record_id* out);
/* Drops the history steps that touch the record. BTS_E_BUSY inside bts_edit_begin / bts_edit_end. */
BTS_API bts_status bts_record_remove(bts_project* project, bts_record_id record);
/* Writes a legacy .tas (zlib level 9). Does not change the record's own path. A file another record of the project
 * uses is refused (BTS_E_ARG). */
BTS_API bts_status bts_record_export_tas(bts_project* project, bts_record_id record, const char* tas_path);
BTS_API bts_status bts_record_export_raw(bts_project* project, bts_record_id record, const char* raw_path);

BTS_API int32_t bts_project_record_count(const bts_project* project);
BTS_API bts_record_id bts_project_record_at(const bts_project* project, int32_t index);  /* 0 if out of range */
BTS_API bts_status bts_record_find(const bts_project* project, const char* name, bts_record_id* out);
BTS_API bts_status bts_record_info_get(const bts_project* project, bts_record_id record, bts_record_info* out);
/* Record properties: name, level (plain digits 0..13), colour ("#rrggbb"), ball_order, notes, tas (a path). level,
 * colour and ball_order are edits: one undo step each (or part of the open group), labelled "level", "colour" and
 * "ball order"; name, notes and tas are not undoable. A name with any of the characters above, and a tas path another
 * record uses, are refused (BTS_E_ARG). Changing level or ball_order raises the version: sessions re-simulate from
 * frame 0. */
BTS_API bts_status bts_record_set(bts_project* project, bts_record_id record, const char* key, const char* value);

/* Quirks: the engine's accuracy switches, set per record (docs/engine.md 10). A switch is 0 or 1; a count is a number
 * in min_value..max_value. A locked quirk is always on and only listed, with the reason. The list is fixed for the
 * library: index 0..bts_quirk_count() - 1, the same order every call. The strings are static. */
enum bts_quirk_kind { BTS_QUIRK_SWITCH = 0, BTS_QUIRK_COUNT = 1 };
typedef struct bts_quirk_info {
    const char* id;              /* stable; the project file's and the CLI's name, e.g. "orig_random" */
    const char* name;            /* a short label */
    const char* name_zh;         /* the label in Chinese */
    int32_t kind;                /* bts_quirk_kind */
    int32_t default_value;
    int32_t min_value;
    int32_t max_value;
    int32_t locked;              /* 1: always on, cannot be set */
    uint32_t backends;           /* bit (1 << bts_backend) for each backend it applies to */
    const char* locked_reason;   /* why it is locked; "" if not */
    const char* description;     /* one line: what it does */
    const char* basis;           /* one line: why the default, and what is assumption */
} bts_quirk_info;
BTS_API int32_t bts_quirk_count(void);
BTS_API bts_status bts_quirk_at(int32_t index, bts_quirk_info* out);
/* A record's value of a quirk (a locked one reads 1). BTS_E_ARG for an unknown id. */
BTS_API bts_status bts_record_quirk_get(const bts_project* project, bts_record_id record, const char* id,
                                        int32_t* value);
/* Sets a record's quirk. An edit: one undo step (or part of the open group), labelled "quirk <id>"; setting the value
 * the record has adds none. It raises the version, so sessions re-simulate the record from frame 0, and an engine
 * serves only runs with the quirks it was loaded with. BTS_E_ARG for an unknown or locked id or a value out of range. */
BTS_API bts_status bts_record_quirk_set(bts_project* project, bts_record_id record, const char* id, int32_t value);

/* The frame array. The view is valid until the record changes. */
BTS_API bts_status bts_record_frames(const bts_project* project, bts_record_id record, const bts_frame** frames,
                                     int64_t* count);

/* Derived tracks (design 7.1). A clip is a run of frames where one key is held. */
typedef struct bts_clip {
    int64_t first;
    int64_t count;
} bts_clip;
typedef struct bts_rate_run {
    int64_t first;
    int64_t count;
    float delta_ms;
    uint32_t reserved;
} bts_rate_run;
/* key: a bit index 0..31 (BTS_KEY_UP is bit 0). */
BTS_API bts_status bts_record_clips(const bts_project* project, bts_record_id record, int32_t key,
                                    const bts_clip** clips, int64_t* count);
BTS_API bts_status bts_record_rate_runs(const bts_project* project, bts_record_id record, const bts_rate_run** runs,
                                        int64_t* count);
/* The delta of a rate (fps): (float)(1000 / rate). 132 gives 7.5757575 ms. */
BTS_API float bts_rate_delta(double rate);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Editing (design 7.2). Each call is one undo step, unless inside bts_edit_begin / bts_edit_end.                    */
/* An edit that changes nothing adds no undo step and returns BTS_OK. An edit that would make the record longer     */
/* than 2^25 frames fails with BTS_E_RANGE.                                                                          */
/* ---------------------------------------------------------------------------------------------------------------- */

enum bts_move_mode {
    BTS_MOVE_OVERWRITE = 0,  /* only this key's states change; the record keeps its length */
    BTS_MOVE_RIPPLE = 1      /* frames are inserted or removed; every key and later frame shifts */
};
enum bts_rate_mode {
    BTS_RATE_KEEP_FRAMES = 0,     /* key runs keep their frame counts; game time changes */
    BTS_RATE_KEEP_GAME_TIME = 1,  /* key edges move to the nearest frame of the new rate (lossy when it drops) */
    BTS_RATE_ASK = 2              /* paste only: fail with BTS_E_RATE_MISMATCH if the rates differ */
};
/* Track masks for copy and paste: key bits as in bts_frame.keys, plus the delta (rate) track. Paste writes only the
 * editable key bits of the mask, except that a ripple paste of BTS_TRACK_ALL inserts the copied frames whole. */
#define BTS_TRACK_DELTA 0x80000000u
#define BTS_TRACK_KEYS 0x7FFFFFFFu
#define BTS_TRACK_ALL 0xFFFFFFFFu
/* Key bits users may edit (unknown bits are kept but not editable). */
#define BTS_KEYS_EDITABLE 0x1FFu

/* What a rate change did to the key edges and the record. */
typedef struct bts_rate_report {
    int64_t old_frames;      /* of the range */
    int64_t new_frames;
    double old_time_ms;      /* game time of the range */
    double new_time_ms;
    int32_t edges;           /* key edges inside the range */
    int32_t edges_moved;     /* edges whose game time changed */
    int32_t edges_lost;      /* edges merged away (a clip shorter than a new frame vanished) */
    int32_t reserved;
    double max_shift_ms;     /* the largest change of an edge's game time */
} bts_rate_report;

BTS_API bts_status bts_edit_begin(bts_project* project, const char* label);
BTS_API bts_status bts_edit_end(bts_project* project);
/* Closes the open group (every nesting level) and undoes its changes, for example to cancel a drag. It adds no undo
 * step and leaves the redo steps as they were. */
BTS_API bts_status bts_edit_abort(bts_project* project);

/* keys = (keys & ~mask) | (value & mask) on [first, first + count). mask must be within BTS_KEYS_EDITABLE. */
BTS_API bts_status bts_edit_set_keys(bts_project* project, bts_record_id record, int64_t first, int64_t count,
                                     uint32_t mask, uint32_t value);
/* Overwrites [first, first + count) with src (deltas and keys). Every delta must be finite and >= 0 (BTS_E_ARG). */
BTS_API bts_status bts_edit_set_frames(bts_project* project, bts_record_id record, int64_t first, int64_t count,
                                       const bts_frame* src);
/* Inserts count frames before frame `at` (at == frames appends). src NULL = frames with no keys and the delta of the
 * frame before `at` (or after it, or the project's default rate). src deltas are checked as in bts_edit_set_frames. */
BTS_API bts_status bts_edit_insert_frames(bts_project* project, bts_record_id record, int64_t at, int64_t count,
                                          const bts_frame* src);
BTS_API bts_status bts_edit_delete_frames(bts_project* project, bts_record_id record, int64_t first, int64_t count);
/* Moves the clip of `key` that starts at run_start by delta frames.
 *  overwrite: the clip's frames are cleared and set again delta frames away; it must stay inside the record.
 *  ripple: delta > 0 inserts delta frames before the clip (copies of the frame before it, with `key` released);
 *          delta < 0 removes -delta frames before the clip (they must not hold `key`). */
BTS_API bts_status bts_edit_move_run(bts_project* project, bts_record_id record, int32_t key, int64_t run_start,
                                     int64_t delta, int32_t mode);
/* Moves a clip edge of `key`: edge is the frame where the key changes state (frame edge - 1 differs from frame edge).
 * Outside the record the key counts as released, so 0 is an edge when frame 0 holds the key and `frames` when the
 * last frame does.
 *  overwrite: the frames the edge passes over take the state of the side it moves away from;
 *  ripple: delta > 0 inserts delta copies of frame edge - 1 at edge (at edge 0: of frame 0 with `key` released);
 *          delta < 0 removes frames [edge + delta, edge). */
BTS_API bts_status bts_edit_move_edge(bts_project* project, bts_record_id record, int32_t key, int64_t edge,
                                      int64_t delta, int32_t mode);
/* Clip splits (the Timeline's razor). split != 0: the clip of `key` holding frames frame - 1 and frame is split
 * there into two clips (BTS_E_NOT_FOUND unless both hold the key; a split already there changes nothing); split == 0:
 * the split at frame goes and the two clips join (BTS_E_NOT_FOUND without one). bts_record_clips lists the clips of a
 * split run apiece; bts_edit_move_run moves one of them alone, and bts_edit_move_edge at a split moves the split
 * inside the run (overwrite) or grows / shrinks the clip before it (ripple). The splits follow the frames through
 * every edit and the undo history, are saved with the project ("cuts"), and do not change a run (no record version). A
 * split is dropped when an edit leaves it without the key held on both sides, or removes or resamples the frames
 * around it. */
BTS_API bts_status bts_edit_split(bts_project* project, bts_record_id record, int32_t key, int64_t frame, int32_t split);
/* Sets the delta of [first, first + count) to bts_rate_delta(rate), which must be a positive, finite float
 * (BTS_E_ARG). report may be NULL. */
BTS_API bts_status bts_edit_set_rate(bts_project* project, bts_record_id record, int64_t first, int64_t count,
                                     double rate, int32_t mode, bts_rate_report* report);
/* A dry run of bts_edit_set_rate: the report it would give, with the same checks and errors; the record, the history
 * and the sessions are not touched. */
BTS_API bts_status bts_edit_rate_report(const bts_project* project, bts_record_id record, int64_t first, int64_t count,
                                        double rate, int32_t mode, bts_rate_report* report);

/* The clipboard belongs to the project. copy takes the frames of [first, first + count) and the track mask. */
BTS_API bts_status bts_edit_copy(bts_project* project, bts_record_id record, int64_t first, int64_t count,
                                 uint32_t tracks);
/* cut: copy, then (tracks == BTS_TRACK_ALL) delete the frames, or (a subset) release those keys. */
BTS_API bts_status bts_edit_cut(bts_project* project, bts_record_id record, int64_t first, int64_t count,
                                uint32_t tracks);
/* Pastes the clipboard at frame `at`.
 *  BTS_MOVE_OVERWRITE: the clipboard's tracks replace those tracks of the frames from `at` (the record grows if the
 *                      clip runs past its end);
 *  BTS_MOVE_RIPPLE:    new frames are inserted at `at` (tracks outside the clipboard: no keys, the delta at `at`).
 * When the clipboard has no delta track and its rate differs from the target's delta at `at`, rate_mode decides:
 * KEEP_FRAMES pastes frame for frame, KEEP_GAME_TIME resamples the clip to the target rate first (report filled),
 * ASK fails with BTS_E_RATE_MISMATCH. report may be NULL. */
BTS_API bts_status bts_edit_paste(bts_project* project, bts_record_id record, int64_t at, int32_t mode,
                                  int32_t rate_mode, bts_rate_report* report);
BTS_API bts_status bts_clipboard_info(const bts_project* project, int64_t* frames, uint32_t* tracks, float* delta_ms);

/* Joins the newest undo step to the one before it, as one step labelled `label`, for an edit made of several calls
 * across UI frames (a key paint) without holding a group open. BTS_E_NOTHING with fewer than two undo steps,
 * BTS_E_BUSY inside bts_edit_begin / bts_edit_end. */
BTS_API bts_status bts_edit_merge_last(bts_project* project, const char* label);
BTS_API bts_status bts_edit_undo(bts_project* project);
BTS_API bts_status bts_edit_redo(bts_project* project);
/* Sizes of the history and the labels of the next undo and redo steps ("" if none). Any pointer may be NULL. */
BTS_API bts_status bts_edit_history(const bts_project* project, int32_t* undo_steps, int32_t* redo_steps,
                                    const char** undo_label, const char** redo_label);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Markers (named frames of a record; undoable; they move with inserted and deleted frames)                         */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_marker {
    int32_t id;
    bts_record_id record;
    int64_t frame;
    const char* name;
    uint32_t colour;
    uint32_t reserved;
} bts_marker;

BTS_API bts_status bts_marker_add(bts_project* project, bts_record_id record, int64_t frame, const char* name,
                                  uint32_t colour, int32_t* id_out);
BTS_API bts_status bts_marker_remove(bts_project* project, int32_t id);
/* name NULL keeps the name. */
BTS_API bts_status bts_marker_update(bts_project* project, int32_t id, int64_t frame, const char* name,
                                     uint32_t colour);
/* Markers of one record (record 0 = all), sorted by frame. */
BTS_API bts_status bts_marker_list(const bts_project* project, bts_record_id record, const bts_marker** markers,
                                   int32_t* count);

/* Map marks: points on a level's map. Adding and removing one is an edit (one undo step, "add map mark" /
 * "remove map mark"). */
typedef struct bts_map_mark {
    int32_t id;
    int32_t level;
    float pos[3];
    uint32_t reserved;
    const char* name;
    const char* kind;            /* free form, e.g. "keypoint" */
} bts_map_mark;
BTS_API bts_status bts_map_mark_add(bts_project* project, int32_t level, const float pos[3], const char* name,
                                    const char* kind, int32_t* id_out);
BTS_API bts_status bts_map_mark_remove(bts_project* project, int32_t id);
BTS_API bts_status bts_map_mark_list(const bts_project* project, int32_t level, const bts_map_mark** marks,
                                     int32_t* count);  /* level 0 = all */

/* Colour rules: how the map colours a route by a channel (design 12.2). One rule per channel. */
typedef struct bts_colour_rule {
    const char* channel;
    const char* palette;         /* "viridis", "turbo", "diverging", "grey" */
    double range_min;
    double range_max;            /* min == max: automatic */
} bts_colour_rule;
BTS_API bts_status bts_colour_rule_set(bts_project* project, const char* channel, const char* palette, double range_min,
                                       double range_max);
BTS_API bts_status bts_colour_rule_remove(bts_project* project, const char* channel);
BTS_API bts_status bts_colour_rule_list(const bts_project* project, const bts_colour_rule** rules, int32_t* count);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Sessions: engines, runs and the scheduler (design 8.2, 8.3)                                                      */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_session bts_session;
typedef struct bts_trace bts_trace;
typedef struct bts_level bts_level;

enum bts_backend { BTS_BACKEND_X87SOFT = 0, BTS_BACKEND_PHYS2002 = 1 };

typedef struct bts_session_options {
    uint32_t struct_size;
    int32_t backend;             /* bts_backend */
    const char* engine_path;     /* NULL = the engine rule: setting engine.<backend>, else the bundled engine */
    const char* game_root;       /* NULL = settings game_root.<backend> */
    const char* scratch_dir;     /* NULL = settings scratch_dir, else <temp>/btstudio */
    const char* const* engine_args;  /* extra arguments appended to every engine command line */
    int32_t engine_arg_count;
    int32_t pool_size;           /* runs at once; 0 = settings pool_size */
    int32_t spare;               /* 0 = keep one booted spare engine (default), -1 = none */
    int32_t debounce_ms;         /* delay before an edit restarts a run; 0 = 30 */
    int32_t load_timeout_ms;     /* launch, HELLO and LOAD; 0 = 120000 */
    int32_t stall_timeout_ms;    /* no progress while frames or a batch run's end are outstanding; 0 = 20000 */
    /* Snapshots: an engine that keeps them holds the whole world of every interval of game time in its memory while it
     * plays, and after an edit behind the playhead the record continues from the newest one at or before the edit
     * instead of being played again from frame 0 (bts_session_snapshots). They end with their engine. Only the
     * x87-soft backend's engines keep them, never the 2002-physics backend's. A caller whose struct_size ends before
     * these fields gets 0 for both, the settings. */
    int32_t snapshot_interval_ms;  /* game time between two; 0 = the setting snapshots, -1 = off */
    int32_t snapshot_memory_mb;    /* the most they take in one engine's memory; 0 = the setting snapshot_memory_mb */
} bts_session_options;

enum bts_priority {
    BTS_PRIORITY_EDITING = 0,    /* the record being edited (every edit raises its record to this) */
    BTS_PRIORITY_VIEW = 1,       /* records the view or the dashboard shows */
    BTS_PRIORITY_COMPARE = 2,
    BTS_PRIORITY_BACKGROUND = 3
};

enum bts_sim_flags {
    /* The run waits at the end of the input instead of ending, so frames appended or edited ahead of the playhead
     * play without a restart. It ends only at LevelFinish / GameOver, by bts_session_cancel, or when the pool needs
     * its engine after it caught up (BTS_NOTICE_CAUGHT_UP). */
    BTS_SIM_LIVE = 1u << 0,
    BTS_SIM_NO_STOP_AT_FINISH = 1u << 1,  /* play the input past LevelFinish */
    BTS_SIM_NO_STOP_AT_GAMEOVER = 1u << 2,
    /* A view opened with share is about to show the record: the run waits for that view's engine for some polls. */
    BTS_SIM_VIEWED = 1u << 3
};

/* Opens a session on a project. The session follows the project's edits: a record it simulates is re-simulated
 * after every edit (debounced), and edits ahead of a running engine's playhead go to that engine directly.
 * BTS_E_NOT_FOUND when no engine resolves (the message names the setting and the bundled path looked at); an engine
 * path that resolves to a missing file, or a missing game folder, fails the runs instead (BTS_NOTICE_ENGINE_ERROR). */
BTS_API bts_status bts_session_open(bts_project* project, const bts_session_options* options, bts_session** out);
/* Cancels every run and stops the engines this session started (BYE, then kill by PID after a timeout). */
BTS_API void bts_session_close(bts_session* session);

/* Asks for a trace of the record's current version. Runs start in priority order as engines free up. */
BTS_API bts_status bts_session_simulate(bts_session* session, bts_record_id record, int32_t priority, uint32_t flags);
/* Stops the record's run (its partial trace is kept) and stops following its edits until simulate is called again. */
BTS_API bts_status bts_session_cancel(bts_session* session, bts_record_id record);

enum bts_notice_kind {
    BTS_NOTICE_TRACE = 1,        /* frames [first, first + count) of the record are ready */
    BTS_NOTICE_RUN_STARTED = 2,  /* code = run id; first = the frame the run starts at: 0, or s when it continues from
                                    a snapshot (BTS_NOTICE_RESTORED came before it). TRACE notices of the run start
                                    there; the frames before it are the cache's */
    BTS_NOTICE_RUN_FINISHED = 3, /* code = bts_end_reason, first = frames played; text = error if any */
    BTS_NOTICE_CAUGHT_UP = 4,    /* a live run has played all its input (first = frames) */
    BTS_NOTICE_INVALIDATED = 5,  /* frames from first on are stale (an edit behind the playhead) */
    BTS_NOTICE_DETERMINISM = 6,  /* a re-simulated frame before the edit point differs from the cache: first = frame,
                                    text names the first differing field. Never ignored: the trace takes the new run.
                                    code = 1 when the check of a run that continued from a snapshot found it (the
                                    frames after the state, the engine's own check after the restore, the run's hash, or
                                    the re-check from frame 0, bts_session_verify): snapshots are then off for that
                                    record for the rest of the session. code = 0 otherwise. */
    BTS_NOTICE_ENGINE_ERROR = 7, /* text = the error; the run ended early and keeps its partial trace */
    BTS_NOTICE_LEVEL = 8,        /* code = level: its data is ready (bts_level_get) */
    BTS_NOTICE_LOG = 9,          /* code = 0 debug, 1 info, 2 warn, 3 error; text = the line */
    BTS_NOTICE_EDIT_AHEAD = 10,  /* an edit at frame first went to the running engine without a restart */
    BTS_NOTICE_RESTORED = 11,    /* after an edit the record's engine went back to its snapshot at frame first; the
                                    run that follows plays from there. code = the restore's time in microseconds */
    BTS_NOTICE_RESTORE_REFUSED = 12  /* a restore was asked for and did not happen: first = the frame asked for,
                                        code = bts_restore_failure, text = the reason. The record is played again
                                        from frame 0, and nothing else is needed */
};

enum bts_restore_failure {
    BTS_RESTORE_FAILURE_REFUSED = 1,    /* the engine refused; nothing changed in it */
    BTS_RESTORE_FAILURE_LOST = 2,       /* the engine began the restore and failed, or its check after it differed */
    BTS_RESTORE_FAILURE_NO_ANSWER = 3   /* the engine did not answer in time or ended */
};

typedef struct bts_notice {
    int32_t kind;                /* bts_notice_kind */
    bts_record_id record;        /* 0 for session-wide notices */
    int64_t first;
    int64_t count;
    int32_t code;
    uint32_t reserved;
    const char* text;            /* "" if none; valid until the next poll */
} bts_notice;

enum bts_snapshot_check {
    BTS_SNAPSHOT_CHECK_NONE = 0,    /* the current version has not been re-checked */
    BTS_SNAPSHOT_CHECK_PENDING = 1, /* a re-check from frame 0 is waiting for an engine or running */
    BTS_SNAPSHOT_CHECK_PASSED = 2,  /* the re-check played the current version from frame 0 and found every frame,
                                        every event and the run's end equal */
    BTS_SNAPSHOT_CHECK_FAULT = 3    /* the re-check differed (BTS_NOTICE_DETERMINISM, code 1): snapshots are off for
                                        this record for the rest of the session */
};

typedef struct bts_snapshot_info {
    uint32_t struct_size;
    int32_t enabled;             /* 1 when the record's runs keep and use snapshots in this session: the session has
                                    them on, its engines keep them, and no fault turned them off for this record */
    int32_t states;              /* snapshots its engine holds now that fit the record */
    int32_t restores;            /* runs of this record that continued from a snapshot, this session */
    int32_t refusals;            /* restores that did not happen (BTS_NOTICE_RESTORE_REFUSED), this session */
    int32_t check;               /* bts_snapshot_check of the current version */
    uint64_t bytes;              /* the memory the engine's snapshots take */
    int64_t oldest_frame;        /* the first and the last of them; -1 if none */
    int64_t newest_frame;
    int64_t last_restore_frame;  /* the frame of the last restore; -1 if none */
    double last_restore_ms;      /* its time; -1 if none */
    const char* last_refusal;    /* the reason of the last refusal; "" if none. Valid until the next poll */
} bts_snapshot_info;

/* The record's snapshots in this session (set out->struct_size first). A record that was never simulated, a session
 * with snapshots off, and the 2002-physics backend give enabled 0 and no states. */
BTS_API bts_status bts_session_snapshots(bts_session* session, bts_record_id record, bts_snapshot_info* out);
/* The frames of the record's snapshots an edit could continue from now, ascending: those its engine holds, without the
 * ones an edit since made wrong. None when the session keeps no snapshots, the backend or the engine keeps none, the
 * record has no engine now (the session keeps snapshot_homes idle ones), or a fault turned the record's snapshots
 * off. *count is always their number; the first min(*count, capacity) are written to frames (which may be NULL when capacity is 0), so a
 * count above capacity says how large a buffer to pass. BTS_E_ARG when count is NULL, capacity is negative, or frames
 * is NULL with a capacity above 0. */
BTS_API bts_status bts_session_snapshot_frames(bts_session* session, bts_record_id record, int64_t* frames,
                                                int32_t capacity, int32_t* count);
/* Re-checks the record's current version: plays it again from frame 0 on a fresh engine without snapshots, as soon as
 * an engine is free, and compares every frame, every event and the run's end with the trace. The session also does this
 * by itself, when it is idle, for a complete version reached through a snapshot. The result is the check field of
 * bts_session_snapshots; a difference also raises BTS_NOTICE_DETERMINISM with code 1. An edit of the record cancels
 * the check. BTS_E_NOT_READY when the current version has no complete trace yet; BTS_E_UNSUPPORTED when the session
 * keeps no snapshots. */
BTS_API bts_status bts_session_verify(bts_session* session, bts_record_id record);

/* ---- What the session runs with, and its engine processes now (an inspector's view; nothing here changes a run) -- */

typedef struct bts_session_info {
    uint32_t struct_size;
    int32_t backend;                  /* bts_backend */
    int32_t pool_size;                /* runs at a time */
    int32_t spare;                    /* 1: one engine is kept loaded ahead of the next run */
    int32_t snapshot_interval_ms;    /* game time between snapshots; 0: the session keeps none */
    int32_t snapshot_homes;          /* idle engines kept with their record's snapshots, at most */
    uint64_t snapshot_budget_bytes;  /* the most the snapshots of one engine take */
    uint64_t snapshot_bytes;         /* what the snapshots of all the session's engines take now */
    int32_t snapshot_count;          /* and their number */
    int32_t reserved;
    const char* engine_path;          /* as the session resolved them when it opened; valid while it is open */
    const char* game_root;
    const char* scratch_dir;
} bts_session_info;
/* What the session read when it opened (set out->struct_size first). A setting changed since then is not in it. */
BTS_API bts_status bts_session_get_info(bts_session* session, bts_session_info* out);

enum bts_engine_role {
    BTS_ENGINE_ROLE_RUN = 1,          /* plays a record's run */
    BTS_ENGINE_ROLE_HOME = 2,         /* holds a record's snapshots between runs */
    BTS_ENGINE_ROLE_SPARE = 3,        /* loaded ahead of the next run */
    BTS_ENGINE_ROLE_CHECK = 4,        /* plays a record again from frame 0 (bts_session_verify) */
    BTS_ENGINE_ROLE_ENDING = 5,       /* retired: told to end, its process not gone yet */
    BTS_ENGINE_ROLE_VIEW = 6,         /* a game view's render engine: the exact pictures */
    BTS_ENGINE_ROLE_VIEW_SPARE = 7,   /* a game view's: loaded ahead */
    BTS_ENGINE_ROLE_VIEW_PREVIEW = 8  /* a game view's: the posed previews */
};
enum bts_engine_activity {
    BTS_ENGINE_STARTING = 1,   /* the process is starting: it has not said hello yet */
    BTS_ENGINE_LOADING = 2,    /* loading the level */
    BTS_ENGINE_PLAYING = 3,    /* playing a run */
    BTS_ENGINE_RESTORING = 4,  /* going back to a snapshot */
    BTS_ENGINE_WAITING = 5,    /* loaded and waiting for a run */
    BTS_ENGINE_ENDED = 6       /* its process ended or failed */
};
typedef struct bts_engine_state {
    int32_t role;           /* bts_engine_role */
    int32_t activity;       /* bts_engine_activity */
    int32_t level;          /* the level it is loaded with */
    bts_record_id record;   /* the record it serves; 0 if none */
    uint64_t pid;           /* its process id; 0 before the process started */
    int64_t frame;          /* run, check: how far the engine has played the record, as of the last poll (a run that
                               continued from a snapshot starts at that state); view: the last frame its run has
                               written; -1 otherwise */
    int64_t frames;         /* run, check: the record's frames; -1 otherwise */
    int32_t states;         /* snapshots it holds */
    uint32_t reserved;
    uint64_t state_bytes;   /* their size, as the budget counts it */
    uint64_t memory_bytes;  /* the process's private memory now (Windows: private bytes; Linux: resident set);
                               0 when unknown, and for a process that ended */
    const char* build;      /* its build string; "" before it said hello. Valid until the next call for the same
                               session or view */
} bts_engine_state;
/* The session's engine processes now: the runs, the idle homes, the spare, the re-check and those still ending.
 * *count is always their number; the first min(*count, capacity) are written to out (which may be NULL when capacity
 * is 0). Reads each process's memory from the operating system: call it a few times a second, not every frame. */
BTS_API bts_status bts_session_engines(bts_session* session, bts_engine_state* out, int32_t capacity, int32_t* count);

/* Merges the engines' results into the traces, starts due runs and returns up to max notices (*count of them).
 * Call it often (once per UI frame, or in a wait loop). Notices that do not fit stay for the next call. */
BTS_API bts_status bts_session_poll(bts_session* session, bts_notice* out, int32_t max, int32_t* count);
/* Blocks until a notice is waiting or a scheduled run is due that the next poll can start (the pool has room, or holds
 * a live run that has caught up, which that poll releases), for at most timeout_ms. BTS_E_TIMEOUT if nothing came.
 * Call bts_session_poll after it. */
BTS_API bts_status bts_session_wait(bts_session* session, int32_t timeout_ms);
/* 1 while any run is running or waiting to start, else 0. */
BTS_API int32_t bts_session_busy(bts_session* session);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Game view (design 10, docs/core.md "Game view"): pictures of one record from the render engine                    */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_view bts_view;

typedef struct bts_view_options {
    uint32_t struct_size;
    const char* engine_path;     /* NULL = the engine rule: setting engine.render, else the bundled engine */
    const char* game_root;       /* NULL = settings game_root.x87soft */
    const char* scratch_dir;     /* NULL = settings scratch_dir, else <temp>/btstudio */
    int32_t width, height;       /* the picture, 4:3 (the game's shape; another is BTS_E_ARG); 0 = 960 x 720 */
    const char* const* engine_args;  /* extra arguments for the render engine */
    int32_t engine_arg_count;
    int32_t spare;               /* 0 = keep one booted render engine for the next replay (default), -1 = none */
    int32_t preview;             /* 0 = posed previews while an exact picture is on its way (default), -1 = none */
    int32_t cache;               /* exact pictures kept for going back to them; 0 = 16 */
    int32_t load_timeout_ms;     /* launch, HELLO and LOAD; 0 = 120000 */
    int32_t hang_timeout_ms;     /* the exact engine fails when it owes frames and has not moved for this long of
                                    polling (each poll counts at most 1 s); 0 = 60000 */
    /* 0: the render run ends at LevelFinish (and the SR tail), and a target after it is PAST_END. 1: it plays the
     * input past LevelFinish (a GameOver still ends it), so frames appended after the finish show what the game does
     * then, its score tally among them (the Game View's play after the finish, docs/gui.md). */
    int32_t past_finish;
    /* 1: one engine for the record shown, the view's render engine: it also makes the trace of the session given to
     * bts_view_poll, when that session is x87-soft and keeps snapshots (docs/core.md "One engine"). Then
     * bts_view_set_target only notes the target and bts_view_poll does the rest. */
    int32_t share;
} bts_view_options;

enum bts_view_target_flags {
    BTS_VIEW_FOLLOW = 1u << 0    /* playback: the target moves forward with the playhead; no previews */
};

enum bts_view_state {
    BTS_VIEW_IDLE = 0,           /* no target */
    BTS_VIEW_STARTING = 1,       /* the render engine boots and loads */
    BTS_VIEW_SEEKING = 2,        /* it plays towards the target (progress) */
    BTS_VIEW_READY = 3,          /* the picture is the target's exact one */
    BTS_VIEW_PAST_END = 4,       /* the target lies after the run's end (LevelFinish or GameOver): the picture is the
                                    run's last frame (flagged OLD), or none if that replay gave none */
    BTS_VIEW_FAILED = 5          /* the render engine failed; message says why. A new record or version retries, and
                                    so does a seek (any move of the target after a hang) */
};

enum bts_view_picture_flags {
    BTS_VIEW_EXACT = 1u << 0,      /* simulated and rendered by the engine at this frame */
    BTS_VIEW_PREVIEW = 1u << 1,    /* posed from a trace record: ball and camera only; bodies, HUD and effects are
                                      another frame's (design 10.3) */
    BTS_VIEW_OLD = 1u << 2,        /* not the target's: the last picture shown, until the target's comes, or (PAST_END)
                                      the run's last frame */
    BTS_VIEW_UNCHECKED = 1u << 3,  /* the session has no trace of this record version up to this frame yet */
    BTS_VIEW_MISMATCH = 1u << 4    /* the render run differs from the session's trace (mismatch_frame, _field) */
};

typedef struct bts_view_status {
    uint32_t struct_size;
    int32_t state;               /* bts_view_state */
    int32_t progress;            /* per mille of the way from frame 0 to the frame to draw (SEEKING): the target, or
                                    past the run's end its last frame */
    int32_t reserved;
    int64_t target;
    int64_t engine_frame;        /* the frame the exact engine last played, -1 before frame 0 */
    const char* message;         /* FAILED: the reason; else "" */
    const char* engine_build;    /* HELLO build string of the render engine */
    int64_t mismatch_frame;      /* first frame where the render run differs from the trace, -1 if none */
    const char* mismatch_field;  /* the first differing field there */
    double last_seek_ms;         /* wall time from the last target change to its exact picture; -1 before one */
    /* The picture (rgba NULL if none yet): RGBA8, alpha 255, row 0 at the top; valid until the next poll or close. */
    const uint8_t* rgba;
    int32_t width, height, stride;
    uint32_t flags;              /* bts_view_picture_flags */
    int64_t frame;               /* the frame it shows */
    uint64_t serial;             /* raised whenever the picture or its flags change */
    /* The view's last start of a run that replays or restores toward a frame, and why ("" before one); event_serial
     * is raised with each. For a log: they happen at a seek, an edit, a failure, or a fault found in a restore. */
    const char* event;
    uint64_t event_serial;
} bts_view_status;

/* Checks the render engine (BTS_E_NOT_FOUND with the reason when none resolves or it is not there). Nothing starts until the
 * first target. The view is independent of sessions and projects: they are passed to the calls that use them. */
BTS_API bts_status bts_view_open(const bts_view_options* options, bts_view** out);
/* Stops the render engines (quit, BYE, then by handle). */
BTS_API void bts_view_close(bts_view* view);
/* Asks for the picture of the record's frame (clamped to the record). The record, its version (edits), level, quirks
 * and ball order define the render run: a change restarts it. Never waits. */
BTS_API bts_status bts_view_set_target(bts_view* view, bts_project* project, bts_record_id record, int64_t frame,
                                       uint32_t flags);
/* Takes the engines' output and fills *out (set out->struct_size first). The session (may be NULL) is the one whose
 * trace of the record the render run is checked against: pass the current one on every poll. Its backend decides what
 * is compared (every field; against a phys2002 session the clock before the reset, frame 0's ivp_time, is left out:
 * the render engine is x87-soft), and a session other than the last poll's (a restart, a backend switch, NULL) starts
 * the check over, mismatch_frame included. Never waits. */
BTS_API bts_status bts_view_poll(bts_view* view, bts_session* session, bts_view_status* out);
/* A ghost ball of a Game View: another record's ball drawn into the pictures, translucent, lit in `colour` with its
 * own texture faintly over it (the Compare workspace's compared records, docs/gui.md). */
typedef struct bts_ghost {
    int32_t ball_type;           /* bts_ball_type; 0: none (the slot is empty) */
    uint32_t colour;             /* 0xRRGGBB */
    float matrix[12];            /* the ball's world matrix, as bts_trace_record.ball_matrix */
} bts_ghost;
/* The ghosts drawn into the view's pictures from now on (at most 8; more are left out; count 0: none). The picture
 * of a frame counts as exact only when it was drawn with the ghosts set last: a change draws the target again (the
 * render engine draws it at once when it waits at that frame; else a restore or a replay). Call it before
 * bts_view_set_target for the frame the ghosts belong to. */
BTS_API bts_status bts_view_set_ghosts(bts_view* view, const bts_ghost* ghosts, int32_t count);
/* The Game View's own camera. The game's own camera never moves for it: traces and snapshots are as without. As with
 * the ghosts, a change draws the target again. */
enum bts_view_camera_mode {
    BTS_CAMERA_GAME = 0,   /* the game's camera */
    BTS_CAMERA_ORBIT = 1,  /* the game camera's place turned about the ball by yaw (degrees about the world's up; + turns
                              the view to the right) and pitch (degrees; + looks down more steeply; the engine cuts it
                              short of 80 degrees down or up), at distance times the game camera's distance (0.2 to 8) */
    BTS_CAMERA_FREE = 2    /* a camera at pos looking along yaw (degrees, 0 = +z, 90 = +x) and pitch (degrees below the
                              horizontal, -89 to 89); distance unused */
};
typedef struct bts_view_camera {
    int32_t mode;          /* bts_view_camera_mode */
    float yaw, pitch, distance;
    float pos[3];          /* world, FREE */
} bts_view_camera;
/* camera NULL: the game's camera. */
BTS_API bts_status bts_view_set_camera(bts_view* view, const bts_view_camera* camera);
/* Bodies in the pictures (bts_view_probe.h, docs/core.md "Game view"): a pick names the physics body under a pixel of
 * an exact picture, and a watched body is reported with every exact picture the render engine draws: its pose, speed,
 * spin, contacts and the split of its last PSI's acceleration. Objects are the render engine's CK object ids. The
 * render engine's physics is x87-soft, whatever the session's backend. */
enum bts_view_pick_state {
    BTS_VIEW_PICK_NONE = 0,      /* no pick asked */
    BTS_VIEW_PICK_PENDING = 1,   /* asked; the render engine answers once it stands at the picture's frame */
    BTS_VIEW_PICK_DONE = 2,      /* kind, object and name are its answer (kind BTS_PICK_STALE: the engine had moved on) */
    BTS_VIEW_PICK_FAILED = 3     /* message says why */
};
typedef struct bts_view_pick_info {
    int32_t state;               /* bts_view_pick_state */
    int32_t kind;                /* bts_view_pick_kind */
    uint32_t object;             /* the body hit (0: none) */
    int32_t reserved;
    int64_t frame;               /* the frame of the picture picked */
    const char* name;            /* the body's name; valid until the next pick or close */
    const char* message;         /* FAILED: why */
} bts_view_pick_info;
/* A pick of the exact picture of frame (the one the last poll showed, READY) at picture pixel (x, y) from its top
 * left. Never waits: bts_view_pick_result gives the answer once it has come. */
BTS_API bts_status bts_view_pick(bts_view* view, int64_t frame, float x, float y);
BTS_API bts_status bts_view_pick_result(bts_view* view, bts_view_pick_info* out);
/* The bodies reported with the pictures from now on (at most BTS_VIEW_WATCHES; 0 entries ignored; count 0: none). As
 * a change of the ghosts, a change draws the target again. */
BTS_API bts_status bts_view_set_watch(bts_view* view, const uint32_t* objects, int32_t count);
/* The report of a watched body that came with the picture of the last poll (BTS_E_NOT_FOUND: none: not watched then,
 * a preview, or an engine that does not report bodies). */
BTS_API bts_status bts_view_body_get(bts_view* view, uint32_t object, bts_view_body* out);
/* A watched body's collision shape: points (x, y, z) in its core's space (the report's matrix places them) and
 * triangles (three point indices each); valid until the next call. BTS_E_NOT_FOUND until the engine has written it, and
 * for a sphere (the report's radius). */
BTS_API bts_status bts_view_body_shape(bts_view* view, uint32_t object, const float** points, int32_t* point_count,
                                       const uint16_t** triangles, int32_t* triangle_count);
/* Scripts (bts_view_script.h, docs/core.md "Game view"): the render engine answers requests about its world's Virtools
 * scripts (the scripts of an object or of the world, a script's graph) as JSON text, and reports the activity of the
 * watched scripts (which behaviors ran, are active, which inputs, outputs and links are set) and their parameters'
 * values with every exact picture. Ids are the render engine's CK object ids. One request at a time: a new one
 * replaces the one pending. */
enum bts_view_script_answer_state {
    BTS_VIEW_SCRIPT_NONE = 0,     /* nothing asked */
    BTS_VIEW_SCRIPT_PENDING = 1,  /* asked; the render engine answers between two ticks */
    BTS_VIEW_SCRIPT_DONE = 2,     /* status, frame and text are its answer */
    BTS_VIEW_SCRIPT_FAILED = 3    /* message says why */
};
typedef struct bts_view_script_answer {
    int32_t state;               /* bts_view_script_answer_state */
    int32_t status;              /* DONE: bts_view_script_status */
    int32_t kind;                /* the request's bts_view_script_request_kind */
    uint32_t arg;                /* the request's object or script */
    int64_t frame;               /* DONE: the frame the engine stood at */
    const char* text;            /* DONE, OK: the JSON answer (docs/engine.md 11.8), NUL-terminated; valid until the
                                    next request or close */
    int64_t bytes;
    const char* message;         /* FAILED: why */
} bts_view_script_answer;
/* kind LIST: arg an object id (0: every script); GRAPH: a script id. */
BTS_API bts_status bts_view_script_request(bts_view* view, int32_t kind, uint32_t arg);
BTS_API bts_status bts_view_script_result(bts_view* view, bts_view_script_answer* out);
/* The scripts whose activity comes with the pictures from now on (at most BTS_VIEW_SCRIPT_WATCHES; 0 entries
 * ignored; count 0: none). As a change of the ghosts, a change draws the target again. */
BTS_API bts_status bts_view_set_script_watch(bts_view* view, const uint32_t* scripts, int32_t count);
/* The watched scripts' activity and values that came with the picture of the last poll, as the engine wrote them
 * (bts_view_script_state's fields, the arrays only as long as they are filled); valid until the next poll
 * (BTS_E_NOT_FOUND: none: no script watched then, a preview, or an engine that does not report scripts). */
typedef struct bts_view_script_activity {
    int64_t frame;                               /* the picture's frame */
    uint32_t behavior_count, link_count;         /* stored */
    uint32_t behavior_total, link_total;         /* in the watched scripts */
    uint32_t value_bytes;                        /* of values */
    uint32_t values_cut;                         /* 1: not all values fitted */
    const bts_view_script_behavior* behaviors;   /* behavior_count of them */
    const bts_view_script_link* links;           /* link_count of them */
    const unsigned char* values;                 /* value_bytes: records as bts_view_script_state's */
} bts_view_script_activity;
BTS_API bts_status bts_view_script_state_get(bts_view* view, bts_view_script_activity* out);
/* The trace records the view's render engine has played of the current record version (record i = frame i): the
 * current run's, and, when that run continued from a snapshot, the records before its state and those of earlier
 * runs past it that it has not played again yet. Valid until the next poll or set_target. */
BTS_API bts_status bts_view_records(bts_view* view, const bts_trace_record** records, int64_t* count);
/* The view's render engine processes now, as bts_session_engines lists a session's. */
BTS_API bts_status bts_view_engines(bts_view* view, bts_engine_state* out, int32_t capacity, int32_t* count);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Retail (docs/retail.md): a record played in the original game, Player.exe in a game copy with the mod BTStudioIO */
/* ---------------------------------------------------------------------------------------------------------------- */
/*
 * Windows only: elsewhere every call of this section returns BTS_E_UNSUPPORTED (the copy check and the install plan
 * excepted, which only read files). A game copy is a Ballance folder with BallancePlayer, BML+ and the 2002
 * physics_RT.dll that the user prepared for the Studio; the Studio changes it only by installing or removing
 * ModLoader/Mods/BTStudioIO.bmodp. The game runs hidden, one Player.exe per copy, and dies with the process that
 * started it. Strings returned by the copy and install calls are thread-local and valid until the next call of the
 * same function on that thread.
 */

typedef struct bts_retail_copy_info {   /* bts_retail_copy_check */
    uint32_t struct_size;
    int32_t ok;                  /* every required item OK, the mod installed as resolved, no conflicting mod */
    const char* player_version;  /* Bin/Player.exe FileVersion; "" if none */
    const char* bml_version;     /* BuildingBlocks/BMLPlus.dll FileVersion; "" if none */
    int32_t bml_supported;       /* 1: the BML+ release the resolved mod build was built for */
    int32_t mod_state;           /* 0 not installed, 1 the resolved build, 2 another build */
    const char* mod_build;       /* the installed mod's build id; "" if none or unknown */
    const char* other_mods;      /* other mods in ModLoader/Mods, one file name per line */
    const char* conflicts;       /* mods that also drive the game (BallrainIO, TASSupport, BallanceTAS), one per
                                    line: playing is refused while one is there */
    int32_t width, height;       /* Bin/Player.ini; -1 if not set */
    int32_t fullscreen;          /* Bin/Player.ini FullScreen; -1 if not set */
    int32_t skip_opening;        /* Bin/Player.ini SkipOpening; -1 if not set */
    int64_t running_pid;         /* a Player.exe of this copy that runs now, else 0 */
} bts_retail_copy_info;
/* Checks a game copy (NULL = the setting retail.copy) against the mod that bts_engine_resolve(BTS_ENGINE_KIND_RETAIL,
 * mod_path) finds. The items are bts_game_check's for BTS_ENGINE_KIND_RETAIL: the player, its Player.ini
 * (FullScreen=0 required; another shape than 4:3 and SkipOpening=0 are warnings), VxMath.dll and physics_RT.dll
 * (sha256), BML+ (version), BML.cfg (Tweak Overclock off; a missing file is BML+'s default, off), the mod, the
 * conflicting mods (state BAD when present), then the x87-soft game files. Reads only; info may be NULL. */
BTS_API bts_status bts_retail_copy_check(const char* copy, const char* mod_path, const bts_game_item** items,
                                         int32_t* count, bts_retail_copy_info* info);
/* What bts_retail_install would do, as text for the user to confirm; changes nothing. mod_path NULL = the engine rule
 * for BTS_ENGINE_KIND_RETAIL. BTS_E_NOT_FOUND without a copy or mod; the text also says when the install is refused. */
BTS_API bts_status bts_retail_install_plan(const char* copy, const char* mod_path, const char** text);
/* Copies the mod to ModLoader/Mods/BTStudioIO.bmodp of the copy and changes nothing else. BTS_E_BUSY while a
 * Player.exe of the copy runs; BTS_E_NOT_FOUND when the copy has no ModLoader/Mods (BML+ is not installed). */
BTS_API bts_status bts_retail_install(const char* copy, const char* mod_path);
/* Removes ModLoader/Mods/BTStudioIO.bmodp of the copy, and nothing else (BTS_OK when it is not there). BTS_E_BUSY
 * while a Player.exe of the copy runs. */
BTS_API bts_status bts_retail_uninstall(const char* copy);

typedef struct bts_retail bts_retail;
enum bts_retail_flags {
    BTS_RETAIL_VISIBLE = 1u << 0,      /* show the game window (to see a dialog the game shows) */
    BTS_RETAIL_KEEP_FOCUS = 1u << 1,   /* the mod does not hand the foreground back */
    BTS_RETAIL_SOUND = 1u << 2,        /* the game is not muted */
    BTS_RETAIL_DRAW_ALL = 1u << 3      /* tests and diagnosis: with pictures, the game draws and reads back every frame
                                          of a paced run, not only the targets (to show drawing changes no record) */
};
typedef struct bts_retail_options {
    uint32_t struct_size;
    const char* copy;            /* NULL = setting retail.copy */
    const char* mod_path;        /* NULL = the engine rule for BTS_ENGINE_KIND_RETAIL */
    const char* scratch_dir;     /* NULL = setting scratch_dir, else <temp>/btstudio */
    int32_t width, height;       /* pictures of a paced run, 4:3 (the game's own size is scaled to it, letterboxed when
                                    Player.ini is not 4:3); 0 = none */
    int32_t load_timeout_ms;     /* start, main menu and the mod's answer; 0 = 120000 */
    int32_t stall_timeout_ms;    /* a run that writes no record for this long before its end is stopped; 0 = 20000 */
    int32_t hang_timeout_ms;     /* paced playback: a game that owes frames and plays none for this long of polling is
                                    ended (a paused playhead owes none); 0 = 60000 */
    int32_t run_delay_ms;        /* tests and diagnosis only: hold the first run this long after the main menu */
    uint32_t flags;              /* bts_retail_flags */
} bts_retail_options;
/* Checks that the copy and the mod are given and exist (BTS_E_NOT_FOUND with the reason otherwise). Nothing starts
 * until the first target. A handle is used from one thread at a time. */
BTS_API bts_status bts_retail_open(const bts_retail_options* options, bts_retail** out);
/* Stops the game: asked to exit, then ended by its handle after 3 s; one still starting is ended at once. */
BTS_API void bts_retail_close(bts_retail* retail);

enum bts_retail_target_flags {
    BTS_RETAIL_FOLLOW = 1u << 0,   /* paced playback: the target moves with the playhead (a picture a few frames behind
                                      it counts as the current one; a failed game is not restarted by playback) */
    BTS_RETAIL_TO_END = 1u << 1    /* batch: the whole record, no pacing, no pictures, to LevelFinish or GameOver */
};
/* Plays the record. With TO_END the frame is ignored: another record, version, level or quirk starts a new game (once
 * the previous one has exited); the same one again changes nothing. Without TO_END the game is paced (a seek, or with
 * FOLLOW playback): it plays up to the frame (clamped to the record) with rendering off, draws that frame (with a
 * picture size) and waits there for the next target, for as long as it takes. A target ahead of the game is released
 * to; an edit ahead of the game is written into its input; a target or an edit behind it, or a target the ended run
 * did not draw, starts a new game once the record and the target have been still for 400 ms, which plays the
 * unchanged frames again and compares them with the earlier run's (prefix_difference). Refused at once (the handle
 * then reads FAILED with the same text): BTS_E_BUSY when a Player.exe of the copy is running that this handle did not
 * start; BTS_E_NOT_READY when the mod is not installed in the copy as resolved, a conflicting mod is there or
 * Player.ini asks for full screen; BTS_E_NOT_FOUND without Bin/Player.exe; BTS_E_RANGE for a record longer than one
 * game can hold (131 072 frames) or an empty one. Never waits for the game. */
BTS_API bts_status bts_retail_set_target(bts_retail* retail, bts_project* project, bts_record_id record, int64_t frame,
                                         uint32_t flags);
enum bts_retail_state {
    BTS_RETAIL_IDLE = 0,           /* no target */
    BTS_RETAIL_LAUNCHING = 1,      /* the game starts (up to its main menu) */
    BTS_RETAIL_MENU = 2,           /* at the main menu: the level loads */
    BTS_RETAIL_FAST_FORWARD = 3,   /* the level plays with rendering off (towards fast_forward_to when paced) */
    BTS_RETAIL_PLAYING = 4,        /* paced: the game has reached the target and waits for the next */
    BTS_RETAIL_ENDED = 5,          /* the run ended (LevelFinish, GameOver or the end of the record) */
    BTS_RETAIL_FAILED = 6          /* message says why */
};
typedef struct bts_retail_status {
    uint32_t struct_size;
    int32_t state;               /* bts_retail_state */
    int32_t progress;            /* per mille of the record played (batch), of the way to fast_forward_to (paced) */
    int64_t target, engine_frame, fast_forward_to;   /* engine_frame: the last frame played, -1 before frame 0 */
    const char* message;         /* FAILED: why and what to do. Else, paced, after an edit the running game took
                                    without a new game: "edit applied ahead of the game at frame k", until the next
                                    edit or the next game; else "" */
    const char* engine_build;    /* the mod's build string; "" before the game answered */
    int32_t launches;            /* games started by this handle so far */
    int32_t reserved;
    double last_launch_ms;       /* from the start of the last game to its main menu; -1 before */
    double last_fast_forward_fps;   /* frames per second of the last run, on the mod's clock; -1 before */
    int64_t prefix_difference;   /* the frame where the latest new game of this record differed from the earlier run
                                    over the frames both played (retail is not single-valued; the new game's frames
                                    replace the old from there); -1 */
    int64_t headless_difference; /* first frame where the ball differs from the headless session's trace; -1 */
    const char* headless_field;
    /* The picture, as bts_view_status (rgba NULL if none). */
    const uint8_t* rgba;
    int32_t width, height, stride;
    uint32_t flags;              /* bts_view_picture_flags */
    int64_t frame;
    uint64_t serial;
} bts_retail_status;
/* Takes the game's output and fills *out (set out->struct_size first); strings and the picture are valid until the
 * next poll or close. headless (may be NULL) is the session to compare with. Never waits. */
BTS_API bts_status bts_retail_poll(bts_retail* retail, bts_session* headless, bts_retail_status* out);
/* Blocks until the run has ended or failed (or there is no target), or, paced, until the target is reached (its
 * picture is there, with a picture size), for at most timeout_ms; BTS_E_TIMEOUT if not. */
BTS_API bts_status bts_retail_wait(bts_retail* retail, int32_t timeout_ms);
/* The run's trace (records and events so far; finish frame, SR and hash once it ended). Owned by the handle: valid
 * until the next set_target that changes the record (paced: another record; batch: any new run) or close;
 * bts_trace_free ignores it. A paced record's new games keep it: frames from an edit on are stale until played. */
BTS_API bts_status bts_retail_trace(bts_retail* retail, const bts_trace** out);
typedef struct bts_retail_run_result {
    uint32_t struct_size;
    int32_t end_reason;          /* bts_end_reason */
    int64_t frames, finish_frame;    /* finish_frame: event number n of LevelFinish, -1 */
    double sr_ms, sr_at_finish;  /* SR with the tail, and at LevelFinish; -1 if none */
    int32_t sr_tail_frames;
    int32_t points, lives, life_bonus, level_bonus, followers, hs, bml_hs;   /* -1 unread; hs also -1 unless the
                                                                               level was finished */
    int32_t reserved;
    uint64_t trace_hash;
    uint32_t delta_mismatches, fpu_restores, key_blocked_frames, movement_check_0, rand_seed_0, menu_wait_ms;
    double ms_to_hello, ms_to_loaded, ms_load, ms_run;   /* the mod's clock: from its start to HELLO and to the main
                                                            menu; from the run's start to frame 0; frame 0 to the end */
    double frames_per_second;    /* frames / ms_run */
    const char* error;           /* "" unless end_reason is BTS_END_ERROR */
} bts_retail_run_result;
/* The last run's result (set out->struct_size first; error valid until the next call on this handle).
 * BTS_E_NOT_READY until the run has ended or failed (a paced run ends at LevelFinish or GameOver); paced, also from
 * an edit of frames the run played until the new game for it has ended. */
BTS_API bts_status bts_retail_get_result(bts_retail* retail, bts_retail_run_result* out);

typedef struct bts_retail_verify {   /* a retail trace against a headless trace of the same record */
    uint32_t struct_size;
    int32_t finish_equal, sr_equal, hash_equal;
    int64_t frames_compared;
    int64_t first_ball_difference;   /* n of the first frame whose BALL flag or ball_matrix differs (bitwise), or the
                                        first frame only one of the runs played; -1 */
    double max_position_error;       /* over the compared frames with a ball in both, world units */
    int64_t first_other_difference;  /* n of the first frame where a secondary field differs (input, ball_type,
                                        sector, Energy, SR, state flags, and the IVP fields and the ball's contacts
                                        where both runs have them); -1 */
    const char* other_field;         /* that field's name ("sector", "points", "ivp_pos", ...); "" */
} bts_retail_verify;
/* Compares the valid frames both traces hold. LevelFinish is a trace's finish_frame, else its first LEVEL_FINISH
 * event; the SR at LevelFinish is that frame's record. The camera, the contacts' normal, point and partner, ball_name,
 * followers and frame 0's ivp_time and psis_this_frame are not compared (docs/retail.md). Pure; other_field is a
 * static string. */
BTS_API bts_status bts_retail_verify_traces(const bts_trace* retail, const bts_trace* headless, bts_retail_verify* out);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Traces (design 9): the per-frame state cache of one record in one session                                        */
/* ---------------------------------------------------------------------------------------------------------------- */

enum bts_trace_state {
    BTS_TRACE_EMPTY = 0,
    BTS_TRACE_RUNNING = 1,
    BTS_TRACE_COMPLETE = 2,      /* a run of the current version ended normally */
    BTS_TRACE_FAILED = 3,        /* the last run ended with an error; the partial trace is kept */
    BTS_TRACE_CANCELLED = 4,
    BTS_TRACE_STALE = 5          /* edited; a new run is due */
};

typedef struct bts_trace_info {
    int32_t state;               /* bts_trace_state */
    int32_t level;
    int64_t frames;              /* records held (current and stale) */
    int64_t valid_frames;        /* [0, valid_frames) belong to the record's current version; the rest is stale */
    uint64_t version;            /* the record version the valid frames belong to */
    int32_t end_reason;          /* bts_end_reason of the last finished run, -1 if none */
    int32_t determinism_errors;  /* mismatches found by the prefix check, all runs of this trace */
    int64_t first_mismatch;      /* first mismatching frame, -1 if none */
    int64_t finish_frame;        /* event number n of LevelFinish, -1 */
    double sr_ms;                /* SR of the last finished run, -1 */
    uint64_t trace_hash;         /* the engine's TraceHash of the last finished run */
    const char* error;           /* "" if none */
    const char* engine_build;    /* HELLO build string of the engine that wrote the last run */
} bts_trace_info;

/* The trace of a record in a session (created on first use, empty until simulated). Owned by the session; the
 * handle stays valid until the session closes or the record is removed. Its contents (and the views and texts taken
 * from it) change in bts_session_poll, in bts_session_simulate, and in every edit, undo or redo of the record. */
BTS_API bts_status bts_trace_get(bts_session* session, bts_record_id record, bts_trace** out);
/* A standalone trace built from records (for tests, imported traces and reference lines). Free it with
 * bts_trace_free. Events can be added with bts_trace_add_event. level_data may be NULL (then the height channel has
 * values only where the ball touches something under it). A step of more than a unit into a frame without BTS_TF_IVP
 * counts as a jump (the game putting the ball at a checkpoint) and is not part of the route, so reference lines set
 * BTS_TF_IVP. */
BTS_API bts_status bts_trace_create(int32_t level, const bts_trace_record* records, int64_t count,
                                    const bts_level* level_data, bts_trace** out);
BTS_API bts_status bts_trace_add_event(bts_trace* trace, int32_t kind, int64_t frame, int32_t a, int32_t b,
                                       const char* text);
BTS_API void bts_trace_free(bts_trace* trace);  /* standalone traces only */
/* A standalone copy of a trace with its run end (state, version, finish frame, SR, TraceHash, end reason, error, engine
 * build), its records and its events, but without level data; free it with bts_trace_free. For keeping a trace beyond
 * its owner: the original game's (bts_retail_trace) goes with its handle, and bts_trace_create carries no run end,
 * which bts_retail_verify_traces compares. */
BTS_API bts_status bts_trace_copy(const bts_trace* trace, bts_trace** out);

BTS_API bts_status bts_trace_info_get(const bts_trace* trace, bts_trace_info* out);
BTS_API int64_t bts_trace_frames_ready(const bts_trace* trace);  /* valid frames */
/* The SR as a float32 timer counts it (docs/core.md, "The SR clock"): the deltas of the frames flagged
 * BTS_TF_SR_RUNNING and the tail frames after LevelFinish, summed in float32. sr_ms is the exact (double) SR, the
 * value BML+ 0.3.12 shows; this one is what float32 timers show and what record names usually carry (1:14.457 for an
 * sr_ms of 74 446.97). BTS_E_NOT_READY unless a complete run of the current version finished the level. */
BTS_API bts_status bts_trace_sr_f32(const bts_trace* trace, double* ms);
/* The whole record of a frame (current or stale; index < info.frames). */
BTS_API bts_status bts_trace_frame(const bts_trace* trace, int64_t index, bts_trace_record* out);

/* Channels: raw fields and derived values as doubles (design 12.1). NaN where a value does not exist. */
typedef struct bts_channel_info {
    const char* name;            /* e.g. "speed", "pos.x", "ivp_quat.w", "contact0.pressure", "key.up" */
    const char* unit;
    const char* description;
    int32_t derived;
    int32_t reserved;
} bts_channel_info;
BTS_API int32_t bts_channel_count(void);
BTS_API bts_status bts_channel_at(int32_t index, bts_channel_info* out);
BTS_API bts_status bts_trace_channel(const bts_trace* trace, const char* channel, int64_t first, int64_t count,
                                     double* out);

typedef struct bts_event_info {
    int32_t kind;                /* bts_event_kind */
    int32_t stale;               /* 1 if it lies in the stale part */
    int64_t frame;
    int32_t a;
    int32_t b;
    const char* text;            /* "" if none */
} bts_event_info;
BTS_API int64_t bts_trace_event_count(const bts_trace* trace);
BTS_API bts_status bts_trace_event(const bts_trace* trace, int64_t index, bts_event_info* out);  /* sorted by frame */

/* ---------------------------------------------------------------------------------------------------------------- */
/* Level data (design 9.3)                                                                                          */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_level_info {
    int32_t level;
    uint32_t name_count;
    uint32_t object_count;
    uint32_t mesh_count;
    float bbox_min[3];           /* of all mesh vertices */
    float bbox_max[3];
} bts_level_info;

typedef struct bts_mesh_view {
    bts_level_mesh mesh;
    const float* vertices;       /* vertex_count x 3, world */
    const uint32_t* triangles;   /* triangle_count x 3 */
} bts_mesh_view;

/* The level data a session's engines exported (owned by the session). BTS_E_NOT_READY until a run of that level
 * has loaded (BTS_NOTICE_LEVEL). */
BTS_API bts_status bts_level_get(bts_session* session, int32_t level, const bts_level** out);
/* The level data of a record's level as it runs it: its custom map's when it has one (bts_level_get gives the
 * original levels'). BTS_E_NOT_READY until a run of that level and map has loaded. */
BTS_API bts_status bts_level_get_for_record(bts_session* session, bts_record_id record, const bts_level** out);
/* Parses a level blob (the BTS_MSG_LEVEL payload). Free with bts_level_free. */
BTS_API bts_status bts_level_parse(const void* data, size_t size, bts_level** out);
BTS_API void bts_level_free(bts_level* level);
BTS_API bts_status bts_level_info_get(const bts_level* level, bts_level_info* out);
BTS_API const char* bts_level_name(const bts_level* level, uint32_t index);  /* NULL if out of range */
BTS_API bts_status bts_level_object_at(const bts_level* level, uint32_t index, bts_level_object* out);
BTS_API bts_status bts_level_mesh_at(const bts_level* level, uint32_t index, bts_mesh_view* out);
/* A collision piece a contact touched (bts_trace_record.pieces[i].id): a convex IVP ledge in its object's own space;
 * the record's matrix of that contact puts it in the world. Owned by the session. BTS_E_NOT_FOUND until the engine has
 * sent it (it may come after the record that names it) and for id 0. */
typedef struct bts_piece_view {
    uint32_t point_count;
    uint32_t triangle_count;
    const float* points;         /* point_count x 3 */
    const uint16_t* triangles;   /* triangle_count x 3 */
} bts_piece_view;
BTS_API bts_status bts_piece_get(bts_session* session, uint64_t id, bts_piece_view* out);

/* Height of the highest floor, wood or rail surface at (x, z) at or below y + 0.5. BTS_E_NOT_FOUND if none. */
BTS_API bts_status bts_level_floor_y(const bts_level* level, double x, double y, double z, double* out);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Comparison (design 12.3)                                                                                         */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_comparison bts_comparison;

typedef struct bts_compare_options {
    uint32_t struct_size;
    double window;               /* how far ahead along the reference the projection searches; 0 = 30 units */
    double diverge_distance;     /* farther than this from the reference line = diverged; 0 = 4 units */
    const int64_t* marker_frames;  /* split points given as frames of the reference record (may be NULL) */
    const char* const* marker_names;
    int32_t marker_count;
    int32_t reserved;
} bts_compare_options;

/* One sample per valid frame of `other`. Arrays have `count` entries. */
typedef struct bts_compare_curve {
    int64_t count;
    const int64_t* frame;        /* frame of `other` */
    const double* s;             /* arc length along the reference line */
    const double* time;          /* time of `other` (ms) on the comparison's clock (see bts_split) */
    const double* dt_ms;         /* time delta: t_other(s) - t_ref(s); NaN where diverged */
    const double* lateral;       /* offset from the reference line, + = right of the travel direction */
    const double* speed_diff;    /* speed(other) - speed(ref at s) */
    const double* gap;           /* distance between the balls at the same time; NaN past either end and where the
                                    reference's SR timer stands still */
    const uint8_t* diverged;     /* 1 where the projection is farther than diverge_distance */
} bts_compare_curve;

enum bts_split_kind { BTS_SPLIT_SECTOR = 1, BTS_SPLIT_MARKER = 2, BTS_SPLIT_FINISH = 3 };
typedef struct bts_split {
    int32_t kind;                /* bts_split_kind */
    int32_t sector;              /* sector number for BTS_SPLIT_SECTOR */
    const char* name;
    int64_t frame_ref;           /* -1 if the record never got there */
    int64_t frame_other;
    double time_ref_ms;          /* the comparison's clock: the record's SR timer from its SR start, game time
                                    shifted to meet it before (game time without one); the finish takes the run's SR;
                                    NaN if not reached */
    double time_other_ms;
    double delta_ms;             /* time_other - time_ref */
    double gain_ms;              /* change of delta_ms since the previous split (negative = other gained) */
} bts_split;

/* Compares `other` against `reference`: distance alignment, metrics and splits. */
BTS_API bts_status bts_compare(const bts_trace* reference, const bts_trace* other, const bts_compare_options* options,
                               bts_comparison** out);
BTS_API void bts_comparison_free(bts_comparison* comparison);
BTS_API bts_status bts_comparison_curve(const bts_comparison* comparison, bts_compare_curve* out);
BTS_API bts_status bts_comparison_splits(const bts_comparison* comparison, const bts_split** splits, int32_t* count);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Top-down map (design 13 Map): x to the right, z upward                                                           */
/* ---------------------------------------------------------------------------------------------------------------- */

typedef struct bts_map_route {
    const bts_trace* trace;
    int64_t first;               /* frame range; count < 0 = to the end */
    int64_t count;
    const char* channel;         /* colour by this channel; NULL = solid `colour` */
    const char* palette;         /* NULL = "viridis" */
    double range_min;            /* min == max: the channel's range over the route */
    double range_max;
    uint32_t colour;             /* solid colour */
    float width_px;              /* 0 = 2 */
    const double* values;        /* with channel NULL: colour by these, one per frame of the trace from frame 0 (NaN */
    int64_t value_count;         /* and frames past value_count not drawn), e.g. a comparison's dt_ms at its frames */
} bts_map_route;

enum bts_map_layers {
    BTS_MAP_FLOORS = 1u << 0, BTS_MAP_RAILS = 1u << 1, BTS_MAP_OBJECTS = 1u << 2, BTS_MAP_DEATH_ZONES = 1u << 3,
    BTS_MAP_ALL = 0xFu
};

typedef struct bts_map_options {
    uint32_t struct_size;
    int32_t width_px;            /* 0 = 1600 */
    int32_t height_px;           /* 0 = from the aspect of the bounds */
    uint32_t layers;             /* bts_map_layers; 0 = BTS_MAP_ALL */
    double bounds[4];            /* x_min, z_min, x_max, z_max; all 0 = the level's meshes and the routes */
    double margin;               /* world units around the bounds; 0 = 4 */
} bts_map_options;

/* Renders RGBA8 into a buffer the core owns (valid until the next render call on this thread). Row 0 is the top
 * (largest z). pixel_size receives world units per pixel. */
BTS_API bts_status bts_map_render(const bts_level* level, const bts_map_route* routes, int32_t route_count,
                                  const bts_map_options* options, const uint8_t** rgba, int32_t* width,
                                  int32_t* height, double* pixel_size);
BTS_API bts_status bts_map_render_png(const bts_level* level, const bts_map_route* routes, int32_t route_count,
                                      const bts_map_options* options, const char* png_path);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BTSTUDIO_H */
