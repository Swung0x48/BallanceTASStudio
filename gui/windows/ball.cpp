// Ball (docs/gui.md, "Ball"): the current record's ball at the playhead, drawn as a wire frame turned as the ball is,
// in one view the user turns (as the Game View sees it until then), with its contacts and the terms of its
// acceleration in its last PSI as arrows from its centre. Up to kBallWindows of these windows, each with its own view.
#include "windows/windows.hpp"

#include "app.hpp"
#include "reading.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <ImGuizmo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using ui::tr;

namespace {

// The terms as the core names them (acc.<id>.x/y/z), in u/s² (physics seconds, as the speed); the contact term is
// drawn split into support and friction when the core has the split (one contact), else whole.
struct Term {
    const char* id;
    const char* en;
    const char* zh;
    uint32_t colour;
    const char* tip_en;
    const char* tip_zh;
};
const Term kTerms[] = {
    {"total", "Total", "合力", 0xf0f2f5, "The ball's acceleration in its last PSI: the sum of the terms below.",
     "球在最近一次物理步中的加速度：下面各项之和。"},
    {"keys", "Keys", "按键推力", 0xe0a030,
     "The push of the keys held: the game's force on the ball divided by its mass, so the same key speeds a paper ball up "
     "most and a stone ball least.",
     "按住的方向键产生的推力：游戏施加在球上的力除以球的质量，所以同样按键，纸球加速最快，石球最慢。"},
    {"other", "Other push", "其他推力", 0xb083ff, "Forces of the level on the ball, such as a fan's.",
     "关卡施加在球上的其他力，比如风扇。"},
    {"gravity", "Gravity", "重力", 0x8a93a3,
     "Gravity: the level sets it to 20 u/s² (Set Physics Globals), the same acceleration for every ball whatever its "
     "mass; the heavier ball weighs more, but falls as fast.",
     "重力：关卡把它设为 20 u/s²（Set Physics Globals），每种球的重力加速度都一样，与质量无关；重的球更重，但下落一样快。"},
    {"damping", "Damping", "阻尼", 0xff6b6b,
     "The speed damping: always against the motion and growing with the speed; it is what limits the top speed.",
     "速度阻尼：总是和运动方向相反，速度越大越大；顶速就是它限制的。"},
    {"normal", "Support", "支持力", 0x5ec962, "What the surface the ball touches pushes it out with.",
     "接触面把球推开的力。"},
    {"friction", "Friction", "摩擦", 0x4aa8ff, "What the surface the ball touches does along itself.",
     "接触面沿着自身方向对球的作用。"},
    {"contact", "Contacts", "接触", 0x5ec962,
     "What the contacts did in all: with two or more contacts it is not split into support and friction, and a bounce "
     "inside the PSI shows here though the ball has left the surface at the end of the frame.",
     "所有接触的作用之和：有两个或更多接触时不再分成支持力和摩擦；在物理步中间弹开的碰撞也算在这里，"
     "即使这一帧结束时球已经离开了接触面。"},
};
constexpr int kTermCount = int(std::size(kTerms));

double magnitude(const double a[3]) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
// Below this the contact term is the rounding of the split (median 3e-5 u/s² in the air on the reference records).
constexpr double kNothing = 0.2;

// The contact surfaces: stone grey; the points and the touched faces in their kind's colour (contact_colour).
constexpr uint32_t kSurface = 0x8a93a3;

// A contact's colour by what the ball touches (bts_contact_kind): its point, its touched face or edge and its entry in
// the views' list of what is touched.
uint32_t contact_colour(uint32_t kind) {
    switch (kind) {
        case BTS_CONTACT_FLOOR: return 0xffd166;
        case BTS_CONTACT_RAIL: return 0x3fd4d4;
        case BTS_CONTACT_STOPPER: return 0xff7ad9;
        case BTS_CONTACT_WOOD: return 0xd9b38c;
        case BTS_CONTACT_MODULE: return 0xa3e635;
        case BTS_CONTACT_BALL: return 0x9fb4ff;
        default: return 0x9aa0a6;
    }
}

// A contact point: a ring with a dot.
void contact_mark(ImDrawList* dl, ImVec2 at, float radius, uint32_t rgb) {
    dl->AddCircle(at, radius, ui::col::rgb(ui::col::app_bg), 24, 4.0f);
    dl->AddCircle(at, radius, ui::col::rgb(rgb), 24, 2.0f);
    dl->AddCircleFilled(at, radius / 3.0f, ui::col::rgb(rgb));
}


struct Mesh {
    std::string key;                              // level and ball name it was built for
    std::vector<float> v;                         // local vertices, x y z
    std::vector<std::pair<uint32_t, uint32_t>> edges;
};

// The level's meshes by name (floors, rails, stoppers, the finish platform: the static objects the physics groups
// name, in world space), for the level data they were indexed from.
struct Partners {
    const bts_level* data = nullptr;
    std::unordered_map<uint32_t, std::vector<uint32_t>> meshes;
};

struct V3 {
    double x = 0, y = 0, z = 0;
};

// The view's zoom: 1 draws 7 units from the centre to the nearest edge.
constexpr float kZoomMin = 0.2f, kZoomMax = 8.0f;

// One Ball window's own settings and view.
struct Pane {
    bool shown[kTermCount] = {true, true, true, true, true, true, true, true};
    float scale = 0.2f;  // arrow length in units per u/s² of acceleration (the ball's radius is 2 units)
    // The view: as the Game View sees it (follow) until the user turns it; then fixed in the world (right, up: the
    // screen's directions in the world) until "Back to the game's view".
    bool follow = true;
    V3 right{1, 0, 0}, up{0, 1, 0};
    float zoom = 1.0f;
    bool dragging = false;  // the view's own drag (not the cube's) goes on
};

// With no contact at the playhead, the view keeps drawing what the ball touched last, faint, so it does not flicker
// each time the ball leaves a surface for a few frames: the contacts of the nearest frame before it that had any, at
// most this many frames back (2 s at 264 frames/s). Read from the trace, so the same frame always shows the same.
constexpr int64_t kLookBack = 528;

// That frame's record (false: none within kLookBack, or no trace).
bool last_contacts(App& app, const Reading& o, bts_trace_record& out) {
    bts_trace* tr = nullptr;
    if (!app.session || bts_trace_get(app.session, o.record, &tr) != BTS_OK || !tr) return false;
    for (int64_t f = o.frame - 1; f >= 0 && f >= o.frame - kLookBack; --f) {
        if (bts_trace_frame(tr, f, &out) != BTS_OK) return false;
        if (out.contact_count > 0) return true;
    }
    return false;
}

struct State {
    Pane panes[win::kBallWindows];
    Mesh mesh;
    Partners partners;
    int moved_frame = -1;  // the UI frame in which a view cube last turned a view (it eases over several frames)
} g;

// The ball's mesh in the level blob (BTS_MESH_BALL, named as the ball), its edges once each.
const Mesh* mesh_of(App& app, bts_record_id record, const std::string& ball) {
    const bts_level* data = app.level_data(record);
    const std::string key = std::to_string(reinterpret_cast<uintptr_t>(data)) + "/" + ball;
    if (g.mesh.key == key) return g.mesh.v.empty() ? nullptr : &g.mesh;
    if (!data) return nullptr;
    g.mesh = Mesh{};
    g.mesh.key = key;
    bts_level_info info{};
    bts_level_info_get(data, &info);
    for (uint32_t m = 0; m < info.mesh_count; ++m) {
        bts_mesh_view mv{};
        if (bts_level_mesh_at(data, m, &mv) != BTS_OK || mv.mesh.mesh_class != BTS_MESH_BALL) continue;
        const char* name = bts_level_name(data, mv.mesh.name);
        if (!name || ball != name) continue;
        g.mesh.v.assign(mv.vertices, mv.vertices + size_t(mv.mesh.vertex_count) * 3);
        std::set<std::pair<uint32_t, uint32_t>> seen;
        for (uint32_t t = 0; t < mv.mesh.triangle_count; ++t)
            for (int k = 0; k < 3; ++k) {
                uint32_t a = mv.triangles[size_t(t) * 3 + size_t(k)], b = mv.triangles[size_t(t) * 3 + size_t((k + 1) % 3)];
                if (a > b) std::swap(a, b);
                if (seen.insert({a, b}).second) g.mesh.edges.push_back({a, b});
            }
        break;
    }
    return g.mesh.v.empty() ? nullptr : &g.mesh;
}

// A view: a projection of world offsets from the ball's centre onto the canvas.
struct View {
    ImVec2 c;          // the centre on the screen
    double s = 1;      // pixels per unit
    V3 right, up;      // the world directions of the screen's x and y (up = the screen's up)
    ImVec2 at(const V3& p) const {
        return ImVec2(c.x + float((p.x * right.x + p.y * right.y + p.z * right.z) * s),
                      c.y - float((p.x * up.x + p.y * up.y + p.z * up.z) * s));
    }
};

// The front view looks as the game camera does (camera_dir, from the camera to its target, which looks down on the
// ball): the screen's right is the camera's horizontal right, its up is across that and the direction of view, so a
// vector reads as it would in the Game View (without the perspective). Without a camera direction: level, along
// camera_yaw. Left-handed world: right = up x forward, the screen's up = forward x right.
void front_axes(const bts_trace_record& r, V3& right, V3& up) {
    const bool cam = r.flags & BTS_TF_CAMERA;
    V3 f{r.camera_dir[0], r.camera_dir[1], r.camera_dir[2]};
    const double fl = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z), hl = std::hypot(f.x, f.z);
    if (!cam || !(fl > 1e-6) || !(hl > 1e-6 * fl)) {
        const double yaw = cam ? r.camera_yaw : 0.0;
        right = V3{std::cos(yaw), 0, -std::sin(yaw)}, up = V3{0, 1, 0};
        return;
    }
    f = V3{f.x / fl, f.y / fl, f.z / fl};
    right = V3{f.z * fl / hl, 0, -f.x * fl / hl};
    up = V3{f.y * right.z - f.z * right.y, f.z * right.x - f.x * right.z, f.x * right.y - f.y * right.x};
}

