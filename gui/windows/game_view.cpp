// Game View (design 10, 13): the game's picture at the playhead, with the source choice, the exact / preview badge,
// the picture size and the playback controls. The headless source is the core's view (bts_view_*): the render engine
// replays the record and draws the playhead's frame; while it replays, a posed preview may stand in. The view is
// opened when this window is first drawn and closed when the window is closed (game_view_close). Nothing here waits:
// the view is polled once per UI frame.
#include "windows/windows.hpp"

#include "app.hpp"
#include "gl.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <string>

using ui::tr;

namespace {

enum class Source { headless, retail };

// The picture sizes offered: the game's 4:3 modes and two larger ones. The Game View is 4:3 only (the game's shape).
const char* const kSizes[] = {"640x480", "800x600", "960x720", "1024x768", "1280x960", "1440x1080"};
constexpr const char* kDefaultSize = "960x720";

struct State {
    Source source = Source::headless;
    gl::Texture texture;
    uint64_t serial = ~0ull;  // of the picture in the texture
    uint32_t flags = 0;       // its bts_view_picture_flags
    int64_t shown = -1;       // its frame
    uint64_t uploaded_ns = 0;

    bts_view* view = nullptr;
    std::string opened;       // engine | game root | size the view was opened with
    std::string open_error;   // why it could not open (for `opened`)
    bts_view_status st{};
    int drawn_frame = -2;     // the UI frame (ImGui frame count) the window was last drawn in
} g;

std::string user_setting(const char* key) {
    const char* v = nullptr;
    return bts_settings_get(key, &v) == BTS_OK && v ? v : "";
}

std::string picture_size() {
    std::string s = user_setting("view.size");
    for (const char* k : kSizes)
        if (s == k) return s;
    return kDefaultSize;
}

void close_view() {
    if (g.view) bts_view_close(g.view);
    g.view = nullptr;
    g.st = bts_view_status{};
    g.st.frame = -1;
}

// No Ballance game folder that passes the check: the render engine would start and fail, so the view stays closed
// until the setup is done (App::setup()).
// --game-root serves the view whatever backend it belongs to: the render engine needs only a Ballance folder.
bool no_game_folder(const App& app) {
    return app.options().game_root.empty() && (app.setup().problems & (BTS_READY_NO_GAME_ROOT | BTS_READY_GAME_ROOT_BAD));
}

// Opens the view when it is not open (or reopens it after a change of the engine, the game folder or the size), sets
// the target to the playhead and polls.
void update_view(App& app) {
    if (g.source != Source::headless || no_game_folder(app)) {
        close_view();
        g.opened.clear();  // opened again once the setup is done, even with the same settings
        return;
    }
    std::string exe = app.options().render_engine.empty() ? user_setting("engine.render") : app.options().render_engine;
    std::string root = app.options().game_root.empty() ? user_setting("game_root.x87soft") : app.options().game_root;
    std::string size = picture_size(), key = exe + "|" + root + "|" + size;
    if (g.view && key != g.opened) close_view();
    if (!g.view && key != g.opened) {
        g.opened = key;
        g.open_error.clear();
        int w = 0, h = 0;
        std::sscanf(size.c_str(), "%dx%d", &w, &h);
        bts_view_options o{};
        o.struct_size = sizeof o;
        o.engine_path = exe.empty() ? nullptr : exe.c_str();
        o.game_root = root.empty() ? nullptr : root.c_str();
        o.width = w;
        o.height = h;
        if (bts_view_open(&o, &g.view) != BTS_OK) {
            g.view = nullptr;
            g.open_error = bts_last_error();
            app.log_line(2, std::string(tr("Game View: ", "游戏画面：")) + g.open_error);
        }
    }
    if (!g.view) return;
    if (app.record) bts_view_set_target(g.view, app.project, app.record, app.frame, app.playing ? BTS_VIEW_FOLLOW : 0);
    g.st.struct_size = sizeof g.st;
    double seek_ms = g.st.last_seek_ms;
    if (bts_view_poll(g.view, app.session, &g.st) != BTS_OK) app.log_line(3, std::string("Game View: ") + bts_last_error());
    if (g.st.last_seek_ms != seek_ms && g.st.last_seek_ms >= 0 && !app.playing) {
        char t[128];
        // The drawn frame: past the run's end it is the run's last frame, not the target.
        std::snprintf(t, sizeof t, tr("Game View: frame %lld drawn %.2f s after it was asked for",
                                      "游戏画面：第 %lld 帧在请求后 %.2f 秒绘制完成"),
                      static_cast<long long>(g.st.state == BTS_VIEW_PAST_END ? g.st.frame : g.st.target),
                      g.st.last_seek_ms / 1000.0);
        app.log_line(0, t);
    }
}

void header(App& app) {
    const bool have = g.texture && g.serial != ~0ull;
    if (!have) ui::badge(tr("NO PICTURE", "无画面"), ui::col::dim, ui::col::field);
    else if (g.flags & BTS_VIEW_OLD) ui::badge(tr("OTHER FRAME", "其他帧"), ui::col::dim, ui::col::field);
    else if (g.flags & BTS_VIEW_EXACT) ui::badge(tr("EXACT", "精确"), ui::col::ok, ui::col::ok_bg);
    else ui::badge(tr("PREVIEW", "预览"), ui::col::warn, ui::col::warn_bg);
    ui::tip(tr("Exact: the render engine simulated and drew this frame. Preview: the ball and the camera were set from "
               "the trace on another frame's level while the engine replays; moving bodies, the HUD and effects are "
               "that frame's. Other frame: the last picture, until this frame's arrives.",
               "精确：渲染引擎模拟并绘制了这一帧。预览：引擎重放期间，在另一帧的关卡状态上按轨迹放置球和视角；"
               "移动物体、HUD 和特效属于那一帧。其他帧：在这一帧的画面到达之前显示上一张画面。"));
    if (have && (g.flags & BTS_VIEW_MISMATCH)) {
        ImGui::SameLine();
        ui::badge(tr("DIFFERS FROM TRACE", "与轨迹不符"), ui::col::error, ui::col::error_bg);
        char t[256];
        std::snprintf(t, sizeof t, tr("The render run differs from the session's trace at frame %lld (%s).",
                                      "渲染重放与会话轨迹在第 %lld 帧不同（%s）。"),
                      static_cast<long long>(g.st.mismatch_frame), g.st.mismatch_field ? g.st.mismatch_field : "");
        ui::tip(t);
    }
    ImGui::SameLine();
    const char* names[] = {tr("Headless render", "无头渲染"), tr("Retail game", "原版游戏")};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.5f);
    if (ImGui::BeginCombo("##source", names[int(g.source)])) {
        if (ImGui::Selectable(names[0], g.source == Source::headless)) g.source = Source::headless;
#if defined(_WIN32)
        if (ImGui::Selectable(names[1], g.source == Source::retail)) g.source = Source::retail;
#else
        ImGui::Selectable(names[1], false, ImGuiSelectableFlags_Disabled);
#endif
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    std::string size = picture_size();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    if (ImGui::BeginCombo("##size", size.c_str())) {
        for (const char* k : kSizes)
            if (ImGui::Selectable(k, size == k) && size != k)
                app.check(bts_settings_set("view.size", k), "view.size") && app.check(bts_settings_save(), "save settings");
        ImGui::EndCombo();
    }
    ui::tip(tr("Picture size (4:3, the game's shape).", "画面尺寸（4:3，即游戏的画面比例）。"));
    char rate[64];
    if (app.display_rate() > 0) std::snprintf(rate, sizeof rate, tr("Display ≤ %d fps", "显示 ≤ %d fps"), app.display_rate());
    else std::snprintf(rate, sizeof rate, "%s", tr("Display every picture", "显示每一张画面"));
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(rate).x));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", rate);
}

