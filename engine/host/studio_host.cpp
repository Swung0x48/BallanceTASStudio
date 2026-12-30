// Ballance TAS Studio engine host: plays one level with SimTool --tas's frame scheme (sim_tool.cpp run_tas) and writes
// one bts_trace_record per input frame, the events and the level blob (bts_proto.h, docs/engine.md).
//
// The host only reads the game: it inserts no blocks into behaviour graphs and wraps no prototype. Its events are the
// ones BML+ 0.3.12's hooks report (the numbering of the reference records' events.txt and meta.json), read from the
// blocks those hooks sit behind:
//  - a Wait Message block: the message manager activates its output at the end of frame k; the hook runs when its
//    script processes that output, in frame k + 1, or later if the script is paused. The host reports the event in
//    the frame whose tick consumed the output. A block not waiting (still re-arming after its last message) gets
//    no activation, which is why BML+ reports two Extrapoint messages of one frame once.
//  - a Switch On Message block: it reads its owner's messages of the last frame while it runs in frame k + 1, so a
//    message delivered at the end of frame k is an event of frame k + 1 if the block and its script are active then
//    (read as run_tas reads Level_Finish).
//
// Field readers follow Ballrain's headless agent (Ballrain headless/src/ballrain_agent.cpp at commit fc40c8e:
// BuildState's BALL, FRIC (+FRCP) and CAMS sections, SnapHs, the SR rule of Agent::Event / AfterTick, the tail after
// LevelFinish of Agent::Run), ported to the trace record.
//
// The x86p2002 build (BTS_PHYS2002_HOST) can run the original 2002 physics_RT.dll instead of the source physics
// (x86p2002/phys2002.h): then the IVP fields, the clock and its reset go through the DLL's memory.

#include "studio_host.h"
#include "studio_tools.h"
#ifdef BTS_CK2_REFERENCE
#include "reference_needs.h"
#endif
#include "bts_proto.h"
#include "bts_snapshot.h"
#include "bts_view_update.h"
#include "headless_engine.hpp"
#include "crash_report.hpp"
#include <bmmo_build_id.h>
#include "studio_script_adapter.h"
#if __has_include("studio_render.h")
#include "studio_render.h"
#endif

#include "CKAll.h"
#include "CKBehaviorManager.h"
#include "CKIpionManager.h"
#include "CKScriptProfile.h"
#include "InterfaceManager.h"
#include "VxWindowFunctions.h"
#include "ivp_environment.hxx"
#include "ivp_compact_ledge.hxx"
#include "ivp_mindist.hxx"

#include <physics/physics_state.hpp>
#include <game/script_replay.hpp>
#ifdef BTS_PHYS2002_HOST
#define BTS_NO_SNAPSHOTS   // the 2002 DLL's state is not reachable
#include "phys2002.h"
#endif

#include "Snapshot/Access.h"
#include "studio_rand_state.h"
#ifndef BTS_NO_SNAPSHOTS
#include "studio_saves.h"
#include "studio_snapshot.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cmath>
#include <cstdarg>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using bmmo::sim::headless_engine;

constexpr uint32_t kNoName = 0xFFFFFFFFu;
constexpr int kDefaultSrTail = 32;

// "a,b,c" as its items (empty items dropped).
std::vector<std::string> split_list(const std::string &list) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= list.size()) {
        size_t comma = list.find(',', at);
        if (comma == std::string::npos) comma = list.size();
        if (comma > at) out.push_back(list.substr(at, comma - at));
        at = comma + 1;
    }
    return out;
}
#ifdef BTS_PHYS2002_HOST
constexpr bool kHas2002 = true;
#else
constexpr bool kHas2002 = false;
#endif
#ifdef BTS_NO_SNAPSHOTS
constexpr bool kHasSnapshots = false;
#else
constexpr bool kHasSnapshots = true;
#endif
#if BMMO_CK_SNAPSHOTS
constexpr bool kSharedSnapshots = true;
#else
constexpr bool kSharedSnapshots = false;
#endif
constexpr const char *kSnapshotSystem = kSharedSnapshots ? "shared" : "studio";

// --physics, by default the 2002 DLL where the build has it.
bool use_2002(const studio_host_args &a) { return a.physics == "2002" || (a.physics.empty() && kHas2002); }
std::string dll_path(const studio_host_args &a) {
    return (std::filesystem::absolute(a.root) / "BuildingBlocks" / "physics_RT.dll").string();
}
// The sha256 of the DLL a 2002 run loads (whatever file is there: the load refuses any other than the 2002 one).
std::string physics_sha256(const studio_host_args &a) {
#ifdef BTS_PHYS2002_HOST
    if (use_2002(a)) return bts::phys2002::sha256_file(dll_path(a));
#endif
    return "";
}
const char *build_name(const studio_host_args &a) { return use_2002(a) ? "bts-engine phys2002" : "bts-engine x87soft"; }

void log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fputs("studio-host: ", stderr);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}
void log_line(const std::string &line) { log("%s", line.c_str()); }

enum msg_code : uint8_t {
    M_COUNTER_ON, M_COUNTER_OFF, M_PAUSE, M_UNPAUSE, M_START_LEVEL, M_CHECKPOINT, M_BALL_OFF, M_EXTRA_POINT,
    M_LIFE_UP, M_FINISH, M_GAME_OVER, M_BALLNAV_ON, M_BALLNAV_OFF, M_CAMNAV_ON, M_CAMNAV_OFF
};
// The blocks BML+ 0.3.12 hooks (EventHook.cpp, as Ballrain's agent rebuilds them in InstallHooks): the script, the
// sub-graph holding the block (top level if null) and the message. Of several matching blocks the last one counts,
// as in BML+'s search.
struct block_rule {
    const char *script, *graph, *message;
    msg_code code;
};
const block_rule kSwitchEvents[] = {   // Switch On Message outputs
    {"Event_handler", nullptr, "Pause Level", M_PAUSE},
    {"Event_handler", nullptr, "Unpause Level", M_UNPAUSE},
    {"Event_handler", nullptr, "Start Level", M_START_LEVEL},
    {"Gameplay_Energy", nullptr, "Counter active", M_COUNTER_ON},
    {"Gameplay_Energy", nullptr, "Counter inactive", M_COUNTER_OFF},
};
const block_rule kWaitEvents[] = {   // Wait Message blocks
    {"Gameplay_Events", nullptr, "Checkpoint reached", M_CHECKPOINT},
    {"Gameplay_Events", nullptr, "Game Over", M_GAME_OVER},
    {"Gameplay_Events", nullptr, "Level_Finish", M_FINISH},
    {"Gameplay_Energy", nullptr, "Life_Up", M_LIFE_UP},
    {"Gameplay_Energy", nullptr, "Ball Off", M_BALL_OFF},
    {"Gameplay_Energy", nullptr, "Extrapoint", M_EXTRA_POINT},
    {"Gameplay_Ingame", "CamNav On/Off", "CamNav activate", M_CAMNAV_ON},
    {"Gameplay_Ingame", "CamNav On/Off", "CamNav deactivate", M_CAMNAV_OFF},
    {"Gameplay_Ingame", "BallNav On/Off", "BallNav activate", M_BALLNAV_ON},
    {"Gameplay_Ingame", "BallNav On/Off", "BallNav deactivate", M_BALLNAV_OFF},
};

struct frame_scheme {
    int level, boot_ticks, offset, reset_frame, movement_check;
    unsigned seed;
    bool legacy, reset_precision, orig_random;
    int screen_modes;   // the accuracy switches of docs/engine.md 10, with the three above
    bool extra_x87, default_mat, view_update;
};
constexpr int kMaxScreenModes = 1024;

uint8_t ball_type_of(const char *name) {
    if (!name) return BTS_BALL_OTHER;
    if (!std::strcmp(name, "Ball_Wood")) return BTS_BALL_WOOD;
    if (!std::strcmp(name, "Ball_Stone")) return BTS_BALL_STONE;
    if (!std::strcmp(name, "Ball_Paper")) return BTS_BALL_PAPER;
    return BTS_BALL_OTHER;
}

// A cell's value into `out` (n bytes) only when the cell holds exactly that many: CKDataArray::GetElementValue copies a
// parameter cell's whole value, and a string cell's pointer, whatever the caller's buffer is. False (out untouched)
// otherwise.
bool cell_value(CKDataArray *a, int row, int col, void *out, size_t n) {
    if (!a || row < 0 || col < 0 || row >= a->GetRowCount() || col >= a->GetColumnCount()) return false;
    switch (a->GetColumnType(col)) {
        case CKARRAYTYPE_INT:
        case CKARRAYTYPE_FLOAT:
        case CKARRAYTYPE_OBJECT: return n == sizeof(CKDWORD) && a->GetElementValue(row, col, out);
        case CKARRAYTYPE_PARAMETER: {
            auto *p = reinterpret_cast<CKParameter *>(*a->GetElement(row, col));
            return p && p->GetDataSize() == static_cast<int>(n) && a->GetElementValue(row, col, out);
        }
        default: return false;
    }
}

// An object cell: an object column holds the CK id, a parameter column a parameter whose value is the id.
CKObject *object_cell(CKContext *ctx, CKDataArray *a, int row, int col) {
    if (a->GetColumnType(col) == CKARRAYTYPE_OBJECT) return a->GetElementObject(row, col);
    CK_ID id = 0;
    return cell_value(a, row, col, &id, sizeof(id)) ? ctx->GetObject(id) : nullptr;
}

bool starts_with(const char *s, const char *prefix) { return s && !std::strncmp(s, prefix, std::strlen(prefix)); }

// A score ball's objects are P_Extra_Point_Ball<k><nnn>: k = 0 the ball the player touches, 1..6 its small balls,
// nnn the instance (none for the template). Ballrain's ParseFollowerName.
bool score_ball_name(const char *n, std::string &instance, int &k) {
    static const char kPrefix[] = "P_Extra_Point_Ball";
    const size_t length = sizeof(kPrefix) - 1;
    if (!n || std::strncmp(n, kPrefix, length) || n[length] < '0' || n[length] > '6') return false;
    const char *rest = n + length + 1;
    const size_t r = std::strlen(rest);
    if (r && !(r == 3 && std::isdigit(static_cast<unsigned char>(rest[0])) &&
               std::isdigit(static_cast<unsigned char>(rest[1])) && std::isdigit(static_cast<unsigned char>(rest[2]))))
        return false;
    instance.assign(rest, r);
    k = n[length] - '0';
    return true;
}

void put_matrix(float out[12], const VxMatrix &m) {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) out[r * 3 + c] = m[r][c];
}

// FNV-1a 64 (Ballrain's HASH section uses the same function).
void fnv(uint64_t &h, const void *p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
}

// Whether bodies run blocks by their kernels when neither option says so: in the builds whose records were compared, x64
// Windows and Linux without pictures. Not in the one that draws (it alone has studio_render.h), the 32-bit one with the
// 2002 physics, or on macOS and ARM64.
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(__APPLE__) && !defined(BTS_PHYS2002_HOST) && !__has_include("studio_render.h")
constexpr bool kKernelsByDefault = true;
#else
constexpr bool kKernelsByDefault = false;
#endif
bool use_kernels(const studio_host_args &a) { return a.kernels < 0 ? kKernelsByDefault : a.kernels != 0; }

// A stretch of the engine's life, in seconds, and what of it went into the level: files read and their objects made, the
// hulls of the folder reck2-hulls among them; and hulls computed.
struct stretch {
    double seconds = 0, files = 0, hulls = 0;
};

class stopwatch {
public:
    explicit stopwatch(const CKPartTimes &parts) : parts_(parts), began_(parts) {}
    stretch read() const {
        const auto spent = [&](CK_SCRIPTPROFILE_PART part) { return (parts_.Ms[part] - began_.Ms[part]) / 1000; };
        const double ready = spent(CKSCRIPTPROFILE_HULL_FILES);
        return {std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count(),
                spent(CKSCRIPTPROFILE_FILES) + ready, spent(CKSCRIPTPROFILE_HULLS) - ready};
    }

private:
    const CKPartTimes &parts_;
    const CKPartTimes began_;
    const std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
};

std::filesystem::path beside_program(const char *name) {
    // On some systems VxMath names the program's folder, with a separator behind, whose parent is the same.
    return std::filesystem::path(VxGetModuleFileName(nullptr).CStr()).parent_path() / name;
}

// Where a run finds the level's hulls ready-made, and whether it keeps there those it has to compute: the folder it was
// told; else one beside the scripts it prints; else the one beside this program, which it only reads.
struct hull_folder {
    std::filesystem::path path;   // empty: none
    bool keeps = false;
};
hull_folder hulls_of(const studio_host_args &a) {
    constexpr const char *name = "reck2-hulls";
    if (a.no_hull_store) return {};
    if (!a.hull_store.empty()) return {a.hull_store, true};
    if (!a.print_modules.empty()) return {(a.print_modules / "").parent_path().replace_filename(name), true};
    return {beside_program(name)};
}

// What a script runs by when no library has it, not in those of --modules-late either; Ask: the run ends.
using host_needs::Fallback;
Fallback fallback(const studio_host_args &a) {
    if (a.interpret_only) return Fallback::Interpret;
    return !a.batch || a.interpret || !a.print_modules.empty() ? Fallback::Stitch : Fallback::Ask;
}
void log_missing_scripts(const studio_host_args &a, const studio_scripts::Libraries &shelf);

class Host {
public:
    explicit Host(const studio_host_args &args) : args_(args) {}
    ~Host() {
        const bts_rand_scope binding(rand_state_);
        write_kept();
#ifndef BTS_NO_SNAPSHOTS
#if BMMO_CK_SNAPSHOTS
        saves_.reset();
#endif
        ss_.reset();
#endif
        engine_.reset();
    }

    // A batch can keep the binding for its whole run. A pair hands it back after one input.
    struct Turn {
        explicit Turn(Host &host) : random(host.rand_state_), engine(*host.engine_) {}
        bts_rand_scope random;
        headless_engine::turn engine;
    };

    // Boot to the main menu, apply the legacy edit, load the level and run the hidden offset ticks (run_tas).
    bool load(const frame_scheme &s, std::string &error, bool menu_only = false);
    // Plays one input frame; fills rec and appends the frame's events to events().
    bool play(const bts_input_frame &in, bts_trace_record &rec, std::string &error);
    // One frame of the SR tail after LevelFinish: the last delta, no keys, no trace record.
    bool tail_frame(std::string &error);

    std::vector<uint8_t> &events() { return events_; }
    const std::vector<uint8_t> &level_blob() const { return level_; }
    // True once, after the frame whose end completed the level blob.
    bool take_new_level() { return std::exchange(level_new_, false); }
    int64_t frames() const { return frame_; }
    double game_time() const { return game_time_; }
    int64_t finish_frame() const { return finish_index_ < 0 ? -1 : finish_index_ + 1; }
    bool finished() const { return finish_index_ >= 0; }
    bool game_over() const { return game_over_; }
    bool sr_running() const { return sr_running_; }
    double sr() const { return sr_started_ ? sr_ : -1.0; }
    uint64_t hash() const { return hash_; }
    const std::string &ball_name() const { return ball_name_; }
    const stretch &boot() const { return boot_; }
    const CKPartTimes &part_times() const { return part_times_; }
    // What the load did, read back so that a run shows a switch took effect: the rows TT List ScreenModes wrote, and
    // whether the render manager's Default Mat exists.
    int screen_mode_rows() const { return screen_mode_rows_; }
    bool default_mat_present() const { return default_mat_present_; }
    // Where the host's and the engine's log lines go besides stderr (IPC: BTS_MSG_LOG to the core).
    void set_sink(std::function<void(int32_t, const std::string &)> sink) { sink_ = std::move(sink); }
    // Snapshots: given before load() (interval in ms of game time; 0 = off). snapshot_point() is the capture point at
    // the top of the frame loop: false with error when a capture failed.
    void enable_snapshots(double interval_ms, int64_t extra_frame = -1) {
        ss_interval_ = interval_ms;
        ss_extra_frame_ = extra_frame;
    }
    // IPC: the store and its birth log from the load on, taking no state until configure_snapshots() asks for them
    // (the core configures an engine after LOADED, but the birth log must see the level's bodies being made).
    void enable_snapshot_store() { ss_store_ = true; }
    // The core's configuration (bts_msg_snapshot_config): interval 0 keeps none. False when this engine has no store.
    // `store`: the folder its states go to as files, named <tag>-<n>.snap (none kept in the engine).
    bool configure_snapshots(double interval_ms, bool verify, const std::string &store, const std::string &tag);
    // Called after every state taken (IPC: the SAVED message).
    void set_saved_sink(std::function<void()> sink) { saved_sink_ = std::move(sink); }
    // IPC: BTS_MSG_PIECE payloads, each piece once per process (the core keeps them by id).
    void set_piece_sink(std::function<void(const std::vector<uint8_t> &)> sink) { piece_sink_ = std::move(sink); }
    // Nobody looks at the frames' records: of a frame only what the run itself needs is read from now on.
    void keep_no_records() { records_ = false; }
    void set_cold_first() { ss_cold_ = true; }
    bool ss_cold_ = false, ss_cold_taken_ = false;
    bool snapshot_point(std::string &error);
    CKContext *context() const { return ctx_; }
    const studio_tools::Hulls *hull_store() const { return hulls_.get(); }
    const studio_tools::Files *file_store() const { return files_.get(); }
    // Writes what this run made for later ones. Not in the middle of a stretch that is timed.
    void write_kept() {
        if (hulls_) hulls_->write();
        if (files_) files_->write();
    }
    studio_scripts::Libraries shelf() const {
        return ctx_ ? studio_scripts::libraries(*ctx_) : studio_scripts::Libraries{};
    }
    bool scripts_wait() const;
    // --script-profile: what was measured since the last call (first: since the level load began, or with runs the boot).
    CKScriptProfile take_script_profile() {
        CKScriptProfile next;
        next.PerScript = script_profile_.PerScript;
        next.PerBehavior = script_profile_.PerBehavior;
        return std::exchange(script_profile_, next);
    }
    // With --script-profile runs: how often every behavior ran since then. A restore puts the state's counts back.
    const auto &runs() const { return script_profile_.Runs; }
#ifndef BTS_NO_SNAPSHOTS
    bts_ss::engine_states *states() { return ss_.get(); }
#if BMMO_CK_SNAPSHOTS
    studio_saves::engine_saves *saves() { return saves_.get(); }
#endif
    // Calls f with the store of snapshots this engine has, if it has one. While there are two kinds of them.
    template <class F> void with_states(F &&f) {
#if BMMO_CK_SNAPSHOTS
        if (saves_) return f(*saves_);
#endif
        if (ss_) f(*ss_);
    }
#endif

private:
    bool tick(std::string &error);
    bool choose(std::string &error);
    void say(const char *fmt, ...);   // log() and the sink, level 1
    void tick_inputs(float delta, uint32_t keys);
    void after_tick();
    bool find_blocks(std::string &error);
    void read_messages();
    void apply(msg_code code);
    void event(uint32_t kind, int32_t a = 0, int32_t b = 0, const char *text = nullptr);
    void fill(bts_trace_record &r, const bts_input_frame &in);
    bool clock(double &now, double &last_psi);
    bool reset_clock(std::string &error);
    bool read_ivp(CK3dEntity *ball, bts_trace_record &r);
    bool read_forces(CK3dEntity *ball, IVP_Core *core, bts_trace_record &r);
    void read_piece(IVP_Synapse_Friction *partner, bts_trace_piece &out);
    void force_census();
    void store_contact(bts_trace_contact &c, const VxVector &centre, CK3dEntity *partner, const float normal[3],
                       const float point[3], float pressure, float gap);
    CKObject *cached(CK_ID &id, const char *name, CK_CLASSID cid);
    CKDataArray *array(CK_ID &id, const char *name) {
        return static_cast<CKDataArray *>(cached(id, name, CKCID_DATAARRAY));
    }
    int cell(CK_ID &id, const char *name, int row, int col);
    CK3dEntity *current_ball();
    CK3dEntity *active_ball();
    CK3dEntity *live_entity(const void *p);
    uint32_t name_index(CKObject *o);
    uint8_t contact_kind(CK3dEntity *e);
    uint8_t followers();
    void find_score_balls();
    bool level_complete();
    void export_level();
    // The host's half of a snapshot: every member a frame changes, as bytes, and back.
    mutable std::optional<uint64_t> level_digest_;
    uint64_t level_digest() const;
    void save_host(std::vector<uint8_t> &out) const;
    bool read_host(const std::vector<uint8_t> &in, bool apply, std::string &error);
    bool load_host(const std::vector<uint8_t> &in, std::string &error);

    const studio_host_args &args_;
    std::function<void(int32_t, const std::string &)> sink_;
    frame_scheme scheme_{};
    std::unique_ptr<studio_tools::Hulls> hulls_;        // hulls_of; before engine_, which uses it to its end
    std::unique_ptr<studio_tools::Files> files_;        // --file-store; the same
    CKPartTimes part_times_;                    // the same
    std::unique_ptr<headless_engine> engine_;
    CKContext *ctx_ = nullptr;
    size_t late_used_ = 0;                          // of --modules-late
    bool modules_at_due_ = !args_.modules_at.empty();
    CKIpionManager *phys_ = nullptr;   // the source physics' manager; null with the 2002 DLL
    // Every SetPhysicsForce block of the scene, and whether its root script is Gameplay_Ingame (the keys' forces);
    // taken with the level blob, the scripts are all loaded then, and again (due) when the player enters a level later
    // in the run, whose modules are other objects, and after a restore, which may go back past such an entry.
    std::vector<std::pair<CK_ID, bool>> force_blocks_;
    bool force_census_due_ = false;
    bool p2002_ = false;               // the 2002 DLL runs the physics
    int codes_[6] = {CKKEY_UP, CKKEY_DOWN, CKKEY_LEFT, CKKEY_RIGHT, CKKEY_LSHIFT, CKKEY_SPACE};
    stretch boot_;
    int screen_mode_rows_ = -1;
    bool default_mat_present_ = false;
    CKScriptProfile script_profile_;

    int64_t frame_ = 0;            // the next input frame
    int64_t event_frame_ = 0;      // the frame the next events belong to (tail frames continue the count)
    float last_delta_ = 1000.0f / 132.0f;
    double game_time_ = 0, sr_ = 0;
    bool sr_running_ = false, sr_started_ = false, paused_ = false, ballnav_ = false, dead_ = false;
    bool game_over_ = false;
    int64_t finish_index_ = -1;
    bool clock_reset_ = false;
    int64_t psi_before_ = 0;
    int32_t points_before_ = 0;   // the Points cell after the last fill() or EXTRA_POINT event
    int32_t extra_gain_ = 0;      // points risen since the last EXTRA_POINT event
    uint64_t hash_ = 1469598103934665603ull;
    std::string ball_name_;
    bool records_ = true;         // false: see keep_no_records
    std::vector<msg_code> pending_;   // Switch On Message events of the next frame
    struct switch_watch {
        CK_ID script, block, owner;
        int message;
        msg_code code;
    };
    struct wait_watch {
        CK_ID block;
        msg_code code;
        bool active;   // the output the message manager activated, not yet processed
    };
    std::vector<switch_watch> switches_;
    std::vector<wait_watch> waits_;
    std::vector<uint8_t> events_;
    std::vector<uint8_t> level_;
    bool level_new_ = false;

    CK_ID gameplay_id_ = 0, energy_id_ = 0, ingame_id_ = 0, current_id_ = 0, cam_id_ = 0,
          cam_ref_id_ = 0, active_param_id_ = 0, floors_id_ = 0, rails_id_ = 0, stoppers_id_ = 0;
    CK_ID active_ball_id_ = 0;
    std::unordered_map<std::string, uint32_t> name_index_;
    // followers()'s score ball objects by instance: ids (0 where the object is missing) and the names they had. A
    // cache of the scene, made again from the scene alone (followers()).
    struct score_ball {
        CK_ID ball[7] = {};
        std::string name[7];
    };
    std::vector<score_ball> score_balls_;
    int score_entities_ = -1;   // the 3D entity count they were found at
    bool level_started_ = false;   // LEVEL_START seen: no state is taken before it
    // The camera navigation switched on after LEVEL_START: no state is taken before it either. Not in the host half:
    // it is true at every state the rule takes and never goes back to false (only a test state of --ss-capture-at
    // can be earlier; a restore of one leaves it true, which can move later states earlier, never the world).
    bool camera_on_ = false;
    uint32_t rand_state_ = 1;      // the game's rand() state (studio_rand.h), per engine so a snapshot can carry it
    double ss_interval_ = 0;
    int64_t ss_extra_frame_ = -1;   // a test's extra state, taken whatever the first-state rule says
    bool ss_store_ = false;         // keep the store even with no interval (IPC)
    std::function<void()> saved_sink_;
    std::function<void(const std::vector<uint8_t> &)> piece_sink_;
    std::unordered_set<uint64_t> pieces_sent_;
#ifndef BTS_NO_SNAPSHOTS
    std::unique_ptr<bts_ss::engine_states> ss_;
#if BMMO_CK_SNAPSHOTS
    std::unique_ptr<studio_saves::engine_saves> saves_;
#endif
#endif
};

// An object by name, its id kept in `id`. The kept id is taken only while it still names that object: when the player
// leaves a level its objects go, and CK gives their ids to the objects made next.
CKObject *Host::cached(CK_ID &id, const char *name, CK_CLASSID cid) {
    if (id)
        if (CKObject *o = ctx_->GetObject(id); o && CKIsChildClassOf(o, cid) && o->GetName() && !std::strcmp(o->GetName(), name))
            return o;
    CKObject *o = ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(name), cid, nullptr);
    id = o ? o->GetID() : 0;
    return o;
}

int Host::cell(CK_ID &id, const char *name, int row, int col) {
    int value = 0;
    if (CKDataArray *a = array(id, name))
        cell_value(a, row, col, &value, sizeof(value));
    return value;
}

// run_tas's ball: CurrentLevel[0][1].
CK3dEntity *Host::current_ball() {
    CKDataArray *a = array(current_id_, "CurrentLevel");
    return a && a->GetColumnCount() > 1 ? CK3dEntity::Cast(a->GetElementObject(0, 1)) : nullptr;
}

