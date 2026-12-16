// Dashboard (design 13): VBOX-style gauges of the frame at the playhead, read from the trace: speed and the time
// delta to the Compare reference, a g-circle, heading, the velocity's x, y and z and the horizontal speed, tiles (SR, HS, points, lives, ball, sector,
// sector time, height, spin and its axis, camera, rate, PSI phase), the keys as on a keyboard, and the contact with its pressure. The
// Compare workspace's dashboard shows the same for every compared record, side by side.
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <vector>

using ui::tr;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kTrail = 24;  // dots of the acceleration circle's trail
// The circle's outer ring, u/s²: gravity's size (the inner ring is half of it).
constexpr double kRing = 20.0;
// The accel channels are one PSI's velocity change over one PSI's time. A bounce or a contact impulse changes the
// velocity at once, so in the channel it is a spike of tens of u/s² that lasts one PSI (SR01 around frame 9000:
// 4, then -72, then 4 u/s² again), and a rolling ball has such impulses all the time. The gauge therefore
// shows the mean over this much game time, which is the velocity change over that time; the channels stay raw.
constexpr double kGaugeSmoothS = 0.1;

// What the dashboard shows of the playhead's frame, worked out each UI frame from App::reading(), which reads the
// trace again when the frame or the trace moves (its derived channels at most four times a second while it runs).
struct Gauges {
    bool have = false;   // the trace holds this frame
    bool stale = false;  // ... from an older version of the record
    bool pending = false;  // the derived channels have not been read for this frame yet (a run is streaming in)
    int64_t frame = -1;
    bts_trace_record r{};
    uint32_t keys = 0;   // the trace's keys, or the record's where the trace has no frame
    double speed = kNaN, hspeed = kNaN, lat = kNaN, lon = kNaN, vert = kNaN, heading = kNaN, height = kNaN,
           pressure = kNaN,
           spin = kNaN, spin_heading = kNaN, spin_tilt = kNaN,  // the rotation: rad/s, the axis's direction (deg)
           hs = kNaN,
           hs_pending = kNaN,  // the points of the small score balls in flight
           hs_glow = 0;        // the game's score box glow, 0..1
    double sector_ms = kNaN;   // SR time since the sector started
    double psi_n = kNaN, psi_k = kNaN;  // PSI phase n / k (psi_phase in reading.hpp)
    std::vector<ImVec2> trail;         // (lateral, longitudinal) u/s² before, smoothed like lat and lon
    std::string contact;               // name of the first contact's object
    double vs_ref_ms = kNaN;           // the Compare reference's time delta at this frame
    double split_ms = kNaN;            // ... at the last split passed
};

struct State {
    double pressure_scale = 0;  // the pressure bar's full scale
    bts_record_id pressure_record = -1;
    uint64_t pressure_serial = 0;
} g;

// Where a dashboard reads its frame: the Edit dashboard from App::reading(), a Compare column from its trace.
struct Source {
    const bts_trace* t = nullptr;
    int64_t frame = -1;
    bool have = false, stale = false, pending = false;
    bts_trace_record r{};
    uint32_t keys = 0;
    std::string contact;                                 // the first contact's object, "" if unknown
    std::function<double(const char*)> value;           // a channel at the frame
    std::function<double(int, int64_t)> accel;          // accel_lat (0), accel_long (1), accel_vert (2) at a frame
};

// The Edit dashboard's source: the playhead's frame as App::reading() holds it.
Source edit_source(const Reading& rd, const bts_trace* t) {
    Source s;
    s.t = t, s.frame = rd.frame, s.have = rd.have, s.stale = rd.stale, s.pending = !rd.derived_ready(), s.r = rd.r;
    s.keys = rd.keys;
    if (!rd.contact_names.empty()) s.contact = rd.contact_names[0];
    s.value = [&rd](const char* name) { return rd.value(name); };
    s.accel = [&rd](int which, int64_t i) {
        static const int32_t index[3] = {channel_index("accel_lat"), channel_index("accel_long"), channel_index("accel_vert")};
        return rd.derived_at(index[which], i);
    };
    return s;
}

