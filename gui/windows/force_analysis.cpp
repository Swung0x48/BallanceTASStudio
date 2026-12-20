// Force analysis (docs/gui.md, "Force analysis"; window ids force to force4): the current record's ball at the playhead
// (or a mechanism picked in the Game View's picture, reported by its render engine), drawn as a wire frame turned as the ball is,
// in one view the user turns (as the Game View sees it until then), with its contacts, the terms of its
// acceleration in its last PSI as arrows from its centre, and its rotation (the axis, a bar along it as long as the spin,
// and a ring showing which way it turns). Up to kForceWindows of these windows, each with its own view.
#include "windows/windows.hpp"

#include "app.hpp"
#include "reading.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <ImGuizmo.h>

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <numbers>
#include <cmath>
#include <cstdio>
#include <cstring>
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
     "Gravity: the level sets it to 20 u/s² per physics second (Set Physics Globals; 80 u/s² per game second), the same "
     "acceleration for every ball whatever its mass; the heavier ball weighs more, but falls as fast.",
     "重力：关卡把它设为按物理秒计 20 u/s²（Set Physics Globals；按游戏秒计 80 u/s²），每种球的重力加速度都一样，"
     "与质量无关；重的球更重，但下落一样快。"},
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
// A picked body's names and words for the terms it has (no keys; the contact term whole, joints included).
const Term kBodyTerms[] = {
    {"total", "Total", "合力", 0xf0f2f5, "The body's acceleration in its last PSI: the sum of the terms below.",
     "这个物体在最近一次物理步中的加速度：下面各项之和。"},
    {"other", "Push", "推力", 0xb083ff, "Forces the level puts on this body (Set Physics Force), divided by its mass.",
     "关卡施加在这个物体上的力（Set Physics Force），除以它的质量。"},
    {"gravity", "Gravity", "重力", 0x8a93a3,
     "Gravity, down while the body moves: 20 u/s² per physics second, 80 u/s² per game second; a body the physics has "
     "put to rest does not fall.",
     "重力，物体运动时向下：按物理秒计 20 u/s²，按游戏秒计 80 u/s²；被物理引擎置为静止的物体不受重力。"},
    {"damping", "Damping", "阻尼", 0xff6b6b, "The body's speed damping: always against its motion, growing with the speed.",
     "物体的速度阻尼：总是和运动方向相反，速度越大越大。"},
    {"contact", "Contacts and joints", "接触与约束", 0x5ec962,
     "The rest of the total: what the contacts and the joints and springs holding the mechanism did. With two or more "
     "PSIs in the frame it cannot be told from the damping.",
     "合力中剩下的部分：接触以及固定机关的关节和弹簧的作用。一帧执行了两个或更多物理步时，无法和阻尼分开。"},
};
// The rotation: its colour, and the axis bar's length each side of the centre per rad/s (7.5 rad/s, a ball rolling at
// 15 u/s, is 3.75 u each side).
constexpr uint32_t kSpinColour = 0xff7ac8;
constexpr uint32_t kJointColour = 0xff9f43;  // a body's joints and springs
constexpr double kSpinUnits = 0.5;

double magnitude(const double a[3]) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

// What the arrows and the values show: the terms whole (every direction), or each one's component along one axis,
// its size times the cosine of its angle to the axis (signed: + along the axis, - against it).
enum class Along { all, x, y, z, custom };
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
    struct Box {
        uint32_t mesh = 0, name = 0;
        float lo[3], hi[3];  // its vertices' bounding box (world)
    };
    std::vector<Box> boxes;  // every such mesh
};

struct V3 {
    double x = 0, y = 0, z = 0;
};

// The view's zoom: 1 draws 7 units from the centre to the nearest edge.
constexpr float kZoomMin = 0.2f, kZoomMax = 8.0f;

// A view's direction and zoom: as the Game View sees it (follow) until the user turns it; then fixed in the world
// (right, up: the screen's directions in the world) until "Back to the game's view".
struct Look {
    bool follow = true;
    V3 right{1, 0, 0}, up{0, 1, 0};
    float zoom = 1.0f;
    V3 pan{0, 0, 0};  // where the view's centre is, from the ball's centre (world units): a right or middle drag moves it
};

// One Force analysis window's own settings and view. The Compare window's views turn together (linked, one look)
// or each on its own (its record's look, by name, made from the shared one when the views are unlinked).
struct Pane {
    bool shown[kTermCount] = {true, true, true, true, true, true, true, true};
    float scale = 0.2f;  // arrow length in units per u/s² of acceleration (the ball's radius is 2 units)
    bool spin = true;    // the rotation drawn
    bool joints = true;  // a body's joints drawn
    Along along = Along::all;
    float heading = 0, tilt = 0;  // the custom axis: its horizontal direction (0 = +z, 90 = +x) and angle above level, deg
    Look look;
    bool linked = true;
    std::map<std::string, Look> own;
    int active = 0;         // the Compare view last clicked: the zoom slider's and the view cube's when unlinked
    bool dragging = false;  // a view's own drag (not the cube's) goes on
    float controls_h = 0;   // the controls' height when last drawn (0: not yet)
    // What the window analyses: the player ball (0), or a body picked in the picture (the Game View's, in the Compare
    // workspace the Compare picture's: its render engine's object id and name); fit: the zoom is fitted to its shape
    // once that has come.
    uint32_t target = 0;
    std::string target_name;
    bool fit = false;
    // its last report with a body in it, by view (the Compare window's: the record's name; the Edit window's: ""):
    // shown (with its frame) while no new one comes (a preview, a picture on its way)
    std::map<std::string, bts_view_body> last;
};


struct State {
    Pane panes[win::kForceWindows];
    Pane compare;                           // the Compare workspace's window: one view for every record, turned together
    std::map<std::string, Mesh> meshes;     // by level data and ball name
    std::map<const bts_level*, Partners> partners;
    int moved_frame = -1;  // the UI frame in which a view cube last turned a view (it eases over several frames)
} g;

// The terms a pane lists: a body (target set) has no keys, and its contact term is not split; and their names.
bool listed_term(const Pane& pane, int t) {
    const std::string id = kTerms[t].id;
    return !(pane.target && (id == "keys" || id == "normal" || id == "friction"));
}
const Term& term_of(const Pane& pane, int t) {
    if (pane.target)
        for (const Term& bt : kBodyTerms)
            if (std::string(kTerms[t].id) == bt.id) return bt;
    return kTerms[t];
}

// The ball's mesh in the level blob (BTS_MESH_BALL, named as the ball), its edges once each.
const Mesh* mesh_of(App& app, bts_record_id record, const std::string& ball) {
    const bts_level* data = app.level_data(record);
    const std::string key = std::to_string(reinterpret_cast<uintptr_t>(data)) + "/" + ball;
    if (auto it = g.meshes.find(key); it != g.meshes.end()) return it->second.v.empty() ? nullptr : &it->second;
    if (!data) return nullptr;
    if (g.meshes.size() > 16) g.meshes.clear();
    Mesh& mesh = g.meshes[key];
    mesh.key = key;
    bts_level_info info{};
    bts_level_info_get(data, &info);
    for (uint32_t m = 0; m < info.mesh_count; ++m) {
        bts_mesh_view mv{};
        if (bts_level_mesh_at(data, m, &mv) != BTS_OK || mv.mesh.mesh_class != BTS_MESH_BALL) continue;
        const char* name = bts_level_name(data, mv.mesh.name);
        if (!name || ball != name) continue;
        mesh.v.assign(mv.vertices, mv.vertices + size_t(mv.mesh.vertex_count) * 3);
        std::set<std::pair<uint32_t, uint32_t>> seen;
        for (uint32_t t = 0; t < mv.mesh.triangle_count; ++t)
            for (int k = 0; k < 3; ++k) {
                uint32_t a = mv.triangles[size_t(t) * 3 + size_t(k)], b = mv.triangles[size_t(t) * 3 + size_t((k + 1) % 3)];
                if (a > b) std::swap(a, b);
                if (seen.insert({a, b}).second) mesh.edges.push_back({a, b});
            }
        break;
    }
    return mesh.v.empty() ? nullptr : &mesh;
}

