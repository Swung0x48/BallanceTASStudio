#include "shell.hpp"

#include "app.hpp"
#include "ui.hpp"
#include "windows/windows.hpp"

#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

using ui::tr;

namespace shell {
namespace {

// The Game View's source becomes the original game, and the Game View comes to the front.
void play_original(App& app) {
    app.set_original_game(true);
    open_window(app, "game_view");  // in the Edit workspace
}

void undo(App& app) {
    win::timeline_end_paint(app);
    app.undo();
}

void redo(App& app) {
    win::timeline_end_paint(app);
    app.redo();
}

bool g_about = false;
bool g_status_in_menu = false;  // the toolbar has no room for the run status: the menu bar shows it
#ifndef NDEBUG
bool g_imgui_demo = false;
bool g_implot_demo = false;
#endif

constexpr ImGuiWindowFlags kPicture = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

// The dialogs' buttons: one width, wide enough for the longest label.
ImVec2 button_size() { return ImVec2(ImGui::GetFontSize() * 7, 0); }

// ---------------------------------------------------------------------------------------------------------------------
// GUI preferences in the layout ini: [BTStudio][Prefs]

void* ini_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    return std::strcmp(name, "Prefs") == 0 ? reinterpret_cast<void*>(1) : nullptr;
}

void ini_line(ImGuiContext*, ImGuiSettingsHandler* h, void*, const char* line) {
    App& app = *static_cast<App*>(h->UserData);
    const char* eq = std::strchr(line, '=');
    if (!eq) return;
    std::string key(line, eq), value(eq + 1);
    if (key == "Recent" && !value.empty()) {
        app.recent.push_back(value);
    } else if (key == "Hidden") {
        hidden_prefs_read(value);
    } else if (key == "Preset") {
        choose_preset(preset_index(value));
    } else if (float w = 0, h = 0; key == "View" && std::sscanf(value.c_str(), "%f,%f", &w, &h) == 2 && w > 0 && h > 0) {
        set_view_size(ImVec2(w, h));
    } else if (key == "Open") {
        for (Window& w : windows()) w.open = (("," + value + ",").find(std::string(",") + w.id + ",") != std::string::npos);
    }
}

void ini_write(ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
    App& app = *static_cast<App*>(h->UserData);
    out->appendf("[%s][Prefs]\n", h->TypeName);
    std::string open;
    for (const Window& w : windows())
        if (w.open) open += std::string(open.empty() ? "" : ",") + w.id;
    out->appendf("Open=%s\n", open.c_str());
    out->appendf("Preset=%s\n", presets()[size_t(preset())].id);
    out->appendf("Hidden=%s\n", hidden_prefs_write().c_str());
    if (view_size().x > 0) out->appendf("View=%.0f,%.0f\n", view_size().x, view_size().y);
    for (const std::string& r : app.recent) out->appendf("Recent=%s\n", r.c_str());
    out->append("\n");
}

// ---------------------------------------------------------------------------------------------------------------------
// Menus, toolbar, shortcuts

// The run status, right-aligned to x1 (window x) after x0: a dot and the line, cut with "…" when short of room (the
// whole line in a tooltip, with what the snapshots hold). Nothing when idle and there is nothing to report.
void run_status(App& app, float x0, float x1) {
    bool quiet = false;
    std::string status = app.status(&quiet);
    if (status.empty()) return;
    ui::push_mono();
    float em = ImGui::GetFontSize(), dot = em * 0.28f, indent = em * 1.1f;  // the dot's radius, the text after it
    float w = ImGui::CalcTextSize(status.c_str()).x + indent, fh = ImGui::GetFrameHeight(), start = std::max(x1 - w, x0);
    ImGui::SameLine(start);
    ImVec2 p = ImGui::GetCursorScreenPos();  // the menu bar offsets SameLine, so the right end is taken from here
    float right = p.x + (x1 - start), ty = p.y + (fh - em) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Busy: accent; an idle line that only reports (the last run after an edit, the snapshots held): dim; else a
    // problem (not set up, no engine): error.
    uint32_t colour = app.busy() ? ui::col::accent : quiet ? ui::col::faint : ui::col::error;
    dl->AddCircleFilled(ImVec2(p.x + dot, p.y + fh * 0.5f), dot, ui::col::rgb(colour));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::dim));
    ImGui::RenderTextEllipsis(dl, ImVec2(p.x + indent, ty), ImVec2(right, ty + fh), right, status.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(std::max(1.0f, right - p.x), fh));
    const bool cut = p.x + w > right;
    ui::pop_font();
    if (ImGui::IsItemHovered()) {
        std::string tip = app.status_tip();
        if (cut) tip = tip.empty() ? status : status + "\n\n" + tip;
        if (!tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(em * 34);
            ImGui::TextUnformatted(tip.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
}

void menu_bar(App& app) {
    if (!ImGui::BeginMainMenuBar()) return;
    ImGui::TextColored(ui::col::vec(ui::col::bright), "Ballance TAS Studio");
    ImGui::Spacing();
    auto chord = [](const char* action) { return ImGui::GetKeyChordName(key_chord(action)); };
    if (ImGui::BeginMenu(tr("File", "文件"))) {
        if (ImGui::MenuItem(tr("New project", "新建工程"))) app.after_saving([&app] { app.new_project(); });
        if (ImGui::MenuItem(tr("New .tas…", "新建 .tas…"), chord("new_record"))) app.new_record_asked = true;
        ui::tip(tr("A new, empty record for a level, in this project.", "在当前工程里为某一关新建一个空白记录。"));
        if (ImGui::MenuItem(tr("Open…", "打开…"), chord("open")))
            app.after_saving([&app] { app.dialog_open(App::Files::project_or_tas, [&app](const std::string& p) { app.open(p); }); });
        if (ImGui::BeginMenu(tr("Open recent", "最近打开"), !app.recent.empty())) {
            for (const std::string& r : std::vector<std::string>(app.recent))
                if (ImGui::MenuItem(r.c_str())) app.after_saving([&app, r] { app.open(r); });
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Save", "保存"), chord("save"))) app.save();
        {
            const std::string label = std::string(tr("Reload project", "重新载入工程")) +
                                      (app.disk_changed() ? tr(" (changed on disk)", "（磁盘上已改动）") : "");
            if (ImGui::MenuItem(label.c_str(), chord("reload"), false, app.can_reload())) app.request_reload();
            ui::tip(tr("Opens the project again from its file, so changes made by another program (the CLI, an agent) "
                       "show without a restart. The workspace, the current record and the playhead stay. With unsaved "
                       "changes it asks first.",
                       "从文件重新打开工程，这样其他程序（命令行、agent）做的改动不用重启就能看到。工作区、当前记录和"
                       "播放头保持不变。有未保存的修改时会先询问。"));
        }
        if (ImGui::MenuItem(tr("Save as…", "另存为…")))
            app.dialog_save(App::Files::project, "project.btsproj", [&app](const std::string& p) { app.save(p); });
        if (ImGui::MenuItem(tr("Close project", "关闭工程"), nullptr, false, app.can_close()))
            app.after_saving([&app] {
                app.new_project();
                app.log_line(1, tr("project closed", "已关闭工程"));
            });
        ui::tip(tr("Closes the project (asking first to save unsaved changes) and leaves an empty, unsaved project, "
                   "as a start without a file does.",
                   "关闭当前工程（有未保存的修改时先询问是否保存），之后是一个空白的未保存工程，和不带文件启动时一样。"));
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Import .tas…", "导入 .tas…")))
            app.dialog_open_many(App::Files::tas, [&app](const std::vector<std::string>& p) { app.request_imports(p); });
        bts_record_info cur = app.current();
        if (ImGui::MenuItem(tr("Export .tas…", "导出 .tas…"), nullptr, false, cur.id != 0)) {
            bts_record_id id = cur.id;
            app.dialog_save(App::Files::tas, std::string(cur.name) + ".tas", [&app, id](const std::string& p) {
                if (app.check(bts_record_export_tas(app.project, id, p.c_str()), "export .tas"))
                    app.log_line(1, tr("exported ", "已导出 ") + p);
            });
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Quit", "退出"))) app.after_saving([&app] { app.quit = true; });
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Edit", "编辑"))) {
        int32_t undo_n = 0, redo_n = 0;
        const char *undo_label = "", *redo_label = "";
        bts_edit_history(app.project, &undo_n, &redo_n, &undo_label, &redo_label);
        std::string u = std::string(tr("Undo", "撤销")) + (*undo_label ? std::string(" ") + undo_label : "");
        std::string r = std::string(tr("Redo", "重做")) + (*redo_label ? std::string(" ") + redo_label : "");
        if (ImGui::MenuItem(u.c_str(), chord("undo"), false, undo_n > 0)) undo(app);
        if (ImGui::MenuItem(r.c_str(), chord("redo"), false, redo_n > 0)) redo(app);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Settings…", "设置…"))) open_settings(app);
        if (ImGui::MenuItem(tr("Setup wizard…", "设置向导…"))) app.wizard.open(app);
        if (ImGui::MenuItem(tr("Clear settings and restart…", "清除设置并重启…"))) app.clear_asked = true;
        ui::tip(tr("Deletes the settings and the window layout and starts the Studio again, as at its first start. "
                   "It asks first.",
                   "删除设置和窗口布局，然后重新启动本软件，和第一次启动时一样。会先询问。"));
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("View", "视图"))) {
        for (Window& w : windows())
            if (w.compare == (app.workspace == App::Workspace::compare)) ImGui::MenuItem(tr(w.en, w.zh), nullptr, &w.open);
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("Layout", "布局"))) {
            for (size_t i = 0; i < presets().size(); ++i) {
                const Preset& p = presets()[i];
                if (ImGui::MenuItem(tr(p.en, p.zh), nullptr, int(i) == preset())) apply_preset(int(i));
                ui::tip(tr(p.tip_en, p.tip_zh));
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("Reset layout", "重置布局"))) reset_layout();
            ui::tip(tr("Back to the chosen layout: its windows, in their places.", "回到所选布局：它的窗口和位置。"));
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("Language", "语言"))) {
            bool zh = app.chinese;
            if (ImGui::MenuItem("English", nullptr, !zh)) app.chinese = false;
            // "中文" needs the CJK font, which loads only once Chinese is chosen.
            if (ImGui::MenuItem(zh ? "中文" : "Chinese", nullptr, zh)) app.chinese = true;
            if (app.chinese != zh) {
                bts_settings_set("language", app.chinese ? "zh" : "en");
                bts_settings_save();
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Simulate", "模拟"))) {
        bool have = app.record != 0;
        if (ImGui::MenuItem(tr("Simulate record", "模拟当前记录"), chord("simulate"), false, have)) app.simulate(app.record);
        if (ImGui::MenuItem(tr("Simulate all records", "模拟全部记录"))) app.simulate_all();
        if (ImGui::MenuItem(tr("Cancel run", "取消模拟"), nullptr, false, have)) app.cancel(app.record);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Engines…", "引擎…"))) open_window(app, "engines");
        if (ImGui::MenuItem(tr("Restart engines", "重启引擎"))) app.restart_session();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Original game", "原版游戏"))) {
        // The Game View's source; what is missing (no game copy, the mod, ...) the Game View says once it tries.
        if (ImGui::MenuItem(tr("Play in the original game", "在原版游戏中播放"), nullptr, app.original_game()))
            play_original(app);
        if (ImGui::MenuItem(tr("Show the headless render", "显示无头渲染"), nullptr, !app.original_game()))
            app.set_original_game(false);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Help", "帮助"))) {
        if (ImGui::MenuItem(tr("Setup wizard…", "设置向导…"))) app.wizard.open(app);
        if (ImGui::MenuItem(tr("Settings…", "设置…"))) open_settings(app);
        if (ImGui::MenuItem(tr("Welcome and layouts…", "欢迎与布局…"))) open_guide(app);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("About", "关于"))) g_about = true;
#ifndef NDEBUG
        ImGui::Separator();
        ImGui::MenuItem("ImGui demo", nullptr, &g_imgui_demo);
        ImGui::MenuItem("ImPlot demo", nullptr, &g_implot_demo);
#endif
        ImGui::EndMenu();
    }
    // The project file, right-aligned.
    std::string path = bts_project_path(app.project);
    size_t slash = path.find_last_of("/\\");
    std::string label = path.empty() ? tr("unsaved project", "未保存的工程") : path.substr(slash + 1);
    if (bts_project_dirty(app.project)) label += " *";
    float w = ImGui::CalcTextSize(label.c_str()).x, em = ImGui::GetFontSize();
    float x = ImGui::GetWindowWidth() - w - ImGui::GetStyle().WindowPadding.x * 2;
    if (g_status_in_menu) run_status(app, ImGui::GetCursorPosX() + em * 1.4f, x - em * 1.7f);
    ImGui::SameLine(x);
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", label.c_str());
    ImGui::EndMainMenuBar();
}

