// The layout presets: each lays out both workspaces' dock spaces, says which windows are open and places the floating
// ones. The user picks one in View → Layout or in the welcome guide; "Reset layout" goes back to the chosen one.
#include "shell.hpp"

#include "ui.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

using ui::tr;

namespace shell {
namespace {

int g_preset = 0;                       // index into presets()
bool g_rebuild[2] = {false, false};     // per workspace (edit, compare): lay it out again when next shown

// Big picture: the picture fills the window; the other windows lie in panels along its left, right and bottom
// edges, as an IDE's tool windows: a bar of buttons on each edge shows one of its windows or folds the panel away.
// The panels' places are worked out every frame from the work area (panel_rect), so they follow the window's size;
// their windows have no title bar and cannot be moved.
enum Edge { edge_left, edge_right, edge_bottom, edge_count };
struct Side {
    Edge edge;
    std::vector<const char*> ids;  // the windows it holds, in the bar's order
    const char* first;             // shown at the start (nullptr: folded)
};
std::string g_shown[2][edge_count];  // per workspace and edge: the window shown ("": folded)

// The main window's size last frame (from the layout file at the start), and how much it grew or shrank this frame:
// the floating windows keep their places and sizes in parts of it.
ImVec2 g_view_size(0, 0), g_view_scale(1, 1);
// The tabs to bring to the front in their dock nodes once their tab bars exist, and the frames left to try.
std::vector<std::string> g_front;
int g_front_frames = 0;

void dock(const char* id, ImGuiID node) { ImGui::DockBuilderDockWindow((std::string("###") + id).c_str(), node); }

ImGuiID begin_build(ImGuiID dock_id, ImGuiViewport* vp) {
    ImGui::DockBuilderRemoveNode(dock_id);
    ImGui::DockBuilderAddNode(dock_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodePos(dock_id, vp->WorkPos);
    ImGui::DockBuilderSetNodeSize(dock_id, vp->WorkSize);
    return dock_id;
}

// ---- Standard: the picture, the map and the dashboard above; the timeline and the frame inspector below.

void standard_edit(ImGuiID d) {
    ImGuiID top, bottom, game, rest, dash, map, inspector, timeline;
    ImGui::DockBuilderSplitNode(d, ImGuiDir_Down, 0.36f, &bottom, &top);
    ImGui::DockBuilderSplitNode(top, ImGuiDir_Left, 0.55f, &game, &rest);
    ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, 0.42f, &dash, &map);
    ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Right, 0.23f, &inspector, &timeline);
    for (const char* id : {"game_view", "settings", "accuracy"}) dock(id, game);
    for (const char* id : {"map", "force"}) dock(id, map);
    dock("dashboard", dash);
    for (const char* id : {"timeline", "records", "log", "engines"}) dock(id, timeline);
    dock("frame_inspector", inspector);
}

void standard_compare(ImGuiID d) {
    ImGuiID top, bottom, views, rest, dash, map;
    ImGui::DockBuilderSplitNode(d, ImGuiDir_Down, 0.42f, &bottom, &top);
    ImGui::DockBuilderSplitNode(top, ImGuiDir_Left, 0.46f, &views, &rest);
    ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, 0.40f, &dash, &map);
    dock("cmp_views", views);
    for (const char* id : {"cmp_map", "compare", "cmp_force"}) dock(id, map);
    dock("cmp_dashboard", dash);
    for (const char* id : {"cmp_timeline", "cmp_records", "cmp_log"}) dock(id, bottom);
}

// ---- Big picture: the picture fills the window; the others float over it.

void picture_edit(ImGuiID d) { dock("game_view", d); }

void picture_compare(ImGuiID d) { dock("cmp_views", d); }

// ---- Compact: two columns, for a laptop's screen: the picture with the timeline under it, and one tab stack beside.

