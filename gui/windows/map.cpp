// Map (design 12.2, 13): the level from above, x to the right and z upward. z is never flipped: the game is
// left-handed, so this is the view from above. The floors (shaded by height), rails, death zones and objects come from
// the session's level data and are drawn as vectors with the draw list, so they stay sharp at any zoom. On top: the
// routes of the shown records, coloured by a channel, by Δt against the Compare reference, or by record colour; the
// markers and map marks; the ball and the camera direction at the playhead.
// Mouse: hover shows the nearest frame of the current record and a click seeks to it; drag pans, the wheel zooms, the
// right button opens a menu to add or remove markers and map marks.
#define IMGUI_DEFINE_MATH_OPERATORS
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <imgui_internal.h>  // ImRect, ImMin, ImMax

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using ui::tr;

namespace {

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr uint32_t kBackground = 0x12151a, kMechanism = 0x8a93a0, kMark = 0x7cc0ff, kNoValue = 0x6f7887,
                   kReference = 0xa3abb8;

// ---- Colours -------------------------------------------------------------------------------------------------------

ImU32 mix(uint32_t a, uint32_t b, float t, int alpha = 255) {
    auto ch = [&](int s) { return float((a >> s) & 255) + (float((b >> s) & 255) - float((a >> s) & 255)) * t; };
    return IM_COL32(int(ch(16)), int(ch(8)), int(ch(0)), alpha);
}

// The palettes of the colour rules (design 12.2). Viridis starts at its blue, as in the Main mockup, because its dark
// purple end disappears on the dark map; "delta" is the Compare mockup's Δt scale (ahead blue, behind orange).
ImU32 palette(const std::string& name, float u, int alpha = 255) {
    static const std::vector<uint32_t> viridis = {0x31688e, 0x21918c, 0x5ec962, 0xfde725},
                                       turbo = {0x30123b, 0x4683f7, 0x1be5b5, 0xa5fb39, 0xfaa52e, 0xbe1604},
                                       diverging = {0x3b4cc0, 0xdddddd, 0xb40426}, grey = {0x505050, 0xf0f0f0},
                                       delta = {0x4aa8ff, 0xc9d6e3, 0xffb070};
    const auto& s = name == "turbo" ? turbo : name == "diverging" ? diverging : name == "grey" ? grey
                    : name == "delta" ? delta : viridis;
    u = std::clamp(u, 0.0f, 1.0f) * float(s.size() - 1);
    size_t i = std::min(size_t(u), s.size() - 2);
    return mix(s[i], s[i + 1], u - float(i), alpha);
}

// How the current record's route is coloured. "" = record colour; "dt" = Δt against the Compare reference.
struct Colouring {
    const char* channel;
    const char* en;
    const char* zh;
    const char* unit;
};
const Colouring kColourings[] = {
    {"", "Record colour", "记录颜色", ""},
    {"speed", "Speed", "速度", "u/s"},
    {"velocity.x", "Velocity x", "速度 x", "u/s"},
    {"velocity.y", "Velocity y (up)", "速度 y（上）", "u/s"},
    {"velocity.z", "Velocity z", "速度 z", "u/s"},
    {"accel.x", "Acceleration x", "加速度 x", "u/s²"},
    {"accel.y", "Acceleration y (up)", "加速度 y（上）", "u/s²"},
    {"accel.z", "Acceleration z", "加速度 z", "u/s²"},
    {"height", "Height above floor", "离地高度", "u"},
    {"contact", "Contact", "接触", ""},
    {"ball_type", "Ball type", "球的种类", ""},
    {"sector", "Sector", "小节", ""},
    {"keys", "Arrow keys", "方向键", ""},
    {"psi_phase", "PSI phase", "PSI 相位", ""},
    {"dt", "Δt vs reference", "Δt（对比参考）", "s"},
};

// Channels whose values are kinds, not amounts: drawn with fixed colours and named in the legend.
struct Category {
    int value;
    uint32_t colour;
};
const std::vector<Category> kContact = {
    {0, 0x7cc0ff},  {BTS_CONTACT_FLOOR, 0x8fe0a8}, {BTS_CONTACT_RAIL, 0xe0a030},   {BTS_CONTACT_STOPPER, 0xff6b6b},
    {BTS_CONTACT_WOOD, 0xd27a5a}, {BTS_CONTACT_MODULE, 0xb083ff}, {BTS_CONTACT_BALL, 0xe8c34a},
};
const std::vector<Category> kBallType = {
    {BTS_BALL_WOOD, 0xd27a5a}, {BTS_BALL_STONE, 0xa3abb8}, {BTS_BALL_PAPER, 0xf0f2f5},
};
// The arrow keys held, as the player steers: none, one of eight directions (up = forward), or both keys of a pair.
enum KeyState { none, up, down, left, right, up_left, up_right, down_left, down_right, opposed };
const std::vector<Category> kKeyState = {
    {none, 0x8a93a3},      {up, 0x5ec962},        {down, 0xff6b6b},       {left, 0x4aa8ff},       {right, 0xe0a030},
    {up_left, 0x40d0c0},   {up_right, 0xb8e05a},  {down_left, 0xb083ff},  {down_right, 0xff9a3c}, {opposed, 0xf0f2f5},
};
int key_state(uint32_t keys) {
    bool u = (keys & BTS_KEY_UP) != 0, d = (keys & BTS_KEY_DOWN) != 0, l = (keys & BTS_KEY_LEFT) != 0,
         r = (keys & BTS_KEY_RIGHT) != 0;
    if ((u && d) || (l && r)) return opposed;
    if (u) return l ? up_left : r ? up_right : up;
    if (d) return l ? down_left : r ? down_right : down;
    return l ? left : r ? right : none;
}
const char* key_state_name(int v) {
    switch (v) {
        case up: return tr("up", "上");
        case down: return tr("down", "下");
        case left: return tr("left", "左");
        case right: return tr("right", "右");
        case up_left: return tr("up + left", "上 + 左");
        case up_right: return tr("up + right", "上 + 右");
        case down_left: return tr("down + left", "下 + 左");
        case down_right: return tr("down + right", "下 + 右");
        case opposed: return tr("opposite keys", "相反的键");
        default: return tr("none", "无");
    }
}
const std::vector<Category>* categories(const std::string& channel) {
    return channel == "contact" ? &kContact : channel == "ball_type" ? &kBallType : channel == "keys" ? &kKeyState : nullptr;
}
const char* category_name(const std::string& channel, int v) {
    if (channel == "contact") return v == 0 ? ui::airborne() : ui::contact_name(v);
    if (channel == "ball_type") return ui::ball_name(v);
    return key_state_name(v);
}

// ---- Symbols, shared by the map and its legend ---------------------------------------------------------------------

enum class Sym { dot, ring, triangle, triangle_filled, square, diamond, diamond_hollow, cross_ring, line, dashed };

void symbol(ImDrawList* dl, Sym s, ImVec2 c, float r, ImU32 col) {
    float t = std::max(1.5f, r * 0.4f);
    switch (s) {
        case Sym::dot: dl->AddCircleFilled(c, r, col); break;
        case Sym::ring: dl->AddCircle(c, r, col, 0, t); break;
        case Sym::triangle:
        case Sym::triangle_filled: {
            ImVec2 a(c.x, c.y - r * 1.25f), b(c.x + r * 1.1f, c.y + r * 0.8f), d(c.x - r * 1.1f, c.y + r * 0.8f);
            if (s == Sym::triangle) dl->AddTriangle(a, b, d, col, t);
            else dl->AddTriangleFilled(a, b, d, col);
            break;
        }
        case Sym::square: dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, 0.0f, t); break;
        case Sym::diamond:
        case Sym::diamond_hollow: {
            float q = r * 1.3f;
            ImVec2 a(c.x, c.y - q), b(c.x + q, c.y), d(c.x, c.y + q), e(c.x - q, c.y);
            if (s == Sym::diamond) dl->AddQuadFilled(a, b, d, e, col);
            else dl->AddQuad(a, b, d, e, col, t);
            break;
        }
        case Sym::cross_ring:
            dl->AddCircle(c, r, col, 0, 1.0f);
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col);
            dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), col);
            break;
        case Sym::line: dl->AddLine(ImVec2(c.x - r * 2, c.y), ImVec2(c.x + r * 2, c.y), col, 2.5f); break;
        case Sym::dashed:
            for (int i = 0; i < 3; ++i) {
                float x = c.x - r * 2 + float(i) * r * 1.6f;
                dl->AddLine(ImVec2(x, c.y), ImVec2(x + r * 0.9f, c.y), col, 2.0f);
            }
            break;
    }
}