void label(const char* text);

// The anchors of the Compare workspace's axis: the kinds used, and each anchor found in every record with its frames,
// on or off. Anchors marked by hand can be removed.
void anchors_popup(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    const align::Options o = app.compare_options();
    static const struct {
        align::Kind kind;
        const char* en;
        const char* zh;
    } kinds[] = {{align::kStart, "SR start", "开始计时"},  {align::kSector, "Checkpoints", "盘点"},
                 {align::kBall, "Ball changes", "变球"},   {align::kPoint, "Score balls", "分球"},
                 {align::kFinish, "Finish", "通关"}};
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Use as anchors", "作为锚点的事件"));
    for (const auto& k : kinds) {
        bool on = (o.kinds & (1u << k.kind)) != 0;
        if (ImGui::Checkbox(tr(k.en, k.zh), &on)) app.set_compare_kind(k.kind, on);
    }
    ImGui::Separator();
    const align::Layout& L = axis.layout;
    if (L.anchors.empty()) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("No event is in every record yet.", "还没有每条记录都有的事件。"));
    } else if (ImGui::BeginTable("##anchor_list", int(axis.records.size()) + 2,
                                 ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                 ImVec2(0, ImGui::GetFontSize() * 18))) {
        ImGui::TableSetupColumn(tr("Use", "使用"));
        ImGui::TableSetupColumn(tr("Anchor", "锚点"));
        for (const TraceRef& t : axis.records) ImGui::TableSetupColumn(app.trace_name(t).c_str());
        ImGui::TableHeadersRow();
        for (const align::Anchor& a : L.anchors) {
            ImGui::PushID(a.key.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const bool kind_on = (o.kinds & (1u << a.kind)) != 0;
            if (a.kind == align::kManual) {
                if (ImGui::SmallButton(tr("Remove", "移除"))) app.remove_compare_manual(size_t(std::atoi(a.key.c_str() + 7)));
            } else {
                bool on = !o.off.count(a.key);
                ImGui::BeginDisabled(!kind_on);
                if (ImGui::Checkbox("##on", &on)) app.set_compare_anchor_off(a.key, !on);
                ImGui::EndDisabled();
            }
            ImGui::TableNextColumn();
            std::string what = compare_anchor_name(a);
            if (a.state == align::Anchor::out_of_order) what += tr("  (out of order: not used)", "（顺序不一致：未使用）");
            ImGui::TextColored(ui::col::vec(a.state == align::Anchor::used ? ui::col::text : ui::col::dim), "%s", what.c_str());
            for (int64_t f : a.frame) {
                ImGui::TableNextColumn();
                ui::push_mono();
                ImGui::TextUnformatted(ui::frames(f).c_str());
                ui::pop_font();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ui::note(tr("To add an anchor: in the timelines, right click the frame of each record where it is at the same "
                "place and choose “Mark frame … for an anchor”.",
                "添加锚点：在时间轴上分别右键单击每条记录到达同一位置的那一帧，选择“标记第 … 帧作为锚点”。"));
}

void label(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", text);
    ImGui::SameLine();
}

void toolbar(App& app) {
    float em = ImGui::GetFontSize();  // sizes in font sizes, so they follow the display scale
    ImVec2 pad(em * 0.7f, em * 0.43f);
    // The bar wraps: a group that does not fit the window's width starts a new row (a large interface scale, a
    // narrow window). A group's width and the number of rows are last frame's.
    static float widths[12];
    static int rows = 1;
    float h = ImGui::GetFrameHeight() * float(rows) + ImGui::GetStyle().ItemSpacing.y * float(rows - 1) + pad.y * 2;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::col::vec(ui::col::panel));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
    bool open = ImGui::BeginViewportSideBar("##toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, h, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) return ImGui::End();
    int group = 0, row = 1;
    const float edge = ImGui::GetWindowWidth() - pad.x;
    auto begin = [&](float gap) {  // the next group, `gap` after the one before (below 0: the usual spacing)
        if (group > 0) {
            ImGui::SameLine(0, gap);
            if (ImGui::GetCursorPosX() + widths[group] > edge) ImGui::NewLine(), ++row;
        }
        ImGui::BeginGroup();
    };
    auto end = [&] {
        ImGui::EndGroup();
        widths[group++] = ImGui::GetItemRectSize().x;
    };

    // Workspaces: Edit and Compare each show their own windows in their own layout. Original game is the Edit
    // workspace with the Game View showing the original game; it is lit while that is in view.
    const bool comparing = app.workspace == App::Workspace::compare;
    bool original = false;
    for (const Window& w : windows()) original |= std::strcmp(w.id, "game_view") == 0 && w.visible && app.original_game();
    begin(0);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.15f, 0));
    if (ui::toggle_button(tr("Edit", "编辑"), !comparing && !original, ui::Toggle::segment))
        show_workspace(app, App::Workspace::edit);
    ImGui::SameLine();
    if (ui::toggle_button(tr("Compare", "对比"), comparing, ui::Toggle::segment)) show_workspace(app, App::Workspace::compare);
    ui::tip(tr("Compare the reference with the compared records: one map with every route, the pictures, dashboards "
               "and timelines side by side, on one playhead.",
               "对比参考记录和对比记录：同一张地图上的所有路线，并排的画面、仪表盘和时间轴，共用一个播放头。"));
    ImGui::SameLine();
    if (ui::toggle_button(tr("Original game", "原版游戏"), original, ui::Toggle::segment)) play_original(app);
    ui::tip(tr("Play the record in the original game: the Game View shows your game copy's own pictures at the "
               "playhead (the game runs hidden and muted).",
               "在原版游戏中播放记录：游戏画面显示你的原版游戏目录在播放头处的画面（游戏隐藏并静音运行）。"));
    ImGui::PopStyleVar();
    end();

    // The Compare workspace: how the records share the axis, and its anchors.
    if (comparing) {
        begin(em);
        if (ImGui::Button(tr("Compared records…", "对比记录…"))) ImGui::OpenPopup("##compare_records");
        ui::tip(tr("Choose the reference and the records compared with it.", "选择参考记录和与它对比的记录。"));
        if (ImGui::BeginPopup("##compare_records")) {
            win::compare_records_popup(app);
            ImGui::EndPopup();
        }
        ImGui::SameLine(0, em);
        label(tr("Align", "对齐"));
        const align::Options o = app.compare_options();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.15f, 0));
        if (ui::toggle_button(tr("Same time", "同一时间"), !o.position, ui::Toggle::segment)) app.set_compare_position(false);
        ui::tip(tr("Every record at the same game time since its start (with equal frame rates: the same frame number).",
                   "所有记录都处在从开始算起的同一游戏时间（帧率相同时就是同一帧号）。"));
        ImGui::SameLine();
        if (ui::toggle_button(tr("Same place", "同一位置"), o.position, ui::Toggle::segment)) app.set_compare_position(true);
        ui::tip(tr("The records meet at anchors (checkpoints, ball changes, the finish, ...): one that is there sooner waits "
                   "for the others, so its wait is the time it was ahead. The axis is game time: every record runs at the "
                   "same speed whatever its frame rate; nothing is stretched.",
                   "各条记录在锚点处会合（盘点、变球、通关……）：先到的记录在锚点等待其他记录，等待的长度就是它领先的时间。"
                   "时间轴按游戏时间计：无论帧率多少，所有记录走得一样快，不做任何拉伸。"));
        ImGui::PopStyleVar();
        ImGui::SameLine();
        ImGui::BeginDisabled(!o.position);
        if (ImGui::Button(tr("Anchors…", "锚点…"))) ImGui::OpenPopup("##anchors");
        ImGui::EndDisabled();
        if (ImGui::BeginPopup("##anchors")) {
            anchors_popup(app);
            ImGui::EndPopup();
        }
        end();
    }

    // Record
    begin(em);
    bts_record_info cur = app.current();
    const std::string cur_label = cur.id ? std::string(cur.name) + " · " + app.level_text(cur.id) : std::string();
    label(tr("Record", "记录"));
    ImGui::SetNextItemWidth(em * 12);
    if (ImGui::BeginCombo("##record", cur.id ? cur_label.c_str() : tr("(none)", "（无）"))) {
        for (int32_t i = 0; i < bts_project_record_count(app.project); ++i) {
            bts_record_info r = app.info(bts_project_record_at(app.project, i));
            const std::string item = std::string(r.name) + " · " + app.level_text(r.id);
            ImGui::PushID(r.id);
            if (ImGui::Selectable(item.c_str(), r.id == app.record)) app.select_record(r.id);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    // The record runs with non-default accuracy quirks: a badge that opens the Accuracy window.
    if (cur.id && win::accuracy_changed(app, cur.id)) {
        ImGui::SameLine();
        if (win::accuracy_badge(app, cur.id)) open_window(app, "accuracy");
    }
    end();

    // Backend (a project setting; the session restarts on a change)
    begin(-1);
    std::string backend = app.project_setting("backend");
    label(tr("Backend", "后端"));
    ImGui::SetNextItemWidth(em * 8.5f);
    if (ImGui::BeginCombo("##backend", backend == "phys2002" ? "2002 DLL (x86)" : "x87-soft")) {
        if (ImGui::Selectable("x87-soft", backend != "phys2002")) app.set_project_setting("backend", "x87soft");
#if defined(_WIN32)
        if (ImGui::Selectable("2002 DLL (x86)", backend == "phys2002")) app.set_project_setting("backend", "phys2002");
#else
        ImGui::Selectable(tr("2002 DLL (Windows only)", "2002 DLL（仅 Windows）"), false, ImGuiSelectableFlags_Disabled);
#endif
        ImGui::EndCombo();
    }
    end();

    // Rate of new frames
    begin(-1);
    double rate = std::atof(app.project_setting("default_rate").c_str());
    if (rate <= 0) rate = 264;
    label(tr("New frames", "新帧"));
    ImGui::SetNextItemWidth(em * 11.5f);
    if (ImGui::BeginCombo("##rate", ui::rate_label(rate).c_str())) {
        for (int fps : ui::kRates)
            if (ImGui::Selectable(ui::rate_label(fps).c_str(), rate == fps))
                app.set_project_setting("default_rate", std::to_string(fps));
        ImGui::EndCombo();
    }
    end();

    begin(em);
    ui::transport(app, "##transport");
    end();

    begin(em * 0.7f);
    double speed = app.playback_speed();
    label(tr("Speed", "速度"));
    ImGui::SetNextItemWidth(em * 8.5f);
    if (ImGui::BeginCombo("##speed", ui::speed_label(speed).c_str())) {
        for (double s : kSpeeds)
            if (ImGui::Selectable(ui::speed_label(s).c_str(), speed == s)) app.set_playback_speed(s);
        ImGui::EndCombo();
    }
    end();

    begin(em * 0.85f);
    // Frame and game time at the playhead, in a slot as wide as the record's last frame needs, so what follows does
    // not move with the playhead.
    const bts_frame* frames = nullptr;
    int64_t n = 0;
    double game_ms = 0, total_ms = 0;
    if (cur.id && bts_record_frames(app.project, cur.id, &frames, &n) == BTS_OK)
        for (int64_t i = 0; i < n; ++i)
            if (total_ms += frames[i].delta_ms; i <= app.frame) game_ms = total_ms;
    auto frame_text = [&](int64_t f, double ms) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s %s / %s · %s", tr("Frame", "帧"), ui::frames(f).c_str(), ui::frames(n).c_str(),
                      ui::seconds(ms).c_str());
        return std::string(buf);
    };
    ImGui::AlignTextToFramePadding();
    ui::push_mono();
    const float slot = ImGui::CalcTextSize(frame_text(n, total_ms).c_str()).x;
    float text_end = ImGui::GetCursorPosX() + slot;
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", frame_text(app.frame, game_ms).c_str());
    // The slot's whole width is the group's, so the group does not change rows as it plays (inside a group SameLine
    // counts from the group's start).
    ImGui::SameLine(slot, 0);
    ImGui::Dummy(ImVec2(0, 0));
    ui::pop_font();
    end();
    rows = row;

    // Run status, right-aligned after the frame; when the toolbar leaves less than a whole status line (about 24 em),
    // the menu bar shows it instead (decided per record and width, so it does not move during a run).
    float right = ImGui::GetWindowWidth() - em * 0.85f, gap = em * 1.4f;
    g_status_in_menu = right - (text_end + gap) < em * 24;
    if (!g_status_in_menu) run_status(app, text_end + gap, right);
    ImGui::End();
}

