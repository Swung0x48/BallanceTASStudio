// The Game View's picture mode of the render engine (docs/engine.md 11). The engine plays the record as an ordinary
// IPC run; the core paces it through input_count and names the frame to draw in the view block (bts_proto.h), and
// this module draws and reads back only that frame. The shared engine's
// UpdateViewWithoutDrawing handles the remaining ticks when enabled.
//
//   --view-shm NAME          the view block the core created (IPC mode)
//   --view-frames LIST       batch mode: draw only these frames and save them as DIR/frame_<i>.png (with the host's
//                            --ss-pictures the snapshot gate takes them instead and compares them, studio_host.h)
//   --view-dir DIR           where those go (default: the working directory at start-up)
//   --view-draw-every N      batch mode, a diagnostic: also draw (without reading back) every N-th frame
//   --view-ghost-test        batch mode, a diagnostic: every frame drawn has 8 ghosts at the player ball (a check that
//                            ghosts leave the world as it is)
//   --view-elsewhere         batch mode, a diagnostic: every picture is drawn, then the frame from another place, then the
//                            picture again. A run that went to a snapshot keeps the second one, any other the first
//                            (the snapshot gate: a picture must not depend on the draws before it)
//   --view-camera-test Y,P,D batch mode, a diagnostic: every frame drawn is seen from the Game View's own camera (yaw,
//                            pitch in degrees, distance factor; a check that it leaves the world as it is)
//
// A process told to pose (BTS_VIEW_MODE_POSE) stops simulating at its next tick and serves pose requests: the ball
// and the in-game camera set from a trace record, rendered and read back. It never simulates again (posing writes the
// ball, the camera, its target and the sky box) and leaves only by quit, a stale core_beat, or being killed.
//
// Ghost balls (bts_view_ghosts.h): no object is made or moved for them. A render-context callback, after the
// transparent objects and before the 2D sprites (the HUD), draws the mesh of the player ball of the ghost's type at
// the ghost's matrix, its materials' colours times the ghost's colour and half transparent for that draw only, then
// puts the materials back: the world, a trace and a snapshot are the same with ghosts as without. While a run waits
// for input, or between runs, at the frame it last played and that frame is the target, a change of the ghosts draws
// that frame again.
//
// The Game View's own camera (the ghost block's version 2): when it is on, the picture is drawn from the game camera's
// place turned about the ball, using a detached viewpoint (own_camera, render_with); the camera entity
// itself is not touched.
//
// Bodies (bts_view_probe.h): a pick casts a ray through a pixel of the last exact picture, from the viewpoint and lens
// it was drawn with, against the mesh of every entity with a physics body, and names the nearest; the watched bodies
// are reported with every exact picture (pose, speed, contacts, the split of the last PSI's acceleration). Each tick
// keeps the speed of every moving body at the last two PSI frames, so the total is known whatever is watched. All of
// it reads only.

// The IVP classes the bodies' code reads change their layout under this macro (engine change #5), and the engines'
// IVP libraries and the host library are compiled with it (BMMO_PHYSICS_PORTABLE_MATH, on in every flavour that
// build_engine.py makes): this file sees them as those do. SimTool's own target does not get it.
#ifndef IVP_PORTABLE_BMMO
#define IVP_PORTABLE_BMMO
#endif
#include "studio_render.h"
#include "studio_host.h"
#include "bts_proto.h"
#include "bts_view_ghosts.h"
#include "bts_view_probe.h"
#include "bts_view_script.h"
#include "headless_engine.hpp"

#include "CKAll.h"
#include "CKIpionManager.h"
#include "ivp_environment.hxx"
#include "ivp_compact_ledge.hxx"
#include "ivp_ball.hxx"
#include "ivp_surface_manager.hxx"
#include "ivp_constraint_local.hxx"
#include "ivp_actuator.hxx"
#include "ivp_actuator_spring.hxx"
#include "ivp_anchor.hxx"
#include <physics/physics_state.hpp>
#include <game/script_replay.hpp>
#include "Snapshot/Access.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
using bmmo::sim::headless_engine;
using clock_type = std::chrono::steady_clock;
namespace shared = studio_render_shared;

struct options {
    std::string shm;
    std::set<long long> frames;
    long long draw_every = 0;
    bool ghost_test = false;
    bool elsewhere = false;
    bool camera_test = false;  // --view-camera-test YAW,PITCH,DISTANCE
    float cam_yaw = 0, cam_pitch = 0, cam_distance = 1;
    // --view-camera-object (diagnostic): the own camera as a camera object of its own the viewpoint is attached to
    // for a draw (BML+ TravelMode's way), instead of patch 0002's viewpoint hook, to see whether the object changes runs
    bool camera_object = false;
    // --view-probe-test (diagnostic, batch mode): every frame drawn reports every moving body and picks the picture's
    // centre (a check that picking and watching leave the world as it is)
    bool probe_test = false;
    // --view-pick-test X,Y[;X,Y...] (diagnostic, batch mode): every frame drawn, each of these pixels picked, the
    // three nearest hits printed with their distances
    std::vector<std::pair<float, float>> pick_points;
    // --view-script-test (diagnostic, batch mode): every frame drawn, every script's graph, values and activity read as
    // the Script debugger asks them (a check that reading scripts leaves the world as it is)
    bool script_test = false;
    std::filesystem::path dir;
} o;

bts_view_header *g_view = nullptr;
bts_view_ghost_block *g_ghosts = nullptr;   // in the view block, when the core made it
bts_view_probe_block *g_probe = nullptr;     // likewise (bts_view_probe.h)
bts_view_script_block *g_script = nullptr;   // likewise (bts_view_script.h)
headless_engine *g_engine = nullptr;
int g_frame0 = 0;
long long g_drawn_frame = -1;   // the last frame drawn (exact) and the ghosts' serial it was drawn with
uint64_t g_drawn_serial = 0;

template <class T>
std::atomic_ref<T> at(T &v) {
    return std::atomic_ref<T>(v);
}

[[noreturn]] void exit_now(int code) {
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(code);
}

[[noreturn]] void fail(const std::string &why) {
    std::fprintf(stderr, "render: view: %s\n", why.c_str());
    if (g_view) {
        std::snprintf(g_view->error, sizeof g_view->error, "%s", why.c_str());
        at(g_view->failed).store(1);
    }
    exit_now(4);
}

void write_bodies(long long frame, bool world, bts_view_body *out);
void write_scripts(long long frame, bool world, bts_view_script_state &s);

void publish(long long frame, uint32_t kind, int width, int height, const std::vector<unsigned char> &rgba, double ms,
             uint64_t ghost_serial) {
    if (static_cast<uint32_t>(width) != g_view->width || static_cast<uint32_t>(height) != g_view->height)
        fail("the picture is " + std::to_string(width) + "x" + std::to_string(height) + ", the view block's " +
             std::to_string(g_view->width) + "x" + std::to_string(g_view->height));
    const uint64_t n = at(g_view->published).load(std::memory_order_acquire);
    bts_view_slot &s = g_view->slots[n % BTS_VIEW_SLOTS];
    at(s.seq).fetch_add(1);   // odd: being written
    if (g_ghosts) at(g_ghosts->slot_serial[n % BTS_VIEW_SLOTS]).store(ghost_serial);
    // the watched bodies at this frame; a posed picture's world is another frame's: none
    if (g_probe) write_bodies(frame, kind == BTS_VIEW_PIC_EXACT, g_probe->bodies[n % BTS_VIEW_SLOTS]);
    if (g_script) write_scripts(frame, kind == BTS_VIEW_PIC_EXACT, g_script->states[n % BTS_VIEW_SLOTS]);
    s.frame = frame;
    s.width = static_cast<uint32_t>(width);
    s.height = static_cast<uint32_t>(height);
    s.kind = kind;
    s.render_ms = ms;
    std::memcpy(reinterpret_cast<unsigned char *>(g_view) + s.offset, rgba.data(), rgba.size());
    at(s.seq).fetch_add(1);   // even again
    at(g_view->published).store(n + 1, std::memory_order_release);
}

// ---- Ghost balls ---------------------------------------------------------------------------------------------------

// The ghosts the core wrote, read under the block's seqlock; their serial (0: none or no block).
// What a picture draws besides the world: the ghosts and the Game View's own camera (bts_view_ghosts.h).
struct Extras {
    std::vector<bts_view_ghost> ghosts;
    uint32_t camera = BTS_VIEW_CAMERA_GAME;
    float yaw = 0, pitch = 0, distance = 1;
    float pos[3] = {};
};

