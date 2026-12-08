#include "app.hpp"

#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <utility>

using ui::tr;

namespace {

double now_s() { return double(SDL_GetTicksNS()) * 1e-9; }

std::string clock_text() {
    SDL_Time t = 0;
    SDL_DateTime d{};
    if (!SDL_GetCurrentTime(&t) || !SDL_TimeToDateTime(t, &d, true)) return "";
    char buf[24];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d.%03d", d.hour, d.minute, d.second, d.nanosecond / 1000000);
    return buf;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string extension(const std::string& path) {
    size_t slash = path.find_last_of("/\\"), dot = path.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    return lower(path.substr(dot));
}

// File dialog results, handed from SDL's callback (possibly another thread) to the UI thread.
std::mutex g_dialog_mutex;
std::vector<std::pair<int, std::string>> g_dialog_results;

void SDLCALL dialog_done(void* userdata, const char* const* files, int) {
    std::lock_guard lock(g_dialog_mutex);
    g_dialog_results.emplace_back(int(intptr_t(userdata)), files && files[0] ? files[0] : "");
}

const SDL_DialogFileFilter kTas[] = {{"TAS records (*.tas)", "tas"}, {"All files", "*"}};
const SDL_DialogFileFilter kProject[] = {{"TAS Studio projects (*.btsproj)", "btsproj"}, {"All files", "*"}};
const SDL_DialogFileFilter kEither[] = {{"Projects and TAS records", "btsproj;tas"}, {"All files", "*"}};
const SDL_DialogFileFilter kAny[] = {{"All files", "*"}};

std::pair<const SDL_DialogFileFilter*, int> filters(App::Files f) {
    switch (f) {
        case App::Files::tas: return {kTas, 2};
        case App::Files::project: return {kProject, 2};
        case App::Files::project_or_tas: return {kEither, 2};
        default: return {kAny, 1};
    }
}

const char* end_reason(int code) {
    switch (code) {
        case BTS_END_INPUT: return tr("input ended", "输入结束");
        case BTS_END_FINISH: return tr("LevelFinish", "通关");
        case BTS_END_GAMEOVER: return tr("game over", "游戏结束");
        case BTS_END_END_FRAME: return tr("end frame", "到达结束帧");
        case BTS_END_CANCELLED: return tr("cancelled", "已取消");
        default: return tr("error", "错误");
    }
}

}  // namespace

App::App(AppOptions options) : opt_(std::move(options)) {
    bts_project_new(&project);
    const char* lang = nullptr;
    chinese = bts_settings_get("language", &lang) == BTS_OK && lang && std::string(lang) == "zh";
    refresh_setup();
}

App::~App() {
    close_session();
    bts_project_close(project);
}

// ---------------------------------------------------------------------------------------------------------------------
// Frame loop

void App::poll() {
    std::vector<std::pair<int, std::string>> results;
    {
        std::lock_guard lock(g_dialog_mutex);
        results.swap(g_dialog_results);
    }
    for (auto& [id, path] : results) {
        auto it = dialogs_.find(id);
        if (it == dialogs_.end()) continue;
        PathFn fn = std::move(it->second);
        dialogs_.erase(it);
        if (!path.empty()) fn(path);
    }

    hover_frame = hover_next_;
    hover_next_ = -1;
    clamp_playhead();

    // The records a window points at may have gone (removed, another project).
    if (record && !info(record).id) select_record(bts_project_record_count(project) ? bts_project_record_at(project, 0) : 0);
    if (compare_reference && !info(compare_reference).id) compare_reference = 0;
    if (compare_other && !info(compare_other).id) compare_other = 0;
    if (compare_reference != synced_reference_ || compare_other != synced_other_) {
        if (compare_reference) set_project_setting("compare.reference", name(compare_reference));
        if (compare_other) {
            // compare_other goes first; the further records the Compare window lists after it stay.
            std::string first = name(compare_other), list = first, others = project_setting("compare.others");
            for (size_t a = 0; a < others.size();) {
                size_t b = std::min(others.find(',', a), others.size());
                if (std::string n = others.substr(a, b - a); !n.empty() && n != first) list += "," + n;
                a = b + 1;
            }
            set_project_setting("compare.others", list);
        }
        synced_reference_ = compare_reference;
        synced_other_ = compare_other;
    }

    drop_comparisons(false);
    // A backend change (toolbar, Settings, undo) restarts the engines, also when none runs: the readiness and the
    // overrides are the other backend's now.
    if (backend() != setup_backend_ || (session && backend() != session_backend_)) restart_session();
    if (!session) return;
    bts_notice notices[64];
    int32_t count = 0;
    do {
        if (!check(bts_session_poll(session, notices, 64, &count), "poll")) break;
        for (int32_t i = 0; i < count; ++i) handle(notices[i]);
        if (count) ++changes;
    } while (count == 64);
}

void App::handle(const bts_notice& n) {
    std::string who = n.record ? name(n.record) + ": " : "";
    switch (n.kind) {
        case BTS_NOTICE_RUN_STARTED:
            run_start_[n.record] = now_s();
            log_line(0, who + tr("run started", "开始模拟"));
            break;
        case BTS_NOTICE_RUN_FINISHED: {
            double spent = run_start_.count(n.record) ? now_s() - run_start_[n.record] : 0;
            run_start_.erase(n.record);
            char buf[256];
            std::snprintf(buf, sizeof buf, tr("simulated %s frames in %.2f s, %s", "模拟了 %s 帧，用时 %.2f 秒，%s"),
                          ui::frames(n.first).c_str(), spent, end_reason(n.code));
            std::string text = who + buf;
            bts_trace_info ti{};
            if (bts_trace* t = trace(n.record); t && bts_trace_info_get(t, &ti) == BTS_OK && n.code != BTS_END_ERROR) {
                if (ti.sr_ms >= 0) text += " · SR " + ui::sr(ti.sr_ms);
                // The HS as the game counts it at the level end, with the small score balls' part when there is one.
                double hs = NAN, pending = NAN;
                if (ti.valid_frames > 0 && bts_trace_channel(t, "hs", ti.valid_frames - 1, 1, &hs) == BTS_OK &&
                    bts_trace_channel(t, "hs_pending", ti.valid_frames - 1, 1, &pending) == BTS_OK &&
                    std::isfinite(hs) && std::isfinite(pending)) {
                    if (pending > 0)
                        std::snprintf(buf, sizeof buf, tr(" · HS %.0f (%.0f + %.0f in flight)", " · HS %.0f（%.0f + 未收 %.0f）"),
                                      hs + pending, hs, pending);
                    else
                        std::snprintf(buf, sizeof buf, " · HS %.0f", hs);
                    text += buf;
                }
                std::snprintf(buf, sizeof buf, " · TraceHash %016" PRIx64, ti.trace_hash);
                text += buf;
            }
            if (n.text && *n.text) text += std::string(" · ") + n.text;
            log_line(n.code == BTS_END_ERROR ? 3 : 1, text);
            break;
        }
        case BTS_NOTICE_CAUGHT_UP: log_line(0, who + tr("caught up with the input", "已追上输入")); break;
        case BTS_NOTICE_INVALIDATED:
            log_line(0, who + tr("stale from frame ", "过期自帧 ") + ui::frames(n.first));
            break;
        case BTS_NOTICE_DETERMINISM:
            log_line(3, who + tr("determinism mismatch at frame ", "确定性不一致，帧 ") + ui::frames(n.first) + ": " +
                            n.text);
            break;
        case BTS_NOTICE_ENGINE_ERROR: log_line(3, who + tr("engine error: ", "引擎错误：") + n.text); break;
        case BTS_NOTICE_LEVEL:
            log_line(0, tr("level data ready: level ", "关卡数据就绪：第 ") + std::to_string(n.code) + tr("", " 关"));
            break;
        case BTS_NOTICE_LOG: log_line(std::clamp(n.code, 0, 3), who + n.text); break;
        case BTS_NOTICE_EDIT_AHEAD:
            log_line(0, who + tr("edit at frame ", "编辑于帧 ") + ui::frames(n.first) +
                            tr(" went to the running engine", " 已直接送入运行中的引擎"));
            break;
        default: break;
    }
}

void App::advance(double dt) {
    if (!playing) return;
    const bts_frame* frames = nullptr;
    int64_t n = 0;
    if (!record || bts_record_frames(project, record, &frames, &n) != BTS_OK || n == 0) {
        playing = false;
        return;
    }
    double speed = playback_speed();
    if (speed >= kUnlimitedSpeed) {
        bts_trace* t = trace(record);
        int64_t ready = t ? bts_trace_frames_ready(t) : 0;
        frame = std::clamp<int64_t>(std::max<int64_t>(ready - 1, frame), 0, n - 1);
    } else {
        play_ms_ += dt * 1000.0 * speed;
        while (frame + 1 < n && play_ms_ >= frames[frame + 1].delta_ms) play_ms_ -= frames[++frame].delta_ms;
    }
    if (frame + 1 >= n) playing = false;
}

void App::hover(int64_t f) { hover_next_ = f; }

// ---------------------------------------------------------------------------------------------------------------------
// Reading

bts_record_info App::info(bts_record_id id) const {
    bts_record_info i{};
    if (id && bts_record_info_get(project, id, &i) == BTS_OK) return i;
    return bts_record_info{};
}

std::string App::name(bts_record_id id) const {
    bts_record_info i = info(id);
    return i.id ? i.name : "";
}

bts_trace* App::trace(bts_record_id id) {
    bts_trace* t = nullptr;
    if (!session || !id || bts_trace_get(session, id, &t) != BTS_OK) return nullptr;
    return t;
}

const bts_level* App::level_data(int32_t level) {
    const bts_level* l = nullptr;
    if (!session || bts_level_get(session, level, &l) != BTS_OK) return nullptr;
    return l;
}

std::string App::project_setting(const char* key) const {
    const char* v = nullptr;
    if (bts_project_get_setting(project, key, &v) != BTS_OK || !v) return "";
    return v;
}

bool App::set_project_setting(const char* key, const std::string& value) {
    if (project_setting(key) == value) return true;
    bool ok = check(bts_project_set_setting(project, key, value.c_str()), key);
    if (ok) ++changes;
    return ok;
}

std::string App::backend() const {
    std::string b = project_setting("backend");
    return b.empty() ? "x87soft" : b;
}

double App::playback_speed() const {
    std::string s = project_setting("playback_speed");
    double v = std::atof(s.c_str());
    if (!s.empty() && v == 0) return kUnlimitedSpeed;  // the core's "unlimited"
    return v > 0 ? v : 1.0;
}

void App::set_playback_speed(double speed) {
    char v[32];
    std::snprintf(v, sizeof v, "%g", speed >= kUnlimitedSpeed ? 0.0 : speed);
    set_project_setting("playback_speed", v);
}

int App::display_rate() const {
    std::string s = project_setting("view.display_rate");
    return s.empty() ? 60 : std::atoi(s.c_str());
}

void App::set_display_rate(int rate) { set_project_setting("view.display_rate", std::to_string(rate)); }

const bts_comparison* App::comparison(bts_record_id other, uint64_t* serial, std::string* error) {
    Comparison& e = comparisons_[other];
    double now = now_s();
    e.asked = now;
    bts_trace* a = other && compare_reference != other ? trace(compare_reference) : nullptr;
    bts_trace* b = a ? trace(other) : nullptr;
    bts_trace_info ia{}, ib{};
    bool ready = b && bts_trace_info_get(a, &ia) == BTS_OK && bts_trace_info_get(b, &ib) == BTS_OK && ia.valid_frames &&
                 ib.valid_frames;
    // The key: both traces (version, valid frames, state, hash) and the reference's markers.
    std::string key;
    std::vector<int64_t> frames;
    std::vector<const char*> names;
    if (ready) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "%d:%" PRIu64 ":%" PRId64 ":%d:%" PRIx64 "|%d:%" PRIu64 ":%" PRId64 ":%d:%" PRIx64 "|",
                      compare_reference, ia.version, ia.valid_frames, ia.state, ia.trace_hash, other, ib.version,
                      ib.valid_frames, ib.state, ib.trace_hash);
        key = buf;
        const bts_marker* markers = nullptr;
        int32_t marker_count = 0;
        bts_marker_list(project, compare_reference, &markers, &marker_count);
        for (int32_t i = 0; i < marker_count; ++i) {
            frames.push_back(markers[i].frame);
            names.push_back(markers[i].name);
            key += std::to_string(markers[i].frame) + markers[i].name + ";";
        }
    }
    bool running = ia.state == BTS_TRACE_RUNNING || ib.state == BTS_TRACE_RUNNING;
    if (key != e.key && !(e.result && running && now - e.made < 0.25)) {
        if (e.result) bts_comparison_free(e.result);
        e = Comparison{nullptr, key, "", now, now, ++comparison_serial_};
        if (ready) {
            bts_compare_options o{};
            o.struct_size = sizeof o;
            o.marker_frames = frames.data();
            o.marker_names = names.data();
            o.marker_count = int32_t(frames.size());
            // BTS_E_NOT_READY (fewer than two ball positions yet, at the start of a run) is not an error.
            if (bts_status s = bts_compare(a, b, &o, &e.result); s != BTS_OK) {
                e.result = nullptr;
                if (s != BTS_E_NOT_READY) e.error = bts_last_error(), check(s, "compare");
            }
        }
    }
    if (serial) *serial = e.serial;
    if (error) *error = e.error;
    return e.result;
}