// The backend the banner is about: the project's when it cannot run, else x87-soft when the Game View has no game
// folder through it (no --game-root, and game_root.x87soft missing or failing), else "" (all set up).
std::string setup_backend(App& app) {
    if (!app.run_setup().ready) return app.backend();
    bool view = app.options().game_root.empty() &&
                (app.setup().problems & (BTS_READY_NO_GAME_ROOT | BTS_READY_GAME_ROOT_BAD));
    return view ? "x87soft" : "";
}

// The row of Settings that fixes the setup's first problem.
std::string setup_row(App& app) {
    std::string b = setup_backend(app);
    if (b.empty()) return "game_root." + app.backend();
    const App::Setup& su = b == "x87soft" ? app.setup() : app.run_setup();
    return (su.problems & (BTS_READY_NO_ENGINE | BTS_READY_ENGINE_MISSING) ? "engine." : "game_root.") + b;
}

// Under the toolbar while the project's backend (or x87-soft, which the Game View needs) is not set up, or the engines
// could not start: what is wrong in one line (whole in a tooltip) and the ways to fix it.
void setup_banner(App& app) {
    const std::string b = setup_backend(app);
    if (b.empty() && app.session_error.empty()) return;
    const App::Setup& su = b == "x87soft" ? app.setup() : app.run_setup();
    // The problems in the UI's language; the core's message (paths, setting keys) whole in the tooltip.
    std::string msg;
    if (b == "x87soft") {
        // On a 2002 project that runs, x87-soft is still the Game View's.
        msg = app.backend() == "x87soft" ? tr("Not set up yet, so nothing can be simulated: ", "尚未设置完成，还不能模拟：")
                                         : tr("x87-soft is not set up, so the Game View has no picture: ",
                                              "x87-soft 尚未设置完成，所以游戏画面没有图像：");
        if (su.problems & BTS_READY_NO_ENGINE) msg += tr("no x87-soft engine; ", "没有 x87-soft 引擎；");
        if (su.problems & BTS_READY_ENGINE_MISSING) msg += tr("the x87-soft engine file is missing; ", "x87-soft 引擎文件不存在；");
        if (su.problems & BTS_READY_NO_GAME_ROOT) msg += tr("no Ballance game folder; ", "没有 Ballance 游戏目录；");
        if (su.problems & BTS_READY_GAME_ROOT_BAD) msg += tr("the Ballance game folder fails the check; ", "Ballance 游戏目录未通过检查；");
        msg += tr("open the setup wizard.", "请打开设置向导。");
    } else if (!b.empty()) {
        msg = tr("The 2002 DLL backend is not set up, so this project cannot be simulated: ",
                 "2002 DLL 后端尚未设置完成，这个工程还不能模拟：");
        if (su.problems & BTS_READY_NO_ENGINE) msg += tr("no 2002 engine; ", "没有 2002 引擎；");
        if (su.problems & BTS_READY_ENGINE_MISSING) msg += tr("the 2002 engine file is missing; ", "2002 引擎文件不存在；");
        if (su.problems & BTS_READY_NO_GAME_ROOT) msg += tr("no game folder for 2002; ", "没有 2002 的游戏目录；");
        if (su.problems & BTS_READY_GAME_ROOT_BAD)
            msg += tr("the 2002 game folder fails the check (physics_RT.dll must be the 2002 file); ",
                      "2002 游戏目录未通过检查（physics_RT.dll 必须是 2002 版文件）；");
        msg += tr("set it in Settings or switch the backend to x87-soft.", "请在设置中设置，或把后端切换为 x87-soft。");
    } else {
        msg = tr("The engines could not start: ", "引擎无法启动：") + app.session_error;
    }
    float em = ImGui::GetFontSize();
    ImVec2 pad(em * 0.7f, em * 0.35f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::col::vec(ui::col::error_bg));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
    bool open = ImGui::BeginViewportSideBar("##setup_banner", ImGui::GetMainViewport(), ImGuiDir_Up,
                                            ImGui::GetFrameHeight() + pad.y * 2, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) return ImGui::End();
    const ImGuiStyle& st = ImGui::GetStyle();
    float buttons = ImGui::CalcTextSize(tr("Setup wizard…", "设置向导…")).x + ImGui::CalcTextSize(tr("Settings…", "设置…")).x +
                    st.FramePadding.x * 4 + st.ItemSpacing.x;
    float right = ImGui::GetWindowWidth() - pad.x - buttons;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float x1 = p.x + std::max(em, right - ImGui::GetCursorPosX() - em), fh = ImGui::GetFrameHeight();
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::error));
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(p.x, p.y + st.FramePadding.y), ImVec2(x1, p.y + fh), x1,
                              msg.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(x1 - p.x, fh));
    std::string whole = !b.empty() ? su.message : app.session_error;
    ui::tip(whole.c_str());
    ImGui::SameLine(right);
    setup_buttons(app, setup_row(app));
    ImGui::End();
}