uint64_t read_extras(Extras &out) {
    out = Extras{};
    if (!g_ghosts) return 0;
    for (int spin = 0; spin < 4096; ++spin) {
        const uint64_t s1 = at(g_ghosts->seq).load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        const uint32_t n = std::min<uint32_t>(at(g_ghosts->count).load(), BTS_VIEW_GHOSTS);
        out.ghosts.assign(g_ghosts->ghosts, g_ghosts->ghosts + n);
        out.camera = at(g_ghosts->camera).load();
        out.yaw = g_ghosts->yaw, out.pitch = g_ghosts->pitch, out.distance = g_ghosts->distance;
        std::memcpy(out.pos, g_ghosts->pos, sizeof out.pos);
        const uint64_t serial = at(g_ghosts->serial).load();
        std::atomic_thread_fence(std::memory_order_acquire);
        if (at(g_ghosts->seq).load(std::memory_order_relaxed) == s1) return serial;
    }
    out = Extras{};
    return 0;
}

// The render-context callback: every ghost drawn with its ball type's mesh in two passes. The colour pass has no
// texture and the ghost's colour as the material's colours (lit, so the ball keeps its shape), mostly opaque; the
// grain pass draws the ball's own textured materials faintly over it, so its type still shows. The materials are put
// back after each ghost.
constexpr float kGhostColourAlpha = 0.6f, kGhostGrainAlpha = 0.25f;

void draw_ghosts(CKRenderContext *dev, void *arg) {
    static const char *balls[] = {"Ball_Wood", "Ball_Stone", "Ball_Paper"};
    const auto &list = *static_cast<const std::vector<bts_view_ghost> *>(arg);
    CKContext *ctx = dev->GetCKContext();
    struct saved {
        CKMaterial *m;
        VxColor diffuse, ambient, emissive, specular;
        CKTexture *texture;
        CKBOOL blend;
        VXBLEND_MODE src, dst;
    };
    std::vector<saved> materials;
    for (const bts_view_ghost &gh : list) {
        if (gh.ball_type < 1 || gh.ball_type > 3) continue;
        auto *ball = static_cast<CK3dEntity *>(
            ctx->GetObjectByNameAndParentClass(const_cast<char *>(balls[gh.ball_type - 1]), CKCID_3DENTITY, nullptr));
        CKMesh *mesh = ball ? ball->GetCurrentMesh() : nullptr;
        if (!mesh) continue;
        const VxColor colour(float((gh.colour >> 16) & 0xFF) / 255.0f, float((gh.colour >> 8) & 0xFF) / 255.0f,
                             float(gh.colour & 0xFF) / 255.0f, 1.0f);
        materials.clear();
        for (int k = 0; k < mesh->GetMaterialCount(); ++k)
            if (CKMaterial *m = mesh->GetMaterial(k))
                materials.push_back({m, m->GetDiffuse(), m->GetAmbient(), m->GetEmissive(), m->GetSpecular(),
                                     m->GetTexture(0), m->AlphaBlendEnabled(), m->GetSourceBlend(), m->GetDestBlend()});
        const auto blend = [&](CKMaterial *m) {
            m->EnableAlphaBlend(TRUE);
            m->SetSourceBlend(VXBLEND_SRCALPHA);
            m->SetDestBlend(VXBLEND_INVSRCALPHA);
        };
        VxMatrix world;
        world.SetIdentity();
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 3; ++col) world[row][col] = gh.matrix[3 * row + col];
        // the colour pass
        for (const saved &m : materials) {
            VxColor d = colour;
            d.a = kGhostColourAlpha;
            m.m->SetDiffuse(d);
            m.m->SetAmbient(VxColor(colour.r * 0.5f, colour.g * 0.5f, colour.b * 0.5f, 1.0f));
            m.m->SetEmissive(VxColor(colour.r * 0.4f, colour.g * 0.4f, colour.b * 0.4f, 1.0f));
            m.m->SetTexture0(nullptr);
            blend(m.m);
        }
        dev->SetWorldTransformationMatrix(world);
        mesh->Render(dev, ball);
        // the grain pass
        for (const saved &m : materials) {
            VxColor d = m.diffuse;
            d.a = kGhostGrainAlpha;
            m.m->SetDiffuse(d);
            m.m->SetAmbient(m.ambient);
            m.m->SetEmissive(m.emissive);
            m.m->SetTexture0(m.texture);
        }
        dev->SetWorldTransformationMatrix(world);
        mesh->Render(dev, ball);
        for (const saved &m : materials) {
            m.m->SetDiffuse(m.diffuse);
            m.m->SetAmbient(m.ambient);
            m.m->SetEmissive(m.emissive);
            m.m->SetSpecular(m.specular);
            m.m->SetTexture0(m.texture);
            m.m->EnableAlphaBlend(m.blend);
            m.m->SetSourceBlend(m.src);
            m.m->SetDestBlend(m.dst);
        }
    }
}

// --view-ghost-test: 8 ghosts of every type at the player ball's matrix, one unit apart, in the Compare colours.
std::vector<bts_view_ghost> test_ghosts(CKContext *ctx) {
    std::vector<bts_view_ghost> out;
    CK3dEntity *ball = nullptr;
    for (const char *name : {"Ball_Wood", "Ball_Stone", "Ball_Paper"}) {
        auto *e = static_cast<CK3dEntity *>(ctx->GetObjectByNameAndParentClass(const_cast<char *>(name), CKCID_3DENTITY, nullptr));
        if (e && e->IsVisible()) ball = e;
    }
    if (!ball) return out;
    const VxMatrix &m = ball->GetWorldMatrix();
    for (int i = 0; i < BTS_VIEW_GHOSTS; ++i) {
        bts_view_ghost g{};
        g.ball_type = uint32_t(1 + i % 3);
        static const uint32_t palette[] = {0x4aa8ff, 0x5ec962, 0xb083ff, 0xe8c34a, 0xff6b9a, 0x40d0c0};   // Compare's
        g.colour = palette[i % 6];
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 3; ++col) g.matrix[3 * row + col] = m[row][col] + (row == 3 && col == 0 ? float(i) : 0.0f);
        out.push_back(g);
    }
    return out;
}

// ---- The Game View's own camera -----------------------------------------------------------------------------------
Extras g_hook_extras;
CKContext *g_hook_ctx = nullptr;

VxVector turn_about(const VxVector &v, const VxVector &axis, double a) {  // Rodrigues, axis a unit vector
    const double c = std::cos(a), s = std::sin(a);
    const VxVector k = axis;
    const double d = double(k.x) * v.x + double(k.y) * v.y + double(k.z) * v.z;
    const VxVector x(float(k.y * v.z - k.z * v.y), float(k.z * v.x - k.x * v.z), float(k.x * v.y - k.y * v.x));
    return VxVector(float(v.x * c + x.x * s + k.x * d * (1 - c)), float(v.y * c + x.y * s + k.y * d * (1 - c)),
                    float(v.z * c + x.z * s + k.z * d * (1 - c)));
}

// The game camera's place turned about the ball: yaw about the world's up, then pitch about the turned camera's
// right (a pitch that would look past 80° down or up is cut there), the distance to the ball scaled; the view's axes
// turn with it, so the ball stays where the game camera had it in the picture.
void own_camera(CK3dEntity *vp) {
    const Extras &e = g_hook_extras;
    const VxMatrix &m = vp->GetWorldMatrix();
    constexpr double kDeg = 3.14159265358979323846 / 180;
    if (e.camera == BTS_VIEW_CAMERA_FREE) {  // placed: forward from yaw and pitch, right = up x forward (left-handed)
        const double h = e.yaw * kDeg, p = std::clamp(double(e.pitch), -89.0, 89.0) * kDeg;
        const VxVector z(float(std::sin(h) * std::cos(p)), float(-std::sin(p)), float(std::cos(h) * std::cos(p)));
        VxVector x(z.z, 0.0f, -z.x);
        x.Normalize();
        const VxVector y(z.y * x.z - z.z * x.y, z.z * x.x - z.x * x.z, z.x * x.y - z.y * x.x);
        VxMatrix out = m;
        out[0][0] = x.x, out[0][1] = x.y, out[0][2] = x.z;
        out[1][0] = y.x, out[1][1] = y.y, out[1][2] = y.z;
        out[2][0] = z.x, out[2][1] = z.y, out[2][2] = z.z;
        out[3][0] = e.pos[0], out[3][1] = e.pos[1], out[3][2] = e.pos[2];
        vp->SetWorldMatrix(out, FALSE);
        return;
    }
    VxVector x(m[0][0], m[0][1], m[0][2]), y(m[1][0], m[1][1], m[1][2]), z(m[2][0], m[2][1], m[2][2]);
    const VxVector pos(m[3][0], m[3][1], m[3][2]);
    VxVector pivot = pos + z * 10.0f;  // without a ball: a point ahead
    for (const char *name : {"Ball_Wood", "Ball_Stone", "Ball_Paper"})
        if (auto *b = static_cast<CK3dEntity *>(
                g_hook_ctx->GetObjectByNameAndParentClass(const_cast<char *>(name), CKCID_3DENTITY, nullptr));
            b && b->IsVisible()) {
            const VxMatrix &bm = b->GetWorldMatrix();
            pivot = VxVector(bm[3][0], bm[3][1], bm[3][2]);
        }
    VxVector v = pos - pivot;
    const VxVector up(0, 1, 0);
    const double yaw = e.yaw * 3.14159265358979323846 / 180, pitch = e.pitch * 3.14159265358979323846 / 180;
    v = turn_about(v, up, yaw), x = turn_about(x, up, yaw), y = turn_about(y, up, yaw), z = turn_about(z, up, yaw);
    double p = pitch;
    for (int i = 0; i < 12; ++i) {  // cut short of 80° down or up
        const VxVector zz = turn_about(z, x, p);
        if (std::fabs(zz.y) <= 0.985f) break;
        p *= 0.5;
    }
    v = turn_about(v, x, p), y = turn_about(y, x, p), z = turn_about(z, x, p);
    v = v * e.distance;
    const VxVector at = pivot + v;
    VxMatrix out = m;
    out[0][0] = x.x, out[0][1] = x.y, out[0][2] = x.z;
    out[1][0] = y.x, out[1][1] = y.y, out[1][2] = y.z;
    out[2][0] = z.x, out[2][1] = z.y, out[2][2] = z.z;
    out[3][0] = at.x, out[3][1] = at.y, out[3][2] = at.z;
    vp->SetWorldMatrix(out, FALSE);
}