using Tri = std::array<V3, 3>;
// The contacted objects near the ball, per stored contact (empty where the level data has no mesh of that name, such
// as a mechanism's part, which moves: there the collision piece alone is drawn): the triangles of the object's level
// mesh whose bounding box comes within reach of the centre (along each axis), relative to the centre. A second contact with the same
// object gets none (it is drawn once).
void near_objects(const bts_level* data, const bts_trace_record& r, double reach, std::vector<Tri> out[BTS_TRACE_CONTACTS]) {
    if (!data) return;
    if (g.partners.data != data) {
        g.partners = Partners{};
        g.partners.data = data;
        bts_level_info info{};
        bts_level_info_get(data, &info);
        for (uint32_t m = 0; m < info.mesh_count; ++m) {
            bts_mesh_view mv{};
            if (bts_level_mesh_at(data, m, &mv) == BTS_OK && mv.mesh.mesh_class != BTS_MESH_BALL &&
                mv.mesh.mesh_class != BTS_MESH_DEATH_ZONE)
                g.partners.meshes[mv.mesh.name].push_back(m);
        }
    }
    const double cx = r.ball_matrix[9], cy = r.ball_matrix[10], cz = r.ball_matrix[11];
    for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) {
        const uint32_t name = r.contacts[i].other;
        bool again = false;
        for (int j = 0; j < i; ++j) again |= r.contacts[j].other == name;
        const auto it = g.partners.meshes.find(name);
        if (again || it == g.partners.meshes.end()) continue;
        for (uint32_t m : it->second) {
            bts_mesh_view mv{};
            if (bts_level_mesh_at(data, m, &mv) != BTS_OK) continue;
            for (uint32_t t = 0; t < mv.mesh.triangle_count; ++t) {
                Tri tri;
                double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
                for (int k = 0; k < 3; ++k) {
                    const float* p = mv.vertices + size_t(mv.triangles[size_t(t) * 3 + size_t(k)]) * 3;
                    tri[size_t(k)] = V3{p[0] - cx, p[1] - cy, p[2] - cz};
                    const double q[3] = {tri[size_t(k)].x, tri[size_t(k)].y, tri[size_t(k)].z};
                    for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], q[a]), hi[a] = std::max(hi[a], q[a]);
                }
                bool near = true;
                for (int a = 0; a < 3; ++a) near &= lo[a] <= reach && hi[a] >= -reach;
                if (near) out[i].push_back(tri);
            }
        }
    }
}

