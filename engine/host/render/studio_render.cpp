// Render build of the engine host (studio_render.h, docs/render-spike.md). The engine calls the hooks installed here
// (engine/patches/render): window() before the CK context exists, after_tick() at the end of every tick, after
// Process. The host passes both callbacks to the shared engine. The render manager's
// "Default Mat" is made at the composition load in every build (engine/patches/common/0004, docs/engine.md 9).

#include "studio_render.h"
#include "bts_proto.h"
#include "headless_engine.hpp"

#include "CKAll.h"
#include "CKSceneGraph.h"
#include "RCK3dEntity.h"
#include "RCKRenderManager.h"

#include <SDL3/SDL.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../submodule/Ballanced/Source/VxMath/deps/stb/stb_image_write.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using bmmo::sim::headless_engine;
using clock_type = std::chrono::steady_clock;

enum class readback { none, dump, shot, shot_async, dump_in_callback };

struct options {
    int width = 0, height = 0;   // 0: no --render
    bool off = false;
    bool vsync = false;
    bool lookat_only = false;
    std::set<long long> count_objects;
    long long list_2d = -1000000;   // none
    readback mode = readback::none;
    std::set<long long> save;
    std::filesystem::path dir;
    long long stale_check = -1;
    std::string pose_trace;
    long long pose_at = -1;
    std::vector<long long> pose_frames;
    long long stats_every = 2000;
} g;

int g_frame0_tick = 0;

// A picture read back from the back buffer: 32-bit pixels as the GPU gave them, rows top to bottom, no padding.
struct picture {
    int width = 0, height = 0;
    VX_PIXELFORMAT format = UNKNOWN_PF;
    std::vector<unsigned char> raw;
};

struct stats {
    long long frames = 0;
    double render_ms = 0, readback_ms = 0;
} g_stats;

bool parse_list(const char *s, std::vector<long long> &out) {
    for (const char *p = s; *p;) {
        char *end = nullptr;
        out.push_back(std::strtoll(p, &end, 10));
        if (end == p) return false;
        p = *end == ',' ? end + 1 : end;
    }
    return true;
}

// RGB from the format's channel masks (8-bit channels), for the PNG only.
std::vector<unsigned char> to_rgb(const picture &p) {
    VxImageDescEx d;
    VxPixelFormat2ImageDesc(p.format, d);
    const auto shift = [](uint32_t mask) {
        int s = 0;
        while (mask && !((mask >> s) & 1u)) ++s;
        return s;
    };
    const int sr = shift(d.RedMask), sg = shift(d.GreenMask), sb = shift(d.BlueMask);
    std::vector<unsigned char> rgb(static_cast<size_t>(p.width) * p.height * 3);
    for (size_t i = 0, n = static_cast<size_t>(p.width) * p.height; i < n; ++i) {
        uint32_t v;
        std::memcpy(&v, p.raw.data() + 4 * i, 4);
        rgb[3 * i] = static_cast<unsigned char>(v >> sr);
        rgb[3 * i + 1] = static_cast<unsigned char>(v >> sg);
        rgb[3 * i + 2] = static_cast<unsigned char>(v >> sb);
    }
    return rgb;
}

bool save_png(const picture &p, const std::string &name) {
    const std::filesystem::path path = g.dir / name;
    const std::vector<unsigned char> rgb = to_rgb(p);
    const bool ok = p.width > 0 && stbi_write_png(path.string().c_str(), p.width, p.height, 3, rgb.data(),
                                                  p.width * 3) != 0;
    std::fprintf(stderr, "render: %s %s\n", ok ? "saved" : "COULD NOT SAVE", path.string().c_str());
    return ok;
}

// Copies height rows of width 32-bit pixels (pitch bytes apart, bottom-up when yflip) into p.
void copy_rows(picture &p, int width, int height, VX_PIXELFORMAT format, const void *data, size_t pitch, bool yflip) {
    p.width = width;
    p.height = height;
    p.format = format;
    const size_t row = static_cast<size_t>(width) * 4;
    p.raw.resize(row * height);
    for (int y = 0; y < height; ++y)
        std::memcpy(p.raw.data() + row * y,
                    static_cast<const unsigned char *>(data) + pitch * static_cast<size_t>(yflip ? height - 1 - y : y), row);
}

