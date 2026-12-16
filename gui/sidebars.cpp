// Auto-hidden windows, as Visual Studio's tool windows: a window can be hidden on the left, right or bottom edge of the
// main window, where it leaves a tab; a click on the tab slides it out over the layout, a click elsewhere slides it
// back, and its pin docks it again. Any window, in any layout: a right click on a window's tab or title offers it.
#include "shell.hpp"

#include "ui.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

using ui::tr;

namespace shell {
namespace {

std::string g_out;          // the window slid out ("": none)
std::string g_dragged;      // a window being dragged (edge_drop), and the edge band under the mouse (edge_none: none)
int g_over = edge_none;
ImRect g_out_rect;          // its rectangle last frame
bool g_out_new = false;     // slid out this frame: it takes the focus once

ImGuiWindow* imgui_window(const Window& w) { return ImGui::FindWindowByName((std::string("###") + w.id).c_str()); }

const char* edge_name(int edge) {
    switch (edge) {
        case edge_left: return tr("left", "左侧");
        case edge_right: return tr("right", "右侧");
        default: return tr("bottom", "底部");
    }
}

// The edge nearest a docked window: the bottom when it is in the lower part of the dock space, else the side of its
// middle.
int nearest_edge(const Window& w) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGuiWindow* win = imgui_window(w);
    if (!win) return edge_bottom;
    const ImVec2 c(win->Pos.x + win->Size.x * 0.5f, win->Pos.y + win->Size.y * 0.5f);
    if (c.y > vp->WorkPos.y + vp->WorkSize.y * 0.62f) return edge_bottom;
    return c.x < vp->WorkPos.x + vp->WorkSize.x * 0.5f ? edge_left : edge_right;
}

// A tab of an edge: a button with its window's name, across the strip on the bottom edge and along it (turned a
// quarter clockwise) on the sides. True when clicked.
bool edge_tab(const Window& w, int edge, bool out) {
    const char* name = tr(w.en, w.zh);
    const float em = ImGui::GetFontSize(), pad = em * 0.6f;
    const ImVec2 ts = ImGui::CalcTextSize(name);
    const float thick = ImGui::GetFrameHeight();
    const ImVec2 size = edge == edge_bottom ? ImVec2(ts.x + pad * 2, thick) : ImVec2(thick, ts.x + pad * 2);
    ImGui::PushID(w.id);
    const bool clicked = ImGui::InvisibleButton("##edge_tab", size);
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    dl->AddRectFilled(a, b, ui::col::rgb(out ? ui::col::accent : hovered ? ui::col::field_hover : ui::col::field), em * 0.2f);
    const ImU32 fg = ui::col::rgb(out ? ui::col::on_accent : ui::col::soft);
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const int first = dl->VtxBuffer.Size;
    // (laid out across first, then turned: no clipping to the narrow strip while the letters are placed)
    if (edge != edge_bottom) dl->PushClipRect(ImVec2(-1e5f, -1e5f), ImVec2(1e5f, 1e5f));  // (past the screen, too)
    dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), fg, name);
    if (edge != edge_bottom) dl->PopClipRect();
    if (edge != edge_bottom)  // a quarter turn clockwise about the middle: (x, y) -> (-y, x)
        for (int i = first; i < dl->VtxBuffer.Size; ++i) {
            ImVec2& p = dl->VtxBuffer[i].pos;
            const ImVec2 d(p.x - c.x, p.y - c.y);
            p = ImVec2(c.x - d.y, c.y + d.x);
        }
    ui::tip(out ? tr("Slide it back.", "收回。") : tr("Slide it out.", "滑出。"));
    return clicked;
}

// A pushpin: upright (docked: a click hides it), or lying (hidden: a click docks it), as Visual Studio draws them.
void draw_pin(ImDrawList* dl, ImVec2 c, float s, bool lying, ImU32 col) {
    auto at = [&](float x, float y) { return lying ? ImVec2(c.x - y * s, c.y + x * s) : ImVec2(c.x + x * s, c.y + y * s); };
    dl->AddRectFilled(at(-0.22f, -0.5f), at(0.22f, 0.05f), col, 1.0f);                       // the head
    dl->AddLine(at(-0.42f, 0.05f), at(0.42f, 0.05f), col, std::max(1.0f, s * 0.12f));    // the collar
    dl->AddLine(at(0.0f, 0.05f), at(0.0f, 0.55f), col, std::max(1.0f, s * 0.1f));       // the needle
}