Gauges gauges(const Source& src) {
    Gauges o;
    o.have = src.have, o.stale = src.stale, o.frame = src.frame, o.r = src.r, o.keys = src.keys;
    const bts_trace* t = src.t;
    if (!o.have || !t) return o;
    const int64_t f = src.frame;
    o.pending = src.pending;
    o.speed = src.value("speed");
    o.hspeed = src.value("hspeed");
    // lat, lon and vert: the channels' mean over the last kGaugeSmoothS of game time (see the constant).
    constexpr int lat = 0, lon = 1, vert = 2;
    const double dt = src.r.delta_ms > 0 ? src.r.delta_ms : 1000.0 / 264;
    const int64_t win = std::clamp<int64_t>(std::llround(kGaugeSmoothS * 1000.0 / dt), 1, 256);
    const int64_t step = std::max<int64_t>(1, win / 6);  // the trail reaches about four windows back
    auto mean = [&](int channel, int64_t end) {  // over (end - win, end]; NaN when no frame there has a value
        double sum = 0;
        int count = 0;
        for (int64_t i = std::max<int64_t>(0, end - win + 1); i <= end; ++i) {
            double v = src.accel(channel, i);
            if (std::isfinite(v)) sum += v, ++count;
        }
        return count ? sum / count : kNaN;
    };
    o.lat = mean(lat, f);
    o.lon = mean(lon, f);
    o.vert = mean(vert, f);
    o.heading = src.value("heading");
    o.height = src.value("height");
    o.spin = src.value("spin");
    o.spin_heading = src.value("spin_heading");
    o.spin_tilt = src.value("spin_tilt");
    o.pressure = src.value("pressure");
    o.hs = src.value("hs");
    o.hs_pending = src.value("hs_pending");
    if (double v = src.value("hs_glow"); v > 0) o.hs_glow = v;
    for (int64_t k = kTrail; k >= 1; --k) {
        if (f - k * step < 0) continue;
        double x = mean(lat, f - k * step), y = mean(lon, f - k * step);
        if (std::isfinite(x) && std::isfinite(y)) o.trail.push_back(ImVec2(float(x), float(y)));
    }
    psi_phase(t, f, 1, &o.psi_n, &o.psi_k);

    // Sector time: SR time since the last checkpoint lit at or before this frame (or since the SR start).
    if (o.r.sr_ms >= 0) {
        double start = 0;
        for (int64_t i = 0, n = bts_trace_event_count(t); i < n; ++i) {
            bts_event_info e{};
            if (bts_trace_event(t, i, &e) != BTS_OK || e.frame > f) break;
            bts_trace_record s{};
            if (e.kind == BTS_EV_SECTOR && bts_trace_frame(t, e.frame, &s) == BTS_OK && s.sr_ms >= 0) start = s.sr_ms;
        }
        o.sector_ms = o.r.sr_ms - start;
    }
    o.contact = src.contact;
    return o;
}

// The time delta against a reference at frame f of the compared trace (the comparison's curve), and at the last split
// passed.
void vs_reference(const bts_comparison* c, int64_t f, Gauges& o) {
    if (!c) return;
    bts_compare_curve curve{};
    if (bts_comparison_curve(c, &curve) == BTS_OK && curve.count > 0) {
        const int64_t* end = curve.frame + curve.count;
        const int64_t* at = std::lower_bound(curve.frame, end, f);
        if (at != end && *at == f) o.vs_ref_ms = curve.dt_ms[at - curve.frame];
    }
    const bts_split* splits = nullptr;
    int32_t n = 0;
    if (bts_comparison_splits(c, &splits, &n) == BTS_OK)
        for (int32_t i = 0; i < n; ++i)
            if (splits[i].frame_other >= 0 && splits[i].frame_other <= f && std::isfinite(splits[i].delta_ms))
                o.split_ms = splits[i].delta_ms;
}

// The pressure bar's full scale of a trace: the 99th percentile of its contact pressures (rare spikes, several times
// the usual reading, would leave the bar nearly empty otherwise). Kept per trace until its valid frames change.
double pressure_scale(const bts_trace* t) {
    static std::map<const bts_trace*, std::pair<int64_t, double>> cache;
    bts_trace_info ti{};
    if (!t || bts_trace_info_get(t, &ti) != BTS_OK) return 0;
    auto it = cache.find(t);
    if (it != cache.end() && it->second.first == ti.valid_frames) return it->second.second;
    if (cache.size() > 32) cache.clear();
    double scale = 0;
    std::vector<double> p(size_t(ti.valid_frames));
    if (!p.empty() && bts_trace_channel(t, "pressure", 0, ti.valid_frames, p.data()) == BTS_OK) {
        p.erase(std::remove_if(p.begin(), p.end(), [](double v) { return !(v > 0); }), p.end());
        if (!p.empty()) {
            auto at = p.begin() + std::ptrdiff_t(double(p.size() - 1) * 0.99);
            std::nth_element(p.begin(), at, p.end());
            scale = *at;
        }
    }
    cache[t] = {ti.valid_frames, scale};
    return scale;
}

// ---- Drawing --------------------------------------------------------------------------------------------------------

bool g_dim = false;      // the frame is stale: draw everything dimmed
bool g_pending = false;  // the derived channels are not read for this frame yet
ImU32 colour(uint32_t rgb) { return ui::col::rgb(rgb, g_dim ? 120 : 255); }

std::string fmt(const char* format, double v) {
    if (!std::isfinite(v)) return "–";
    char buf[48];
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}
// A derived channel's value: "…" while it is being read again.
std::string dfmt(const char* format, double v) { return g_pending && !std::isfinite(v) ? "…" : fmt(format, v); }

// "-0.214 s" with a real minus sign, "+0.100 s".
std::string signed_seconds(double ms) {
    if (!std::isfinite(ms)) return "–";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%s%.3f s", ms < 0 ? "−" : "+", std::fabs(ms) / 1000.0);
    return buf;
}

