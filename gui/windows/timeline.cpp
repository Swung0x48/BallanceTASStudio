// Timeline (design 7 and 13): the record as a non-linear editor. Key tracks show each key's held runs as clips, the
// rate track the runs of equal delta, the marker and event lanes the project's markers and the trace's events, and the
// event lane the first frame where the original game's ball differs from the headless run (App::game_verify). The
// ruler scrubs the playhead over the cached trace. Drags move clips and clip edges (overwrite or ripple), paint keys
// or select frames x tracks; every edit goes through the C API, and a drag is one undo step. With snapshots in use a
// thin bar above the ruler says where an edit would continue from a snapshot (green) and where it would replay the
// record from its start (red). The mouse and keys are listed in docs/gui.md ("Timeline").
#include "windows/windows.hpp"

#include "align.hpp"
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
// The snapshot bar: darker than the Space clips' green (key_space) and the "game differs" red (col::error), so it reads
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
    bool razor = false;          // the razor: a click on a clip splits it at the nearest frame boundary
    int64_t menu_split = -1;     // the context menu's frame boundary (for Split here)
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
    // The snapshot bar: the frames of the states an edit could continue from (bts_session_snapshot_frames), fetched
    // again only when what they come from moves (the session, the record, its version, the states held).
    struct Held {
        bts_session* session = nullptr;
        bts_record_id record = 0;
        uint64_t version = 0;
        int32_t states = -1;
        int64_t oldest = -1, newest = -1;
        std::vector<int64_t> frames;
    } held;
};
// One state per window that draws this (the Edit workspace's and the Compare workspace's); S() is the one being drawn.
State g_edit_state, g_compare_state;
State* g_state = &g_edit_state;
State& S() { return *g_state; }
// The Compare workspace's axis while its timeline is drawn (else null).
const App::CompareAxis* g_axis = nullptr;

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

Data load(App& app, bts_record_id record) {
    Data d;
    if (!record || bts_record_frames(app.project, record, &d.frames, &d.n) != BTS_OK) return Data{};
    for (int k = 0; k < kKeys; ++k)
        if (bts_record_clips(app.project, record, k, &d.clips[k], &d.clip_n[k]) != BTS_OK) d.clip_n[k] = 0;
    if (bts_record_rate_runs(app.project, record, &d.runs, &d.run_n) != BTS_OK) d.run_n = 0;
    if (bts_marker_list(app.project, record, &d.markers, &d.marker_n) != BTS_OK) d.marker_n = 0;
    d.trace = app.trace(record);
    if (d.trace && bts_trace_info_get(d.trace, &d.ti) != BTS_OK) d.trace = nullptr;
    return d;
}

Data load(App& app) { return load(app, app.record); }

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

// The track area's mapping. Without an axis a frame is an x unit (first and zoom in frames). On the Compare workspace's
// shared axis (L, the record's index rec) first and zoom are in axis steps, and a frame sits at its step: x(f) and
// at(px) convert, and a point of the axis where the record waits for the others gives the frame it waits at.
struct Geo {
    float left = 0, x0 = 0, x1 = 0;          // window left, track area
    float states_y0 = 0, states_y1 = 0;      // the snapshot bar (empty when it is not shown)
    float ruler_y0 = 0, ruler_y1 = 0, bar_y0 = 0, bar_y1 = 0;
    double first = 0, zoom = 1;
    double span = 0;                         // the view's whole length: the record's frames, or the axis'
    double max_zoom = kMaxZoom;              // pixels per view unit at most
    const align::Layout* L = nullptr;
    size_t rec = 0;
    // the axis position of frame position f (a part of a frame: that part of its span)
    double pos(double f) const {
        if (!L || rec >= L->frames.size() || L->frames[rec] <= 0) return f;
        const int64_t n = L->frames[rec];
        const double fl = std::floor(f);
        if (fl < 0) return f;
        if (fl >= double(n))
            return L->pos_of(rec, n - 1) + L->width_of(rec, n - 1) * (1 + (f - double(n)));
        return L->pos_of(rec, int64_t(fl)) + L->width_of(rec, int64_t(fl)) * (f - fl);
    }
    float x(double f) const { return x0 + float((pos(f) - first) * zoom); }
    double at(float px) const {
        const double d = first + double(px - x0) / zoom;
        if (!L || rec >= L->frames.size()) return d;
        const int64_t f = L->frame_at(rec, d);
        if (L->waits(rec, d)) return double(f);
        return double(f) + std::clamp((d - L->pos_of(rec, f)) / std::max(L->width_of(rec, f), 1e-9), 0.0, 0.999);
    }
    int64_t frame(float px) const { return int64_t(std::floor(at(px))); }
    double visible() const { return double(x1 - x0) / zoom; }
    // The frames in view (for culling): [f0, f1).
    double f0() const { return L ? double(L->frame_at(rec, first)) : first; }
    double f1() const { return L ? double(L->frame_at(rec, first + visible())) + 1 : first + visible(); }
};

double min_zoom(const Geo& G) { return double(G.x1 - G.x0) / std::max(G.span, 1.0); }

void clamp_view(Geo& G) {
    G.zoom = std::clamp(G.zoom, min_zoom(G), std::max(G.max_zoom, min_zoom(G)));
    G.first = std::clamp(G.first, 0.0, std::max(0.0, double(G.span) - G.visible()));
}

// Frames [first, first + count) of the record fill the view.
void zoom_to(Geo& G, int64_t first, int64_t count) {
    const double a = G.pos(double(first)), b = G.pos(double(first + count));
    G.zoom = double(G.x1 - G.x0) / std::max(b - a, 1.0) * 0.92;
    G.first = a - (b - a) * 0.04;
    clamp_view(G);
}

// ---------------------------------------------------------------------------------------------------------------------
// Small drawing helpers

float text_w(float size, const char* text) { return ui::font_ui()->CalcTextSizeA(size, 1e9f, 0, text).x; }