// A pin button drawn at r in a window that is not the one drawing (a tab bar or title bar of the dock host or the
// window's own frame); true when clicked. It reads the mouse itself: the tab under it has no item for it.
bool pin_button(ImDrawList* dl, ImRect r, bool lying, const char* tip) {
    // (the mouse over it, in the dock tree of the window drawing it, with nothing in front: a menu, a dragged window)
    ImGuiContext& g = *GImGui;
    ImGuiWindow* here = ImGui::GetCurrentWindow()->RootWindowDockTree;
    const bool hovered = ImGui::IsMouseHoveringRect(r.Min, r.Max, false) && g.HoveredWindow &&
                         g.HoveredWindow->RootWindowDockTree == here && !g.MovingWindow &&
                         !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    dl->PushClipRect(r.Min, r.Max, false);
    if (hovered) dl->AddRectFilled(r.Min, r.Max, ui::col::rgb(ui::col::field_hover), 3.0f);
    draw_pin(dl, r.GetCenter(), r.GetHeight() * 0.62f, lying, ui::col::rgb(hovered ? ui::col::bright : ui::col::dim));
    dl->PopClipRect();
    if (hovered) ImGui::SetTooltip("%s", tip);
    return hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
}

// The edge bands a dragged window can be dropped on to hide it there: along the left, right and bottom of the work
// area, 2.5 em deep, short of the corners' and the middles' dock targets ImGui draws.
ImRect edge_band(int edge) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize(), d = em * 2.5f;
    const ImVec2 a = vp->WorkPos, b(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y);
    switch (edge) {
        case edge_left: return ImRect(a.x, a.y + d, a.x + d, b.y - d);
        case edge_right: return ImRect(b.x - d, a.y + d, b.x, b.y - d);
        default: return ImRect(a.x + d, b.y - d, b.x - d, b.y);
    }
}

}  // namespace

bool docking_off(const Window& w) { return g_over != edge_none && g_dragged == w.id; }

std::string window_title(const Window& w) {
    // a docked tab is as wide as its label: spaces after the name leave the pin its room before the close button
    return std::string(tr(w.en, w.zh)) + (w.floating || w.hidden != edge_none ? "" : "      ") + "###" + w.id;
}

bool slid_out(const Window& w) { return w.hidden != edge_none && g_out == w.id; }

void slide_in() { g_out.clear(); }

void auto_hide(Window& w, int edge) {
    if (ImGuiWindow* win = imgui_window(w); win && win->DockId) w.dock_before = win->DockId;
    w.hidden = edge;
    if (g_out == w.id) g_out.clear();
}

void pin(Window& w, ImGuiID dockspace) {
    // Back into the node it left; that node is gone when it was its last window: then into the dock space (ImGui
    // takes its central or last focused node).
    ImGuiID target = w.dock_before && ImGui::DockContextFindNodeByID(GImGui, w.dock_before) ? w.dock_before : dockspace;
    w.hidden = edge_none;
    if (g_out == w.id) g_out.clear();
    dock_next(w.id, target);
}

void edge_strips(App& app) {
    const bool compare = app.workspace == App::Workspace::compare;
    const float em = ImGui::GetFontSize();
    static const ImGuiDir dirs[] = {ImGuiDir_Left, ImGuiDir_Right, ImGuiDir_Down};
    for (int edge = edge_left; edge <= edge_bottom; ++edge) {
        bool any = false;
        for (const Window& w : windows()) any = any || (w.open && w.compare == compare && w.hidden == edge);
        if (!any) continue;
        const float thick = ImGui::GetFrameHeight() + em * 0.4f;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 0.2f, em * 0.2f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.3f, em * 0.3f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::col::vec(ui::col::menu_bg));
        const std::string name = std::string("##edge_strip_") + std::to_string(edge);
        const bool open = ImGui::BeginViewportSideBar(name.c_str(), ImGui::GetMainViewport(), dirs[edge], thick,
                                                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                                          ImGuiWindowFlags_NoDocking);
        ImGui::PopStyleColor();
        if (open) {
            bool first = true;
            for (Window& w : windows()) {
                if (!w.open || w.compare != compare || w.hidden != edge) continue;
                if (!first && edge == edge_bottom) ImGui::SameLine();
                first = false;
                if (edge_tab(w, edge, g_out == w.id)) {
                    g_out = g_out == w.id ? "" : w.id;
                    g_out_new = !g_out.empty();
                }
            }
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
    }
}

