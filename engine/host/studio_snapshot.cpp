// In-process snapshots of one engine (studio_snapshot.h).

#ifndef BTS_PHYS2002_HOST

#include "studio_snapshot.h"
#include "studio_host.h"
#include "studio_rand_state.h"
#include "headless_engine.hpp"

#include "CKAll.h"
#include "CKIpionManager.h"
#include "ivu_x87.hxx"
#include "ivp_compact_surface.hxx"
#include "ivp_surman_polygon.hxx"

#include <physics/physics_direct.hpp>
#include <physics/physics_savestate.hpp>
#include <physics/physics_state.hpp>
#include <session/session_host_world.hpp>
#include <game/script_replay.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_map>
#include <filesystem>
#include <fstream>

#include <unordered_set>
#include <iterator>

// PhysicsCollisionDetection.cpp (common patch 0009): a collision-detection block's listener as plain values.
struct BtsCollDetectionImage {
    int exists;
    CK_ID body;
    unsigned char time[16];
    float sleepAfterwards, minSpeed, maxSpeed;
    int collisionID;
};
void BtsCollDetectionGet(CKBehavior *beh, BtsCollDetectionImage *out);
bool BtsCollDetectionSet(CKBehavior *beh, const BtsCollDetectionImage *in);

// PhysicsContinuousContact.cpp (common patch 0009): a contact block's data and the contact manager's records.
#define BTS_CONTACT_GROUPS 32
struct BtsContactImage {
    int exists;
    CK_ID target;
    float timeDelayStart, timeDelayEnd;
    int groupOutputCount;
    int active[BTS_CONTACT_GROUPS];
    int number[BTS_CONTACT_GROUPS];
};
struct BtsContactRecord {
    unsigned char time[16];
    int index;
    CK_ID body;
};
void BtsContactGet(CKBehavior *beh, BtsContactImage *out);
bool BtsContactSet(CKBehavior *beh, const BtsContactImage *in);
int BtsContactRecordsGet(CKContext *context, BtsContactRecord *out, int max);
bool BtsContactRecordsSet(CKContext *context, const BtsContactRecord *in, int count);

// SetPhysicsSpring.cpp (common patch 0009): a spring block's spring as plain values.
struct BtsSpringImage {
    int exists;   // 1 a spring, 0 none, -1 an address whose spring went with its body
    CK_ID body[2];
    float objectPos[2][3];
    float corePos[2][3];
    float length, constant, damp, relPosDamp;
    int onlyStretch;
};
void BtsSpringGet(CKBehavior *beh, BtsSpringImage *out);
void BtsSpringRelease(CKBehavior *beh);
bool BtsSpringMake(CKBehavior *beh, const BtsSpringImage *in);

// headless_engine's tick count (a friend through common patch 0009): the render build numbers its frames from it.
class BtsHostAccess {
public:
    static uint64_t &ticks(bmmo::sim::headless_engine &e) { return e.ticks_; }
};

namespace bts_ss {

struct engine_states::birth {
    int64_t frame;
    bmmo::session::local_birth body;
};

struct state {
    int64_t frame = -1;
    bytes host;
    ck_state ck;
    // physics
    bytes blob;
    std::vector<bmmo_physics_callback> queue;
    std::vector<std::string> bodies;
    std::vector<std::pair<uint32_t, bmmo_physics_force_block>> forces;
    std::vector<std::pair<uint32_t, bmmo_physics_joint_image>> joints;
    std::vector<std::pair<uint32_t, uintptr_t>> handle_blocks;   // blocks holding a set POINTER local, with its value
    std::map<std::string, size_t> lifetimes;   // per body, the birth (index in the birth log) of its life at the state
    std::vector<std::pair<uint32_t, BtsCollDetectionImage>> listeners;   // collision-detection blocks
    std::vector<std::pair<uint32_t, BtsContactImage>> contacts;          // continuous-contact blocks
    std::vector<std::pair<uint32_t, BtsSpringImage>> springs;            // spring blocks
    std::vector<BtsContactRecord> contact_records;
    // The physics' named collision surfaces (CKIpionManager's cache, keyed by a Physicalize's surface name) present at
    // the state, by name: the FNV-1a of the compact surface's bytes (1: no compact surface). Sorted. Beside them the
    // bytes, shared between states (a restore builds a surface the cache has lost or replaced again from them).
    std::vector<std::pair<std::string, uint64_t>> surfaces;
    std::vector<std::shared_ptr<const bytes>> surface_bytes;
    bmmo_physics_globals globals{};
    IVP_X87_Control x87{};
    uint32_t rand_state = 0;
    uint64_t ticks = 0;
    size_t births = 0;   // the birth log's length at the state (the log is never cut: a restore forward needs it)
    double next_mark = 0;  // the game time of the next state after this one
    std::unique_ptr<ck_witness> witness;   // the gate's witness (--ss-witness), not part of what a restore writes
    // Read from a file: the addresses it holds (handle values) are another process's, its physics blob has no
    // environment identity, and its world's births came with it (the engine's own log becomes this at the restore).
    bool foreign = false;
    std::vector<engine_states::birth> birth_log;

