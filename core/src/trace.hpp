// The trace store (design 9): every field of bts_trace_record kept as its own column, the events, and the derived
// channels of design 12.1.
#pragma once

#include "common.hpp"
#include "level.hpp"

#include <map>
#include <string>

namespace bts {

enum class FieldType : uint8_t { F32, F64, I32, U32, I64, U16, U8 };

struct Field {
    std::string name;
    uint32_t offset;     // in bts_trace_record
    FieldType type;
    uint8_t count;       // components
    uint16_t need_flag;  // the bts_trace_flags bit that makes the field valid (0 = always)
    int8_t contact;      // contact slot, valid while slot < contact_count; -1 = not a contact field
    uint32_t elem_size() const;
};

// Every field of the record except the reserved ones.
const std::vector<Field>& trace_fields();
int field_index(const char* name);  // into trace_fields(); -1 if none

struct ChannelDesc {
    std::string name, unit, description;
    bool derived = false;
    int field = -1;  // raw channels
    int component = 0;
};
const std::vector<ChannelDesc>& channels();
const ChannelDesc* find_channel(const std::string& name);

// The game's gravity, used as 1 g: Ballrain measured the wood ball's weight as mass 1.9 x gravity 20 (its
// features.py, pressure_scale). Units per physics second squared.
constexpr double kGravity = 20.0;
// The ball's collision radius (every ball type), as the engine's physics world builds the ball (BallanceMMO
// sim/physics_world.cpp). Units.
constexpr double kBallRadius = 2.0;

// The terms of the ball's acceleration in its last PSI (docs/core.md "Forces"), in this order.
enum ForceTermIndex { kAccTotal, kAccGravity, kAccKeys, kAccOther, kAccDamping, kAccContact, kAccNormal, kAccFriction,
                      kAccTerms };
struct ForceTerm {
    const char* id;           // the channel acc.<id>.x/y/z
    const char* description;
};
const std::vector<ForceTerm>& force_terms();
// One frame's terms in units per physics second squared (the speed's units per physics second), world axes (NaN: not known at that frame), held from the last frame that ran a PSI.
struct Forces {
    double term[kAccTerms][3];
};

}  // namespace bts

struct bts_trace {
    struct Event {
        bts_event ev{};
        std::string text;
    };

    int32_t level = 0;
    const bts_level* level_data = nullptr;
    bool standalone = false;

    int64_t count = 0;  // records held
    int64_t valid = 0;  // [0, valid) belong to the record's current version
    std::vector<Event> events;        // current
    std::vector<Event> stale_events;  // from older versions, at frames >= valid, until a new run replaces them

    int32_t state = BTS_TRACE_EMPTY;
    uint64_t version = 0;
    int32_t end_reason = -1;
    int32_t determinism_errors = 0;
    int64_t first_mismatch = -1;
    int64_t finish_frame = -1;
    double sr_ms = -1;
    uint64_t trace_hash = 0;
    std::string error, engine_build;

    // Raised by every change; channel caches are keyed by it.
    uint64_t generation = 0;

    void put(int64_t frame, const bts_trace_record& r);  // frame <= count
    void get(int64_t frame, bts_trace_record* r) const;
    // The name of the first field whose bits differ from the stored frame ("" if none). Invalid fields (flags) and
    // contact slots past contact_count are not compared, nor the field `skip` (a trace_fields() index; -1 = none).
    std::string differs(int64_t frame, const bts_trace_record& r, int skip = -1) const;
    // Frames from k on become stale (they keep showing until replaced).
    void invalidate(int64_t k);
    void truncate(int64_t n);
    void add_event(const bts_event& ev, std::string text);
    // Drops stale events below `valid` after valid advanced.
    void advance_valid(int64_t v);

    double raw(int field, int component, int64_t frame) const;
    void channel(const std::string& name, int64_t first, int64_t n, double* out) const;
    const std::vector<double>& derived(const std::string& name) const;
    // Whether the ball got to frame i without a path from frame i - 1: it has no physics object at i and moved more
    // than a unit (the game put it at a checkpoint). Distance, the map and the comparison break the route there.
    bool jumped(int64_t i) const;
    // Per frame, the split of the ball's acceleration (bts::Forces).
    const std::vector<bts::Forces>& forces() const;

    // The SR as a float32 timer would count it (bts_trace_sr_f32); -1 unless a run of this version finished the level.
    double sr_f32() const;

    const Event& event_at(int64_t index, bool* stale) const;
    int64_t event_count() const { return static_cast<int64_t>(events.size() + stale_events.size()); }

private:
    std::vector<std::vector<uint8_t>> columns_;  // per trace_fields() entry
    mutable std::map<std::string, std::vector<double>> cache_;
    mutable uint64_t cache_generation_ = ~0ull;
    mutable std::vector<std::pair<const Event*, bool>> merged_;
    mutable uint64_t merged_generation_ = ~0ull;
    mutable std::vector<bts::Forces> forces_;
    mutable uint64_t forces_generation_ = ~0ull;
    void compute(const std::string& name, std::vector<double>& out) const;
};