// A bar under the toolbar with a text and, right of it, buttons of this total width, which draw() makes. The text wraps in
// the width left of them, and the bar grows to hold every line.
void warning_bar(const char* id, const std::string& msg, float buttons, const std::function<void()>& draw) {
    float em = ImGui::GetFontSize();
    ImVec2 pad(em * 0.7f, em * 0.35f);
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float wrap = std::max(em * 8, vp->WorkSize.x - pad.x * 2 - buttons - em);
    const float fh = ImGui::GetFrameHeight();
    const float text_h = ImGui::CalcTextSize(msg.c_str(), nullptr, false, wrap).y;
    const float bar_h = std::max(fh, text_h + st.FramePadding.y * 2);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::col::vec(ui::col::warn_bg));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
    bool open = ImGui::BeginViewportSideBar(id, vp, ImGuiDir_Up, bar_h + pad.y * 2, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) return ImGui::End();
    float right = ImGui::GetWindowWidth() - pad.x - buttons;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(nullptr, 0.0f, ImVec2(p.x, p.y + st.FramePadding.y),
                                        ImGui::GetColorU32(ui::col::vec(ui::col::warn)), msg.c_str(), nullptr, wrap);
    ImGui::Dummy(ImVec2(wrap, bar_h));
    ImGui::SameLine(right);
    draw();
    ImGui::End();
}

// Under the toolbar while a snapshot fault has not been dismissed: a run that continued from a snapshot did not
// equal its replay (or the state could not be put back), the replay's result is shown, and the record keeps no more
// snapshots. Nothing blocks or asks; Dismiss takes the newest away, and the next (older) one shows.
void snapshot_banner(App& app) {
    if (app.snapshot_faults.empty()) return;
    const App::SnapshotFault& f = app.snapshot_faults.back();
    char head[200];
    if (f.lost)
        std::snprintf(head, sizeof head, tr("%s: a snapshot could not be put back exactly (frame %s). ",
                                            "%s：快照无法准确恢复（第 %s 帧）。"),
                      f.name.c_str(), ui::frames(f.frame).c_str());
    else
        std::snprintf(head, sizeof head, tr("%s: a run that continued from a snapshot did not equal its replay from frame 0 "
                                            "(first difference at frame %s). ",
                                            "%s：从快照继续的模拟与从第 0 帧的重放结果不一致（第 %s 帧起不同）。"),
                      f.name.c_str(), ui::frames(f.frame).c_str());
    std::string msg = std::string(head) +
                      tr("The replay's result is the one shown. Snapshots are off for this record until the engines "
                         "restart (Restart engines, a change of the backend, opening a project, or the next start of "
                         "the program).",
                         "现在显示的是重放的结果。在引擎重启之前（重启引擎、更改后端、打开工程，或下次启动程序），"
                         "这个记录不再使用快照。");
    const size_t more = app.snapshot_faults.size() - 1;
    if (more) msg += std::string(tr(" (and ", "（另有 ")) + std::to_string(more) + tr(" earlier)", " 条更早的）");
    const ImGuiStyle& st = ImGui::GetStyle();
    const char* show = tr("Show frame", "跳到该帧");
    const char* dismiss = tr("Dismiss", "关闭提示");
    const bool current = f.record == app.record;
    float buttons = ImGui::CalcTextSize(dismiss).x + st.FramePadding.x * 2 +
                    (current ? ImGui::CalcTextSize(show).x + st.FramePadding.x * 2 + st.ItemSpacing.x : 0);
    warning_bar("##snapshot_banner", msg, buttons, [&] {
        if (current && ImGui::Button(show)) app.seek(f.frame);
        if (current) ImGui::SameLine();
        if (ImGui::Button(dismiss)) app.snapshot_faults.pop_back();
    });
}

