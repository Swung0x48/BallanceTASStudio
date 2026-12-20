// The setup wizard and the checks it shares with Settings (docs/gui.md, "Setup wizard"): a game folder check run off
// the UI thread, an engine probe polled once per UI frame, and the wizard's pages. Everything the wizard decides comes
// from the core (bts_engine_resolve, bts_game_check, bts_backend_ready, bts_probe_*, and for the original game
// bts_retail_copy_check, bts_retail_install_plan, bts_retail_install, bts_retail_uninstall); the GUI holds no rule of
// its own.
#pragma once

#include <btstudio/btstudio.h>

#include <chrono>
#include <functional>
#include <future>
#include <string>
#include <vector>

struct App;

namespace setup {

// A path made absolute against the working directory, '/' separators, no trailing '/' ("" stays "").
std::string absolute(const std::string& path);
// The interface scale's slider, 75 % to 200 % in steps of 5 (Settings and the wizard's first page). The scale is
// applied (App::ui_scale) when the slider is let go; true in that frame. The slider is the last item afterwards.
bool scale_slider(App& app, float width);
// A scale as the user setting "ui.scale" holds it: "" for 100 %, else the factor ("1.25").
std::string scale_setting(float scale);

// One engine as the core resolves it (bts_engine_resolve), with its strings copied.
struct Engine {
    int source = BTS_ENGINE_SOURCE_NONE;
    bool exists = false;
    std::string path, setting, bundled, build;
};
Engine resolve(int kind, const std::string& explicit_path);

// bts_game_check on a worker thread: it hashes about 20 MB (the level files), too slow for a UI frame.
class FolderCheck {
public:
    struct Item {
        std::string id, path, detail;
        bool required = false;
        int state = BTS_GAME_ITEM_MISSING;
    };
    struct Result {
        std::string root;  // absolute
        int kind = 0;
        bool ok = false;   // every required item is there and right
        std::string error; // the check itself failed (no folder given)
        std::vector<Item> items;
    };
    FolderCheck() = default;
    FolderCheck(const FolderCheck&) = delete;
    FolderCheck& operator=(const FolderCheck&) = delete;
    // The result for this folder and kind, or null while it is being checked. Starts the check when the last one was
    // of another folder; while one runs, the newest folder asked for waits for it (typing does not pile up checks).
    const Result* get(const std::string& root, int kind);
    bool busy() const { return job_.valid() && job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready; }

private:
    std::future<Result> job_;
    Result last_, none_;  // none_: the answer for an empty path
    bool have_ = false;
};

// One bts_probe, polled once per UI frame. Never closes a running probe from a frame: a restart or a stop cancels it,
// and the handle is closed by a later poll once it has ended.
class Probe {
public:
    struct Result {
        int state = -1;  // -1 = not started, else bts_probe_state
        std::string engine, build, error, log_tail;
        double load_ms = -1, total_ms = -1;
    };
    Probe() = default;
    Probe(const Probe&) = delete;
    Probe& operator=(const Probe&) = delete;
    ~Probe();  // a probe still running is cancelled and closed (may wait about 3 s for a loaded engine)
    void start(int kind, const std::string& engine, const std::string& root);  // engine "" = the engine rule
    void stop();
    void poll();
    bool busy() const { return probe_ != nullptr || pending_; }
    const Result& result() const { return r_; }
    double started() const { return started_; }  // SDL seconds

private:
    void launch();
    bts_probe* probe_ = nullptr;
    bool pending_ = false;  // start once the cancelled probe has ended
    int kind_ = 0;
    std::string engine_, root_;
    Result r_;
    double started_ = 0;
};

// The game copy the original game plays in (docs/gui.md, "Setting up the original game"): the core's copy check
// (bts_retail_copy_check) and the mod's install and removal, each on a worker thread (they read and hash the copy's
// files, about 20 MB). The wizard's page and the Settings panel each own one: they may look at different copies. The
// copy and the mod are passed in (the wizard's are not saved before Finish); mod "" is the engine rule (the setting
// retail.mod, else the bundled mod).
class GameCopy {
public:
    struct Check {
        std::string copy, mod;     // what was checked (absolute)
        bts_status status = BTS_OK;
        std::string error;         // the check itself failed (no such folder): the core's text
        bool ok = false;           // the core's answer: every required item OK, the mod as resolved, no conflict
        std::vector<FolderCheck::Item> items;
        std::string player_version, bml_version, mod_build, other_mods, conflicts;
        bool bml_supported = false;
        int mod_state = 0;         // 0 not installed, 1 the resolved build, 2 another build
        int width = -1, height = -1, fullscreen = -1, skip_opening = -1;
        int64_t running_pid = 0;
    };
    enum class Action { none, install, remove };
    // A plan shown before an action, or the action's outcome.
    struct Job {
        Action action = Action::none;
        bts_status status = BTS_OK;
        std::string text;          // install: the core's plan, word for word; an outcome that failed: the core's error
        Check check;               // remove: the copy as checked when the plan was made (the GUI words the plan)
    };
    GameCopy() = default;
    GameCopy(const GameCopy&) = delete;
    GameCopy& operator=(const GameCopy&) = delete;
    // (A job still running at the end is waited for by its future: an install is never left half done.)
    // The mod the core would use for mod (bts_engine_resolve of the kind 3), resolved once per mod and per recheck().
    const Engine& resolved_mod(const std::string& mod);
    // The check of this copy against this mod, or null while it runs (as FolderCheck::get). "" copy: an empty result.
    const Check* get(const std::string& copy, const std::string& mod);
    // The next get checks again, and the mod is resolved again (after an install, or the files changed on disk).
    void recheck() { have_ = false, mod_known_ = false; }
    // Checks again when the stamp moves (App::Retail::generation: the Game View's game opened or closed).
    void follow(uint64_t stamp) {
        if (stamp != stamp_) stamp_ = stamp, recheck();
    }
    // The plan of an action, made off the UI thread; plan() is null until it is there.
    void ask(Action action, const std::string& copy, const std::string& mod);
    const Job* plan() const { return plan_ready_ ? &plan_ : nullptr; }
    Action asked() const { return asked_; }  // the dialog is open for this (none: closed)
    void cancel() { asked_ = Action::none; }
    // Carries out the plan asked for; done() then holds the outcome until the next ask.
    void confirm();
    const Job* done() const { return done_ready_ ? &done_ : nullptr; }
    // An install or removal runs (not one that has ended and waits for poll(), which only a drawn view calls: the
    // App's gate on it must not stay shut while Settings or the wizard is out of sight).
    bool acting() const;
    bool busy() const;
    // Takes what the threads have finished. Returns true once when an action has ended (the caller then lets the Game
    // View try again: App::retry_retail).
    bool poll();

private:
    std::future<Check> check_job_;
    std::future<Job> plan_job_, act_;
    Check last_, none_;
    bool have_ = false;
    Action asked_ = Action::none;
    std::string copy_, mod_;       // of the plan asked for
    Job plan_, done_;
    bool plan_ready_ = false, done_ready_ = false;
    Engine mod_info_;
    std::string mod_for_;
    bool mod_known_ = false;
    uint64_t stamp_ = 0;
};

// The game copy's state as the wizard's page and the Settings panel show it: the copy check item by item, what is
// wrong and what to do, the mod, Install / Remove with the plan first, and the dialog. copy and mod as for GameCopy.
// install_at_finish: given by the wizard's page, which installs the mod at Finish when its switch is on (no Install
// and Remove buttons then, and a folder that lacks only the mod is not shown as a fault while the switch is on).
void game_copy_view(App& app, GameCopy& gc, const std::string& copy, const std::string& mod,
                    const bool* install_at_finish = nullptr);
// What a game copy is, and how to make one, in the user's terms (a package ships no other instructions).
void game_copy_text();
// Outside Windows: the one line that says the original game needs Windows.
void windows_only_text();

// The wizard: a modal over the main window. It is opened at start when the x87-soft backend cannot run with the
// command-line options and the user settings (App::setup()), and from the menus; it can be left unfinished.
class Wizard {
public:
    // then: runs once when the wizard closes, finished or not (main: the file named on the command line).
    void open(App& app, std::function<void()> then = nullptr);
    bool is_open() const { return open_; }
    void draw(App& app);  // the shell, every UI frame (polls the probes also while closed)
    bool busy() const;    // a folder check or a probe is running (the loop keeps drawing; the script's "probe" line)
    bool acting() const { return game_copy_.acting(); }  // the original game's page installs or removes the mod

private:
    enum class Page { language, game, engines, phys2002, retail, check };
    std::vector<Page> pages_;
    size_t page_ = 0;
    bool open_ = false, entered_ = false;  // entered_: the page is drawn for the first time (focus its field)
    bool go_when_checked_ = false;         // Enter in a field: Next as soon as the folder's check has passed
    bool scale_changed_ = false;           // the first page's slider moved the interface scale: Finish keeps it
    bool unit_changed_ = false;            // the first page's time unit was chosen: Finish keeps it
    void enter_pressed(App& app);
    std::function<void()> then_;
    std::string root_, root2002_;             // as typed
    std::string pick_[3];                     // engines the user chose on the Engines page, by bts_engine_kind
    bool use2002_ = false, touched2002_ = false, other2002_ = false;
    FolderCheck check_, check2002_;
    Probe probes_[3];
    bool probed_[3] = {};                     // part of this check
    std::string copy_, mod_;                  // the original game's page: the game copy and a chosen mod, as typed
    // The page was shown once (its folder starts as the game folder chosen before); Finish installs the mod into
    // it: the page said so with this switch on it, and the user left it on.
    bool copy_shown_ = false, install_offered_ = false, install_mod_ = true;
    GameCopy game_copy_;

    std::string engine_for(App& app, int kind) const;  // what the wizard would start: a pick, else the option
    void go(App& app, int step);
    void finish(App& app);
    void close(App& app);
    bool can_go_on(App& app);
    void steps();
    void page_language(App& app);
    void page_game(App& app);
    void page_engines(App& app);
    void page_phys2002(App& app);
    void page_retail(App& app);
    void page_check(App& app);
    void start_probes(App& app);
};

}  // namespace setup