// A view: a projection of world offsets from the ball's centre onto the canvas.
struct View {
    ImVec2 c;          // the centre on the screen
    double s = 1;      // pixels per unit
    V3 right, up;      // the world directions of the screen's x and y (up = the screen's up)
    V3 pan;            // the world point at the centre, from the ball's centre
    ImVec2 at(const V3& q) const {
        const V3 p{q.x - pan.x, q.y - pan.y, q.z - pan.z};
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

// The collision meshes the view reaches: every level mesh of a floor, a rail or a stopper (the static objects of the
// physics groups, and the finish platform) with a triangle whose bounding box comes within reach of the centre along
// each axis, relative to the centre; those of the objects a contact of r touches go to touched, the rest to others.
// Mechanisms' parts move and have no level mesh: only their collision piece is drawn, when touched.
void near_meshes(const bts_level* data, const bts_trace_record& r, double reach, std::vector<Tri>& others,
                 std::vector<Tri>& touched) {
    if (!data) return;
    if (!g.partners.count(data) && g.partners.size() > 4) g.partners.clear();
    Partners& pt = g.partners[data];
    if (pt.data != data) {
        pt = Partners{};
        pt.data = data;
        bts_level_info info{};
        bts_level_info_get(data, &info);
        for (uint32_t m = 0; m < info.mesh_count; ++m) {
            bts_mesh_view mv{};
            if (bts_level_mesh_at(data, m, &mv) != BTS_OK || mv.mesh.mesh_class == BTS_MESH_BALL ||
                mv.mesh.mesh_class == BTS_MESH_DEATH_ZONE || !mv.mesh.vertex_count)
                continue;
            pt.meshes[mv.mesh.name].push_back(m);
            Partners::Box b{m, mv.mesh.name, {1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
            for (uint32_t v = 0; v < mv.mesh.vertex_count; ++v)
                for (int a = 0; a < 3; ++a) {
                    b.lo[a] = std::min(b.lo[a], mv.vertices[size_t(v) * 3 + size_t(a)]);
                    b.hi[a] = std::max(b.hi[a], mv.vertices[size_t(v) * 3 + size_t(a)]);
                }
            pt.boxes.push_back(b);
        }
    }
    const double c[3] = {r.ball_matrix[9], r.ball_matrix[10], r.ball_matrix[11]};
    for (const Partners::Box& b : pt.boxes) {
        bool near = true;
        for (int a = 0; a < 3; ++a) near &= b.lo[a] - c[a] <= reach && b.hi[a] - c[a] >= -reach;
        if (!near) continue;
        bool contacted = false;
        for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) contacted |= r.contacts[i].other == b.name;
        std::vector<Tri>& out = contacted ? touched : others;
        bts_mesh_view mv{};
        if (bts_level_mesh_at(data, b.mesh, &mv) != BTS_OK) continue;
        for (uint32_t t = 0; t < mv.mesh.triangle_count; ++t) {
            Tri tri;
            double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
            for (int k = 0; k < 3; ++k) {
                const float* p = mv.vertices + size_t(mv.triangles[size_t(t) * 3 + size_t(k)]) * 3;
                tri[size_t(k)] = V3{p[0] - c[0], p[1] - c[1], p[2] - c[2]};
                const double q[3] = {tri[size_t(k)].x, tri[size_t(k)].y, tri[size_t(k)].z};
                for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], q[a]), hi[a] = std::max(hi[a], q[a]);
            }
            bool in = true;
            for (int a = 0; a < 3; ++a) in &= lo[a] <= reach && hi[a] >= -reach;
            if (in) out.push_back(tri);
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

// The axis a pane's terms are taken along (false: every direction, the terms whole).
bool along_axis(Along along, float heading, float tilt, double u[3]) {
    const double h = heading * std::numbers::pi / 180, t = tilt * std::numbers::pi / 180;
    switch (along) {
        case Along::x: u[0] = 1, u[1] = 0, u[2] = 0; return true;
        case Along::y: u[0] = 0, u[1] = 1, u[2] = 0; return true;
        case Along::z: u[0] = 0, u[1] = 0, u[2] = 1; return true;
        case Along::custom: u[0] = std::sin(h) * std::cos(t), u[1] = std::sin(t), u[2] = std::cos(h) * std::cos(t); return true;
        default: return false;
    }
}

// A term's value as shown: its size, or its component along u (null: every direction).
double term_value(const double a[3], const double* u) {
    return u ? a[0] * u[0] + a[1] * u[1] + a[2] * u[2] : magnitude(a);
}

// One view: the collision meshes around the ball, the contacts, the wire frame, the collision sphere of the wood and
// stone balls, the arrows. pieces: per stored contact, its collision piece (null where there is none); others,
// touched: the collision meshes the view reaches, of the objects the ball does not touch and of those it does
// (near_meshes).
// data: the level data the meshes came from; label_colour: the title's.
// A joint's kind, and the kind with its partner and limits (or a spring's length) on one short line.
const char* joint_kind(uint32_t kind) {
    switch (kind) {
        case BTS_JOINT_HINGE: return tr("Hinge", "铰链");
        case BTS_JOINT_BALL: return tr("Ball joint", "球铰");
        case BTS_JOINT_SLIDER: return tr("Slider", "滑轨");
        case BTS_JOINT_FIXED: return tr("Fixed", "固定");
        case BTS_JOINT_SPRING: return tr("Spring", "弹簧");
        default: return tr("Constraint", "约束");
    }
}
double joint_stretch(const bts_view_joint& j) {
    const double d[3] = {double(j.other[0]) - j.anchor[0], double(j.other[1]) - j.anchor[1], double(j.other[2]) - j.anchor[2]};
    return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}
std::string joint_line(const bts_view_joint& j) {
    char text[192];
    const std::string partner = j.partner[0] ? j.partner : tr("the world", "世界");
    std::snprintf(text, sizeof text, tr("%s to %s", "%s · 连 %s"), joint_kind(j.kind), partner.c_str());
    std::string out = text;
    constexpr double kDeg = 180.0 / std::numbers::pi;
    if (j.kind == BTS_JOINT_HINGE && (j.flags & BTS_JOINT_LIMITED))
        std::snprintf(text, sizeof text, tr(", limits %.0f°…%.0f°", " · 限位 %.0f°…%.0f°"), j.lower * kDeg, j.upper * kDeg), out += text;
    if (j.kind == BTS_JOINT_SLIDER && (j.flags & BTS_JOINT_LIMITED))
        std::snprintf(text, sizeof text, tr(", limits %.2f…%.2f u", " · 限位 %.2f…%.2f u"), j.lower, j.upper), out += text;
    if (j.kind == BTS_JOINT_SPRING)
        std::snprintf(text, sizeof text, tr(", %.2f u long (%.2f without force)", " · 长 %.2f u（不受力时 %.2f）"), joint_stretch(j),
                      j.rest_length),
            out += text;
    return out;
}

// A body's joints in a view, numbered as the joints line lists them: a hinge as a bar along its axis through its
// point, a slider as a double arrow along its direction, a ball joint as a dot, a fixed joint as a square, a spring as
// a zigzag between its ends; a constraint's point on the other body joined to its point on this one by a thin line
// when they lie apart (a slider's travel, a stretched joint).
void draw_joints(ImDrawList* dl, ImVec2 p0, ImVec2 size, const View& v, const bts_view_body& b, const V3& centre) {
    const float fs = ImGui::GetFontSize();
    const ImU32 col = ui::col::rgb(kJointColour), faint = ui::col::rgb(kJointColour, 120);
    dl->PushClipRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), true);
    for (uint32_t i = 0; i < b.joint_count && i < BTS_VIEW_BODY_JOINTS; ++i) {
        const bts_view_joint& j = b.joints[i];
        const V3 a{j.anchor[0] - centre.x, j.anchor[1] - centre.y, j.anchor[2] - centre.z};
        const V3 o{j.other[0] - centre.x, j.other[1] - centre.y, j.other[2] - centre.z};
        const ImVec2 sa = v.at(a), so = v.at(o);
        const float r = fs * 0.3f;
        if (j.kind == BTS_JOINT_SPRING) {  // a zigzag across the line between the ends
            const float dx = so.x - sa.x, dy = so.y - sa.y, len = std::sqrt(dx * dx + dy * dy);
            if (len > 1.0f) {
                constexpr int kTurns = 10;
                const float nx = -dy / len * fs * 0.3f, ny = dx / len * fs * 0.3f;
                ImVec2 pts[kTurns + 1];
                for (int t = 0; t <= kTurns; ++t) {
                    const float f = float(t) / kTurns, side = (t == 0 || t == kTurns) ? 0.0f : (t % 2 ? 1.0f : -1.0f);
                    pts[t] = ImVec2(sa.x + dx * f + nx * side, sa.y + dy * f + ny * side);
                }
                dl->AddPolyline(pts, kTurns + 1, col, 1.6f);
            }
            dl->AddCircle(so, r * 0.8f, col, 12, 1.5f);
            dl->AddCircleFilled(sa, r * 0.8f, col);
        } else {
            if (joint_stretch(j) > 0.02) dl->AddLine(sa, so, faint, 1.2f);
            const V3 ax{j.axis[0], j.axis[1], j.axis[2]};
            if (j.kind == BTS_JOINT_HINGE) {
                const double l = 1.5;
                dl->AddLine(v.at(V3{a.x - ax.x * l, a.y - ax.y * l, a.z - ax.z * l}), v.at(V3{a.x + ax.x * l, a.y + ax.y * l, a.z + ax.z * l}),
                            col, 3.0f);
                dl->AddCircle(sa, r, col, 16, 2.0f);
            } else if (j.kind == BTS_JOINT_SLIDER) {
                const double l = 3.0;
                const ImVec2 e0 = v.at(V3{a.x - ax.x * l, a.y - ax.y * l, a.z - ax.z * l}), e1 = v.at(V3{a.x + ax.x * l, a.y + ax.y * l, a.z + ax.z * l});
                arrow(dl, sa, e0, col, 1.8f);
                arrow(dl, sa, e1, col, 1.8f);
                dl->AddCircle(sa, r, col, 16, 2.0f);
            } else if (j.kind == BTS_JOINT_BALL) {
                dl->AddCircleFilled(sa, r, col);
            } else if (j.kind == BTS_JOINT_FIXED) {
                dl->AddRectFilled(ImVec2(sa.x - r, sa.y - r), ImVec2(sa.x + r, sa.y + r), col);
            } else {
                dl->AddCircle(sa, r, col, 16, 2.0f);
            }
        }
        char n[8];
        std::snprintf(n, sizeof n, "%u", i + 1);
        dl->AddText(ImVec2(sa.x + r + 2, sa.y - fs - 1), col, n);
    }
    dl->PopClipRect();
}

void draw_view(ImDrawList* dl, ImVec2 p0, ImVec2 size, const View& v, const char* label, uint32_t label_colour,
               const bts_level* data, const bts_trace_record& r, const bts_piece_view* const pieces[BTS_TRACE_CONTACTS],
               const std::vector<Tri>& others, const std::vector<Tri>& touched, const Mesh* mesh,
               const double acc[kTermCount][3], const bool on[kTermCount], double units_per_acc, const double spin[3],
               bool spin_on, const double* along) {
    const float fs = ImGui::GetFontSize();
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), ui::col::rgb(ui::col::well));
    dl->PushClipRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), true);
    const V3 centre{r.ball_matrix[9], r.ball_matrix[10], r.ball_matrix[11]};
    // surfaces, drawn first so the ball is in front of a floor seen from above: every collision mesh the view
    // reaches, faint, those of the touched objects a little brighter; over them the collision piece each contact
    // touches (the engine's convex block of the partner, placed by the contact's matrix) with the touched face or
    // edge brighter in its kind's colour; with neither a piece nor a level mesh (the 2002 engine and a piece not sent
    // yet, or a mechanism), a square of the plane through the contact point across its normal, 6 units wide
    for (const auto* list : {&others, &touched}) {
        const bool lit = list == &touched;
        for (const Tri& t : *list) {
            const ImVec2 a = v.at(t[0]), b = v.at(t[1]), d = v.at(t[2]);
            dl->AddTriangleFilled(a, b, d, ui::col::rgb(kSurface, lit ? 28 : 14));
            dl->AddTriangle(a, b, d, ui::col::rgb(kSurface, lit ? 110 : 55), 1.0f);
        }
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
                dl->AddTriangleFilled(pts[x[0]], pts[x[1]], pts[x[2]], ui::col::rgb(kSurface, 40));
            }
            for (uint32_t t = 0; t < pv->triangle_count; ++t) {
                const uint16_t* x = pv->triangles + size_t(t) * 3;
                dl->AddTriangle(pts[x[0]], pts[x[1]], pts[x[2]], ui::col::rgb(kSurface, 190), 1.2f);
            }
            const uint32_t kind_col = contact_colour(c.kind);
            if (tp.feature == BTS_PIECE_TRIANGLE) {
                const ImVec2 &a = pts[tp.index[0]], &b = pts[tp.index[1]], &d = pts[tp.index[2]];
                dl->AddTriangleFilled(a, b, d, ui::col::rgb(kind_col, 60));
                dl->AddTriangle(a, b, d, ui::col::rgb(kind_col, 230), 2.0f);
            } else if (tp.feature == BTS_PIECE_EDGE) {
                dl->AddLine(pts[tp.index[0]], pts[tp.index[1]], ui::col::rgb(kind_col, 230), 3.0f);
            }
            continue;
        }
        if (auto pt = g.partners.find(data); pt != g.partners.end() && pt->second.meshes.count(c.other))
            continue;  // its level mesh is drawn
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
    // the arrows: an acceleration of 1 u/s² is units_per_acc units long, drawn to the same scale as the ball. Along
    // one axis: the axis through the ball, faint, and each term's component as an arrow along it, the terms side by
    // side across it (a few pixels apart on the screen) so arrows on one line stay apart.
    const bool split = !std::isnan(acc[5][0]);  // support and friction known
    ImVec2 side(0, 0);
    if (along) {
        const V3 u{along[0], along[1], along[2]};
        const ImVec2 a = v.at(V3{-u.x * 6, -u.y * 6, -u.z * 6}), b = v.at(V3{u.x * 6, u.y * 6, u.z * 6});
        dl->AddLine(a, b, ui::col::rgb(ui::col::dim, 120), 1.0f);
        dl->AddText(ImVec2(b.x + 3, b.y - ImGui::GetFontSize() * 0.5f), ui::col::rgb(ui::col::dim), "+");
        const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy);
        if (len > 1) side = ImVec2(-dy / len * 4.0f, dx / len * 4.0f);
    }
    int lane = 0;
    for (int t = kTermCount - 1; t >= 0; --t) {
        if (!on[t] || std::isnan(acc[t][0])) continue;
        const std::string id = kTerms[t].id;
        if ((id == "contact" && split) || ((id == "normal" || id == "friction") && !split)) continue;
        if (id == "contact" && magnitude(acc[t]) < kNothing) continue;
        const double k = units_per_acc;
        V3 a{acc[t][0] * k, acc[t][1] * k, acc[t][2] * k};
        ImVec2 off(0, 0);
        if (along) {
            const double c = term_value(acc[t], along) * k;
            a = V3{along[0] * c, along[1] * c, along[2] * c};
            const float o = float(lane - 3);
            off = ImVec2(side.x * o, side.y * o);
            ++lane;
        }
        const ImVec2 from = v.at(V3{}), to = v.at(a);
        arrow(dl, ImVec2(from.x + off.x, from.y + off.y), ImVec2(to.x + off.x, to.y + off.y), ui::col::rgb(kTerms[t].colour),
              id == "total" ? 2.5f : 1.8f);
    }
    // the rotation: the axis through the ball, faint; over it a bar along the axis, as long as the spin each side of
    // the centre and with no arrowhead (it is not a force); and a ring around the axis just outside the ball whose
    // arrowhead shows which way the surface moves (the velocity omega x p of its points, so it reads right in the
    // game's left-handed world)
    const double rate = std::isnan(spin[0]) ? 0.0 : std::sqrt(spin[0] * spin[0] + spin[1] * spin[1] + spin[2] * spin[2]);
    if (spin_on && rate > 0.05) {
        const V3 axis{spin[0] / rate, spin[1] / rate, spin[2] / rate};
        const ImU32 col = ui::col::rgb(kSpinColour), faint = ui::col::rgb(kSpinColour, 110);
        dl->AddLine(v.at(V3{-axis.x * 2.8, -axis.y * 2.8, -axis.z * 2.8}), v.at(V3{axis.x * 2.8, axis.y * 2.8, axis.z * 2.8}),
                    faint, 1.2f);
        const V3 half{spin[0] * kSpinUnits, spin[1] * kSpinUnits, spin[2] * kSpinUnits};
        dl->AddLine(v.at(V3{-half.x, -half.y, -half.z}), v.at(half), col, 2.2f);
        V3 e1, e2;  // plane_axes gives e2 = axis x e1: along the ring, omega x p points the way the angle grows
        const float n[3] = {float(axis.x), float(axis.y), float(axis.z)};
        if (plane_axes(n, e1, e2)) {
            const double radius = 2.5;
            constexpr int kSteps = 40;
            ImVec2 pts[kSteps + 1];
            for (int k = 0; k <= kSteps; ++k) {
                const double a = 1.6 * std::numbers::pi * k / kSteps;
                pts[k] = v.at(V3{(e1.x * std::cos(a) + e2.x * std::sin(a)) * radius,
                                 (e1.y * std::cos(a) + e2.y * std::sin(a)) * radius,
                                 (e1.z * std::cos(a) + e2.z * std::sin(a)) * radius});
            }
            dl->AddPolyline(pts, kSteps + 1, col, 1.6f);
            arrow(dl, pts[kSteps - 3], pts[kSteps], col, 1.6f);
        }
    }
    // contact points on top of everything, in their kind's colour; what they touch is named once per kind under the
    // title, so points close together do not hide each other's names
    uint32_t kinds[BTS_TRACE_CONTACTS];
    int kind_count = 0;
    for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) {
        const bts_trace_contact& c = r.contacts[i];
        contact_mark(dl, v.at(V3{c.point[0] - centre.x, c.point[1] - centre.y, c.point[2] - centre.z}), fs * 0.42f,
                     contact_colour(c.kind));
        if (std::find(kinds, kinds + kind_count, c.kind) == kinds + kind_count) kinds[kind_count++] = c.kind;
    }
    dl->PopClipRect();
    dl->AddText(ImVec2(p0.x + fs * 0.4f, p0.y + fs * 0.3f), ui::col::rgb(label_colour), label);
    ImVec2 at(p0.x + fs * 0.4f, p0.y + fs * 1.6f);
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
        const ImVec2 e = v.at(V3{axis[a].x + v.pan.x, axis[a].y + v.pan.y, axis[a].z + v.pan.z}), d(e.x - v.c.x, e.y - v.c.y);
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
void turn(Look& p, float dx, float dy) {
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
void to_matrix(const Look& p, float length, float m[16]) {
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
void from_matrix(const float m[16], Look& p) {
    p.right = unit(V3{m[0], m[4], m[8]});
    p.up = unit(V3{m[1], m[5], m[9]});
}

// The next item on this line when its width fits, else on the next line (a wide font, a narrow window).
using ui::button_width;
using ui::same_line_if_fits;

// The terms a view draws as arrows (and the Compare views list): shown, known, and the contact term either whole or
// as support and friction, as the split allows.
bool drawn_term(const double acc[kTermCount][3], const bool on[kTermCount], int t) {
    if (!on[t] || std::isnan(acc[t][0])) return false;
    const std::string id = kTerms[t].id;
    const bool parts = !std::isnan(acc[5][0]);  // support and friction known
    return !((id == "contact" && parts) || ((id == "normal" || id == "friction") && !parts));
}

// What one view shows: a record's ball at a frame.
struct Subject {
    bts_record_id record = 0;  // the level data and the ball's mesh are this record's
    bts_trace_record r{};
    double acc[kTermCount][3];
    double spin[3];            // the angular velocity, world axes, rad/s (the core's spin.x/y/z; NaN unknown)
    std::string name;          // the Compare workspace's views: the record's name (empty: the Edit window)
    uint32_t colour = ui::col::dim;
    bool ball = false;         // a ball with physics at this frame
    // A picked body instead of the ball (Edit windows): its report (bts_view_body; flags 0 when none came), whether one
    // came with the Game View's picture, and its shape as a wire frame in its core's space.
    bool body = false;
    bool reported = false;
    bts_view_body report{};
    Mesh shape;
    int64_t frame = -1;  // the frame the view shows (the body's report may be of another: body_note)
    std::string absent;  // a body: why it is not drawn at this frame
};

// One view turned to another's direction (its zoom stays): fixed in the world, unless both show the same record's
// frame and the other follows the game camera (the Edit windows), when it follows too.
void turn_to(Look& to, const Look& from, bool same_record) {
    to.follow = same_record && from.follow;
    to.right = from.right, to.up = from.up;
}

// A view's right-click menu: back to the game's view; in the Compare window (unlinked) this view to another record's
// direction or the others to this one's; in an Edit window, to another open Force analysis window's direction.
void view_menu(Pane& pane, Look& look, const std::vector<Subject>& subs, int k, bool compare, bool apart, int index) {
    // a right click opens it; a right drag moves the view instead
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
        io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < io.MouseDragThreshold * io.MouseDragThreshold)
        ImGui::OpenPopup("##view_menu");
    if (!ImGui::BeginPopup("##view_menu")) return;
    const bool moved = look.pan.x != 0 || look.pan.y != 0 || look.pan.z != 0;
    if (ImGui::MenuItem(tr("Back to the game's view", "回到游戏视角"), nullptr, false, !(look.follow && look.zoom == 1.0f && !moved)))
        look = Look{};
    const char* to_label = tr("Turn to the view of", "转到这个视图的视角");
    if (compare) {
        const auto own = [&](size_t j) -> Look& { return pane.own.try_emplace(subs[j].name, pane.look).first->second; };
        if (ImGui::MenuItem(tr("Turn the other views to this one", "其他视图转到这个视角"), nullptr, false, apart))
            for (size_t j = 0; j < subs.size(); ++j)
                if (int(j) != k) turn_to(own(j), look, false);
        if (ImGui::BeginMenu(to_label, apart)) {
            for (size_t j = 0; j < subs.size(); ++j)
                if (int(j) != k && ImGui::MenuItem(subs[j].name.c_str())) turn_to(look, own(j), false);
            ImGui::EndMenu();
        }
        if (!apart && subs.size() > 1)
            ImGui::TextDisabled("%s", tr("The views turn together (Turn together).", "视图正在联动旋转（联动旋转）。"));
    } else {
        bool any = false;
        for (int j = 0; j < win::kForceWindows; ++j) any = any || (j != index && shell::window_open(win::force_window_id(j)));
        if (ImGui::BeginMenu(to_label, any)) {
            for (int j = 0; j < win::kForceWindows; ++j) {
                if (j == index || !shell::window_open(win::force_window_id(j))) continue;
                const std::string name = j == 0 ? std::string(tr("Force analysis", "受力分析"))
                                                : std::string(tr("Force analysis", "受力分析")) + " " + std::to_string(j + 1);
                if (ImGui::MenuItem(name.c_str())) turn_to(look, g.panes[j].look, true);
            }
            ImGui::EndMenu();
        }
    }
    ImGui::EndPopup();
}

// The object line: the aim button (pick a mechanism in the Game View's picture, the Compare picture for the Compare
// window (index -1); again: cancel), what the window analyses, and the button back to the player ball. While picking it
// says so.
void target_row(App& app, Pane& pane, int index) {
    const float fs = ImGui::GetFontSize();
    const bool compare = index < 0;
    const bool picking = compare ? win::compare_view_picking() : win::game_view_picking() == index;
    std::string why;
    const bool can = compare ? win::compare_view_can_pick(app, &why) : win::game_view_can_pick(app, &why);
    bool hovered = false;
    const bool clicked = ui::aim_button("##aim", picking, can, &hovered);
    if (clicked) compare ? win::compare_view_pick_start(app) : win::game_view_pick_start(app, index);
    if (hovered)
        ui::tip(!can && !picking ? why.c_str()
                : compare ? tr("Pick a mechanism: click this, then a mechanism in the Game View's picture (playback stops; "
                               "Esc or this button again cancels). Every view then shows that body's forces in its record "
                               "instead of the ball's.",
                               "点选机关：先点这个按钮，再在游戏画面里点一个机关（播放会暂停；按 Esc 或再点这个按钮取消）。"
                               "之后每个视图显示那个物体在各自记录里的受力，而不是球的。")
                          : tr("Pick a mechanism: click this, then a mechanism in the Game View's picture (playback stops; "
                               "Esc or this button again cancels). This window then shows that body's forces instead of "
                               "the ball's.",
                               "点选机关：先点这个按钮，再在游戏画面里点一个机关（播放会暂停；按 Esc 或再点这个按钮取消）。"
                               "之后这个窗口显示那个物体的受力，而不是球的。"));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (picking) {
        const std::string& note = compare ? win::compare_view_pick_note() : win::game_view_pick_note();
        ImGui::TextColored(ui::col::vec(ui::col::warn), "%s", note.empty() ? tr("Click a mechanism in the Game View · Esc cancels", "在游戏画面里点一个机关 · Esc 取消")
                                                                         : note.c_str());
    } else if (pane.target) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Analysing", "分析对象"));
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", pane.target_name.c_str());
        ui::tip(compare ? tr("A body picked in the Game View's picture. In each record its forces come from a render engine "
                             "that replays that record (x87-soft physics, also where the compared trace is the original "
                             "game's or the 2002 physics'), at the frame the record shows.",
                             "在游戏画面里点选的物体。每条记录里它的受力来自一个重放这条记录的渲染引擎（x87-soft 物理，"
                             "对比的轨迹来自原版游戏或 2002 物理时也是），取这条记录当前显示的那一帧。")
                        : tr("A body picked in the Game View's picture. Its forces come from the Game View's render engine (x87-soft "
                             "physics), with each picture it draws.",
                             "在游戏画面里点选的物体。它的受力来自游戏画面的渲染引擎（x87-soft 物理），随它画出的每一帧画面更新。"));
        const char* back = tr("Player ball", "玩家球");
        ImGui::SameLine(0, fs * 0.8f);
        if (ImGui::SmallButton(back)) win::force_set_target(app, index, 0, "");
        ui::tip(tr("Analyse the player ball again.", "重新分析玩家球。"));
    } else {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Analysing", "分析对象"));
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", tr("the player ball", "玩家球"));
    }
}

