// Game View (design 10, 13): the game's picture at the playhead, with the source choice, the posed / exact badge and the
// playback controls. No source exists yet (the render engine is a spike), so the picture area shows a placeholder
// with the score and SR from the trace. A source plugs in at latest_picture().
#include "windows/windows.hpp"

#include "app.hpp"
#include "gl.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>

using ui::tr;

namespace {

// One picture from a source: RGBA8, row 0 at the top.
struct Picture {
    const uint8_t* rgba = nullptr;
    int width = 0, height = 0, stride = 0;
    int64_t frame = -1;
    bool exact = false;  // false = posed from the trace (design 10.3)
};

enum class Source { headless, retail };

struct State {
    Source source = Source::headless;
    gl::Texture texture;
    int64_t shown = -1;      // frame of the picture in the texture
    bool exact = false;
    uint64_t uploaded_ns = 0;
} g;

// The newest picture of the chosen source, if it has one. This is where the core's view feed goes once it exists
// (design 5.3: bts_view_open / bts_view_seek / bts_view_latest_frame on the render engine or the retail game).
bool latest_picture(App&, Source, Picture&) { return false; }

void header(App& app, bool have_picture) {
    if (!have_picture) ui::badge(tr("NO PICTURE", "无画面"), ui::col::dim, ui::col::field);
    else if (g.exact) ui::badge(tr("EXACT", "精确"), ui::col::ok, ui::col::ok_bg);
    else ui::badge(tr("POSED", "摆放"), ui::col::warn, ui::col::warn_bg);
    ui::tip(tr("Exact: the engine simulated and rendered this frame. Posed: the ball, bodies and camera were set from "
               "the trace while scrubbing; effects are approximate (design 10.3).",
               "精确：引擎模拟并渲染了这一帧。摆放：拖动时按轨迹放置球、物体和视角，特效是近似的（设计 10.3）。"));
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
    std::string w = app.project_setting("view.width"), h = app.project_setting("view.height");
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s × %s", w.empty() ? "1280" : w.c_str(), h.empty() ? "720" : h.c_str());
    char rate[64];
    if (app.display_rate() > 0) std::snprintf(rate, sizeof rate, tr("Display ≤ %d fps", "显示 ≤ %d fps"), app.display_rate());
    else std::snprintf(rate, sizeof rate, "%s", tr("Display every picture", "显示每一张画面"));
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(rate).x));
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", rate);
}

// The picture, letterboxed, or the placeholder; with the score and SR of the trace drawn over it.
void picture_area(App& app, ImVec2 size, bool have_picture) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ui::col::rgb(ui::col::picture), 3.0f);
    if (have_picture && g.texture) {
        float s = std::min(size.x / float(g.texture.width()), size.y / float(g.texture.height()));
        ImVec2 img(float(g.texture.width()) * s, float(g.texture.height()) * s);
        ImVec2 at(p.x + (size.x - img.x) * 0.5f, p.y + (size.y - img.y) * 0.5f);
        dl->AddImage(g.texture.id(), at, ImVec2(at.x + img.x, at.y + img.y));
    } else {
        const char* line1 = tr("No game picture yet", "暂无游戏画面");
        const char* line2 = g.source == Source::headless
                                ? tr("The render engine is not ready (design 10). Its pictures will show here.",
                                     "渲染引擎尚未就绪（设计 10）。画面会显示在这里。")
                                : tr("Retail playback comes in phase 3.", "原版游戏播放在第 3 阶段实现。");
        ImVec2 s1 = ImGui::CalcTextSize(line1), s2 = ImGui::CalcTextSize(line2);
        float cy = p.y + size.y * 0.5f;
        float gap = ImGui::GetFontSize() * 0.15f;
        dl->AddText(ImVec2(p.x + (size.x - s1.x) * 0.5f, cy - s1.y - gap), ui::col::rgb(ui::col::soft), line1);
        dl->AddText(ImVec2(p.x + (size.x - s2.x) * 0.5f, cy + gap), ui::col::rgb(ui::col::dim), line2);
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
    Picture pic;
    bool have = latest_picture(app, g.source, pic);
    if (have && pic.frame != g.shown) {
        // At most display_rate pictures per second of wall time (design 13); the rest are skipped.
        uint64_t now = SDL_GetTicksNS();
        if (app.display_rate() <= 0 || now - g.uploaded_ns >= 1000000000ull / uint64_t(app.display_rate())) {
            g.texture.upload(pic.rgba, pic.width, pic.height, pic.stride);
            g.shown = pic.frame;
            g.exact = pic.exact;
            g.uploaded_ns = now;
        }
    }
    header(app, have);
    float controls_h = ImGui::GetFrameHeightWithSpacing() + ImGui::GetFontSize() * 0.15f;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    picture_area(app, ImVec2(avail.x, std::max(avail.y - controls_h, ImGui::GetFontSize() * 3)), have);
    controls(app);
}
