// Timeline (design 7 and 13): the record as a non-linear editor. Key tracks show each key's held runs as clips, the
// rate track the runs of equal delta, the marker and event lanes the project's markers and the trace's events, and the
// event lane the first frame where the original game's ball differs from the headless run (App::game_verify). The
// ruler scrubs the playhead over the cached trace. Drags move clips and clip edges (overwrite or ripple), paint keys
// or select frames x tracks; every edit goes through the C API, and a drag is one undo step. With savestates in use a
// thin bar above the ruler says where an edit would continue from a savestate (green) and where it would replay the
// record from its start (red). The mouse and keys are listed in docs/gui.md ("Timeline").
#include "windows/windows.hpp"

#include "app.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using ui::tr;

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Lanes

constexpr int kKeys = 9;
constexpr uint32_t kMisc = 0x8a93a3;  // Q, Esc and Enter
struct KeyDef {
    const char* en;
    const char* zh;
    uint32_t colour;
};
const KeyDef kKeyDefs[kKeys] = {
    {"Up", "上", ui::col::key_up},          {"Down", "下", ui::col::key_down},     {"Left", "左", ui::col::key_side},
    {"Right", "右", ui::col::key_side},     {"Shift", "Shift", ui::col::key_shift}, {"Space", "空格", ui::col::key_space},
    {"Q", "Q", kMisc},                      {"Esc", "Esc", kMisc},                  {"Enter", "Enter", kMisc}};
constexpr uint32_t kMoreBits = BTS_KEY_Q | BTS_KEY_ESC | BTS_KEY_ENTER;
constexpr uint32_t kPaintBits = BTS_KEY_UP | BTS_KEY_DOWN | BTS_KEY_LEFT | BTS_KEY_RIGHT | BTS_KEY_SHIFT | BTS_KEY_SPACE;
constexpr uint32_t kMarkerColour = 0x4aa8ff;
// The savestate bar: darker than the Space clips' green (key_space) and the "game differs" red (col::error), so it reads
// as a band of its own; each state's frame in the theme's brighter ok green.
constexpr uint32_t kStateGreen = 0x3d8f5a, kStateRed = 0x9a3b42, kStateMark = ui::col::ok;
constexpr double kMaxZoom = 48.0;  // pixels per frame
constexpr int kSettleFrames = 6;   // the 2002 delta smoothing settles in about 5-6 frames (design 7.2)

enum class Lane { markers, events, rate, key, more };
struct Row {
    Lane lane;
    int key;        // bit index for Lane::key, else -1
    uint32_t bits;  // the tracks the row stands for (0 = markers and events: every track)
    float y0, y1;
};

// ---------------------------------------------------------------------------------------------------------------------
// State

enum class Gesture { none, scrub, select, clip, edge, paint, marker, pan, bar, label, cancelled };

struct Drag {
    Gesture kind = Gesture::none;
    bool moved = false;      // past the drag threshold
    ImVec2 press;
    double press_first = 0;  // the view at the press (pan, scroll bar)
    int64_t press_frame = 0;
    int row = -1;
    int key = -1;
    bts_clip clip{};         // the pressed clip (clip and edge drags)
    int64_t edge = 0;        // the pressed edge frame
    int64_t lo = 0, hi = 0;  // limits of the delta
    int32_t marker = 0;
    int64_t marker_frame = 0;
    bool paint_on = false;
    bool open = false;       // an edit group is open
    int64_t applied = 0;     // the delta, or the paint end frame, last applied or refused
    std::string error;       // why the current delta could not be applied
    Selection base;          // the selection at the press (Shift extends it)
    std::vector<int64_t> targets;  // snap targets of an overwrite drag
};

struct State {
    bts_record_id record = 0;
    double first = 0, zoom = 0;  // first visible frame and pixels per frame; zoom 0 = fit the record
    int64_t last_playhead = -1;
    bool more_keys = false;      // Q, Esc and Enter as their own tracks
    bool snap = true;
    bool paint_armed = false, paint_group = false;
    int64_t paint_last = -1;
    Drag drag;
    // context menu
    int64_t menu_frame = 0;
    int menu_key = -1;
    bts_clip menu_clip{};
    int32_t menu_marker = 0;
    int insert_count = 1;
    // popups
    bool paste_ask = false;
    int64_t paste_at = 0;
    int paste_mode = BTS_MOVE_OVERWRITE;
    int32_t rename = 0;
    bool rename_open = false;
    char rename_buf[96] = {};
    // the change-rate dialog: its range, the choice, and the core's report for the choice last previewed
    bool rate_open = false;
    int64_t rate_first = 0, rate_count = 0;
    int rate_to = 132, rate_mode = BTS_RATE_KEEP_GAME_TIME;
    int previewed_to = 0, previewed_mode = -1;
    bool preview_ok = false;
    bts_rate_report preview{};
    // The savestate bar: the frames of the states an edit could continue from (bts_session_savestate_frames), fetched
    // again only when what they come from moves (the session, the record, its version, the states held).
    struct Held {
        bts_session* session = nullptr;
        bts_record_id record = 0;
        uint64_t version = 0;
        int32_t states = -1;
        int64_t oldest = -1, newest = -1;
        std::vector<int64_t> frames;
    } held;
} g;

// ---------------------------------------------------------------------------------------------------------------------
// The record and trace this frame. Views into the core: fetch again after every edit.

struct Data {
    const bts_frame* frames = nullptr;
    int64_t n = 0;
    const bts_clip* clips[kKeys] = {};
    int64_t clip_n[kKeys] = {};
    const bts_rate_run* runs = nullptr;
    int64_t run_n = 0;
    const bts_marker* markers = nullptr;
    int32_t marker_n = 0;
    bts_trace* trace = nullptr;
    bts_trace_info ti{};
};

Data load(App& app) {
    Data d;
    if (!app.record || bts_record_frames(app.project, app.record, &d.frames, &d.n) != BTS_OK) return Data{};
    for (int k = 0; k < kKeys; ++k)
        if (bts_record_clips(app.project, app.record, k, &d.clips[k], &d.clip_n[k]) != BTS_OK) d.clip_n[k] = 0;
    if (bts_record_rate_runs(app.project, app.record, &d.runs, &d.run_n) != BTS_OK) d.run_n = 0;
    if (bts_marker_list(app.project, app.record, &d.markers, &d.marker_n) != BTS_OK) d.marker_n = 0;
    d.trace = app.trace(app.record);
    if (d.trace && bts_trace_info_get(d.trace, &d.ti) != BTS_OK) d.trace = nullptr;
    return d;
}

// The first item (clip or rate run) that ends after frame f.
template <class T>
const T* ending_after(const T* items, int64_t n, double f) {
    return std::partition_point(items, items + n, [f](const T& t) { return double(t.first + t.count) <= f; });
}

const bts_rate_run* run_at(const Data& d, int64_t f) {
    const bts_rate_run* r = ending_after(d.runs, d.run_n, double(f));
    return r != d.runs + d.run_n && r->first <= f ? r : nullptr;
}

double game_ms(const Data& d, int64_t first, int64_t count) {
    double ms = 0;
    for (int64_t i = std::max<int64_t>(first, 0); i < std::min(first + count, d.n); ++i) ms += d.frames[i].delta_ms;
    return ms;
}

double fps_of(float delta_ms) { return delta_ms > 0 ? 1000.0 / double(delta_ms) : 0.0; }

// ---------------------------------------------------------------------------------------------------------------------
// Geometry

struct Geo {
    float left = 0, x0 = 0, x1 = 0;          // window left, track area
    float states_y0 = 0, states_y1 = 0;      // the savestate bar (empty when it is not shown)
    float ruler_y0 = 0, ruler_y1 = 0, bar_y0 = 0, bar_y1 = 0;
    double first = 0, zoom = 1;
    float x(double f) const { return x0 + float((f - first) * zoom); }
    double at(float px) const { return first + double(px - x0) / zoom; }
    int64_t frame(float px) const { return int64_t(std::floor(at(px))); }
    double visible() const { return double(x1 - x0) / zoom; }
};

double min_zoom(const Geo& G, int64_t n) { return double(G.x1 - G.x0) / double(std::max<int64_t>(n, 1)); }

void clamp_view(Geo& G, int64_t n) {
    G.zoom = std::clamp(G.zoom, min_zoom(G, n), std::max(kMaxZoom, min_zoom(G, n)));
    G.first = std::clamp(G.first, 0.0, std::max(0.0, double(n) - G.visible()));
}

void zoom_to(Geo& G, int64_t n, int64_t first, int64_t count) {
    G.zoom = double(G.x1 - G.x0) / double(std::max<int64_t>(count, 1)) * 0.92;
    G.first = double(first) - double(count) * 0.04;
    clamp_view(G, n);
}

// ---------------------------------------------------------------------------------------------------------------------
// Small drawing helpers

float text_w(float size, const char* text) { return ui::font_ui()->CalcTextSizeA(size, 1e9f, 0, text).x; }

// A label in a coloured box, as the mockup's markers and events, at most max_w wide (a longer text ends in "…").
// Returns its right edge.
float tag(ImDrawList* dl, float x, float y0, float y1, const char* text, uint32_t bg, float alpha = 1.0f,
          float max_w = 1e9f) {
    float size = ImGui::GetFontSize() * 0.85f, pad = size * 0.4f;
    float w = text_w(size, text) + pad * 2, h = std::min(y1 - y0 - 2, size + 3);
    float y = (y0 + y1 - h) * 0.5f;
    bool cut = w > max_w;
    if (cut) w = max_w;
    ImU32 fg = ui::col::rgb(ui::col::on_accent, uint32_t(255 * alpha));
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), ui::col::rgb(bg, uint32_t(255 * alpha)), 3.0f);
    float ellipsis = cut ? text_w(size, "…") : 0.0f, text_end = x + w - pad - ellipsis;
    ImVec2 at(x + pad, y + (h - size) * 0.5f);
    dl->PushClipRect(ImVec2(x, y), ImVec2(text_end, y + h), true);
    dl->AddText(ui::font_ui(), size, at, fg, text);
    dl->PopClipRect();
    if (cut) dl->AddText(ui::font_ui(), size, ImVec2(text_end, at.y), fg, "…");
    return x + w;
}

void hatch(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 colour, float step) {
    if (b.x <= a.x || b.y <= a.y) return;
    dl->PushClipRect(a, b, true);
    float h = b.y - a.y;
    for (float x = a.x - h; x < b.x; x += step) dl->AddLine(ImVec2(x, b.y), ImVec2(x + h, a.y), colour, 1.0f);
    dl->PopClipRect();
}

void dashed_vline(ImDrawList* dl, float x, float y0, float y1, ImU32 colour) {
    for (float y = y0; y < y1; y += 6) dl->AddLine(ImVec2(x, y), ImVec2(x, std::min(y + 3, y1)), colour, 1.0f);
}