// The status line of a picked body: at rest, the frame its values are of, what is not known.
std::string body_note(const Subject& s) {
    const bts_view_body& b = s.report;
    char text[192] = "";
    if (b.frame != s.frame)
        std::snprintf(text, sizeof text, tr("The values are of frame %lld, the Game View's picture. ", "数值是第 %lld 帧的（游戏画面的画面）。"),
                      static_cast<long long>(b.frame));
    std::string out = text;
    if (!(b.flags & BTS_BODY_MOVABLE)) out += tr("This body never moves.", "这个物体不会动。");
    else if (b.flags & BTS_BODY_ASLEEP) out += tr("At rest: the physics has put it to sleep.", "静止：物理引擎已让它休眠。");
    else if (!(b.flags & BTS_BODY_TOTAL))
        out += tr("Its speed at the PSI before is not known yet (a jump): the total and the rest come with the next PSI.",
                  "还不知道它在上一个物理步的速度（刚跳转过）：合力和其余各项从下一个物理步起才有。");
    else if (!(b.flags & BTS_BODY_SPLIT))
        out += tr("This frame ran more than one PSI: damping and contacts cannot be told apart.",
                  "这一帧执行了不止一个物理步：阻尼和接触无法分开。");
    return out;
}

// The views of one window: the Edit window's one subject, or the Compare window's records side by side (the
// reference first), turned and zoomed together by the pane or, unlinked, each on its own. compare: no other window to
// open, and each view lists its terms' sizes (the legend only switches them).
void force_window(App& app, Pane& pane, const std::vector<Subject>& subs, bool compare, int index) {
    const float fs = ImGui::GetFontSize();
    const ImGuiID dock_here = ImGui::GetWindowDockID();  // (read here: the controls may be drawn in a popup)
    const int n = int(subs.size());
    const bool apart = compare && !pane.linked && n > 1;  // each view its own look
    pane.active = std::clamp(pane.active, 0, std::max(0, n - 1));
    const auto look_of = [&](int k) -> Look& {
        if (!apart) return pane.look;
        auto [it, made] = pane.own.try_emplace(subs[size_t(k)].name, pane.look);
        return it->second;
    };
    // The window's object: the player ball, or a body picked in the picture (the aim button), one line always there,
    // whatever it says.
    const Subject* first = subs.empty() ? nullptr : &subs.front();
    target_row(app, pane, index);
    const Subject* lead = nullptr;  // the first with a ball: the legend's values, the status, the view to follow
    for (const Subject& s : subs)
        if (s.ball && !lead) lead = &s;
    if (!lead) {
        ui::note(first && first->body ? first->absent.c_str() : tr("No ball at this frame.", "这一帧没有球。"));
        return;
    }
    // A body's zoom fitted to its shape once it has come (the core's centre is the view's centre).
    if (lead->body && pane.fit && !lead->shape.v.empty()) {
        double reach = 0;
        for (size_t i = 0; i + 2 < lead->shape.v.size(); i += 3)
            reach = std::max(reach, std::sqrt(double(lead->shape.v[i]) * lead->shape.v[i] + double(lead->shape.v[i + 1]) * lead->shape.v[i + 1] +
                                              double(lead->shape.v[i + 2]) * lead->shape.v[i + 2]));
        if (reach > 0.1) pane.look.zoom = std::clamp(float(7.0 / (reach * 1.3)), kZoomMin, kZoomMax);
        pane.fit = false;
    }
    const double(&acc)[kTermCount][3] = lead->acc;
    double axis[3];
    const double* along = along_axis(pane.along, pane.heading, pane.tilt, axis) ? axis : nullptr;

    // The controls: the legend, the direction, the arrows' length (under the Forces node), a body's joints (under the
    // Joints node), then the view's buttons. They flow along the lines the window's width allows; in a low window the
    // user folds the nodes to give the views room, and what does not fit scrolls.
    const auto terms_controls = [&] {
    // Under a node that folds (open at first): the legend, the direction and the arrows' length.
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    const bool forces_open = ImGui::TreeNodeEx("##fa_forces", ImGuiTreeNodeFlags_NoTreePushOnOpen, "%s", tr("Forces", "受力"));
    if (!forces_open) return;
    // The legend: a chip per term and one for the spin, each a swatch (filled while its arrow shows), the name and,
    // in the Edit window, the value in a fixed-width slot; the chips flow along the lines the window's width allows.
    // Their widths come from the names and a fixed value slot alone, so nothing moves as the values change.
    const float sw = fs * 0.62f, pad = fs * 0.35f, value_w = compare ? 0.0f : ui::font_mono()->CalcTextSizeA(fs, 1e9f, 0, ui::game_seconds() ? "-0000.0" : "-000.0").x;
    const auto chip = [&](int id, const char* name, uint32_t colour, bool& on, bool faint, const char* value,
                          const char* tip_en, const char* tip_zh) {
        const float name_w = ImGui::CalcTextSize(name).x;
        const float w = pad + sw + pad * 0.8f + name_w + (compare ? 0.0f : pad + value_w) + pad, h = ImGui::GetFrameHeight();
        if (id > 0) same_line_if_fits(w, fs * 0.25f);
        ImGui::PushID(id);
        if (ImGui::InvisibleButton("##chip", ImVec2(w, h))) on = !on;
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        if (hovered) dl->AddRectFilled(a, b, ui::col::rgb(ui::col::field), 4.0f);
        const float cy = (a.y + b.y) * 0.5f;
        const ImVec2 s0(a.x + pad, cy - sw * 0.5f), s1(a.x + pad + sw, cy + sw * 0.5f);
        if (on) dl->AddRectFilled(s0, s1, ui::col::rgb(colour), 2.0f);
        else dl->AddRect(s0, s1, ui::col::rgb(colour, 160), 2.0f, 1.5f);
        const uint32_t text_colour = !on ? ui::col::faint : faint ? ui::col::dim : colour;
        dl->AddText(ImVec2(s1.x + pad * 0.8f, cy - fs * 0.5f), ui::col::rgb(text_colour), name);
        if (!compare)
            dl->AddText(ui::font_mono(), fs, ImVec2(b.x - pad - ui::font_mono()->CalcTextSizeA(fs, 1e9f, 0, value).x, cy - fs * 0.5f),
                        ui::col::rgb(text_colour), value);
        if (hovered) ui::tip(tr(tip_en, tip_zh));
    };
    for (int t = 0; t < kTermCount; ++t) {
        const std::string id = kTerms[t].id;
        // a body has no keys, and its contact term is not split
        if (!listed_term(pane, t)) continue;
        const double* a = acc[t];
        const bool none = !compare && (std::isnan(a[0]) || (id == "contact" && magnitude(a) < kNothing));
        char value[32] = "–";
        if (!compare && !none) std::snprintf(value, sizeof value, along ? "%+.1f" : "%.1f", ui::per_s2(term_value(a, along)));
        const Term& term = term_of(pane, t);
        chip(t, tr(term.en, term.zh), term.colour, pane.shown[t], none, value, term.tip_en, term.tip_zh);
    }
    {
        const double* w = lead->spin;
        const double size = std::isnan(w[0]) ? std::nan("") : std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        char value[32] = "–";
        if (!compare && !std::isnan(size)) std::snprintf(value, sizeof value, "%.1f", ui::per_s(size));
        if (ui::game_seconds())
            chip(kTermCount, tr("Spin", "旋转"), kSpinColour, pane.spin, std::isnan(size), value,
                 "The ball's rotation in rad/s (radians per game second): the faint line is its axis; the bright bar along "
                 "it is as long as the spin, 0.25 u each side of the centre per rad/s; the ring's arrowhead shows which "
                 "way the ball's surface turns. A wood or stone ball rolling without slipping turns at its speed / 2. A "
                 "click shows or hides them.",
                 "球的旋转，单位 rad/s（弧度每游戏秒）：淡色的线是转轴；沿转轴的亮色线段长度表示转速，每 rad/s 在球心两侧"
                 "各画 0.25 u；圆环上的箭头表示球面朝哪个方向转。木球或石球不打滑地滚动时，转速等于速度 / 2。点击显示或隐藏。");
        else
            chip(kTermCount, tr("Spin", "旋转"), kSpinColour, pane.spin, std::isnan(size), value,
                 "The ball's rotation in rad/s (radians per physics second): the faint line is its axis; the bright bar "
                 "along it is as long as the spin, 0.5 u each side of the centre per rad/s; the ring's arrowhead shows "
                 "which way the ball's surface turns. A wood or stone ball rolling without slipping turns at its speed / "
                 "2. A click shows or hides them.",
                 "球的旋转，单位 rad/s（弧度每物理秒）：淡色的线是转轴；沿转轴的亮色线段长度表示转速，每 rad/s 在球心两侧"
                 "各画 0.5 u；圆环上的箭头表示球面朝哪个方向转。木球或石球不打滑地滚动时，转速等于速度 / 2。点击显示或隐藏。");
    }
    // Which direction the terms are shown in: whole, or along x, y, z or an axis of the user's.
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Direction", "方向"));
        ImGui::SameLine();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(fs * 0.15f, 0));
        static const char* const names_en[] = {"All", "x", "y (up)", "z", "Custom"};
        static const char* const names_zh[] = {"全部", "x", "y（向上）", "z", "自定义"};
        for (int i = 0; i < 5; ++i) {
            if (i) ImGui::SameLine();
            if (ui::toggle_button(tr(names_en[i], names_zh[i]), int(pane.along) == i, ui::Toggle::quiet)) pane.along = Along(i);
        }
        ImGui::PopStyleVar();
        ui::tip(tr("All: every term whole, its arrow and its size. x, y, z or Custom: each term's component along that "
                   "axis, its size times the cosine of its angle to the axis, + along the axis and - against it; the "
                   "arrows lie along the axis (drawn through the ball, faint, + at its positive end), side by side.",
                   "全部：每个力完整显示，箭头和大小。x、y、z 或自定义：每个力在这个轴上的分量，即大小乘以它和轴夹角的余弦，"
                   "顺着轴为 +，逆着为 -；箭头都画在轴上（淡色线穿过球，+ 标在正方向一端），并排摆开。"));
        if (pane.along == Along::custom) {
            ImGui::SetNextItemWidth(fs * 10);
            ImGui::SliderFloat("##along_heading", &pane.heading, 0.0f, 360.0f, tr("heading %.0f°", "水平方向 %.0f°"));
            ui::tip(tr("The axis's horizontal direction, as the dashboard's Heading: 0° = +z, 90° = +x.",
                       "轴的水平方向，和仪表盘的“朝向”一样：0° = +z，90° = +x。"));
            same_line_if_fits(fs * 10);
            ImGui::SetNextItemWidth(fs * 10);
            ImGui::SliderFloat("##along_tilt", &pane.tilt, -90.0f, 90.0f, tr("tilt %+.0f°", "仰角 %+.0f°"));
            ui::tip(tr("How far the axis points above (+) or below (-) the horizontal; ±90° is straight up or down.",
                       "轴比水平面高（+）或低（-）多少度；±90° 是竖直向上或向下。"));
        }
    }
    same_line_if_fits(fs * 13, fs);
    ImGui::SetNextItemWidth(fs * 13);
    // pane.scale is per u/s² per physics second; the label names the length of 1 u/s² in the time unit
    char arrow_label[96];
    std::snprintf(arrow_label, sizeof arrow_label, tr("Arrows: 1 u/s² is %.3g u long", "箭头：1 u/s² 画成 %.3g u 长"),
                  pane.scale / ui::per_s2(1.0));
    ImGui::SliderFloat("##arrow_scale", &pane.scale, 0.01f, 0.8f, arrow_label, ImGuiSliderFlags_Logarithmic);
    ui::tip(ui::game_seconds()
                ? tr("How long the arrows are drawn, in the views' own units (the ball's radius is 2 u); the values do "
                     "not change. The values are in u/s², per game second (as the speed).",
                     "箭头画多长，用和视图相同的长度单位（球的半径是 2 u）；不改变数值。数值的单位是 u/s²，按游戏秒计（和速度一样）。")
                : tr("How long the arrows are drawn, in the views' own units (the ball's radius is 2 u); the values do "
                     "not change. The values are in u/s², per physics second (as the speed).",
                     "箭头画多长，用和视图相同的长度单位（球的半径是 2 u）；不改变数值。数值的单位是 u/s²，按物理秒计（和速度一样）。"));
    };
    // A body's joints (while a body is analysed): a node that folds (open at first), with whether the views draw them,
    // and a node per joint, numbered as the views draw them, folded at first, its details inside.
    const auto joints_controls = [&] {
        if (!pane.target) return;
        const bts_view_body& b = lead->report;
        const uint32_t total = lead->body ? b.joint_total : 0;
        const ImVec4 orange = ui::col::vec(kJointColour);
        ImGui::SetNextItemOpen(true, ImGuiCond_Once);
        ImGui::PushStyleColor(ImGuiCol_Text, orange);
        const bool open = ImGui::TreeNodeEx("##fa_joints", 0, tr("Joints (%u)", "约束（%u）"), total);
        ImGui::PopStyleColor();
        ui::tip(tr("What holds the body: the constraints and springs of the physics (Set Physics Hinge, Ball Joint, Slider, "
                   "Spring). A click on one shows its details. Their pull is in Contacts and joints.",
                   "固定这个物体的东西：物理引擎里的约束和弹簧（Set Physics Hinge、Ball Joint、Slider、Spring）。点开一项可以看它的"
                   "详情。它们的作用力算在“接触与约束”里。"));
        ImGui::SameLine(0, fs);
        ImGui::Checkbox(tr("Draw in the views", "在视图中画出"), &pane.joints);
        ui::tip(tr("Each joint drawn with its number: a hinge as a bar along its axis, a slider as a double arrow along its "
                   "direction, a ball joint as a dot, a fixed joint as a square, a spring as a zigzag between its ends; a "
                   "thin line joins a joint's point on the other body when it lies apart.",
                   "每个约束都画出来并标上编号：铰链画成沿转轴的粗线，滑轨画成沿滑动方向的双向箭头，球铰画成圆点，固定约束画成"
                   "方块，弹簧画成两端之间的折线；约束在另一个物体上的点和这个物体上的点分开时，用细线连起来。"));
        if (!open) return;
        if (!total) ImGui::TextDisabled("%s", tr("None.", "没有。"));
        for (uint32_t i = 0; i < total && i < b.joint_count && i < BTS_VIEW_BODY_JOINTS; ++i) {
            const bts_view_joint& j = b.joints[i];
            ImGui::PushStyleColor(ImGuiCol_Text, orange);
            const bool jo = ImGui::TreeNodeEx(reinterpret_cast<void*>(intptr_t(i)), 0, "%u  %s", i + 1, joint_line(j).c_str());
            ImGui::PopStyleColor();
            if (!jo) continue;
            const ImVec4 dim = ui::col::vec(ui::col::dim);
            ImGui::TextColored(dim, tr("at %.2f %.2f %.2f", "位置 %.2f %.2f %.2f"), j.anchor[0], j.anchor[1], j.anchor[2]);
            if (j.kind == BTS_JOINT_HINGE || j.kind == BTS_JOINT_SLIDER)
                ImGui::TextColored(dim, "%s %.3f %.3f %.3f", j.kind == BTS_JOINT_HINGE ? tr("axis", "转轴") : tr("direction", "方向"),
                                   j.axis[0], j.axis[1], j.axis[2]);
            if (j.kind == BTS_JOINT_SPRING)
                ImGui::TextColored(dim, tr("other end %.2f %.2f %.2f, constant %.2f, damping %.2f", "另一端 %.2f %.2f %.2f，系数 %.2f，阻尼 %.2f"),
                                   j.other[0], j.other[1], j.other[2], j.constant, j.damping);
            else if (joint_stretch(j) > 0.02)
                ImGui::TextColored(dim, tr("its point on the other body %.2f %.2f %.2f, %.2f u away", "它在另一个物体上的点 %.2f %.2f %.2f，相距 %.2f u"),
                                   j.other[0], j.other[1], j.other[2], joint_stretch(j));
            ImGui::TreePop();
        }
        if (total > b.joint_count) ImGui::TextDisabled(tr("and %u more", "另有 %u 个"), total - b.joint_count);
        ImGui::TreePop();
    };
    // The view's buttons (on as many lines as the window needs), then one status line, always there (empty when there
    // is nothing to say), so the view does not move when it changes.
    std::vector<const Mesh*> meshes(subs.size(), nullptr);
    for (size_t k = 0; k < subs.size(); ++k) {
        const Subject& s = subs[k];
        if (s.body) {
            meshes[k] = s.shape.v.empty() ? nullptr : &s.shape;
            continue;
        }
        if (const bts_level* data = app.level_data(s.record); data && s.ball && s.r.ball_name != 0xFFFFFFFFu)
            if (const char* name = bts_level_name(data, s.r.ball_name)) meshes[k] = mesh_of(app, s.record, name);
    }
    const bool forces = (lead->r.flags & BTS_TF_FORCES) != 0;
    const std::string body_status = lead->body ? body_note(*lead) : std::string();
    const char* status = lead->body ? body_status.c_str() : !forces ? tr("This engine does not report the forces (the 2002 physics): only the total is shown.",
                                      "这个引擎不提供受力数据（2002 原版物理）：只显示合力。")
                         : std::isnan(acc[4][0]) && !std::isnan(acc[0][0])
                             ? tr("This frame ran more than one PSI: damping and contacts cannot be told apart.",
                                  "这一帧执行了不止一个物理步：阻尼和接触无法分开。")
                         : !meshes[size_t(lead - subs.data())] ? tr("No mesh of the ball from this engine: only the arrows are drawn.",
                                                                   "这个引擎没有提供球的模型：只画箭头。")
                                                               : "";
    const auto view_controls = [&] {
    bool all_back = true;
    for (int k = 0; k < (apart ? n : 1); ++k) {
        const Look& l = look_of(k);
        all_back = all_back && l.follow && l.zoom == 1.0f && l.pan.x == 0 && l.pan.y == 0 && l.pan.z == 0;
    }
    ImGui::BeginDisabled(all_back);
    if (ImGui::Button(tr("Back to the game's view", "回到游戏视角")))
        for (int k = 0; k < (apart ? n : 1); ++k) look_of(k) = Look{};
    ImGui::EndDisabled();
    ui::tip(compare ? tr("Every view follows its record's game camera again (linked: the first record's), at the first "
                         "zoom. A right click on a view does it for that view alone.",
                         "每个视图重新跟随各自记录的游戏摄像机（联动时跟随第一条记录的），缩放复原。在某个视图上右键可以只复原它。")
                    : tr("The view follows the Game View again (the game camera's direction), at the first zoom.",
                         "视图重新跟随游戏画面（游戏摄像机的方向），缩放复原。"));
    if (compare) {
        const char* label = tr("Turn together", "联动旋转");
        same_line_if_fits(ImGui::GetFrameHeight() + ImGui::CalcTextSize(label).x + fs);
        bool linked = pane.linked;
        if (ImGui::Checkbox(label, &linked)) {
            if (linked) pane.look = look_of(pane.active);  // they all take the view used last
            pane.own.clear();
            pane.linked = linked;
        }
        ui::tip(tr("On: the views turn and zoom together. Off: each view turns and zooms on its own (starting where they "
                   "are), with the view cube and the zoom on the view clicked last; a right click on a view turns it to "
                   "another's direction, or the others to its. Turned on again, all take the direction of the view "
                   "clicked last.",
                   "打开：所有视图一起旋转和缩放。关闭：每个视图各自旋转和缩放（从当前的视角开始），视角立方体和缩放作用于"
                   "最后点击的视图；在视图上右键可以把它转到另一个视图的视角，或把其他视图转到它的视角。重新打开时，所有视图"
                   "都转到最后点击的那个视图的视角。"));
    }
    if (!compare) {
        const char* another = tr("Another Force analysis window", "再开一个受力分析窗口");
        same_line_if_fits(button_width(another));
        int next = -1;
        for (int k = win::kForceWindows - 1; k > 0; --k)
            if (!shell::window_open(win::force_window_id(k))) next = k;
        ImGui::BeginDisabled(next < 0);
        if (ImGui::Button(another)) shell::open_window_beside(app, win::force_window_id(next), dock_here);
        ImGui::EndDisabled();
        ui::tip(tr("Opens one more Force analysis window, docked beside this one, with a view of its own (at most 4).",
                   "再打开一个受力分析窗口，停靠在这个窗口旁边，有自己的视角（最多 4 个）。"));
    }
    (void)index;
    same_line_if_fits(fs * 9);
    ImGui::SetNextItemWidth(fs * 9);
    ImGui::SliderFloat("##zoom", &look_of(pane.active).zoom, kZoomMin, kZoomMax, tr("Zoom %.2fx", "缩放 %.2fx"),
                       ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
    ui::tip(tr("How large the view draws the ball; the wheel over the view does the same. At 1x the nearest edge is 7 u "
               "from the ball's centre.",
               "视图把球画多大；在视图上滚动滚轮也一样。1x 时球心到最近的边是 7 u。"));
    };
    // The controls in a region of their own height, while that leaves the views 8 em (else as much as does, at least
    // two lines, and it scrolls): the Forces and Joints nodes fold to give the views more room. Its height is the
    // controls' as last drawn, so it changes only when they do (a node folded, another width).
    {
        const float avail = ImGui::GetContentRegionAvail().y, line = ImGui::GetFrameHeightWithSpacing();
        const float want = pane.controls_h > 0 ? pane.controls_h : avail;
        const float h = std::max(std::min(line * 2, avail), std::min(want, avail - fs * 8));
        ImGui::BeginChild("##fa_controls", ImVec2(0, h));
        terms_controls();
        joints_controls();
        view_controls();
        pane.controls_h = ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y;
        ImGui::EndChild();
    }
    ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", status);

    // The views side by side, each turned by dragging and zoomed by the wheel; ImGuizmo's view cube in the last one's
    // corner. They share the pane, so they turn together; following, they look as the first record's game camera.
    const ImVec2 size = ImGui::GetContentRegionAvail();
    const float gap = n > 1 ? fs * 0.4f : 0.0f;
    // The Compare views list their terms' sizes under them, one a line (the legend above only switches them).
    // A row for every switched-on term and the spin, whether the frame has a value or not ("–"), so the rows and the
    // views above them keep their place from frame to frame (the contact term splits only with one contact, and a
    // frame of two PSIs has no damping or contact).
    int lines = 0;
    if (compare) {
        for (int t = 0; t < kTermCount; ++t) lines += pane.shown[t] && listed_term(pane, t);
        lines += pane.spin;
    }
    // (left out when it would leave the views less than 8 em: the legend's popup and the tooltips still give them)
    const float line_h = ImGui::GetTextLineHeight();
    float list_h = lines ? line_h * float(lines) + fs * 0.4f : 0.0f;
    const bool list = list_h > 0 && size.y - list_h >= fs * 8;
    if (!list) list_h = 0;
    const ImVec2 one((size.x - gap * float(n - 1)) / float(n), size.y - list_h);
    if (one.x < fs * 4 || one.y < fs * 4) {  // too little room for a view: say how to make some
        ImGui::TextDisabled("%s", tr("No room for the view: fold Forces or Joints above, or make the window larger.",
                                     "放不下视图：可以折叠上面的“受力”或“约束”，或者把窗口拉大。"));
        return;
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    // the view cube: in the last view, or unlinked in the view clicked last (it turns that one)
    const int cube_view = apart ? pane.active : n - 1;
    const ImVec2 last(origin.x + (one.x + gap) * float(cube_view), origin.y);
    const float side = std::min(fs * 6.0f, std::min(one.x, one.y) * 0.35f);
    const ImVec2 cube(last.x + one.x - side - fs * 0.3f, last.y + fs * 0.3f);
    // the cube takes the clicks on it: the views' own drag is off there (not while a drag goes on)
    const bool on_cube = ImGui::IsMouseHoveringRect(cube, ImVec2(cube.x + side, cube.y + side)) && !pane.dragging;
    // following: linked, as the first record's game camera; unlinked, each as its own record's
    for (int k = 0; k < (apart ? n : 1); ++k)
        if (Look& l = look_of(k); l.follow && (apart ? subs[size_t(k)].ball : true))
            front_axes(apart ? subs[size_t(k)].r : lead->r, l.right, l.up);
    const ImGuiIO& io = ImGui::GetIO();
    bool dragging = false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int k = 0; k < n; ++k) {
        const Subject& s = subs[size_t(k)];
        const ImVec2 p0(origin.x + (one.x + gap) * float(k), origin.y);
        ImGui::SetCursorScreenPos(p0);
        Look& look = look_of(k);
        ImGui::PushID(k);
        if (on_cube) ImGui::BeginDisabled();
        ImGui::InvisibleButton("##view", one,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        if (on_cube) ImGui::EndDisabled();
        if (ImGui::IsItemActivated()) pane.active = k;
        const double px_unit = std::min(one.x, one.y) / 2.0 / 7.0 * look.zoom;  // as view.s below
        const bool move = ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
                          (ImGui::IsMouseDown(ImGuiMouseButton_Left) && io.KeyShift);
        if (ImGui::IsItemActive() && (move || ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
            dragging = true;
            if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) {
                if (move) {  // the view moves with the mouse: the point under it stays under it
                    const double kx = io.MouseDelta.x / px_unit, ky = io.MouseDelta.y / px_unit;
                    look.pan = V3{look.pan.x - look.right.x * kx + look.up.x * ky, look.pan.y - look.right.y * kx + look.up.y * ky,
                                  look.pan.z - look.right.z * kx + look.up.z * ky};
                } else {
                    look.follow = false;
                    turn(look, io.MouseDelta.x, io.MouseDelta.y);
                }
            }
        }
        if (ImGui::IsItemHovered() && io.MouseWheel != 0)
            look.zoom = std::clamp(look.zoom * std::pow(1.15f, io.MouseWheel), kZoomMin, kZoomMax);
        ui::tip(compare ? tr("Drag to turn the view about its centre, a right or middle drag (or Shift and a drag) to move it, "
                             "the wheel to zoom; the cube's faces, edges and corners turn it to look that way. Right click: "
                             "turn this view to another's direction, or the others to this one's.",
                             "拖动绕中心旋转视角，右键或中键拖动（或按住 Shift 拖动）平移，滚轮缩放；点击立方体的面、棱或角，"
                             "转到从那个方向看。右键单击：把这个视图转到另一个视图的视角，或把其他视图转到这个视角。")
                        : tr("Drag to turn the view about its centre, a right or middle drag (or Shift and a drag) to move it, "
                             "the wheel to zoom; the cube's faces, edges and corners turn it to look that way. Right click: "
                             "turn it to another Force analysis window's direction.",
                             "拖动绕中心旋转视角，右键或中键拖动（或按住 Shift 拖动）平移，滚轮缩放；点击右上角立方体的面、"
                             "棱或角，转到从那个方向看。右键单击：转到另一个受力分析窗口的视角。"));
        view_menu(pane, look, subs, k, compare, apart, index);
        ImGui::PopID();
        std::string label = !s.name.empty() ? s.name
                            : look.follow ? tr("As the Game View", "同游戏画面") : tr("Turned by you", "自由视角");
        // (the Compare views: the record, the body being named above; at rest, or values of another frame, said here)
        if (s.body && !compare) label = pane.target_name + " · " + label;
        if (s.body && compare && s.ball && (s.report.flags & BTS_BODY_ASLEEP)) label += tr(" · at rest", " · 静止");
        if (s.body && compare && s.ball && s.report.frame != s.frame) {
            char of[64];
            std::snprintf(of, sizeof of, tr(" · values of frame %lld", " · 第 %lld 帧的数值"), static_cast<long long>(s.report.frame));
            label += of;
        }
        if (!s.ball) {  // no ball at its frame (before the level starts, or after it ends), or no report of the body
            dl->AddRectFilled(p0, ImVec2(p0.x + one.x, p0.y + one.y), ui::col::rgb(ui::col::well));
            dl->PushClipRect(p0, ImVec2(p0.x + one.x, p0.y + one.y), true);
            dl->AddText(ImVec2(p0.x + fs * 0.4f, p0.y + fs * 0.3f), ui::col::rgb(s.colour), label.c_str());
            dl->AddText(ImGui::GetFont(), fs, ImVec2(p0.x + fs * 0.4f, p0.y + fs * 1.6f), ui::col::rgb(ui::col::faint),
                        s.body ? s.absent.c_str() : tr("No ball at this frame.", "这一帧没有球。"), nullptr, one.x - fs * 0.8f);
            dl->PopClipRect();
            continue;
        }
        View view;
        view.c = ImVec2(p0.x + one.x / 2, p0.y + one.y / 2);
        view.s = std::min(one.x, one.y) / 2.0 / 7.0 * look.zoom;  // 7 units from the centre to the nearest edge at zoom 1
        view.right = look.right, view.up = look.up, view.pan = look.pan;
        // the contacts' collision pieces, from the session (a piece may come after the record that names it)
        bts_piece_view piece_store[BTS_TRACE_CONTACTS];
        const bts_piece_view* pieces[BTS_TRACE_CONTACTS] = {};
        for (int i = 0; i < s.r.contact_count && i < BTS_TRACE_CONTACTS; ++i)
            if (s.r.pieces[i].id && app.session && bts_piece_get(app.session, s.r.pieces[i].id, &piece_store[i]) == BTS_OK)
                pieces[i] = &piece_store[i];
        const bts_level* data = app.level_data(s.record);
        std::vector<Tri> others, touched;
        near_meshes(data, s.r,
                    std::hypot(one.x, one.y) / 2.0 / view.s + 2.0 + std::sqrt(look.pan.x * look.pan.x + look.pan.y * look.pan.y + look.pan.z * look.pan.z),
                    others, touched);
        draw_view(dl, p0, one, view, label.c_str(), s.name.empty() ? ui::col::dim : s.colour, data, s.r, pieces, others,
                  touched, meshes[size_t(k)], s.acc, pane.shown, pane.scale, s.spin, pane.spin, along);
        if (s.body && pane.joints)
            draw_joints(dl, p0, one, view, s.report, V3{s.r.ball_matrix[9], s.r.ball_matrix[10], s.r.ball_matrix[11]});
        if (compare && list) {  // the sizes under the view, the name left and the value right
            float y = p0.y + one.y + fs * 0.3f;
            const auto row = [&](const char* name, uint32_t colour, double v, bool sign) {
                char value[32] = "–";
                if (!std::isnan(v)) std::snprintf(value, sizeof value, sign ? "%+.1f" : "%.1f", v);
                const ImU32 col = ui::col::rgb(std::isnan(v) ? ui::col::faint : colour);
                const float vx = p0.x + one.x - ui::font_mono()->CalcTextSizeA(fs, FLT_MAX, 0, value).x - fs * 0.3f;
                dl->PushClipRect(ImVec2(p0.x, y), ImVec2(vx - fs * 0.4f, y + line_h), true);  // a long name stops short of the value
                dl->AddText(ImVec2(p0.x + fs * 0.3f, y), col, name);
                dl->PopClipRect();
                dl->AddText(ui::font_mono(), fs, ImVec2(vx, y), col, value);
                y += line_h;
            };
            for (int t = 0; t < kTermCount; ++t)
                if (pane.shown[t] && listed_term(pane, t)) {
                    const Term& term = term_of(pane, t);
                    row(tr(term.en, term.zh), term.colour,
                        drawn_term(s.acc, pane.shown, t) ? ui::per_s2(term_value(s.acc[t], along)) : std::nan(""),
                        along != nullptr);
                }
            if (pane.spin)
                row(tr("Spin rad/s", "旋转 rad/s"), kSpinColour,
                    std::isnan(s.spin[0])
                        ? std::nan("")
                        : ui::per_s(std::sqrt(s.spin[0] * s.spin[0] + s.spin[1] * s.spin[1] + s.spin[2] * s.spin[2])),
                    false);
        }
    }
    pane.dragging = dragging;
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(size);

    // ImGuizmo's view cube, over the last view (unlinked: the view clicked last): a click on a face, edge or corner
    // turns to look that way (it eases there over a few frames); a drag on it turns the view too
    Look& turned = look_of(cube_view);
    float m[16], before[16];
    to_matrix(turned, 8.0f, m);
    std::copy(m, m + 16, before);
    ImGuizmo::SetDrawlist(dl);
    ImGuizmo::ViewManipulate(m, 8.0f, cube, ImVec2(side, side), 0);
    if (!std::equal(m, m + 16, before)) {
        turned.follow = false;
        from_matrix(m, turned);
        g.moved_frame = ImGui::GetFrameCount();
    }
}

// A picked body's wire frame: its collision shape's edges (the engine's pieces, in its core's space), or a sphere's
// three great circles. record: the Compare record whose view has it (-1: the Game View's).
void body_shape(uint32_t object, const bts_view_body& b, Mesh& out, int record) {
    out = Mesh{};
    if (b.flags & BTS_BODY_SPHERE) {
        constexpr int kSteps = 32;
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < kSteps; ++k) {
                const double a = 2 * std::numbers::pi * k / kSteps;
                float p[3] = {0, 0, 0};
                p[(c + 1) % 3] = float(std::cos(a) * b.radius);
                p[(c + 2) % 3] = float(std::sin(a) * b.radius);
                out.v.insert(out.v.end(), p, p + 3);
                const uint32_t i = uint32_t(c * kSteps + k);
                out.edges.push_back({i, uint32_t(c * kSteps + (k + 1) % kSteps)});
            }
        return;
    }
    const float* points = nullptr;
    const uint16_t* tris = nullptr;
    int32_t np = 0, nt = 0;
    if (!(record < 0 ? win::game_view_shape(object, points, np, tris, nt)
                     : win::compare_view_shape(size_t(record), object, points, np, tris, nt)))
        return;
    out.v.assign(points, points + size_t(np) * 3);
    std::set<std::pair<uint32_t, uint32_t>> seen;
    for (int32_t t = 0; t < nt; ++t)
        for (int k = 0; k < 3; ++k) {
            uint32_t a = tris[size_t(t) * 3 + size_t(k)], c = tris[size_t(t) * 3 + size_t((k + 1) % 3)];
            if (a > c) std::swap(a, c);
            if (seen.insert({a, c}).second) out.edges.push_back({a, c});
        }
}

