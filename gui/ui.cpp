#include "ui.hpp"

#include <imgui_internal.h>

#include "app.hpp"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>

namespace ui {
namespace {

bool g_chinese = false;
bool g_cjk_loaded = false;
ImFont* g_ui = nullptr;
ImFont* g_mono = nullptr;

// Font files stay in memory for the atlas's lifetime (ImGui 1.92 reads glyphs on demand). A deque, so the pointers
// load_first hands out stay valid.
struct FontFile {
    void* data = nullptr;
    size_t size = 0;
};
std::deque<FontFile> g_files;

// The first existing file of a list of candidates. Paths are per platform; nothing is bundled (docs/gui.md).
const FontFile* load_first(std::initializer_list<const char*> names) {
    std::string dir;
#if defined(_WIN32)
    const char* windir = SDL_getenv("WINDIR");
    dir = std::string(windir ? windir : "C:/Windows") + "/Fonts/";
#endif
    for (const char* name : names) {
        std::string path = dir + name;
        if (!SDL_GetPathInfo(path.c_str(), nullptr)) continue;
        size_t size = 0;
        void* data = SDL_LoadFile(path.c_str(), &size);
        if (!data) continue;
        g_files.push_back({data, size});
        return &g_files.back();
    }
    return nullptr;
}

// A font's em as a part of its line height (the 'hhea' ascent minus descent, which ImGui sizes to the font size), read
// from the first face's 'head' and 'hhea' tables; 0 when they cannot be read.
float em_part(const FontFile* f) {
    const auto* d = static_cast<const unsigned char*>(f->data);
    const size_t n = f->size;
    auto u16 = [&](size_t at) { return at + 2 <= n ? unsigned(d[at] << 8 | d[at + 1]) : 0u; };
    auto u32 = [&](size_t at) { return at + 4 <= n ? (size_t(u16(at)) << 16) | u16(at + 2) : size_t(0); };
    size_t face = 0;
    if (n >= 16 && std::memcmp(d, "ttcf", 4) == 0) face = u32(12);  // a collection: its first face, as ImGui loads
    size_t head = 0, hhea = 0;
    for (unsigned i = 0, tables = u16(face + 4); i < tables; ++i) {
        const size_t r = face + 12 + 16 * size_t(i);
        if (r + 16 > n) return 0;
        if (std::memcmp(d + r, "head", 4) == 0) head = u32(r + 8);
        if (std::memcmp(d + r, "hhea", 4) == 0) hhea = u32(r + 8);
    }
    if (!head || !hhea) return 0;
    const float upm = float(u16(head + 18));
    const float ascent = float(int16_t(u16(hhea + 4))), descent = float(int16_t(u16(hhea + 6)));
    return upm > 0 && ascent - descent > 0 ? upm / (ascent - descent) : 0.0f;
}

// The UI font's em as a part of its line: Segoe UI's (2048 / (2210 + 514)), the font the layouts were made with.
// Helvetica's em is its whole line, so at one font size its letters are a third larger and overflow every width made
// for Segoe UI; each UI font (and what is merged into it) is drawn at Segoe UI's proportion instead.
constexpr float kUiEm = 0.7518f;

ImFont* add(const FontFile* f, float size, ImFont* merge_into, float em = 0.0f) {
    if (!f) return nullptr;
    ImFontConfig cfg;
    // (a font within 3 % of it is left as it is: Windows' fonts draw as they always did)
    if (const float part = em > 0 ? em_part(f) : 0.0f; part > 0 && std::fabs(em / part - 1.0f) > 0.03f)
        cfg.ExtraSizeScale = em / part;
    cfg.FontDataOwnedByAtlas = false;
    cfg.MergeMode = merge_into != nullptr;
    cfg.DstFont = merge_into;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(f->data, int(f->size), merge_into ? 0.0f : size, &cfg);
}

void apply_colours() {
    ImVec4* c = ImGui::GetStyle().Colors;
    using col::vec;
    c[ImGuiCol_Text] = vec(col::text);
    c[ImGuiCol_TextDisabled] = vec(col::faint);
    c[ImGuiCol_WindowBg] = vec(col::panel);
    c[ImGuiCol_ChildBg] = vec(0, 0.0f);
    c[ImGuiCol_PopupBg] = vec(0x1b1e25);
    c[ImGuiCol_Border] = vec(0x2c313a);
    c[ImGuiCol_BorderShadow] = vec(0, 0.0f);
    c[ImGuiCol_FrameBg] = vec(col::field);
    c[ImGuiCol_FrameBgHovered] = vec(col::field_hover);
    c[ImGuiCol_FrameBgActive] = vec(col::field_border);
    c[ImGuiCol_TitleBg] = vec(col::title);
    c[ImGuiCol_TitleBgActive] = vec(col::title);
    c[ImGuiCol_TitleBgCollapsed] = vec(col::title);
    c[ImGuiCol_MenuBarBg] = vec(col::menu_bg);
    c[ImGuiCol_ScrollbarBg] = vec(col::panel);
    c[ImGuiCol_ScrollbarGrab] = vec(col::field_border);
    c[ImGuiCol_ScrollbarGrabHovered] = vec(0x4a5160);
    c[ImGuiCol_ScrollbarGrabActive] = vec(col::dim);
    c[ImGuiCol_CheckMark] = vec(col::accent);
    c[ImGuiCol_SliderGrab] = vec(col::accent);
    c[ImGuiCol_SliderGrabActive] = vec(0xf0b848);
    c[ImGuiCol_Button] = vec(col::field);
    c[ImGuiCol_ButtonHovered] = vec(col::field_hover);
    c[ImGuiCol_ButtonActive] = vec(col::field_border);
    c[ImGuiCol_Header] = vec(col::field_hover);
    c[ImGuiCol_HeaderHovered] = vec(col::field_border);
    c[ImGuiCol_HeaderActive] = vec(0x4a5160);
    c[ImGuiCol_Separator] = vec(col::border);
    c[ImGuiCol_SeparatorHovered] = vec(col::accent, 0.6f);
    c[ImGuiCol_SeparatorActive] = vec(col::accent);
    c[ImGuiCol_ResizeGrip] = vec(col::field_border, 0.5f);
    c[ImGuiCol_ResizeGripHovered] = vec(col::accent, 0.6f);
    c[ImGuiCol_ResizeGripActive] = vec(col::accent);
    c[ImGuiCol_InputTextCursor] = vec(col::bright);
    c[ImGuiCol_Tab] = vec(col::title);
    c[ImGuiCol_TabHovered] = vec(col::field_hover);
    c[ImGuiCol_TabSelected] = vec(col::panel);
    c[ImGuiCol_TabSelectedOverline] = vec(col::accent);
    c[ImGuiCol_TabDimmed] = vec(col::title);
    c[ImGuiCol_TabDimmedSelected] = vec(col::panel);
    c[ImGuiCol_TabDimmedSelectedOverline] = vec(col::field_border);
    c[ImGuiCol_DockingPreview] = vec(col::accent, 0.5f);
    c[ImGuiCol_DockingEmptyBg] = vec(col::app_bg);
    c[ImGuiCol_PlotLines] = vec(col::blue);
    c[ImGuiCol_PlotLinesHovered] = vec(col::accent);
    c[ImGuiCol_PlotHistogram] = vec(col::blue);
    c[ImGuiCol_PlotHistogramHovered] = vec(col::accent);
    c[ImGuiCol_TableHeaderBg] = vec(col::title);
    c[ImGuiCol_TableBorderStrong] = vec(col::border);
    c[ImGuiCol_TableBorderLight] = vec(col::field);
    c[ImGuiCol_TableRowBg] = vec(0, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = vec(0xffffff, 0.02f);
    c[ImGuiCol_TextLink] = vec(col::info);
    c[ImGuiCol_TextSelectedBg] = vec(col::blue, 0.35f);
    c[ImGuiCol_DragDropTarget] = vec(col::accent);
    c[ImGuiCol_NavCursor] = vec(col::accent);
    c[ImGuiCol_NavWindowingHighlight] = vec(col::bright, 0.7f);
    c[ImGuiCol_NavWindowingDimBg] = vec(0, 0.5f);
    c[ImGuiCol_ModalWindowDimBg] = vec(0, 0.55f);
}

}  // namespace

bool load_cjk();  // merges the CJK font once; setup and set_chinese call it

bool chinese() { return g_chinese; }

namespace {
bool g_game_seconds = false;
}
bool game_seconds() { return g_game_seconds; }
void set_game_seconds(bool on) { g_game_seconds = on; }
const char* second_name() { return g_game_seconds ? tr("game second", "游戏秒") : tr("physics second", "物理秒"); }

int rate_power(const std::string& name) {
    if (name.rfind("acc.", 0) == 0) return 2;  // the split of the acceleration: acc.<term>[.x]
    const std::string base = name.substr(0, name.find('.'));
    for (const char* n : {"speed", "hspeed", "vspeed", "velocity", "angular_velocity", "spin", "push_keys", "push_other"})
        if (base == n) return 1;
    for (const char* n : {"accel", "accel_long", "accel_lat", "accel_vert", "gravity"})
        if (base == n) return 2;
    return 0;
}

double in_time_unit(const std::string& name, double v) {
    switch (rate_power(name)) {
        case 1: return per_s(v);
        case 2: return per_s2(v);
        default: return v;
    }
}
ImFont* font_ui() { return g_ui; }
ImFont* font_mono() { return g_mono ? g_mono : g_ui; }

void set_scale(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.WindowPadding = ImVec2(8, 8);
    s.FramePadding = ImVec2(6, 3);
    s.ItemSpacing = ImVec2(8, 5);
    s.ItemInnerSpacing = ImVec2(5, 4);
    s.CellPadding = ImVec2(6, 3);
    s.WindowRounding = 4;
    s.ChildRounding = 4;
    s.FrameRounding = 4;
    s.PopupRounding = 4;
    s.GrabRounding = 3;
    s.TabRounding = 3;
    s.ScrollbarRounding = 4;
    s.ScrollbarSize = 12;
    s.WindowBorderSize = 1;
    s.FrameBorderSize = 1;
    s.PopupBorderSize = 1;
    s.TabBarBorderSize = 1;
    s.DockingSeparatorSize = 4;
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.SeparatorTextBorderSize = 1;
    s.FontSizeBase = 16.0f;
    apply_colours();
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
}

void setup(float scale) {
    set_scale(scale);
    const ImGuiStyle& s = ImGui::GetStyle();

    // UI font, symbol fallback (arrows, ⇧, ♥, ...) and mono font. ImGui's own font if none is found. Linux: Debian and
    // Ubuntu paths first, then Arch and Fedora.
#if defined(_WIN32)
    const FontFile* ui = load_first({"segoeui.ttf", "arial.ttf"});
    const FontFile* sym = load_first({"seguisym.ttf"});
    const FontFile* mono = load_first({"consola.ttf", "CascadiaMono.ttf", "cour.ttf"});
#elif defined(__APPLE__)
    const FontFile* ui = load_first({"/System/Library/Fonts/Helvetica.ttc", "/System/Library/Fonts/SFNS.ttf"});
    const FontFile* sym = load_first({"/System/Library/Fonts/Apple Symbols.ttf"});
    const FontFile* mono = load_first({"/System/Library/Fonts/Menlo.ttc", "/System/Library/Fonts/SFNSMono.ttf"});
#else
    const FontFile* ui = load_first({"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                     "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                                     "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                                     "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                     "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                     "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                     "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"});
    const FontFile* sym = load_first({"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                      "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                      "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                      "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"});
    const FontFile* mono = load_first({"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                                       "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
                                       "/usr/share/fonts/dejavu/DejaVuSansMono.ttf",
                                       "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
                                       "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
                                       "/usr/share/fonts/noto/NotoSansMono-Regular.ttf"});
#endif
    ImGuiIO& io = ImGui::GetIO();
    g_ui = add(ui, s.FontSizeBase, nullptr, kUiEm);
    if (!g_ui) g_ui = io.Fonts->AddFontDefaultVector();
    add(sym, 0, g_ui, kUiEm);
    g_mono = add(mono, s.FontSizeBase, nullptr);
    if (g_mono) add(sym, 0, g_mono);
    io.FontDefault = g_ui;
    load_cjk();
}

bool set_chinese(bool on) {
    g_chinese = on;
    return !on || load_cjk();
}

bool cjk() { return g_cjk_loaded; }

// The atlas rasterises glyphs on first use (ImGui 1.92+), so merging the font costs only reading its file: about
// 20 MB for Microsoft YaHei, kept in memory for the atlas. Measured in docs/gui.md ("Fonts").
bool load_cjk() {
    if (g_cjk_loaded) return true;
#if defined(_WIN32)
    const FontFile* cjk = load_first({"msyh.ttc", "msyh.ttf", "simhei.ttf", "simsun.ttc"});
#elif defined(__APPLE__)
    // PingFang lives in a system asset folder on recent macOS, not in /System/Library/Fonts; these two ship there.
    const FontFile* cjk = load_first({"/System/Library/Fonts/Hiragino Sans GB.ttc", "/System/Library/Fonts/STHeiti Light.ttc",
                                      "/System/Library/Fonts/STHeiti Medium.ttc", "/Library/Fonts/Arial Unicode.ttf"});
#else
    // Debian / Ubuntu, Arch, Fedora (google-noto-sans-cjk-fonts; the variable "-vf" package is not tried), then
    // WenQuanYi.
    const FontFile* cjk = load_first({"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                                      "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                                      "/usr/share/fonts/google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc",
                                      "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
                                      "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
                                      "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc",
                                      "/usr/share/fonts/wqy-zenhei-fonts/wqy-zenhei.ttc"});
#endif
    if (!cjk) return false;
    add(cjk, 0, g_ui, kUiEm);
    if (g_mono) add(cjk, 0, g_mono);
    g_cjk_loaded = true;
    return true;
}

std::string frames(int64_t n) {
    std::string digits = std::to_string(n < 0 ? -n : n), out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += ' ';
        out += digits[i];
    }
    return n < 0 ? "-" + out : out;
}

std::string seconds(double ms, int decimals) {
    if (!std::isfinite(ms)) return "-";
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f s", decimals, ms / 1000.0);
    return buf;
}

std::string sr(double ms) {
    if (!(ms >= 0) || !std::isfinite(ms)) return "-";
    auto t = static_cast<long long>(std::floor(ms));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld:%02lld.%03lld", t / 60000, t / 1000 % 60, t % 1000);
    return buf;
}

std::string rate_label(double fps) {
    char buf[96];
    double mult = fps / 132.0;
    double per = fps >= 132 ? fps / 132.0 : 132.0 / fps;
    bool whole = std::fabs(per - std::round(per)) < 1e-6;
    char m[16];
    std::snprintf(m, sizeof m, std::fabs(mult - std::round(mult)) < 1e-6 ? "%.0fx" : "%.2gx", mult);
    if (!whole) {
        std::snprintf(buf, sizeof buf, "%g fps · %s · %s", fps, m, tr("PSI ratio not whole", "PSI 比例非整数"));
    } else if (fps >= 132) {
        int k = int(std::lround(per));
        if (chinese()) std::snprintf(buf, sizeof buf, "%g fps · %s · 每 PSI %d 帧", fps, m, k);
        else std::snprintf(buf, sizeof buf, "%g fps · %s · %d frame%s/PSI", fps, m, k, k == 1 ? "" : "s");
    } else {
        int k = int(std::lround(per));
        if (chinese()) std::snprintf(buf, sizeof buf, "%g fps · %s · 每帧 %d PSI", fps, m, k);
        else std::snprintf(buf, sizeof buf, "%g fps · %s · %d PSIs/frame", fps, m, k);
    }
    return buf;
}

std::string speed_label(double speed) {
    if (speed >= kUnlimitedSpeed) return tr("unlimited", "不限速");
    char buf[48];
    std::snprintf(buf, sizeof buf, tr("%gx game time", "%g 倍游戏时间"), speed);
    return buf;
}

const char* ball_name(int type) {
    switch (type) {
        case BTS_BALL_NONE: return tr("no ball", "无球");
        case BTS_BALL_WOOD: return tr("wood ball", "木球");
        case BTS_BALL_STONE: return tr("stone ball", "石球");
        case BTS_BALL_PAPER: return tr("paper ball", "纸球");
        default: return tr("other ball", "其他球");
    }
}

const char* contact_name(int kind) {
    switch (kind) {
        case BTS_CONTACT_FLOOR: return tr("floor", "地面");
        case BTS_CONTACT_RAIL: return tr("rail", "钢轨");
        case BTS_CONTACT_STOPPER: return tr("stopper", "Stopper");
        case BTS_CONTACT_WOOD: return tr("wood", "木板");
        case BTS_CONTACT_MODULE: return tr("mechanism", "机关");
        case BTS_CONTACT_BALL: return tr("ball", "球");
        default: return tr("unknown", "未知");
    }
}

const char* airborne() { return tr("airborne", "空中"); }

std::string event_text(int32_t kind, int32_t a, int32_t b, const char* text) {
    char buf[200];
    switch (kind) {
        case BTS_EV_LEVEL_START: std::snprintf(buf, sizeof buf, tr("Level %d start", "第 %d 关开始"), a); break;
        case BTS_EV_SECTOR: std::snprintf(buf, sizeof buf, tr("Checkpoint · sector %d", "盘点 · 第 %d 小节"), a); break;
        case BTS_EV_DEATH: std::snprintf(buf, sizeof buf, tr("Death · %d lives left", "死亡 · 剩 %d 条生命"), a); break;
        case BTS_EV_RESPAWN: return tr("Respawn", "重生");
        case BTS_EV_BALL_CHANGE:
            // The ball the level starts with comes as a change from no ball; it is not a trafo.
            if (b == BTS_BALL_NONE) std::snprintf(buf, sizeof buf, tr("Starting ball · %s", "初始球 · %s"), ball_name(a));
            else std::snprintf(buf, sizeof buf, tr("Trafo · %s → %s", "变球 · %s → %s"), ball_name(b), ball_name(a));
            break;
        case BTS_EV_EXTRA_POINT:
            if (a <= 0) return tr("Score ball", "分数球");
            std::snprintf(buf, sizeof buf, tr("Score ball +%d", "分数球 +%d"), a);
            break;
        case BTS_EV_EXTRA_LIFE: std::snprintf(buf, sizeof buf, tr("Extra life · %d lives", "生命球 · %d 条生命"), a); break;
        case BTS_EV_LEVEL_FINISH: return tr("Level finish", "通关");
        case BTS_EV_GAME_OVER: return tr("Game over", "游戏结束");
        case BTS_EV_PAUSE: return a ? tr("Pause", "暂停") : tr("Resume", "继续");
        case BTS_EV_BALLNAV: return a ? tr("BallNav on", "BallNav 开") : tr("BallNav off", "BallNav 关");
        case BTS_EV_CAMNAV: return a ? tr("CamNav on", "CamNav 开") : tr("CamNav off", "CamNav 关");
        case BTS_EV_SR_START: return tr("SR start", "SR 计时开始");
        case BTS_EV_WARNING: return text && *text ? std::string(tr("Warning: ", "警告：")) + text : tr("Warning", "警告");
        default: std::snprintf(buf, sizeof buf, tr("Event %d (%d, %d)", "事件 %d（%d，%d）"), kind, a, b); break;
    }
    return buf;
}

uint32_t event_colour(int32_t kind) {
    switch (kind) {
        case BTS_EV_SECTOR: return col::checkpoint;
        case BTS_EV_DEATH:
        case BTS_EV_GAME_OVER: return col::error;
        case BTS_EV_BALL_CHANGE: return col::trafo;
        case BTS_EV_EXTRA_POINT: return col::score_ball;
        case BTS_EV_EXTRA_LIFE: return col::extra_life;
        case BTS_EV_LEVEL_FINISH: return col::ok;
        case BTS_EV_SR_START: return col::info;
        case BTS_EV_WARNING: return col::warn;
        case BTS_EV_LEVEL_START:
        case BTS_EV_RESPAWN: return col::dim;
        default: return col::faint;
    }
}

std::string colour_hex(uint32_t rgb) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%06x", rgb & 0xFFFFFF);
    return buf;
}

void same_line_if_fits(float width, float spacing) {
    ImGui::SameLine(0, spacing);
    if (ImGui::GetContentRegionAvail().x < width) ImGui::NewLine();
}

float button_width(const char* label) { return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2; }

float label_width(const char* label) { return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().ItemSpacing.x; }

void close_modal() {
    ImGuiContext& g = *GImGui;
    ImGuiWindow* back = g.BeginPopupStack.Size > 0 ? g.OpenPopupStack[g.BeginPopupStack.Size - 1].RestoreNavWindow : nullptr;
    ImGui::CloseCurrentPopup();
    // ImGui gives the focus back to `back`, or with none to the top-most window. Kept when that is a window in view;
    // dropped when it is a tab behind another (at the start: the last window to appear, the Log) or there is none.
    ImGuiWindow* root = back ? back->RootWindow : nullptr;
    const bool hidden_tab = root && root->DockNode && root->DockNode->TabBar &&
                            root->DockNode->TabBar->SelectedTabId != root->TabId;
    if (!root || hidden_tab) ImGui::SetWindowFocus(nullptr);
}

void badge(const char* text, uint32_t fg, uint32_t bg) {
    float em = ImGui::GetFontSize();
    ImVec2 pad(em * 0.43f, em * 0.07f);
    ImVec2 size = ImGui::CalcTextSize(text);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetFrameHeight();
    float y = p.y + (h - size.y - pad.y * 2) * 0.5f;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + size.x + pad.x * 2, y + size.y + pad.y * 2),
                                              col::rgb(bg), em * 0.2f);
    ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + pad.x, y + pad.y), col::rgb(fg), text);
    ImGui::Dummy(ImVec2(size.x + pad.x * 2, h));
}

