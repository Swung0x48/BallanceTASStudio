// Game View (design 10, 13): the game's picture at the playhead, with the source choice, the exact / preview badge,
// the picture size and the playback controls. Two sources:
// - headless: the core's view (bts_view_*): the render engine replays the record and draws the playhead's frame; while
//   it replays, a posed preview may stand in. The view is opened when this window is first drawn and closed when the
//   window is closed (game_view_close).
// - the original game: Player.exe of the user's game copy, played paced after the playhead by the App's retail handle
//   (App::retail(), docs/gui.md "Game View: the original game"). This window only shows its picture and says what the
//   game is doing; the App opens, drives and closes the game.
// Nothing here waits: the view is polled once per UI frame.
#include "windows/windows.hpp"

#include "app.hpp"
#include "gl.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using ui::tr;

namespace {

struct State {
    gl::Texture texture;
    uint64_t serial = ~0ull;  // of the picture in the texture
    uint32_t flags = 0;       // its bts_view_picture_flags
    int64_t shown = -1;       // its frame
    uint64_t uploaded_ns = 0;
    bool original = false;    // the source the texture's picture came from
    uint64_t generation = 0;  // the App's retail handle it came from (App::Retail::generation)

    bts_view* view = nullptr;
    std::string opened;       // engine | game root | size the view was opened with
    // What it opened with of the settings the session reads too (App::view_settings), its game folder among them,
    // and the engines' generation then: kept until the user restarts the engines.
    std::string root, shared;
    uint64_t engines_started = 0;
    std::string open_error;   // why it could not open (for `opened`)
    bts_view_status st{};
    int drawn_frame = -2;     // the UI frame (ImGui frame count) the window was last drawn in
    uint64_t event_seen = 0;  // the view's last run start said in the log (bts_view_status.event_serial)
    int logged_state = -1;    // the view's state at the last poll while playing (-1: not playing)
    uint64_t behind_ns = 0, behind_logged_ns = 0;  // when the picture last fell behind while playing; last said
    bool failed_logged = false;

