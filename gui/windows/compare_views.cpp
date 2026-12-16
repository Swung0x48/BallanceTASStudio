// Compare workspace: one picture. The reference's own run is drawn by a render view (bts_view) at the frame it shows at
// the Compare playhead, and every compared record's ball as a ghost in it (bts_view_set_ghosts): half transparent,
// lit in the record's colour, at the pose its trace has at the frame it shows (no interpolation). A record of
// another level or map has no ghost. The view closes when the window is not drawn (its render engines go).
//
// Bodies (docs/gui.md "Force analysis"): the Compare Force analysis window's aim button makes a click on the picture a
// pick of a body in the reference's world. The body it analyses is watched by the picture's view (the reference's
// report) and by a small render view per compared record of the reference's level and map, standing in that record's
// world at the frame it shows (the same object id: every engine loads the level the same way, and the name the report
// carries is checked). They are opened only while a body is analysed, and go with the picture's view.
#include "windows/windows.hpp"

#include "app.hpp"
#include "gl.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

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
    win::ViewCamera camera;  // the picture's own camera
    int64_t want = -1;     // the frame asked for last
    int drawn_frame = -1;  // the ImGui frame it was last drawn in
    bool head_shown = false;  // Big picture: the camera controls lay over the picture last frame

    void close() {
        if (view) bts_view_close(view);
        view = nullptr;
        st = bts_view_status{};
        texture.reset();
        serial = ~0ull;
        shown = -1;
    }
};
Panel g_panel;

// A compared record's render view for the body analysed: no picture is shown (a small one is drawn for the reports).
// compared records with a view of their own at most: each is a render engine (about 360 MB)
constexpr size_t kProbes = 4;
struct Probe {
    bts_view* view = nullptr;
    std::string opened, error;
    bts_view_status st{};
    int64_t want = -1;
    void close() {
        if (view) bts_view_close(view);
        view = nullptr;
        st = bts_view_status{};
        opened.clear();
        error.clear();
        want = -1;
    }
};
std::vector<Probe> g_probes;     // [k - 1]
std::vector<std::string> g_why;  // [k]: why record k has no view standing at its frame (empty: it has)
int g_probes_frame = -1;         // the ImGui frame they were last asked for in

// The Compare Force analysis window's pick in the picture: on, a pick on its way, what the last one said.
struct ComparePick {
    bool on = false, sent = false;
    std::string note;
} g_pick;

void close_probes() {
    for (Probe& pr : g_probes) pr.close();
    g_probes.clear();
    g_why.clear();
}

std::string setting(const char* key) {
    const char* v = nullptr;
    return bts_settings_get(key, &v) == BTS_OK && v ? v : "";
}

// Opens the panel's view if it is not (or again after a change of the engine, the game folder or the size), sets its
// target and polls.
void update(App& app, Panel& p, bts_record_id record, int64_t frame, const std::vector<bts_ghost>& ghosts) {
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
    p.want = frame;
    p.drawn_frame = ImGui::GetFrameCount();
    if (!p.view) return;
    bts_view_set_ghosts(p.view, ghosts.data(), static_cast<int32_t>(ghosts.size()));
    const uint32_t watch = win::compare_force_watch();
    bts_view_set_watch(p.view, watch ? &watch : nullptr, watch ? 1 : 0);
    {
        bts_trace_record r{};
        const bts_trace* t = app.trace_of(app.compare_axis().records[0]);
        bts_trace_info ti{};
        const bool have = t && bts_trace_info_get(t, &ti) == BTS_OK && frame >= 0 && frame < ti.frames &&
                          bts_trace_frame(t, frame, &r) == BTS_OK;
        const bts_view_camera cam = win::to_view_camera(p.camera, have ? &r : nullptr);
        bts_view_set_camera(p.view, &cam);
    }
    bts_view_set_target(p.view, app.project, record, frame, app.playing ? BTS_VIEW_FOLLOW : 0);
    p.st.struct_size = sizeof p.st;
    if (bts_view_poll(p.view, app.session, &p.st) != BTS_OK) p.error = bts_last_error();
    if (p.st.rgba && p.st.serial != p.serial) {
        p.texture.upload(p.st.rgba, p.st.width, p.st.height, p.st.stride);
        p.serial = p.st.serial, p.flags = p.st.flags, p.shown = p.st.frame;
    }
}

