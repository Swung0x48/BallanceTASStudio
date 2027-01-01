// The GUI's state: the core project and session, the current record and playhead, the view state the windows share,
// the log, and the actions the menus and windows call. One App lives for the whole run (docs/gui.md, "Window contract").
#pragma once

#include "align.hpp"
#include "copy_gate.hpp"
#include "reading.hpp"
#include "setup.hpp"
#include "verify.hpp"

#include <btstudio/btstudio.h>

#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <string>
#include <vector>

struct SDL_Window;
struct SDL_IOStream;

struct LogLine {
    std::string time;   // "12:04:31.112", local time
    int level;          // 0 debug, 1 info, 2 warn, 3 error (as BTS_NOTICE_LOG)
    std::string text;
};

// A frame range of the current record and the tracks it covers (BTS_TRACK_* bits).
struct Selection {
    int64_t first = 0;
    int64_t count = 0;
    uint32_t tracks = BTS_TRACK_ALL;
    bool empty() const { return count <= 0; }
};

struct AppOptions {
    SDL_Window* window = nullptr;  // parent of the file dialogs
    std::string engine;            // overrides the user setting engine.<backend> ("" = use the setting), for the
    std::string game_root;         // backend the run started with only (App::engine_override); game_root.<backend>
    std::string render_engine;     // overrides the user setting engine.render (the Game View)
    std::vector<std::string> engine_args;  // given to every engine of the session (--engine-arg; tests)
    bool ask_level = true;        // importing a .tas always asks for its level (false: a --screenshot run takes
                                   // a level guessed from the name without asking)
};

// One trace of a record: the session's (the headless engine's), or the original game's run of it to its end
// (App::game_run). Compare takes either as either side.
struct TraceRef {
    bts_record_id record = 0;
    bool game = false;
    auto operator<=>(const TraceRef&) const = default;
};

// Playback speeds at or above this are "unlimited" (the playhead jumps to the newest frame ready).
constexpr double kUnlimitedSpeed = 1000.0;
// Play after the finish: how far the playback's clock may run ahead of the Game View's picture, s of game time.
constexpr double kTailLeadS = 0.25;
// The playback speeds offered (the toolbar, Settings).
constexpr double kSpeeds[] = {0.25, 0.5, 1, 2, 4, 8, 16, kUnlimitedSpeed};

// The Compare colours: k = 0 the reference (grey), then the compared records in order (the Compare window's lines, the
// Compare workspace's routes, timelines, pictures and dashboard columns).
uint32_t compare_colour(size_t k);
// An anchor of the Compare workspace's axis in the user's words: "Checkpoint, sector 3", "Ball change 2", "Marked 1".
std::string compare_anchor_name(const align::Anchor& a);

struct App {
    explicit App(AppOptions options);
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // ---- Core objects (owned; never close them in a window) -------------------------------------------------------
    bts_project* project = nullptr;  // always open; an empty in-memory project at start
    bts_session* session = nullptr;  // opened by the first simulate(); null when it could not open
    std::string session_error;       // why there is no session ("" if none was needed yet)

    // ---- Current record and playhead ------------------------------------------------------------------------------
    bts_record_id record = 0;        // 0 = none
    int64_t frame = 0;               // the playhead: always in [0, frames) of the current record (0 if empty)
    bool playing = false;
    // Play after the finish (docs/gui.md): the frames after LevelFinish are not played (the game takes no input after
    // it); playback that reaches the finish frame goes on in the Game View while the game counts the score. The game
    // time played past the finish (the playhead stays on it), -1 when not; any seek, step, edit or other record ends it.
    // The Game View stops it when the tally is over.
    double tail_ms = -1;
    // The game time past the finish of the picture the Game View shows, -1: none yet. The clock above waits for it
    // (an engine that starts or falls behind holds the playback instead of freezing the picture while time runs on).
    double tail_shown_ms = -1;
    bool game_view_shown = false;    // the Game View was drawn in the last UI frame (a tab in front, not hidden)
    int64_t tail_finish();           // the finish frame the playback goes on from now, -1: none (not finished, ...)