void note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, col::vec(col::dim));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

void tip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
}

void draw_icon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 colour) {
    float h = size * 0.5f, t = std::fmax(1.0f, size * 0.12f);
    auto tri = [&](ImVec2 a, ImVec2 b, ImVec2 d) { dl->AddTriangleFilled(a, b, d, colour); };
    auto bar = [&](float x) { dl->AddRectFilled(ImVec2(x - t * 0.5f, c.y - h), ImVec2(x + t * 0.5f, c.y + h), colour); };
    switch (icon) {
        case Icon::play: tri(ImVec2(c.x - h * 0.7f, c.y - h), ImVec2(c.x - h * 0.7f, c.y + h), ImVec2(c.x + h, c.y)); break;
        case Icon::pause:
            dl->AddRectFilled(ImVec2(c.x - h * 0.75f, c.y - h), ImVec2(c.x - h * 0.2f, c.y + h), colour);
            dl->AddRectFilled(ImVec2(c.x + h * 0.2f, c.y - h), ImVec2(c.x + h * 0.75f, c.y + h), colour);
            break;
        case Icon::prev: tri(ImVec2(c.x + h * 0.6f, c.y - h), ImVec2(c.x + h * 0.6f, c.y + h), ImVec2(c.x - h * 0.8f, c.y)); break;
        case Icon::next: tri(ImVec2(c.x - h * 0.6f, c.y - h), ImVec2(c.x - h * 0.6f, c.y + h), ImVec2(c.x + h * 0.8f, c.y)); break;
        case Icon::to_start:
            bar(c.x - h * 0.8f);
            tri(ImVec2(c.x + h * 0.8f, c.y - h), ImVec2(c.x + h * 0.8f, c.y + h), ImVec2(c.x - h * 0.5f, c.y));
            break;
        case Icon::to_end:
            bar(c.x + h * 0.8f);
            tri(ImVec2(c.x - h * 0.8f, c.y - h), ImVec2(c.x - h * 0.8f, c.y + h), ImVec2(c.x + h * 0.5f, c.y));
            break;
        case Icon::up: tri(ImVec2(c.x, c.y - h * 0.7f), ImVec2(c.x + h * 0.8f, c.y + h * 0.5f), ImVec2(c.x - h * 0.8f, c.y + h * 0.5f)); break;
        case Icon::down: tri(ImVec2(c.x - h * 0.8f, c.y - h * 0.5f), ImVec2(c.x + h * 0.8f, c.y - h * 0.5f), ImVec2(c.x, c.y + h * 0.7f)); break;
        case Icon::left: tri(ImVec2(c.x - h * 0.7f, c.y), ImVec2(c.x + h * 0.5f, c.y - h * 0.8f), ImVec2(c.x + h * 0.5f, c.y + h * 0.8f)); break;
        case Icon::right: tri(ImVec2(c.x + h * 0.7f, c.y), ImVec2(c.x - h * 0.5f, c.y + h * 0.8f), ImVec2(c.x - h * 0.5f, c.y - h * 0.8f)); break;
        case Icon::tick:
            dl->AddLine(ImVec2(c.x - h * 0.8f, c.y), ImVec2(c.x - h * 0.25f, c.y + h * 0.6f), colour, t * 1.4f);
            dl->AddLine(ImVec2(c.x - h * 0.25f, c.y + h * 0.6f), ImVec2(c.x + h * 0.8f, c.y - h * 0.6f), colour, t * 1.4f);
            break;
        case Icon::cross:
            dl->AddLine(ImVec2(c.x - h * 0.6f, c.y - h * 0.6f), ImVec2(c.x + h * 0.6f, c.y + h * 0.6f), colour, t * 1.4f);
            dl->AddLine(ImVec2(c.x - h * 0.6f, c.y + h * 0.6f), ImVec2(c.x + h * 0.6f, c.y - h * 0.6f), colour, t * 1.4f);
            break;
    }
}