void compact_edit(ImGuiID d) {
    ImGuiID left, right, game, timeline, upper, lower;
    ImGui::DockBuilderSplitNode(d, ImGuiDir_Right, 0.30f, &right, &left);
    ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.40f, &timeline, &game);
    ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.50f, &lower, &upper);
    for (const char* id : {"game_view", "settings", "accuracy"}) dock(id, game);
    for (const char* id : {"timeline", "records", "log", "engines"}) dock(id, timeline);
    for (const char* id : {"dashboard", "map", "force"}) dock(id, upper);
    dock("frame_inspector", lower);
}

void compact_compare(ImGuiID d) {
    ImGuiID left, right, views, timeline;
    ImGui::DockBuilderSplitNode(d, ImGuiDir_Right, 0.32f, &right, &left);
    ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.45f, &timeline, &views);
    dock("cmp_views", views);
    for (const char* id : {"cmp_timeline", "cmp_records", "cmp_log"}) dock(id, timeline);
    for (const char* id : {"cmp_dashboard", "cmp_map", "compare", "cmp_force"}) dock(id, right);
}

// ---- Analysis: the map and the force analysis large, the picture and the dashboard in a column beside.

void analysis_edit(ImGuiID d) {
    ImGuiID top, bottom, side, rest, game, dash, map, force, inspector, timeline;
    ImGui::DockBuilderSplitNode(d, ImGuiDir_Down, 0.34f, &bottom, &top);
    ImGui::DockBuilderSplitNode(top, ImGuiDir_Left, 0.30f, &side, &rest);
    ImGui::DockBuilderSplitNode(side, ImGuiDir_Down, 0.48f, &dash, &game);
    ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, 0.50f, &force, &map);
    ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Right, 0.23f, &inspector, &timeline);
    for (const char* id : {"game_view", "settings", "accuracy"}) dock(id, game);
    dock("dashboard", dash);
    dock("map", map);
    dock("force", force);
    for (const char* id : {"timeline", "records", "log", "engines"}) dock(id, timeline);
    dock("frame_inspector", inspector);
}

void analysis_compare(ImGuiID d) {
    ImGuiID top, bottom, rest, dash, map, force, curves, timeline;
    ImGui::DockBuilderSplitNode(d, ImGuiDir_Down, 0.40f, &bottom, &top);
    ImGui::DockBuilderSplitNode(top, ImGuiDir_Right, 0.22f, &dash, &rest);
    ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, 0.50f, &force, &map);
    ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Right, 0.45f, &curves, &timeline);
    for (const char* id : {"cmp_map", "cmp_views"}) dock(id, map);
    dock("cmp_force", force);
    dock("cmp_dashboard", dash);
    dock("compare", curves);
    for (const char* id : {"cmp_timeline", "cmp_records", "cmp_log"}) dock(id, timeline);
}

// One preset's per-workspace part: the dock layout, the windows open (the workspace's others closed), the tabs
// brought to the front, and the floating windows' places.
struct Part {
    void (*build)(ImGuiID);
    std::vector<const char*> open;
    std::vector<const char*> front;
    std::vector<Side> sides;  // Big picture: the picture fills the window, these lie along its edges
};
struct PresetDef {
    Preset p;
    Part edit, compare;
};

