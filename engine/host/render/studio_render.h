#pragma once
// Render build of the engine host (flavour "render", engine/patches/render, docs/render-spike.md). The bgfx rasterizer
// draws every tick into a hidden SDL window; frames can be read back, saved as PNG, and posed from a trace record.
// This is spike code: the options below are the experiments of docs/render-spike.md.
//
//   --render WxH             create the hidden window and the bgfx render context (without it: no render context)
//   --render-off             keep the context, but do not call Render() after the ticks (the engine's one Render() at
//                            composition load still runs)
//   --render-vsync           keep the game's frame-rate limit during Render() (it waits for the vertical blank)
//   --keep-menu              do not hide the main menu that SimTool's level-load path leaves open
//   --readback MODE          none (default); dump (CKRenderContext::DumpToMemory after Render()); shot (the
//                            rasterizer's RequestScreenShot from a post-sprite callback, waited for); shot-async
//                            (requested the same way, not waited for); dump-in-callback (DumpToMemory from a
//                            post-sprite callback, logged every 1000 frames)
//   --save-frames LIST       frame indices (comma-separated) to save as DIR/frame_<i>.png; these frames are read back
//                            (with shot) even with --readback none. With --pose-frames: the posed frames to save.
//   --frames-dir DIR         where PNGs go (default: the current directory at start-up)
//   --stale-check I          at frame I: read back, Render() three more times without a tick, read back again,
//                            compare, save both, exit
//   --pose-trace FILE --pose-at I --pose-frames LIST
//                            at frame I: for each listed record of FILE (a batch trace.bin), set the ball, the in-game
//                            camera, its target and the sky box from it, Render() and read back; then exit
//   --lookat-only            no Render() after the ticks; only the target-camera / target-light turn Render() does
//   --list-2d I              print the 2D entities at frame I
//   --count-objects LIST     print CK object counts per class and the materials at those frames
//   --render-stats N         print timing every N frames (default 2000)

#include <string>
#include <vector>

// Removes the options above from args (the rest goes to SimTool's parse()); false on a bad value.
bool studio_render_take_options(std::vector<char *> &args);
// Installs the engine hooks; frame i of the run is the engine's tick number frame0_tick + i + 1.
void studio_render_install(int frame0_tick);

// The Game View's picture mode (studio_view.cpp, docs/engine.md 11): its options and hooks, and the pieces of this
// module it uses.
bool studio_view_take_options(std::vector<char *> &args);   // --view-shm, --view-frames, --view-draw-every
void studio_view_install(int frame0_tick);   // installs the view's after_tick when --view-shm or --view-frames is given
namespace bmmo::sim {
class headless_engine;
}
class CKContext;
class CKRenderContext;
namespace studio_render_shared {
void check_driver(bmmo::sim::headless_engine &engine);   // exits 3 unless the context is on bgfx
void hide_menu(CKContext *ctx);                          // the M_* 2D entities visible now: hidden during Render()
void look_at(CKContext *ctx);                            // the camera turn Render() makes, without drawing
double render(CKRenderContext *rc, bool shot);           // Render() (frame-rate limit off), a screenshot requested
// Waits for the screenshot render(rc, true) requested: RGBA8, alpha 255, row 0 at the top.
bool take_shot(int &width, int &height, std::vector<unsigned char> &rgba);
bool save_png(const std::string &path, int width, int height, const std::vector<unsigned char> &rgba);
}