// Under the toolbar after a project with the removed score ball switch off was opened, until dismissed.
void score_ball_banner(App& app) {
    if (!app.score_ball_notice) return;
    const char* dismiss = tr("Dismiss", "关闭提示");
    warning_bar("##score_ball_banner",
                tr("The option \"Score ball x87 arithmetic\" no longer exists. This project had it off. The small score balls "
                   "now always move as in the original game, so playback may differ from before.",
                   "“分数小球 x87 运算”选项已经取消，而这个工程之前关闭了它。现在加分小球始终按原版游戏的方式运动，"
                   "所以回放结果可能与以前不同。"),
                ImGui::CalcTextSize(dismiss).x + ImGui::GetStyle().FramePadding.x * 2,
                [&] { if (ImGui::Button(dismiss)) app.score_ball_notice = false; });
}

void shortcuts(App& app) {
    bool typing = ImGui::GetIO().WantTextInput;
    // While the Timeline paints keys (set by it last frame), the arrow keys and Space are game keys, not shortcuts.
    const bool painting = app.paint_takes_keys;
    app.paint_takes_keys = false;
    // Settings waits for the key of a binding: the key pressed now is that binding, not a command.
    if (app.capturing_key) {
        app.capturing_key = false;
        return;
    }
    auto hit = [&](const char* action, bool repeat = false) {
        ImGuiKeyChord c = key_chord(action);
        if (!c || (typing && !(c & (ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiMod_Super)))) return false;
        if (painting && is_paint_key(c)) return false;
        return ImGui::Shortcut(c, ImGuiInputFlags_RouteGlobal | (repeat ? ImGuiInputFlags_Repeat : 0));
    };
    if (hit("open"))
        app.after_saving([&app] { app.dialog_open(App::Files::project_or_tas, [&app](const std::string& p) { app.open(p); }); });
    if (hit("save")) app.save();
    if (hit("new_record")) app.new_record_asked = true;
    if (hit("reload")) app.request_reload();
    // While a text field is being edited, Ctrl+Z / Ctrl+Y are the field's own undo.
    if (!typing && hit("undo", true)) undo(app);
    if (!typing && hit("redo", true)) redo(app);
    if (hit("play") || hit("play_alt")) app.toggle_play();
    if (hit("prev", true)) app.step(-1);
    if (hit("next", true)) app.step(1);
    if (hit("start")) app.seek(0);
    if (hit("end")) app.seek(app.current().frames - 1);
    if (hit("simulate") && app.record) app.simulate(app.record);
}

// ---------------------------------------------------------------------------------------------------------------------
// Dialogs

// File → New .tas…: a level (or a custom map in a level's place), a name, the frame rate and the length; an empty
// record (no keys) of that many frames.
struct NewRecord {
    int level = 1;
    bool custom = false;
    std::string map;
    char name[128] = {};
    bool named = false;   // the name was typed: it no longer follows the level
    int rate = 0;         // fps; 0: the project's rate for new frames when the dialog opens
    float seconds = 10;
} g_new;

void new_record_dialog(App& app, ImVec2 centre) {
    if (app.new_record_asked && !ImGui::IsPopupOpen("###new_record")) {
        ImGui::OpenPopup("###new_record");
        g_new.rate = std::atoi(app.project_setting("default_rate").c_str());
        if (std::find(std::begin(ui::kRates), std::end(ui::kRates), g_new.rate) == std::end(ui::kRates)) g_new.rate = 264;
        g_new.named = false;
    }
    app.new_record_asked = false;
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const std::string title = std::string(tr("New .tas", "新建 .tas")) + "###new_record";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const float em = ImGui::GetFontSize();
    auto file_name = [](const std::string& p) {
        const size_t cut = p.find_last_of("/\\");
        std::string n = p.substr(cut == std::string::npos ? 0 : cut + 1);
        const size_t dot = n.find_last_of('.');
        return dot == std::string::npos ? n : n.substr(0, dot);
    };
    ImGui::PushTextWrapPos(em * 26);
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s",
                       tr("An empty record: every frame without keys, at one frame rate. Edit it on the Timeline. When the "
                          "project is saved it is written as a .tas beside the project; File → Export .tas… writes it "
                          "anywhere.",
                          "一个空白记录：所有帧都没有按键，使用同一个帧率。在时间轴上编辑它。保存工程时，它会作为 .tas 写在工程"
                          "旁边；“文件 → 导出 .tas…”可以把它写到任意位置。"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    const float label_w = em * 6;
    auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", text);
        ImGui::SameLine(label_w);
    };
    // The level: an original one, or a custom map in a level's place.
    label(tr("Level", "关卡"));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.15f, 0));
    if (ui::toggle_button(tr("Original level", "原版关卡"), !g_new.custom, ui::Toggle::segment)) g_new.custom = false;
    ImGui::SameLine();
    if (ui::toggle_button(tr("Custom map", "自制图"), g_new.custom, ui::Toggle::segment)) g_new.custom = true;
    ImGui::PopStyleVar();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + label_w);
    ImGui::BeginGroup();
    if (!g_new.custom) {
        // the thirteen levels as buttons, seven to a row
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.25f, em * 0.25f));
        for (int l = 1; l <= 13; ++l) {
            if ((l - 1) % 7) ImGui::SameLine();
            char b[8];
            std::snprintf(b, sizeof b, "%d", l);
            ImGui::PushID(l);
            if (ui::toggle_button(b, g_new.level == l, ui::Toggle::chip)) g_new.level = l;
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
    } else {
        const std::string shown = g_new.map.empty() ? tr("Choose the map…", "选择自制图…") : file_name(g_new.map);
        ImGui::SetNextItemWidth(em * 12);
        if (ImGui::BeginCombo("##new_map", shown.c_str())) {
            std::vector<std::pair<std::string, int32_t>> known;  // the project's maps, with the level place they use
            for (int32_t k = 0; k < bts_project_record_count(app.project); ++k) {
                const bts_record_info ri = app.info(bts_project_record_at(app.project, k));
                if (ri.map_path && *ri.map_path &&
                    std::none_of(known.begin(), known.end(), [&](const auto& m) { return m.first == ri.map_path; }))
                    known.push_back({ri.map_path, ri.level});
            }
            for (const auto& [path, slot] : known) {
                if (ImGui::Selectable((file_name(path) + "##" + path).c_str(), path == g_new.map)) g_new.map = path, g_new.level = slot;
                ui::tip(path.c_str());
            }
            if (!known.empty()) ImGui::Separator();
            if (ImGui::Selectable(tr("Choose a file…", "选择文件…")))
                app.dialog_open(App::Files::map, [](const std::string& path) { g_new.map = path; });
            ImGui::EndCombo();
        }
        if (!g_new.map.empty()) ui::tip(g_new.map.c_str());
        ImGui::SetNextItemWidth(em * 12);
        ImGui::SliderInt("##new_slot", &g_new.level, 1, 13, tr("level %d's slot", "第 %d 关位置"));
        ui::tip(tr("The level whose place the map takes: it decides the start ball, the sky, the music and the level "
                   "bonus (100 x the level).",
                   "自制图占用哪一关的位置：它决定开局的球、天空、音乐和关卡奖励分（100 × 关卡号）。"));
    }
    ImGui::EndGroup();

    // The name follows the level (or the map) until one is typed.
    if (!g_new.named) {
        const std::string auto_name = g_new.custom && !g_new.map.empty() ? file_name(g_new.map)
                                                                         : "level" + std::string(g_new.level < 10 ? "0" : "") +
                                                                               std::to_string(g_new.level);
        std::snprintf(g_new.name, sizeof g_new.name, "%s", auto_name.c_str());
    }
    label(tr("Name", "名称"));
    ImGui::SetNextItemWidth(em * 12);
    if (ImGui::InputText("##new_name", g_new.name, sizeof g_new.name)) g_new.named = true;

    label(tr("Frame rate", "帧率"));
    ImGui::SetNextItemWidth(em * 12);
    if (ImGui::BeginCombo("##new_rate", ui::rate_label(g_new.rate).c_str())) {
        for (int fps : ui::kRates)
            if (ImGui::Selectable(ui::rate_label(fps).c_str(), g_new.rate == fps)) g_new.rate = fps;
        ImGui::EndCombo();
    }

    label(tr("Length", "长度"));
    ImGui::SetNextItemWidth(em * 7);
    ImGui::InputFloat("##new_seconds", &g_new.seconds, 1.0f, 10.0f, "%.1f s");
    g_new.seconds = std::clamp(g_new.seconds, 0.1f, 3600.0f);
    const int64_t frames = std::max<int64_t>(1, int64_t(std::llround(double(g_new.seconds) * g_new.rate)));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), tr("= %s frames", "= %s 帧"), ui::frames(frames).c_str());
    ui::tip(tr("Frames can be added or removed later on the Timeline.", "之后可以在时间轴上增加或删除帧。"));

    ImGui::Spacing();
    const bool ready = !g_new.custom || !g_new.map.empty();
    ImGui::BeginDisabled(!ready);
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    if (ImGui::Button(tr("Create", "创建"), button_size()) || (ready && enter && !ImGui::IsAnyItemActive())) {
        if (app.create_record(g_new.name, g_new.level, frames, double(g_new.rate), g_new.custom ? g_new.map : std::string()) &&
            app.workspace == App::Workspace::edit)
            open_window(app, "timeline");
        ui::close_modal();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel", "取消"), button_size()) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ui::close_modal();
    ImGui::EndPopup();
}

