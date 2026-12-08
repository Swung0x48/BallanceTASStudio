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
#include "bts_proto.h"
#include "headless_engine.hpp"
#include "crash_report.hpp"
#include <bmmo_build_id.h>

#include "CKAll.h"
#include "CKIpionManager.h"
#include "InterfaceManager.h"
#include "ivp_environment.hxx"

#include <physics/physics_state.hpp>
#ifdef BTS_PHYS2002_HOST
#include "phys2002.h"
#endif

#include "../../BallanceMMOCommon/src/physics/physics_savestate_internal.hpp"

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
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

void ivp_srand(int seed);   // ivu_os_dep.cxx, as sim_tool.cpp declares it

namespace {
using bmmo::sim::headless_engine;

constexpr uint32_t kNoName = 0xFFFFFFFFu;
constexpr int kDefaultSrTail = 32;
#ifdef BTS_PHYS2002_HOST
constexpr bool kHas2002 = true;
#else
constexpr bool kHas2002 = false;
#endif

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
    bool extra_x87, default_mat;
};
constexpr int kMaxScreenModes = 1024;

uint8_t ball_type_of(const char *name) {
    if (!name) return BTS_BALL_OTHER;
    if (!std::strcmp(name, "Ball_Wood")) return BTS_BALL_WOOD;
    if (!std::strcmp(name, "Ball_Stone")) return BTS_BALL_STONE;
    if (!std::strcmp(name, "Ball_Paper")) return BTS_BALL_PAPER;
    return BTS_BALL_OTHER;
}

// An object cell: an object column holds the CK id, a parameter column a parameter whose value is the id.
CKObject *object_cell(CKContext *ctx, CKDataArray *a, int row, int col) {
    if (a->GetColumnType(col) == CKARRAYTYPE_OBJECT) return a->GetElementObject(row, col);
    CK_ID id = 0;
    return a->GetElementValue(row, col, &id) ? ctx->GetObject(id) : nullptr;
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

class Host {
public:
    explicit Host(const studio_host_args &args) : args_(args) {}

    // Boot to the main menu, apply the legacy edit, load the level and run the hidden offset ticks (run_tas).
    bool load(const frame_scheme &s, std::string &error);
    // Plays one input frame; fills rec and appends the frame's events to events().
    bool play(const bts_input_frame &in, bts_trace_record &rec, std::string &error);
    // One frame of the SR tail after LevelFinish: the last delta, no keys, no trace record.
    bool tail_frame(std::string &error);

    std::vector<uint8_t> &events() { return events_; }
    const std::vector<uint8_t> &level_blob() const { return level_; }
    // True once, after the frame whose end completed the level blob.
    bool take_new_level() { return std::exchange(level_new_, false); }
    int64_t frames() const { return frame_; }
    int64_t finish_frame() const { return finish_index_ < 0 ? -1 : finish_index_ + 1; }
    bool finished() const { return finish_index_ >= 0; }
    bool game_over() const { return game_over_; }
    bool sr_running() const { return sr_running_; }
    double sr() const { return sr_started_ ? sr_ : -1.0; }
    uint64_t hash() const { return hash_; }
    const std::string &ball_name() const { return ball_name_; }
    double boot_seconds() const { return boot_seconds_; }
    // What the load did, read back so that a run shows a switch took effect: the rows TT List ScreenModes wrote, and
    // whether the render manager's Default Mat exists.
    int screen_mode_rows() const { return screen_mode_rows_; }
    bool default_mat_present() const { return default_mat_present_; }
    // Where the host's and the engine's log lines go besides stderr (IPC: BTS_MSG_LOG to the core).
    void set_sink(std::function<void(int32_t, const std::string &)> sink) { sink_ = std::move(sink); }

private:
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

    const studio_host_args &args_;
    std::function<void(int32_t, const std::string &)> sink_;
    frame_scheme scheme_{};
    std::unique_ptr<headless_engine> engine_;
    CKContext *ctx_ = nullptr;
    CKIpionManager *phys_ = nullptr;   // the source physics' manager; null with the 2002 DLL
    bool p2002_ = false;               // the 2002 DLL runs the physics
    int codes_[6] = {CKKEY_UP, CKKEY_DOWN, CKKEY_LEFT, CKKEY_RIGHT, CKKEY_LSHIFT, CKKEY_SPACE};
    double boot_seconds_ = 0;
    int screen_mode_rows_ = -1;
    bool default_mat_present_ = false;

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
    std::unordered_map<CK_ID, uint32_t> name_of_;
    std::unordered_map<CK_ID, uint8_t> kind_of_;
    std::unordered_set<const void *> entities_;   // live_entity's 3D entities, made again when their count changes
    int entity_count_ = -1;
    // followers()'s score ball objects by instance: ids (0 where the object is missing) and the names they had. A
    // cache of the scene, made again from the scene alone (followers()).
    struct score_ball {
        CK_ID ball[7] = {};
        std::string name[7];
    };
    std::vector<score_ball> score_balls_;
    int score_entities_ = -1;   // the 3D entity count they were found at
};

CKObject *Host::cached(CK_ID &id, const char *name, CK_CLASSID cid) {
    if (id)
        if (CKObject *o = ctx_->GetObject(id)) return o;
    CKObject *o = ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(name), cid, nullptr);
    id = o ? o->GetID() : 0;
    return o;
}