// ---- Bodies: picking and watching (bts_view_probe.h) --------------------------------------------------------------

// The viewpoint and lens of the last picture drawn, for a pick of it.
struct PickCamera {
    bool valid = false;
    VxMatrix m;
    float fov = 0, back = 0;
    int width = 0, height = 0;
} g_pick_camera;

void keep_pick_camera(CKRenderContext *rc) {
    CK3dEntity *vp = rc->GetViewpoint();
    CKCamera *cam = rc->GetAttachedCamera();
    g_pick_camera.valid = vp && cam;
    if (!g_pick_camera.valid) return;
    g_pick_camera.m = vp->GetWorldMatrix();
    g_pick_camera.fov = cam->GetFov();
    g_pick_camera.back = cam->GetBackPlane();
    g_pick_camera.width = rc->GetWidth();
    g_pick_camera.height = rc->GetHeight();
}

// Each moving body's speed at the last two PSI frames (the physics clock of each), and the PSIs of the last one.
struct Track {
    double t_last = 0, t_prev = 0;
    double v_last[3] = {}, v_prev[3] = {};
    uint32_t psis_last = 0;
    int n = 0;  // PSI frames seen, at most 2
};
std::unordered_map<CK_ID, Track> g_tracks;
double g_last_psi = -1;  // the physics clock of the last PSI, at the last tick; -1 unknown (a restore)
uint32_t g_psis = 0;     // PSIs the last tick ran

// The core's object rotation is protected in IVP_Real_Object_Fast_Static: a member pointer taken through a class that
// may name it reads it (as the host's read_piece does).
struct CoreFObjectPeek : IVP_Real_Object_Fast_Static {
    static IVP_U_Quat *IVP_Real_Object_Fast_Static::*member() { return &CoreFObjectPeek::q_core_f_object; }
};

IVP_Real_Object *real_of(CKIpionManager *phys, CK_ID id) {
    if (!phys) return nullptr;
    auto it = phys->m_PhysicsObjects.Find(id);
    return it != phys->m_PhysicsObjects.End() ? (*it).m_RealObject : nullptr;
}

void track(headless_engine &engine) {
    CKIpionManager *phys = engine.physics();
    IVP_Environment *env = phys ? phys->GetEnvironment() : nullptr;
    if (!env) return;
    const double last_psi = env->get_old_time_of_last_PSI().get_seconds(), dt = env->get_delta_PSI_time();
    g_psis = g_last_psi < 0 || dt <= 0 ? 0u : static_cast<uint32_t>(std::max<long long>(0, std::llround((last_psi - g_last_psi) / dt)));
    const bool first = g_last_psi < 0;
    g_last_psi = last_psi;
    if (first || g_psis == 0) return;
    for (auto it = phys->m_PhysicsObjects.Begin(); it != phys->m_PhysicsObjects.End(); ++it) {
        IVP_Real_Object *real = (*it).m_RealObject;
        IVP_Core *core = real ? real->get_core() : nullptr;
        if (!core || core->physical_unmoveable) continue;
        Track &t = g_tracks[it.GetKey()];
        std::copy(t.v_last, t.v_last + 3, t.v_prev);
        t.t_prev = t.t_last;
        for (int k = 0; k < 3; ++k) t.v_last[k] = core->speed.k[k];
        t.t_last = last_psi;
        t.psis_last = g_psis;
        t.n = std::min(t.n + 1, 2);
    }
}

bool starts_with(const char *s, const char *p) { return s && std::strncmp(s, p, std::strlen(p)) == 0; }

// The other object's kind, by the host's rule (Host::contact_kind): the physics groups, then the names.
uint32_t contact_kind(CKContext *ctx, CK3dEntity *e) {
    if (!e) return BTS_CONTACT_UNKNOWN;
    auto in = [&](const char *group) {
        auto *g = static_cast<CKGroup *>(ctx->GetObjectByNameAndClass(const_cast<char *>(group), CKCID_GROUP, nullptr));
        return g && e->IsInGroup(g);
    };
    const char *n = e->GetName();
    if (in("Phys_Floors")) return BTS_CONTACT_FLOOR;
    if (in("Phys_FloorRails")) return BTS_CONTACT_RAIL;
    if (in("Phys_FloorStopper")) return BTS_CONTACT_STOPPER;
    if (n && std::strstr(n, "Modul")) return BTS_CONTACT_MODULE;
    if (starts_with(n, "Ball_") || starts_with(n, "P_Ball_")) return BTS_CONTACT_BALL;
    if (starts_with(n, "P_Box")) return BTS_CONTACT_WOOD;
    return BTS_CONTACT_UNKNOWN;
}

// A name as UTF-8 (the game's names are Latin-1), cut to fit at a character's start, NUL-terminated.
void copy_name(char *out, size_t size, const char *name) {
    size_t n = 0;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(name ? name : ""); *p; ++p) {
        const size_t need = *p < 0x80 ? 1 : 2;
        if (n + need >= size) break;
        if (need == 1) out[n++] = static_cast<char>(*p);
        else out[n++] = static_cast<char>(0xC0 | (*p >> 6)), out[n++] = static_cast<char>(0x80 | (*p & 0x3F));
    }
    out[n] = 0;
}

// The SetPhysicsForce blocks of the scene and whether each is the keys' (Gameplay_Ingame), once (Host::force_census).
std::vector<CK_ID> &force_blocks(CKContext *ctx) {
    static std::vector<CK_ID> blocks;
    static bool done = false;
    if (done) return blocks;
    done = true;
    const int count = ctx->GetObjectsCountByClassID(CKCID_BEHAVIOR);
    CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_BEHAVIOR);
    for (int i = 0; i < count; ++i)
        if (auto *b = CKBehavior::Cast(ctx->GetObject(ids[i])); b && bmmo::game::script_replay::is_force_block(b))
            blocks.push_back(b->GetID());
    return blocks;
}

// ---- Joints -------------------------------------------------------------------------------------------------------
// A constraint's axes, limits and fixing systems are private to IVP_Constraint_Local, and nothing there befriends this
// file. An explicit instantiation may name a private member (C++ [temp.spec.general]), so the member pointers are
// taken through one, once; they are only read.
template <typename Tag, typename Tag::type M>
struct Expose {
    friend typename Tag::type member(Tag) { return M; }
};
struct LocalAxes {
    using type = IVP_CONSTRAINT_AXIS_TYPE (IVP_Constraint_Local::*)[IVP_TR_INDEX_MAX];
    friend type member(LocalAxes);
};
struct LocalLeft {
    using type = IVP_FLOAT (IVP_Constraint_Local::*)[IVP_TR_INDEX_MAX];
    friend type member(LocalLeft);
};
struct LocalRight {
    using type = IVP_FLOAT (IVP_Constraint_Local::*)[IVP_TR_INDEX_MAX];
    friend type member(LocalRight);
};
struct LocalR {
    using type = IVP_Constraint_Local_Anchor IVP_Constraint_Local::*;
    friend type member(LocalR);
};
struct LocalA {
    using type = IVP_Constraint_Local_Anchor IVP_Constraint_Local::*;
    friend type member(LocalA);
};
template struct Expose<LocalAxes, &IVP_Constraint_Local::fixed>;
template struct Expose<LocalLeft, &IVP_Constraint_Local::borderleft_Rfs>;
template struct Expose<LocalRight, &IVP_Constraint_Local::borderright_Rfs>;
template struct Expose<LocalR, &IVP_Constraint_Local::m_Rfs_f_Rcs>;
template struct Expose<LocalA, &IVP_Constraint_Local::m_Afs_f_Acs>;