// Calls fn(a, b, item) for every clip in view, item null for a merged span: below a pixel per frame, clips closer
// than a pixel join into one span and the walk jumps over the clips a span covers, so the cost follows the pixels.
template <class Fn>
void visible_clips(const bts_clip* clips, int64_t n, const Geo& G, Fn fn) {
    const bts_clip* end = clips + n;
    const bts_clip* it = ending_after(clips, n, G.first);
    double last = G.first + G.visible();
    float sa = 0, sb = 0;
    const bts_clip* one = nullptr;
    int64_t items = 0;
    while (it != end && double(it->first) < last) {
        float a = G.x(double(it->first)), b = std::max(G.x(double(it->first + it->count)), a + 1.0f);
        if (items && a <= sb + 1.0f) {
            sb = std::max(sb, b);
            ++items;
        } else {
            if (items) fn(sa, sb, items == 1 ? one : nullptr);
            sa = a, sb = b, one = it, items = 1;
        }
        if (G.zoom < 1.0) {
            const bts_clip* next = ending_after(it + 1, end - (it + 1), G.at(sb + 1.0f));
            items += next - (it + 1);
            it = next;
        } else {
            ++it;
        }
    }
    if (items) fn(sa, sb, items == 1 ? one : nullptr);
}

// ---------------------------------------------------------------------------------------------------------------------
// Events

std::string event_text(const bts_event_info& e) { return ui::event_text(e.kind, e.a, e.b, e.text); }

// Index of the first event at or after frame f.
int64_t first_event(const bts_trace* t, int64_t f) {
    int64_t lo = 0, hi = bts_trace_event_count(t);
    while (lo < hi) {
        int64_t mid = (lo + hi) / 2;
        bts_event_info e{};
        bts_trace_event(t, mid, &e);
        if (e.frame < f) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapping (overwrite drags only: a ripple drag shifts the very things it would snap to)

// Collected once, at the press: the drag re-simulates the trace, and its events must not move under the clip.
std::vector<int64_t> snap_targets(App& app, const Data& d, const Geo& G, int skip_key) {
    std::vector<int64_t> t{app.frame};
    for (int32_t i = 0; i < d.marker_n; ++i) t.push_back(d.markers[i].frame);
    for (int64_t i = 0, ne = d.trace ? bts_trace_event_count(d.trace) : 0; i < ne; ++i) {
        bts_event_info e{};
        if (bts_trace_event(d.trace, i, &e) == BTS_OK && !e.stale) t.push_back(e.frame);
    }
    for (int k = 0; k < kKeys; ++k)
        for (int64_t i = 0; k != skip_key && i < d.clip_n[k]; ++i)
            t.push_back(d.clips[k][i].first), t.push_back(d.clips[k][i].first + d.clips[k][i].count);
    if (d.trace && G.zoom >= 1)  // PSI frames: only zoomed in, where they are pixels apart
        for (int64_t f = std::max<int64_t>(int64_t(G.first), 0); double(f) < G.first + G.visible() && f < d.ti.valid_frames; ++f) {
            bts_trace_record r{};
            if (bts_trace_frame(d.trace, f, &r) == BTS_OK && r.psis_this_frame > 0) t.push_back(f);
        }
    std::sort(t.begin(), t.end());
    return t;
}

// The target nearest to frame f within 7 px, else f.
int64_t snap(const std::vector<int64_t>& targets, const Geo& G, int64_t f) {
    if (!g.snap || ImGui::GetIO().KeyAlt) return f;
    int64_t reach = int64_t(std::ceil(7.0 / G.zoom)), best = f, best_d = reach + 1;
    auto it = std::lower_bound(targets.begin(), targets.end(), f);
    if (it != targets.end() && *it - f < best_d) best = *it, best_d = *it - f;
    if (it != targets.begin() && f - *(it - 1) < best_d) best = *(it - 1);
    return best;
}

// ---------------------------------------------------------------------------------------------------------------------
// Edits

// Copy (or cut) the selection. A cut of every track removes the frames; of some tracks, it releases those keys.
void copy(App& app, bool cut) {
    const Selection s = app.selection;
    if (s.empty()) return;
    uint32_t tracks = s.tracks == BTS_TRACK_ALL ? BTS_TRACK_ALL : s.tracks & (BTS_KEYS_EDITABLE | BTS_TRACK_DELTA);
    if (!cut) app.check(bts_edit_copy(app.project, app.record, s.first, s.count, tracks), "copy");
    else if (app.edited(bts_edit_cut(app.project, app.record, s.first, s.count, tracks), "cut") && tracks == BTS_TRACK_ALL)
        app.selection.count = 0;
}

void paste(App& app, int64_t at, int mode) {
    bts_status s = bts_edit_paste(app.project, app.record, at, mode, BTS_RATE_ASK, nullptr);
    if (s == BTS_E_RATE_MISMATCH) {
        g.paste_ask = true, g.paste_at = at, g.paste_mode = mode;
        return;
    }
    app.edited(s, "paste");
}

// Delete: release the selected keys, or remove the frames when every track is selected (or `frames`).
void erase(App& app, bool frames) {
    const Selection& s = app.selection;
    if (s.empty()) return;
    if (frames || s.tracks == BTS_TRACK_ALL) {
        if (app.edited(bts_edit_delete_frames(app.project, app.record, s.first, s.count), "delete frames"))
            app.selection.count = 0;
    } else if (uint32_t mask = s.tracks & BTS_KEYS_EDITABLE) {
        app.edited(bts_edit_set_keys(app.project, app.record, s.first, s.count, mask, 0), "release keys");
    }
}

void set_rate(App& app, int64_t first, int64_t count, double fps, int mode) {
    bts_rate_report r{};
    if (!app.edited(bts_edit_set_rate(app.project, app.record, first, count, fps, mode, &r), "set rate")) return;
    if (app.selection.first == first && app.selection.count == count) app.selection.count = r.new_frames;
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  tr("rate %g fps on %s frames: now %s frames, %s; %d of %d key edges moved (at most %.3f ms), %d lost",
                     "速率 %g fps，%s 帧：现为 %s 帧，%s；%d / %d 个按键边沿移动（最多 %.3f 毫秒），丢失 %d 个"),
                  fps, ui::frames(r.old_frames).c_str(), ui::frames(r.new_frames).c_str(),
                  ui::seconds(r.new_time_ms).c_str(), r.edges_moved, r.edges, r.max_shift_ms, r.edges_lost);
    app.log_line(r.edges_lost ? 2 : 1, buf);
}

const bts_marker* marker_at(const Data& d, int64_t f) {
    for (int32_t i = 0; i < d.marker_n; ++i)
        if (d.markers[i].frame == f) return &d.markers[i];
    return nullptr;
}

void add_marker(App& app, int64_t f) {
    std::string name = tr("marker ", "标记 ") + ui::frames(f);
    int32_t id = 0;
    app.edited(bts_marker_add(app.project, app.record, f, name.c_str(), kMarkerColour, &id), "add marker");
}

void toggle_marker(App& app, const Data& d, int64_t f) {
    if (const bts_marker* m = marker_at(d, f)) app.edited(bts_marker_remove(app.project, m->id), "remove marker");
    else add_marker(app, f);
}

void start_rename(const bts_marker& m) {
    g.rename = m.id;
    g.rename_open = true;
    std::snprintf(g.rename_buf, sizeof g.rename_buf, "%s", m.name);
}

void toggle_cell(App& app, const Data& d, int key, int64_t f) {
    uint32_t bit = 1u << key;
    if (f < 0 || f >= d.n || !(bit & BTS_KEYS_EDITABLE)) return;
    app.edited(bts_edit_set_keys(app.project, app.record, f, 1, bit, d.frames[f].keys & bit ? 0 : bit), "toggle key");
}

// Drag edits: the group always holds one edit from the state at the press, so a clip never eats what it passes over.
// `applied` is the value last tried (a delta, or the paint's end frame), so a refused one is not asked again.
void drag_apply(App& app, Drag& d, int64_t value) {
    if (value == d.applied) return;
    if (d.open) {
        bts_edit_abort(app.project);
        d.open = false;
        app.edited(BTS_OK, "");
    }
    d.applied = value;
    d.error.clear();
    if (d.kind != Gesture::paint && value == 0) return;
    const char* label = d.kind == Gesture::clip   ? tr("move clip", "移动片段")
                        : d.kind == Gesture::edge ? tr("move clip edge", "移动片段边沿")
                                                  : tr("paint key", "绘制按键");
    if (!app.check(bts_edit_begin(app.project, label), "edit")) return;
    bts_status s = BTS_OK;
    if (d.kind == Gesture::clip) {
        s = bts_edit_move_run(app.project, app.record, d.key, d.clip.first, value, app.drag_mode);
    } else if (d.kind == Gesture::edge) {
        s = bts_edit_move_edge(app.project, app.record, d.key, d.edge, value, app.drag_mode);
    } else {
        int64_t a = std::min(d.press_frame, value), b = std::max(d.press_frame, value);
        uint32_t bit = 1u << d.key;
        s = bts_edit_set_keys(app.project, app.record, a, b - a + 1, bit, d.paint_on ? bit : 0);
    }
    if (s != BTS_OK) {
        d.error = bts_last_error();
        bts_edit_abort(app.project);
        return;
    }
    d.open = true;
    app.edited(BTS_OK, "");
}

void drag_end(App& app, Drag& d, bool keep) {
    if (d.open) {
        if (keep) app.edited(bts_edit_end(app.project), "edit");
        else app.edited(bts_edit_abort(app.project), "cancel edit");
    }
    d.open = false;
}

// The delta limits of a clip or edge drag, so that no mouse position asks the core for an impossible move: the clip
// keeps at least one frame and stays inside the record; a ripple move left removes only frames that do not hold the
// key, and a ripple drag right may grow the record up to the .tas limit.
void drag_limits(Drag& d, const Data& data, int mode) {
    int64_t start = d.clip.first, end = d.clip.first + d.clip.count;
    const bts_clip* c = ending_after(data.clips[d.key], data.clip_n[d.key], double(start));
    int64_t prev_end = c != data.clips[d.key] ? (c - 1)->first + (c - 1)->count : 0;
    int64_t room = mode == BTS_MOVE_RIPPLE ? (int64_t(1) << 25) - data.n : 0;
    if (d.kind == Gesture::clip) d.lo = mode == BTS_MOVE_RIPPLE ? prev_end - start : -start, d.hi = data.n - end + room;
    else if (d.edge == start) d.lo = -start, d.hi = mode == BTS_MOVE_RIPPLE ? room : end - 1 - start;
    else d.lo = start + 1 - end, d.hi = data.n - end + room;
}

// ---------------------------------------------------------------------------------------------------------------------
// Header: drag mode, snap, key paint and the visible range

void header(App& app, const Geo& G, const Data& d) {
    float em = ImGui::GetFontSize();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Drag mode", "拖动模式"));
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.15f, 0));
    if (ui::toggle_button(tr("Overwrite", "覆盖"), app.drag_mode == BTS_MOVE_OVERWRITE, ui::Toggle::quiet))
        app.drag_mode = BTS_MOVE_OVERWRITE;
    ui::tip(tr("A drag changes only that key; the record keeps its length.", "拖动只改变这个按键，记录长度不变。"));
    ImGui::SameLine();
    if (ui::toggle_button(tr("Ripple", "波纹"), app.drag_mode == BTS_MOVE_RIPPLE, ui::Toggle::quiet))
        app.drag_mode = BTS_MOVE_RIPPLE;
    ui::tip(tr("A drag inserts or removes frames: every key and every later frame shifts.",
               "拖动插入或删除帧：所有按键和之后的帧一起移动。"));
    ImGui::PopStyleVar();
    ImGui::SameLine(0, em * 0.85f);
    ImGui::Checkbox(tr("Snap", "吸附"), &g.snap);
    ui::tip(tr("Overwrite drags snap to the playhead, markers, events, other keys' clip edges and, zoomed in, the "
               "frames that run a PSI. Hold Alt to drag freely.",
               "覆盖拖动吸附到播放头、标记、事件、其他按键的片段边沿，放大时还吸附到执行 PSI 的帧。按住 Alt 自由拖动。"));
    ImGui::SameLine(0, em * 0.85f);
    if (ui::toggle_button(tr("Key paint", "键盘绘制"), g.paint_armed)) g.paint_armed = !g.paint_armed;
    ui::tip(tr("While on and the Timeline has focus, the arrow keys, Shift and Space you hold are written into every "
               "frame the playhead moves onto (play, or step with the frame keys). One undo step per playback.",
               "开启后，当时间轴有焦点时，按住的方向键、Shift 和空格会写入播放头经过的每一帧（播放或逐帧）。"
               "每次播放为一个撤销步骤。"));

    if (d.n == 0) return;  // no record: no range to show
    char range[160];
    double last = std::min(G.first + G.visible(), double(d.n));
    if (G.zoom >= 1.0) std::snprintf(range, sizeof range, tr("frames %s – %s · zoom %.3g px/frame", "帧 %s – %s · 缩放 %.3g 像素/帧"),
                                     ui::frames(int64_t(G.first)).c_str(), ui::frames(int64_t(last)).c_str(), G.zoom);
    else std::snprintf(range, sizeof range, tr("frames %s – %s · zoom %.3g frames/px", "帧 %s – %s · 缩放 %.3g 帧/像素"),
                       ui::frames(int64_t(G.first)).c_str(), ui::frames(int64_t(last)).c_str(), 1.0 / G.zoom);
    ui::push_mono();
    float w = ImGui::CalcTextSize(range).x;
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(em * 0.5f, ImGui::GetContentRegionAvail().x - w));
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", range);
    ui::pop_font();
}