// One line on the render engine's state; its colour.
std::string status_line(App& app, uint32_t* colour) {
    char t[512];
    *colour = ui::col::dim;
    if (g.source == Source::retail) return tr("Playback in the original game is not available yet.", "在原版游戏中播放尚未提供。");
    if (no_game_folder(app)) {
        *colour = ui::col::error;
        return tr("Not set up: no Ballance game folder that passes the check.", "尚未设置：没有通过检查的 Ballance 游戏目录。");
    }
    if (!g.view) {
        *colour = ui::col::error;
        std::snprintf(t, sizeof t, tr("The Game View cannot start: %s", "游戏画面无法启动：%s"), g.open_error.c_str());
        return t;
    }
    if (!app.record) return tr("No record.", "没有记录。");
    const long long target = static_cast<long long>(g.st.target);
    switch (g.st.state) {
        case BTS_VIEW_STARTING: return tr("Starting the render engine…", "正在启动渲染引擎…");
        case BTS_VIEW_SEEKING:
            std::snprintf(t, sizeof t, tr("Replaying to frame %lld: %d%%", "正在重放到第 %lld 帧：%d%%"), target,
                          g.st.progress / 10);
            return t;
        case BTS_VIEW_PAST_END:
            if (g.st.rgba)
                std::snprintf(t, sizeof t, tr("Frame %lld is after the run's end (level finished or game over): showing "
                                              "its last frame, %lld.",
                                              "第 %lld 帧在重放结束（通关或游戏结束）之后：显示最后一帧，第 %lld 帧。"),
                              target, static_cast<long long>(g.st.frame));
            else
                std::snprintf(t, sizeof t, tr("Frame %lld is after the run's end (level finished or game over): no picture.",
                                              "第 %lld 帧在重放结束（通关或游戏结束）之后：没有画面。"), target);
            return t;
        case BTS_VIEW_FAILED:
            *colour = ui::col::error;
            std::snprintf(t, sizeof t, tr("The render engine failed: %s", "渲染引擎失败：%s"), g.st.message ? g.st.message : "");
            return t;
        case BTS_VIEW_READY:
            if (app.playing)
                std::snprintf(t, sizeof t, tr("Playing · picture of frame %lld · %dx%d", "播放中 · 第 %lld 帧的画面 · %dx%d"),
                              static_cast<long long>(g.st.frame), g.st.width, g.st.height);
            else if (g.st.last_seek_ms >= 0)
                std::snprintf(t, sizeof t, tr("Frame %lld · last picture after %.2f s · %dx%d",
                                              "第 %lld 帧 · 上一张画面用时 %.2f 秒 · %dx%d"),
                              target, g.st.last_seek_ms / 1000.0, g.st.width, g.st.height);
            else std::snprintf(t, sizeof t, tr("Frame %lld · %dx%d", "第 %lld 帧 · %dx%d"), target, g.st.width, g.st.height);
            if (g.st.flags & BTS_VIEW_UNCHECKED) {
                std::string s = t;
                return s + tr(" · not checked against the trace yet", " · 尚未与轨迹核对");
            }
            return t;
        default: return "";
    }
}

