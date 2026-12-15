// The welcome guide: what the main windows are for, the layout presets as pictures to choose from, and a tour that
// points at the windows one by one. It opens by itself on the first start (no layout file yet), after the setup
// wizard; Help → Welcome and layouts… opens it again.
#include "shell.hpp"

#include "ui.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using ui::tr;

namespace shell {
namespace {

bool g_open = false;   // the welcome page
float g_body_h = 0;    // the welcome page's text and cards, as tall as they were last frame (0: not drawn yet)
int g_step = -1;       // the tour's step, -1: no tour
int g_shown = -1;      // the step whose window was last brought to the front

// A preset's picture: its Edit workspace's windows as boxes (x, y, w, h in parts of the picture), floating ones drawn
// over the others with a shadow.
struct Box {
    float x, y, w, h;
    const char* en;
    const char* zh;
    bool floating;
};
const std::vector<Box>& boxes(const char* preset) {
    static const std::vector<Box> standard = {{0, 0, .55f, .64f, "Game View", "画面", false},
                                              {.55f, 0, .26f, .64f, "Map", "地图", false},
                                              {.81f, 0, .19f, .64f, "Dash", "仪表", false},
                                              {0, .64f, .77f, .36f, "Timeline", "时间轴", false},
                                              {.77f, .64f, .23f, .36f, "Frame", "帧", false}};
    static const std::vector<Box> picture = {{.125f, 0, .75f, 1, "Game View", "画面", false},
                                             {.01f, .1f, .2f, .3f, "Map", "地图", true},
                                             {.79f, .1f, .2f, .88f, "Dash", "仪表", true},
                                             {.22f, .9f, .2f, .08f, "", "", true}};
    static const std::vector<Box> compact = {{0, 0, .70f, .60f, "Game View", "画面", false},
                                             {0, .60f, .70f, .40f, "Timeline", "时间轴", false},
                                             {.70f, 0, .30f, .5f, "Dash · Map", "仪表 · 地图", false},
                                             {.70f, .5f, .30f, .5f, "Frame", "帧", false}};
    static const std::vector<Box> analysis = {{0, 0, .30f, .34f, "Game", "画面", false},
                                              {0, .34f, .30f, .32f, "Dash", "仪表", false},
                                              {.30f, 0, .35f, .66f, "Map", "地图", false},
                                              {.65f, 0, .35f, .66f, "Forces", "受力", false},
                                              {0, .66f, .77f, .34f, "Timeline", "时间轴", false},
                                              {.77f, .66f, .23f, .34f, "Frame", "帧", false}};
    const std::string id = preset;
    return id == "picture" ? picture : id == "compact" ? compact : id == "analysis" ? analysis : standard;
}

// A preset as a card: its picture, its name and what it is for. True when clicked.
bool card(const Preset& p, bool chosen, float width) {
    const float em = ImGui::GetFontSize();
    ImGui::PushID(p.id);
    ImGui::BeginGroup();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float ph = width * 0.58f;  // the picture
    const bool clicked = ImGui::InvisibleButton("##card", ImVec2(width, ph));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + ph), ui::col::rgb(ui::col::well), 4.0f);
    const float pad = em * 0.3f, gap = std::max(1.0f, em * 0.12f);
    const ImVec2 o(at.x + pad, at.y + pad), s(width - pad * 2, ph - pad * 2);
    for (const Box& b : boxes(p.id)) {
        ImVec2 a(o.x + b.x * s.x + gap, o.y + b.y * s.y + gap), z(o.x + (b.x + b.w) * s.x - gap, o.y + (b.y + b.h) * s.y - gap);
        if (b.floating) dl->AddRectFilled(ImVec2(a.x + gap * 2, a.y + gap * 2), ImVec2(z.x + gap * 2, z.y + gap * 2), IM_COL32(0, 0, 0, 120), 2.0f);
        const bool game = b.en[0] == 'G';
        dl->AddRectFilled(a, z, ui::col::rgb(game ? ui::col::picture : ui::col::title), 2.0f);
        dl->AddRect(a, z, ui::col::rgb(b.floating ? ui::col::accent : ui::col::field_border, b.floating ? 200 : 255), 2.0f);
        const char* name = tr(b.en, b.zh);
        const float fs = em * 0.72f;
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, name);
        if (ts.x < z.x - a.x - gap * 2 && ts.y < z.y - a.y - gap)
            dl->AddText(ImGui::GetFont(), fs, ImVec2(a.x + gap * 2, a.y + gap), ui::col::rgb(ui::col::dim), name);
    }
    const uint32_t edge = chosen ? ui::col::accent : hovered ? ui::col::soft : ui::col::border;
    dl->AddRect(at, ImVec2(at.x + width, at.y + ph), ui::col::rgb(edge), 4.0f, chosen ? 2.0f : 1.0f);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    ImGui::TextColored(ui::col::vec(chosen ? ui::col::accent : ui::col::bright), "%s", tr(p.en, p.zh));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::dim));
    ImGui::TextWrapped("%s", tr(p.tip_en, p.tip_zh));
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::PopID();
    return clicked;
}