    // ---- View state the windows share (read and write freely) -------------------------------------------------------
    Selection selection;             // of the current record, always inside it
    int64_t hover_frame = -1;        // frame under the mouse in some window during the last UI frame, -1 = none
    int drag_mode = BTS_MOVE_OVERWRITE;  // timeline clip drags: BTS_MOVE_OVERWRITE or BTS_MOVE_RIPPLE
    bts_record_id compare_reference = 0;  // the Compare pair; kept in the project's compare.* settings
    bts_record_id compare_other = 0;
    // Either side of the pair may be the record's original-game trace instead of its headless one, and Compare lists
    // further game traces after compare.others. Not kept in the project, as the game's traces are not; the Map and the
    // Dashboard always show the headless pair.
    bool compare_reference_game = false, compare_other_game = false;
    std::vector<bts_record_id> compare_games;
    TraceRef compare_reference_ref() const { return {compare_reference, compare_reference_game}; }
    TraceRef compare_other_ref() const { return {compare_other, compare_other_game}; }
    // The compared traces: compare_other first, then the rest of the project setting compare.others, then the game
    // traces of compare_games (never the reference, no repeats). set_compare_list keeps a new list (compare_other is
    // its first).
    std::vector<TraceRef> compare_list();
    void set_compare_list(const std::vector<TraceRef>& ids);
    // The workspaces (the toolbar's Edit / Compare): each has its own windows and layout.
    enum class Workspace { edit, compare };
    Workspace workspace = Workspace::edit;

    // ---- The Compare workspace's shared axis (gui/align.hpp) ------------------------------------------------------
    // The reference and the compared traces on one game-time axis: the same time, or the same place (anchors, the faster
    // waiting). Rebuilt when a trace, a record or the alignment settings change (at most four times a second while a
    // trace runs). records[0] is the reference; empty without a reference.
    struct CompareAxis {
        std::vector<TraceRef> records;
        align::Layout layout;
        uint64_t serial = 0;  // moves with every rebuild
        int index_of(bts_record_id id) const;  // of the headless trace; -1 if not on the axis
    };
    const CompareAxis& compare_axis();
    // The Compare workspace's playhead, a point of the axis (game time, ms).
    double compare_t = 0;
    void compare_seek(double t);
    double compare_end();  // the last point the playhead goes to
    // A stretch of the axis in the user's words ("1.563 s").
    std::string compare_span_text(double units);
    void sync_compare_frame();
    int64_t compare_frame(size_t k);  // the frame axis record k shows at the playhead
    bool compare_waits(size_t k);     // record k waits for the others at the playhead
    // The alignment settings, kept in the project: compare.align ("position" for the same place), compare.fold_pauses
    // ("on": the paused frames take no time on the axis), the anchor kinds
    // used (compare.anchors.kinds), the anchors removed (compare.anchors.off) and the pairs marked by hand
    // (compare.anchors.manual: per pair name=frame|name=frame..., pairs separated by commas).
    align::Options compare_options();
    void set_compare_position(bool on);
    void set_compare_fold_pauses(bool on);
    void set_compare_kind(align::Kind kind, bool on);
    void set_compare_anchor_off(const std::string& key, bool off);
    // A pair marked by hand, one record at a time: the frame of record k on the axis; once every record has one, the
    // pair is kept. Cleared when the axis' records change.
    std::vector<int64_t> compare_marking;
    void mark_compare_frame(size_t k, int64_t frame);
    void remove_compare_manual(size_t index);

    // ---- Results ----------------------------------------------------------------------------------------------------
    // Raised by every poll that brought notices and by every edit, undo and redo made through App. Windows that cache
    // something derived from a record or a trace (a map texture, a plot) rebuild it when this changes.
    uint64_t changes = 0;
    std::vector<LogLine> log;

    // ---- GUI preferences (kept in the layout ini, not in the core) --------------------------------------------------
    bool chinese = false;            // UI language; the user setting "language"
    // The interface scale the user chose, on top of the display's own: the user setting "ui.scale", 0.75 to 2.
    // The shell applies it between frames.
    float ui_scale = 1.0f;
    static constexpr float kMinScale = 0.75f, kMaxScale = 2.0f;
    std::vector<std::string> recent; // recently opened files, newest first

    // ---- Once per UI frame (the shell calls these) ------------------------------------------------------------------
    void poll();                     // dialog results, session notices; first thing in a frame
    void advance(double dt_seconds); // the playback clock
    void hover(int64_t f);           // a window reports the frame under the mouse this UI frame