// The ghosts of the compared records (k >= 1) at the Compare playhead, in their order (a slot per record, empty where
// it has no ball, or is of another level or map than the reference).
std::vector<bts_ghost> ghosts_of(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    std::vector<bts_ghost> out;
    bts_record_info ref{};
    if (bts_record_info_get(app.project, axis.records[0].record, &ref) != BTS_OK) return out;
    const std::string ref_map = ref.map_hash ? ref.map_hash : "";
    for (size_t k = 1; k < axis.records.size() && out.size() < 8; ++k) {
        bts_ghost g{};
        const TraceRef id = axis.records[k];
        bts_record_info ri{};
        const bts_trace* t = app.trace_of(id);
        const int64_t f = axis.layout.frame_at(k, app.compare_t);
        bts_trace_info ti{};
        bts_trace_record r{};
        if (bts_record_info_get(app.project, id.record, &ri) == BTS_OK && ri.level == ref.level &&
            ref_map == (ri.map_hash ? ri.map_hash : "") && t && bts_trace_info_get(t, &ti) == BTS_OK && f >= 0 &&
            f < ti.frames && bts_trace_frame(t, f, &r) == BTS_OK && (r.flags & BTS_TF_BALL)) {
            g.ball_type = r.ball_type;
            g.colour = compare_colour(k) & 0xFFFFFFu;
            std::copy(r.ball_matrix, r.ball_matrix + 12, g.matrix);
        }
        out.push_back(g);
    }
    return out;
}

// Why a view has no report of the body yet: its state.
std::string waiting(const bts_view_status& st, const std::string& error) {
    if (!error.empty()) return error;
    switch (st.state) {
        case BTS_VIEW_FAILED: return st.message ? st.message : "";
        case BTS_VIEW_SEEKING: return tr("Playing to the frame…", "正在播放到这一帧…");
        case BTS_VIEW_PAST_END: return tr("This frame lies after the record's end.", "这一帧在记录结束之后。");
        case BTS_VIEW_READY: return tr("Waiting for the picture of this frame…", "等待这一帧的画面…");
        default: return tr("Starting the render engine…", "正在启动渲染引擎…");
    }
}

// The compared records' views for the body analysed (none while the balls are): each at the frame its record shows,
// watching the body; a record of another level or map, or past kProbes, gets none and a reason.
void update_probes(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    const uint32_t watch = win::compare_force_watch();
    g_probes_frame = ImGui::GetFrameCount();
    if (!watch || axis.records.empty()) return close_probes();
    g_why.assign(axis.records.size(), std::string());
    const size_t n = std::min(axis.records.size() - 1, kProbes);
    while (g_probes.size() > n) g_probes.back().close(), g_probes.pop_back();
    g_probes.resize(n);
    bts_record_info ref{};
    const bool ref_ok = bts_record_info_get(app.project, axis.records[0].record, &ref) == BTS_OK;
    const std::string ref_map = ref_ok && ref.map_hash ? ref.map_hash : "";
    const std::string exe = app.options().render_engine.empty() ? setting("engine.render") : app.options().render_engine;
    const std::string root = app.options().game_root.empty() ? setting("game_root.x87soft") : app.options().game_root;
    const std::string key = exe + "|" + root + "|" + app.view_settings();
    for (size_t k = 1; k < axis.records.size(); ++k) {
        if (k > kProbes) {
            g_why[k] = tr("A body is analysed in the first 4 compared records only.", "只在前 4 条对比记录里分析机关。");
            continue;
        }
        Probe& pr = g_probes[k - 1];
        const TraceRef id = axis.records[k];
        bts_record_info ri{};
        if (!ref_ok || bts_record_info_get(app.project, id.record, &ri) != BTS_OK || ri.level != ref.level ||
            ref_map != (ri.map_hash ? ri.map_hash : "")) {
            pr.close();
            g_why[k] = tr("This record is of another level or map: it has no such body.", "这条记录是另一关（或另一张地图）的，没有这个物体。");
            continue;
        }
        if (pr.view && pr.opened != key) pr.close();
        if (!pr.view && pr.opened != key) {
            pr.opened = key;
            pr.error.clear();
            bts_view_options o{};
            o.struct_size = sizeof o;
            o.engine_path = exe.empty() ? nullptr : exe.c_str();
            o.game_root = root.empty() ? nullptr : root.c_str();
            o.width = 128, o.height = 96;  // drawn for the reports only
            o.spare = -1, o.preview = -1;  // (a posed preview has no bodies)
            o.cache = 4;
            if (bts_view_open(&o, &pr.view) != BTS_OK) {
                pr.view = nullptr;
                pr.error = bts_last_error();
            }
        }
        if (!pr.view) {
            g_why[k] = pr.error;
            continue;
        }
        pr.want = axis.layout.frame_at(k, app.compare_t);
        bts_view_set_watch(pr.view, &watch, 1);
        bts_view_set_target(pr.view, app.project, id.record, pr.want, app.playing ? BTS_VIEW_FOLLOW : 0);
        pr.st.struct_size = sizeof pr.st;
        if (bts_view_poll(pr.view, app.session, &pr.st) != BTS_OK) pr.error = bts_last_error();
    }
}