const std::vector<PresetDef>& defs() {
    static const std::vector<PresetDef> list = {
        {{"standard", "Standard", "标准",
          "The picture, the map and the dashboard above; the timeline and the frame inspector below.",
          "上方是画面、地图和仪表盘；下方是时间轴和帧检查器。"},
         {standard_edit,
          {"game_view", "map", "force", "dashboard", "timeline", "frame_inspector", "records", "log"},
          {"game_view", "map", "timeline"},
          {}},
         {standard_compare,
          {"cmp_views", "cmp_map", "cmp_force", "compare", "cmp_dashboard", "cmp_timeline", "cmp_records", "cmp_log"},
          {"cmp_map", "cmp_timeline"},
          {}}},
        {{"picture", "Big picture", "大画面",
          "For watching: the game's picture fills the window at 4:3, as in the game, with the map and the dashboard "
          "in the room beside it. A bar on each edge shows another window there or folds its panel away (the timeline "
          "along the bottom, folded at first).",
          "用于观看：游戏画面按 4:3 铺满窗口，和游戏里一样，地图和仪表盘在两侧的空白处。每条边上有一排按钮，可以在那里"
          "显示其他窗口，或者把面板收起（底部的时间轴一开始是收起的）。"},
         {picture_edit,
          {"game_view", "map", "dashboard"},
          {"game_view"},
          {{edge_left, {"map", "force"}, "map"},
           {edge_right, {"dashboard", "frame_inspector"}, "dashboard"},
           {edge_bottom, {"timeline", "records", "log"}, nullptr}}},
         {picture_compare,
          {"cmp_views", "cmp_map", "cmp_dashboard"},
          {"cmp_views"},
          {{edge_left, {"cmp_map", "cmp_force"}, "cmp_map"},
           {edge_right, {"cmp_dashboard"}, "cmp_dashboard"},
           {edge_bottom, {"cmp_timeline", "compare", "cmp_records", "cmp_log"}, nullptr}}}},
        {{"compact", "Compact", "紧凑",
          "Two columns for a smaller screen: the picture with the timeline under it, and the other windows as tabs "
          "beside them.",
          "适合较小屏幕的两栏布局：画面和下面的时间轴，旁边是其他窗口的标签页。"},
         {compact_edit,
          {"game_view", "map", "force", "dashboard", "timeline", "frame_inspector", "records", "log"},
          {"game_view", "dashboard", "timeline"},
          {}},
         {compact_compare,
          {"cmp_views", "cmp_map", "cmp_force", "compare", "cmp_dashboard", "cmp_timeline", "cmp_records", "cmp_log"},
          {"cmp_views", "cmp_map", "cmp_timeline"},
          {}}},
        {{"analysis", "Analysis", "分析",
          "The map and the force analysis large side by side, with the picture and the dashboard in a column.",
          "地图和受力分析并排放大，画面和仪表盘在一侧排成一列。"},
         {analysis_edit,
          {"game_view", "map", "force", "dashboard", "timeline", "frame_inspector", "records", "log"},
          {"game_view", "map", "force", "timeline"},
          {}},
         {analysis_compare,
          {"cmp_views", "cmp_map", "cmp_force", "compare", "cmp_dashboard", "cmp_timeline", "cmp_records", "cmp_log"},
          {"cmp_map", "cmp_force", "cmp_timeline"},
          {}}},
    };
    return list;
}

bool listed(const std::vector<const char*>& ids, const char* id) {
    for (const char* i : ids)
        if (std::strcmp(i, id) == 0) return true;
    return false;
}

// Lays the shown workspace out with the chosen preset. reset: asked for (a preset chosen, Reset layout), so exactly the
// preset's windows are open; else the workspace's first layout, which keeps the windows asked for before it open.
void build(App& app, ImGuiID dock_id, ImGuiViewport* vp, bool compare, bool reset) {
    const PresetDef& def = defs()[size_t(g_preset)];
    const Part& part = compare ? def.compare : def.edit;
    begin_build(dock_id, vp);
    part.build(dock_id);
    ImGui::DockBuilderFinish(dock_id);
    for (Window& w : windows())
        if (w.compare == compare) {
            w.open = listed(part.open, w.id) || (w.asked && !reset);
            w.asked = false;
        }
    for (std::string& shown : g_shown[compare]) shown.clear();
    for (const Side& side : part.sides) g_shown[compare][side.edge] = side.first ? side.first : "";
    g_front.assign(part.front.begin(), part.front.end());
    g_front_frames = 10;
    (void)app;
}

// A focus picks a tab only while its window keeps the focus, and a tab bar selects a tab that joins it late, so the
// preset's front tabs are selected in their tab bars directly, every frame for the first few; a focus request (a
// --focus, a click on a menu) in a node ends its preset tab's turn (focus_taken).
void select_front_tabs() {
    if (g_front.empty()) return;
    for (const std::string& id : g_front)
        if (ImGuiWindow* w = ImGui::FindWindowByName(("###" + id).c_str()); w && w->DockNode && w->DockNode->TabBar) {
            w->DockNode->TabBar->NextSelectedTabId = w->DockNode->SelectedTabId = w->TabId;
            // A window that appears takes the focus, and a tab bar shows the focused window's tab: the last of a
            // workspace's windows to appear would win (its Log). Not while it is the one chosen.
            ImGuiWindow* nav = GImGui->NavWindow ? GImGui->NavWindow->RootWindow : nullptr;
            if (nav && nav != w && nav->DockNode == w->DockNode) ImGui::SetWindowFocus(nullptr);
        }
    if (--g_front_frames <= 0) g_front.clear();
}

}  // namespace

