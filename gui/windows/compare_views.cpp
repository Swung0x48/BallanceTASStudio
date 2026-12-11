// Compare workspace: the pictures side by side. The reference and the first compared record, each drawn by a render
// view of its own (bts_view) at the frame it shows at the Compare playhead. A record waiting for the others at an
// anchor keeps its picture and says so. The views close when the window is not drawn (their render engines go).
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

struct Panel {
    bts_view* view = nullptr;
    std::string opened;  // what it opened with
    std::string error;
    bts_view_status st{};
    gl::Texture texture;
    uint64_t serial = ~0ull;
    uint32_t flags = 0;
    int64_t shown = -1;

    void close() {
        if (view) bts_view_close(view);
        view = nullptr;
        st = bts_view_status{};
        texture.reset();
        serial = ~0ull;
        shown = -1;
    }
};
Panel g_panels[2];

std::string setting(const char* key) {
    const char* v = nullptr;
    return bts_settings_get(key, &v) == BTS_OK && v ? v : "";
}

// Opens the panel's view if it is not (or again after a change of the engine, the game folder or the size), sets its
// target and polls.
void update(App& app, Panel& p, bts_record_id record, int64_t frame) {
    const std::string exe = app.options().render_engine.empty() ? setting("engine.render") : app.options().render_engine;
    const std::string root = app.options().game_root.empty() ? setting("game_root.x87soft") : app.options().game_root;
    const std::string size = view_size(), key = exe + "|" + root + "|" + size + "|" + app.view_settings();
    if (p.view && key != p.opened) p.close();
    if (!p.view && key != p.opened) {
        p.opened = key;
        p.error.clear();
        int w = 0, h = 0;
        std::sscanf(size.c_str(), "%dx%d", &w, &h);
        bts_view_options o{};
        o.struct_size = sizeof o;
        o.engine_path = exe.empty() ? nullptr : exe.c_str();
        o.game_root = root.empty() ? nullptr : root.c_str();
        o.width = w, o.height = h;
        if (bts_view_open(&o, &p.view) != BTS_OK) {
            p.view = nullptr;
            p.error = bts_last_error();
        }
    }
    if (!p.view) return;
    bts_view_set_target(p.view, app.project, record, frame, app.playing ? BTS_VIEW_FOLLOW : 0);
    p.st.struct_size = sizeof p.st;
    if (bts_view_poll(p.view, app.session, &p.st) != BTS_OK) p.error = bts_last_error();
    if (p.st.rgba && p.st.serial != p.serial) {
        p.texture.upload(p.st.rgba, p.st.width, p.st.height, p.st.stride);
        p.serial = p.st.serial, p.flags = p.st.flags, p.shown = p.st.frame;
    }
}