struct ObjectLook {
    Sym sym;
    uint32_t colour;
    const char* en;
    const char* zh;
};
// The map symbol of an object kind; sym == line means "not drawn".
ObjectLook object_look(uint32_t kind) {
    switch (kind) {
        case BTS_OBJ_SPAWN: return {Sym::triangle_filled, ui::col::ok, "spawn", "出生点"};
        case BTS_OBJ_CHECKPOINT: return {Sym::triangle, ui::col::checkpoint, "checkpoint", "盘点"};
        case BTS_OBJ_RESET_POINT: return {Sym::ring, 0x8a6a48, "respawn point", "重生点"};
        case BTS_OBJ_AIRSHIP: return {Sym::cross_ring, ui::col::bright, "airship", "飞船"};
        case BTS_OBJ_EXTRA_POINT: return {Sym::dot, ui::col::score_ball, "score ball", "分数球"};
        case BTS_OBJ_EXTRA_LIFE: return {Sym::dot, ui::col::extra_life, "extra life", "生命球"};
        case BTS_OBJ_TRAFO_WOOD: return {Sym::square, ui::col::trafo, "wood trafo", "木球变球器"};
        case BTS_OBJ_TRAFO_STONE: return {Sym::square, ui::col::trafo, "stone trafo", "石球变球器"};
        case BTS_OBJ_TRAFO_PAPER: return {Sym::square, ui::col::trafo, "paper trafo", "纸球变球器"};
        case BTS_OBJ_FAN: return {Sym::cross_ring, kMechanism, "fan", "风扇"};
        case BTS_OBJ_PROP_BALL: return {Sym::dot, kMechanism, "prop ball", "道具球"};
        case BTS_OBJ_MODULE: return {Sym::ring, kMechanism, "mechanism", "机关"};
        default: return {Sym::line, 0, "", ""};
    }
}
bool is_mechanism(uint32_t kind) {
    return kind == BTS_OBJ_FAN || kind == BTS_OBJ_PROP_BALL || kind == BTS_OBJ_MODULE;
}

// ---- The level, from the session's level data ----------------------------------------------------------------------

struct Tri {
    ImVec2 p[3];          // world (x, z)
    ImVec2 lo, hi;        // bounds, for culling
    ImU32 colour;
};
struct Object {
    ImVec2 pos;
    uint32_t kind;
    int32_t sector;
    std::string name;
    ImVec2 lo, hi;        // death zones: the box
};
struct Level {
    const bts_level* data = nullptr;
    int32_t number = 0;
    std::vector<Tri> tris;                   // floors, wood and rails, lowest first so higher surfaces cover lower ones
    std::vector<std::pair<ImVec2, ImVec2>> rail_lines;  // the rail tubes' long edges: rails stay visible zoomed out
    std::vector<Object> objects;
    ImVec2 lo, hi;                           // bounds of the triangles
};

void build_level(Level& L, const bts_level* data, int32_t number) {
    L = Level{};
    L.data = data;
    L.number = number;
    bts_level_info info{};
    if (bts_level_info_get(data, &info) != BTS_OK) return;
    struct Raw {
        Tri t;
        float y;
        uint32_t cls;
    };
    std::vector<Raw> raw;
    std::set<std::tuple<uint32_t, uint32_t, uint32_t>> edges;
    float ylo = INFINITY, yhi = -INFINITY;
    L.lo = ImVec2(INFINITY, INFINITY), L.hi = ImVec2(-INFINITY, -INFINITY);
    for (uint32_t m = 0; m < info.mesh_count; ++m) {
        bts_mesh_view mv{};
        if (bts_level_mesh_at(data, m, &mv) != BTS_OK) continue;
        uint32_t cls = mv.mesh.mesh_class;
        if (cls != BTS_MESH_FLOOR && cls != BTS_MESH_WOOD && cls != BTS_MESH_RAIL) continue;
        for (uint32_t t = 0; t < mv.mesh.triangle_count; ++t) {
            const uint32_t* idx = &mv.triangles[size_t(t) * 3];
            const float* v[3] = {&mv.vertices[size_t(idx[0]) * 3], &mv.vertices[size_t(idx[1]) * 3],
                                 &mv.vertices[size_t(idx[2]) * 3]};
            // Walls seen edge-on add nothing from above.
            float ax = v[1][0] - v[0][0], ay = v[1][1] - v[0][1], az = v[1][2] - v[0][2];
            float bx = v[2][0] - v[0][0], by = v[2][1] - v[0][1], bz = v[2][2] - v[0][2];
            float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
            float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (!(nl > 0) || std::abs(ny) < 0.2f * nl) continue;
            Raw r{};
            r.cls = cls;
            r.y = (v[0][1] + v[1][1] + v[2][1]) / 3;
            r.t.lo = ImVec2(INFINITY, INFINITY), r.t.hi = ImVec2(-INFINITY, -INFINITY);
            for (int k = 0; k < 3; ++k) {
                r.t.p[k] = ImVec2(v[k][0], v[k][2]);
                r.t.lo = ImMin(r.t.lo, r.t.p[k]), r.t.hi = ImMax(r.t.hi, r.t.p[k]);
            }
            L.lo = ImMin(L.lo, r.t.lo), L.hi = ImMax(L.hi, r.t.hi);
            ylo = std::min(ylo, r.y), yhi = std::max(yhi, r.y);
            raw.push_back(r);
            if (cls == BTS_MESH_RAIL) {
                int best = 0;
                float best_len = 0;
                for (int k = 0; k < 3; ++k) {
                    ImVec2 d = r.t.p[(k + 1) % 3] - r.t.p[k];
                    float len = d.x * d.x + d.y * d.y;
                    if (len > best_len) best = k, best_len = len;
                }
                uint32_t a = idx[best], b = idx[(best + 1) % 3];
                if (best_len > 0.25f && edges.insert({m, std::min(a, b), std::max(a, b)}).second)
                    L.rail_lines.push_back({r.t.p[best], r.t.p[(best + 1) % 3]});
            }
        }
    }
    std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.y < b.y; });
    L.tris.reserve(raw.size());
    for (Raw& r : raw) {
        float h = yhi > ylo ? (r.y - ylo) / (yhi - ylo) : 0.5f;
        r.t.colour = r.cls == BTS_MESH_RAIL ? ui::col::rgb(0xb8c0cc)
                     : r.cls == BTS_MESH_WOOD ? mix(0x3a2c20, 0xa07850, h)
                                              : mix(0x262b34, 0x7a8599, h);
        L.tris.push_back(r.t);
    }
    for (uint32_t i = 0; i < info.object_count; ++i) {
        bts_level_object o{};
        if (bts_level_object_at(data, i, &o) != BTS_OK) continue;
        if (o.kind == BTS_OBJ_OTHER || o.kind == BTS_OBJ_PLAYER_BALL) continue;
        const char* name = bts_level_name(data, o.name);
        L.objects.push_back({ImVec2(o.matrix[9], o.matrix[11]), o.kind, o.sector, name ? name : "",
                             ImVec2(o.bbox_min[0], o.bbox_min[2]), ImVec2(o.bbox_max[0], o.bbox_max[2])});
    }
}

// ---- Routes --------------------------------------------------------------------------------------------------------

struct Route {
    bts_record_id id = 0;
    std::string key;                 // what the arrays were built from; rebuilt when it changes
    double built_s = 0;
    int64_t frames = 0, valid = 0;   // [valid, frames) is stale
    std::vector<float> x, z;         // per frame; NaN = no ball
    std::vector<uint8_t> cut;        // 1: no segment from frame i - 1 to i (no ball, or the game moved the ball)
    std::vector<float> value;        // the colouring's value per frame; empty = solid colour
    float lo = 0, hi = 1;
    bool scaled = false;             // lo and hi came from values or a colour rule
    std::string palette;
};