const std::vector<Preset>& presets() {
    static std::vector<Preset> list = [] {
        std::vector<Preset> out;
        for (const PresetDef& d : defs()) out.push_back(d.p);
        return out;
    }();
    return list;
}

int preset() { return g_preset; }

int preset_index(const std::string& id) {
    for (size_t i = 0; i < defs().size(); ++i)
        if (id == defs()[i].p.id) return int(i);
    return -1;
}

void apply_preset(int index) {
    if (index < 0 || index >= int(defs().size())) return;
    g_preset = index;
    reset_layout();
}

void choose_preset(int index) {
    if (index >= 0 && index < int(defs().size())) g_preset = index;
}

void reset_layout() { g_rebuild[0] = g_rebuild[1] = true; }

// Each workspace has a dock space of its own: its layout stays as the user left it while the other is shown.
void dock_space(App& app) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    g_view_scale = ImVec2(1, 1);
    if (g_view_size.x > 0 && g_view_size.y > 0 && (vp->Size.x != g_view_size.x || vp->Size.y != g_view_size.y))
        g_view_scale = ImVec2(vp->Size.x / g_view_size.x, vp->Size.y / g_view_size.y);
    g_view_size = vp->Size;
    const bool compare = app.workspace == App::Workspace::compare;
    ImGuiID dock_id = ImGui::GetID(compare ? "btstudio-dock-compare" : "btstudio-dock");
    if (g_rebuild[compare] || !ImGui::DockBuilderGetNode(dock_id)) {
        build(app, dock_id, vp, compare, g_rebuild[compare]);
        g_rebuild[compare] = false;
    }
    select_front_tabs();
    // (Big picture: the picture alone in the dock space, without a tab bar)
    ImGui::DockSpaceOverViewport(dock_id, vp, picture_mode(compare) ? ImGuiDockNodeFlags_AutoHideTabBar : ImGuiDockNodeFlags_None);
}

ImVec2 view_size() { return g_view_size; }
void set_view_size(ImVec2 size) { g_view_size = size; }

void focus_taken(const std::string& id) {
    ImGuiWindow* focused = ImGui::FindWindowByName(("###" + id).c_str());
    const ImGuiID node = focused ? focused->DockId : 0;
    // Its tab in front whatever happens to the focus next (a modal that closes clears it).
    if (focused && focused->DockNode && focused->DockNode->TabBar)
        focused->DockNode->TabBar->NextSelectedTabId = focused->DockNode->SelectedTabId = focused->TabId;
    std::erase_if(g_front, [&](const std::string& f) {
        if (f == id) return true;
        ImGuiWindow* w = ImGui::FindWindowByName(("###" + f).c_str());
        return node && w && w->DockId == node;
    });
}

// The shown workspace's part of the chosen preset.
static const Part& shown_part(bool compare) {
    const PresetDef& def = defs()[size_t(g_preset)];
    return compare ? def.compare : def.edit;
}

static const Side* side_of(const Window& w) {
    for (const Side& side : shown_part(w.compare).sides)
        for (const char* id : side.ids)
            if (std::strcmp(id, w.id) == 0) return &side;
    return nullptr;
}