// Why a picked body is not drawn: no report (why), not in the world, or no physics at this frame.
std::string body_absent(const std::string& why, const Pane& pane, const Subject& s) {
    if (!s.reported) return why;
    if (!(s.report.flags & BTS_BODY_FOUND))
        return pane.target_name + tr(" is not in the render engine's world at this frame.", " 在这一帧不在渲染引擎的场景里。");
    return pane.target_name + tr(" has no physics at this frame (its sector is not active, or it was reset).",
                                 " 在这一帧没有物理（它所在的小节还没激活，或者已被重置）。");
}

// A body as the subject instead of s's ball: its report (got: one came with the picture; else the last one kept under
// key stands), as a record of its own with s's camera (so the view follows the game camera as for the ball). Its
// terms: total, the pushes, gravity, damping and the rest (contacts and joints); no keys, and no split of the
// contacts. why: what to say when there is no report. k: the Compare record (-1: the Game View's).
void fill_body(Subject& s, Pane& pane, const std::string& key, bool got, const bts_view_body& report, const std::string& why, int k) {
    s.body = true;
    bts_trace_record r{};
    std::memcpy(r.camera_dir, s.r.camera_dir, sizeof r.camera_dir);
    r.camera_yaw = s.r.camera_yaw;
    r.flags = uint16_t(s.r.flags & BTS_TF_CAMERA);
    s.reported = got;
    s.report = report;
    const bts_view_body& b = s.report;
    // (an object id of another level's world names another object: not this body)
    if (s.reported && (b.flags & BTS_BODY_FOUND) && pane.target_name != b.name) s.report.flags &= ~uint32_t(BTS_BODY_FOUND);
    // no report with this picture: the last one stands (its frame is named)
    if (auto it = pane.last.find(key); !s.reported && it != pane.last.end() && it->second.object == pane.target)
        s.reported = true, s.report = it->second;
    s.ball = s.reported && (b.flags & BTS_BODY_FOUND) && (b.flags & BTS_BODY_PHYSICS);
    if (s.ball) pane.last[key] = b;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (auto& term : s.acc) term[0] = term[1] = term[2] = nan;
    for (double& w : s.spin) w = nan;
    if (s.ball) {
        r.flags |= BTS_TF_BALL | BTS_TF_IVP | BTS_TF_FORCES;
        r.ball_type = BTS_BALL_OTHER;
        r.ball_name = 0xFFFFFFFFu;
        std::memcpy(r.ball_matrix, b.matrix, sizeof r.ball_matrix);
        r.contact_count = uint8_t(std::min<uint32_t>(b.contact_count, BTS_TRACE_CONTACTS));
        r.contact_total = uint8_t(std::min<uint32_t>(b.contact_total, 255));
        for (int i = 0; i < r.contact_count; ++i) {
            bts_trace_contact& c = r.contacts[i];
            c.other = 0xFFFFFFFFu;
            c.kind = b.contacts[i].kind;
            std::memcpy(c.normal, b.contacts[i].normal, sizeof c.normal);
            std::memcpy(c.point, b.contacts[i].point, sizeof c.point);
            c.pressure = b.contacts[i].pressure;
        }
        for (int c = 0; c < 3; ++c) {
            if (b.flags & BTS_BODY_TOTAL) s.acc[0][c] = b.acc_total[c];
            s.acc[2][c] = b.acc_push[c];
            s.acc[3][c] = b.acc_gravity[c];
            if (b.flags & BTS_BODY_SPLIT) s.acc[4][c] = b.acc_damping[c], s.acc[7][c] = b.acc_contact[c];
            s.spin[c] = b.spin[c];
        }
        body_shape(pane.target, b, s.shape, k);
    } else {
        s.absent = body_absent(why, pane, s);
    }
    s.r = r;
}