// ---------------------------------------------------------------------------------------------------------------------
// Hit testing

struct Hit {
    enum Zone { none, label, ruler, lane, bar } zone = none;
    bool states = false;             // on the savestate bar (part of the ruler: a press scrubs)
    int row = -1;
    int64_t frame = 0;
    const bts_clip* clip = nullptr;  // the clip under the mouse (key lanes)
    int64_t edge = -1;               // a clip edge within reach, else -1
    const bts_marker* marker = nullptr;
    bool has_event = false;
    bts_event_info event{};
};

Hit hit_test(const Geo& G, const std::vector<Row>& rows, const Data& d, ImVec2 m) {
    Hit h;
    if (m.y >= G.states_y0 && m.y < G.ruler_y1 && m.x >= G.x0 && m.x < G.x1) h.zone = Hit::ruler, h.states = m.y < G.ruler_y0;
    else if (m.y >= G.bar_y0 && m.y < G.bar_y1 && m.x >= G.x0 && m.x < G.x1) h.zone = Hit::bar;
    for (int i = 0; i < int(rows.size()) && h.zone == Hit::none; ++i)
        if (m.y >= rows[i].y0 && m.y < rows[i].y1) h.row = i, h.zone = m.x < G.x0 ? Hit::label : Hit::lane;
    h.frame = std::clamp<int64_t>(G.frame(std::clamp(m.x, G.x0, G.x1 - 1)), 0, std::max<int64_t>(d.n - 1, 0));
    if (h.zone != Hit::lane) return h;
    const Row& r = rows[size_t(h.row)];
    float reach = 6.0f;
    if (r.lane == Lane::key) {
        const bts_clip* c = ending_after(d.clips[r.key], d.clip_n[r.key], G.at(m.x - reach));
        const bts_clip* end = d.clips[r.key] + d.clip_n[r.key];
        // Clips narrower than 4 px (zoomed out) share pixels with their neighbours: they are not grabbed.
        float best = reach;
        for (const bts_clip* k = c; k != end && G.x(double(k->first)) <= m.x + reach; ++k) {
            float a = G.x(double(k->first)), b = G.x(double(k->first + k->count));
            if (b - a < 4) continue;
            if (m.x >= a && m.x < b) h.clip = k;
            float edge_reach = std::min(reach, (b - a) * 0.3f);  // small clips keep a body to grab
            if (std::fabs(m.x - a) < std::min(best, edge_reach)) best = std::fabs(m.x - a), h.edge = k->first, h.clip = k;
            if (std::fabs(m.x - b) < std::min(best, edge_reach)) best = std::fabs(m.x - b), h.edge = k->first + k->count, h.clip = k;
        }
    } else if (r.lane == Lane::markers) {
        for (int32_t i = 0; i < d.marker_n; ++i)
            if (std::fabs(G.x(double(d.markers[i].frame) + 0.5) - m.x) < reach) h.marker = &d.markers[i];
    } else if (r.lane == Lane::events && d.trace) {
        int64_t ne = bts_trace_event_count(d.trace);
        float best = reach;
        for (int64_t i = first_event(d.trace, G.frame(m.x - reach)); i < ne; ++i) {
            bts_event_info e{};
            bts_trace_event(d.trace, i, &e);
            float dx = std::fabs(G.x(double(e.frame) + 0.5) - m.x);
            if (G.x(double(e.frame)) > m.x + reach) break;
            if (dx < best) best = dx, h.event = e, h.has_event = true;
        }
    }
    return h;
}

uint32_t rows_tracks(const std::vector<Row>& rows, int a, int b) {
    uint32_t t = 0;
    for (int i = std::min(a, b); i <= std::max(a, b); ++i) {
        if (i < 0 || i >= int(rows.size())) continue;
        if (!rows[size_t(i)].bits) return BTS_TRACK_ALL;
        t |= rows[size_t(i)].bits;
    }
    return t;
}

// ---------------------------------------------------------------------------------------------------------------------
// Mouse

