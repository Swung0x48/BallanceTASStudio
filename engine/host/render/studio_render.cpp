// Render build of the engine host (studio_render.h, docs/render-spike.md). The engine calls the hooks installed here
// (engine/patches/render): window() before the CK context exists, after_tick() at the end of every tick, after
// Process. The host itself (studio_host.cpp) is unchanged: it never sees the rendering. The render manager's
// "Default Mat" is made at the composition load in every build (engine/patches/common/0004, docs/engine.md 9).

#include "studio_render.h"
#include "bts_proto.h"
#include "headless_engine.hpp"

#include "CKAll.h"
#include "CKRasterizer.h"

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
    bool keep_menu = false;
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

// The rasterizer's own screenshot request, made from a post-sprite callback: bgfx captures the back buffer right
// after it submits that same frame (before the flip), on its render thread.
struct shot_state {
    std::atomic<int> state{0};   // 0 idle, 1 requested, 2 arrived, 3 failed
    picture pic;
} g_shot;

void on_shot(void *, CKDWORD, CKDWORD width, CKDWORD height, CKDWORD pitch, VX_PIXELFORMAT format, const void *data,
             CKDWORD, CKBOOL yflip) {
    if (!data || !width || !height) {
        g_shot.state.store(3, std::memory_order_release);
        return;
    }
    copy_rows(g_shot.pic, static_cast<int>(width), static_cast<int>(height), format, data, pitch, yflip != FALSE);
    g_shot.state.store(2, std::memory_order_release);
}

// Design 10.2's placement: DumpToMemory from inside the frame, in a post-sprite callback (--readback dump-in-callback).
int g_dump_in_callback = -1;   // the last call's result: the image size, or 0 when DumpToMemory refused
void dump_in_callback(CKRenderContext *rc, void *) {
    picture p;
    g_dump_in_callback = read_dump(rc, p) ? static_cast<int>(p.raw.size()) : 0;
}

void request_shot(CKRenderContext *rc, void *) {
    CKRasterizerContext *rst = rc->GetRasterizerContext();
    if (!rst || rst->RequestScreenShot(0, on_shot, nullptr) != CK_OK) g_shot.state.store(3, std::memory_order_release);
}

bool wait_shot(picture &p) {
    const auto t0 = clock_type::now();
    int s;
    while ((s = g_shot.state.load(std::memory_order_acquire)) == 1) {
        if (clock_type::now() - t0 > std::chrono::seconds(5)) break;
        std::this_thread::yield();
    }
    g_shot.state.store(0, std::memory_order_relaxed);
    if (s != 2) return false;
    std::swap(p, g_shot.pic);
    return true;
}

// Render() with a screenshot request when `shot` (the callback runs inside the frame, after the sprites). The game
// limits the frame rate (CK_FRAMERATE_LIMIT), which makes Render() wait for the vertical blank: unless --render-vsync,
// the time manager's frame-rate mode is FREE during Render() only and restored before the next tick.
// The main menu SimTool --tas leaves open (it loads the level with a "Load Level" message, not through the menu, so
// the menu's 2D frames stay visible and react to the arrow keys): hidden during Render() only, flags restored after.
std::vector<CK_ID> g_hidden;

void find_menu(CKContext *ctx) {
    const int n = ctx->GetObjectsCountByClassID(CKCID_2DENTITY);
    CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_2DENTITY);
    for (int i = 0; i < n; ++i) {
        auto *e = static_cast<CK2dEntity *>(ctx->GetObject(ids[i]));
        if (e && e->IsVisible() && e->GetName() && std::strncmp(e->GetName(), "M_", 2) == 0) g_hidden.push_back(ids[i]);
    }
}

