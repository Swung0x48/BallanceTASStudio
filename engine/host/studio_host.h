#pragma once
// Ballance TAS Studio engine host (docs/engine.md): one level per process, played with SimTool --tas's frame scheme,
// writing one bts_trace_record per input frame (bts_proto.h). Two modes:
//   --studio-host --batch --tas RAW --level N --root GAME --out DIR [--trace-text FILE] [--stop-at-gameover]
//   --studio-host --pipe NAME --shm NAME --root GAME
// plus the accuracy switches of docs/engine.md 10 (--screen-modes N, --no-extra-x87, --no-default-mat; the other three
// are SimTool's --tas-no-legacy, --tas-reset-precision and --tas-orig-random) and, in the x86p2002 build, --physics 2002 (the default: GAME/BuildingBlocks/physics_RT.dll, which must be the 2002
// file) or --physics source.
// Every other argument is SimTool's (--boot-ticks, --tas-offset, --tas-reset-frame, ...), parsed by SimTool's own
// parse() in sim_tool.cpp (engine/patches/common/0001-studio-host-entry.diff), so the defaults are --tas's.

#include <cstdint>
#include <string>
#include <vector>

namespace bmmo::sim {
class headless_engine;
}

struct studio_host_args {
    // SimTool's arguments as its parse() read them
    std::string root;           // --root
    std::string tas;            // --tas: raw frames (batch)
    int level = 0;              // --level (batch; IPC: the LOAD message)
    int boot_ticks = 400;       // --boot-ticks
    int offset = 34;            // --tas-offset
    int reset_frame = 1;        // --tas-reset-frame
    int movement_check = 4;     // --tas-movement-check
    unsigned seed = 3560118427u;   // --tas-seed
    bool legacy = true;         // not --tas-no-legacy
    bool reset_precision = false;  // --tas-reset-precision
    bool orig_random = false;   // --tas-orig-random
    void (*legacy_edit)(bmmo::sim::headless_engine &) = nullptr;   // SimTool's apply_tas_legacy_edit
    // the host's own options
    int screen_modes = -1;      // --screen-modes N: rows of the ScreenModes list; < 0: the NULL rasterizer's 18
    bool extra_x87 = true;      // not --no-extra-x87
    bool default_mat = true;    // not --no-default-mat
    bool batch = false;
    bool stop_at_gameover = false;
    std::string physics;        // --physics: "source" or "2002"; "" = the build's default
    std::string out_dir, trace_text, pipe, shm;
};

// Removes the host's own options from argv; the rest goes to SimTool's parse().
std::vector<char *> studio_host_take_options(int argc, char **argv, studio_host_args &host);
int studio_host_main(const studio_host_args &host);

// studio_ipc.cpp: the control stream (a named pipe on Windows, a Unix socket elsewhere) and the shared block.
namespace studio_ipc {
bool connect(const std::string &name, std::string &error);
bool send(uint32_t type, const void *payload, uint32_t length);
// 1: a message was read; 0: none waiting (wait = false only); -1: the stream closed or failed.
int receive(uint32_t &type, std::vector<uint8_t> &payload, bool wait);
// Maps the block the core created; nullptr with error when it cannot.
uint8_t *map_shared(const std::string &name, std::string &error);
void sleep_ms(int ms);
}