// Camera quarter (an assumption of the GUI, as the PSI phase): the yaw's nearest quarter turn Q0..Q3 and the
// offset from it.
std::string camera(const bts_trace_record& r) {
    if (!(r.flags & BTS_TF_CAMERA)) return "–";
    double deg = double(r.camera_yaw) * 180.0 / 3.14159265358979323846;
    double q = std::round(deg / 90.0);
    int quarter = ((int(q) % 4) + 4) % 4;
    char buf[32];
    std::snprintf(buf, sizeof buf, "Q%d %+ld°", quarter, std::lround(deg - q * 90.0));
    return buf;
}

// Text at p in the mono or UI font at a size in font units.
void text(ImDrawList* dl, bool mono, float size, ImVec2 p, uint32_t rgb, const std::string& s) {
    dl->AddText(mono ? ui::font_mono() : ui::font_ui(), ImGui::GetFontSize() * size, p, colour(rgb), s.c_str());
}
float text_width(bool mono, float size, const std::string& s) {
    ImFont* f = mono ? ui::font_mono() : ui::font_ui();
    return f->CalcTextSizeA(ImGui::GetFontSize() * size, FLT_MAX, 0, s.c_str()).x;
}

void header(App& app, const Gauges& o) {
    bts_record_info cur = app.current();
    if (!cur.id) {
        ui::note(tr("No record. Open a .tas or a project.", "没有记录。请打开 .tas 或工程。"));
        return;
    }
    if (!o.have) ui::badge(tr("NOT SIMULATED", "未模拟"), ui::col::dim, ui::col::field);
    else if (o.stale) ui::badge(tr("STALE", "过期"), ui::col::warn, ui::col::warn_bg);
    else ui::badge(tr("FRESH", "最新"), ui::col::ok, ui::col::ok_bg);
    ui::tip(tr("Stale: the record changed after this frame was simulated; a run is due or under way.",
               "过期：这一帧模拟之后记录又改了，正在或即将重新模拟。"));
    std::string right = std::string(tr("frame ", "帧 ")) + ui::frames(o.frame) + " · " +
                        (o.have ? ui::seconds(o.r.game_time_ms) : "–");
    // Right-aligned after the badge, or on a line of its own when the record's last frame and time would not fit
    // there (decided from the record and the width, not from the playhead, so the line does not jump).
    ui::push_mono();
    const float widest = ImGui::CalcTextSize((std::string(tr("frame ", "帧 ")) + ui::frames(cur.frames) + " · " +
                                              ui::seconds(cur.game_time_ms)).c_str()).x;
    ui::pop_font();
    const ImGuiStyle& st = ImGui::GetStyle();
    const float badge = ImGui::CalcTextSize(tr("NOT SIMULATED", "未模拟")).x + st.FramePadding.x * 2;
    const float line = ImGui::GetWindowWidth() - st.WindowPadding.x * 2 - st.ScrollbarSize;
    if (badge + st.ItemSpacing.x + widest <= line) ImGui::SameLine();
    else if (widest > line) right = std::string(tr("frame ", "帧 ")) + ui::frames(o.frame);  // the time is a tile below
    ui::push_mono();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(right.c_str()).x));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", right.c_str());
    ui::pop_font();
}

// The big speed and, when comparing, the time delta to the reference.
void speed_row(const Gauges& o) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float fs = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x, big = 3.0f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    std::string v = dfmt("%.1f", o.speed);
    text(dl, true, big, p, ui::col::bright, v);
    float base = p.y + fs * big * 0.78f;  // baseline of the big number, roughly
    text(dl, false, 1.0f, ImVec2(p.x + text_width(true, big, v) + fs * 0.4f, base - fs * 0.75f), ui::col::dim, "u/s");
    if (std::isfinite(o.vs_ref_ms) || std::isfinite(o.split_ms)) {
        std::string d = signed_seconds(o.vs_ref_ms) + tr(" vs ref", " 对比参考");
        uint32_t c = !std::isfinite(o.vs_ref_ms) ? ui::col::dim : o.vs_ref_ms <= 0 ? ui::col::ok : ui::col::error;
        text(dl, true, 1.0f, ImVec2(p.x + w - text_width(true, 1.0f, d), base - fs * 0.75f), c, d);
        if (std::isfinite(o.split_ms)) {
            std::string s = std::string(tr("split ", "分段 ")) + signed_seconds(o.split_ms);
            text(dl, true, 0.9f, ImVec2(p.x + w - text_width(true, 0.9f, s), base - fs * 2.0f), ui::col::dim, s);
        }
    }
    ImGui::Dummy(ImVec2(w, fs * big));
}