    bool install = false;     // the install dialog is asked for (its text: App::install_plan)
    win::ViewCamera camera;   // the Game View's own camera (headless pictures)
    bool head_shown = false;  // Big picture: the header lay over the picture last frame
    std::string exe, size;  // what the view opened with, with root (the tail view opens with the same)
} g;

// A Force analysis window's pick of a body in the picture (win::game_view_pick_start): the window, whether a pick is
// on its way, and what the last one said.
struct Pick {
    int window = -1;
    bool sent = false;
    std::string note;
} pk;

// ---- Play after the finish ----------------------------------------------------------------------------------------
// While playback runs past the record's last frame (App::tail_ms), a second render view, opened with past_finish,
// plays a copy of the record with frames without keys appended (the last delta), so the picture shows what the game
// does after LevelFinish: its score tally. The copy lives in a project of its own; its engine is its own and plays the
// record from its start first, undrawn, which begins kTailAheadS before the playback comes to the finish. The playback
// ends a second after the board has counted the points and the lives down to 0 (the tally is over), or at the copy's end.
constexpr double kTailMaxS = 40;   // the most game time appended
constexpr double kTailAheadS = 20; // seconds before the finish at which its engine starts
constexpr double kTailStillS = 1;  // the points and lives unchanged this long after a change: the tally is over

struct Tail {
    bts_view* view = nullptr;
    std::string opened;              // the main view's engine | root | size it opened with
    bts_project* project = nullptr;  // the copy's
    bts_record_id copy = 0;
    bts_record_id of = 0;            // the record copied, at its version
    uint64_t version = 0;
    int64_t base = 0;                // the record's frames: the copy's first appended frame
    double delta = 0;                // the appended frames' delta, ms
    bts_view_status st{};
    // the tally, from the copy's render records
    int64_t scanned = 0, finish = -1, last_change = -1;
    int32_t points = -1, lives = -1;
    bool done = false;
} tl;

void tail_close() {
    if (tl.view) bts_view_close(tl.view);
    if (tl.project) bts_project_close(tl.project);
    tl = Tail{};
}

// The copy of the current record up to its finish frame, made again when the record, its version or the finish
// changed. False when it cannot be made.
bool tail_copy(App& app, int64_t fin) {
    const bts_record_info ri = app.current();
    if (tl.project && tl.of == ri.id && tl.version == ri.version && tl.base == fin + 1) return true;
    if (tl.view) bts_view_close(tl.view);
    if (tl.project) bts_project_close(tl.project);
    const std::string opened = tl.opened;
    tl = Tail{};
    tl.opened = opened;
    const bts_frame* frames = nullptr;
    int64_t all = 0;
    if (bts_record_frames(app.project, ri.id, &frames, &all) != BTS_OK || fin < 0 || fin >= all) return false;
    const int64_t n = fin + 1;  // the frames after the finish are not played: the game takes no input then
    tl.base = n;
    tl.delta = frames[n - 1].delta_ms > 0 ? double(frames[n - 1].delta_ms) : 1000.0 / 264;
    const int64_t extra = std::min<int64_t>(int64_t(kTailMaxS * 1000 / tl.delta), 16000);
    bool ok = bts_project_new(&tl.project) == BTS_OK &&
              bts_record_create(tl.project, "tail", ri.level, n, 1000.0 / tl.delta, &tl.copy) == BTS_OK &&
              bts_edit_set_frames(tl.project, tl.copy, 0, n, frames) == BTS_OK &&
              bts_edit_insert_frames(tl.project, tl.copy, n, extra, nullptr) == BTS_OK &&
              bts_record_set(tl.project, tl.copy, "ball_order", ri.ball_order) == BTS_OK &&
              (!ri.map_path || !*ri.map_path || bts_record_set(tl.project, tl.copy, "map", ri.map_path) == BTS_OK);
    for (int32_t i = 0; ok && i < bts_quirk_count(); ++i) {
        bts_quirk_info q{};
        int32_t v = 0;
        if (bts_quirk_at(i, &q) == BTS_OK && bts_record_quirk_get(app.project, ri.id, q.id, &v) == BTS_OK)
            bts_record_quirk_set(tl.project, tl.copy, q.id, v);  // (a locked one refuses: it is on anyway)
    }
    if (!ok) {
        app.log_line(2, std::string(tr("Game View: no play after the finish: ", "游戏画面：无法继续播放通关之后：")) + bts_last_error());
        tail_close();
        tl.opened = opened;
        return false;
    }
    tl.of = ri.id, tl.version = ri.version;
    return true;
}

// The tally from the copy's render records up to the newest: the finish, then the last change of the points or the
// lives after it.
void tail_scan() {
    const bts_trace_record* recs = nullptr;
    int64_t n = 0;
    if (!tl.view || bts_view_records(tl.view, &recs, &n) != BTS_OK) return;
    for (; tl.scanned < n; ++tl.scanned) {
        const bts_trace_record& r = recs[tl.scanned];
        if (tl.finish < 0) {
            if (r.flags & BTS_TF_FINISHED) tl.finish = tl.scanned, tl.points = r.points, tl.lives = r.lives;
            continue;
        }
        if (r.points != tl.points || r.lives != tl.lives) tl.points = r.points, tl.lives = r.lives, tl.last_change = tl.scanned;
    }
    // (the board counts the points and then the lives down to 0 into the score; small score balls still in flight
    // at the finish change the points before it, so a pause alone is not its end)
    const int64_t still = int64_t(kTailStillS * 1000 / tl.delta);
    if (tl.last_change >= 0 && tl.points == 0 && tl.lives == 0 && n > tl.last_change + still) tl.done = true;
}

// The tail's picture is the one to show: past the end, once it has one at or after the record's last frame.
bool tail_shows(const App& app) { return app.tail_ms >= 0 && tl.view && tl.st.rgba && tl.st.frame >= tl.base - 1; }

// The tail's engine is wanted: past the end, or while the playback comes near it (and stays through a pause there).
bool tail_wanted(App& app) {
    if (app.tail_ms >= 0) return true;
    if (!app.playing && !tl.view) return false;
    const int64_t fin = app.tail_finish();
    const double speed = app.playback_speed();
    bts_trace_record now{}, end{};
    bts_trace* t = app.trace(app.record);
    return fin >= 0 && speed < kUnlimitedSpeed && bts_trace_frame(t, app.frame, &now) == BTS_OK &&
           bts_trace_frame(t, fin, &end) == BTS_OK && (end.game_time_ms - now.game_time_ms) / speed < kTailAheadS * 1000;
}

// The tail's view at the frame the playback has reached past the end; the tally's end stops the playback.
void tail_update(App& app) {
    app.tail_shown_ms = -1;
    if (!g.view || !tail_wanted(app) || !tail_copy(app, app.tail_finish())) return;
    const std::string key = g.exe + "|" + g.root + "|" + g.size;
    if (tl.view && key != tl.opened) bts_view_close(tl.view), tl.view = nullptr;
    if (!tl.view) {
        if (app.tail_ms < 0 && tl.opened == key) return;  // it failed to open ahead of the finish: once more there
        tl.opened = key;
        int w = 0, h = 0;
        std::sscanf(g.size.c_str(), "%dx%d", &w, &h);
        bts_view_options o{};
        o.struct_size = sizeof o;
        o.engine_path = g.exe.empty() ? nullptr : g.exe.c_str();
        o.game_root = g.root.empty() ? nullptr : g.root.c_str();
        o.width = w, o.height = h;
        o.spare = -1, o.preview = -1;
        o.past_finish = 1;
        if (bts_view_open(&o, &tl.view) != BTS_OK) {
            tl.view = nullptr;
            app.log_line(2, std::string(tr("Game View: no play after the finish: ", "游戏画面：无法继续播放通关之后：")) +
                                bts_last_error());
            if (app.tail_ms >= 0) app.tail_ms = -1, app.playing = false;
            return;
        }
        tl.scanned = 0, tl.finish = -1, tl.last_change = -1, tl.done = false;
    }
    const bts_view_camera cam = win::to_view_camera(g.camera, nullptr);
    bts_view_set_camera(tl.view, &cam);
    const int64_t total = tl.base + int64_t(kTailMaxS * 1000 / tl.delta);
    const int64_t target = std::min(tl.base - 1 + int64_t(std::max(app.tail_ms, 0.0) / tl.delta), total - 1);
    bts_view_set_target(tl.view, tl.project, tl.copy, target, app.playing ? BTS_VIEW_FOLLOW : 0);
    tl.st.struct_size = sizeof tl.st;
    bts_view_poll(tl.view, nullptr, &tl.st);
    tail_scan();
    if (tail_shows(app)) app.tail_shown_ms = double(tl.st.frame - (tl.base - 1)) * tl.delta;
    // over: the tally's end on screen, or the copy's end
    const int64_t still = int64_t(kTailStillS * 1000 / tl.delta);
    if (app.playing && ((tl.done && tl.st.frame >= tl.last_change + still) || target >= total - 1)) app.playing = false;
}


// The current record's trace record at the playhead, for the own camera (the ball's place, the game camera's).
bool frame_record(App& app, bts_trace_record& r) {
    bts_trace* t = app.trace(app.record);
    bts_trace_info ti{};
    return t && bts_trace_info_get(t, &ti) == BTS_OK && app.frame >= 0 && app.frame < ti.frames &&
           bts_trace_frame(t, app.frame, &r) == BTS_OK;
}

std::string user_setting(const char* key) {
    const char* v = nullptr;
    return bts_settings_get(key, &v) == BTS_OK && v ? v : "";
}

void close_view() {
    if (g.view) bts_view_close(g.view);
    g.view = nullptr;
    g.st = bts_view_status{};
    g.st.frame = -1;
}

void drop_picture() {
    g.texture.reset();
    g.serial = ~0ull;
    g.shown = -1;
    g.flags = 0;
}

// No Ballance game folder that passes the check: the render engine would start and fail, so the view stays closed
// until the setup is done (App::setup()).
// --game-root serves the view whatever backend it belongs to: the render engine needs only a Ballance folder.
bool no_game_folder(const App& app) {
    return app.options().game_root.empty() && (app.setup().problems & (BTS_READY_NO_GAME_ROOT | BTS_READY_GAME_ROOT_BAD));
}

// The view's run starts (why the render engine replays or restores) and, while playing, each change of its state, in
// the log: a playback whose picture stands still says there what the engine is doing.
void log_view_events(App& app) {
    if (g.st.event_serial != g.event_seen) {
        g.event_seen = g.st.event_serial;
        if (g.st.event && *g.st.event)
            app.log_line(app.playing ? 1 : 0, std::string(tr("Game View: ", "游戏画面：")) + g.st.event +
                                                  (app.playing ? tr(" (while playing)", "（播放中）") : ""));
    }
    const bool failed = g.st.state == BTS_VIEW_FAILED;
    if (failed && !g.failed_logged)
        app.log_line(2, std::string(tr("Game View: the render engine failed: ", "游戏画面：渲染引擎失败：")) +
                            (g.st.message ? g.st.message : ""));
    g.failed_logged = failed;
    // While playing: the picture falling behind (at most one line in 2 s) and its return, with how long it took.
    if (!app.playing) {
        g.logged_state = -1;
        return;
    }
    const uint64_t now = SDL_GetTicksNS();
    if (g.logged_state == BTS_VIEW_READY && g.st.state != BTS_VIEW_READY) {
        g.behind_ns = now;
        if (now - g.behind_logged_ns >= 2000000000ull) {
            g.behind_logged_ns = now;
            app.log_line(1, std::string(tr("Game View: the picture fell behind while playing: ", "游戏画面：播放中画面落后：")) +
                                win::game_view_report(app));
        }
    } else if (g.logged_state >= 0 && g.logged_state != BTS_VIEW_READY && g.st.state == BTS_VIEW_READY && g.behind_ns &&
               now - g.behind_ns >= 500000000ull) {
        char t[160];
        std::snprintf(t, sizeof t, tr("Game View: the picture caught up after %.1f s, at frame %lld",
                                      "游戏画面：%.1f 秒后画面赶上，第 %lld 帧"),
                      double(now - g.behind_ns) * 1e-9, static_cast<long long>(g.st.frame));
        app.log_line(1, t);
    }
    g.logged_state = g.st.state;
}

// Opens the view when it is not open (or reopens it after a change of the engine, the game folder, the size or the
// snapshot settings), sets the target to the playhead and polls. Closed while the source is the original game: one
// source runs at a time.
void update_view(App& app) {
    if (app.original_game() || no_game_folder(app)) {
        close_view();
        g.opened.clear();  // opened again once the setup is done, even with the same settings
        return;
    }
    std::string exe = app.options().render_engine.empty() ? user_setting("engine.render") : app.options().render_engine;
    std::string root = app.options().game_root.empty() ? user_setting("game_root.x87soft") : app.options().game_root;
    // The game folder, the process count and the snapshot settings (the view reads them when it opens, for its
    // render engine's snapshots) follow the engines: an open view keeps what it opened with until
    // the user restarts the engines, whatever the settings say meanwhile.
    std::string shared = app.view_settings();
    if (g.view && g.engines_started == app.engine_generation()) root = g.root, shared = g.shared;
    std::string size = view_size(), key = exe + "|" + size + "|" + shared;
    g.exe = exe, g.size = size;
    if (g.view && key != g.opened) {
        app.log_line(1, tr("Game View: the render engine starts again (the picture size or the engines' settings changed)",
                           "游戏画面：渲染引擎重新启动（画面尺寸或引擎设置已更改）"));
        close_view();
    }
    if (!g.view && key != g.opened) {
        g.opened = key;
        g.root = root, g.shared = shared, g.engines_started = app.engine_generation();
        g.open_error.clear();
        int w = 0, h = 0;
        std::sscanf(size.c_str(), "%dx%d", &w, &h);
        bts_view_options o{};
        o.struct_size = sizeof o;
        o.engine_path = exe.empty() ? nullptr : exe.c_str();
        o.game_root = root.empty() ? nullptr : root.c_str();
        o.width = w;
        o.height = h;
        o.share = 1;
        if (bts_view_open(&o, &g.view) != BTS_OK) {
            g.view = nullptr;
            g.open_error = bts_last_error();
            app.log_line(2, std::string(tr("Game View: ", "游戏画面：")) + g.open_error);
        }
    }
    if (!g.view) return;
    // The engines restarted and the view's settings are still what it opened with: it stays, and keeps them from here.
    g.root = root, g.shared = shared, g.engines_started = app.engine_generation();
    if (tl.view && !tail_wanted(app))  // its engine is not kept between tails
        bts_view_close(tl.view), tl.view = nullptr, tl.opened.clear();
    {
        bts_trace_record r{};
        const bts_view_camera cam = win::to_view_camera(g.camera, frame_record(app, r) ? &r : nullptr);
        bts_view_set_camera(g.view, &cam);
    }
    {
        const std::vector<uint32_t> watch = win::force_watches();
        bts_view_set_watch(g.view, watch.data(), int32_t(watch.size()));
        // (the Script debugger sets its scripts while it is drawn; closed, none)
        if (!shell::window_open("scripts")) bts_view_set_script_watch(g.view, nullptr, 0);
    }
    // (while a project is being opened the record waits for the new session, whose engine is the view's too)
    if (app.record && !app.opening()) bts_view_set_target(g.view, app.project, app.record, app.frame, app.playing ? BTS_VIEW_FOLLOW : 0);
    g.st.struct_size = sizeof g.st;
    double seek_ms = g.st.last_seek_ms;
    if (bts_view_poll(g.view, app.session, &g.st) != BTS_OK) app.log_line(3, std::string("Game View: ") + bts_last_error());
    log_view_events(app);
    if (g.st.last_seek_ms != seek_ms && g.st.last_seek_ms >= 0 && !app.playing) {
        char t[128];
        // The drawn frame: past the run's end it is the run's last frame, not the target.
        std::snprintf(t, sizeof t, tr("Game View: frame %lld drawn %.2f s after it was asked for",
                                      "游戏画面：第 %lld 帧在请求后 %.2f 秒绘制完成"),
                      static_cast<long long>(g.st.state == BTS_VIEW_PAST_END ? g.st.frame : g.st.target),
                      g.st.last_seek_ms / 1000.0);
        app.log_line(0, t);
    }
}

// The picture of the current source into the texture, when its serial changes; while playing at most display_rate
// pictures per second of wall time (design 13), the rest skipped. A source switch, or another game handle, drops the
// old picture first, so one source's picture never shows under the other's badges.
void update_picture(App& app) {
    const bool original = app.original_game();
    const App::Retail& r = app.retail();
    if (original != g.original || (original && r.generation != g.generation)) {
        drop_picture();
        g.original = original;
        g.generation = r.generation;
    }
    const bool tail = !original && tail_shows(app);
    const bts_view_status& vs = tail ? tl.st : g.st;
    const uint8_t* rgba = original ? r.st.rgba : g.view ? vs.rgba : nullptr;
    const bool live = original ? r.active : g.view != nullptr;
    // (the tail's serials apart from the view's: a picture of either replaces the other's)
    const uint64_t serial = original ? r.st.serial : tail ? vs.serial | (1ull << 62) : vs.serial;
    if (rgba && serial != g.serial) {
        uint64_t now = SDL_GetTicksNS();
        bool due = !app.playing || app.display_rate() <= 0 || now - g.uploaded_ns >= 1000000000ull / uint64_t(app.display_rate());
        if (due) {
            if (original) g.texture.upload(rgba, r.st.width, r.st.height, r.st.stride);
            else g.texture.upload(rgba, vs.width, vs.height, vs.stride);
            g.serial = serial;
            g.flags = original ? r.st.flags : vs.flags & ~uint32_t(BTS_VIEW_UNCHECKED);
            g.shown = original ? r.st.frame : vs.frame;
            g.uploaded_ns = now;
        }
    } else if (live && !rgba && g.serial != ~0ull) {
        g.serial = ~0ull;  // the source dropped its picture (another record, or an edit before it)
    }
}

// ---- The original game's words ------------------------------------------------------------------------------------

struct Line {
    std::string text;
    uint32_t colour;
};

std::string format(const char* fmt, long long a, long long b = 0, long long c = 0) {
    char t[512];
    std::snprintf(t, sizeof t, fmt, a, b, c);
    return t;
}

// What the core's refusal is about, in the user's words in both languages; the core's own text follows it.
const char* refusal_head(bts_status s) {
    switch (s) {
        case BTS_E_UNSUPPORTED: return tr("Not supported on this system", "此系统不支持");
        case BTS_E_NOT_FOUND: return tr("The original game is not set up", "原版游戏尚未设置");
        case BTS_E_BUSY: return tr("Another program runs this game copy", "另一个程序正在运行这个原版游戏目录");
        case BTS_E_NOT_READY: return tr("The game copy cannot play yet", "原版游戏目录还不能播放");
        case BTS_E_RANGE:
        case BTS_E_ARG: return tr("This record cannot be played in the original game", "这个记录不能在原版游戏中播放");
        default: return tr("The original game cannot start", "原版游戏无法启动");
    }
}

std::string result_line(const App::Retail& r) {
    const bts_retail_run_result& res = r.result;
    std::string s = tr("Result: ", "结果：");
    if (res.end_reason == BTS_END_FINISH)
        s += format(tr("level finished at frame %lld", "第 %lld 帧通关"), res.finish_frame - 1);
    else if (res.end_reason == BTS_END_GAMEOVER)
        s += format(tr("game over at frame %lld", "第 %lld 帧游戏结束"), res.frames - 1);
    else
        s += format(tr("ended after %lld frames", "共 %lld 帧后结束"), res.frames);
    if (res.sr_ms >= 0) s += " · SR " + ui::sr(res.sr_ms);
    // The HS is the game's only at a level's end (the level bonus comes then); its parts are there either way.
    if (res.hs >= 0) s += " · HS " + std::to_string(res.hs);
    else if (res.end_reason == BTS_END_FINISH) s += tr(" · no HS (the game did not give it)", " · 无 HS（游戏没有给出）");
    else s += tr(" · no HS (the level was not finished)", " · 无 HS（未通关）");
    std::string parts;
    auto part = [&](const char* name, int32_t v) {
        if (v >= 0) parts += (parts.empty() ? "" : ", ") + std::string(name) + " " + std::to_string(v);
    };
    part(tr("points", "分数"), res.points);
    part(tr("lives", "生命"), res.lives);
    part(tr("life bonus", "生命奖励"), res.life_bonus);
    part(tr("level bonus", "关卡奖励"), res.level_bonus);
    part(tr("small balls in flight", "飞行中的小分数球"), res.followers);
    if (!parts.empty()) s += " · " + parts;
    return s;
}

// The frame of the picture on screen: while playing at most display_rate pictures a second are uploaded, so the
// newest polled one may not be shown yet.
long long shown_frame(const bts_retail_status& s) { return g.serial != ~0ull ? g.shown : s.frame; }

// The input ran out: a paced game stops at the record's last frame with no LevelFinish or GameOver and waits there.
bool input_ran_out(const App& app) {
    const App::Retail& r = app.retail();
    return r.st.state == BTS_RETAIL_PLAYING && !r.have_result && r.frames > 0 && r.st.engine_frame == r.frames - 1 &&
           r.st.target == r.frames - 1;
}

std::vector<Line> original_lines(App& app) {
    std::vector<Line> out;
    const App::Retail& r = app.retail();
    const bts_retail_status& s = r.st;
    if (!app.record) return {{tr("No record.", "没有记录。"), ui::col::dim}};
    if (app.installing()) return {{tr("Installing the mod BTStudioIO…", "正在安装 BTStudioIO 模组…"), ui::col::dim}};
    if (r.closing)
        return {{tr("Waiting for the previous game to close…", "正在等待上一局游戏关闭…"), ui::col::dim}};
    // One game at a time: a record played to the end in the original game (Records) holds this view's game back.
    if (bts_record_id id = app.playing_to_end())
        return {{tr("Waiting: the original game plays ", "等待中：原版游戏正在把 ") + app.name(id) +
                     tr(" to the end (Play to the end in the original game). This view starts its game once that run "
                        "has ended.",
                        " 玩到结束（“在原版游戏中玩到结束”）。该运行结束后，这里再启动它的游戏。"),
                 ui::col::dim}};
    if (app.retail_refused()) {
        out.push_back({std::string(refusal_head(r.refusal)) + tr(": ", "：") + r.error, ui::col::error});
        // An install from this view that failed: why, under the refusal that came again.
        if (!app.install_error().empty())
            out.push_back({tr("The mod was not installed: ", "模组没有安装：") + app.install_error(), ui::col::error});
        return out;
    }
    const long long target = s.target, at = s.engine_frame;
    const bool old = s.rgba && (s.flags & BTS_VIEW_OLD);
    switch (s.state) {
        case BTS_RETAIL_IDLE:
        case BTS_RETAIL_LAUNCHING:
            if (!r.started) out.push_back({tr("Starting the game…", "正在启动游戏…"), ui::col::dim});
            else if (r.cause == App::Retail::Cause::edit)
                out.push_back({format(tr("Starting a new game: an edit changed frames the game had already played. It "
                                         "takes about 4 s, then the game catches up to frame %lld.",
                                         "正在启动新的一局：编辑改动了游戏已经玩过的帧。约需 4 秒，然后游戏追赶到第 %lld 帧。"),
                                      target),
                               ui::col::warn});
            else if (r.cause == App::Retail::Cause::back)
                out.push_back({format(tr("Starting a new game: frame %lld is behind the game and not among its kept "
                                         "pictures. It takes about 4 s, then the game catches up to it.",
                                         "正在启动新的一局：第 %lld 帧在游戏已玩到的帧之前，也不在保留的画面里。约需 4 秒，然后游戏追赶到这一帧。"),
                                      target),
                               ui::col::warn});
            else if (s.fast_forward_to >= 0 && s.fast_forward_to < target)
                out.push_back({format(tr("Starting a new game to draw the run's last frame, %lld, which the game "
                                         "played but did not draw. It takes about 4 s.",
                                         "正在启动新的一局，以绘制运行的最后一帧（第 %lld 帧）：游戏玩到了这一帧，但没有绘制它。约需 4 秒。"),
                                      s.fast_forward_to),
                               ui::col::warn});
            else
                out.push_back({format(tr("Starting a new game for frame %lld…", "正在为第 %lld 帧启动新的一局…"), target),
                               ui::col::warn});
            break;
        case BTS_RETAIL_MENU:
            out.push_back({format(tr("Loading level %lld…", "正在加载第 %lld 关…"), app.current().level), ui::col::dim});
            break;
        case BTS_RETAIL_FAST_FORWARD:
            // Playing: the game plays each new target, a few frames behind it, and its picture counts as current.
            if (app.playing && s.rgba && (s.flags & BTS_VIEW_EXACT) && !old) {
                out.push_back({format(tr("Playing · the game's picture of frame %lld · %lldx%lld", "播放中 · 游戏第 %lld 帧的画面 · %lldx%lld"),
                                      shown_frame(s), s.width, s.height),
                               ui::col::dim});
                break;
            }
            out.push_back({format(tr("Catching up to frame %lld: at frame %lld (%lld%%)", "正在追赶到第 %lld 帧：已到第 %lld 帧（%lld%%）"),
                                  s.fast_forward_to, std::max(at, -1LL), s.progress / 10),
                           ui::col::dim});
            break;
        default: break;
    }
    // A new game (not the first) is still on its way: why it was needed.
    if (r.started && s.launches > 1 && (s.state == BTS_RETAIL_MENU || s.state == BTS_RETAIL_FAST_FORWARD)) {
        if (r.cause == App::Retail::Cause::edit)
            out.push_back({tr("This is a new game: an edit changed frames the game had already played.",
                              "这是新的一局：编辑改动了游戏已经玩过的帧。"),
                           ui::col::warn});
        else if (r.cause == App::Retail::Cause::back)
            out.push_back({tr("This is a new game: the playhead went back behind the game, past its kept pictures.",
                              "这是新的一局：播放头退回到游戏已玩到的帧之前，超出了保留的画面。"),
                           ui::col::warn});
        else if (s.fast_forward_to >= 0 && s.fast_forward_to < target)
            out.push_back({tr("This is a new game: it draws the run's last frame, which the earlier game did not draw.",
                              "这是新的一局：它绘制运行的最后一帧，之前的那一局没有绘制这一帧。"),
                           ui::col::warn});
    }
    switch (s.state) {
        case BTS_RETAIL_PLAYING:
            if (input_ran_out(app))
                out.push_back({format(tr("The run ended: the input ran out at frame %lld; the game waits there.",
                                         "运行结束：输入在第 %lld 帧用完，游戏停在那里。"),
                                      at),
                               ui::col::dim});
            else if (app.playing)
                out.push_back({format(tr("Playing · the game's picture of frame %lld · %lldx%lld", "播放中 · 游戏第 %lld 帧的画面 · %lldx%lld"),
                                      shown_frame(s), s.width, s.height),
                               ui::col::dim});
            else
                out.push_back({format(tr("Frame %lld · the game's own picture · %lldx%lld", "第 %lld 帧 · 游戏自己的画面 · %lldx%lld"),
                                      target, s.width, s.height),
                               ui::col::dim});
            break;
        case BTS_RETAIL_ENDED:
            if (target > at && at >= 0)
                out.push_back({format(tr("Frame %lld is after the run's end: showing its last frame, %lld.",
                                         "第 %lld 帧在运行结束之后：显示最后一帧，第 %lld 帧。"),
                                      target, at),
                               ui::col::dim});
            else
                out.push_back({format(tr("The run ended at frame %lld.", "运行在第 %lld 帧结束。"), at), ui::col::dim});
            break;
        case BTS_RETAIL_FAILED:
            out.push_back({std::string(tr("The game stopped: ", "游戏已停止：")) + r.message, ui::col::error});
            out.push_back({tr("Click or drag on the scrub bar or the Timeline to start a new game.",
                              "在进度条或时间轴上点击或拖动，即可启动新的一局。"),
                           ui::col::dim});
            break;
        default: break;
    }
    // A picture of another frame while the game gets there: said, never shown as current. The frame it gets to is the
    // one it draws (the run's last frame for a target past the run's end).
    if (old && s.state != BTS_RETAIL_ENDED && s.state != BTS_RETAIL_FAILED)
        out.push_back({format(tr("The picture is an earlier one, of frame %lld, until the game reaches frame %lld.",
                                 "现在显示的是之前画出的第 %lld 帧的画面；游戏到达第 %lld 帧后会换成新画面。"),
                              s.frame, s.fast_forward_to),
                       ui::col::warn});
    if (s.prefix_difference >= 0)
        out.push_back({format(tr("The game did not repeat itself: the new game differs from the earlier run from frame "
                                 "%lld, so the picture may not match the trace.",
                                 "新的一局与之前的运行不一致：从第 %lld 帧起不同，画面可能与轨迹不符。"),
                              s.prefix_difference),
                       ui::col::warn});
    // The core's note on an edit the running game took (its own words).
    if (s.state != BTS_RETAIL_FAILED && !r.message.empty())
        out.push_back({std::string(tr("The game took the edit without a new game: ", "游戏已接受编辑，无需开始新的一局：")) +
                           r.message,
                       ui::col::dim});
    if (r.have_result) out.push_back({result_line(r), ui::col::soft});
    return out;
}

// ---- Header, status, picture --------------------------------------------------------------------------------------

void header(App& app) {
    const bool have = g.texture && g.serial != ~0ull;
    const bool original = app.original_game();
    // The state badge in a slot as wide as its widest label, so the controls after it keep their place (and their
    // line) as the state changes with every seek.
    const float slot_x = ImGui::GetCursorPosX();
    float slot = 0;
    for (const char* l : {tr("NO PICTURE", "无画面"), tr("OTHER FRAME", "其他帧"), tr("EXACT", "精确"), tr("PREVIEW", "预览")})
        slot = std::max(slot, ImGui::CalcTextSize(l).x + ImGui::GetFontSize() * 0.86f);
    ImGui::BeginGroup();
    if (!have) ui::badge(tr("NO PICTURE", "无画面"), ui::col::dim, ui::col::field);
    else if (g.flags & BTS_VIEW_OLD) ui::badge(tr("OTHER FRAME", "其他帧"), ui::col::dim, ui::col::field);
    else if (g.flags & BTS_VIEW_EXACT) ui::badge(tr("EXACT", "精确"), ui::col::ok, ui::col::ok_bg);
    else ui::badge(tr("PREVIEW", "预览"), ui::col::warn, ui::col::warn_bg);
    if (original)
        ui::tip(tr("Exact: the original game played and drew this frame; its score box shows the points of the frame "
                   "before, as the game draws it. Other frame: the last picture, until this frame's arrives.",
                   "精确：原版游戏玩到并绘制了这一帧；分数框显示的是前一帧的分数，游戏本身就是这样绘制的。"
                   "其他帧：在这一帧的画面到达之前显示上一张画面。"));
    else
        ui::tip(tr("Exact: the render engine simulated and drew this frame. Preview: the ball and the camera were set from "
                   "the trace on another frame's level while the engine replays; moving bodies, the HUD and effects are "
                   "that frame's. Other frame: the last picture, until this frame's arrives.",
                   "精确：渲染引擎模拟并绘制了这一帧。预览：引擎重放期间，在另一帧的关卡状态上按轨迹放置球和视角；"
                   "移动物体、HUD 和特效属于那一帧。其他帧：在这一帧的画面到达之前显示上一张画面。"));
    ImGui::SameLine(0, 0);
    ImGui::Dummy(ImVec2(std::max(0.0f, slot_x + slot - ImGui::GetCursorPosX()), ImGui::GetFrameHeight()));
    ImGui::EndGroup();
    if (!original && have && (g.flags & BTS_VIEW_MISMATCH)) {
        ui::same_line_if_fits(ui::button_width(tr("DIFFERS FROM TRACE", "与轨迹不符")));
        ui::badge(tr("DIFFERS FROM TRACE", "与轨迹不符"), ui::col::error, ui::col::error_bg);
        char t[256];
        std::snprintf(t, sizeof t, tr("The render run differs from the session's trace at frame %lld (%s).",
                                      "渲染重放与会话轨迹在第 %lld 帧不同（%s）。"),
                      static_cast<long long>(g.st.mismatch_frame), g.st.mismatch_field ? g.st.mismatch_field : "");
        ui::tip(t);
    }
    if (original && app.retail().st.prefix_difference >= 0) {
        ui::same_line_if_fits(ui::button_width(tr("DID NOT REPEAT", "未重复")));
        ui::badge(tr("DID NOT REPEAT", "未重复"), ui::col::warn, ui::col::warn_bg);
        ui::tip(tr("A new game of this record played the frames before the playhead again and differed from the earlier "
                   "run (the status line names the frame). The original game is not always single-valued.",
                   "这个记录新的一局重放了播放头之前的帧，与之前的运行不同（状态行给出帧号）。原版游戏并不总是只有一种结果。"));
    }
    // The controls wrap to more lines in a narrow window; each combo as wide as its longest choice.
    const float arrow = ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2;
    const char* names[] = {tr("Headless render", "无头渲染"), tr("Original game", "原版游戏")};
    const float source_w = std::max(ImGui::CalcTextSize(names[0]).x, ImGui::CalcTextSize(names[1]).x) + arrow;
    ui::same_line_if_fits(source_w);
    ImGui::SetNextItemWidth(source_w);
    if (ImGui::BeginCombo("##source", names[original ? 1 : 0])) {
        if (ImGui::Selectable(names[0], !original)) app.set_original_game(false);
        // Offered everywhere: off Windows the view gives the core's answer (supported on Windows only).
        if (ImGui::Selectable(names[1], original)) app.set_original_game(true);
        ImGui::EndCombo();
    }
    ui::tip(tr("The picture's source: the headless render engine, or the original game (your game copy with the mod "
               "BTStudioIO, started hidden and muted).",
               "画面来源：无头渲染引擎，或原版游戏（你的原版游戏目录加 BTStudioIO 模组，隐藏并静音启动）。"));
    std::string size = view_size();
    const float size_w = ImGui::CalcTextSize("0000x0000").x + arrow;
    ui::same_line_if_fits(size_w);
    ImGui::SetNextItemWidth(size_w);
    if (ImGui::BeginCombo("##size", size.c_str())) {
        for (const char* k : kViewSizes)
            if (ImGui::Selectable(k, size == k) && size != k)
                app.check(bts_settings_set("view.size", k), "view.size") && app.check(bts_settings_save(), "save settings");
        ImGui::EndCombo();
    }
    ui::tip(tr("Picture size (4:3, the game's shape).", "画面尺寸（4:3，即游戏的画面比例）。"));
    if (!original) {
        ui::same_line_if_fits(win::view_camera_controls_width(g.camera));
        bts_trace_record r{};
        win::view_camera_controls(g.camera, frame_record(app, r) ? &r : nullptr);
    }
    char rate[64];
    if (app.display_rate() > 0) std::snprintf(rate, sizeof rate, tr("Display ≤ %d fps", "显示 ≤ %d fps"), app.display_rate());
    else std::snprintf(rate, sizeof rate, "%s", tr("Display every picture", "显示每一张画面"));
    // The display rate at the right end of the last line, or left out where it does not fit (it would take a line
    // from the picture; Settings has it).
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize(rate).x + ImGui::GetFontSize()) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(rate).x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", rate);
    } else {
        ImGui::NewLine();
    }
}