int Host::cell(CK_ID &id, const char *name, int row, int col) {
    int value = 0;
    if (CKDataArray *a = array(id, name))
        if (row < a->GetRowCount() && col < a->GetColumnCount()) a->GetElementValue(row, col, &value);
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
    if (all.Size() != entity_count_) {
        entities_.clear();
        for (int k = 0; k < all.Size(); ++k) entities_.insert(all[k]);
        entity_count_ = all.Size();
    }
    return entities_.count(p) ? static_cast<CK3dEntity *>(const_cast<void *>(p)) : nullptr;
}

uint32_t Host::name_index(CKObject *o) {
    if (!o) return kNoName;
    auto it = name_of_.find(o->GetID());
    if (it != name_of_.end()) return it->second;
    uint32_t index = kNoName;
    if (o->GetName()) {
        auto n = name_index_.find(o->GetName());
        if (n != name_index_.end()) index = n->second;
    }
    if (!level_.empty()) name_of_.emplace(o->GetID(), index);   // before the table exists nothing is final
    return index;
}

// The partner's kind from the level's physics groups (Ballrain docs/state-spec.md: Phys_Floors, Phys_FloorRails,
// Phys_FloorStopper) and from the names of the gameplay objects.
uint8_t Host::contact_kind(CK3dEntity *e) {
    if (!e) return BTS_CONTACT_UNKNOWN;
    auto it = kind_of_.find(e->GetID());
    if (it != kind_of_.end()) return it->second;
    auto in = [&](CK_ID &id, const char *group) {
        auto *g = static_cast<CKGroup *>(cached(id, group, CKCID_GROUP));
        return g && e->IsInGroup(g);
    };
    const char *n = e->GetName();
    uint8_t kind = BTS_CONTACT_UNKNOWN;
    if (in(floors_id_, "Phys_Floors")) kind = BTS_CONTACT_FLOOR;
    else if (in(rails_id_, "Phys_FloorRails")) kind = BTS_CONTACT_RAIL;
    else if (in(stoppers_id_, "Phys_FloorStopper")) kind = BTS_CONTACT_STOPPER;
    else if (n && std::strstr(n, "Modul")) kind = BTS_CONTACT_MODULE;   // P_Modul_*, and Modul17_* parts
    else if (starts_with(n, "Ball_") || starts_with(n, "P_Ball_")) kind = BTS_CONTACT_BALL;
    else if (starts_with(n, "P_Box")) kind = BTS_CONTACT_WOOD;
    if (floors_id_) kind_of_.emplace(e->GetID(), kind);   // the level's groups exist: the answer is final
    return kind;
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

bool Host::load(const frame_scheme &s, std::string &error) {
    scheme_ = s;
    const auto t0 = std::chrono::steady_clock::now();
    bmmo::sim::engine_options options;
    options.game_root = args_.root;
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
    engine_ = headless_engine::create(options, error);
    if (!engine_) return false;
#ifdef BTS_PHYS2002_HOST
    p2002_ = bts::phys2002::loaded();
#endif
    if (use_2002(args_) != p2002_) {
        error = "the 2002 physics_RT.dll was selected but is not loaded";
        return false;
    }
    // CKStartUp seeds the CRT rand() with time(); the ball does not depend on it (plain SimTool passes the reference
    // gate with any seed), but the decorations do: a fixed seed makes every field repeatable (design 8.1, step 6).
    std::srand(1);
    if (!engine_->load_composition(error)) return false;
    ctx_ = engine_->context();
    // run_tas from here on. With the 2002 DLL no BMMO script patch runs: its blocks would reach the source manager
    // (Ballrain's hl-win recipe).
    engine_->set_random_patch(!s.orig_random && !p2002_);
    for (int i = 0; i < s.boot_ticks; ++i)
        if (!engine_->tick(error)) return false;
    if (s.legacy && args_.legacy_edit) args_.legacy_edit(*engine_);
    engine_->set_reset_precision_on_load(s.reset_precision);
    if (!engine_->load_level(s.level, error)) return false;
    for (int i = 0; i < s.offset; ++i)
        if (!engine_->tick(error)) return false;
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
    if (!p2002_ && (!env || !env->bmmo_ball_order_key)) {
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
    boot_seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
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
    ivp_srand(static_cast<int>(scheme_.seed));
    if (!bmmo::physics::set_clock_state(phys_, clock, error)) return false;
    phys_->m_DeltaTime = delta;
    return true;
}

bool Host::play(const bts_input_frame &in, bts_trace_record &rec, std::string &error) {
    if (frame_ == scheme_.reset_frame) {
        if (!reset_clock(error)) return false;
        clock_reset_ = true;
        psi_before_ = 0;
    }
    tick_inputs(in.delta_ms, in.keys);
    if (!engine_->tick(error)) return false;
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
    if (!engine_->tick(error)) return false;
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
            if (source) source->GetValue(&value);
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
        case M_START_LEVEL: event(BTS_EV_LEVEL_START, scheme_.level); break;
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
        case M_CAMNAV_ON: event(BTS_EV_CAMNAV, 1); break;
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
    r.sector = cell(ingame_id_, "IngameParameter", 0, 1);
    r.points = cell(energy_id_, "Energy", 0, 0);
    r.lives = cell(energy_id_, "Energy", 0, 1);
    r.life_bonus = cell(energy_id_, "Energy", 0, 5);
    r.followers = followers();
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
        if (read_ivp(ball, r)) {
            flags |= BTS_TF_IVP;
            if (r.contact_total == 0) flags |= BTS_TF_AIRBORNE;
        }
    }
    if (auto *cam = CK3dEntity::Cast(cached(cam_id_, "InGameCam", CKCID_3DENTITY))) {
        flags |= BTS_TF_CAMERA;
        const VxMatrix &m = cam->GetWorldMatrix();
        for (int k = 0; k < 3; ++k) {
            r.camera_pos[k] = m[3][k];
            r.camera_dir[k] = m[2][k];
        }
        // InGameCam is a target camera: only Render() turns it to its target (render-spike 3.3), so its own z axis is
        // stale in an engine that does not draw. The direction to the target is what Render() turns it to, and the
        // logic moves the target, so every engine records the same value. Read only: nothing is turned here.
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
            IVP_Synapse_Friction *s0 = &IVP_BMMO_State::cp_synapse(*cp, 0), *s1 = &IVP_BMMO_State::cp_synapse(*cp, 1);
            IVP_Synapse_Friction *other = s == s0 ? s1 : s == s1 ? s0 : nullptr;
            auto *partner = other ? static_cast<CK3dEntity *>(other->get_object()->client_data) : nullptr;
            const IVP_U_Float_Point &n = IVP_BMMO_State::cp_normal_ws(*cp);
            const IVP_U_Float_Point &p = IVP_BMMO_State::cp_contact_ws(*cp);
            float normal[3], point[3];
            for (int k = 0; k < 3; ++k) {
                normal[k] = static_cast<float>(n.k[k]);
                point[k] = static_cast<float>(p.k[k]);
            }
            store_contact(r.contacts[total], centre, partner, normal, point, IVP_BMMO_State::cp_pressure(*cp),
                          IVP_BMMO_State::cp_gap(*cp));
            r.contact_count = static_cast<uint8_t>(total + 1);
        }
        ++total;
        IVP_Synapse_Friction *next = s->get_next();
        if (next == s || next == head) break;
        s = next;
    }
    r.contact_total = static_cast<uint8_t>(std::min<uint32_t>(total, 255));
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
    auto add_mesh = [&](CK3dEntity *e, uint32_t mesh_class) {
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
            Vx3DMultiplyMatrixVector(&world, m, &local);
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
            ph->GetElementValue(r, 0, &sector);
            ph->GetElementStringValue(r, 1, type, sizeof(type));
            ph->GetElementValue(r, 2, &m);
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
            cp->GetElementValue(r, 0, &m);
            CKObject *o = object_cell(ctx_, cp, r, 1);
            add_object(o && o->GetName() ? o->GetName() : "Checkpoint", BTS_OBJ_CHECKPOINT, r + 2, m,
                       CK3dEntity::Cast(o));
        }
    if (CKDataArray *rp = engine_->data_array("ResetPoints"))
        for (int r = 0; r < rp->GetRowCount(); ++r) {
            VxMatrix m;
            rp->GetElementValue(r, 0, &m);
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
    name_of_.clear();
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
                        a.extra_x87,   a.default_mat};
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

int run_batch(const studio_host_args &a) {
    std::vector<bts_input_frame> frames;
    if (FILE *f = std::fopen(a.tas.c_str(), "rb")) {
        bts_input_frame in;
        while (std::fread(&in, sizeof(in), 1, f) == 1) frames.push_back(in);
        std::fclose(f);
    }
    if (frames.empty() || a.level <= 0 || a.out_dir.empty()) {
        log("--batch needs --tas RAW (frames), --level N and --out DIR");
        return 2;
    }
    // Absolute before the load: the engine changes into <root>/Bin.
    const std::filesystem::path out = std::filesystem::absolute(a.out_dir);
    const std::string trace_text = a.trace_text.empty() ? "" : std::filesystem::absolute(a.trace_text).string();
    std::filesystem::create_directories(out);
    Host host(a);
    std::string error;
    if (!host.load(scheme_from(a), error)) {
        log("load: %s", error.c_str());
        return 1;
    }
    FILE *text = trace_text.empty() ? nullptr : std::fopen(trace_text.c_str(), "w");
    std::vector<bts_trace_record> records;
    records.reserve(frames.size());
    const uint32_t flags = BTS_RUN_STOP_AT_FINISH | (a.stop_at_gameover ? BTS_RUN_STOP_AT_GAMEOVER : 0u);
    const auto t0 = std::chrono::steady_clock::now();
    const run_result r = run(
        host, flags, -1, kDefaultSrTail,
        [&](int64_t f, bts_input_frame &in) {
            if (f >= static_cast<int64_t>(frames.size())) return 0;
            in = frames[static_cast<size_t>(f)];
            return 1;
        },
        [&](const bts_trace_record &rec) {
            records.push_back(rec);
            if (text && (rec.flags & BTS_TF_BALL)) {   // SimTool --tas-trace's line, from the record
                std::fprintf(text, "%lld %s", static_cast<long long>(rec.frame + 1), host.ball_name().c_str());
                for (float v : rec.ball_matrix) std::fprintf(text, " %.9g", v);
                std::fputc('\n', text);
            }
            return true;
        });
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (text) std::fclose(text);
    trace_file_header th{{'B', 'T', 'S', 'T', 'R', 'A', 'C', 'E'}, 1, BTS_TRACE_RECORD_VERSION,
                         sizeof(bts_trace_record), 0, records.size()};
    std::vector<uint8_t> trace(sizeof(th) + records.size() * sizeof(bts_trace_record));
    std::memcpy(trace.data(), &th, sizeof(th));
    if (!records.empty()) std::memcpy(trace.data() + sizeof(th), records.data(), records.size() * sizeof(bts_trace_record));
    bool ok = write_file(out / "trace.bin", trace.data(), trace.size());
    ok &= write_file(out / "events.bin", host.events().data(), host.events().size());
    ok &= write_file(out / "level.bin", host.level_blob().data(), host.level_blob().size());
    bts_msg_done d;
    fill_done(d, host, 0, r);
    std::string err;
    for (const char *c = d.error; *c; ++c) err += (*c == '"' || *c == '\\') ? ' ' : *c;
    auto tf = [](bool b) { return b ? "true" : "false"; };
    char json[1536];
    std::snprintf(json, sizeof(json),
                  "{\n \"run_id\": %u,\n \"end_reason\": %d,\n \"frames_played\": %lld,\n \"finish_frame\": %lld,\n"
                  " \"sr_ms\": %.17g,\n \"trace_hash\": \"%016llx\",\n \"error\": \"%s\",\n \"sr_at_finish\": %.17g,\n"
                  " \"sr_tail_frames\": %d,\n \"boot_seconds\": %.3f,\n \"run_seconds\": %.3f,\n \"frames_per_second\": %.1f,\n"
                  " \"physics\": \"%s\",\n \"physics_sha256\": \"%s\",\n"
                  " \"quirks\": {\"legacy_edit\": %s, \"reset_precision\": %s, \"orig_random\": %s, \"extra_x87\": %s,"
                  " \"default_mat\": %s, \"screen_modes\": %d},\n"
                  " \"screen_mode_rows\": %d,\n \"default_mat_present\": %s\n}\n",
                  d.run_id, d.end_reason, static_cast<long long>(d.frames_played),
                  static_cast<long long>(d.finish_frame), d.sr_ms, static_cast<unsigned long long>(d.trace_hash),
                  err.c_str(), r.sr_at_finish, r.tail_frames, host.boot_seconds(), secs,
                  secs > 0 ? static_cast<double>(d.frames_played) / secs : 0.0, use_2002(a) ? "2002" : "source",
                  physics_sha256(a).c_str(), tf(a.legacy), tf(a.reset_precision), tf(a.orig_random), tf(a.extra_x87),
                  tf(a.default_mat), a.screen_modes, host.screen_mode_rows(), tf(host.default_mat_present()));
    ok &= write_file(out / "done.json", json, std::strlen(json));
    log("end %d at frame %lld, finish %lld, SR %.17g, %.0f frames/s", d.end_reason,
        static_cast<long long>(d.frames_played), static_cast<long long>(d.finish_frame), d.sr_ms,
        secs > 0 ? static_cast<double>(d.frames_played) / secs : 0.0);
    if (!ok) log("cannot write the outputs in %s", a.out_dir.c_str());
    return ok && r.end_reason != BTS_END_ERROR ? 0 : 1;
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

int run_ipc(const studio_host_args &a) {
    std::string error;
    if (!studio_ipc::connect(a.pipe, error)) {
        log("%s", error.c_str());
        return 2;
    }
    shared_block shm;
    const bool shm_ok = shm.open(a.shm, error);
    bts_msg_hello hello{};
    hello.proto_version = BTS_PROTO_VERSION;
    hello.engine_flags = use_2002(a) ? BTS_ENGINE_PHYS2002 : BTS_ENGINE_X87_SOFT;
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
    uint32_t sr_tail = kDefaultSrTail;
    bool export_level = false;
    bool ended = false;   // the level finished, ended in an error, or the run reached its stop condition
    std::vector<uint8_t> msg;
    uint32_t type = 0;
    while (studio_ipc::receive(type, msg, true) > 0) {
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
            s.screen_modes = l.screen_modes < 0 ? -1 : l.screen_modes;
            const std::string order(l.ball_order, strnlen(l.ball_order, sizeof(l.ball_order)));
            if (host) error = "one level per process: this engine has loaded one";
            else if (s.level < 1 || s.level > 13) error = "level " + std::to_string(s.level) + " is not 1..13";
            else if (l.load_flags & ~BTS_LOAD_KNOWN_FLAGS) error = "unknown load flags " + std::to_string(l.load_flags);
            else if (s.screen_modes == 0 || s.screen_modes > kMaxScreenModes)
                error = "screen_modes " + std::to_string(s.screen_modes) + " is not 1.." + std::to_string(kMaxScreenModes);
            else if (!order.empty() && order != "ckid") error = "ball order " + order + " is not supported (only ckid)";
            else {
                if (l.sr_tail_max) sr_tail = l.sr_tail_max;
                export_level = (l.load_flags & BTS_LOAD_EXPORT_LEVEL) != 0;
                host = std::make_unique<Host>(a);
                host->set_sink(send_log);
                if (!host->load(s, error)) host.reset();
                else error.clear();
            }
            // The level is not complete before frame ~23 (Host::level_complete), so LOADED carries no blob: LEVEL
            // follows during the first RUN, at the end of the frame that completed it (docs/engine.md).
            reply.ok = host && error.empty() ? 1 : 0;
            std::snprintf(reply.error, sizeof(reply.error), "%s", error.c_str());
            studio_ipc::send(BTS_MSG_LOADED, &reply, sizeof(reply));
            continue;
        }
        if (type == BTS_MSG_CANCEL) continue;   // outside a run: nothing to stop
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
        if (!host || ended) {
            r.end_reason = BTS_END_ERROR;
            r.error = host ? "the level has ended" : "no level loaded";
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
    return 0;
}
}  // namespace

std::vector<char *> studio_host_take_options(int argc, char **argv, studio_host_args &host) {
    std::vector<char *> rest{argv[0]};
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (arg == "--batch") host.batch = true;
        else if (arg == "--stop-at-gameover") host.stop_at_gameover = true;
        else if (arg == "--out" && has_value) host.out_dir = argv[++i];
        else if (arg == "--trace-text" && has_value) host.trace_text = argv[++i];
        else if (arg == "--pipe" && has_value) host.pipe = argv[++i];
        else if (arg == "--shm" && has_value) host.shm = argv[++i];
        else if (arg == "--physics" && has_value) host.physics = argv[++i];
        else if (arg == "--screen-modes" && has_value) host.screen_modes = std::atoi(argv[++i]);
        else if (arg == "--no-extra-x87") host.extra_x87 = false;
        else if (arg == "--no-default-mat") host.default_mat = false;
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
    const std::filesystem::path dumps = host.batch && !host.out_dir.empty() ? std::filesystem::absolute(host.out_dir, ec)
                                                                            : std::filesystem::current_path(ec);
    bmmo::sim::set_crash_dump_dir(dumps.string().c_str());
    int rc = 2;
    if (host.root.empty()) log("--root GAME is required");
    else if (!host.physics.empty() && host.physics != "source" && (host.physics != "2002" || !kHas2002))
        log("--physics %s: this build has %s", host.physics.c_str(), kHas2002 ? "2002 and source" : "source only");
    else if (host.screen_modes == 0 || host.screen_modes > kMaxScreenModes)
        log("--screen-modes is 1..%d", kMaxScreenModes);
    else if (host.batch) rc = run_batch(host);
    else if (!host.pipe.empty() && !host.shm.empty()) rc = run_ipc(host);
    else log("give --batch or --pipe NAME --shm NAME");
    std::fflush(nullptr);
    std::_Exit(rc);   // one level per process: skip the engine teardown
}