void App::drop_comparisons(bool all) {
    double now = now_s();
    for (auto it = comparisons_.begin(); it != comparisons_.end();) {
        if (!all && now - it->second.asked < 5.0) {
            ++it;
            continue;
        }
        if (it->second.result) bts_comparison_free(it->second.result);
        it = comparisons_.erase(it);
    }
}

const Reading& App::reading() {
    reading_.refresh(*this);
    return reading_;
}

// ---------------------------------------------------------------------------------------------------------------------
// Writing

void App::log_line(int level, std::string text) {
    if (log.size() >= 20000) log.erase(log.begin(), log.begin() + 2000);
    log.push_back({clock_text(), level, std::move(text)});
}

bool App::check(bts_status s, const char* what) {
    if (s == BTS_OK) return true;
    log_line(3, std::string(what) + ": " + bts_last_error() + " (" + bts_status_name(s) + ")");
    return false;
}

bool App::edited(bts_status s, const char* what) {
    if (!check(s, what)) return false;
    ++changes;
    clamp_playhead();
    return true;
}

void App::clamp_playhead() {
    int64_t n = current().frames;
    frame = std::clamp<int64_t>(frame, 0, std::max<int64_t>(n - 1, 0));
    if (selection.first >= n) selection = {};
    else if (selection.first + selection.count > n) selection.count = n - selection.first;
}

