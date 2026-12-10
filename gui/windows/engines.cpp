// Engines: what the session runs with and its engine processes now, with the Game View's render engines. Read from
// the core a few times a second (each read asks the operating system for every process's memory); the window only
// shows, and its one button is the user's word for a restart.
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using ui::tr;

namespace {

struct Row {
    bts_engine_state e{};
    std::string build;  // a copy: the core's text lives only until the next read, or the session's end
};

struct State {
    double read_at = -1;  // seconds; -1: never
    bool session = false;
    bts_session_info info{};
    std::string engine, root, scratch;  // copies of info's texts
    std::vector<Row> rows;
} g;

void take(const std::vector<bts_engine_state>& from) {
    for (const bts_engine_state& e : from) g.rows.push_back({e, e.build ? e.build : ""});
}

void read(App& app) {
    g.rows.clear();
    g.session = app.session != nullptr;
    if (g.session) {
        g.info = bts_session_info{};
        g.info.struct_size = sizeof g.info;
        if (bts_session_get_info(app.session, &g.info) != BTS_OK) g.info = bts_session_info{};
        g.engine = g.info.engine_path ? g.info.engine_path : "";
        g.root = g.info.game_root ? g.info.game_root : "";
        g.scratch = g.info.scratch_dir ? g.info.scratch_dir : "";
        g.info.engine_path = g.info.game_root = g.info.scratch_dir = nullptr;
        int32_t n = 0;
        std::vector<bts_engine_state> rows(32);
        if (bts_session_engines(app.session, rows.data(), int32_t(rows.size()), &n) == BTS_OK) {
            rows.resize(size_t(std::clamp(n, 0, int32_t(rows.size()))));
            take(rows);
        }
    }
    std::vector<bts_engine_state> view;
    win::game_view_engines(view);
    take(view);
}

const char* role_name(int32_t role) {
    switch (role) {
        case BTS_ENGINE_ROLE_RUN: return tr("Simulation", "模拟");
        case BTS_ENGINE_ROLE_HOME: return tr("Idle, keeps savestates", "空闲，持有即时存档");
        case BTS_ENGINE_ROLE_SPARE: return tr("Spare", "预备");
        case BTS_ENGINE_ROLE_CHECK: return tr("Check from frame 0", "从第 0 帧校验");
        case BTS_ENGINE_ROLE_ENDING: return tr("Ending", "正在退出");
        case BTS_ENGINE_ROLE_VIEW: return tr("Game View", "游戏画面");
        case BTS_ENGINE_ROLE_VIEW_SPARE: return tr("Game View, spare", "游戏画面，预备");
        case BTS_ENGINE_ROLE_VIEW_PREVIEW: return tr("Game View, previews", "游戏画面，预览");
        default: return "?";
    }
}

std::string activity_text(const bts_engine_state& e) {
    // A Game View engine keeps its run open at the playhead: it is at a frame, not on its way through the record.
    if (e.activity == BTS_ENGINE_PLAYING && e.role >= BTS_ENGINE_ROLE_VIEW)
        return e.frame < 0 ? tr("waiting", "等待")
                           : std::string(tr("at frame ", "位于第 ")) + ui::frames(e.frame) + tr("", " 帧");
    switch (e.activity) {
        case BTS_ENGINE_STARTING: return tr("starting", "启动中");
        case BTS_ENGINE_LOADING: return tr("loading the level", "加载关卡");
        case BTS_ENGINE_RESTORING: return tr("going back to a savestate", "恢复即时存档");
        case BTS_ENGINE_WAITING: return tr("waiting", "等待");
        case BTS_ENGINE_ENDED: return tr("ended", "已结束");
        case BTS_ENGINE_PLAYING: break;
        default: return "?";
    }
    std::string s = tr("playing", "模拟中");
    if (e.frame >= 0 && e.frames > 0) {
        char pct[16];
        std::snprintf(pct, sizeof pct, " · %d%%", int(e.frame * 100 / e.frames));
        s += pct + std::string(" (") + ui::frames(e.frame) + " / " + ui::frames(e.frames) + ")";
    } else if (e.frame >= 0) {
        s += std::string(" · ") + tr("frame ", "第 ") + ui::frames(e.frame) + tr("", " 帧");
    }
    return s;
}

std::string megabytes(uint64_t bytes) {
    char t[32];
    std::snprintf(t, sizeof t, "%.0f MB", double(bytes) / (1024.0 * 1024.0));
    return t;
}

void label_value(const char* label, const std::string& value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", label);
    ImGui::TableNextColumn();
    ImGui::TextWrapped("%s", value.c_str());
}

void session_block() {
    const float em = ImGui::GetFontSize();
    if (!ImGui::BeginTable("engines_session", 2, ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, em * 8.0f);
    ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    label_value(tr("Backend", "后端"), g.info.backend == BTS_BACKEND_PHYS2002 ? "2002 DLL (x86)" : "x87-soft");
    label_value(tr("Engine", "引擎"), g.engine);
    label_value(tr("Game folder", "游戏目录"), g.root);
    label_value(tr("Scratch folder", "临时目录"), g.scratch);
    char t[200];
    std::snprintf(t, sizeof t,
                  g.info.pool_size == 1 ? tr("at most %d simulation at a time%s", "最多同时 %d 个模拟%s")
                                        : tr("at most %d simulations at a time%s", "最多同时 %d 个模拟%s"),
                  g.info.pool_size, g.info.spare ? tr(", and one engine loaded ahead", "，另有一个预先加载的引擎") : "");
    label_value(tr("Processes", "进程"), t);
    if (g.info.savestate_interval_ms > 0)
        std::snprintf(t, sizeof t,
                      g.info.savestate_homes == 1
                          ? tr("one every %g s of game time · %s for all records · at most %s per engine · %d idle engine kept",
                               "每 %g 秒游戏时间一个 · 所有记录合计 %s · 每个引擎最多 %s · 保留 %d 个空闲引擎")
                          : tr("one every %g s of game time · %s for all records · at most %s per engine · %d idle engines kept",
                               "每 %g 秒游戏时间一个 · 所有记录合计 %s · 每个引擎最多 %s · 保留 %d 个空闲引擎"),
                      g.info.savestate_interval_ms / 1000.0, megabytes(g.info.savestate_budget_bytes).c_str(),
                      megabytes(g.info.engine_budget_bytes).c_str(), g.info.savestate_homes);
    else
        std::snprintf(t, sizeof t, "%s", g.info.backend == BTS_BACKEND_PHYS2002
                                             ? tr("none: the 2002 DLL backend keeps no savestates", "无：2002 DLL 后端不保存即时存档")
                                             : tr("off", "关闭"));
    label_value(tr("Savestates", "即时存档"), t);
    ImGui::EndTable();
}

void engine_table(const App& app) {
    const float em = ImGui::GetFontSize();
    // At least the header and every row high, so that in a small panel the window scrolls instead of the table
    // shrinking to a sliver.
    const float rows = ImGui::GetTextLineHeightWithSpacing() * float(g.rows.size() + 1) + ImGui::GetStyle().ScrollbarSize +
                       ImGui::GetStyle().CellPadding.y * 2;
    if (!ImGui::BeginTable("engines", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollX |
                                             ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                                             ImGuiTableFlags_SizingFixedFit,
                           ImVec2(0, std::max(ImGui::GetContentRegionAvail().y, rows))))
        return;
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn(tr("Engine", "引擎"), ImGuiTableColumnFlags_WidthFixed, em * 11.0f);
    ImGui::TableSetupColumn(tr("Record", "记录"), ImGuiTableColumnFlags_WidthFixed, em * 10.0f);
    ImGui::TableSetupColumn(tr("Level", "关卡"), ImGuiTableColumnFlags_WidthFixed, em * 2.6f);
    ImGui::TableSetupColumn(tr("Doing", "正在做"), ImGuiTableColumnFlags_WidthFixed, em * 17.0f);
    ImGui::TableSetupColumn(tr("Savestates", "即时存档"), ImGuiTableColumnFlags_WidthFixed, em * 8.0f);
    ImGui::TableSetupColumn(tr("Memory", "内存"), ImGuiTableColumnFlags_WidthFixed, em * 5.0f);
    ImGui::TableSetupColumn(tr("Process id", "进程号"), ImGuiTableColumnFlags_WidthFixed, em * 5.0f);
    ImGui::TableSetupColumn(tr("Build", "构建"), ImGuiTableColumnFlags_WidthFixed, em * 24.0f);
    ImGui::TableHeadersRow();
    for (const Row& r : g.rows) {
        const bts_engine_state& e = r.e;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(role_name(e.role));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(e.record ? app.name(e.record).c_str() : "–");
        ImGui::TableNextColumn();
        if (e.level > 0) ImGui::Text("%d", e.level);
        else ImGui::TextUnformatted("–");
        ImGui::TableNextColumn();
        ImGui::TextColored(ui::col::vec(e.activity == BTS_ENGINE_PLAYING || e.activity == BTS_ENGINE_RESTORING
                                            ? ui::col::info
                                            : e.activity == BTS_ENGINE_ENDED ? ui::col::faint : ui::col::bright),
                           "%s", activity_text(e).c_str());
        ImGui::TableNextColumn();
        if (e.states > 0) ImGui::Text("%d · %s", e.states, megabytes(e.state_bytes).c_str());
        else ImGui::TextUnformatted("–");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(e.memory_bytes ? megabytes(e.memory_bytes).c_str() : "–");
        ImGui::TableNextColumn();
        if (e.pid) ImGui::Text("%llu", static_cast<unsigned long long>(e.pid));
        else ImGui::TextUnformatted("–");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(r.build.empty() ? "–" : r.build.c_str());
    }
    ImGui::EndTable();
}

}  // namespace

void win::engines(App& app) {
    const double now = double(SDL_GetTicksNS()) * 1e-9;
    if (g.read_at < 0 || now - g.read_at >= 0.3 || g.session != (app.session != nullptr)) read(app), g.read_at = now;

    if (g.session) {
        session_block();
    } else {
        ui::note(app.run_setup().ready
                     ? tr("No simulation engine is running: no record has been simulated yet.", "没有模拟引擎在运行：还没有模拟过记录。")
                     : tr("No simulation engine is running: the backend is not set up yet (Settings).",
                          "没有模拟引擎在运行：后端尚未设置完成（见“设置”）。"));
    }
    // Changed settings the running engines did not read (as in Settings): nothing restarts until the user says so.
    if (win::engines_wait(app))
        ImGui::TextColored(ui::col::vec(ui::col::warn), "%s",
                           tr("Changed settings take effect when the engines restart; every record is then simulated again.",
                              "已修改的设置需要重启引擎才能生效；重启后会重新模拟所有记录。"));

    uint64_t memory = 0, state_bytes = 0;
    int states = 0;
    for (const Row& r : g.rows) memory += r.e.memory_bytes, state_bytes += r.e.state_bytes, states += r.e.states;
    char t[200];
    const char* total = g.rows.size() == 1
                            ? tr("%d engine process · %s of memory · savestates held: %d (%s)",
                                 "%d 个引擎进程 · 占用内存 %s · %d 个即时存档（%s）")
                            : tr("%d engine processes · %s of memory · savestates held: %d (%s)",
                                 "%d 个引擎进程 · 占用内存 %s · %d 个即时存档（%s）");
    std::snprintf(t, sizeof t, total, int(g.rows.size()), megabytes(memory).c_str(), states, megabytes(state_bytes).c_str());
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(t);
    // The button wherever something can restart: a session, or a Game View whose settings wait.
    if (g.session || win::engines_wait(app)) {
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Restart engines", "重启引擎"))) app.restart_session(), g.read_at = -1;
        ui::tip(tr("Stops the simulation engines and starts them again with the current settings. Every record is "
                   "simulated again, and its savestates are made again.",
                   "停止模拟引擎，再按当前设置启动。所有记录都会重新模拟，即时存档也会重新生成。"));
    }
    if (!g.rows.empty()) engine_table(app);
}