    // ---- Reading --------------------------------------------------------------------------------------------------
    const AppOptions& options() const { return opt_; }
    bts_record_info info(bts_record_id id) const;  // id 0 in the result if there is no such record
    bts_record_info current() const { return info(record); }
    std::string name(bts_record_id id) const;
    // The record's trace in the session, or null (no session). Fetch it again every UI frame: never keep it.
    bts_trace* trace(bts_record_id id);
    // The record's level data as it runs it (its custom map's when it has one); null until the session exported it.
    const bts_level* level_data(bts_record_id record);
    std::string project_setting(const char* key) const;
    bool set_project_setting(const char* key, const std::string& value);
    std::string backend() const;     // the project's backend: "x87soft" or "phys2002"
    double playback_speed() const;   // kUnlimitedSpeed for the project's "0"
    void set_playback_speed(double speed);
    // Game View: at most this many pictures per second (0 = every one); the project setting view.display_rate.
    int display_rate() const;
    void set_display_rate(int rate);
    // The comparison of `other` against compare_reference (bts_compare with the reference's markers), recomputed when
    // either trace or the markers change, at most every 0.25 s while one is running. Null when either has no frames
    // yet, or when the core could not compare (*error says why). *serial moves with every recomputation, so a window
    // that copies from it knows when to copy again. Valid until the next UI frame; it belongs to the App.
    const bts_comparison* comparison(bts_record_id other, uint64_t* serial = nullptr, std::string* error = nullptr);
    const bts_comparison* comparison() { return comparison(compare_other); }  // the headless Compare pair
    // The same for any two traces (Compare: a side may be the original game's), with the reference record's markers.
    const bts_comparison* comparison(TraceRef reference, TraceRef other, uint64_t* serial, std::string* error);
    // Either kind of trace (null if none; fetch it every UI frame, never keep it), and its identity for caches ("" when
    // there is none), with its info.
    const bts_trace* trace_of(TraceRef t);
    std::string trace_key(TraceRef t, bts_trace_info& info);
    std::string trace_name(TraceRef t) const;  // "SR01", or "SR01 · original game"
    // The playhead's frame of the current record for the Dashboard and the Frame Inspector (reading.hpp). Read again
    // when the frame, the record or `changes` moved since; its derived channels at most four times a second while the
    // trace runs.
    const Reading& reading();

    // ---- Writing ----------------------------------------------------------------------------------------------------
    void log_line(int level, std::string text);
    // From here every log line, the debug ones too, also goes to a new file in dir/logs (gui-<date>-<time>.log,
    // written through at once; the 10 newest are kept). The lines logged before are written first.
    void open_log_file(const std::string& dir);
    // Logs bts_last_error() as "<what>: <message>" when s is not BTS_OK; returns s == BTS_OK.
    bool check(bts_status s, const char* what);
    // For edits: check(s, what), and on success raise `changes`. Use it around every bts_edit_* / bts_marker_* call:
    //   app.edited(bts_edit_set_keys(app.project, app.record, a, n, mask, value), "set keys");
    bool edited(bts_status s, const char* what);
    void select_record(bts_record_id id);
    void remove_record(bts_record_id id);
    // Moves the playhead (clamped to the record) and stops playback: every move the user makes stops it.
    void seek(int64_t f);
    void step(int64_t delta);
    void toggle_play();
    void undo();
    void redo();

    // Simulation. simulate() opens the session if needed and follows the record's edits from then on. While the
    // project's backend is not set up (run_setup()) it only follows the record: no engine is started only to fail, and
    // restart_session() simulates it once the setup is done.
    void simulate(bts_record_id id);
    uint32_t sim_flags(bts_record_id id) const;
    void simulate_all();
    void cancel(bts_record_id id);
    // Closes the session (its traces, levels and snapshots go with it) and opens a new one with the current
    // settings, then simulates the followed records again. Only on the user's word (Restart engines) or for a
    // change that cannot keep the session: another backend, another project.
    void restart_session();
    // A user setting the session reads only when it opens was changed (an engine, a game folder, the processes,
    // the scratch folder, a snapshot setting). The engines never restart by themselves for it: while what a
    // session would read now differs from what the running one read, engine_settings_wait() is true and the
    // Settings window offers the restart. With no session nothing would be disturbed: the setup is checked again
    // and the records that waited for it are simulated.
    void engine_settings_changed();
    bool engine_settings_wait() const { return engine_settings_wait_; }
    // What the Game View's render engine reads of the settings the session reads too (the x87-soft game folder or
    // --game-root, the process count, the snapshot settings), as the engines read them: equal texts, equal engines.
    // An open view keeps what it opened with until engine_generation() moves: the count of the times the engines
    // were closed (Restart engines, another backend, another project).
    std::string view_settings() const;
    uint64_t engine_generation() const { return engine_generation_; }
    // While a change waits: why the session's backend could not run with the settings as they are now ("" when
    // it could). setup() and run_setup() keep describing what the running session started with.
    const std::string& engine_settings_problem() const { return engine_settings_problem_; }
    // The record is followed but not simulated because the project's backend is not set up (Records: "failed").
    bool blocked(bts_record_id id) const;
    bool busy();                     // a run is running or due
    // The toolbar's run status: a run, or when idle the current record's last run after an edit and the snapshots
    // held ("" when there is nothing to say). *quiet: an idle line that reports, not a problem (the shell's dot).
    std::string status(bool* quiet = nullptr);
    std::string status_tip();        // more on the snapshots for the status' tooltip ("" when they are off)

