// Records (design 13): the project's records with their level, length, run status, SR, headless HS and colour, and
// once a record has run to its end in the original game, that run's end and its verify against the headless trace
// (App::game_run, App::game_verify). Click a row to make it the current record; the context menu simulates, plays the
// record to the end in the original game, sets the Compare pair, renames, exports and removes.
#include "windows/windows.hpp"

#include "app.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

using ui::tr;

namespace {

struct State {
    bts_record_id rename = 0;
    char name[128] = {};
    bts_record_id remove = 0;
    bool create = false;
    char new_name[128] = "new";
    int new_level = 1, new_frames = 2640, new_rate = 264;
    bts_record_id picking = 0;  // the record whose colour the picker is changing, and the colour so far
    uint32_t picked = 0;
} g;

struct Status {
    const char* text;
    uint32_t colour;
};

Status status_of(const bts_trace_info& ti, bool has_trace) {
    if (!has_trace) return {tr("not simulated", "未模拟"), ui::col::faint};
    switch (ti.state) {
        case BTS_TRACE_RUNNING: return {tr("running", "模拟中"), ui::col::accent};
        case BTS_TRACE_COMPLETE: return {tr("complete", "完成"), ui::col::ok};
        case BTS_TRACE_FAILED: return {tr("failed", "失败"), ui::col::error};
        case BTS_TRACE_CANCELLED: return {tr("cancelled", "已取消"), ui::col::dim};
        case BTS_TRACE_STALE: return {tr("stale", "待更新"), ui::col::warn};
        default: return {tr("not simulated", "未模拟"), ui::col::faint};
    }
}

void context_menu(App& app, const bts_record_info& r) {
    if (!ImGui::BeginPopupContextItem()) return;
    if (ImGui::MenuItem(tr("Simulate", "模拟"))) app.simulate(r.id);
    if (ImGui::MenuItem(tr("Cancel run", "取消模拟"))) app.cancel(r.id);
    ImGui::Separator();
    // The custom map: choose its file (a missing one found again, or another map), or run the original level.
    const bts_record_id id = r.id;
    if (ImGui::MenuItem(*r.map_path ? tr("Custom map file…", "自制图文件…") : tr("Use a custom map…", "改用自制图…")))
        app.dialog_open(App::Files::map, [&app, id](const std::string& path) {
            if (app.edited(bts_record_set(app.project, id, "map", path.c_str()), "custom map")) {
                app.log_line(1, std::string(app.info(id).name) + tr(": custom map ", "：自制图 ") + path);
                app.simulate(id);
            }
        });
    if (*r.map_path && ImGui::MenuItem(tr("Use the original level", "改用原版关卡"))) {
        if (app.edited(bts_record_set(app.project, id, "map", ""), "custom map")) app.simulate(id);
    }
    ImGui::Separator();
    // These two set the record's headless trace (the game's is the item below).
    if (ImGui::MenuItem(tr("Compare: set as reference", "对比：设为参考"), nullptr,
                        app.compare_reference == r.id && !app.compare_reference_game))
        app.compare_reference = r.id, app.compare_reference_game = false;
    if (ImGui::MenuItem(tr("Compare: set as compared", "对比：设为被比较"), nullptr,
                        app.compare_other == r.id && !app.compare_other_game))
        app.compare_other = r.id, app.compare_other_game = false;
    // One more compared record: the comparison and the Compare workspace take every record of the list.
    {
        std::vector<TraceRef> list = app.compare_list();
        const bool listed = std::find(list.begin(), list.end(), TraceRef{r.id, false}) != list.end();
        if (!listed && ImGui::MenuItem(tr("Compare: add to the compared", "对比：加入被比较"), nullptr, false,
                                       app.compare_reference != r.id)) {
            list.push_back({r.id, false});
            app.set_compare_list(list);
        }
        if (listed && ImGui::MenuItem(tr("Compare: remove from the compared", "对比：移出被比较"))) {
            list.erase(std::find(list.begin(), list.end(), TraceRef{r.id, false}));
            app.set_compare_list(list);
        }
    }
    // The usual check of the headless engine against the game: this record's two traces in Compare.
    const bool game = app.game_run(r.id) != nullptr;
    if (ImGui::MenuItem(tr("Compare: headless against the original game", "对比：无头对原版游戏"), nullptr, false, game)) {
        app.compare_reference = r.id, app.compare_reference_game = false;
        app.compare_other = r.id, app.compare_other_game = true;
        shell::open_window(app, "compare");
    }
    if (!game)
        ui::tip(tr("Play the record to the end in the original game first.", "请先在原版游戏中把这个记录玩到结束。"));
    ImGui::Separator();
#if defined(_WIN32)
    if (app.playing_to_end() == r.id) {
        if (ImGui::MenuItem(tr("Stop playing in the original game", "停止在原版游戏中播放"))) app.cancel_play_to_end();
    } else if (ImGui::MenuItem(tr("Play to the end in the original game", "在原版游戏中玩到结束"))) {
        app.play_to_end(r.id);
    }
    ui::tip(tr("The game copy plays the whole record hidden, with no pictures, and its trace is kept beside the headless "
               "one: Compare can take it, and this window verifies it against the headless run.",
               "原版游戏目录在后台把整个记录玩一遍（不显示、不出画面），它的轨迹与无头轨迹并列保存：对比窗口可以使用它，"
               "这个窗口会把它与无头运行作验证。"));
#else
    ImGui::MenuItem(tr("Play to the end in the original game", "在原版游戏中玩到结束"), nullptr, false, false);
    ui::tip(tr("Playing in the original game needs Windows: the game's own player, Player.exe, is a Windows program.",
               "在原版游戏中播放需要 Windows：游戏自己的播放器 Player.exe 是 Windows 程序。"));
#endif
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Rename…", "重命名…"))) {
        g.rename = r.id;
        std::snprintf(g.name, sizeof g.name, "%s", r.name);
    }
    if (ImGui::MenuItem(tr("Export .tas…", "导出 .tas…"))) {
        app.dialog_save(App::Files::tas, std::string(r.name) + ".tas", [&app, id](const std::string& p) {
            if (app.check(bts_record_export_tas(app.project, id, p.c_str()), "export .tas"))
                app.log_line(1, tr("exported ", "已导出 ") + p);
        });
    }
    if (ImGui::MenuItem(tr("Remove…", "移除…"))) g.remove = r.id;
    ImGui::EndPopup();
}