// The 2nd to 98th percentile, so a single spike (a landing, a respawn) does not flatten the colours. False if there
// are no values.
bool auto_range(const std::vector<float>& v, float& lo, float& hi, bool symmetric) {
    std::vector<float> f;
    for (float x : v)
        if (std::isfinite(x)) f.push_back(x);
    lo = 0, hi = 1;
    if (f.empty()) return false;
    size_t a = f.size() * 2 / 100, b = f.size() - 1 - f.size() * 2 / 100;
    std::nth_element(f.begin(), f.begin() + a, f.end());
    lo = f[a];
    std::nth_element(f.begin(), f.begin() + b, f.end());
    hi = f[b];
    if (symmetric) hi = std::max(std::abs(lo), std::abs(hi)), lo = -hi;
    if (!(hi > lo)) hi = lo + 1;
    return true;
}

// Fills the route from the trace. channel "" = solid, "dt" = the comparison's Δt at the frames of `other`.
void build_route(App& app, Route& r, const bts_trace* t, const bts_trace_info& ti, const std::string& channel,
                 const bts_compare_curve* curve) {
    int64_t n = ti.frames;
    r.frames = n, r.valid = std::min(ti.valid_frames, n);
    const size_t frames = size_t(n);
    std::vector<double> x(frames), y(frames), z(frames), flags(frames), v;
    if (n > 0) {
        bts_trace_channel(t, "pos.x", 0, n, x.data());
        bts_trace_channel(t, "pos.y", 0, n, y.data());
        bts_trace_channel(t, "pos.z", 0, n, z.data());
        bts_trace_channel(t, "flags", 0, n, flags.data());
    }
    r.x.assign(size_t(n), kNaN), r.z.assign(size_t(n), kNaN), r.cut.assign(size_t(n), 1);
    for (int64_t i = 0; i < n; ++i) {
        if (std::isnan(x[i]) || std::isnan(z[i])) continue;
        r.x[i] = float(x[i]), r.z[i] = float(z[i]);
        if (i == 0 || std::isnan(x[i - 1]) || std::isnan(z[i - 1])) continue;
        // As the core's map: a step of more than a unit without physics is the game putting the ball somewhere.
        bool physics = std::isfinite(flags[i]) && (uint32_t(flags[i]) & BTS_TF_IVP);
        r.cut[i] = !physics && std::hypot(x[i] - x[i - 1], y[i] - y[i - 1], z[i] - z[i - 1]) > 1.0;
    }
    r.value.clear();
    r.palette.clear();
    r.scaled = false;
    if (channel.empty()) return;
    r.value.assign(size_t(n), kNaN);
    if (channel == "dt") {
        for (int64_t k = 0; curve && k < curve->count; ++k)
            if (curve->frame[k] >= 0 && curve->frame[k] < n)
                r.value[size_t(curve->frame[k])] = float(curve->dt_ms[k] / 1000);
        r.palette = "delta";
        r.scaled = auto_range(r.value, r.lo, r.hi, true);
        return;
    }
    if (channel == "psi_phase") {
        // n / k of the GUI's PSI phase (reading.hpp): 1 on a frame that holds a PSI, fractions between.
        std::vector<double> pn(static_cast<size_t>(n)), pk(pn.size());
        if (n > 0) psi_phase(t, 0, n, pn.data(), pk.data());
        for (int64_t i = 0; i < n; ++i) r.value[i] = float(pn[i] / pk[i]);
        r.palette = "viridis";
        r.lo = 0, r.hi = 1, r.scaled = true;
        return;
    }
    if (n > 0) {
        v.resize(size_t(n));
        bts_trace_channel(t, channel.c_str(), 0, n, v.data());
        for (int64_t i = 0; i < n; ++i)
            r.value[i] = channel == "keys" ? (std::isnan(v[i]) ? kNaN : float(key_state(uint32_t(v[i]))))
                                           : float(ui::in_time_unit(channel, v[i]));  // speeds per the time unit
    }
    if (categories(channel)) return;
    // The project's colour rule for the channel, if any (design 12.2); its range is kept per physics second.
    const bts_colour_rule* rules = nullptr;
    int32_t count = 0;
    bts_colour_rule_list(app.project, &rules, &count);
    bool ranged = false;
    for (int32_t i = 0; i < count; ++i)
        if (rules[i].channel && channel == rules[i].channel) {
            r.palette = rules[i].palette ? rules[i].palette : "";
            if (rules[i].range_max > rules[i].range_min)
                r.lo = float(ui::in_time_unit(channel, rules[i].range_min)),
                r.hi = float(ui::in_time_unit(channel, rules[i].range_max)), ranged = true;
        }
    r.scaled = ranged || auto_range(r.value, r.lo, r.hi, channel.rfind("velocity.", 0) == 0 || channel.rfind("accel.", 0) == 0);
}

std::string rules_key(App& app, const std::string& channel) {
    const bts_colour_rule* rules = nullptr;
    int32_t count = 0;
    bts_colour_rule_list(app.project, &rules, &count);
    char buf[160] = "";
    for (int32_t i = 0; i < count; ++i)
        if (rules[i].channel && channel == rules[i].channel)
            std::snprintf(buf, sizeof buf, "%s:%g:%g", rules[i].palette ? rules[i].palette : "", rules[i].range_min,
                          rules[i].range_max);
    return buf;
}

ImU32 route_colour(const Route& r, const std::vector<Category>* cats, size_t i, ImU32 solid, int alpha) {
    if (r.value.empty()) return (solid & ~IM_COL32_A_MASK) | (ImU32(alpha) << IM_COL32_A_SHIFT);
    float v = r.value[i];
    if (std::isnan(v)) return ui::col::rgb(kNoValue, alpha);
    if (cats) {
        for (const Category& c : *cats)
            if (int(v) == c.value) return ui::col::rgb(c.colour, alpha);
        return ui::col::rgb(kNoValue, alpha);
    }
    return palette(r.palette, (v - r.lo) / (r.hi - r.lo), alpha);
}

// ---- The window's state --------------------------------------------------------------------------------------------

struct View {
    ImVec2 origin;       // screen position of the centre
    double cx = 0, cz = 0, s = 2;  // world centre, pixels per unit
    ImVec2 screen(float x, float z) const {
        return ImVec2(float(origin.x + (x - cx) * s), float(origin.y - (z - cz) * s));
    }
    ImVec2 screen(ImVec2 w) const { return screen(w.x, w.y); }
    void world(ImVec2 p, double& x, double& z) const { x = cx + (p.x - origin.x) / s, z = cz - (p.y - origin.y) / s; }
};

struct Layers {
    bool floors = true, objects = true, mechanisms = true, death_zones = true, marks = true, camera = true;
};

struct Menu {
    double x = 0, z = 0;
    int64_t frame = -1;
    int32_t mark = 0, marker = 0;
    std::string mark_name, marker_name;
    char name[64] = "";
};

struct State {
    Level level;
    std::vector<Route> routes;
    int colouring = 1;                  // index into kColourings (speed)
    std::set<bts_record_id> shown;      // records shown besides the current one
    Layers layers;
    View view;
    bool follow = false;
    bool moved = false;                 // panned or zoomed since the last fit; until then the view keeps fitting
    ImVec4 fitted;                      // the bounds and canvas size of the last fit
    bool pressed = false, panned = false;
    int button = 0;
    Menu menu;
};
// One state per window that draws this (the Edit workspace's and the Compare workspace's); S() is the one being drawn.
State g_edit_state, g_compare_state;
State* g_state = &g_edit_state;
State& S() { return *g_state; }
// Drawing the Compare workspace's map: the records of the shared axis, solid colours, every ball at its frame.
const App::CompareAxis* g_axis = nullptr;

// ---- Drawing -------------------------------------------------------------------------------------------------------