struct Line {
    const char* name_en;
    const char* name_zh;
    const char* en;
    const char* zh;
};
const Line kWindows[] = {
    {"Game View", "游戏画面", "the game's picture at the playhead; its camera menu looks from elsewhere",
     "播放头处的游戏画面；摄像机菜单可以换个角度看"},
    {"Timeline", "时间轴", "every frame's keys: drag to set or clear them, click to move the playhead",
     "每一帧的按键：拖动来设置或清除，点击移动播放头"},
    {"Frame Inspector", "帧检查器", "the playhead's frame: its keys, its time step and the ball's numbers",
     "播放头所在的帧：按键、帧间隔和球的各项数值"},
    {"Dashboard", "仪表盘", "speed, acceleration and the timers at a glance", "速度、加速度和计时，一眼看全"},
    {"Map", "地图", "the route from above, coloured by speed or another channel", "俯视的路线，按速度或其他数值着色"},
    {"Force analysis", "受力分析", "the forces on the ball, in 3D", "球受到的力，三维显示"},
    {"Records", "记录", "the project's records; import .tas files here", "工程里的记录；在这里导入 .tas 文件"},
};

void welcome(App& app) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    const float width = std::min(em * 50, vp->WorkSize.x - em * 2);
    ImGui::SetNextWindowSize(ImVec2(width, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(width, vp->WorkSize.y - em * 2));
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::IsPopupOpen("###guide")) ImGui::OpenPopup("###guide");
    const std::string title = std::string(tr("Welcome to Ballance TAS Studio", "欢迎使用 Ballance TAS Studio")) + "###guide";
    if (!ImGui::BeginPopupModal(title.c_str(), &g_open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        if (!g_open) ImGui::SetWindowFocus(nullptr);  // closed with its X: no tab brought forward by the focus
        return;
    }
    // The text and the cards scroll in a window too low for them; the buttons stay at the bottom.
    const ImGuiStyle& st = ImGui::GetStyle();
    const float footer = ImGui::GetFrameHeight() + st.ItemSpacing.y * 3 + 1;
    const float room = vp->WorkSize.y - em * 2 - ImGui::GetFrameHeight() - st.WindowPadding.y * 2 - footer;
    const float body = g_body_h > 0 ? std::min(g_body_h, room) : room;
    ImGui::BeginChild("##guide_body", ImVec2(0, std::max(body, em * 6)));

    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(tr("Open a .tas file or a project (File → Open, or drop it on the window). The playhead is "
                              "shared by every window: each shows the record at that frame.",
                              "打开一个 .tas 文件或工程（文件 → 打开，或者把文件拖到窗口上）。所有窗口共用一个播放头，"
                              "各自显示记录在那一帧的情况。"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    // The windows, two columns when there is room.
    const float name_w = em * 7.5f;
    if (ImGui::BeginTable("##windows", 2, ImGuiTableFlags_None)) {
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed, name_w);
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch);
        for (const Line& l : kWindows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", tr(l.name_en, l.name_zh));
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::dim));
            ImGui::TextWrapped("%s", tr(l.en, l.zh));
            ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s",
                       tr("Compare (in the toolbar) shows several records side by side on one playhead. The pin on a "
                          "window's tab (or dragging the window onto an edge) hides it on an edge of the window, where a "
                          "click on its tab slides it out.",
                          "工具栏里的“对比”可以把多条记录并排放在同一个播放头上比较。点击窗口标签上的图钉（或把窗口拖到"
                          "边缘），可以把它隐藏到窗口边缘，点击边缘的标签就会滑出。"));
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    ImGui::SeparatorText(tr("Choose a layout", "选择布局"));
    ImGui::TextColored(ui::col::vec(ui::col::faint), "%s",
                       tr("It changes at once; View → Layout changes it later.", "选择后立即生效；之后可以在 视图 → 布局 中更改。"));
    // Cards: as many to a row as fit at a useful size (four, two or one).
    const float avail = ImGui::GetContentRegionAvail().x, sp = ImGui::GetStyle().ItemSpacing.x;
    const int n = int(presets().size());
    int per_row = avail >= em * 9.5f * 4 + sp * 3 ? 4 : avail >= em * 9.5f * 2 + sp ? 2 : 1;
    const float cw = (avail - sp * float(per_row - 1)) / float(per_row);
    for (int i = 0; i < n; ++i) {
        if (i % per_row) ImGui::SameLine();
        if (card(presets()[size_t(i)], i == preset(), cw)) apply_preset(i);
    }
    g_body_h = ImGui::GetCursorPosY() + st.WindowPadding.y;
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::Separator();
    const float bw = em * 8;
    if (ImGui::Button(tr("Show me around", "带我看看"), ImVec2(bw, 0))) {
        g_open = false;
        g_step = 0;
        g_shown = -1;
        show_workspace(app, App::Workspace::edit);
    }
    ui::tip(tr("A short tour: each main window in turn, with what it is for.", "简短的导览：依次介绍每个主要窗口的用途。"));
    ImGui::SameLine((ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x) - bw);
    if (ImGui::Button(tr("Start", "开始使用"), ImVec2(bw, 0))) g_open = false;
    if (!g_open) ui::close_modal();
    ImGui::EndPopup();
}

