// Records (design 13): the project's records with their level, length, run status, SR, headless HS and colour.
// Click a row to make it the current record; the context menu simulates, renames, exports and removes.
#include "windows/windows.hpp"

#include "app.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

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
    if (ImGui::MenuItem(tr("Compare: set as reference", "对比：设为参考"), nullptr, app.compare_reference == r.id))
        app.compare_reference = r.id;
    if (ImGui::MenuItem(tr("Compare: set as compared", "对比：设为被比较"), nullptr, app.compare_other == r.id))
        app.compare_other = r.id;
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Rename…", "重命名…"))) {
        g.rename = r.id;
        std::snprintf(g.name, sizeof g.name, "%s", r.name);
    }
    if (ImGui::MenuItem(tr("Export .tas…", "导出 .tas…"))) {
        bts_record_id id = r.id;
        app.dialog_save(App::Files::tas, std::string(r.name) + ".tas", [&app, id](const std::string& p) {
            if (app.check(bts_record_export_tas(app.project, id, p.c_str()), "export .tas"))
                app.log_line(1, tr("exported ", "已导出 ") + p);
        });
    }
    if (ImGui::MenuItem(tr("Remove…", "移除…"))) g.remove = r.id;
    ImGui::EndPopup();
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
    std::snprintf(level, sizeof level, r.level ? "%d" : "?", r.level);
    if (ImGui::BeginCombo("##level", level, ImGuiComboFlags_NoArrowButton)) {
        ImGui::TextDisabled("%s", tr("Re-simulates the record", "会重新模拟该记录"));
        for (int l = 1; l <= 13; ++l)
            if (ImGui::Selectable(std::to_string(l).c_str(), l == r.level))
                app.edited(bts_record_set(app.project, r.id, "level", std::to_string(l).c_str()), "level");
        ImGui::EndCombo();
    }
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
        app.dialog_open(App::Files::tas, [&app](const std::string& p) { app.request_import(p); });
    ImGui::SameLine();
    if (ImGui::Button(tr("New…", "新建…"))) g.create = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(bts_project_record_count(app.project) == 0);
    if (ImGui::Button(tr("Simulate all", "全部模拟"))) app.simulate_all();
    ImGui::EndDisabled();
    ImGui::SameLine();
    std::string backend = app.project_setting("backend");
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s %s", tr("Backend", "后端"),
                       backend == "phys2002" ? "2002 DLL" : "x87-soft");

    int32_t n = bts_project_record_count(app.project);
    if (n == 0) {
        ui::note(tr("No records. Open or import a .tas (File menu), or drop one on the window.",
                    "没有记录。打开或导入一个 .tas（文件菜单），或把它拖到窗口上。"));
    } else if (ImGui::BeginTable("records", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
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
        ImGui::TableHeadersRow();
        for (int32_t i = 0; i < n; ++i) {
            bts_record_info r = app.info(bts_project_record_at(app.project, i));
            if (r.id) row(app, r);
        }
        ImGui::EndTable();
    }
    popups(app);
}
