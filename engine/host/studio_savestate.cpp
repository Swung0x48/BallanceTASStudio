// In-process savestates of one engine (studio_savestate.h).

#ifndef BTS_PHYS2002_HOST

#include "studio_savestate.h"
#include "studio_rand_state.h"
#include "headless_engine.hpp"

#include "CKAll.h"
#include "CKIpionManager.h"
#include "ivu_x87.hxx"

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
    bmmo_physics_globals globals{};
    IVP_X87_Control x87{};
    uint32_t rand_state = 0;
    uint64_t ticks = 0;
    size_t births = 0;   // the birth log's length at the state (the log is never cut: a restore forward needs it)
    double next_mark = 0;  // the game time of the next state after this one
    std::unique_ptr<ck_witness> witness;   // the gate's witness (--ss-witness), not part of what a restore writes

    size_t physics_size() const {
        return queue.size() * sizeof(bmmo_physics_callback) + listeners.size() * sizeof(listeners[0]) +
               contacts.size() * sizeof(contacts[0]) + springs.size() * sizeof(springs[0]) + contact_records.size() * sizeof(BtsContactRecord) + forces.size() * sizeof(forces[0]) +
               joints.size() * sizeof(joints[0]) + handle_blocks.size() * 16 + lifetimes.size() * 40 + sizeof(globals) + 32 +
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
}  // namespace

engine_states::engine_states(const config &c, bmmo::sim::headless_engine &engine, CKIpionManager *physics,
                             uint32_t *rand_state, host_half host)
    : config_(c), engine_(engine), ctx_(engine.context()), phys_(physics), rand_state_(rand_state),
      host_(std::move(host)), births_(new std::vector<birth>), next_mark_(c.interval_ms) {}

engine_states::~engine_states() { delete births_; }

void engine_states::start_birth_log() {
    // The first drain installs the physics event log's listener; nothing is made yet.
    after_frame(-1);
}