// The Edit window's subject: the current record at the playhead, its ball or the body the window analyses.
Subject edit_subject(App& app, Pane& pane) {
    const Reading& o = app.reading();
    Subject s;
    s.record = o.record;
    s.r = o.r;
    s.ball = o.have && (o.r.flags & BTS_TF_BALL) && (o.r.flags & BTS_TF_IVP);
    for (int t = 0; t < kTermCount; ++t)
        for (int c = 0; c < 3; ++c) {
            const std::string name = std::string("acc.") + kTerms[t].id + "." + "xyz"[c];
            s.acc[t][c] = o.value(name.c_str());
        }
    for (int c = 0; c < 3; ++c) s.spin[c] = o.value((std::string("spin.") + "xyz"[c]).c_str());
    s.frame = app.frame;
    if (!pane.target) return s;
    bts_view_body report{};
    const bool got = win::game_view_body(pane.target, report);
    std::string why;  // (when the Game View cannot pick, why not)
    if (win::game_view_can_pick(app, &why)) why = tr("Waiting for the Game View's picture of this frame…", "等待游戏画面这一帧的画面…");
    fill_body(s, pane, "", got, report, why, -1);
    return s;
}

// The Compare window's subjects: every record of the shared axis (the reference first) at the frame it shows at the
// Compare playhead.
std::vector<Subject> compare_subjects(App& app) {
    std::vector<Subject> out;
    const App::CompareAxis& axis = app.compare_axis();
    for (size_t k = 0; k < axis.records.size(); ++k) {
        const TraceRef id = axis.records[k];
        Subject s;
        s.record = id.record;
        s.name = app.trace_name(id);
        s.colour = compare_colour(k);
        const bts_trace* t = app.trace_of(id);
        const int64_t f = axis.layout.frame_at(k, app.compare_t);
        bts_trace_info ti{};
        const bool have = t && bts_trace_info_get(t, &ti) == BTS_OK && f >= 0 && f < ti.frames &&
                          bts_trace_frame(t, f, &s.r) == BTS_OK;
        s.ball = have && (s.r.flags & BTS_TF_BALL) && (s.r.flags & BTS_TF_IVP);
        for (int term = 0; term < kTermCount; ++term)
            for (int c = 0; c < 3; ++c) {
                const std::string name = std::string("acc.") + kTerms[term].id + "." + "xyz"[c];
                double v = std::numeric_limits<double>::quiet_NaN();
                if (have) bts_trace_channel(t, name.c_str(), f, 1, &v);
                s.acc[term][c] = v;
            }
        for (int c = 0; c < 3; ++c) {
            double v = std::numeric_limits<double>::quiet_NaN();
            if (have) bts_trace_channel(t, (std::string("spin.") + "xyz"[c]).c_str(), f, 1, &v);
            s.spin[c] = v;
        }
        s.frame = f;
        if (g.compare.target) {
            bts_view_body report{};
            std::string why;
            const bool got = win::compare_view_body(app, k, g.compare.target, report, why);
            fill_body(s, g.compare, s.name, got, report, why, int(k));
        }
        out.push_back(std::move(s));
    }
    return out;
}

}  // namespace