// A tooltip wrapped to a readable width (the verify's lines are long).
void wrapped_tip(const std::string& text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// The original game's run of the record to its end, and its verify against the headless trace. Nothing for a record
// that never ran in the game.
void game_cells(App& app, const bts_record_info& r) {
    const App::GameRun* run = app.game_run(r.id);
    const bool stale = app.game_run_stale(r.id);
    ImGui::TableNextColumn();
    if (app.playing_to_end() == r.id) {
        char buf[64];
        std::snprintf(buf, sizeof buf, tr("playing %d%%", "正在玩 %d%%"), app.end_progress() / 10);
        ImGui::TextColored(ui::col::vec(ui::col::accent), "%s", buf);
        ui::tip(tr("The original game plays the record to its end, hidden.", "原版游戏正在后台把记录玩到结束。"));
    } else if (!run && !app.end_error(r.id).empty()) {
        ImGui::TextColored(ui::col::vec(ui::col::error), "%s", tr("did not end", "没有结束"));
        wrapped_tip(std::string(tr("The original game did not play the record to its end: ", "原版游戏没有把记录玩到结束：")) +
                    app.end_error(r.id));
    } else if (run) {
        const bts_retail_run_result& res = run->result;
        std::string text = stale ? tr("stale · ", "已过期 · ") : "";
        if (res.end_reason == BTS_END_FINISH)
            text += (res.sr_ms >= 0 ? "SR " + ui::sr(res.sr_ms) : std::string()) + (res.hs >= 0 ? " · HS " + std::to_string(res.hs) : "");
        else if (res.end_reason == BTS_END_GAMEOVER) text += tr("game over", "游戏结束");
        else text += tr("input ran out", "输入用完");
        ImGui::TextColored(ui::col::vec(stale ? ui::col::warn : ui::col::text), "%s", text.c_str());
        std::string tip = std::string(tr("Original game: ", "原版游戏：")) + game_end_text(*run);
        char buf[256];
        auto part = [&](const char* label, int32_t v) {
            if (v >= 0) tip += std::string("\n") + label + std::to_string(v);
        };
        std::snprintf(buf, sizeof buf, tr("\n%s frames", "\n%s 帧"), ui::frames(res.frames).c_str());
        tip += buf;
        if (res.end_reason == BTS_END_FINISH && res.sr_at_finish >= 0)
            tip += std::string(tr("\nSR at LevelFinish ", "\n通关时 SR ")) + ui::sr(res.sr_at_finish);
        part(tr("Points ", "分数 "), res.points);
        part(tr("Lives ", "生命 "), res.lives);
        part(tr("Life bonus ", "生命奖励 "), res.life_bonus);
        part(tr("Level bonus ", "关卡奖励 "), res.level_bonus);
        part(tr("Small score balls in flight ", "飞行中的小分数球 "), res.followers);
        if (res.end_reason == BTS_END_FINISH && res.hs < 0)
            tip += tr("\nNo HS (the game did not give it).", "\n无 HS（游戏没有给出）。");
        if (!run->build.empty()) tip += "\n" + run->build;
        if (stale)
            tip += tr("\nStale: the record was changed after this run. Play it to the end in the original game again.",
                      "\n已过期：这次运行之后记录又被修改了。请在原版游戏中重新玩到结束。");
        wrapped_tip(tip);
    } else {
        ImGui::TextDisabled("-");
    }

    // The verify. A click moves the playhead to the first frame where the ball differs.
    ImGui::TableNextColumn();
    const App::GameVerify& v = app.game_verify(r.id);
    if (v.state == App::GameVerify::State::none) {
        ImGui::TextDisabled("-");
        return;
    }
    using S = App::GameVerify::State;
    const uint32_t colour = v.state == S::waiting ? ui::col::dim
                            : v.state == S::stale  ? ui::col::warn
                            : v.equal()            ? ui::col::ok
                                                   : ui::col::error;
    std::string line = verify_line(v);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(colour));
    if (ImGui::Selectable((line + "##verify").c_str(), false, ImGuiSelectableFlags_None) && v.frame() >= 0) {
        app.select_record(r.id);
        app.seek(v.frame());
    }
    ImGui::PopStyleColor();
    std::string tip;
    for (const std::string& l : verify_details(v)) tip += (tip.empty() ? "" : "\n") + l;
    if (v.frame() >= 0) tip += tr("\nClick to move the playhead there.", "\n点击把播放头移到那里。");
    wrapped_tip(tip);
}