double render(CKRenderContext *rc, bool shot) {
    if (shot) {
        g_shot.state.store(1, std::memory_order_relaxed);
        rc->AddPostSpriteRenderCallBack(request_shot, nullptr, TRUE);
    }
    CKContext *ctx = rc->GetCKContext();
    CKTimeManager *tm = ctx->GetTimeManager();
    const CKDWORD fps_mode = tm->GetLimitOptions() & CK_FRAMERATE_MASK;
    const bool free = !g.vsync && fps_mode != 0;
    if (free) tm->ChangeLimitOptions(CK_FRAMERATE_FREE);
    std::vector<CKDWORD> flags(g_hidden.size());
    for (size_t i = 0; i < g_hidden.size(); ++i)
        if (CKObject *o = ctx->GetObject(g_hidden[i])) {
            flags[i] = o->GetObjectFlags();
            o->Show(CKHIDE);
        }
    const auto t0 = clock_type::now();
    const CKERROR e = rc->Render();
    const double ms = std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();
    for (size_t i = 0; i < g_hidden.size(); ++i)
        if (CKObject *o = ctx->GetObject(g_hidden[i])) {
            const CKDWORD now = o->GetObjectFlags();
            o->ModifyObjectFlags(flags[i] & ~now, now & ~flags[i]);
        }
    if (free) tm->ChangeLimitOptions(static_cast<CK_FRAMERATE_LIMITS>(fps_mode));
    if (e != CK_OK) std::fprintf(stderr, "render: Render() returned %d\n", static_cast<int>(e));
    return ms;
}

// What Render() does to the game's state besides drawing (CKRenderedScene::PrepareCameras): target cameras and
// directional target lights turn to their targets. --lookat-only runs just this after every tick, with no drawing.
void look_at_targets(CKContext *ctx) {
    VxVector origin(0.0f, 0.0f, 0.0f);
    for (CK_CLASSID cid : {CKCID_TARGETCAMERA, CKCID_TARGETLIGHT}) {
        const int n = ctx->GetObjectsCountByClassID(cid);
        CK_ID *ids = ctx->GetObjectsListByClassID(cid);
        for (int i = 0; i < n; ++i) {
            CKObject *o = ctx->GetObject(ids[i]);
            if (cid == CKCID_TARGETCAMERA) {
                auto *cam = static_cast<CKCamera *>(o);
                if (cam && cam->GetTarget()) cam->LookAt(&origin, cam->GetTarget(), FALSE);
            } else {
                auto *light = static_cast<CKLight *>(o);
                if (light && light->GetTarget() && light->GetType() != VX_LIGHTPOINT)
                    light->LookAt(&origin, light->GetTarget(), FALSE);
            }
        }
    }
}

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
    if (!rc || !std::strstr(name, "bgfx")) {
        std::fprintf(stderr, "render: FATAL: the render context is not on the bgfx rasterizer\n");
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
    if (frame == 0 && !g.keep_menu) find_menu(engine.context());
    if (frame == g.list_2d) list_2d(engine.context(), frame);
    if (g.count_objects.count(frame)) count_objects(engine.context(), frame);
    if (frame == g.pose_at && !g.pose_trace.empty()) pose_frames(engine);
    if (g.lookat_only) look_at_targets(engine.context());
    if (g.off || g.lookat_only) return;
    CKRenderContext *rc = engine.render_context();

    const bool wanted = frame >= 0 && (g.save.count(frame) || frame == g.stale_check);
    readback mode = g.mode;
    if (mode == readback::none && wanted) mode = readback::shot;
    if (frame < 0 && mode != readback::none) mode = readback::none;   // boot and hidden ticks: render only

    if (mode == readback::dump_in_callback) rc->AddPostSpriteRenderCallBack(dump_in_callback, nullptr, TRUE);
    const double render_ms = render(rc, mode == readback::shot || mode == readback::shot_async);
    if (mode == readback::dump_in_callback && frame >= 0 && frame % 1000 == 0)
        std::fprintf(stderr, "render: frame %lld: DumpToMemory in a post-sprite callback returned %d\n", frame,
                     g_dump_in_callback);
    picture p;
    bool have = false;
    const auto t0 = clock_type::now();
    if (mode == readback::shot_async) {
        // Not waited for: the copy completes on bgfx's render thread while the next tick runs (it has finished by
        // the end of the next Render(), which waits for the previous frame). A frame to save is collected now.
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
    SDL_Window *w = SDL_CreateWindow("Ballance TAS Studio engine", g.width, g.height, SDL_WINDOW_HIDDEN);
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
        else if (a == "--keep-menu") g.keep_menu = true;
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
    bmmo::sim::g_render_hooks.window = make_window;
    bmmo::sim::g_render_hooks.after_tick = after_tick;
    studio_view_install(frame0_tick);   // the Game View's picture mode takes after_tick when it is asked for
}

// For studio_view.cpp (studio_render.h).
namespace studio_render_shared {
void check_driver(headless_engine &engine) { ::check_driver(engine); }
void hide_menu(CKContext *ctx) { find_menu(ctx); }
void look_at(CKContext *ctx) { look_at_targets(ctx); }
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