    // ---- Snapshots (docs/gui.md, "Snapshots") ----------------------------------------------------------------------
    // How a record's last run after an edit began: it continued from a snapshot at frame `from`, or it replayed the
    // record from frame 0, for the reason `why` (short, the run status) and `why_long` (a sentence: tooltip, log).
    struct SnapshotRun {
        enum class How { none, continued, replayed } how = How::none;
        int64_t from = 0;
        double restore_ms = -1;
        std::string why, why_long;
    };
    const SnapshotRun* snapshot_run(bts_record_id id) const;  // null when no run followed an edit
    // A run that continued from a snapshot and was found different from the replay (the core's determinism notice
    // with code 1): shown by the shell under the toolbar until dismissed.
    struct SnapshotFault {
        bts_record_id record = 0;
        std::string name;            // the record's name then
        int64_t frame = -1;
        bool lost = false;           // the engine could not put the state back (no continued run was made)
        std::string detail;          // the core's text
    };
    std::vector<SnapshotFault> snapshot_faults;  // oldest first; the shell shows the newest and dismisses it
    bool score_ball_notice = false;  // the opened project had the removed score ball switch off; shown until dismissed
    bool snapshots_on() const { return ss_on_; }  // the session was opened with snapshots on

    // Files. Paths are UTF-8.
    void new_project();
    // Close project: the empty, unsaved project a start without a file shows (new_project()); nothing to close when
    // the project is already that (never saved, no records, no changes).
    bool can_close() const;
    bool open(const std::string& path, int32_t level = 0);  // .btsproj, or a .tas into a new project
    bool save(const std::string& path = "");                 // "" = the project's own path (asks if none)
    // Reload: the project opened again from its file (another program, the CLI or an agent, may have changed it),
    // keeping the workspace, the current record (by name) and the playhead. request_reload() asks first when the
    // project has unsaved changes (reload_asked: the shell's question is open); reload() does it.
    bool can_reload() const;
    void request_reload();
    bool reload();
    bool reload_asked = false;
    // A project just opened (or reloaded): the old session is closed (its engines stop) and
    // the new one started with every record's run on a thread, so the UI keeps drawing; until then there is no
    // session, and the shell shows a short "Opening the project…" note that holds input back.
    bool opening() const { return opening_.valid(); }
    bool disk_changed() const { return disk_changed_; }  // the file changed on disk since it was opened or saved here
    // into the current project (map: a custom map's .nmo, loaded into the level's slot), then simulate
    bool import_tas(const std::string& path, int32_t level, const std::string& map = {});
    // A new record of `frames` frames at `rate` fps with no keys, for a level (map: a custom map loaded into that
    // level's place); it becomes the current record and is simulated. It has no .tas file until the project is saved
    // (beside the project) or it is exported.
    bool create_record(const std::string& name, int32_t level, int64_t frames, double rate, const std::string& map = {});
    bool new_record_asked = false;   // the shell's New .tas dialog is to open (File menu, Ctrl+N, Records' New…)
    // "level 3", or "custom map NAME (level 3's slot)" for a record with a custom map
    std::string level_text(bts_record_id id);
    // Imports .tas files into the current project. Each needs its level: one the file name tells (SR01..., HS05...,
    // Level_3 ...) is taken as it is when the options allow it; otherwise the shell's import dialog asks for all of
    // them at once, the guesses preset. In the Compare workspace the imported records join the comparison (the first
    // is the reference when there is none); the last one imported is the current record.
    void request_import(const std::string& path) { request_imports({path}); }
    void request_imports(const std::vector<std::string>& paths);
    struct Import {
        std::string path;
        int32_t level = 1;     // the original level, or the slot a custom map loads into
        bool guessed = false;  // the level was guessed from the name (the dialog says so)
        bool custom = false;   // a custom map: map is its .nmo file
        std::string map;
    };
    std::vector<Import> imports;     // the shell's import dialog is open for these
    void import_all(const std::vector<Import>& list);  // the dialog's Import
    bool paint_takes_keys = false;   // set by the Timeline each frame while key paint has the arrow keys, Shift and
                                     // Space; the shell's shortcuts on those keys then stand back
    bool capturing_key = false;      // set by Settings each frame while a key binding waits for its key: no shortcut
                                     // is carried out then

    // Native file dialogs (SDL). The callback runs on the UI thread in a later poll(), only if a path was chosen.
    using PathFn = std::function<void(const std::string&)>;
    using PathsFn = std::function<void(const std::vector<std::string>&)>;
    enum class Files { tas, project, project_or_tas, map, any };
    void dialog_open(Files files, PathFn fn);
    void dialog_open_many(Files files, PathsFn fn);  // several may be chosen (at least one when fn runs)
    void dialog_save(Files files, const std::string& suggested, PathFn fn);
    void dialog_folder(PathFn fn);