// Two unit directions in the plane across n (false if n has no length).
bool plane_axes(const float n[3], V3& a, V3& b) {
    const double nl = std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]);
    if (!(nl > 1e-6)) return false;
    const V3 u{n[0] / nl, n[1] / nl, n[2] / nl};
    // a helper axis not along the normal: world up, or x for a floor-like normal
    const V3 w = std::abs(u.y) < 0.9 ? V3{0, 1, 0} : V3{1, 0, 0};
    a = V3{u.y * w.z - u.z * w.y, u.z * w.x - u.x * w.z, u.x * w.y - u.y * w.x};
    const double al = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    a = V3{a.x / al, a.y / al, a.z / al};
    b = V3{u.y * a.z - u.z * a.y, u.z * a.x - u.x * a.z, u.x * a.y - u.y * a.x};
    return true;
}

void arrow(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float w) {
    const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy);
    if (len < 1.0f) return;
    dl->AddLine(a, b, col, w);
    const float h = std::min(len * 0.5f, 4.0f + w * 2.0f), ux = dx / len, uy = dy / len;
    dl->AddTriangleFilled(b, ImVec2(b.x - ux * h - uy * h * 0.5f, b.y - uy * h + ux * h * 0.5f),
                          ImVec2(b.x - ux * h + uy * h * 0.5f, b.y - uy * h - ux * h * 0.5f), col);
}