// CKRenderContext::DumpToMemory after Render(): the CK API the design names (10.2).
bool read_dump(CKRenderContext *rc, picture &p) {
    std::vector<unsigned char> raw(static_cast<size_t>(g.width) * g.height * 4 + 64);
    VxImageDescEx desc;
    desc.Image = raw.data();
    const int size = rc->DumpToMemory(nullptr, VXBUFFER_BACKBUFFER, desc);
    if (size <= 0 || desc.BitsPerPixel != 32 || static_cast<size_t>(size) > raw.size()) return false;
    copy_rows(p, desc.Width, desc.Height, VxImageDesc2PixelFormat(desc), raw.data(), desc.BytesPerLine, false);
    return true;
}

// Read through the public context only after the frame has finished.
picture g_shot;
bool g_have_shot = false;

// Design 10.2's placement: DumpToMemory from inside the frame, in a post-sprite callback (--readback dump-in-callback).
int g_dump_in_callback = -1;   // the last call's result: the image size, or 0 when DumpToMemory refused
void dump_in_callback(CKRenderContext *rc, void *) {
    picture p;
    g_dump_in_callback = read_dump(rc, p) ? static_cast<int>(p.raw.size()) : 0;
}

bool wait_shot(picture &p) {
    if (!g_have_shot) return false;
    g_have_shot = false;
    std::swap(p, g_shot);
    return true;
}

// A draw leaves the world as the step left it, but for caches and the shadow's channels. It turns sprites to the eye,
// TT Sky moves its box there, and the frustum tests mark what they saw, which TT Simple Shadow reads at the next draw.
// Kept, a picture would depend on the draws before it, and a snapshot on the Game View's camera. The list of transparent
// objects starts empty for the same reason.
class unchanged_world {
    struct entity {
        RCK3dEntity *e;
        VxMatrix local, world;
        VxRect extents;
        CKDWORD flags, seen;
    };
    CKRenderContext *rc_;
    RCKRenderManager &manager_;
    VxMatrix view_;
    int moved_;
    std::vector<entity> entities_;

public:
    explicit unchanged_world(CKRenderContext *rc)
        : rc_(rc), manager_(*static_cast<RCKRenderManager *>(rc->GetCKContext()->GetRenderManager())),
          view_(rc->GetViewTransformationMatrix()), moved_(manager_.m_MovedEntities.Size()) {
        const XObjectPointerArray &all = rc->GetCKContext()->GetObjectListByType(CKCID_3DENTITY, TRUE);
        entities_.reserve(all.Size());
        for (int i = 0; i < all.Size(); ++i) {
            auto *e = static_cast<RCK3dEntity *>(all[i]);
            CKSceneGraphNode *n = e->m_SceneGraphNode;
            entities_.push_back({e, e->m_LocalMatrix, e->m_WorldMatrix, e->m_RenderExtents, e->m_MoveableFlags,
                                 n ? n->GetFlags() & CKSGN_FRUSTUM_MASK : 0});
            if (n) n->ClearFlags(CKSGN_FRUSTUM_MASK);
        }
    }
    unchanged_world(const unchanged_world &) = delete;
    ~unchanged_world() {
        constexpr CKDWORD caches = VX_MOVEABLE_UPTODATE | VX_MOVEABLE_WORLDALIGNED | VX_MOVEABLE_INVERSEWORLDMATVALID;
        for (const entity &k : entities_) {
            CKSceneGraphNode *n = k.e->m_SceneGraphNode;
            if (std::memcmp(&k.local, &k.e->m_LocalMatrix, sizeof k.local) ||
                std::memcmp(&k.world, &k.e->m_WorldMatrix, sizeof k.world)) {
                k.e->m_LocalMatrix = k.local;
                k.e->m_WorldMatrix = k.world;
                k.e->m_MoveableFlags = k.flags & ~caches;
                if (n) n->InvalidateBox(TRUE);
            }
            k.e->m_RenderExtents = k.extents;
            if (n) n->ClearFlags(CKSGN_FRUSTUM_MASK), n->SetFlags(k.seen);
        }
        manager_.m_MovedEntities.Resize(moved_);
        auto &listed = manager_.m_SceneGraphRootNode.m_TransparentObjects;
        for (int k = 0; k < listed.Size(); ++k)
            if (listed[k].m_Node) listed[k].m_Node->ClearInTransparentList();
        listed.Resize(0);
        rc_->SetViewTransformationMatrix(view_);
    }
};