// The lines on the render engine's or the game's state, with their colours.
std::vector<Line> status_lines(App& app) {
    if (app.original_game()) return original_lines(app);
    char t[512];
    if (no_game_folder(app))
        return {{tr("Not set up: no Ballance game folder that passes the check.", "尚未设置：没有通过检查的 Ballance 游戏目录。"),
                 ui::col::error}};
    if (!g.view) {
        std::snprintf(t, sizeof t, tr("The Game View cannot start: %s", "游戏画面无法启动：%s"), g.open_error.c_str());
        return {{t, ui::col::error}};
    }
    if (!app.record) return {{tr("No record.", "没有记录。"), ui::col::dim}};
    if (app.tail_ms >= 0) {
        std::snprintf(t, sizeof t, tr("After the finish: +%.2f s of game time, the score tally%s",
                                      "通关之后：游戏时间 +%.2f 秒，分数结算%s"),
                      app.tail_ms / 1000.0, tl.done && !app.playing ? tr(" (over)", "（已结束）") : "");
        return {{t, ui::col::soft}};
    }
    const long long target = static_cast<long long>(g.st.target);
    switch (g.st.state) {
        case BTS_VIEW_STARTING: return {{tr("Starting the render engine…", "正在启动渲染引擎…"), ui::col::dim}};
        case BTS_VIEW_SEEKING:
            std::snprintf(t, sizeof t, tr("Replaying to frame %lld: %d%%", "正在重放到第 %lld 帧：%d%%"), target,
                          g.st.progress / 10);
            return {{t, ui::col::dim}};
        case BTS_VIEW_PAST_END:
            if (g.st.rgba)
                std::snprintf(t, sizeof t, tr("Frame %lld is after the run's end (level finished or game over): showing "
                                              "its last frame, %lld.",
                                              "第 %lld 帧在重放结束（通关或游戏结束）之后：显示最后一帧，第 %lld 帧。"),
                              target, static_cast<long long>(g.st.frame));
            else
                std::snprintf(t, sizeof t, tr("Frame %lld is after the run's end (level finished or game over): no picture.",
                                              "第 %lld 帧在重放结束（通关或游戏结束）之后：没有画面。"), target);
            return {{t, ui::col::dim}};
        case BTS_VIEW_FAILED:
            std::snprintf(t, sizeof t, tr("The render engine failed: %s", "渲染引擎失败：%s"), g.st.message ? g.st.message : "");
            return {{t, ui::col::error}};
        case BTS_VIEW_READY: {
            if (app.playing)
                std::snprintf(t, sizeof t, tr("Playing · picture of frame %lld · %dx%d", "播放中 · 第 %lld 帧的画面 · %dx%d"),
                              static_cast<long long>(g.st.frame), g.st.width, g.st.height);
            else if (g.st.last_seek_ms >= 0)
                std::snprintf(t, sizeof t, tr("Frame %lld · last picture after %.2f s · %dx%d",
                                              "第 %lld 帧 · 上一张画面用时 %.2f 秒 · %dx%d"),
                              target, g.st.last_seek_ms / 1000.0, g.st.width, g.st.height);
            else std::snprintf(t, sizeof t, tr("Frame %lld · %dx%d", "第 %lld 帧 · %dx%d"), target, g.st.width, g.st.height);
            std::string s = t;
            if (g.st.flags & BTS_VIEW_UNCHECKED) s += tr(" · not checked against the trace yet", " · 尚未与轨迹核对");
            return {{s, ui::col::dim}};
        }
        default: return {};
    }
}