void mouse(App& app, Geo& G, const std::vector<Row>& rows, Data& d, bool hovered) {
    ImGuiIO& io = ImGui::GetIO();
    ImVec2 m = io.MousePos;
    Drag& dr = g.drag;
    Hit h = hit_test(G, rows, d, m);

    // Wheel: zoom at the cursor; Shift+wheel or a horizontal wheel scrolls.
    if (hovered && (io.MouseWheel != 0 || io.MouseWheelH != 0)) {
        float wy = io.MouseWheel, wx = io.MouseWheelH;
        if (io.KeyShift) wx += wy, wy = 0;
        if (wx != 0) G.first -= double(wx) * G.visible() * 0.08;
        if (wy != 0) {
            double at = G.at(std::clamp(m.x, G.x0, G.x1));
            G.zoom *= std::pow(1.25, double(wy));
            G.zoom = std::clamp(G.zoom, min_zoom(G, d.n), std::max(kMaxZoom, min_zoom(G, d.n)));
            G.first = at - double(std::clamp(m.x, G.x0, G.x1) - G.x0) / G.zoom;
        }
        clamp_view(G, d.n);
    }
    if (hovered && (h.zone == Hit::ruler || h.zone == Hit::lane)) app.hover(h.frame);

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        dr = Drag{};
        dr.kind = Gesture::pan, dr.press = m, dr.press_first = G.first;
    }

    // Double-click: toggle a key cell, add a marker or rename one.
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && h.zone == Hit::lane && d.n > 0) {
        const Row& r = rows[size_t(h.row)];
        if (r.lane == Lane::key) toggle_cell(app, d, r.key, h.frame);
        else if (r.lane == Lane::markers && h.marker) start_rename(*h.marker);
        else if (r.lane == Lane::markers) add_marker(app, h.frame);
        dr = Drag{};
        dr.kind = Gesture::cancelled;
        d = load(app);
        return;
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && d.n > 0) {
        dr = Drag{};
        dr.press = m, dr.press_first = G.first, dr.press_frame = h.frame, dr.row = h.row, dr.base = app.selection;
        bool shift = io.KeyShift, ctrl = (io.KeyMods & ImGuiMod_Ctrl) != 0;
        const Row* r = h.row >= 0 ? &rows[size_t(h.row)] : nullptr;
        if (h.zone == Hit::ruler) {
            dr.kind = shift ? Gesture::select : Gesture::scrub;
            dr.row = -1;
        } else if (h.zone == Hit::bar) {
            dr.kind = Gesture::bar;
            double frac = double(m.x - G.x0) / double(G.x1 - G.x0) * double(d.n);
            if (frac < G.first || frac > G.first + G.visible()) G.first = frac - G.visible() * 0.5, clamp_view(G, d.n);
            dr.press_first = G.first;
        } else if (h.zone == Hit::label) {
            dr.kind = Gesture::label;
        } else if (h.zone == Hit::lane && r->lane == Lane::key && ctrl && (1u << r->key & BTS_KEYS_EDITABLE)) {
            dr.kind = Gesture::paint, dr.key = r->key, dr.applied = -1;
            dr.paint_on = !(d.frames[h.frame].keys & (1u << r->key));
        } else if (h.zone == Hit::lane && r->lane == Lane::key && !shift && h.clip && (1u << r->key & BTS_KEYS_EDITABLE)) {
            dr.kind = h.edge >= 0 ? Gesture::edge : Gesture::clip;
            dr.key = r->key, dr.clip = *h.clip, dr.edge = h.edge;
        } else if (h.zone == Hit::lane && r->lane == Lane::markers && h.marker && !shift) {
            dr.kind = Gesture::marker, dr.marker = h.marker->id, dr.marker_frame = h.marker->frame;
        } else if (h.zone == Hit::lane) {
            dr.kind = Gesture::select;
        }
        if (dr.kind == Gesture::scrub) app.seek(h.frame);
    }

    if (dr.kind == Gesture::none) return;
    bool down = ImGui::IsMouseDown(dr.kind == Gesture::pan ? ImGuiMouseButton_Middle : ImGuiMouseButton_Left);
    if (dr.kind == Gesture::cancelled) {
        if (!down) dr = Drag{};
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        drag_end(app, dr, false);
        dr = Drag{};
        dr.kind = Gesture::cancelled;
        d = load(app);
        return;
    }
    float dx = m.x - dr.press.x, dy = m.y - dr.press.y;
    if (!dr.moved && dx * dx + dy * dy >= io.MouseDragThreshold * io.MouseDragThreshold) {
        dr.moved = true;
        if (dr.kind == Gesture::clip || dr.kind == Gesture::edge) {
            drag_limits(dr, d, app.drag_mode);
            if (app.drag_mode == BTS_MOVE_OVERWRITE) dr.targets = snap_targets(app, d, G, dr.key);
        }
    }
    int64_t cur = std::clamp<int64_t>(G.frame(m.x), 0, std::max<int64_t>(d.n - 1, 0));

    switch (dr.kind) {
        case Gesture::scrub:
            app.seek(cur);
            // Scrubbing past the edge scrolls the view.
            if (m.x > G.x1) G.first += G.visible() * 0.02;
            if (m.x < G.x0) G.first -= G.visible() * 0.02;
            clamp_view(G, d.n);
            break;
        case Gesture::pan:
            G.first = dr.press_first - double(dx) / G.zoom;
            clamp_view(G, d.n);
            break;
        case Gesture::bar:
            G.first = dr.press_first + double(dx) / double(G.x1 - G.x0) * double(d.n);
            clamp_view(G, d.n);
            break;
        case Gesture::select:
            if (dr.moved) {
                int64_t a = dr.press_frame, b = cur;
                Selection s;
                s.first = std::min(a, b), s.count = std::llabs(b - a) + 1;
                int row_now = h.row >= 0 ? h.row : (m.y < G.ruler_y1 ? 0 : int(rows.size()) - 1);
                s.tracks = dr.row < 0 ? BTS_TRACK_ALL : rows_tracks(rows, dr.row, row_now);
                if (io.KeyShift && !dr.base.empty()) {  // extend: the union of ranges and tracks
                    int64_t e = std::max(s.first + s.count, dr.base.first + dr.base.count);
                    s.first = std::min(s.first, dr.base.first), s.count = e - s.first;
                    s.tracks |= dr.base.tracks;
                }
                app.selection = s;
            }
            break;
        case Gesture::clip:
        case Gesture::edge:
            if (dr.moved) {
                int64_t delta = std::llround(double(dx) / G.zoom);
                if (app.drag_mode == BTS_MOVE_OVERWRITE) {
                    if (dr.kind == Gesture::clip) {
                        int64_t s0 = dr.clip.first + delta, s1 = s0 + dr.clip.count;
                        int64_t a = snap(dr.targets, G, s0) - s0, b = snap(dr.targets, G, s1) - s1;
                        delta += (a && (!b || std::llabs(a) <= std::llabs(b))) ? a : b;
                    } else {
                        delta = snap(dr.targets, G, dr.edge + delta) - dr.edge;
                    }
                }
                drag_apply(app, dr, std::clamp(delta, dr.lo, dr.hi));
                d = load(app);
            }
            break;
        case Gesture::paint:
            drag_apply(app, dr, cur);
            d = load(app);
            break;
        case Gesture::marker:
            if (dr.moved) dr.applied = std::clamp<int64_t>(dr.marker_frame + std::llround(double(dx) / G.zoom), 0, d.n - 1);
            break;
        default: break;
    }

    if (down) return;
    // Released.
    switch (dr.kind) {
        case Gesture::select:
            if (!dr.moved) {
                if (io.KeyShift && dr.row >= 0) {
                    Selection s = dr.base.empty() ? Selection{app.frame, 1, 0} : dr.base;
                    int64_t e = std::max(s.first + s.count, dr.press_frame + 1);
                    s.first = std::min(s.first, dr.press_frame), s.count = e - s.first;
                    s.tracks |= rows_tracks(rows, dr.row, dr.row);
                    app.selection = s;
                } else {
                    app.selection = {};
                    app.seek(dr.press_frame);
                }
            }
            break;
        case Gesture::clip:
        case Gesture::edge:
            if (dr.moved) {
                drag_end(app, dr, true);
            } else {  // a click selects the clip
                app.selection = {dr.clip.first, dr.clip.count, 1u << dr.key};
            }
            break;
        case Gesture::paint: drag_end(app, dr, true); break;
        case Gesture::marker:
            if (dr.moved && dr.applied != dr.marker_frame) {
                for (int32_t i = 0; i < d.marker_n; ++i)
                    if (d.markers[i].id == dr.marker)
                        app.edited(bts_marker_update(app.project, dr.marker, dr.applied, nullptr, d.markers[i].colour), "move marker");
            } else if (!dr.moved) {
                app.seek(dr.marker_frame);
            }
            break;
        case Gesture::label:
            if (!dr.moved && dr.row >= 0) {
                const Row& r = rows[size_t(dr.row)];
                if (r.lane == Lane::more || (r.lane == Lane::key && r.key == 6)) g.more_keys = !g.more_keys;
                else if (r.bits) app.selection = {0, d.n, r.bits};
            }
            break;
        default: break;
    }
    dr = Drag{};
    d = load(app);
}

// ---------------------------------------------------------------------------------------------------------------------
// Context menu

void context_menu(App& app, const Data& d, Geo& G) {
    if (!ImGui::BeginPopup("##timeline_menu")) return;
    const Selection sel = app.selection;
    int64_t at = g.menu_frame;
    int64_t clip_frames = 0;
    uint32_t clip_tracks = 0;
    float clip_delta = 0;
    bts_clipboard_info(app.project, &clip_frames, &clip_tracks, &clip_delta);
    std::string where = tr(" at frame ", "，帧 ") + ui::frames(at);

    if (g.menu_key >= 0) {
        char buf[160];
        std::snprintf(buf, sizeof buf, tr("%s clip %s – %s", "%s 片段 %s – %s"), tr(kKeyDefs[g.menu_key].en, kKeyDefs[g.menu_key].zh),
                      ui::frames(g.menu_clip.first).c_str(), ui::frames(g.menu_clip.first + g.menu_clip.count - 1).c_str());
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", buf);
        if (ImGui::MenuItem(tr("Select clip", "选择片段"))) app.selection = {g.menu_clip.first, g.menu_clip.count, 1u << g.menu_key};
        if (ImGui::MenuItem(tr("Release clip", "松开片段")))
            app.edited(bts_edit_set_keys(app.project, app.record, g.menu_clip.first, g.menu_clip.count, 1u << g.menu_key, 0),
                       "release clip");
        ImGui::Separator();
    }
    bool has = !sel.empty();
    if (ImGui::MenuItem(tr("Cut", "剪切"), "Ctrl+X", false, has)) copy(app, true);
    if (ImGui::MenuItem(tr("Copy", "复制"), "Ctrl+C", false, has)) copy(app, false);
    std::string p1 = tr("Paste over", "覆盖粘贴") + where, p2 = tr("Paste inserting", "插入粘贴") + where;
    if (ImGui::MenuItem(p1.c_str(), nullptr, false, clip_frames > 0)) paste(app, at, BTS_MOVE_OVERWRITE);
    if (ImGui::MenuItem(p2.c_str(), nullptr, false, clip_frames > 0)) paste(app, at, BTS_MOVE_RIPPLE);
    if (ImGui::MenuItem(tr("Release selected keys", "松开所选按键"), "Delete", false, has && (sel.tracks & BTS_KEYS_EDITABLE)))
        app.edited(bts_edit_set_keys(app.project, app.record, sel.first, sel.count, sel.tracks & BTS_KEYS_EDITABLE, 0),
                   "release keys");
    if (ImGui::MenuItem(tr("Delete frames", "删除帧"), "Shift+Delete", false, has)) erase(app, true);
    if (ImGui::BeginMenu(tr("Insert frames", "插入帧"))) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        ImGui::InputInt("##count", &g.insert_count);
        g.insert_count = std::clamp(g.insert_count, 1, 1 << 20);
        std::string label = tr("Insert before frame ", "插入到帧之前 ") + ui::frames(at);
        if (ImGui::MenuItem(label.c_str()))
            app.edited(bts_edit_insert_frames(app.project, app.record, at, g.insert_count, nullptr), "insert frames");
        ImGui::EndMenu();
    }
    // The rate of the selection, or of the rate run under the mouse.
    int64_t rf = sel.first, rc = sel.count;
    if (!has)
        if (const bts_rate_run* r = run_at(d, at)) rf = r->first, rc = r->count;
    std::string rate_menu = std::string(tr("Change rate…", "修改速率…")) + " (" + ui::frames(rc) + tr(" frames)", " 帧)");
    if (ImGui::MenuItem(rate_menu.c_str(), nullptr, false, rc > 0)) {
        g.rate_open = true, g.rate_first = rf, g.rate_count = rc;
        g.previewed_mode = -1;
    }
    ImGui::Separator();
    if (g.menu_marker) {
        for (int32_t i = 0; i < d.marker_n; ++i) {
            if (d.markers[i].id != g.menu_marker) continue;
            if (ImGui::MenuItem(tr("Rename marker…", "重命名标记…"))) start_rename(d.markers[i]);
            if (ImGui::MenuItem(tr("Delete marker", "删除标记"))) app.edited(bts_marker_remove(app.project, g.menu_marker), "remove marker");
        }
    } else if (ImGui::MenuItem((tr("Add marker", "添加标记") + where).c_str())) {
        add_marker(app, at);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Select all", "全选"), "Ctrl+A")) app.selection = {0, d.n, BTS_TRACK_ALL};
    if (ImGui::MenuItem(tr("Zoom to selection", "缩放到选区"), "F", false, has)) zoom_to(G, d.n, sel.first, sel.count);
    if (ImGui::MenuItem(tr("Zoom to fit", "缩放到整个记录"), has ? nullptr : "F")) zoom_to(G, d.n, 0, d.n);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Drag mode: overwrite", "拖动模式：覆盖"), nullptr, app.drag_mode == BTS_MOVE_OVERWRITE))
        app.drag_mode = BTS_MOVE_OVERWRITE;
    if (ImGui::MenuItem(tr("Drag mode: ripple", "拖动模式：波纹"), nullptr, app.drag_mode == BTS_MOVE_RIPPLE))
        app.drag_mode = BTS_MOVE_RIPPLE;
    ImGui::EndPopup();
}