// Draws the step that UpdateViewWithoutDrawing has prepared, as often as asked, and optionally reads the picture. The
// game limits the frame rate (CK_FRAMERATE_LIMIT), which makes a draw wait for the vertical blank: unless
// --render-vsync, the time manager's frame-rate mode is FREE during the draw only and restored before the next tick.
double render(CKRenderContext *rc, bool shot) {
    CKTimeManager *tm = rc->GetCKContext()->GetTimeManager();
    const CKDWORD fps_mode = tm->GetLimitOptions() & CK_FRAMERATE_MASK;
    const bool free = !g.vsync && fps_mode != 0;
    if (free) tm->ChangeLimitOptions(CK_FRAMERATE_FREE);
    const auto t0 = clock_type::now();
    CKERROR e;
    {
        const unchanged_world world(rc);
        e = rc->Clear();
        if (e == CK_OK) e = rc->DrawScene();
        if (e == CK_OK) e = rc->BackToFront();
    }
    const double ms = std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();
    if (shot) g_have_shot = e == CK_OK && read_dump(rc, g_shot);
    if (free) tm->ChangeLimitOptions(static_cast<CK_FRAMERATE_LIMITS>(fps_mode));
    if (e != CK_OK) std::fprintf(stderr, "render: the draw returned %d\n", static_cast<int>(e));
    return ms;
}

// The part of the game's draw that the simulation sees.
void prepare(CKRenderContext *rc) { bmmo::sim::UpdateViewWithoutDrawing(rc, bmmo::sim::view_update::full); }

// How many CK objects exist and the highest id (render-only object creation shifts later objects' ids).
void count_objects(CKContext *ctx, long long frame) {
    const int n = ctx->GetObjectsCountByClassID(CKCID_OBJECT);
    CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_OBJECT);
    CK_ID top = 0;
    for (int i = 0; i < n; ++i) top = std::max(top, ids[i]);
    std::fprintf(stderr, "render: objects frame %lld: count %d, by class %d, highest id %u, textures %d, meshes %d\n",
                 frame, ctx->GetObjectCount(), n, static_cast<unsigned>(top), ctx->GetObjectsCountByClassID(CKCID_TEXTURE),
                 ctx->GetObjectsCountByClassID(CKCID_MESH));
    for (CK_CLASSID cid = 0; cid < 64; ++cid)
        if (const int c = ctx->GetObjectsCountByClassID(cid))
            std::fprintf(stderr, "render: objects frame %lld: class %d count %d\n", frame, static_cast<int>(cid), c);
    const int m = ctx->GetObjectsCountByClassID(CKCID_MATERIAL);
    CK_ID *mats = ctx->GetObjectsListByClassID(CKCID_MATERIAL);
    for (int i = 0; i < m; ++i)
        if (CKObject *o = ctx->GetObject(mats[i]))
            std::fprintf(stderr, "render: objects frame %lld: material %u '%s'\n", frame, static_cast<unsigned>(mats[i]),
                         o->GetName() ? o->GetName() : "");
}

// The 2D entities and their state (to find the ones to hide).
void list_2d(CKContext *ctx, long long frame) {
    const int n = ctx->GetObjectsCountByClassID(CKCID_2DENTITY);
    CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_2DENTITY);
    for (int i = 0; i < n; ++i) {
        auto *e = static_cast<CK2dEntity *>(ctx->GetObject(ids[i]));
        if (!e) continue;
        VxRect r;
        e->GetRect(r);
        CK2dEntity *parent = e->GetParent();
        std::fprintf(stderr, "render: 2d frame %lld: '%s' visible %d parent '%s' rect %.0f %.0f %.0f %.0f\n", frame,
                     e->GetName() ? e->GetName() : "", e->IsVisible() ? 1 : 0,
                     parent && parent->GetName() ? parent->GetName() : "", r.left, r.top, r.right, r.bottom);
    }
}

// Reads back the frame just rendered (dump: now; shot: waits for the request made by render()).
bool read_back(CKRenderContext *rc, readback mode, picture &p) {
    return mode == readback::dump ? read_dump(rc, p) : wait_shot(p);
}