// The arithmetic below is plain double arithmetic on the matrices' elements: no IVP math routine runs (those of the
// x87-soft build keep emulator state), so reading leaves the world as it is.
struct Vec3 {
    double k[3] = {0, 0, 0};
};
// m * v (rotate) and m * v + position (place), m an IVP matrix (rows, then its position)
Vec3 rotate(const IVP_U_Matrix3 &m, const Vec3 &v) {
    Vec3 out;
    for (int r = 0; r < 3; ++r) out.k[r] = m.get_elem(r, 0) * v.k[0] + m.get_elem(r, 1) * v.k[1] + m.get_elem(r, 2) * v.k[2];
    return out;
}
Vec3 place(const IVP_U_Matrix &m, const Vec3 &v) {
    Vec3 out = rotate(m, v);
    for (int k = 0; k < 3; ++k) out.k[k] += m.get_position()->k[k];
    return out;
}
// The point m maps to its origin: m^-1 * 0 = -R^T t (m orthonormal)
Vec3 origin_of(const IVP_U_Matrix &m) {
    Vec3 out;
    const IVP_U_Point &t = *m.get_position();
    for (int c = 0; c < 3; ++c) out.k[c] = -(m.get_elem(0, c) * t.k[0] + m.get_elem(1, c) * t.k[1] + m.get_elem(2, c) * t.k[2]);
    return out;
}
// A point given in an object's core space, in the world (no object: the world itself).
void world_point(IVP_Real_Object *o, const Vec3 &in_core, float out[3]) {
    const Vec3 w = o && o->get_core() ? place(o->get_core()->m_world_f_core_last_psi, in_core) : in_core;
    for (int k = 0; k < 3; ++k) out[k] = static_cast<float>(w.k[k]);
}
const char *name_of(IVP_Real_Object *o) {
    auto *e = o ? static_cast<CK3dEntity *>(o->client_data) : nullptr;
    return e && e->GetName() ? e->GetName() : "";
}

// A constraint of the local solver (Set Physics Hinge, Ball Joint, Slider) as one joint of the body whose core is
// `core`: its kind from the axes it holds, its fixing point on each side, the free axis (the reference object's
// rotation or translation system, in the world) and that axis' limits.
void constraint_joint(IVP_Constraint_Local &l, IVP_Core *core, bts_view_joint &j) {
    const IVP_Constraint_Local_Anchor &r = l.*member(LocalR{}), &a = l.*member(LocalA{});
    const bool mine_r = r.object && r.object->get_core() == core;
    const IVP_Constraint_Local_Anchor &me = mine_r ? r : a, &them = mine_r ? a : r;
    copy_name(j.partner, sizeof j.partner, name_of(them.object));
    world_point(me.object, origin_of(me), j.anchor);  // the fixing system's origin, from the core's space
    world_point(them.object, origin_of(them), j.other);
    const IVP_CONSTRAINT_AXIS_TYPE(&type)[IVP_TR_INDEX_MAX] = l.*member(LocalAxes{});
    int held_t = 0, held_r = 0, open_t = -1, open_r = -1;
    for (int i = 0; i < 3; ++i) {
        if (type[i] == IVP_CONSTRAINT_AXIS_FIXED) ++held_t;
        else open_t = i;
        if (type[3 + i] == IVP_CONSTRAINT_AXIS_FIXED) ++held_r;
        else open_r = i;
    }
    int axis = -1;  // the free axis: 0..2 translation, 3..5 rotation
    if (held_t == 3 && held_r == 3) j.kind = BTS_JOINT_FIXED;
    else if (held_t == 3 && held_r == 0 && type[3] == IVP_CONSTRAINT_AXIS_FREE && type[4] == IVP_CONSTRAINT_AXIS_FREE &&
             type[5] == IVP_CONSTRAINT_AXIS_FREE)
        j.kind = BTS_JOINT_BALL;
    else if (held_t == 3 && held_r == 2) j.kind = BTS_JOINT_HINGE, axis = 3 + open_r;
    else if (held_t == 2 && held_r == 3) j.kind = BTS_JOINT_SLIDER, axis = open_t;
    else j.kind = BTS_JOINT_OTHER;
    if (axis < 0) return;
    // the axis: a row of the reference's translation system (its fixing matrix) or rotation system (rot when it has
    // its own), in the reference core's space
    const IVP_U_Matrix3 &sys = axis >= 3 && r.rot ? *r.rot : static_cast<const IVP_U_Matrix3 &>(r);
    Vec3 row;
    for (int c = 0; c < 3; ++c) row.k[c] = sys.get_elem(axis % 3, c);
    const Vec3 w = r.object && r.object->get_core() ? rotate(r.object->get_core()->m_world_f_core_last_psi, row) : row;
    const double len = std::sqrt(w.k[0] * w.k[0] + w.k[1] * w.k[1] + w.k[2] * w.k[2]);
    for (int k = 0; k < 3; ++k) j.axis[k] = len > 0 ? static_cast<float>(w.k[k] / len) : 0.0f;
    if (type[axis] == IVP_CONSTRAINT_AXIS_LIMITED) {
        j.flags |= BTS_JOINT_LIMITED;
        j.lower = (l.*member(LocalLeft{}))[axis];
        j.upper = (l.*member(LocalRight{}))[axis];
    }
}

// A spring (Set Physics Spring) as one joint of the body whose core is `core`: its two ends and its values.
void spring_joint(IVP_Actuator_Spring &s, IVP_Core *core, bts_view_joint &j) {
    j.kind = BTS_JOINT_SPRING;
    IVP_Anchor *a0 = s.get_actuator_anchor(0), *a1 = s.get_actuator_anchor(1);
    const bool mine_0 = a0->l_anchor_object && a0->l_anchor_object->get_core() == core;
    IVP_Anchor *me = mine_0 ? a0 : a1, *them = mine_0 ? a1 : a0;
    copy_name(j.partner, sizeof j.partner, name_of(them->l_anchor_object));
    const auto end = [](IVP_Anchor *a, float out[3]) {
        Vec3 p;
        for (int k = 0; k < 3; ++k) p.k[k] = a->core_pos.k[k];
        world_point(a->l_anchor_object, p, out);
    };
    end(me, j.anchor);
    end(them, j.other);
    j.rest_length = s.get_spring_length_zero_force();
    j.constant = s.get_constant();
    j.damping = s.get_damp_factor();
}

// The constraints and springs among the controllers of the body's core.
void read_joints(IVP_Core *core, bts_view_body &b) {
    for (int i = 0; i < core->controllers_of_core.len(); ++i) {
        IVP_Controller *c = core->controllers_of_core.element_at(i);
        bts_view_joint j{};
        if (auto *l = dynamic_cast<IVP_Constraint_Local *>(c)) constraint_joint(*l, core, j);
        else if (auto *s = dynamic_cast<IVP_Actuator_Spring *>(c)) spring_joint(*s, core, j);
        else if (dynamic_cast<IVP_Constraint *>(c)) j.kind = BTS_JOINT_OTHER;  // another solver's: named only
        else continue;
        if (b.joint_count < BTS_VIEW_BODY_JOINTS) b.joints[b.joint_count++] = j;
        ++b.joint_total;
    }
}

