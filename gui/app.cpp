#include "app.hpp"

#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
std::vector<std::pair<int, std::vector<std::string>>> g_dialog_results;

void SDLCALL dialog_done(void* userdata, const char* const* files, int) {
    std::vector<std::string> chosen;
    for (int i = 0; files && files[i]; ++i) chosen.emplace_back(files[i]);
    std::lock_guard lock(g_dialog_mutex);
    g_dialog_results.emplace_back(int(intptr_t(userdata)), std::move(chosen));
}

const SDL_DialogFileFilter kTas[] = {{"TAS records (*.tas)", "tas"}, {"All files", "*"}};
const SDL_DialogFileFilter kProject[] = {{"TAS Studio projects (*.btsproj)", "btsproj"}, {"All files", "*"}};
const SDL_DialogFileFilter kEither[] = {{"Projects and TAS records", "btsproj;tas"}, {"All files", "*"}};
const SDL_DialogFileFilter kAny[] = {{"All files", "*"}};
const SDL_DialogFileFilter kMap[] = {{"Ballance levels (*.nmo)", "nmo;NMO"}, {"All files", "*"}};

std::pair<const SDL_DialogFileFilter*, int> filters(App::Files f) {
    switch (f) {
        case App::Files::tas: return {kTas, 2};
        case App::Files::project: return {kProject, 2};
        case App::Files::project_or_tas: return {kEither, 2};
        case App::Files::map: return {kMap, 2};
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

// Why a restore did not happen, in the user's words: a short phrase for the run status and a sentence for the log and
// tooltips. From the failure kind first, then from the engine's reason text (engine/host: the host's answers, the
// restore's check and its apply), with one sentence for a reason not listed here.
struct Why {
    std::string brief, sentence;
};
Why restore_why(int32_t code, const std::string& text) {
    auto has = [&](const char* s) { return text.find(s) != std::string::npos; };
    auto why = [](const char* be, const char* bz, const char* se, const char* sz) { return Why{tr(be, bz), tr(se, sz)}; };
    if (code == BTS_RESTORE_FAILURE_LOST)
        return why("the snapshot could not be put back", "快照无法恢复",
                   "The engine began to put the snapshot back and could not finish it exactly; that engine was closed.",
                   "引擎开始恢复快照，但没能完全准确地恢复；这个引擎已关闭。");
    if (code == BTS_RESTORE_FAILURE_NO_ANSWER)
        return why("the engine did not answer", "引擎没有回应",
                   "The engine did not answer the request to go back to the snapshot in time, or it ended.",
                   "引擎没有及时回应回到快照的请求，或者已经退出。");
    if (has("keeps no snapshots"))
        return why("this engine keeps no snapshots", "这个引擎不保存快照",
                   "This engine keeps no snapshots (the 2002 DLL backend never does).",
                   "这个引擎不保存快照（2002 DLL 后端一律不保存）。");
    if (has("no state at or before"))
        return why("no snapshot before the edit", "修改处之前没有快照",
                   "The engine held no snapshot at or before the edited frame.", "引擎在修改的帧及之前没有快照。");
    if (has("an earlier restore failed"))
        return why("an earlier restore had failed", "之前的恢复失败过",
                   "An earlier return to a snapshot failed in this engine, so it could not be used again.",
                   "这个引擎之前恢复快照失败过，因此不能再用。");
    if (has("ended with an error"))
        return why("the engine's last run had failed", "引擎上一次模拟出错",
                   "The engine's last run ended with an error, so its snapshots could not be used.",
                   "引擎上一次模拟以错误结束，所以它的快照不能使用。");
    if (has("no level loaded"))
        return why("the engine had no level loaded", "引擎没有载入关卡",
                   "The engine had no level loaded, so it held no snapshot.", "引擎没有载入关卡，所以没有快照。");
    if (has("another engine build") || has("another first state") || has("not this engine's history"))
        return why("the snapshot is another engine's", "快照来自另一个引擎",
                   "The stored snapshot was written by another engine build or for another start of the level, so this "
                   "engine cannot use it.",
                   "保存的快照由另一个引擎版本写入，或对应关卡的另一次开局，所以这个引擎不能用它。");
    if (has("cannot be read") || has("does not parse") || has("does not unpack") ||
        has("file of the snapshot is missing") || has("the file holds the state of frame"))
        return why("the snapshot file could not be read", "快照文件无法读取",
                   "The snapshot's file in the snapshot folder is missing or damaged.",
                   "快照目录中这个快照的文件缺失或已损坏。");
    if (has("no first state"))
        return why("the level had not started yet", "关卡尚未开始",
                   "The engine had not reached the start of the level, so it could not take a stored snapshot.",
                   "引擎还没有运行到关卡开始，所以无法使用保存的快照。");
    if (has("shared block cannot hold"))
        return why("no room for the snapshot's records", "放不下快照的记录",
                   "The session has no room for the records and events up to the snapshot.",
                   "会话放不下到这个快照为止的记录和事件。");
    if (has("not made yet"))
        return why("an object of the snapshot does not exist yet", "快照中的物体尚未出现",
                   "The snapshot holds an object the game has not made yet at this point, and the engine cannot make "
                   "it.",
                   "快照中有一个游戏此时还没有创建的物体，引擎无法创建它。");
    if (has("no snapshot carries") || has("more than 256 nodes") || has("constant state of the block") ||
        has("its own process only") || has("holds an address no part carries"))
        return why("part of the game cannot be stored", "游戏的一部分无法保存",
                   "At the snapshot a script held data of its own that a snapshot cannot carry.",
                   "快照时，某个脚本持有快照无法保存的数据。");
    if (has("the scripts: "))
        return why("script state no longer fits", "脚本状态不再匹配",
                   "The engine cannot apply the saved script state to the current scripts.",
                   "引擎无法把保存的脚本状态应用到当前脚本。");
    if (has("made after the state") || has("made or dropped after the state") || has("destroyed after the state") ||
        has("has no known birth") ||
        has("has no entity") || has("objects of the scene") || has("holds no record of the"))
        return why("an object was made or removed after the snapshot", "快照之后有物体被创建或移除",
                   "An object of the game was made or removed after the snapshot in a way the engine cannot undo "
                   "exactly.",
                   "快照之后，游戏中有物体被创建或移除，引擎无法准确撤销。");
    if (has("collision surface"))
        return why("a collision shape changed after the snapshot", "快照之后碰撞形状变了",
                   "A collision shape of the level changed after the snapshot in a way the engine cannot undo exactly.",
                   "快照之后，关卡的碰撞形状发生了变化，引擎无法准确撤销。");
    if (has("physics handle") || has("Set Physics Spring"))
        return why("a physics link could not be made again", "物理连接无法重建",
                   "At the snapshot a script held a physics link (a spring, joint or force) that the engine cannot "
                   "make again exactly.",
                   "快照时，某个脚本持有的物理连接（弹簧、关节或力）无法被引擎准确重建。");
    if (has("changed after the state") || has("changed its columns"))
        return why("the game changed in a way a restore cannot undo", "游戏发生了恢复无法撤销的变化",
                   "Part of the game changed after the snapshot in a way the engine cannot undo exactly.",
                   "快照之后，游戏的某部分发生了变化，引擎无法准确撤销。");
    if (has("do not read back") || has("does not read back") || has("not a tree") || has("cannot be made"))
        return why("the snapshot could not be read", "快照无法读取",
                   "The engine could not read its snapshot back.", "引擎无法读回它的快照。");
    if (has("short RESTORE") || has("unknown restore flags") || has("names no file of the store") ||
        has("no store folder"))
        return why("the engine did not understand the request", "引擎无法理解请求",
                   "The engine did not understand the request to go back to a snapshot (another version of the "
                   "engine?).",
                   "引擎无法理解回到快照的请求（引擎版本不同？）。");
    return why("the engine could not use its snapshot", "引擎无法使用快照",
               "The engine could not go back to its snapshot.", "引擎无法回到它的快照。");
}

// "42 MB", "0.4 MB", "1.2 GB": the size of the snapshots held.
std::string state_size(uint64_t bytes) {
    char buf[32];
    double mb = double(bytes) / (1024.0 * 1024.0);
    if (mb >= 1024) std::snprintf(buf, sizeof buf, "%.1f GB", mb / 1024);
    else if (mb >= 10 || mb == 0) std::snprintf(buf, sizeof buf, "%.0f MB", mb);
    else std::snprintf(buf, sizeof buf, "%.1f MB", mb);
    return buf;
}

// The setting "snapshots": seconds of game time, or "off" (the core's rule: a positive number is on; unset and
// "on" are on).
bool snapshots_setting_on() {
    const char* v = nullptr;
    if (bts_settings_get("snapshots", &v) != BTS_OK) return false;
    if (!v || !*v || !std::strcmp(v, "on")) return true;
    char* end = nullptr;
    double s = std::strtod(v, &end);
    return *v && end && *end == 0 && s > 0 && s < 1e9;
}

}  // namespace

App::App(AppOptions options) : opt_(std::move(options)) {
    bts_project_new(&project);
    const char* lang = nullptr;
    chinese = bts_settings_get("language", &lang) == BTS_OK && lang && std::string(lang) == "zh";
    const char* unit = nullptr;
    ui::set_game_seconds(bts_settings_get("time_unit", &unit) == BTS_OK && unit && std::string(unit) == "game");
    if (const char* v = nullptr; bts_settings_get("ui.scale", &v) == BTS_OK && v && *v) {
        float f = float(std::atof(v));
        if (f >= kMinScale * 100 && f <= kMaxScale * 100) f /= 100;  // a percent, as the slider shows it
        if (f >= kMinScale && f <= kMaxScale) ui_scale = f;
        else log_line(2, tr("the setting ui.scale is not a scale from 0.75 to 2 and is not used: ",
                            "设置 ui.scale 不是 0.75 到 2 之间的缩放值，未采用：") + std::string(v));
    }
    refresh_setup();
}

void App::ask_settings_migration(const char* version, std::function<void()> then) {
    settings_older = true;
    settings_older_version = version;
    settings_then = std::move(then);
    uint64_t files = 0, bytes = 0;
    if (!check(bts_snapshot_store_size(&files, &bytes), "measure snapshots") || !files) return;
    if (bytes < 1024) old_snapshot_size = std::to_string(bytes) + " B";
    else if (bytes < 1024 * 1024) old_snapshot_size = std::to_string((bytes + 512) / 1024) + " KB";
    else old_snapshot_size = state_size(bytes);
}

App::~App() {
    if (opening_.valid()) session = opening_.get().session;
    struct CloseLog {
        SDL_IOStream*& f;
        ~CloseLog() { if (f) SDL_CloseIO(f), f = nullptr; }
    } close_log{log_file_};  // after the closing lines below
    close_retail();  // the games first: the handles read the project
    cancel_play_to_end();
    if (retail_closing_.valid()) retail_closing_.wait(), log_closed();
    drop_game_runs(0);
    close_session();
    bts_project_close(project);
}

// ---------------------------------------------------------------------------------------------------------------------
// Frame loop

void App::poll() {
    if (opening_.valid() && opening_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) finish_opening();
    // The project file changed on disk (once a second; said once until the next open, save or reload).
    if (const uint64_t now = SDL_GetTicksNS(); now - disk_checked_ns_ > 1000000000ull && can_reload() && !disk_changed_) {
        disk_checked_ns_ = now;
        SDL_PathInfo info{};
        if (SDL_GetPathInfo(bts_project_path(project), &info) && (info.size != disk_size_ || info.modify_time != disk_time_)) {
            disk_changed_ = true;
            log_line(1, tr("the project file changed on disk: File → Reload project shows the changes",
                           "工程文件在磁盘上被改动了：“文件 → 重新载入工程”可以看到这些改动"));
        }
    }
    std::vector<std::pair<int, std::vector<std::string>>> results;
    {
        std::lock_guard lock(g_dialog_mutex);
        results.swap(g_dialog_results);
    }
    for (auto& [id, paths] : results) {
        auto it = dialogs_.find(id);
        if (it == dialogs_.end()) continue;
        PathsFn fn = std::move(it->second);
        dialogs_.erase(it);
        if (!paths.empty()) fn(paths);
    }

    hover_frame = hover_next_;
    hover_next_ = -1;
    clamp_playhead();
    sync_compare_frame();

    // The records a window points at may have gone (removed, another project).
    if (record && !info(record).id) select_record(bts_project_record_count(project) ? bts_project_record_at(project, 0) : 0);
    std::vector<bts_record_id> gone;
    for (const auto& [id, run] : game_runs_)
        if (!info(id).id) gone.push_back(id);
    for (bts_record_id id : gone) drop_game_runs(id);
    std::erase_if(end_errors_, [this](const auto& e) { return !info(e.first).id; });
    if (compare_reference && !info(compare_reference).id) compare_reference = 0;
    if (compare_other && !info(compare_other).id) compare_other = 0;
    // A game side whose game trace has gone is the record's headless trace again.
    if (compare_reference_game && !game_run(compare_reference)) compare_reference_game = false;
    if (compare_other_game && !game_run(compare_other)) compare_other_game = false;
    std::erase_if(compare_games, [this](bts_record_id id) { return !game_run(id); });
    if (compare_reference != synced_reference_ || compare_other != synced_other_) {
        // The settings name records, and so the headless sides only.
        if (compare_reference && !compare_reference_game) set_project_setting("compare.reference", name(compare_reference));
        if (compare_other && !compare_other_game) {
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
    retail_jobs();
    update_end_run();
    update_retail();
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
    update_snapshots();
}

void App::update_snapshots() {
    if (!session || !ss_on_) return;
    for (bts_record_id id : followed_) {
        bts_snapshot_info i{};
        i.struct_size = sizeof i;
        if (bts_session_snapshots(session, id, &i) != BTS_OK) continue;
        SnapshotHeld& h = ss_[id].held;
        h.enabled = i.enabled != 0, h.states = i.states, h.restores = i.restores, h.refusals = i.refusals;
        h.check = i.check, h.bytes = i.bytes, h.oldest = i.oldest_frame, h.newest = i.newest_frame;
        if (h.states > 0) ss_[id].seen_oldest = h.oldest;
    }
}

const App::SnapshotRun* App::snapshot_run(bts_record_id id) const {
    auto it = ss_.find(id);
    return it == ss_.end() || it->second.run.how == SnapshotRun::How::none ? nullptr : &it->second.run;
}

void App::handle(const bts_notice& n) {
    std::string who = n.record ? name(n.record) + ": " : "";
    switch (n.kind) {
        case BTS_NOTICE_RUN_STARTED: {
            run_start_[n.record] = now_s();
            log_line(0, who + tr("run started", "开始模拟"));
            // After an edit: the run continued from a snapshot (first = its frame) or replayed from frame 0. A first
            // run, or any run of a session without snapshots, says nothing.
            auto it = ss_.find(n.record);
            if (!ss_on_ || it == ss_.end()) break;
            SnapshotTrack& t = it->second;
            const bool after_edit = t.edit_frame >= 0 || !t.why.empty() || t.restored >= 0;
            if (n.first > 0) {
                t.run = {SnapshotRun::How::continued, n.first, t.restore_ms, "", ""};
            } else if (!after_edit) {
                t.run = {};  // a run from frame 0 with no edit behind it (Simulate again): nothing to say
            } else {
                SnapshotRun r;
                r.how = SnapshotRun::How::replayed;
                if (!t.why.empty()) {
                    r.why = t.why, r.why_long = t.why_long;
                } else if (t.fault) {
                    r.why = tr("snapshots are off for this record", "这个记录的快照已关闭");
                    r.why_long = t.fault_lost
                                     ? tr("Snapshots are off for this record after a snapshot could not be put back "
                                          "exactly.",
                                          "这个记录的一个快照无法准确恢复，它的快照已关闭。")
                                     : tr("Snapshots are off for this record after a continued run differed from its "
                                          "replay.",
                                          "这个记录的一次继续模拟与重放结果不一致，它的快照已关闭。");
                } else if (!t.at_edit.enabled) {
                    r.why = tr("this engine keeps no snapshots", "这个引擎不保存快照");
                    r.why_long = tr("This engine keeps no snapshots (the 2002 DLL backend never does).",
                                    "这个引擎不保存快照（2002 DLL 后端一律不保存）。");
                } else if (const int64_t first = t.at_edit.states ? t.at_edit.oldest : t.seen_at_edit;
                           first < 0 || (t.edit_frame >= 0 && first > t.edit_frame)) {
                    // No state yet in this run, or the edit is before the first one.
                    r.why = tr("no snapshot before the edit", "修改处之前没有快照");
                    r.why_long = first < 0 ? tr("No snapshot of the record was stored yet when it was edited.",
                                                "修改记录时还没有保存任何快照。")
                                           : std::string(tr("The edit is before the first snapshot, at frame ",
                                                            "修改处在第一个快照（第 ")) +
                                                 ui::frames(first) + tr(".", " 帧）之前。");
                } else {
                    r.why = tr("no stored snapshot could be used", "没有可用的快照");
                    r.why_long = tr("No snapshot stored for this record could be used: the one tried was refused, or "
                                    "the snapshots before the edit were removed to keep the snapshot folder within "
                                    "its size.",
                                    "这个记录已保存的快照都用不上：尝试的那个被拒绝，或者修改处之前的快照为了控制快照目录的大小已被删除。");
                }
                t.run = r;
                log_line(1, who + tr("replayed from frame 0: ", "从第 0 帧重放：") + r.why_long);
            }
            t.edit_frame = -1;
            t.seen_oldest = t.seen_at_edit = -1;  // the new run's states come with its SAVED messages
            t.why.clear(), t.why_long.clear();
            t.refusal = 0;
            t.restored = -1, t.restore_ms = -1;
            break;
        }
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
            if (auto it = ss_.find(n.record); it != ss_.end() && it->second.run.how == SnapshotRun::How::continued)
                text += tr(" · continued from frame ", " · 从第 ") + ui::frames(it->second.run.from) + tr("", " 帧继续");
            log_line(n.code == BTS_END_ERROR ? 3 : 1, text);
            break;
        }
        case BTS_NOTICE_CAUGHT_UP: log_line(0, who + tr("caught up with the input", "已追上输入")); break;
        case BTS_NOTICE_INVALIDATED:
            log_line(0, who + tr("stale from frame ", "过期自帧 ") + ui::frames(n.first));
            if (ss_on_) {
                SnapshotTrack& t = ss_[n.record];
                if (t.edit_frame < 0) t.at_edit = t.held, t.seen_at_edit = t.seen_oldest;  // the last poll's
                t.edit_frame = t.edit_frame < 0 ? n.first : std::min(t.edit_frame, n.first);
            }
            break;
        case BTS_NOTICE_DETERMINISM:
            if (n.code == 1) {
                // A snapshot fault: the continued run (or the engine's check after its restore) differed; the core
                // replays the record from frame 0 and keeps no more snapshots for it in this session.
                SnapshotTrack& t = ss_[n.record];
                const bool lost = t.refusal == BTS_RESTORE_FAILURE_LOST;
                t.fault = true;
                t.fault_lost = lost;
                if (t.why.empty()) {
                    t.why = tr("a continued run differed from its replay", "继续模拟与重放结果不一致");
                    t.why_long = tr("A run that continued from a snapshot did not equal its replay from frame 0.",
                                    "从快照继续的模拟与从第 0 帧的重放结果不一致。");
                }
                SnapshotFault f;
                f.record = n.record, f.name = name(n.record), f.frame = n.first, f.lost = lost, f.detail = n.text;
                snapshot_faults.push_back(f);
                log_line(2, who + (lost ? tr("a snapshot could not be put back exactly at frame ",
                                             "快照无法准确恢复，帧 ")
                                        : tr("a run that continued from a snapshot did not equal its replay from frame 0, "
                                             "first at frame ",
                                             "从快照继续的模拟与从第 0 帧的重放结果不一致，首次不同在帧 ")) +
                                ui::frames(n.first) +
                                tr("; the replay's result is shown, and snapshots are off for this record until the "
                                   "engines restart",
                                   "；现在显示的是重放的结果，在引擎重启之前这个记录不再使用快照"));
                log_line(0, who + n.text);
                break;
            }
            log_line(3, who + tr("determinism mismatch at frame ", "确定性不一致，帧 ") + ui::frames(n.first) + ": " +
                            n.text);
            break;
        case BTS_NOTICE_RESTORED: {
            SnapshotTrack& t = ss_[n.record];
            t.restored = n.first;
            t.restore_ms = n.code / 1000.0;
            char buf[160];
            std::snprintf(buf, sizeof buf, tr("continued from the snapshot of frame %s (put back in %.1f ms)",
                                              "从第 %s 帧的快照继续（恢复用时 %.1f 毫秒）"),
                          ui::frames(n.first).c_str(), n.code / 1000.0);
            log_line(1, who + buf);
            break;
        }
        case BTS_NOTICE_RESTORE_REFUSED: {
            SnapshotTrack& t = ss_[n.record];
            Why w = restore_why(n.code, n.text ? n.text : "");
            t.why = w.brief, t.why_long = w.sentence;
            t.refusal = n.code;
            log_line(0, who + tr("no restore for frame ", "未恢复到帧 ") + ui::frames(n.first) + ": " + n.text);
            break;
        }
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
    // The Compare workspace: the game-time axis runs at the playback speed.
    if (workspace == Workspace::compare && !compare_axis().records.empty()) {
        const double speed = playback_speed(), end = compare_end();
        if (speed >= kUnlimitedSpeed) {
            compare_t = end;
        } else {
            compare_t = std::min(compare_t + dt * 1000.0 * speed, end);
        }
        if (compare_t >= end) playing = false;
        sync_compare_frame();
        return;
    }
    const bts_frame* frames = nullptr;
    int64_t n = 0;
    if (!record || bts_record_frames(project, record, &frames, &n) != BTS_OK || n == 0) {
        playing = false;
        return;
    }
    double speed = playback_speed();
    // The frames after LevelFinish are not played: the game takes no input then. Playback that reaches the finish
    // goes on in the Game View with the score tally (the playhead stays on the finish), else it ends there.
    const int64_t fin = speed < kUnlimitedSpeed ? tail_finish() : -1;
    const int64_t last = fin >= 0 ? std::min(fin, n - 1) : n - 1;
    if (speed >= kUnlimitedSpeed) {
        bts_trace* t = trace(record);
        int64_t ready = t ? bts_trace_frames_ready(t) : 0;
        frame = std::clamp<int64_t>(std::max<int64_t>(ready - 1, frame), 0, n - 1);
    } else {
        play_ms_ += dt * 1000.0 * speed;
        while (frame < last && play_ms_ >= frames[frame + 1].delta_ms) play_ms_ -= frames[++frame].delta_ms;
    }
    if (fin >= 0 && frame >= fin && !game_view_shown) {
        frame = fin;  // no picture to go on in: the playback ends on the finish
        playing = false;
    } else if (fin >= 0 && frame >= fin) {
        frame = fin;
        // (at most kTailLeadS of game time ahead of the picture shown: the tail's engine sets the pace)
        const double step = dt * 1000.0 * speed;
        if (tail_ms < 0) tail_ms = 0;
        else if (tail_shown_ms >= 0) tail_ms = std::min(tail_ms + step, std::max(tail_ms, tail_shown_ms + kTailLeadS * 1000.0));
    } else if (frame + 1 >= n) {
        playing = false;
    }
}

int64_t App::tail_finish() {
    if (workspace != Workspace::edit || !game_view_open || original_game() || !record) return -1;
    bts_trace* t = trace(record);
    bts_trace_info ti{};
    const bool finished = t && bts_trace_info_get(t, &ti) == BTS_OK && ti.end_reason == BTS_END_FINISH &&
                          ti.state != BTS_TRACE_RUNNING && ti.version == current().version && ti.frames > 0;
    return finished ? ti.frames - 1 : -1;  // the run stopped at the finish: its last record is the finish frame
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

const bts_level* App::level_data(bts_record_id id) {
    const bts_level* l = nullptr;
    if (!session || !id || bts_level_get_for_record(session, id, &l) != BTS_OK) return nullptr;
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
    return comparison(TraceRef{compare_reference, false}, TraceRef{other, false}, serial, error);
}

const bts_comparison* App::comparison(TraceRef ref, TraceRef other, uint64_t* serial, std::string* error) {
    Comparison& e = comparisons_[{ref, other}];
    double now = now_s();
    e.asked = now;
    const bts_trace* a = ref.record && other.record && ref != other ? trace_of(ref) : nullptr;
    const bts_trace* b = a ? trace_of(other) : nullptr;
    bts_trace_info ia{}, ib{};
    // The key: both traces (version, valid frames, state, hash; a game trace's serial) and the reference's markers.
    std::string key;
    std::vector<int64_t> frames;
    std::vector<const char*> names;
    if (b) {
        std::string ka = trace_key(ref, ia), kb = trace_key(other, ib);
        if (!ka.empty() && !kb.empty() && ia.valid_frames && ib.valid_frames) key = ka + "|" + kb + "|";
    }
    const bool ready = !key.empty();
    if (ready) {
        const bts_marker* markers = nullptr;
        int32_t marker_count = 0;
        bts_marker_list(project, ref.record, &markers, &marker_count);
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

const bts_trace* App::trace_of(TraceRef t) {
    if (!t.game) return trace(t.record);
    const GameRun* g = game_run(t.record);
    return g ? g->trace : nullptr;
}

std::string App::trace_key(TraceRef t, bts_trace_info& ti) {
    ti = {};
    const bts_trace* tr = trace_of(t);
    if (!tr || bts_trace_info_get(tr, &ti) != BTS_OK) return "";
    char buf[160];
    if (t.game)  // a copy: it never changes, a new run is a new copy
        std::snprintf(buf, sizeof buf, "g%d:%" PRIu64 ";", t.record, game_run(t.record)->serial);
    else
        std::snprintf(buf, sizeof buf, "%p:%d:%" PRIu64 ":%" PRId64 ":%d:%" PRIx64 ";", static_cast<void*>(session),
                      t.record, ti.version, ti.valid_frames, ti.state, ti.trace_hash);
    return buf;
}

std::string App::trace_name(TraceRef t) const {
    std::string n = name(t.record);
    if (t.game) n += tr(" · original game", " · 原版游戏");
    return n;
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

namespace {
const char* const kLogLevel[] = {"DEBUG", "INFO", "WARN", "ERROR"};

void write_log_line(SDL_IOStream* f, const LogLine& l) {
    SDL_IOprintf(f, "%s %-5s %s\n", l.time.c_str(), kLogLevel[std::clamp(l.level, 0, 3)], l.text.c_str());
}
}  // namespace

void App::log_line(int level, std::string text) {
    if (log.size() >= 20000) log.erase(log.begin(), log.begin() + 2000);
    log.push_back({clock_text(), level, std::move(text)});
    if (log_file_) {
        write_log_line(log_file_, log.back());
        SDL_FlushIO(log_file_);
    }
}

void App::open_log_file(const std::string& dir) {
    if (log_file_ || dir.empty()) return;
    const std::string logs = dir + "/logs";
    SDL_CreateDirectory(logs.c_str());
    // the 10 newest kept: the names sort by their date and time
    int count = 0;
    if (char** names = SDL_GlobDirectory(logs.c_str(), "gui-*.log", 0, &count)) {
        std::vector<std::string> old(names, names + count);
        SDL_free(names);
        std::sort(old.begin(), old.end());
        for (size_t i = 0; i + 9 < old.size(); ++i) SDL_RemovePath((logs + "/" + old[i]).c_str());
    }
    SDL_Time t = 0;
    SDL_DateTime d{};
    char name[64] = "gui.log";
    if (SDL_GetCurrentTime(&t) && SDL_TimeToDateTime(t, &d, true))
        std::snprintf(name, sizeof name, "gui-%04d%02d%02d-%02d%02d%02d.log", d.year, d.month, d.day, d.hour, d.minute, d.second);
    // A program started again within the same second (Clear settings and restart) must not write over the last log.
    std::string path = logs + "/" + name;
    for (int n = 2; n < 10 && SDL_GetPathInfo(path.c_str(), nullptr); ++n)
        path = logs + "/" + std::string(name, std::strlen(name) - 4) + "-" + std::to_string(n) + ".log";
    log_file_ = SDL_IOFromFile(path.c_str(), "w");
    if (!log_file_) return log_line(2, "no log file in " + logs + ": " + SDL_GetError());
    // what ran: the version, and the program folder's manifest (its commit)
    std::string head = std::string("Ballance TAS Studio ") + BTS_VERSION;
    const char* base = SDL_GetBasePath();
    size_t size = 0;
    if (char* m = base ? static_cast<char*>(SDL_LoadFile((std::string(base) + "MANIFEST.json").c_str(), &size)) : nullptr) {
        const std::string text(m, size);
        SDL_free(m);
        if (size_t at = text.find("\"commit\""); at != std::string::npos) {
            const size_t a = text.find('"', text.find(':', at) + 1), b = a == std::string::npos ? a : text.find('"', a + 1);
            if (b != std::string::npos) head += ", commit " + text.substr(a + 1, b - a - 1);
        }
    }
    SDL_IOprintf(log_file_, "%s\n", head.c_str());
    for (const LogLine& l : log) write_log_line(log_file_, l);
    SDL_FlushIO(log_file_);
}

bool App::check(bts_status s, const char* what) {
    if (s == BTS_OK) return true;
    log_line(3, std::string(what) + ": " + bts_last_error() + " (" + bts_status_name(s) + ")");
    return false;
}

bool App::edited(bts_status s, const char* what) {
    if (!check(s, what)) return false;
    ++changes;
    tail_ms = -1;
    clamp_playhead();
    return true;
}

void App::clamp_playhead() {
    int64_t n = current().frames;
    frame = std::clamp<int64_t>(frame, 0, std::max<int64_t>(n - 1, 0));
    if (selection.first >= n) selection = {};
    else if (selection.first + selection.count > n) selection.count = n - selection.first;
}

// The compared traces: compare_other first, then the rest of compare.others, then the game traces of compare_games
// (never the reference, no repeats).
std::vector<TraceRef> App::compare_list() {
    std::vector<TraceRef> ids;
    auto add = [&](TraceRef id) {
        if (id.record && id != compare_reference_ref() && std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    };
    add(compare_other_ref());
    std::string list = project_setting("compare.others");
    for (size_t a = 0; a < list.size();) {
        size_t b = std::min(list.find(',', a), list.size());
        bts_record_id id = 0;
        if (bts_record_find(project, list.substr(a, b - a).c_str(), &id) == BTS_OK) add({id, false});
        a = b + 1;
    }
    for (bts_record_id id : compare_games) add({id, true});
    return ids;
}

void App::set_compare_list(const std::vector<TraceRef>& ids) {
    std::string list;
    compare_games.clear();
    for (TraceRef id : ids) {
        if (id.game) compare_games.push_back(id.record);
        else list += (list.empty() ? "" : ",") + name(id.record);
    }
    set_project_setting("compare.others", list);
    compare_other = ids.empty() ? 0 : ids[0].record;
    compare_other_game = !ids.empty() && ids[0].game;
}


// ---------------------------------------------------------------------------------------------------------------------
// The Compare workspace's shared axis

uint32_t compare_colour(size_t k) {
    static const uint32_t colours[] = {ui::col::blue, 0x5ec962, 0xb083ff, 0xe8c34a, 0xff6b9a, 0x40d0c0};
    return k == 0 ? ui::col::dim : colours[(k - 1) % (sizeof colours / sizeof colours[0])];
}

std::string compare_anchor_name(const align::Anchor& a) {
    const size_t colon = a.key.find(':');
    const int n = colon == std::string::npos ? 0 : std::atoi(a.key.c_str() + colon + 1);
    char b[96];
    switch (a.kind) {
        case align::kStart: return tr("SR start", "开始计时");
        case align::kFinish: return tr("Finish", "通关");
        case align::kSector: std::snprintf(b, sizeof b, tr("Checkpoint, sector %d", "盘点 · 第 %d 小节"), n); return b;
        case align::kBall: std::snprintf(b, sizeof b, tr("Ball change %d", "变球 %d"), n + 1); return b;
        case align::kPoint: std::snprintf(b, sizeof b, tr("Score ball %d", "分球 %d"), n + 1); return b;
        default: std::snprintf(b, sizeof b, tr("Marked %d", "手动 %d"), n + 1); return b;
    }
}

int App::CompareAxis::index_of(bts_record_id id) const {
    for (size_t k = 0; k < records.size(); ++k)
        if (records[k].record == id && !records[k].game) return int(k);
    return -1;
}

namespace {

std::vector<std::string> split_list(const std::string& s, char sep) {
    std::vector<std::string> out;
    for (size_t a = 0; a < s.size();) {
        size_t b = std::min(s.find(sep, a), s.size());
        if (b > a) out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

std::string join_list(const std::vector<std::string>& v, char sep) {
    std::string out;
    for (const std::string& s : v) out += (out.empty() ? "" : std::string(1, sep)) + s;
    return out;
}

}  // namespace

align::Options App::compare_options() {
    align::Options o;
    o.position = project_setting("compare.align") == "position";
    o.fold_pauses = project_setting("compare.fold_pauses") == "on";
    if (std::string kinds = project_setting("compare.anchors.kinds"); !kinds.empty()) {
        o.kinds = 1u << align::kManual;
        for (const std::string& k : split_list(kinds, ','))
            for (int i = 0; i < align::kKinds; ++i)
                if (k == align::kind_id(align::Kind(i))) o.kinds |= 1u << i;
    }
    for (const std::string& k : split_list(project_setting("compare.anchors.off"), ',')) o.off.insert(k);
    // manual pairs by record name; a pair without one of the axis' records is left out of the axis
    for (const std::string& pair : split_list(project_setting("compare.anchors.manual"), ',')) {
        std::map<std::string, int64_t> by_name;
        for (const std::string& item : split_list(pair, '|')) {
            const size_t eq = item.rfind('=');
            if (eq != std::string::npos) by_name[item.substr(0, eq)] = std::atoll(item.c_str() + eq + 1);
        }
        std::vector<int64_t> frames;
        for (const TraceRef& t : axis_.records) {
            auto it = by_name.find(name(t.record));
            frames.push_back(it == by_name.end() || t.game ? -1 : it->second);
        }
        o.manual.push_back(frames);
    }
    return o;
}

void App::set_compare_position(bool on) { set_project_setting("compare.align", on ? "position" : ""); }

void App::set_compare_fold_pauses(bool on) { set_project_setting("compare.fold_pauses", on ? "on" : ""); }

void App::set_compare_kind(align::Kind kind, bool on) {
    const align::Options o = compare_options();
    uint32_t kinds = on ? o.kinds | (1u << kind) : o.kinds & ~(1u << kind);
    std::vector<std::string> ids;
    for (int i = 0; i < align::kKinds; ++i)
        if (i != align::kManual && (kinds & (1u << i))) ids.push_back(align::kind_id(align::Kind(i)));
    set_project_setting("compare.anchors.kinds", ids.empty() ? "none" : join_list(ids, ','));
}

void App::set_compare_anchor_off(const std::string& key, bool off) {
    std::vector<std::string> keys = split_list(project_setting("compare.anchors.off"), ',');
    std::erase(keys, key);
    if (off) keys.push_back(key);
    set_project_setting("compare.anchors.off", join_list(keys, ','));
}

void App::mark_compare_frame(size_t k, int64_t marked) {
    if (compare_marking.size() != axis_.records.size()) compare_marking.assign(axis_.records.size(), -1);
    if (k >= compare_marking.size()) return;
    compare_marking[k] = marked;
    if (std::any_of(compare_marking.begin(), compare_marking.end(), [](int64_t f) { return f < 0; })) return;
    std::vector<std::string> items;
    for (size_t i = 0; i < axis_.records.size(); ++i)
        items.push_back(name(axis_.records[i].record) + "=" + std::to_string(compare_marking[i]));
    std::vector<std::string> pairs = split_list(project_setting("compare.anchors.manual"), ',');
    pairs.push_back(join_list(items, '|'));
    set_project_setting("compare.anchors.manual", join_list(pairs, ','));
    compare_marking.clear();
    log_line(1, tr("Compare: a pair of frames marked by hand is now an anchor", "对比：手动标记的一组帧已成为锚点"));
}

void App::remove_compare_manual(size_t index) {
    std::vector<std::string> pairs = split_list(project_setting("compare.anchors.manual"), ',');
    if (index >= pairs.size()) return;
    pairs.erase(pairs.begin() + std::ptrdiff_t(index));
    set_project_setting("compare.anchors.manual", join_list(pairs, ','));
}

const App::CompareAxis& App::compare_axis() {
    std::vector<TraceRef> recs;
    if (compare_reference) {
        recs.push_back(compare_reference_ref());
        for (const TraceRef& t : compare_list()) recs.push_back(t);
    }
    if (recs != axis_.records) compare_marking.clear();
    axis_.records = recs;
    // What it is built from: the traces, the records' lengths and the settings.
    std::string key = project_setting("compare.align") + "#" + project_setting("compare.fold_pauses") + "#" +
                      project_setting("compare.anchors.kinds") + "#" +
                      project_setting("compare.anchors.off") + "#" + project_setting("compare.anchors.manual");
    bool running = false;
    for (const TraceRef& t : recs) {
        bts_trace_info ti{};
        key += "#" + trace_key(t, ti) + ":" + std::to_string(t.game ? ti.frames : info(t.record).frames);
        running = running || ti.state == BTS_TRACE_RUNNING;
    }
    const double now = double(SDL_GetTicksNS()) * 1e-9;
    if (key == axis_key_ || (running && !axis_key_.empty() && now - axis_built_s_ < 0.25)) return axis_;
    std::vector<align::Input> in;
    for (const TraceRef& t : recs) {
        align::Input i;
        const bts_trace* tr = trace_of(t);
        bts_trace_info ti{};
        if (tr) bts_trace_info_get(tr, &ti);
        i.frames = t.game ? ti.frames : info(t.record).frames;
        i.events = align::events_of(tr);
        i.paused = align::pauses_of(tr, i.frames);
        // the game time of each frame: the record's deltas (the original game's trace: the deltas it ran)
        const bts_frame* rf = nullptr;
        int64_t rn = 0;
        if (!t.game && bts_record_frames(project, t.record, &rf, &rn) == BTS_OK) {
            i.delta_ms.resize(size_t(rn));
            for (int64_t f = 0; f < rn; ++f) i.delta_ms[size_t(f)] = rf[f].delta_ms;
        } else if (tr) {
            i.delta_ms.resize(size_t(ti.frames));
            for (int64_t f = 0; f < ti.frames; ++f) {
                bts_trace_record r{};
                if (bts_trace_frame(tr, f, &r) == BTS_OK) i.delta_ms[size_t(f)] = r.delta_ms;
            }
        }
        in.push_back(std::move(i));
    }
    axis_.layout = align::build(in, compare_options());
    ++axis_.serial;
    axis_key_ = key;
    axis_built_s_ = now;
    compare_t = std::clamp(compare_t, 0.0, compare_end());
    return axis_;
}

double App::compare_end() {
    const align::Layout& L = compare_axis().layout;
    return std::max(L.length, 0.0);  // the end of the longest record
}

std::string App::compare_span_text(double units) {
    return ui::seconds(units);
}

bool App::compare_waits(size_t k) { return compare_axis().layout.waits(k, compare_t); }

void App::compare_seek(double t) {
    const CompareAxis& a = compare_axis();
    (void)a;
    compare_t = std::clamp(t, 0.0, compare_end());
    playing = false;
    compare_play_ms_ = 0;
    sync_compare_frame();
}

int64_t App::compare_frame(size_t k) { return compare_axis().layout.frame_at(k, compare_t); }

// The current record follows the Compare playhead while it is on the axis.
void App::sync_compare_frame() {
    if (workspace != Workspace::compare) return;
    const CompareAxis& a = compare_axis();
    const int k = a.index_of(record);
    if (k >= 0) frame = a.layout.frame_at(size_t(k), compare_t);
}

void App::select_record(bts_record_id id) {
    if (id == record) return;
    close_retail();
    record = id;
    selection = {};
    playing = false;
    play_ms_ = 0;
    tail_ms = -1;
    frame = 0;
    ++changes;
}

void App::remove_record(bts_record_id id) {
    if (session) bts_session_cancel(session, id);
    if (end_record_ == id) cancel_play_to_end();  // its game reads the record
    if (!check(bts_record_remove(project, id), "remove record")) return;
    followed_.erase(id);
    ss_.erase(id);
    drop_game_runs(id);
    ++changes;
}

void App::seek(int64_t f) {
    // In the Compare workspace a frame of the current record is a point of the shared axis.
    if (workspace == Workspace::compare) {
        const CompareAxis& a = compare_axis();
        if (const int k = a.index_of(record); k >= 0) return compare_seek(a.layout.pos_of(size_t(k), f));
    }
    int64_t n = current().frames;
    frame = std::clamp<int64_t>(f, 0, std::max<int64_t>(n - 1, 0));
    playing = false;
    play_ms_ = 0;
    tail_ms = -1;
}

void App::step(int64_t delta) {
    if (workspace == Workspace::compare && !compare_axis().records.empty()) {
        // a frame of the current record (else of the reference)
        const CompareAxis& a = compare_axis();
        const size_t k = size_t(std::max(a.index_of(record), 0));
        const int64_t f = a.layout.frame_at(k, compare_t);
        // waiting at an anchor shows the anchor's frame, which it has not played yet: one forward plays it
        const int64_t to = a.layout.waits(k, compare_t) && delta > 0 ? f + delta - 1 : f + delta;
        return compare_seek(a.layout.pos_of(k, to));
    }
    seek(frame + delta);
}

void App::toggle_play() {
    if (workspace == Workspace::compare && !compare_axis().records.empty()) {
        const bool go = !playing && compare_axis().layout.length > 0;
        if (go && compare_t >= compare_end()) compare_seek(0);
        playing = go;
        compare_play_ms_ = 0;
        return;
    }
    bool start = !playing && current().frames > 0;
    // at the end, or on the finish after its tally: from the start again
    if (start && (frame + 1 >= current().frames || tail_ms >= 0)) seek(0);
    playing = start;
    play_ms_ = 0;
    tail_ms = -1;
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
    std::vector<const char*> args;
    for (const std::string& a : opt_.engine_args) args.push_back(a.c_str());
    o.engine_args = args.empty() ? nullptr : args.data();
    o.engine_arg_count = static_cast<int32_t>(args.size());
    if (bts_session_open(project, &o, &session) != BTS_OK) {
        session = nullptr;
        session_error = bts_last_error();
        log_line(3, tr("cannot start the engines: ", "无法启动引擎：") + session_error);
        return false;
    }
    session_backend_ = backend;
    session_settings_ = engine_settings(backend);
    session_error.clear();
    ss_on_ = snapshots_setting_on();  // the session reads the same setting (bts_session_options: 0 = the setting)
    ss_.clear();
    // The session starts its engines with the first run; whether they came up shows in the run's lines.
    log_line(1, tr("starting engines, backend ", "正在启动引擎，后端 ") + backend);
    return true;
}

void App::close_session() {
    drop_comparisons(true);
    if (session) bts_session_close(session);
    session = nullptr;
    ++engine_generation_;
    engine_settings_wait_ = false;
    engine_settings_problem_.clear();
    run_start_.clear();
    ss_.clear();
    ss_on_ = false;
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
    if (opening_.valid()) {  // the session comes with the opening: the run waits for it
        opening_asked_.insert(id);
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
    close_session();
    start_followed();
}

void App::start_followed() {
    const std::set<bts_record_id> again = followed_;  // simulate() adds to it
    refresh_setup();
    session_error.clear();
    for (bts_record_id id : again) simulate(id);
}

namespace {
std::string setting_text(const std::string& key) {
    const char* v = nullptr;
    return bts_settings_get(key.c_str(), &v) == BTS_OK && v ? v : "";
}
// A setting's positive number as the core reads it (snapshot_settings); false when it is none.
bool setting_number(const std::string& key, double* v) {
    const std::string text = setting_text(key);
    char* end = nullptr;
    *v = std::strtod(text.c_str(), &end);
    return !text.empty() && end && *end == 0 && *v > 0 && *v < 1e9;
}
// The process count and the snapshot settings as the engines read them, so that two ways of writing one value
// (unset, "on" and "2"; "2.0"; a budget of 1024 and none) compare equal: the count or "auto", then "off" or the
// seconds, the budget in MB and the idle homes.
std::string pool_text() {
    const int pool = std::atoi(setting_text("pool_size").c_str());
    return pool > 0 ? std::to_string(pool) : "auto";
}
std::string snapshots_text() {
    const std::string every = setting_text("snapshots");
    double seconds = 2, budget = 1024, homes = 2;
    if (!every.empty() && every != "on" && !setting_number("snapshots", &seconds)) return "off";
    if (!setting_number("snapshot_budget_mb", &budget)) budget = 1024;
    if (setting_text("snapshot_homes") == "0") homes = 0;
    else if (!setting_number("snapshot_homes", &homes)) homes = 2;
    // The interval in whole milliseconds, as the core takes it.
    char t[96];
    std::snprintf(t, sizeof t, "%.0f|%.0f|%.0f", std::floor(std::clamp(seconds * 1000 + 0.5, 1.0, 4294967295.0)),
                  std::floor(budget), std::floor(std::min(homes, 64.0)));
    return t;
}
}  // namespace

std::string App::engine_settings(const std::string& backend) const {
    const std::string engine = engine_override(backend), root = game_root_override(backend);
    std::string s = (engine.empty() ? setting_text("engine." + backend) : engine) + "|" +
                    (root.empty() ? setting_text("game_root." + backend) : root) + "|" + pool_text() + "|" +
                    setting_text("scratch_dir");
    return backend == "phys2002" ? s : s + "|" + snapshots_text();  // the 2002 backend keeps no snapshots
}

std::string App::view_settings() const {
    return (opt_.game_root.empty() ? setting_text("game_root.x87soft") : opt_.game_root) + "|" + pool_text() + "|" +
           snapshots_text();
}

void App::engine_settings_changed() {
    // No session: nothing simulates, so nothing is disturbed by taking the settings at once (an open Game View
    // keeps its engine: it waits for the user like a session).
    if (!session) return start_followed();
    const bool wait = engine_settings(session_backend_) != session_settings_;
    if (wait && !engine_settings_wait_)
        log_line(1, tr("settings saved: the change takes effect when the engines restart (Settings, or Simulate > "
                       "Restart engines)",
                       "设置已保存：重启引擎后生效（在“设置”里，或“模拟”菜单的“重启引擎”）"));
    engine_settings_wait_ = wait;
    engine_settings_problem_.clear();
    if (!wait) return refresh_setup();  // nothing the session read changed: a row of the other backend, at most
    // run_setup() stays what the running session started with; the x87-soft answer of a 2002 project is its own.
    if (session_backend_ != "x87soft") setup_ = ready("x87soft");
    if (Setup next = ready(session_backend_); !next.ready) engine_settings_problem_ = next.message;
}

bool App::blocked(bts_record_id id) const { return !run_setup_.ready && followed_.count(id); }

bool App::busy() { return opening_.valid() || (session && bts_session_busy(session)) || end_record_; }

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
    bool b = wizard.busy() || game_copy.busy();
    for (const auto& [key, check] : folder_checks) b = b || check.busy();
    return b;
}

void App::drop_overrides(bool engine, bool game_root, bool render_engine) {
    if (engine) opt_.engine.clear();
    if (game_root) opt_.game_root.clear();
    if (render_engine) opt_.render_engine.clear();
}

std::string App::status(bool* quiet) {
    if (quiet) *quiet = false;
    if (end_record_) {
        char buf[200];
        std::snprintf(buf, sizeof buf, tr("Original game: playing %s to the end · %d%%", "原版游戏：正在把 %s 玩到结束 · %d%%"),
                      name(end_record_).c_str(), end_st_.progress / 10);
        return buf;
    }
    if (!session && !run_setup_.ready && !followed_.empty()) return tr("Not set up", "尚未设置完成");
    if (!session) return session_error.empty() ? "" : tr("No engine (see Log)", "没有引擎（见日志）");
    // How a record's last run after an edit began: " · continued from frame 3 168", " · replayed from frame 0: why".
    auto after_edit = [&](bts_record_id id) -> std::string {
        const SnapshotRun* r = snapshot_run(id);
        if (!r) return "";
        if (r->how == SnapshotRun::How::continued)
            return tr(" · continued from frame ", " · 从第 ") + ui::frames(r->from) + tr("", " 帧继续");
        return tr(" · replayed from frame 0: ", " · 从第 0 帧重放：") + r->why;
    };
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
        return buf + after_edit(id);
    }
    if (busy()) return tr("Starting engines…", "正在启动引擎…");
    if (!ss_on_) return "";
    // Idle: the current record's last run after an edit, and the snapshots the session holds.
    int32_t states = 0;
    uint64_t bytes = 0;
    bool any = false;
    for (const auto& [id, t] : ss_)
        if (followed_.count(id) && t.held.enabled) any = true, states += t.held.states, bytes += t.held.bytes;
    std::string line = after_edit(record);
    if (any) {
        char buf[96];
        std::snprintf(buf, sizeof buf, tr(" · states %d · %s", " · 快照 %d 个 · %s"), states, state_size(bytes).c_str());
        line += buf;
    }
    if (line.empty()) return "";
    line = line.substr(std::strlen(" · "));
    // Capital first in English ("Continued from frame ...", "States 42 · 31 MB").
    if (!line.empty() && line[0] >= 'a' && line[0] <= 'z') line[0] = char(line[0] - 'a' + 'A');
    if (quiet) *quiet = true;
    return line;
}

std::string App::status_tip() {
    if (!session || !ss_on_) return "";
    std::string out;
    char buf[400];
    auto it = ss_.find(record);
    if (record && it != ss_.end()) {
        const SnapshotHeld& h = it->second.held;
        const std::string who = name(record);
        if (it->second.fault)
            out += who + tr(": snapshots are off for this record until the engines restart (Restart engines, a change "
                            "of the backend, opening a project, or the next start of the program).",
                            "：在引擎重启之前（重启引擎、更改后端、打开工程，或下次启动程序），这个记录不再使用快照。");
        else if (!h.enabled)
            out += who + tr(": this engine keeps no snapshots.", "：这个引擎不保存快照。");
        else if (h.states > 0) {
            std::snprintf(buf, sizeof buf, tr("%s: %d snapshots, %s, from frame %s to %s.", "%s：%d 个快照，%s，从第 %s 帧到第 %s 帧。"),
                          who.c_str(), h.states, state_size(h.bytes).c_str(), ui::frames(h.oldest).c_str(),
                          ui::frames(h.newest).c_str());
            out += buf;
        } else {
            out += who + tr(": no snapshot stored yet.", "：还没有快照。");
        }
        if (h.restores || h.refusals) {
            std::snprintf(buf, sizeof buf, tr("\nRuns after an edit: %d continued from a snapshot, %d replayed after a restore was not possible.",
                                              "\n修改后的模拟：%d 次从快照继续，%d 次因无法恢复而重放。"),
                          h.restores, h.refusals);
            out += buf;
        }
        if (h.check == BTS_SNAPSHOT_CHECK_PASSED)
            out += tr("\nA replay from frame 0 gave the same result as the continued run.", "\n从第 0 帧重放的结果与继续模拟的结果相同。");
        else if (h.check == BTS_SNAPSHOT_CHECK_PENDING)
            out += tr("\nA replay from frame 0 checks the continued run when an engine is free.", "\n有空闲引擎时，会从第 0 帧重放来检查继续模拟的结果。");
        if (const SnapshotRun* r = snapshot_run(record); r && r->how == SnapshotRun::How::replayed)
            out += tr("\nThe last run after an edit replayed from frame 0: ", "\n修改后的上一次模拟从第 0 帧重放：") + r->why_long;
        else if (r && r->how == SnapshotRun::How::continued && r->restore_ms >= 0) {
            std::snprintf(buf, sizeof buf, tr("\nThe last run after an edit continued from frame %s (put back in %.1f ms).",
                                              "\n修改后的上一次模拟从第 %s 帧继续（恢复用时 %.1f 毫秒）。"),
                          ui::frames(r->from).c_str(), r->restore_ms);
            out += buf;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Files

void App::new_project() {
    if (opening_.valid()) finish_opening();  // (waits for the thread: a new project right after an open)
    close_retail();
    cancel_play_to_end();
    drop_game_runs(0);
    // the old session and project closed on a thread, as by open()
    bts_session* old_session = detach_session();
    bts_project* old_project = project;
    project = nullptr;
    bts_project_new(&project);
    after_open();
    start_opening(old_session, old_project);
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
    compare_reference_game = compare_other_game = false;
    compare_games.clear();
    refresh_setup();  // the project's backend may be another one
    note_disk();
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
    if (opening_.valid()) {
        log_line(2, tr("the project is still being opened; try again in a moment", "工程还在打开中，请稍后再试"));
        return false;
    }
    bts_project* p = nullptr;
    if (!check(bts_project_open(path.c_str(), &p), "open project")) return false;
    close_retail();
    cancel_play_to_end();
    drop_game_runs(0);
    // The old session and project go on a thread (closing a session stops its engines and packs its snapshots,
    // which can take seconds); the new session starts there after them, since it unpacks the same store.
    bts_session* old_session = detach_session();
    bts_project* old_project = project;
    project = p;
    after_open();
    add_recent(path);
    log_line(1, tr("opened ", "已打开 ") + path);
    start_opening(old_session, old_project);
    return true;
}

bts_session* App::detach_session() {
    drop_comparisons(true);
    bts_session* old = session;
    session = nullptr;
    ++engine_generation_;
    engine_settings_wait_ = false;
    engine_settings_problem_.clear();
    run_start_.clear();
    ss_.clear();
    ss_on_ = false;
    ++changes;
    return old;
}

void App::start_opening(bts_session* old_session, bts_project* old_project) {
    bind_overrides();
    std::vector<std::pair<bts_record_id, int32_t>> runs;
    if (run_setup_.ready)
        for (int32_t i = 0; i < bts_project_record_count(project); ++i) {
            const bts_record_id id = bts_project_record_at(project, i);
            bts_record_info ri = info(id);
            if (ri.level < 1) continue;  // simulate() says why, after the opening
            followed_.insert(id);
            runs.push_back({id, id == record ? BTS_PRIORITY_EDITING
                                : id == compare_reference || id == compare_other ? BTS_PRIORITY_COMPARE
                                                                                 : BTS_PRIORITY_BACKGROUND});
        }
    const std::string backend = this->backend();
    const std::string engine = engine_override(backend), root = game_root_override(backend);
    const std::vector<std::string> args = opt_.engine_args;
    if (!runs.empty()) {
        session_backend_ = backend;
        session_settings_ = engine_settings(backend);
        ss_on_ = snapshots_setting_on();  // the session reads the same setting (bts_session_options: 0 = the setting)
        ss_.clear();
    }
    bts_project* p = project;
    opening_ = std::async(std::launch::async, [=]() {
        Opening out;
        if (old_session) bts_session_close(old_session);
        if (old_project) bts_project_close(old_project);
        if (runs.empty()) return out;  // no run now: a session opens with the first simulate()
        bts_session_options o{};
        o.struct_size = sizeof o;
        o.backend = backend == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
        o.engine_path = engine.empty() ? nullptr : engine.c_str();
        o.game_root = root.empty() ? nullptr : root.c_str();
        std::vector<const char*> a;
        for (const std::string& s : args) a.push_back(s.c_str());
        o.engine_args = a.empty() ? nullptr : a.data();
        o.engine_arg_count = static_cast<int32_t>(a.size());
        if (bts_session_open(p, &o, &out.session) != BTS_OK) {
            out.session = nullptr;
            out.error = bts_last_error();
            return out;
        }
        for (const auto& [id, priority] : runs)
            if (bts_session_simulate(out.session, id, priority, 0) != BTS_OK) out.failed.push_back({id, bts_last_error()});
        return out;
    });
}

void App::finish_opening() {
    Opening o = opening_.get();
    if (o.session) {
        session = o.session;
        session_error.clear();
        log_line(1, tr("starting engines, backend ", "正在启动引擎，后端 ") + session_backend_);
    } else if (!o.error.empty()) {
        session_error = o.error;
        log_line(3, tr("cannot start the engines: ", "无法启动引擎：") + o.error);
    }
    for (const auto& [id, error] : o.failed) log_line(3, std::string(info(id).name) + ": simulate: " + error);
    ++changes;
    // the records the session did not run (no level, setup not ready) say why; those asked for meanwhile run now
    for (int32_t i = 0; i < bts_project_record_count(project); ++i) {
        const bts_record_id id = bts_project_record_at(project, i);
        if (!followed_.count(id) || opening_asked_.count(id)) simulate(id);
    }
    opening_asked_.clear();
}

bool App::can_reload() const { return project && *bts_project_path(project); }

bool App::can_close() const {
    return project && (*bts_project_path(project) || bts_project_record_count(project) > 0 || bts_project_dirty(project));
}

void App::request_reload() {
    if (!can_reload()) return;
    if (bts_project_dirty(project)) reload_asked = true;
    else reload();
}

bool App::reload() {
    if (!can_reload()) return false;
    const std::string path = bts_project_path(project);
    // what to keep: the current record by name, the playhead, the Compare playhead (the workspace is the App's own)
    const std::string name = current().id ? current().name : "";
    const int64_t at = frame;
    const double t = compare_t;
    if (!open(path)) return false;
    bts_record_id id = 0;
    if (!name.empty() && bts_record_find(project, name.c_str(), &id) == BTS_OK && id) {
        select_record(id);
        seek(at);
    }
    if (workspace == Workspace::compare) compare_seek(t);
    log_line(1, tr("reloaded ", "已重新载入 ") + path);
    return true;
}

void App::note_disk() {
    disk_changed_ = false;
    disk_size_ = 0, disk_time_ = 0;
    SDL_PathInfo info{};
    if (project && *bts_project_path(project) && SDL_GetPathInfo(bts_project_path(project), &info))
        disk_size_ = info.size, disk_time_ = info.modify_time;
}

bool App::save(const std::string& path) {
    std::string target = path.empty() ? bts_project_path(project) : path;
    if (target.empty()) {
        dialog_save(Files::project, "project.btsproj", [this](const std::string& p) { save(p); });
        return false;
    }
    if (extension(target) != ".btsproj") target += ".btsproj";
    if (!check(bts_project_save(project, target.c_str()), "save project")) return false;
    note_disk();
    add_recent(target);
    log_line(1, tr("saved ", "已保存 ") + target);
    return true;
}

bool App::create_record(const std::string& name, int32_t level, int64_t frames, double rate, const std::string& map) {
    bts_record_id id = 0;
    if (!check(bts_record_create(project, name.c_str(), level, frames, rate, &id), "new record")) return false;
    if (!map.empty() && !check(bts_record_set(project, id, "map", map.c_str()), "custom map")) {
        bts_record_remove(project, id);
        return false;
    }
    ++changes;
    select_record(id);
    bts_record_info i = info(id);
    log_line(1, tr("new record ", "新记录 ") + std::string(i.name) + " (" + ui::frames(i.frames) + tr(" frames, ", " 帧，") +
                    level_text(id) + ")");
    simulate(id);
    return true;
}

bool App::import_tas(const std::string& path, int32_t level, const std::string& map) {
    bts_record_id id = 0;
    if (!check(bts_record_import_tas(project, path.c_str(), level, &id), "import .tas")) return false;
    // a custom map before the first run: the record runs its map from the start
    if (!map.empty() && !check(bts_record_set(project, id, "map", map.c_str()), "custom map")) {
        bts_record_remove(project, id);
        return false;
    }
    ++changes;
    select_record(id);
    bts_record_info i = info(id);
    log_line(1, tr("imported ", "已导入 ") + std::string(i.name) + " (" + ui::frames(i.frames) + tr(" frames, ", " 帧，") +
                    level_text(id) + ")");
    if (level > 0) simulate(id);
    return true;
}

std::string App::level_text(bts_record_id id) {
    const bts_record_info i = info(id);
    char b[64];
    std::snprintf(b, sizeof b, tr("level %d", "第 %d 关"), i.level);
    if (!i.map_path || !*i.map_path) return b;
    std::string name = i.map_path;
    const size_t cut = name.find_last_of("/\\");
    if (cut != std::string::npos) name = name.substr(cut + 1);
    std::snprintf(b, sizeof b, tr(" (level %d's slot)", "（第 %d 关位置）"), i.level);
    return std::string(tr("custom map ", "自制图 ")) + name + b;
}

void App::request_imports(const std::vector<std::string>& paths) {
    // A .tas does not hold its level. The name is only a guess, so the dialog asks (unless the options say the
    // guesses are enough) and the guesses preset it.
    std::vector<Import> list;
    bool all_guessed = true;
    for (const std::string& p : paths) {
        const int32_t level = guess_level(p);
        list.push_back({p, level > 0 ? level : 1, level > 0});
        all_guessed = all_guessed && level > 0;
    }
    if (list.empty()) return;
    if (all_guessed && !opt_.ask_level) return import_all(list);
    // files dropped while the dialog is open join it
    for (Import& i : list)
        if (std::none_of(imports.begin(), imports.end(), [&](const Import& j) { return j.path == i.path; }))
            imports.push_back(std::move(i));
}

void App::import_all(const std::vector<Import>& list) {
    std::vector<bts_record_id> made;
    for (const Import& i : list)
        if (import_tas(i.path, i.level, i.custom ? i.map : std::string())) made.push_back(record);
    if (workspace == Workspace::compare && !made.empty()) {
        std::vector<TraceRef> list2 = compare_list();
        for (bts_record_id id : made) {
            if (!compare_reference) compare_reference = id;
            else if (id != compare_reference) list2.push_back({id, false});
        }
        set_compare_list(list2);
    }
}

void App::add_recent(const std::string& path) {
    recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
    recent.insert(recent.begin(), path);
    if (recent.size() > 10) recent.resize(10);
}

// One path to fn: the first chosen.
App::PathsFn first_of(App::PathFn fn) {
    return [fn = std::move(fn)](const std::vector<std::string>& p) { fn(p.front()); };
}

void App::dialog_open(Files files, PathFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = first_of(std::move(fn));
    auto [f, n] = filters(files);
    SDL_ShowOpenFileDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, f, n, nullptr, false);
}

void App::dialog_open_many(Files files, PathsFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = std::move(fn);
    auto [f, n] = filters(files);
    SDL_ShowOpenFileDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, f, n, nullptr, true);
}

void App::dialog_save(Files files, const std::string& suggested, PathFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = first_of(std::move(fn));
    auto [f, n] = filters(files);
    SDL_ShowSaveFileDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, f, n,
                           suggested.empty() ? nullptr : suggested.c_str());
}

void App::dialog_folder(PathFn fn) {
    int id = next_dialog_++;
    dialogs_[id] = first_of(std::move(fn));
    SDL_ShowOpenFolderDialog(dialog_done, reinterpret_cast<void*>(intptr_t(id)), opt_.window, nullptr, false);
}

void App::after_saving(std::function<void()> fn) {
    if (bts_project_dirty(project)) unsaved_then = std::move(fn);
    else fn();
}

// ---------------------------------------------------------------------------------------------------------------------
// The original game

const char* const kViewSizes[6] = {"640x480", "800x600", "960x720", "1024x768", "1280x960", "1440x1080"};

std::string view_size() {
    const char* v = nullptr;
    std::string s = bts_settings_get("view.size", &v) == BTS_OK && v ? v : "";
    for (const char* k : kViewSizes)
        if (s == k) return s;
    return "960x720";
}

void App::set_original_game(bool on) {
    if (on == original_) return;
    close_retail();
    original_ = on;
    log_line(1, on ? tr("Game View: playing in the original game", "游戏画面：在原版游戏中播放")
                   : tr("Game View: the headless render engine", "游戏画面：无头渲染引擎"));
}

const bts_trace* App::retail_trace() {
    const bts_trace* t = nullptr;
    if (!retail_handle_ || bts_retail_trace(retail_handle_, &t) != BTS_OK) return nullptr;
    return t;
}

void App::close_retail() {
    if (!retail_handle_ && retail_key_.empty() && retail_.error.empty() && !retail_.active) return;
    close_game(retail_handle_);
    retail_handle_ = nullptr;
    const uint64_t generation = retail_.generation + 1;
    retail_ = Retail{};
    retail_.generation = generation;
    retail_.closing = retail_closing_.valid();
    retail_check_for_.clear();  // a check still running is for the closed handle: its answer is not taken
    gate_done_ = false;         // likewise the copy check before the first game (its serial is the old generation)
    retail_key_.clear();
    retail_record_ = 0;
    retail_version_ = 0;
    retail_target_ = -1;
    retail_state_ = -1;
    retail_logged_game_ = 0;
}

void App::close_game(bts_retail* h) {
    if (!h) return;
    // The game is asked to exit and is ended by its handle after 3 s: that wait is the closer's, not the UI's. There
    // is never a second one running: the next handle opens only after this one has closed.
    if (retail_closing_.valid()) retail_closing_.wait(), log_closed();
    retail_closing_ = std::async(std::launch::async, [h] {
        const double t0 = now_s();
        bts_retail_close(h);
        return now_s() - t0;
    });
    retail_.closing = true;
}

void App::retry_retail() {
    close_retail();
    retail_key_.clear();
}

bool App::game_running() const {
    if (end_record_ || end_handle_ || retail_closing_.valid()) return true;
    const int s = retail_.st.state;
    return retail_handle_ && s != BTS_RETAIL_IDLE && s != BTS_RETAIL_FAILED;
}

bool App::copy_job() const { return installing() || game_copy.acting() || wizard.acting(); }

namespace {
template <class T> bool finished(const std::future<T>& f) {
    return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

// The refusal of a copy the check found not ready: every item that refuses a run, then where to see them all.
std::string copy_refusal(const copy_gate::Verdict& v) {
    std::string s;
    for (const std::string& b : v.blocking) s += (s.empty() ? "" : "; ") + b;
    return s + tr(". Settings → Original game lists the copy item by item and what to do.",
                  "。设置 → 原版游戏 中逐项列出了这个原版游戏目录的情况和处理方法。");
}
}  // namespace

// The copy check before a game plays, on a worker thread: the copy and the mod as the caller read them from the
// settings ("" mod: the engine rule), so the check is of what the game will use. The core's strings are thread-local to
// the worker: read into the verdict here.
App::CopyGate App::check_copy(std::string copy, std::string mod, uint64_t serial) {
    App::CopyGate g;
    g.serial = serial;
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info info{};
    info.struct_size = sizeof info;
    g.status = bts_retail_copy_check(copy.c_str(), mod.empty() ? nullptr : mod.c_str(), &items, &count, &info);
    if (g.status == BTS_OK) g.verdict = copy_gate::read(items, count, info);
    else g.error = bts_last_error();
    return g;
}

void App::request_install_plan() {
    plan_ready_ = false;
    if (plan_job_.valid()) return;  // the one running gives it
    // The copy and the mod are read here, once, and the install takes the same ones: a setting changed while the
    // dialog is open does not send the mod elsewhere than the plan said.
    const char* v = nullptr;
    plan_copy_ = bts_settings_get("retail.copy", &v) == BTS_OK && v ? v : "";
    // The mod by the engine rule (the setting retail.mod, else the bundled one), as the path it is now.
    bts_engine_info found{};
    found.struct_size = sizeof found;
    plan_mod_ = bts_engine_resolve(BTS_ENGINE_KIND_RETAIL, nullptr, &found) == BTS_OK && found.path ? found.path : "";
    plan_job_ = std::async(std::launch::async, [copy = plan_copy_, mod = plan_mod_] {
        const char* text = nullptr;
        ModJob j;
        j.status = bts_retail_install_plan(copy.c_str(), mod.empty() ? nullptr : mod.c_str(), &text);
        j.text = j.status == BTS_OK && text ? text : bts_last_error();
        return j;
    });
}

void App::install_mod() {
    if (install_job_.valid()) return;
    install_error_.clear();
    install_job_ = std::async(std::launch::async, [copy = plan_copy_, mod = plan_mod_] {
        ModJob j;
        j.status = bts_retail_install(copy.c_str(), mod.empty() ? nullptr : mod.c_str());
        if (j.status != BTS_OK) j.text = bts_last_error();
        return j;
    });
}

void App::log_closed() {
    char t[96];
    std::snprintf(t, sizeof t, tr("original game: closed in %.2f s", "原版游戏：已关闭，用时 %.2f 秒"), retail_closing_.get());
    log_line(0, t);
    retail_.closing = false;
}

void App::retail_jobs() {
    if (finished(retail_closing_)) log_closed();
    if (finished(plan_job_)) plan_ = plan_job_.get(), plan_ready_ = true;
    if (finished(install_job_)) {
        ModJob j = install_job_.get();
        if (j.status == BTS_OK)
            log_line(1, tr("original game: the mod BTStudioIO is installed", "原版游戏：BTStudioIO 模组已安装"));
        else
            log_line(2, tr("original game: the mod was not installed: ", "原版游戏：模组未安装：") + j.text);
        retry_retail();
        install_error_ = j.status == BTS_OK ? "" : j.text;  // the view says it under the refusal that comes again
    }
    if (finished(retail_check_)) {
        const bool offer = retail_check_.get();
        if (!retail_.error.empty() && retail_check_for_ == retail_.error) retail_.offer_install = offer;
    }
    // Whether installing the mod would help: the copy check says what the copy holds (it reads and hashes the copy's
    // files, about 20 MB), once per refusal of the mod.
    if (!retail_check_.valid() && retail_.refusal == BTS_E_NOT_READY && retail_check_for_ != retail_.error) {
        retail_check_for_ = retail_.error;
        retail_check_ = std::async(std::launch::async, [] {
            bts_retail_copy_info info{};
            info.struct_size = sizeof info;
            const bts_game_item* items = nullptr;
            int32_t count = 0;
            return bts_retail_copy_check(nullptr, nullptr, &items, &count, &info) == BTS_OK &&
                   copy_gate::read(items, count, info).install_helps;
        });
    }
}

void App::update_retail() {
    if (!original_ || !record || !game_view_open) return close_retail();
    // One game at a time: while a run to the end is on its way, the Game View's game is closed (the view says why,
    // App::playing_to_end) and opens again after it.
    if (end_record_) return close_retail();
    const bts_record_info ri = current();
    const char* v = nullptr;
    std::string copy = bts_settings_get("retail.copy", &v) == BTS_OK && v ? v : "";
    std::string mod = bts_settings_get("retail.mod", &v) == BTS_OK && v ? v : "";
    std::string size = view_size(), key = copy + "|" + mod + "|" + size;
    if (retail_record_ != record || (retail_handle_ && key != retail_key_)) close_retail();
    if (!retail_handle_ && key != retail_key_) {
        // The previous game exits first (one Player.exe per copy), and an install is not run beside a game.
        if (retail_closing_.valid() || copy_job()) return;
        // Opened once per copy, mod and size: a refusal stays until one of them changes (or retry_retail).
        if (copy != plan_copy_) install_error_.clear();  // a failed install into another copy is not this one's
        retail_key_ = key;
        retail_record_ = record;
        int w = 0, h = 0;
        std::sscanf(size.c_str(), "%dx%d", &w, &h);
        bts_retail_options o{};
        o.struct_size = sizeof o;
        o.width = w;  // copy, mod and scratch folder: the settings (retail.copy, retail.mod, scratch_dir)
        o.height = h;
        if (bts_status s = bts_retail_open(&o, &retail_handle_); s != BTS_OK) {
            retail_handle_ = nullptr;
            retail_.refusal = s;
            retail_.error = bts_last_error();
            // No mod file where the engine rule looks (the setting retail.mod, else the one bundled beside the core):
            // the Game View then offers to choose one.
            bts_engine_info found{};
            found.struct_size = sizeof found;
            retail_.offer_mod = s == BTS_E_NOT_FOUND &&
                                bts_engine_resolve(BTS_ENGINE_KIND_RETAIL, nullptr, &found) == BTS_OK && !found.exists;
            log_line(2, tr("original game: ", "原版游戏：") + retail_.error);
            return;
        }
        retail_.active = true;
        ++retail_.generation;
    }
    if (!retail_handle_) return;
    // A refused or failed game is not started again while the mod is installed or removed (Settings' buttons wait for
    // a game that runs); the next poll after it gives the target.
    if (copy_job()) return;
    Retail& r = retail_;
    // The copy check before the first target: no game starts on a copy `btstudio retail play` refuses (Overclock on,
    // another BML+ release, a game file missing...). Once per handle: the game's later starts do not check again.
    if (!gate_done_) {
        if (!gate_job_.valid()) {
            gate_job_ = std::async(std::launch::async, &App::check_copy, copy, mod, r.generation);
            return;
        }
        if (!finished(gate_job_)) return;
        CopyGate c = gate_job_.get();
        if (c.serial != r.generation) return;  // an earlier handle's: this one is checked from the next poll
        gate_done_ = true;
        if (c.status == BTS_OK && !c.verdict.blocking.empty()) {
            r.refusal = BTS_E_NOT_READY;
            r.error = copy_refusal(c.verdict);
            r.copy_refused = true;
            r.offer_install = c.verdict.install_helps;
            retail_check_for_ = r.error;  // the offer is this check's: no second check for it
            log_line(2, tr("original game: the game copy cannot play: ", "原版游戏：原版游戏目录还不能播放：") + r.error);
        } else {
            install_error_.clear();  // the copy passes now: an earlier failed install is not its problem
        }
    }
    if (r.copy_refused) return;  // until the copy, the mod or the size changes, or Check again (retry_retail)
    r.frames = ri.frames;

    // What this target changes: an edit (a new version), a target behind the last one. The core decides whether a new
    // game starts; if one does in this poll, these name the reason (below).
    const bool edited = retail_version_ && ri.version != retail_version_;
    const bool back = retail_target_ >= 0 && frame < retail_target_;
    // The result was the earlier version's; the core gives it again if the edit left the run's frames as they were.
    if (edited) r.have_result = false;
    retail_version_ = ri.version;
    retail_target_ = frame;
    // The core returns a refusal once (later calls read FAILED with the same text); a record it cannot play at all
    // (no level, empty, too long) is refused at every call: logged only when the text changes.
    if (bts_status s = bts_retail_set_target(retail_handle_, project, record, frame, playing ? BTS_RETAIL_FOLLOW : 0);
        s != BTS_OK) {
        std::string e = bts_last_error();
        if (e != r.error) {
            log_line(2, tr("original game: ", "原版游戏：") + e);
            r.offer_install = false;  // until the copy check says (retail_jobs)
        }
        r.refusal = s;
        r.error = e;
    }
    r.st = Retail().st;
    r.st.struct_size = sizeof r.st;
    if (!check(bts_retail_poll(retail_handle_, session, &r.st), "original game")) return;
    r.message = r.st.message ? r.st.message : "";
    const int state = r.st.state;
    // A refusal holds until a game gets going again (a seek after it, a new copy), or the game fails for another
    // reason. A seek after it starts the game again (LAUNCHING, retail_refused() hides the refusal then): refused once
    // more, the core fails with the same text.
    if ((state != BTS_RETAIL_IDLE && state != BTS_RETAIL_FAILED && state != BTS_RETAIL_LAUNCHING) ||
        (state == BTS_RETAIL_FAILED && r.message != r.error))
        r.error.clear(), r.refusal = BTS_OK, r.offer_install = false;
    if (state != BTS_RETAIL_IDLE && state != BTS_RETAIL_LAUNCHING && state != BTS_RETAIL_FAILED) r.started = true;
    // A new game due in this poll: named by what this target changed. A step back first; an edit only when the core did
    // not take it ahead of the game (its message then is empty: an edit written ahead starts no game, also while one is
    // starting). One due for nothing of these (the run's last frame, drawn by one more game) has no reason to give.
    // While it is due a later step back names it again, a later edit only one due for neither; once the game is there
    // the reason is spent.
    if (state == BTS_RETAIL_LAUNCHING && r.started) {
        if (back) r.cause = Retail::Cause::back;
        else if (edited && r.message.empty() && (retail_state_ != BTS_RETAIL_LAUNCHING || r.cause == Retail::Cause::none))
            r.cause = Retail::Cause::edit;  // a game already due for a step back keeps that reason
        else if (retail_state_ != BTS_RETAIL_LAUNCHING) r.cause = Retail::Cause::none;
    } else if (state == BTS_RETAIL_PLAYING || state == BTS_RETAIL_ENDED || state == BTS_RETAIL_FAILED) {
        r.cause = Retail::Cause::none;
    }

    if (state != retail_state_) {
        char t[512];
        t[0] = 0;
        if (state == BTS_RETAIL_FAILED && r.error.empty())
            log_line(3, tr("original game: ", "原版游戏：") + r.message);
        else if (state == BTS_RETAIL_PLAYING && r.st.last_launch_ms >= 0 && r.st.launches != retail_logged_game_) {
            int n = std::snprintf(t, sizeof t, tr("original game: at frame %lld · game %d · main menu after %.2f s",
                                                  "原版游戏：到达第 %lld 帧 · 第 %d 局 · %.2f 秒到主菜单"),
                                  static_cast<long long>(r.st.engine_frame), r.st.launches, r.st.last_launch_ms / 1000.0);
            // -1: the core has no measure of the speed (seen at most first games): left out rather than shown as -1.
            if (r.st.last_fast_forward_fps > 0 && n > 0 && n < int(sizeof t))
                std::snprintf(t + n, sizeof t - size_t(n), tr(" · caught up at %.0f frames/s", " · 追赶速度 %.0f 帧/秒"),
                              r.st.last_fast_forward_fps);
        }
        if (t[0]) log_line(0, t), retail_logged_game_ = r.st.launches;  // once per game: playback flips the state
        retail_state_ = state;
    }
    if (!r.have_result) {
        bts_retail_run_result res{};
        res.struct_size = sizeof res;
        // A failed game's "result" is its error, which the status already says.
        if (bts_retail_get_result(retail_handle_, &res) == BTS_OK && res.end_reason != BTS_END_ERROR) {
            r.result = res;
            r.result_error = res.error ? res.error : "";
            r.result.error = nullptr;  // the handle's string; result_error keeps it
            r.have_result = true;
            char t[256];
            std::snprintf(t, sizeof t, tr("original game: the run ended (%s) after %lld frames", "原版游戏：运行结束（%s），共 %lld 帧"),
                          end_reason(res.end_reason), static_cast<long long>(res.frames));
            std::string line = t;
            if (res.sr_ms >= 0) line += " · SR " + ui::sr(res.sr_ms);
            if (res.hs >= 0) line += " · HS " + std::to_string(res.hs);
            log_line(1, line);
            // The run's end: its trace is the record's game trace from now on (Records, Compare, the verify).
            if (const bts_trace* kept = retail_trace()) keep_game_run(record, kept, res);
        }
    }
}

bool App::retail_settled() const {
    if (!original_ || !record || !game_view_open) return true;
    if (end_record_) return true;  // the view waits for the run to the end, which App::busy() covers
    const Retail& r = retail_;
    if (copy_job() || r.closing) return false;  // a handle opens after these
    // Whether to offer the install comes (the check starts in the poll after the refusal).
    if (retail_check_.valid() || (r.refusal == BTS_E_NOT_READY && retail_check_for_ != r.error)) return false;
    if (retail_refused()) return true;
    if (!retail_handle_ || !gate_done_) return false;  // not opened yet, or its copy check runs
    const bts_retail_status& s = r.st;
    switch (s.state) {
        case BTS_RETAIL_FAILED:
        case BTS_RETAIL_ENDED: return true;  // a due game reads LAUNCHING, so ENDED stays
        case BTS_RETAIL_PLAYING:
            // The target's own picture (while playing, the core's current one, a few frames behind at most).
            return s.rgba && (s.flags & BTS_VIEW_EXACT) && !(s.flags & BTS_VIEW_OLD) && (playing || s.frame == frame);
        default: return false;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The original game's trace beside the headless one

namespace {

std::string fmt(const char* format, ...) {
    char buf[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof buf, format, args);
    va_end(args);
    return buf;
}

}  // namespace

const App::GameRun* App::game_run(bts_record_id id) const {
    auto it = game_runs_.find(id);
    return it == game_runs_.end() ? nullptr : &it->second;
}

bool App::game_run_stale(bts_record_id id) const {
    const GameRun* g = game_run(id);
    return g && verify::stale(g->version, info(id).version);
}

std::string App::end_error(bts_record_id id) const {
    auto it = end_errors_.find(id);
    return it == end_errors_.end() ? "" : it->second;
}

void App::drop_game_runs(bts_record_id id) {
    for (auto it = game_runs_.begin(); it != game_runs_.end();) {
        if (id && it->first != id) {
            ++it;
            continue;
        }
        bts_trace_free(it->second.trace);
        verifies_.erase(it->first);
        it = game_runs_.erase(it);
        ++changes;
    }
    if (!id) end_errors_.clear();
}

void App::keep_game_run(bts_record_id id, const bts_trace* t, const bts_retail_run_result& res) {
    bts_trace* copy = nullptr;
    bts_trace_info ti{};
    if (!check(bts_trace_copy(t, &copy), "original game: keep its trace")) return;
    bts_trace_info_get(copy, &ti);
    drop_game_runs(id);
    GameRun& g = game_runs_[id];
    g.trace = copy;
    g.version = ti.version;
    g.result = res;
    g.error = res.error ? res.error : "";
    g.result.error = nullptr;  // the handle's string; `error` keeps it
    g.build = ti.engine_build ? ti.engine_build : "";
    g.serial = ++game_serial_;
    end_errors_.erase(id);
    ++changes;
}

void App::play_to_end(bts_record_id id) {
    if (!info(id).id || end_record_ == id) return;
    cancel_play_to_end();
    end_record_ = id;
    ++end_serial_;  // a copy check of an earlier request still running is not taken
    end_errors_.erase(id);
}

void App::cancel_play_to_end() {
    if (end_handle_) {
        close_game(end_handle_);
        log_line(1, tr("original game: the run of ", "原版游戏：") + name(end_record_) +
                        tr(" to the end was stopped", " 玩到结束的运行已停止"));
    }
    end_handle_ = nullptr;
    end_record_ = 0;
    end_checked_ = false;
    end_st_ = bts_retail_status{};
}

void App::update_end_run() {
    if (!end_record_) return;
    const bts_record_info ri = info(end_record_);
    if (!ri.id) return cancel_play_to_end();
    const bts_record_id id = end_record_;
    auto failed = [&](const std::string& why) {
        end_errors_[id] = why;
        log_line(2, tr("original game: ", "原版游戏：") + std::string(ri.name) + tr(" was not played to the end: ", " 没有玩到结束：") + why);
        close_game(end_handle_);
        end_handle_ = nullptr;
        end_record_ = 0;
        end_checked_ = false;
        ++changes;
    };
    if (!end_handle_) {
        // One Player.exe at a time: the Game View's game closes first (update_retail holds it back meanwhile), and an
        // install is not run beside a game.
        if (retail_handle_) close_retail();
        if (retail_closing_.valid() || copy_job()) return;
        const char* v = nullptr;
        std::string copy = bts_settings_get("retail.copy", &v) == BTS_OK && v ? v : "";
        std::string mod = bts_settings_get("retail.mod", &v) == BTS_OK && v ? v : "";
        // The copy check first, as `btstudio retail play` runs it (a copy with no setting: the open below says so).
        if (!end_checked_ && !copy.empty()) {
            if (!end_gate_.valid()) {
                end_gate_ = std::async(std::launch::async, &App::check_copy, copy, mod, end_serial_);
                return;
            }
            if (!finished(end_gate_)) return;
            CopyGate c = end_gate_.get();
            if (c.serial != end_serial_) return;  // an earlier request's: this one is checked from the next poll
            if (c.status == BTS_OK && !c.verdict.blocking.empty())
                return failed(tr("the game copy cannot play: ", "原版游戏目录还不能播放：") + copy_refusal(c.verdict));
        }
        end_checked_ = true;
        // No picture size: the whole record at once, hidden, as `btstudio retail play` (copy and mod: the settings).
        bts_retail_options o{};
        o.struct_size = sizeof o;
        bts_status s = bts_retail_open(&o, &end_handle_);
        if (s != BTS_OK) end_handle_ = nullptr;
        else s = bts_retail_set_target(end_handle_, project, id, 0, BTS_RETAIL_TO_END);
        if (s != BTS_OK) return failed(bts_last_error());
        end_st_ = bts_retail_status{};
        log_line(1, tr("original game: playing ", "原版游戏：正在把 ") + std::string(ri.name) + tr(" to the end", " 玩到结束"));
    }
    end_st_ = bts_retail_status{};
    end_st_.struct_size = sizeof end_st_;
    if (bts_retail_poll(end_handle_, nullptr, &end_st_) != BTS_OK) return failed(bts_last_error());
    if (end_st_.state == BTS_RETAIL_FAILED) return failed(end_st_.message ? end_st_.message : "");
    if (end_st_.state != BTS_RETAIL_ENDED) return;
    bts_retail_run_result res{};
    res.struct_size = sizeof res;
    const bts_trace* t = nullptr;
    if (bts_retail_get_result(end_handle_, &res) != BTS_OK || bts_retail_trace(end_handle_, &t) != BTS_OK)
        return failed(bts_last_error());
    keep_game_run(id, t, res);
    if (const GameRun* g = game_run(id))
        log_line(1, tr("original game: ", "原版游戏：") + std::string(ri.name) + tr(" played to the end: ", " 已玩到结束：") +
                        game_end_text(*g));
    close_game(end_handle_);
    end_handle_ = nullptr;
    end_record_ = 0;
    end_checked_ = false;
    end_st_ = bts_retail_status{};
}

const App::GameVerify& App::game_verify(bts_record_id id) {
    const GameRun* g = game_run(id);
    const bts_record_info ri = info(id);
    if (!g || !ri.id) return no_verify_;
    VerifyCache& c = verifies_[id];
    if (verify::stale(g->version, ri.version)) {  // the game played another version: played again first
        c = VerifyCache{};
        c.out.state = GameVerify::State::stale;
        return c.out;
    }
    // Only against a headless run of this version that ended normally: a running or stale one holds fewer frames,
    // which the verify would read as a difference.
    bts_trace_info hi{}, gi{};
    std::string key = trace_key({id, false}, hi);
    if (key.empty() || hi.state != BTS_TRACE_COMPLETE || hi.version != ri.version) {
        c = VerifyCache{};
        c.out.state = GameVerify::State::waiting;
        return c.out;
    }
    key += trace_key({id, true}, gi);
    if (key == c.key) return c.out;
    c = VerifyCache{key, GameVerify{}};
    bts_retail_verify v{};
    v.struct_size = sizeof v;
    if (!check(bts_retail_verify_traces(g->trace, trace(id), &v), "verify")) return c.out;
    c.out.state = GameVerify::State::done;
    c.out.v = v;
    c.out.sr_game = gi.sr_ms, c.out.sr_headless = hi.sr_ms;
    c.out.finish_game = gi.finish_frame, c.out.finish_headless = hi.finish_frame;
    c.out.frames_game = gi.valid_frames, c.out.frames_headless = hi.valid_frames;
    c.out.reading = verify::read(v, gi.valid_frames, hi.valid_frames);
    // The ball, LevelFinish and the SR, then what the other fields and the TraceHash gave.
    std::string other = c.out.reading.other_frame < 0
                            ? tr("other fields equal", "其他字段相同")
                            : fmt(c.out.reading.known_points ? tr("the known late point at frame %s", "第 %s 帧是已知的晚扣一分")
                                                             : tr("other fields from frame %s", "其他字段自第 %s 帧起不同"),
                                  ui::frames(c.out.reading.other_frame).c_str());
    if (!c.out.reading.known_points && c.out.reading.other_frame >= 0) other += std::string(" (") + v.other_field + ")";
    log_line(c.out.equal() ? 1 : 2, std::string(ri.name) + tr(": the original game against the headless run: ",
                                                              "：原版游戏对比无头运行：") + verify_line(c.out) + " · " +
                                         other + " · " +
                                         (v.hash_equal ? tr("TraceHash equal", "TraceHash 相同") : tr("TraceHash differs", "TraceHash 不同")));
    return c.out;
}


const char* known_differences() {
    return tr("Known to differ between the original game and a headless run without a fault, and not compared: the "
              "camera (by a few thousandths of a unit), frame 0's physics clock (in the game it already runs in the menu), the "
              "fields the game does not fill (the ball's object name, the contacts' normal, point and partner), and on "
              "single frames the points (the game takes a 500 ms point off one frame later).",
              "原版游戏与无头运行之间已知会不同、但不是错误的地方，不作比较：摄像机（相差千分之几个单位）、第 0 帧的物理时钟"
              "（游戏的物理时钟在菜单里就开始走）、游戏不填写的字段（球的物体名称，接触的法线、接触点和对方），以及个别帧上的"
              "分数（游戏每 500 毫秒扣的一分晚一帧扣）。");
}

std::string verify_line(const App::GameVerify& v) {
    using S = App::GameVerify::State;
    switch (v.state) {
        case S::stale: return tr("stale: play it again", "已过期：需重新玩");
        case S::waiting: return tr("after the headless run", "等待无头运行");
        case S::none: return "";
        default: break;
    }
    using V = verify::Verdict;
    switch (v.reading.verdict) {
        case V::equal: return tr("equal to headless", "与无头一致");
        case V::game_ended_first:  // the ball equal until one run ended
            return fmt(tr("the game ended first, at frame %s", "原版先结束，在第 %s 帧"), ui::frames(v.v.frames_compared - 1).c_str());
        case V::headless_ended_first:
            return fmt(tr("headless ended first, at frame %s", "无头先结束，在第 %s 帧"), ui::frames(v.v.frames_compared - 1).c_str());
        case V::ball: return fmt(tr("ball differs from frame %s", "球自第 %s 帧起不同"), ui::frames(v.reading.frame).c_str());
        case V::finish: return tr("LevelFinish differs", "通关帧不同");
        default: return tr("SR differs", "SR 不同");
    }
}

std::vector<std::string> verify_details(const App::GameVerify& v) {
    using S = App::GameVerify::State;
    std::vector<std::string> out;
    if (v.state == S::stale) {
        out.push_back(tr("The record was changed after the original game played it. Play it to the end in the original "
                         "game again to verify it.",
                         "原版游戏玩过之后，这个记录又被修改了。请在原版游戏中重新玩到结束，再作验证。"));
        return out;
    }
    if (v.state == S::waiting) {
        out.push_back(tr("The verify runs once the headless run of this record has ended.", "这个记录的无头运行结束后才会验证。"));
        return out;
    }
    if (v.state != S::done) return out;
    const bts_retail_verify& r = v.v;
    const verify::Verdict verdict = v.reading.verdict;
    if (verdict == verify::Verdict::game_ended_first || verdict == verify::Verdict::headless_ended_first)
        // One run ended earlier (LevelFinish, GameOver or the end of the input): the verify counts the frames only
        // the other played as a difference.
        out.push_back(fmt(verdict == verify::Verdict::game_ended_first
                              ? tr("The ball is the same bit for bit on all %s frames both runs played; then the game's "
                                   "run ended and the headless run played on to frame %s.",
                                   "两次运行都玩过的全部 %s 帧上，球逐位相同；之后原版游戏的运行结束了，无头运行继续玩到第 %s 帧。")
                              : tr("The ball is the same bit for bit on all %s frames both runs played; then the headless "
                                   "run ended and the game played on to frame %s.",
                                   "两次运行都玩过的全部 %s 帧上，球逐位相同；之后无头运行结束了，原版游戏继续玩到第 %s 帧。"),
                          ui::frames(r.frames_compared).c_str(),
                          ui::frames(std::max(v.frames_game, v.frames_headless) - 1).c_str()));
    else if (verdict == verify::Verdict::ball)
        out.push_back(fmt(tr("The ball first differs at frame %s: the frames before it are equal bit for bit. The largest "
                             "distance between the balls over the %s frames compared is %.3g units.",
                             "球在第 %s 帧第一次不同：之前的帧逐位相同。在比较的 %s 帧里，两球最大距离 %.3g 单位。"),
                          ui::frames(v.reading.frame).c_str(), ui::frames(r.frames_compared).c_str(),
                          r.max_position_error));
    else
        out.push_back(fmt(tr("The ball is the same bit for bit on all %s frames.", "球在全部 %s 帧上逐位相同。"),
                          ui::frames(r.frames_compared).c_str()));
    if (r.finish_equal)
        out.push_back(v.finish_game > 0 ? fmt(tr("LevelFinish at the same frame, %s.", "通关在同一帧：第 %s 帧。"),
                                              ui::frames(v.finish_game - 1).c_str())
                                        : std::string(tr("Neither run finished the level.", "两次运行都没有通关。")));
    else  // a clause per run: where it finished the level, or that it did not
        out.push_back(
            (v.finish_game > 0 ? fmt(tr("The game finished the level at frame %s; ", "原版游戏在第 %s 帧通关；"),
                                     ui::frames(v.finish_game - 1).c_str())
                               : std::string(tr("The game did not finish the level; ", "原版游戏没有通关；"))) +
            (v.finish_headless > 0 ? fmt(tr("headless finished it at frame %s.", "无头在第 %s 帧通关。"),
                                         ui::frames(v.finish_headless - 1).c_str())
                                   : std::string(tr("headless did not finish it.", "无头没有通关。"))));
    auto sr = [](double ms) { return ms >= 0 ? ui::sr(ms) : std::string("-"); };
    if (r.sr_equal) out.push_back(fmt(tr("The SR is the same: %s.", "SR 相同：%s。"), sr(v.sr_game).c_str()));
    else out.push_back(fmt(tr("SR: the game %s, headless %s.", "SR：原版游戏 %s，无头 %s。"), sr(v.sr_game).c_str(), sr(v.sr_headless).c_str()));
    if (!r.hash_equal) out.push_back(tr("TraceHash differs.", "TraceHash 不同。"));
    const std::string field = r.other_field ? r.other_field : "";
    if (v.reading.known_points)
        out.push_back(fmt(tr("Other fields: the first difference is a known one, the points at frame %s (the game takes a "
                             "500 ms point off one frame later than the headless engine; not a fault). Later differences "
                             "of the other fields are not looked for.",
                             "其他字段：第一处不同是已知的，即第 %s 帧的分数（游戏每 500 毫秒扣的一分比无头引擎晚一帧扣，"
                             "不是错误）。之后其他字段的不同不再查找。"),
                          ui::frames(v.reading.other_frame).c_str()));
    else if (v.reading.other_frame >= 0)
        out.push_back(fmt(tr("Other fields: %s first differs at frame %s.", "其他字段：%s 在第 %s 帧第一次不同。"), field.c_str(),
                          ui::frames(v.reading.other_frame).c_str()));
    else
        out.push_back(tr("Other fields (input, sector, points, lives, the physics state, the contacts): the same on every "
                         "frame compared.",
                         "其他字段（输入、小节、分数、生命、物理状态、接触）：比较的每一帧都相同。"));
    out.push_back(known_differences());
    return out;
}

std::string game_end_text(const App::GameRun& g) {
    const bts_retail_run_result& r = g.result;
    switch (r.end_reason) {
        case BTS_END_FINISH: {
            std::string s = tr("LevelFinish", "通关");
            if (r.sr_ms >= 0) s += " · SR " + ui::sr(r.sr_ms);
            s += r.hs >= 0 ? " · HS " + std::to_string(r.hs) : std::string(tr(" · no HS (the game did not give it)", " · 无 HS（游戏没有给出）"));
            return s;
        }
        case BTS_END_GAMEOVER: return fmt(tr("game over at frame %s", "第 %s 帧游戏结束"), ui::frames(std::max<int64_t>(r.frames - 1, 0)).c_str());
        case BTS_END_INPUT: return fmt(tr("the input ran out at frame %s", "输入在第 %s 帧用完"), ui::frames(std::max<int64_t>(r.frames - 1, 0)).c_str());
        default: return end_reason(r.end_reason);
    }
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