void App::select_record(bts_record_id id) {
    if (id == record) return;
    record = id;
    selection = {};
    playing = false;
    play_ms_ = 0;
    frame = 0;
    ++changes;
}

void App::remove_record(bts_record_id id) {
    if (session) bts_session_cancel(session, id);
    if (!check(bts_record_remove(project, id), "remove record")) return;
    followed_.erase(id);
    ++changes;
}

void App::seek(int64_t f) {
    int64_t n = current().frames;
    frame = std::clamp<int64_t>(f, 0, std::max<int64_t>(n - 1, 0));
    playing = false;
    play_ms_ = 0;
}

void App::step(int64_t delta) { seek(frame + delta); }

void App::toggle_play() {
    bool start = !playing && current().frames > 0;
    if (start && frame + 1 >= current().frames) seek(0);
    playing = start;
    play_ms_ = 0;
}

void App::undo() {
    bts_status s = bts_edit_undo(project);
    if (s != BTS_E_NOTHING) edited(s, "undo");
}

void App::redo() {
    bts_status s = bts_edit_redo(project);
    if (s != BTS_E_NOTHING) edited(s, "redo");
}

// ---------------------------------------------------------------------------------------------------------------------
// Simulation

bool App::open_session() {
    if (session) return true;
    std::string backend = this->backend();
    bts_session_options o{};
    o.struct_size = sizeof o;
    o.backend = backend == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
    std::string engine = engine_override(backend), root = game_root_override(backend);
    o.engine_path = engine.empty() ? nullptr : engine.c_str();
    o.game_root = root.empty() ? nullptr : root.c_str();
    if (bts_session_open(project, &o, &session) != BTS_OK) {
        session = nullptr;
        session_error = bts_last_error();
        log_line(3, tr("cannot start the engines: ", "无法启动引擎：") + session_error);
        return false;
    }
    session_backend_ = backend;
    session_error.clear();
    // The session starts its engines with the first run; whether they came up shows in the run's lines.
    log_line(1, tr("starting engines, backend ", "正在启动引擎，后端 ") + backend);
    return true;
}