void slide_out_place(Window& w) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize(), W = vp->WorkSize.x, H = vp->WorkSize.y;
    const ImVec2 p = vp->WorkPos;
    // its width (sides) or height (bottom): as last dragged, else a third of the room
    float size = w.hidden_size > 0 ? w.hidden_size
                 : w.hidden == edge_bottom ? std::max(em * 14, H * 0.36f)
                                           : std::max(em * 22, W * 0.28f);
    if (w.hidden == edge_bottom) {
        size = std::clamp(size, em * 8, H * 0.9f);
        ImGui::SetNextWindowPos(ImVec2(p.x, p.y + H - size));
        ImGui::SetNextWindowSize(ImVec2(W, size));
        ImGui::SetNextWindowSizeConstraints(ImVec2(W, em * 8), ImVec2(W, H * 0.9f));
    } else {
        size = std::clamp(size, em * 12, W * 0.9f);
        ImGui::SetNextWindowPos(ImVec2(w.hidden == edge_left ? p.x : p.x + W - size, p.y));
        ImGui::SetNextWindowSize(ImVec2(size, H));
        ImGui::SetNextWindowSizeConstraints(ImVec2(em * 12, H), ImVec2(W * 0.9f, H));
    }
    if (g_out_new) ImGui::SetNextWindowFocus(), g_out_new = false;
    w.floating = true;
}

void slide_out_header(Window& w) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    w.hidden_size = w.hidden == edge_bottom ? win->Size.y : win->Size.x;  // a drag of its inner edge is kept
    g_out_rect = win->Rect();
    // Over the layout, but under a dialog or a menu that is open (the unsaved-changes question, a toolbar menu): brought
    // to the front every frame, it would cover them, and a dialog's buttons could not be reached while the dialog keeps
    // the clicks from it.
    if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) ImGui::BringWindowToDisplayFront(win);
    const float em = ImGui::GetFontSize();
    // its name, then the lying pin (dock it) and Hide at the right
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", tr(w.en, w.zh));
    const char* hide_label = tr("Hide", "收回");
    const float h = ImGui::GetFrameHeight(), bw = h + ImGui::GetStyle().ItemSpacing.x + ui::button_width(hide_label);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + em, ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - bw));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##pin", ImVec2(h, h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered) dl->AddRectFilled(at, ImVec2(at.x + h, at.y + h), ui::col::rgb(ui::col::field_hover), 3.0f);
    draw_pin(dl, ImVec2(at.x + h * 0.5f, at.y + h * 0.5f), h * 0.55f, true, ui::col::rgb(hovered ? ui::col::bright : ui::col::soft));
    if (ImGui::IsItemClicked()) pin(w, dockspace_id(w.compare));
    ui::tip(tr("Dock it in the layout again, where it was (the pin).", "重新停靠到布局中原来的位置（图钉）。"));
    ImGui::SameLine();
    if (ImGui::SmallButton(hide_label)) g_out.clear();
    ui::tip(tr("Slide it back to its tab on the edge.", "收回到边缘的标签。"));
    ImGui::Separator();
}