    size_t physics_size() const {
        return queue.size() * sizeof(bmmo_physics_callback) + listeners.size() * sizeof(listeners[0]) +
               contacts.size() * sizeof(contacts[0]) + springs.size() * sizeof(springs[0]) + contact_records.size() * sizeof(BtsContactRecord) + forces.size() * sizeof(forces[0]) +
               joints.size() * sizeof(joints[0]) + handle_blocks.size() * 16 + lifetimes.size() * 40 + sizeof(globals) + 32 +
               surfaces.size() * 48 +
               [&] { size_t n = 0; for (auto &b : bodies) n += b.size() + 1; return n; }();
    }
};

namespace {
const CKGUID kTTExtraGuid(0x36106bd9, 0x51813906);
const CKGUID kTTShadowGuid(0x7f0517c2, 0x52cc76bb);
const CKGUID kSpringGuid(0x24a06a3a, 0x7100fce);

bool is_spring(CKBehavior *b) { return b && b->IsUsingFunction() && b->GetPrototypeGuid() == kSpringGuid; }
// All fields (the image has no padding: every member is four bytes).
bool same_spring(const BtsSpringImage &a, const BtsSpringImage &b) { return !std::memcmp(&a, &b, sizeof(a)); }

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// A named collision surface as the physics' cache holds it now: false when the cache has no surface of that name;
// else `compact` is its compact surface, or null when the cache owns none for it. A Physicalize finds its surface by
// name first (CKIpionManager::Physicalize, the name cache) and builds it only on a miss, from the entity's scale as it
// stands then (PhysicsScaleFromMatrix of its local matrix): a surface built at another frame can differ in the last
// bits of every vertex. A surface's identity is its compact surface's bytes (they hold offsets, no pointers:
// IVP_Compact_Surface, byte_size), compared as bytes.
bool surface_live(CKIpionManager *phys, const std::string &name, const IVP_Compact_Surface *&compact) {
    compact = nullptr;
    IVP_SurfaceManager *surman = phys ? phys->GetCollisionSurface(name.c_str()) : nullptr;
    if (!surman) return false;
    for (int i = 0; i < phys->m_CollisionSurfaceOwners.len(); ++i) {
        const PhysicsCollisionSurface *o = phys->m_CollisionSurfaceOwners.element_at(i);
        if (o && o->m_SurfaceManager == surman && o->m_CompactSurface) {
            compact = o->m_CompactSurface;
            break;
        }
    }
    return true;
}

// Whether kept bytes are those of a live compact surface.
bool same_surface_bytes(const bytes *kept, const IVP_Compact_Surface *compact) {
    if (!kept || !compact) return false;
    const size_t n = static_cast<size_t>(compact->get_size());
    return kept->size() == n && !std::memcmp(kept->data(), compact, n);
}

// Two states' bytes of one surface: the same copy, or equal bytes.
bool same_kept_bytes(const std::shared_ptr<const bytes> &a, const std::shared_ptr<const bytes> &b) {
    return a == b || (a && b && *a == *b);
}

// The bytes of a compact surface, shared by every state that holds the same surface (a level's surfaces rarely change,
// so the states keep one copy each), found by their FNV-1a `id` and compared as bytes.
std::shared_ptr<const bytes> surface_bytes(std::unordered_map<uint64_t, std::weak_ptr<const bytes>> &pool, uint64_t id,
                                           const IVP_Compact_Surface *compact) {
    auto it = pool.find(id);
    if (it != pool.end())
        if (auto kept = it->second.lock())
            if (same_surface_bytes(kept.get(), compact)) return kept;
    const auto *b = reinterpret_cast<const uint8_t *>(compact);
    auto made = std::make_shared<const bytes>(b, b + static_cast<size_t>(compact->get_size()));
    pool[id] = made;
    return made;
}

// A label of a compact surface's bytes (the pool's key and the dump's text; never taken as proof of equal bytes).
uint64_t surface_label(const IVP_Compact_Surface *compact) {
    const auto *b = reinterpret_cast<const uint8_t *>(compact);
    const size_t n = static_cast<size_t>(compact->get_size());
    uint64_t h = 1469598103934665603ull;
    for (size_t k = 0; k < n; ++k) h = (h ^ b[k]) * 1099511628211ull;
    return h > 1 ? h : 2;
}

// The object a block's input names, or null when that input is not an object's. (CKBehavior::GetInputParameterObject
// copies the value of any type into a CK_ID on its stack: a vector or a string there writes past it.)
CKObject *input_object(CKBehavior *b, int i) {
    CKParameterIn *in = i < b->GetInputParameterCount() ? b->GetInputParameter(i) : nullptr;
    CKParameter *source = in ? in->GetRealSource() : nullptr;
    if (!source || !source->GetParameterClassID() || source->GetDataSize() != static_cast<int>(sizeof(CK_ID))) return nullptr;
    return source->GetValueObject(FALSE);
}

// The building blocks holding a set POINTER local now (they own an IVP handle or a heap list), with the handle's value:
// a block that let its handle go and took another holds another value. Sorted by id. (A value is an address, compared
// only within the process; a new handle at the old address would pass for the old one.)
std::vector<std::pair<uint32_t, uintptr_t>> handle_blocks(CKContext *ctx) {
    std::vector<std::pair<uint32_t, uintptr_t>> out;
    const XObjectPointerArray &bs = ctx->GetObjectListByType(CKCID_BEHAVIOR, TRUE);
    for (int i = 0; i < bs.Size(); ++i) {
        auto *b = static_cast<CKBehavior *>(bs[i]);
        if (!b->IsUsingFunction()) continue;
        for (int k = 0; k < b->GetLocalParameterCount(); ++k) {
            CKParameter *p = b->GetLocalParameter(k);
            if (!p || p->GetGUID() != CKPGUID_POINTER || p->GetDataSize() < static_cast<int>(sizeof(void *))) continue;
            void *v = nullptr;
            std::memcpy(&v, p->GetReadDataPtr(FALSE), sizeof(v));
            if (v) {
                out.emplace_back(static_cast<uint32_t>(b->GetID()), reinterpret_cast<uintptr_t>(v));
                break;
            }
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

template <class T> bool same_pod(const T &a, const T &b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }

// One item of a test-switch list: globals@F=K/T, omit-globals or tamper. False when malformed.
bool parse_test_item(const std::string &item, int64_t &frame, double &scale, double &factor, std::string &kind) {
    kind.clear();
    if (item == "omit-globals" || item == "tamper" || item == "omit-surfaces" || item == "lose") {
        kind = item;
        return true;
    }
    long long f = 0;
    double k = 0, t = 0;
    int used = 0;
    if (std::sscanf(item.c_str(), "globals@%lld=%lf/%lf%n", &f, &k, &t, &used) == 3 &&
        used == static_cast<int>(item.size()) && f >= 0 && std::isfinite(k) && std::isfinite(t)) {
        kind = "globals", frame = f, scale = k, factor = t;
        return true;
    }
    return false;
}

std::vector<std::string> split_items(const std::string &spec) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= spec.size()) {
        const size_t end = std::min(spec.find(';', at), spec.size());
        if (end > at) out.push_back(spec.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

// Prototypes that read or write a scene's initial conditions (the engine's callers of GetObjectInitialValue and
// SetObjectInitialValue among the building blocks).
const char *const kIcBlocks[] = {"Restore IC", "Set IC", "TT Restore IC", "TT Save IC", "TT Restore Dynamic IC",
                                 "Gauge", "Bend", "Sine Deform", "Texture Displace", "Noise", "Stretch", "Taper",
                                 "Twist", "Vertex Translate"};
}  // namespace

bool test_spec_ok(const std::string &spec, std::string &why) {
    for (const std::string &item : split_items(spec)) {
        int64_t f;
        double k, t;
        std::string kind;
        if (!parse_test_item(item, f, k, t, kind)) {
            why = "\"" + item + "\" is not globals@FRAME=GRAVITY_SCALE/TIME_FACTOR, omit-globals, tamper, omit-surfaces or lose";
            return false;
        }
    }
    return true;
}

engine_states::engine_states(const config &c, bmmo::sim::headless_engine &engine, CKIpionManager *physics,
                             uint32_t *rand_state, host_half host)
    : config_(c), engine_(engine), ctx_(engine.context()), phys_(physics), rand_state_(rand_state),
      host_(std::move(host)), births_(new std::vector<birth>), next_mark_(c.interval_ms) {
    for (const std::string &item : split_items(c.test)) {
        globals_change g{};
        std::string kind;
        if (!parse_test_item(item, g.frame, g.gravity_scale, g.factor, kind)) continue;   // refused by the host
        if (kind == "globals") globals_changes_.push_back(g);
        omit_globals_ |= kind == "omit-globals";
        tamper_ |= kind == "tamper";
        omit_surfaces_ |= kind == "omit-surfaces";
        test_lose_ |= kind == "lose";
    }
}

void engine_states::configure(double interval_ms, size_t budget_bytes, bool verify, double game_time_ms) {
    const double interval = interval_ms > 0 ? interval_ms : 0;
    config_.budget_bytes = budget_bytes;
    config_.verify = verify;
    if (interval <= 0) {   // keep none: every state goes
        log_.push_back({'a', 0, states_.size()});
        states_.clear();
        config_.interval_ms = 0;
        return;
    }
    // The same interval again keeps the mark it had (a state put off until the level is ready stays due); another one
    // counts from now.
    if (interval != config_.interval_ms) next_mark_ = (std::floor(game_time_ms / interval) + 1) * interval;
    config_.interval_ms = interval;
    thin();   // a lower budget at once (the drops go out with the next SAVED)
}

std::vector<int64_t> engine_states::take_new_drops() {
    std::vector<int64_t> out(dropped_.begin() + static_cast<std::ptrdiff_t>(drops_handed_), dropped_.end());
    drops_handed_ = dropped_.size();
    return out;
}

void engine_states::test_hooks(int64_t frame) {
    for (const globals_change &g : globals_changes_) {
        if (g.frame != frame) continue;
        bmmo_physics_globals now{};
        std::string e;
        if (!bmmo::physics::get_physics_globals(phys_, now, e)) continue;
        for (double &x : now.gravity) x *= g.gravity_scale;
        if (g.factor >= 0) now.time_factor = static_cast<float>(g.factor);
        const bool ok = bmmo::physics::set_physics_globals(phys_, now, e);
        std::printf("snapshot test: before frame %lld the physics globals set to gravity (%g, %g, %g), time factor %g%s%s\n",
                    static_cast<long long>(frame), now.gravity[0], now.gravity[1], now.gravity[2],
                    static_cast<double>(now.time_factor), ok ? "" : ": failed, ", ok ? "" : e.c_str());
        std::fflush(stdout);
    }
}

engine_states::~engine_states() { delete births_; }

void engine_states::start_birth_log() {
    // The first drain installs the physics event log's listener; nothing is made yet.
    after_frame(-1);
}

void engine_states::after_frame(int64_t f) {
    if (config_.witness && f >= 0 && !states_.empty()) {   // the gate's census of the initial-condition blocks
        CKBehaviorManager *bm = ctx_->GetBehaviorManager();
        ctx_->ScriptRead();
        for (int k = 0; k < bm->m_Behaviors.Size(); ++k) {
            auto *b = static_cast<CKBehavior *>(bm->m_Behaviors[k]);
            const char *proto = b && b->GetPrototypeName() ? b->GetPrototypeName() : nullptr;
            if (!proto) continue;
            for (const char *ic : kIcBlocks)
                if (!std::strcmp(proto, ic) && !ic_seen_.count(ic)) {
                    ic_seen_[ic] = f;
                    std::printf("snapshot census: the block %s (id %u) executed in frame %lld, after the first state\n",
                                proto, static_cast<unsigned>(b->GetID()), static_cast<long long>(f));
                    std::fflush(stdout);
                }
        }
    }
    CKIpionManager *phys = phys_ ? phys_ : engine_.physics();
    if (!phys) return;
    const std::string text = bmmo::physics::drain_event_log(phys);
    bmmo::session::parse_event_log(text, [&](const std::string &kind, const std::string &entry) {
        if (kind != "recipe") return;
        birth b{f, {}};
        if (bmmo::session::parse_recipe_event(entry, b.body)) {
            lifetime_[b.body.name] = births_->size();
            const char *cs = b.body.recipe.collision_surface;   // a fixed-size field, NUL-terminated when shorter
            if (cs[0]) surface_names_.insert(std::string(cs, std::find(cs, cs + sizeof(b.body.recipe.collision_surface), '\0')));
            births_->push_back(std::move(b));
        }
    });
}

std::vector<int64_t> engine_states::frames() const {
    std::vector<int64_t> out;
    for (auto &[f, s] : states_) out.push_back(f);
    return out;
}

size_t engine_states::baseline_bytes() const {
    if (!base_) return 0;
    size_t n = base_->objects.size() * 8 + base_->dynamic.size() * 4;
    for (const auto &l : base_->class_lists) n += l.size() * 4;
    for (const auto &[id, rec] : base_->picture) n += 4 + rec.size();
    for (const auto &[id, kept] : surface_pool_)   // the named collision surfaces' bytes the states share
        if (const auto b = kept.lock()) n += b->size();
    return n;
}

size_t engine_states::total_bytes() const {
    size_t n = 0;
    for (auto &[f, s] : states_) n += s->host.size() + s->ck.size() + s->blob.size() + s->physics_size();
    return n;
}

bool engine_states::maybe_capture(int64_t frame, double game_time_ms, bool ready, std::string &error) {
    if (!globals_changes_.empty() && !lost_) test_hooks(frame);
    if (!ready || lost_) return false;
    if (!store_dir_.empty() && !base_) {   // store mode: the first state, the baseline only
        if (BtsCkAccess::deletions_pending(ctx_)) {
            ++put_off_;
            return false;
        }
        state first;
        if (!capture(first, frame, error)) return false;
    }
    if (game_time_ms < next_mark_) return false;
    // An object waiting for its deferred deletion is neither alive nor gone: no state now, the next frame is tried.
    if (BtsCkAccess::deletions_pending(ctx_)) {
        ++put_off_;
        return false;
    }
    next_mark_ = (std::floor(game_time_ms / config_.interval_ms) + 1) * config_.interval_ms;
    return capture_now(frame, error);
}

bool engine_states::capture_now(int64_t frame, std::string &error) {
    const auto t0 = std::chrono::steady_clock::now();
    auto s = std::make_unique<state>();
    // The gate compares a continuation's captures with the states the straight run kept and adds none: with a budget,
    // a frame whose state was dropped is passed by, so the states the gate restores stay the ones it planned.
    if (compare_existing_ && !states_.count(frame)) return true;
    if (!capture(*s, frame, error, !compare_existing_)) return false;
    s->next_mark = next_mark_;
    auto have = states_.find(frame);
    if (compare_existing_ && have != states_.end()) {
        const std::string diff = compare(*have->second, *s);
        ++compared_;
        if (config_.witness && have->second->witness && s->witness) {
            const std::string w = BtsCkAccess::compare_witness(ctx_, *have->second->witness, *s->witness);
            if (!w.empty()) {
                ++witness_differing_;
                if (first_witness_.empty()) first_witness_ = "frame " + std::to_string(frame) + ": " + w;
            }
        }
        if (!diff.empty() && differing_++ >= 0 && first_difference_.empty()) {
            first_difference_ = "frame " + std::to_string(frame) + ": " + diff;
            // the physics on its own as well: a CK difference found first may hide a world one
            const state &was = *have->second;
            if (was.blob != s->blob && diff.find("physics blob") == std::string::npos)
                first_difference_ += "; physics blob: " + bmmo::physics::diff_savestate(
                    was.blob.data(), was.blob.size(), s->blob.data(), s->blob.size(), false, 1);
            else if (was.blob == s->blob)
                first_difference_ += "; physics blob equal";
            first_difference_ += "; CK parts differing: " + BtsCkAccess::differing_parts(was.ck, s->ck);
            if (was.host != s->host) first_difference_ += "; host members differ";
            if (was.rand_state != s->rand_state) first_difference_ += "; rand differs";
        }
        return true;
    }
    if (config_.witness && states_.empty()) {   // the gate's census: the initial-condition blocks the level holds
        std::map<std::string, int> present;
        const XObjectPointerArray &bs = ctx_->GetObjectListByType(CKCID_BEHAVIOR, TRUE);
        for (int i = 0; i < bs.Size(); ++i) {
            const char *proto = static_cast<CKBehavior *>(bs[i])->GetPrototypeName();
            for (const char *ic : kIcBlocks)
                if (proto && !std::strcmp(proto, ic)) ++present[ic];
        }
        std::string line;
        for (auto &[p, n] : present) line += " " + p + " " + std::to_string(n) + ";";
        std::printf("snapshot census: initial-condition blocks at the first state (frame %lld):%s\n",
                    static_cast<long long>(frame), line.empty() ? " none" : line.c_str());
        std::fflush(stdout);
    }
    last_ = capture_info{};
    last_.frame = frame;
    last_.host = s->host.size();
    last_.ck = s->ck.size();
    for (int p = 0; p < CK_PART_COUNT; ++p) last_.ck_parts[p] = s->ck.parts[p].size();
    last_.script_image = s->ck.scripts.block.size();
    last_.blob = s->blob.size();
    last_.physics = s->physics_size();
    last_.total = last_.host + last_.ck + last_.blob + last_.physics;
    if (!store_dir_.empty()) {
        // Store mode: the state goes to a file and is not kept here. A file that cannot be written is a state not
        // taken, not an error of the run.
        saved_ = saved_file{};
        std::string why;
        size_t bytes = 0;
        const std::string name = store_tag_ + "-" + std::to_string(++store_seq_) + ".snap";
        if (!write_state_file(*s, store_dir_ + "/" + name, bytes, why)) {
            std::printf("snapshot not stored: %s\n", why.c_str());
            std::fflush(stdout);
            return false;
        }
        saved_ = saved_file{frame, bytes, name};
        last_.total = bytes;
        last_.ms = ms_since(t0);
        return true;
    }
    states_[frame] = std::move(s);   // a capture at a frame that holds a state replaces it
    if (config_.names) note_names(frame);
    log_.push_back({'c', frame, last_.total});
    thin();
    last_.ms = ms_since(t0);
    return true;
}

void engine_states::thin() {
    if (!config_.budget_bytes) return;
    while (states_.size() > 2 && total_bytes() > config_.budget_bytes) {
        auto victim = states_.end();
        int64_t best = 0;
        for (auto it = std::next(states_.begin()); std::next(it) != states_.end(); ++it) {
            const int64_t gap = std::next(it)->first - std::prev(it)->first;
            if (victim == states_.end() || gap < best) victim = it, best = gap;
        }
        dropped_.push_back(victim->first);
        log_.push_back({'b', victim->first, 0});
        states_.erase(victim);
    }
}

std::vector<int64_t> engine_states::drop_after(int64_t frame) {
    std::vector<int64_t> out;
    if (frame < 0) return out;
    for (auto it = states_.upper_bound(frame); it != states_.end();) {
        out.push_back(it->first);
        it = states_.erase(it);
    }
    log_.push_back({'a', frame, out.size()});
    return out;
}

std::string engine_states::dump(int64_t frame) const {
    auto it = states_.find(frame);
    if (it == states_.end()) return "";
    const state &s = *it->second;
    std::string out = "state at frame " + std::to_string(frame) + "\n";
    auto hex = [&](const char *name, const bytes &b) {
        char line[160];
        std::snprintf(line, sizeof(line), "part %s: %zu bytes\n", name, b.size());
        out += line;
        for (size_t at = 0; at < b.size(); at += 32) {
            int n = std::snprintf(line, sizeof(line), "%08zx", at);
            for (size_t k = at; k < b.size() && k < at + 32; ++k)
                n += std::snprintf(line + n, sizeof(line) - static_cast<size_t>(n), " %02x", b[k]);
            out += std::string(line) + "\n";
        }
    };
    hex("host", s.host);
    if (s.ck.scripts.layout) hex("script_image", s.ck.scripts.block);
    for (int p = 0; p < CK_PART_COUNT; ++p) hex(ck_part_name(p), s.ck.parts[p]);
    char line[160];
    std::snprintf(line, sizeof(line), "rand state %08x, ticks %llu, last id %d, %zu ids differ from the first state\n",
                  s.rand_state, static_cast<unsigned long long>(s.ticks), s.ck.object_count, s.ck.object_diff.size());
    out += line;
    out += "bodies " + std::to_string(s.bodies.size()) + ":";
    for (const std::string &b : s.bodies) out += " " + b;
    out += "\ncollision surfaces " + std::to_string(s.surfaces.size()) + ":";
    for (const auto &[n, id] : s.surfaces) {
        std::snprintf(line, sizeof(line), " %s=%016llx", n.c_str(), static_cast<unsigned long long>(id));
        out += line;
    }
    std::snprintf(line, sizeof(line),
                  "\nPreSimulate queue %zu, forces %zu, joints %zu, springs %zu, collision listeners %zu, contact blocks "
                  "%zu, contact records %zu, blocks holding a handle %zu\n",
                  s.queue.size(), s.forces.size(), s.joints.size(), s.springs.size(), s.listeners.size(),
                  s.contacts.size(), s.contact_records.size(), s.handle_blocks.size());
    out += line;
    uint64_t h = 1469598103934665603ull;
    for (uint8_t c : s.blob) h = (h ^ c) * 1099511628211ull;
    std::snprintf(line, sizeof(line), "physics blob %zu bytes, FNV-1a %016llx\n", s.blob.size(),
                  static_cast<unsigned long long>(h));
    return out + line;
}

// The capture order is fixed (host, CK, physics) so that two captures of one world are byte-equal.
bool engine_states::capture(state &s, int64_t frame, std::string &error, bool checks) {
    s.frame = frame;
    host_.save(s.host);
    s.x87 = IVP_X87_Control::current();
    s.rand_state = *rand_state_;
    s.ticks = BtsHostAccess::ticks(engine_);
    s.births = births_->size();
    s.lifetimes = lifetime_;
    ctx_->ScriptRead();
    BtsCkAccess::capture(ctx_, s.ck, base_, scripts_);
    // physics
    s.handle_blocks = handle_blocks(ctx_);
    s.forces.clear();
    s.listeners.clear();
    s.contacts.clear();
    s.joints.clear();
    s.springs.clear();
    const XObjectPointerArray &bs = ctx_->GetObjectListByType(CKCID_BEHAVIOR, TRUE);
    for (int i = 0; i < bs.Size(); ++i) {
        auto *b = static_cast<CKBehavior *>(bs[i]);
        const uint32_t id = static_cast<uint32_t>(b->GetID());
        std::string e;
        if (b->IsUsingFunction() && b->GetPrototypeName() && !std::strcmp(b->GetPrototypeName(), "PhysicsCollDetection")) {
            BtsCollDetectionImage image;
            BtsCollDetectionGet(b, &image);
            s.listeners.emplace_back(id, image);
        }
        if (b->IsUsingFunction() && b->GetPrototypeName() && !std::strcmp(b->GetPrototypeName(), "PhysicsContinuousContact")) {
            BtsContactImage image;
            BtsContactGet(b, &image);
            s.contacts.emplace_back(id, image);
        }
        if (is_spring(b)) {
            BtsSpringImage image;
            BtsSpringGet(b, &image);
            s.springs.emplace_back(id, image);
        }
        if (bmmo::game::script_replay::is_force_block(b)) {
            bmmo_physics_force_block f{};
            if (bmmo::physics::force_block_get(phys_, id, f, e)) s.forces.emplace_back(id, f);
        } else if (bmmo::game::script_replay::is_joint_block(b)) {
            bmmo_physics_joint_image j{};
            if (bmmo::physics::joint_block_get(phys_, id, j, e)) s.joints.emplace_back(id, j);
        }
    }
    // the accessor returns the whole count and fills at most the room it is given: asked again with room for all
    s.contact_records.resize(64);
    int records = BtsContactRecordsGet(ctx_, s.contact_records.data(), 64);
    if (records > 64) {
        s.contact_records.resize(static_cast<size_t>(records));
        records = BtsContactRecordsGet(ctx_, s.contact_records.data(), records);
    }
    s.contact_records.resize(static_cast<size_t>(std::max(0, std::min<int>(records, static_cast<int>(s.contact_records.size())))));
    if (!bmmo::physics::callbacks_get(phys_, s.queue, error)) return false;
    s.bodies.clear();
    for (const auto &b : bmmo::physics::physics_direct(phys_).list_bodies()) s.bodies.emplace_back(b.name);
    // Sorted: the body table's order is its hash layout, not state (the game only finds, counts and clears it).
    std::sort(s.bodies.begin(), s.bodies.end());
    s.surfaces.clear();
    s.surface_bytes.clear();
    for (const std::string &n : surface_names_) {   // a std::set: sorted
        const IVP_Compact_Surface *compact = nullptr;
        if (!surface_live(phys_, n, compact)) continue;
        if (!compact) {
            s.surfaces.emplace_back(n, 1);
            s.surface_bytes.push_back(nullptr);
            continue;
        }
        // The bytes are compared with those this name had at the last capture; only new bytes are labelled and copied
        // (or found among the copies the states share).
        surface_seen &seen = surface_seen_[n];
        if (!same_surface_bytes(seen.b.get(), compact)) {
            seen.id = surface_label(compact);
            seen.b = surface_bytes(surface_pool_, seen.id, compact);
        }
        s.surfaces.emplace_back(n, seen.id);
        s.surface_bytes.push_back(seen.b);
    }
    if (!bmmo::physics::get_physics_globals(phys_, s.globals, error)) return false;
    if (!bmmo::physics::get_savestate(phys_, s.blob, error, nullptr)) return false;
    if (config_.witness && !in_witness_check_) {
        // The witness last, then the whole state once more: CKSaveObjectState must not have changed the world.
        s.witness = std::make_unique<ck_witness>();
        BtsCkAccess::witness(ctx_, *s.witness);
        if (!checks) return true;
        witness_objects_ = static_cast<int>(s.witness->chunks.size()), witness_skipped_ = s.witness->skipped;
        // A second witness of the same world, nothing run between: it must be equal, or the witness cannot judge a
        // restore (bytes a save leaves as the heap gave them would read as differences).
        {
            ck_witness twice;
            BtsCkAccess::witness(ctx_, twice);
            int n = 0;
            const std::string d = BtsCkAccess::compare_witness(ctx_, *s.witness, twice, &n);
            if (n) {
                ++witness_unstable_;
                if (first_witness_unstable_.empty()) first_witness_unstable_ = "frame " + std::to_string(frame) + ": " + d;
            }
        }
        state again;
        in_witness_check_ = true;
        const bool ok = capture(again, frame, error);
        in_witness_check_ = false;
        if (!ok) return false;
        const std::string d = compare(s, again);
        if (!d.empty()) {
            ++witness_changed_;
            if (first_witness_change_.empty()) first_witness_change_ = "frame " + std::to_string(frame) + ": " + d;
        }
    }
    return true;
}

std::string engine_states::compare(const state &a, const state &b, const ck_options &o) const {
    if (a.host != b.host) return "host members";
    if (!same_pod(a.x87, b.x87)) return "x87 control";
    if (a.ticks != b.ticks) return "tick count";
    if (a.ck.object_count != b.ck.object_count || a.ck.object_diff != b.ck.object_diff) {
        // the first ids whose entries differ, with the object now there
        std::string out = "object set (last id " + std::to_string(a.ck.object_count) + " / " +
                          std::to_string(b.ck.object_count) + ")";
        const int top = std::max(a.ck.object_count, b.ck.object_count);
        int shown = 0;
        for (int id = 1; id <= top && shown < 4; ++id) {
            const uint64_t x = a.ck.object_entry(static_cast<uint32_t>(id)), y = b.ck.object_entry(static_cast<uint32_t>(id));
            if ((x >> 32) == (y >> 32)) continue;
            CKObject *ob = ctx_->GetObject(static_cast<CK_ID>(id));
            out += std::string(shown++ ? "," : ":") + " id " + std::to_string(id) + " " +
                   ((x >> 32) ? "class " + std::to_string(((x >> 32) & 0xFFFFu) - 1) : "none") + " / " +
                   ((y >> 32) ? "class " + std::to_string(((y >> 32) & 0xFFFFu) - 1) : "none") +
                   (ob && ob->GetName() ? std::string(" ") + ob->GetName() : "");
        }
        return out;
    }
    if (a.ck.unrestorable != b.ck.unrestorable) return "unrestorable mark: " + a.ck.unrestorable + " / " + b.ck.unrestorable;
    const std::string ck = BtsCkAccess::compare(a.ck, b.ck, o);
    if (!ck.empty()) {
        if (ck.find("parameters: id ") == 0) {   // the parameter's owner path
            auto *pp = static_cast<CKParameter *>(ctx_->GetObject(static_cast<CK_ID>(std::strtoul(ck.c_str() + 15, nullptr, 10))));
            std::string path = pp && pp->GetName() ? pp->GetName() : "?";
            CKObject *o = pp ? pp->GetOwner() : nullptr;
            for (int depth = 0; o && depth < 6; ++depth) {
                path = std::string(o->GetName() ? o->GetName() : "?") + "/" + path;
                o = CKIsChildClassOf(o, CKCID_BEHAVIOR) ? static_cast<CKBehavior *>(o)->GetParent() : nullptr;
            }
            return ck + " (" + path + ")";
        }
        if (ck.find("2d_entities: id ") == 0) {
            CKObject *o = ctx_->GetObject(static_cast<CK_ID>(std::strtoul(ck.c_str() + 16, nullptr, 10)));
            return ck + " (" + (o && o->GetName() ? o->GetName() : "?") + ")";
        }
        if (ck.find("arrays: id ") == 0) {
            CKObject *o = ctx_->GetObject(static_cast<CK_ID>(std::strtoul(ck.c_str() + 11, nullptr, 10)));
            return ck + " (" + (o && o->GetName() ? o->GetName() : "?") + ")";
        }
        for (int p = CK_MATERIALS; p <= CK_MESHES; ++p) {   // a picture record: the object's name
            const std::string head = std::string(ck_part_name(p)) + ": id ";
            if (ck.compare(0, head.size(), head) != 0) continue;
            CKObject *o = ctx_->GetObject(static_cast<CK_ID>(std::strtoul(ck.c_str() + head.size(), nullptr, 10)));
            return ck + " (" + (o && o->GetName() ? o->GetName() : "?") + ")";
        }
        if (ck.find("entities: id ") == 0) {
            CKObject *o = ctx_->GetObject(static_cast<CK_ID>(std::strtoul(ck.c_str() + 13, nullptr, 10)));
            return ck + " (" + (o && o->GetName() ? o->GetName() : "?") + ")";
        }
        const size_t at = ck.find("behaviours: id ");
        if (at == 0) {   // the behaviour's path, for a person reading the gate's report
            auto *beh = static_cast<CKBehavior *>(ctx_->GetObject(static_cast<CK_ID>(std::strtoul(ck.c_str() + 15, nullptr, 10))));
            std::string path;
            for (CKBehavior *x = beh; x; x = x->GetParent()) path = std::string(x->GetName() ? x->GetName() : "?") + (path.empty() ? "" : "/") + path;
            return ck + " (" + path + (beh && beh->GetPrototypeName() ? ", " + std::string(beh->GetPrototypeName()) : "") + ")";
        }
        return ck;
    }
    // which blocks hold a handle, not the handle's address (a handler makes it again elsewhere)
    std::vector<uint32_t> ids_a, ids_b;
    for (auto &h : a.handle_blocks) ids_a.push_back(h.first);
    for (auto &h : b.handle_blocks) ids_b.push_back(h.first);
    if (ids_a != ids_b) {
        std::vector<uint32_t> only_a, only_b;
        std::set_difference(ids_a.begin(), ids_a.end(), ids_b.begin(), ids_b.end(), std::back_inserter(only_a));
        std::set_difference(ids_b.begin(), ids_b.end(), ids_a.begin(), ids_a.end(), std::back_inserter(only_b));
        auto name = [&](const std::vector<uint32_t> &v) {
            std::string out;
            for (size_t i = 0; i < v.size() && i < 4; ++i) {
                auto *beh = static_cast<CKBehavior *>(ctx_->GetObject(v[i]));
                out += std::string(i ? ", " : "") + (beh && beh->GetPrototypeName() ? beh->GetPrototypeName() : "?") +
                       " " + std::to_string(v[i]);
            }
            return out;
        };
        return "blocks holding a handle: " + std::to_string(only_a.size()) + " only in the state (" + name(only_a) +
               "), " + std::to_string(only_b.size()) + " only now (" + name(only_b) + ")";
    }
    if (a.bodies != b.bodies) {
        std::vector<std::string> x = a.bodies, y = b.bodies;
        std::sort(x.begin(), x.end());
        std::sort(y.begin(), y.end());
        if (x == y) return "body order (the same " + std::to_string(x.size()) + " bodies)";
        std::vector<std::string> only_a, only_b;
        std::set_difference(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(only_a));
        std::set_difference(y.begin(), y.end(), x.begin(), x.end(), std::back_inserter(only_b));
        return "body set: " + std::to_string(only_a.size()) + " only in the state (" +
               (only_a.empty() ? "" : only_a[0]) + "), " + std::to_string(only_b.size()) + " only now (" +
               (only_b.empty() ? "" : only_b[0]) + ")";
    }
    if (!omit_surfaces_) {   // by name, then each one's bytes (the label is not compared: it only names the bytes)
        size_t i = 0;
        while (i < a.surfaces.size() && i < b.surfaces.size() && a.surfaces[i].first == b.surfaces[i].first &&
               (a.surfaces[i].second == 1) == (b.surfaces[i].second == 1) &&
               same_kept_bytes(a.surface_bytes[i], b.surface_bytes[i]))
            ++i;
        if (i < a.surfaces.size() || i < b.surfaces.size()) {
            const std::string &n = i < a.surfaces.size() ? a.surfaces[i].first : b.surfaces[i].first;
            return "collision surfaces (" + std::to_string(a.surfaces.size()) + " / " +
                   std::to_string(b.surfaces.size()) + ", first differing " + n + ")";
        }
    }
    // Field by field: the bridge's structs have padding a memcmp would read.
    auto same_queue = [](const bmmo_physics_callback &x, const bmmo_physics_callback &y) {
        return x.behavior == y.behavior && x.owner_script == y.owner_script && x.slot == y.slot && x.bmmo == y.bmmo;
    };
    auto same_force = [](const std::pair<uint32_t, bmmo_physics_force_block> &x,
                         const std::pair<uint32_t, bmmo_physics_force_block> &y) {
        return x.first == y.first && x.second.exists == y.second.exists &&
               !std::memcmp(x.second.position, y.second.position, sizeof(x.second.position)) &&
               !std::memcmp(x.second.force, y.second.force, sizeof(x.second.force));
    };
    auto same_joint = [](const std::pair<uint32_t, bmmo_physics_joint_image> &x,
                         const std::pair<uint32_t, bmmo_physics_joint_image> &y) {
        return x.first == y.first && x.second.size == y.second.size && x.second.order[0] == y.second.order[0] &&
               x.second.order[1] == y.second.order[1] && x.second.size <= sizeof(x.second.bytes) &&
               !std::memcmp(x.second.bytes, y.second.bytes, x.second.size);
    };
    auto same_listener = [](const std::pair<uint32_t, BtsCollDetectionImage> &x,
                            const std::pair<uint32_t, BtsCollDetectionImage> &y) {
        return x.first == y.first && x.second.exists == y.second.exists && x.second.body == y.second.body &&
               !std::memcmp(x.second.time, y.second.time, sizeof(x.second.time)) &&
               x.second.sleepAfterwards == y.second.sleepAfterwards && x.second.minSpeed == y.second.minSpeed &&
               x.second.maxSpeed == y.second.maxSpeed && x.second.collisionID == y.second.collisionID;
    };
    auto same_contact = [](const std::pair<uint32_t, BtsContactImage> &x, const std::pair<uint32_t, BtsContactImage> &y) {
        if (x.first != y.first || x.second.exists != y.second.exists || x.second.target != y.second.target ||
            x.second.timeDelayStart != y.second.timeDelayStart || x.second.timeDelayEnd != y.second.timeDelayEnd ||
            x.second.groupOutputCount != y.second.groupOutputCount)
            return false;
        for (int i = 0; i < x.second.groupOutputCount && i < BTS_CONTACT_GROUPS; ++i)
            if (x.second.active[i] != y.second.active[i] || x.second.number[i] != y.second.number[i]) return false;
        return true;
    };
    auto same_record = [](const BtsContactRecord &x, const BtsContactRecord &y) {
        return !std::memcmp(x.time, y.time, sizeof(x.time)) && x.index == y.index && x.body == y.body;
    };
    if (!std::equal(a.contacts.begin(), a.contacts.end(), b.contacts.begin(), b.contacts.end(), same_contact))
        return "contact blocks";
    if (!std::equal(a.contact_records.begin(), a.contact_records.end(), b.contact_records.begin(),
                    b.contact_records.end(), same_record))
        return "contact records";
    if (!std::equal(a.listeners.begin(), a.listeners.end(), b.listeners.begin(), b.listeners.end(), same_listener))
        return "collision listeners";
    if (!std::equal(a.queue.begin(), a.queue.end(), b.queue.begin(), b.queue.end(), same_queue))
        return "PreSimulate queue";
    if (!std::equal(a.forces.begin(), a.forces.end(), b.forces.begin(), b.forces.end(), same_force))
        return "force blocks";
    if (!std::equal(a.joints.begin(), a.joints.end(), b.joints.begin(), b.joints.end(), same_joint))
        return "joint blocks";
    if (!std::equal(a.springs.begin(), a.springs.end(), b.springs.begin(), b.springs.end(),
                    [](const auto &x, const auto &y) { return x.first == y.first && same_spring(x.second, y.second); }))
        return "spring blocks";
    if (std::memcmp(&a.globals.time_factor, &b.globals.time_factor, sizeof(float)) ||
        std::memcmp(a.globals.gravity, b.globals.gravity, sizeof(a.globals.gravity)))
        return "physics globals";
    if (a.blob != b.blob) {
        // a blob from another process has no environment identity: neither side's is compared then
        bytes x = a.blob, y = b.blob;
        if (a.foreign || b.foreign) bmmo::physics::clear_environment_identity(x), bmmo::physics::clear_environment_identity(y);
        if (x != y)
            return "physics blob: " + bmmo::physics::diff_savestate(x.data(), x.size(), y.data(), y.size(), false, 2);
    }
    // last, so that a world change shows before the rand stream it may have moved
    if (a.rand_state != b.rand_state) return "rand state";
    return "";
}

// Part of the test "tamper" with --script-image: an input of a block, a block's target input and a block's function each
// changed and put back, with CK's own calls. The state is refused in between, because of that script, and accepted again.
void engine_states::rewire_check(const ck_state &ck, bool ahead) {
    enum { INPUT, TARGET, FUNCTION, KINDS };
    const char *const names[KINDS] = {"an input", "the target input", "the function"};
    bool done[KINDS] = {};
    auto look = [&](int kind, CKBehavior *block, auto &&change, auto &&put_back) {
        std::string first, second;
        ck_plan plan;
        change();
        const bool changed = BtsCkAccess::check(ctx_, ck, plan, first, scripts_, ahead);
        put_back();
        const bool back = BtsCkAccess::check(ctx_, ck, plan, second, scripts_, ahead);
        std::printf("snapshot test: change %s of %s: %s (%s); put back: %s (%s)\n", names[kind],
                    block->GetName() ? block->GetName() : "?", changed ? "NOT REFUSED" : "refused", first.c_str(),
                    back ? "accepted" : "REFUSED", second.c_str());
        done[kind] = true;
    };
    const XObjectPointerArray ins = ctx_->GetObjectListByType(CKCID_PARAMETERIN, TRUE);
    const XObjectPointerArray sources = ctx_->GetObjectListByType(CKCID_PARAMETER, TRUE);
    for (int i = 0; i < ins.Size(); ++i) {
        auto *in = static_cast<CKParameterIn *>(ins[i]);
        CKBehavior *block = CKBehavior::Cast(in->GetOwner());
        CKParameter *was = in->GetSharedSource() ? nullptr : in->GetDirectSource();
        const int kind = block && block->GetTargetParameter() == in ? TARGET : INPUT;
        if (!block || !was || done[kind]) continue;
        for (int k = 0; k < sources.Size() && !done[kind]; ++k)
            if (auto *other = static_cast<CKParameter *>(sources[k]); other != was && other->GetGUID() == was->GetGUID())
                look(kind, block, [&] { in->SetDirectSource(other); }, [&] { in->SetDirectSource(was); });
    }
    const XObjectPointerArray blocks = ctx_->GetObjectListByType(CKCID_BEHAVIOR, TRUE);
    CKBehavior *one = nullptr;
    for (int i = 0; i < blocks.Size() && !done[FUNCTION]; ++i) {
        auto *b = static_cast<CKBehavior *>(blocks[i]);
        if (!b->GetFunction()) continue;
        if (!one) one = b;
        if (const CKBEHAVIORFCT was = one->GetFunction(); b->GetFunction() != was)
            look(FUNCTION, one, [&] { one->SetFunction(b->GetFunction()); }, [&] { one->SetFunction(was); });
    }
    for (int k = 0; k < KINDS; ++k)
        if (!done[k]) std::printf("snapshot test: change %s: NO CASE FOUND\n", names[k]);
}

// Test (config::test "tamper"): the check of a state with one stored field altered at a time, each of the five
// conditions the check refuses before anything changes although only the apply could see them before (the message
// type count, a behaviour's inputs, a 3D entity's parent made its own, its current mesh, its scene-graph node). Each
// must be refused for its own reason, and a capture after them must equal one before (nothing changed).
void engine_states::tamper_check(const state &s) {
    auto &ck = const_cast<ck_state &>(s.ck);   // altered and put back before this returns
    auto get = [](const bytes &b, size_t at) {
        uint32_t v = 0;
        if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
        return v;
    };
    auto put = [](bytes &b, size_t at, uint32_t v) {
        if (at + 4 > b.size()) return false;
        std::memcpy(b.data() + at, &v, 4);
        return true;
    };
    // the first 3D entity's fields: id at 4, parent at 8, children count at 12, its mesh after the children, three
    // matrices, two flag words, three boxes and the render extents; its node flag right after the mesh
    const size_t mesh_at = 16 + 4 * static_cast<size_t>(get(ck.parts[CK_ENTITIES], 12)) + sizeof(VxMatrix) * 3 + 8 +
                           sizeof(VxBbox) * 3 + sizeof(VxRect);
    struct alteration {
        const char *what;
        int part;
        std::function<bool(bytes &)> edit;
        const char *expect;
    };
    const alteration alterations[] = {
        {"message type count", CK_MESSAGES, [&](bytes &b) { return put(b, 0, get(b, 0) + 1); }, "message types"},
        {"behaviour inputs", CK_BEHAVIOURS, [&](bytes &b) { return put(b, 16, get(b, 16) + 1); }, "inputs or outputs"},
        {"entity hierarchy", CK_ENTITIES, [&](bytes &b) { return put(b, 8, get(b, 4)); }, "hierarchy"},
        {"current mesh", CK_ENTITIES, [&](bytes &b) { return put(b, mesh_at, 0xFFFFFFF0u); }, "current mesh"},
        {"scene-graph node", CK_ENTITIES, [&](bytes &b) {
             if (mesh_at + 4 >= b.size()) return false;
             b[mesh_at + 4] ^= 1;
             return true;
         }, "scene-graph node"},
    };
    state before, after;
    std::string e;
    if (!capture(before, s.frame, e)) {
        std::printf("snapshot test: tamper: the capture before failed: %s\n", e.c_str());
        return;
    }
    const bool ahead = s.ticks > BtsHostAccess::ticks(engine_);
    for (const alteration &a : alterations) {
        if (scripts_ && a.part == CK_BEHAVIOURS) continue;   // empty: see rewire below
        const bytes kept = ck.parts[a.part];
        std::string why;
        bool refused = false, altered = a.edit(ck.parts[a.part]);
        if (altered) {
            ck_plan plan;
            refused = !BtsCkAccess::check(ctx_, ck, plan, why, scripts_, ahead);
        }
        ck.parts[a.part] = kept;
        std::printf("snapshot test: tamper %s at state %lld: %s (%s)\n", a.what, static_cast<long long>(s.frame),
                    !altered ? "NOT ALTERED" : !refused ? "NOT REFUSED" : why.find(a.expect) != std::string::npos ? "refused" : "REFUSED FOR ANOTHER REASON",
                    why.c_str());
    }
    if (scripts_) rewire_check(ck, ahead);
    if (!capture(after, s.frame, e)) {
        std::printf("snapshot test: tamper: the capture after failed: %s\n", e.c_str());
        return;
    }
    const std::string d = compare(before, after);
    std::printf("snapshot test: tamper: the world after the refused checks %s%s\n", d.empty() ? "equals the world before" : "DIFFERS: ", d.c_str());
    std::fflush(stdout);
}

restore_info engine_states::restore(int64_t frame_max, int64_t drop_after_frame) {
    restore_info out;
    // Stale states go first, whatever the outcome: a refused or lost restore must not leave them to a later one.
    out.dropped = drop_after(drop_after_frame);
    out.states_held = states_.size();
    if (lost_) {
        out.reason = "an earlier restore failed; the engine cannot continue";
        out.lost = true;
        return out;
    }
    auto it = states_.upper_bound(frame_max);
    if (it == states_.begin()) {
        out.reason = "no state at or before frame " + std::to_string(frame_max);
        return out;
    }
    return restore_state(*(--it)->second, std::move(out));   // not changed by a restore (only the corruption control writes it)
}

restore_info engine_states::restore_file(const std::string &path) {
    restore_info out;
    out.states_held = states_.size();
    if (lost_) {
        out.reason = "an earlier restore failed; the engine cannot continue";
        out.lost = true;
        return out;
    }
    std::unique_ptr<state> s = read_state_file(path, out.reason);
    if (!s) return out;
    return restore_state(*s, std::move(out));
}

restore_info engine_states::restore_state(state &s, restore_info out) {
    if (CKScriptListener *listener = ctx_->GetScriptListener()) listener->Restored();
    const auto t0 = std::chrono::steady_clock::now();
    out.frame = s.frame;
    // The births the state's world has seen: its own log when it came from a file, else this engine's.
    const std::vector<birth> &births = s.foreign ? s.birth_log : *births_;
    // The collision surfaces its births name are looked at below (a name this engine never saw is only a name: a
    // surface that is not live is passed by).
    for (const birth &x : births) {
        const char *cs = x.body.recipe.collision_surface;
        if (cs[0]) surface_names_.insert(std::string(cs, std::find(cs, cs + sizeof(x.body.recipe.collision_surface), '\0')));
    }

    if (tamper_) {
        tamper_ = false;
        tamper_check(s);
    }
    // ---- check: nothing changes before every step is known to be possible
    ck_plan plan;
    // A state later than the world (a restore forward): its tick count is ahead of the engine's. The objects
    // it holds that the world does not have yet are made first (the check and the apply then find them as
    // any other object); from then on the world has changed, and a refusal loses the engine.
    const bool ahead = s.ticks > BtsHostAccess::ticks(engine_);
    bool made = false;
    auto refuse = [&]() {
        if (made) {
            lost_ = true;
            lost_reason_ = "refused after the state's objects were made: " + out.reason;
            out.lost = true;
            out.reason = lost_reason_;
        }
        return out;
    };
    if (ahead) {
        std::vector<uint32_t> unborn;
        if (!BtsCkAccess::unborn(ctx_, s.ck, unborn, out.reason)) return out;
        if (!unborn.empty()) {
            made = true;
            out.unborn = static_cast<int>(unborn.size());
            if (!BtsCkAccess::make_unborn(ctx_, s.ck, unborn, out.reason)) return refuse();
        }
    }
    if (!BtsCkAccess::check(ctx_, s.ck, plan, out.reason, scripts_, ahead)) return refuse();
    bmmo::physics::physics_direct pd(phys_);
    std::set<std::string> then(s.bodies.begin(), s.bodies.end()), now;
    for (const auto &b : pd.list_bodies()) now.insert(b.name);
    // A body alive at the state and now whose life began after the state (taken away and made again: a sector reset,
    // a ball changed back) is another life: it goes and the state's life comes back, as for a body dead since.
    std::set<std::string> reborn;
    for (const std::string &n : s.bodies) {
        const auto was = s.lifetimes.find(n);
        const auto is = lifetime_.find(n);
        if (now.count(n) && was != s.lifetimes.end() && is != lifetime_.end() && was->second != is->second)
            reborn.insert(n);
    }
    std::vector<std::pair<std::string, const bmmo::session::local_birth *>> revive;
    for (const std::string &n : s.bodies) {
        if (now.count(n) && !reborn.count(n)) continue;
        auto life = s.lifetimes.find(n);   // the birth of its life at the state
        const bmmo::session::local_birth *found =
            life != s.lifetimes.end() && life->second < births.size() ? &births[life->second].body : nullptr;
        if (!found) {
            out.reason = "the body " + n + " has no known birth";
            return refuse();
        }
        if (!ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(n.c_str()), CKCID_3DENTITY, nullptr)) {
            out.reason = "the body " + n + " has no entity";
            return refuse();
        }
        revive.emplace_back(n, found);
    }
    // Blocks holding a handle at the state. One with a handler (TT Extra and TT Simple Shadow in the CK half; the
    // collision, contact, force and joint blocks at P2) gets it back from its image. One with none keeps its live
    // handle, so it is refused when it holds none now, or when the restore takes away or makes again one of its bodies
    // (the handle would go with the body).
    std::set<uint32_t> reset_handled;   // handler blocks whose live handle is not the state's: reset at T1
    {
        std::set<std::string> touched(reborn.begin(), reborn.end());
        for (auto &[n, b] : revive) touched.insert(n);
        for (const std::string &n : now)
            if (!then.count(n)) touched.insert(n);
        auto name = [](CKObject *o) { return std::string(o && o->GetName() ? o->GetName() : ""); };
        const auto holding_now = handle_blocks(ctx_);
        for (auto &[id, value] : s.handle_blocks) {
            auto *b = static_cast<CKBehavior *>(ctx_->GetObject(id));
            if (!b) continue;   // a dead block: the object-set check above refused it already
            const char *proto = b->GetPrototypeName() ? b->GetPrototypeName() : "?";
            bool handled = b->GetPrototypeGuid() == kTTExtraGuid || b->GetPrototypeGuid() == kTTShadowGuid ||
                           !std::strcmp(proto, "PhysicsCollDetection") || !std::strcmp(proto, "PhysicsContinuousContact");
            bool force = false;
            for (auto &[fid, f] : s.forces) force |= fid == id && f.exists;
            handled |= force;
            for (auto &[jid, j] : s.joints) handled |= jid == id && j.size > 0;
            bool spring = false;
            for (auto &[sid, sp] : s.springs)
                if (sid == id) {
                    if (sp.exists != 1) {
                        out.reason = "the block Set Physics Spring (id " + std::to_string(id) + ") held at the state " +
                                     "the address of a spring its body had taken with it";
                        return refuse();
                    }
                    spring = handled = true;
                }
            // an address of another process is never this one's handle
            const bool same = !s.foreign &&
                              std::binary_search(holding_now.begin(), holding_now.end(), std::make_pair(id, value));
            const bool bodies_touched = touched.count(name(b->GetTarget())) ||
                                        touched.count(name(input_object(b, 0)));
            const bool joint = bmmo::game::script_replay::is_joint_block(b);
            if (handled) {
                // a spring, joint or force on a body taken away or made again goes before the body and is made again
                // after it (a force controller outlives its body's core, detached: written into, it would act on
                // nothing)
                if (!same || ((spring || joint || force) && bodies_touched)) reset_handled.insert(id);
                continue;
            }
            bool holds = false;
            for (auto &h : holding_now) holds |= h.first == id;
            if (!holds || bodies_touched) {
                out.reason = std::string("the block ") + proto + " (id " + std::to_string(id) + ") held a physics " +
                             "handle at the state that cannot be made again" + (holds ? " (its body is made again)" : "");
                return refuse();
            }
        }
    }
    // Named collision surfaces (4b). One the cache gained after the state goes: the next Physicalize of that name
    // builds it from the entity as it stands then, as in the straight run. One the state held that is gone or another
    // now is made again from the state's bytes at T2b, before P1's Physicalize of a body that names it finds it by
    // name. A body the restore leaves alive keeps the surface it holds, so a change of its surface is refused.
    auto surface_of = [](const bmmo::session::local_birth &birth) {
        const char *cs = birth.recipe.collision_surface;   // a fixed-size field, NUL-terminated when shorter
        return std::string(cs, std::find(cs, cs + sizeof(birth.recipe.collision_surface), '\0'));
    };
    std::vector<std::string> drop_surfaces;
    std::vector<size_t> make_surfaces;   // indices into s.surfaces
    for (const std::string &n : surface_names_) {
        if (omit_surfaces_) break;   // test: the surfaces stay as they are
        const auto held = std::lower_bound(s.surfaces.begin(), s.surfaces.end(), std::make_pair(n, uint64_t{0}));
        const bool was = held != s.surfaces.end() && held->first == n;
        const size_t at = static_cast<size_t>(held - s.surfaces.begin());
        const IVP_Compact_Surface *compact = nullptr;
        const bool is = surface_live(phys_, n, compact);
        // the same surface: none then and now, or the same bytes (or no compact surface both times)
        const bool same = !was ? !is
                          : !is ? false
                          : held->second == 1 ? compact == nullptr
                                              : compact && same_surface_bytes(s.surface_bytes[at].get(), compact);
        if (same) continue;
        std::string kept_user, made_user;   // a body the restore leaves alive / makes again that names it
        for (const std::string &b : s.bodies) {
            const auto life = s.lifetimes.find(b);
            if (life == s.lifetimes.end() || life->second >= births.size()) {
                // which surface it names is unknown, so it may be one that changed
                out.reason = "the collision surface " + n + " changed after the state and the body " + b +
                             " has no known birth";
                return refuse();
            }
            if (surface_of(births[life->second].body) != n) continue;
            bool made = false;
            for (auto &[rn, rb] : revive) made |= rn == b;
            (made ? made_user : kept_user) = b;
        }
        if (!kept_user.empty() || (!was && !made_user.empty()) || (was && !s.surface_bytes[at])) {
            out.reason = "the collision surface " + n + " changed after the state and " +
                         (!kept_user.empty() ? "the body " + kept_user + " the restore leaves alive uses it"
                          : !was ? "the body " + made_user + " the restore makes again names it"
                                 : "the state holds no bytes of it");
            return refuse();
        }
        if (is) drop_surfaces.push_back(n);
        if (was) make_surfaces.push_back(at);
    }
    out.born = static_cast<int>(plan.born.size());
    out.dead_cells = static_cast<int>(plan.dead_cells.size() + plan.dead_shadow_materials.size());
    for (int c = 0; c < 64; ++c)
        if (plan.born_by_class[c])
            out.born_classes += std::string(out.born_classes.empty() ? "" : ", ") + CKClassIDToString(c) + " " +
                                std::to_string(plan.born_by_class[c]);

    // ---- apply: from here on a failure loses the engine
    auto lose = [&](const std::string &why) {
        lost_ = true;
        lost_reason_ = why;
        out.lost = true;
        out.reason = why;
        out.ms = ms_since(t0);
        return out;
    };
    std::string e, mute;
    IVP_X87_Control::set(s.x87);                                       // X
    BtsCkAccess::clear_born_cells(ctx_, plan);                         // T0
    pd.set_event_log_muted(true, mute);                                // T1
    for (auto &[id, value] : handle_blocks(ctx_)) {   // a handle taken after the state, or a handler's taken again
        bool held = false;
        for (auto &h : s.handle_blocks) held |= h.first == id;
        if (held && !reset_handled.count(id)) continue;
        auto *b = static_cast<CKBehavior *>(ctx_->GetObject(id));
        if (!b || b->GetPrototypeGuid() == kTTExtraGuid) continue;   // TT Extra: its list is restored at C6
        if (is_spring(b)) BtsSpringRelease(b);   // as its reset, but a spring that went with its body is not deleted
        else if (bmmo::game::script_replay::is_joint_block(b)) {
            // a constraint no core holds any more went with its body: only the address is cleared
            bmmo_physics_joint_image live{};
            std::string e2;
            if (bmmo::physics::joint_block_get(phys_, id, live, e2) && live.size > 0) b->CallCallbackFunction(CKM_BEHAVIORRESET);
            else {
                void *none = nullptr;
                b->SetLocalParameterValue(0, &none);
            }
        } else b->CallCallbackFunction(CKM_BEHAVIORRESET);
        ++out.blocks_reset;
    }
    out.blocks_reset += BtsCkAccess::reset_shadows(ctx_, s.ck);
    for (const std::string &n : now)                                   // T2
        if (!then.count(n) || reborn.count(n)) {
            if (!pd.unphysicalize(n.c_str(), e)) return lose("the body " + n + " could not be taken away: " + e);
            ++out.bodies_destroyed;
        }
    for (const std::string &n : drop_surfaces)                         // T2b: no body uses it any more
        if (!phys_->RemoveCollisionSurface(n.c_str())) return lose("the collision surface " + n + " could not be dropped");
    out.surfaces_dropped = static_cast<int>(drop_surfaces.size());
    for (size_t at : make_surfaces) {   // the state's surface again, as Physicalize adds a surface it built
        const bytes &b = *s.surface_bytes[at];
        auto *compact = static_cast<IVP_Compact_Surface *>(ivp_malloc_aligned(b.size(), 16));
        if (!compact) return lose("the collision surface " + s.surfaces[at].first + " could not be made again");
        std::memcpy(compact, b.data(), b.size());
        auto *surman = new IVP_SurfaceManager_Polygon(compact);
        phys_->AddCollisionSurface(s.surfaces[at].first.c_str(), surman, compact);
        ++out.surfaces_made;
    }
    BtsCkAccess::destroy_born(ctx_, plan);                             // T3
    if (!BtsCkAccess::restore_ck(ctx_, s.ck, config_.options, e, scripts_, &out.calculators_parsed)) return lose(e);   // C1-C8
    for (auto &[n, b] : revive) {                                      // P1
        auto *ent = static_cast<CK3dEntity *>(
            ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(n.c_str()), CKCID_3DENTITY, nullptr));
        VxMatrix at;
        std::memcpy(&at, b->matrix, sizeof(at));
        ent->SetWorldMatrix(at, TRUE);   // where its Physicalize found it; E writes the state's matrices
        if (!pd.physicalize(n.c_str(), b->recipe, b->group.c_str(), e))
            return lose("the body " + n + " could not be made again: " + e);
        ++out.bodies_revived;
    }
    bmmo::physics::drain_event_log(phys_);
    pd.set_event_log_muted(false, mute);
    for (auto &[id, image] : s.listeners) {                            // P2
        auto *b = static_cast<CKBehavior *>(ctx_->GetObject(id));
        if (!b || !BtsCollDetectionSet(b, &image)) return lose("a collision listener could not be made again");
    }
    for (auto &[id, image] : s.contacts) {
        auto *b = static_cast<CKBehavior *>(ctx_->GetObject(id));
        if (!b || !BtsContactSet(b, &image)) return lose("a contact block's data could not be made again");
    }
    if (!BtsContactRecordsSet(ctx_, s.contact_records.data(), static_cast<int>(s.contact_records.size())))
        return lose("the contact records could not be made again");
    for (auto &[id, f] : s.forces)
        if (!bmmo::physics::force_block_set(phys_, id, f, e)) return lose("a force block: " + e);
    for (auto &[id, image] : s.springs) {   // springs: made again where the live one is not the state's
        auto *b = static_cast<CKBehavior *>(ctx_->GetObject(id));
        if (!b) return lose("a spring block is gone");
        BtsSpringImage live;
        BtsSpringGet(b, &live);
        if (same_spring(live, image)) continue;
        if (!BtsSpringMake(b, &image)) return lose("a spring could not be made again");
        ++out.springs_made;
    }
    for (auto &[id, j] : s.joints) {
        // the same constraint (its place among its cores' controllers is put back below) is left; another one goes
        bmmo_physics_joint_image live{};
        std::string e2;
        const bool got = bmmo::physics::joint_block_get(phys_, id, live, e2);
        if (got && live.size == j.size && live.size <= sizeof(j.bytes) && !std::memcmp(live.bytes, j.bytes, j.size))
            continue;
        auto *b = static_cast<CKBehavior *>(ctx_->GetObject(id));
        if (!b) return lose("a joint block is gone");
        if (got && live.size > 0) b->CallCallbackFunction(CKM_BEHAVIORRESET);   // a live constraint of another image
        else {
            void *none = nullptr;   // none, or one that went with its body
            b->SetLocalParameterValue(0, &none);
        }
        if (j.size > 0 && !bmmo::physics::joint_block_set(phys_, id, j, e)) return lose("a joint block: " + e);
    }
    {   // a constraint made again is last among its cores' controllers: each held one goes back to its place there
        // (the blob matches controllers by priority and name only, so the order is the joint image's)
        std::vector<uint32_t> ids;
        std::vector<int16_t> orders;
        for (auto &[id, j] : s.joints)
            if (j.size > 0) ids.push_back(id), orders.push_back(j.order[0]), orders.push_back(j.order[1]);
        uint32_t moved = 0;
        if (!ids.empty() && !pd.joint_blocks_order(ids, orders, moved, e)) return lose("the joints' order: " + e);
    }
    {                                                                  // P3
        std::vector<bmmo_physics_callback> live;
        if (!bmmo::physics::callbacks_get(phys_, live, e)) return lose(e);
        std::vector<uint32_t> scope;
        for (auto &c : live) scope.push_back(c.owner_script);
        for (auto &c : s.queue) scope.push_back(c.owner_script);
        e.clear();
        bmmo::physics::callbacks_rebuild(phys_, scope, s.queue, e);
        if (!e.empty()) return lose("the PreSimulate queue: " + e);
    }
    if (!omit_globals_ && !bmmo::physics::set_physics_globals(phys_, s.globals, e)) return lose(e);   // P4
    bmmo::physics::savestate_report report;                                          // P5
    if (!(s.foreign ? bmmo::physics::set_savestate(phys_, s.blob.data(), s.blob.size(), bmmo::physics::SAVESTATE_STRICT, e,
                                                   &report, bmmo::physics::savestate_travel{})
                    : bmmo::physics::set_savestate(phys_, s.blob.data(), s.blob.size(), bmmo::physics::SAVESTATE_STRICT, e,
                                                   &report)))
        return lose("the physics: " + e);
    next_mark_ = s.next_mark;
    lifetime_ = s.lifetimes;
    if (s.foreign) *births_ = s.birth_log;   // the engine's log is the restored world's from here on
    if (!BtsCkAccess::restore_final(ctx_, s.ck, config_.options, e, scripts_)) return lose(e);   // E
    if (!host_.load(s.host, e)) return lose(e);                       // H1
    *rand_state_ = s.rand_state;                                       // H2
    BtsHostAccess::ticks(engine_) = s.ticks;
    IVP_X87_Control::set(s.x87);
    out.ms = ms_since(t0);
    if (config_.corrupt) {
        // Negative control: the stored state's ball core one ulp off. The ball is moved, the CK members are written
        // back as stored (the body call touches its entity) and the physics part of the stored state is taken again,
        // so the state now holds that world: the verify below compares with it and sees nothing, and only the
        // continuation can show the step.
        bmmo_physics_body_state b{};
        const std::string ball = host_.ball ? host_.ball() : std::string();
        if (ball.empty() || !pd.get_body_state(ball.c_str(), b, e)) return lose("--ss-corrupt: no ball to move");
        b.position[0] = std::nextafter(b.position[0], 1e300);
        if (!pd.set_body_state(ball.c_str(), b.position, b.rotation, b.linear, b.angular,
                               bmmo::physics::wake_mode::keep, false, e) ||
            !BtsCkAccess::restore_final(ctx_, s.ck, config_.options, e, scripts_) ||
            !bmmo::physics::get_savestate(phys_, s.blob, e, nullptr))
            return lose("--ss-corrupt: " + e);
    }

    if (test_lose_) return lose("the test switch lose failed this restore after its apply");

    // ---- verify: a capture now must equal the stored state (skipped when the configuration turns it off)
    if (config_.verify) {
        const auto v0 = std::chrono::steady_clock::now();
        state again;
        std::shared_ptr<const ck_baseline> base = base_;
        if (!capture(again, s.frame, e)) return lose("the verify capture failed: " + e);
        const std::string diff = compare(s, again, config_.options);
        out.verify_ms = ms_since(v0);
        if (!diff.empty()) return lose("the world after the restore differs from the state in " + diff);
        if (config_.witness && s.witness && again.witness)
            out.witness = BtsCkAccess::compare_witness(ctx_, *s.witness, *again.witness);
    }
    // States after s stay: they were taken on the same input (drop_after removed the ones an edit made stale).
    log_.push_back({'r', s.frame, 0});
    out.ok = true;
    return out;
}

// ------------------------------------------------------------------------------------------------- a state as
// a file any engine process of this build restores

namespace {

struct sput {
    bytes &b;
    template <class T> void pod(const T &v) {
        const auto *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + sizeof(T));
    }
    void raw(const void *p, size_t n) {
        pod(static_cast<uint64_t>(n));
        b.insert(b.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
    }
    void str(const std::string &s) { raw(s.data(), s.size()); }
    void buf(const bytes &v) { raw(v.data(), v.size()); }
    template <class T> void vec(const std::vector<T> &v) { raw(v.data(), v.size() * sizeof(T)); }
};

struct sget {
    const uint8_t *data;
    size_t size;
    size_t at = 0;
    bool bad = false;
    sget(const uint8_t *d, size_t n) : data(d), size(n) {}
    template <class T> T pod() {
        T v{};
        if (at + sizeof(T) > size) {
            bad = true;
            return v;
        }
        std::memcpy(&v, data + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    const uint8_t *raw(size_t &n) {
        n = static_cast<size_t>(pod<uint64_t>());
        if (bad || at + n > size) {
            bad = true;
            n = 0;
            return nullptr;
        }
        const uint8_t *p = data + at;
        at += n;
        return p;
    }
    std::string str() {
        size_t n = 0;
        const uint8_t *p = raw(n);
        return std::string(reinterpret_cast<const char *>(p), n);
    }
    bytes buf() {
        size_t n = 0;
        const uint8_t *p = raw(n);
        return bytes(p, p + n);
    }
    template <class T> std::vector<T> vec() {
        size_t n = 0;
        const uint8_t *p = raw(n);
        std::vector<T> v(n / sizeof(T));
        if (n) std::memcpy(v.data(), p, v.size() * sizeof(T));
        return v;
    }
};

constexpr uint64_t kStateMagic = 0x3350414e53535442ull;   // "BTSSNAP3"

// A collision surface's file in a store folder: named by the hash of its bytes and their number, so every state
// that names the surface shares one file, whichever engine wrote it first.
std::string surface_file(const std::string &dir, uint64_t label, size_t size) {
    char name[64];
    std::snprintf(name, sizeof(name), "surface-%016llx-%zu.bin", static_cast<unsigned long long>(label), size);
    return dir + "/" + name;
}

std::string folder_of(const std::string &path) {
    const size_t at = path.find_last_of("/\\");
    return at == std::string::npos ? std::string(".") : path.substr(0, at);
}

uint64_t fnv(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
    return h;
}

// What the states of an engine are stored against: equal in two processes that took their first state at the same
// frame of the same record.
uint64_t baseline_hash(const ck_baseline &base) {
    uint64_t h = fnv(base.objects.data(), base.objects.size() * sizeof(uint64_t));
    std::vector<uint32_t> ids;
    for (auto &p : base.picture) ids.push_back(p.first);
    std::sort(ids.begin(), ids.end());
    h = fnv(ids.data(), ids.size() * sizeof(uint32_t), h);
    for (auto &l : base.class_lists) {
        const uint64_t n = l.size();
        h = fnv(&n, sizeof(n), h);
        h = fnv(l.data(), l.size() * sizeof(uint32_t), h);
    }
    return fnv(base.dynamic.data(), base.dynamic.size() * sizeof(uint32_t), h);
}

// path: UTF-8.
bool write_all(const std::string &path, const bytes &b) {
    std::ofstream f(studio_ipc::utf8_path(path), std::ios::binary | std::ios::trunc);
    if (!b.empty()) f.write(reinterpret_cast<const char *>(b.data()), static_cast<std::streamsize>(b.size()));
    f.close();
    return !f.fail();
}

void put_state(sput &w, const state &s, uint64_t base_hash) {
    w.pod(kStateMagic), w.pod(base_hash), w.pod(s.frame);
    w.buf(s.host);
    w.pod(s.ck.object_count);
    w.vec(s.ck.object_diff);
    for (int p = 0; p < CK_PART_COUNT; ++p) w.buf(s.ck.parts[p]);
    if (s.ck.scripts.layout) {   // --script-image: then CK_BEHAVIOURS is empty, which it never is otherwise
        bytes layout;
        s.ck.scripts.layout->write(layout);
        w.buf(layout), w.buf(s.ck.scripts.block);
    }
    w.str(s.ck.unrestorable);
    w.pod(static_cast<uint64_t>(s.ck.names.size()));
    for (auto &[id, n] : s.ck.names) w.pod(id), w.str(n);
    w.pod(s.ck.initial_conditions);
    bytes blob = s.blob;
    bmmo::physics::clear_environment_identity(blob);
    w.buf(blob);
    w.vec(s.queue);
    w.pod(static_cast<uint64_t>(s.bodies.size()));
    for (auto &n : s.bodies) w.str(n);
    w.vec(s.forces), w.vec(s.joints);
    {   // the blocks holding a handle, not the handles: an address means nothing to another process
        std::vector<uint32_t> ids;
        for (auto &h : s.handle_blocks) ids.push_back(h.first);
        w.vec(ids);
    }
    w.pod(static_cast<uint64_t>(s.lifetimes.size()));
    for (auto &[n, i] : s.lifetimes) w.str(n), w.pod(static_cast<uint64_t>(i));
    w.vec(s.listeners), w.vec(s.contacts), w.vec(s.springs), w.vec(s.contact_records);
    w.pod(static_cast<uint64_t>(s.surfaces.size()));
    for (size_t i = 0; i < s.surfaces.size(); ++i) {
        w.str(s.surfaces[i].first), w.pod(s.surfaces[i].second);
        // its bytes are a file of their own (surface_file): here only whether it has any, and how many
        w.pod(static_cast<uint8_t>(s.surface_bytes[i] ? 1 : 0));
        w.pod(static_cast<uint64_t>(s.surface_bytes[i] ? s.surface_bytes[i]->size() : 0));
    }
    w.pod(s.globals), w.pod(s.x87), w.pod(s.rand_state), w.pod(s.ticks);
    w.pod(static_cast<uint64_t>(s.births)), w.pod(s.next_mark);
}

bool get_state(sget &r, state &s, uint64_t &base_hash) {
    if (r.pod<uint64_t>() != kStateMagic) return false;
    base_hash = r.pod<uint64_t>();
    s.frame = r.pod<int64_t>();
    s.host = r.buf();
    s.ck.object_count = r.pod<int32_t>();
    s.ck.object_diff = r.vec<std::pair<uint32_t, uint64_t>>();
    for (int p = 0; p < CK_PART_COUNT; ++p) s.ck.parts[p] = r.buf();
    if (!r.bad && s.ck.parts[CK_BEHAVIOURS].empty()) {
        s.ck.scripts.layout = reck2::image::Layout::read(r.buf());
        s.ck.scripts.block = r.buf();
        if (!s.ck.scripts.layout || s.ck.scripts.layout->bytes() != s.ck.scripts.block.size()) return false;
    }
    s.ck.unrestorable = r.str();
    const uint64_t names = r.pod<uint64_t>();
    for (uint64_t i = 0; i < names && !r.bad; ++i) {
        const uint32_t id = r.pod<uint32_t>();
        s.ck.names.emplace_back(id, r.str());
    }
    s.ck.initial_conditions = r.pod<uint64_t>();
    s.blob = r.buf();
    s.queue = r.vec<bmmo_physics_callback>();
    const uint64_t bodies = r.pod<uint64_t>();
    for (uint64_t i = 0; i < bodies && !r.bad; ++i) s.bodies.push_back(r.str());
    s.forces = r.vec<std::pair<uint32_t, bmmo_physics_force_block>>();
    s.joints = r.vec<std::pair<uint32_t, bmmo_physics_joint_image>>();
    for (uint32_t id : r.vec<uint32_t>()) s.handle_blocks.emplace_back(id, uintptr_t{0});
    const uint64_t lives = r.pod<uint64_t>();
    for (uint64_t i = 0; i < lives && !r.bad; ++i) {
        std::string n = r.str();
        s.lifetimes[n] = static_cast<size_t>(r.pod<uint64_t>());
    }
    s.listeners = r.vec<std::pair<uint32_t, BtsCollDetectionImage>>();
    s.contacts = r.vec<std::pair<uint32_t, BtsContactImage>>();
    s.springs = r.vec<std::pair<uint32_t, BtsSpringImage>>();
    s.contact_records = r.vec<BtsContactRecord>();
    const uint64_t surfaces = r.pod<uint64_t>();
    for (uint64_t i = 0; i < surfaces && !r.bad; ++i) {
        std::string n = r.str();
        const uint64_t label = r.pod<uint64_t>();
        s.surfaces.emplace_back(n, label);
        // read_state_file puts the bytes in place of this mark of their size
        const bool has = r.pod<uint8_t>() != 0;
        const uint64_t size = r.pod<uint64_t>();
        s.surface_bytes.push_back(has ? std::make_shared<const bytes>(static_cast<size_t>(size)) : nullptr);
    }
    s.globals = r.pod<bmmo_physics_globals>(), s.x87 = r.pod<IVP_X87_Control>(), s.rand_state = r.pod<uint32_t>();
    s.ticks = r.pod<uint64_t>();
    s.births = static_cast<size_t>(r.pod<uint64_t>()), s.next_mark = r.pod<double>();
    return !r.bad;
}

void put_births(sput &w, const std::vector<engine_states::birth> &births, size_t count) {
    w.pod(static_cast<uint64_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const engine_states::birth &x = births[i];
        w.pod(x.frame), w.str(x.body.name), w.str(x.body.group), w.pod(x.body.recipe);
        w.raw(x.body.matrix, sizeof(x.body.matrix)), w.raw(x.body.local_matrix, sizeof(x.body.local_matrix));
        w.pod(static_cast<uint8_t>(x.body.has_parent)), w.pod(static_cast<uint8_t>(x.body.has_local));
    }
}

bool get_births(sget &l, std::vector<engine_states::birth> &births) {
    const uint64_t n = l.pod<uint64_t>();
    for (uint64_t i = 0; i < n && !l.bad; ++i) {
        engine_states::birth x{};
        x.frame = l.pod<int64_t>(), x.body.name = l.str(), x.body.group = l.str();
        x.body.recipe = l.pod<decltype(x.body.recipe)>();
        size_t m = 0;
        const uint8_t *p = l.raw(m);
        if (m == sizeof(x.body.matrix)) std::memcpy(x.body.matrix, p, m);
        p = l.raw(m);
        if (m == sizeof(x.body.local_matrix)) std::memcpy(x.body.local_matrix, p, m);
        x.body.has_parent = l.pod<uint8_t>() != 0, x.body.has_local = l.pod<uint8_t>() != 0;
        births.push_back(std::move(x));
    }
    return !l.bad;
}

}  // namespace

// The file: the build id, then the state and the births its world has seen, as they are (the core packs a record's
// files when the record is closed). The collision surfaces the state names are files of their own in the same folder
// (most states of a level name the same ones). Every file is written beside its name and moved there, so a reader
// never sees half a file. Paths are UTF-8. `size`: the bytes this call wrote, the surface files it made included.
bool engine_states::write_state_file(const state &s, const std::string &path, size_t &size, std::string &error) const {
    using studio_ipc::utf8_path;
    const std::string dir = folder_of(path);
    std::error_code ec;
    size = 0;
    for (size_t i = 0; i < s.surfaces.size(); ++i) {
        if (!s.surface_bytes[i]) continue;
        const std::string file = surface_file(dir, s.surfaces[i].second, s.surface_bytes[i]->size());
        if (surfaces_written_.count(file) || std::filesystem::exists(utf8_path(file), ec)) {
            surfaces_written_.insert(file);
            continue;
        }
        const std::string part = file + "." + store_tag_ + ".part";
        if (!write_all(part, *s.surface_bytes[i])) return error = "cannot write " + part, false;
        std::filesystem::rename(utf8_path(part), utf8_path(file), ec);
        if (ec) std::filesystem::remove(utf8_path(part), ec);   // another engine wrote the same bytes first
        else size += s.surface_bytes[i]->size();
        surfaces_written_.insert(file);
    }
    bytes b;
    sput w{b};
    w.str(build_);
    put_state(w, s, base_ ? baseline_hash(*base_) : 0);
    put_births(w, s.foreign ? s.birth_log : *births_, s.births);
    const std::string part = path + ".part";
    if (!write_all(part, b)) return error = "cannot write " + part, false;
    std::filesystem::rename(utf8_path(part), utf8_path(path), ec);
    if (ec) {
        std::filesystem::remove(utf8_path(part), ec);
        return error = "cannot name " + path, false;
    }
    size += b.size();
    return true;
}

// The file is mapped while it is read and no longer: everything the state keeps is copied out of it, so the file can
// be removed as soon as this returns.
std::unique_ptr<state> engine_states::read_state_file(const std::string &path, std::string &error) const {
    if (!base_) return error = "this engine has no first state yet", nullptr;
    const studio_ipc::mapped_file file(path);
    if (!file.data()) return error = "the snapshot file cannot be read", nullptr;
    sget r{file.data(), file.size()};
    if (r.str() != build_ || r.bad) return error = "the snapshot is another engine build's", nullptr;
    auto s = std::make_unique<state>();
    uint64_t base_hash = 0;
    if (!get_state(r, *s, base_hash)) return error = "the snapshot file does not parse", nullptr;
    if (base_hash != baseline_hash(*base_)) return error = "the snapshot is stored against another first state", nullptr;
    if (!get_births(r, s->birth_log) || r.at != r.size || s->birth_log.size() != s->births)
        return error = "the snapshot's birth log does not parse", nullptr;
    // the surfaces' bytes, each file read once by this engine
    const std::string dir = folder_of(path);
    for (size_t i = 0; i < s->surfaces.size(); ++i) {
        if (!s->surface_bytes[i]) continue;
        const std::string name = surface_file(dir, s->surfaces[i].second, s->surface_bytes[i]->size());
        std::shared_ptr<const bytes> &have = surfaces_read_[name];
        if (!have) {
            const studio_ipc::mapped_file surface(name);
            if (!surface.data() || surface.size() != s->surface_bytes[i]->size()) {
                surfaces_read_.erase(name);
                return error = "a collision surface file of the snapshot is missing", nullptr;
            }
            have = std::make_shared<bytes>(surface.data(), surface.data() + surface.size());
        }
        s->surface_bytes[i] = have;
    }
    // what both worlds have seen must be the same history
    for (size_t i = 0; i < births_->size() && i < s->birth_log.size(); ++i)
        if ((*births_)[i].frame != s->birth_log[i].frame || (*births_)[i].body.name != s->birth_log[i].body.name)
            return error = "the snapshot's births are not this engine's history", nullptr;
    s->ck.base = base_;
    s->foreign = true;
    if (!BtsCkAccess::revive(ctx_, s->ck, error)) return nullptr;
    return s;
}

namespace {

// "Class name(prototype) < parent < ... < root script", for a report that names an object.
std::string object_path(CKObject *o) {
    std::string path;
    for (int depth = 0; o && depth < 12; ++depth) {
        path += (depth ? " < " : std::string(CKClassIDToString(o->GetClassID())) + " ") + (o->GetName() ? o->GetName() : "");
        CKObject *up = nullptr;
        if (CKIsChildClassOf(o, CKCID_BEHAVIOR)) {
            auto *b = static_cast<CKBehavior *>(o);
            if (b->IsUsingFunction() && b->GetPrototypeName()) path += std::string("(") + b->GetPrototypeName() + ")";
            up = b->GetParent();
        } else if (CKIsChildClassOf(o, CKCID_PARAMETER)) {
            up = static_cast<CKParameter *>(o)->GetOwner();
        } else if (o->GetClassID() == CKCID_PARAMETEROPERATION) {
            up = static_cast<CKParameterOperation *>(o)->GetOwner();
        } else if (o->GetClassID() == CKCID_BEHAVIORIO) {
            up = static_cast<CKBehaviorIO *>(o)->GetOwner();
        } else if (o->GetClassID() == CKCID_BEHAVIORLINK) {   // from the output it starts at
            up = static_cast<CKBehaviorLink *>(o)->GetInBehaviorIO();
        }
        o = up;
    }
    for (char &c : path)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return path;
}

// What a reader outside the engine needs beside the states (hosts/tools/state_diff.py of reCK2): the sizes of the
// two plain structs, the objects' paths, and the first state's picture records (a state holds only those changed since).
bool write_state_key(const ck_baseline &base, const std::string &paths, const std::string &dir) {
    const std::string names = "sizes " + std::to_string(sizeof(bmmo_physics_globals)) + " " + std::to_string(sizeof(IVP_X87_Control)) + "\n" + paths;
    bytes picture;
    sput w{picture};
    for (auto &[id, record] : base.picture) w.pod(id), w.buf(record);
    return write_all(dir + "/names.txt", bytes(names.begin(), names.end())) && write_all(dir + "/first_picture.bin", picture);
}

}  // namespace

// A line "state F", then the objects that are new or have another path since the state before, "id<tab>path"; one that is
// gone has no path. Ids are used again after a level is left or started again, so a name holds for its state only.
void engine_states::note_names(int64_t frame) {
    names_text_ += "state " + std::to_string(frame) + "\n";
    std::unordered_map<uint32_t, std::string> now;
    const XObjectPointerArray &all = ctx_->GetObjectListByType(CKCID_OBJECT, TRUE);
    for (int i = 0; i < all.Size(); ++i) now[all[i]->GetID()] = object_path(all[i]);
    for (const auto &[id, path] : now)
        if (auto had = names_.find(id); had == names_.end() || had->second != path)
            names_text_ += std::to_string(id) + "\t" + path + "\n";
    for (const auto &[id, path] : names_)
        if (!now.count(id)) names_text_ += std::to_string(id) + "\t\n";
    names_ = std::move(now);
}

// Every state held into `dir` (state_<frame>.snap), with names.txt and first_picture.bin beside them.
bool engine_states::export_states(const std::string &dir, std::string &error) const {
    if (base_ && !write_state_key(*base_, names_text_, dir)) return error = "cannot write names.txt in " + dir, false;
    for (auto &[f, s] : states_) {
        size_t bytes = 0;
        if (!write_state_file(*s, dir + "/state_" + std::to_string(f) + ".snap", bytes, error)) return false;
    }
    return true;
}

// The states another process wrote into `dir`, each compared with this engine's state of the same frame: one line per
// state naming every field that differs ("" lines are equal states), then the birth log.
std::string engine_states::census(const std::string &dir) const {
    std::string out;
    for (auto &[f, own] : states_) {
        std::string why;
        std::unique_ptr<state> read = read_state_file(dir + "/state_" + std::to_string(f) + ".snap", why);
        if (!read) {
            out += "state " + std::to_string(f) + ": " + why + "\n";
            continue;
        }
        state &s = *read;
        std::string d;
        auto add = [&](bool differs, const std::string &name) {
            if (differs) d += (d.empty() ? "" : ", ") + name;
        };
        add(s.host != own->host, "host");
        add(!same_pod(s.x87, own->x87), "x87");
        add(s.ticks != own->ticks, "ticks");
        add(s.rand_state != own->rand_state, "rand");
        add(s.ck.object_count != own->ck.object_count || s.ck.object_diff != own->ck.object_diff, "object_set");
        add(s.ck.unrestorable != own->ck.unrestorable, "unrestorable");
        add(s.ck.initial_conditions != own->ck.initial_conditions, "initial_conditions");
        for (int p = 0; p < CK_PART_COUNT; ++p) {
            if (s.ck.parts[p] == own->ck.parts[p]) continue;
            // the part's first difference, with the object it names (class, name, a parameter's owners)
            ck_options only;
            for (int q = 0; q < CK_PART_COUNT; ++q)
                if (q != p) only.omit.push_back(q);
            std::string what = BtsCkAccess::compare(s.ck, own->ck, only);
            const size_t at = what.find(": id ");
            if (at != std::string::npos) {
                CKObject *o = ctx_->GetObject(static_cast<CK_ID>(std::strtoul(what.c_str() + at + 5, nullptr, 10)));
                std::string path = o ? std::string(CKClassIDToString(o->GetClassID())) + " " + (o->GetName() ? o->GetName() : "?") : "gone";
                if (o && CKIsChildClassOf(o, CKCID_PARAMETER)) {
                    CKObject *w = static_cast<CKParameter *>(o)->GetOwner();
                    for (int depth = 0; w && depth < 6; ++depth) {
                        path += std::string(" < ") + (w->GetName() ? w->GetName() : "?");
                        if (CKIsChildClassOf(w, CKCID_BEHAVIOR) && static_cast<CKBehavior *>(w)->GetPrototypeName())
                            path += std::string("(") + static_cast<CKBehavior *>(w)->GetPrototypeName() + ")";
                        w = CKIsChildClassOf(w, CKCID_BEHAVIOR) ? static_cast<CKBehavior *>(w)->GetParent() : nullptr;
                    }
                }
                what += " {" + path + "}";
            }
            for (char &ch : what)
                if (ch == ',' || ch == '[' || ch == ']') ch = ';';
            d += std::string(d.empty() ? "" : ", ") + "ck:" + ck_part_name(p) + "[" + what + "]";
        }
        std::vector<uint32_t> ha, hb;
        for (auto &h : s.handle_blocks) ha.push_back(h.first);
        for (auto &h : own->handle_blocks) hb.push_back(h.first);
        add(ha != hb, "handle_block_ids");
        add(ha == hb && s.handle_blocks != own->handle_blocks, "handle_block_values");
        add(s.bodies != own->bodies, "bodies");
        add(s.lifetimes != own->lifetimes, "lifetimes");
        add(s.births != own->births, "births_count");
        add(s.next_mark != own->next_mark, "next_mark");
        bool surf = s.surfaces.size() != own->surfaces.size();
        for (size_t i = 0; !surf && i < s.surfaces.size(); ++i)
            surf = s.surfaces[i] != own->surfaces[i] || !same_kept_bytes(s.surface_bytes[i], own->surface_bytes[i]);
        add(surf, "surfaces");
        auto raw_differs = [](const auto &x, const auto &y) {
            return x.size() != y.size() || (x.size() && std::memcmp(x.data(), y.data(), x.size() * sizeof(x[0])));
        };
        add(raw_differs(s.queue, own->queue), "queue");
        add(raw_differs(s.forces, own->forces), "forces(raw)");
        add(raw_differs(s.joints, own->joints), "joints(raw)");
        add(raw_differs(s.listeners, own->listeners), "listeners(raw)");
        add(raw_differs(s.contacts, own->contacts), "contacts(raw)");
        add(raw_differs(s.springs, own->springs), "springs(raw)");
        add(raw_differs(s.contact_records, own->contact_records), "contact_records(raw)");
        add(std::memcmp(&s.globals, &own->globals, sizeof(s.globals)) != 0, "globals(raw)");
        bytes mine = own->blob;
        bmmo::physics::clear_environment_identity(mine);
        if (s.blob != mine)
            d += std::string(d.empty() ? "" : ", ") + "blob[" +
                 bmmo::physics::diff_savestate(s.blob.data(), s.blob.size(), mine.data(), mine.size(), false, 2) + "]";
        // the comparison a verify makes (field by field, handle values and padding left out)
        const std::string cmp = compare(s, *own);
        out += "state " + std::to_string(f) + ": " + d + (cmp.empty() ? "" : " | compare: " + cmp) + "\n";
    }
    return out;
}

// A state file of `dir` taken into this engine's store (the gates' cold restore).
bool engine_states::import_state(const std::string &dir, int64_t frame, std::string &error) {
    std::unique_ptr<state> s = read_state_file(dir + "/state_" + std::to_string(frame) + ".snap", error);
    if (!s) return false;
    states_[frame] = std::move(s);
    return true;
}

}  // namespace bts_ss

#endif
