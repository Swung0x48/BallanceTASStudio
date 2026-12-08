// The setup wizard and the checks it shares with Settings (docs/gui.md, "Setup wizard"): a game folder check run off
// the UI thread, an engine probe polled once per UI frame, and the wizard's pages. Everything the wizard decides comes
// from the core (bts_engine_resolve, bts_game_check, bts_backend_ready, bts_probe_*); the GUI holds no rule of its own.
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

// The wizard: a modal over the main window. It is opened at start when the x87-soft backend cannot run with the
// command-line options and the user settings (App::setup()), and from the menus; it can be left unfinished.
class Wizard {
public:
    // then: runs once when the wizard closes, finished or not (main: the file named on the command line).
    void open(App& app, std::function<void()> then = nullptr);
    bool is_open() const { return open_; }
    void draw(App& app);  // the shell, every UI frame (polls the probes also while closed)
    bool busy() const;    // a folder check or a probe is running (the loop keeps drawing; the script's "probe" line)

private:
    enum class Page { language, game, engines, phys2002, check };
    std::vector<Page> pages_;
    size_t page_ = 0;
    bool open_ = false, entered_ = false;  // entered_: the page is drawn for the first time (focus its field)
    std::function<void()> then_;
    std::string root_, root2002_;             // as typed
    std::string pick_[3];                     // engines the user chose on the Engines page, by bts_engine_kind
    bool use2002_ = false, touched2002_ = false, other2002_ = false;
    FolderCheck check_, check2002_;
    Probe probes_[3];
    bool probed_[3] = {};                     // part of this check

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
    void page_check(App& app);
    void start_probes(App& app);
};

}  // namespace setup