void draw_level(ImDrawList* dl, const View& v, ImVec2 wlo, ImVec2 whi) {
    const Level& L = S().level;
    auto visible = [&](ImVec2 lo, ImVec2 hi) {
        return hi.x >= wlo.x && lo.x <= whi.x && hi.y >= wlo.y && lo.y <= whi.y;
    };
    if (S().layers.death_zones)
        for (const Object& o : L.objects) {
            if (o.kind != BTS_OBJ_DEATH_ZONE || !visible(o.lo, o.hi)) continue;
            ImVec2 a = v.screen(o.lo.x, o.hi.y), b = v.screen(o.hi.x, o.lo.y);
            dl->AddRectFilled(a, b, ui::col::rgb(ui::col::error, 10));
            dl->AddRect(a, b, ui::col::rgb(ui::col::error, 55));
        }
    if (S().layers.floors) {
        // No anti-aliasing: neighbouring triangles meet without seams.
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        for (const Tri& t : L.tris) {
            if (!visible(t.lo, t.hi)) continue;
            dl->PrimReserve(3, 3);
            for (int k = 0; k < 3; ++k) dl->PrimVtx(v.screen(t.p[k]), uv, t.colour);
        }
        // Zoomed in, the tubes' own triangles are wide enough to show the rails.
        ImU32 rail = ui::col::rgb(0xb8c0cc, 200);
        if (v.s < 5)
            for (const auto& [a, b] : L.rail_lines)
                if (visible(ImMin(a, b), ImMax(a, b))) dl->AddLine(v.screen(a), v.screen(b), rail, 1.2f);
    }
    if (S().layers.objects) {
        float r = ImGui::GetFontSize() * 0.3f;
        for (const Object& o : L.objects) {
            if (o.kind == BTS_OBJ_DEATH_ZONE || (is_mechanism(o.kind) && !S().layers.mechanisms)) continue;
            ObjectLook look = object_look(o.kind);
            if (look.sym == Sym::line || !visible(o.pos, o.pos)) continue;
            float size = o.kind == BTS_OBJ_PROP_BALL ? r * 0.6f : r;
            symbol(dl, look.sym, v.screen(o.pos), size, ui::col::rgb(look.colour));
        }
    }
}

// The route as one polyline per run, merged to about 2 px steps. Stale frames are dashed and dimmed (design 8.3).
void draw_route(ImDrawList* dl, const View& v, const Route& r, ImRect clip, ImU32 solid, float width, bool dashed) {
    const std::vector<Category>* cats = categories(kColourings[S().colouring].channel);
    ImVec2 prev;
    bool have = false;
    float dash = 0;
    size_t n = r.x.size();
    for (size_t i = 0; i < n; ++i) {
        if (std::isnan(r.x[i])) {
            have = false;
            continue;
        }
        ImVec2 q = v.screen(r.x[i], r.z[i]);
        if (!have || r.cut[i]) {
            prev = q, have = true;
            continue;
        }
        ImVec2 d = q - prev;
        float len2 = d.x * d.x + d.y * d.y;
        bool last = i + 1 == n || r.cut[i + 1] || int64_t(i + 1) == r.valid;
        if (len2 < 4.0f && !last) continue;
        bool stale = int64_t(i) >= r.valid;
        bool out = (prev.x < clip.Min.x && q.x < clip.Min.x) || (prev.x > clip.Max.x && q.x > clip.Max.x) ||
                   (prev.y < clip.Min.y && q.y < clip.Min.y) || (prev.y > clip.Max.y && q.y > clip.Max.y);
        float len = std::sqrt(len2);
        bool gap = false;
        if (stale || dashed) {
            gap = std::fmod(dash, 10.0f) >= 6.0f;
            dash += len;
        }
        if (!out && !gap) dl->AddLine(prev, q, route_colour(r, cats, i, solid, stale ? 130 : 255), width);
        prev = q;
    }
}

// The frame of the route point nearest to p within `radius` pixels, or -1.
int64_t nearest_frame(const View& v, const Route& r, ImVec2 p, float radius, float* dist2 = nullptr) {
    int64_t best = -1;
    float best_d = radius * radius;
    for (size_t i = 0; i < r.x.size(); ++i) {
        if (std::isnan(r.x[i])) continue;
        ImVec2 d = v.screen(r.x[i], r.z[i]) - p;
        float dd = d.x * d.x + d.y * d.y;
        if (dd < best_d) best_d = dd, best = int64_t(i);
    }
    if (dist2) *dist2 = best_d;
    return best;
}

std::string number(float x, float span) {
    char b[32];
    std::snprintf(b, sizeof b, span >= 20 ? "%.0f" : span >= 2 ? "%.1f" : "%.2f", x);
    return b;
}

// The legend along the bottom of the map, as in the Main mockup: the colour scale, the symbols, and the stale note.
using Named = std::vector<std::pair<std::string, ImU32>>;  // record names and their route colours

// Returns the height it takes at the bottom of the area (0: none). measure: only that, for the largest legend this
// colouring and these layers can have (the stale note in, the scale's numbers at their widest), so that the fit that
// keeps the level clear of it does not change while a run streams in.
float legend(ImDrawList* dl, ImRect area, const Route* coloured, const Named& solids, bool stale, bool measure = false) {
    // (measured with the stale note when that legend is not too large to draw, else without it)
    if (measure && !stale) {
        const float with = legend(dl, area, coloured, solids, true, true);
        if (with > 0) return with;
    }
    struct Item {
        Sym sym;
        ImU32 col;
        std::string text;
        bool scale = false;
        float w = 0;
    };
    std::vector<Item> items;
    const Colouring& c = kColourings[S().colouring];
    float fs = ImGui::GetFontSize(), bar = fs * 6;
    if (coloured && !coloured->value.empty()) {
        if (const auto* cats = categories(c.channel)) {
            for (const Category& k : *cats)
                items.push_back({Sym::line, ui::col::rgb(k.colour), category_name(c.channel, k.value)});
        } else if (coloured->scaled) {
            items.push_back({Sym::line, 0, "", true});
        } else {
            items.push_back({Sym::line, ui::col::rgb(kNoValue), tr("no values yet", "暂无数值")});
        }
    }
    for (const auto& [name, col] : solids) items.push_back({Sym::line, col, name});
    if (S().layers.objects) {
        items.push_back({Sym::dot, ui::col::rgb(ui::col::score_ball), tr("score ball", "分数球")});
        items.push_back({Sym::dot, ui::col::rgb(ui::col::extra_life), tr("extra life", "生命球")});
        items.push_back({Sym::triangle, ui::col::rgb(ui::col::checkpoint), tr("checkpoint", "盘点")});
        items.push_back({Sym::square, ui::col::rgb(ui::col::trafo), tr("trafo", "变球器")});
        if (S().layers.mechanisms) items.push_back({Sym::ring, ui::col::rgb(kMechanism), tr("mechanism", "机关")});
    }
    if (S().layers.marks) {
        items.push_back({Sym::diamond, ui::col::rgb(ui::col::blue), tr("marker", "标记")});
        items.push_back({Sym::diamond_hollow, ui::col::rgb(kMark), tr("map mark", "地图标注")});
    }
    if (stale)
        items.push_back({Sym::dashed, ui::col::rgb(ui::col::dim),
                         tr("dashed = stale, re-simulating", "虚线 = 过期，正在重新模拟")});

    // Lay out in rows from the bottom left, then draw over a translucent box.
    std::string lo_text, hi_text;
    if (coloured && coloured->scaled && !categories(c.channel)) {
        float span = coloured->hi - coloured->lo;
        if (std::strcmp(c.channel, "dt") == 0) {
            lo_text = std::string(tr("ahead ", "领先 ")) + number(coloured->lo, span) + " s";
            hi_text = "+" + number(coloured->hi, span) + tr(" s behind", " s 落后");
        } else {
            lo_text = number(coloured->lo, span);
            hi_text = number(coloured->hi, span) + (c.unit[0] ? std::string(" ") + c.unit : "");
        }
        if (measure) {
            if (std::strcmp(c.channel, "dt") == 0) {
                lo_text = std::string(tr("ahead ", "领先 ")) + "-000.00 s";
                hi_text = std::string("+000.00") + tr(" s behind", " s 落后");
            } else {
                lo_text = "-0000.0";
                hi_text = "-0000.0" + (c.unit[0] ? std::string(" ") + c.unit : "");
            }
        }
    }
    float gap = fs * 0.8f, sym_w = fs * 1.1f, pad = fs * 0.35f;
    const float lo_w = ImGui::CalcTextSize(lo_text.c_str()).x, hi_w = ImGui::CalcTextSize(hi_text.c_str()).x;
    for (Item& it : items)
        it.w = it.scale ? lo_w + bar + hi_w + pad * 2 : sym_w + ImGui::CalcTextSize(it.text.c_str()).x;
    float max_w = area.GetWidth() - fs * 1.2f, line_h = fs * 1.35f;
    std::vector<int> row_of(items.size());
    int rows = items.empty() ? 0 : 1;
    float x = 0, widest = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        if (x > 0 && x + items[i].w > max_w) ++rows, x = 0;
        row_of[i] = rows - 1;
        x += items[i].w + gap;
        widest = std::max(widest, x - gap);
    }
    // No legend where it would bury the map (a small panel at a large interface scale).
    if (!rows || float(rows) * line_h + pad * 2 > area.GetHeight() * 0.4f) return 0;
    if (measure) return float(rows) * line_h + pad * 2 + fs * 0.6f;
    ImVec2 box_min(area.Min.x + fs * 0.6f, area.Max.y - fs * 0.6f - float(rows) * line_h - pad * 2);
    ImVec2 box_max(box_min.x + widest + pad * 2, area.Max.y - fs * 0.6f);
    dl->AddRectFilled(box_min, box_max, ui::col::rgb(kBackground, 204), 4.0f);
    x = 0;
    int row = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        if (row_of[i] != row) row = row_of[i], x = 0;
        ImVec2 at(box_min.x + pad + x, box_min.y + pad + float(row) * line_h + (line_h - fs) * 0.5f);
        const Item& it = items[i];
        ImU32 text = ui::col::rgb(ui::col::soft);
        if (it.scale) {
            dl->AddText(at, text, lo_text.c_str());
            float bx = at.x + lo_w + pad, by = at.y + fs * 0.5f, h = fs * 0.22f;
            const int steps = 24;
            for (int k = 0; k < steps; ++k) {
                float u0 = float(k) / steps, u1 = float(k + 1) / steps;
                ImU32 c0 = palette(coloured->palette, u0), c1 = palette(coloured->palette, u1);
                ImVec2 a(bx + bar * u0, by - h), b(bx + bar * u1, by + h);
                dl->AddRectFilledMultiColor(a, b, c0, c1, c1, c0);
            }
            dl->AddText(ImVec2(bx + bar + pad, at.y), text, hi_text.c_str());
        } else {
            symbol(dl, it.sym, ImVec2(at.x + sym_w * 0.4f, at.y + fs * 0.5f), fs * 0.28f, it.col);
            dl->AddText(ImVec2(at.x + sym_w, at.y), it.sym == Sym::line ? it.col : text, it.text.c_str());
        }
        x += it.w + gap;
    }
    return box_max.y - box_min.y + fs * 0.6f;
}