void engine_states::after_frame(int64_t f) {
    CKIpionManager *phys = phys_ ? phys_ : engine_.physics();
    if (!phys) return;
    const std::string text = bmmo::physics::drain_event_log(phys);
    bmmo::session::parse_event_log(text, [&](const std::string &kind, const std::string &entry) {
        if (kind != "recipe") return;
        birth b{f, {}};
        if (bmmo::session::parse_recipe_event(entry, b.body)) {
            lifetime_[b.body.name] = births_->size();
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
    return n;
}

size_t engine_states::total_bytes() const {
    size_t n = 0;
    for (auto &[f, s] : states_) n += s->host.size() + s->ck.size() + s->blob.size() + s->physics_size();
    return n;
}

bool engine_states::maybe_capture(int64_t frame, double game_time_ms, bool ready, std::string &error) {
    if (!ready || lost_ || game_time_ms < next_mark_) return false;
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
    last_ = capture_info{};
    last_.frame = frame;
    last_.host = s->host.size();
    last_.ck = s->ck.size();
    for (int p = 0; p < CK_PART_COUNT; ++p) last_.ck_parts[p] = s->ck.parts[p].size();
    last_.blob = s->blob.size();
    last_.physics = s->physics_size();
    last_.total = last_.host + last_.ck + last_.blob + last_.physics;
    states_[frame] = std::move(s);   // a capture at a frame that holds a state replaces it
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
        states_.erase(victim);
    }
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
    for (int p = 0; p < CK_PART_COUNT; ++p) hex(ck_part_name(p), s.ck.parts[p]);
    char line[160];
    std::snprintf(line, sizeof(line), "rand state %08x, ticks %llu, last id %d, %zu ids differ from the first state\n",
                  s.rand_state, static_cast<unsigned long long>(s.ticks), s.ck.object_count, s.ck.object_diff.size());
    out += line;
    out += "bodies " + std::to_string(s.bodies.size()) + ":";
    for (const std::string &b : s.bodies) out += " " + b;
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
    BtsCkAccess::capture(ctx_, s.ck, base_);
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
    s.contact_records.resize(256);
    const int records = BtsContactRecordsGet(ctx_, s.contact_records.data(), 256);
    if (records > 256) {
        error = "more than 256 contact records";
        return false;
    }
    s.contact_records.resize(static_cast<size_t>(records));
    if (!bmmo::physics::callbacks_get(phys_, s.queue, error)) return false;
    s.bodies.clear();
    for (const auto &b : bmmo::physics::physics_direct(phys_).list_bodies()) s.bodies.emplace_back(b.name);
    // Sorted: the body table's order is its hash layout, not state (the game only finds, counts and clears it).
    std::sort(s.bodies.begin(), s.bodies.end());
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
    if (a.blob != b.blob)
        return "physics blob: " + bmmo::physics::diff_savestate(a.blob.data(), a.blob.size(), b.blob.data(),
                                                                b.blob.size(), false, 2);
    // last, so that a world change shows before the rand stream it may have moved
    if (a.rand_state != b.rand_state) return "rand state";
    return "";
}

restore_info engine_states::restore(int64_t frame_max) {
    restore_info out;
    const auto t0 = std::chrono::steady_clock::now();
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
    state &s = *(--it)->second;   // not changed by a restore (only the corruption control writes it)
    out.frame = s.frame;

    // ---- check: nothing changes before every step is known to be possible
    ck_plan plan;
    // A state later than the world (a restore forward): its tick count is ahead of the engine's.
    if (!BtsCkAccess::check(ctx_, s.ck, plan, out.reason, s.ticks > BtsHostAccess::ticks(engine_))) return out;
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
            life != s.lifetimes.end() && life->second < births_->size() ? &(*births_)[life->second].body : nullptr;
        if (!found) {
            out.reason = "the body " + n + " has no known birth";
            return out;
        }
        if (!ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(n.c_str()), CKCID_3DENTITY, nullptr)) {
            out.reason = "the body " + n + " has no entity";
            return out;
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
                        return out;
                    }
                    spring = handled = true;
                }
            const bool same = std::binary_search(holding_now.begin(), holding_now.end(), std::make_pair(id, value));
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
                return out;
            }
        }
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
    BtsCkAccess::destroy_born(ctx_, plan);                             // T3
    if (!BtsCkAccess::restore_ck(ctx_, s.ck, config_.options, e, &out.calculators_parsed)) return lose(e);   // C1-C8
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
    if (!bmmo::physics::set_physics_globals(phys_, s.globals, e)) return lose(e);   // P4
    bmmo::physics::savestate_report report;                                          // P5
    if (!bmmo::physics::set_savestate(phys_, s.blob.data(), s.blob.size(), bmmo::physics::SAVESTATE_STRICT, e, &report))
        return lose("the physics: " + e);
    next_mark_ = s.next_mark;
    lifetime_ = s.lifetimes;
    if (!BtsCkAccess::restore_final(ctx_, s.ck, config_.options, e)) return lose(e);   // E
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
            !BtsCkAccess::restore_final(ctx_, s.ck, config_.options, e) ||
            !bmmo::physics::get_savestate(phys_, s.blob, e, nullptr))
            return lose("--ss-corrupt: " + e);
    }

    // ---- verify: a capture now must equal the stored state
    const auto v0 = std::chrono::steady_clock::now();
    state again;
    std::shared_ptr<const ck_baseline> base = base_;
    if (!capture(again, s.frame, e)) return lose("the verify capture failed: " + e);
    const std::string diff = compare(s, again, config_.options);
    out.verify_ms = ms_since(v0);
    if (!diff.empty()) return lose("the world after the restore differs from the state in " + diff);
    if (config_.witness && s.witness && again.witness) out.witness = BtsCkAccess::compare_witness(ctx_, *s.witness, *again.witness);
    // States after s stay: they were taken on the same input (the caller drops states an edit made stale).
    out.ok = true;
    return out;
}

}  // namespace bts_ss

#endif