// The acceleration circle, in the horizontal plane only: lateral to the right, longitudinal up (braking down); the
// outer ring is kRing (20 u/s², gravity's size), the inner half of it. The vertical axis is a number beside it.
// The values are means over kGaugeSmoothS of game time; a value beyond the outer ring is drawn on it.
void g_circle(const Gauges& o) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float fs = ImGui::GetFontSize(), d = fs * 7.0f, rad = d * 0.5f - 2;
    ImVec2 p = ImGui::GetCursorScreenPos(), c(p.x + d * 0.5f, p.y + d * 0.5f);
    dl->AddCircle(c, rad, colour(ui::col::field_border), 48);
    dl->AddCircle(c, rad * 0.5f, colour(0x2a2f38), 32);
    dl->AddLine(ImVec2(c.x - rad, c.y), ImVec2(c.x + rad, c.y), colour(0x2a2f38));
    dl->AddLine(ImVec2(c.x, c.y - rad), ImVec2(c.x, c.y + rad), colour(0x2a2f38));
    auto at = [&](ImVec2 gv) {
        ImVec2 v(gv.x / float(kRing), -gv.y / float(kRing));
        float len = std::sqrt(v.x * v.x + v.y * v.y);
        if (len > 1.0f) v = ImVec2(v.x / len, v.y / len);
        return ImVec2(c.x + v.x * rad, c.y + v.y * rad);
    };
    for (size_t i = 0; i < o.trail.size(); ++i)
        dl->AddCircleFilled(at(o.trail[i]), fs * 0.16f,
                            ui::col::rgb(ui::col::accent, uint32_t(20 + 70 * (i + 1) / o.trail.size())));
    if (std::isfinite(o.lat) && std::isfinite(o.lon))
        dl->AddCircleFilled(at(ImVec2(float(o.lat), float(o.lon))), fs * 0.38f, colour(ui::col::accent));
    ImGui::Dummy(ImVec2(d, d));
    ui::tip(tr("Acceleration in the horizontal plane, in u/s² (per physics second, as the speed): right = to the "
               "right of the travel, up = gaining horizontal speed, down = losing it. Falling and jumping do not move "
               "the dot: the vertical axis is the number beside it (-20 u/s² in free fall). Averaged over 0.1 s of "
               "game time; rings at 10 and 20 u/s². The raw per-PSI values are the channels accel_lat, accel_long "
               "and accel_vert.",
               "水平面内的加速度，单位 u/s²（按物理秒计，和速度一致）：向右 = 往前进方向的右侧，向上 = 水平速度在增加，"
               "向下 = 在减少。下落和起跳不会移动这个点，垂直方向见旁边的数字（自由下落为 -20 u/s²）。"
               "取 0.1 秒游戏时间内的平均值；内圈 10 u/s²，外圈 20 u/s²。逐 PSI 的原始值见通道 accel_lat、"
               "accel_long 和 accel_vert。"));

    // The three acceleration axes, the heading, then the velocity's world components (x right, y up, z forward on the
    // map) and the horizontal speed: beside the circle in two columns, or one line each, or under the circle when the
    // window is too narrow for either.
    const bool ivp = o.have && (o.r.flags & BTS_TF_IVP);
    auto vel = [&](int c) { return ivp ? fmt("%+.1f", double(o.r.velocity[c])) : std::string("–"); };
    struct Item { const char* label; std::string value; } items[] = {
        // the units go with the labels (the values share a narrow column), but for the degree sign
        {tr("Across u/s²", "横向 u/s²"), dfmt("%+.1f", o.lat)},
        {tr("Along u/s²", "纵向 u/s²"), dfmt("%+.1f", o.lon)},
        {tr("Vertical u/s²", "垂直 u/s²"), dfmt("%+.1f", o.vert)},
        {tr("Heading", "朝向"), dfmt("%.0f°", o.heading)},  // the degree sign reads best on the number
        {tr("Velocity x u/s", "速度 x u/s"), vel(0)},
        {tr("Velocity y (up) u/s", "速度 y（上）u/s"), vel(1)},
        {tr("Velocity z u/s", "速度 z u/s"), vel(2)},
        {tr("Horizontal u/s", "水平速度 u/s"), dfmt("%.1f", o.hspeed)},
    };
    const int count = int(sizeof items / sizeof items[0]);
    // Widths from the text in this font (the system font a platform gives is wider or narrower) and from a fixed
    // widest value, so the layout does not change while the numbers do.
    const float gap = fs * 0.8f, value_w = text_width(true, 1.0f, "-00.0");
    float column[2] = {value_w, value_w}, label_w = 0;
    for (int i = 0; i < count; ++i) {
        float w = text_width(false, 1.0f, items[i].label);
        column[i % 2] = std::max(column[i % 2], w);
        label_w = std::max(label_w, w);
    }
    const float two_w = column[0] + gap + column[1], one_w = label_w + gap * 0.5f + value_w;
    const float full = ImGui::GetContentRegionAvail().x;
    float room = full - d - gap, beside_h = d;
    if (two_w <= room || one_w <= room) {
        ImGui::SameLine(0, gap);
    } else {
        room = full;
        beside_h = 0;
    }
    ImGui::BeginGroup();
    ImVec2 q = ImGui::GetCursorScreenPos();
    float used, block;
    if (two_w <= room) {
        // Two columns, each label above its value; the second column at the half when there is room for it.
        const float pitch = fs * 2.3f, second = std::max(column[0] + gap, (room - fs) * 0.5f);
        block = pitch * float((count - 1) / 2) + fs * 2.1f;
        q.y += std::max(0.0f, (beside_h - block) * 0.5f);
        for (int i = 0; i < count; ++i) {
            ImVec2 cell(q.x + float(i % 2) * second, q.y + float(i / 2) * pitch);
            text(dl, false, 1.0f, cell, ui::col::dim, items[i].label);
            text(dl, true, 1.0f, ImVec2(cell.x, cell.y + fs * 1.15f), ui::col::text, items[i].value);
        }
        used = second + column[1];
    } else {
        // One line each, the label and then its value.
        const float pitch = fs * 1.3f;
        block = pitch * float(count);
        q.y += std::max(0.0f, (beside_h - block) * 0.5f);
        for (int i = 0; i < count; ++i) {
            ImVec2 cell(q.x, q.y + float(i) * pitch);
            text(dl, false, 1.0f, cell, ui::col::dim, items[i].label);
            text(dl, true, 1.0f, ImVec2(cell.x + label_w + gap * 0.5f, cell.y), ui::col::text, items[i].value);
        }
        used = one_w;
    }
    ImGui::Dummy(ImVec2(used, std::max(beside_h, block)));
    ImGui::EndGroup();
}