// One view: the contacts, the wire frame, the collision sphere of the wood and stone balls, the arrows.
// r: the frame's record, its contacts those to draw; remembered: they are an earlier frame's (the ball touches
// nothing now): their objects and pieces are drawn faint, with no touched face, point or plane.
// pieces: per stored contact, its collision piece (null where there is none); objects: per stored contact, the
// contacted object near the ball (near_objects)
void draw_view(ImDrawList* dl, ImVec2 p0, ImVec2 size, const View& v, const char* label, const bts_trace_record& r,
               bool remembered, const bts_piece_view* const pieces[BTS_TRACE_CONTACTS],
               const std::vector<Tri> objects[BTS_TRACE_CONTACTS], const Mesh* mesh, const double acc[kTermCount][3],
               const bool on[kTermCount], double units_per_acc) {
    const float fs = ImGui::GetFontSize();
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), ui::col::rgb(ui::col::well));
    dl->PushClipRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), true);
    const V3 centre{r.ball_matrix[9], r.ball_matrix[10], r.ball_matrix[11]};
    // contact surfaces, drawn first so the ball is in front of a floor seen from above: the contacted object around
    // the ball, faint (the level's mesh of a floor, a rail or a stopper); over it the collision piece the contact
    // touches (the engine's convex block of the partner, placed by the contact's matrix) with the touched face or
    // edge brighter; with neither (the 2002 engine and a piece not sent yet, or no mesh), a square of the plane
    // through the contact point across its normal, 6 units wide (seen edge on, a line)
    for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i)
        for (const Tri& t : objects[i]) {
            const ImVec2 a = v.at(t[0]), b = v.at(t[1]), d = v.at(t[2]);
            dl->AddTriangleFilled(a, b, d, ui::col::rgb(kSurface, 22));
            dl->AddTriangle(a, b, d, ui::col::rgb(kSurface, 85), 1.0f);
        }
    for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) {
        const bts_trace_contact& c = r.contacts[i];
        if (const bts_piece_view* pv = pieces[i]) {
            const bts_trace_piece& tp = r.pieces[i];
            const float* m = tp.matrix;
            std::vector<ImVec2> pts(pv->point_count);
            for (uint32_t k = 0; k < pv->point_count; ++k) {
                const float* l = pv->points + size_t(k) * 3;
                pts[k] = v.at(V3{l[0] * m[0] + l[1] * m[3] + l[2] * m[6] + m[9] - centre.x,
                                 l[0] * m[1] + l[1] * m[4] + l[2] * m[7] + m[10] - centre.y,
                                 l[0] * m[2] + l[1] * m[5] + l[2] * m[8] + m[11] - centre.z});
            }
            for (uint32_t t = 0; t < pv->triangle_count; ++t) {
                const uint16_t* x = pv->triangles + size_t(t) * 3;
                dl->AddTriangleFilled(pts[x[0]], pts[x[1]], pts[x[2]], ui::col::rgb(kSurface, remembered ? 22 : 40));
            }
            for (uint32_t t = 0; t < pv->triangle_count; ++t) {
                const uint16_t* x = pv->triangles + size_t(t) * 3;
                dl->AddTriangle(pts[x[0]], pts[x[1]], pts[x[2]], ui::col::rgb(kSurface, remembered ? 85 : 190),
                                remembered ? 1.0f : 1.2f);
            }
            if (remembered) continue;
            const uint32_t touched = contact_colour(c.kind);
            if (tp.feature == BTS_PIECE_TRIANGLE) {
                const ImVec2 &a = pts[tp.index[0]], &b = pts[tp.index[1]], &d = pts[tp.index[2]];
                dl->AddTriangleFilled(a, b, d, ui::col::rgb(touched, 60));
                dl->AddTriangle(a, b, d, ui::col::rgb(touched, 230), 2.0f);
            } else if (tp.feature == BTS_PIECE_EDGE) {
                dl->AddLine(pts[tp.index[0]], pts[tp.index[1]], ui::col::rgb(touched, 230), 3.0f);
            }
            continue;
        }
        bool drawn = !objects[i].empty() || remembered;
        for (int j = 0; j < i; ++j) drawn |= r.contacts[j].other == c.other && !objects[j].empty();
        if (drawn) continue;
        const V3 p{c.point[0] - centre.x, c.point[1] - centre.y, c.point[2] - centre.z};
        V3 a, b;
        if (!plane_axes(c.normal, a, b)) continue;
        const double h = 3.0;
        auto corner = [&](double sa, double sb) {
            return v.at(V3{p.x + (a.x * sa + b.x * sb) * h, p.y + (a.y * sa + b.y * sb) * h, p.z + (a.z * sa + b.z * sb) * h});
        };
        const ImVec2 q[4] = {corner(-1, -1), corner(1, -1), corner(1, 1), corner(-1, 1)};
        dl->AddQuadFilled(q[0], q[1], q[2], q[3], ui::col::rgb(kSurface, 70));
        dl->AddQuad(q[0], q[1], q[2], q[3], ui::col::rgb(kSurface, 200), 1.5f);
    }
    // the collision sphere (wood, stone: a sphere of radius 2; the paper ball's is the hull of its mesh)
    if (r.ball_type == BTS_BALL_WOOD || r.ball_type == BTS_BALL_STONE)
        dl->AddCircle(v.at(V3{}), float(v.s * 2.0), ui::col::rgb(ui::col::faint), 64, 1.0f);
    // the wire frame, turned by the ball's world matrix (row vectors: world = local x M)
    if (mesh) {
        const float* m = r.ball_matrix;
        std::vector<ImVec2> pts(mesh->v.size() / 3);
        for (size_t i = 0; i < pts.size(); ++i) {
            const float* l = &mesh->v[i * 3];
            V3 w{l[0] * m[0] + l[1] * m[3] + l[2] * m[6], l[0] * m[1] + l[1] * m[4] + l[2] * m[7],
                 l[0] * m[2] + l[1] * m[5] + l[2] * m[8]};
            pts[i] = v.at(w);
        }
        const ImU32 wire = ui::col::rgb(ui::col::text, 150);
        for (const auto& [a, b] : mesh->edges) dl->AddLine(pts[a], pts[b], wire, 1.0f);
    }
    // the arrows: an acceleration of 1 u/s² is units_per_acc units long, drawn to the same scale as the ball
    const bool split = !std::isnan(acc[5][0]);  // support and friction known
    for (int t = kTermCount - 1; t >= 0; --t) {
        if (!on[t] || std::isnan(acc[t][0])) continue;
        const std::string id = kTerms[t].id;
        if ((id == "contact" && split) || ((id == "normal" || id == "friction") && !split)) continue;
        if (id == "contact" && magnitude(acc[t]) < kNothing) continue;
        const double k = units_per_acc;
        const V3 a{acc[t][0] * k, acc[t][1] * k, acc[t][2] * k};
        arrow(dl, v.at(V3{}), v.at(a), ui::col::rgb(kTerms[t].colour), id == "total" ? 2.5f : 1.8f);
    }
    // contact points on top of everything, in their kind's colour; what they touch is named once per kind under the
    // title, so points close together do not hide each other's names
    uint32_t kinds[BTS_TRACE_CONTACTS];
    int kind_count = 0;
    for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) {
        const bts_trace_contact& c = r.contacts[i];
        if (!remembered)
            contact_mark(dl, v.at(V3{c.point[0] - centre.x, c.point[1] - centre.y, c.point[2] - centre.z}), fs * 0.42f,
                         contact_colour(c.kind));
        if (std::find(kinds, kinds + kind_count, c.kind) == kinds + kind_count) kinds[kind_count++] = c.kind;
    }
    dl->PopClipRect();
    dl->AddText(ImVec2(p0.x + fs * 0.4f, p0.y + fs * 0.3f), ui::col::rgb(ui::col::dim), label);
    ImVec2 at(p0.x + fs * 0.4f, p0.y + fs * 1.6f);
    if (remembered && kind_count) {  // nothing touched now: what was touched last, named without marks
        std::string text = tr("In the air; last touched: ", "空中；上次接触：");
        for (int k = 0; k < kind_count; ++k) text += std::string(k ? ", " : "") + ui::contact_name(int(kinds[k]));
        dl->AddText(at, ui::col::rgb(ui::col::faint), text.c_str());
        kind_count = 0;
    }
    for (int k = 0; k < kind_count; ++k) {
        const char* what = ui::contact_name(int(kinds[k]));
        const float w = fs * 1.0f + ImGui::CalcTextSize(what).x;
        if (k > 0 && at.x + w > p0.x + size.x - fs * 0.4f) at = ImVec2(p0.x + fs * 0.4f, at.y + fs * 1.3f);
        contact_mark(dl, ImVec2(at.x + fs * 0.35f, at.y + fs * 0.5f), fs * 0.32f, contact_colour(kinds[k]));
        dl->AddText(ImVec2(at.x + fs * 0.85f, at.y), ui::col::rgb(contact_colour(kinds[k])), what);
        at.x += w + fs * 0.8f;
    }
    // the world's axes, bottom left, in the view cube's colours (x red, y green, z blue): which way the view looks
    const ImVec2 origin(p0.x + fs * 2.2f, p0.y + size.y - fs * 2.2f);
    const V3 axis[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const uint32_t axis_col[3] = {0xe05a5a, 0x5ec962, 0x4a8cff};
    for (int a = 0; a < 3; ++a) {
        const ImVec2 e = v.at(axis[a]), d(e.x - v.c.x, e.y - v.c.y);
        const float len = std::sqrt(d.x * d.x + d.y * d.y);
        const float k = float(fs * 1.5 / std::max(1e-6, v.s));
        const ImVec2 tip(origin.x + d.x * k, origin.y + d.y * k);
        dl->AddLine(origin, tip, ui::col::rgb(axis_col[a]), 2.0f);
        const char name[2] = {"xyz"[a], 0};
        if (len * k > fs * 0.4f)  // an axis seen end on has no direction to name
            dl->AddText(ImVec2(tip.x + d.x / len * fs * 0.35f - fs * 0.25f, tip.y + d.y / len * fs * 0.35f - fs * 0.5f),
                        ui::col::rgb(axis_col[a]), name);
    }
}