void draw(App& app, Panel& p, size_t k, ImVec2 size) {
    const App::CompareAxis& axis = app.compare_axis();
    const TraceRef id = axis.records[k];
    const int64_t frame = axis.layout.frame_at(k, app.compare_t);
    update(app, p, id.record, frame);
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ui::col::rgb(ui::col::picture), 3.0f);
    const float fs = ImGui::GetFontSize();
    if (p.texture && p.serial != ~0ull) {
        const float s = std::min(size.x / float(p.texture.width()), size.y / float(p.texture.height()));
        ImVec2 img(float(p.texture.width()) * s, float(p.texture.height()) * s);
        ImVec2 o(at.x + (size.x - img.x) * 0.5f, at.y + (size.y - img.y) * 0.5f);
        dl->AddImage(p.texture.id(), o, ImVec2(o.x + img.x, o.y + img.y));
        if ((p.flags & BTS_VIEW_OLD) || !(p.flags & BTS_VIEW_EXACT))
            dl->AddText(ImVec2(o.x + fs * 0.5f, o.y + img.y - fs * 1.6f), ui::col::rgb(ui::col::warn),
                        (p.flags & BTS_VIEW_OLD) ? tr("earlier picture", "之前的画面") : tr("preview", "预览"));
    } else {
        const char* text = !p.error.empty()                     ? p.error.c_str()
                           : p.st.state == BTS_VIEW_FAILED      ? p.st.message
                           : p.st.state == BTS_VIEW_SEEKING     ? tr("Playing to the frame…", "正在播放到这一帧…")
                                                                : tr("Starting the render engine…", "正在启动渲染引擎…");
        dl->PushClipRect(at, ImVec2(at.x + size.x, at.y + size.y), true);
        dl->AddText(ImGui::GetFont(), fs, ImVec2(at.x + fs, at.y + size.y * 0.45f), ui::col::rgb(ui::col::dim), text, nullptr,
                    size.x - fs * 2);
        dl->PopClipRect();
    }
    // The record's name in its colour, its frame and SR; whether it waits at an anchor.
    char head[200];
    bts_trace_record r{};
    const bts_trace* t = app.trace_of(id);
    bts_trace_info ti{};
    const bool have = t && bts_trace_info_get(t, &ti) == BTS_OK && frame < ti.frames && bts_trace_frame(t, frame, &r) == BTS_OK;
    std::snprintf(head, sizeof head, "%s · %s %s%s%s", app.trace_name(id).c_str(), tr("frame", "帧"), ui::frames(frame).c_str(),
                  have && r.sr_ms >= 0 ? " · SR " : "", have && r.sr_ms >= 0 ? ui::sr(r.sr_ms).c_str() : "");
    ImVec2 hp(at.x + fs * 0.5f, at.y + fs * 0.4f);
    ImVec2 hs = ImGui::CalcTextSize(head);
    dl->AddRectFilled(ImVec2(hp.x - fs * 0.3f, hp.y - fs * 0.15f), ImVec2(hp.x + hs.x + fs * 0.3f, hp.y + hs.y + fs * 0.15f),
                      ui::col::rgb(ui::col::app_bg, 200), 3.0f);
    dl->AddText(hp, ui::col::rgb(compare_colour(k)), head);
    for (const align::Layout::Gap& g : axis.layout.gaps(k))
        if (app.compare_t >= g.from && app.compare_t < g.to) {
            char w[96];
            std::snprintf(w, sizeof w, tr("waits %s for the others", "等待其他记录 %s"), app.compare_span_text(g.to - app.compare_t).c_str());
            dl->AddText(ImVec2(hp.x, hp.y + hs.y + fs * 0.4f), ui::col::rgb(ui::col::warn), w);
        }
    if (id.game)
        dl->AddText(ImVec2(hp.x, at.y + size.y - fs * 1.6f), ui::col::rgb(ui::col::dim),
                    tr("the headless picture of the record (its original game trace is compared)", "记录的无头画面（对比的是它的原版游戏轨迹）"));
    ImGui::Dummy(size);
}

}  // namespace

void win::compare_views(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    if (axis.records.empty()) {
        for (Panel& p : g_panels) p.close();
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        return;
    }
    const size_t n = std::min<size_t>(2, axis.records.size());
    if (n < 2) g_panels[1].close();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    // side by side when the window is wide, else one above the other; each 4:3 at most
    const bool wide = avail.x >= avail.y;
    ImVec2 one = wide ? ImVec2((avail.x - gap * float(n - 1)) / float(n), avail.y) : ImVec2(avail.x, (avail.y - gap * float(n - 1)) / float(n));
    one.x = std::min(one.x, one.y * 4.0f / 3.0f);
    one.y = std::min(one.y, one.x * 3.0f / 4.0f);
    for (size_t k = 0; k < n; ++k) {
        if (k && wide) ImGui::SameLine();
        draw(app, g_panels[k], k, one);
    }
}

void win::compare_views_close() {
    for (Panel& p : g_panels) p.close(), p.opened.clear();
}