struct Tile {
    const char* label;
    std::string value;
    const char* tip = nullptr;
    std::string more;   // a second part after the value, in a quieter colour ("+ 120")
    double glow = 0;    // 0..1: the background lit towards the game's score box glow
};

// The background blended from the tile's own colour towards `to` by t (0..1).
uint32_t blend(uint32_t from, uint32_t to, double t) {
    auto ch = [&](int shift) {
        double a = double((from >> shift) & 0xFF), b = double((to >> shift) & 0xFF);
        return uint32_t(std::lround(a + (b - a) * std::clamp(t, 0.0, 1.0))) << shift;
    };
    return ch(16) | ch(8) | ch(0);
}

void tiles(const std::vector<Tile>& list) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float fs = ImGui::GetFontSize(), gap = fs * 0.45f, w = ImGui::GetContentRegionAvail().x;
    int cols = w >= fs * 19.0f ? 3 : w >= fs * 9.0f ? 2 : 1;
    float tw = (w - gap * float(cols - 1)) / float(cols), th = fs * 2.75f, pad = fs * 0.45f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    for (size_t i = 0; i < list.size(); ++i) {
        ImVec2 a(p.x + float(i % cols) * (tw + gap), p.y + float(i / cols) * (th + gap)), b(a.x + tw, a.y + th);
        dl->AddRectFilled(a, b, colour(blend(ui::col::title, ui::col::score_glow, list[i].glow)), 4.0f);
        text(dl, false, 0.85f, ImVec2(a.x + pad, a.y + fs * 0.3f), ui::col::dim, list[i].label);
        // The tile keeps its size whatever it shows, and the value keeps its size when the second part comes and
        // goes: the second part is drawn smaller where the room after the value is short (down to 0.7, on the same
        // baseline), and anything past the tile is clipped.
        const float size = 1.1f, room = tw - pad * 2;
        ImVec2 v(a.x + pad, a.y + fs * 1.3f);
        dl->PushClipRect(a, b, true);
        text(dl, true, size, v, ui::col::bright, list[i].value);
        if (!list[i].more.empty()) {
            const std::string more = " " + list[i].more;
            float x = text_width(true, size, list[i].value), wide = text_width(true, size, more), small = size;
            if (x + wide > room) small = std::clamp(size * (room - x) / wide, 0.7f, size);
            text(dl, true, small, ImVec2(v.x + x, v.y + fs * (size - small) * 0.8f), ui::col::soft, more);
        }
        dl->PopClipRect();
        if (list[i].tip && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b) && ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(fs * 30.0f);  // a long tip wraps instead of running off the screen
            ImGui::TextUnformatted(list[i].tip);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
    int rows = int((list.size() + size_t(cols) - 1) / size_t(cols));
    ImGui::Dummy(ImVec2(w, float(rows) * th + float(rows - 1) * gap));
}

// One key cap: an arrow drawn as an icon, or a label.
void cap(ImDrawList* dl, ImVec2 a, ImVec2 b, bool on, const char* label, ui::Icon icon) {
    dl->AddRectFilled(a, b, colour(on ? ui::col::accent : ui::col::field), 3.0f);
    uint32_t fg = on ? ui::col::on_accent : 0x8a93a3;
    ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    if (!label) {
        ui::draw_icon(dl, icon, c, (b.y - a.y) * 0.45f, colour(fg));
        return;
    }
    float fs = std::min(ImGui::GetFontSize() * 0.9f, (b.y - a.y) * 0.5f);  // (a smaller cap, a smaller label)
    ImVec2 s = ui::font_mono()->CalcTextSizeA(fs, FLT_MAX, 0, label);
    dl->AddText(ui::font_mono(), fs, ImVec2(c.x - s.x * 0.5f, c.y - s.y * 0.5f), colour(fg), label);
}