    // Asks "save changes?" first when the project has unsaved changes, then runs fn (unless cancelled).
    void after_saving(std::function<void()> fn);
    std::function<void()> unsaved_then;  // the shell's prompt is open while this is set
    bool quit = false;

    // The settings file (the core's) of an older version: the shell asks at start whether to migrate it or to clear
    // the settings and restart (docs/gui.md, "Settings from an older version"); settings_then runs once it is migrated
    // (the setup wizard or the file named on the command line). clear_asked: the shell's "clear the settings and
    // restart?" is open. restart_clear: at exit, main() deletes the settings file and the layout and starts the
    // program again with the same options.
    void ask_settings_migration(const char* version, std::function<void()> then);
    bool settings_older = false;
    std::string settings_older_version;  // the file's mark, "" when it has none
    bool clear_old_snapshots = true;    // the dialog's box
    // The snapshot files of older versions, which nothing reads any more: their size as text, "" when there are none.
    std::string old_snapshot_size;
    void measure_old_snapshots();
    void delete_old_snapshots();
    std::function<void()> settings_then;
    bool clear_asked = false;
    bool restart_clear = false;

    // Windows to bring to the front, one per UI frame, in order (by window id, e.g. "compare").
    std::vector<std::string> focus;

    // ---- Setup (docs/gui.md, "Setup wizard") -------------------------------------------------------------------------
    // Whether a backend can run with the command-line options and the user settings (bts_backend_ready), as last
    // refreshed: at start, when a project opens, when the project's backend changes, by restart_session() and when the
    // wizard closes. Never per frame. setup(): the x87-soft backend (the wizard and the Game View need it whatever the
    // project's backend); run_setup(): the project's backend, the one simulate() runs (the same as setup() for x87-soft).
    struct Setup {
        bool ready = false;
        uint32_t problems = 0;  // bts_ready_problem bits
        std::string message;    // one line per problem ("" when ready)
    };
    const Setup& setup() const { return setup_; }
    const Setup& run_setup() const { return run_setup_; }
    void refresh_setup();
    // --engine and --game-root belong to the backend the run started with: the project's backend once the file named
    // on the command line is open (bind_overrides; x87-soft without a file), or at the first simulate() if that comes
    // first. For the other backend these give "", so its settings (or the bundled engine) are used: an x87-soft engine
    // given on the command line is never handed to the 2002 backend. The Game View takes --game-root either way.
    void bind_overrides();
    std::string engine_override(const std::string& backend) const;
    std::string game_root_override(const std::string& backend) const;
    setup::Wizard wizard;
    // The wizard wrote these settings: the command-line options that override them stop doing so in this run.
    void drop_overrides(bool engine, bool game_root, bool render_engine);
    // Settings' game folder rows check their folder off the UI thread (by setting key).
    std::map<std::string, setup::FolderCheck> folder_checks;
    // Settings → Original game: the copy check and the mod's install and removal of the game copy in the settings.
    setup::GameCopy game_copy;
    bool setup_busy() const;         // a check, probe, install or removal of the wizard or Settings is running
    // Settings opens on this row (a setting key) once; the shell's open_settings sets it.
    std::string settings_row;
    double settings_row_shown = 0;   // when Settings scrolled to it (0 = not yet), for its highlight
    bool settings_seen = false;      // Settings was drawn in this run (its first opening selects the User tab)