// The picture, letterboxed, or the placeholder; with the score and SR of the trace drawn over it.
void picture_area(App& app, ImVec2 size) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ui::col::rgb(ui::col::picture), 3.0f);
    const bool have = g.texture && g.serial != ~0ull;
    if (have) {
        float s = std::min(size.x / float(g.texture.width()), size.y / float(g.texture.height()));
        ImVec2 img(float(g.texture.width()) * s, float(g.texture.height()) * s);
        ImVec2 at(p.x + (size.x - img.x) * 0.5f, p.y + (size.y - img.y) * 0.5f);
        dl->AddImage(g.texture.id(), at, ImVec2(at.x + img.x, at.y + img.y));
        if (!(g.flags & BTS_VIEW_EXACT) || (g.flags & BTS_VIEW_OLD)) {
            // Not this frame's exact picture: say so on the picture itself.
            char label[96];
            if (g.flags & BTS_VIEW_OLD) std::snprintf(label, sizeof label, tr("frame %lld", "第 %lld 帧"), static_cast<long long>(g.shown));
            else std::snprintf(label, sizeof label, "%s", tr("PREVIEW", "预览"));
            ImFont* mono = ui::font_mono();
            float fs = ImGui::GetFontSize() * 1.6f, pad = ImGui::GetFontSize() * 0.5f;
            ImVec2 ts = mono->CalcTextSizeA(fs, FLT_MAX, 0, label);
            ImVec2 a(at.x + (img.x - ts.x) * 0.5f, at.y + img.y - ts.y - pad * 3);
            dl->AddRectFilled(ImVec2(a.x - pad, a.y - pad * 0.4f), ImVec2(a.x + ts.x + pad, a.y + ts.y + pad * 0.4f),
                              ui::col::rgb(ui::col::warn_bg, 220), 4.0f);
            dl->AddText(mono, fs, a, ui::col::rgb(ui::col::warn), label);
        }
    } else {
        const char* line1 = tr("No game picture yet", "暂无游戏画面");
        uint32_t c2 = ui::col::dim;
        std::string line2 = status_line(app, &c2);
        ImVec2 s1 = ImGui::CalcTextSize(line1);
        float wrap = std::max(size.x - ImGui::GetFontSize() * 2, 50.0f);
        ImVec2 s2 = ImGui::CalcTextSize(line2.c_str(), nullptr, false, wrap);
        float cy = p.y + size.y * 0.5f, gap = ImGui::GetFontSize() * 0.15f;
        dl->AddText(ImVec2(p.x + (size.x - s1.x) * 0.5f, cy - s1.y - gap), ui::col::rgb(ui::col::soft), line1);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + (size.x - s2.x) * 0.5f, cy + gap),
                    ui::col::rgb(c2), line2.c_str(), nullptr, wrap);
        // A missing game folder or render engine: the ways to set it, under the message.
        if (g.source == Source::headless && (no_game_folder(app) || !g.view)) {
            const ImGuiStyle& st = ImGui::GetStyle();
            float bw = ImGui::CalcTextSize(tr("Setup wizard…", "设置向导…")).x + ImGui::CalcTextSize(tr("Settings…", "设置…")).x +
                       st.FramePadding.x * 4 + st.ItemSpacing.x;
            ImGui::SetCursorScreenPos(ImVec2(p.x + (size.x - bw) * 0.5f, cy + gap + s2.y + ImGui::GetFontSize() * 0.8f));
            shell::setup_buttons(app, no_game_folder(app) ? "game_root.x87soft" : "engine.render");
            ImGui::SetCursorScreenPos(p);
        }
    }

    bts_trace* t = app.trace(app.record);
    bts_trace_info ti{};
    bts_trace_record r{};
    if (t && bts_trace_info_get(t, &ti) == BTS_OK && app.frame < ti.frames && bts_trace_frame(t, app.frame, &r) == BTS_OK) {
        ImFont* mono = ui::font_mono();
        float fs = ImGui::GetFontSize() * 1.15f;
        char left[64], right[64];
        std::snprintf(left, sizeof left, "%d · ♥ %d", r.points, r.lives);
        if (r.sr_ms >= 0) std::snprintf(right, sizeof right, "SR %s", ui::sr(r.sr_ms).c_str());
        else std::snprintf(right, sizeof right, "SR -");
        float rw = mono->CalcTextSizeA(fs, FLT_MAX, 0, right).x, pad = ImGui::GetFontSize() * 0.8f;
        dl->AddText(mono, fs, ImVec2(p.x + pad, p.y + pad * 0.8f), ui::col::rgb(ui::col::bright), left);
        dl->AddText(mono, fs, ImVec2(p.x + size.x - rw - pad, p.y + pad * 0.8f), ui::col::rgb(ui::col::bright), right);
    }
    ImGui::Dummy(size);
}