// The answer to a pick sent: a mechanism (or the ball) goes to the Compare Force analysis window; anything else
// leaves a note and the pick mode on.
void pick_update(App& app) {
    if (!g_pick.on) return;
    if (!shell::window_open("cmp_force") || app.workspace != App::Workspace::compare ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        g_pick = ComparePick{};
        return;
    }
    if (!g_pick.sent || !g_panel.view) return;
    bts_view_pick_info r{};
    if (bts_view_pick_result(g_panel.view, &r) != BTS_OK || r.state == BTS_VIEW_PICK_PENDING) return;
    g_pick.sent = false;
    const std::string name = r.name ? r.name : "";
    if (r.state != BTS_VIEW_PICK_DONE) {
        g_pick.note = std::string(tr("The pick failed: ", "点选失败：")) + (r.message ? r.message : "");
    } else if (r.kind == BTS_PICK_MECHANISM || r.kind == BTS_PICK_BALL) {
        win::force_set_target(app, -1, r.kind == BTS_PICK_MECHANISM ? r.object : 0u, name);
        g_pick = ComparePick{};
    } else if (r.kind == BTS_PICK_FIXED) {
        g_pick.note = name + tr(" does not move: click a mechanism.", " 不会动：请点一个机关。");
    } else if (r.kind == BTS_PICK_STALE) {
        g_pick.note = tr("The picture changed meanwhile: click again.", "画面刚刚变了：请再点一次。");
    } else {
        g_pick.note = tr("Nothing with physics there: click a mechanism.", "那里没有物理物体：请点一个机关。");
    }
}