double mean_level(const picture &p) {
    double sum = 0;
    for (unsigned char c : p.raw) sum += c;
    return p.raw.empty() ? 0 : sum / static_cast<double>(p.raw.size());
}

void check_driver(headless_engine &engine) {
    CKRenderContext *rc = engine.render_context();
    CKRenderManager *rm = engine.context()->GetRenderManager();
    VxDriverDesc *d = rc && rm ? rm->GetRenderDriverDescription(rc->GetDriverIndex()) : nullptr;
    const char *name = d ? d->DriverDesc : "";
    std::fprintf(stderr, "render: driver '%s', %dx%d, readback %d%s\n", name, g.width, g.height,
                 static_cast<int>(g.mode), g.off ? ", Render() off" : "");
    if (!rc || !std::strstr(name, "OpenGL")) {
        std::fprintf(stderr, "render: FATAL: the render context is not on the OpenGL rasterizer\n");
        std::fflush(stderr);
        std::_Exit(3);
    }
}

std::vector<bts_trace_record> read_trace(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    char header[32] = {};
    in.read(header, sizeof(header));
    std::vector<bts_trace_record> out;
    bts_trace_record r;
    while (in.read(reinterpret_cast<char *>(&r), sizeof(r))) out.push_back(r);
    return out;
}

// Ball and in-game camera from a trace record (design 10.3). The record has the camera's position and forward axis
// only: the right and up axes are rebuilt assuming no roll (left-handed: right = up x forward).
void pose(CKContext *ctx, const bts_trace_record &r) {
    static const char *balls[] = {nullptr, "Ball_Wood", "Ball_Stone", "Ball_Paper"};
    const char *ball_name = r.ball_type >= 1 && r.ball_type <= 3 ? balls[r.ball_type] : nullptr;
    if (auto *ball = ball_name ? static_cast<CK3dEntity *>(ctx->GetObjectByNameAndParentClass(
                                     const_cast<char *>(ball_name), CKCID_3DENTITY, nullptr))
                               : nullptr) {
        VxMatrix m;
        m.SetIdentity();
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 3; ++col) m[row][col] = r.ball_matrix[3 * row + col];
        ball->SetWorldMatrix(m);
    }
    if (auto *cam = static_cast<CK3dEntity *>(ctx->GetObjectByNameAndParentClass(const_cast<char *>("InGameCam"),
                                                                                 CKCID_3DENTITY, nullptr))) {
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
        // InGameCam is a target camera: Render() turns it to its target (PrepareCameras), so the target goes on the
        // recorded forward axis.
        const VxVector pos(r.camera_pos[0], r.camera_pos[1], r.camera_pos[2]);
        if (CKIsChildClassOf(cam, CKCID_TARGETCAMERA))
            if (CK3dEntity *target = static_cast<CKCamera *>(cam)->GetTarget()) {
                const VxVector at = pos + z * 10.0f;
                target->SetPosition(&at);
            }
        // The sky box (TT Sky) is moved to the camera by its behaviour every tick; its pre-render callback does it
        // again only if the box is drawn, which it is not once the camera is far from it.
        if (auto *sky = static_cast<CK3dEntity *>(ctx->GetObjectByNameAndParentClass(
                const_cast<char *>("TT_Sky_Entity"), CKCID_3DENTITY, nullptr)))
            sky->SetPosition(&pos);
    }
}

void exit_now(int code) {
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(code);
}

void stale_check(CKRenderContext *rc, long long frame, const picture &a) {
    const bool shot = g.mode != readback::dump;
    for (int i = 0; i < 3; ++i) render(rc, false);
    render(rc, shot);
    picture b;
    if (!read_back(rc, shot ? readback::shot : readback::dump, b)) {
        std::fprintf(stderr, "render: stale-check: second read-back failed\n");
        exit_now(4);
    }
    size_t differ = 0;
    for (size_t i = 0; i < a.raw.size() && i < b.raw.size(); ++i) differ += a.raw[i] != b.raw[i];
    std::fprintf(stderr, "render: stale-check frame %lld: %s (%zu of %zu bytes differ; mean levels %.2f / %.2f)\n",
                 frame, differ == 0 && a.raw.size() == b.raw.size() ? "EQUAL" : "DIFFER", differ, a.raw.size(),
                 mean_level(a), mean_level(b));
    save_png(a, "stale_" + std::to_string(frame) + "_a.png");
    save_png(b, "stale_" + std::to_string(frame) + "_b.png");
    exit_now(0);
}