void App::close_session() {
    drop_comparisons(true);
    if (session) bts_session_close(session);
    session = nullptr;
    run_start_.clear();
    ++changes;
}

void App::simulate(bts_record_id id) {
    bts_record_info i = info(id);
    if (!i.id) return;
    if (i.level < 1) {
        log_line(2, std::string(i.name) + tr(": no level set (Records window)", "：未设置关卡（记录窗口）"));
        return;
    }
    followed_.insert(id);  // also when the engines cannot start: restart_session() tries again
    bind_overrides();
    if (!run_setup_.ready) {
        log_line(2, std::string(i.name) + tr(": not simulated: the backend ", "：未模拟：后端 ") + backend() +
                        tr(" is not set up (see the red line under the toolbar)", " 尚未设置完成（见工具栏下的红色提示）"));
        return;
    }
    if (!open_session()) return;
    int32_t priority = id == record ? BTS_PRIORITY_EDITING
                       : id == compare_reference || id == compare_other ? BTS_PRIORITY_COMPARE
                                                                        : BTS_PRIORITY_BACKGROUND;
    check(bts_session_simulate(session, id, priority, 0), "simulate");
}

void App::simulate_all() {
    for (int32_t i = 0; i < bts_project_record_count(project); ++i) simulate(bts_project_record_at(project, i));
}