void row(App& app, const bts_record_info& r) {
    ImGui::PushID(r.id);
    ImGui::TableNextRow();

    // Colour. The picker changes it every frame of a drag; the record takes it once the mouse is released.
    ImGui::TableNextColumn();
    uint32_t shown = g.picking == r.id ? g.picked : r.colour;
    float c[3] = {float((shown >> 16) & 0xFF) / 255.0f, float((shown >> 8) & 0xFF) / 255.0f,
                  float(shown & 0xFF) / 255.0f};
    if (ImGui::ColorEdit3("##colour", c, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
        g.picking = r.id;
        g.picked = (uint32_t(std::lround(c[0] * 255)) << 16) | (uint32_t(std::lround(c[1] * 255)) << 8) |
                   uint32_t(std::lround(c[2] * 255));
    }
    if (g.picking == r.id && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (g.picked != r.colour &&
            app.edited(bts_record_set(app.project, r.id, "colour", ui::colour_hex(g.picked).c_str()), "colour"))
            app.log_line(0, std::string(r.name) + tr(": colour ", "：颜色 ") + ui::colour_hex(g.picked));
        g.picking = 0;
    }

    // Name (selects the row)
    ImGui::TableNextColumn();
    std::string label = std::string(r.name) + (r.modified ? " *" : "");
    if (ImGui::Selectable(label.c_str(), r.id == app.record, ImGuiSelectableFlags_SpanAllColumns |
                                                               ImGuiSelectableFlags_AllowOverlap))
        app.select_record(r.id);
    if (*r.tas_path) ui::tip(r.tas_path);
    context_menu(app, r);
    if (win::accuracy_changed(app, r.id)) {  // runs with non-default accuracy quirks
        ImGui::SameLine();
        if (win::accuracy_badge(app, r.id)) shell::open_window(app, "accuracy");
    }

    // Level
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-1);
    char level[16];
    // a custom map: its slot with a mark, warn-coloured when its file is missing or changed (an offline file)
    const bool custom = r.map_path && *r.map_path;
    const bool offline = custom && (r.map_state == BTS_MAP_MISSING || r.map_state == BTS_MAP_CHANGED);
    std::snprintf(level, sizeof level, r.level ? (custom ? "%d*" : "%d") : "?", r.level);
    if (offline) ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::error));
    const bool level_open = ImGui::BeginCombo("##level", level, ImGuiComboFlags_NoArrowButton);
    if (offline) ImGui::PopStyleColor();
    if (custom) {
        char head[96];
        std::snprintf(head, sizeof head, tr("Custom map in level %d's place:", "自制图，占用第 %d 关的位置："), r.level);
        std::string tip = std::string(head) + "\n" + r.map_path;
        if (r.map_state == BTS_MAP_MISSING)
            tip += tr("\nThe file is not there: choose it again (right click → Custom map file…).",
                      "\n文件找不到了：请重新指定（右键 → 自制图文件…）。");
        else if (r.map_state == BTS_MAP_CHANGED)
            tip += tr("\nThe file has changed since it was chosen: choose it again to run the new content.",
                      "\n文件内容和当初选择时不一样了：重新指定它，才会按新内容模拟。");
        ui::tip(tip.c_str());
    }
    if (level_open) {
        ImGui::TextDisabled("%s", tr("Re-simulates the record", "会重新模拟该记录"));
        for (int l = 1; l <= 13; ++l)
            if (ImGui::Selectable(std::to_string(l).c_str(), l == r.level))
                app.edited(bts_record_set(app.project, r.id, "level", std::to_string(l).c_str()), "level");
        ImGui::EndCombo();
    }
    if (!custom)
        ui::tip(tr("The record's level. A change re-simulates the record (undoable).", "记录的关卡。修改后会重新模拟该记录（可撤销）。"));

    // Frames, game time
    ui::push_mono();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(ui::frames(r.frames).c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(ui::seconds(r.game_time_ms).c_str());
    ui::pop_font();

    // Run status, SR, headless HS (from the trace's last valid frame)
    bts_trace* t = app.trace(r.id);
    bts_trace_info ti{};
    // A run that failed before its first frame (the engine did not start or connect) still has a trace to show.
    bool has = t && bts_trace_info_get(t, &ti) == BTS_OK && (ti.frames > 0 || ti.state == BTS_TRACE_FAILED);
    Status s = status_of(ti, has);
    // Followed but not run because the project's backend is not set up (App::simulate): failed, and why.
    const bool blocked = !has && app.blocked(r.id);
    if (blocked) s = {tr("failed", "失败"), ui::col::error};
    ImGui::TableNextColumn();
    if (has && ti.state == BTS_TRACE_RUNNING && r.frames > 0) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s %d%%", s.text, int(100 * ti.valid_frames / r.frames));
        ImGui::TextColored(ui::col::vec(s.colour), "%s", buf);
    } else {
        ImGui::TextColored(ui::col::vec(s.colour), "%s", s.text);
    }
    if (has && *ti.error) ui::tip(ti.error);
    if (blocked)
        ui::tip((std::string(tr("Not simulated: the project's backend is not set up.\n",
                                "未模拟：工程的后端尚未设置完成。\n")) + app.run_setup().message).c_str());
    if (has && ti.determinism_errors) {
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::error), "!");
        ui::tip(tr("Determinism mismatch: a re-simulated frame differs from the cache (see the log).",
                   "确定性不一致：重新模拟的帧与缓存不同（见日志）。"));
    }
    ui::push_mono();
    ImGui::TableNextColumn();
    if (has && ti.sr_ms >= 0) {
        ImGui::TextUnformatted(ui::sr(ti.sr_ms).c_str());
        // The float32 readout walks the trace: only while the cell is hovered.
        double f32 = -1;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && bts_trace_sr_f32(t, &f32) == BTS_OK)
            ui::tip((std::string(tr("SR on a float32 timer (as record names and older timers show it): ",
                                    "float32 计时器上的 SR（记录名和旧计时器显示的值）：")) + ui::sr(f32)).c_str());
    } else {
        ImGui::TextDisabled("-");
    }
    ImGui::TableNextColumn();
    // The core's "hs" (what the score box holds) and "hs_pending" (the small score balls in flight) at the last valid
    // frame; the cell shows their sum, as the game counts it at the level end.
    double hs = NAN, pending = NAN;
    if (has && ti.valid_frames > 0) {
        bts_trace_channel(t, "hs", ti.valid_frames - 1, 1, &hs);
        bts_trace_channel(t, "hs_pending", ti.valid_frames - 1, 1, &pending);
    }
    if (std::isfinite(hs)) ImGui::Text("%.0f", hs + (std::isfinite(pending) ? pending : 0));
    else ImGui::TextDisabled("-");
    ui::pop_font();
    if (has) {
        std::string tip = tr("Headless HS: points + lives × life bonus + level bonus (100 × level), plus 20 for each "
                             "small score ball still flying to the ball, as the game counts them at the level end.",
                             "无头 HS：分数 + 生命 × 生命奖励 + 关卡奖励（关卡号 × 100），再加上还在飞向球的分数小球，"
                             "每个 20 分，与游戏在过关时的算法相同。");
        if (std::isfinite(hs) && pending > 0) {
            char buf[160];
            std::snprintf(buf, sizeof buf, tr("\nAt the last frame: %.0f collected + %.0f in flight.",
                                              "\n最后一帧：已得 %.0f + 未收 %.0f。"),
                          hs, pending);
            tip += buf;
        }
        ui::tip(tip.c_str());
    }
    if (app.any_game_run()) game_cells(app, r);
    ImGui::PopID();
}