void pose_frames(headless_engine &engine) {
    const std::vector<bts_trace_record> records = read_trace(g.pose_trace);
    CKRenderContext *rc = engine.render_context();
    const readback mode = g.mode == readback::dump ? readback::dump : readback::shot;
    for (long long k : g.pose_frames) {
        if (k < 0 || k >= static_cast<long long>(records.size())) {
            std::fprintf(stderr, "render: pose: no record %lld in %s\n", k, g.pose_trace.c_str());
            continue;
        }
        const auto t0 = clock_type::now();
        pose(engine.context(), records[static_cast<size_t>(k)]);
        prepare(rc);
        render(rc, mode != readback::dump);
        picture p;
        const bool have = read_back(rc, mode, p);
        std::fprintf(stderr, "render: posed frame %lld in %.2f ms (pose, render, read-back)\n", k,
                     std::chrono::duration<double, std::milli>(clock_type::now() - t0).count());
        if (have && g.save.count(k)) save_png(p, "posed_" + std::to_string(k) + ".png");
    }
    exit_now(0);
}

void after_tick(headless_engine &engine) {
    static bool checked = false;
    if (!checked) {
        checked = true;
        check_driver(engine);
    }
    const long long frame = static_cast<long long>(engine.ticks()) - g_frame0_tick - 1;
    if (frame == g.list_2d) list_2d(engine.context(), frame);
    if (g.count_objects.count(frame)) count_objects(engine.context(), frame);
    if (frame == g.pose_at && !g.pose_trace.empty()) pose_frames(engine);
    if (g.lookat_only) return engine.render_context()->PrepareCameras();
    if (g.off) return bmmo::sim::UpdateViewWithoutDrawing(engine.render_context(), engine.view_mode());
    CKRenderContext *rc = engine.render_context();

    const bool wanted = frame >= 0 && (g.save.count(frame) || frame == g.stale_check);
    readback mode = g.mode;
    if (mode == readback::none && wanted) mode = readback::shot;
    if (frame < 0 && mode != readback::none) mode = readback::none;   // boot and hidden ticks: render only

    if (mode == readback::dump_in_callback) rc->AddPostSpriteRenderCallBack(dump_in_callback, nullptr, TRUE);
    prepare(rc);
    const double render_ms = render(rc, mode == readback::shot || (mode == readback::shot_async && wanted));
    if (mode == readback::dump_in_callback && frame >= 0 && frame % 1000 == 0)
        std::fprintf(stderr, "render: frame %lld: DumpToMemory in a post-sprite callback returned %d\n", frame,
                     g_dump_in_callback);
    picture p;
    bool have = false;
    const auto t0 = clock_type::now();
    if (mode == readback::shot_async) {
        // Retain the old option for scripts. Read back only frames being saved.
        if (wanted) have = wait_shot(p);
    } else if (mode == readback::dump || mode == readback::shot) {
        have = read_back(rc, mode, p);
        if (!have) std::fprintf(stderr, "render: frame %lld: read-back failed\n", frame);
    }
    const double readback_ms = std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();

    if (frame >= 0) {
        ++g_stats.frames;
        g_stats.render_ms += render_ms;
        g_stats.readback_ms += readback_ms;
        if (g.stats_every > 0 && g_stats.frames % g.stats_every == 0)
            std::fprintf(stderr, "render: %lld frames, Render() %.3f ms, read-back %.3f ms (means)\n", g_stats.frames,
                         g_stats.render_ms / g_stats.frames, g_stats.readback_ms / g_stats.frames);
    }
    if (have && g.save.count(frame)) save_png(p, "frame_" + std::to_string(frame) + ".png");
    if (have && frame == g.stale_check) stale_check(rc, frame, p);
}

void *make_window(int &width, int &height) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "render: SDL video: %s\n", SDL_GetError());
        return nullptr;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *w = SDL_CreateWindow("Ballance TAS Studio engine", g.width, g.height, SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
    if (!w) std::fprintf(stderr, "render: SDL window: %s\n", SDL_GetError());
    width = g.width;
    height = g.height;
    return w;
}
}  // namespace

