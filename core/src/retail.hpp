// Retail playback (docs/retail.md, docs/retail-design.md 6 and 7): a record played in the original game, Player.exe in
// a game copy with the mod BTStudioIO, started hidden and driven over the engine protocol by an Engine whose launch is
// retail. This module holds the copy check, the mod's install plan, install and uninstall, the LOAD a retail run
// gets, and the handle that plays a record to its end. Pacing, pictures and relaunches (BTS_RETAIL_FOLLOW) are not
// built here yet.
#pragma once

#include "engine.hpp"
#include "project.hpp"
#include "setup.hpp"
#include "trace.hpp"

#include <chrono>
#include <deque>
#include <memory>

#include "bts_retail.h"

namespace bts {

// The mod's place in a game copy.
inline constexpr const char* kModInCopy = "ModLoader/Mods/BTStudioIO.bmodp";
// The most frames one retail run takes. Player.exe is a 32-bit process without LARGE_ADDRESS_AWARE (2 GB), and the
// mod maps the whole shared block into it: at this bound the block is about 61 MB (400 bytes a frame and the 8 MB event
// area). Assumption: that fits beside the game; the longest reference record (HS12, 65 243 frames) is half of it.
inline constexpr int64_t kRetailMaxFrames = 131072;

struct RetailCopyInfo {
    bool ok = false;
    std::string player_version, bml_version, mod_build, other_mods, conflicts;
    bool bml_supported = false;
    int32_t mod_state = 0;  // 0 not installed, 1 the resolved build, 2 another build
    int32_t width = -1, height = -1, fullscreen = -1, skip_opening = -1;
    uint64_t running_pid = 0;
};
struct RetailCopyCheck {
    GameCheck check;
    RetailCopyInfo info;
};
// The kind-3 check of a game copy against a mod file (empty when none resolves). Reads only.
RetailCopyCheck check_retail_copy(const fs::path& copy, const fs::path& mod);
// The build id of a mod file: the first line of BUILD_ID beside it, else the "btsio-..." id the binary carries; "".
std::string mod_build_id(const fs::path& mod);

std::string install_plan(const fs::path& copy, const fs::path& mod);
void install_mod(const fs::path& copy, const fs::path& mod);
void uninstall_mod(const fs::path& copy);

// What a retail run is loaded with (docs/retail-design.md 4.3): the record's level and legacy edit; everything else
// the retail game's own (ORIG_RANDOM, EXTRA_X87 and DEFAULT_MAT on, RESET_PRECISION off, screen modes and ball order
// unset). The record's other quirk values are not used.
LoadKey retail_load_key(const Record& r);

// bts_retail_verify_traces (retail_verify.cpp).
void verify_retail_traces(const bts_trace* retail, const bts_trace* headless, bts_retail_verify* out);

struct RetailSpec {
    fs::path copy, mod, scratch_dir;
    int load_timeout_ms = 120000, stall_timeout_ms = 20000, hang_timeout_ms = 60000, run_delay_ms = 0;
    uint32_t flags = 0;  // bts_retail_flags
    int width = 0, height = 0;
};

}  // namespace bts

struct bts_retail {
    using Clock = std::chrono::steady_clock;

    explicit bts_retail(bts::RetailSpec spec);
    ~bts_retail();  // the game is asked to exit, then ended by its handle (Engine's destructor)

    void set_target(const bts::Project& project, int32_t record, int64_t frame, uint32_t flags);
    void poll(bts_retail_status* out);
    bts_status wait(int timeout_ms);
    const bts_trace* trace() const { return trace_.get(); }
    // false until the run has ended or failed
    bool result(bts_retail_run_result* out);

private:
    void update();
    void launch();    // the pending run: the copy's preflight, then the game
    void preflight() const;
    void finish(const bts_msg_done& d, const std::string& error);
    void failed(const std::string& text);
    std::string failure_text(const std::string& error) const;

    bts::RetailSpec spec_;
    std::shared_ptr<bts::Signal> signal_ = std::make_shared<bts::Signal>();

    // What is played.
    const bts::Project* project_ = nullptr;
    int32_t record_ = 0;
    uint64_t version_ = 0;
    bts::LoadKey key_;
    std::vector<bts_frame> frames_;

    std::unique_ptr<bts::Engine> engine_;
    std::vector<std::unique_ptr<bts::Engine>> exiting_;  // retired games, kept until their process has ended
    bool pending_ = false;                               // a launch waits for the retired games to end
    uint32_t next_run_ = 1;
    bool run_given_ = false;
    Clock::time_point launched_at_{}, loaded_at_{};
    bool loaded_ = false;

    int32_t state_ = BTS_RETAIL_IDLE;
    std::string message_, build_, error_;
    int32_t launches_ = 0;
    double last_launch_ms_ = -1, fps_ = -1;
    std::unique_ptr<bts_trace> trace_;
    bool done_ = false;
    bts_msg_done done_msg_{};
    bool has_result_ = false;
    bts_retail_result result_{};
    std::deque<std::string> logs_;  // the mod's last lines
    std::string result_error_;      // bts_retail_get_result's error text
};