// BML+'s ActiveBallChanged reads Gameplay_Ingame's local "ActiveBall" (BallrainIO OnLoadScript, Ballrain's agent).
CK3dEntity *Host::active_ball() {
    auto *param = static_cast<CKParameter *>(active_param_id_ ? ctx_->GetObject(active_param_id_) : nullptr);
    if (!param) {
        const int n = ctx_->GetObjectsCountByClassID(CKCID_BEHAVIOR);
        CK_ID *ids = ctx_->GetObjectsListByClassID(CKCID_BEHAVIOR);
        for (int i = 0; i < n && !param; ++i) {
            auto *b = static_cast<CKBehavior *>(ctx_->GetObject(ids[i]));
            if (!b || b->GetParent() || !b->GetName() || std::strcmp(b->GetName(), "Gameplay_Ingame")) continue;
            for (int k = 0; k < b->GetLocalParameterCount() && !param; ++k) {
                CKParameter *p = b->GetLocalParameter(k);
                if (p && p->GetName() && !std::strcmp(p->GetName(), "ActiveBall")) param = p;
            }
        }
        active_param_id_ = param ? param->GetID() : 0;
    }
    return param ? CK3dEntity::Cast(param->GetValueObject()) : nullptr;
}

// A pointer read from the 2002 DLL's memory (a contact partner's client_data) as a 3D entity, only if it is one of
// the context's live entities (Ballrain's reader resolves it through its map of entities too).
CK3dEntity *Host::live_entity(const void *p) {
    if (!p) return nullptr;
    const XObjectPointerArray &all = ctx_->GetObjectListByType(CKCID_3DENTITY, TRUE);
    for (int k = 0; k < all.Size(); ++k)
        if (all[k] == p) return static_cast<CK3dEntity *>(all[k]);
    return nullptr;
}

uint32_t Host::name_index(CKObject *o) {
    if (!o || !o->GetName()) return kNoName;
    auto it = name_index_.find(o->GetName());
    return it != name_index_.end() ? it->second : kNoName;
}

// The partner's kind from the level's physics groups (Ballrain docs/state-spec.md: Phys_Floors, Phys_FloorRails,
// Phys_FloorStopper) and from the names of the gameplay objects. Found anew for every contact: an answer kept by CK id
// would be another object's after the player leaves the level and enters one again.
uint8_t Host::contact_kind(CK3dEntity *e) {
    if (!e) return BTS_CONTACT_UNKNOWN;
    auto in = [&](CK_ID &id, const char *group) {
        auto *g = static_cast<CKGroup *>(cached(id, group, CKCID_GROUP));
        return g && e->IsInGroup(g);
    };
    const char *n = e->GetName();
    if (in(floors_id_, "Phys_Floors")) return BTS_CONTACT_FLOOR;
    if (in(rails_id_, "Phys_FloorRails")) return BTS_CONTACT_RAIL;
    if (in(stoppers_id_, "Phys_FloorStopper")) return BTS_CONTACT_STOPPER;
    if (n && std::strstr(n, "Modul")) return BTS_CONTACT_MODULE;   // P_Modul_*, and Modul17_* parts
    if (starts_with(n, "Ball_") || starts_with(n, "P_Ball_")) return BTS_CONTACT_BALL;
    if (starts_with(n, "P_Box")) return BTS_CONTACT_WOOD;
    return BTS_CONTACT_UNKNOWN;
}

// Small score balls in flight (Ballrain's Agent::CountFollowers, docs/engine.md 3.2): the visible small balls of every
// instance whose touched ball is hidden. The game hides the touched ball when its 100 points are added, and a small
// ball when it arrives (+20) or is lost at a checkpoint, so the count needs no history. An instance whose touched
// ball is missing counts none.
uint8_t Host::followers() {
    // The objects are found again when the 3D entities (of every class: the balls are 3D sprites) change in number, or
    // a cached one is gone or renamed (an id is reused once its object is gone).
    int entities = 0;
    for (CK_CLASSID cid = 0; cid < CKGetClassCount(); ++cid)
        if (CKIsChildClassOf(cid, CKCID_3DENTITY)) entities += ctx_->GetObjectsCountByClassID(cid);
    bool fresh = entities == score_entities_;
    for (size_t i = 0; fresh && i < score_balls_.size(); ++i)
        for (int k = 0; fresh && k < 7; ++k)
            if (const CK_ID id = score_balls_[i].ball[k]) {
                CKObject *o = ctx_->GetObject(id);
                fresh = o && o->GetName() && score_balls_[i].name[k] == o->GetName();
            }
    if (!fresh) {
        find_score_balls();
        score_entities_ = entities;
    }
    unsigned n = 0;
    for (const score_ball &s : score_balls_) {
        CKObject *touched = s.ball[0] ? ctx_->GetObject(s.ball[0]) : nullptr;
        if (!touched || touched->IsVisible()) continue;
        for (int k = 1; k < 7; ++k)
            if (CKObject *o = s.ball[k] ? ctx_->GetObject(s.ball[k]) : nullptr) n += o->IsVisible() ? 1 : 0;
    }
    return static_cast<uint8_t>(std::min(n, 255u));
}

void Host::find_score_balls() {
    score_balls_.clear();
    std::unordered_map<std::string, size_t> by_instance;
    const XObjectPointerArray &all = ctx_->GetObjectListByType(CKCID_3DENTITY, TRUE);
    for (int i = 0; i < all.Size(); ++i) {
        CKObject *o = all[i];
        std::string instance;
        int k = 0;
        if (!o || !score_ball_name(o->GetName(), instance, k)) continue;
        auto it = by_instance.emplace(instance, score_balls_.size()).first;
        if (it->second == score_balls_.size()) score_balls_.push_back(score_ball{});
        score_balls_[it->second].ball[k] = o->GetID();
        score_balls_[it->second].name[k] = o->GetName();
    }
}

void Host::say(const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    log("%s", text);
    if (sink_) sink_(1, std::string("studio-host: ") + text);
}

bool Host::load(const frame_scheme &s, std::string &error, bool menu_only) {
    scheme_ = s;
    const stopwatch watch(part_times_);
    bmmo::sim::engine_options options;
    options.game_root = args_.root;
#if __has_include("studio_render.h")
    options.make_window = studio_render_shared::window;
    options.present = studio_render_shared::after_tick;
#endif
    if (s.view_update && !use_2002(args_)) {
        // Only a renderer or a reusable picture state needs every billboard basis.
        // The ordinary batch trace reads the camera and score positions.
#ifdef BTS_CK2_REFERENCE
        bool picture = true;   // its states are compared with a full run's
#else
        bool picture = (args_.needs & host_needs::PICTURE) != 0;
#endif
#if !__has_include("studio_render.h")
        if (args_.batch && args_.snapshot_ms == 0) picture = false;
#endif
        using View = bmmo::sim::view_update;
        options.view = picture ? View::full : View::score_positions;
    }
    // A custom map: the engine loads it into the level's slot instead of the slot's own file (the slot still decides
    // the ball, the sky, the music and the level bonus).
    if (!args_.map.empty()) options.map_file = std::filesystem::u8path(args_.map);
    options.log = [this](const std::string &text) {
        std::fprintf(stderr, "%s\n", text.c_str());
        if (sink_) sink_(1, text);
    };
    options.screen_mode_rows = s.screen_modes > 0 ? s.screen_modes : 0;
    options.extra_x87 = s.extra_x87;
    options.default_mat_at_load = s.default_mat;
#ifdef BTS_PHYS2002_HOST
    if (use_2002(args_)) bts::phys2002::select(dll_path(args_));   // loaded while the engine registers its plugins
#endif
    const bts_rand_scope binding(rand_state_);
    engine_ = headless_engine::create(options, error);
    if (!engine_) return false;
#ifdef BTS_PHYS2002_HOST
    p2002_ = bts::phys2002::loaded();
#endif
    if (use_2002(args_) != p2002_) {
        error = "the 2002 physics_RT.dll was selected but is not loaded";
        return false;
    }
    const auto turn = engine_->enter();
    bts_srand(1);
    engine_->context()->SetRandomSeed(1);   // CK2 draws from a stream of its own, seeded with the time as well
    ctx_ = engine_->context();
    ctx_->SetPartTimes(&part_times_);
    if (!p2002_) {
        engine_->physics()->SetLookupTimingOutsideProfiling(FALSE);
        engine_->physics()->EnableConvexCache(TRUE);
    }
    if (const hull_folder ready = hulls_of(args_); !ready.path.empty() && !p2002_) {
        std::error_code ec;
        if (ready.keeps) std::filesystem::create_directories(ready.path, ec);
        if (std::filesystem::is_directory(ready.path, ec)) {
            hulls_ = studio_tools::hulls(ready.path, BMMO_PHYSICS_BUILD_ID, ready.keeps);
            if (!hulls_ && ready.keeps) return error = "Hull storage is unavailable", false;
            if (hulls_) engine_->physics()->SetHullStore(hulls_.get());
        } else if (ready.keeps) return error = "the folder for hulls cannot be made", false;
    }
    if (!args_.file_store.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(args_.file_store, ec);
        if (!std::filesystem::is_directory(args_.file_store, ec)) return error = "the folder for unpacked files cannot be made", false;
        files_ = studio_tools::files(args_.file_store);
        if (!files_) return error = "File storage is unavailable", false;
        ctx_->GetPathManager()->SetUnpackedFiles(files_.get());
    }
    if (args_.script_profile == "runs") {   // the menu's scripts too
        script_profile_.PerBehavior = true;
        ctx_->SetScriptProfile(&script_profile_);
    }
#ifdef BTS_CK2_REFERENCE
    if (args_.needs != host_needs::ALL) reference_needs::install(ctx_, args_.needs == 0);
#endif
    // The 2002 DLL must not call the source manager from a Random block.
    host_needs::Options recipe{args_.needs, true, !s.orig_random && !p2002_, s.legacy};
    recipe.fallback = args_.modules_late.empty() ? fallback(args_) : Fallback::Ask;
    recipe.kernels = use_kernels(args_);
    recipe.leave_every = args_.leave_every;
    recipe.fault_every = args_.fault_every;
    const bool libraries = !args_.modules.empty() || !args_.modules_late.empty() || !args_.modules_at.empty();
    error = studio_scripts::prepare(*engine_, recipe, libraries, !args_.print_modules.empty(), args_.kernels_check != 0,
                                    [this](std::string &why) { return choose(why); });
    if (!error.empty()) return false;
    if (error = host_needs::attach(*engine_, recipe, log_line); !error.empty()) return false;
    if (!engine_->load_composition(error)) return false;
    if (!args_.print_modules.empty() && !studio_scripts::print_to(*ctx_, args_.print_modules, error)) return false;
    for (const auto &folder : args_.modules)
        if (!studio_scripts::add(*ctx_, folder, error)) return false;
    // run_tas from here on.
    for (int i = 0; i < s.boot_ticks; ++i)
        if (!tick(error)) return false;
    if (menu_only) return true;
    if (error = host_needs::before_level(*ctx_, recipe); !error.empty()) return false;
#ifndef BTS_NO_SNAPSHOTS
#if BMMO_CK_SNAPSHOTS
    if ((ss_interval_ > 0 || !args_.batch) && args_.ss_system == "shared" && !p2002_) {
        saves_ = std::make_unique<studio_saves::engine_saves>(
            ctx_, host_needs::text(args_.needs),
            studio_saves::host_part{[this](std::vector<uint8_t> &b) { save_host(b); },
                                    [this](const std::vector<uint8_t> &b, bool apply, std::string &e) { return read_host(b, apply, e); },
                                    &rand_state_, &BtsHostAccess::ticks(*engine_)},
            args_.ss_witness);
        saves_->configure({ss_interval_, static_cast<size_t>(args_.ss_budget_mb * 1024 * 1024), true}, 0);
    } else
#endif
    if ((ss_interval_ > 0 || ss_store_ || !args_.script_image.empty()) && !p2002_) {   // the birth log listens before the level's bodies are made
        bts_ss::config c;
        c.interval_ms = ss_interval_;
        c.witness = args_.ss_witness;
#ifdef BTS_CK2_REFERENCE
        c.names = !args_.ss_export.empty();
#endif
        c.corrupt = args_.ss_corrupt;
        for (const std::string &item : split_list(args_.ss_keep_render))
            c.options.keep_render |= item == "groups" ? bts_ss::ck_options::RENDER_GROUPS
                                     : item == "vertices" ? bts_ss::ck_options::RENDER_VERTICES
                                                          : bts_ss::ck_options::RENDER_TEXTURES;
        c.budget_bytes = static_cast<size_t>(args_.ss_budget_mb * 1024 * 1024);
        c.test = args_.ss_test;
        for (const std::string &item : split_list(args_.ss_omit)) c.options.omit.push_back(bts_ss::ck_part_of(item));
        ss_ = std::make_unique<bts_ss::engine_states>(
            c, *engine_, engine_->physics(), &rand_state_,
            bts_ss::host_half{[this](bts_ss::bytes &b) { save_host(b); },
                              [this](const bts_ss::bytes &b, std::string &e) { return load_host(b, e); },
                              [this] { return ball_name_; }});
        ss_->set_build(BMMO_PHYSICS_BUILD_ID);
        ss_->start_birth_log();
    }
#endif
    engine_->set_reset_precision_on_load(s.reset_precision);
    if (args_.script_profile == "total" || args_.script_profile == "scripts") {
        script_profile_.PerScript = args_.script_profile == "scripts";
        ctx_->SetScriptProfile(&script_profile_);
    }
    if (!engine_->load_level(s.level, error)) return false;
    for (int i = 0; i < s.offset; ++i) {
        if (!tick(error)) return false;
#ifndef BTS_NO_SNAPSHOTS
        // drained every tick: the physics event log keeps at most 256 KB, and the level's build fills it
        if (ss_) ss_->after_frame(-1);
#endif
    }
    CK_ID keyboard = 0;
    for (int k = 0; k < 6; ++k)
        if (const int code = cell(keyboard, "Keyboard", 0, k)) codes_[k] = code;
    phys_ = engine_->physics();
    // Ball pairs are ordered by CK id (docs/engine.md): the product build's key, or the 2002 DLL's hooked compare.
#ifdef BTS_PHYS2002_HOST
    if (p2002_ && !bts::phys2002::ball_hook_installed()) {
        error = "the 2002 DLL's ball-pair compare is not hooked";
        return false;
    }
#endif
    IVP_Environment *env = phys_ ? phys_->GetEnvironment() : nullptr;
    if (!p2002_ && (!env || !env->has_client_data_compare())) {
        error = "the physics environment has no ball-pair key (a build without VX_X87_GAME?)";
        return false;
    }
    double now = 0, last_psi = 0;
    if (!clock(now, last_psi)) {
        error = "no physics clock";
        return false;
    }
    psi_before_ = std::llround(last_psi * 66.0);
    if (!find_blocks(error)) return false;
    read_messages();   // delivered during the hidden ticks: events of frame 0
    InterfaceManager *im = InterfaceManager::GetManager(ctx_);
    screen_mode_rows_ = im ? im->GetStudioSwitches().listedRows : -1;
    default_mat_present_ = ctx_->GetObjectByNameAndClass(const_cast<CKSTRING>("Default Mat"), CKCID_MATERIAL) != nullptr;
    say("load: %d ScreenModes rows, Default Mat %s, TT Extra %s", screen_mode_rows_,
        default_mat_present_ ? "present" : "absent", s.extra_x87 ? "x87" : "float");
    if (auto *cam = CK3dEntity::Cast(cached(cam_id_, "InGameCam", CKCID_3DENTITY))) {
        CK3dEntity *t = CKIsChildClassOf(cam, CKCID_CAMERA) ? static_cast<CKCamera *>(cam)->GetTarget() : nullptr;
        CK3dEntity *p = t ? t->GetParent() : nullptr;
        say("camera: InGameCam target %s, its parent %s", t && t->GetName() ? t->GetName() : "-",
            p && p->GetName() ? p->GetName() : "-");
    }
    boot_ = watch.read();
    write_kept();
    return true;
}

void Host::tick_inputs(float delta, uint32_t keys) {
    engine_->set_frame_ms(delta);
    unsigned char keyboard[256] = {};
    for (int k = 0; k < 6; ++k) keyboard[codes_[k] & 0xFF] = (keys >> k) & 1u;
    keyboard[CKKEY_Q] = (keys >> 6) & 1u;
    keyboard[CKKEY_ESCAPE] = (keys >> 7) & 1u;
    keyboard[CKKEY_RETURN] = (keys >> 8) & 1u;
    engine_->set_keyboard_state(keyboard);
}

bool Host::clock(double &now, double &last_psi) {
#ifdef BTS_PHYS2002_HOST
    if (p2002_) return bts::phys2002::read_clock(ctx_, now, last_psi);
#endif
    IVP_Environment *env = phys_ ? phys_->GetEnvironment() : nullptr;
    if (!env) return false;
    now = env->get_current_time().get_seconds();
    last_psi = env->get_old_time_of_last_PSI().get_seconds();
    return true;
}

// run_tas's clock reset, verbatim; on the 2002 DLL's memory as TASSupport's OnStart and Ballrain's hl-win do it.
bool Host::reset_clock(std::string &error) {
    const float delta = engine_->time_manager()->GetLastDeltaTime();
#ifdef BTS_PHYS2002_HOST
    if (p2002_) return bts::phys2002::reset_clock(ctx_, delta, scheme_.movement_check, scheme_.seed, error);
#endif
    bmmo_physics_clock_state clock{};
    if (!bmmo::physics::get_clock_state(phys_, clock, error)) return false;
    clock.base_time = 0;
    clock.current_time = 0;
    clock.time_of_last_psi = 0;
    clock.time_of_next_psi = 1.0 / 66;
    if (scheme_.movement_check >= 0) clock.next_movement_check = scheme_.movement_check;
    bmmo::physics::set_movement_seed(phys_, static_cast<int>(scheme_.seed));
    if (!bmmo::physics::set_clock_state(phys_, clock, error)) return false;
    phys_->m_DeltaTime = delta;
    return true;
}

// A tick; while scripts without printed code hold it up nothing of it has happened, and it is asked for again.
bool Host::tick(std::string &error) {
    if (modules_at_due_ && engine_->ticks() >= args_.modules_at_tick) {
        modules_at_due_ = false;
        log("tick %llu: the folder of --modules-at is handed in", static_cast<unsigned long long>(engine_->ticks()));
        if (!studio_scripts::add(*ctx_, args_.modules_at, error)) return false;
    }
    if (!engine_->tick(error)) return false;
#ifdef BTS_CK2_REFERENCE
    if (ss_ && args_.script_image == "check") return ss_->verify_scripts(error);
#endif
    return true;
}

bool Host::scripts_wait() const {
    return std::ranges::any_of(shelf().missing, &studio_scripts::Missing::waits);
}

// What becomes of the scripts that wait. A script that was to run compiled and does not would change nothing but the time,
// so nobody would notice: a run that allows no interpretation ends.
bool Host::choose(std::string &error) {
    std::string names;
    for (const auto &m : shelf().missing)
        if (m.waits) names += (names.empty() ? "" : ", ") + m.script;
    const auto say_choice = [&](const char *choice) {
        log("tick %llu waits for scripts without printed code: %s; %s", static_cast<unsigned long long>(engine_->ticks()), names.c_str(), choice);
    };
    if (late_used_ < args_.modules_late.size()) {
        say_choice("another folder is looked in");
        return studio_scripts::add(*ctx_, args_.modules_late[late_used_++], error);
    } else if (const Fallback chosen = fallback(args_); chosen == Fallback::Stitch) {
        say_choice("they are stitched, and run interpreted where that cannot be");
        return studio_scripts::resolve(*ctx_, chosen, error);
    } else if (chosen == Fallback::Interpret) {
        say_choice("they run interpreted");
        return studio_scripts::resolve(*ctx_, chosen, error);
    } else {
        say_choice("the run ends");
        error = "a script has no printed code, and without --interpret none may run by anything else";
        return false;
    }
}

bool Host::play(const bts_input_frame &in, bts_trace_record &rec, std::string &error) {
    if (frame_ == scheme_.reset_frame) {
        if (!reset_clock(error)) return false;
        clock_reset_ = true;
        psi_before_ = 0;
    }
    tick_inputs(in.delta_ms, in.keys);
    if (!tick(error)) return false;
#ifndef BTS_NO_SNAPSHOTS
    if (ss_) ss_->after_frame(frame_);
#endif
    last_delta_ = in.delta_ms;
    game_time_ += in.delta_ms;
    after_tick();
    fill(rec, in);
    // run_tas's All_Gameplay call, kept so the object's message state matches plain SimTool's.
    if (auto *gameplay = static_cast<CKBeObject *>(cached(gameplay_id_, "All_Gameplay", CKCID_BEOBJECT)))
        gameplay->SetAsWaitingForMessages();
    read_messages();
    if (level_.empty() && level_complete()) {
        export_level();
        level_new_ = true;
    }
    ++frame_;
    event_frame_ = frame_;
    return true;
}

bool Host::tail_frame(std::string &error) {
    tick_inputs(last_delta_, 0);
    if (!tick(error)) return false;
    after_tick();
    read_messages();
    ++event_frame_;
    return true;
}

// The frame's events (delivered at the end of the previous tick), then the SR rule: BML+ 0.3.12's timer adds the
// frame's delta after the frame's events when it runs (Ballrain's Agent::AfterTick).
void Host::after_tick() {
    const std::vector<msg_code> now = std::move(pending_);
    pending_.clear();
    for (msg_code code : now) apply(code);
    for (wait_watch &w : waits_) {
        auto *b = static_cast<CKBehavior *>(ctx_->GetObject(w.block));
        const bool active = b && b->IsOutputActive(0);
        if (w.active && !active) apply(w.code);
        w.active = active;
    }
    CK3dEntity *ball = active_ball();
    const CK_ID id = ball ? ball->GetID() : 0;
    if (id != active_ball_id_) {
        CKObject *old = active_ball_id_ ? ctx_->GetObject(active_ball_id_) : nullptr;
        event(BTS_EV_BALL_CHANGE, ball ? ball_type_of(ball->GetName()) : BTS_BALL_NONE,
              old ? ball_type_of(old->GetName()) : BTS_BALL_NONE);
        active_ball_id_ = id;
    }
    if (sr_running_) sr_ += static_cast<double>(engine_->time_manager()->GetLastDeltaTime());
}

// The blocks of kSwitchEvents and kWaitEvents, in base.cmo's scripts (there from the boot on).
bool Host::find_blocks(std::string &error) {
    CKMessageManager *mm = ctx_->GetMessageManager();
    auto message_type = [&](const char *name) {   // by name: AddMessageType would add one
        for (int i = 0; i < mm->GetMessageTypeCount(); ++i)
            if (mm->GetMessageTypeName(i) && !std::strcmp(mm->GetMessageTypeName(i), name)) return i;
        return -1;
    };
    auto root = [&](const char *name) -> CKBehavior * {
        const int n = ctx_->GetObjectsCountByClassID(CKCID_BEHAVIOR);
        CK_ID *ids = ctx_->GetObjectsListByClassID(CKCID_BEHAVIOR);
        for (int i = 0; i < n; ++i) {
            auto *b = static_cast<CKBehavior *>(ctx_->GetObject(ids[i]));
            if (b && !b->GetParent() && b->GetName() && !std::strcmp(b->GetName(), name)) return b;
        }
        return nullptr;
    };
    std::function<CKBehavior *(CKBehavior *, const char *)> graph = [&](CKBehavior *b, const char *name) {
        for (int i = 0; b && i < b->GetSubBehaviorCount(); ++i) {
            CKBehavior *sub = b->GetSubBehavior(i);
            if (sub->GetName() && !std::strcmp(sub->GetName(), name)) return sub;
            if (CKBehavior *found = graph(sub, name)) return found;
        }
        return static_cast<CKBehavior *>(nullptr);
    };
    auto last_block = [&](CKBehavior *g, const char *block, int message) {   // message < 0: any
        CKBehavior *found = nullptr;
        for (int i = 0; g && i < g->GetSubBehaviorCount(); ++i) {
            CKBehavior *sub = g->GetSubBehavior(i);
            if (!sub->GetName() || std::strcmp(sub->GetName(), block)) continue;
            CKParameterIn *in = sub->GetInputParameter(0);
            CKParameter *source = in ? in->GetDirectSource() : nullptr;
            int value = -1;
            if (source && source->GetDataSize() == static_cast<int>(sizeof(value))) source->GetValue(&value);
            if (message < 0 || value == message) found = sub;
        }
        return found;
    };
    for (const block_rule &r : kSwitchEvents) {
        CKBehavior *script = root(r.script);
        CKBehavior *som = last_block(script, "Switch On Message", -1);
        const int type = message_type(r.message);
        if (!som || type < 0) {
            error = std::string("no Switch On Message for ") + r.message + " in " + r.script;
            return false;
        }
        switches_.push_back(switch_watch{script->GetID(), som->GetID(), script->GetOwner()->GetID(), type, r.code});
    }
    for (const block_rule &r : kWaitEvents) {
        CKBehavior *script = root(r.script);
        CKBehavior *wait = last_block(r.graph ? graph(script, r.graph) : script, "Wait Message", message_type(r.message));
        if (!wait || message_type(r.message) < 0) {
            error = std::string("no Wait Message for ") + r.message + " in " + r.script;
            return false;
        }
        waits_.push_back(wait_watch{wait->GetID(), r.code, wait->IsOutputActive(0) != FALSE});
    }
    return true;
}

// After a tick: the Switch On Message events of the next frame.
void Host::read_messages() {
    for (const switch_watch &w : switches_) {
        auto *script = static_cast<CKBehavior *>(ctx_->GetObject(w.script));
        auto *som = static_cast<CKBehavior *>(ctx_->GetObject(w.block));
        auto *owner = static_cast<CKBeObject *>(ctx_->GetObject(w.owner));
        if (!script || !som || !owner || !script->IsActive() || !som->IsActive()) continue;
        for (int i = 0; i < owner->GetLastFrameMessageCount(); ++i)
            if (owner->GetLastFrameMessage(i)->GetMsgType() == w.message) {
                pending_.push_back(w.code);
                break;
            }
    }
}