// One watched body at the frame the world is at.
void report(CKContext *ctx, uint32_t id, long long frame, bts_view_body &b) {
    b = bts_view_body{};
    b.object = id;
    b.frame = frame;
    auto *e = CK3dEntity::Cast(id ? ctx->GetObject(id) : nullptr);
    if (!e) return;
    b.flags |= BTS_BODY_FOUND;
    copy_name(b.name, sizeof b.name, e->GetName());
    CKIpionManager *phys = g_engine ? g_engine->physics() : nullptr;
    IVP_Real_Object *real = real_of(phys, id);
    IVP_Core *core = real ? real->get_core() : nullptr;
    IVP_Environment *env = core ? core->get_environment() : nullptr;
    if (!env) return;
    b.flags |= BTS_BODY_PHYSICS;
    if (!core->physical_unmoveable) b.flags |= BTS_BODY_MOVABLE;
    if (core->movement_state >= IVP_MT_NOT_SIM) b.flags |= BTS_BODY_ASLEEP;
    if (real->get_type() == IVP_BALL) b.flags |= BTS_BODY_SPHERE, b.radius = real->to_ball()->get_radius();
    const IVP_U_Matrix &wc = core->m_world_f_core_last_psi;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) b.matrix[r * 3 + c] = static_cast<float>(wc.get_elem(c, r));
    for (int c = 0; c < 3; ++c) b.matrix[9 + c] = static_cast<float>(wc.get_position()->k[c]);
    for (int i = 0; i < 3; ++i) {
        b.velocity[i] = static_cast<float>(core->speed.k[i]);
        double w = 0;
        for (int k = 0; k < 3; ++k) w += wc.get_elem(i, k) * core->rot_speed.k[k];
        b.spin[i] = static_cast<float>(w);
    }
    b.mass = core->get_mass();
    b.psis = g_psis;
    // the terms of the last PSI frame, as the ball's (docs/core.md "Forces"; Host::read_forces)
    const double dt = env->get_delta_PSI_time(), inv_mass = core->get_inv_mass();
    double push[3] = {};
    for (CK_ID block : force_blocks(ctx)) {
        auto *beh = CKBehavior::Cast(ctx->GetObject(block));
        if (!beh || beh->GetTarget() != e || !phys) continue;
        bmmo_physics_force_block f{};
        std::string error;
        if (!bmmo::physics::force_block_get(phys, static_cast<uint32_t>(block), f, error) || !f.exists) continue;
        for (int k = 0; k < 3; ++k) push[k] += f.force[k];
    }
    const double factor = core->speed_damp_factor + (core->movement_state >= IVP_MT_SLOW ? 0.1 : 0.0), t = dt * factor;
    const double damp_scale = t < 0.25 ? 1.0 - t : std::exp(-t);
    const IVP_U_Point *g = env->get_gravity();
    const auto tr = g_tracks.find(id);
    const bool moving = (b.flags & BTS_BODY_MOVABLE) && !(b.flags & BTS_BODY_ASLEEP);
    for (int k = 0; k < 3; ++k) {
        b.acc_gravity[k] = moving ? static_cast<float>(g->k[k]) : 0.0f;
        b.acc_push[k] = dt > 0 ? static_cast<float>(push[k] * inv_mass / dt) : 0.0f;
    }
    if (!(b.flags & BTS_BODY_MOVABLE)) {
        b.flags |= BTS_BODY_TOTAL | BTS_BODY_SPLIT;  // never moves: every term 0
    } else if (tr != g_tracks.end() && tr->second.n >= 2 && tr->second.t_last > tr->second.t_prev && dt > 0) {
        const Track &s = tr->second;
        b.flags |= BTS_BODY_TOTAL;
        const bool split = s.psis_last == 1;
        if (split) b.flags |= BTS_BODY_SPLIT;
        for (int k = 0; k < 3; ++k) {
            const double total = (s.v_last[k] - s.v_prev[k]) / (s.t_last - s.t_prev);
            b.acc_total[k] = static_cast<float>(total);
            if (!split) continue;
            const double damping = s.v_prev[k] * (damp_scale - 1.0) / dt;
            b.acc_damping[k] = static_cast<float>(damping);
            b.acc_contact[k] = static_cast<float>(total - b.acc_gravity[k] - b.acc_push[k] - damping);
        }
    }
    // contacts (Host::read_ivp's walk of the friction synapses), the normal from the centre towards the other object
    const VxVector centre(b.matrix[9], b.matrix[10], b.matrix[11]);
    uint32_t total = 0;
    IVP_Synapse_Friction *head = real->get_first_friction_synapse();
    for (IVP_Synapse_Friction *s = head; s && total < 255;) {
        IVP_Contact_Point *cp = s->get_contact_point();
        if (total < BTS_VIEW_BODY_CONTACTS) {
            IVP_Synapse_Friction *s0 = &IVP_PhysicsRT_Snapshot::cp_synapse(*cp, 0), *s1 = &IVP_PhysicsRT_Snapshot::cp_synapse(*cp, 1);
            IVP_Synapse_Friction *other = s == s0 ? s1 : s == s1 ? s0 : nullptr;
            auto *partner = other ? static_cast<CK3dEntity *>(other->get_object()->client_data) : nullptr;
            bts_view_body_contact &c = b.contacts[total];
            copy_name(c.partner, sizeof c.partner, partner ? partner->GetName() : "");
            c.kind = contact_kind(ctx, partner);
            const IVP_U_Float_Point &n = IVP_PhysicsRT_Snapshot::cp_normal_ws(*cp);
            const IVP_U_Float_Point &p = IVP_PhysicsRT_Snapshot::cp_contact_ws(*cp);
            float dot = 0;
            for (int k = 0; k < 3; ++k) {
                c.normal[k] = static_cast<float>(n.k[k]);
                c.point[k] = static_cast<float>(p.k[k]);
                dot += c.normal[k] * (c.point[k] - (&centre.x)[k]);
            }
            if (dot < 0)
                for (float &v : c.normal) v = -v;
            c.pressure = IVP_PhysicsRT_Snapshot::cp_pressure(*cp);
            b.contact_count = total + 1;
        }
        ++total;
        IVP_Synapse_Friction *next = s->get_next();
        if (next == s || next == head) break;
        s = next;
    }
    b.contact_total = total;
    read_joints(core, b);
}

// The collision shape of a body in its core's space: every convex piece's points and triangles, as many as fit.
void write_shape(bts_view_shape &s, uint32_t id) {
    at(s.seq).fetch_add(1);  // odd: being written
    s.object = id;
    s.point_count = s.triangle_count = 0;
    IVP_Real_Object *real = g_engine ? real_of(g_engine->physics(), id) : nullptr;
    if (real && real->get_type() == IVP_POLYGON && real->get_surface_manager()) {
        IVP_Region_Scope outside(nullptr);   // looking on takes none of the world's memory
        IVP_U_BigVector<IVP_Compact_Ledge> ledges(16);
        real->get_surface_manager()->get_all_terminal_ledges(&ledges);
        double rco[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        if (const IVP_U_Quat *q = real->*CoreFObjectPeek::member()) {
            const double x = q->x, y = q->y, z = q->z, w = q->w;
            const double r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (w * y + x * z)},
                                    {2 * (w * z + x * y), 1 - 2 * (z * z + x * x), 2 * (y * z - w * x)},
                                    {2 * (x * z - w * y), 2 * (w * x + y * z), 1 - 2 * (y * y + x * x)}};
            std::memcpy(rco, r, sizeof r);
        }
        const IVP_U_Float_Point *shift = real->get_shift_core_f_object();
        for (int l = 0; l < ledges.len(); ++l) {
            const IVP_Compact_Ledge *ledge = ledges.element_at(l);
            const IVP_Compact_Poly_Point *points = ledge ? ledge->get_point_array() : nullptr;
            const int n = ledge ? ledge->get_n_triangles() : 0;
            if (!points || n <= 0 || s.triangle_count + uint32_t(n) > BTS_VIEW_SHAPE_TRIANGLES) continue;
            std::unordered_map<int, uint16_t> index;
            bool full = false;
            auto number = [&](int p) -> uint16_t {
                auto [it, fresh] = index.emplace(p, static_cast<uint16_t>(s.point_count));
                if (fresh) {
                    if (s.point_count >= BTS_VIEW_SHAPE_POINTS) {
                        full = true;
                        return 0;
                    }
                    for (int i = 0; i < 3; ++i) {
                        double v = shift ? shift->k[i] : 0.0;
                        for (int k = 0; k < 3; ++k) v += rco[i][k] * points[p].k[k];
                        s.points[s.point_count * 3 + uint32_t(i)] = static_cast<float>(v);
                    }
                    ++s.point_count;
                }
                return it->second;
            };
            const uint32_t points_before = s.point_count, triangles_before = s.triangle_count;
            const IVP_Compact_Triangle *tri = ledge->get_first_triangle();
            for (int t = 0; t < n; ++t, tri = tri->get_next_tri()) {
                for (int k = 0; k < 3; ++k) s.triangles[s.triangle_count * 3 + uint32_t(k)] = number(tri->get_edge(k)->get_start_point_index());
                ++s.triangle_count;
            }
            if (full) {  // this piece does not fit whole: left out, and the shape ends here
                s.point_count = points_before, s.triangle_count = triangles_before;
                break;
            }
        }
    }
    at(s.seq).fetch_add(1);  // even again
}

// The watches the core wrote, under the block's seqlock (0 where none).
void read_watches(uint32_t out[BTS_VIEW_WATCHES]) {
    std::fill(out, out + BTS_VIEW_WATCHES, 0u);
    for (int spin = 0; spin < 4096; ++spin) {
        const uint64_t s1 = at(g_probe->seq).load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        for (int k = 0; k < BTS_VIEW_WATCHES; ++k) out[k] = at(g_probe->watch[k]).load();
        std::atomic_thread_fence(std::memory_order_acquire);
        if (at(g_probe->seq).load(std::memory_order_relaxed) == s1) return;
    }
    std::fill(out, out + BTS_VIEW_WATCHES, 0u);
}