bool studio_render_take_options(std::vector<char *> &args) {
    if (!studio_view_take_options(args)) return false;
    std::vector<char *> rest;
    g.dir = std::filesystem::current_path();
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i] ? args[i] : "";
        const bool has = i + 1 < args.size();
        const auto value = [&]() { return args[++i]; };
        bool ok = true;
        if (a == "--render" && has) ok = std::sscanf(value(), "%dx%d", &g.width, &g.height) == 2 && g.width > 0;
        else if (a == "--render-off") g.off = true;
        else if (a == "--render-vsync") g.vsync = true;
        else if (a == "--lookat-only") g.lookat_only = true;
        else if (a == "--count-objects" && has) {
            std::vector<long long> list;
            ok = parse_list(value(), list);
            g.count_objects.insert(list.begin(), list.end());
        }
        else if (a == "--list-2d" && has) g.list_2d = std::atoll(value());
        else if (a == "--readback" && has) {
            const std::string_view m = value();
            if (m == "none") g.mode = readback::none;
            else if (m == "dump") g.mode = readback::dump;
            else if (m == "shot") g.mode = readback::shot;
            else if (m == "shot-async") g.mode = readback::shot_async;
            else if (m == "dump-in-callback") g.mode = readback::dump_in_callback;
            else ok = false;
        } else if (a == "--save-frames" && has) {
            std::vector<long long> list;
            ok = parse_list(value(), list);
            g.save.insert(list.begin(), list.end());
        } else if (a == "--frames-dir" && has) g.dir = std::filesystem::absolute(value());
        else if (a == "--stale-check" && has) g.stale_check = std::atoll(value());
        else if (a == "--pose-trace" && has) g.pose_trace = std::filesystem::absolute(value()).string();
        else if (a == "--pose-at" && has) g.pose_at = std::atoll(value());
        else if (a == "--pose-frames" && has) ok = parse_list(value(), g.pose_frames);
        else if (a == "--render-stats" && has) g.stats_every = std::atoll(value());
        else rest.push_back(args[i]);
        if (!ok) {
            std::fprintf(stderr, "render: bad value for %s\n", std::string(a).c_str());
            return false;
        }
    }
    args = rest;
    if (g.width > 0) std::filesystem::create_directories(g.dir);
    return true;
}

void studio_render_install(int frame0_tick) {
    g_frame0_tick = frame0_tick;
    if (g.width <= 0) return;
    studio_render_shared::window = make_window;
    studio_render_shared::after_tick = after_tick;
    studio_view_install(frame0_tick);   // the Game View's picture mode takes after_tick when it is asked for
}

// For studio_view.cpp (studio_render.h).
namespace studio_render_shared {
void check_driver(headless_engine &engine) { ::check_driver(engine); }
void prepare(CKRenderContext *rc) { ::prepare(rc); }
double render(CKRenderContext *rc, bool shot) { return ::render(rc, shot); }

bool take_shot(int &width, int &height, std::vector<unsigned char> &rgba) {
    picture p;
    if (!wait_shot(p)) return false;
    VxImageDescEx d;
    VxPixelFormat2ImageDesc(p.format, d);
    const auto shift = [](uint32_t mask) {
        int s = 0;
        while (mask && !((mask >> s) & 1u)) ++s;
        return s;
    };
    const int sr = shift(d.RedMask), sg = shift(d.GreenMask), sb = shift(d.BlueMask);
    width = p.width;
    height = p.height;
    const size_t n = static_cast<size_t>(p.width) * p.height;
    rgba.resize(n * 4);
    for (size_t i = 0; i < n; ++i) {
        uint32_t v;
        std::memcpy(&v, p.raw.data() + 4 * i, 4);
        rgba[4 * i] = static_cast<unsigned char>(v >> sr);
        rgba[4 * i + 1] = static_cast<unsigned char>(v >> sg);
        rgba[4 * i + 2] = static_cast<unsigned char>(v >> sb);
        rgba[4 * i + 3] = 255;
    }
    return true;
}

bool save_png(const std::string &path, int width, int height, const std::vector<unsigned char> &rgba) {
    return width > 0 && stbi_write_png(path.c_str(), width, height, 4, rgba.data(), width * 4) != 0;
}
}  // namespace studio_render_shared