// full: Big picture, the picture alone in the window at 4:3, the record lines on it and the camera over it on hover.
void draw(App& app, Panel& p, ImVec2 size, bool full = false) {
    const App::CompareAxis& axis = app.compare_axis();
    const TraceRef id = axis.records[0];
    const int64_t frame = axis.layout.frame_at(0, app.compare_t);
    const std::vector<bts_ghost> ghosts = ghosts_of(app);
    update(app, p, id.record, frame, ghosts);
    update_probes(app);
    pick_update(app);
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ui::col::rgb(full ? ui::col::menu_bg : ui::col::picture),
                      full ? 0.0f : 3.0f);
    const float fs = ImGui::GetFontSize();
    ImVec2 pic(std::min(size.x, size.y * 4.0f / 3.0f), 0);
    pic.y = pic.x * 0.75f;
    const ImVec2 pic_at(at.x + (size.x - pic.x) * 0.5f, at.y + (size.y - pic.y) * 0.5f);
    ImVec2 img_at = pic_at, img = pic;  // where the texture is drawn
    if (p.texture && p.serial != ~0ull) {
        const float s = std::min(size.x / float(p.texture.width()), size.y / float(p.texture.height()));
        img = ImVec2(float(p.texture.width()) * s, float(p.texture.height()) * s);
        const ImVec2 o(at.x + (size.x - img.x) * 0.5f, at.y + (size.y - img.y) * 0.5f);
        img_at = o;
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
    // Every record on a line in its colour, the reference first: its name, frame and SR, whether it waits at an anchor,
    // and for a compared record without a ghost why.
    ImVec2 hp = full ? ImVec2(pic_at.x + fs * 0.5f, pic_at.y + fs * 0.4f) : ImVec2(at.x + fs * 0.5f, at.y + fs * 0.4f);
    for (size_t k = 0; k < axis.records.size(); ++k) {
        const TraceRef rid = axis.records[k];
        const int64_t f = axis.layout.frame_at(k, app.compare_t);
        bts_trace_record r{};
        const bts_trace* t = app.trace_of(rid);
        bts_trace_info ti{};
        const bool have = t && bts_trace_info_get(t, &ti) == BTS_OK && f >= 0 && f < ti.frames && bts_trace_frame(t, f, &r) == BTS_OK;
        std::string line = std::string(k == 0 ? "◆ " : "● ") + app.trace_name(rid) + " · " + tr("frame", "帧") + " " +
                           ui::frames(f) + (have && r.sr_ms >= 0 ? " · SR " + ui::sr(r.sr_ms) : std::string());
        for (const align::Layout::Gap& g : axis.layout.gaps(k))
            if (app.compare_t >= g.from && app.compare_t < g.to)
                line += std::string(" · ") + tr("waits ", "等待 ") + app.compare_span_text(g.to - app.compare_t);
        if (k >= 1 && (k - 1 >= ghosts.size() || ghosts[k - 1].ball_type == 0))
            line += std::string(" · ") + (k - 1 >= ghosts.size() ? tr("no ghost (at most 8)", "无影子球（最多 8 个）")
                                                                 : tr("no ghost here", "此处无影子球"));
        const ImVec2 ts = ImGui::CalcTextSize(line.c_str());
        dl->AddRectFilled(ImVec2(hp.x - fs * 0.3f, hp.y - fs * 0.1f), ImVec2(hp.x + ts.x + fs * 0.3f, hp.y + ts.y + fs * 0.1f),
                          ui::col::rgb(ui::col::app_bg, 190), 3.0f);
        dl->AddText(hp, ui::col::rgb(compare_colour(k)), line.c_str());
        hp.y += ts.y + fs * 0.25f;
    }
    if (id.game)
        dl->AddText(ImVec2(at.x + fs * 0.5f, at.y + size.y - fs * 1.6f), ui::col::rgb(ui::col::dim),
                    tr("the headless picture of the record (its original game trace is compared)", "记录的无头画面（对比的是它的原版游戏轨迹）"));
    bts_trace_record r{};
    const bts_trace* t = app.trace_of(id);
    bts_trace_info ti{};
    const bool have = t && bts_trace_info_get(t, &ti) == BTS_OK && frame >= 0 && frame < ti.frames &&
                      bts_trace_frame(t, frame, &r) == BTS_OK;
    if (full) {  // the camera's controls over the picture's top right while the mouse is over the window
        const bool show = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
                          (p.head_shown && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        p.head_shown = show;
        if (show) {
            const float w = win::view_camera_controls_width(p.camera) + fs;
            ImGui::SetCursorScreenPos(ImVec2(pic_at.x + pic.x - w - fs * 0.5f, pic_at.y + fs * 0.4f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::col::vec(ui::col::panel, 0.88f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, fs * 0.3f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fs * 0.5f, fs * 0.4f));
            if (ImGui::BeginChild("##cv_head", ImVec2(w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollbar))
                win::view_camera_controls(p.camera, have ? &r : nullptr);
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
        }
        ImGui::SetCursorScreenPos(at);
    }
    if (p.texture && p.serial != ~0ull && g_pick.on) {
        // the pick mode: a click picks the body under it in the picture shown (its exact one)
        const char* head = tr("Click a mechanism to analyse it in Force analysis · Esc cancels", "点一个机关，在受力分析中分析它 · Esc 取消");
        float fx = 0, fy = 0;
        if (win::pick_overlay("##cv_pick", at, size, img_at, img, head, g_pick.sent ? tr("Looking…", "查找中…") : g_pick.note, fx, fy)) {
            if ((p.flags & BTS_VIEW_EXACT) && !(p.flags & BTS_VIEW_OLD) && p.texture.width() > 0) {
                if (bts_view_pick(p.view, p.shown, fx * float(p.texture.width()), fy * float(p.texture.height())) == BTS_OK)
                    g_pick.sent = true, g_pick.note.clear();
            } else {
                g_pick.note = tr("Wait for this frame's exact picture, then click.", "请等这一帧的精确画面出来再点。");
            }
        }
    } else if (p.texture && p.serial != ~0ull) {
        win::view_camera_input(p.camera, at, size, have ? &r : nullptr);
    } else {
        ImGui::Dummy(size);
    }
}

}  // namespace

void win::compare_views(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    if (axis.records.empty()) {
        g_panel.close();
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        return;
    }
    if (shell::picture_mode(true)) {  // Big picture: the picture alone, the camera over it on hover
        draw(app, g_panel, ImGui::GetContentRegionAvail(), true);
        return;
    }
    {   // the picture's camera: a line above it
        const TraceRef id = axis.records[0];
        const int64_t frame = axis.layout.frame_at(0, app.compare_t);
        bts_trace_record r{};
        const bts_trace* t = app.trace_of(id);
        bts_trace_info ti{};
        const bool have = t && bts_trace_info_get(t, &ti) == BTS_OK && frame >= 0 && frame < ti.frames &&
                          bts_trace_frame(t, frame, &r) == BTS_OK;
        win::view_camera_controls(g_panel.camera, have ? &r : nullptr);
    }
    ImVec2 avail = ImGui::GetContentRegionAvail();
    // 4:3 at most
    ImVec2 one(std::min(avail.x, avail.y * 4.0f / 3.0f), 0);
    one.y = std::min(avail.y, one.x * 3.0f / 4.0f);
    draw(app, g_panel, one);
}

bool win::compare_views_settled(App& app) {
    const Panel& p = g_panel;
    if (p.drawn_frame < ImGui::GetFrameCount() - 1 || !p.view) return true;
    (void)app;
    // the compared records' views for a body: each at its frame (or failed, or past its record's end)
    for (const Probe& pr : g_probes)
        if (pr.view && !(pr.st.state == BTS_VIEW_FAILED || pr.st.state == BTS_VIEW_PAST_END ||
                         (pr.st.state == BTS_VIEW_READY && pr.st.target == pr.want && (pr.st.flags & BTS_VIEW_EXACT) &&
                          !(pr.st.flags & BTS_VIEW_OLD))))
            return false;
    switch (p.st.state) {
        case BTS_VIEW_READY:
            return p.st.target == p.want && p.serial == p.st.serial && !(p.st.flags & BTS_VIEW_UNCHECKED);
        case BTS_VIEW_PAST_END: return p.serial == p.st.serial;
        case BTS_VIEW_FAILED: return true;
        default: return false;
    }
}

std::string win::compare_views_report() {
    const Panel& p = g_panel;
    if (p.drawn_frame < ImGui::GetFrameCount() - 1) return "compare: not drawn";
    if (!p.view) return "compare: no view: " + p.error;
    static const char* const states[] = {"IDLE", "STARTING", "SEEKING", "READY", "PAST_END", "FAILED"};
    char t[1024];
    std::snprintf(t, sizeof t, "compare: state %s target %lld picture frame %lld flags%s%s%s%s mismatch %lld%s%s%s seek %.0f ms",
                  p.st.state >= 0 && p.st.state <= 5 ? states[p.st.state] : "?", static_cast<long long>(p.st.target),
                  static_cast<long long>(p.st.frame), (p.st.flags & BTS_VIEW_EXACT) ? " EXACT" : "",
                  (p.st.flags & BTS_VIEW_OLD) ? " OLD" : "", (p.st.flags & BTS_VIEW_UNCHECKED) ? " UNCHECKED" : "",
                  (p.st.flags & BTS_VIEW_MISMATCH) ? " MISMATCH" : "", static_cast<long long>(p.st.mismatch_frame),
                  p.st.mismatch_field && *p.st.mismatch_field ? " field " : "", p.st.mismatch_field ? p.st.mismatch_field : "",
                  p.st.state == BTS_VIEW_FAILED && p.st.message ? p.st.message : "", p.st.last_seek_ms);
    std::string out = t;
    for (size_t k = 0; k < g_probes.size(); ++k) {  // the compared records' views for a body
        const Probe& pr = g_probes[k];
        if (!pr.view) continue;
        std::snprintf(t, sizeof t, " | record %zu: state %s target %lld picture frame %lld%s%s", k + 1,
                      pr.st.state >= 0 && pr.st.state <= 5 ? states[pr.st.state] : "?", static_cast<long long>(pr.st.target),
                      static_cast<long long>(pr.st.frame), (pr.st.flags & BTS_VIEW_EXACT) ? " EXACT" : "",
                      (pr.st.flags & BTS_VIEW_OLD) ? " OLD" : "");
        out += t;
    }
    return out;
}

void win::compare_views_close() {
    g_panel.close();
    g_panel.opened.clear();
    close_probes();
    g_pick = ComparePick{};
}

void win::compare_view_pick_start(App& app) {
    if (g_pick.on) {
        g_pick = ComparePick{};
        return;
    }
    g_pick = ComparePick{};
    g_pick.on = true;
    if (app.playing) app.toggle_play();
    shell::open_window(app, "cmp_views");
}
void win::compare_view_pick_cancel() { g_pick = ComparePick{}; }
bool win::compare_view_picking() { return g_pick.on; }
const std::string& win::compare_view_pick_note() { return g_pick.note; }

bool win::compare_view_can_pick(const App& app, std::string* why) {
    (void)app;
    const bool live = g_panel.view && g_panel.drawn_frame >= ImGui::GetFrameCount() - 1;
    if (why) *why = live ? "" : tr("Open the Game View first: a mechanism is picked in its picture.", "请先打开游戏画面：机关要在它的画面里点选。");
    return live;
}

namespace {
bts_view* view_of(size_t k) {
    if (k == 0) return g_panel.view && g_panel.drawn_frame >= ImGui::GetFrameCount() - 1 ? g_panel.view : nullptr;
    return g_probes_frame >= ImGui::GetFrameCount() - 1 && k - 1 < g_probes.size() ? g_probes[k - 1].view : nullptr;
}
}  // namespace

bool win::compare_view_body(App& app, size_t k, uint32_t object, bts_view_body& out, std::string& why) {
    (void)app;
    if (!compare_view_can_pick(app, &why)) return false;
    if (k < g_why.size() && !g_why[k].empty()) return why = g_why[k], false;
    bts_view* v = view_of(k);
    if (v && object && bts_view_body_get(v, object, &out) == BTS_OK) return true;
    why = k == 0 ? waiting(g_panel.st, g_panel.error)
          : k - 1 < g_probes.size() ? waiting(g_probes[k - 1].st, g_probes[k - 1].error)
                                    : tr("Starting the render engine…", "正在启动渲染引擎…");
    return false;
}

bool win::compare_view_shape(size_t k, uint32_t object, const float*& points, int32_t& point_count, const uint16_t*& triangles,
                             int32_t& triangle_count) {
    bts_view* v = view_of(k);
    return v && object && bts_view_body_shape(v, object, &points, &point_count, &triangles, &triangle_count) == BTS_OK;
}