void Host::apply(msg_code code) {
    switch (code) {
        case M_COUNTER_ON:
            sr_running_ = true;
            if (!sr_started_) extra_gain_ = 0;   // the level's starting points are no pickup
            if (!sr_started_) event(BTS_EV_SR_START);
            sr_started_ = true;
            break;
        case M_COUNTER_OFF: sr_running_ = false; break;
        case M_PAUSE:
            sr_running_ = false;
            paused_ = true;
            event(BTS_EV_PAUSE, 1);
            break;
        case M_UNPAUSE:   // BML+ 0.3.12 restarts the timer on any unpause
            sr_running_ = true;
            if (!sr_started_) event(BTS_EV_SR_START);
            sr_started_ = true;
            paused_ = false;
            event(BTS_EV_PAUSE, 0);
            break;
        case M_START_LEVEL:
            force_census_due_ |= level_started_;   // not the run's first level start: left and entered again
            level_started_ = true;
            event(BTS_EV_LEVEL_START, scheme_.level);
            break;
        case M_CHECKPOINT: event(BTS_EV_SECTOR, cell(ingame_id_, "IngameParameter", 0, 1)); break;
        case M_BALL_OFF:
            dead_ = true;
            event(BTS_EV_DEATH, cell(energy_id_, "Energy", 0, 1));
            break;
        case M_EXTRA_POINT: {
            // The points added since the last EXTRA_POINT event: the Points cell rises in the frame before the event's
            // (the Wait Message hook runs a frame late), and two pickups of one frame give one event.
            const int32_t now = cell(energy_id_, "Energy", 0, 0);
            extra_gain_ += std::max<int32_t>(0, now - points_before_);
            points_before_ = now;
            event(BTS_EV_EXTRA_POINT, extra_gain_);
            extra_gain_ = 0;
            break;
        }
        case M_LIFE_UP: event(BTS_EV_EXTRA_LIFE, cell(energy_id_, "Energy", 0, 1)); break;
        case M_FINISH:
            if (finish_index_ < 0) finish_index_ = event_frame_;
            event(BTS_EV_LEVEL_FINISH);
            break;
        case M_GAME_OVER:
            game_over_ = true;
            event(BTS_EV_GAME_OVER);
            break;
        case M_BALLNAV_ON:
            if (dead_) event(BTS_EV_RESPAWN);
            dead_ = false;
            ballnav_ = true;
            event(BTS_EV_BALLNAV, 1);
            break;
        case M_BALLNAV_OFF:
            ballnav_ = false;
            event(BTS_EV_BALLNAV, 0);
            break;
        case M_CAMNAV_ON:
            if (level_started_) camera_on_ = true;
            event(BTS_EV_CAMNAV, 1);
            break;
        case M_CAMNAV_OFF: event(BTS_EV_CAMNAV, 0); break;
    }
}

void Host::event(uint32_t kind, int32_t a, int32_t b, const char *text) {
    const uint32_t text_length = text ? static_cast<uint32_t>(std::strlen(text)) : 0;
    bts_event e{};
    e.size = static_cast<uint32_t>((sizeof(bts_event) + text_length + 7) & ~size_t(7));
    e.kind = kind;
    e.frame = event_frame_;
    e.a = a;
    e.b = b;
    e.text_length = text_length;
    const size_t at = events_.size();
    events_.resize(at + e.size, 0);
    std::memcpy(events_.data() + at, &e, sizeof(e));
    if (text_length) std::memcpy(events_.data() + at + sizeof(e), text, text_length);
}

void Host::fill(bts_trace_record &r, const bts_input_frame &in) {
    r = bts_trace_record{};
    r.frame = frame_;
    r.delta_ms = in.delta_ms;
    r.keys = in.keys;
    r.game_time_ms = game_time_;
    r.sr_ms = sr();
    uint16_t flags = 0;
    double now = 0, last_psi = 0;
    if (clock(now, last_psi)) {
        r.ivp_time = now;
        const int64_t psi = std::llround(last_psi * 66.0);
        r.psis_this_frame = static_cast<uint16_t>(std::max<int64_t>(0, psi - psi_before_));
        r.psi_count = clock_reset_ ? static_cast<uint32_t>(psi) : 0;
        psi_before_ = psi;
    }
    r.points = cell(energy_id_, "Energy", 0, 0);
    if (records_) {
        r.sector = cell(ingame_id_, "IngameParameter", 0, 1);
        r.lives = cell(energy_id_, "Energy", 0, 1);
        r.life_bonus = cell(energy_id_, "Energy", 0, 5);
        r.followers = followers();
    }
    if (r.points > points_before_) extra_gain_ += r.points - points_before_;   // a rise: pickup points
    points_before_ = r.points;
    r.ball_name = kNoName;
    ball_name_.clear();
    if (CK3dEntity *ball = current_ball()) {
        flags |= BTS_TF_BALL;
        ball_name_ = ball->GetName() ? ball->GetName() : "-";
        r.ball_type = ball_type_of(ball->GetName());
        r.ball_name = name_index(ball);
        put_matrix(r.ball_matrix, ball->GetWorldMatrix());
        if (records_ && read_ivp(ball, r)) {
            flags |= BTS_TF_IVP;
            if (r.contact_total == 0) flags |= BTS_TF_AIRBORNE;
            if (r.psi_dt > 0) flags |= BTS_TF_FORCES;
        }
    }
    if (auto *cam = records_ ? CK3dEntity::Cast(cached(cam_id_, "InGameCam", CKCID_3DENTITY)) : nullptr) {
        flags |= BTS_TF_CAMERA;
        const VxMatrix &m = cam->GetWorldMatrix();
        for (int k = 0; k < 3; ++k) {
            r.camera_pos[k] = m[3][k];
            r.camera_dir[k] = m[2][k];
        }
        // The trace has always reported the normalized vector to the target.
        // Preserve that calculation even when the camera basis is up to date.
        CK3dEntity *target = CKIsChildClassOf(cam, CKCID_CAMERA) ? static_cast<CKCamera *>(cam)->GetTarget() : nullptr;
        if (target) {
            VxVector t;
            target->GetPosition(&t);
            const float d[3] = {t.x - m[3][0], t.y - m[3][1], t.z - m[3][2]};
            const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (length > 0)
                for (int k = 0; k < 3; ++k) r.camera_dir[k] = d[k] / length;
        }
        if (auto *ref = CK3dEntity::Cast(cached(cam_ref_id_, "Cam_OrientRef", CKCID_3DENTITY))) {
            const VxMatrix &o = ref->GetWorldMatrix();
            r.camera_yaw = static_cast<float>(std::atan2(static_cast<double>(o[2][0]), static_cast<double>(o[2][2])));
        }
    }
    if (ballnav_) flags |= BTS_TF_INGAME;
    if (paused_) flags |= BTS_TF_PAUSED;
    if (finish_index_ >= 0) flags |= BTS_TF_FINISHED;
    if (sr_running_) flags |= BTS_TF_SR_RUNNING;
    r.flags = flags;
    fnv(hash_, &r.frame, sizeof(r.frame));
    fnv(hash_, r.ball_matrix, sizeof(r.ball_matrix));
}

// The ball's IVP core and friction contacts (Ballrain's BALL, FRIC + FRCP): partner, pressure, gap, and the contact
// normal and point (source: the caches surf_normal_ws, last_contact_point_ws on the contact point; 2002: the copies the
// observers made). False when the ball has no physics object.
bool Host::read_ivp(CK3dEntity *ball, bts_trace_record &r) {
    const VxVector centre = ball->GetWorldMatrix()[3];
#ifdef BTS_PHYS2002_HOST
    if (p2002_) {
        bts::phys2002::ball_core core;
        if (!bts::phys2002::read_ball(ctx_, ball, core)) return false;
        std::memcpy(r.ivp_pos, core.pos, sizeof(r.ivp_pos));
        std::memcpy(r.ivp_quat, core.quat, sizeof(r.ivp_quat));
        std::memcpy(r.velocity, core.speed, sizeof(r.velocity));
        std::memcpy(r.angular_velocity, core.rot_speed, sizeof(r.angular_velocity));
        bts::phys2002::contact c[BTS_TRACE_CONTACTS];
        const unsigned total = bts::phys2002::read_contacts(core.real, c, BTS_TRACE_CONTACTS);
        r.contact_total = static_cast<uint8_t>(total);
        r.contact_count = static_cast<uint8_t>(std::min<unsigned>(total, BTS_TRACE_CONTACTS));
        for (int i = 0; i < r.contact_count; ++i) {
            const float point[3] = {static_cast<float>(c[i].point[0]), static_cast<float>(c[i].point[1]),
                                    static_cast<float>(c[i].point[2])};
            store_contact(r.contacts[i], centre, live_entity(c[i].partner), c[i].normal, point, c[i].pressure,
                          c[i].gap);
        }
        return true;
    }
#endif
    // The table itself: GetPhysicsObject counts its calls, and the host only reads.
    IVP_Real_Object *real = nullptr;
    if (phys_) {
        auto it = phys_->m_PhysicsObjects.Find(ball->GetID());
        if (it != phys_->m_PhysicsObjects.End()) real = (*it).m_RealObject;
    }
    IVP_Core *core = real ? real->get_core() : nullptr;
    if (!core) return false;
    for (int k = 0; k < 3; ++k) {
        r.ivp_pos[k] = core->pos_world_f_core_last_psi.k[k];
        r.velocity[k] = static_cast<float>(core->speed.k[k]);
        r.angular_velocity[k] = static_cast<float>(core->rot_speed.k[k]);
    }
    const IVP_U_Quat &q = core->q_world_f_core_last_psi;
    r.ivp_quat[0] = q.x;
    r.ivp_quat[1] = q.y;
    r.ivp_quat[2] = q.z;
    r.ivp_quat[3] = q.w;
    uint32_t total = 0;
    IVP_Synapse_Friction *head = real->get_first_friction_synapse();
    for (IVP_Synapse_Friction *s = head; s && total < 255;) {
        IVP_Contact_Point *cp = s->get_contact_point();
        if (total < BTS_TRACE_CONTACTS) {
            IVP_Synapse_Friction *s0 = &IVP_PhysicsRT_Snapshot::cp_synapse(*cp, 0), *s1 = &IVP_PhysicsRT_Snapshot::cp_synapse(*cp, 1);
            IVP_Synapse_Friction *other = s == s0 ? s1 : s == s1 ? s0 : nullptr;
            auto *partner = other ? static_cast<CK3dEntity *>(other->get_object()->client_data) : nullptr;
            const IVP_U_Float_Point &n = IVP_PhysicsRT_Snapshot::cp_normal_ws(*cp);
            const IVP_U_Float_Point &p = IVP_PhysicsRT_Snapshot::cp_contact_ws(*cp);
            float normal[3], point[3];
            for (int k = 0; k < 3; ++k) {
                normal[k] = static_cast<float>(n.k[k]);
                point[k] = static_cast<float>(p.k[k]);
            }
            store_contact(r.contacts[total], centre, partner, normal, point, IVP_PhysicsRT_Snapshot::cp_pressure(*cp),
                          IVP_PhysicsRT_Snapshot::cp_gap(*cp));
            if (other) read_piece(other, r.pieces[total]);
            r.contact_count = static_cast<uint8_t>(total + 1);
        }
        ++total;
        IVP_Synapse_Friction *next = s->get_next();
        if (next == s || next == head) break;
        s = next;
    }
    r.contact_total = static_cast<uint8_t>(std::min<uint32_t>(total, 255));
    read_forces(ball, core, r);
    return true;
}

// The object's core-to-object rotation is protected in IVP_Real_Object_Fast_Static: a member pointer taken through a
// class that may name it reads it without an engine patch.
struct CoreFObjectPeek : IVP_Real_Object_Fast_Static {
    static IVP_U_Quat *IVP_Real_Object_Fast_Static::*member() { return &CoreFObjectPeek::q_core_f_object; }
};
IVP_U_Quat *IVP_Real_Object_Fast_Static::*core_f_object_rotation() { return CoreFObjectPeek::member(); }

// The collision piece a contact's partner synapse is on (bts_trace_piece, record version 3): the IVP compact ledge of
// its edge, its points renumbered in the order the ledge's triangles first name them, so the piece and its id are
// the same in every process; the touched feature by the synapse's status; the partner object's world matrix at the
// PSI (its core's m_world_f_core_last_psi times core_f_object, worked out here in double from the quaternion and the
// shift: no IVP code runs). A new piece is sent once (BTS_MSG_PIECE). Reads only. A ball partner (its dummy edge) has
// none.
void Host::read_piece(IVP_Synapse_Friction *partner, bts_trace_piece &out) {
    const IVP_Compact_Edge *edge = partner->edge;
    IVP_Real_Object *obj = partner->get_object();
    const int status = partner->get_status();
    if (!edge || !obj || !obj->get_core() || status == IVP_ST_BALL || status > IVP_ST_TRIANGLE) return;
    const IVP_Compact_Ledge *ledge = edge->get_compact_ledge();
    if (!ledge) return;
    const IVP_Compact_Poly_Point *points = ledge->get_point_array();
    std::unordered_map<int, uint16_t> index;   // ledge point index -> piece point
    std::vector<float> pts;
    std::vector<uint16_t> tris;
    auto number = [&](int p) {
        auto [it, fresh] = index.emplace(p, static_cast<uint16_t>(index.size()));
        if (fresh)
            for (int k = 0; k < 3; ++k) pts.push_back(points[p].k[k]);
        return it->second;
    };
    const IVP_Compact_Triangle *tri = ledge->get_first_triangle();
    const int n = ledge->get_n_triangles();
    if (n <= 0 || n > 4096) return;
    for (int t = 0; t < n; ++t, tri = tri->get_next_tri())
        for (int e = 0; e < 3; ++e) tris.push_back(number(tri->get_edge(e)->get_start_point_index()));
    // the message's bytes after the id, and the id over them
    std::vector<uint8_t> msg(sizeof(bts_msg_piece) + pts.size() * 4 + tris.size() * 2);
    bts_msg_piece h{0, static_cast<uint32_t>(pts.size() / 3), static_cast<uint32_t>(tris.size() / 3)};
    std::memcpy(msg.data() + sizeof h, pts.data(), pts.size() * 4);
    std::memcpy(msg.data() + sizeof h + pts.size() * 4, tris.data(), tris.size() * 2);
    std::memcpy(msg.data(), &h, sizeof h);
    uint64_t id = 1469598103934665603ull;
    for (size_t i = offsetof(bts_msg_piece, point_count); i < msg.size(); ++i) id = (id ^ msg[i]) * 1099511628211ull;
    if (id == 0) id = 1;
    std::memcpy(msg.data(), &id, sizeof id);
    out.id = id;
    // the feature
    const int start = edge->get_start_point_index();
    if (status == IVP_ST_TRIANGLE) {
        const IVP_Compact_Triangle *ft = edge->get_triangle();
        out.feature = BTS_PIECE_TRIANGLE;
        for (int e = 0; e < 3; ++e) out.index[e] = index[ft->get_edge(e)->get_start_point_index()];
    } else if (status == IVP_ST_EDGE) {
        out.feature = BTS_PIECE_EDGE;
        out.index[0] = index[start];
        out.index[1] = index[edge->get_next()->get_start_point_index()];
    } else {
        out.feature = BTS_PIECE_POINT;
        out.index[0] = index[start];
    }
    // world_f_object = world_f_core x core_f_object
    const IVP_U_Matrix &wc = obj->get_core()->m_world_f_core_last_psi;
    double rco[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    if (const IVP_U_Quat *q = obj->*core_f_object_rotation()) {
        const double x = q->x, y = q->y, z = q->z, w = q->w;
        const double r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (w * y + x * z)},
                                {2 * (w * z + x * y), 1 - 2 * (z * z + x * x), 2 * (y * z - w * x)},
                                {2 * (x * z - w * y), 2 * (w * x + y * z), 1 - 2 * (y * y + x * x)}};
        std::memcpy(rco, r, sizeof r);
    }
    const IVP_U_Float_Point *shift = obj->get_shift_core_f_object();
    double rw[3][3], tw[3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            rw[i][j] = 0;
            for (int k = 0; k < 3; ++k) rw[i][j] += wc.get_elem(i, k) * rco[k][j];
        }
        tw[i] = wc.get_position()->k[i];
        for (int k = 0; k < 3; ++k) tw[i] += wc.get_elem(i, k) * shift->k[k];
    }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) out.matrix[r * 3 + c] = static_cast<float>(rw[c][r]);
    for (int c = 0; c < 3; ++c) out.matrix[9 + c] = static_cast<float>(tw[c]);
    if (piece_sink_ && pieces_sent_.insert(id).second) piece_sink_(msg);
}

// The SetPhysicsForce blocks of the scene: which blocks there are does not change while a level is played (a block
// makes and deletes its controller, not itself).
void Host::force_census() {
    force_census_due_ = false;
    force_blocks_.clear();
    const int count = ctx_->GetObjectsCountByClassID(CKCID_BEHAVIOR);
    CK_ID *ids = ctx_->GetObjectsListByClassID(CKCID_BEHAVIOR);
    for (int i = 0; i < count; ++i) {
        auto *b = CKBehavior::Cast(ctx_->GetObject(ids[i]));
        if (!b || !bmmo::game::script_replay::is_force_block(b)) continue;
        CKBehavior *root = b;
        while (root->GetParent()) root = root->GetParent();
        const bool keys = root->GetName() && !std::strcmp(root->GetName(), "Gameplay_Ingame");
        force_blocks_.emplace_back(b->GetID(), keys);
    }
}

// The terms of the ball's last PSI (bts_trace_record, record version 2): the controllers' forces on the ball split
// into the keys' and the others', the core's inverse mass, the damping factor global_damp_core applies (the slow
// add-on and the exponential above 0.25 included, in double: the engine's x87 rounding is not repeated), gravity and
// the PSI length. Reads only. False (the block left zero) without the source physics.
bool Host::read_forces(CK3dEntity *ball, IVP_Core *core, bts_trace_record &r) {
    if (!phys_ || !core) return false;
    IVP_Environment *env = core->get_environment();
    if (!env) return false;
    if (force_census_due_) force_census();
    for (const auto &[id, keys] : force_blocks_) {
        auto *b = CKBehavior::Cast(ctx_->GetObject(id));
        if (!b || !bmmo::game::script_replay::is_force_block(b) || b->GetTarget() != ball) continue;
        bmmo_physics_force_block f{};
        std::string error;
        if (!bmmo::physics::force_block_get(phys_, static_cast<uint32_t>(id), f, error) || !f.exists) continue;
        float *sum = keys ? r.push_keys : r.push_other;
        for (int k = 0; k < 3; ++k) sum[k] += static_cast<float>(f.force[k]);
    }
    const double dt = env->get_delta_PSI_time();
    const double factor = core->speed_damp_factor + (core->movement_state >= IVP_MT_SLOW ? 0.1 : 0.0);
    const double t = dt * factor;
    r.damp_scale = static_cast<float>(t < 0.25 ? 1.0 - t : std::exp(-t));
    r.inv_mass = core->get_inv_mass();
    const IVP_U_Point *g = env->get_gravity();
    for (int k = 0; k < 3; ++k) r.gravity[k] = static_cast<float>(g->k[k]);
    r.psi_dt = static_cast<float>(dt);
    return true;
}

// One stored contact, its normal turned to point from the ball to the partner.
void Host::store_contact(bts_trace_contact &c, const VxVector &centre, CK3dEntity *partner, const float normal[3],
                         const float point[3], float pressure, float gap) {
    c.other = name_index(partner);
    c.kind = contact_kind(partner);
    float dot = 0;
    for (int k = 0; k < 3; ++k) {
        c.normal[k] = normal[k];
        c.point[k] = point[k];
        dot += c.normal[k] * (c.point[k] - (&centre.x)[k]);
    }
    if (dot < 0)
        for (float &v : c.normal) v = -v;
    c.pressure = pressure;
    c.gap = gap;
}

// ------------------------------------------------------------------------------------------------- snapshots

bool Host::snapshot_point(std::string &error) {
#ifndef BTS_NO_SNAPSHOTS
    // No state after LevelFinish or a game over (the SR tail is not a frame), none before the level blob, the level
    // start and the camera navigation switched on after it: the level's start-up scripts still change the world for a
    // few frames after the level start (level 1: the TrafoType attributes of the three balls three frames after it, the
    // sky until ten frames after it), and the camera comes on after them.
    const bool ready = !level_.empty() && level_started_ && camera_on_;
#if BMMO_CK_SNAPSHOTS
    if (saves_) {
        if (saves_->lost()) {
            error = "a snapshot restore failed (" + saves_->lost_reason() + "); this engine can no longer be used";
            return false;
        }
        if (finished() || game_over_) return true;
        error.clear();
        if (frame_ == ss_extra_frame_ && !saves_->capture_now(frame_, error)) return false;
        if (saves_->maybe_capture(frame_, game_time_, ready, error) && saved_sink_) saved_sink_();
        if (error.empty() || saves_->lost() || args_.batch) return error.empty();
        // The run is worth more than its snapshots: it goes on without them.
        say("%s; no more are taken", error.c_str());
        saves_->configure({}, game_time_);
        return true;
    }
#endif
    if (!ss_) return true;
    if (ss_->lost()) {   // a restore failed: nothing may play on from a world that was not fully restored
        error = "a snapshot restore failed (" + ss_->lost_reason() + "); this engine can no longer be used";
        return false;
    }
    if (finished() || game_over_) return true;
    error.clear();
    if (frame_ == ss_extra_frame_ && !ss_->capture_now(frame_, error)) return false;
    if (ss_cold_ && !ss_cold_taken_ && ready) {
        ss_cold_taken_ = true;
        if (!ss_->capture_now(frame_, error)) return false;
    }
    if (!ss_->keeping()) return true;   // IPC before a configuration asked for states
    if (ss_->maybe_capture(frame_, game_time_, ready, error)) {
        if (saved_sink_) saved_sink_();
        return true;
    }
    return error.empty();
#else
    (void)error;
    return true;
#endif
}

bool Host::configure_snapshots(double interval_ms, bool verify, const std::string &store, const std::string &tag) {
#ifndef BTS_NO_SNAPSHOTS
    if (!ss_) return false;
    ss_->set_store(store, tag);
    ss_->configure(interval_ms, 0, verify, game_time_);
    return true;
#else
    (void)interval_ms, (void)verify, (void)store, (void)tag;
    return false;
#endif
}

namespace {
struct host_writer {
    std::vector<uint8_t> &b;
    template <class T> void put(const T &v) {
        const auto *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + sizeof(T));
    }
};
struct host_reader {
    const std::vector<uint8_t> &b;
    size_t at = 0;
    bool bad = false;
    template <class T> T get() {
        T v{};
        if (at + sizeof(T) > b.size()) bad = true;
        else std::memcpy(&v, b.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
};
}  // namespace

// Every member a frame changes, the events so far (a few kilobytes: a restore forward needs the ones it did not
// play), and the level blob by its length and hash (it is made once, before the first state).
// The published level blob is immutable until export_level replaces it.
uint64_t Host::level_digest() const {
    if (!level_digest_) {
        uint64_t hash = 1469598103934665603ull;
        fnv(hash, level_.data(), level_.size());
        level_digest_ = hash;
    }
    return *level_digest_;
}

void Host::save_host(std::vector<uint8_t> &out) const {
    out.clear();
    host_writer w{out};
    w.put(frame_), w.put(event_frame_), w.put(last_delta_), w.put(game_time_), w.put(sr_);
    w.put(sr_running_), w.put(sr_started_), w.put(paused_), w.put(ballnav_), w.put(dead_), w.put(game_over_);
    w.put(finish_index_), w.put(clock_reset_), w.put(psi_before_), w.put(points_before_), w.put(extra_gain_);
    w.put(hash_), w.put(level_started_), w.put(level_new_), w.put(active_ball_id_);
    w.put(static_cast<uint32_t>(ball_name_.size()));
    out.insert(out.end(), ball_name_.begin(), ball_name_.end());
    w.put(static_cast<uint32_t>(pending_.size()));
    for (msg_code c : pending_) w.put(c);
    w.put(static_cast<uint32_t>(waits_.size()));
    for (const wait_watch &x : waits_) w.put(x.active);
    w.put(static_cast<uint64_t>(events_.size()));
    out.insert(out.end(), events_.begin(), events_.end());
    const uint64_t level_hash = level_digest();
    w.put(static_cast<uint64_t>(level_.size())), w.put(level_hash);
    w.put(static_cast<uint32_t>(script_profile_.Runs.size()));
    for (const auto &[behavior, n] : script_profile_.Runs) {
        w.put(behavior.first), w.put(n), w.put(static_cast<uint32_t>(behavior.second.size()));
        out.insert(out.end(), behavior.second.begin(), behavior.second.end());
    }
}

// With `apply` the members become the state's. Without it nothing changes, and the answer is whether they could.
bool Host::read_host(const std::vector<uint8_t> &in, bool apply, std::string &error) {
    host_reader r{in};
    auto take = [&]<class T>(T &member) {
        const T v = r.get<T>();
        if (apply) member = v;
    };
    auto text = [&](uint64_t size) {   // the next bytes, or none when the part is too short
        if (size > in.size() - std::min(r.at, in.size())) r.bad = true, size = 0;
        const auto from = in.begin() + static_cast<std::ptrdiff_t>(std::min(r.at, in.size()));
        r.at += static_cast<size_t>(size);
        return std::pair(from, from + static_cast<std::ptrdiff_t>(size));
    };
    take(frame_), take(event_frame_), take(last_delta_), take(game_time_), take(sr_);
    take(sr_running_), take(sr_started_), take(paused_), take(ballnav_), take(dead_), take(game_over_);
    take(finish_index_), take(clock_reset_), take(psi_before_), take(points_before_), take(extra_gain_);
    take(hash_), take(level_started_), take(level_new_), take(active_ball_id_);
    const auto [name, name_end] = text(r.get<uint32_t>());
    if (apply) ball_name_.assign(name, name_end);
    std::vector<msg_code> pending;
    for (uint32_t left = r.get<uint32_t>(); left && !r.bad; --left) pending.push_back(r.get<msg_code>());
    if (apply) pending_ = std::move(pending);
    if (r.get<uint32_t>() != waits_.size()) r.bad = true;
    for (wait_watch &x : waits_) take(x.active);
    const auto [events, events_end] = text(r.get<uint64_t>());
    const uint64_t level_size = r.get<uint64_t>(), level_hash = r.get<uint64_t>();
    decltype(script_profile_.Runs) runs;
    for (uint32_t left = r.get<uint32_t>(); left && !r.bad; --left) {
        const CK_ID id = r.get<CK_ID>();
        const uint64_t n = r.get<uint64_t>();
        const auto [what, what_end] = text(r.get<uint32_t>());
        runs.emplace(std::pair(id, std::string(what, what_end)), n);
    }
    if (r.bad || r.at != in.size()) error = "the host's part does not read back";
    else if (level_size != level_.size() || level_hash != level_digest()) error = "it was taken in another level";
    if (!error.empty()) return false;
    if (!apply) return true;
    events_.assign(events, events_end);
    script_profile_.Runs = std::move(runs);
    force_census_due_ = true;
    score_balls_.clear();   // followers()'s cache: found again from the restored scene
    score_entities_ = -1;
    return true;
}

bool Host::load_host(const std::vector<uint8_t> &in, std::string &error) { return read_host(in, true, error); }

// ------------------------------------------------------------------------------------------------- level blob

// The level's file is loaded a few frames after frame 0 and Gameplay_Init fills PH over the next frames; the level
// start and end rows come last (level 1: PH grows at frames 11, 20 and 23). The blob is made at the end of the first
// frame whose PH holds both.
bool Host::level_complete() {
    CKDataArray *ph = engine_->data_array("PH");
    bool start = false, end = false;
    char type[64];
    for (int r = 0; ph && r < ph->GetRowCount() && ph->GetColumnCount() > 1; ++r) {
        type[0] = 0;
        ph->GetElementStringValue(r, 1, type, sizeof(type));
        start |= !std::strcmp(type, "PS_Levelstart");
        end |= !std::strcmp(type, "PE_Levelende");
    }
    return start && end;
}

struct level_writer {
    std::vector<std::string> names;
    std::unordered_map<std::string, uint32_t> index;
    std::vector<bts_level_object> objects;
    std::vector<uint8_t> meshes;
    uint32_t mesh_count = 0;