const char* win::force_window_id(int n) {
    static const char* const ids[kForceWindows] = {"force", "force2", "force3", "force4"};
    return ids[std::clamp(n, 0, kForceWindows - 1)];
}
bool win::force_moving() { return g.moved_frame >= ImGui::GetFrameCount() - 1; }

void win::force_analysis(App& app) { force_window(app, g.panes[0], {edit_subject(app, g.panes[0])}, false, 0); }
void win::force_analysis2(App& app) { force_window(app, g.panes[1], {edit_subject(app, g.panes[1])}, false, 1); }
void win::force_analysis3(App& app) { force_window(app, g.panes[2], {edit_subject(app, g.panes[2])}, false, 2); }
void win::force_analysis4(App& app) { force_window(app, g.panes[3], {edit_subject(app, g.panes[3])}, false, 3); }

std::vector<uint32_t> win::force_watches() {
    std::vector<uint32_t> out;
    for (int k = 0; k < kForceWindows; ++k)
        if (g.panes[k].target && shell::window_open(force_window_id(k))) out.push_back(g.panes[k].target);
    return out;
}

uint32_t win::compare_force_watch() { return shell::window_open("cmp_force") ? g.compare.target : 0u; }

void win::force_set_target(App& app, int window, uint32_t object, const std::string& name) {
    if (window < -1 || window >= kForceWindows) return;
    Pane& p = window < 0 ? g.compare : g.panes[window];
    p.target = object;
    p.target_name = object ? name : "";
    p.fit = object != 0;
    p.last.clear();
    p.look.pan = V3{};
    if (!object) p.look.zoom = 1.0f;
    const std::string which = window < 0 ? std::string(tr("Compare: Force analysis", "对比：受力分析"))
                              : window ? std::string(tr("Force analysis", "受力分析")) + " " + std::to_string(window + 1)
                                       : std::string(tr("Force analysis", "受力分析"));
    app.log_line(1, which + ": " + (object ? std::string(tr("analyses ", "分析 ")) + name : std::string(tr("analyses the player ball", "分析玩家球"))));
}

void win::compare_force_analysis(App& app) {
    const std::vector<Subject> subs = compare_subjects(app);
    if (subs.empty()) {
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        return;
    }
    force_window(app, g.compare, subs, true, -1);
}