// The keys: the arrows as the keyboard's inverted T (up above down, left and right beside down), then Shift and
// Space, and Q, Esc and Enter below them.
// The arrows and the other keys side by side, made smaller to fit a narrow window (down to 3/4), else the other
// keys under the arrows.
void keys(uint32_t k) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float fs = ImGui::GetFontSize(), s = fs * 1.9f, gap = fs * 0.25f;
    text(dl, false, 1.0f, ImGui::GetCursorScreenPos(), ui::col::dim, tr("Keys", "按键"));
    ImGui::Dummy(ImVec2(0, fs * 1.1f));
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float avail = ImGui::GetContentRegionAvail().x, units = 3.6f + 5.2f;
    const bool beside = avail >= units * (s + gap) * 0.75f;
    const float k_scale = std::min(1.0f, avail / ((beside ? units : 5.2f) * (s + gap)));
    s *= k_scale, gap *= k_scale;
    auto box = [&](float col, float row, float width) {
        ImVec2 a(p.x + col * (s + gap), p.y + row * (s + gap));
        return std::pair<ImVec2, ImVec2>(a, ImVec2(a.x + width, a.y + s));
    };
    struct Arrow { float col, row; uint32_t bit; ui::Icon icon; } arrows[] = {
        {1, 0, BTS_KEY_UP, ui::Icon::up}, {0, 1, BTS_KEY_LEFT, ui::Icon::left},
        {1, 1, BTS_KEY_DOWN, ui::Icon::down}, {2, 1, BTS_KEY_RIGHT, ui::Icon::right}};
    for (const Arrow& a : arrows) {
        auto [lo, hi] = box(a.col, a.row, s);
        cap(dl, lo, hi, (k & a.bit) != 0, nullptr, a.icon);
    }
    const float x0 = beside ? 3.0f + 0.6f : 0.0f, y0 = beside ? 0.0f : 2.0f;  // after the arrows, or under them
    struct Key { float col, row, width; uint32_t bit; const char* label; } others[] = {
        {x0, y0, 2.6f, BTS_KEY_SHIFT, "Shift"}, {x0 + 2.6f, y0, 2.6f, BTS_KEY_SPACE, "Space"},
        {x0, y0 + 1, 1.0f, BTS_KEY_Q, "Q"}, {x0 + 1.0f, y0 + 1, 1.8f, BTS_KEY_ESC, "Esc"},
        {x0 + 2.8f, y0 + 1, 2.4f, BTS_KEY_ENTER, "Enter"}};
    for (const Key& o : others) {
        auto [lo, hi] = box(o.col, o.row, o.width * s + (o.width - 1) * gap);
        cap(dl, lo, hi, (k & o.bit) != 0, o.label, ui::Icon::up);
    }
    ImGui::Dummy(ImVec2((x0 + 5.2f) * (s + gap), (s + gap) * (y0 + 2) - gap));
}

// scale: the pressure bar's full scale (pressure_scale).
void contact(const Gauges& o, double scale) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float fs = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x;
    std::string line = tr("Contact", "接触");
    if (!o.have || !(o.r.flags & BTS_TF_IVP)) line += " · –";  // no physics object: no contact and no pressure
    else if (o.r.contact_count == 0) line += std::string(" · ") + ui::airborne();
    else {
        line += std::string(" · ") + ui::contact_name(int(o.r.contacts[0].kind));
        if (!o.contact.empty()) line += " · " + o.contact;
        if (o.r.contact_total > 1) {
            char more[32];
            std::snprintf(more, sizeof more, tr(" (+%d)", "（另 %d 个）"), o.r.contact_total - 1);
            line += more;
        }
    }
    if (std::isfinite(o.pressure)) line += std::string(" · ") + tr("pressure ", "压力 ") + fmt("%.1f", o.pressure);
    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->PushClipRect(p, ImVec2(p.x + w, p.y + fs * 1.3f), true);
    text(dl, false, 1.0f, p, ui::col::dim, line);
    dl->PopClipRect();
    float y = p.y + fs * 1.35f, h = fs * 0.45f;
    dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + h), colour(ui::col::field), h * 0.5f);
    if (std::isfinite(o.pressure) && o.pressure > 0 && scale > 0) {
        float frac = float(std::min(1.0, o.pressure / scale));
        dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w * frac, y + h), colour(ui::col::blue), h * 0.5f);
    }
    ImGui::Dummy(ImVec2(w, fs * 1.35f + h));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The bar's full scale is the 99th percentile of this record's contact pressure.",
                                   "满刻度是这个记录接触压力的第 99 百分位数。"));
}