void centred_note(ImDrawList* dl, ImRect area, const std::string& text) {
    float wrap = std::min(area.GetWidth() - 20.0f, ImGui::GetFontSize() * 28);
    ImVec2 s = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
    ImVec2 at(area.Min.x + (area.GetWidth() - s.x) * 0.5f, area.Min.y + (area.GetHeight() - s.y) * 0.5f);
    dl->AddText(nullptr, 0.0f, at, ui::col::rgb(ui::col::dim), text.c_str(), nullptr, wrap);
}

// ---- Header --------------------------------------------------------------------------------------------------------

void header(App& app, const bts_record_info& cur, bool have_pair) {
    char sub[96];
    if (cur.id && cur.level > 0)
        std::snprintf(sub, sizeof sub, tr("Level %d · top-down, x right, z up", "第 %d 关 · 俯视，x 向右，z 向上"), cur.level);
    else
        std::snprintf(sub, sizeof sub, "%s", tr("top-down, x right, z up", "俯视，x 向右，z 向上"));

    // Right-aligned controls: colouring, routes, layers, follow, fit. The subtitle goes first when there is room.
    const ImGuiStyle& st = ImGui::GetStyle();
    float fs = ImGui::GetFontSize(), combo_w = fs * 9.0f;
    const char* colour_label = tr("Colour", "着色");
    const char* routes_label = tr("Routes", "路线");
    const char* layers_label = tr("Layers", "图层");
    const char* follow_label = tr("Follow", "跟随");
    const char* fit_label = tr("Fit", "全图");
    auto button_w = [&](const char* s) { return ImGui::CalcTextSize(s).x + st.FramePadding.x * 2; };
    float w = ImGui::CalcTextSize(colour_label).x + st.ItemInnerSpacing.x + combo_w + button_w(routes_label) +
              button_w(layers_label) + ImGui::GetFrameHeight() + st.ItemInnerSpacing.x +
              ImGui::CalcTextSize(follow_label).x + button_w(fit_label) + st.ItemSpacing.x * 4;
    if (g_axis)  // the routes are the axis' records, each in its colour
        w = button_w(layers_label) + ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize(follow_label).x +
            button_w(fit_label) + st.ItemSpacing.x * 2;
    float avail = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    if (avail >= ImGui::CalcTextSize(sub).x + st.ItemSpacing.x + w) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", sub);
        ImGui::SameLine();
    }
    // In a panel too narrow for one row (a large interface scale) the buttons go on a second row and the combo takes
    // what the first one has.
    // The combo gives way first: one row as long as it keeps 5 em.
    const float spare = combo_w - fs * 5.0f;
    const bool one_row = avail >= w - spare;
    if (one_row && avail < w) combo_w -= w - avail;
    if (one_row) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - w));

    if (!g_axis) {
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", colour_label);
    ImGui::SameLine(0, st.ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(one_row ? combo_w : std::clamp(ImGui::GetContentRegionAvail().x, fs * 4.0f, combo_w));
    const Colouring& now = kColourings[S().colouring];
    if (ImGui::BeginCombo("##map_colour", tr(now.en, now.zh))) {
        for (int i = 0; i < int(std::size(kColourings)); ++i) {
            const Colouring& c = kColourings[i];
            bool dt = std::strcmp(c.channel, "dt") == 0;
            ImGuiSelectableFlags flags = dt && !have_pair ? ImGuiSelectableFlags_Disabled : 0;
            if (ImGui::Selectable(tr(c.en, c.zh), S().colouring == i, flags)) S().colouring = i;
            if (dt && !have_pair)
                ui::tip(tr("Choose a reference and a compared record first (the Records list's menu, or Compared "
                           "records… in the Compare workspace).",
                           "请先选择参考记录和对比记录（“记录”列表的右键菜单，或“对比”工作区的“对比记录…”）。"));
        }
        ImGui::EndCombo();
    }
    }  // !g_axis

    // The next control: on this row when the whole header fits, else on this row only while it fits the panel.
    auto next = [&](float width) {
        ImGui::SameLine();
        if (!one_row && width > ImGui::GetContentRegionAvail().x) ImGui::NewLine();
    };
    if (!g_axis) {
    if (one_row) ImGui::SameLine();
    if (ImGui::Button(routes_label)) ImGui::OpenPopup("##map_routes");
    ui::tip(tr("Records whose routes the map shows (the current record always)", "地图显示哪些记录的路线（当前记录总是显示）"));
    if (ImGui::BeginPopup("##map_routes")) {
        int listed = 0;
        for (int32_t i = 0; i < bts_project_record_count(app.project); ++i) {
            bts_record_info r = app.info(bts_project_record_at(app.project, i));
            if (!r.id || r.level != cur.level) continue;
            ++listed;
            ImGui::PushID(r.id);
            ImVec4 col = ui::col::vec(r.colour);
            ImGui::ColorButton("##c", col, ImGuiColorEditFlags_NoTooltip, ImVec2(fs * 0.8f, fs * 0.8f));
            ImGui::SameLine();
            bool on = r.id == app.record || S().shown.count(r.id);
            ImGui::BeginDisabled(r.id == app.record);
            if (ImGui::Checkbox(r.name, &on)) {
                if (on) {
                    S().shown.insert(r.id);
                    bts_trace* t = app.trace(r.id);
                    if (!t || bts_trace_frames_ready(t) == 0) app.simulate(r.id);
                } else {
                    S().shown.erase(r.id);
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        if (!listed) ImGui::TextDisabled("%s", tr("No records of this level", "没有这一关的记录"));
        ImGui::EndPopup();
    }
    }  // !g_axis

    if (g_axis) {
        if (one_row) ImGui::SameLine();
    } else {
        next(button_w(layers_label));
    }
    if (ImGui::Button(layers_label)) ImGui::OpenPopup("##map_layers");
    if (ImGui::BeginPopup("##map_layers")) {
        ImGui::Checkbox(tr("Floors and rails", "地面和钢轨"), &S().layers.floors);
        ImGui::Checkbox(tr("Objects", "物体"), &S().layers.objects);
        ImGui::Checkbox(tr("Mechanisms", "机关"), &S().layers.mechanisms);
        ImGui::Checkbox(tr("Death zones", "死亡区"), &S().layers.death_zones);
        ImGui::Checkbox(tr("Markers and map marks", "标记和地图标注"), &S().layers.marks);
        ImGui::Checkbox(tr("Camera direction", "视角方向"), &S().layers.camera);
        ImGui::EndPopup();
    }
    next(ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize(follow_label).x);
    ImGui::Checkbox(follow_label, &S().follow);
    ui::tip(tr("Keep the ball in the middle", "让球保持在中间"));
    next(button_w(fit_label));
    if (ImGui::Button(fit_label)) S().moved = false, S().follow = false;
    ui::tip(tr("Show the whole level", "显示整关"));
}

// ---- Context menu: markers and map marks ---------------------------------------------------------------------------

void context_menu(App& app, const bts_record_info& cur) {
    if (!ImGui::BeginPopup("##map_menu")) return;
    Menu& m = S().menu;
    ui::push_mono();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "x %.2f   z %.2f", m.x, m.z);
    ui::pop_font();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    ImGui::InputTextWithHint("##map_mark_name", tr("name (optional)", "名称（可选）"), m.name, sizeof m.name);
    std::string name = m.name;
    if (ImGui::MenuItem(tr("Add map mark here", "在此添加地图标注"))) {
        double y = 0;
        if (S().level.data) bts_level_floor_y(S().level.data, m.x, 1e6, m.z, &y);
        float pos[3] = {float(m.x), float(y), float(m.z)};
        app.edited(bts_map_mark_add(app.project, cur.level, pos, name.empty() ? tr("mark", "标注") : name.c_str(),
                                    "keypoint", nullptr),
                   "add map mark");
    }
    if (m.frame >= 0) {
        std::string label = std::string(tr("Add marker at frame ", "在此帧添加标记：")) + ui::frames(m.frame);
        if (ImGui::MenuItem(label.c_str())) {
            std::string marker = name.empty() ? std::string(tr("frame ", "帧 ")) + std::to_string(m.frame) : name;
            app.edited(bts_marker_add(app.project, app.record, m.frame, marker.c_str(), ui::col::blue, nullptr),
                       "add marker");
        }
    }
    if (m.mark || m.marker) ImGui::Separator();
    if (m.mark && ImGui::MenuItem((std::string(tr("Remove map mark ", "删除地图标注 ")) + "\"" + m.mark_name + "\"").c_str()))
        app.edited(bts_map_mark_remove(app.project, m.mark), "remove map mark");
    if (m.marker && ImGui::MenuItem((std::string(tr("Remove marker ", "删除标记 ")) + "\"" + m.marker_name + "\"").c_str()))
        app.edited(bts_marker_remove(app.project, m.marker), "remove marker");
    ImGui::EndPopup();
}

void fit_view(View& v, ImVec2 lo, ImVec2 hi, ImVec2 size) {
    ImVec2 span(std::max(hi.x - lo.x, 1.0f), std::max(hi.y - lo.y, 1.0f));
    v.s = std::min(size.x / span.x, size.y / span.y) * 0.92;
    v.cx = (lo.x + hi.x) * 0.5, v.cz = (lo.y + hi.y) * 0.5;
}

}  // namespace

static void draw_map(App& app) {
    // In the Compare workspace the map is the current record's level when it is on the axis, else the reference's.
    bts_record_info cur = app.current();
    if (g_axis && !g_axis->records.empty() && g_axis->index_of(app.record) < 0) cur = app.info(g_axis->records[0].record);
    uint64_t cmp_serial = 0;
    const bts_comparison* cmp = app.comparison(app.compare_other, &cmp_serial);
    bts_compare_curve curve{};
    // Δt needs the Compare pair on this level; its comparison is null until both records have frames. Without a
    // pair the route takes its record colour, and the choice stays for when there is one.
    bts_record_info ref = app.info(app.compare_reference), other = app.info(app.compare_other);
    bool pair = ref.id && other.id && ref.id != other.id && ref.level == cur.level && other.level == cur.level;
    if (cmp && (!pair || bts_comparison_curve(cmp, &curve) != BTS_OK)) cmp = nullptr;
    header(app, cur, pair);
    std::string channel = kColourings[S().colouring].channel;
    if ((channel == "dt" && !pair) || g_axis) channel.clear();
    const bool dt = channel == "dt";

    // The level's static layer, rebuilt when the session's level data changes.
    const bts_level* data = cur.level > 0 ? app.level_data(cur.id) : nullptr;
    if (data != S().level.data || cur.level != S().level.number) {
        if (cur.level != S().level.number) S().moved = false;  // a new level is shown whole
        if (data) build_level(S().level, data, cur.level);
        else S().level = Level{};
        S().level.number = cur.level;
    }

    // The routes to draw: the shown records of this level, the Compare pair in Δt mode, and the current record last.
    // In the Compare workspace: the axis' records of this level (their headless traces), the current one last.
    std::vector<bts_record_id> ids;
    if (g_axis) {
        for (const TraceRef& t : g_axis->records)
            if (!t.game && t.record != app.record && app.info(t.record).level == cur.level &&
                std::find(ids.begin(), ids.end(), t.record) == ids.end())
                ids.push_back(t.record);
        if (g_axis->index_of(app.record) >= 0) ids.push_back(app.record);
    } else {
    for (auto it = S().shown.begin(); it != S().shown.end();) {
        bts_record_info r = app.info(*it);
        if (!r.id) it = S().shown.erase(it);
        else {
            if (r.level == cur.level && r.id != app.record) ids.push_back(r.id);
            ++it;
        }
    }
    if (dt)
        for (bts_record_id id : {app.compare_reference, app.compare_other})
            if (id != app.record && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    if (cur.id) ids.push_back(app.record);
    }
    std::vector<Route> routes;
    double now = ImGui::GetTime();
    for (bts_record_id id : ids) {
        auto old = std::find_if(S().routes.begin(), S().routes.end(), [&](const Route& r) { return r.id == id; });
        Route r = old != S().routes.end() ? std::move(*old) : Route{};
        r.id = id;
        bts_trace* t = app.trace(id);
        bts_trace_info ti{};
        if (!t || bts_trace_info_get(t, &ti) != BTS_OK) {
            routes.emplace_back().id = id;
            continue;
        }
        // Which colouring this route gets: the current record (or the compared one in Δt mode) the chosen one.
        std::string ch = dt ? (id == app.compare_other ? "dt" : "") : (id == app.record ? channel : "");
        char key[256];
        std::snprintf(key, sizeof key, "%llu:%lld:%lld:%d:%s:%s:%d", (unsigned long long)ti.version, (long long)ti.frames,
                      (long long)ti.valid_frames, ti.state, ch.c_str(), rules_key(app, ch).c_str(), int(ui::game_seconds()));
        std::string k = key;
        if (ch == "dt") k += ":" + std::to_string(cmp ? cmp_serial : 0);
        // While the trace runs, rebuild at most four times a second; once more when it ends (the key changes).
        bool throttled = ti.state == BTS_TRACE_RUNNING && !r.x.empty() && now - r.built_s < 0.25;
        if (k != r.key && !throttled) {
            build_route(app, r, t, ti, ch, ch == "dt" ? &curve : nullptr);
            r.key = k;
            r.built_s = now;
        }
        routes.push_back(std::move(r));
    }
    S().routes = std::move(routes);
    const Route* current = cur.id && !S().routes.empty() ? &S().routes.back() : nullptr;
    if (g_axis && !S().routes.empty() && S().routes.back().id != cur.id) current = nullptr;

    // Canvas.
    ImVec2 p0 = ImGui::GetCursorScreenPos(), size = ImGui::GetContentRegionAvail();
    size.x = std::max(size.x, 50.0f), size.y = std::max(size.y, 50.0f);
    ImRect area(p0, p0 + size);
    ImGui::InvisibleButton("##map_canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                                     ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(area.Min, area.Max, ui::col::rgb(kBackground));
    View& v = S().view;
    v.origin = area.GetCenter();

    // What the view fits: the walkable level, else the current route.
    ImVec2 lo(INFINITY, INFINITY), hi(-INFINITY, -INFINITY);
    if (!S().level.tris.empty()) {
        lo = S().level.lo, hi = S().level.hi;
    } else if (current) {
        for (size_t i = 0; i < current->x.size(); ++i) {
            ImVec2 p(current->x[i], current->z[i]);
            if (!std::isnan(p.x)) lo = ImMin(lo, p), hi = ImMax(hi, p);
        }
    }
    // The view fits them, and follows them as they change (the level data arrives, the route grows, the window
    // resizes), until the user pans or zooms; a new level or the Fit button fits again.
    const bool have_bounds = lo.x <= hi.x;
    // The legend's names (as drawn below: the axis' records in the Compare workspace, else the routes in one colour).
    const Route* coloured = nullptr;
    Named names;
    for (const Route& r : S().routes)
        if (!r.value.empty()) coloured = &r;
        else if (!g_axis && r.id && !r.x.empty()) names.push_back({app.info(r.id).name, 0});
    if (g_axis)
        for (size_t k = 0; k < g_axis->records.size(); ++k)
            if (!g_axis->records[k].game) names.push_back({app.trace_name(g_axis->records[k]), 0});
    // The fit keeps the level clear of the legend along the bottom: it fits the rest of the canvas.
    const float legend_h = have_bounds ? legend(dl, area, coloured, names, false, true) : 0.0f;
    ImVec4 fit(hi.x - lo.x, hi.y - lo.y, size.x, size.y - legend_h);
    bool same = fit.x == S().fitted.x && fit.y == S().fitted.y && fit.z == S().fitted.z && fit.w == S().fitted.w;
    if (have_bounds && !S().moved && !same) {
        fit_view(v, lo, hi, ImVec2(size.x, size.y - legend_h));
        v.cz -= legend_h * 0.5 / v.s;  // the level's middle half the legend's height above the canvas' middle
        S().fitted = fit;
    }

    // The ball at the playhead.
    bts_trace* t = cur.id ? app.trace(app.record) : nullptr;
    bts_trace_info ti{};
    bts_trace_record rec{};
    bool ball = t && bts_trace_info_get(t, &ti) == BTS_OK && app.frame < ti.frames &&
                bts_trace_frame(t, app.frame, &rec) == BTS_OK && (rec.flags & BTS_TF_BALL);
    if (ball && S().follow) v.cx = rec.ball_matrix[9], v.cz = rec.ball_matrix[11];

    // Mouse: pan with a drag, zoom with the wheel, hover a frame, click to seek, right click for the menu.
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsItemActivated()) {
        S().pressed = true, S().panned = false;
        S().button = ImGui::IsMouseClicked(ImGuiMouseButton_Right)    ? ImGuiMouseButton_Right
                   : ImGui::IsMouseClicked(ImGuiMouseButton_Middle) ? ImGuiMouseButton_Middle
                                                                    : ImGuiMouseButton_Left;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(S().button, io.MouseDragThreshold)) S().panned = true;
    if (ImGui::IsItemActive() && S().panned) {
        v.cx -= io.MouseDelta.x / v.s, v.cz += io.MouseDelta.y / v.s;
        S().follow = false, S().moved = true;
    }
    if (hovered && io.MouseWheel != 0 && have_bounds) {
        double wx, wz;
        v.world(io.MousePos, wx, wz);
        double whole = std::min(size.x / std::max(hi.x - lo.x, 1.0f), size.y / std::max(hi.y - lo.y, 1.0f));
        v.s = std::clamp(v.s * std::pow(1.2, double(io.MouseWheel)), whole * 0.25, 400.0);
        if (!S().follow) v.cx = wx - (io.MousePos.x - v.origin.x) / v.s, v.cz = wz + (io.MousePos.y - v.origin.y) / v.s;
        S().moved = true;
    }
    float fs = ImGui::GetFontSize(), pick = fs * 1.2f;
    // The hovered frame: of the current record's route; in the Compare workspace of the nearest route of any record.
    const Route* near_route = current;
    int64_t near = hovered && current ? nearest_frame(v, *current, io.MousePos, pick) : -1;
    if (g_axis && hovered) {
        float best = INFINITY;
        near = -1, near_route = nullptr;
        for (const Route& r : S().routes) {
            float d = 0;
            const int64_t f = nearest_frame(v, r, io.MousePos, pick, &d);
            if (f >= 0 && d < best) best = d, near = f, near_route = &r;
        }
    }
    if (near >= 0 && near_route == current) app.hover(near);
    const bts_record_id near_id = near >= 0 && near_route ? near_route->id : 0;
    const bts_marker* markers = nullptr;
    int32_t marker_count = 0;
    if (cur.id) bts_marker_list(app.project, app.record, &markers, &marker_count);
    const bts_map_mark* marks = nullptr;
    int32_t mark_count = 0;
    if (cur.level > 0) bts_map_mark_list(app.project, cur.level, &marks, &mark_count);
    auto marker_pos = [&](const bts_marker& mk, ImVec2& out) {
        if (!current || mk.frame < 0 || mk.frame >= int64_t(current->x.size()) || std::isnan(current->x[mk.frame]))
            return false;
        out = v.screen(current->x[mk.frame], current->z[mk.frame]);
        return true;
    };
    if (ImGui::IsItemDeactivated() && S().pressed) {
        S().pressed = false;
        if (!S().panned && S().button == ImGuiMouseButton_Left && near >= 0) {
            if (near_id != app.record) app.select_record(near_id);  // another record's route (Compare)
            app.seek(near);
        }
        if (!S().panned && S().button == ImGuiMouseButton_Right) {
            Menu& m = S().menu;
            m = Menu{};
            v.world(io.MousePos, m.x, m.z);
            m.frame = near;
            for (int32_t i = 0; i < mark_count; ++i) {
                ImVec2 d = v.screen(marks[i].pos[0], marks[i].pos[2]) - io.MousePos;
                if (d.x * d.x + d.y * d.y < pick * pick) m.mark = marks[i].id, m.mark_name = marks[i].name;
            }
            for (int32_t i = 0; i < marker_count; ++i) {
                ImVec2 sp;
                if (!marker_pos(markers[i], sp)) continue;
                ImVec2 d = sp - io.MousePos;
                if (d.x * d.x + d.y * d.y < pick * pick) m.marker = markers[i].id, m.marker_name = markers[i].name;
            }
            ImGui::OpenPopup("##map_menu");
        }
    }
    context_menu(app, cur);

    // Draw: the level, the routes, the marks, the hovered frame, the ball and its camera.
    dl->PushClipRect(area.Min, area.Max, true);
    double wx0, wz0, wx1, wz1;
    v.world(area.Min, wx0, wz1);
    v.world(area.Max, wx1, wz0);
    draw_level(dl, v, ImVec2(float(wx0), float(wz0)), ImVec2(float(wx1), float(wz1)));

    // Route colours: the record's own, unless a route drawn later has it already (new records share one colour);
    // then the next free one of a few. The current record is drawn last and keeps its own.
    static const uint32_t kSpare[] = {0x4aa8ff, 0x5ec962, 0xb083ff, 0xff9a3c, 0x7cc0ff, 0xe05050};
    std::vector<uint32_t> colours(S().routes.size());
    for (size_t k = S().routes.size(); k-- > 0;) {
        auto taken = [&](uint32_t c) { return std::find(colours.begin() + k + 1, colours.end(), c) != colours.end(); };
        uint32_t c = app.info(S().routes[k].id).colour;
        for (uint32_t spare : kSpare) {
            if (c && !taken(c)) break;
            c = spare;
        }
        colours[k] = c;
    }
    Named solids;
    bool stale = false;
    for (size_t k = 0; k < S().routes.size(); ++k) {
        const Route& r = S().routes[k];
        bts_record_info ri = app.info(r.id);
        bool is_current = r.id == app.record, reference = dt && r.id == app.compare_reference;
        ImU32 col = ui::col::rgb(reference ? kReference : colours[k]);
        if (g_axis) col = ui::col::rgb(compare_colour(size_t(std::max(g_axis->index_of(r.id), 0))));
        float width = (is_current || (dt && r.id == app.compare_other) ? 0.2f : 0.14f) * fs;
        draw_route(dl, v, r, area, col, std::max(width, 1.5f), reference);
        stale = stale || r.valid < r.frames;
        if (r.value.empty() && ri.id && !r.x.empty()) solids.push_back({ri.name, col});
    }
    if (S().layers.marks) {
        for (int32_t i = 0; i < mark_count; ++i) {
            ImVec2 sp = v.screen(marks[i].pos[0], marks[i].pos[2]);
            symbol(dl, Sym::diamond_hollow, sp, fs * 0.3f, ui::col::rgb(kMark));
            dl->AddText(ImVec2(sp.x + fs * 0.6f, sp.y - fs * 0.5f), ui::col::rgb(ui::col::soft), marks[i].name);
        }
        for (int32_t i = 0; i < marker_count; ++i) {
            ImVec2 sp;
            if (!marker_pos(markers[i], sp)) continue;
            uint32_t colour = markers[i].colour ? markers[i].colour : ui::col::blue;
            symbol(dl, Sym::diamond, sp, fs * 0.3f, ui::col::rgb(colour));
            dl->AddText(ImVec2(sp.x + fs * 0.6f, sp.y - fs * 0.5f), ui::col::rgb(ui::col::soft), markers[i].name);
        }
    }
    // The frame under the mouse here or in another window.
    const Route* hr_route = near >= 0 ? near_route : current;
    int64_t hf = near >= 0 ? near : app.hover_frame;
    if (hr_route && hf >= 0 && hf < int64_t(hr_route->x.size()) && !std::isnan(hr_route->x[hf]))
        dl->AddCircle(v.screen(hr_route->x[hf], hr_route->z[hf]), fs * 0.55f, ui::col::rgb(ui::col::accent), 0, 2.0f);
    if (g_axis) {
        // Every record's ball at the frame it shows; one waiting for the others at an anchor as a ring.
        for (size_t k = g_axis->records.size(); k-- > 0;) {
            const TraceRef id = g_axis->records[k];
            if (id.game || app.info(id.record).level != cur.level) continue;
            bts_trace* tk = app.trace(id.record);
            bts_trace_info tik{};
            bts_trace_record rk{};
            const int64_t fk = g_axis->layout.frame_at(k, app.compare_t);
            if (!tk || bts_trace_info_get(tk, &tik) != BTS_OK || fk >= tik.frames || bts_trace_frame(tk, fk, &rk) != BTS_OK ||
                !(rk.flags & BTS_TF_BALL))
                continue;
            const bool waits = g_axis->layout.waits(k, app.compare_t);
            const ImVec2 b = v.screen(rk.ball_matrix[9], rk.ball_matrix[11]);
            const ImU32 c = ui::col::rgb(compare_colour(k));
            dl->AddCircleFilled(b, fs * 0.5f, ui::col::rgb(ui::col::app_bg));
            if (waits) dl->AddCircle(b, fs * 0.4f, c, 0, 2.5f);
            else dl->AddCircleFilled(b, fs * 0.38f, c);
        }
        ball = false;  // drawn
    }
    if (ball) {
        ImVec2 b = v.screen(rec.ball_matrix[9], rec.ball_matrix[11]);
        // The camera looks at the ball from behind, so its direction from above is camera -> ball. (The trace's
        // camera_dir, since protocol 3 the direction from the camera to its target, is not used here.)
        float dx = rec.ball_matrix[9] - rec.camera_pos[0], dz = rec.ball_matrix[11] - rec.camera_pos[2];
        float dlen = std::hypot(dx, dz);
        if (S().layers.camera && (rec.flags & BTS_TF_CAMERA) && dlen > 1e-4f) {
            ImVec2 tip(b.x + dx / dlen * fs * 2.2f, b.y - dz / dlen * fs * 2.2f);
            dl->AddLine(b, tip, ui::col::rgb(ui::col::bright), 2.0f);
        }
        bool fresh = app.frame < ti.valid_frames;  // a stale frame's ball is dimmed like its route
        dl->AddCircleFilled(b, fs * 0.5f, ui::col::rgb(ui::col::app_bg));
        dl->AddCircleFilled(b, fs * 0.38f, ui::col::rgb(ui::col::bright, fresh ? 255 : 120));
    }

    // Notes when there is nothing to draw yet.
    if (!cur.id) {
        centred_note(dl, area, tr("No record open. Open a .tas or a project (File → Open).",
                                  "没有打开的记录。请打开 .tas 或工程（文件 → 打开）。"));
    } else if (cur.level <= 0) {
        centred_note(dl, area, tr("The record's level is unknown: set it in Records.", "记录的关卡未知：请在“记录”窗口设置。"));
    } else if (!have_bounds) {
        char b[200];
        std::snprintf(b, sizeof b, tr("Level %d: the map appears once the record is simulated (Simulate, F5).",
                                      "第 %d 关：模拟记录后显示地图（模拟，F5）。"),
                      cur.level);
        std::string text = b;
        if (!app.session_error.empty()) text += "\n" + app.session_error;
        centred_note(dl, area, text);
    }
    if (have_bounds && g_axis) {
        solids.clear();
        for (size_t k = 0; k < g_axis->records.size(); ++k)
            if (!g_axis->records[k].game)
                solids.push_back({app.trace_name(g_axis->records[k]), ui::col::rgb(compare_colour(k))});
    }
    if (have_bounds) legend(dl, area, coloured, solids, stale);
    dl->PopClipRect();

    // Tooltips: the hovered frame, else the hovered object.
    if (hovered && !ImGui::IsItemActive() && near >= 0) {
        bts_trace_record hr{};
        bts_trace* ht = near_id ? app.trace(near_id) : nullptr;
        if (ht && bts_trace_frame(ht, near, &hr) == BTS_OK) {
            ImGui::BeginTooltip();
            if (g_axis) {
                const int k = g_axis->index_of(near_id);
                ImGui::TextColored(ui::col::vec(compare_colour(size_t(std::max(k, 0)))), "%s",
                                   app.trace_name(TraceRef{near_id, false}).c_str());
            }
            ui::push_mono();
            ImGui::Text("%s %s · %s", tr("frame", "帧"), ui::frames(near).c_str(), ui::seconds(hr.game_time_ms).c_str());
            if (near_route == current && current && !current->value.empty() && !std::isnan(current->value[near])) {
                const Colouring& c = kColourings[S().colouring];
                if (const auto* cats = categories(c.channel)) {
                    for (const Category& k : *cats)
                        if (int(current->value[near]) == k.value)
                            ImGui::Text("%s %s", tr(c.en, c.zh), category_name(c.channel, k.value));
                } else {
                    ImGui::Text("%s %.3g %s", tr(c.en, c.zh), current->value[near], c.unit);
                }
            }
            ui::pop_font();
            ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Click to go to this frame", "单击跳到这一帧"));
            ImGui::EndTooltip();
        }
    } else if (hovered && !ImGui::IsItemActive() && S().layers.objects) {
        for (const Object& o : S().level.objects) {
            if (o.kind == BTS_OBJ_DEATH_ZONE || (is_mechanism(o.kind) && !S().layers.mechanisms)) continue;
            ImVec2 d = v.screen(o.pos) - io.MousePos;
            if (d.x * d.x + d.y * d.y > fs * fs * 0.36f) continue;
            ObjectLook look = object_look(o.kind);
            ImGui::BeginTooltip();
            ImGui::TextColored(ui::col::vec(look.colour), "%s", tr(look.en, look.zh));
            ImGui::TextColored(ui::col::vec(ui::col::dim), "%s · %s %d", o.name.c_str(), tr("sector", "小节"), o.sector);
            ImGui::EndTooltip();
            break;
        }
    }
}

void win::map(App& app) {
    g_state = &g_edit_state;
    g_axis = nullptr;
    draw_map(app);
}

void win::compare_map(App& app) {
    g_state = &g_compare_state;
    g_axis = &app.compare_axis();
    if (g_axis->records.empty()) {
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        g_axis = nullptr;
        return;
    }
    draw_map(app);
    g_axis = nullptr;
    g_state = &g_edit_state;
}