    uint32_t name(const char *n) {
        const std::string s = n ? n : "";
        auto it = index.find(s);
        if (it != index.end()) return it->second;
        names.push_back(s);
        return index[s] = static_cast<uint32_t>(names.size() - 1);
    }
};

// Object names are the game's 8-bit text (the German levels' umlauts are Latin-1); the blob's names are UTF-8.
std::string latin1_to_utf8(const std::string &s) {
    std::string out;
    for (unsigned char c : s) {
        if (c < 0x80) out += static_cast<char>(c);
        else {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

void bbox_of(CK3dEntity *e, const VxMatrix &m, float lo[3], float hi[3]) {
    CKMesh *mesh = e ? e->GetCurrentMesh() : nullptr;
    const int n = mesh ? mesh->GetVertexCount() : 0;
    for (int k = 0; k < 3; ++k) lo[k] = hi[k] = m[3][k];
    for (int v = 0; v < n; ++v) {
        VxVector p, w;
        mesh->GetVertexPosition(v, &p);
        Vx3DMultiplyMatrixVector(&w, m, &p);
        for (int k = 0; k < 3; ++k) {
            lo[k] = v ? std::min(lo[k], (&w.x)[k]) : (&w.x)[k];
            hi[k] = v ? std::max(hi[k], (&w.x)[k]) : (&w.x)[k];
        }
    }
}

void Host::export_level() {
    force_census();
    level_writer w;
    // Only PH, Checkpoints and ResetPoints know sectors: what comes from groups (floors, rails, death zones,
    // player balls) has sector 0.
    std::vector<CKGroup *> groups;
    const int ng = ctx_->GetObjectsCountByClassID(CKCID_GROUP);
    CK_ID *gids = ctx_->GetObjectsListByClassID(CKCID_GROUP);
    for (int i = 0; i < ng; ++i)
        if (auto *g = static_cast<CKGroup *>(ctx_->GetObject(gids[i]))) groups.push_back(g);
    auto add_object = [&](const char *name, uint32_t kind, int sector, const VxMatrix &m, CK3dEntity *shape) {
        bts_level_object o{};
        o.name = w.name(name);
        o.kind = kind;
        o.sector = sector;
        put_matrix(o.matrix, m);
        bbox_of(shape, m, o.bbox_min, o.bbox_max);
        w.objects.push_back(o);
    };
    auto add_entity = [&](CK3dEntity *e, uint32_t kind) {
        add_object(e->GetName(), kind, 0, e->GetWorldMatrix(), e);
    };
    // local_space: the vertices in the entity's own space (the player balls), else in world space
    auto add_mesh = [&](CK3dEntity *e, uint32_t mesh_class, bool local_space = false) {
        CKMesh *mesh = e->GetCurrentMesh();
        if (!mesh) return;
        bts_level_mesh h{};
        h.name = w.name(e->GetName());
        h.mesh_class = mesh_class;
        h.vertex_count = static_cast<uint32_t>(mesh->GetVertexCount());
        h.triangle_count = static_cast<uint32_t>(mesh->GetFaceCount());
        const size_t at = w.meshes.size();
        w.meshes.resize(at + sizeof(h) + h.vertex_count * 12 + h.triangle_count * 12);
        uint8_t *p = w.meshes.data() + at;
        std::memcpy(p, &h, sizeof(h));
        p += sizeof(h);
        const VxMatrix &m = e->GetWorldMatrix();
        for (uint32_t v = 0; v < h.vertex_count; ++v) {
            VxVector local, world;
            mesh->GetVertexPosition(static_cast<int>(v), &local);
            if (local_space) world = local;
            else Vx3DMultiplyMatrixVector(&world, m, &local);
            std::memcpy(p, &world.x, 12);
            p += 12;
        }
        for (uint32_t f = 0; f < h.triangle_count; ++f) {
            int a = 0, b = 0, c = 0;
            mesh->GetFaceVertexIndex(static_cast<int>(f), a, b, c);
            const uint32_t tri[3] = {static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c)};
            std::memcpy(p, tri, 12);
            p += 12;
        }
        ++w.mesh_count;
    };
    for (CKGroup *g : groups) {
        const char *gn = g->GetName();
        uint32_t object_kind = 0, mesh_class = 0;
        if (!gn) continue;
        if (!std::strcmp(gn, "DepthTestCubes")) object_kind = BTS_OBJ_DEATH_ZONE, mesh_class = BTS_MESH_DEATH_ZONE;
        else if (!std::strcmp(gn, "Phys_Floors")) mesh_class = BTS_MESH_FLOOR;
        else if (!std::strcmp(gn, "Phys_FloorRails")) mesh_class = BTS_MESH_RAIL;
        else if (!std::strcmp(gn, "Phys_FloorStopper")) mesh_class = BTS_MESH_STOPPER;
        for (int k = 0; k < g->GetObjectCount() && (object_kind || mesh_class); ++k) {
            auto *e = CK3dEntity::Cast(g->GetObject(k));
            if (!e) continue;
            if (object_kind) add_entity(e, object_kind);
            if (mesh_class) add_mesh(e, mesh_class);
        }
    }
    // The placed objects: one per PH row, with its sector and its placed matrix (the row's object is the template
    // every row of that type shares).
    if (CKDataArray *ph = engine_->data_array("PH")) {
        for (int r = 0; r < ph->GetRowCount(); ++r) {
            int sector = 0;
            char type[128] = {};
            VxMatrix m;
            cell_value(ph, r, 0, &sector, sizeof(sector));
            ph->GetElementStringValue(r, 1, type, sizeof(type));
            if (!cell_value(ph, r, 2, &m, sizeof(m))) Vx3DMatrixIdentity(m);
            auto *shape = CK3dEntity::Cast(object_cell(ctx_, ph, r, 3));
            uint32_t kind = BTS_OBJ_OTHER;
            if (!std::strcmp(type, "PS_Levelstart")) kind = BTS_OBJ_SPAWN;
            else if (!std::strcmp(type, "PE_Levelende")) kind = BTS_OBJ_AIRSHIP;
            else if (starts_with(type, "P_Extra_Point")) kind = BTS_OBJ_EXTRA_POINT;
            else if (starts_with(type, "P_Extra_Life")) kind = BTS_OBJ_EXTRA_LIFE;
            else if (starts_with(type, "P_Trafo_Wood")) kind = BTS_OBJ_TRAFO_WOOD;
            else if (starts_with(type, "P_Trafo_Stone")) kind = BTS_OBJ_TRAFO_STONE;
            else if (starts_with(type, "P_Trafo_Paper")) kind = BTS_OBJ_TRAFO_PAPER;
            else if (starts_with(type, "P_Ball_")) kind = BTS_OBJ_PROP_BALL;
            else if (starts_with(type, "P_Modul_18")) kind = BTS_OBJ_FAN;
            else if (starts_with(type, "P_Modul_")) kind = BTS_OBJ_MODULE;
            add_object(shape && shape->GetName() ? shape->GetName() : type, kind, sector, m, shape);
        }
    }
    // Checkpoint row r starts sector r + 2; reset point row r is sector r + 1's.
    if (CKDataArray *cp = engine_->data_array("Checkpoints"))
        for (int r = 0; r < cp->GetRowCount(); ++r) {
            VxMatrix m;
            if (!cell_value(cp, r, 0, &m, sizeof(m))) Vx3DMatrixIdentity(m);
            CKObject *o = object_cell(ctx_, cp, r, 1);
            add_object(o && o->GetName() ? o->GetName() : "Checkpoint", BTS_OBJ_CHECKPOINT, r + 2, m,
                       CK3dEntity::Cast(o));
        }
    if (CKDataArray *rp = engine_->data_array("ResetPoints"))
        for (int r = 0; r < rp->GetRowCount(); ++r) {
            VxMatrix m;
            if (!cell_value(rp, r, 0, &m, sizeof(m))) Vx3DMatrixIdentity(m);
            char name[32];
            std::snprintf(name, sizeof(name), "ResetPoint_%02d", r + 1);
            add_object(name, BTS_OBJ_RESET_POINT, r + 1, m, nullptr);
        }
    for (const char *ball : {"Ball_Wood", "Ball_Stone", "Ball_Paper"})
        if (auto *e = CK3dEntity::Cast(ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(ball), CKCID_3DENTITY, nullptr)))
            add_entity(e, BTS_OBJ_PLAYER_BALL);
    // Every other 3D entity's name, so contacts and the ball can name what they touch.
    const XObjectPointerArray &all = ctx_->GetObjectListByType(CKCID_3DENTITY, TRUE);
    for (int k = 0; k < all.Size(); ++k)
        if (all[k] && all[k]->GetName()) w.name(all[k]->GetName());
    // The finish platform is walkable but in no physics group (analysis of the airborne heights: the ball rolls on
    // PE_Balloon_Platform and the PE_Balloon_Platte* plates). Added after the names, so no name index moves.
    for (int k = 0; k < all.Size(); ++k) {
        auto *e = CK3dEntity::Cast(all[k]);
        const char *n = e ? e->GetName() : nullptr;
        if (n && (!std::strcmp(n, "PE_Balloon_Platform") || starts_with(n, "PE_Balloon_Platte"))) add_mesh(e, BTS_MESH_FLOOR);
    }
    // The player balls' meshes in their own space, last, so no earlier index moves: the wireframe of the ball's turn.
    // The paper ball's collision shape is the convex hull of the mesh named <ball>_Mesh (its Physicalize's Convex);
    // the log says whether that is the mesh drawn.
    for (const char *ball : {"Ball_Wood", "Ball_Stone", "Ball_Paper"})
        if (auto *e = CK3dEntity::Cast(ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(ball), CKCID_3DENTITY, nullptr))) {
            add_mesh(e, BTS_MESH_BALL, true);
            const std::string hull = std::string(ball) + "_Mesh";
            CKMesh *current = e->GetCurrentMesh();
            say("ball %s: mesh '%s' (%d vertices); %s %s", ball, current && current->GetName() ? current->GetName() : "-",
                current ? current->GetVertexCount() : 0, hull.c_str(),
                current && current->GetName() && hull == current->GetName() ? "is that mesh" : "is another mesh");
        }

    bts_level_header h{};
    h.magic = BTS_LEVEL_MAGIC;
    h.version = 1;
    h.level = scheme_.level;
    h.name_count = static_cast<uint32_t>(w.names.size());
    std::vector<std::string> utf8;
    for (const std::string &n : w.names) {
        utf8.push_back(latin1_to_utf8(n));
        h.names_bytes += 4 + static_cast<uint32_t>(utf8.back().size());
    }
    h.object_count = static_cast<uint32_t>(w.objects.size());
    h.mesh_count = w.mesh_count;
    level_digest_.reset();
    level_.clear();
    auto put = [&](const void *p, size_t n) {
        level_.insert(level_.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
    };
    put(&h, sizeof(h));
    for (const std::string &n : utf8) {
        const uint32_t len = static_cast<uint32_t>(n.size());
        put(&len, 4);
        put(n.data(), n.size());
    }
    put(w.objects.data(), w.objects.size() * sizeof(bts_level_object));
    put(w.meshes.data(), w.meshes.size());
    name_index_ = std::move(w.index);
    say("level %d blob at frame %lld: %u names, %u objects, %u meshes, %zu bytes", scheme_.level,
        static_cast<long long>(frame_), h.name_count, h.object_count, h.mesh_count, level_.size());
}

// ------------------------------------------------------------------------------------------------- runs

struct run_result {
    int32_t end_reason = BTS_END_INPUT;
    std::string error;
    int tail_frames = 0;
    double sr_at_finish = -1;
};

// Plays input frames until the input, end_frame, a stop condition or cancel() ends the run. next(f, frame) gives
// frame f (1), no frame yet / the end of the input (0), or cancelled (-1). publish(record) stores a record.
run_result run(Host &host, uint32_t flags, int64_t end_frame, uint32_t sr_tail,
               const std::function<int(int64_t, bts_input_frame &)> &next,
               const std::function<bool(const bts_trace_record &)> &publish) {
    run_result out;
    bts_trace_record rec;
    for (;;) {
        if (!host.snapshot_point(out.error)) {   // between frame f - 1's publication and the read of frame f
            out.end_reason = BTS_END_ERROR;
            return out;
        }
        if (end_frame >= 0 && host.frames() >= end_frame) {
            out.end_reason = BTS_END_END_FRAME;
            return out;
        }
        bts_input_frame in{};
        const int got = next(host.frames(), in);
        if (got <= 0) {
            out.end_reason = got < 0 ? BTS_END_CANCELLED : BTS_END_INPUT;
            return out;
        }
        const bool was_finished = host.finished();
        if (!host.play(in, rec, out.error)) {
            out.end_reason = BTS_END_ERROR;
            return out;
        }
        if (!publish(rec)) {
            out.end_reason = BTS_END_ERROR;
            out.error = "the trace or event area is full";
            return out;
        }
        if ((flags & BTS_RUN_STOP_AT_FINISH) && host.finished() && !was_finished) {
            out.sr_at_finish = host.sr();
            while (host.sr_running() && out.tail_frames < static_cast<int>(sr_tail)) {
                if (!host.tail_frame(out.error)) {
                    out.end_reason = BTS_END_ERROR;
                    return out;
                }
                ++out.tail_frames;
            }
            out.end_reason = BTS_END_FINISH;
            return out;
        }
        if ((flags & BTS_RUN_STOP_AT_GAMEOVER) && host.game_over()) {
            out.end_reason = BTS_END_GAMEOVER;
            return out;
        }
    }
}

void fill_done(bts_msg_done &d, const Host &host, uint32_t run_id, const run_result &r) {
    d = bts_msg_done{};
    d.run_id = run_id;
    d.end_reason = r.end_reason;
    d.frames_played = host.frames();
    d.finish_frame = host.finish_frame();
    d.sr_ms = host.sr();
    d.trace_hash = host.hash();
    std::snprintf(d.error, sizeof(d.error), "%s", r.error.c_str());
}

frame_scheme scheme_from(const studio_host_args &a) {
    return frame_scheme{a.level,       a.boot_ticks, a.offset,      a.reset_frame,  a.movement_check,
                        a.seed,        a.legacy,     a.reset_precision, a.orig_random, a.screen_modes,
                        a.extra_x87,   a.default_mat, a.view_update == "on"};
}

bool write_file(const std::filesystem::path &path, const void *data, size_t n) {
    FILE *f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = (n == 0 || std::fwrite(data, 1, n, f) == n) & (std::fclose(f) == 0);
    return ok;
}

// trace.bin: this header, then `count` bts_trace_record (docs/engine.md).
struct trace_file_header {
    char magic[8];             // "BTSTRACE"
    uint32_t version;          // 1
    uint32_t record_version;   // BTS_TRACE_RECORD_VERSION
    uint32_t record_size;      // sizeof(bts_trace_record)
    uint32_t reserved;
    uint64_t count;
};
static_assert(sizeof(trace_file_header) == 32, "trace.bin header");

#ifndef BTS_NO_SNAPSHOTS
// OUT/ss_states.json: the states the run took, their size by part and the capture times.
bool write_states_report(const std::filesystem::path &out, Host &host, const bts_ss::engine_states &ss,
                         const std::vector<double> &capture_ms, double run_seconds) {
    const bts_ss::capture_info &c = ss.last_capture();
    double sum = 0, top = 0;
    for (double ms : capture_ms) sum += ms, top = std::max(top, ms);
    std::string json = "{\n \"states\": " + std::to_string(ss.frames().size()) + ",\n \"frames\": [";
    const std::vector<int64_t> f = ss.frames();
    for (size_t i = 0; i < f.size(); ++i) json += (i ? "," : "") + std::to_string(f[i]);
    char line[512];
    std::snprintf(line, sizeof(line),
                  "],\n \"total_bytes\": %zu,\n \"capture_ms_mean\": %.3f,\n \"capture_ms_max\": %.3f,\n"
                  " \"run_seconds\": %.3f,\n \"last_state\": {\"frame\": %lld, \"bytes\": %zu, \"host\": %zu,"
                  " \"blob\": %zu, \"physics\": %zu, \"ck\": %zu, \"scripts\": %zu, \"ck_parts\": {",
                  ss.total_bytes(), capture_ms.empty() ? 0.0 : sum / capture_ms.size(), top, run_seconds,
                  static_cast<long long>(c.frame), c.total, c.host, c.blob, c.physics, c.ck, c.scripts);
    json += line;
    for (int p = 0; p < bts_ss::CK_PART_COUNT; ++p)
        json += std::string(p ? ", " : "") + "\"" + bts_ss::ck_part_name(p) + "\": " + std::to_string(c.ck_parts[p]);
    json += "}},\n \"baseline_bytes\": " + std::to_string(ss.baseline_bytes());
    json += ",\n \"captures_put_off\": " + std::to_string(ss.captures_put_off());
    json += ",\n \"dropped_for_budget\": [";
    for (size_t i = 0; i < ss.dropped().size(); ++i) json += (i ? "," : "") + std::to_string(ss.dropped()[i]);
    json += "],\n \"budget_bytes\": " + std::to_string(ss.budget_bytes());
    // the store's history (engine_states::store_log), so that its rules can be replayed by a reader
    json += ",\n \"store_log\": [";
    for (size_t i = 0; i < ss.store_log().size(); ++i) {
        const auto &e = ss.store_log()[i];
        json += std::string(i ? "," : "") + "[\"" + e.kind + "\"," + std::to_string(e.frame) + "," +
                std::to_string(e.bytes) + "]";
    }
    json += "]";
    {
        auto quote = [](const std::string &s) {
            std::string w;
            for (char ch : s) w += (ch == '"' || ch == '\\') ? '\'' : ch;
            return "\"" + w.substr(0, 600) + "\"";
        };
        json += ",\n \"witness_changed_world\": " + std::to_string(ss.witness_changed()) +
                ",\n \"witness_change\": " + quote(ss.first_witness_change()) +
                ",\n \"witness_unstable\": " + std::to_string(ss.witness_unstable()) +
                ",\n \"witness_instability\": " + quote(ss.first_witness_unstable()) +
                ",\n \"witness_objects\": " + std::to_string(ss.witness_objects()) +
                ",\n \"witness_skipped\": " + std::to_string(ss.witness_skipped());
    }
    // the census at the end of the run: parameter types that own heap memory, blocks holding opaque locals
    bts_ss::ck_census census;
    BtsCkAccess::census(host.context(), census);
    json += ",\n \"heap_types\": [";
    for (size_t i = 0; i < census.heap_types.size(); ++i) {
        const auto &t = census.heap_types[i];
        json += std::string(i ? ", " : "") + "{\"type\": \"" + t.name + "\", \"parameters\": " +
                std::to_string(t.parameters) + ", \"functions\": \"" + (t.create ? "create " : "") +
                (t.destroy ? "delete " : "") + (t.save ? "save " : "") + (t.copy ? "copy" : "") + "\"}";
    }
    json += "],\n \"opaque_blocks\": [";
    for (size_t i = 0; i < census.opaque_blocks.size(); ++i)
        json += std::string(i ? ", " : "") + "{\"prototype\": \"" + census.opaque_blocks[i].first +
                "\", \"blocks\": " + std::to_string(census.opaque_blocks[i].second) + "}";
    json += "]\n}\n";
    log("snapshots: %zu states, %zu bytes, capture %.3f ms mean, %.3f ms max", f.size(), ss.total_bytes(),
        capture_ms.empty() ? 0.0 : sum / capture_ms.size(), top);
    return write_file(out / "ss_states.json", json.data(), json.size());
}

#if BMMO_CK_SNAPSHOTS
bool write_states_report(const std::filesystem::path &out, Host &, const studio_saves::engine_saves &ss,
                         const std::vector<double> &capture_ms, double run_seconds) {
    double sum = 0, top = 0;
    for (double ms : capture_ms) sum += ms, top = std::max(top, ms);
    const double mean = capture_ms.empty() ? 0.0 : sum / static_cast<double>(capture_ms.size());
    auto list = [](const std::vector<int64_t> &frames) {
        std::string text;
        for (int64_t f : frames) text += (text.empty() ? "" : ",") + std::to_string(f);
        return "[" + text + "]";
    };
    char line[512];
    std::snprintf(line, sizeof(line),
                  ",\n \"total_bytes\": %zu,\n \"capture_ms_mean\": %.3f,\n \"capture_ms_max\": %.3f,\n"
                  " \"run_seconds\": %.3f,\n \"captures_put_off\": %d,\n \"budget_bytes\": %zu,\n",
                  ss.total_bytes(), mean, top, run_seconds, ss.captures_put_off(), ss.budget_bytes());
    std::string json = "{\n \"states\": " + std::to_string(ss.frames().size()) + ",\n \"frames\": " +
                       list(ss.frames()) + line + " \"last_state\": {\"frame\": " +
                       std::to_string(ss.last_capture().frame) + ", \"bytes\": " + std::to_string(ss.last_capture().total) +
                       "},\n \"dropped_for_budget\": " + list(ss.dropped()) + ",\n \"store_log\": [";
    const char *sep = "";
    for (const auto &e : ss.store_log()) {
        json += sep + std::string("[\"") + e.kind + "\"," + std::to_string(e.frame) + "," + std::to_string(e.bytes) + "]";
        sep = ",";
    }
    auto quote = [](const std::string &s) {
        std::string w;
        for (char ch : s) w += (ch == '"' || ch == '\\') ? '\'' : ch;
        return "\"" + w.substr(0, 600) + "\"";
    };
    const auto &w = ss.witness_report();
    json += "],\n \"witness_changed_world\": " + std::to_string(w.changed_world) + ",\n \"witness_change\": " + quote(w.change) +
            ",\n \"witness_unstable\": " + std::to_string(w.unstable) + ",\n \"witness_instability\": " + quote(w.instability) +
            ",\n \"witness_objects\": " + std::to_string(w.objects) + ",\n \"witness_skipped\": " + std::to_string(w.skipped);
    json += "\n}\n";
    log("snapshots: %zu states, %zu bytes, capture %.3f ms mean, %.3f ms max", ss.frames().size(), ss.total_bytes(), mean, top);
    return write_file(out / "ss_states.json", json.data(), json.size());
}
#endif

// --ss-states: indices "a,b,c-d" into the list of states. An index past the last state, or an item that is not a
// number or range, refuses the list (a gate must not quietly run fewer restores than it was asked for).
bool parse_indices(const std::string &list, size_t count, std::vector<size_t> &out, std::string &error) {
    out.clear();
    if (list.empty()) {
        for (size_t i = 0; i < count; ++i) out.push_back(i);
        return true;
    }
    size_t at = 0;
    while (at <= list.size()) {
        size_t comma = list.find(',', at);
        if (comma == std::string::npos) comma = list.size();
        const std::string item = list.substr(at, comma - at);
        const size_t dash = item.find('-');
        char *end = nullptr;
        const size_t lo = std::strtoull(item.c_str(), &end, 10);
        size_t hi = lo;
        bool ok = !item.empty() && end != item.c_str() && (dash == std::string::npos ? *end == 0 : end == item.c_str() + dash);
        if (ok && dash != std::string::npos) {
            hi = std::strtoull(item.c_str() + dash + 1, &end, 10);
            ok = end != item.c_str() + dash + 1 && *end == 0 && hi >= lo;
        }
        if (!ok) {
            error = "--ss-states: '" + item + "' is not an index or a range a-b";
            return false;
        }
        if (hi >= count) {
            error = "--ss-states: index " + std::to_string(hi) + " is past the last state (" + std::to_string(count) +
                    " states)";
            return false;
        }
        for (size_t i = lo; i <= hi; ++i) out.push_back(i);
        at = comma + 1;
    }
    return true;
}

// --ss-pictures: the pictures the straight run drew (the render build's --view-frames list), kept as RGB, and the
// comparison of a continuation's pictures with them. A continuation from state s draws every listed frame from s on,
// so it must give exactly the straight run's pictures of the frames >= s. The first differing pictures of a restore are
// saved as PNG (restored, straight, and a mask: differing pixels red over the straight picture darkened).
struct picture_check {
    struct picture {
        int width = 0, height = 0;
        std::vector<unsigned char> rgb;
        double ms = 0;   // drawing and read-back
    };
    std::map<int64_t, picture> straight;
    bool comparing = false;
    int64_t from = -1;
    std::filesystem::path dir;   // OUT/pictures
    int saved_files = 0;          // PNGs written by this process (bounded)
    bool keep_equal = false;      // save the next equal pictures too (a sample for a human)
    // this continuation
    int compared = 0, differing = 0, missing = 0, kept = 0;
    int64_t first_frame = -1, first_drawn = -1;
    long long first_pixels = 0;
    int first_level = 0, box[4] = {0, 0, 0, 0};
    double first_ms = -1;
    std::string files;

    int expected(int64_t s) const {
        int n = 0;
        for (const auto &[f, p] : straight) n += f >= s;
        return n;
    }
    void begin(int64_t s) {
        comparing = true;
        from = s;
        compared = differing = missing = kept = 0;
        first_frame = first_drawn = -1;
        first_pixels = 0;
        first_level = 0;
        first_ms = -1;
        files.clear();
    }
    bool save(const std::string &name, const picture &p, const std::vector<unsigned char> *mask_from = nullptr) {
        if (!g_studio_pictures.save_png || saved_files >= 400) return false;
        std::vector<unsigned char> rgba(static_cast<size_t>(p.width) * p.height * 4);
        for (size_t i = 0, n = static_cast<size_t>(p.width) * p.height; i < n; ++i) {
            const unsigned char *c = &p.rgb[3 * i];
            if (mask_from) {   // the mask: red where the two pictures differ, the straight picture at a third elsewhere
                const unsigned char *o = &(*mask_from)[3 * i];
                const bool diff = c[0] != o[0] || c[1] != o[1] || c[2] != o[2];
                rgba[4 * i] = diff ? 255 : static_cast<unsigned char>(o[0] / 3);
                rgba[4 * i + 1] = diff ? 0 : static_cast<unsigned char>(o[1] / 3);
                rgba[4 * i + 2] = diff ? 0 : static_cast<unsigned char>(o[2] / 3);
            } else {
                rgba[4 * i] = c[0], rgba[4 * i + 1] = c[1], rgba[4 * i + 2] = c[2];
            }
            rgba[4 * i + 3] = 255;
        }
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (!g_studio_pictures.save_png((dir / name).string(), p.width, p.height, rgba)) return false;
        ++saved_files;
        files += (files.empty() ? "" : " ") + name;
        return true;
    }
    void take(int64_t frame, int width, int height, const std::vector<unsigned char> &rgba, double ms) {
        picture p;
        p.width = width, p.height = height, p.ms = ms;
        p.rgb.resize(static_cast<size_t>(width) * height * 3);
        for (size_t i = 0, n = static_cast<size_t>(width) * height; i < n; ++i)
            p.rgb[3 * i] = rgba[4 * i], p.rgb[3 * i + 1] = rgba[4 * i + 1], p.rgb[3 * i + 2] = rgba[4 * i + 2];
        if (!comparing) {
            straight[frame] = std::move(p);
            return;
        }
        if (first_drawn < 0) first_drawn = frame, first_ms = ms;
        const std::string stem = "state_" + std::to_string(from) + "_frame_" + std::to_string(frame);
        auto it = straight.find(frame);
        if (it == straight.end() || frame < from) {   // the straight run drew no picture of this frame
            ++missing, ++differing;
            if (first_frame < 0) first_frame = frame;
            return;
        }
        ++compared;
        const picture &q = it->second;
        if (q.width == p.width && q.height == p.height && q.rgb == p.rgb) {
            if (keep_equal && kept < 3) {
                ++kept;
                save(stem + "_restored.png", p);
                save(stem + "_straight.png", q);
            }
            return;
        }
        ++differing;
        if (first_frame >= 0) return;
        first_frame = frame;
        if (q.width != p.width || q.height != p.height) {
            first_pixels = -1;
            return;
        }
        int x0 = p.width, y0 = p.height, x1 = -1, y1 = -1;
        for (int y = 0; y < p.height; ++y)
            for (int x = 0; x < p.width; ++x) {
                const size_t i = (static_cast<size_t>(y) * p.width + x) * 3;
                int level = 0;
                for (int c = 0; c < 3; ++c) level = std::max(level, std::abs(int(p.rgb[i + c]) - int(q.rgb[i + c])));
                if (!level) continue;
                ++first_pixels;
                first_level = std::max(first_level, level);
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            }
        box[0] = x0, box[1] = y0, box[2] = x1, box[3] = y1;
        save(stem + "_restored.png", p);
        save(stem + "_straight.png", q);
        save(stem + "_mask.png", p, &q.rgb);
    }
};
picture_check g_picture_check;

bool picture_sink(int64_t frame, int width, int height, const std::vector<unsigned char> &rgba, double ms) {
    g_picture_check.take(frame, width, height, rgba, ms);
    return true;
}

// What a restore of the Studio's own store counts besides, for OUT's reports.
template <class Restore> std::string restore_details(const Restore &) { return ""; }
template <> std::string restore_details(const bts_ss::restore_info &ri) {
    char text[512];
    std::snprintf(text, sizeof(text),
                  ", \"verify_ms\": %.3f, \"born\": %d, \"born_classes\": \"%s\", \"cells_made_again\": %d,"
                  " \"bodies_destroyed\": %d, \"bodies_revived\": %d, \"blocks_reset\": %d, \"springs_made\": %d,"
                  " \"calculators_parsed\": %d, \"surfaces_dropped\": %d, \"surfaces_made\": %d",
                  ri.verify_ms, ri.born, ri.born_classes.c_str(), ri.dead_cells, ri.bodies_destroyed, ri.bodies_revived,
                  ri.blocks_reset, ri.springs_made, ri.calculators_parsed, ri.surfaces_dropped, ri.surfaces_made);
    return text;
}

// The rule a continuation must meet: restored at state s and played to the end, the run equals the straight run in
// every record from s, every event and the end (DONE's fields, the SR tail). Each selected state once in a seeded
// shuffled order (each restore comes from the end of the previous run, so every one after the first is chained), then
// the first selected state twice in a row and a restore forward (an early state, then a later one at once).
// OUT/ss_gate.json holds one entry per restore.
template <class Store>
int snapshot_gate(const studio_host_args &a, const std::filesystem::path &out, Host &host, Store &ss,
                   const std::vector<bts_input_frame> &frames, const std::vector<bts_trace_record> &straight,
                   const bts_msg_done &straight_done, const run_result &straight_run, const CKScriptProfile &straight_profile) {
    const std::vector<uint8_t> straight_level = host.level_blob();
    const std::vector<uint8_t> straight_events = host.events();
    const std::vector<int64_t> states = ss.frames();
    std::vector<size_t> pick;
    std::string pick_error;
    if (!parse_indices(a.ss_states, states.size(), pick, pick_error)) {
        log("ss-gate: %s", pick_error.c_str());
        return 1;
    }
    std::mt19937 shuffle(a.ss_seed);
    for (size_t i = pick.size(); i > 1; --i) std::swap(pick[i - 1], pick[shuffle() % i]);
    struct step {
        int64_t frame;
        bool play;
        const char *kind;
    };
    std::vector<step> plan;
    if (a.ss_cold > 0) {
        for (size_t i = 1; i < states.size(); ++i) {
            plan.push_back({states[0], false, "cold_from"});
            plan.push_back({states[i], i % static_cast<size_t>(a.ss_cold) == 0, "cold"});
        }
    } else
    for (size_t i : pick) plan.push_back({states[i], true, "each"});
    if (!pick.empty() && a.ss_cold <= 0) {
        const size_t first = *std::min_element(pick.begin(), pick.end());
        const size_t last = *std::max_element(pick.begin(), pick.end());
        plan.push_back({states[first], true, "repeat"});
        plan.push_back({states[first], true, "repeat"});
        if (last > first) {
            plan.push_back({states[first], false, "forward_from"});
            plan.push_back({states[last], true, "forward"});
        }
    }
    ss.set_compare_existing(true);
    const uint32_t flags = BTS_RUN_STOP_AT_FINISH | (a.stop_at_gameover ? BTS_RUN_STOP_AT_GAMEOVER : 0u);
    std::string json = "{\n \"straight\": {\"frames\": " + std::to_string(straight.size()) +
                       ", \"trace_hash\": \"" + [&] {
                           char h[32];
                           std::snprintf(h, sizeof(h), "%016llx", static_cast<unsigned long long>(straight_done.trace_hash));
                           return std::string(h);
                       }() + "\", \"states\": " + std::to_string(states.size()) + "},\n \"restores\": [";
    // played and equal everywhere / restored and verified but not played (the first half of a forward restore) /
    // the continuation differs / it equals but a later state differs / both equal but the witness differs
    int passed = 0, restored = 0, differ = 0, state_differ = 0, witness_differ = 0, refused = 0, lost = 0, not_run = 0;
    int refused_forward = 0;   // a restore forward may be refused (an object of the later state not made yet)
    int picture_differ = 0;
    const bool pictures = a.ss_pictures;
    g_picture_check.dir = out / "pictures";
    bool sample_saved = false;   // the first played restore's first equal pictures are saved as a sample
    for (size_t k = 0; k < plan.size(); ++k) {
        const step &st = plan[k];
        char line[4096];
        if (ss.lost()) {
            ++not_run;
            std::snprintf(line, sizeof(line), "%s\n  {\"frame\": %lld, \"kind\": \"%s\", \"outcome\": \"not_run\"}",
                          k ? "," : "", static_cast<long long>(st.frame), st.kind);
            json += line;
            continue;
        }
        const int compared_before = ss.compared(), differing_before = ss.differing();
        const int witness_before = ss.witness_differing();
        ss.clear_first_difference();
        const auto ri = ss.restore(st.frame);
        std::string outcome = ri.ok ? (st.play ? "pass" : "restored") : ri.lost ? "lost" : "refused";
        int64_t first_frame = -1, compared = 0;
        int first_byte = -1;
        std::string end_diff;
        int pictures_expected = 0;
        if (ri.ok && st.play && pictures) {
            pictures_expected = g_picture_check.expected(ri.frame);
            g_picture_check.begin(ri.frame);
            g_picture_check.keep_equal = !sample_saved;
            sample_saved = true;
        }
        if (ri.ok && st.play) {
            int64_t first_bad = -1;
            const run_result rr = run(
                host, flags, -1, kDefaultSrTail,
                [&](int64_t f, bts_input_frame &in) {
                    if (f >= static_cast<int64_t>(frames.size())) return 0;
                    in = frames[static_cast<size_t>(f)];
                    return 1;
                },
                [&](const bts_trace_record &rec) {
                    ++compared;
                    if (first_bad < 0 && (rec.frame >= static_cast<int64_t>(straight.size()) ||
                                          std::memcmp(&rec, &straight[static_cast<size_t>(rec.frame)], sizeof(rec)))) {
                        first_bad = rec.frame;
                        if (rec.frame < static_cast<int64_t>(straight.size())) {
                            const auto *x = reinterpret_cast<const uint8_t *>(&rec);
                            const auto *y = reinterpret_cast<const uint8_t *>(&straight[static_cast<size_t>(rec.frame)]);
                            for (first_byte = 0; x[first_byte] == y[first_byte]; ++first_byte) {}
                        }
                    }
                    return true;
                });
            bts_msg_done d;
            fill_done(d, host, 0, rr);
            first_frame = first_bad;
            if (rr.end_reason != straight_run.end_reason) end_diff = "end reason";
            else if (d.frames_played != straight_done.frames_played) end_diff = "frames played";
            else if (d.finish_frame != straight_done.finish_frame) end_diff = "finish frame";
            else if (std::memcmp(&d.sr_ms, &straight_done.sr_ms, sizeof(d.sr_ms))) end_diff = "SR";
            else if (d.trace_hash != straight_done.trace_hash) end_diff = "trace hash";
            else if (rr.tail_frames != straight_run.tail_frames) end_diff = "SR tail frames";
            else if (std::memcmp(&rr.sr_at_finish, &straight_run.sr_at_finish, sizeof(double))) end_diff = "SR at finish";
            else if (host.events() != straight_events) end_diff = "events";
            else if (host.level_blob() != straight_level) end_diff = "level blob";
            else if (host.runs() != straight_profile.Runs) end_diff = "how often a behavior ran";
            if (!rr.error.empty() && end_diff.empty()) end_diff = "error: " + rr.error;
            if (first_bad >= 0 || !end_diff.empty()) outcome = "differs";
        }
        g_picture_check.comparing = false;
        const picture_check &pc = g_picture_check;
        const bool played = ri.ok && st.play && pictures;
        const int g2_compared = ss.compared() - compared_before, g2_differ = ss.differing() - differing_before;
        const int g2b_differ = ss.witness_differing() - witness_before + (ri.witness.empty() ? 0 : 1);
        if (g2_differ && (outcome == "pass" || outcome == "restored")) outcome = "state_differs";
        if (g2b_differ && (outcome == "pass" || outcome == "restored")) outcome = "witness_differs";
        if (played && pc.differing && outcome == "pass") outcome = "picture_differs";
        if (outcome == "pass") ++passed;
        else if (outcome == "picture_differs") ++picture_differ;
        else if (outcome == "restored") ++restored;
        else if (outcome == "differs") ++differ;
        else if (outcome == "state_differs") ++state_differ;
        else if (outcome == "witness_differs") ++witness_differ;
        else if (outcome == "refused") {
            ++refused;
            refused_forward += !std::strcmp(st.kind, "forward") || !std::strcmp(st.kind, "cold");
        } else ++lost;
        std::string reason, state_difference, witness_difference;
        for (char ch : g2_differ ? ss.first_difference() : std::string())
            state_difference += (ch == '"' || ch == '\\') ? '\'' : ch;
        for (char ch : !ri.witness.empty() ? "at the restore: " + ri.witness
                       : g2b_differ ? ss.first_witness_difference() : std::string())
            witness_difference += (ch == '"' || ch == '\\') ? '\'' : ch;
        for (char ch : ri.reason) reason += (ch == '"' || ch == '\\') ? '\'' : ch;
        std::snprintf(line, sizeof(line),
                      "%s\n  {\"frame\": %lld, \"kind\": \"%s\", \"outcome\": \"%s\", \"reason\": \"%s\","
                      " \"compared_frames\": %lld, \"first_differing_frame\": %lld, \"first_differing_byte\": %d,"
                      " \"end_difference\": \"%s\", \"states_compared\": %d, \"states_differing\": %d%s,"
                      " \"restore_ms\": %.3f, \"state_difference\": \"%.300s\", \"witness_states_differing\": %d,"
                      " \"witness_difference\": \"%.700s\"}",
                      k ? "," : "", static_cast<long long>(st.frame), st.kind, outcome.c_str(), reason.c_str(),
                      static_cast<long long>(compared), static_cast<long long>(first_frame), first_byte,
                      end_diff.c_str(), g2_compared, g2_differ, restore_details(ri).c_str(), ri.ms,
                      state_difference.c_str(), g2b_differ, witness_difference.c_str());
        json += line;
        if (played) {
            std::snprintf(line, sizeof(line),
                          ", \"pictures_expected\": %d, \"pictures_compared\": %d, \"pictures_differing\": %d,"
                          " \"pictures_missing\": %d, \"first_differing_picture\": %lld, \"picture_pixels_differing\":"
                          " %lld, \"picture_max_level\": %d, \"picture_box\": [%d, %d, %d, %d], \"first_picture\": %lld,"
                          " \"first_picture_ms\": %.3f, \"straight_first_picture_ms\": %.3f, \"picture_files\": \"%.600s\"",
                          pictures_expected, pc.compared, pc.differing, pc.missing, static_cast<long long>(pc.first_frame),
                          pc.first_pixels, pc.first_level, pc.box[0], pc.box[1], pc.box[2], pc.box[3],
                          static_cast<long long>(pc.first_drawn), pc.first_ms,
                          pc.straight.count(pc.first_drawn) ? pc.straight.at(pc.first_drawn).ms : -1.0, pc.files.c_str());
            json.insert(json.size() - 1, line);   // inside the entry's closing brace
        }
        log("ss-gate: restore %zu/%zu %s state %lld: %s%s%s (%lld frames, restore %.2f ms)", k + 1,
            plan.size(), st.kind, static_cast<long long>(ri.frame), outcome.c_str(), ri.reason.empty() ? "" : ": ",
            ri.reason.c_str(), static_cast<long long>(compared), ri.ms);
        if (first_frame >= 0 || !end_diff.empty())
            log("ss-gate:   first differing frame %lld byte %d, end: %s", static_cast<long long>(first_frame), first_byte,
                end_diff.empty() ? "equal" : end_diff.c_str());
        if (g2_differ) log("ss-gate:   %d of %d later states differ: %s", g2_differ, g2_compared,
                           ss.first_difference().c_str());
        if (g2b_differ) log("ss-gate:   witness differs (%d): %s", g2b_differ, witness_difference.c_str());
        if (played)
            log("ss-gate:   pictures: %d of %d compared, %d differ%s", pc.compared, pictures_expected, pc.differing,
                pc.differing ? (", the first at frame " + std::to_string(pc.first_frame) + " (" +
                                std::to_string(pc.first_pixels) + " pixels, up to " + std::to_string(pc.first_level) +
                                " levels)").c_str()
                             : "");
        if (ri.lost) log("ss-gate: the restore of state %lld failed and the engine is lost: %s; the remaining restores"
                         " are not run", static_cast<long long>(ri.frame), ri.reason.c_str());
    }
    char tail[512];
    std::snprintf(tail, sizeof(tail),
                  "\n ],\n \"summary\": {\"restores\": %zu, \"pass\": %d, \"restored\": %d, \"differs\": %d,"
                  " \"state_differs\": %d, \"witness_differs\": %d, \"picture_differs\": %d, \"refused\": %d,"
                  " \"lost\": %d, \"not_run\": %d, \"straight_pictures\": %zu}\n}\n",
                  plan.size(), passed, restored, differ, state_differ, witness_differ, picture_differ, refused, lost,
                  not_run, g_picture_check.straight.size());
    json += tail;
    log("ss-gate: %zu restores: %d played and equal, %d restored without playing, %d continuations differ, %d later"
        " states differ, %d witnesses differ, %d pictures differ, %d refused, %d lost, %d not run", plan.size(), passed,
        restored, differ, state_differ, witness_differ, picture_differ, refused, lost, not_run);
    if (ss.lost()) log("ss-gate: error: this engine is lost after a failed restore (%s)", ss.lost_reason().c_str());
    const bool ok = write_file(out / "ss_gate.json", json.data(), json.size());
    return ok && passed + restored + refused_forward == static_cast<int>(plan.size()) ? 0 : 1;
}

// --ss-edit: the edited record, the first frame it changes and, for the stale-state sequence, its frames.
struct edit_plan {
    std::vector<bts_input_frame> frames;
    int64_t from = -1;                  // the first changed frame k: frames [0, k) equal the record's
    bool stale = false;                 // --ss-edit-stale A,P,Q[,T]
    int64_t a = -1, p = -1, q = -1, t = -1;
};

// Reads --ss-edit RAW and checks it against the record. false with the reason: the run is refused before it starts.
bool make_edit_plan(const studio_host_args &a, const std::vector<bts_input_frame> &original, edit_plan &plan,
                    std::string &error) {
    if (FILE *f = std::fopen(a.ss_edit.c_str(), "rb")) {
        bts_input_frame in;
        while (std::fread(&in, sizeof(in), 1, f) == 1) plan.frames.push_back(in);
        std::fclose(f);
    }
    if (plan.frames.empty()) {
        error = "--ss-edit: " + a.ss_edit + " holds no frames";
        return false;
    }
    const auto same = [](const bts_input_frame &x, const bts_input_frame &y) {
        return std::memcmp(&x, &y, sizeof(x)) == 0;
    };
    const int64_t common = static_cast<int64_t>(std::min(original.size(), plan.frames.size()));
    int64_t first = 0;
    while (first < common && same(original[static_cast<size_t>(first)], plan.frames[static_cast<size_t>(first)])) ++first;
    plan.from = a.ss_edit_from >= 0 ? a.ss_edit_from : first;
    if (plan.from > first) {
        error = "--ss-edit-from " + std::to_string(plan.from) + ": the edited record already differs from the record at"
                " frame " + std::to_string(first);
        return false;
    }
    if (!a.ss_edit_stale.empty()) {
        const std::vector<std::string> items = split_list(a.ss_edit_stale);
        std::vector<int64_t> v;
        for (const std::string &item : items) {
            char *end = nullptr;
            const long long x = std::strtoll(item.c_str(), &end, 10);
            if (item.empty() || *end || x < 0) break;
            v.push_back(x);
        }
        if (v.size() != items.size() || (v.size() != 3 && v.size() != 4)) {
            error = "--ss-edit-stale: give A,P,Q or A,P,Q,T (frames)";
            return false;
        }
        plan.stale = true;
        plan.a = v[0], plan.p = v[1], plan.q = v[2], plan.t = v.size() == 4 ? v[3] : -1;
        if (!(plan.a <= plan.p && plan.p < plan.from && plan.from < plan.q)) {
            error = "--ss-edit-stale: the frames must keep A <= P < K < Q (K: the first changed frame, " +
                    std::to_string(plan.from) + ")";
            return false;
        }
    }
    return true;
}

// The edited continuation, after the run of the record kept its states. The store's caller rules for stale states
// are those a core follows: per engine the lowest first changed frame of every edit since its last restore
// (`stale_from`, none: -1), and every restore drops the states after min(the restore's own edit, stale_from) before
// choosing one (--ss-keep-stale, a test switch, drops none).
//   plain:  restore the newest state at or before k (an edit at k), play the edited record to its end;
//   stale:  restore the newest state at or before A (no edit), play the record to P, write the edit at k > P ahead of
//           the playhead, play the edited record to Q > k, restore the newest state at or before T (no new edit; T by
//           default the first state the store holds after Q, i.e. one taken on the record before the edit), play the
//           edited record to its end.
// On success records, host and `last` describe the edited run from frame 0. OUT/ss_edit.json lists every step.
template <class Store>
bool edited_continuation(const studio_host_args &a, Host &host, Store &ss, const std::vector<bts_input_frame> &original,
                         const edit_plan &plan, std::vector<bts_trace_record> &records, run_result &last,
                         std::string &json) {
    const std::vector<bts_trace_record> record_run = records;   // the record's own run, from frame 0
    const uint32_t flags = BTS_RUN_STOP_AT_FINISH | (a.stop_at_gameover ? BTS_RUN_STOP_AT_GAMEOVER : 0u);
    auto frames_json = [](const std::vector<int64_t> &f) {
        std::string out = "[";
        for (size_t i = 0; i < f.size(); ++i) out += (i ? "," : "") + std::to_string(f[i]);
        return out + "]";
    };
    auto quote = [](const std::string &text) {
        std::string w;
        for (char ch : text) w += (ch == '"' || ch == '\\') ? '\'' : ch;
        return "\"" + w + "\"";
    };
    json = "{\n \"edit_from\": " + std::to_string(plan.from) + ",\n \"record_frames\": " +
           std::to_string(original.size()) + ",\n \"edited_frames\": " + std::to_string(plan.frames.size()) +
           ",\n \"stale_case\": " + (plan.stale ? "true" : "false") +
           ",\n \"keep_stale\": " + (a.ss_keep_stale ? "true" : "false") +
           ",\n \"states_after_record\": " + frames_json(ss.frames()) + ",\n \"steps\": [";
    bool first_step = true;
    auto step = [&](const std::string &body) {
        json += std::string(first_step ? "" : ",") + "\n  {" + body + "}";
        first_step = false;
    };
    int64_t stale_from = -1;   // none
    auto lowest = [](int64_t x, int64_t y) { return x < 0 ? y : y < 0 ? x : std::min(x, y); };
    std::string error;
    auto restore = [&](int64_t frame_max, int64_t edit_at) {
        const int64_t drop = a.ss_keep_stale ? -1 : lowest(edit_at, stale_from);
        const auto ri = ss.restore(frame_max, drop);
        stale_from = -1;   // the lowest changed frame since this restore: none yet
        char line[512];
        std::snprintf(line, sizeof(line),
                      "\"step\": \"restore\", \"frame_max\": %lld, \"drop_after\": %lld, \"outcome\": \"%s\","
                      " \"frame\": %lld, \"states_held\": %zu, \"restore_ms\": %.3f, ",
                      static_cast<long long>(frame_max), static_cast<long long>(drop),
                      ri.ok ? "ok" : ri.lost ? "lost" : "refused", static_cast<long long>(ri.frame), ri.states_held,
                      ri.ms);
        step(line + std::string("\"dropped\": ") + frames_json(ri.dropped) + ", \"reason\": " + quote(ri.reason) +
             restore_details(ri));
        log("ss-edit: restore at or before %lld, states after %lld dropped (%zu): %s state %lld%s%s",
            static_cast<long long>(frame_max), static_cast<long long>(drop), ri.dropped.size(),
            ri.ok ? "restored" : ri.lost ? "LOST at" : "refused,", static_cast<long long>(ri.frame),
            ri.reason.empty() ? "" : ": ", ri.reason.c_str());
        if (!ri.ok) {
            error = ri.lost ? "a snapshot restore failed (" + ri.reason + "); this engine can no longer be used"
                            : "the restore was refused: " + ri.reason;
            return false;
        }
        // A state at or before the playhead: its records are the first s of those played. A state ahead of the
        // playhead (a restore forward; here only a stale state with --ss-keep-stale) was taken by the record's own
        // run, so the records up to it are that run's.
        const size_t s = static_cast<size_t>(ri.frame);
        if (s <= records.size()) {
            records.resize(s);
        } else if (s <= record_run.size()) {
            records.insert(records.end(), record_run.begin() + static_cast<std::ptrdiff_t>(records.size()),
                           record_run.begin() + static_cast<std::ptrdiff_t>(s));
        } else {
            error = "the restored state is past the records played";
            return false;
        }
        return true;
    };
    auto play = [&](const std::vector<bts_input_frame> &input, const char *which, int64_t end_frame) {
        const int64_t from = host.frames();
        last = run(
            host, flags, end_frame, kDefaultSrTail,
            [&](int64_t f, bts_input_frame &in) {
                if (f >= static_cast<int64_t>(input.size())) return 0;
                in = input[static_cast<size_t>(f)];
                return 1;
            },
            [&](const bts_trace_record &rec) {
                if (rec.frame != static_cast<int64_t>(records.size())) return false;
                records.push_back(rec);
                return true;
            });
        char line[256];
        std::snprintf(line, sizeof(line), "\"step\": \"play\", \"input\": \"%s\", \"from\": %lld, \"to\": %lld,"
                      " \"end_reason\": %d, ", which, static_cast<long long>(from),
                      static_cast<long long>(host.frames()), last.end_reason);
        step(line + std::string("\"error\": ") + quote(last.error));
        log("ss-edit: played the %s record from frame %lld to %lld (end %d)", which, static_cast<long long>(from),
            static_cast<long long>(host.frames()), last.end_reason);
        if (last.end_reason == BTS_END_ERROR) {
            error = last.error;
            return false;
        }
        return true;
    };
    bool ok;
    if (!plan.stale) {
        ok = restore(plan.from, plan.from) && play(plan.frames, "edited", -1);
    } else {
        ok = restore(plan.a, -1) && play(original, "record", plan.p);
        if (ok) {   // the edit is written ahead of the playhead: the engine is not told, its caller's stale_from is
            stale_from = lowest(stale_from, plan.from);
            step("\"step\": \"edit_ahead\", \"frame\": " + std::to_string(plan.from) + ", \"playhead\": " +
                 std::to_string(host.frames()));
            ok = play(plan.frames, "edited", plan.q);
        }
        if (ok) {
            int64_t t = plan.t;
            if (t < 0) {
                t = static_cast<int64_t>(plan.frames.size());
                for (int64_t f : ss.frames())
                    if (f > plan.q) {
                        t = f;
                        break;
                    }
            }
            ok = restore(t, -1) && play(plan.frames, "edited", -1);
        }
    }
    json += "\n ],\n \"states_after\": " + frames_json(ss.frames()) + ",\n \"ok\": " + (ok ? "true" : "false") +
            ",\n \"error\": " + quote(error) + "\n}\n";
    if (!ok) log("ss-edit: error: %s", error.c_str());
    return ok;
}
#endif

// The rand redirect's generator against the C library's (this file is not renamed): the same stream after a seed.
// Where the C library is not the UCRT its rand() is another generator, so the first draws after srand(1) are checked
// against the UCRT's known values instead.
int rand_selftest() {
    uint32_t state = 0;
    const bts_rand_scope binding(state);
#ifndef _WIN32
    bts_srand(1);
    for (int expected : {41, 18467, 6334, 26500, 19169, 15724, 11478, 29358})
        if (bts_rand() != expected) {
            log("rand selftest: the draws after seed 1 are not the UCRT's");
            return 1;
        }
    log("rand selftest: 8 draws after seed 1 equal to the UCRT's known values (%d-bit build)", static_cast<int>(sizeof(void *) * 8));
    return 0;
#else
    for (unsigned seed : {1u, 12345u, 3560118427u}) {
        bts_srand(seed);
        std::srand(seed);
        for (int i = 0; i < 1000000; ++i)
            if (bts_rand() != std::rand()) {
                log("rand selftest: seed %u differs at draw %d", seed, i);
                return 1;
            }
    }
    log("rand selftest: 3 seeds x 1000000 draws equal (%d-bit build)", static_cast<int>(sizeof(void *) * 8));
    return 0;
#endif
}

// One stretch of the run in OUT/script_profile.json: the phase's total and one line per root script.
void append_script_times(std::string &json, const char *stretch, const CKScriptProfile &p) {
    auto quoted = [](const std::string &s) {
        std::string out = "\"";
        for (char c : s) out += (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 32) ? '_' : c;
        return out + "\"";
    };
    char line[256];
    std::snprintf(line, sizeof(line), " \"%s\": {\"frames\": %d, \"phase_ms\": %.4f, \"compilations\": %d, \"compile_ms\": %.4f, \"scripts\": [",
                  stretch, p.Frames, p.PhaseMs, p.Compilations, p.CompileMs);
    json += line;
    const char *sep = "\n";
    for (const auto &[id, t] : p.Scripts) {
        json += sep + std::string("  {\"owner\": ") + quoted(t.Owner) + ", \"script\": " + quoted(t.Script);
        std::snprintf(line, sizeof(line), ", \"executions\": %d, \"ms\": %.4f, \"hulls_ms\": %.4f, \"files_ms\": %.4f}",
                      t.Executions, t.Ms, t.PartMs[CKSCRIPTPROFILE_HULLS], t.PartMs[CKSCRIPTPROFILE_FILES]);
        json += line;
        sep = ",\n";
    }
    json += "]}";
}

// What timing one execution of a script adds to its own time: one read of the clock.
double clock_read_ms() {
    const int reads = 1000000;
    const double start = CKScriptProfile::Now();
    for (int i = 0; i < reads; ++i) CKScriptProfile::Now();
    return (CKScriptProfile::Now() - start) / reads;
}

// OUT/activity.txt: the objects whose scripts run, in the order they run in, whenever that changed ("O frame id .."),
// the root scripts of these that became active or inactive ("S frame id on|off script") and the objects' names ("N id name").
class activity_log {
public:
    explicit activity_log(const std::filesystem::path &path) : file_(path, std::ios::binary) {}
    void note(CKContext *ctx, int64_t frame) {
        CKBehaviorManager *manager = ctx->GetBehaviorManager();
        std::vector<CK_ID> order;
        for (int i = 0; i < manager->GetObjectsCount(); ++i) {
            CKBeObject *o = manager->GetObject(i);
            if (!o) continue;
            order.push_back(o->GetID());
            const std::string name = o->GetName() ? o->GetName() : "";
            if (auto [at, fresh] = names_.try_emplace(o->GetID(), name); fresh || at->second != name)
                at->second = name, file_ << "N " << o->GetID() << ' ' << name << '\n';
            for (int k = 0; k < o->GetScriptCount(); ++k) {
                CKBehavior *s = o->GetScript(k);
                const bool on = s->IsActive() != FALSE;
                if (auto [at, fresh] = active_.try_emplace(s->GetID(), on); fresh || at->second != on)
                    at->second = on, file_ << "S " << frame << ' ' << o->GetID() << (on ? " on " : " off ")
                                           << (s->GetName() ? s->GetName() : "") << '\n';
            }
        }
        if (order == order_) return;
        order_ = std::move(order);
        file_ << "O " << frame;
        for (CK_ID id : order_) file_ << ' ' << id;
        file_ << '\n';
    }

private:
    std::ofstream file_;
    std::vector<CK_ID> order_;
    std::unordered_map<CK_ID, std::string> names_;
    std::unordered_map<CK_ID, bool> active_;
};

// OUT/runs.tsv: the id of every behavior that ran, how often, and its name (hosts/own/runs_diff.py reads it).
void write_runs(const std::filesystem::path &path, const CKScriptProfile &load, const CKScriptProfile &frames) {
    std::map<std::pair<CK_ID, std::string>, uint64_t> runs = load.Runs;
    for (const auto &[behavior, n] : frames.Runs) runs[behavior] += n;
    std::ofstream file(path, std::ios::binary);
    for (const auto &[behavior, n] : runs) file << behavior.first << '\t' << n << '\t' << behavior.second << '\n';
}

// --kernels-check: every address table of a block against one made anew, and whether the edit after a file misses a script.
struct kernels_check {
    uint64_t occasions = 0, differences = 0;
    std::string first;

    void look(CKContext &ck, int64_t frame) {
        ++occasions;
        std::vector<std::string> wrong = host_needs::lists_out_of_order(ck);
        studio_scripts::check_links(ck, wrong);
        if (differences == 0 && !wrong.empty()) first = "frame " + std::to_string(frame) + ", " + wrong.front();
        differences += wrong.size();
    }
};

// --edit-every: an edit that changes nothing, of one script that had printed code after the other: the end of its first
// link is led away and back.
struct idle_edits {
    uint64_t done = 0;

    void edit(CKContext &ck, const studio_scripts::Runs &printed) {
        std::vector<CKBehaviorLink *> links;
        const XObjectPointerArray &all = ck.GetObjectListByType(CKCID_BEHAVIOR, TRUE);
        for (int i = 0; i < all.Size(); ++i) {
            auto *const b = static_cast<CKBehavior *>(all[i]);
            if (b->GetType() == CKBEHAVIORTYPE_SCRIPT && b->GetName() && printed.contains(b->GetName()) && b->GetSubBehaviorLinkCount() > 0)
                links.push_back(b->GetSubBehaviorLink(0));
        }
        if (links.empty()) return;
        CKBehaviorLink *const link = links[done++ % links.size()];
        CKBehaviorIO *const end = link->GetOutBehaviorIO();
        link->SetOutBehaviorIO(link->GetInBehaviorIO());
        link->SetOutBehaviorIO(end);
    }
};

void log_scripts(Host &host, const studio_scripts::Counts &at_load, const kernels_check &check) {
    const auto totals = studio_scripts::totals(*host.context());
    if (totals.empty()) return;
    const auto n = [](uint64_t x) { return static_cast<unsigned long long>(x); };
    const auto total = [&](const char *metric) { return n(totals.at(metric)); };
    log("scripts: %llu graph executions, %llu wholly in a body; %llu looks, %llu times told of a write; the others: %llu "
        "something left over, %llu without a body, %llu nested or shared, %llu left a body", total("graphs"),
        total("whole"), total("looks"), total("touched"), total("not_ready"), total("refused"), total("called"), total("written_out"));
    uint64_t counted = 0;
    for (const auto &[name, runs] : studio_scripts::runs(*host.context())) {
        const auto by = [&](const char *metric) { return n(runs.at(metric)); };
        for (const auto metric : {"native", "nested", "shared", "not_packed", "not_at_rest", "taken_out", "no_code"})
            counted += by(metric);
        log("scripts: %s: %llu executions printed; not printed: %llu nested, %llu shared, %llu not packed, %llu not at rest, "
            "%llu taken out by a notice, %llu no module; looked at %llu times; left in the middle %llu; printed after the first edit %llu; left out asleep %llu", name.c_str(),
            by("native"), by("nested"), by("shared"), by("not_packed"), by("not_at_rest"), by("taken_out"), by("no_code"),
            by("looks"), by("left"), by("edited"), by("slept"));
    }
    if (counted)
        log("scripts: %llu other graph executions from outside", total("outside") - n(counted));
    log("scripts: %llu executions of scripts left out asleep", total("slept"));
    log("scripts: %llu instances of %llu structures; %llu of them were given interpreted code",
        total("instances"), total("structures"), total("interpreted"));
    if (!totals.contains("kernels")) return;
    log("--kernels: %llu blocks linked by the end of the load; then %llu more, %llu links taken away; %llu calls by a kernel, "
        "%llu others, %llu of them for want of one", n(at_load.at("filled")), total("filled") - n(at_load.at("filled")),
        total("taken") - n(at_load.at("taken")), total("kernels"), total("ordinary"), total("without"));
    if (check.occasions)
        log("--kernels-check: %llu differences at %llu occasions, %llu calls%s%s", n(check.differences), n(check.occasions),
            total("kernels"), check.differences ? ", first at " : "", check.first.c_str());
}

// What this run had for printed code and what it had not, in the log and for programs in OUT/scripts.json.
void log_missing_scripts(const studio_host_args &a, const studio_scripts::Libraries &shelf) {
    const auto quoted = [](const std::string &text) {
        std::string out = "\"";
        for (const char c : studio_ipc::native_to_utf8(text.c_str())) {
            if (c == '"' || c == '\\') out += '\\';
            out += static_cast<unsigned char>(c) < ' ' ? ' ' : c;
        }
        return out + '"';
    };
    const auto rows = [](const auto &all, const auto &row) {
        std::string out;
        for (const auto &one : all) out += (out.empty() ? "\n  " : ",\n  ") + row(one);
        return "[" + out + "]";
    };
    for (const auto &l : shelf.libraries)
        if (!l.refused.empty()) log("%s is not taken: %s", l.file.c_str(), l.refused.c_str());
    size_t stitched = 0, operations = 0, bytes = 0, by_call = 0;
    double microseconds = 0;
    for (const auto &m : shelf.missing) {
        if (!m.stitched) {
            log("the script \"%s\" has no printed code: %s%s%s", m.script.c_str(), m.why.c_str(), m.not_stitched.empty() ? "" : "; not stitched: ", m.not_stitched.c_str());
            continue;
        }
        const auto &made = m;
        log("the script \"%s\" is stitched, from %zu operations%s", m.script.c_str(), made.operations,
            !made.by_call ? "" : ("; blocks without a stencil, which run by a call: " + std::to_string(made.by_call)).c_str());
        ++stitched; operations += made.operations; bytes += made.bytes; by_call += made.by_call; microseconds += made.microseconds;
    }
    if (stitched)
        log("stitched: %zu scripts, %zu operations, %zu bytes, %.2f ms; %zu blocks without a stencil", stitched, operations, bytes, microseconds / 1000, by_call);
    for (const auto &m : shelf.not_printed) log("the script \"%s\" is not printed: %s", m.script.c_str(), m.why.c_str());
    if (!a.batch) return;
    const std::string json =
        std::string("{\n \"interpret\": ") + (fallback(a) != Fallback::Ask ? "true" : "false") + ",\n \"libraries\": " +
        rows(shelf.libraries, [&](const auto &l) {
            return "{\"file\": " + quoted(l.file) + ", \"scripts\": " + std::to_string(l.scripts) +
                   (l.refused.empty() ? "" : ", \"refused\": " + quoted(l.refused)) + "}";
        }) + ",\n \"missing\": " +
        rows(shelf.missing, [&](const auto &m) {
            return "{\"script\": " + quoted(m.script) + ", \"printable\": " + (m.printable ? "true" : "false") +
                   ", \"stitched\": " + (m.stitched ? "true" : "false") + ", \"why\": " +
                   quoted(m.why) + "}";
        }) + "\n}\n";
    if (!write_file(std::filesystem::path(a.out_dir) / "scripts.json", json.data(), json.size())) log("cannot write scripts.json");
}

// Whether somebody checks this run: then it leaves trace.bin and, in the log, the account of its scripts.
bool is_checked(const studio_host_args &a) {
    return a.trace || !a.trace_text.empty() || a.snapshot_ms > 0 || a.kernels_check || a.leave_every || a.fault_every || a.edit_every;
}

// Ends the process without taking the engine down, when every output is written. What the engine keeps outside the
// process is its folder for temporary files, if a run made one: the path manager's, which goes with it.
[[noreturn]] void leave(CKContext *ctx, int status) {
    delete ctx->GetPathManager();
    std::fflush(nullptr);
    std::_Exit(status);
}

// What printed code ran since `before`, script by script.
void log_continued(Host &host, const studio_scripts::Runs &before) {
    const auto printed = [](const studio_scripts::Counts &runs) {
        return static_cast<unsigned long long>(runs.at("native"));
    };
    for (const auto &[name, runs] : studio_scripts::runs(*host.context())) {
        const auto then = before.find(name);
        log("ss-gate: %s: %llu executions printed after a restore", name.c_str(), printed(runs) - (then == before.end() ? 0 : printed(then->second)));
    }
}

bool read_movie(const std::string &path, std::vector<bts_input_frame> &frames) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    bts_input_frame in;
    while (std::fread(&in, sizeof(in), 1, f) == 1) frames.push_back(in);
    const bool ok = !frames.empty() && !std::ferror(f);
    std::fclose(f);
    return ok;
}

bool write_batch(const studio_host_args &a, Host &host, const std::vector<bts_trace_record> &records,
                 bool checked, const std::filesystem::path &dir, const run_result &rr, const stretch &run) {
    const stretch &boot = host.boot();
    std::filesystem::create_directories(dir);
    bool written = true;
    if (checked) {
        const trace_file_header th{{'B', 'T', 'S', 'T', 'R', 'A', 'C', 'E'}, 1, BTS_TRACE_RECORD_VERSION,
                                   sizeof(bts_trace_record), 0, records.size()};
        std::ofstream file(dir / "trace.bin", std::ios::binary);
        file.write(reinterpret_cast<const char *>(&th), sizeof(th));
        file.write(reinterpret_cast<const char *>(records.data()),
                   static_cast<std::streamsize>(records.size() * sizeof(bts_trace_record)));
        written = !file.flush().fail();
    } else {   // an earlier run's would pass for this one's
        std::error_code ec;
        std::filesystem::remove(dir / "trace.bin", ec);
    }
    written &= write_file(dir / "events.bin", host.events().data(), host.events().size());
    written &= write_file(dir / "level.bin", host.level_blob().data(), host.level_blob().size());
    bts_msg_done d;
    fill_done(d, host, 0, rr);
    std::string err;
    for (const char *c = d.error; *c; ++c) err += (*c == '"' || *c == '\\') ? ' ' : *c;
    auto tf = [](bool b) { return b ? "true" : "false"; };
    char json[1536];
    std::snprintf(json, sizeof(json),
                  "{\n \"run_id\": %u,\n \"end_reason\": %d,\n \"frames_played\": %lld,\n \"finish_frame\": %lld,\n"
                  " \"sr_ms\": %.17g,\n \"trace_hash\": \"%016llx\",\n \"error\": \"%s\",\n \"sr_at_finish\": %.17g,\n"
                  " \"sr_tail_frames\": %d,\n \"boot_seconds\": %.6f,\n \"run_seconds\": %.6f,\n"
                  " \"load_seconds\": %.6f,\n \"reset_seconds\": %.6f,\n \"host_seconds\": %.6f,\n \"frames_per_second\": %.1f,\n"
                  " \"allocator\": \"%s\",\n \"physics\": \"%s\",\n \"physics_sha256\": \"%s\",\n"
                  " \"quirks\": {\"legacy_edit\": %s, \"reset_precision\": %s, \"orig_random\": %s, \"extra_x87\": %s,"
                  " \"default_mat\": %s, \"screen_modes\": %d},\n"
                  " \"screen_mode_rows\": %d,\n \"default_mat_present\": %s\n}\n",
                  d.run_id, d.end_reason, static_cast<long long>(d.frames_played),
                  static_cast<long long>(d.finish_frame), d.sr_ms, static_cast<unsigned long long>(d.trace_hash),
                  err.c_str(), rr.sr_at_finish, rr.tail_frames, boot.seconds, run.seconds,
                  boot.files + run.files, boot.seconds - boot.files + run.hulls, run.seconds - run.files - run.hulls,
                  run.seconds > 0 ? static_cast<double>(d.frames_played) / run.seconds : 0.0, BTS_ALLOCATOR_NAME, use_2002(a) ? "2002" : "source",
                  physics_sha256(a).c_str(), tf(a.legacy), tf(a.reset_precision), tf(a.orig_random), tf(a.extra_x87),
                  tf(a.default_mat), a.screen_modes, host.screen_mode_rows(), tf(host.default_mat_present()));
    written &= write_file(dir / "done.json", json, std::strlen(json));
    log("end %d at frame %lld, finish %lld, SR %.17g, %.0f frames/s", d.end_reason,
        static_cast<long long>(d.frames_played), static_cast<long long>(d.finish_frame), d.sr_ms,
        run.seconds > 0 ? static_cast<double>(d.frames_played) / run.seconds : 0.0);
    if (!written) log("cannot write the outputs in %s", dir.string().c_str());
    return written;
}

// A diagnostic drive of the same frame loop as --batch. The worlds meet only between complete calls.
// Close a finished world immediately so the other can finish without it.
struct Movie {
    explicit Movie(const studio_host_args &a) : options(a) {}
    studio_host_args options;
    std::vector<bts_input_frame> input;
    std::vector<bts_trace_record> trace;
    std::unique_ptr<Host> host;

