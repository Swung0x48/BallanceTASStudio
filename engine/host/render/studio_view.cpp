// The Game View's picture mode of the render engine (docs/engine.md 11). The engine plays the record as an ordinary
// IPC run; the core paces it through input_count and names the frame to draw in the view block (bts_proto.h), and
// this module draws and reads back only that frame. Every other tick gets the camera turn Render() would make
// (look_at), so the camera's state does not depend on which frames were drawn (the trace's camera_dir, the direction to
// the camera's target, never reads the turn). The boot and hidden ticks are not drawn.
//
//   --view-shm NAME          the view block the core created (IPC mode)
//   --view-frames LIST       batch mode: draw only these frames and save them as DIR/frame_<i>.png (with the host's
//                            --ss-pictures the snapshot gate takes them instead and compares them, studio_host.h)
//   --view-dir DIR           where those go (default: the working directory at start-up)
//   --view-draw-every N      batch mode, a diagnostic: also draw (without reading back) every N-th frame
//   --view-ghost-test        batch mode, a diagnostic: every frame drawn has 8 ghosts at the player ball (a check that
//                            ghosts leave the world as it is)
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
// place turned about the ball, through render patch 0002's viewpoint hook (own_camera, render_with); the camera entity
// itself is not touched.

#include "studio_render.h"
#include "studio_host.h"
#include "studio_ck_state.h"
#include "bts_proto.h"
#include "bts_view_ghosts.h"
#include "headless_engine.hpp"

#include "CKAll.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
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
    bool camera_test = false;  // --view-camera-test YAW,PITCH,DISTANCE
    float cam_yaw = 0, cam_pitch = 0, cam_distance = 1;
    // --view-camera-object (diagnostic): the own camera as a camera object of its own the viewpoint is attached to
    // for a draw (BML+ TravelMode's way), instead of patch 0002's viewpoint hook, to see whether the object changes runs
    bool camera_object = false;
    std::filesystem::path dir;
} o;

bts_view_header *g_view = nullptr;
bts_view_ghost_block *g_ghosts = nullptr;   // in the view block, when the core made it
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