    // ---- The original game (docs/gui.md, "Game View: the original game") ---------------------------------------------
    // The Game View's picture source: the headless render engine, or the original game (Player.exe of the game copy,
    // the setting retail.copy, with the mod BTStudioIO, retail.mod), played paced after the playhead. The App holds the
    // one game handle and drives it in poll(), so a hidden Game View tab does not stall it. The handle exists only while
    // the source is the original game, a record is current and the Game View window is open; a source switch, another
    // record, another project and exit close it, and with it the game. Nothing here waits for the game: the handle is
    // closed on a thread of its own (the game takes up to 3 s to exit), and the next one opens once that has finished
    // (one Player.exe per copy); the copy check and the mod's install, which read and hash the copy's files, run off the
    // UI thread too.
    bool original_game() const { return original_; }
    void set_original_game(bool on);
    bool game_view_open = true;      // the shell sets it every frame (a closed Game View plays nothing)
    struct Retail {
        bool active = false;         // a handle is open (retail_trace() then gives the game's trace)
        bts_retail_status st{};      // the last poll (its strings and picture are valid until the next poll)
        std::string error;           // why no game plays: the core's text ("" when nothing was refused)
        bts_status refusal = BTS_OK; // its status, when the core gave one (bts_retail_open or set_target)
        std::string message;         // st.message, kept
        int64_t frames = 0;          // the record's frames (for "the input ran out")
        // Why the new game that is due or on its way was started: an edit of frames the game had played, a target
        // behind the game and its kept pictures, or none of these (the run's last frame drawn once more). none again
        // once that game has reached its target, ended or failed.
        enum class Cause { none, edit, back } cause = Cause::none;
        bool started = false;        // a game of this handle got past its start (a later start is a new game)
        bool closing = false;        // the previous handle's game still exits; this one opens when it has
        bool offer_install = false;  // the refusal is the mod: not installed in the copy, or another build
        bool offer_mod = false;      // no mod file is found (retail.mod, or beside the core)
        bool copy_refused = false;   // the copy check refused the copy before the first game (the view: Check again)
        bool have_result = false;    // the game's result of this record version (kept across its new games)
        bts_retail_run_result result{};
        std::string result_error;
        uint64_t generation = 0;     // moves at every open and close: a window drops its picture then
        Retail() {
            st.target = st.engine_frame = st.fast_forward_to = st.frame = -1;
            st.prefix_difference = st.headless_difference = -1;
        }
    };
    const Retail& retail() const { return retail_; }
    // The original game's trace of the current record (owned by the handle: fetch it every frame, never keep it), or
    // null when no game handle is open.
    const bts_trace* retail_trace();
    // The game runs at the playhead's frame and has nothing more coming: the target's picture is there, or the run
    // ended, or it failed or was refused. Playing counts as a new target each frame, so it is never settled then.
    bool retail_settled() const;
    // Closes the handle (and the game) and forgets the last refusal, so the next poll opens it again (after the copy
    // or the mod changed, e.g. after an install).
    void retry_retail();
    // A refusal is on screen: not while a game the handle started again after it is on its way (a seek retries), and
    // not after a failure of another kind.
    bool retail_refused() const { return !retail_.error.empty() && retail_.st.state != BTS_RETAIL_LAUNCHING; }
    // The mod's install for the Game View's dialog, off the UI thread: the plan (the dialog's text) is asked for, then
    // read once it is there (null before); the install runs, then the handle is opened again.
    struct ModJob {
        bts_status status = BTS_OK;
        std::string text;  // the plan, or why it failed
    };
    void request_install_plan();
    const ModJob* install_plan() const { return plan_ready_ ? &plan_ : nullptr; }
    void install_mod();
    bool installing() const { return install_job_.valid(); }
    // Why the last install from the Game View's dialog failed ("" when it did not; cleared by the next install and when
    // the game copy changes).
    const std::string& install_error() const { return install_error_; }
    // A game of the Studio may run or be on its way: the Game View's (not one refused or failed), a run to the end, or
    // one still closing. Settings and the wizard leave a copy's files alone meanwhile (the core refuses an install only
    // once Player.exe runs, not while a game is between its checks and its start).
    bool game_running() const;