void App::cancel(bts_record_id id) {
    followed_.erase(id);
    if (session) check(bts_session_cancel(session, id), "cancel");
}

void App::restart_session() {
    std::set<bts_record_id> again = followed_;
    close_session();
    refresh_setup();
    session_error.clear();
    for (bts_record_id id : again) simulate(id);
}

bool App::blocked(bts_record_id id) const { return !run_setup_.ready && followed_.count(id); }

bool App::busy() { return session && bts_session_busy(session); }

void App::bind_overrides() {
    if (!override_backend_.empty() || (opt_.engine.empty() && opt_.game_root.empty())) return;
    override_backend_ = backend();
    refresh_setup();
}

std::string App::engine_override(const std::string& backend) const {
    return override_backend_.empty() || override_backend_ == backend ? opt_.engine : "";
}

std::string App::game_root_override(const std::string& backend) const {
    return override_backend_.empty() || override_backend_ == backend ? opt_.game_root : "";
}

App::Setup App::ready(const std::string& backend) const {
    std::string engine = engine_override(backend), root = game_root_override(backend);
    bts_session_options o{};
    o.struct_size = sizeof o;
    o.backend = backend == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
    o.engine_path = engine.empty() ? nullptr : engine.c_str();
    o.game_root = root.empty() ? nullptr : root.c_str();
    bts_ready_info r{};
    r.struct_size = sizeof r;
    if (bts_backend_ready(&o, &r) != BTS_OK) return {false, 0, bts_last_error()};
    return {r.ready != 0, r.problems, r.message ? r.message : ""};
}