// The gauges below the header, for one record: speed, the acceleration circle, the tiles, the keys and the contact.
void body(const Gauges& o, int32_t level, double scale) {
    ImGui::Spacing();
    speed_row(o);
    ImGui::Spacing();
    g_circle(o);
    ImGui::Spacing();

    const bts_trace_record& r = o.r;
    bool ball = o.have && (r.flags & BTS_TF_BALL);
    double fps = o.have && r.delta_ms > 0 ? 1000.0 / r.delta_ms : kNaN;
    std::string sector = o.have && r.sector > 0 ? std::to_string(level) + "-" + std::to_string(r.sector) : "–";
    char psi[32] = "–";
    if (o.psi_k == 1) std::snprintf(psi, sizeof psi, "%.0f PSI", o.psi_n);
    else if (o.psi_k > 1) std::snprintf(psi, sizeof psi, "%.0f / %.3g", o.psi_n, o.psi_k);
    tiles({
        {"SR", o.have && r.sr_ms >= 0 ? ui::sr(r.sr_ms) : "–"},
        {"HS", dfmt("%.0f", o.hs),
         tr("Points + lives × life bonus + level bonus (100 × level). While small score balls are flying to the ball, "
            "the second number is their points, 20 each: they are added as the balls arrive, lost for the balls that "
            "have not arrived when the next checkpoint is reached, and counted for the balls still flying at the level "
            "end. The tile lights up when points are added, as the game's score box does.",
            "分数 + 生命 × 每条生命的奖励分 + 关卡奖励（关卡号 × 100）。有分数小球正在飞向球时，第二个数是它们的分数，"
            "每个 20 分：小球到达时加上；到下一个盘点时还没到达的不计分；过关时还在飞的照样计入。"
            "加分时这一格会像游戏里的分数框一样亮起。"),
         o.hs_pending > 0 ? "+ " + fmt("%.0f", o.hs_pending) : "", o.hs_glow},
        {tr("Sector", "小节"), sector},
        {tr("Points", "分数"), o.have ? std::to_string(r.points) : "–"},
        {tr("Lives", "生命"), o.have ? std::to_string(r.lives) : "–"},
        {tr("Sector time", "小节用时"), fmt("%.3f", o.sector_ms / 1000.0),
         tr("SR time since the last checkpoint was lit.", "自上一个盘点点燃以来的 SR 时间。")},
        {tr("Ball", "球"), ball ? ui::ball_name(r.ball_type) : "–"},
        {tr("Height", "高度"), dfmt("%.1f", o.height),
         tr("Touching: centre to the lowest contact under the ball. In the air: centre above the floor below.",
            "接触时：球心到下方最低接触点；空中：球心到下方地面的高度。")},
        {tr("Spin rad/s", "转速 rad/s"), dfmt("%.1f", o.spin),
         tr("How fast the ball turns: its angular velocity in radians per physics second (as the speed; 6.28 is one "
            "turn). A wood or stone ball rolling without slipping turns at its speed / 2. The channel spin.",
            "球转得多快：角速度，单位为弧度每物理秒（和速度一样按物理秒计；6.28 是一圈）。"
            "木球或石球不打滑地滚动时，转速等于速度 / 2。通道 spin。")},
        {tr("Spin axis", "转轴"),
         !std::isfinite(o.spin_tilt) ? "–"
         : !std::isfinite(o.spin_heading) ? fmt("%+.0f°", o.spin_tilt)
                                          : fmt("%.0f°", o.spin_heading) + " " + fmt("%+.0f°", o.spin_tilt),
         tr("The direction the rotation axis points (the angular velocity's): first its horizontal direction, as the "
            "Heading (0° = +z, 90° = +x), then how far it points above (+) or below (-) the horizontal. Rolling "
            "straight ahead the axis points to the right of the travel, so its direction is the Heading + 90°; seen "
            "from the axis's tip the ball turns clockwise. Channels spin_heading and spin_tilt.",
            "转轴指向的方向（角速度的方向）：先是它的水平方向，和“朝向”一样（0° = +z，90° = +x），然后是它比水平面"
            "高（+）或低（-）多少度。直着向前滚动时，转轴指向前进方向的右侧，所以方向是“朝向”+ 90°；从转轴的尖端"
            "看，球顺时针转。通道 spin_heading 和 spin_tilt。")},
        {tr("Camera", "视角"), o.have ? camera(r) : "–",
         tr("The camera yaw's nearest quarter turn and the offset from it.", "视角朝向最近的四分之一圈及其偏差。")},
        {tr("Rate", "帧率"), fmt("%.0f", fps)},
        {tr("PSI phase", "PSI 相位"), psi,
         tr("Above 132 fps, n / k: n frames since the last PSI, with k frames per PSI; the frame that holds the "
            "PSI reads k / k. At 132 fps and below: the PSIs this frame holds. (The GUI's reading; not a core channel.)",
            "高于 132 fps 时为 n / k：距上一个 PSI 的帧数 n，每个 PSI 有 k 帧；执行 PSI 的那一帧为 k / k。"
            "132 fps 及以下：这一帧执行的 PSI 数。（GUI 的算法，不是核心的通道。）")},
        {tr("Game time", "游戏时间"), o.have ? fmt("%.3f", r.game_time_ms / 1000.0) : "–"},
    });
    ImGui::Spacing();
    keys(o.keys);
    ImGui::Spacing();
    contact(o, scale);
}

}  // namespace