    bool start(bool menu, std::string &error) {
        host = std::make_unique<Host>(options);
        if (!host->load(scheme_from(options), error, menu)) return false;
        trace.reserve(input.size());
        return true;
    }

    run_result next() {
        const Host::Turn turn(*host);
        const uint32_t flags = BTS_RUN_STOP_AT_FINISH | (options.stop_at_gameover ? BTS_RUN_STOP_AT_GAMEOVER : 0u);
        return run(*host, flags, host->frames() + 1, kDefaultSrTail,
            [&](int64_t f, bts_input_frame &in) {
                if (static_cast<size_t>(f) >= input.size()) return 0;
                in = input[static_cast<size_t>(f)];
                return 1;
            },
            [&](const bts_trace_record &rec) {
                trace.push_back(rec);
                return true;
            });
    }

    bool advance(std::string &error) {
        const run_result r = next();
        if (r.end_reason == BTS_END_END_FRAME) return true;
        if (r.end_reason == BTS_END_ERROR) {
            error = r.error;
            return false;
        }
        // A pair has no meaningful per-movie wall clock.
        const std::filesystem::path out(options.out_dir);
        if (!write_batch(options, *host, trace, true, out, r, {})) {
            error = "cannot write the pair's outputs";
            return false;
        }
        log_missing_scripts(options, host->shelf());
        host.reset();
        return true;
    }
};

// The raw input is a real file but cannot be loaded as a composition. Fail after creating the
// context and check that destroying it leaves the first one registered.
bool failed_start(const studio_host_args &a, std::string &error) {
    bmmo::sim::engine_options bad;
    bad.game_root = a.root;
    bad.composition = a.tas;
    auto engine = headless_engine::create(bad, error);
    if (!engine) return false;
    const auto turn = engine->enter();
#ifdef VX_X87_GAME
    const IVP_X87_Control before_hull = IVP_X87_Control::current();
    if (before_hull.precision != IVP_X87_Arithmetic::PRECISION_24 ||
        before_hull.rounding != IVP_X87_Arithmetic::ROUND_NEAREST) {
        error = "a new world inherited the previous control word";
        return false;
    }
#endif
    bmmo::physics::random_next(engine->physics());
    if (engine->load_composition(error)) {
        error = "unexpected success loading the raw input as a composition";
        return false;
    }
    error.clear();
    return true;
}

bool play_pair(const studio_host_args &a, std::string &error) {
    Movie first{a}, second{a};
    first.options.tas = std::filesystem::absolute(a.tas).string();
    second.options.out_dir = (std::filesystem::path(a.out_dir) / "pair").string();
    second.options.level = a.pair_level;
    second.options.tas = a.pair_tas;
    if (!read_movie(first.options.tas, first.input) || (!a.pair_menu && !read_movie(a.pair_tas, second.input))) {
        error = "cannot read the pair's input";
        return false;
    }
    if (!first.start(false, error)) return false;
    if (a.pair_menu) {
        auto *physics = CKIpionManager::GetManager(first.host->context());
        const int seed = bmmo::physics::random_get_state(physics);
#ifdef VX_X87_GAME
        const auto saved = IVP_X87_Control::current();
        const bool selected = IVP_X87_Control::is_explicit();
#endif
        if (!failed_start(first.options, error)) return false;
        if (bmmo::physics::random_get_state(physics) != seed) {
            error = "a failed start changed another world's piece generator";
            return false;
        }
#ifdef VX_X87_GAME
        const auto current = IVP_X87_Control::current();
        if (current.precision != saved.precision || current.rounding != saved.rounding ||
            selected != IVP_X87_Control::is_explicit()) {
            error = "a failed start changed the caller's control word";
            return false;
        }
#endif
    }
    if (!second.start(a.pair_menu, error)) return false;
    if (GetCKContext(0) != first.host->context() || GetCKContext(1) != second.host->context() || GetCKContext(2)) {
        error = "unexpected contexts after startup";
        return false;
    }
    while (first.host || second.host) {
        if (first.host && !first.advance(error)) return false;
        if (a.pair_menu) {
            if (!first.host) second.host.reset();
        } else if (second.host && !second.advance(error)) return false;
    }
    if (GetCKContext(0)) {
        error = "a context survived its host";
        return false;
    }
    return true;
}

int run_batch(const studio_host_args &a) {
    std::vector<bts_input_frame> frames;
    if (!read_movie(a.tas, frames) || a.level <= 0 || a.out_dir.empty()) {
        log("--batch needs --tas RAW (frames), --level N and --out DIR");
        return 2;
    }
#ifndef BTS_NO_SNAPSHOTS
    edit_plan edit;
    if (!a.ss_edit.empty()) {
        std::string why;
        if (!make_edit_plan(a, frames, edit, why)) {
            log("%s", why.c_str());
            return 2;
        }
    }
#endif
    // Absolute before the load: the engine changes into <root>/Bin.
    const std::filesystem::path out = std::filesystem::absolute(a.out_dir);
    const std::string trace_text = a.trace_text.empty() ? "" : std::filesystem::absolute(a.trace_text).string();
    std::filesystem::create_directories(out);
    Host host(a);
    host.enable_snapshots(a.snapshot_ms, a.ss_capture_at);
    if (a.ss_cold > 0) host.set_cold_first();
    std::string error;
    if (!host.load(scheme_from(a), error)) {
        if (host.scripts_wait()) log_missing_scripts(a, host.shelf());
        log("load: %s", error.c_str());
        return 1;
    }
    const Host::Turn turn(host);
    std::vector<double> capture_ms;   // per state taken by the straight run
    [[maybe_unused]] int64_t counted_frame = -1;
#ifndef BTS_NO_SNAPSHOTS
    if (a.ss_pictures) g_studio_pictures.sink = picture_sink;   // the straight run's pictures are kept in memory
#endif
    FILE *text = trace_text.empty() ? nullptr : std::fopen(trace_text.c_str(), "w");
    std::vector<bts_trace_record> records;
    const bool checked = is_checked(a);
    if (checked) records.reserve(frames.size());
    else host.keep_no_records();
    const uint32_t flags = BTS_RUN_STOP_AT_FINISH | (a.stop_at_gameover ? BTS_RUN_STOP_AT_GAMEOVER : 0u);
    std::optional<activity_log> activity;
    if (a.activity_log) activity.emplace(out / "activity.txt");
    const auto kernels_at_load = checked ? studio_scripts::totals(*host.context()) : studio_scripts::Counts{};
    kernels_check check;
    const CKScriptProfile level_load = host.take_script_profile();   // the hidden ticks before frame 0
    bool dumped = !a.dump_objects;   // objects-load.txt is there
    idle_edits edits;
    const stopwatch watch(host.part_times());
    const run_result r = run(
        host, flags, -1, kDefaultSrTail,
        [&](int64_t f, bts_input_frame &in) {
            if (f >= static_cast<int64_t>(frames.size())) return 0;
#ifndef BTS_NO_SNAPSHOTS
            // the cold flow plays no further than its first state
            if (!a.ss_cold_import.empty() && host.states() && !host.states()->frames().empty()) return 0;
#endif
            if (a.edit_every && (f + 1) % a.edit_every == 0) edits.edit(*host.context(), studio_scripts::runs(*host.context()));
            in = frames[static_cast<size_t>(f)];
            return 1;
        },
        [&](const bts_trace_record &rec) {
            if (checked) records.push_back(rec);
            if (activity) activity->note(host.context(), rec.frame);
            if (a.dump_objects && host.take_new_level())
                dumped = studio_tools::dump(*host.context(), out / "objects-load.txt", false);
            if (a.kernels_check && rec.frame % a.kernels_check == 0) check.look(*host.context(), rec.frame);
#ifndef BTS_NO_SNAPSHOTS
            // one entry per kept capture (a budget may since have dropped the state)
            host.with_states([&](auto &ss) {
                if (ss.last_capture().frame != rec.frame || counted_frame == rec.frame) return;
                capture_ms.push_back(ss.last_capture().ms);
                counted_frame = rec.frame;
            });
#endif
            if (text && (rec.flags & BTS_TF_BALL)) {   // SimTool --tas-trace's line, from the record
                std::fprintf(text, "%lld %s", static_cast<long long>(rec.frame + 1), host.ball_name().c_str());
                for (float v : rec.ball_matrix) std::fprintf(text, " %.9g", v);
                std::fputc('\n', text);
            }
            return true;
        });
    stretch played = watch.read();
    host.write_kept();
    if (checked) log_scripts(host, kernels_at_load, check);
    log_missing_scripts(a, host.shelf());
    if (a.edit_every) log("--edit-every: %llu edits", static_cast<unsigned long long>(edits.done));
#ifdef BTS_CK2_REFERENCE
    if (const int left = reference_needs::missed(host.context())) log("--needs: %d blocks were not replaced", left);
#endif
    log("new and delete: %s", BTS_ALLOCATOR_NAME);
    if (const studio_tools::Files *f = host.file_store())
        log("files: %d read unpacked, %d unpacked, %d kept, %d kept ones not usable; the folder: %s", f->taken, f->unpacked, f->written, f->refused,
            reinterpret_cast<const char *>(a.file_store.u8string().c_str()));
    if (const studio_tools::Hulls *h = host.hull_store())
        log("hulls: %d read, %d built, %d kept, %d kept ones not usable; the folder: %s", h->taken, h->built, h->written, h->refused,
            reinterpret_cast<const char *>(hulls_of(a).path.u8string().c_str()));
    else log("hulls: all built, %s", a.no_hull_store ? "--no-hull-store" : "there is no folder reck2-hulls beside this program");
    const CKScriptProfile frames_profile = host.take_script_profile();
    if (a.script_profile == "runs") write_runs(out / "runs.tsv", level_load, frames_profile);
    else if (!a.script_profile.empty()) {
        std::string json = "{\n";
        append_script_times(json, "hidden_ticks", level_load);
        json += ",\n";
        append_script_times(json, "frames", frames_profile);
        json += ",\n \"clock_read_ns\": " + std::to_string(clock_read_ms() * 1e6) + "\n}\n";
        write_file(out / "script_profile.json", json.data(), json.size());
    }
    if (text) std::fclose(text);
    bool ok = true;
    run_result end = r;   // the run OUT/'s outputs describe
#ifndef BTS_NO_SNAPSHOTS
    if (!a.ss_cold_import.empty() && r.end_reason != BTS_END_ERROR) {
        // The cold flow: this process has played to its first state only. It takes the state of frame F another
        // process wrote, restores it and plays the record from there to its end.
        bts_ss::engine_states &ss = *host.states();
        const int64_t own = ss.frames().empty() ? -1 : ss.frames().front();
        std::string e;
        std::string outcome = "imported";
        bts_ss::restore_info ri;
        if (!ss.import_state(a.ss_cold_import, a.ss_cold_frame, e)) outcome = "import_failed";
        else {
            ri = ss.restore(a.ss_cold_frame);
            outcome = ri.ok && ri.frame == a.ss_cold_frame ? "restored" : ri.lost ? "lost" : "refused";
            e = ri.reason;
        }
        if (outcome == "restored") {
            records.resize(static_cast<size_t>(a.ss_cold_frame));   // the frames this process never played stay zero
            end = run(
                host, flags, -1, kDefaultSrTail,
                [&](int64_t f, bts_input_frame &in) {
                    if (f >= static_cast<int64_t>(frames.size())) return 0;
                    in = frames[static_cast<size_t>(f)];
                    return 1;
                },
                [&](const bts_trace_record &rec) {
                    records.push_back(rec);
                    return true;
                });
        }
        std::string why;
        for (char ch : e) why += (ch == '"' || ch == '\\') ? '\'' : ch;
        char line[2048];
        std::snprintf(line, sizeof(line),
                      "{\"own_first_state\": %lld, \"frame\": %lld, \"outcome\": \"%s\", \"reason\": \"%.1500s\","
                      " \"restore_ms\": %.3f, \"verify_ms\": %.3f, \"record_size\": %zu, \"blocks_reset\": %d,"
                      " \"bodies_revived\": %d, \"bodies_destroyed\": %d, \"born\": %d}\n",
                      static_cast<long long>(own), static_cast<long long>(a.ss_cold_frame), outcome.c_str(), why.c_str(),
                      ri.ms, ri.verify_ms, sizeof(bts_trace_record), ri.blocks_reset, ri.bodies_revived,
                      ri.bodies_destroyed, ri.born);
        ok &= write_file(out / "ss_cold.json", line, std::strlen(line));
        log("cold: state %lld %s%s%s", static_cast<long long>(a.ss_cold_frame), outcome.c_str(), e.empty() ? "" : ": ",
            e.c_str());
        if (outcome != "restored") ok = false;
    }
#endif
#ifndef BTS_NO_SNAPSHOTS
    bts_msg_done straight_done;
    fill_done(straight_done, host, 0, r);
    if (!a.ss_edit.empty() && r.end_reason != BTS_END_ERROR) {
        // The record's own run goes to OUT/record/, the edited run's to OUT/.
        ok &= write_batch(a, host, records, checked, out / "record", r, played);
        std::string edit_json;
        const stopwatch again(host.part_times());
        bool edited = false;
        host.with_states([&](auto &ss) { edited = edited_continuation(a, host, ss, frames, edit, records, end, edit_json); });
        if (!edited) {
            end.end_reason = BTS_END_ERROR;
            ok = false;
        }
        played = again.read();
        ok &= write_file(out / "ss_edit.json", edit_json.data(), edit_json.size());
        if (a.script_profile == "runs") write_runs(out / "runs.tsv", level_load, host.take_script_profile());
    }
#endif
    // A failed continuation writes no edited outputs: nothing may pass for the edited run's.
    if (end.end_reason != BTS_END_ERROR || a.ss_edit.empty()) ok &= write_batch(a, host, records, checked, out, end, played);
#ifndef BTS_NO_SNAPSHOTS
    if (end.end_reason != BTS_END_ERROR) host.with_states([&](auto &ss) {
        ok &= write_states_report(out, host, ss, capture_ms, played.seconds);
        if (a.ss_gate) {
            const studio_scripts::Runs straight = studio_scripts::runs(*host.context());
            ok &= snapshot_gate(a, out, host, ss, frames, records, straight_done, r, frames_profile) == 0;
            log_continued(host, straight);
        }
    });
    if (host.states() && end.end_reason != BTS_END_ERROR) {
        if (a.ss_dump >= 0) {
            const std::string dump = host.states()->dump(a.ss_dump);
            if (dump.empty()) {
                log("--ss-dump: no state is kept at frame %lld", static_cast<long long>(a.ss_dump));
                ok = false;
            } else {
                ok &= write_file(out / ("ss_dump_" + std::to_string(a.ss_dump) + ".txt"), dump.data(), dump.size());
                // the dump names objects by id only: their class and name, as the world holds them at the run's end
                std::string names;
                CKContext *ctx = host.context();
                const XObjectPointerArray &all = ctx->GetObjectListByType(CKCID_OBJECT, TRUE);
                for (int i = 0; i < all.Size(); ++i) {
                    CKObject *o = all[i];
                    const char *cls = CKClassIDToString(o->GetClassID());
                    names += std::to_string(o->GetID()) + " " + (cls ? cls : "?") + " " +
                             (o->GetName() ? o->GetName() : "") + "\n";
                }
                CKAttributeManager *am = ctx->GetAttributeManager();
                for (int t = 0; t < am->GetAttributeCount(); ++t) {
                    const char *n = am->GetAttributeNameByType(t);
                    names += "attribute " + std::to_string(t) + " " + (n ? n : "") + "\n";
                }
                ok &= write_file(out / ("ss_dump_" + std::to_string(a.ss_dump) + "_names.txt"), names.data(), names.size());
            }
        }
        if (!a.ss_export.empty()) {
            std::string e;
            if (!host.states()->export_states(a.ss_export, e)) log("--ss-export: %s", e.c_str()), ok = false;
        }
        if (!a.ss_census.empty()) {
            const std::string c = host.states()->census(a.ss_census);
            ok &= write_file(out / "ss_census.txt", c.data(), c.size());
        }
    }
    bool lost = false;
    host.with_states([&](auto &ss) { lost = ss.lost(); });   // its world is undefined: no teardown of half-made objects
#else
    const bool lost = false;
#endif
    if (a.dump_objects && !lost) ok &= dumped && studio_tools::dump(*host.context(), out / "objects-end.txt", true);
    const int status = ok && end.end_reason != BTS_END_ERROR ? 0 : 1;
    activity.reset();   // the one output still open
    if (a.end_after_flush || lost || use_2002(a)) leave(host.context(), status);   // the 2002 DLL does not survive it
    return status;
}

// ------------------------------------------------------------------------------------------------- IPC

template <class T>
std::atomic<T> &atomic_at(uint8_t *base, size_t offset) {
    static_assert(sizeof(std::atomic<T>) == sizeof(T) && std::atomic<T>::is_always_lock_free, "shared counter");
    return *reinterpret_cast<std::atomic<T> *>(base + offset);
}

class shared_block {
public:
    bool open(const std::string &name, std::string &error) {
        base_ = studio_ipc::map_shared(name, error);
        if (!base_) return false;
        std::memcpy(&h_, base_, sizeof(h_));
        if (h_.magic != BTS_SHM_MAGIC || h_.proto_version != BTS_PROTO_VERSION ||
            h_.trace_record_size != sizeof(bts_trace_record)) {
            error = "the shared block is not a version " + std::to_string(BTS_PROTO_VERSION) + " block";
            return false;
        }
        return true;
    }
    std::atomic<uint64_t> &counter(size_t offset) { return atomic_at<uint64_t>(base_, offset); }
    // Frame f under the page seqlock: 1 read, 0 not written yet, -1 its page is being rewritten (the caller checks
    // for a stop and asks again, so a core that died in the middle of a write does not hold the engine forever).
    int read(int64_t f, bts_input_frame &out) {
        if (static_cast<uint64_t>(f) >= h_.input_capacity ||
            static_cast<uint64_t>(f) >= counter(offsetof(bts_shm_header, input_count)).load(std::memory_order_acquire))
            return 0;
        auto &gen = atomic_at<uint32_t>(base_, h_.pagegen_offset + 4 * (static_cast<uint64_t>(f) / BTS_INPUT_PAGE_FRAMES));
        for (int spin = 0;; ++spin) {
            if (spin == 4096) return -1;
            const uint32_t g1 = gen.load(std::memory_order_acquire);
            if (g1 & 1u) continue;
            std::memcpy(&out, base_ + h_.input_offset + sizeof(bts_input_frame) * static_cast<uint64_t>(f), sizeof(out));
            std::atomic_thread_fence(std::memory_order_acquire);
            if (gen.load(std::memory_order_relaxed) == g1) break;
        }
        counter(offsetof(bts_shm_header, frames_consumed)).store(static_cast<uint64_t>(f) + 1, std::memory_order_release);
        return 1;
    }
    bool write(const bts_trace_record &rec) {
        if (static_cast<uint64_t>(rec.frame) >= h_.trace_capacity) return false;
        std::memcpy(base_ + h_.trace_offset + sizeof(rec) * static_cast<uint64_t>(rec.frame), &rec, sizeof(rec));
        counter(offsetof(bts_shm_header, trace_count)).store(static_cast<uint64_t>(rec.frame) + 1, std::memory_order_release);
        return true;
    }
    // Publishes the events not yet in the area.
    bool flush(const std::vector<uint8_t> &events) {
        if (events.size() == published_) return true;
        if (events.size() > h_.event_capacity) return false;
        std::memcpy(base_ + h_.event_offset + published_, events.data() + published_, events.size() - published_);
        published_ = events.size();
        counter(offsetof(bts_shm_header, event_bytes)).store(published_, std::memory_order_release);
        return true;
    }
    // After a restore to state s (between runs): the records [0, s) are complete, input frames [0, s) consumed, and the
    // event area holds `events`, the events of the frames before s (written again whole: a restore forward of the
    // frames the engine last played has events the area does not hold yet).
    bool rewind(int64_t s, const std::vector<uint8_t> &events) {
        if (events.size() > h_.event_capacity || s < 0 || static_cast<uint64_t>(s) > h_.trace_capacity) return false;
        if (!events.empty()) std::memcpy(base_ + h_.event_offset, events.data(), events.size());
        published_ = events.size();
        counter(offsetof(bts_shm_header, event_bytes)).store(published_, std::memory_order_release);
        counter(offsetof(bts_shm_header, trace_count)).store(static_cast<uint64_t>(s), std::memory_order_release);
        counter(offsetof(bts_shm_header, frames_consumed)).store(static_cast<uint64_t>(s), std::memory_order_release);
        return true;
    }
    // cancel_run_id holds run_id + 1 (0: none), so run id 0 is a run like any other (protocol 3).
    bool cancelled(uint32_t run_id) {
        return counter(offsetof(bts_shm_header, cancel_run_id)).load(std::memory_order_acquire) ==
               static_cast<uint64_t>(run_id) + 1;
    }

private:
    uint8_t *base_ = nullptr;
    bts_shm_header h_{};
    size_t published_ = 0;
};

void send_log(int32_t level, const std::string &text) {
    std::vector<uint8_t> m(sizeof(bts_msg_log) + text.size());
    const bts_msg_log l{level, static_cast<uint32_t>(text.size())};
    std::memcpy(m.data(), &l, sizeof(l));
    std::memcpy(m.data() + sizeof(l), text.data(), text.size());
    studio_ipc::send(BTS_MSG_LOG, m.data(), static_cast<uint32_t>(m.size()));
}

// Snapshots over the control stream (bts_snapshot.h), between runs. `capable`: this engine keeps snapshots (it sets
// BTS_ENGINE_SNAPSHOTS in HELLO). A lock refuses every RUN: `refused` until a restore succeeds, `lost` for good.
struct ipc_snapshots {
    bool capable = false;
    bool refused = false;          // a restore was refused: the engine is not where the core's input says
    bool lost = false;             // a restore failed after it began: the world is undefined
    std::string lost_reason;
    bool config_set = false;       // a CONFIG not applied yet (it came before the level was loaded)
    double interval_ms = 0;
    bool verify = true;
    std::string store, tag;        // CONFIG's folder and file tag
};

void send_restored(uint32_t outcome, uint32_t us, int64_t frame, uint64_t event_bytes, const std::string &reason) {
    bts_msg_restored m{};
    m.outcome = outcome;
    m.restore_us = us;
    m.frame = outcome == BTS_RESTORE_OK ? frame : -1;
    m.event_bytes = outcome == BTS_RESTORE_OK ? event_bytes : 0;
    std::snprintf(m.reason, sizeof(m.reason), "%s", outcome == BTS_RESTORE_OK ? "" : reason.c_str());
    studio_ipc::send(BTS_MSG_RESTORED, &m, sizeof(m));
}

#if BMMO_CK_SNAPSHOTS
// The messages of the snapshots an engine holds (BTS_ENGINE_SNAPSHOTS_HELD). `frames`: those dropped for the budget.
template <class M> void send_with_frames(uint32_t type, M m, const std::vector<int64_t> &frames) {
    std::vector<uint8_t> out(sizeof(m) + frames.size() * sizeof(int64_t));
    std::memcpy(out.data(), &m, sizeof(m));
    if (!frames.empty()) std::memcpy(out.data() + sizeof(m), frames.data(), frames.size() * sizeof(int64_t));
    studio_ipc::send(type, out.data(), static_cast<uint32_t>(out.size()));
}

bts_snap_usage usage_of(const studio_saves::engine_saves &st, size_t dropped) {
    bts_snap_usage u{};
    u.total_bytes = st.total_bytes();
    u.budget_bytes = st.budget_bytes();
    u.count = static_cast<uint32_t>(st.frames().size());
    u.dropped_count = static_cast<uint32_t>(dropped);
    return u;
}

void send_usage(studio_saves::engine_saves &st) {
    const std::vector<int64_t> dropped = st.take_new_drops();
    bts_msg_snap_usage m{};
    m.usage = usage_of(st, dropped.size());
    send_with_frames(BTS_MSG_SNAP_USAGE, m, dropped);
}

void send_snap_restored(uint32_t outcome, uint32_t us, int64_t frame, uint64_t event_bytes, const std::string &reason) {
    bts_msg_snap_restored m{};
    m.outcome = outcome;
    m.restore_us = us;
    m.frame = outcome == BTS_RESTORE_OK ? frame : -1;
    m.event_bytes = outcome == BTS_RESTORE_OK ? event_bytes : 0;
    std::snprintf(m.reason, sizeof(m.reason), "%s", reason.c_str());
    studio_ipc::send(BTS_MSG_SNAP_RESTORED, &m, sizeof(m));
}
#endif

// A fixed char field as a string, or false when it has no NUL.
template <size_t N> bool field_text(const char (&field)[N], std::string &out) {
    const char *end = static_cast<const char *>(std::memchr(field, 0, N));
    if (!end) return false;
    out.assign(field, end);
    return true;
}

int run_ipc(const studio_host_args &a) {
    std::string error;
    if (!studio_ipc::connect(a.pipe, error)) {
        log("%s", error.c_str());
        return 2;
    }
    shared_block shm;
    const bool shm_ok = shm.open(a.shm, error);
    ipc_snapshots ss;
    // Not yet: over the pipe a state goes to a file, and reCK2's half has no written form.
    ss.capable = false;
    bts_msg_hello hello{};
    hello.proto_version = BTS_PROTO_VERSION;
    hello.engine_flags = (use_2002(a) ? BTS_ENGINE_PHYS2002 : BTS_ENGINE_X87_SOFT) | (ss.capable ? BTS_ENGINE_SNAPSHOTS : 0u);
    const bool holds = kSharedSnapshots && a.ss_system == "shared" && !use_2002(a);
    if (holds) hello.engine_flags |= BTS_ENGINE_SNAPSHOTS_HELD;
    hello.pointer_bits = sizeof(void *) * 8;
    std::snprintf(hello.build, sizeof(hello.build), "%s %s", build_name(a), BMMO_PHYSICS_BUILD_ID);
    // The file's own hash: LOAD refuses any other file than the 2002 one, and the core can refuse it here.
    std::snprintf(hello.physics_sha256, sizeof(hello.physics_sha256), "%s", physics_sha256(a).c_str());
    studio_ipc::send(BTS_MSG_HELLO, &hello, sizeof(hello));
    if (!shm_ok) {
        send_log(3, error);
        log("%s", error.c_str());
        return 2;
    }
    std::unique_ptr<Host> host;
    std::optional<Host::Turn> turn;
    uint32_t sr_tail = kDefaultSrTail;
    bool export_level = false;
    bool ended = false;         // the level finished, ended in an error, or the run reached its stop condition
    bool ended_error = false;   // the last run ended with an error: no restore can make the engine usable
    std::vector<uint8_t> msg;
    uint32_t type = 0;
    // The SAVED message of the state just taken and written to the store.
    auto send_saved = [&]() {
#ifndef BTS_NO_SNAPSHOTS
        bts_ss::engine_states &st = *host->states();
        if (st.last_saved().frame < 0) return;   // no file was written
        bts_msg_saved m{};
        m.frame = st.last_saved().frame;
        m.bytes = st.last_saved().bytes;
        m.capture_us = static_cast<uint32_t>(std::min(st.last_capture().ms * 1000.0, 4.0e9));
        std::snprintf(m.file, sizeof(m.file), "%s", st.last_saved().name.c_str());
        studio_ipc::send(BTS_MSG_SAVED, &m, sizeof(m));
#endif
    };
#if BMMO_CK_SNAPSHOTS
    std::optional<studio_saves::config> held_config;   // asked for before the level was loaded
    auto send_held = [&]() {
        studio_saves::engine_saves &st = *host->saves();
        const std::vector<int64_t> dropped = st.take_new_drops();
        bts_msg_snap_saved m{};
        m.frame = st.last_capture().frame;
        m.bytes = st.last_capture().total;
        m.save_us = static_cast<uint32_t>(std::min(st.last_capture().ms * 1000.0, 4.0e9));
        m.usage = usage_of(st, dropped.size());
        send_with_frames(BTS_MSG_SNAP_SAVED, m, dropped);
    };
    auto configure_held = [&]() {
        if (!held_config || !host || !host->saves()) return;
        host->saves()->configure(*std::exchange(held_config, std::nullopt), host->game_time());
        send_usage(*host->saves());
    };
#endif
    auto apply_config = [&]() {
        if (!ss.config_set || !host || ss.lost) return;
        ss.config_set = false;
        host->configure_snapshots(ss.interval_ms, ss.verify, ss.store, ss.tag);
    };
    // Between runs a view's engine keeps drawing its last frame again when the ghosts change (g_studio_pictures.waiting)
    // while it waits for the next message.
    auto next_message = [&]() {
        if (!g_studio_pictures.waiting) return studio_ipc::receive(type, msg, true);
        for (;;) {
            const int got = studio_ipc::receive(type, msg, false);
            if (got != 0) return got;
            g_studio_pictures.waiting();
            studio_ipc::sleep_ms(1);
        }
    };
    while (next_message() > 0) {
        if (type == BTS_MSG_BYE) break;
        if (type == BTS_MSG_LOAD && msg.size() < sizeof(bts_msg_load)) {   // answered, with no side effect
            bts_msg_loaded reply{};
            std::snprintf(reply.error, sizeof(reply.error), "short LOAD: %zu bytes, want %zu", msg.size(),
                          sizeof(bts_msg_load));
            studio_ipc::send(BTS_MSG_LOADED, &reply, sizeof(reply));
            continue;
        }
        if (type == BTS_MSG_LOAD) {
            bts_msg_load l;
            std::memcpy(&l, msg.data(), sizeof(l));
            bts_msg_loaded reply{};
            frame_scheme s = scheme_from(a);
            s.level = l.level;
            if (l.boot_ticks >= 0) s.boot_ticks = l.boot_ticks;
            if (l.offset_ticks >= 0) s.offset = l.offset_ticks;
            if (l.reset_frame >= 0) s.reset_frame = l.reset_frame;
            if (l.movement_check >= 0) s.movement_check = l.movement_check;
            if (l.seed) s.seed = l.seed;
            s.legacy = (l.load_flags & BTS_LOAD_LEGACY_EDIT) != 0;
            s.reset_precision = (l.load_flags & BTS_LOAD_RESET_PRECISION) != 0;
            s.orig_random = (l.load_flags & BTS_LOAD_ORIG_RANDOM) != 0;
            s.extra_x87 = (l.load_flags & BTS_LOAD_EXTRA_X87) != 0;
            s.default_mat = (l.load_flags & BTS_LOAD_DEFAULT_MAT) != 0;
            s.view_update = !use_2002(a) && (l.load_flags & BTS_LOAD_VIEW_UPDATE) != 0;
            s.screen_modes = l.screen_modes < 0 ? -1 : l.screen_modes;
            const std::string order(l.ball_order, strnlen(l.ball_order, sizeof(l.ball_order)));
            if (host) error = "one level per process: this engine has loaded one";
            else if (s.level < 1 || s.level > 13) error = "level " + std::to_string(s.level) + " is not 1..13";
            else if (l.load_flags & ~(BTS_LOAD_KNOWN_FLAGS | (use_2002(a) ? 0u : BTS_LOAD_VIEW_UPDATE)))
                error = "unknown load flags " + std::to_string(l.load_flags);
            else if (s.screen_modes == 0 || s.screen_modes > kMaxScreenModes)
                error = "screen_modes " + std::to_string(s.screen_modes) + " is not 1.." + std::to_string(kMaxScreenModes);
            else if (!order.empty() && order != "ckid") error = "ball order " + order + " is not supported (only ckid)";
            else {
                if (l.sr_tail_max) sr_tail = l.sr_tail_max;
                export_level = (l.load_flags & BTS_LOAD_EXPORT_LEVEL) != 0;
                host = std::make_unique<Host>(a);
                host->set_sink(send_log);
                host->set_piece_sink([](const std::vector<uint8_t> &m) {
                    studio_ipc::send(BTS_MSG_PIECE, m.data(), static_cast<uint32_t>(m.size()));
                });
                if (ss.capable) {   // the store listens from the load on and keeps nothing until a CONFIG asks
                    host->enable_snapshot_store();
                    host->set_saved_sink(send_saved);
                }
#if BMMO_CK_SNAPSHOTS
                if (holds) host->set_saved_sink(send_held);
#endif
                if (!host->load(s, error)) host.reset();
                else {
                    turn.emplace(*host);
                    error.clear();
                    log_missing_scripts(a, host->shelf());
                }
                apply_config();
            }
            // The level is not complete before frame ~23 (Host::level_complete), so LOADED carries no blob: LEVEL
            // follows during the first RUN, at the end of the frame that completed it (docs/engine.md).
            reply.ok = host && error.empty() ? 1 : 0;
            std::snprintf(reply.error, sizeof(reply.error), "%s", error.c_str());
            studio_ipc::send(BTS_MSG_LOADED, &reply, sizeof(reply));
#if BMMO_CK_SNAPSHOTS
            configure_held();
#endif
            continue;
        }
        if (type == BTS_MSG_CANCEL) continue;   // outside a run: nothing to stop
#if BMMO_CK_SNAPSHOTS
        if (holds && type == BTS_MSG_SNAP_CONFIG) {   // answered by USAGE, once the level is loaded
            bts_msg_snap_config c{};
            if (msg.size() >= sizeof(c)) std::memcpy(&c, msg.data(), sizeof(c));
            if (msg.size() < sizeof(c) || c.version != BTS_SNAPSHOT_VERSION || (c.flags & ~BTS_SNAP_KNOWN_FLAGS)) {
                send_log(2, "snapshot configuration ignored: it is not one of version " + std::to_string(BTS_SNAPSHOT_VERSION));
                continue;
            }
            held_config = studio_saves::config{static_cast<double>(c.interval_ms),
                                               static_cast<size_t>(c.budget_bytes ? c.budget_bytes : studio_saves::DEFAULT_BUDGET),
                                               (c.flags & BTS_SNAP_VERIFY) != 0};
            configure_held();
            continue;
        }
        if (holds && type == BTS_MSG_SNAP_DROP && host) {   // answered by USAGE
            bts_msg_snap_drop d{-1};
            if (msg.size() >= sizeof(d)) std::memcpy(&d, msg.data(), sizeof(d));
            host->saves()->drop_after(d.first_changed);
            send_usage(*host->saves());
            continue;
        }
        if (holds && type == BTS_MSG_SNAP_RESTORE) {   // answered by RESTORED
            const auto t0 = std::chrono::steady_clock::now();
            bts_msg_snap_restore r{-1};
            if (msg.size() >= sizeof(r)) std::memcpy(&r, msg.data(), sizeof(r));
            studio_saves::restore_info ri;
            if (!host) ri.reason = "no level is loaded";
            else if (ended_error) ri.reason = "the last run ended with an error; this engine cannot go back";
            else ri = host->saves()->restore(r.frame);
            if (ri.ok && !shm.rewind(ri.frame, host->events())) {   // cannot happen: the block holds the record's input
                ri.ok = false, ri.lost = true;
                ri.reason = "the shared block cannot hold the snapshot's events";
            }
            const auto us = static_cast<uint32_t>(std::min(
                std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(), 4.0e9));
            if (ri.ok) {
                ended = false;
                if (g_studio_pictures.restored) g_studio_pictures.restored(ri.frame);
            } else {
                if (ri.lost) ss.lost = true, ss.lost_reason = ri.reason;
                send_log(ri.lost ? 3 : 1, "studio-host: " + ri.reason);
            }
            send_snap_restored(ri.ok ? BTS_RESTORE_OK : ri.lost ? BTS_RESTORE_LOST : BTS_RESTORE_REFUSED, us, ri.frame,
                               ri.ok ? host->events().size() : 0, ri.reason);
            continue;
        }
#endif
        if (type == BTS_MSG_SNAPSHOT_CONFIG) {   // no answer
            bts_msg_snapshot_config c{};
            if (msg.size() >= sizeof(c)) std::memcpy(&c, msg.data(), sizeof(c));
            std::string store, tag;
            const bool texts = field_text(c.store, store) && field_text(c.tag, tag);
            if (!ss.capable) send_log(1, "snapshot configuration ignored: this engine keeps no snapshots");
            else if (msg.size() < sizeof(c) || c.version != BTS_SNAPSHOT_VERSION || c.reserved ||
                     (c.flags & ~BTS_SS_KNOWN_FLAGS) || !texts || (c.interval_ms && (store.empty() || tag.empty())))
                send_log(2, "snapshot configuration ignored: " +
                                (msg.size() < sizeof(c) ? "short message, " + std::to_string(msg.size()) + " bytes"
                                 : c.version != BTS_SNAPSHOT_VERSION ? "version " + std::to_string(c.version) + ", this engine has " +
                                                                           std::to_string(BTS_SNAPSHOT_VERSION)
                                 : c.reserved ? std::string("a reserved field is not 0")
                                 : (c.flags & ~BTS_SS_KNOWN_FLAGS) ? "unknown flags " + std::to_string(c.flags)
                                                                    : std::string("no store folder or file tag")) +
                                "; the previous configuration stays");
            else if (ss.lost) send_log(2, "snapshot configuration ignored: this engine can no longer be used");
            else {
                ss.config_set = true;
                ss.interval_ms = c.interval_ms;
                ss.verify = (c.flags & BTS_SS_VERIFY) != 0;
                ss.store = store, ss.tag = tag;
                apply_config();   // or at the load
            }
            continue;
        }
        if (type == BTS_MSG_RESTORE) {   // answered by RESTORED
            const auto t0 = std::chrono::steady_clock::now();
            auto us = [&] {
                return static_cast<uint32_t>(std::min(
                    std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(), 4.0e9));
            };
            bts_msg_restore r{};
            if (msg.size() >= sizeof(r)) std::memcpy(&r, msg.data(), sizeof(r));
            if (!ss.capable) {   // changes nothing and locks nothing
                send_restored(BTS_RESTORE_REFUSED, us(), -1, 0, "this engine keeps no snapshots");
                continue;
            }
#ifndef BTS_NO_SNAPSHOTS
            bts_ss::engine_states *st = host ? host->states() : nullptr;
            if (!st) {
                ss.refused = true;
                send_restored(BTS_RESTORE_REFUSED, us(), -1, 0, "no level loaded");
                continue;
            }
            std::string file;
            const bool named = msg.size() >= sizeof(r) && field_text(r.file, file) && !file.empty() &&
                               file.find_first_of("/\\:") == std::string::npos;
            if (ss.lost || ended_error || !named || r.flags || r.reserved || ss.store.empty()) {
                const bool lost = ss.lost;
                ss.refused |= !lost;
                send_restored(lost ? BTS_RESTORE_LOST : BTS_RESTORE_REFUSED, us(), -1, 0,
                              lost ? "an earlier restore failed (" + ss.lost_reason + "); this engine can no longer be used"
                              : ended_error ? std::string("the last run ended with an error; this engine cannot restore")
                              : msg.size() < sizeof(r) ? "short RESTORE: " + std::to_string(msg.size()) + " bytes, want " +
                                                             std::to_string(sizeof(r))
                              : !named ? std::string("the RESTORE names no file of the store")
                              : ss.store.empty() ? std::string("no store folder was configured")
                                                 : "unknown restore flags " + std::to_string(r.flags) + "/" +
                                                       std::to_string(r.reserved));
                continue;
            }
            // An engine without its first state plays the input from where it is until it has one (the level's
            // first frames), publishing them as a run would.
            if (!st->has_first_state() && !ended) {
                const run_result pre = run(
                    *host, 0, -1, sr_tail,
                    [&](int64_t f, bts_input_frame &in) {
                        if (st->has_first_state() || f >= r.frame) return 0;
                        return shm.read(f, in) > 0 ? 1 : 0;
                    },
                    [&](const bts_trace_record &rec) {
                        if (host->take_new_level() && export_level)
                            studio_ipc::send(BTS_MSG_LEVEL, host->level_blob().data(),
                                             static_cast<uint32_t>(host->level_blob().size()));
                        return shm.write(rec) && shm.flush(host->events());
                    });
                if (pre.end_reason == BTS_END_ERROR) ended = ended_error = true;
            }
            if (!st->has_first_state()) {
                ss.refused = true;
                send_restored(BTS_RESTORE_REFUSED, us(), -1, 0,
                              "the level had not started before the snapshot's frame, so this engine has no first state");
                continue;
            }
            bts_ss::restore_info ri = st->restore_file(ss.store + "/" + file);
            if (ri.ok && ri.frame != r.frame) {   // the file is not the state the core asked for: the world is there now
                ri.ok = false, ri.lost = true;
                ri.reason = "the file holds the state of frame " + std::to_string(ri.frame) + ", not of frame " +
                            std::to_string(r.frame);
            }
            if (ri.ok && !shm.rewind(ri.frame, host->events())) {   // cannot happen: the block holds the record's input
                ri.ok = false, ri.lost = true;
                ri.reason = "the shared block cannot hold the state's records and events";
            }
            if (ri.ok) {
                ss.refused = false;
                ended = false;
                if (g_studio_pictures.restored) g_studio_pictures.restored(ri.frame);
                send_restored(BTS_RESTORE_OK, us(), ri.frame, host->events().size(), "");
                send_log(0, "studio-host: restored the state of frame " + std::to_string(ri.frame));
            } else if (ri.lost) {
                ss.lost = true;
                ss.lost_reason = ri.reason;
                send_restored(BTS_RESTORE_LOST, us(), -1, 0, ri.reason);
                send_log(3, "studio-host: a snapshot restore failed (" + ri.reason + "); this engine can no longer be used");
            } else {
                ss.refused = true;
                send_restored(BTS_RESTORE_REFUSED, us(), -1, 0, ri.reason);
                send_log(1, "studio-host: restore refused: " + ri.reason);
            }
#endif
            continue;
        }
        if (type != BTS_MSG_RUN) {
            send_log(2, "unknown message type " + std::to_string(type) + " ignored");
            continue;
        }
        if (msg.size() < sizeof(bts_msg_run)) {   // a DONE with the error; the run id is unknown, so 0
            bts_msg_done d{};
            d.end_reason = BTS_END_ERROR;
            d.finish_frame = -1;
            d.sr_ms = -1;
            std::snprintf(d.error, sizeof(d.error), "short RUN: %zu bytes, want %zu", msg.size(), sizeof(bts_msg_run));
            studio_ipc::send(BTS_MSG_DONE, &d, sizeof(d));
            continue;
        }
        bts_msg_run req;
        std::memcpy(&req, msg.data(), sizeof(req));
        run_result r;
        bool bye = false;
        if (!host || ended || ss.lost || ss.refused) {   // refused: the engine and this run's state do not change
            r.end_reason = BTS_END_ERROR;
            r.error = !host ? "no level loaded"
                      : ss.lost ? "a snapshot restore failed (" + ss.lost_reason + "); this engine can no longer be used"
                      : ss.refused ? "a restore was refused; this engine plays again only after a restore succeeds"
                                   : "the level has ended";
        } else {
            // A CANCEL or BYE on the stream, or the block's cancel_run_id, stops the run at the next frame boundary.
            auto stop = [&]() {
                if (shm.cancelled(req.run_id)) return true;
                uint32_t t = 0;
                std::vector<uint8_t> m;
                const int got = studio_ipc::receive(t, m, false);
                if (got < 0 || t == BTS_MSG_BYE) bye = true;
                bts_msg_cancel c{};
                if (got > 0 && t == BTS_MSG_CANCEL && m.size() >= sizeof(c)) std::memcpy(&c, m.data(), sizeof(c));
                return bye || (got > 0 && t == BTS_MSG_CANCEL && c.run_id == req.run_id);
            };
            r = run(
                *host, req.run_flags, req.end_frame, sr_tail,
                [&](int64_t f, bts_input_frame &in) {
                    for (;;) {
                        if (stop()) return -1;
                        const int got = shm.read(f, in);
                        if (got > 0) return 1;
                        if (got == 0 && !(req.run_flags & BTS_RUN_WAIT_FOR_INPUT)) return 0;
                        if (g_studio_pictures.waiting) g_studio_pictures.waiting();
                        studio_ipc::sleep_ms(1);
                    }
                },
                [&](const bts_trace_record &rec) {
                    if (host->take_new_level() && export_level)
                        studio_ipc::send(BTS_MSG_LEVEL, host->level_blob().data(),
                                         static_cast<uint32_t>(host->level_blob().size()));
                    return shm.write(rec) && shm.flush(host->events());
                });
            if (!shm.flush(host->events()) && r.end_reason != BTS_END_ERROR) {
                r.end_reason = BTS_END_ERROR;
                r.error = "the event area is full";
            }
            ended = r.end_reason == BTS_END_FINISH || r.end_reason == BTS_END_GAMEOVER || r.end_reason == BTS_END_ERROR;
            ended_error = r.end_reason == BTS_END_ERROR;
        }
        bts_msg_done d;
        if (host) fill_done(d, *host, req.run_id, r);
        else {
            d = bts_msg_done{};
            d.run_id = req.run_id;
            d.end_reason = r.end_reason;
            d.finish_frame = -1;
            d.sr_ms = -1;
            std::snprintf(d.error, sizeof(d.error), "%s", r.error.c_str());
        }
        studio_ipc::send(BTS_MSG_DONE, &d, sizeof(d));
        if (bye) break;
    }
    // A lost engine's world is undefined: it is left as it is (no teardown of physics objects that may be half made).
    // The 2002 DLL crashes when it is taken down.
    if (ss.lost || use_2002(a)) (void)host.release();
    return 0;
}
}  // namespace