void controls(App& app) {
    bts_record_info cur = app.current();
    ui::transport(app, "##gv_transport");
    ImGui::SameLine(0, ImGui::GetFontSize() * 0.6f);
    // Scrub bar over the whole record (none without frames).
    int64_t f = app.frame, lo = 0, hi = cur.frames - 1;
    if (cur.frames > 0) {
        ui::push_mono();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderScalar("##gv_scrub", ImGuiDataType_S64, &f, &lo, &hi, "%lld")) app.seek(f);
        ui::pop_font();
    }
}

}  // namespace

void win::game_view(App& app) {
    g.drawn_frame = ImGui::GetFrameCount();
    update_view(app);
    if (g.view && g.st.rgba && g.st.serial != g.serial) {
        // While playing, at most display_rate pictures per second of wall time (design 13); the rest are skipped.
        uint64_t now = SDL_GetTicksNS();
        bool due = !app.playing || app.display_rate() <= 0 || now - g.uploaded_ns >= 1000000000ull / uint64_t(app.display_rate());
        if (due) {
            g.texture.upload(g.st.rgba, g.st.width, g.st.height, g.st.stride);
            g.serial = g.st.serial;
            g.flags = g.st.flags;
            g.shown = g.st.frame;
            g.uploaded_ns = now;
        }
    } else if (g.view && !g.st.rgba && g.serial != ~0ull) {
        g.serial = ~0ull;  // the view dropped its picture (another record, or an edit before it)
    }
    header(app);
    float controls_h = ImGui::GetFrameHeightWithSpacing() + ImGui::GetFontSize() * 0.15f;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    uint32_t colour = ui::col::dim;
    std::string status = status_line(app, &colour);
    // The status line wraps (a long message names a path); the picture gets what its lines leave.
    float line = ImGui::CalcTextSize(status.c_str(), nullptr, false, avail.x).y + ImGui::GetStyle().ItemSpacing.y;
    picture_area(app, ImVec2(avail.x, std::max(avail.y - controls_h - line, ImGui::GetFontSize() * 3)));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ui::col::vec(colour), "%s", status.c_str());
    ImGui::PopTextWrapPos();
    if (ImGui::IsItemHovered() && g.view && *g.st.engine_build) ui::tip(g.st.engine_build);
    controls(app);
}