void win::dashboard(App& app) {
    const Reading& rd = app.reading();
    bts_trace* t = app.trace(app.record);
    bts_trace_info ti{};
    if (t && bts_trace_info_get(t, &ti) != BTS_OK) t = nullptr;
    // The pressure bar's full scale, taken again when the reading copies the derived channels again (the core has
    // just computed "pressure" then, so it does not compute it again here).
    if (t && (g.pressure_record != app.record || g.pressure_serial != rd.derived_serial)) {
        g.pressure_scale = pressure_scale(t);
        g.pressure_record = app.record;
        g.pressure_serial = rd.derived_serial;
    }
    Gauges o = gauges(edit_source(rd, t));
    // The time delta against the Compare reference, when this record is the one compared.
    if (o.have && app.record == app.compare_other) vs_reference(app.comparison(), o.frame, o);

    header(app, o);
    if (!app.record) return;
    g_dim = o.stale;
    g_pending = o.pending;
    body(o, rd.level, g.pressure_scale);
    g_dim = g_pending = false;
}

// Compare workspace: one column per record of the shared axis (the reference first), each the whole dashboard of the
// frame it shows at the Compare playhead (App::compare_axis), with its time against the reference at the same place
// (the Compare curves' Δt) and at the last split. A record that waits for the others at an anchor says so in its head.
void win::compare_dashboard(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    if (axis.records.empty()) {
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        return;
    }
    const align::Layout& L = axis.layout;
    const int records = int(axis.records.size());
    const float fs = ImGui::GetFontSize();
    // Side by side while each column has a dashboard's width (14 em), else one under the other: a narrow window
    // scrolls down, not sideways.
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool stacked = records > 1 && (avail - fs * float(records)) / float(records) < fs * 14.0f;
    const int cols = stacked ? 1 : records;
    if (!ImGui::BeginTable("##cmp_dash", cols, (stacked ? ImGuiTableFlags_BordersInnerH : ImGuiTableFlags_BordersInnerV) |
                                                   ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY))
        return;
    const float width = stacked ? avail - ImGui::GetStyle().ScrollbarSize : (avail - fs * float(cols)) / float(cols);
    for (int k = 0; k < cols; ++k)
        ImGui::TableSetupColumn(("##c" + std::to_string(k)).c_str(), ImGuiTableColumnFlags_WidthFixed, width);
    if (!stacked) ImGui::TableNextRow();
    for (int k = 0; k < records; ++k) {
        if (stacked) ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushID(k);
        const TraceRef id = axis.records[size_t(k)];
        const bts_trace* t = app.trace_of(id);
        const int64_t f = L.frame_at(size_t(k), app.compare_t);
        Source src;
        src.t = t, src.frame = f;
        bts_trace_info ti{};
        src.have = t && bts_trace_info_get(t, &ti) == BTS_OK && f >= 0 && f < ti.frames &&
                   bts_trace_frame(t, f, &src.r) == BTS_OK;
        const bts_frame* frames = nullptr;
        int64_t n = 0;
        if (!id.game && bts_record_frames(app.project, id.record, &frames, &n) == BTS_OK && f < n) src.keys = frames[f].keys;
        else if (src.have) src.keys = src.r.keys;
        if (src.have && src.r.contact_count > 0)
            if (const bts_level* data = app.level_data(id.record))
                if (const char* name = bts_level_name(data, src.r.contacts[0].other)) src.contact = name;
        src.value = [t, f](const char* name) {
            double v = kNaN;
            if (bts_trace_channel(t, name, f, 1, &v) != BTS_OK) v = kNaN;
            return v;
        };
        src.accel = [t](int which, int64_t i) {
            static const char* const names[3] = {"accel_lat", "accel_long", "accel_vert"};
            double v = kNaN;
            if (bts_trace_channel(t, names[which], i, 1, &v) != BTS_OK) v = kNaN;
            return v;
        };
        Gauges o = gauges(src);
        if (k > 0 && o.have) {
            uint64_t serial = 0;
            std::string error;
            vs_reference(app.comparison(axis.records[0], id, &serial, &error), f, o);
        }
        // Head: the record's colour and name, its frame, and whether it waits.
        ImGui::TextColored(ui::col::vec(compare_colour(size_t(k))), "%s%s", k == 0 ? "◆ " : "● ", app.trace_name(id).c_str());
        double waiting = 0;
        for (const align::Layout::Gap& gap : L.gaps(size_t(k)))
            if (app.compare_t >= gap.from && app.compare_t < gap.to) waiting = gap.to - app.compare_t;
        ui::push_mono();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s %s", tr("frame", "帧"), ui::frames(f).c_str());
        ui::pop_font();
        if (waiting > 0) {
            ImGui::SameLine();
            ImGui::TextColored(ui::col::vec(ui::col::warn), tr("waits %s", "等待 %s"), app.compare_span_text(waiting).c_str());
        }
        bts_record_info ri{};
        const int32_t level = bts_record_info_get(app.project, id.record, &ri) == BTS_OK ? ri.level : 0;
        body(o, level, pressure_scale(t));
        ImGui::PopID();
    }
    ImGui::EndTable();
}