// ---- The tour

struct Step {
    const char* window;  // the ImGui window's name ("###id" for a window of the shell's list)
    const char* open;    // the shell window to open and bring to the front first, or nullptr
    const char* en_title;
    const char* zh_title;
    const char* en;
    const char* zh;
};
const Step kSteps[] = {
    {"##toolbar", nullptr, "Toolbar", "工具栏",
     "Edit and Compare switch the workspace. Then the current record, the backend that simulates it, the frame rate of "
     "new frames, the playback buttons and speed, and the playhead's frame and game time.",
     "“编辑”和“对比”切换工作区。后面依次是当前记录、模拟它的后端、新帧的帧率、播放按钮和速度，以及播放头所在的帧和游戏时间。"},
    {"###game_view", "game_view", "Game View", "游戏画面",
     "The game's picture at the playhead, drawn by the headless engine. Its Camera menu turns the view (90° turns, orbit, "
     "free camera) without changing the run.",
     "播放头处的游戏画面，由无头引擎绘制。摄像机菜单可以换个角度看（90° 转向、环绕、自由摄像机），不影响模拟结果。"},
    {"###timeline", "timeline", "Timeline", "时间轴",
     "Every frame's keys as bars. Drag on a key's row to set or clear it, click the ruler to move the playhead, the "
     "wheel zooms. Every change is simulated again from the frame it touches.",
     "每一帧的按键显示为色条。在按键行上拖动来设置或清除，点击刻度尺移动播放头，滚轮缩放。每次修改都会从改动的那一帧重新模拟。"},
    {"###frame_inspector", "frame_inspector", "Frame Inspector", "帧检查器",
     "The playhead's frame: its time step, its keys (click to toggle) and the ball's state.",
     "播放头所在的帧：帧间隔、按键（点击切换）和球的状态。"},
    {"###dashboard", "dashboard", "Dashboard", "仪表盘",
     "Speed, acceleration, the SR and HS timers, the sector, the ball and more, as large numbers.",
     "用大字显示速度、加速度、SR 和 HS 计时、小节、球的种类等。"},
    {"###map", "map", "Map", "地图",
     "The route from above, coloured by speed (or another channel), with the level's checkpoints and items. Click to "
     "move the playhead there.",
     "俯视的路线，按速度（或其他数值）着色，并标出关卡的盘点和道具。点击可以把播放头移到那里。"},
    {"##MainMenuBar", nullptr, "Menus", "菜单",
     "View opens and closes windows and switches the layout; Help → Welcome and layouts… brings this guide back.",
     "“视图”菜单可以打开或关闭窗口、切换布局；“帮助 → 欢迎与布局…”可以再次打开这个向导。"},
};
constexpr int kStepCount = int(sizeof kSteps / sizeof kSteps[0]);