    // ---- The original game's trace (docs/gui.md, "The original game's trace beside the headless one") ----------------
    // A record's run in the original game to its end, kept beside its headless trace: from play_to_end() (the whole
    // record, hidden, no pictures) or from the Game View's game once its run ended at LevelFinish or GameOver. The App
    // keeps a copy of the game's trace (bts_trace_copy), so it outlives the game, the Game View and the session (a
    // backend switch keeps it); another project, the record's removal and exit drop it. It is not saved in the project.
    // It is stale once the record's version moves (an edit, undo, a level or quirk change), as a headless trace is.
    struct GameRun {
        bts_trace* trace = nullptr;      // owned
        uint64_t version = 0;            // the record version the game played
        bts_retail_run_result result{};  // its error is in `error`
        std::string error, build;
        uint64_t serial = 0;             // moves with every new trace (cache keys)
    };
    const GameRun* game_run(bts_record_id id) const;  // null when the record has not run to its end in the game
    bool game_run_stale(bts_record_id id) const;
    bool any_game_run() const { return !game_runs_.empty() || end_record_ || !end_errors_.empty(); }
    // The game's trace against the record's headless trace of the same version (bts_retail_verify_traces), recomputed
    // when either changes. Refused while the game's trace is stale; waits for a complete headless run.
    struct GameVerify {
        enum class State { none, stale, waiting, done } state = State::none;
        bts_retail_verify v{};
        double sr_game = -1, sr_headless = -1;      // the final SRs, for the words
        int64_t finish_game = -1, finish_headless = -1;  // n of LevelFinish, -1
        int64_t frames_game = 0, frames_headless = 0;    // the frames each run played
        verify::Reading reading;                         // the verdict (gui/verify.hpp)
        // As `btstudio retail play --verify`: the ball on every frame, LevelFinish and the SR.
        bool equal() const { return state == State::done && reading.verdict == verify::Verdict::equal; }
        // The frame the playhead goes to (the first ball difference), -1.
        int64_t frame() const { return state == State::done ? reading.frame : -1; }
    };
    const GameVerify& game_verify(bts_record_id id);
    // "Play to the end in the original game". One game at a time: a game of the Game View is closed first, and the
    // Game View waits until this run has ended. A second request replaces the first.
    void play_to_end(bts_record_id id);
    void cancel_play_to_end();
    bts_record_id playing_to_end() const { return end_record_; }
    int32_t end_progress() const { return end_st_.progress; }  // per mille
    std::string end_error(bts_record_id id) const;  // why the last run to the end of this record did not end ("" if none)

private:
    AppOptions opt_;
    Setup setup_, run_setup_;
    std::string setup_backend_;      // the backend run_setup_ is for
    std::string override_backend_;   // the backend --engine / --game-root belong to ("" = not bound yet)
    std::string session_backend_;
    // What a session of `backend` reads of the user settings when it opens (a command-line option in place of the
    // row it overrides), as one text; session_settings_: what the running session read.
    std::string engine_settings(const std::string& backend) const;
    std::string session_settings_;
    bool engine_settings_wait_ = false;  // they differ now
    uint64_t engine_generation_ = 0;
    void start_followed();  // checks the setup again and simulates the followed records
    std::string engine_settings_problem_;
    std::set<bts_record_id> followed_;
    std::map<bts_record_id, double> run_start_;
    // Snapshots per record: what the session held at the last poll, and what happened since the last edit, so the
    // run that follows it can say whether it continued or replayed, and why (the core gives no reason when it replays
    // because no state fits or the engine holding them is gone).
    struct SnapshotHeld {
        bool enabled = false;
        int32_t states = 0, restores = 0, refusals = 0, check = 0;
        uint64_t bytes = 0;
        int64_t oldest = -1, newest = -1;
    };
    struct SnapshotTrack {
        SnapshotHeld held;          // at the last poll
        SnapshotHeld at_edit;       // at the poll before the first edit since the last run started
        int64_t edit_frame = -1;     // the first frame edited since then (-1: none)
        int64_t seen_oldest = -1;    // the first state's frame at the last poll that saw states since the run began
        int64_t seen_at_edit = -1;   // seen_oldest at the first edit since the last run started
        std::string why, why_long;   // a restore that did not happen since then, or a fault
        int32_t refusal = 0;         // its bts_restore_failure (0: none)
        bool fault = false;          // snapshots are off for the record in this session
        bool fault_lost = false;     // the fault was a snapshot the engine could not put back exactly
        int64_t restored = -1;       // the frame of a restore since then (-1: none)
        double restore_ms = -1;
        SnapshotRun run;
    };
    std::map<bts_record_id, SnapshotTrack> ss_;
    // the project file as it was opened or saved here (SDL_GetPathInfo), checked about once a second by poll()
    uint64_t disk_size_ = 0;
    int64_t disk_time_ = 0;
    bool disk_changed_ = false;
    uint64_t disk_checked_ns_ = 0;
    void note_disk();
    bool ss_on_ = false;
    void update_snapshots();        // poll(): the held states of the followed records
    int64_t hover_next_ = -1;
    SDL_IOStream* log_file_ = nullptr;  // open_log_file
    double play_ms_ = 0;
    struct Comparison {
        bts_comparison* result = nullptr;
        std::string key;      // what it was computed from ("" = nothing to compare)
        std::string error;
        double made = 0, asked = 0;
        uint64_t serial = 0;
    };
    std::map<std::pair<TraceRef, TraceRef>, Comparison> comparisons_;  // per reference and compared trace
    uint64_t comparison_serial_ = 0;
    Reading reading_;
    bts_record_id synced_reference_ = 0, synced_other_ = 0;
    std::map<int, PathsFn> dialogs_;
    CompareAxis axis_;
    std::string axis_key_;
    double axis_built_s_ = -1;
    double compare_play_ms_ = 0;
    int next_dialog_ = 1;
    bool original_ = false;
    bts_retail* retail_handle_ = nullptr;
    Retail retail_;
    std::string retail_key_;         // the copy, mod and picture size the handle was opened (or refused) with
    bts_record_id retail_record_ = 0;
    uint64_t retail_version_ = 0;    // of the record, at the last target
    int64_t retail_target_ = -1;
    int retail_state_ = -1;          // the last state logged
    int32_t retail_logged_game_ = 0; // the game whose arrival at its target was logged
    std::future<double> retail_closing_;  // bts_retail_close of the last handle, on its own thread: its seconds
    std::future<bool> retail_check_;      // the copy check: whether installing the mod would help
    std::string retail_check_for_;        // the refusal text it was started for
    std::future<ModJob> plan_job_, install_job_;
    ModJob plan_;
    std::string plan_copy_, plan_mod_;    // the settings the plan was made for: the install goes to the same copy
    GameVerify no_verify_;                // game_verify's answer for a record with no run in the game
    std::string install_error_;
    // The copy check before a game plays, as `btstudio retail play` runs it (gui/copy_gate.hpp): the game's own start
    // does not look at Overclock, the BML+ release, the 2002 DLLs or the game files. Off the UI thread; a check of a
    // handle or request that has gone meanwhile is not taken (a running future is never dropped: its destructor would
    // wait for it).
    struct CopyGate {
        uint64_t serial = 0;              // whose check: the Game View's handle generation, or play_to_end's request
        bts_status status = BTS_OK;       // of the check itself; not BTS_OK: the game's start says what is wrong
        std::string error;
        copy_gate::Verdict verdict;
    };
    static CopyGate check_copy(std::string copy, std::string mod, uint64_t serial);  // on a worker thread
    std::future<CopyGate> gate_job_;      // the Game View's, after its handle opened and before its first target
    bool gate_done_ = false;              // taken for the open handle (refused or not); reset with the handle
    std::future<CopyGate> end_gate_;      // play_to_end's, before its game opens
    uint64_t end_serial_ = 0;             // moves with every play_to_end request
    bool end_checked_ = false;            // end_gate_ passed for the request on its way
    bool plan_ready_ = false;