void write_bodies(long long frame, bool world, bts_view_body *out) {
    uint32_t watch[BTS_VIEW_WATCHES];
    read_watches(watch);
    CKContext *ctx = g_engine ? g_engine->context() : nullptr;
    for (int k = 0; k < BTS_VIEW_WATCHES; ++k) {
        if (!world || !ctx || !watch[k]) {
            out[k] = bts_view_body{};
            out[k].object = world ? 0 : watch[k];
            out[k].frame = frame;
            continue;
        }
        report(ctx, watch[k], frame, out[k]);
        if (at(g_probe->shapes[k].object).load() != watch[k]) write_shape(g_probe->shapes[k], watch[k]);
    }
}

// ---- Scripts (bts_view_script.h) -------------------------------------------------------------------------------------
#include "studio_view_scripts.inl"

// The nearest entity with a physics body on the ray through picture pixel (x, y) of the last picture drawn.
uint32_t pick_at(CKContext *ctx, float x, float y, uint32_t &object, std::string &name,
                 std::vector<std::pair<double, std::string>> *hits = nullptr) {
    object = 0;
    name.clear();
    const PickCamera &c = g_pick_camera;
    CKIpionManager *phys = g_engine ? g_engine->physics() : nullptr;
    if (!c.valid || !phys || c.width <= 0 || c.height <= 0) return BTS_PICK_NOTHING;
    // the lens as the render context's Pick: the field of view across the width, square pixels
    const double t = std::tan(double(c.fov) * 0.5);
    const double nx = (2.0 * x / c.width - 1.0) * t, ny = (double(c.height) - 2.0 * y) / c.width * t;
    const VxVector o(c.m[3][0], c.m[3][1], c.m[3][2]);
    VxVector d(float(c.m[2][0] + c.m[0][0] * nx + c.m[1][0] * ny), float(c.m[2][1] + c.m[0][1] * nx + c.m[1][1] * ny),
               float(c.m[2][2] + c.m[0][2] * nx + c.m[1][2] * ny));
    d.Normalize();
    const VxVector end = o + d * (c.back > 0 ? c.back : 10000.0f);
    double best = 1e30;
    CK3dEntity *hit = nullptr;
    IVP_Core *hit_core = nullptr;
    for (auto it = phys->m_PhysicsObjects.Begin(); it != phys->m_PhysicsObjects.End(); ++it) {
        auto *e = CK3dEntity::Cast(ctx->GetObject(it.GetKey()));
        IVP_Real_Object *real = (*it).m_RealObject;
        if (!e || !real || !real->get_core() || !e->GetCurrentMesh()) continue;
        VxIntersectionDesc desc;
        std::memset(&desc, 0, sizeof desc);
        // (Distance: the hit's place along the segment times the segment's world length, so the same in every
        // entity's frame)
        if (!e->RayIntersection(&o, &end, &desc, nullptr, CKRAYINTERSECTION_SEGMENT)) continue;
        if (hits) hits->emplace_back(desc.Distance, e->GetName() ? e->GetName() : "-");
        if (desc.Distance < best) best = desc.Distance, hit = e, hit_core = real->get_core();
    }
    if (!hit) return BTS_PICK_NOTHING;
    object = hit->GetID();
    name = hit->GetName() ? hit->GetName() : "";
    const char *n = hit->GetName();
    if (n && (!std::strcmp(n, "Ball_Wood") || !std::strcmp(n, "Ball_Stone") || !std::strcmp(n, "Ball_Paper"))) return BTS_PICK_BALL;
    return hit_core->physical_unmoveable ? BTS_PICK_FIXED : BTS_PICK_MECHANISM;
}

// A pick the core asked for: answered while the engine stands at the picture clicked, else STALE.
void answer_pick() {
    if (!g_probe || !g_engine) return;
    const uint64_t seq = at(g_probe->pick_seq).load(std::memory_order_acquire);
    if (seq == at(g_probe->pick_done).load(std::memory_order_acquire)) return;
    const long long frame = static_cast<long long>(at(g_view->engine_frame).load(std::memory_order_acquire));
    uint32_t kind = BTS_PICK_STALE, object = 0;
    std::string name;
    if (g_probe->pick_frame == frame && frame == g_drawn_frame && g_probe->pick_extras == g_drawn_serial)
        kind = pick_at(g_engine->context(), g_probe->pick_x, g_probe->pick_y, object, name);
    g_probe->pick_kind = kind;
    g_probe->pick_object = object;
    copy_name(g_probe->pick_name, sizeof g_probe->pick_name, name.c_str());
    std::fprintf(stderr, "render: view: pick at frame %lld (%.0f, %.0f): kind %u, %s\n", frame, g_probe->pick_x,
                 g_probe->pick_y, kind, name.empty() ? "-" : name.c_str());
    at(g_probe->pick_done).store(seq, std::memory_order_release);
}

// --view-probe-test: every moving body reported, and a pick at the picture's centre.
void probe_test(CKContext *ctx, long long frame) {
    CKIpionManager *phys = g_engine ? g_engine->physics() : nullptr;
    if (!phys) return;
    static bts_view_shape shape;
    bts_view_body body;
    int count = 0;
    for (auto it = phys->m_PhysicsObjects.Begin(); it != phys->m_PhysicsObjects.End(); ++it) {
        IVP_Real_Object *real = (*it).m_RealObject;
        if (!real || !real->get_core() || real->get_core()->physical_unmoveable) continue;
        report(ctx, it.GetKey(), frame, body);
        write_shape(shape, it.GetKey());
        ++count;
        for (uint32_t k = 0; o.frames.count(frame) && k < body.joint_count; ++k) {  // (listed on the frames saved only)
            const bts_view_joint &j = body.joints[k];
            std::fprintf(stderr, "render: view: probe test joint %s: kind %u flags %u partner %s at %.2f %.2f %.2f (other %.2f "
                         "%.2f %.2f) axis %.3f %.3f %.3f limits %.3f %.3f spring %.2f %.2f %.2f\n", body.name, j.kind, j.flags,
                         j.partner[0] ? j.partner : "-", j.anchor[0], j.anchor[1], j.anchor[2], j.other[0], j.other[1],
                         j.other[2], j.axis[0], j.axis[1], j.axis[2], j.lower, j.upper, j.rest_length, j.constant, j.damping);
        }
    }
    uint32_t object = 0;
    std::string name;
    const uint32_t kind = pick_at(ctx, float(g_pick_camera.width) * 0.5f, float(g_pick_camera.height) * 0.5f, object, name);
    std::fprintf(stderr, "render: view: probe test at frame %lld: %d moving bodies, centre pick kind %u %s\n", frame,
                 count, kind, name.empty() ? "-" : name.c_str());
}

void pick_test(CKContext *ctx, long long frame) {
    for (const auto &[x, y] : o.pick_points) {
        std::vector<std::pair<double, std::string>> hits;
        uint32_t object = 0;
        std::string name;
        const uint32_t kind = pick_at(ctx, x, y, object, name, &hits);
        std::sort(hits.begin(), hits.end());
        std::string list;
        for (size_t i = 0; i < hits.size() && i < 3; ++i) list += " " + hits[i].second + "@" + std::to_string(hits[i].first);
        std::fprintf(stderr, "render: view: pick test at frame %lld (%.0f, %.0f): kind %u%s\n", frame, x, y, kind, list.c_str());
    }
}

// --view-camera-object: one camera object, made at the first draw from an own camera (as TravelMode makes its
// TravelCam), placed as own_camera places the viewpoint, with the game camera's lens; the viewpoint is attached to it
// for the draw and back to the game camera after.
CKCamera *g_object_camera = nullptr;

void render_from_object(CKRenderContext *rc, bool read, const Extras &extras) {
    CKCamera *game = rc->GetAttachedCamera();
    CKContext *ctx = rc->GetCKContext();
    if (!g_object_camera) {
        g_object_camera = static_cast<CKCamera *>(ctx->CreateObject(CKCID_CAMERA, const_cast<char *>("BtsViewCam")));
        std::fprintf(stderr, "render: view: camera object made (id %u)\n", unsigned(g_object_camera->GetID()));
    }
    if (!game) {
        shared::render(rc, read);
        return;
    }
    CKCamera *cam = g_object_camera;
    cam->SetWorldMatrix(game->GetWorldMatrix());
    int w = 0, h = 0;
    game->GetAspectRatio(w, h);
    cam->SetAspectRatio(w, h);
    cam->SetFov(game->GetFov());
    cam->SetFrontPlane(game->GetFrontPlane());
    cam->SetBackPlane(game->GetBackPlane());
    g_hook_extras = extras, g_hook_ctx = ctx;
    own_camera(cam);
    rc->AttachViewpointToCamera(cam);
    shared::render(rc, read);
    rc->AttachViewpointToCamera(game);
}