// The ways out of a refusal of the original game, under its message: choose another game copy (the setting
// retail.copy), install the mod into it (the install dialog), or try the same again (a copy that was in use).
void original_buttons(App& app, ImVec2 p, ImVec2 size, float y) {
    const App::Retail& r = app.retail();
    if (!app.retail_refused() || app.installing() || r.refusal == BTS_E_UNSUPPORTED || r.refusal == BTS_E_RANGE ||
        r.refusal == BTS_E_ARG)
        return;
    // The second button: the install (the copy check says it would help), the mod file (none is found; the refusal
    // may still be about the copy, so the copy's button stays), or the same again (a copy in use, or one the copy check
    // refused, once the user has changed it).
    const bool install = r.offer_install;
    const char* a = tr("Choose the game copy…", "选择原版游戏目录…");
    const char* b = install                    ? tr("Install the mod…", "安装模组…")
                    : r.offer_mod              ? tr("Choose the mod file…", "选择模组文件…")
                    : r.refusal == BTS_E_BUSY  ? tr("Try again", "重试")
                    : r.copy_refused           ? tr("Check again", "重新检查")
                                               : nullptr;
    const ImGuiStyle& st = ImGui::GetStyle();
    float bw = ImGui::CalcTextSize(a).x + st.FramePadding.x * 2;
    if (b) bw += ImGui::CalcTextSize(b).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
    ImGui::SetCursorScreenPos(ImVec2(p.x + (size.x - bw) * 0.5f, y));
    if (ImGui::Button(a))
        app.dialog_folder([&app](const std::string& path) {
            if (app.check(bts_settings_set("retail.copy", path.c_str()), "retail.copy") &&
                app.check(bts_settings_save(), "save settings"))
                app.log_line(1, tr("original game: the game copy is ", "原版游戏：原版游戏目录为 ") + path);
        });
    ui::tip(tr("The folder of your own Ballance copy with BML+ that the Studio plays in (the setting retail.copy).",
               "本软件用来播放的、装有 BML+ 的你自己的 Ballance 目录（设置项 retail.copy）。"));
    if (b) {
        ImGui::SameLine();
        if (ImGui::Button(b)) {
            if (install) {
                app.request_install_plan();
                g.install = true;
            } else if (r.offer_mod) {
                app.dialog_open(App::Files::any, [&app](const std::string& path) {
                    if (app.check(bts_settings_set("retail.mod", path.c_str()), "retail.mod") &&
                        app.check(bts_settings_save(), "save settings"))
                        app.log_line(1, tr("original game: the mod file is ", "原版游戏：模组文件为 ") + path);
                });
            } else {
                app.retry_retail();
            }
        }
        if (r.offer_mod && !install)
            ui::tip(tr("BTStudioIO.bmodp, the Studio's mod for the original game (the setting retail.mod). "
                       "BTStudioIO_start.exe and BTStudioIO_nofocus.dll must be in the same folder.",
                       "BTStudioIO.bmodp，即本软件用于原版游戏的模组（设置项 retail.mod）。"
                       "BTStudioIO_start.exe 和 BTStudioIO_nofocus.dll 必须放在同一个文件夹中。"));
        else if (r.copy_refused && !install)
            ui::tip(tr("Checks the game copy again, after you changed it.", "在你修改原版游戏目录之后重新检查它。"));
    }
    ImGui::SetCursorScreenPos(p);
}