void App::refresh_setup() {
    setup_backend_ = backend();
    setup_ = ready("x87soft");
    run_setup_ = setup_backend_ == "x87soft" ? setup_ : ready(setup_backend_);
}

bool App::setup_busy() const {
    bool b = wizard.busy();
    for (const auto& [key, check] : folder_checks) b = b || check.busy();
    return b;
}

void App::drop_overrides(bool engine, bool game_root, bool render_engine) {
    if (engine) opt_.engine.clear();
    if (game_root) opt_.game_root.clear();
    if (render_engine) opt_.render_engine.clear();
}

std::string App::status() {
    if (!session && !run_setup_.ready && !followed_.empty()) return tr("Not set up", "尚未设置完成");
    if (!session) return session_error.empty() ? "" : tr("No engine (see Log)", "没有引擎（见日志）");
    // The current record's run first, then any other running record.
    std::vector<bts_record_id> ids{record};
    ids.insert(ids.end(), followed_.begin(), followed_.end());
    for (bts_record_id id : ids) {
        bts_trace* t = trace(id);
        bts_trace_info ti{};
        if (!t || bts_trace_info_get(t, &ti) != BTS_OK || ti.state != BTS_TRACE_RUNNING) continue;
        int64_t total = std::max<int64_t>(info(id).frames, 1);
        char buf[200];
        double spent = run_start_.count(id) ? now_s() - run_start_[id] : 0;
        // The current record's name is in the toolbar already; the percentage first, so it survives a cut.
        std::string who = id == record ? "" : " " + name(id);
        std::snprintf(buf, sizeof buf, tr("Simulating%s · %d%% · %s / %s · %.2f s", "模拟中%s · %d%% · %s / %s · %.2f 秒"),
                      who.c_str(), int(100 * ti.valid_frames / total), ui::frames(ti.valid_frames).c_str(),
                      ui::frames(total).c_str(), spent);
        return buf;
    }
    return busy() ? tr("Starting engines…", "正在启动引擎…") : "";
}

// ---------------------------------------------------------------------------------------------------------------------
// Files

void App::new_project() {
    close_session();
    bts_project_close(project);
    project = nullptr;
    bts_project_new(&project);
    after_open();
}

void App::after_open() {
    followed_.clear();
    record = 0;
    frame = 0;
    selection = {};
    playing = false;
    select_record(bts_project_record_count(project) ? bts_project_record_at(project, 0) : 0);
    bts_record_id ref = 0, other = 0;
    std::string others = project_setting("compare.others");
    bts_record_find(project, project_setting("compare.reference").c_str(), &ref);
    bts_record_find(project, others.substr(0, others.find(',')).c_str(), &other);
    compare_reference = synced_reference_ = ref;
    compare_other = synced_other_ = other;
    refresh_setup();  // the project's backend may be another one
    ++changes;
}

bool App::open(const std::string& path, int32_t level) {
    if (extension(path) == ".tas") {
        new_project();
        add_recent(path);
        if (level > 0) return import_tas(path, level);
        request_import(path);
        return true;
    }
    bts_project* p = nullptr;
    if (!check(bts_project_open(path.c_str(), &p), "open project")) return false;
    close_session();
    bts_project_close(project);
    project = p;
    after_open();
    add_recent(path);
    log_line(1, tr("opened ", "已打开 ") + path);
    simulate_all();
    return true;
}