// shared::render with the ghosts drawn into it, seen from the Game View's own camera when it is on. The step is prepared.
void render_with(CKRenderContext *rc, bool read, const Extras &extras) {
    void *arg = const_cast<std::vector<bts_view_ghost> *>(&extras.ghosts);
    if (!extras.ghosts.empty()) rc->AddPostRenderCallBack(draw_ghosts, arg, FALSE, FALSE);
    const bool own = extras.camera == BTS_VIEW_CAMERA_ORBIT || extras.camera == BTS_VIEW_CAMERA_FREE;
    if (own && o.camera_object) {
        render_from_object(rc, read, extras);
        if (!extras.ghosts.empty()) rc->RemovePostRenderCallBack(draw_ghosts, arg);
        return;
    }
    // A detached viewpoint keeps its own pose during Render. No extra camera
    // object, game ID or hook inside the renderer is needed.
    CKCamera *game = rc->GetAttachedCamera();
    CK3dEntity *eye = rc->GetViewpoint();
    VxMatrix saved;
    if (own && eye) {
        saved = eye->GetWorldMatrix();
        if (game) rc->DetachViewpointFromCamera();
        g_hook_extras = extras;
        g_hook_ctx = rc->GetCKContext();
        if (game) eye->SetWorldMatrix(game->GetWorldMatrix(), FALSE);
        own_camera(eye);
    }
    shared::render(rc, read);
    keep_pick_camera(rc);
    if (own && eye) {
        if (game) rc->AttachViewpointToCamera(game);
        else eye->SetWorldMatrix(saved, FALSE);
    }
    if (!extras.ghosts.empty()) rc->RemovePostRenderCallBack(draw_ghosts, arg);
}

// Ball and in-game camera from a trace record (render-spike 7, 9 recommendation 10). The camera's right and up axes
// are rebuilt assuming no roll (left-handed: right = up x forward); the camera's target goes on the forward axis
// (Render() turns a target camera to its target), and the sky box to the camera. The ball types that are not the
// record's are hidden. Moving bodies, the HUD and script animations stay as they are in this process.
void pose(CKContext *ctx, const bts_trace_record &r) {
    static const char *balls[] = {"Ball_Wood", "Ball_Stone", "Ball_Paper"};
    for (int type = 1; type <= 3; ++type) {
        auto *ball = static_cast<CK3dEntity *>(
            ctx->GetObjectByNameAndParentClass(const_cast<char *>(balls[type - 1]), CKCID_3DENTITY, nullptr));
        if (!ball) continue;
        if (type != r.ball_type || !(r.flags & BTS_TF_BALL)) {
            ball->Show(CKHIDE);
            continue;
        }
        VxMatrix m;
        m.SetIdentity();
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 3; ++col) m[row][col] = r.ball_matrix[3 * row + col];
        ball->SetWorldMatrix(m);
        ball->Show(CKSHOW);
    }
    auto *cam = static_cast<CK3dEntity *>(
        ctx->GetObjectByNameAndParentClass(const_cast<char *>("InGameCam"), CKCID_3DENTITY, nullptr));
    if (!cam || !(r.flags & BTS_TF_CAMERA)) return;
    VxVector z(r.camera_dir[0], r.camera_dir[1], r.camera_dir[2]);
    z.Normalize();
    VxVector x = CrossProduct(VxVector(0, 1, 0), z);
    x.Normalize();
    const VxVector y = CrossProduct(z, x);
    VxMatrix m;
    m.SetIdentity();
    for (int k = 0; k < 3; ++k) {
        m[0][k] = x[k];
        m[1][k] = y[k];
        m[2][k] = z[k];
        m[3][k] = r.camera_pos[k];
    }
    cam->SetWorldMatrix(m);
    const VxVector pos(r.camera_pos[0], r.camera_pos[1], r.camera_pos[2]);
    if (CKIsChildClassOf(cam, CKCID_TARGETCAMERA))
        if (CK3dEntity *target = static_cast<CKCamera *>(cam)->GetTarget()) {
            const VxVector ahead = pos + z * 10.0f;
            target->SetPosition(&ahead);
        }
    if (auto *sky = static_cast<CK3dEntity *>(
            ctx->GetObjectByNameAndParentClass(const_cast<char *>("TT_Sky_Entity"), CKCID_3DENTITY, nullptr)))
        sky->SetPosition(&pos);
}

[[noreturn]] void pose_loop(headless_engine &engine) {
    std::fprintf(stderr, "render: view: posing from frame %lld on\n",
                 static_cast<long long>(at(g_view->engine_frame).load()));
    CKContext *ctx = engine.context();
    CKRenderContext *rc = engine.render_context();
    uint64_t served = at(g_view->pose_done).load(), beat = at(g_view->core_beat).load();
    auto beat_seen = clock_type::now();
    std::vector<unsigned char> rgba;
    for (;;) {
        if (at(g_view->quit).load()) exit_now(0);
        const uint64_t b = at(g_view->core_beat).load();
        if (b != beat) beat = b, beat_seen = clock_type::now();
        else if (clock_type::now() - beat_seen > std::chrono::seconds(60)) exit_now(0);   // the core is gone
        const uint64_t seq = at(g_view->pose_seq).load(std::memory_order_acquire);
        if (seq == served) {
            studio_ipc::sleep_ms(1);
            continue;
        }
        bts_trace_record r;
        std::memcpy(&r, &g_view->pose_record, sizeof r);
        const auto t0 = clock_type::now();
        pose(ctx, r);
        Extras extras;
        const uint64_t serial = read_extras(extras);
        shared::prepare(rc);
        render_with(rc, true, extras);
        int w = 0, h = 0;
        if (!shared::take_shot(w, h, rgba)) fail("the read-back of a posed frame failed");
        publish(r.frame, BTS_VIEW_PIC_POSED, w, h, rgba,
                std::chrono::duration<double, std::milli>(clock_type::now() - t0).count(), serial);
        served = seq;
        at(g_view->pose_done).store(seq, std::memory_order_release);
    }
}

// Above the game's camera and looking up: the sky box is in view and the floors are not.
Extras elsewhere(CKRenderContext *rc) {
    Extras e;
    const CK3dEntity *eye = rc->GetAttachedCamera() ? rc->GetAttachedCamera() : rc->GetViewpoint();
    const VxMatrix &m = eye->GetWorldMatrix();
    e.camera = BTS_VIEW_CAMERA_FREE, e.pitch = -80.0f;
    e.pos[0] = m[3][0], e.pos[1] = m[3][1] + 40.0f, e.pos[2] = m[3][2];
    return e;
}

void after_tick(headless_engine &engine) {
    static bool checked = false;
    if (!checked) {
        checked = true;
        shared::check_driver(engine);
    }
    const long long frame = static_cast<long long>(engine.ticks()) - g_frame0 - 1;
    if (frame < 0) {
        bmmo::sim::UpdateViewWithoutDrawing(engine.render_context(), engine.view_mode());
        return;
    }
    static long long last_frame = -1;
    static bool resumed = false;
    resumed |= frame != last_frame + 1;
    last_frame = frame;
    CKContext *ctx = engine.context();
    g_engine = &engine;
    if (g_probe || o.probe_test) track(engine);
    bool draw, read;
    if (g_view) {
        if (at(g_view->mode).load(std::memory_order_acquire) == BTS_VIEW_MODE_POSE) pose_loop(engine);
        draw = read = at(g_view->target).load(std::memory_order_acquire) == frame;
    } else {
        read = o.frames.count(frame) != 0;
        draw = read || (o.draw_every > 0 && frame % o.draw_every == 0);
    }
    if (!draw) {
        bmmo::sim::UpdateViewWithoutDrawing(engine.render_context(), engine.view_mode());
    } else {
        const auto t0 = clock_type::now();
        Extras extras;
        const uint64_t serial = g_view ? read_extras(extras) : 0;
        if (!g_view && o.ghost_test) extras.ghosts = test_ghosts(ctx);
        if (!g_view && o.camera_test)
            extras.camera = BTS_VIEW_CAMERA_ORBIT, extras.yaw = o.cam_yaw, extras.pitch = o.cam_pitch, extras.distance = o.cam_distance;
        shared::prepare(engine.render_context());
        if (o.elsewhere) {
            render_with(engine.render_context(), read && !resumed, extras);
            render_with(engine.render_context(), false, elsewhere(engine.render_context()));
        }
        render_with(engine.render_context(), read && (resumed || !o.elsewhere), extras);
        if (read && g_view) g_drawn_frame = frame, g_drawn_serial = serial;
        if (!g_view && o.probe_test) probe_test(ctx, frame);
        if (!g_view && read && !o.pick_points.empty()) pick_test(ctx, frame);
        if (!g_view && o.script_test) script_test(ctx, frame);
        if (read) {
            std::vector<unsigned char> rgba;
            int w = 0, h = 0;
            if (!shared::take_shot(w, h, rgba)) fail("the read-back of frame " + std::to_string(frame) + " failed");
            const double ms = std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();
            if (g_view) {
                publish(frame, BTS_VIEW_PIC_EXACT, w, h, rgba, ms, serial);
            } else if (g_studio_pictures.sink && g_studio_pictures.sink(frame, w, h, rgba, ms)) {
                // taken by the host (the snapshot gate's picture comparison)
            } else {
                const std::string path = (o.dir / ("frame_" + std::to_string(frame) + ".png")).string();
                std::error_code ec;
                std::filesystem::create_directories(o.dir, ec);
                const bool ok = shared::save_png(path, w, h, rgba);
                std::fprintf(stderr, "render: view: frame %lld in %.2f ms, %s %s\n", frame, ms,
                             ok ? "saved" : "COULD NOT SAVE", path.c_str());
            }
        }
    }
    if (g_view) at(g_view->engine_frame).store(frame, std::memory_order_release);
    if (g_script) answer_script(frame);  // a script request, at the frame just played
}