void popups(App& app) {
    if (g.rename) ImGui::OpenPopup("##rename");
    if (ImGui::BeginPopup("##rename")) {
        ImGui::TextUnformatted(tr("Rename record", "重命名记录"));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ImGui::InputText("##name", g.name, sizeof g.name, ImGuiInputTextFlags_EnterReturnsTrue);
        if (enter || ImGui::Button(tr("Rename", "重命名"))) {
            app.edited(bts_record_set(app.project, g.rename, "name", g.name), "rename");
            g.rename = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        g.rename = 0;
    }

    if (g.remove) ImGui::OpenPopup("##remove");
    if (ImGui::BeginPopup("##remove")) {
        ImGui::Text(tr("Remove %s from the project?", "从工程中移除 %s？"), app.name(g.remove).c_str());
        ui::note(tr("The .tas file stays on disk. Its undo steps are dropped.", ".tas 文件保留在磁盘上。它的撤销步骤会被丢弃。"));
        if (ImGui::Button(tr("Remove", "移除"))) {
            app.remove_record(g.remove);
            g.remove = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) {
            g.remove = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        g.remove = 0;
    }

    if (g.create) ImGui::OpenPopup("##create"), g.create = false;
    if (ImGui::BeginPopup("##create")) {
        ImGui::TextUnformatted(tr("New record (frames with no keys)", "新记录（无按键的帧）"));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.5f);
        ImGui::InputText(tr("Name", "名称"), g.new_name, sizeof g.new_name);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.5f);
        ImGui::SliderInt(tr("Level", "关卡"), &g.new_level, 1, 13);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.5f);
        ImGui::InputInt(tr("Frames", "帧数"), &g.new_frames, 132, 1320);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.5f);
        ImGui::InputInt(tr("Rate (fps)", "速率（fps）"), &g.new_rate, 66, 132);
        if (ImGui::Button(tr("Create", "创建"))) {
            bts_record_id id = 0;
            if (app.check(bts_record_create(app.project, g.new_name, g.new_level, std::max(g.new_frames, 1),
                                            double(g.new_rate), &id), "new record")) {
                ++app.changes;
                app.select_record(id);
                app.simulate(id);
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

}  // namespace

void win::records(App& app) {
    if (ImGui::Button(tr("Import .tas…", "导入 .tas…")))
        app.dialog_open_many(App::Files::tas, [&app](const std::vector<std::string>& p) { app.request_imports(p); });
    ui::same_line_if_fits(ui::button_width(tr("New…", "新建…")));
    if (ImGui::Button(tr("New…", "新建…"))) g.create = true;
    ui::same_line_if_fits(ui::button_width(tr("Simulate all", "全部模拟")));
    ImGui::BeginDisabled(bts_project_record_count(app.project) == 0);
    if (ImGui::Button(tr("Simulate all", "全部模拟"))) app.simulate_all();
    ImGui::EndDisabled();
    std::string backend = app.project_setting("backend");
    char line[64];
    std::snprintf(line, sizeof line, "%s %s", tr("Backend", "后端"), backend == "phys2002" ? "2002 DLL" : "x87-soft");
    ui::same_line_if_fits(ImGui::CalcTextSize(line).x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", line);

    int32_t n = bts_project_record_count(app.project);
    if (n == 0) {
        ui::note(tr("No records. Open or import a .tas (File menu), or drop one on the window.",
                    "没有记录。打开或导入一个 .tas（文件菜单），或把它拖到窗口上。"));
    } else if (ImGui::BeginTable("records", app.any_game_run() ? 10 : 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                                   ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                                   ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupScrollFreeze(2, 1);
        ImGui::TableSetupColumn("##colour", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableSetupColumn(tr("Record", "记录"), ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 14);
        ImGui::TableSetupColumn(tr("Level", "关卡"), ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 2.6f);
        float em = ImGui::GetFontSize();
        ImGui::TableSetupColumn(tr("Frames", "帧数"), ImGuiTableColumnFlags_WidthFixed, em * 4.5f);
        ImGui::TableSetupColumn(tr("Game time", "游戏时间"), ImGuiTableColumnFlags_WidthFixed, em * 5.0f);
        ImGui::TableSetupColumn(tr("Status", "状态"), ImGuiTableColumnFlags_WidthFixed, em * 6.5f);
        ImGui::TableSetupColumn("SR", ImGuiTableColumnFlags_WidthFixed, em * 4.0f);
        ImGui::TableSetupColumn(tr("HS (headless)", "HS（无头）"), ImGuiTableColumnFlags_WidthFixed, em * 6.0f);
        if (app.any_game_run()) {
            ImGui::TableSetupColumn(tr("Original game", "原版游戏"), ImGuiTableColumnFlags_WidthFixed, em * 13.0f);
            ImGui::TableSetupColumn(tr("Game vs headless", "原版对无头"), ImGuiTableColumnFlags_WidthFixed, em * 10.0f);
        }
        ImGui::TableHeadersRow();
        for (int32_t i = 0; i < n; ++i) {
            bts_record_info r = app.info(bts_project_record_at(app.project, i));
            if (r.id) row(app, r);
        }
        ImGui::EndTable();
    }
    popups(app);
}