// The view's three directions in the world: the screen's right and up, and the direction it looks (left-handed:
// forward = right x up).
V3 cross(const V3& a, const V3& b) { return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 unit(const V3& a) {
    const double l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return l > 0 ? V3{a.x / l, a.y / l, a.z / l} : a;
}

// A drag turns the view as a turntable: about the world's up by dx, then about the screen's right by dy; never past
// looking straight down or up (the screen's up would point down).
void turn(Pane& p, float dx, float dy) {
    const double a = dx * 0.01, b = dy * 0.01;
    auto yaw = [&](const V3& v) {
        return V3{v.x * std::cos(a) + v.z * std::sin(a), v.y, -v.x * std::sin(a) + v.z * std::cos(a)};
    };
    V3 right = unit(yaw(p.right)), up = unit(yaw(p.up));
    const V3 fwd = cross(right, up);
    const V3 up2{up.x * std::cos(b) + fwd.x * std::sin(b), up.y * std::cos(b) + fwd.y * std::sin(b),
                 up.z * std::cos(b) + fwd.z * std::sin(b)};
    if (up2.y >= 0) up = unit(up2);
    p.right = right, p.up = unit(cross(cross(right, up), right));
}

// The view as ImGuizmo's view matrix (left-handed, as its LookAt makes it: columns right, up, forward; the camera
// length units back from the ball), and back.
void to_matrix(const Pane& p, float length, float m[16]) {
    const V3 r = p.right, u = p.up, f = cross(p.right, p.up), eye{-f.x * length, -f.y * length, -f.z * length};
    const V3 axes[3] = {r, u, f};
    for (int c = 0; c < 3; ++c) {
        m[0 + c] = float(c == 0 ? r.x : c == 1 ? u.x : f.x);
        m[4 + c] = float(c == 0 ? r.y : c == 1 ? u.y : f.y);
        m[8 + c] = float(c == 0 ? r.z : c == 1 ? u.z : f.z);
        m[12 + c] = float(-(axes[c].x * eye.x + axes[c].y * eye.y + axes[c].z * eye.z));
    }
    m[3] = m[7] = m[11] = 0, m[15] = 1;
}
void from_matrix(const float m[16], Pane& p) {
    p.right = unit(V3{m[0], m[4], m[8]});
    p.up = unit(V3{m[1], m[5], m[9]});
}

// The next item on this line when its width fits, else on the next line (a wide font, a narrow window).
void same_line_if_fits(float width, float spacing = -1.0f) {
    ImGui::SameLine(0, spacing);
    if (ImGui::GetContentRegionAvail().x < width) ImGui::NewLine();
}
float button_width(const char* label) { return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2; }

void ball_window(App& app, int index) {
    Pane& pane = g.panes[index];
    const Reading& o = app.reading();
    const float fs = ImGui::GetFontSize();
    if (!o.have || !(o.r.flags & BTS_TF_BALL) || !(o.r.flags & BTS_TF_IVP)) {
        ui::note(tr("No ball at this frame.", "这一帧没有球。"));
        return;
    }
    // the terms at this frame, in u/s²
    double acc[kTermCount][3];
    for (int t = 0; t < kTermCount; ++t)
        for (int c = 0; c < 3; ++c) {
            const std::string name = std::string("acc.") + kTerms[t].id + "." + "xyz"[c];
            acc[t][c] = o.value(name.c_str());
        }
    const bool forces = (o.r.flags & BTS_TF_FORCES) != 0;

    // The legend: every term always, in a grid of fixed cells, so nothing moves as the values change from frame to
    // frame (the views below keep their place and size); a click shows or hides a term's arrow.
    const float cell = fs * 10.5f, left = ImGui::GetCursorPosX();
    const int columns = std::max(1, int(ImGui::GetContentRegionAvail().x / cell));
    for (int t = 0; t < kTermCount; ++t) {
        const double* a = acc[t];
        const bool none = std::isnan(a[0]) || (std::string(kTerms[t].id) == "contact" && magnitude(a) < kNothing);
        char text[96];
        if (none) std::snprintf(text, sizeof text, "%s –", tr(kTerms[t].en, kTerms[t].zh));
        else std::snprintf(text, sizeof text, "%s %.1f", tr(kTerms[t].en, kTerms[t].zh), magnitude(a));
        if (t % columns) ImGui::SameLine(left + cell * float(t % columns));
        ImGui::PushID(t);
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ui::col::vec(kTerms[t].colour));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(none ? ui::col::faint : kTerms[t].colour));
        ImGui::Checkbox(text, &pane.shown[t]);
        ImGui::PopStyleColor(2);
        ui::tip(tr(kTerms[t].tip_en, kTerms[t].tip_zh));
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(fs * 13);
    ImGui::SliderFloat("##arrow_scale", &pane.scale, 0.01f, 0.8f, tr("Arrows: 1 u/s² is %.2f u long", "箭头：1 u/s² 画成 %.2f u 长"),
                       ImGuiSliderFlags_Logarithmic);
    ui::tip(tr("How long the arrows are drawn, in the views' own units (the ball's radius is 2 u); the values do not "
               "change.",
               "箭头画多长，用和视图相同的长度单位（球的半径是 2 u）；不改变数值。"));
    const char* units = tr("u/s², physics seconds", "单位 u/s²，按物理秒计");
    same_line_if_fits(ImGui::CalcTextSize(units).x, fs);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", units);
    // The view's buttons (on as many lines as the window needs), then one status line, always there (empty when there
    // is nothing to say), so the view does not move when it changes.
    std::string ball_name;
    if (const bts_level* data = app.level_data(o.record); data && o.r.ball_name != 0xFFFFFFFFu)
        if (const char* name = bts_level_name(data, o.r.ball_name)) ball_name = name;
    const Mesh* mesh = ball_name.empty() ? nullptr : mesh_of(app, o.record, ball_name);
    const char* status = !forces ? tr("This engine does not report the forces (the 2002 physics): only the total is shown.",
                                      "这个引擎不提供受力数据（2002 原版物理）：只显示合力。")
                         : std::isnan(acc[4][0]) && !std::isnan(acc[0][0])
                             ? tr("This frame ran more than one PSI: damping and contacts cannot be told apart.",
                                  "这一帧执行了不止一个物理步：阻尼和接触无法分开。")
                         : !mesh ? tr("No mesh of the ball from this engine: only the arrows are drawn.",
                                      "这个引擎没有提供球的模型：只画箭头。")
                                 : "";
    ImGui::BeginDisabled(pane.follow && pane.zoom == 1.0f);
    if (ImGui::Button(tr("Back to the game's view", "回到游戏视角"))) pane.follow = true, pane.zoom = 1.0f;
    ImGui::EndDisabled();
    ui::tip(tr("The view follows the Game View again (the game camera's direction), at the first zoom.",
               "视图重新跟随游戏画面（游戏摄像机的方向），缩放复原。"));
    const char* another = tr("Another Ball window", "再开一个球体窗口");
    same_line_if_fits(button_width(another));
    int next = -1;
    for (int k = win::kBallWindows - 1; k > 0; --k)
        if (!shell::window_open(win::ball_window_id(k))) next = k;
    ImGui::BeginDisabled(next < 0);
    if (ImGui::Button(another))
        shell::open_window_beside(app, win::ball_window_id(next), ImGui::GetWindowDockID());
    ImGui::EndDisabled();
    ui::tip(tr("Opens one more Ball window, docked beside this one, with a view of its own (at most 4).",
               "再打开一个球体窗口，停靠在这个窗口旁边，有自己的视角（最多 4 个）。"));
    same_line_if_fits(fs * 9);
    ImGui::SetNextItemWidth(fs * 9);
    ImGui::SliderFloat("##zoom", &pane.zoom, kZoomMin, kZoomMax, tr("Zoom %.2fx", "缩放 %.2fx"),
                       ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
    ui::tip(tr("How large the view draws the ball; the wheel over the view does the same. At 1x the nearest edge is 7 u "
               "from the ball's centre.",
               "视图把球画多大；在视图上滚动滚轮也一样。1x 时球心到最近的边是 7 u。"));
    ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", status);

    // The view: the ball turned by dragging and zoomed by the wheel, ImGuizmo's view cube in its corner.
    const ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < fs * 4 || size.y < fs * 4) return;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float side = std::min(fs * 6.0f, std::min(size.x, size.y) * 0.35f);
    const ImVec2 cube(p0.x + size.x - side - fs * 0.3f, p0.y + fs * 0.3f);
    // the cube takes the clicks on it: the view's own drag is off there (not while a drag goes on)
    const bool on_cube = ImGui::IsMouseHoveringRect(cube, ImVec2(cube.x + side, cube.y + side)) && !pane.dragging;
    if (on_cube) ImGui::BeginDisabled();
    ImGui::InvisibleButton("##view", size);
    if (on_cube) ImGui::EndDisabled();
    pane.dragging = ImGui::IsItemActive();
    const ImGuiIO& io = ImGui::GetIO();
    if (pane.follow) front_axes(o.r, pane.right, pane.up);
    if (pane.dragging && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
        pane.follow = false;
        turn(pane, io.MouseDelta.x, io.MouseDelta.y);
    }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0)
        pane.zoom = std::clamp(pane.zoom * std::pow(1.15f, io.MouseWheel), kZoomMin, kZoomMax);
    ui::tip(tr("Drag to turn the view, the wheel to zoom; the cube's faces, edges and corners turn it to look that way.",
               "拖动旋转视角，滚轮缩放；点击右上角立方体的面、棱或角，转到从那个方向看。"));

    View view;
    view.c = ImVec2(p0.x + size.x / 2, p0.y + size.y / 2);
    view.s = std::min(size.x, size.y) / 2.0 / 7.0 * pane.zoom;  // 7 units from the centre to the nearest edge at zoom 1
    view.right = pane.right, view.up = pane.up;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // the contacts' collision pieces, from the session (a piece may come after the record that names it)
    bts_piece_view piece_store[BTS_TRACE_CONTACTS];
    const bts_piece_view* pieces[BTS_TRACE_CONTACTS] = {};
    for (int i = 0; i < o.r.contact_count && i < BTS_TRACE_CONTACTS; ++i)
        if (o.r.pieces[i].id && app.session && bts_piece_get(app.session, o.r.pieces[i].id, &piece_store[i]) == BTS_OK)
            pieces[i] = &piece_store[i];
    // The contacts to draw: this frame's, or with none the last ones before it (remembered), on the ball as it is now.
    bts_trace_record shown = o.r, last{};
    const bool remembered = o.r.contact_count == 0 && last_contacts(app, o, last);
    if (remembered) {
        const int n = std::min<int>(last.contact_count, BTS_TRACE_CONTACTS);
        shown.contact_count = static_cast<uint8_t>(n);
        std::copy(last.contacts, last.contacts + n, shown.contacts);
        std::copy(last.pieces, last.pieces + n, shown.pieces);
        for (int i = 0; i < n; ++i)
            pieces[i] = shown.pieces[i].id && app.session &&
                                bts_piece_get(app.session, shown.pieces[i].id, &piece_store[i]) == BTS_OK
                            ? &piece_store[i]
                            : nullptr;
    }
    std::vector<Tri> objects[BTS_TRACE_CONTACTS];
    near_objects(app.level_data(o.record), shown, std::hypot(size.x, size.y) / 2.0 / view.s + 2.0, objects);
    draw_view(dl, p0, size, view,
              pane.follow ? tr("As the Game View", "同游戏画面") : tr("Turned by you", "自由视角"), shown, remembered,
              pieces, objects, mesh, acc, pane.shown, pane.scale);

    // ImGuizmo's view cube, over the view: a click on a face, edge or corner turns to look that way (it eases there
    // over a few frames); a drag on it turns the view too
    float m[16], before[16];
    to_matrix(pane, 8.0f, m);
    std::copy(m, m + 16, before);
    ImGuizmo::SetDrawlist(dl);
    ImGuizmo::ViewManipulate(m, 8.0f, cube, ImVec2(side, side), 0);
    if (!std::equal(m, m + 16, before)) {
        pane.follow = false;
        from_matrix(m, pane);
        g.moved_frame = ImGui::GetFrameCount();
    }
}

}  // namespace

const char* win::ball_window_id(int n) {
    static const char* const ids[kBallWindows] = {"ball", "ball2", "ball3", "ball4"};
    return ids[std::clamp(n, 0, kBallWindows - 1)];
}
bool win::ball_moving() { return g.moved_frame >= ImGui::GetFrameCount() - 1; }

void win::ball(App& app) { ball_window(app, 0); }
void win::ball2(App& app) { ball_window(app, 1); }
void win::ball3(App& app) { ball_window(app, 2); }
void win::ball4(App& app) { ball_window(app, 3); }