// The install dialog: the core's plan, word for word, then Install or Cancel. Nothing but the mod file changes. The plan
// and the install run off the UI thread (App::install_plan, App::install_mod).
void install_dialog(App& app) {
    const char* id = "###install_mod";
    if (g.install && !ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    // Centred every frame: the dialog grows when the plan arrives.
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    std::string title = std::string(tr("Install the mod BTStudioIO", "安装 BTStudioIO 模组")) + id;
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const App::ModJob* plan = app.install_plan();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40);
    if (plan) ImGui::TextUnformatted(plan->text.c_str());
    else ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Checking the game copy…", "正在检查原版游戏目录…"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImVec2 bs(ImGui::GetFontSize() * 7, 0);
    ImGui::BeginDisabled(!plan || plan->status != BTS_OK || copy_gate::plan_refused(plan->text));
    if (ImGui::Button(tr("Install", "安装"), bs)) {
        app.install_mod();  // then the game is started again (App::retail_jobs)
        g.install = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel", "取消"), bs)) {
        g.install = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// The picture, letterboxed, or the placeholder; with the score and SR of the trace drawn over it (headless only: the
// original game's picture has the game's own score box).
// The header and the status lines in a box over the picture's top left (Big picture), while the mouse is over the
// Game View or one of the box's menus is open; nothing moves when it comes and goes.
void head_over(App& app, ImVec2 corner, float width) {
    const bool show = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
                      (g.head_shown && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
    g.head_shown = show;
    if (!show) return;
    const float em = ImGui::GetFontSize();
    ImGui::SetCursorScreenPos(corner);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::col::vec(ui::col::panel, 0.88f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, em * 0.3f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 0.5f, em * 0.4f));
    if (ImGui::BeginChild("##gv_head", ImVec2(width, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar)) {
        header(app);
        ImGui::PushTextWrapPos(0.0f);
        for (const Line& l : status_lines(app)) ImGui::TextColored(ui::col::vec(l.colour), "%s", l.text.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// full: Big picture, the picture alone in the window, letterboxed at 4:3, the header over it.
// The answer to a pick sent: a mechanism (or the ball) goes to the window that asked; anything else leaves a note and
// the pick mode on.
void pick_update(App& app) {
    if (pk.window < 0 && pk.window != win::kScriptPick) return;
    const char* asker = pk.window == win::kScriptPick ? "scripts" : win::force_window_id(pk.window);
    if (!shell::window_open(asker) || app.original_game()) {
        pk = Pick{};
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        pk = Pick{};
        return;
    }
    if (!pk.sent || !g.view) return;
    bts_view_pick_info r{};
    if (bts_view_pick_result(g.view, &r) != BTS_OK || r.state == BTS_VIEW_PICK_PENDING) return;
    pk.sent = false;
    const std::string name = r.name ? r.name : "";
    if (r.state != BTS_VIEW_PICK_DONE) {
        pk.note = std::string(tr("The pick failed: ", "点选失败：")) + (r.message ? r.message : "");
    } else if (pk.window == win::kScriptPick && (r.kind == BTS_PICK_MECHANISM || r.kind == BTS_PICK_BALL || r.kind == BTS_PICK_FIXED)) {
        win::scripts_set_object(app, r.object, name);  // the Script debugger: any body
        pk = Pick{};
    } else if (r.kind == BTS_PICK_MECHANISM || r.kind == BTS_PICK_BALL) {
        win::force_set_target(app, pk.window, r.kind == BTS_PICK_MECHANISM ? r.object : 0u, name);
        pk = Pick{};
    } else if (r.kind == BTS_PICK_FIXED) {
        pk.note = name + tr(" does not move: click a mechanism.", " 不会动：请点一个机关。");
    } else if (r.kind == BTS_PICK_STALE) {
        pk.note = tr("The picture changed meanwhile: click again.", "画面刚刚变了：请再点一次。");
    } else {
        pk.note = pk.window == win::kScriptPick ? tr("Nothing with physics there: click an object.", "那里没有物理物体：请点一个物体。")
                                               : tr("Nothing with physics there: click a mechanism.", "那里没有物理物体：请点一个机关。");
    }
}

// The pick mode over the picture: a cross at the mouse, a click sends the pick of that pixel, a banner says what to do.
void pick_input(App& app, ImVec2 p, ImVec2 size, ImVec2 pic_at, ImVec2 pic) {
    char head[160];
    const int n = pk.window + 1;
    if (pk.window == win::kScriptPick)
        std::snprintf(head, sizeof head, "%s", tr("Click an object to see its scripts in the Script debugger · Esc cancels",
                                                  "点一个物体，在脚本调试器中查看它的脚本 · Esc 取消"));
    else
        std::snprintf(head, sizeof head,
                      n > 1 ? tr("Click a mechanism to analyse it in Force analysis %d · Esc cancels", "点一个机关，在受力分析 %d 中分析它 · Esc 取消")
                            : tr("Click a mechanism to analyse it in Force analysis · Esc cancels", "点一个机关，在受力分析中分析它 · Esc 取消"),
                      n);
    float fx = 0, fy = 0;
    if (win::pick_overlay("##gv_pick", p, size, pic_at, pic, head, pk.sent ? tr("Looking…", "查找中…") : pk.note, fx, fy) && g.view) {
        if ((g.flags & BTS_VIEW_EXACT) && !(g.flags & BTS_VIEW_OLD) && g.texture.width() > 0) {
            if (bts_view_pick(g.view, g.shown, fx * float(g.texture.width()), fy * float(g.texture.height())) == BTS_OK)
                pk.sent = true, pk.note.clear();
        } else {
            pk.note = tr("Wait for this frame's exact picture, then click.", "请等这一帧的精确画面出来再点。");
        }
    }
    (void)app;
}

void picture_area(App& app, ImVec2 size, bool full = false) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ui::col::rgb(full ? ui::col::menu_bg : ui::col::picture), full ? 0.0f : 3.0f);
    const bool have = g.texture && g.serial != ~0ull;
    const bool original = app.original_game();
    // the picture's place: 4:3 in the box (the texture's own shape once there is one)
    ImVec2 pic(std::min(size.x, size.y * 4.0f / 3.0f), 0);
    pic.y = pic.x * 0.75f;
    if (have) {
        const float s = std::min(size.x / float(g.texture.width()), size.y / float(g.texture.height()));
        pic = ImVec2(float(g.texture.width()) * s, float(g.texture.height()) * s);
    }
    const ImVec2 pic_at(p.x + (size.x - pic.x) * 0.5f, p.y + (size.y - pic.y) * 0.5f);
    if (have) {
        ImVec2 img = pic, at = pic_at;
        dl->AddImage(g.texture.id(), at, ImVec2(at.x + img.x, at.y + img.y));
        if (!(g.flags & BTS_VIEW_EXACT) || (g.flags & BTS_VIEW_OLD)) {
            // Not this frame's exact picture: say so on the picture itself.
            char label[96];
            if (g.flags & BTS_VIEW_OLD)
                std::snprintf(label, sizeof label, original ? tr("frame %lld · earlier picture", "第 %lld 帧 · 之前的画面") : tr("frame %lld", "第 %lld 帧"),
                              static_cast<long long>(g.shown));
            else std::snprintf(label, sizeof label, "%s", tr("PREVIEW", "预览"));
            ImFont* mono = ui::font_mono();
            float fs = ImGui::GetFontSize() * 1.6f, pad = ImGui::GetFontSize() * 0.5f;
            ImVec2 ts = mono->CalcTextSizeA(fs, FLT_MAX, 0, label);
            ImVec2 a(at.x + (img.x - ts.x) * 0.5f, at.y + img.y - ts.y - pad * 3);
            dl->AddRectFilled(ImVec2(a.x - pad, a.y - pad * 0.4f), ImVec2(a.x + ts.x + pad, a.y + ts.y + pad * 0.4f),
                              ui::col::rgb(ui::col::warn_bg, 220), 4.0f);
            dl->AddText(mono, fs, a, ui::col::rgb(ui::col::warn), label);
        }
    } else {
        const char* line1 = tr("No game picture yet", "暂无游戏画面");
        std::vector<Line> lines = status_lines(app);
        Line first = lines.empty() ? Line{"", ui::col::dim} : lines.front();
        ImVec2 s1 = ImGui::CalcTextSize(line1);
        float wrap = std::max(size.x - ImGui::GetFontSize() * 2, 50.0f);
        ImVec2 s2 = ImGui::CalcTextSize(first.text.c_str(), nullptr, false, wrap);
        // The two texts and the buttons under them as one block, centred in the box and never above its top: a long
        // reason at a large interface scale must not run out of the box over what is drawn below it.
        const float fs = ImGui::GetFontSize(), gap = fs * 0.15f;
        const bool buttons = original || no_game_folder(app) || !g.view;
        const float block = s1.y + gap * 2 + s2.y + (buttons ? fs * 0.8f + ImGui::GetFrameHeight() : 0);
        const float top = std::max(p.y + fs * 0.5f, p.y + (size.y - block) * 0.5f);
        dl->PushClipRect(p, ImVec2(p.x + size.x, p.y + size.y), true);
        dl->AddText(ImVec2(p.x + (size.x - s1.x) * 0.5f, top), ui::col::rgb(ui::col::soft), line1);
        dl->AddText(ImGui::GetFont(), fs, ImVec2(p.x + (size.x - s2.x) * 0.5f, top + s1.y + gap * 2),
                    ui::col::rgb(first.colour), first.text.c_str(), nullptr, wrap);
        dl->PopClipRect();
        // The buttons stay inside the box too, over the text if the box is that small.
        float below = std::min(top + s1.y + gap * 2 + s2.y + fs * 0.8f, p.y + size.y - ImGui::GetFrameHeight() - fs * 0.3f);
        // A missing game folder or render engine: the ways to set it, under the message.
        if (!original && (no_game_folder(app) || !g.view)) {
            const ImGuiStyle& st = ImGui::GetStyle();
            float bw = ImGui::CalcTextSize(tr("Setup wizard…", "设置向导…")).x + ImGui::CalcTextSize(tr("Settings…", "设置…")).x +
                       st.FramePadding.x * 4 + st.ItemSpacing.x;
            ImGui::SetCursorScreenPos(ImVec2(p.x + (size.x - bw) * 0.5f, below));
            shell::setup_buttons(app, no_game_folder(app) ? "game_root.x87soft" : "engine.render");
            ImGui::SetCursorScreenPos(p);
        }
        if (original) original_buttons(app, p, size, below);
    }

    bts_trace* t = original ? nullptr : app.trace(app.record);
    bts_trace_info ti{};
    bts_trace_record r{};
    // (Big picture: the game's own score box and lives show them, and the dashboard the SR)
    if (!full && t && bts_trace_info_get(t, &ti) == BTS_OK && app.frame < ti.frames && bts_trace_frame(t, app.frame, &r) == BTS_OK) {
        ImFont* mono = ui::font_mono();
        float fs = ImGui::GetFontSize() * 1.15f;
        char left[64], right[64];
        std::snprintf(left, sizeof left, "%d · ♥ %d", r.points, r.lives);
        if (r.sr_ms >= 0) std::snprintf(right, sizeof right, "SR %s", ui::sr(r.sr_ms).c_str());
        else std::snprintf(right, sizeof right, "SR -");
        float rw = mono->CalcTextSizeA(fs, FLT_MAX, 0, right).x, pad = ImGui::GetFontSize() * 0.8f;
        dl->AddText(mono, fs, ImVec2(p.x + pad, p.y + pad * 0.8f), ui::col::rgb(ui::col::bright), left);
        dl->AddText(mono, fs, ImVec2(p.x + size.x - rw - pad, p.y + pad * 0.8f), ui::col::rgb(ui::col::bright), right);
    }
    if (full) {
        const float em = ImGui::GetFontSize();
        head_over(app, ImVec2(pic_at.x + em * 0.5f, pic_at.y + em * 0.5f), std::max(em * 12, std::min(pic.x - em, em * 36)));
        ImGui::SetCursorScreenPos(p);
    }
    if (have && !original && pk.window != -1) {
        pick_input(app, p, size, pic_at, pic);
    } else if (have && !original) {
        bts_trace_record fr{};
        win::view_camera_input(g.camera, p, size, frame_record(app, fr) ? &fr : nullptr);
    } else {
        ImGui::Dummy(size);
    }
}



void controls(App& app) {
    bts_record_info cur = app.current();
    ui::transport(app, "##gv_transport");
    ImGui::SameLine(0, ImGui::GetFontSize() * 0.6f);
    // Scrub bar over the whole record (none without frames).
    int64_t f = app.frame, lo = 0, hi = cur.frames - 1;
    if (cur.frames > 0) {
        ui::push_mono();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderScalar("##gv_scrub", ImGuiDataType_S64, &f, &lo, &hi, "%lld")) app.seek(f);
        ui::pop_font();
    }
}

}  // namespace

void win::game_view(App& app) {
    g.drawn_frame = ImGui::GetFrameCount();
    update_view(app);
    tail_update(app);
    update_picture(app);
    pick_update(app);
    if (shell::picture_mode(false)) {  // Big picture: the picture alone, the header over it on hover
        picture_area(app, ImGui::GetContentRegionAvail(), true);
        install_dialog(app);
        return;
    }
    header(app);
    float controls_h = ImGui::GetFrameHeightWithSpacing() + ImGui::GetFontSize() * 0.15f;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    std::vector<Line> lines = status_lines(app);
    // The status lines wrap (a long message names a path); the picture gets what they leave.
    float height = 0;
    for (const Line& l : lines)
        height += ImGui::CalcTextSize(l.text.c_str(), nullptr, false, avail.x).y + ImGui::GetStyle().ItemSpacing.y;
    picture_area(app, ImVec2(avail.x, std::max(avail.y - controls_h - height, ImGui::GetFontSize() * 3)));
    ImGui::PushTextWrapPos(0.0f);
    for (const Line& l : lines) {
        ImGui::TextColored(ui::col::vec(l.colour), "%s", l.text.c_str());
        const char* build = app.original_game() ? app.retail().st.engine_build : g.view ? g.st.engine_build : nullptr;
        if (&l == &lines.front() && ImGui::IsItemHovered() && build && *build) ui::tip(build);
    }
    ImGui::PopTextWrapPos();
    controls(app);
    install_dialog(app);
}

void win::game_view_hidden(const App& app) {
    if (!g.view || g.engines_started == app.engine_generation()) return;
    // The engines restarted while the view was not drawn: with other settings its engine ends now (and the view
    // opens again when it is drawn), with the same ones it stays.
    if (g.shared != app.view_settings()) close_view(), g.opened.clear();
    else g.engines_started = app.engine_generation();
}

bool win::engines_wait(const App& app) {
    return app.engine_settings_wait() || (g.view && g.shared != app.view_settings());
}

void win::game_view_engines(std::vector<bts_engine_state>& out) {
    out.assign(8, bts_engine_state{});
    int32_t n = 0;
    if (!g.view || bts_view_engines(g.view, out.data(), int32_t(out.size()), &n) != BTS_OK) n = 0;
    out.resize(size_t(std::clamp(n, 0, int32_t(out.size()))));
}

void win::game_view_close() {
    tail_close();
    close_view();
    drop_picture();
    g.opened.clear();
}

bool win::game_view_settled(App& app, bool checked) {
    // A window not drawn in the last UI frame (closed, or a hidden tab) shows nothing: nothing to wait for.
    const bool shown = g.drawn_frame >= ImGui::GetFrameCount() - 1;
    if (!shown || !app.record) return true;
    if (app.original_game()) {
        // The App's rule (App::retail_settled), and the picture it settled on uploaded; with the install dialog open,
        // its plan there too.
        const App::Retail& r = app.retail();
        return app.retail_settled() && (!r.st.rgba || g.serial == r.st.serial) && !(g.install && !app.install_plan());
    }
    if (!g.view) return true;
    // A check needs a trace that can still reach the frame: none without a session (the backend is not set up) or
    // after a failed run, so the picture is not waited for past its arrival then.
    bts_trace* t = app.trace(app.record);
    bts_trace_info ti{};
    checked = checked && t && bts_trace_info_get(t, &ti) == BTS_OK && ti.state != BTS_TRACE_FAILED;
    switch (g.st.state) {
        case BTS_VIEW_READY:  // with checked: also compared with the session's trace (equal or marked)
            return g.st.target == app.frame && g.serial == g.st.serial &&
                   !(checked && (g.st.flags & BTS_VIEW_UNCHECKED));
        case BTS_VIEW_PAST_END: return g.serial == g.st.serial;  // the run's last frame, uploaded
        case BTS_VIEW_FAILED: return true;
        default: return false;
    }
}

// The picture has arrived: the loop may sleep again even when the session has no trace to check it against yet (no
// engine, or its run failed). With the original game: until the game has settled at the playhead (its due new games
// and settle times need polls).
bool win::game_view_waiting(App& app) {
    if (app.original_game()) return !game_view_settled(app, false);
    return g.view && !game_view_settled(app, false);
}

std::string win::game_view_report(App& app) {
    // Not drawn: the view was not polled, so its state would be an old one (game_view_settled did not wait).
    if (g.drawn_frame < ImGui::GetFrameCount() - 1) return "not drawn (closed or a hidden tab): no picture waited for";
    char t[1024];
    if (app.original_game()) {
        static const char* const states[] = {"IDLE", "LAUNCHING", "MENU", "FAST_FORWARD", "PLAYING", "ENDED", "FAILED"};
        const App::Retail& r = app.retail();
        const bts_retail_status& s = r.st;
        std::snprintf(t, sizeof t,
                      "source original state %s target %lld engine frame %lld picture frame %lld %dx%d flags%s%s "
                      "uploaded %d launches %d prefix_difference %lld cause %s%s result %s%s%s%s%s",
                      s.state >= 0 && s.state <= 6 ? states[s.state] : "?", static_cast<long long>(s.target),
                      static_cast<long long>(s.engine_frame), static_cast<long long>(s.frame), s.width, s.height,
                      (s.flags & BTS_VIEW_EXACT) ? " EXACT" : "", (s.flags & BTS_VIEW_OLD) ? " OLD" : "",
                      s.rgba && g.serial == s.serial ? 1 : 0, s.launches, static_cast<long long>(s.prefix_difference),
                      r.cause == App::Retail::Cause::edit ? "edit" : r.cause == App::Retail::Cause::back ? "back" : "none",
                      r.closing ? " closing" : "",
                      !r.have_result                                ? "none"
                      : r.result.end_reason == BTS_END_FINISH       ? "finish"
                      : r.result.end_reason == BTS_END_GAMEOVER     ? "gameover"
                                                                    : "other",
                      !app.retail_refused() ? "" : " refused ", !app.retail_refused() ? "" : bts_status_name(r.refusal),
                      !app.retail_refused() && s.state != BTS_RETAIL_FAILED ? "" : " message ",
                      app.retail_refused() ? r.error.c_str() : s.state == BTS_RETAIL_FAILED ? r.message.c_str() : "");
        return t;
    }
    static const char* const states[] = {"IDLE", "STARTING", "SEEKING", "READY", "PAST_END", "FAILED"};
    if (!g.view) return "no view: " + g.open_error;
    std::snprintf(t, sizeof t, "state %s target %lld picture frame %lld %dx%d flags%s%s%s%s%s mismatch %lld%s%s",
                  g.st.state >= 0 && g.st.state <= 5 ? states[g.st.state] : "?", static_cast<long long>(g.st.target),
                  static_cast<long long>(g.st.frame), g.st.width, g.st.height,
                  (g.st.flags & BTS_VIEW_EXACT) ? " EXACT" : "", (g.st.flags & BTS_VIEW_PREVIEW) ? " PREVIEW" : "",
                  (g.st.flags & BTS_VIEW_OLD) ? " OLD" : "", (g.st.flags & BTS_VIEW_UNCHECKED) ? " UNCHECKED" : "",
                  (g.st.flags & BTS_VIEW_MISMATCH) ? " MISMATCH" : "", static_cast<long long>(g.st.mismatch_frame),
                  g.st.state == BTS_VIEW_FAILED ? " message " : "", g.st.state == BTS_VIEW_FAILED && g.st.message ? g.st.message : "");
    return t;
}

void win::game_view_pick_start(App& app, int window) {
    if (pk.window == window) {
        pk = Pick{};
        return;
    }
    pk = Pick{};
    pk.window = window;
    if (app.playing) app.toggle_play();
    shell::open_window(app, "game_view");
}
void win::game_view_pick_cancel() { pk = Pick{}; }
int win::game_view_picking() { return pk.window; }
const std::string& win::game_view_pick_note() { return pk.note; }

bool win::game_view_can_pick(const App& app, std::string* why) {
    const char* no = app.original_game() ? tr("The original game's picture cannot be clicked: switch the Game View to the "
                                              "headless picture.",
                                              "原版游戏的画面不能点选：请把游戏画面切回无头渲染。")
                     : !g.view ? tr("Open the Game View with its headless picture first.", "请先打开游戏画面（无头渲染）。")
                               : nullptr;
    if (why) *why = no ? no : "";
    return !no;
}

bts_view* win::game_view_handle() { return g.view && g.drawn_frame >= ImGui::GetFrameCount() - 1 ? g.view : nullptr; }
bool win::game_view_picture(int64_t& frame, uint32_t& flags) {
    if (!game_view_handle() || g.serial == ~0ull) return false;
    frame = g.shown, flags = g.flags;
    return true;
}

bool win::game_view_body(uint32_t object, bts_view_body& out) {
    return g.view && object && bts_view_body_get(g.view, object, &out) == BTS_OK;
}

bool win::game_view_shape(uint32_t object, const float*& points, int32_t& point_count, const uint16_t*& triangles,
                          int32_t& triangle_count) {
    return g.view && object && bts_view_body_shape(g.view, object, &points, &point_count, &triangles, &triangle_count) == BTS_OK;
}

bool win::pick_overlay(const char* id, ImVec2 p, ImVec2 size, ImVec2 pic_at, ImVec2 pic, const char* head,
                       const std::string& note, float& fx, float& fy) {
    ImGui::SetCursorScreenPos(p);
    ImGui::InvisibleButton(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 m = ImGui::GetIO().MousePos;
    const bool inside = m.x >= pic_at.x && m.y >= pic_at.y && m.x < pic_at.x + pic.x && m.y < pic_at.y + pic.y;
    const float em = ImGui::GetFontSize();
    if (ImGui::IsItemHovered() && inside) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImU32 c = ui::col::rgb(ui::col::warn);
        dl->AddLine(ImVec2(m.x - em, m.y), ImVec2(m.x - em * 0.3f, m.y), c, 2.0f);
        dl->AddLine(ImVec2(m.x + em * 0.3f, m.y), ImVec2(m.x + em, m.y), c, 2.0f);
        dl->AddLine(ImVec2(m.x, m.y - em), ImVec2(m.x, m.y - em * 0.3f), c, 2.0f);
        dl->AddLine(ImVec2(m.x, m.y + em * 0.3f), ImVec2(m.x, m.y + em), c, 2.0f);
        dl->AddCircle(m, em * 0.65f, c, 24, 1.5f);
    }
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left) && inside && pic.x > 0 && pic.y > 0;
    if (clicked) fx = (m.x - pic_at.x) / pic.x, fy = (m.y - pic_at.y) / pic.y;
    // the banner over the picture's bottom, between the score and the lives (the header lies over its top)
    const float w = std::max(ImGui::CalcTextSize(head).x, ImGui::CalcTextSize(note.c_str()).x) + em;
    const ImVec2 a(pic_at.x + (pic.x - w) * 0.5f, pic_at.y + pic.y - em * 3.4f);
    dl->AddRectFilled(a, ImVec2(a.x + w, a.y + em * 2.6f), ui::col::rgb(ui::col::warn_bg, 225), 4.0f);
    dl->AddText(ImVec2(a.x + em * 0.5f, a.y + em * 0.25f), ui::col::rgb(ui::col::warn), head);
    dl->AddText(ImVec2(a.x + em * 0.5f, a.y + em * 1.35f), ui::col::rgb(ui::col::text), note.c_str());
    return clicked;
}
