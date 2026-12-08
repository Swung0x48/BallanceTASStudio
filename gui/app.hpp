// The GUI's state: the core project and session, the current record and playhead, the view state the windows share,
// the log, and the actions the menus and windows call. One App lives for the whole run (docs/gui.md, "Window contract").
#pragma once

#include "reading.hpp"
#include "setup.hpp"

#include <btstudio/btstudio.h>

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

struct SDL_Window;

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
    bool ask_level = true;         // importing a .tas always asks for its level (false: a --screenshot run takes
                                   // a level guessed from the name without asking)
};

// Playback speeds at or above this are "unlimited" (the playhead jumps to the newest frame ready).
constexpr double kUnlimitedSpeed = 1000.0;
// The playback speeds offered (the toolbar, Settings).
constexpr double kSpeeds[] = {0.25, 0.5, 1, 2, 4, 8, 16, kUnlimitedSpeed};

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

    // ---- View state the windows share (read and write freely) -------------------------------------------------------
    Selection selection;             // of the current record, always inside it
    int64_t hover_frame = -1;        // frame under the mouse in some window during the last UI frame, -1 = none
    int drag_mode = BTS_MOVE_OVERWRITE;  // timeline clip drags: BTS_MOVE_OVERWRITE or BTS_MOVE_RIPPLE
    bts_record_id compare_reference = 0;  // the Compare pair; kept in the project's compare.* settings
    bts_record_id compare_other = 0;

    // ---- Results ----------------------------------------------------------------------------------------------------
    // Raised by every poll that brought notices and by every edit, undo and redo made through App. Windows that cache
    // something derived from a record or a trace (a map texture, a plot) rebuild it when this changes.
    uint64_t changes = 0;
    std::vector<LogLine> log;

    // ---- GUI preferences (kept in the layout ini, not in the core) --------------------------------------------------
    bool chinese = false;            // UI language; the user setting "language"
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
    const bts_level* level_data(int32_t level);  // null until the session has exported that level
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
    const bts_comparison* comparison() { return comparison(compare_other); }  // the Compare pair
    // The playhead's frame of the current record for the Dashboard and the Frame Inspector (reading.hpp). Read again
    // when the frame, the record or `changes` moved since; its derived channels at most four times a second while the
    // trace runs.
    const Reading& reading();

    // ---- Writing ----------------------------------------------------------------------------------------------------
    void log_line(int level, std::string text);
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
    void simulate_all();
    void cancel(bts_record_id id);
    // Closes the session (its traces and levels go with it) and opens a new one with the current settings, then
    // simulates the followed records again. Call it after changing the backend, an engine, a game root or the pool.
    void restart_session();
    // The record is followed but not simulated because the project's backend is not set up (Records: "failed").
    bool blocked(bts_record_id id) const;
    bool busy();                     // a run is running or due
    std::string status();            // the toolbar's run status ("" when idle)

    // Files. Paths are UTF-8.
    void new_project();
    bool open(const std::string& path, int32_t level = 0);  // .btsproj, or a .tas into a new project
    bool save(const std::string& path = "");                 // "" = the project's own path (asks if none)
    bool import_tas(const std::string& path, int32_t level); // into the current project, then simulate
    // Asks for a level in the shell's import dialog unless the file name tells it (SR01..., HS05..., Level_3 ...).
    void request_import(const std::string& path);
    std::string import_path;         // the shell's import dialog is open for this file
    int32_t import_level = 1;
    bool import_guessed = false;     // import_level was guessed from the name (the dialog says so)
    bool paint_takes_keys = false;   // set by the Timeline each frame while key paint has the arrow keys, Shift and
                                     // Space; the shell's shortcuts on those keys then stand back
    bool capturing_key = false;      // set by Settings each frame while a key binding waits for its key: no shortcut
                                     // is carried out then

    // Native file dialogs (SDL). The callback runs on the UI thread in a later poll(), only if a path was chosen.
    using PathFn = std::function<void(const std::string&)>;
    enum class Files { tas, project, project_or_tas, any };
    void dialog_open(Files files, PathFn fn);
    void dialog_save(Files files, const std::string& suggested, PathFn fn);
    void dialog_folder(PathFn fn);

    // Asks "save changes?" first when the project has unsaved changes, then runs fn (unless cancelled).
    void after_saving(std::function<void()> fn);
    std::function<void()> unsaved_then;  // the shell's prompt is open while this is set
    bool quit = false;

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
    bool setup_busy() const;         // a check or probe of the wizard or Settings is running
    // Settings opens on this row (a setting key) once; the shell's open_settings sets it.
    std::string settings_row;
    double settings_row_shown = 0;   // when Settings scrolled to it (0 = not yet), for its highlight
    bool settings_seen = false;      // Settings was drawn in this run (its first opening selects the User tab)

private:
    AppOptions opt_;
    Setup setup_, run_setup_;
    std::string setup_backend_;      // the backend run_setup_ is for
    std::string override_backend_;   // the backend --engine / --game-root belong to ("" = not bound yet)
    std::string session_backend_;
    std::set<bts_record_id> followed_;
    std::map<bts_record_id, double> run_start_;
    int64_t hover_next_ = -1;
    double play_ms_ = 0;
    struct Comparison {
        bts_comparison* result = nullptr;
        std::string key;      // what it was computed from ("" = nothing to compare)
        std::string error;
        double made = 0, asked = 0;
        uint64_t serial = 0;
    };
    std::map<bts_record_id, Comparison> comparisons_;  // per compared record
    uint64_t comparison_serial_ = 0;
    Reading reading_;
    bts_record_id synced_reference_ = 0, synced_other_ = 0;
    std::map<int, PathFn> dialogs_;
    int next_dialog_ = 1;

    Setup ready(const std::string& backend) const;
    bool open_session();
    void close_session();
    void drop_comparisons(bool all);  // all, or those no window asked for in the last few seconds
    void handle(const bts_notice& n);
    void clamp_playhead();
    void after_open();
    void add_recent(const std::string& path);
};

// 1..13 from a name like "SR01_1_14_457_264", "HS05", "level_3", "L12" (the file stem, then its folder); 0 if none.
int32_t guess_level(const std::string& path);