// The panels' and their bars' rectangles in the work area. The picture takes the height at 4:3, centred; the side
// columns are as wide as that leaves (at least 16 em, at most 30 % of the width, over the picture's edge when the
// window is narrow), each under its bar; the left panel is about as tall as it is wide (the map), the right one takes
// the height. The bottom panel runs between the columns (or across when that leaves less than 30 em), 32 % of the
// height, its bar on top of it, or at the bottom while it is folded.
struct Geometry {
    ImRect panel[edge_count], bar[edge_count];
};
static Geometry geometry(bool bottom_open) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize(), m = em * 0.5f, bh = ImGui::GetFrameHeight() + em * 0.5f;
    const ImVec2 p = vp->WorkPos;
    const float W = vp->WorkSize.x, H = vp->WorkSize.y;
    const float side = (W - std::min(W, H * 4.0f / 3.0f)) * 0.5f;
    const float col = std::min(std::clamp(side - m * 2, em * 16, std::max(em * 16, W * 0.3f)), W - m * 2);
    const float top = p.y + m, bottom = p.y + H - m, under = top + bh + m * 0.5f;
    const float lx = p.x + m, rx = p.x + W - m - col;
    Geometry g;
    g.bar[edge_left] = ImRect(lx, top, lx + col, top + bh);
    g.panel[edge_left] = ImRect(lx, under, lx + col, under + std::max(em * 6, std::min(bottom - under, col * 1.2f)));
    g.bar[edge_right] = ImRect(rx, top, rx + col, top + bh);
    g.panel[edge_right] = ImRect(rx, under, rx + col, bottom);
    float bx0 = lx + col + m, bx1 = rx - m;
    if (bx1 - bx0 < em * 30) bx0 = lx, bx1 = rx - m;
    const float band = std::clamp(H * 0.32f, std::min(em * 13, H * 0.5f), H * 0.5f);
    g.panel[edge_bottom] = ImRect(bx0, bottom - band, bx1, bottom);
    const float by = bottom_open ? bottom - band - m * 0.5f - bh : bottom - bh;
    g.bar[edge_bottom] = ImRect(bx0, by, bx1, by + bh);
    return g;
}

bool picture_mode(bool compare) { return !shown_part(compare).sides.empty(); }

// Big picture: a window a side holds is open while it is the one its panel shows. A window opened another way (the
// View menu, a --focus) is shown in its panel instead of the one there; the one shown closed folds the panel.
void sync_sides(bool compare) {
    for (const Side& side : shown_part(compare).sides) {
        std::string& shown = g_shown[compare][side.edge];
        for (const char* id : side.ids)
            for (const Window& w : windows())
                if (w.id == std::string(id) && w.open && shown != id) shown = id;
        bool open = false;
        for (const Window& w : windows())
            if (w.id == shown) open = w.open;
        if (!open) shown.clear();
        for (Window& w : windows())
            for (const char* id : side.ids)
                if (w.id == std::string(id)) w.open = shown == id;
    }
}

// The bars: a button for each of a side's windows, lit when it is shown; a click shows it, or folds the panel when it
// is the one shown.
void draw_side_bars(App& app) {
    const bool compare = app.workspace == App::Workspace::compare;
    if (!picture_mode(compare)) return;
    const Geometry g = geometry(!g_shown[compare][edge_bottom].empty());
    const float em = ImGui::GetFontSize();
    for (const Side& side : shown_part(compare).sides) {
        const ImRect r = g.bar[side.edge];
        ImGui::SetNextWindowPos(r.Min);
        ImGui::SetNextWindowSize(ImVec2(0, r.GetHeight()));  // as wide as its buttons
        ImGui::SetNextWindowBgAlpha(0.82f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 0.25f, em * 0.25f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, em * 0.3f);
        const std::string name = std::string("##side_bar_") + (compare ? "c" : "e") + std::to_string(int(side.edge));
        ImGui::Begin(name.c_str(), nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::PopStyleVar(2);
        std::string& shown = g_shown[compare][side.edge];
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.2f, 0));
        for (const char* id : side.ids) {
            for (Window& w : windows()) {
                if (std::strcmp(w.id, id) != 0) continue;
                if (id != side.ids.front()) ImGui::SameLine();
                if (ui::toggle_button(tr(w.en, w.zh), shown == id, ui::Toggle::quiet)) {
                    shown = shown == id ? "" : id;
                    for (Window& o : windows())
                        for (const char* other : side.ids)
                            if (o.id == std::string(other)) o.open = shown == other;
                }
                ui::tip(shown == id ? tr("Fold the panel away.", "收起面板。") : tr("Show it here.", "在这里显示。"));
            }
        }
        ImGui::PopStyleVar();
        ImGui::End();
    }
}