bool App::save(const std::string& path) {
    std::string target = path.empty() ? bts_project_path(project) : path;
    if (target.empty()) {
        dialog_save(Files::project, "project.btsproj", [this](const std::string& p) { save(p); });
        return false;
    }
    if (extension(target) != ".btsproj") target += ".btsproj";
    if (!check(bts_project_save(project, target.c_str()), "save project")) return false;
    add_recent(target);
    log_line(1, tr("saved ", "已保存 ") + target);
    return true;
}

bool App::import_tas(const std::string& path, int32_t level) {
    bts_record_id id = 0;
    if (!check(bts_record_import_tas(project, path.c_str(), level, &id), "import .tas")) return false;
    ++changes;
    select_record(id);
    bts_record_info i = info(id);
    log_line(1, tr("imported ", "已导入 ") + std::string(i.name) + " (" + ui::frames(i.frames) + tr(" frames, level ", " 帧，第 ") +
                    std::to_string(level) + tr(")", " 关）"));
    if (level > 0) simulate(id);
    return true;
}

void App::request_import(const std::string& path) {
    // A .tas does not hold its level. The name is only a guess, so the dialog always asks and the guess presets it.
    int32_t level = guess_level(path);
    if (level > 0 && !opt_.ask_level) {
        import_tas(path, level);
        return;
    }
    import_path = path;
    import_level = level > 0 ? level : 1;
    import_guessed = level > 0;
}

void App::add_recent(const std::string& path) {
    recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
    recent.insert(recent.begin(), path);
    if (recent.size() > 10) recent.resize(10);
}

void App::dialog_open(Files files, PathFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = std::move(fn);
    auto [f, n] = filters(files);
    SDL_ShowOpenFileDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, f, n, nullptr, false);
}

void App::dialog_save(Files files, const std::string& suggested, PathFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = std::move(fn);
    auto [f, n] = filters(files);
    SDL_ShowSaveFileDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, f, n,
                           suggested.empty() ? nullptr : suggested.c_str());
}

void App::dialog_folder(PathFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = std::move(fn);
    SDL_ShowOpenFolderDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, nullptr, false);
}

void App::after_saving(std::function<void()> fn) {
    if (bts_project_dirty(project)) unsaved_then = std::move(fn);
    else fn();
}

// ---------------------------------------------------------------------------------------------------------------------

namespace {

int32_t level_in(std::string s) {
    s = lower(s);
    static const char* const tags[] = {"level", "lv", "sr", "hs", "l"};
    for (size_t i = 0; i < s.size(); ++i) {
        if (i > 0 && std::isalpha(static_cast<unsigned char>(s[i - 1]))) continue;
        for (const char* tag : tags) {
            size_t len = std::char_traits<char>::length(tag);
            if (s.compare(i, len, tag) != 0) continue;
            size_t j = i + len;
            while (j < s.size() && (s[j] == '_' || s[j] == '-' || s[j] == ' ')) ++j;
            size_t k = j;
            while (k < s.size() && k < j + 2 && std::isdigit(static_cast<unsigned char>(s[k]))) ++k;
            if (k == j || (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k])))) continue;
            int v = std::atoi(s.substr(j, k - j).c_str());
            if (v >= 1 && v <= 13) return v;
        }
    }
    return 0;
}

}  // namespace

int32_t guess_level(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    std::string file = slash == std::string::npos ? path : path.substr(slash + 1);
    std::string dir = slash == std::string::npos ? "" : path.substr(0, slash);
    size_t up = dir.find_last_of("/\\");
    std::string folder = up == std::string::npos ? dir : dir.substr(up + 1);
    if (int32_t l = level_in(file.substr(0, file.rfind('.')))) return l;
    return level_in(folder);
}