void window_pin(Window& w) {
    // The last item after Begin is the window's tab (docked) or its title bar (floating): the pin goes at its right
    // end, before the close button (a docked tab's label has room for it: window_title pads it).
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const ImRect item(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (item.GetWidth() <= 0) return;
    const float em = ImGui::GetFontSize(), s = std::min(item.GetHeight(), em * 1.2f), close = em * 1.25f;
    const ImRect r(ImVec2(item.Max.x - close - s, item.GetCenter().y - s * 0.5f), ImVec2(item.Max.x - close, item.GetCenter().y + s * 0.5f));
    ImDrawList* dl = win->DockIsActive && win->DockNode && win->DockNode->HostWindow ? win->DockNode->HostWindow->DrawList : win->DrawList;
    if (pin_button(dl, r, false, tr("Auto hide: on the nearest edge of the window, as a tab (the pin).",
                                   "自动隐藏：收到窗口最近的边缘，成为一个标签（图钉）。")))
        auto_hide(w, nearest_edge(w));
}

void edge_drop(App& app) {
    // A window being dragged (a tab pulled out, or a floating window by its title) can be dropped on an edge band.
    ImGuiContext& g = *GImGui;
    ImGuiWindow* moving = g.MovingWindow ? g.MovingWindow->RootWindow : nullptr;
    std::string& dragged = g_dragged;
    int& over = g_over;
    if (moving && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        dragged.clear();
        for (const Window& w : windows())
            if (w.compare == (app.workspace == App::Workspace::compare) && std::strstr(moving->Name, (std::string("###") + w.id).c_str()))
                dragged = w.id;
        if (dragged.empty()) return;
        over = edge_none;
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const float em = ImGui::GetFontSize();
        for (int edge = edge_left; edge <= edge_bottom; ++edge) {
            const ImRect r = edge_band(edge);
            const bool in = r.Contains(ImGui::GetIO().MousePos);
            if (in) over = edge;
            dl->AddRectFilled(r.Min, r.Max, ui::col::rgb(ui::col::accent, in ? 140 : 45), em * 0.3f);
            dl->AddRect(r.Min, r.Max, ui::col::rgb(ui::col::accent, in ? 255 : 120), em * 0.3f, 1.5f);
            if (in) {
                const char* text = tr("Auto hide here", "自动隐藏到这里");
                const ImVec2 ts = ImGui::CalcTextSize(text), m = ImGui::GetIO().MousePos;
                const ImVec2 at(std::clamp(m.x - ts.x * 0.5f, 0.0f, ImGui::GetMainViewport()->Size.x - ts.x - em),
                                edge == edge_bottom ? r.Min.y - ts.y - em * 0.6f : m.y + em);
                dl->AddRectFilled(ImVec2(at.x - em * 0.4f, at.y - em * 0.2f), ImVec2(at.x + ts.x + em * 0.4f, at.y + ts.y + em * 0.2f),
                                  ui::col::rgb(ui::col::accent), em * 0.25f);
                dl->AddText(at, ui::col::rgb(ui::col::on_accent), text);
            }
        }
        return;
    }
    // let go on a band: hidden on that edge (ImGui left it floating there, no dock target being under the mouse)
    if (!dragged.empty() && over != edge_none)
        for (Window& w : windows())
            if (dragged == w.id) auto_hide(w, over);
    dragged.clear();
    over = edge_none;
}

void window_menu(Window& w) {
    // the last item after Begin is the window's tab (docked) or its title bar (floating)
    if (!ImGui::BeginPopupContextItem("##window_menu")) return;
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr(w.en, w.zh));
    ImGui::Separator();
    const int nearest = nearest_edge(w);
    char label[96];
    std::snprintf(label, sizeof label, tr("Auto hide (%s edge)", "自动隐藏（%s边缘）"), edge_name(nearest));
    if (ImGui::MenuItem(label)) auto_hide(w, nearest);
    ui::tip(tr("Hide it on an edge of the window, as a tab: a click on the tab slides it out over the layout.",
               "把它隐藏到窗口边缘，成为一个标签：点击标签就会滑出，叠在布局上面。"));
    if (ImGui::BeginMenu(tr("Auto hide on", "自动隐藏到"))) {
        for (int edge = edge_left; edge <= edge_bottom; ++edge)
            if (ImGui::MenuItem(edge_name(edge))) auto_hide(w, edge);
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Close", "关闭"))) w.open = false;
    ImGui::EndPopup();
}

void slide_out_end(App& app) {
    const bool compare = app.workspace == App::Workspace::compare;
    // a hidden window of the other workspace, or one closed, is not out
    bool shown = false;
    for (const Window& w : windows()) shown = shown || (g_out == w.id && w.open && w.compare == compare && w.hidden != edge_none);
    if (!shown) g_out.clear();
    if (g_out.empty()) return;
    // A click outside it (and its menus) slides it back; a click on an edge's tab is the tab's.
    ImGuiContext& g = *GImGui;
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    if (!clicked || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;
    ImGuiWindow* hovered = g.HoveredWindow ? g.HoveredWindow->RootWindow : nullptr;
    if (hovered && std::strncmp(hovered->Name, "##edge_strip_", 13) == 0) return;
    if (!g_out_rect.Contains(ImGui::GetIO().MousePos)) g_out.clear();
}

void hidden_prefs_read(const std::string& value) {
    // id:edge:size,...
    size_t start = 0;
    while (start < value.size()) {
        size_t comma = value.find(',', start);
        if (comma == std::string::npos) comma = value.size();
        const std::string item = value.substr(start, comma - start);
        start = comma + 1;
        char id[64] = {};
        int edge = edge_none;
        float size = 0;
        if (std::sscanf(item.c_str(), "%63[^:]:%d:%f", id, &edge, &size) < 2 || edge < edge_left || edge > edge_bottom) continue;
        for (Window& w : windows())
            if (std::strcmp(w.id, id) == 0) w.hidden = edge, w.hidden_size = size;
    }
}

std::string hidden_prefs_write() {
    std::string out;
    for (const Window& w : windows())
        if (w.hidden != edge_none) {
            char b[96];
            std::snprintf(b, sizeof b, "%s%s:%d:%.0f", out.empty() ? "" : ",", w.id, w.hidden, w.hidden_size);
            out += b;
        }
    return out;
}

}  // namespace shell