// While a run waits for input: the frame last played drawn again when it is the target and the ghosts changed since it
// was drawn (or it was not drawn at all: the target came back to it after the engine passed it).
void waiting() {
    if (!g_view || !g_ghosts || !g_engine ||
        at(g_view->mode).load(std::memory_order_acquire) != BTS_VIEW_MODE_PLAY)
        return;
    answer_pick();
    const long long frame = static_cast<long long>(at(g_view->engine_frame).load(std::memory_order_acquire));
    if (frame >= 0) answer_script(frame);
    if (frame < 0 || at(g_view->target).load(std::memory_order_acquire) != frame) return;
    Extras extras;
    const uint64_t serial = read_extras(extras);
    if (frame == g_drawn_frame && serial == g_drawn_serial) return;
    const auto t0 = clock_type::now();
    if (frame != g_drawn_frame && g_engine->view_mode() == bmmo::sim::view_update::off)
        shared::prepare(g_engine->render_context());
    render_with(g_engine->render_context(), true, extras);
    std::vector<unsigned char> rgba;
    int w = 0, h = 0;
    if (!shared::take_shot(w, h, rgba)) fail("the read-back of frame " + std::to_string(frame) + " failed");
    g_drawn_frame = frame, g_drawn_serial = serial;
    publish(frame, BTS_VIEW_PIC_EXACT, w, h, rgba, std::chrono::duration<double, std::milli>(clock_type::now() - t0).count(),
            serial);
}

bool parse_list(const char *s, std::set<long long> &out) {
    for (const char *p = s; *p;) {
        char *end = nullptr;
        out.insert(std::strtoll(p, &end, 10));
        if (end == p) return false;
        p = *end == ',' ? end + 1 : end;
    }
    return true;
}
}  // namespace

bool studio_view_take_options(std::vector<char *> &args) {
    std::vector<char *> rest;
    o.dir = std::filesystem::current_path();   // before the host changes the working directory to GAME/Bin
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i] ? args[i] : "";
        const bool has = i + 1 < args.size();
        bool ok = true;
        if (a == "--view-shm" && has) o.shm = args[++i];
        else if (a == "--view-dir" && has) o.dir = std::filesystem::absolute(args[++i]);
        else if (a == "--view-frames" && has) ok = parse_list(args[++i], o.frames);
        else if (a == "--view-draw-every" && has) o.draw_every = std::atoll(args[++i]);
        else if (a == "--view-ghost-test") o.ghost_test = true;
        else if (a == "--view-elsewhere") o.elsewhere = true;
        else if (a == "--view-camera-object") o.camera_object = true;
        else if (a == "--view-probe-test") o.probe_test = true;
        else if (a == "--view-script-test") o.script_test = true;
        else if (a == "--view-pick-test" && has) {
            for (const char *p = args[++i]; p && *p;) {
                float x = 0, y = 0;
                int n = 0;
                if (std::sscanf(p, "%f,%f%n", &x, &y, &n) != 2) {
                    ok = false;
                    break;
                }
                o.pick_points.emplace_back(x, y);
                p += n;
                if (*p == ';') ++p;
            }
        }
        else if (a == "--view-camera-test" && has)
            ok = std::sscanf(args[++i], "%f,%f,%f", &o.cam_yaw, &o.cam_pitch, &o.cam_distance) == 3, o.camera_test = true;
        else rest.push_back(args[i]);
        if (!ok) {
            std::fprintf(stderr, "render: bad value for %s\n", std::string(a).c_str());
            return false;
        }
    }
    args = rest;
    return true;
}

void studio_view_install(int frame0_tick) {
    if (o.shm.empty() && o.frames.empty() && o.draw_every <= 0) return;
    g_frame0 = frame0_tick;
    if (o.shm.empty() && !o.frames.empty()) {   // batch pictures: the host's snapshot gate may take them
        g_studio_pictures.available = true;
        g_studio_pictures.save_png = shared::save_png;
    }
    if (!o.shm.empty()) {
        std::string error;
        uint8_t *block = studio_ipc::map_shared(o.shm, error);
        if (!block) fail(error);
        g_view = reinterpret_cast<bts_view_header *>(block);
        if (g_view->magic != BTS_VIEW_MAGIC || g_view->version != BTS_VIEW_VERSION) {
            g_view = nullptr;
            fail("the view block " + o.shm + " is not a version " + std::to_string(BTS_VIEW_VERSION) + " view block");
        }
        at(g_view->engine_frame).store(-1);
        // the ghost block, when the core made one (an older core's block has pictures there)
        if (g_view->total_size >= BTS_VIEW_GHOST_OFFSET + sizeof(bts_view_ghost_block)) {
            auto *gb = reinterpret_cast<bts_view_ghost_block *>(block + BTS_VIEW_GHOST_OFFSET);
            if (gb->magic == BTS_VIEW_GHOST_MAGIC && gb->version == BTS_VIEW_GHOST_VERSION) {
                g_ghosts = gb;
                at(g_ghosts->engine_reads).store(1, std::memory_order_release);
                g_studio_pictures.waiting = waiting;
            }
        }
        // the probe block likewise (bts_view_probe.h)
        if (g_ghosts && g_view->total_size >= BTS_VIEW_PROBE_OFFSET + sizeof(bts_view_probe_block)) {
            auto *pb = reinterpret_cast<bts_view_probe_block *>(block + BTS_VIEW_PROBE_OFFSET);
            if (pb->magic == BTS_VIEW_PROBE_MAGIC && pb->version == BTS_VIEW_PROBE_VERSION) {
                g_probe = pb;
                at(g_probe->engine_reads).store(1, std::memory_order_release);
            }
        }
        // and the script block (bts_view_script.h)
        if (g_probe && g_view->total_size >= BTS_VIEW_SCRIPT_OFFSET + sizeof(bts_view_script_block)) {
            auto *sb = reinterpret_cast<bts_view_script_block *>(block + BTS_VIEW_SCRIPT_OFFSET);
            if (sb->magic == BTS_VIEW_SCRIPT_MAGIC && sb->version == BTS_VIEW_SCRIPT_VERSION) {
                g_script = sb;
                at(g_script->engine_reads).store(1, std::memory_order_release);
            }
        }
        // After a restore to state s the next frame ticked is s: engine_frame goes back to s - 1 (it may go down), so
        // the core's pacing and its drain agree. Drawing from s on follows the view block's target as before; the
        // tick count the frames are numbered from is restored with the state.
        g_studio_pictures.restored = [](int64_t s) {
            at(g_view->engine_frame).store(s - 1, std::memory_order_release);
            g_tracks.clear(), g_last_psi = -1;  // the speeds before the state are not this run's
        };
        at(g_view->attached).store(1, std::memory_order_release);
    }
#if defined(__linux__)
    // A hidden window on Wayland hangs at the first present (render-spike 6.2): use X11 (XWayland) when there is one.
    if (!std::getenv("SDL_VIDEO_DRIVER") && std::getenv("WAYLAND_DISPLAY")) {
        if (std::getenv("DISPLAY")) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
        else fail("only a Wayland display: the hidden render window needs X11 (XWayland), since it hangs on Wayland");
    }
#endif
    studio_render_shared::after_tick = after_tick;
}