void dialogs(App& app) {
    ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    new_record_dialog(app, centre);
    if (!app.imports.empty() && !ImGui::IsPopupOpen("###import")) ImGui::OpenPopup("###import");
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const bool many = app.imports.size() > 1;
    std::string title = std::string(many ? tr("Import records", "导入记录") : tr("Import record", "导入记录")) + "###import";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ui::note(many ? tr("Which level is each record for: an original level, or a custom map?",
                           "每个记录分别是哪一关的？原版关卡，还是自制图？")
                      : tr("Which level is this record for: an original level, or a custom map?",
                           "这个记录是哪一关的？原版关卡，还是自制图？"));
        const float em = ImGui::GetFontSize();
        auto file_name = [](const std::string& p) {
            const size_t cut = p.find_last_of("/\\");
            return p.substr(cut == std::string::npos ? 0 : cut + 1);
        };
        if (ImGui::BeginTable("##imports", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            for (size_t i = 0; i < app.imports.size(); ++i) {
                App::Import& im = app.imports[i];
                ImGui::PushID(int(i));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(file_name(im.path).c_str());
                ui::tip(im.path.c_str());
                ImGui::TableNextColumn();
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.15f, 0));
                if (ui::toggle_button(tr("Original level", "原版关卡"), !im.custom, ui::Toggle::segment)) im.custom = false;
                ImGui::SameLine();
                if (ui::toggle_button(tr("Custom map", "自制图"), im.custom, ui::Toggle::segment)) im.custom = true;
                ImGui::PopStyleVar();
                ImGui::TableNextColumn();
                if (!im.custom) {
                    ImGui::SetNextItemWidth(em * 8.5f);
                    ImGui::SliderInt("##level", &im.level, 1, 13, tr("Level %d", "第 %d 关"));
                } else {
                    // the map file: one the project's records already run (with the level place they use), one
                    // chosen in another row, or a file chosen now (the first chosen goes to the other custom rows
                    // still without one); then the slot it loads into
                    const std::string shown = im.map.empty() ? tr("Choose the map…", "选择自制图…") : file_name(im.map);
                    ImGui::SetNextItemWidth(em * 11);
                    if (ImGui::BeginCombo("##map", shown.c_str())) {
                        std::vector<std::pair<std::string, int32_t>> known;  // map, the level place it is used in
                        for (int32_t k = 0; k < bts_project_record_count(app.project); ++k) {
                            const bts_record_info ri = app.info(bts_project_record_at(app.project, k));
                            if (ri.map_path && *ri.map_path &&
                                std::none_of(known.begin(), known.end(), [&](const auto& m) { return m.first == ri.map_path; }))
                                known.push_back({ri.map_path, ri.level});
                        }
                        for (const App::Import& other : app.imports)
                            if (other.custom && !other.map.empty() &&
                                std::none_of(known.begin(), known.end(), [&](const auto& m) { return m.first == other.map; }))
                                known.push_back({other.map, 0});
                        if (!known.empty()) {
                            ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Maps of this project", "工程里已有的自制图"));
                            for (const auto& [path, slot] : known) {
                                if (ImGui::Selectable((file_name(path) + "##" + path).c_str(), path == im.map)) {
                                    im.map = path;
                                    if (slot > 0) im.level = slot;   // the place its records use
                                }
                                ui::tip(path.c_str());
                            }
                            ImGui::Separator();
                        }
                        if (ImGui::Selectable(tr("Choose a file…", "选择文件…")))
                            app.dialog_open(App::Files::map, [&app, i](const std::string& path) {
                                if (i >= app.imports.size()) return;
                                app.imports[i].map = path;
                                for (App::Import& other : app.imports)
                                    if (other.custom && other.map.empty()) other.map = path;
                            });
                        ImGui::EndCombo();
                    }
                    if (!im.map.empty()) ui::tip(im.map.c_str());
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(em * 9.5f);
                    ImGui::SliderInt("##slot", &im.level, 1, 13, tr("level %d's slot", "第 %d 关位置"));
                    ui::tip(tr("The level whose place the map takes: it decides the start ball, the sky, the music and "
                               "the level bonus (100 x the level).",
                               "自制图占用哪一关的位置：它决定开局的球、天空、音乐和关卡奖励分（100 × 关卡号）。"));
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        const bool any_custom = std::any_of(app.imports.begin(), app.imports.end(), [](const App::Import& i) { return i.custom; });
        if (std::any_of(app.imports.begin(), app.imports.end(), [](const App::Import& i) { return i.guessed && !i.custom; }))
            ui::note(tr("A level preset from the file or folder name may be wrong: check it.",
                        "按文件名或文件夹名预选的关卡可能不对，请确认。"));
        if (any_custom)
            ui::note(tr("A custom map is loaded into a level's place, level 1 unless you choose another. Choose the one the "
                        "record was played in: with BML+ that is its setting CustomMap.LevelNumber, and when that is 0 "
                        "BML+ picks one of levels 2 to 11 at random each time.",
                        "自制图要借用某一关的位置来加载，默认第 1 关。请选录制时用的那一关：在 BML+ 里就是设置项 "
                        "CustomMap.LevelNumber；这一项为 0 时，BML+ 每次会在第 2～11 关里随机挑一个。"));
        const bool ready = std::none_of(app.imports.begin(), app.imports.end(),
                                        [](const App::Import& i) { return i.custom && i.map.empty(); });
        ImGui::BeginDisabled(!ready);
        if (ImGui::Button(many ? tr("Import all", "全部导入") : tr("Import", "导入"), button_size())) {
            const std::vector<App::Import> list = std::move(app.imports);
            app.imports.clear();
            app.import_all(list);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        if (!ready) ui::tip(tr("Choose the map file of every custom map first.", "请先为每个自制图选择文件。"));
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"), button_size())) {
            app.imports.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (app.unsaved_then && !ImGui::IsPopupOpen("###unsaved")) ImGui::OpenPopup("###unsaved");
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Unsaved changes", "未保存的修改")) + "###unsaved";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("The project has unsaved changes. Save them first?", "工程有未保存的修改。先保存吗？"));
        ImGui::Spacing();
        auto then = app.unsaved_then;
        if (ImGui::Button(tr("Save", "保存"), button_size())) {
            app.unsaved_then = nullptr;
            if (*bts_project_path(app.project))
                (app.save() ? then() : void());
            else
                app.dialog_save(App::Files::project, "project.btsproj", [&app, then](const std::string& p) {
                    if (app.save(p)) then();
                });
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Don't save", "不保存"), button_size())) {
            app.unsaved_then = nullptr;
            then();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"), button_size())) {
            app.unsaved_then = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // While a project opens (the old session closing, the new one starting, on a thread): a note that holds input
    // back, so nothing edits the project meanwhile; the UI keeps drawing.
    if (app.opening() && !ImGui::IsPopupOpen("###opening")) ImGui::OpenPopup("###opening");
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Opening the project", "正在打开工程")) + "###opening";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        static const char* const spin[] = {"|", "/", "-", "\\"};
        ImGui::Text("%s  %s", spin[(ImGui::GetFrameCount() / 8) % 4],
                    tr("Opening the project: the previous engines stop…", "正在打开工程：停止之前的引擎…"));
        if (!app.opening()) ui::close_modal();
        ImGui::EndPopup();
    }

    // Reload with unsaved changes: the file on disk over the workspace, or the workspace saved over the file.
    if (app.reload_asked && !ImGui::IsPopupOpen("###reload")) ImGui::OpenPopup("###reload");
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Reload project", "重新载入工程")) + "###reload";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("The project has unsaved changes. Which one do you keep?", "工程有未保存的修改。保留哪一边？"));
        if (app.disk_changed())
            ImGui::TextColored(ui::col::vec(ui::col::warn), "%s",
                               tr("The file on disk has changed too since it was opened or saved here.",
                                  "磁盘上的文件在这里打开或保存之后也被改动过。"));
        ImGui::Spacing();
        const ImVec2 wide(ImGui::GetFontSize() * 16, 0);
        if (ImGui::Button(tr("Use the file on disk", "用磁盘上的文件"), wide)) {
            app.reload_asked = false;
            app.reload();
            ImGui::CloseCurrentPopup();
        }
        ui::tip(tr("Opens the file again: the unsaved changes here are dropped (and the undo history with them).",
                   "重新打开文件：这里未保存的修改会丢掉（撤销记录也一起清空）。"));
        ImGui::SameLine();
        if (ImGui::Button(tr("Save the workspace to disk", "把工作区保存到磁盘"), wide)) {
            app.reload_asked = false;
            app.save();
            ImGui::CloseCurrentPopup();
        }
        ui::tip(tr("Saves the project as it is here over the file: changes another program made to the file are lost.",
                   "把这里的工程保存到文件，覆盖磁盘上的版本：其他程序对文件做的改动会丢失。"));
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"), button_size())) {
            app.reload_asked = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // The settings file of an older version (at start, before the setup wizard): migrate it, or clear and restart.
    if (app.settings_older && !ImGui::IsPopupOpen("###settings_older")) ImGui::OpenPopup("###settings_older");
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Settings from an older version", "旧版本的设置")) + "###settings_older";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        std::string made = app.settings_older_version.empty()
                               ? std::string(tr("TAS Studio 1.9.1 or earlier", "TAS Studio 1.9.1 或更早的版本"))
                               : std::string("TAS Studio ") + app.settings_older_version;
        ImGui::Text(tr("The settings were made by %s; this is TAS Studio %s.", "这些设置是 %s 生成的；当前是 TAS Studio %s。"),
                    made.c_str(), BTS_VERSION);
        ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", bts_settings_path());
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34);
        ImGui::TextUnformatted(tr("Migrate keeps all your settings. Clear and restart deletes your settings and window "
                                  "layout, then reopens TAS Studio with the setup wizard. Both options keep your "
                                  "projects and logs.",
                                  "迁移会保留所有设置。清除并重启会删除设置和窗口布局，然后重启 TAS Studio，打开设置向导。"
                                  "两种选择都不会影响工程和日志。"));
        if (!app.old_snapshot_size.empty()) {
            ImGui::Spacing();
            char label[160];
            std::snprintf(label, sizeof label, tr("Also delete the old snapshot files (%s)", "同时删除旧快照文件（%s）"),
                          app.old_snapshot_size.c_str());
            ImGui::Checkbox(label, &app.clear_old_snapshots);
            ui::tip(tr("Uncheck to keep the files with either option; Settings can delete them later.",
                       "取消勾选后，两种选择都会保留这些文件；以后可以在设置中删除。"));
            ui::note(tr("This version keeps snapshots in memory and does not use these files.",
                        "这个版本的快照保存在内存中，不再使用这些文件。"));
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        const ImVec2 wide(ImGui::GetFontSize() * 10, 0);
        std::function<void()> then;
        const bool migrate = ImGui::Button(tr("Migrate", "迁移设置"), wide);
        ImGui::SameLine();
        const bool clear = ImGui::Button(tr("Clear and restart", "清除并重启"), wide);
        if (migrate || clear) {
            if (!app.old_snapshot_size.empty() && app.clear_old_snapshots) app.delete_old_snapshots();
            app.settings_older = false;
            if (migrate) {
                if (app.check(bts_settings_migrate(), "migrate settings"))
                    app.log_line(1, std::string(tr("settings migrated to version ", "设置已迁移到版本 ")) + BTS_VERSION);
                then = std::move(app.settings_then);
            } else {
                app.restart_clear = true;
                app.quit = true;
            }
            app.settings_then = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        if (then) then();
    }

    // Clear the settings and restart (Edit menu, Settings): asked first, then the unsaved project, then the exit.
    if (app.clear_asked && !ImGui::IsPopupOpen("###clear_settings")) ImGui::OpenPopup("###clear_settings");
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Clear settings and restart", "清除设置并重启")) + "###clear_settings";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34);
        ImGui::TextUnformatted(tr("Delete the settings and the window layout and restart the Studio? The game folders, "
                                  "engines, language, interface scale, key bindings and snapshot settings go back to "
                                  "their defaults, and the setup wizard opens after the restart. Projects and logs "
                                  "stay.",
                                  "删除设置和窗口布局并重新启动本软件吗？游戏目录、引擎、语言、界面缩放、快捷键和快照设置都会恢复默认，"
                                  "重启后会打开设置向导。工程和日志不受影响。"));
        ImGui::PopTextWrapPos();
        ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", *bts_settings_path() ? bts_settings_path() : bts_config_dir());
        ImGui::Spacing();
        const ImVec2 wide(ImGui::GetFontSize() * 10, 0);
        if (ImGui::Button(tr("Clear and restart", "清除并重启"), wide)) {
            app.clear_asked = false;
            app.after_saving([&app] {
                app.restart_clear = true;
                app.quit = true;
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"), button_size())) {
            app.clear_asked = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (g_about) ImGui::OpenPopup("###about"), g_about = false;
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("About", "关于")) + "###about";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ui::col::vec(ui::col::bright), "Ballance TAS Studio %s", BTS_VERSION);
        ImGui::Text("libbtstudio API %u · Dear ImGui %s · ImPlot %s", bts_api_version(), IMGUI_VERSION, IMPLOT_VERSION);
        ui::note(tr("An editor, simulator and analysis tool for Ballance TAS records.",
                    "Ballance TAS 记录的编辑、模拟与分析工具。"));
        if (ImGui::Button("OK", button_size())) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------

std::vector<Window>& windows() {
    static std::vector<Window> list = {
        {"game_view", "Game View", "游戏画面", win::game_view, kPicture, true},
        {"map", "Map", "地图", win::map, kPicture, true},
        {"force", "Force analysis", "受力分析", win::force_analysis, kPicture, true},
        {"force2", "Force analysis 2", "受力分析 2", win::force_analysis2, kPicture, false},
        {"force3", "Force analysis 3", "受力分析 3", win::force_analysis3, kPicture, false},
        {"force4", "Force analysis 4", "受力分析 4", win::force_analysis4, kPicture, false},
        {"dashboard", "Dashboard", "仪表盘", win::dashboard, 0, true},
        {"timeline", "Timeline", "时间轴", win::timeline, ImGuiWindowFlags_NoScrollWithMouse, true},
        {"frame_inspector", "Frame Inspector", "帧检查器", win::frame_inspector, 0, true},
        {"records", "Records", "记录", win::records, 0, true},
        {"log", "Log", "日志", win::log, 0, true},
        {"engines", "Engines", "引擎", win::engines, 0, false},
        {"scripts", "Script debugger", "脚本调试器", win::scripts, 0, false},
        {"settings", "Settings", "设置", win::settings, 0, false},
        {"accuracy", "Accuracy", "精确度", win::accuracy, 0, false},
        // the Compare workspace
        {"cmp_views", "Game View", "游戏画面", win::compare_views, kPicture, true, true},
        {"cmp_map", "Map", "地图", win::compare_map, kPicture, true, true},
        {"cmp_force", "Force analysis", "受力分析", win::compare_force_analysis, kPicture, true, true},
        {"compare", "Curves", "对比曲线", win::compare, 0, true, true},
        {"cmp_dashboard", "Dashboard", "仪表盘", win::compare_dashboard, 0, true, true},
        {"cmp_timeline", "Timeline", "时间轴", win::compare_timeline, ImGuiWindowFlags_NoScrollWithMouse, true, true},
        {"cmp_records", "Records", "记录", win::records, 0, true, true},
        {"cmp_log", "Log", "日志", win::log, 0, true, true},
    };
    return list;
}

// Windows to dock on their next Begin (open_window_beside, a pinned window): id -> dock node.
static std::vector<std::pair<std::string, ImGuiID>> g_dock_next;

void dock_next(const char* id, ImGuiID node) { g_dock_next.emplace_back(id, node); }

void open_window_beside(App& app, const char* id, ImGuiID dock) {
    if (dock) g_dock_next.emplace_back(id, dock);
    open_window(app, id);
}

bool window_open(const char* id) {
    for (const Window& w : windows())
        if (std::strcmp(w.id, id) == 0) return w.open;
    return false;
}

void open_window(App& app, const char* id) {
    if (std::strcmp(id, "wizard") == 0) return app.wizard.open(app);
    for (Window& w : windows())
        if (std::strcmp(w.id, id) == 0) {
            w.open = w.asked = true;
            app.workspace = w.compare ? App::Workspace::compare : App::Workspace::edit;
        }
    app.focus.push_back(id);
}

void show_workspace(App& app, App::Workspace ws) {
    if (app.workspace == ws) return;
    win::timeline_end_paint(app);
    app.playing = false;
    app.workspace = ws;
    // The Compare playhead starts where the current record is.
    if (ws == App::Workspace::compare) {
        const App::CompareAxis& a = app.compare_axis();
        if (const int k = a.index_of(app.record); k >= 0) app.compare_seek(a.layout.pos_of(size_t(k), app.frame));
    }
}

void open_settings(App& app, const std::string& row) {
    app.settings_row = row;
    app.settings_row_shown = 0;
    open_window(app, "settings");
}

void setup_buttons(App& app, const std::string& row) {
    ImGui::PushID(row.c_str());
    if (ImGui::Button(tr("Setup wizard…", "设置向导…"))) app.wizard.open(app);
    ImGui::SameLine();
    if (ImGui::Button(tr("Settings…", "设置…"))) open_settings(app, row);
    ImGui::PopID();
}

const std::vector<KeyAction>& key_actions() {
    static const std::vector<KeyAction> list = {
        {"open", "Open", "打开", "Ctrl+O"},
        {"new_record", "New .tas", "新建 .tas", "Ctrl+N"},
        {"save", "Save", "保存", "Ctrl+S"},
        {"reload", "Reload project", "重新载入工程", "Ctrl+R"},
        {"undo", "Undo", "撤销", "Ctrl+Z"},
        {"redo", "Redo", "重做", "Ctrl+Y"},
        {"play", "Play / pause", "播放 / 暂停", "Space"},
        {"play_alt", "Play / pause (second key)", "播放 / 暂停（第二个键）", "K"},
        {"prev", "Previous frame", "上一帧", "Comma"},
        {"next", "Next frame", "下一帧", "Period"},
        {"start", "To start", "到开头", "Home"},
        {"end", "To end", "到结尾", "End"},
        {"simulate", "Simulate record", "模拟当前记录", "F5"},
    };
    return list;
}

bool parse_chord(const std::string& text, ImGuiKeyChord* out) {
    ImGuiKeyChord chord = 0;
    bool key = false;
    size_t start = 0;
    while (start <= text.size()) {
        size_t plus = text.find('+', start);
        std::string part = text.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        start = plus == std::string::npos ? text.size() + 1 : plus + 1;
        auto is = [&](const char* name) {
            if (part.size() != std::strlen(name)) return false;
            for (size_t i = 0; i < part.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(part[i])) != std::tolower(static_cast<unsigned char>(name[i])))
                    return false;
            return true;
        };
        if (is("Ctrl")) chord |= ImGuiMod_Ctrl;
        else if (is("Shift")) chord |= ImGuiMod_Shift;
        else if (is("Alt")) chord |= ImGuiMod_Alt;
        else if (is("Super") || is("Cmd")) chord |= ImGuiMod_Super;
        else {
            bool found = false;
            for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END && !found && !key; ++k)
                if (is(ImGui::GetKeyName(ImGuiKey(k)))) chord |= k, found = key = true;
            if (!found) return false;
        }
    }
    if (!key) return false;
    *out = chord;
    return true;
}

bool is_paint_key(ImGuiKeyChord chord) {
    if (chord & (ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiMod_Super)) return false;
    switch (chord & ~ImGuiMod_Mask_) {
    case ImGuiKey_UpArrow: case ImGuiKey_DownArrow: case ImGuiKey_LeftArrow: case ImGuiKey_RightArrow: case ImGuiKey_Space:
        return true;
    default:
        return false;
    }
}

ImGuiKeyChord key_chord(const char* action) {
    for (const KeyAction& a : key_actions()) {
        if (std::strcmp(a.id, action) != 0) continue;
        const char* v = nullptr;
        ImGuiKeyChord c = 0;
        if (bts_settings_get((std::string("key.") + action).c_str(), &v) == BTS_OK && v && parse_chord(v, &c)) return c;
        return parse_chord(a.chord, &c) ? c : 0;
    }
    return 0;
}

void install(App& app) {
    ImGuiSettingsHandler h;
    h.TypeName = "BTStudio";
    h.TypeHash = ImHashStr("BTStudio");
    h.ReadOpenFn = ini_open;
    h.ReadLineFn = ini_line;
    h.WriteAllFn = ini_write;
    h.UserData = &app;
    ImGui::AddSettingsHandler(&h);
}

void draw(App& app) {
    shortcuts(app);
    menu_bar(app);
    toolbar(app);
    setup_banner(app);
    snapshot_banner(app);
    score_ball_banner(app);
    edge_strips(app);
    dock_space(app);
    const bool compare = app.workspace == App::Workspace::compare;
    for (Window& w : windows()) {
        w.visible = false;
        if (!w.open || w.compare != compare || (w.hidden != edge_none && !slid_out(w))) continue;
        const std::string title = window_title(w);
        for (auto it = g_dock_next.begin(); it != g_dock_next.end(); ++it)
            if (it->first == w.id) {
                ImGui::SetNextWindowDockID(it->second, ImGuiCond_Always);
                g_dock_next.erase(it);
                break;
            }
        before_window(w);
        // Big picture: the picture fills its window to the edges.
        const bool bare = picture_mode(compare) && (w.draw == win::game_view || w.draw == win::compare_views);
        if (bare) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        w.visible = ImGui::Begin(title.c_str(), &w.open, window_flags(w));
        if (bare) ImGui::PopStyleVar();
        after_window(w);
        if (w.visible) w.draw(app);
        ImGui::End();
    }
    slide_out_end(app);
    edge_drop(app);
    for (const Window& w : windows())
        if ((w.draw == win::timeline || w.draw == win::compare_timeline) && !w.visible) win::timeline_end_paint(app);
    for (const Window& w : windows())
        if (w.draw == win::compare_views && !w.visible) win::compare_views_close();
    for (const Window& w : windows())
        if (w.draw == win::game_view) {
            app.game_view_open = w.open;  // a closed Game View has no game (App::poll closes it)
            app.game_view_shown = w.open && w.visible;
            if (!w.open) win::game_view_close();
            else if (!w.visible) win::game_view_hidden(app);
        }
    // After the windows, so that a window opened this frame exists. One a frame: only the last focus of a frame picks
    // the front tab of its dock node. Not while the wizard is up: a focus would take the keys from its modal.
    if (!app.focus.empty() && (app.focus.front() == "guide" || app.focus.front().empty())) {
        if (!app.focus.front().empty()) open_guide(app);
        app.focus.erase(app.focus.begin());
    } else if (!app.focus.empty() && !app.wizard.is_open()) {
        ImGui::SetWindowFocus(("###" + app.focus.front()).c_str());
        focus_taken(app.focus.front());
        app.focus.erase(app.focus.begin());
    }
    dialogs(app);
    app.wizard.draw(app);
    if (!app.wizard.is_open()) draw_guide(app);
#ifndef NDEBUG
    if (g_imgui_demo) ImGui::ShowDemoWindow(&g_imgui_demo);
    if (g_implot_demo) ImPlot::ShowDemoWindow(&g_implot_demo);
#endif
}

}  // namespace shell