    std::map<bts_record_id, GameRun> game_runs_;
    struct VerifyCache {
        std::string key;
        GameVerify out;
    };
    std::map<bts_record_id, VerifyCache> verifies_;
    uint64_t game_serial_ = 0;
    bts_retail* end_handle_ = nullptr;   // play_to_end's game (no pictures)
    bts_record_id end_record_ = 0;       // its record, asked for or on its way (0 = none)
    bts_retail_status end_st_{};
    std::map<bts_record_id, std::string> end_errors_;

    void update_retail();            // poll(): open, target the playhead, poll, keep the result
    // An install or removal of the mod runs (the Game View's, Settings' or the wizard's): no game opens or gets a new
    // target meanwhile.
    bool copy_job() const;
    void retail_jobs();              // takes what the threads above have finished
    void log_closed();               // retail_closing_ has finished: says so
    void close_retail();
    void close_game(bts_retail* h);  // bts_retail_close on retail_closing_'s thread (after the previous one)
    void update_end_run();           // poll(): open, play and take play_to_end's game
    void keep_game_run(bts_record_id id, const bts_trace* t, const bts_retail_run_result& res);
    void drop_game_runs(bts_record_id id);  // 0 = all

    Setup ready(const std::string& backend) const;
    bool open_session();
    void close_session();
    bts_session* detach_session();  // as close_session, but the session is handed back to be closed elsewhere
    // open(): the old session and project closed, then the new session opened with these runs, on a thread
    struct Opening {
        bts_session* session = nullptr;
        std::string error;                                     // bts_session_open's, when it failed
        std::vector<std::pair<bts_record_id, std::string>> failed;  // runs the session refused
    };
    std::future<Opening> opening_;
    std::set<bts_record_id> opening_asked_;  // simulate() while opening: run once the session is there
    void start_opening(bts_session* old_session, bts_project* old_project);
    void finish_opening();                   // poll(): the thread is done
    void drop_comparisons(bool all);  // all, or those no window asked for in the last few seconds
    void handle(const bts_notice& n);
    void clamp_playhead();
    void after_open();
    void add_recent(const std::string& path);
};

// The verify of the game's trace against the headless one in the user's words: one line (the Records cell), and every
// line (tooltips, Compare). A known difference of the game (docs/retail.md) is said as such, not as a difference.
std::string verify_line(const App::GameVerify& v);
std::vector<std::string> verify_details(const App::GameVerify& v);
// What differs between the original game and a headless run without a fault, and is therefore not compared.
const char* known_differences();
// The end of the game's run: "LevelFinish · SR 1:14.457 · HS 9 876", "game over at frame 6 048", "the input ran out".
std::string game_end_text(const App::GameRun& g);

// 1..13 from a name like "SR01_1_14_457_264", "HS05", "level_3", "L12" (the file stem, then its folder); 0 if none.
int32_t guess_level(const std::string& path);

// The Game View's picture sizes, all 4:3 (the game's shape), and the one chosen: the user setting view.size, else
// 960x720. The headless render engine and the original game both draw at it.
extern const char* const kViewSizes[6];
std::string view_size();