studio_pictures g_studio_pictures;

std::vector<char *> studio_host_take_options(int argc, char **argv, studio_host_args &host) {
    std::vector<char *> rest{argv[0]};
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (arg == "--batch") host.batch = true;
        else if (arg == "--pair-menu") host.pair_menu = true;
        else if (arg == "--pair" && i + 2 < argc) {
            host.pair_level = std::atoi(argv[++i]);
            host.pair_tas = argv[++i];
        }
        else if (arg == "--stop-at-gameover") host.stop_at_gameover = true;
        else if (arg == "--out" && has_value) host.out_dir = argv[++i];
        else if (arg == "--trace-text" && has_value) host.trace_text = argv[++i];
        else if (arg == "--pipe" && has_value) host.pipe = argv[++i];
        else if (arg == "--shm" && has_value) host.shm = argv[++i];
        else if (arg == "--physics" && has_value) host.physics = argv[++i];
        else if (arg == "--screen-modes" && has_value) host.screen_modes = std::atoi(argv[++i]);
        else if (arg == "--no-extra-x87") host.extra_x87 = false;
        else if (arg == "--no-default-mat") host.default_mat = false;
        else if (arg == "--snapshots" && has_value) host.snapshot_ms = std::atof(argv[++i]);
        else if (arg == "--snapshot-system" && has_value) host.ss_system = argv[++i];
        else if (arg == "--ss-gate" && has_value) host.ss_gate = true, host.ss_seed = std::strtoul(argv[++i], nullptr, 10);
        else if (arg == "--ss-states" && has_value) host.ss_states = argv[++i];
        else if (arg == "--ss-cold" && has_value) host.ss_cold = std::atoi(argv[++i]);
        else if (arg == "--ss-export" && has_value) host.ss_export = studio_ipc::native_to_utf8(argv[++i]);
        else if (arg == "--ss-census" && has_value) host.ss_census = studio_ipc::native_to_utf8(argv[++i]);
        else if (arg == "--ss-cold-import" && has_value) host.ss_cold_import = studio_ipc::native_to_utf8(argv[++i]);
        else if (arg == "--ss-cold-frame" && has_value) host.ss_cold_frame = std::atoll(argv[++i]);
        else if (arg == "--ss-capture-at" && has_value) host.ss_capture_at = std::atoll(argv[++i]);
        else if (arg == "--ss-witness") host.ss_witness = true;
        else if (arg == "--ss-omit" && has_value) host.ss_omit = argv[++i];
        else if (arg == "--ss-corrupt") host.ss_corrupt = true;
        else if (arg == "--ss-pictures") host.ss_pictures = true;
        else if (arg == "--ss-keep-render" && has_value) host.ss_keep_render = argv[++i];
        else if (arg == "--snapshot-budget" && has_value) host.ss_budget_mb = std::atof(argv[++i]);
        else if (arg == "--ss-dump" && has_value) host.ss_dump = std::atoll(argv[++i]);
        else if (arg == "--ss-test" && has_value) host.ss_test = argv[++i];
        else if (arg == "--ss-edit" && has_value) host.ss_edit = argv[++i];
        else if (arg == "--ss-edit-from" && has_value) host.ss_edit_from = std::atoll(argv[++i]);
        else if (arg == "--ss-edit-stale" && has_value) host.ss_edit_stale = argv[++i];
        else if (arg == "--ss-keep-stale") host.ss_keep_stale = true;
        else if (arg == "--rand-selftest") host.rand_selftest = true;
#ifdef BTS_CK2_REFERENCE
        else if (arg == "--script-image" && has_value) host.script_image = argv[++i];
#endif
        else if (arg == "--script-profile" && has_value) host.script_profile = argv[++i];
        else if (arg == "--kernels") host.kernels = 1;
        else if (arg == "--no-kernels") host.kernels = 0;
        else if (arg == "--kernels-check" && has_value) host.kernels_check = std::strtoul(argv[++i], nullptr, 10);
        else if (arg == "--view-update" && has_value) host.view_update = argv[++i];
        else if (arg == "--needs" && has_value) host.declared = argv[++i];
        else if (arg == "--modules" && has_value)   // absolute before the load, as --hull-store
            host.modules.push_back(std::filesystem::absolute(studio_ipc::utf8_path(studio_ipc::native_to_utf8(argv[++i]))));
        else if (arg == "--modules-late" && has_value)
            host.modules_late.push_back(std::filesystem::absolute(studio_ipc::utf8_path(studio_ipc::native_to_utf8(argv[++i]))));
        else if (arg == "--modules-at" && i + 2 < argc) {
            host.modules_at_tick = std::strtoull(argv[++i], nullptr, 10);
            host.modules_at = std::filesystem::absolute(studio_ipc::utf8_path(studio_ipc::native_to_utf8(argv[++i])));
        }
        else if (arg == "--print-modules" && has_value)
            host.print_modules = std::filesystem::absolute(studio_ipc::utf8_path(studio_ipc::native_to_utf8(argv[++i])));
        else if (arg == "--interpret") host.interpret = true;
        else if (arg == "--interpret-only") host.interpret_only = true;
        else if (arg == "--leave-every" && has_value) host.leave_every = std::strtoul(argv[++i], nullptr, 10);
        else if (arg == "--fault-every" && has_value) host.fault_every = std::strtoul(argv[++i], nullptr, 10);
        else if (arg == "--edit-every" && has_value) host.edit_every = std::strtoul(argv[++i], nullptr, 10);
        else if (arg == "--trace") host.trace = true;
        else if (arg == "--end-after-flush") host.end_after_flush = true;
        else if (arg == "--activity-log") host.activity_log = true;
        else if (arg == "--dump-objects") host.dump_objects = true;
        else if (arg == "--hull-store" && has_value)   // absolute before the load: the engine changes into <root>/Bin
            host.hull_store = std::filesystem::absolute(studio_ipc::utf8_path(studio_ipc::native_to_utf8(argv[++i])));
        else if (arg == "--no-hull-store") host.no_hull_store = true;
        else if (arg == "--file-store" && has_value)
            host.file_store = std::filesystem::absolute(studio_ipc::utf8_path(studio_ipc::native_to_utf8(argv[++i])));
        else if (arg == "--map" && has_value) host.map = studio_ipc::native_to_utf8(argv[++i]);
        else rest.push_back(argv[i]);
    }
    return rest;
}