void mark(bool ok) {
    float em = ImGui::GetFontSize();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetTextLineHeight();
    draw_icon(ImGui::GetWindowDrawList(), ok ? Icon::tick : Icon::cross, ImVec2(p.x + em * 0.5f, p.y + h * 0.5f), em * 0.7f,
              col::rgb(ok ? col::ok : col::error));
    ImGui::Dummy(ImVec2(em, h));
}

bool icon_button(const char* id, Icon icon, bool accent, float width) {
    float h = ImGui::GetFrameHeight();
    if (width <= 0) width = h * 1.2f;
    if (accent) {
        ImGui::PushStyleColor(ImGuiCol_Button, col::vec(col::accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col::vec(0xf0b848));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, col::vec(0xc88a20));
    }
    bool pressed = ImGui::Button(id, ImVec2(width, h));
    if (accent) ImGui::PopStyleColor(3);
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    ImU32 colour = accent ? col::rgb(col::on_accent) : col::rgb(disabled ? col::faint : col::text);
    draw_icon(ImGui::GetWindowDrawList(), icon, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), h * 0.42f, colour);
    return pressed;
}

bool toggle_button(const char* label, bool on, Toggle look) {
    uint32_t bg = on ? (look == Toggle::quiet ? col::field_hover : col::accent) : col::field;
    uint32_t hover = on && look != Toggle::quiet ? 0xf0b848 : col::field_hover;
    uint32_t text = on ? (look == Toggle::quiet ? col::bright : col::on_accent) : look == Toggle::quiet ? col::dim : col::soft;
    bool framed = look == Toggle::chip;
    ImGui::PushStyleColor(ImGuiCol_Button, col::vec(bg, on || framed ? 1.0f : 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col::vec(hover));
    ImGui::PushStyleColor(ImGuiCol_Text, col::vec(text));
    if (!framed) ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    bool pressed = ImGui::Button(label);
    if (!framed) ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    return pressed;
}

void transport(App& app, const char* id) {
    int64_t frames = app.current().frames;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetFontSize() * 0.15f, 0));
    ImGui::BeginDisabled(frames == 0);
    if (icon_button("##start", Icon::to_start)) app.seek(0);
    ImGui::SameLine();
    if (icon_button("##prev", Icon::prev)) app.step(-1);
    ImGui::SameLine();
    if (icon_button("##play", app.playing ? Icon::pause : Icon::play, true, ImGui::GetFrameHeight() * 1.5f))
        app.toggle_play();
    ImGui::SameLine();
    if (icon_button("##next", Icon::next)) app.step(1);
    ImGui::SameLine();
    if (icon_button("##end", Icon::to_end)) app.seek(frames - 1);
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
    ImGui::PopID();
}

}  // namespace ui

bool ui::aim_button(const char* id, bool picking, bool can, bool* hovered_out) {
    const float h = ImGui::GetFrameHeight();
    ImGui::BeginDisabled(!can && !picking);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(h, h));
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ImGui::EndDisabled();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    dl->AddRectFilled(a, b, col::rgb(picking ? col::warn_bg : hovered && can ? col::field : col::well), 4.0f);
    const ImU32 ink = col::rgb(picking ? col::warn : can ? col::text : col::faint);
    const float r = h * 0.3f;
    dl->AddCircle(c, r, ink, 24, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 1.5f, c.y), ImVec2(c.x - r * 0.45f, c.y), ink, 1.5f);
    dl->AddLine(ImVec2(c.x + r * 0.45f, c.y), ImVec2(c.x + r * 1.5f, c.y), ink, 1.5f);
    dl->AddLine(ImVec2(c.x, c.y - r * 1.5f), ImVec2(c.x, c.y - r * 0.45f), ink, 1.5f);
    dl->AddLine(ImVec2(c.x, c.y + r * 0.45f), ImVec2(c.x, c.y + r * 1.5f), ink, 1.5f);
    if (hovered_out) *hovered_out = hovered;
    return clicked;
}