void win::game_view_close() {
    close_view();
    g.texture.reset();
    g.serial = ~0ull;
    g.opened.clear();
}

bool win::game_view_settled(App& app, bool checked) {
    // A window not drawn in the last UI frame (closed, or a hidden tab) polls nothing: nothing to wait for.
    const bool shown = g.drawn_frame >= ImGui::GetFrameCount() - 1;
    if (!shown || g.source != Source::headless || !g.view || !app.record) return true;
    // A check needs a trace that can still reach the frame: none without a session (the backend is not set up) or
    // after a failed run, so the picture is not waited for past its arrival then.
    bts_trace* t = app.trace(app.record);
    bts_trace_info ti{};
    checked = checked && t && bts_trace_info_get(t, &ti) == BTS_OK && ti.state != BTS_TRACE_FAILED;
    switch (g.st.state) {
        case BTS_VIEW_READY:  // with checked: also compared with the session's trace (equal or marked)
            return g.st.target == app.frame && g.serial == g.st.serial &&
                   !(checked && (g.st.flags & BTS_VIEW_UNCHECKED));
        case BTS_VIEW_PAST_END: return g.serial == g.st.serial;  // the run's last frame, uploaded
        case BTS_VIEW_FAILED: return true;
        default: return false;
    }
}

// The picture has arrived: the loop may sleep again even when the session has no trace to check it against yet (no
// engine, or its run failed).
bool win::game_view_waiting(App& app) { return g.view && !game_view_settled(app, false); }

std::string win::game_view_report() {
    static const char* const states[] = {"IDLE", "STARTING", "SEEKING", "READY", "PAST_END", "FAILED"};
    // Not drawn: the view was not polled, so its state would be an old one (game_view_settled did not wait).
    if (g.drawn_frame < ImGui::GetFrameCount() - 1) return "not drawn (closed or a hidden tab): no picture waited for";
    if (!g.view) return "no view: " + g.open_error;
    char t[512];
    std::snprintf(t, sizeof t, "state %s target %lld picture frame %lld %dx%d flags%s%s%s%s%s mismatch %lld%s%s",
                  g.st.state >= 0 && g.st.state <= 5 ? states[g.st.state] : "?", static_cast<long long>(g.st.target),
                  static_cast<long long>(g.st.frame), g.st.width, g.st.height,
                  (g.st.flags & BTS_VIEW_EXACT) ? " EXACT" : "", (g.st.flags & BTS_VIEW_PREVIEW) ? " PREVIEW" : "",
                  (g.st.flags & BTS_VIEW_OLD) ? " OLD" : "", (g.st.flags & BTS_VIEW_UNCHECKED) ? " UNCHECKED" : "",
                  (g.st.flags & BTS_VIEW_MISMATCH) ? " MISMATCH" : "", static_cast<long long>(g.st.mismatch_frame),
                  g.st.state == BTS_VIEW_FAILED ? " message " : "", g.st.state == BTS_VIEW_FAILED && g.st.message ? g.st.message : "");
    return t;
}