// The change-rate dialog's report (design 7.2): the core's dry run, which leaves the record as it is. Asked once per
// choice.
void preview_rate(App& app) {
    g.previewed_to = g.rate_to, g.previewed_mode = g.rate_mode;
    g.preview = {};
    g.preview_ok = app.check(bts_edit_rate_report(app.project, app.record, g.rate_first, g.rate_count, g.rate_to,
                                                  g.rate_mode, &g.preview),
                             "rate preview");
}

void rate_dialog(App& app, const Data& d) {
    if (g.rate_open) ImGui::OpenPopup("###change_rate"), g.rate_open = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    std::string title = std::string(tr("Change rate", "修改速率")) + " · " + tr("frames ", "帧 ") + ui::frames(g.rate_first) +
                        " – " + ui::frames(g.rate_first + g.rate_count - 1) + "###change_rate";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    float em = ImGui::GetFontSize();
    const bts_rate_run* run = run_at(d, g.rate_first);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("From", "从"));
    ImGui::SameLine();
    ui::push_mono();
    ImGui::Text("%g fps", run ? std::round(fps_of(run->delta_ms) * 100) / 100 : 0.0);
    ui::pop_font();
    ImGui::SameLine();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("to", "到"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em * 13);
    if (ImGui::BeginCombo("##to", ui::rate_label(g.rate_to).c_str())) {
        for (int fps : ui::kRates)
            if (ImGui::Selectable(ui::rate_label(fps).c_str(), fps == g.rate_to)) g.rate_to = fps;
        ImGui::EndCombo();
    }
    if (ImGui::RadioButton(tr("Keep frames", "保持帧数"), g.rate_mode == BTS_RATE_KEEP_FRAMES)) g.rate_mode = BTS_RATE_KEEP_FRAMES;
    ui::note(tr("Key runs keep their frame counts; game time changes.", "按键片段保持帧数；游戏时间改变。"));
    if (ImGui::RadioButton(tr("Keep game time", "保持游戏时间"), g.rate_mode == BTS_RATE_KEEP_GAME_TIME))
        g.rate_mode = BTS_RATE_KEEP_GAME_TIME;
    ui::note(tr("Key edges move to the nearest frame of the new rate (lossy when the rate drops).",
                "按键边沿移到新速率最近的帧（降低速率时有损）。"));
    if (g.previewed_to != g.rate_to || g.previewed_mode != g.rate_mode) preview_rate(app);

    const bts_rate_report& r = g.preview;
    if (g.preview_ok && ImGui::BeginTable("##report", 2, ImGuiTableFlags_SizingFixedFit, ImVec2(em * 22, 0))) {
        auto row = [](const char* label, const std::string& value, uint32_t colour = ui::col::text) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", label);
            ImGui::TableNextColumn();
            ui::push_mono();
            ImGui::TextColored(ui::col::vec(colour), "%s", value.c_str());
            ui::pop_font();
        };
        char buf[64];
        row(tr("Frames", "帧数"), ui::frames(r.old_frames) + " → " + ui::frames(r.new_frames));
        row(tr("Game time", "游戏时间"), ui::seconds(r.old_time_ms) + " → " + ui::seconds(r.new_time_ms));
        std::snprintf(buf, sizeof buf, tr("%d of %d", "%d / %d"), r.edges_moved, r.edges);
        row(tr("Key edges moved", "移动的按键边沿"), buf, r.edges_moved ? ui::col::warn : ui::col::text);
        row(tr("Key edges lost", "丢失的按键边沿"), std::to_string(r.edges_lost), r.edges_lost ? ui::col::error : ui::col::text);
        std::snprintf(buf, sizeof buf, "%.3f ms", r.max_shift_ms);
        row(tr("Largest move", "最大移动"), buf);
        std::snprintf(buf, sizeof buf, tr("≈ %d frames", "约 %d 帧"), kSettleFrames);
        row(tr("Delta smoothing settles", "delta 平滑稳定"), buf);
        ImGui::EndTable();
    }
    ImGui::PushTextWrapPos(em * 22);
    ui::note((tr("The trajectory after frame ", "帧 ") + ui::frames(g.rate_first) +
              tr(" changes. The range is simulated again when you apply.", " 之后的轨迹会改变。应用后会重新模拟这一段。"))
                 .c_str());
    ImGui::PopTextWrapPos();
    float bw = em * 6;
    if (ImGui::Button(tr("Cancel", "取消"), ImVec2(bw, 0))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ui::col::vec(ui::col::accent));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::col::vec(0xf0b848));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::on_accent));
    if (ImGui::Button(tr("Apply", "应用"), ImVec2(bw, 0))) {
        set_rate(app, g.rate_first, g.rate_count, g.rate_to, g.rate_mode);
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::EndPopup();
}