// In a dock node (or going into one at its next Begin: a preset's layout, a saved layout).
static bool docked(const Window& w) {
    const ImGuiID id = ImHashStr(("###" + std::string(w.id)).c_str());
    if (ImGuiWindow* win = ImGui::FindWindowByID(id)) return win->DockId != 0;
    if (ImGuiWindowSettings* set = ImGui::FindWindowSettingsByID(id)) return set->DockId != 0;
    return false;
}

void before_window(Window& w) {
    const float em = ImGui::GetFontSize();
    w.overlay = false;
    if (const Side* side = side_of(w)) {
        // In its panel: placed every frame, no title bar, a background the picture shows through a little.
        const ImRect r = geometry(!g_shown[w.compare][edge_bottom].empty()).panel[side->edge];
        ImGui::SetNextWindowPos(r.Min, ImGuiCond_Always);  // also keeps it out of a dock node
        ImGui::SetNextWindowSize(r.GetSize(), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.82f);
        w.overlay = w.floating = true;
        return;
    }
    // When the main window changed size (this frame, or since the layout file was written), a floating window keeps
    // its place and size in parts of it, so the floating windows of a large window do not pile up in a small one.
    // Its place is taken before Begin, which would first push a window past the edge back in.
    if (g_view_scale.x != 1 || g_view_scale.y != 1) {
        const ImGuiID id = ImHashStr(("###" + std::string(w.id)).c_str());
        ImVec2 p, s;
        bool floating = false;
        if (ImGuiWindow* win = ImGui::FindWindowByID(id)) {
            floating = !win->DockIsActive && win->DockId == 0, p = win->Pos, s = win->SizeFull;
        } else if (ImGuiWindowSettings* set = ImGui::FindWindowSettingsByID(id)) {
            floating = set->DockId == 0, p = ImVec2(set->Pos.x, set->Pos.y), s = ImVec2(set->Size.x, set->Size.y);
        }
        if (floating && s.x > 0 && s.y > 0) {
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + (p.x - vp->Pos.x) * g_view_scale.x, vp->Pos.y + (p.y - vp->Pos.y) * g_view_scale.y));
            ImGui::SetNextWindowSize(ImVec2(std::max(em * 12, s.x * g_view_scale.x), std::max(em * 7, s.y * g_view_scale.y)));
            w.floating = true;
        }
    } else if (picture_mode(w.compare) && !docked(w)) {
        // Big picture: a window opened later (Records, Settings, ...) floats in the middle when it appears.
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.5f, vp->WorkSize.y * 0.6f), ImGuiCond_Appearing);
    }
    // A floating window: a floor on its size, so its content keeps a usable shape.
    if (w.floating) ImGui::SetNextWindowSizeConstraints(ImVec2(em * 12, em * 7), ImVec2(FLT_MAX, FLT_MAX));
}

ImGuiWindowFlags window_flags(const Window& w) {
    return w.flags | (w.overlay ? ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking
                                : 0);
}

void after_window(Window& w) {
    if (w.overlay) return;
    w.floating = !ImGui::IsWindowDocked();
    if (!w.floating) return;
    // Kept inside the main window: moved in, and made smaller only when it no longer fits.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 lo = vp->WorkPos, hi(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y);
    ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
    const ImVec2 s0 = s, p0 = p;

    s.x = std::min(s.x, hi.x - lo.x), s.y = std::min(s.y, hi.y - lo.y);
    p.x = std::clamp(p.x, lo.x, hi.x - s.x), p.y = std::clamp(p.y, lo.y, hi.y - s.y);
    if (s.x != s0.x || s.y != s0.y) ImGui::SetWindowSize(s);
    if (p.x != p0.x || p.y != p0.y) ImGui::SetWindowPos(p);
}

}  // namespace shell