// A label in a coloured box, as the mockup's markers and events, at most max_w wide (a longer text ends in "…").
// Returns its right edge.
float tag(ImDrawList* dl, float x, float y0, float y1, const char* text, uint32_t bg, float alpha = 1.0f,
          float max_w = 1e9f) {
    // (in a low row the text gets smaller with the box, down to 0.7 em, and the box fills the row)
    const float em = ImGui::GetFontSize();
    float size = std::min(em * 0.85f, std::max(em * 0.7f, y1 - y0 - 1)), pad = size * 0.4f;
    float w = text_w(size, text) + pad * 2, h = std::min(std::max(y1 - y0 - 2, size), size + 3);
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
// From a pixel per frame on no clips join, so the two clips of a split stay two.
template <class Fn>
void visible_clips(const bts_clip* clips, int64_t n, const Geo& G, Fn fn) {
    const bts_clip* end = clips + n;
    const bts_clip* it = ending_after(clips, n, G.f0());
    double last = G.f1();
    float sa = 0, sb = 0;
    const bts_clip* one = nullptr;
    int64_t items = 0;
    while (it != end && double(it->first) < last) {
        float a = G.x(double(it->first)), b = std::max(G.x(double(it->first + it->count)), a + 1.0f);
        if (items && G.zoom < 1.0 && a <= sb + 1.0f) {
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
        for (int64_t f = std::max<int64_t>(int64_t(G.f0()), 0); double(f) < G.f1() && f < d.ti.valid_frames; ++f) {
            bts_trace_record r{};
            if (bts_trace_frame(d.trace, f, &r) == BTS_OK && r.psis_this_frame > 0) t.push_back(f);
        }
    std::sort(t.begin(), t.end());
    return t;
}

// The target nearest to frame f within 7 px, else f.
int64_t snap(const std::vector<int64_t>& targets, const Geo& G, int64_t f) {
    if (!S().snap || ImGui::GetIO().KeyAlt) return f;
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
        S().paste_ask = true, S().paste_at = at, S().paste_mode = mode;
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
    S().rename = m.id;
    S().rename_open = true;
    std::snprintf(S().rename_buf, sizeof S().rename_buf, "%s", m.name);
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
// Clip splits (the razor)

// The frame boundary nearest px: frame f's left edge, between f - 1 and f.
int64_t boundary_at(const Geo& G, float px) {
    const int64_t f = G.frame(px);
    return std::fabs(px - G.x(double(f))) <= std::fabs(G.x(double(f + 1)) - px) ? f : f + 1;
}

// Whether a clip of `key` can be split at boundary f: both frames hold the key and no split is there yet.
bool splittable(const Data& d, int key, int64_t f) {
    if (f <= 0 || f >= d.n) return false;
    const uint32_t bit = 1u << key;
    if (!(d.frames[f - 1].keys & bit) || !(d.frames[f].keys & bit)) return false;
    const bts_clip* c = ending_after(d.clips[key], d.clip_n[key], double(f));
    return !(c != d.clips[key] + d.clip_n[key] && c->first == f);  // a clip already starts there
}

// Whether the clip of `key` that starts at f follows another one with no gap (a split at f).
bool split_at(const Data& d, int key, int64_t f) {
    return f > 0 && f < d.n && (d.frames[f - 1].keys & (1u << key)) && (d.frames[f].keys & (1u << key));
}

// The razor's click: the clip of `key` split at f, or (all) every key's clip that holds f - 1 and f, as one undo step.
void split_clips(App& app, const Data& d, const std::vector<Row>& rows, int key, int64_t f, bool all) {
    if (!all) {
        if (splittable(d, key, f)) app.edited(bts_edit_split(app.project, app.record, key, f, 1), "split clip");
        return;
    }
    if (!app.check(bts_edit_begin(app.project, tr("split clips", "切开片段")), "edit")) return;
    for (const Row& r : rows)
        if (r.lane == Lane::key && (1u << r.key & BTS_KEYS_EDITABLE) && splittable(d, r.key, f))
            bts_edit_split(app.project, app.record, r.key, f, 1);
    app.edited(bts_edit_end(app.project), "split clips");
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
    // The controls wrap in a narrow window; the range and zoom go at the right end of the last line when they fit
    // there at their widest, else they are left out (the ruler shows the range).
    ui::same_line_if_fits(ImGui::GetFrameHeight() + ui::label_width(tr("Snap", "吸附")), em * 0.85f);
    ImGui::Checkbox(tr("Snap", "吸附"), &S().snap);
    ui::tip(tr("Overwrite drags snap to the playhead, markers, events, other keys' clip edges and, zoomed in, the "
               "frames that run a PSI. Hold Alt to drag freely.",
               "覆盖拖动吸附到播放头、标记、事件、其他按键的片段边沿，放大时还吸附到执行 PSI 的帧。按住 Alt 自由拖动。"));
    ui::same_line_if_fits(ui::button_width(tr("Key paint", "键盘绘制")), em * 0.85f);
    if (ui::toggle_button(tr("Key paint", "键盘绘制"), S().paint_armed)) S().paint_armed = !S().paint_armed;
    ui::tip(tr("While on and the Timeline has focus, the arrow keys, Shift and Space you hold are written into every "
               "frame the playhead moves onto (play, or step with the frame keys). One undo step per playback.",
               "开启后，当时间轴有焦点时，按住的方向键、Shift 和空格会写入播放头经过的每一帧（播放或逐帧）。"
               "每次播放为一个撤销步骤。"));
    ui::same_line_if_fits(ui::button_width(tr("Razor", "剃刀")), em * 0.5f);
    if (ui::toggle_button(tr("Razor", "剃刀"), S().razor)) S().razor = !S().razor;
    ui::tip(tr("C: a click on a clip splits it at the frame boundary nearest the mouse into two clips that move and "
               "change apart (the keys stay held across the split); with Shift every key's clip there is split. V or "
               "Esc goes back to the arrow. A clip's right-click menu joins split clips again.",
               "C：点击片段，在离鼠标最近的帧边界把它切成两个片段，之后可以分别移动和修改（切口处按键仍然连续按住）；"
               "按住 Shift 会切开那一帧上所有按键的片段。V 或 Esc 回到普通指针。片段的右键菜单可以把切开的片段重新合并。"));

    if (d.n == 0) return;  // no record: no range to show
    char range[160];
    double last = std::min(G.first + G.visible(), double(d.n));
    if (G.zoom >= 1.0) std::snprintf(range, sizeof range, tr("frames %s – %s · zoom %.3g px/frame", "帧 %s – %s · 缩放 %.3g 像素/帧"),
                                     ui::frames(int64_t(G.first)).c_str(), ui::frames(int64_t(last)).c_str(), G.zoom);
    else std::snprintf(range, sizeof range, tr("frames %s – %s · zoom %.3g frames/px", "帧 %s – %s · 缩放 %.3g 帧/像素"),
                       ui::frames(int64_t(G.first)).c_str(), ui::frames(int64_t(last)).c_str(), 1.0 / G.zoom);
    char widest[160];
    // (the zoom at its widest: three digits, or a power of ten when the whole record is past 999 frames a pixel)
    const char* zoom_w = double(d.n) / std::max(1.0, double(G.x1 - G.x0)) >= 999 ? "8.88e+03" : "888";
    std::snprintf(widest, sizeof widest, tr("frames %s – %s · zoom %s frames/px", "帧 %s – %s · 缩放 %s 帧/像素"),
                  ui::frames(d.n).c_str(), ui::frames(d.n).c_str(), zoom_w);
    ui::push_mono();
    float w = ImGui::CalcTextSize(range).x, room_w = ImGui::CalcTextSize(widest).x;
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x >= room_w + em * 0.5f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(em * 0.5f, ImGui::GetContentRegionAvail().x - w));
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", range);
    } else {
        ImGui::NewLine();
    }
    ui::pop_font();
}

// ---------------------------------------------------------------------------------------------------------------------
// Hit testing

struct Hit {
    enum Zone { none, label, ruler, lane, bar } zone = none;
    bool states = false;             // on the snapshot bar (part of the ruler: a press scrubs)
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
    Drag& dr = S().drag;
    Hit h = hit_test(G, rows, d, m);

    // Wheel: zoom at the cursor; Shift+wheel or a horizontal wheel scrolls.
    if (hovered && (io.MouseWheel != 0 || io.MouseWheelH != 0)) {
        float wy = io.MouseWheel, wx = io.MouseWheelH;
        if (io.KeyShift) wx += wy, wy = 0;
        if (wx != 0) G.first -= double(wx) * G.visible() * 0.08;
        if (wy != 0) {
            double at = G.first + double(std::clamp(m.x, G.x0, G.x1) - G.x0) / G.zoom;  // in view units
            G.zoom *= std::pow(1.25, double(wy));
            G.zoom = std::clamp(G.zoom, min_zoom(G), std::max(G.max_zoom, min_zoom(G)));
            G.first = at - double(std::clamp(m.x, G.x0, G.x1) - G.x0) / G.zoom;
        }
        clamp_view(G);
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

    // The razor: a line where a click would split (Shift: across every key lane that can be split there).
    if (S().razor && hovered && h.zone == Hit::lane && rows[size_t(h.row)].lane == Lane::key && d.n > 0 &&
        dr.kind == Gesture::none) {
        const int64_t f = boundary_at(G, m.x);
        const float x = G.x(double(f));
        ImDrawList* fg = ImGui::GetForegroundDrawList();  // over the clips, which are drawn after this
        fg->PushClipRect(ImVec2(G.x0, rows.front().y0), ImVec2(G.x1, rows.back().y1), true);
        for (const Row& r : rows) {
            const bool here = &r == &rows[size_t(h.row)];
            if (r.lane != Lane::key || !(here || io.KeyShift) || !(1u << r.key & BTS_KEYS_EDITABLE)) continue;
            const bool can = splittable(d, r.key, f);
            fg->AddLine(ImVec2(x, r.y0), ImVec2(x, r.y1), ui::col::rgb(can ? ui::col::bright : ui::col::faint), can ? 2.0f : 1.0f);
        }
        fg->PopClipRect();
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            split_clips(app, d, rows, rows[size_t(h.row)].key, f, io.KeyShift);
            dr = Drag{};
            dr.kind = Gesture::cancelled;
            d = load(app);
            return;
        }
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
            double frac = double(m.x - G.x0) / double(G.x1 - G.x0) * double(G.span);
            if (frac < G.first || frac > G.first + G.visible()) G.first = frac - G.visible() * 0.5, clamp_view(G);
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
            clamp_view(G);
            break;
        case Gesture::pan:
            G.first = dr.press_first - double(dx) / G.zoom;
            clamp_view(G);
            break;
        case Gesture::bar:
            G.first = dr.press_first + double(dx) / double(G.x1 - G.x0) * double(G.span);
            clamp_view(G);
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
                int64_t delta = std::llround(G.at(m.x) - G.at(dr.press.x));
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
            if (dr.moved) dr.applied = std::clamp<int64_t>(dr.marker_frame + std::llround(G.at(m.x) - G.at(dr.press.x)), 0, d.n - 1);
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
                if (r.lane == Lane::more || (r.lane == Lane::key && r.key == 6)) S().more_keys = !S().more_keys;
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
    // The Compare workspace: this frame as one end of a pair of frames that are to be at the same place.
    if (g_axis) {
        const int k = g_axis->index_of(app.record);
        if (k >= 0) {
            size_t marked = 0;
            for (int64_t f : app.compare_marking) marked += f >= 0;
            char buf[200];
            std::snprintf(buf, sizeof buf, tr("Mark frame %s for an anchor (%zu of %zu records marked)",
                                              "标记第 %s 帧作为锚点（已标记 %zu / %zu 条记录）"),
                          ui::frames(S().menu_frame).c_str(), marked, g_axis->records.size());
            if (ImGui::MenuItem(buf)) app.mark_compare_frame(size_t(k), S().menu_frame);
            ui::tip(tr("Mark in each record the frame where it is at the same place; once every record has one, the "
                       "frames are an anchor of the shared axis.",
                       "在每条记录里分别标记它到达同一位置的那一帧；所有记录都标记后，这组帧就成为共用时间轴的锚点。"));
            if (!app.compare_marking.empty() && ImGui::MenuItem(tr("Clear the marks of the anchor", "清除这个锚点已做的标记")))
                app.compare_marking.clear();
            ImGui::Separator();
        }
    }
    const Selection sel = app.selection;
    int64_t at = S().menu_frame;
    int64_t clip_frames = 0;
    uint32_t clip_tracks = 0;
    float clip_delta = 0;
    bts_clipboard_info(app.project, &clip_frames, &clip_tracks, &clip_delta);
    std::string where = tr(" at frame ", "，帧 ") + ui::frames(at);

    if (S().menu_key >= 0) {
        char buf[160];
        std::snprintf(buf, sizeof buf, tr("%s clip %s – %s", "%s 片段 %s – %s"), tr(kKeyDefs[S().menu_key].en, kKeyDefs[S().menu_key].zh),
                      ui::frames(S().menu_clip.first).c_str(), ui::frames(S().menu_clip.first + S().menu_clip.count - 1).c_str());
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", buf);
        if (ImGui::MenuItem(tr("Select clip", "选择片段"))) app.selection = {S().menu_clip.first, S().menu_clip.count, 1u << S().menu_key};
        if (ImGui::MenuItem(tr("Release clip", "松开片段")))
            app.edited(bts_edit_set_keys(app.project, app.record, S().menu_clip.first, S().menu_clip.count, 1u << S().menu_key, 0),
                       "release clip");
        const int key = S().menu_key;
        const int64_t f = S().menu_split, start = S().menu_clip.first, end = S().menu_clip.first + S().menu_clip.count;
        const bool editable = (1u << key & BTS_KEYS_EDITABLE) != 0;
        const std::string split_label = tr("Split here", "在这里切开") + std::string(" (") + ui::frames(f) + ")";
        if (ImGui::MenuItem(split_label.c_str(), "C", false, editable && f > start && f < end && splittable(d, key, f)))
            app.edited(bts_edit_split(app.project, app.record, key, f, 1), "split clip");
        if (ImGui::MenuItem(tr("Join with the clip before", "与前一个片段合并"), nullptr, false, editable && split_at(d, key, start)))
            app.edited(bts_edit_split(app.project, app.record, key, start, 0), "join clips");
        if (ImGui::MenuItem(tr("Join with the clip after", "与后一个片段合并"), nullptr, false, editable && split_at(d, key, end)))
            app.edited(bts_edit_split(app.project, app.record, key, end, 0), "join clips");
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
        ImGui::InputInt("##count", &S().insert_count);
        S().insert_count = std::clamp(S().insert_count, 1, 1 << 20);
        std::string label = tr("Insert before frame ", "插入到帧之前 ") + ui::frames(at);
        if (ImGui::MenuItem(label.c_str()))
            app.edited(bts_edit_insert_frames(app.project, app.record, at, S().insert_count, nullptr), "insert frames");
        ImGui::EndMenu();
    }
    // The rate of the selection, or of the rate run under the mouse.
    int64_t rf = sel.first, rc = sel.count;
    if (!has)
        if (const bts_rate_run* r = run_at(d, at)) rf = r->first, rc = r->count;
    std::string rate_menu = std::string(tr("Change rate…", "修改速率…")) + " (" + ui::frames(rc) + tr(" frames)", " 帧)");
    if (ImGui::MenuItem(rate_menu.c_str(), nullptr, false, rc > 0)) {
        S().rate_open = true, S().rate_first = rf, S().rate_count = rc;
        S().previewed_mode = -1;
    }
    ImGui::Separator();
    if (S().menu_marker) {
        for (int32_t i = 0; i < d.marker_n; ++i) {
            if (d.markers[i].id != S().menu_marker) continue;
            if (ImGui::MenuItem(tr("Rename marker…", "重命名标记…"))) start_rename(d.markers[i]);
            if (ImGui::MenuItem(tr("Delete marker", "删除标记"))) app.edited(bts_marker_remove(app.project, S().menu_marker), "remove marker");
        }
    } else if (ImGui::MenuItem((tr("Add marker", "添加标记") + where).c_str())) {
        add_marker(app, at);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Select all", "全选"), "Ctrl+A")) app.selection = {0, d.n, BTS_TRACK_ALL};
    if (ImGui::MenuItem(tr("Zoom to selection", "缩放到选区"), "F", false, has)) zoom_to(G, sel.first, sel.count);
    if (ImGui::MenuItem(tr("Zoom to fit", "缩放到整个记录"), has ? nullptr : "F")) zoom_to(G, 0, d.n);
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
    S().previewed_to = S().rate_to, S().previewed_mode = S().rate_mode;
    S().preview = {};
    S().preview_ok = app.check(bts_edit_rate_report(app.project, app.record, S().rate_first, S().rate_count, S().rate_to,
                                                  S().rate_mode, &S().preview),
                             "rate preview");
}

void rate_dialog(App& app, const Data& d) {
    if (S().rate_open) ImGui::OpenPopup("###change_rate"), S().rate_open = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    std::string title = std::string(tr("Change rate", "修改速率")) + " · " + tr("frames ", "帧 ") + ui::frames(S().rate_first) +
                        " – " + ui::frames(S().rate_first + S().rate_count - 1) + "###change_rate";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    float em = ImGui::GetFontSize();
    const bts_rate_run* run = run_at(d, S().rate_first);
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
    if (ImGui::BeginCombo("##to", ui::rate_label(S().rate_to).c_str())) {
        for (int fps : ui::kRates)
            if (ImGui::Selectable(ui::rate_label(fps).c_str(), fps == S().rate_to)) S().rate_to = fps;
        ImGui::EndCombo();
    }
    if (ImGui::RadioButton(tr("Keep frames", "保持帧数"), S().rate_mode == BTS_RATE_KEEP_FRAMES)) S().rate_mode = BTS_RATE_KEEP_FRAMES;
    ui::note(tr("Key runs keep their frame counts; game time changes.", "按键片段保持帧数；游戏时间改变。"));
    if (ImGui::RadioButton(tr("Keep game time", "保持游戏时间"), S().rate_mode == BTS_RATE_KEEP_GAME_TIME))
        S().rate_mode = BTS_RATE_KEEP_GAME_TIME;
    ui::note(tr("Key edges move to the nearest frame of the new rate (lossy when the rate drops).",
                "按键边沿移到新速率最近的帧（降低速率时有损）。"));
    if (S().previewed_to != S().rate_to || S().previewed_mode != S().rate_mode) preview_rate(app);

    const bts_rate_report& r = S().preview;
    if (S().preview_ok && ImGui::BeginTable("##report", 2, ImGuiTableFlags_SizingFixedFit, ImVec2(em * 22, 0))) {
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
    ui::note((tr("The trajectory after frame ", "帧 ") + ui::frames(S().rate_first) +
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
        set_rate(app, S().rate_first, S().rate_count, S().rate_to, S().rate_mode);
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::EndPopup();
}

void popups(App& app, const Data& d) {
    rate_dialog(app, d);
    if (S().paste_ask) ImGui::OpenPopup("###paste_rate"), S().paste_ask = false;
    ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    std::string title = std::string(tr("Paste at another rate", "以不同速率粘贴")) + "###paste_rate";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        int64_t frames = 0;
        uint32_t tracks = 0;
        float from = 0;
        bts_clipboard_info(app.project, &frames, &tracks, &from);
        const bts_rate_run* r = run_at(d, S().paste_at);
        char buf[200];
        std::snprintf(buf, sizeof buf, tr("The clipboard holds %s frames at %g fps; frame %s runs at %g fps.",
                                          "剪贴板中有 %s 帧，速率 %g fps；帧 %s 的速率是 %g fps。"),
                      ui::frames(frames).c_str(), std::round(fps_of(from) * 100) / 100, ui::frames(S().paste_at).c_str(),
                      r ? std::round(fps_of(r->delta_ms) * 100) / 100 : 0.0);
        ImGui::TextUnformatted(buf);
        float bw = ImGui::GetFontSize() * 8;
        auto go = [&](int rate_mode) {
            bts_rate_report rep{};
            if (app.edited(bts_edit_paste(app.project, app.record, S().paste_at, S().paste_mode, rate_mode, &rep), "paste") &&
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

    if (S().rename_open) ImGui::OpenPopup("###marker_name"), S().rename_open = false;
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    title = std::string(tr("Marker", "标记")) + "###marker_name";
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
        bool enter = ImGui::InputText("##name", S().rename_buf, sizeof S().rename_buf, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::Button("OK", ImVec2(ImGui::GetFontSize() * 6, 0)) || enter) {
            for (int32_t i = 0; i < d.marker_n; ++i)
                if (d.markers[i].id == S().rename)
                    app.edited(bts_marker_update(app.project, S().rename, d.markers[i].frame, S().rename_buf, d.markers[i].colour),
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
        if (ImGui::Shortcut(ImGuiKey_F)) has ? zoom_to(G, sel.first, sel.count) : zoom_to(G, 0, d.n);
        if (ImGui::Shortcut(ImGuiKey_C)) S().razor = !S().razor;
        if (ImGui::Shortcut(ImGuiKey_V)) S().razor = false;
        if (S().drag.kind == Gesture::none && ImGui::Shortcut(ImGuiKey_Escape)) {
            if (S().razor) S().razor = false;
            else app.selection = {};
        }
        d = load(app);
    }

    // Key paint. Shift is a paint key, but the shell's step and play shortcuts want their exact modifiers, so with Shift
    // held the Timeline takes those keys itself.
    bool on = S().paint_armed && focused && !ImGui::GetIO().WantTextInput && d.n > 0;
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
    if (on && S().paint_last >= 0 && f > S().paint_last && f - S().paint_last <= 4096) {
        uint32_t held = 0;
        if (ImGui::IsKeyDown(ImGuiKey_UpArrow)) held |= BTS_KEY_UP;
        if (ImGui::IsKeyDown(ImGuiKey_DownArrow)) held |= BTS_KEY_DOWN;
        if (ImGui::IsKeyDown(ImGuiKey_LeftArrow)) held |= BTS_KEY_LEFT;
        if (ImGui::IsKeyDown(ImGuiKey_RightArrow)) held |= BTS_KEY_RIGHT;
        if (ImGui::GetIO().KeyShift) held |= BTS_KEY_SHIFT;
        if (ImGui::IsKeyDown(ImGuiKey_Space)) held |= BTS_KEY_SPACE;
        if (app.playing && !S().paint_group) S().paint_group = app.check(bts_edit_begin(app.project, tr("key paint", "键盘绘制")), "key paint");
        app.edited(bts_edit_set_keys(app.project, app.record, S().paint_last + 1, f - S().paint_last, kPaintBits, held), "key paint");
        d = load(app);
    }
    S().paint_last = on ? f : -1;
    if (S().paint_group && (!on || !app.playing)) {
        app.edited(bts_edit_end(app.project), "key paint");
        S().paint_group = false;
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

// The label column: as wide as its longest name in this language and font (the names start 1.6 em in), at least
// 6 em, so a wider system font (macOS) does not run a name into the tracks.
float label_column(float em) {
    float w = text_w(em, "▸ Q · Esc · Enter");
    for (const char* name : {tr("Markers", "标记"), tr("Events", "事件"), tr("Rate", "速率")}) w = std::max(w, text_w(em, name));
    for (const KeyDef& k : kKeyDefs) w = std::max(w, text_w(em, tr(k.en, k.zh)));
    return std::max(em * 6.0f, em * 1.6f + w + em * 0.6f);
}

void draw_label(ImDrawList* dl, const Geo& G, const Row& r) {
    // a row lower than the font (the Compare workspace's blocks) gets a smaller label
    const float full = ImGui::GetFontSize(), em = std::min(full, (r.y1 - r.y0) * 0.95f);
    float cy = (r.y0 + r.y1) * 0.5f, ix = G.left + full * 0.7f, tx = G.left + full * 1.6f;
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
    dl->AddText(ui::font_ui(), em, ImVec2(tx, cy - em * 0.5f), soft, name);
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
            // the two clips of a split: a gap of a pixel each side of the split, so they read as two
            const bool split_before = c->first > 0 && (d.frames[c->first - 1].keys >> key & 1u);
            const bool split_after = c->first + c->count < d.n && (d.frames[c->first + c->count].keys >> key & 1u);
            if (split_before) a += 1.0f;
            if (split_after) b -= 1.0f;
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
        for (double f = std::ceil(G.f0()); f < G.f1() && f <= double(d.n); f += 1)
            dl->AddLine(ImVec2(G.x(f), r.y1 - 3), ImVec2(G.x(f), r.y1), ui::col::rgb(ui::col::border));
}

void draw_rate_lane(ImDrawList* dl, const Geo& G, const Data& d, const Row& r) {
    float y0 = r.y0 + 3, y1 = r.y1 - 3;
    const bts_rate_run* end = d.runs + d.run_n;
    double last = G.f1();
    for (const bts_rate_run* it = ending_after(d.runs, d.run_n, G.f0()); it != end && double(it->first) < last; ++it) {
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
    double last = G.f1();
    int64_t ne = bts_trace_event_count(d.trace);
    float right = -1e9f;
    for (int64_t i = first_event(d.trace, int64_t(std::floor(G.f0()))); i < ne; ++i) {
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
        for (int64_t f = std::max<int64_t>(int64_t(G.f0()), 0); double(f) < last && f < d.ti.frames; ++f) {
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
        int64_t f = S().drag.kind == Gesture::marker && S().drag.moved && S().drag.marker == m.id ? S().drag.applied : m.frame;
        float x = G.x(double(f) + 0.5);
        if (x < G.x0 - 200 || x > G.x1) continue;
        uint32_t c = m.colour ? m.colour : kMarkerColour;
        dl->AddQuadFilled(ImVec2(x, cy - h), ImVec2(x + h, cy), ImVec2(x, cy + h), ImVec2(x - h, cy), ui::col::rgb(c));
        if (x + h + 2 > right + 6) right = tag(dl, x + h + 2, r.y0 + 2, r.y1 - 2, m.name, c);
    }
}

// The snapshot bar. Null when it is not shown: no session, snapshots not in use for the record (off for the session,
// an engine or backend that keeps none, off for the record after a fault), or no trace yet.
const std::vector<int64_t>* held_states(App& app, const Data& d) {
    State::Held& h = S().held;
    bts_snapshot_info i{};
    i.struct_size = sizeof i;
    bts_record_info ri{};
    if (!app.session || !app.record || !d.trace || bts_session_snapshots(app.session, app.record, &i) != BTS_OK ||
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
        if (bts_session_snapshot_frames(app.session, app.record, h.frames.data(), int32_t(h.frames.size()), &n) != BTS_OK)
            n = 0;
        if (n > int32_t(h.frames.size())) {  // more than the info counted (a state taken between the two calls)
            h.frames.resize(size_t(n));
            if (bts_session_snapshot_frames(app.session, app.record, h.frames.data(), n, &n) != BTS_OK) n = 0;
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
    auto lo = std::lower_bound(held.begin(), held.end(), int64_t(std::floor(G.f0())));
    auto hi = std::upper_bound(held.begin(), held.end(), int64_t(std::ceil(G.f1())));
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
        std::snprintf(buf, sizeof buf, tr("Snapshot at frame %s: an edit here continues from it.",
                                          "第 %s 帧的快照：在这里编辑会从它继续。"),
                      ui::frames(s).c_str());
    else if (f < at.valid)
        std::snprintf(buf, sizeof buf, "%s",
                      tr("No snapshot before this frame: an edit here replays the record from its start.",
                         "这一帧之前没有快照：在这里编辑会从头重新模拟这个记录。"));
    else if (at.pending)
        std::snprintf(buf, sizeof buf, "%s", tr("The simulation has not reached this frame yet.", "模拟还没有到达这一帧。"));
    else
        std::snprintf(buf, sizeof buf, "%s", tr("The last run ended before this frame.", "上一次模拟在这一帧之前就结束了。"));
    ImGui::SetTooltip("%s\n%s", head, buf);
}

void tooltip(const std::vector<Row>& rows, const Data& d, const Hit& h) {
    char buf[256];
    if (h.zone == Hit::ruler && h.states && S().held.session) return states_tooltip(d, S().held.frames, h.frame);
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
                          S().razor     ? tr("\nClick to split it here (Shift: every key)", "\n点击在这里切开（Shift：所有按键）")
                          : h.edge >= 0 ? tr("\nDrag to move this edge", "\n拖动以移动这个边沿")
                                        : tr("\nDrag to move the clip", "\n拖动以移动片段"));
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
    for (State* s : {&g_edit_state, &g_compare_state}) {
        s->paint_last = -1;
        if (!s->paint_group) continue;
        app.edited(bts_edit_end(app.project), "key paint");
        s->paint_group = false;
    }
}

void win::timeline(App& app) {
    g_state = &g_edit_state;
    Data d = load(app);
    if (app.record != S().record) {
        if (S().drag.open) drag_end(app, S().drag, true);
        S().drag = Drag{};
        S().record = app.record;
        S().zoom = 0;
        d = load(app);
    }

    float em = ImGui::GetFontSize();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    Geo G;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    G.left = origin.x;
    G.x0 = origin.x + label_column(em);
    G.x1 = origin.x + std::max(avail.x, em * 12);
    G.first = S().first;
    G.span = double(d.n);
    G.zoom = S().zoom > 0 ? S().zoom : min_zoom(G);
    clamp_view(G);

    header(app, G, d);
    if (!app.record) {
        ui::note(tr("No record. Open a .tas or a project (File menu), or drop one on the window.",
                    "没有记录。打开一个 .tas 或工程（文件菜单），或把文件拖到窗口上。"));
        return;
    }

    // Rows: markers, events, rate, the keys; Q, Esc and Enter collapsed into one row unless expanded.
    std::vector<Row> rows = {{Lane::markers, -1, 0, 0, 0}, {Lane::events, -1, 0, 0, 0}, {Lane::rate, -1, BTS_TRACK_DELTA, 0, 0}};
    for (int k = 0; k < (S().more_keys ? 9 : 6); ++k) rows.push_back({Lane::key, k, 1u << k, 0, 0});
    if (!S().more_keys) rows.push_back({Lane::more, -1, kMoreBits, 0, 0});

    ImVec2 top = ImGui::GetCursorScreenPos();
    avail = ImGui::GetContentRegionAvail();
    const std::vector<int64_t>* held = held_states(app, d);
    float states_h = held ? std::round(em * 0.4f) : 0, states_gap = held ? std::round(em * 0.2f) : 0;
    float ruler_h = em * 1.35f, bar_h = em * 0.75f;
    // the rows share the window's height, down to a readable size (the labels shrink with them); below that the window
    // scrolls (the wheel over the names on the left)
    float row_h = std::clamp((avail.y - states_h - states_gap - ruler_h - bar_h - 6) / float(rows.size()), em * 1.0f, em * 1.85f);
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
    if (hovered && ImGui::GetIO().MousePos.x < G.x0 && ImGui::GetIO().MouseWheel != 0 && ImGui::GetScrollMaxY() > 0) {
        ImGui::SetScrollY(ImGui::GetScrollY() - ImGui::GetIO().MouseWheel * em * 4);
        hovered = false;  // the wheel scrolled the rows, it does not zoom
    }

    // Keep the playhead in view when it moves (playback, stepping, another window seeking).
    if (app.frame != S().last_playhead && S().drag.kind != Gesture::scrub) {
        double f = double(app.frame);
        if (f < G.first || f + 1 > G.first + G.visible())
            G.first = app.playing && f > G.first ? f - G.visible() * 0.05 : f - G.visible() * 0.5;
        clamp_view(G);
    }

    mouse(app, G, rows, d, hovered);
    keyboard(app, d, G, focused);
    clamp_view(G);

    // Right click: the context menu for what is under the mouse.
    Hit h = hit_test(G, rows, d, ImGui::GetIO().MousePos);
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && h.zone != Hit::none && h.zone != Hit::bar && d.n > 0) {
        S().menu_frame = h.frame, S().menu_key = -1, S().menu_marker = h.marker ? h.marker->id : 0;
        if (h.zone == Hit::lane && rows[size_t(h.row)].lane == Lane::key && h.clip)
            S().menu_key = rows[size_t(h.row)].key, S().menu_clip = *h.clip;
        S().menu_split = boundary_at(G, ImGui::GetIO().MousePos.x);
        ImGui::OpenPopup("##timeline_menu");
    }

    // ---- draw
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float right = G.x1;
    dl->AddRectFilled(ImVec2(G.x0, G.ruler_y1), ImVec2(right, rows.back().y1), ui::col::rgb(ui::col::well, ui::overlay_alpha()));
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
    if (!S().drag.error.empty()) {
        ImGui::SetTooltip("%s", S().drag.error.c_str());
    } else if (hovered && S().drag.kind == Gesture::none && !ImGui::IsPopupOpen("##timeline_menu") && on_differs) {
        char buf[200];
        std::snprintf(buf, sizeof buf, tr("Frame %s: the original game's ball differs from the headless run from here on.",
                                          "第 %s 帧：从这里起，原版游戏的球与无头运行不同。"),
                      ui::frames(differs).c_str());
        ImGui::SetTooltip("%s", buf);
    } else if (hovered && S().drag.kind == Gesture::none && !ImGui::IsPopupOpen("##timeline_menu")) {
        tooltip(rows, d, h);
    }

    context_menu(app, d, G);
    d = load(app);
    popups(app, d);

    S().first = G.first;
    S().zoom = G.zoom;
    S().last_playhead = app.frame;
}

// ---------------------------------------------------------------------------------------------------------------------
// The Compare workspace's timeline: the shared axis' ruler, then one block per record (its name, events and key lanes)
// on the same axis, each record one frame per axis step; where a record waits for the others at an anchor, its lanes
// are hatched. The current record's block is the one being edited (a press in another block makes its record the
// current one). The anchors are lines across the blocks; right click on one in the ruler to remove it.

namespace {

struct Block {
    TraceRef id;
    Geo G;
    Data d;
    std::vector<Row> rows;
    float y0 = 0, y1 = 0;  // the block with its head
};

struct CompareUi {
    bool scrubbing = false;
    double last_t = -1;  // the playhead last drawn
    std::string anchor_menu;  // the anchor key the ruler's menu is for
} g_cui;

// The game-time axis' ruler: ticks every 1, 2 or 5 x 10^k ms, labels in seconds.
void draw_time_ruler(ImDrawList* dl, const Geo& G) {
    dl->AddLine(ImVec2(G.x0, G.ruler_y1 - 0.5f), ImVec2(G.x1, G.ruler_y1 - 0.5f), ui::col::rgb(ui::col::field_hover));
    const float size = ImGui::GetFontSize() * 0.85f;
    const double raw = ImGui::GetFontSize() * 5.0 / G.zoom;
    double step = 1;
    while (step < raw) {
        if (step * 2 >= raw) { step *= 2; break; }
        if (step * 5 >= raw) { step *= 5; break; }
        step *= 10;
    }
    const double minor = step / (std::fmod(step, 5.0) == 0 ? 5 : 2);
    const double last = std::min(G.first + G.visible(), G.span);
    for (double t = std::floor(G.first / minor) * minor; t <= last; t += minor) {
        const float x = G.x0 + float((t - G.first) * G.zoom);
        if (x < G.x0) continue;
        const bool major = std::fmod(t, step) < 1e-6;
        dl->AddLine(ImVec2(x, G.ruler_y1 - (major ? size * 0.55f : size * 0.3f)), ImVec2(x, G.ruler_y1),
                    ui::col::rgb(major ? ui::col::dim : ui::col::faint));
        if (!major) continue;
        char b[32];
        std::snprintf(b, sizeof b, step >= 1000 ? "%.0f s" : step >= 100 ? "%.1f s" : step >= 10 ? "%.2f s" : "%.3f s", t / 1000.0);
        dl->AddText(ui::font_mono(), size, ImVec2(x + size * 0.22f, G.ruler_y0 + 1), ui::col::rgb(ui::col::dim), b);
    }
}

const char* anchor_label(const align::Anchor& a) {
    switch (a.kind) {
        case align::kStart: return tr("SR start", "开始计时");
        case align::kSector: return tr("checkpoint", "盘点");
        case align::kBall: return tr("ball change", "变球");
        case align::kPoint: return tr("score ball", "分球");
        case align::kFinish: return tr("finish", "通关");
        default: return tr("marked", "手动");
    }
}

}  // namespace

void win::compare_timeline(App& app) {
    g_state = &g_compare_state;
    struct Restore {
        ~Restore() { g_state = &g_edit_state, g_axis = nullptr; }
    } restore;
    const App::CompareAxis& axis = app.compare_axis();
    g_axis = &axis;
    if (axis.records.empty()) {
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        return;
    }
    const float em = ImGui::GetFontSize();
    {
        bool fold = app.compare_options().fold_pauses;
        if (ImGui::Checkbox(tr("Fold pauses", "折叠暂停时间"), &fold)) app.set_compare_fold_pauses(fold);
        ui::tip(tr("On: the time a record is paused takes no room on the shared axis and is not compared. Off: a pause "
                   "runs on the axis like any other time.",
                   "勾选：记录暂停的时间在共用时间轴上不占位置，不参与对比。不勾选：暂停的时间和其他时间一样正常显示。"));
    }
    const align::Layout& L = app.compare_axis().layout;  // the checkbox may have rebuilt it
    ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 top = ImGui::GetCursorScreenPos();

    // The shared geometry: x range, view (in axis steps), ruler and scroll bar.
    Geo base;
    base.left = top.x;
    base.x0 = top.x + label_column(em);
    base.x1 = top.x + std::max(avail.x, em * 12);
    base.span = std::max(L.length, 1.0);
    // a frame is about 1000/264 units of the game-time axis: the same closest zoom in pixels per frame
    base.max_zoom = kMaxZoom * 264.0 / 1000.0;
    base.first = S().first;
    base.zoom = S().zoom > 0 ? S().zoom : min_zoom(base);
    clamp_view(base);
    const float ruler_h = em * 1.6f, bar_h = em * 0.75f, head_h = em * 1.25f;
    base.ruler_y0 = top.y;
    base.ruler_y1 = top.y + ruler_h;

    // The blocks: head, events, the six keys (Q, Esc and Enter folded into one row unless expanded).
    std::vector<Block> blocks;
    const int key_rows = S().more_keys ? 9 : 6;
    const int rows_per = 1 + key_rows + (S().more_keys ? 0 : 1);
    const float room = avail.y - ruler_h - bar_h - 8;
    // the rows share the window's height, down to a readable size; below that the window scrolls (the wheel over the
    // names on the left)
    const float row_h =
        std::clamp((room - head_h * float(axis.records.size())) / float(rows_per * int(axis.records.size())), em * 0.9f, em * 1.4f);
    float y = base.ruler_y1;
    for (size_t k = 0; k < axis.records.size(); ++k) {
        Block b;
        b.id = axis.records[k];
        b.G = base;
        b.G.L = &L, b.G.rec = k;
        b.G.ruler_y0 = b.G.ruler_y1 = b.G.states_y0 = b.G.states_y1 = -1e9f;  // the shared ruler is the window's own
        b.d = b.id.game ? Data{} : load(app, b.id.record);
        b.y0 = y;
        y += head_h;
        b.rows.push_back({Lane::events, -1, 0, 0, 0});
        for (int key = 0; key < key_rows; ++key) b.rows.push_back({Lane::key, key, 1u << key, 0, 0});
        if (!S().more_keys) b.rows.push_back({Lane::more, -1, kMoreBits, 0, 0});
        for (Row& r : b.rows) r.y0 = y, r.y1 = y + row_h, y += row_h;
        b.y1 = y;
        blocks.push_back(std::move(b));
    }
    base.bar_y0 = y + 4;
    base.bar_y1 = base.bar_y0 + bar_h;
    for (Block& b : blocks) b.G.bar_y0 = base.bar_y0, b.G.bar_y1 = base.bar_y1;

    ImGui::InvisibleButton("##cmp_canvas", ImVec2(base.x1 - base.left, base.bar_y1 - top.y),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);
    bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const ImVec2 m = ImGui::GetIO().MousePos;
    // The ruler stays at the top of what the window shows when the blocks scroll.
    {
        const float shown_top = ImGui::GetWindowPos().y + ImGui::GetCursorStartPos().y + ImGui::GetScrollY();
        base.ruler_y0 = std::max(top.y, shown_top);
        base.ruler_y1 = base.ruler_y0 + ruler_h;
    }
    if (hovered && m.x < base.x0 && ImGui::GetIO().MouseWheel != 0 && ImGui::GetScrollMaxY() > 0) {
        ImGui::SetScrollY(ImGui::GetScrollY() - ImGui::GetIO().MouseWheel * em * 4);
        hovered = false;  // the wheel scrolled the blocks, it does not zoom
    }
    // the axis point under px
    auto step_at = [&](float px) { return base.first + double(px - base.x0) / base.zoom; };
    const double centre = 0.0;  // the playhead is drawn at its point
    auto x_of_step = [&](double t) { return base.x0 + float((t - base.first) * base.zoom); };

    // The shared ruler: a press scrubs the axis; right click on an anchor removes it.
    const bool on_ruler = m.y >= base.ruler_y0 && m.y < base.ruler_y1 && m.x >= base.x0 && m.x < base.x1;
    if (hovered && on_ruler && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) g_cui.scrubbing = true;
    if (g_cui.scrubbing) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            g_cui.scrubbing = false;
        } else {
            // frame by frame: the start of the current record's frame under the mouse (the reference's when the
            // current record is not on the axis), unless the record waits there for the others
            double t = step_at(std::clamp(m.x, base.x0, base.x1 - 1));
            const size_t k = size_t(std::max(app.compare_axis().index_of(app.record), 0));
            if (k < L.frames.size() && L.frames[k] > 0 && !L.waits(k, t)) t = L.pos_of(k, L.frame_at(k, t));
            app.compare_seek(t);
        }
    }
    // the used anchors and where they are on the axis: the start of the segment after each
    std::vector<std::pair<const align::Anchor*, double>> used;
    {
        size_t seg = 1;
        for (const align::Anchor& a : L.anchors)
            if (a.state == align::Anchor::used && seg < L.segments.size()) used.push_back({&a, L.segments[seg++].start});
    }
    if (hovered && on_ruler && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        for (const auto& [a, t] : used)
            if (std::fabs(x_of_step(double(t)) - m.x) < em * 0.6f) {
                g_cui.anchor_menu = a->key;
                ImGui::OpenPopup("##cmp_anchor");
            }
    if (ImGui::BeginPopup("##cmp_anchor")) {
        for (const align::Anchor& a : L.anchors)
            if (a.key == g_cui.anchor_menu) ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", compare_anchor_name(a).c_str());
        if (g_cui.anchor_menu.rfind("manual:", 0) == 0) {
            if (ImGui::MenuItem(tr("Remove this anchor", "移除这个锚点")))
                app.remove_compare_manual(size_t(std::atoi(g_cui.anchor_menu.c_str() + 7)));
        } else if (ImGui::MenuItem(tr("Remove this anchor", "移除这个锚点"))) {
            app.set_compare_anchor_off(g_cui.anchor_menu, true);
        }
        ImGui::EndPopup();
    }

    // A press in another record's block makes it the current record (the original game's traces are not edited).
    Block* cur = nullptr;
    for (Block& b : blocks)
        if (!b.id.game && b.id.record == app.record) cur = &b;
    if (hovered && !g_cui.scrubbing && !on_ruler &&
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
        for (Block& b : blocks)
            if (m.y >= b.y0 && m.y < b.y1 && !b.id.game && b.id.record != app.record) {
                win::timeline_end_paint(app);
                app.select_record(b.id.record);
                app.sync_compare_frame();
                cur = &b;
                S().drag = Drag{};
            }
    // The current block takes the mouse and the keys as the Edit workspace's timeline does.
    if (cur && !g_cui.scrubbing) {
        const bool in_cur = m.y >= cur->y0 && m.y < cur->y1;
        const bool on_bar = m.y >= base.bar_y0 && m.y < base.bar_y1;
        mouse(app, cur->G, cur->rows, cur->d, hovered && !on_ruler && (in_cur || on_bar));
        keyboard(app, cur->d, cur->G, focused);
        clamp_view(cur->G);
        Hit h = hit_test(cur->G, cur->rows, cur->d, m);
        if (hovered && in_cur && !on_ruler && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && h.zone == Hit::lane && cur->d.n > 0) {
            S().menu_frame = h.frame, S().menu_key = -1, S().menu_marker = 0;
            if (cur->rows[size_t(h.row)].lane == Lane::key && h.clip) S().menu_key = cur->rows[size_t(h.row)].key, S().menu_clip = *h.clip;
            S().menu_split = boundary_at(cur->G, ImGui::GetIO().MousePos.x);
            ImGui::OpenPopup("##timeline_menu");
        }
        base.first = cur->G.first, base.zoom = cur->G.zoom;
        for (Block& b : blocks) b.G.first = base.first, b.G.zoom = base.zoom;
    } else if (hovered && (ImGui::GetIO().MouseWheel != 0 || ImGui::GetIO().MouseWheelH != 0)) {
        // no current block: the wheel still zooms and scrolls the axis
        ImGuiIO& io = ImGui::GetIO();
        float wy = io.MouseWheel, wx = io.MouseWheelH;
        if (io.KeyShift) wx += wy, wy = 0;
        if (wx != 0) base.first -= double(wx) * base.visible() * 0.08;
        if (wy != 0) {
            const double at = base.first + double(std::clamp(m.x, base.x0, base.x1) - base.x0) / base.zoom;
            base.zoom *= std::pow(1.25, double(wy));
            clamp_view(base);
            base.first = at - double(std::clamp(m.x, base.x0, base.x1) - base.x0) / base.zoom;
        }
        clamp_view(base);
        for (Block& b : blocks) b.G.first = base.first, b.G.zoom = base.zoom;
    }
    // Keep the playhead in view when it moves by itself (playback, stepping).
    if (app.compare_t != g_cui.last_t && !g_cui.scrubbing && S().drag.kind == Gesture::none) {
        const double t = app.compare_t;
        if (t < base.first || t + 1 > base.first + base.visible()) {
            base.first = app.playing && t > base.first ? t - base.visible() * 0.05 : t - base.visible() * 0.5;
            clamp_view(base);
            for (Block& b : blocks) b.G.first = base.first;
        }
    }

    // ---- draw
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float right = base.x1;
    for (size_t k = 0; k < blocks.size(); ++k) {
        Block& b = blocks[k];
        const bool is_cur = &b == cur;
        const uint32_t colour = compare_colour(k);
        // head: the record's colour and name
        dl->AddRectFilled(ImVec2(b.G.left, b.y0), ImVec2(right, b.y0 + head_h), ui::col::rgb(ui::col::panel));
        dl->AddRectFilled(ImVec2(b.G.left, b.y0), ImVec2(b.G.left + em * 0.3f, b.y1), ui::col::rgb(colour));
        std::string name = app.trace_name(b.id) + (k == 0 ? tr("  · reference", "  · 参考") : "");
        if (is_cur) name += tr("  · editing", "  · 编辑中");
        dl->AddText(ImVec2(b.G.left + em * 0.6f, b.y0 + (head_h - em) * 0.5f), ui::col::rgb(is_cur ? ui::col::bright : colour),
                    name.c_str());
        dl->AddRectFilled(ImVec2(b.G.x0, b.rows.front().y0), ImVec2(right, b.rows.back().y1), ui::col::rgb(ui::col::well, ui::overlay_alpha()));
        dl->PushClipRect(ImVec2(b.G.left, b.rows.front().y0), ImVec2(right, b.rows.back().y1), true);
        for (const Row& r : b.rows) {
            dl->AddLine(ImVec2(b.G.left, r.y1 - 0.5f), ImVec2(right, r.y1 - 0.5f), ui::col::rgb(0x1f232a));
            draw_label(dl, b.G, r);
        }
        dl->PushClipRect(ImVec2(b.G.x0, b.rows.front().y0), ImVec2(right, b.rows.back().y1), true);
        if (b.id.game) {
            dl->AddText(ImVec2(b.G.x0 + em, b.rows.front().y0 + em * 0.3f), ui::col::rgb(ui::col::dim),
                        tr("the original game's trace: its keys are the record's", "原版游戏的轨迹：按键与记录相同"));
        }
        for (const Row& r : b.rows) {
            if (r.lane == Lane::events) draw_events(dl, b.G, b.d, r);
            else if (b.d.n > 0) draw_key_lane(dl, b.G, b.d, r, is_cur ? app.selection : Selection{});
        }
        if (is_cur && !app.selection.empty()) {
            const Selection& sel = app.selection;
            float a = b.G.x(double(sel.first)), c = std::max(b.G.x(double(sel.first + sel.count)), a + 1);
            for (const Row& r : b.rows)
                if (sel.tracks == BTS_TRACK_ALL || (sel.tracks & r.bits))
                    dl->AddRectFilled(ImVec2(a, r.y0), ImVec2(c, r.y1), ui::col::rgb(ui::col::accent, 40));
        }
        // Where the record waits for the others: hatched, with how long when there is room.
        for (const align::Layout::Gap& gp : L.gaps(k)) {
            const float a = std::max(x_of_step(double(gp.from)), b.G.x0), c = std::min(x_of_step(double(gp.to)), right);
            if (c <= a) continue;
            dl->AddRectFilled(ImVec2(a, b.rows.front().y0), ImVec2(c, b.rows.back().y1), ui::col::rgb(ui::col::panel, 235));
            hatch(dl, ImVec2(a, b.rows.front().y0), ImVec2(c, b.rows.back().y1), ui::col::rgb(colour, 40), 10);
            std::string w = std::string(tr("waits ", "等待 ")) + app.compare_span_text(gp.to - gp.from);
            if (c - a > text_w(em * 0.85f, w.c_str()) + em)
                dl->AddText(ui::font_ui(), em * 0.85f, ImVec2(a + em * 0.4f, b.rows.front().y0 + 2), ui::col::rgb(colour), w.c_str());
        }
        dl->PopClipRect();
        dl->PopClipRect();
    }
    // The ruler over the blocks, then the anchors: a line across the blocks and a tag in the ruler.
    // (from the window's top: the padding above the ruler shows no scrolled block either)
    dl->AddRectFilled(ImVec2(base.left, base.ruler_y0 > top.y ? ImGui::GetWindowPos().y : base.ruler_y0), ImVec2(right, base.ruler_y1),
                      ui::col::rgb(ui::col::panel));
    draw_time_ruler(dl, base);
    dl->PushClipRect(ImVec2(base.x0, base.ruler_y0), ImVec2(right, y), true);
    for (const auto& [a, t] : used) {
        const float x = x_of_step(double(t));
        dashed_vline(dl, x, base.ruler_y1, y, ui::col::rgb(ui::col::info, 170));
        tag(dl, x + 2, base.ruler_y0 + ruler_h * 0.45f, base.ruler_y1, anchor_label(*a), ui::col::info, 0.85f, em * 6);
    }
    // the frames marked so far for an anchor by hand
    for (size_t k = 0; k < app.compare_marking.size() && k < blocks.size(); ++k)
        if (app.compare_marking[k] >= 0) {
            const float x = blocks[k].G.x(double(app.compare_marking[k]) + 0.5);
            dl->AddLine(ImVec2(x, blocks[k].y0), ImVec2(x, blocks[k].y1), ui::col::rgb(ui::col::warn), 2.0f);
        }
    dl->PopClipRect();
    // The playhead across everything.
    const float px = x_of_step(app.compare_t + centre);
    if (px >= base.x0 && px <= right) {
        dl->AddLine(ImVec2(px, base.ruler_y0 + ruler_h * 0.35f), ImVec2(px, y), IM_COL32_WHITE, 2.0f);
        const float sz = em * 0.35f;
        dl->AddTriangleFilled(ImVec2(px - sz, base.ruler_y0), ImVec2(px + sz, base.ruler_y0), ImVec2(px, base.ruler_y0 + sz * 1.4f),
                              IM_COL32_WHITE);
    }
    // Scroll bar: the whole axis, the view as the thumb.
    dl->AddRectFilled(ImVec2(base.x0, base.bar_y0), ImVec2(right, base.bar_y1), ui::col::rgb(ui::col::field), bar_h * 0.5f);
    {
        const float w = right - base.x0;
        const float a = base.x0 + w * float(base.first / double(base.span)),
                    c = base.x0 + w * float(std::min(1.0, (base.first + base.visible()) / double(base.span)));
        dl->AddRectFilled(ImVec2(a, base.bar_y0), ImVec2(std::max(c, a + 6), base.bar_y1), ui::col::rgb(ui::col::field_border), bar_h * 0.5f);
        const float p = base.x0 + w * float((app.compare_t + centre) / base.span);
        dl->AddLine(ImVec2(p, base.bar_y0), ImVec2(p, base.bar_y1), IM_COL32_WHITE);
    }
    // The ruler's left: the mode, and what a step is.
    dl->AddText(ImVec2(base.left + em * 0.4f, base.ruler_y0 + (ruler_h - em) * 0.5f), ui::col::rgb(ui::col::dim),
                L.position ? tr("same place", "同一位置") : tr("same time", "同一时间"));
    if (hovered && on_ruler && !g_cui.scrubbing)
        ImGui::SetTooltip("%s", tr("Click or drag to move the shared playhead. Right click on an anchor to remove it.",
                                   "单击或拖动移动共用播放头。右键单击锚点可以移除它。"));
    if (!S().drag.error.empty()) ImGui::SetTooltip("%s", S().drag.error.c_str());

    if (cur) {
        context_menu(app, cur->d, cur->G);
        cur->d = load(app, cur->id.record);
        popups(app, cur->d);
    }
    S().first = base.first;
    S().zoom = base.zoom;
    g_cui.last_t = app.compare_t;
}