void publish(long long frame, uint32_t kind, int width, int height, const std::vector<unsigned char> &rgba, double ms,
             uint64_t ghost_serial) {
    if (static_cast<uint32_t>(width) != g_view->width || static_cast<uint32_t>(height) != g_view->height)
        fail("the picture is " + std::to_string(width) + "x" + std::to_string(height) + ", the view block's " +
             std::to_string(g_view->width) + "x" + std::to_string(g_view->height));
    const uint64_t n = at(g_view->published).load(std::memory_order_acquire);
    bts_view_slot &s = g_view->slots[n % BTS_VIEW_SLOTS];
    at(s.seq).fetch_add(1);   // odd: being written
    if (g_ghosts) at(g_ghosts->slot_serial[n % BTS_VIEW_SLOTS]).store(ghost_serial);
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
// back after each ghost. Each mesh's picture record is kept before its first ghost and written back after the last
// (BtsCkAccess::mesh_keep), since a draw with other materials builds other render groups in it.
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
    std::vector<std::pair<CKMesh *, bts_ss::bytes>> kept;
    for (const bts_view_ghost &gh : list) {
        if (gh.ball_type < 1 || gh.ball_type > 3) continue;
        auto *ball = static_cast<CK3dEntity *>(
            ctx->GetObjectByNameAndParentClass(const_cast<char *>(balls[gh.ball_type - 1]), CKCID_3DENTITY, nullptr));
        CKMesh *mesh = ball ? ball->GetCurrentMesh() : nullptr;
        if (!mesh) continue;
        if (std::none_of(kept.begin(), kept.end(), [&](const auto &k) { return k.first == mesh; })) {
            kept.emplace_back(mesh, bts_ss::bytes{});
            BtsCkAccess::mesh_keep(mesh, kept.back().second);
        }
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
    for (const auto &k : kept)
        if (!BtsCkAccess::mesh_put_back(ctx, k.first, k.second))
            fail(std::string("the mesh ") + (k.first->GetName() ? k.first->GetName() : "?") +
                 " could not be put back after the ghost balls were drawn");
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
// Render patch 0002's hook: CKRenderedScene::Draw calls it, when set, right after it puts the viewpoint (the render
// context's root entity) on the attached camera, and builds the frustum and the view from what it leaves there. The
// camera entity, its target and everything the game reads stay as they are; render_with puts the viewpoint back on
// the camera after the draw, as a draw without the hook leaves it.
}  // namespace
extern void (*bts_viewpoint_hook)(CK3dEntity *viewpoint);
namespace {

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

// shared::render with the ghosts drawn into it, seen from the Game View's own camera when it is on.
void render_with(CKRenderContext *rc, bool read, const Extras &extras) {
    void *arg = const_cast<std::vector<bts_view_ghost> *>(&extras.ghosts);
    if (!extras.ghosts.empty()) rc->AddPostRenderCallBack(draw_ghosts, arg, FALSE, FALSE);
    const bool own = extras.camera == BTS_VIEW_CAMERA_ORBIT || extras.camera == BTS_VIEW_CAMERA_FREE;
    if (own && o.camera_object) {
        render_from_object(rc, read, extras);
        if (!extras.ghosts.empty()) rc->RemovePostRenderCallBack(draw_ghosts, arg);
        return;
    }
    if (own) g_hook_extras = extras, g_hook_ctx = rc->GetCKContext(), bts_viewpoint_hook = own_camera;
    shared::render(rc, read);
    if (own) {
        bts_viewpoint_hook = nullptr;
        // the viewpoint back on the camera, as Draw leaves it without the hook
        if (CKCamera *cam = rc->GetAttachedCamera(); cam && rc->GetViewpoint())
            rc->GetViewpoint()->SetWorldMatrix(cam->GetWorldMatrix(), FALSE);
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
        render_with(rc, true, extras);
        int w = 0, h = 0;
        if (!shared::take_shot(w, h, rgba)) fail("the read-back of a posed frame failed");
        publish(r.frame, BTS_VIEW_PIC_POSED, w, h, rgba,
                std::chrono::duration<double, std::milli>(clock_type::now() - t0).count(), serial);
        served = seq;
        at(g_view->pose_done).store(seq, std::memory_order_release);
    }
}

void after_tick(headless_engine &engine) {
    static bool checked = false;
    if (!checked) {
        checked = true;
        shared::check_driver(engine);
    }
    const long long frame = static_cast<long long>(engine.ticks()) - g_frame0 - 1;
    if (frame < 0) return;   // boot and hidden ticks: not drawn (render-spike 9, recommendation 6)
    CKContext *ctx = engine.context();
    g_engine = &engine;
    bool draw, read;
    if (g_view) {
        if (at(g_view->mode).load(std::memory_order_acquire) == BTS_VIEW_MODE_POSE) pose_loop(engine);
        draw = read = at(g_view->target).load(std::memory_order_acquire) == frame;
    } else {
        read = o.frames.count(frame) != 0;
        draw = read || (o.draw_every > 0 && frame % o.draw_every == 0);
    }
    if (!draw) {
        shared::look_at(ctx);
    } else {
        const auto t0 = clock_type::now();
        Extras extras;
        const uint64_t serial = g_view ? read_extras(extras) : 0;
        if (!g_view && o.ghost_test) extras.ghosts = test_ghosts(ctx);
        if (!g_view && o.camera_test)
            extras.camera = BTS_VIEW_CAMERA_ORBIT, extras.yaw = o.cam_yaw, extras.pitch = o.cam_pitch, extras.distance = o.cam_distance;
        render_with(engine.render_context(), read, extras);
        if (read && g_view) g_drawn_frame = frame, g_drawn_serial = serial;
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
}

// While a run waits for input: the frame last played drawn again when it is the target and the ghosts changed since it
// was drawn (or it was not drawn at all: the target came back to it after the engine passed it).
void waiting() {
    if (!g_view || !g_ghosts || !g_engine ||
        at(g_view->mode).load(std::memory_order_acquire) != BTS_VIEW_MODE_PLAY)
        return;
    const long long frame = static_cast<long long>(at(g_view->engine_frame).load(std::memory_order_acquire));
    if (frame < 0 || at(g_view->target).load(std::memory_order_acquire) != frame) return;
    Extras extras;
    const uint64_t serial = read_extras(extras);
    if (frame == g_drawn_frame && serial == g_drawn_serial) return;
    const auto t0 = clock_type::now();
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
        else if (a == "--view-camera-object") o.camera_object = true;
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
        // After a restore to state s the next frame ticked is s: engine_frame goes back to s - 1 (it may go down), so
        // the core's pacing and its drain agree. Drawing from s on follows the view block's target as before; the
        // tick count the frames are numbered from is restored with the state.
        g_studio_pictures.restored = [](int64_t s) { at(g_view->engine_frame).store(s - 1, std::memory_order_release); };
        at(g_view->attached).store(1, std::memory_order_release);
    }
#if defined(__linux__)
    // A hidden window on Wayland hangs at the first present (render-spike 6.2): use X11 (XWayland) when there is one.
    if (!std::getenv("SDL_VIDEO_DRIVER") && std::getenv("WAYLAND_DISPLAY")) {
        if (std::getenv("DISPLAY")) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
        else fail("only a Wayland display: the hidden render window needs X11 (XWayland), since it hangs on Wayland");
    }
#endif
    bmmo::sim::g_render_hooks.after_tick = after_tick;
}
