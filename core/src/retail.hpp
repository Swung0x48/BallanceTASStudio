// Retail playback (docs/retail.md, docs/retail-design.md 6 and 7): a record played in the original game, Player.exe in
// a game copy with the mod BTStudioIO, started hidden and driven over the engine protocol by an Engine whose launch is
// retail. This module holds the copy check, the mod's install plan, install and uninstall, the LOAD a retail run
// gets, and the handle that plays a record: to its end (a batch run), or paced after a playhead with pictures of the
// frames asked for (docs/retail-design.md 7, step S6), as bts_view does with the render engine (view.cpp is the model).
#pragma once

#include "engine.hpp"
#include "project.hpp"
#include "setup.hpp"
#include "trace.hpp"

#include <chrono>
#include <deque>
#include <map>
#include <memory>

#include "bts_retail.h"

namespace bts {

// The mod's place in a game copy.
inline constexpr const char* kModInCopy = "ModLoader/Mods/BTStudioIO.bmodp";
// The hidden start's focus guard, beside the mod file (mod/build/build_mod.py builds all three; docs/retail-design.md
// 6, "Focus"). It is not installed into the copy.
inline constexpr const char* kFocusStart = "BTStudioIO_start.exe";
inline constexpr const char* kFocusHook = "BTStudioIO_nofocus.dll";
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
    int settle_ms = 400;  // a relaunch waits until the record and the target have been unchanged this long
};

// A picture the game drew (RGBA8, row 0 at the top, the handle's size).
struct RetailPicture {
    int64_t frame = -1;
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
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
    void update_paced();
    void launch();    // the pending run: the copy's preflight, then the game
    void set_paced_target(const bts::Project& project, int32_t record, int64_t frame, uint32_t flags);
    void relaunch(bool now);           // a new game for the target, once the settle time has passed (now: at once)
    void release_to(int64_t frame);    // the target first, then the input up to it
    void take_picture();
    void retire_game();
    int64_t played() const;            // the last frame the running game played, -1 before frame 0
    int64_t drawn_target() const;      // the target, or the run's last frame when the target lies past it
    bool target_ready() const;
    void preflight() const;
    bool focus_guarded() const;  // a hidden start of a 32-bit game: the focus guard is required and used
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

    // Paced playback (no BTS_RETAIL_TO_END): the game waits at the end of its input (BTS_RUN_WAIT_FOR_INPUT), the core
    // writes the target into the view block, then releases the input up to it, so the game never passes a target
    // without drawing it. A target or edit behind the game starts a new game (relaunch_) for the same trace.
    bool paced_ = false, follow_ = false;
    int64_t target_ = -1;
    std::unique_ptr<bts::os::SharedMemory> view_;  // the running game's view block (pictures asked for)
    uint64_t seen_ = 0;                            // pictures copied from it
    bool unlinked_ = false;
    int64_t launch_target_ = -1;   // the target the running game was started for
    int64_t released_ = 0;         // input frames written for the running game
    int64_t run_records_ = 0;      // records the running game has sent
    int64_t accept_from_ = 0;      // its records below this frame are already in the trace (the prefix)
    int64_t events_from_ = 0;      // and its events below this one (an ended run's SR tail events lie past its records)
    int64_t prefix_difference_ = -1;
    int64_t end_ = -1;             // the last frame of a run that ended (LevelFinish, GameOver) on this version
    bool end_tried_ = false;       // the relaunch to draw end_ for a target past it was made
    bool relaunch_ = false, relaunch_edit_ = false;  // a new game is due (for an edit behind the game: not cancelled)
    bool edit_due_ = false;        // an edit the game did not take: the run's end and result are an earlier version's
                                   // until the new game for it starts
    int64_t stale_from_ = INT64_MAX;  // the running game's records and events from this frame on, which it may still
                                      // send after an edit behind it, are an earlier version's: not taken
    Clock::time_point changed_at_{};
    bool hung_ = false;
    int64_t progress_frame_ = -2;
    Clock::duration stalled_{};
    Clock::time_point last_poll_{}, first_record_at_{};
    bool reached_ = false;         // the running game reached its launch target (the fast-forward's end)
    std::map<int64_t, std::shared_ptr<bts::RetailPicture>> cache_;  // pictures of this version by frame
    std::shared_ptr<bts::RetailPicture> shown_;
    uint32_t shown_flags_ = 0;
    uint64_t serial_ = 0;
};