void popups(App& app, const Data& d) {
    rate_dialog(app, d);
    if (g.paste_ask) ImGui::OpenPopup("###paste_rate"), g.paste_ask = false;
    ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    std::string title = std::string(tr("Paste at another rate", "以不同速率粘贴")) + "###paste_rate";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        int64_t frames = 0;
        uint32_t tracks = 0;
        float from = 0;
        bts_clipboard_info(app.project, &frames, &tracks, &from);
        const bts_rate_run* r = run_at(d, g.paste_at);
        char buf[200];
        std::snprintf(buf, sizeof buf, tr("The clipboard holds %s frames at %g fps; frame %s runs at %g fps.",
                                          "剪贴板中有 %s 帧，速率 %g fps；帧 %s 的速率是 %g fps。"),
                      ui::frames(frames).c_str(), std::round(fps_of(from) * 100) / 100, ui::frames(g.paste_at).c_str(),
                      r ? std::round(fps_of(r->delta_ms) * 100) / 100 : 0.0);
        ImGui::TextUnformatted(buf);
        float bw = ImGui::GetFontSize() * 8;
        auto go = [&](int rate_mode) {
            bts_rate_report rep{};
            if (app.edited(bts_edit_paste(app.project, app.record, g.paste_at, g.paste_mode, rate_mode, &rep), "paste") &&
                rate_mode == BTS_RATE_KEEP_GAME_TIME) {
                std::snprintf(buf, sizeof buf, tr("pasted keeping game time: %d of %d key edges moved (at most %.3f ms), %d lost",
                                                  "按游戏时间粘贴：%d / %d 个按键边沿移动（最多 %.3f 毫秒），丢失 %d 个"),
                              rep.edges_moved, rep.edges, rep.max_shift_ms, rep.edges_lost);
                app.log_line(rep.edges_lost ? 2 : 1, buf);
            }
            ImGui::CloseCurrentPopup();
        };
        if (ImGui::Button(tr("Keep frames", "保持帧数"), ImVec2(bw, 0))) go(BTS_RATE_KEEP_FRAMES);
        ImGui::SameLine();
        if (ImGui::Button(tr("Keep game time", "保持游戏时间"), ImVec2(bw, 0))) go(BTS_RATE_KEEP_GAME_TIME);
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"), ImVec2(bw, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (g.rename_open) ImGui::OpenPopup("###marker_name"), g.rename_open = false;
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Marker", "标记")) + "###marker_name";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
        bool enter = ImGui::InputText("##name", g.rename_buf, sizeof g.rename_buf, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::Button("OK", ImVec2(ImGui::GetFontSize() * 6, 0)) || enter) {
            for (int32_t i = 0; i < d.marker_n; ++i)
                if (d.markers[i].id == g.rename)
                    app.edited(bts_marker_update(app.project, g.rename, d.markers[i].frame, g.rename_buf, d.markers[i].colour),
                               "rename marker");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"), ImVec2(ImGui::GetFontSize() * 6, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Keyboard: edit shortcuts, and key paint (the held keys go into each frame the playhead moves onto)

void keyboard(App& app, Data& d, Geo& G, bool focused) {
    if (focused && !ImGui::GetIO().WantTextInput && d.n > 0) {
        const Selection sel = app.selection;
        bool has = !sel.empty();
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_C)) copy(app, false);
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_X)) copy(app, true);
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_V)) paste(app, app.frame, BTS_MOVE_OVERWRITE);
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_V)) paste(app, app.frame, BTS_MOVE_RIPPLE);
        if (ImGui::Shortcut(ImGuiKey_Delete)) erase(app, false);
        if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_Delete)) erase(app, true);
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A)) app.selection = {0, d.n, BTS_TRACK_ALL};
        if (ImGui::Shortcut(ImGuiKey_M)) toggle_marker(app, d, app.frame);
        if (ImGui::Shortcut(ImGuiKey_F)) has ? zoom_to(G, d.n, sel.first, sel.count) : zoom_to(G, d.n, 0, d.n);
        if (g.drag.kind == Gesture::none && ImGui::Shortcut(ImGuiKey_Escape)) app.selection = {};
        d = load(app);
    }

    // Key paint. Shift is a paint key, but the shell's step and play shortcuts want their exact modifiers, so with Shift
    // held the Timeline takes those keys itself.
    bool on = g.paint_armed && focused && !ImGui::GetIO().WantTextInput && d.n > 0;
    app.paint_takes_keys = on;  // Space and the arrows are painted, not shortcuts (Space is Play / pause by default)
    if (on && ImGui::GetIO().KeyShift) {
        for (const char* action : {"prev", "next", "play", "play_alt"}) {
            ImGuiKeyChord c = shell::key_chord(action);
            const bool toggles = std::strncmp(action, "play", 4) == 0;
            if (!c || (c & ImGuiMod_Mask_) || shell::is_paint_key(c) || !ImGui::IsKeyPressed(ImGuiKey(c), !toggles)) continue;
            if (toggles) app.toggle_play();
            else app.step(action[0] == 'n' ? 1 : -1);
        }
    }
    int64_t f = app.frame;
    if (on && g.paint_last >= 0 && f > g.paint_last && f - g.paint_last <= 4096) {
        uint32_t held = 0;
        if (ImGui::IsKeyDown(ImGuiKey_UpArrow)) held |= BTS_KEY_UP;
        if (ImGui::IsKeyDown(ImGuiKey_DownArrow)) held |= BTS_KEY_DOWN;
        if (ImGui::IsKeyDown(ImGuiKey_LeftArrow)) held |= BTS_KEY_LEFT;
        if (ImGui::IsKeyDown(ImGuiKey_RightArrow)) held |= BTS_KEY_RIGHT;
        if (ImGui::GetIO().KeyShift) held |= BTS_KEY_SHIFT;
        if (ImGui::IsKeyDown(ImGuiKey_Space)) held |= BTS_KEY_SPACE;
        if (app.playing && !g.paint_group) g.paint_group = app.check(bts_edit_begin(app.project, tr("key paint", "键盘绘制")), "key paint");
        app.edited(bts_edit_set_keys(app.project, app.record, g.paint_last + 1, f - g.paint_last, kPaintBits, held), "key paint");
        d = load(app);
    }
    g.paint_last = on ? f : -1;
    if (g.paint_group && (!on || !app.playing)) {
        app.edited(bts_edit_end(app.project), "key paint");
        g.paint_group = false;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing

void draw_ruler(ImDrawList* dl, const Geo& G, const Data& d) {
    dl->AddLine(ImVec2(G.x0, G.ruler_y1 - 0.5f), ImVec2(G.x1, G.ruler_y1 - 0.5f), ui::col::rgb(ui::col::field_hover));
    // Ticks every 1, 2 or 5 x 10^k frames, labels at least 5 em apart and never closer than the widest is wide.
    const float size = ImGui::GetFontSize() * 0.85f;
    const float widest = ui::font_mono()->CalcTextSizeA(size, FLT_MAX, 0, ui::frames(d.n).c_str()).x;
    double raw = std::max(ImGui::GetFontSize() * 5.0f, widest + size) / G.zoom, step = 1;
    while (step < raw) {
        if (step * 2 >= raw) { step *= 2; break; }
        if (step * 5 >= raw) { step *= 5; break; }
        step *= 10;
    }
    double minor = step / (std::fmod(step, 5.0) == 0 ? 5 : 2);
    if (minor < 1 || minor * G.zoom < size * 0.45f) minor = step;
    double last = std::min(G.first + G.visible(), double(d.n));
    for (double f = std::floor(G.first / minor) * minor; f <= last; f += minor) {
        float x = G.x(f);
        if (x < G.x0) continue;
        bool major = std::fmod(f, step) == 0;
        dl->AddLine(ImVec2(x, G.ruler_y1 - (major ? size * 0.55f : size * 0.3f)), ImVec2(x, G.ruler_y1),
                    ui::col::rgb(major ? ui::col::dim : ui::col::faint));
        if (!major) continue;
        std::string t = ui::frames(int64_t(f));
        dl->AddText(ui::font_mono(), size, ImVec2(x + size * 0.22f, G.ruler_y0 + 1), ui::col::rgb(ui::col::dim), t.c_str());
    }
}

void draw_label(ImDrawList* dl, const Geo& G, const Row& r) {
    float em = ImGui::GetFontSize(), cy = (r.y0 + r.y1) * 0.5f, ix = G.left + em * 0.7f, tx = G.left + em * 1.6f;
    ImU32 bright = ui::col::rgb(ui::col::bright), soft = ui::col::rgb(ui::col::soft);
    const char* name = "";
    switch (r.lane) {
        case Lane::markers:
            dl->AddQuadFilled(ImVec2(ix, cy - em * 0.35f), ImVec2(ix + em * 0.35f, cy), ImVec2(ix, cy + em * 0.35f),
                              ImVec2(ix - em * 0.35f, cy), bright);
            name = tr("Markers", "标记");
            break;
        case Lane::events:
            dl->AddText(ImVec2(ix - em * 0.12f, cy - em * 0.5f), bright, "!");
            name = tr("Events", "事件");
            break;
        case Lane::rate:
            dl->AddCircle(ImVec2(ix, cy), em * 0.36f, bright, 0, 1.3f);
            dl->AddLine(ImVec2(ix, cy), ImVec2(ix, cy - em * 0.24f), bright, 1.3f);
            dl->AddLine(ImVec2(ix, cy), ImVec2(ix + em * 0.18f, cy), bright, 1.3f);
            name = tr("Rate", "速率");
            break;
        case Lane::more: name = "▸ Q · Esc · Enter"; break;
        case Lane::key: {
            static const ui::Icon arrows[] = {ui::Icon::up, ui::Icon::down, ui::Icon::left, ui::Icon::right};
            if (r.key < 4) ui::draw_icon(dl, arrows[r.key], ImVec2(ix, cy), em * 0.7f, bright);
            else if (r.key == 4) dl->AddText(ImVec2(ix - em * 0.3f, cy - em * 0.5f), bright, "⇧");
            else if (r.key == 5) dl->AddText(ImVec2(ix - em * 0.3f, cy - em * 0.5f), bright, "␣");
            name = r.key == 6 ? "▾ Q" : tr(kKeyDefs[r.key].en, kKeyDefs[r.key].zh);
            if (r.key == 6) tx = G.left + em * 0.3f;
            break;
        }
    }
    dl->AddText(ImVec2(tx, cy - em * 0.5f), soft, name);
}

void draw_key_lane(ImDrawList* dl, const Geo& G, const Data& d, const Row& r, const Selection& sel) {
    float y0 = r.y0 + 3, y1 = r.y1 - 3;
    float size = ImGui::GetFontSize() * 0.8f;
    bool sel_track = !sel.empty() && (sel.tracks & r.bits);
    auto draw = [&](int key, uint32_t colour, float ya, float yb) {
        visible_clips(d.clips[key], d.clip_n[key], G, [&](float a, float b, const bts_clip* c) {
            a = std::max(a, G.x0 - 4), b = std::min(b, G.x1 + 4);
            if (!c || b - a < 4) {
                dl->AddRectFilled(ImVec2(a, ya), ImVec2(b, yb), ui::col::rgb(colour));
                return;
            }
            bool picked = sel_track && c->first >= sel.first && c->first + c->count <= sel.first + sel.count;
            dl->AddRectFilled(ImVec2(a, ya), ImVec2(b, yb), ui::col::rgb(colour), 3.0f);
            if (picked) dl->AddRect(ImVec2(a, ya), ImVec2(b, yb), IM_COL32_WHITE, 3.0f, 1.5f);
            std::string n = ui::frames(c->count);
            float w = ui::font_mono()->CalcTextSizeA(size, 1e9f, 0, n.c_str()).x;
            if (b - a > w + 8 && yb - ya >= size)
                dl->AddText(ui::font_mono(), size, ImVec2(a + 4, (ya + yb - size) * 0.5f), ui::col::rgb(ui::col::on_accent, 200),
                            n.c_str());
        });
    };
    if (r.lane == Lane::key) {
        draw(r.key, kKeyDefs[r.key].colour, y0, y1);
    } else {  // Q, Esc and Enter collapsed: thin bars, one per key
        float h = (y1 - y0) / 3;
        for (int k = 6; k < 9; ++k) draw(k, kMisc, y0 + h * float(k - 6) + 0.5f, y0 + h * float(k - 5) - 0.5f);
    }
    // Frame cells when zoomed in.
    if (G.zoom >= 8)
        for (double f = std::ceil(G.first); f < G.first + G.visible() && f <= double(d.n); f += 1)
            dl->AddLine(ImVec2(G.x(f), r.y1 - 3), ImVec2(G.x(f), r.y1), ui::col::rgb(ui::col::border));
}

void draw_rate_lane(ImDrawList* dl, const Geo& G, const Data& d, const Row& r) {
    float y0 = r.y0 + 3, y1 = r.y1 - 3;
    const bts_rate_run* end = d.runs + d.run_n;
    double last = G.first + G.visible();
    for (const bts_rate_run* it = ending_after(d.runs, d.run_n, G.first); it != end && double(it->first) < last; ++it) {
        float a = std::max(G.x(double(it->first)), G.x0 - 2), b = std::min(G.x(double(it->first + it->count)), G.x1 + 2);
        if (b - a < 3) {  // runs narrower than 3 px: one hatched span for all of them
            const bts_rate_run* j = it;
            while (j + 1 != end && G.x(double((j + 1)->first + (j + 1)->count)) - G.x(double((j + 1)->first)) < 3 &&
                   double((j + 1)->first) < last)
                ++j;
            b = std::min(G.x(double(j->first + j->count)), G.x1 + 2);
            dl->AddRectFilled(ImVec2(a, y0), ImVec2(std::max(b, a + 1), y1), ui::col::rgb(ui::col::warn_bg));
            hatch(dl, ImVec2(a, y0), ImVec2(std::max(b, a + 1), y1), ui::col::rgb(ui::col::warn, 90), 5);
            it = j;
            continue;
        }
        bool odd = (it - d.runs) % 2;
        dl->AddRectFilled(ImVec2(a, y0), ImVec2(b, y1), ui::col::rgb(odd ? 0x262b33 : 0x2c313a), 3.0f);
        dl->AddRect(ImVec2(a, y0), ImVec2(b, y1), ui::col::rgb(0x4a5160), 3.0f);
        if (it != d.runs) {  // the delta smoothing settles over the first frames after a change
            float s1 = std::min(G.x(double(it->first + std::min<int64_t>(kSettleFrames, it->count))), b);
            dl->AddRectFilled(ImVec2(a + 1, y1 - 3), ImVec2(s1, y1 - 1), ui::col::rgb(ui::col::warn, 160));
        }
        double fps = fps_of(it->delta_ms);
        double per = fps >= 132 ? fps / 132 : 132 / fps;
        bool whole = std::fabs(per - std::round(per)) < 1e-4;
        std::string label = ui::rate_label(std::round(fps * 100) / 100);
        char shortl[24];
        std::snprintf(shortl, sizeof shortl, "%g", std::round(fps * 100) / 100);
        float size = ImGui::GetFontSize() * 0.85f, x = std::max(a, G.x0) + 3;
        const char* text = text_w(size, label.c_str()) + 14 < b - x ? label.c_str() : text_w(size, shortl) + 14 < b - x ? shortl : nullptr;
        if (text) tag(dl, x, y0, y1, text, whole ? ui::col::soft : ui::col::warn);
    }
}

void draw_events(ImDrawList* dl, const Geo& G, const Data& d, const Row& r) {
    if (!d.trace) return;
    double last = G.first + G.visible();
    int64_t ne = bts_trace_event_count(d.trace);
    float right = -1e9f;
    for (int64_t i = first_event(d.trace, int64_t(std::floor(G.first))); i < ne; ++i) {
        bts_event_info e{};
        bts_trace_event(d.trace, i, &e);
        if (double(e.frame) >= last) break;
        uint32_t colour = ui::event_colour(e.kind);
        float x = G.x(double(e.frame) + 0.5), alpha = e.stale ? 0.45f : 1.0f;
        dl->AddLine(ImVec2(x, r.y0 + 2), ImVec2(x, r.y1 - 2), ui::col::rgb(colour, uint32_t(255 * alpha)), 2.0f);
        // The label stops before the next event's line: cut with "…", or left out when less than 3 em is left (the
        // tooltip names every event). Events on the same pixel share the first one's label.
        float next = 1e9f;
        for (int64_t j = i + 1; j < ne; ++j) {
            bts_event_info n{};
            if (bts_trace_event(d.trace, j, &n) != BTS_OK) break;
            if (float nx = G.x(double(n.frame) + 0.5); nx > x + 1) {
                next = nx;
                break;
            }
        }
        float at = x + 3, room = next - at - 3;
        if (at > right + 6 && room >= ImGui::GetFontSize() * 3)
            right = tag(dl, at, r.y0 + 2, r.y1 - 2, event_text(e).c_str(), colour, alpha, room);
    }
    // PSI frames, zoomed in.
    if (G.zoom >= 6)
        for (int64_t f = std::max<int64_t>(int64_t(G.first), 0); double(f) < last && f < d.ti.frames; ++f) {
            bts_trace_record rec{};
            if (bts_trace_frame(d.trace, f, &rec) != BTS_OK || rec.psis_this_frame == 0) continue;
            float x = G.x(double(f));
            dl->AddTriangleFilled(ImVec2(x, r.y1 - 1), ImVec2(x + 4, r.y1 - 1), ImVec2(x, r.y1 - 5), ui::col::rgb(ui::col::faint));
        }
}

void draw_markers(ImDrawList* dl, const Geo& G, const Data& d, const Row& r) {
    float right = -1e9f, h = (r.y1 - r.y0) * 0.28f, cy = (r.y0 + r.y1) * 0.5f;
    for (int32_t i = 0; i < d.marker_n; ++i) {
        const bts_marker& m = d.markers[i];
        int64_t f = g.drag.kind == Gesture::marker && g.drag.moved && g.drag.marker == m.id ? g.drag.applied : m.frame;
        float x = G.x(double(f) + 0.5);
        if (x < G.x0 - 200 || x > G.x1) continue;
        uint32_t c = m.colour ? m.colour : kMarkerColour;
        dl->AddQuadFilled(ImVec2(x, cy - h), ImVec2(x + h, cy), ImVec2(x, cy + h), ImVec2(x - h, cy), ui::col::rgb(c));
        if (x + h + 2 > right + 6) right = tag(dl, x + h + 2, r.y0 + 2, r.y1 - 2, m.name, c);
    }
}

// The savestate bar. Null when it is not shown: no session, savestates not in use for the record (off for the session,
// an engine or backend that keeps none, off for the record after a fault), or no trace yet.
const std::vector<int64_t>* held_states(App& app, const Data& d) {
    State::Held& h = g.held;
    bts_savestate_info i{};
    i.struct_size = sizeof i;
    bts_record_info ri{};
    if (!app.session || !app.record || !d.trace || bts_session_savestates(app.session, app.record, &i) != BTS_OK ||
        !i.enabled || bts_record_info_get(app.project, app.record, &ri) != BTS_OK) {
        h = State::Held{};
        return nullptr;
    }
    // The list moves with the states held and with every edit (the core leaves out the states an edit made stale).
    if (h.session != app.session || h.record != app.record || h.version != ri.version || h.states != i.states ||
        h.oldest != i.oldest_frame || h.newest != i.newest_frame) {
        h.session = app.session, h.record = app.record, h.version = ri.version;
        h.states = i.states, h.oldest = i.oldest_frame, h.newest = i.newest_frame;
        int32_t n = 0;
        h.frames.resize(size_t(std::max(i.states, 0)) + 16);
        if (bts_session_savestate_frames(app.session, app.record, h.frames.data(), int32_t(h.frames.size()), &n) != BTS_OK)
            n = 0;
        if (n > int32_t(h.frames.size())) {  // more than the info counted (a state taken between the two calls)
            h.frames.resize(size_t(n));
            if (bts_session_savestate_frames(app.session, app.record, h.frames.data(), n, &n) != BTS_OK) n = 0;
        }
        h.frames.resize(size_t(std::clamp<int32_t>(n, 0, int32_t(h.frames.size()))));
    }
    return &h.frames;
}

// Where an edit at a frame would start from. Before the trace's valid frames: from the newest state at or before it
// (green), else from the record's start (red). Past them: while a run is due or playing, frames it has not reached
// (red, filling in as it plays); after a run that ended early (game over, cancelled), nothing.
struct StatesAt {
    int64_t valid = 0;
    bool pending = false;
};
StatesAt states_at(const Data& d) {
    StatesAt a;
    a.valid = std::clamp<int64_t>(d.ti.valid_frames, 0, d.n);
    a.pending = d.ti.state == BTS_TRACE_RUNNING || d.ti.state == BTS_TRACE_STALE;
    return a;
}

void draw_states(ImDrawList* dl, const Geo& G, const Data& d, const std::vector<int64_t>& held) {
    const StatesAt at = states_at(d);
    const int64_t first = held.empty() ? at.valid : std::min(held.front(), at.valid);
    const float y0 = G.states_y0, y1 = G.states_y1;
    auto span = [&](int64_t a, int64_t b, ImU32 colour) {  // one rectangle per run of one colour
        float xa = std::max(G.x(double(a)), G.x0), xb = std::min(G.x(double(b)), G.x1);
        if (xb > xa) dl->AddRectFilled(ImVec2(xa, y0), ImVec2(xb, y1), colour);
    };
    span(0, d.n, ui::col::rgb(ui::col::field));
    span(0, first, ui::col::rgb(kStateRed));
    span(first, at.valid, ui::col::rgb(kStateGreen));
    if (at.pending) span(at.valid, d.n, ui::col::rgb(kStateRed));
    // Each state's own frame, when the states in view are at least a few pixels apart.
    auto lo = std::lower_bound(held.begin(), held.end(), int64_t(std::floor(G.first)));
    auto hi = std::upper_bound(held.begin(), held.end(), int64_t(std::ceil(G.first + G.visible())));
    if (lo != held.begin()) --lo;
    if (hi != held.end()) ++hi;
    double gap = 1e18;
    for (auto it = lo; it != hi && std::next(it) != hi; ++it) gap = std::min(gap, double(*std::next(it) - *it));
    if (gap * G.zoom < ImGui::GetFontSize() * 0.3f) return;
    const float w = std::max(1.0f, ImGui::GetFontSize() * 0.1f);
    for (auto it = lo; it != hi; ++it) {
        if (*it >= at.valid) break;
        float xa = G.x(double(*it)), xb = std::max(G.x(double(*it + 1)), xa + w);
        if (xb > G.x0 && xa < G.x1)
            dl->AddRectFilled(ImVec2(std::max(xa, G.x0), y0), ImVec2(std::min(xb, G.x1), y1), ui::col::rgb(kStateMark));
    }
}

void states_tooltip(const Data& d, const std::vector<int64_t>& held, int64_t f) {
    const StatesAt at = states_at(d);
    auto it = std::upper_bound(held.begin(), held.end(), f);
    const int64_t s = it == held.begin() ? -1 : *std::prev(it);
    char head[96], buf[256];
    std::snprintf(head, sizeof head, tr("Frame %s", "第 %s 帧"), ui::frames(f).c_str());
    if (f < at.valid && s >= 0)
        std::snprintf(buf, sizeof buf, tr("Savestate at frame %s: an edit here continues from it.",
                                          "第 %s 帧的即时存档：在这里编辑会从它继续。"),
                      ui::frames(s).c_str());
    else if (f < at.valid)
        std::snprintf(buf, sizeof buf, "%s",
                      tr("No savestate before this frame: an edit here replays the record from its start.",
                         "这一帧之前没有即时存档：在这里编辑会从头重新模拟这个记录。"));
    else if (at.pending)
        std::snprintf(buf, sizeof buf, "%s", tr("The simulation has not reached this frame yet.", "模拟还没有到达这一帧。"));
    else
        std::snprintf(buf, sizeof buf, "%s", tr("The last run ended before this frame.", "上一次模拟在这一帧之前就结束了。"));
    ImGui::SetTooltip("%s\n%s", head, buf);
}

void tooltip(const std::vector<Row>& rows, const Data& d, const Hit& h) {
    char buf[256];
    if (h.zone == Hit::ruler && h.states && g.held.session) return states_tooltip(d, g.held.frames, h.frame);
    if (h.zone == Hit::ruler) {
        std::snprintf(buf, sizeof buf, tr("frame %s · %s", "帧 %s · %s"), ui::frames(h.frame).c_str(),
                      ui::seconds(game_ms(d, 0, h.frame + 1)).c_str());
        return ImGui::SetTooltip("%s", buf);
    }
    if (h.zone != Hit::lane) return;
    const Row& r = rows[size_t(h.row)];
    if (r.lane == Lane::key && h.clip) {
        std::snprintf(buf, sizeof buf, tr("%s · frames %s – %s · %s frames · %s", "%s · 帧 %s – %s · %s 帧 · %s"),
                      tr(kKeyDefs[r.key].en, kKeyDefs[r.key].zh), ui::frames(h.clip->first).c_str(),
                      ui::frames(h.clip->first + h.clip->count - 1).c_str(), ui::frames(h.clip->count).c_str(),
                      ui::seconds(game_ms(d, h.clip->first, h.clip->count)).c_str());
        ImGui::SetTooltip("%s%s", buf,
                          h.edge >= 0 ? tr("\nDrag to move this edge", "\n拖动以移动这个边沿") : tr("\nDrag to move the clip", "\n拖动以移动片段"));
    } else if (r.lane == Lane::rate) {
        if (const bts_rate_run* run = run_at(d, h.frame)) {
            std::snprintf(buf, sizeof buf, tr("%s · %.7g ms · frames %s – %s", "%s · %.7g 毫秒 · 帧 %s – %s"),
                          ui::rate_label(std::round(fps_of(run->delta_ms) * 100) / 100).c_str(), double(run->delta_ms),
                          ui::frames(run->first).c_str(), ui::frames(run->first + run->count - 1).c_str());
            ImGui::SetTooltip("%s%s", buf,
                              run != d.runs && h.frame < run->first + kSettleFrames
                                  ? tr("\nThe delta smoothing settles over about 6 frames after a rate change.",
                                       "\n速率改变后，delta 平滑大约需要 6 帧才稳定。")
                                  : "");
        }
    } else if (r.lane == Lane::events && h.has_event) {
        std::snprintf(buf, sizeof buf, tr("%s · frame %s (event %s)%s", "%s · 帧 %s（事件 %s）%s"), event_text(h.event).c_str(),
                      ui::frames(h.event.frame).c_str(), ui::frames(h.event.frame + 1).c_str(),
                      h.event.stale ? tr(" · stale", " · 已过期") : "");
        ImGui::SetTooltip("%s", buf);
    } else if (r.lane == Lane::markers && h.marker) {
        ImGui::SetTooltip("%s · %s %s", h.marker->name, tr("frame", "帧"), ui::frames(h.marker->frame).c_str());
    }
}

}  // namespace