void tour(App& app) {
    const Step& st = kSteps[g_step];
    if (g_shown != g_step) {
        g_shown = g_step;
        if (st.open) open_window(app, st.open);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    // The window pointed at: its rectangle, or nothing (closed, or a tab behind another).
    ImRect hole(0, 0, 0, 0);
    if (ImGuiWindow* w = ImGui::FindWindowByName(st.window); w && w->WasActive && !w->Hidden)
        hole = ImRect(w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y));
    const bool have = hole.GetWidth() > 0;

    // The shade over everything but the window pointed at; it takes the clicks, so the tour stays in front.
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##tour_shade", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking);
    ImGui::PopStyleVar();
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 shade = IM_COL32(0, 0, 0, 150);
        const ImVec2 a = vp->Pos, z(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);
        if (have) {
            dl->AddRectFilled(a, ImVec2(z.x, hole.Min.y), shade);
            dl->AddRectFilled(ImVec2(a.x, hole.Max.y), z, shade);
            dl->AddRectFilled(ImVec2(a.x, hole.Min.y), ImVec2(hole.Min.x, hole.Max.y), shade);
            dl->AddRectFilled(ImVec2(hole.Max.x, hole.Min.y), ImVec2(z.x, hole.Max.y), shade);
            dl->AddRect(hole.Min, hole.Max, ui::col::rgb(ui::col::accent), 3.0f, 2.0f);
        } else {
            dl->AddRectFilled(a, z, shade);
        }
        ImGui::InvisibleButton("##shade", vp->Size);
    }
    ImGuiWindow* shade_window = ImGui::GetCurrentWindow();
    ImGui::End();

    // The callout: beside the window where there is room, else inside it at the bottom, else in the middle.
    const float cw = std::min(em * 24, vp->WorkSize.x - em * 2);
    static ImVec2 last(cw, em * 10);  // its size last frame (it sizes itself to its text)
    const float m = em * 0.8f;
    ImVec2 pos(vp->Pos.x + (vp->Size.x - cw) * 0.5f, vp->Pos.y + (vp->Size.y - last.y) * 0.5f);
    if (have) {
        const float vx0 = vp->WorkPos.x + m, vx1 = vp->WorkPos.x + vp->WorkSize.x - m;
        const float vy0 = vp->WorkPos.y + m, vy1 = vp->WorkPos.y + vp->WorkSize.y - m;
        const float cy = std::clamp(hole.Min.y + em, vy0, std::max(vy0, vy1 - last.y));
        const float cx = std::clamp(hole.Min.x + em, vx0, std::max(vx0, vx1 - cw));
        if (hole.Max.x + m + cw <= vx1) pos = ImVec2(hole.Max.x + m, cy);
        else if (hole.Min.x - m - cw >= vx0) pos = ImVec2(hole.Min.x - m - cw, cy);
        else if (hole.Max.y + m + last.y <= vy1) pos = ImVec2(cx, hole.Max.y + m);
        else if (hole.Min.y - m - last.y >= vy0) pos = ImVec2(cx, hole.Min.y - m - last.y);
        else pos = ImVec2(std::clamp(hole.Max.x - cw - em, vx0, std::max(vx0, vx1 - cw)),
                          std::clamp(hole.Max.y - last.y - em, vy0, std::max(vy0, vy1 - last.y)));
    }
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(cw, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::col::vec(ui::col::title));
    ImGui::PushStyleColor(ImGuiCol_Border, ui::col::vec(ui::col::accent));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 0.9f, em * 0.7f));
    ImGui::Begin("##tour_callout", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::TextColored(ui::col::vec(ui::col::accent), "%s", tr(st.en_title, st.zh_title));
    char count[32];
    std::snprintf(count, sizeof count, "%d / %d", g_step + 1, kStepCount);
    ImGui::SameLine((ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x) - ImGui::CalcTextSize(count).x);
    ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", count);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(tr(st.en, st.zh));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    const float bw = em * 5.5f;
    const bool last_step = g_step == kStepCount - 1;
    bool end = false;
    if (ImGui::Button(tr("Skip", "跳过"))) end = true;
    ImGui::SameLine((ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x) - bw * 2 - ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginDisabled(g_step == 0);
    if (ImGui::Button(tr("Back", "上一步"), ImVec2(bw, 0))) --g_step;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(last_step ? tr("Done", "完成") : tr("Next", "下一步"), ImVec2(bw, 0))) last_step ? void(end = true) : void(++g_step);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) end = true;
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && !last_step) ++g_step;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && g_step > 0) --g_step;
    last = ImGui::GetWindowSize();
    ImGuiWindow* callout = ImGui::GetCurrentWindow();
    ImGui::End();
    // Over every window, the callout over the shade.
    ImGui::BringWindowToDisplayFront(shade_window);
    ImGui::BringWindowToDisplayFront(callout);
    ImGui::SetWindowFocus("##tour_callout");
    if (end) {
        g_step = -1;
        ImGui::SetWindowFocus(nullptr);
    }
}

}  // namespace

void open_guide(App& app) {
    (void)app;
    g_open = true;
    g_step = -1;
}

bool guide_open() { return g_open || g_step >= 0; }

void draw_guide(App& app) {
    // Not over another modal (the "Opening the project" note, an import dialog): two root modals would take turns.
    if (g_open && !ImGui::IsPopupOpen("###guide") &&
        (app.opening() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)))
        return;
    if (g_open) welcome(app);
    else if (g_step >= 0) tour(app);
}

}  // namespace shell