int studio_host_main(const studio_host_args &args) {
    // The engine changes into GAME/Bin while it loads: every path is made absolute first (the 2002 DLL's hash is
    // taken again for done.json). A crash dump goes to the output directory (batch) or to the core's scratch
    // directory, the working directory the core starts the engine in, never into the game copy.
    studio_host_args host = args;
    std::error_code ec;
    if (!host.root.empty()) host.root = std::filesystem::absolute(host.root, ec).string();
    if (!host.out_dir.empty()) host.out_dir = std::filesystem::absolute(host.out_dir, ec).string();
    if (host.modules.empty())
        if (const std::filesystem::path own = beside_program("CompiledBehaviors"); std::filesystem::is_directory(own, ec))
            host.modules.push_back(own);
    if (!host.map.empty()) {
        const auto u8 = std::filesystem::absolute(std::filesystem::u8path(host.map), ec).u8string();
        host.map.assign(u8.begin(), u8.end());
    }
    const std::filesystem::path dumps = host.batch && !host.out_dir.empty() ? std::filesystem::absolute(host.out_dir, ec)
                                                                            : std::filesystem::current_path(ec);
    bmmo::sim::set_crash_dump_dir(dumps.string().c_str());
    int rc = 2;
    const bool ss_asked = host.snapshot_ms != 0 || host.ss_gate || !host.ss_states.empty() || host.ss_capture_at >= 0 ||
                          host.ss_witness || !host.ss_omit.empty() || host.ss_corrupt || host.ss_budget_mb != 0 ||
                          host.ss_dump >= 0 || !host.ss_test.empty() || !host.ss_edit.empty() || host.ss_edit_from >= 0 ||
                          !host.ss_edit_stale.empty() || host.ss_keep_stale || host.ss_pictures ||
                          !host.ss_keep_render.empty() || host.ss_cold > 0 || !host.ss_cold_import.empty() ||
                          !host.ss_export.empty() || !host.ss_census.empty();
    if (host.ss_system.empty()) host.ss_system = kSnapshotSystem;
    const bool own_options = !host.ss_omit.empty() || host.ss_corrupt || host.ss_dump >= 0 || !host.ss_test.empty() ||
                             !host.ss_keep_render.empty() || host.ss_cold > 0 || !host.ss_cold_import.empty() ||
                             !host.ss_export.empty() || !host.ss_census.empty();
    const bool edit_args = host.ss_edit_from >= 0 || !host.ss_edit_stale.empty() || host.ss_keep_stale;
    // IPC mode takes --ss-test alone (its states come from the core's configuration)
    const bool ss_batch_only = ss_asked && !(host.ss_test.size() && host.snapshot_ms == 0 && !host.ss_gate &&
                                             host.ss_states.empty() && host.ss_capture_at < 0 && !host.ss_witness &&
                                             host.ss_omit.empty() && !host.ss_corrupt && host.ss_budget_mb == 0 &&
                                             host.ss_dump < 0 && host.ss_edit.empty() && !edit_args &&
                                             !host.ss_pictures && host.ss_keep_render.empty());
    std::string bad_part, bad_test, bad_render;
#ifndef BTS_NO_SNAPSHOTS
    for (const std::string &item : split_list(host.ss_omit))
        if (!bts_ss::ck_part_omittable(bts_ss::ck_part_of(item))) bad_part = item;
    bts_ss::test_spec_ok(host.ss_test, bad_test);
#endif
    for (const std::string &item : split_list(host.ss_keep_render))
        if (item != "groups" && item != "vertices" && item != "textures") bad_render = item;
    const std::optional<unsigned> needs = host.declared.empty() ? host_needs::ALL : host_needs::read(host.declared);
    if (needs) host.needs = host_needs::complete(*needs, log_line);
    if (host.view_update.empty()) {
        constexpr unsigned visible = host_needs::PICTURE | host_needs::CAMERA | host_needs::SOUND;
        host.view_update = (host.needs & visible) ? "on" : "off";
    }
    // Follow the camera and retain the particle bounds used for sprite culling.
    if (needs && !use_2002(host) && host.view_update == "on") {
        constexpr unsigned view = host_needs::CAMERA | host_needs::RANDOM;
        if ((host.needs & view) != view) {
            host.needs |= view;
            log("view update needs camera motion and particle bounds. Use --modules for %s",
                host_needs::text(host.needs).c_str());
        }
    }
    if (host.rand_selftest) rc = rand_selftest();
    else if (!bad_part.empty()) log("--ss-omit: %s is not a part a restore can leave out", bad_part.c_str());
    else if (!bad_test.empty()) log("--ss-test: %s", bad_test.c_str());
    else if (!bad_render.empty()) log("--ss-keep-render: %s is not groups, vertices or textures", bad_render.c_str());
    else if (ss_asked && !kHasSnapshots) log("--snapshots: this build keeps no snapshots");
    else if (host.ss_system != "studio" && (host.ss_system != "shared" || !kSharedSnapshots))
        log("--snapshot-system %s: this build has %s", host.ss_system.c_str(), kSharedSnapshots ? "shared and studio" : "studio only");
    else if (own_options && host.ss_system == "shared") log("these options are for --snapshot-system studio");
#ifdef BTS_CK2_REFERENCE
    else if (needs && host.needs && host.needs != host_needs::ALL && host.needs != (host_needs::CAMERA | host_needs::RANDOM))
        log("--needs %s: the CK2 reference takes client, timeline or replay", host.declared.c_str());
    else if (!host.script_image.empty() && host.script_image != "on" && host.script_image != "check")
        log("--script-image is on or check");
    else if (!host.script_image.empty() && !host.batch) log("--script-image is a batch option");
    else if (!host.ss_cold_import.empty() || !host.ss_census.empty())
        log("CK2 exports are for state comparisons only");
#else
    else if (!host.ss_cold_import.empty() || !host.ss_export.empty() || !host.ss_census.empty())
        log("--ss-export, --ss-cold-import and --ss-census: a state of this player has no written form yet");
#endif
    else if (ss_batch_only && !host.batch) log("--snapshots and --ss-* are batch options (IPC mode takes --ss-test alone)");
    else if (ss_asked && host.batch && !(host.snapshot_ms > 0)) log("the snapshot options need --snapshots MS (MS > 0)");
    else if (host.ss_pictures && !host.ss_gate) log("--ss-pictures is an option of --ss-gate");
    else if (host.ss_pictures && !g_studio_pictures.available)
        log("--ss-pictures needs the render build drawing a picture list (--render WxH --view-frames LIST)");
    else if (host.ss_budget_mb < 0) log("--snapshot-budget is a number of megabytes (0: no bound)");
    else if (edit_args && host.ss_edit.empty()) log("--ss-edit-from, --ss-edit-stale and --ss-keep-stale need --ss-edit RAW");
    else if (!host.ss_edit.empty() && (host.ss_gate || !host.trace_text.empty()))
        log("--ss-edit runs alone: not with --ss-gate or --trace-text");
    else if (ss_asked && use_2002(host)) log("--snapshots: the 2002 physics keeps no snapshots");
    else if (!host.script_profile.empty() && host.script_profile != "total" && host.script_profile != "scripts" &&
             host.script_profile != "runs")
        log("--script-profile is total, scripts or runs");
    else if (!host.script_profile.empty() && !host.batch) log("--script-profile is a batch option");
    else if (!needs) log("--needs %s: not a set of needs (picture, sound, camera, random, joined by +; or the word nothing)", host.declared.c_str());
    else if (host.view_update != "on" && host.view_update != "off") log("--view-update expects on or off");
    else if (!args.view_update.empty() && !host.batch) log("--view-update is a batch option");
    else if (!host.declared.empty() && !host.batch) log("--needs is a batch option");
    else if (!(host.needs & host_needs::RANDOM) && host.orig_random)
        log("--needs %s: not with --tas-orig-random, where the ball's pieces fly by the shared random sequence", host.declared.c_str());
    else if (host.trace && !host.batch) log("--trace is a batch option");
    else if (host.end_after_flush && !host.batch) log("--end-after-flush is a batch option");
    else if (host.activity_log && !host.batch) log("--activity-log is a batch option");
    else if (host.dump_objects && !host.batch) log("--dump-objects is a batch option");
    else if (host.kernels_check && (!host.batch || !use_kernels(host))) log("--kernels-check is a batch option, with the kernels on");
    else if ((!host.modules_late.empty() || !host.modules_at.empty()) && !host.batch) log("--modules-late and --modules-at are batch options");
    else if ((host.leave_every || host.fault_every || host.edit_every) && !host.batch) log("--leave-every, --fault-every and --edit-every are batch options");
    else if (host.root.empty()) log("--root GAME is required");
    else if (!host.physics.empty() && host.physics != "source" && (host.physics != "2002" || !kHas2002))
        log("--physics %s: this build has %s", host.physics.c_str(), kHas2002 ? "2002 and source" : "source only");
    else if (host.screen_modes == 0 || host.screen_modes > kMaxScreenModes)
        log("--screen-modes is 1..%d", kMaxScreenModes);
    else if (host.pair_menu || !host.pair_tas.empty()) {
        if (!host.batch || ss_asked || use_2002(host) || !host.map.empty() || host.tas.empty() ||
            host.level <= 0 || host.out_dir.empty() || (host.pair_menu ? !host.pair_tas.empty() : host.pair_level <= 0))
            log("pair check needs a source-physics batch, two level inputs or a menu, and no snapshots");
        else {
            std::string error;
            host.out_dir = std::filesystem::absolute(host.out_dir).string();
            rc = play_pair(host, error) ? 0 : 1;
            if (rc) log("pair: %s", error.c_str());
        }
    }
    else if (host.batch) rc = run_batch(host);
    else if (!host.pipe.empty() && !host.shm.empty()) rc = run_ipc(host);
    else log("give --batch or --pipe NAME --shm NAME");
    std::fflush(nullptr);
    std::_Exit(rc);   // one level per process: skip the engine teardown
}