void win::timeline_end_paint(App& app) {
    g.paint_last = -1;
    if (!g.paint_group) return;
    app.edited(bts_edit_end(app.project), "key paint");
    g.paint_group = false;
}

void win::timeline(App& app) {
    Data d = load(app);
    if (app.record != g.record) {
        if (g.drag.open) drag_end(app, g.drag, true);
        g.drag = Drag{};
        g.record = app.record;
        g.zoom = 0;
        d = load(app);
    }

    float em = ImGui::GetFontSize();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    Geo G;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    G.left = origin.x;
    G.x0 = origin.x + em * 8.5f;
    G.x1 = origin.x + std::max(avail.x, em * 12);
    G.first = g.first;
    G.zoom = g.zoom > 0 ? g.zoom : min_zoom(G, d.n);
    clamp_view(G, d.n);

    header(app, G, d);
    if (!app.record) {
        ui::note(tr("No record. Open a .tas or a project (File menu), or drop one on the window.",
                    "没有记录。打开一个 .tas 或工程（文件菜单），或把文件拖到窗口上。"));
        return;
    }

    // Rows: markers, events, rate, the keys; Q, Esc and Enter collapsed into one row unless expanded.
    std::vector<Row> rows = {{Lane::markers, -1, 0, 0, 0}, {Lane::events, -1, 0, 0, 0}, {Lane::rate, -1, BTS_TRACK_DELTA, 0, 0}};
    for (int k = 0; k < (g.more_keys ? 9 : 6); ++k) rows.push_back({Lane::key, k, 1u << k, 0, 0});
    if (!g.more_keys) rows.push_back({Lane::more, -1, kMoreBits, 0, 0});

    ImVec2 top = ImGui::GetCursorScreenPos();
    avail = ImGui::GetContentRegionAvail();
    const std::vector<int64_t>* held = held_states(app, d);
    float states_h = held ? std::round(em * 0.4f) : 0, states_gap = held ? std::round(em * 0.2f) : 0;
    float ruler_h = em * 1.35f, bar_h = em * 0.75f;
    float row_h = std::clamp((avail.y - states_h - states_gap - ruler_h - bar_h - 6) / float(rows.size()), em * 1.15f, em * 1.85f);
    G.states_y0 = top.y;
    G.states_y1 = top.y + states_h;
    G.ruler_y0 = G.states_y1 + states_gap;
    G.ruler_y1 = G.ruler_y0 + ruler_h;
    for (size_t i = 0; i < rows.size(); ++i)
        rows[i].y0 = G.ruler_y1 + row_h * float(i), rows[i].y1 = rows[i].y0 + row_h;
    G.bar_y0 = rows.back().y1 + 4;
    G.bar_y1 = G.bar_y0 + bar_h;

    ImGui::InvisibleButton("##canvas", ImVec2(G.x1 - G.left, G.bar_y1 - top.y),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);
    bool hovered = ImGui::IsItemHovered();
    bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    // Keep the playhead in view when it moves (playback, stepping, another window seeking).
    if (app.frame != g.last_playhead && g.drag.kind != Gesture::scrub) {
        double f = double(app.frame);
        if (f < G.first || f + 1 > G.first + G.visible())
            G.first = app.playing && f > G.first ? f - G.visible() * 0.05 : f - G.visible() * 0.5;
        clamp_view(G, d.n);
    }

    mouse(app, G, rows, d, hovered);
    keyboard(app, d, G, focused);
    clamp_view(G, d.n);

    // Right click: the context menu for what is under the mouse.
    Hit h = hit_test(G, rows, d, ImGui::GetIO().MousePos);
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && h.zone != Hit::none && h.zone != Hit::bar && d.n > 0) {
        g.menu_frame = h.frame, g.menu_key = -1, g.menu_marker = h.marker ? h.marker->id : 0;
        if (h.zone == Hit::lane && rows[size_t(h.row)].lane == Lane::key && h.clip)
            g.menu_key = rows[size_t(h.row)].key, g.menu_clip = *h.clip;
        ImGui::OpenPopup("##timeline_menu");
    }

    // ---- draw
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float right = G.x1;
    dl->AddRectFilled(ImVec2(G.x0, G.ruler_y1), ImVec2(right, rows.back().y1), ui::col::rgb(ui::col::well));
    if (held) draw_states(dl, G, d, *held);
    draw_ruler(dl, G, d);
    dl->PushClipRect(ImVec2(G.left, G.ruler_y1), ImVec2(right, rows.back().y1), true);
    for (const Row& r : rows) {
        dl->AddLine(ImVec2(G.left, r.y1 - 0.5f), ImVec2(right, r.y1 - 0.5f), ui::col::rgb(0x1f232a));
        draw_label(dl, G, r);
    }
    dl->PushClipRect(ImVec2(G.x0, G.ruler_y1), ImVec2(right, rows.back().y1), true);
    // Past the end of the record.
    if (G.x(double(d.n)) < right)
        dl->AddRectFilled(ImVec2(G.x(double(d.n)), G.ruler_y1), ImVec2(right, rows.back().y1), ui::col::rgb(ui::col::panel));
    for (const Row& r : rows) {
        switch (r.lane) {
            case Lane::markers: draw_markers(dl, G, d, r); break;
            case Lane::events: draw_events(dl, G, d, r); break;
            case Lane::rate: draw_rate_lane(dl, G, d, r); break;
            default: draw_key_lane(dl, G, d, r, app.selection); break;
        }
    }
    // The selection.
    const Selection& sel = app.selection;
    if (!sel.empty()) {
        float a = G.x(double(sel.first)), b = std::max(G.x(double(sel.first + sel.count)), a + 1);
        float y0 = 1e9f, y1 = -1e9f;
        for (const Row& r : rows) {
            if (sel.tracks != BTS_TRACK_ALL && !(sel.tracks & r.bits)) continue;
            dl->AddRectFilled(ImVec2(a, r.y0), ImVec2(b, r.y1), ui::col::rgb(ui::col::accent, 40));
            y0 = std::min(y0, r.y0), y1 = std::max(y1, r.y1);
        }
        if (y0 < y1) dl->AddRect(ImVec2(a, y0), ImVec2(b, y1), ui::col::rgb(ui::col::accent, 160));
    }
    // The stale part of the trace (design 8.3): what an edit invalidated and a run has not replaced yet.
    if (d.trace) {
        bool pending = d.ti.state == BTS_TRACE_RUNNING || d.ti.state == BTS_TRACE_STALE;
        int64_t stale_end = pending ? std::max(d.ti.frames, d.n) : d.ti.frames;
        if (d.ti.valid_frames < stale_end) {
            float a = std::max(G.x(double(d.ti.valid_frames)), G.x0), b = std::min(G.x(double(stale_end)), right);
            hatch(dl, ImVec2(a, rows[2].y0), ImVec2(b, rows.back().y1), ui::col::rgb(ui::col::accent, 22), 12);
            dashed_vline(dl, G.x(double(d.ti.valid_frames)), G.ruler_y1, rows.back().y1, ui::col::rgb(ui::col::accent));
        }
    }
    // The first frame where the original game's ball differs from the headless run (the verify of the record's game
    // trace, App::game_verify): a mark across the lanes and a tag in the event lane. A click there moves the playhead
    // to it, as anywhere in a lane.
    const int64_t differs = app.game_verify(app.record).frame();
    float differs_x = -1e9f;
    if (differs >= 0) {
        const Row& ev = rows[1];
        differs_x = G.x(double(differs) + 0.5);
        dashed_vline(dl, differs_x, G.ruler_y1, rows.back().y1, ui::col::rgb(ui::col::error, 200));
        dl->AddLine(ImVec2(differs_x, ev.y0 + 1), ImVec2(differs_x, ev.y1 - 1), ui::col::rgb(ui::col::error), 3.0f);
        tag(dl, differs_x + 3, ev.y0 + 2, ev.y1 - 2, tr("game ≠ headless", "原版 ≠ 无头"), ui::col::error);
    }
    // The frame another window points at (the map, the inspector), then the playhead.
    if (app.hover_frame >= 0 && !hovered)
        dashed_vline(dl, G.x(double(app.hover_frame) + 0.5), G.ruler_y1, rows.back().y1, ui::col::rgb(ui::col::info, 150));
    dl->PopClipRect();
    dl->PopClipRect();
    float px = G.x(double(app.frame) + 0.5);
    if (px >= G.x0 && px <= right) {
        if (G.zoom >= 4)
            dl->AddRectFilled(ImVec2(G.x(double(app.frame)), G.ruler_y1), ImVec2(G.x(double(app.frame + 1)), rows.back().y1),
                              IM_COL32(255, 255, 255, 18));
        dl->AddLine(ImVec2(px, G.ruler_y0 + ruler_h * 0.35f), ImVec2(px, rows.back().y1), IM_COL32_WHITE, 2.0f);
        float s = em * 0.35f;
        dl->AddTriangleFilled(ImVec2(px - s, G.ruler_y0), ImVec2(px + s, G.ruler_y0), ImVec2(px, G.ruler_y0 + s * 1.4f), IM_COL32_WHITE);
    }
    // Scroll bar: the whole record, the view as the thumb.
    dl->AddRectFilled(ImVec2(G.x0, G.bar_y0), ImVec2(right, G.bar_y1), ui::col::rgb(ui::col::field), bar_h * 0.5f);
    if (d.n > 0) {
        float w = right - G.x0;
        float a = G.x0 + w * float(G.first / double(d.n)), b = G.x0 + w * float(std::min(1.0, (G.first + G.visible()) / double(d.n)));
        dl->AddRectFilled(ImVec2(a, G.bar_y0), ImVec2(std::max(b, a + 6), G.bar_y1), ui::col::rgb(ui::col::field_border), bar_h * 0.5f);
        float p = G.x0 + w * float((double(app.frame) + 0.5) / double(d.n));
        dl->AddLine(ImVec2(p, G.bar_y0), ImVec2(p, G.bar_y1), IM_COL32_WHITE);
    }

    // A drag that cannot go where the mouse is says why.
    const bool on_differs = differs >= 0 && h.zone == Hit::lane && rows[size_t(h.row)].lane == Lane::events &&
                            std::fabs(differs_x - ImGui::GetIO().MousePos.x) < 8;
    if (!g.drag.error.empty()) {
        ImGui::SetTooltip("%s", g.drag.error.c_str());
    } else if (hovered && g.drag.kind == Gesture::none && !ImGui::IsPopupOpen("##timeline_menu") && on_differs) {
        char buf[200];
        std::snprintf(buf, sizeof buf, tr("Frame %s: the original game's ball differs from the headless run from here on.",
                                          "第 %s 帧：从这里起，原版游戏的球与无头运行不同。"),
                      ui::frames(differs).c_str());
        ImGui::SetTooltip("%s", buf);
    } else if (hovered && g.drag.kind == Gesture::none && !ImGui::IsPopupOpen("##timeline_menu")) {
        tooltip(rows, d, h);
    }

    context_menu(app, d, G);
    d = load(app);
    popups(app, d);

    g.first = G.first;
    g.zoom = G.zoom;
    g.last_playhead = app.frame;
}
