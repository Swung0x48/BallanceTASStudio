// Engines and setup (docs/core.md "Engines and setup"): which engine executable the core starts, the game folder check,
// whether a backend can run, and the probe that starts an engine once to prove it.
#pragma once

#include "common.hpp"
#include "engine.hpp"

#include <chrono>

namespace bts {

// An engine kind is a bts_engine_kind; the backends' values (bts_backend) are the same numbers.
struct ResolvedEngine {
    int32_t kind = 0;
    int32_t source = BTS_ENGINE_SOURCE_NONE;
    fs::path path;          // absolute; empty when nothing resolves
    bool exists = false;
    std::string setting;    // "engine.<kind>"
    fs::path bundled;       // <base>/engine/<flavour>/BallanceMMOSimTool[.exe], whether or not it is there
    std::string build_id;   // BUILD_ID beside a bundled engine, first line; the retail mod's id from any source
};

// The mod's file name, in a game copy's ModLoader/Mods and beside the core (<core dir>/mod/).
inline constexpr const char* kModFileName = "BTStudioIO.bmodp";

void check_kind(int32_t kind);      // an engine kind: x87soft, phys2002, render
void check_any_kind(int32_t kind);  // also BTS_ENGINE_KIND_RETAIL (the mod and the game copy)
// The one engine rule: explicit path > the setting engine.<kind> when not empty > the bundled engine under base_dir.
// Takes the settings lock itself.
ResolvedEngine resolve_engine(int32_t kind, const std::string& explicit_path, const fs::path& base_dir);
// resolve_engine with the core library's own directory.
ResolvedEngine resolve_engine(int32_t kind, const std::string& explicit_path);
// The path to start; throws BTS_E_NOT_FOUND naming the setting and the bundled path when nothing resolves.
fs::path engine_or_fail(const ResolvedEngine& e);
// The setting game_root.<backend> for a kind (the render engine uses the x87-soft game copy; retail: retail.copy).
std::string game_root_setting(int32_t kind);

// The game folder check (docs/core.md "The game folder check").
struct GameItem {
    std::string id, path, detail;
    bool required = false;
    int32_t state = BTS_GAME_ITEM_OK;
};
struct GameCheck {
    std::vector<GameItem> items;
    bool ok = false;  // every required item ok
};
// required_only skips the optional items (no level hashes): the cheap form behind bts_backend_ready.
GameCheck check_game(const fs::path& root, int32_t kind, bool required_only);
// Why root cannot be checked at all: "does not exist" or "is a file"; "" when it is a folder. A path that is not
// there is one problem, not every item missing.
std::string not_a_folder(const fs::path& root);

}  // namespace bts

// One probe: an engine started with the game folder, HELLO, LOAD, LOADED, BYE (docs/core.md "The probe").
struct bts_probe {
    using Clock = std::chrono::steady_clock;

    explicit bts_probe(const bts_probe_options& options);
    ~bts_probe();  // stops the engine (BYE and up to 3 s when it has loaded)
    void update();
    bts_status wait(int timeout_ms);
    void cancel();
    void fill(bts_probe_result* out);

    int32_t state = BTS_PROBE_RUNNING;
    int32_t kind = 0, level = 1, source = BTS_ENGINE_SOURCE_NONE;
    uint32_t proto = 0;
    double load_ms = -1, total_ms = -1;
    std::string path, build, physics_sha256, error, log_tail;
    bool cancelled = false, bye = false;
    Clock::time_point start = Clock::now();
    std::shared_ptr<bts::Signal> signal = std::make_shared<bts::Signal>();
    std::unique_ptr<bts::Engine> engine;
};
