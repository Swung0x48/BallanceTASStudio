#include "trace.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <numbers>

namespace bts {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

const char* const kKeyNames[] = {"up", "down", "left", "right", "shift", "space", "q", "esc", "enter"};

std::vector<Field> make_fields() {
    using T = FieldType;
    std::vector<Field> f;
    auto add = [&](const std::string& name, size_t off, T type, int count, uint16_t need = 0, int contact = -1) {
        f.push_back({name, static_cast<uint32_t>(off), type, static_cast<uint8_t>(count), need,
                     static_cast<int8_t>(contact)});
    };
#define OFF(m) offsetof(bts_trace_record, m)
    add("frame", OFF(frame), T::I64, 1);
    add("delta_ms", OFF(delta_ms), T::F32, 1);
    add("keys", OFF(keys), T::U32, 1);
    add("game_time_ms", OFF(game_time_ms), T::F64, 1);
    add("sr_ms", OFF(sr_ms), T::F64, 1);
    add("ivp_time", OFF(ivp_time), T::F64, 1);
    add("psi_count", OFF(psi_count), T::U32, 1);
    add("psis_this_frame", OFF(psis_this_frame), T::U16, 1);
    add("flags", OFF(flags), T::U16, 1);
    add("ball_type", OFF(ball_type), T::U8, 1);
    add("contact_count", OFF(contact_count), T::U8, 1);
    add("contact_total", OFF(contact_total), T::U8, 1);
    add("sector", OFF(sector), T::I32, 1);
    add("points", OFF(points), T::I32, 1);
    add("lives", OFF(lives), T::I32, 1);
    add("life_bonus", OFF(life_bonus), T::I32, 1);
    add("followers", OFF(followers), T::U8, 1);
    add("ball_name", OFF(ball_name), T::U32, 1);
    add("ball_matrix", OFF(ball_matrix), T::F32, 12, BTS_TF_BALL);
    add("ivp_pos", OFF(ivp_pos), T::F64, 3, BTS_TF_IVP);
    add("ivp_quat", OFF(ivp_quat), T::F64, 4, BTS_TF_IVP);
    add("velocity", OFF(velocity), T::F32, 3, BTS_TF_IVP);
    add("angular_velocity", OFF(angular_velocity), T::F32, 3, BTS_TF_IVP);
    add("camera_pos", OFF(camera_pos), T::F32, 3, BTS_TF_CAMERA);
    add("camera_dir", OFF(camera_dir), T::F32, 3, BTS_TF_CAMERA);
    add("camera_yaw", OFF(camera_yaw), T::F32, 1, BTS_TF_CAMERA);
    for (int c = 0; c < BTS_TRACE_CONTACTS; ++c) {
        std::string p = "contact" + std::to_string(c) + ".";
        size_t base = OFF(contacts) + c * sizeof(bts_trace_contact);
        add(p + "other", base + offsetof(bts_trace_contact, other), T::U32, 1, 0, c);
        add(p + "kind", base + offsetof(bts_trace_contact, kind), T::U32, 1, 0, c);
        add(p + "normal", base + offsetof(bts_trace_contact, normal), T::F32, 3, 0, c);
        add(p + "point", base + offsetof(bts_trace_contact, point), T::F32, 3, 0, c);
        add(p + "pressure", base + offsetof(bts_trace_contact, pressure), T::F32, 1, 0, c);
        add(p + "gap", base + offsetof(bts_trace_contact, gap), T::F32, 1, 0, c);
    }
    add("push_keys", OFF(push_keys), T::F32, 3, BTS_TF_FORCES);
    add("push_other", OFF(push_other), T::F32, 3, BTS_TF_FORCES);
    add("inv_mass", OFF(inv_mass), T::F32, 1, BTS_TF_FORCES);
    add("damp_scale", OFF(damp_scale), T::F32, 1, BTS_TF_FORCES);
    add("gravity", OFF(gravity), T::F32, 3, BTS_TF_FORCES);
    add("psi_dt", OFF(psi_dt), T::F32, 1, BTS_TF_FORCES);
    // the contacts' collision pieces (record version 3); the 64-bit id as two halves, so a channel holds it exactly
    for (int c = 0; c < BTS_TRACE_CONTACTS; ++c) {
        std::string p = "piece" + std::to_string(c) + ".";
        size_t base = OFF(pieces) + c * sizeof(bts_trace_piece);
        add(p + "id_lo", base + offsetof(bts_trace_piece, id), T::U32, 1, 0, c);
        add(p + "id_hi", base + offsetof(bts_trace_piece, id) + 4, T::U32, 1, 0, c);
        add(p + "feature", base + offsetof(bts_trace_piece, feature), T::U16, 1, 0, c);
        add(p + "index", base + offsetof(bts_trace_piece, index), T::U16, 3, 0, c);
        add(p + "matrix", base + offsetof(bts_trace_piece, matrix), T::F32, 12, 0, c);
    }
#undef OFF
    return f;
}

size_t type_size(FieldType t) {
    switch (t) {
        case FieldType::F64:
        case FieldType::I64: return 8;
        case FieldType::F32:
        case FieldType::I32:
        case FieldType::U32: return 4;
        case FieldType::U16: return 2;
        case FieldType::U8: return 1;
    }
    return 0;
}

double to_double(FieldType t, const uint8_t* p) {
    switch (t) {
        case FieldType::F32: { float v; std::memcpy(&v, p, 4); return v; }
        case FieldType::F64: { double v; std::memcpy(&v, p, 8); return v; }
        case FieldType::I32: { int32_t v; std::memcpy(&v, p, 4); return v; }
        case FieldType::U32: { uint32_t v; std::memcpy(&v, p, 4); return v; }
        case FieldType::I64: { int64_t v; std::memcpy(&v, p, 8); return static_cast<double>(v); }
        case FieldType::U16: { uint16_t v; std::memcpy(&v, p, 2); return v; }
        case FieldType::U8: return *p;
    }
    return kNaN;
}

std::string component_suffix(const Field& f, int c) {
    if (f.count == 1) return "";
    if (f.count == 3 || f.count == 4) return std::string(".") + "xyzw"[c];
    return "." + std::to_string(c);
}

}  // namespace

const std::vector<ForceTerm>& force_terms() {
    static const std::vector<ForceTerm> terms = {
        {"total", "the ball's acceleration in its last PSI: the speed change over the physics time since the PSI before"},
        {"gravity", "gravity (the environment's)"},
        {"keys", "the keys' push: Gameplay_Ingame's SetPhysicsForce controllers on the ball x inverse mass, per PSI"},
        {"other", "the other SetPhysicsForce controllers on the ball (fans, ...) x inverse mass, per PSI"},
        {"damping", "the speed damping: the speed before the PSI x (damp_scale - 1); one PSI in the frame only"},
        {"contact", "what the contacts did: total - gravity - keys - other - damping; one PSI in the frame only"},
        {"normal", "the contact term along the contact's normal; one contact only"},
        {"friction", "the contact term across the contact's normal; one contact only"},
    };
    return terms;
}

namespace {

std::vector<ChannelDesc> make_channels() {
    std::vector<ChannelDesc> out;
    auto derived = [&](const char* name, const char* unit, const char* desc) {
        out.push_back({name, unit, desc, true, -1, 0});
    };
    derived("pos.x", "u", "ball position x (CK world matrix)");
    derived("pos.y", "u", "ball position y (up)");
    derived("pos.z", "u", "ball position z");
    derived("speed", "u/s", "|velocity|, IVP units per physics second");
    derived("hspeed", "u/s", "horizontal speed (x-z)");
    derived("vspeed", "u/s", "vertical speed (+ = up)");
    derived("accel_long", "u/s²", "horizontal acceleration along the horizontal velocity (+ = gaining speed), between PSIs, per physics second as the speed");
    derived("accel_lat", "u/s²", "horizontal acceleration across the horizontal velocity, + = to the right of the travel");
    derived("accel_vert", "u/s²", "vertical acceleration, + = up (-20 in free fall)");
    derived("accel.x", "u/s²", "acceleration x, world axes, between PSIs as accel_long");
    derived("accel.y", "u/s²", "acceleration y (up), world axes: accel_vert");
    derived("accel.z", "u/s²", "acceleration z, world axes");
    derived("heading", "deg", "direction of horizontal travel: 0 = +z, 90 = +x");
    derived("spin", "rad/s", "the ball's rotation speed, |angular velocity| (IVP core rot_speed)");
    derived("spin.x", "rad/s", "angular velocity x, world axes (rot_speed turned by ivp_quat); rolling straight ahead "
                               "it points to the right of the travel");
    derived("spin.y", "rad/s", "angular velocity y (up), world axes");
    derived("spin.z", "rad/s", "angular velocity z, world axes");
    derived("spin_heading", "deg", "horizontal direction of the rotation axis (the angular velocity): 0 = +z, 90 = +x");
    derived("spin_tilt", "deg", "the rotation axis above the horizontal, + = up");
    derived("distance", "u", "distance travelled by the ball (respawn jumps excluded)");
    derived("height", "u", "touching: centre to the lowest contact under it; else the centre above the floor");
    derived("contact", "", "0 airborne, else the first contact's kind (an unknown kind is 0 too); NaN without physics");
    derived("pressure", "", "sum of the stored contacts' friction pressure");
    derived("hs", "", "points + lives x life_bonus + the level bonus (100 x level)");
    derived("hs_pending", "", "20 x followers: the points of the small score balls still flying to the ball");
    derived("hs_total", "", "hs + hs_pending: the HS as the game counts it at the level end");
    derived("hs_glow", "", "the game's score box glow: 1 at a score message, fading to 0 over 500 ms of game time");
    derived("psi_phase", "", "PSIs the frame ran (up to 132 fps); above, frames since the last frame that ran one");
    derived("camera_quarter", "", "camera_yaw's nearest quarter turn, 0..3; NaN without a camera");
    derived("sector_time_ms", "ms", "SR time since the last checkpoint lit (or the SR start); NaN before the SR start");
    // The split of the ball's acceleration in its last PSI (record version 2, docs/core.md "Forces"), world axes.
    for (const ForceTerm& t : force_terms())
        for (int c = 0; c < 3; ++c)
            out.push_back({std::string("acc.") + t.id + "." + "xyz"[c], "u/s²", t.description, true, -1, c});
    for (int k = 0; k < 9; ++k)
        out.push_back({std::string("key.") + kKeyNames[k], "", "1 while the key is held", true, -1, k});
    const auto& f = trace_fields();
    for (size_t i = 0; i < f.size(); ++i) {
        // The one raw field the HS channels build on gets its meaning; the others are as the record defines them.
        const char* desc = f[i].name == "followers" ? "small score balls in flight to the ball (the engine's count; 0 "
                                                      "from engines that do not count them)"
                                                    : "trace field";
        for (int c = 0; c < f[i].count; ++c)
            out.push_back({f[i].name + component_suffix(f[i], c), "", desc, false, static_cast<int>(i), c});
    }
    return out;
}

// The score box glow's opacity since_ms of game time after the end of the frame before the score message that lit
// it (NaN: none yet).
double score_glow(double since_ms) {
    // The game's Gameplay_Energy script shows the glow at each Extrapoint message and fades it out in a straight line
    // over 500 ms of game time, then hides it (measured on the render engine's pictures, docs/core.md "hs_glow"). The
    // frame of the message already counts its own delta, so since_ms runs from the end of the frame before it. At
    // 132 fps the 66th delta sums to 500 within rounding; the game's glow is hidden there or below 1e-6, and the
    // margin makes that frame dark.
    constexpr double kFadeMs = 500, kMarginMs = 0.001;
    if (!(since_ms >= 0) || since_ms >= kFadeMs - kMarginMs) return 0;
    return 1 - since_ms / kFadeMs;
}

}  // namespace

uint32_t Field::elem_size() const { return static_cast<uint32_t>(type_size(type) * count); }

const std::vector<Field>& trace_fields() {
    static const std::vector<Field> f = make_fields();
    return f;
}

int field_index(const char* name) {
    const auto& f = trace_fields();
    for (size_t i = 0; i < f.size(); ++i)
        if (f[i].name == name) return static_cast<int>(i);
    return -1;
}

const std::vector<ChannelDesc>& channels() {
    static const std::vector<ChannelDesc> c = make_channels();
    return c;
}

const ChannelDesc* find_channel(const std::string& name) {
    for (const auto& c : channels())
        if (c.name == name) return &c;
    return nullptr;
}

}  // namespace bts

using bts::Field;
using bts::kNaN;
using bts::trace_fields;

void bts_trace::put(int64_t frame, const bts_trace_record& r) {
    const auto& f = trace_fields();
    if (columns_.empty()) columns_.resize(f.size());
    for (size_t i = 0; i < f.size(); ++i) {
        size_t es = f[i].elem_size();
        auto& col = columns_[i];
        if (col.size() < size_t(frame + 1) * es) col.resize(size_t(frame + 1) * es);
        std::memcpy(col.data() + size_t(frame) * es, reinterpret_cast<const uint8_t*>(&r) + f[i].offset, es);
    }
    count = std::max(count, frame + 1);
    ++generation;
}

void bts_trace::get(int64_t frame, bts_trace_record* r) const {
    std::memset(r, 0, sizeof *r);
    const auto& f = trace_fields();
    for (size_t i = 0; i < f.size(); ++i) {
        size_t es = f[i].elem_size();
        std::memcpy(reinterpret_cast<uint8_t*>(r) + f[i].offset, columns_[i].data() + size_t(frame) * es, es);
    }
}

std::string bts_trace::differs(int64_t frame, const bts_trace_record& r, int skip) const {
    bts_trace_record old;
    get(frame, &old);
    const auto& f = trace_fields();
    for (size_t i = 0; i < f.size(); ++i) {
        const Field& fd = f[i];
        if (static_cast<int>(i) == skip) continue;
        if (fd.need_flag && !(r.flags & fd.need_flag) && !(old.flags & fd.need_flag)) continue;
        if (fd.contact >= 0 && fd.contact >= r.contact_count && fd.contact >= old.contact_count) continue;
        if (std::memcmp(reinterpret_cast<const uint8_t*>(&r) + fd.offset, reinterpret_cast<const uint8_t*>(&old) + fd.offset,
                        fd.elem_size()) != 0)
            return fd.name;
    }
    return {};
}

void bts_trace::invalidate(int64_t k) {
    if (k >= valid) return;
    valid = std::max<int64_t>(k, 0);
    std::vector<Event> keep;
    for (auto& e : events) (e.ev.frame >= valid ? stale_events : keep).push_back(std::move(e));
    events = std::move(keep);
    std::stable_sort(stale_events.begin(), stale_events.end(),
                     [](const Event& a, const Event& b) { return a.ev.frame < b.ev.frame; });
    ++generation;
}

void bts_trace::truncate(int64_t n) {
    if (n >= count) return;
    count = n;
    valid = std::min(valid, n);
    const auto& f = trace_fields();
    for (size_t i = 0; i < columns_.size(); ++i) columns_[i].resize(size_t(n) * f[i].elem_size());
    // (events past the last record stay: they are the current run's, from its last tick)
    std::erase_if(stale_events, [&](const Event& e) { return e.ev.frame >= n; });
    ++generation;
}

void bts_trace::add_event(const bts_event& ev, std::string text) {
    events.push_back({ev, std::move(text)});
    ++generation;
}

void bts_trace::advance_valid(int64_t v) {
    if (v <= valid) return;
    valid = v;
    std::erase_if(stale_events, [&](const Event& e) { return e.ev.frame < valid; });
    ++generation;
}

double bts_trace::raw(int field, int component, int64_t frame) const {
    static const int flags_field = bts::field_index("flags");
    static const int ncontact_field = bts::field_index("contact_count");
    const Field& f = trace_fields()[field];
    if (f.need_flag && !(static_cast<uint32_t>(raw(flags_field, 0, frame)) & f.need_flag)) return kNaN;
    if (f.contact >= 0 && f.contact >= raw(ncontact_field, 0, frame)) return kNaN;
    size_t ts = bts::type_size(f.type);
    return bts::to_double(f.type, columns_[field].data() + size_t(frame) * f.elem_size() + ts * component);
}

const std::vector<double>& bts_trace::derived(const std::string& name) const {
    if (cache_generation_ != generation) {
        cache_.clear();
        cache_generation_ = generation;
    }
    auto it = cache_.find(name);
    if (it != cache_.end()) return it->second;
    auto& out = cache_[name];
    out.assign(size_t(count), kNaN);
    compute(name, out);
    return out;
}

// The split of the ball's speed change in a PSI (bts_trace_record's forces block): IVP damps the speed, adds the
// controllers' pushes, then gravity; the friction and collision solver runs after them, so with one PSI in the frame
// the contacts' part is what is left. With two or more PSIs in a frame only the total, gravity and the pushes are
// known (each PSI damps a speed the trace does not have).
const std::vector<bts::Forces>& bts_trace::forces() const {
    if (forces_generation_ == generation && forces_.size() == size_t(count)) return forces_;
    static const int f_vel = bts::field_index("velocity"), f_psis = bts::field_index("psis_this_frame"),
                     f_ivp = bts::field_index("ivp_time"), f_nc = bts::field_index("contact_count"),
                     f_keys = bts::field_index("push_keys"), f_other = bts::field_index("push_other"),
                     f_inv = bts::field_index("inv_mass"), f_scale = bts::field_index("damp_scale"),
                     f_grav = bts::field_index("gravity"), f_dt = bts::field_index("psi_dt"),
                     f_normal = bts::field_index("contact0.normal");
    bts::Forces none;
    for (auto& t : none.term)
        for (double& v : t) v = kNaN;
    forces_.assign(size_t(count), none);
    bts::Forces hold = none;
    int64_t last = -1;
    for (int64_t i = 0; i < count; ++i) {
        if (std::isnan(raw(f_vel, 0, i))) {
            last = -1, hold = none;
        } else if (raw(f_psis, 0, i) > 0) {
            hold = none;
            const double dt = raw(f_dt, 0, i), span = last >= 0 ? raw(f_ivp, 0, i) - raw(f_ivp, 0, last) : kNaN;
            if (last >= 0 && span > 0 && dt > 0) {
                double v0[3], v1[3];
                for (int c = 0; c < 3; ++c) v0[c] = raw(f_vel, c, last), v1[c] = raw(f_vel, c, i);
                const double inv = raw(f_inv, 0, i), scale = raw(f_scale, 0, i);
                for (int c = 0; c < 3; ++c) {
                    hold.term[bts::kAccTotal][c] = (v1[c] - v0[c]) / span;
                    hold.term[bts::kAccGravity][c] = raw(f_grav, c, i);
                    hold.term[bts::kAccKeys][c] = raw(f_keys, c, i) * inv / dt;
                    hold.term[bts::kAccOther][c] = raw(f_other, c, i) * inv / dt;
                }
                if (raw(f_psis, 0, i) == 1 && std::abs(span - dt) < dt * 1e-3) {
                    for (int c = 0; c < 3; ++c) {
                        hold.term[bts::kAccDamping][c] = v0[c] * (scale - 1) / dt;
                        hold.term[bts::kAccContact][c] = hold.term[bts::kAccTotal][c] - hold.term[bts::kAccGravity][c] -
                                                         hold.term[bts::kAccKeys][c] - hold.term[bts::kAccOther][c] -
                                                         hold.term[bts::kAccDamping][c];
                    }
                    if (raw(f_nc, 0, i) == 1) {
                        double n[3], dot = 0;
                        for (int c = 0; c < 3; ++c) n[c] = raw(f_normal, c, i), dot += n[c] * hold.term[bts::kAccContact][c];
                        for (int c = 0; c < 3; ++c) {
                            hold.term[bts::kAccNormal][c] = dot * n[c];
                            hold.term[bts::kAccFriction][c] = hold.term[bts::kAccContact][c] - dot * n[c];
                        }
                    }
                }
            }
            last = i;
        }
        forces_[size_t(i)] = hold;
    }
    forces_generation_ = generation;
    return forces_;
}

bool bts_trace::jumped(int64_t i) const {
    static const int f_flags = bts::field_index("flags");
    if (i <= 0 || static_cast<uint32_t>(raw(f_flags, 0, i)) & BTS_TF_IVP) return false;
    // The game's own moves of a ball without physics, such as a trafo drawing the ball in, are under 0.1 unit per
    // frame (level 2, measured).
    const auto &x = derived("pos.x"), &y = derived("pos.y"), &z = derived("pos.z");
    return std::hypot(x[i] - x[i - 1], y[i] - y[i - 1], z[i] - z[i - 1]) > 1.0;
}

void bts_trace::compute(const std::string& name, std::vector<double>& out) const {
    static const int f_matrix = bts::field_index("ball_matrix"), f_vel = bts::field_index("velocity"),
                     f_psis = bts::field_index("psis_this_frame"), f_ivp = bts::field_index("ivp_time"),
                     f_flags = bts::field_index("flags"), f_nc = bts::field_index("contact_count"),
                     f_kind = bts::field_index("contact0.kind"), f_points = bts::field_index("points"),
                     f_lives = bts::field_index("lives"), f_bonus = bts::field_index("life_bonus"),
                     f_keys = bts::field_index("keys");
    const int64_t n = count;
    // The engine reports the level's ball from the load on, at the origin, until the level places it. The game makes
    // it the active ball (the first BALL_CHANGE event) on the frame it does; before that the ball has no position.
    int64_t placed = INT64_MAX;
    for (const auto* list : {&events, &stale_events})
        for (const auto& e : *list)
            if (e.ev.kind == BTS_EV_BALL_CHANGE) placed = std::min(placed, e.ev.frame);
    if (placed == INT64_MAX) placed = 0;
    auto pos = [&](int64_t i, int c) { return i < placed ? kNaN : raw(f_matrix, 9 + c, i); };
    auto vel = [&](int64_t i, int c) { return raw(f_vel, c, i); };
    auto physics = [&](int64_t i) { return (static_cast<uint32_t>(raw(f_flags, 0, i)) & BTS_TF_IVP) != 0; };

    if (name.rfind("pos.", 0) == 0) {
        int c = name[4] - 'x';
        for (int64_t i = 0; i < n; ++i) out[i] = pos(i, c);
    } else if (name == "speed") {
        for (int64_t i = 0; i < n; ++i) out[i] = std::hypot(vel(i, 0), vel(i, 1), vel(i, 2));
    } else if (name == "hspeed") {
        for (int64_t i = 0; i < n; ++i) out[i] = std::hypot(vel(i, 0), vel(i, 2));
    } else if (name == "vspeed") {
        for (int64_t i = 0; i < n; ++i) out[i] = vel(i, 1);
    } else if (name == "heading") {
        for (int64_t i = 0; i < n; ++i)
            if (std::hypot(vel(i, 0), vel(i, 2)) > 1e-3)
                out[i] = std::fmod(std::atan2(vel(i, 0), vel(i, 2)) * 180 / std::numbers::pi + 360, 360);
    } else if (name.rfind("spin", 0) == 0) {
        // The core's rot_speed is in the core's axes; ivp_quat turns them into the world's (world = q x local x q*).
        static const int f_rot = bts::field_index("angular_velocity"), f_quat = bts::field_index("ivp_quat");
        for (int64_t i = 0; i < n; ++i) {
            if (!physics(i) || std::isnan(raw(f_rot, 0, i))) continue;
            const double qx = raw(f_quat, 0, i), qy = raw(f_quat, 1, i), qz = raw(f_quat, 2, i), qw = raw(f_quat, 3, i);
            const double vx = raw(f_rot, 0, i), vy = raw(f_rot, 1, i), vz = raw(f_rot, 2, i);
            // v + 2w (q x v) + 2 q x (q x v)
            const double tx = 2 * (qy * vz - qz * vy), ty = 2 * (qz * vx - qx * vz), tz = 2 * (qx * vy - qy * vx);
            const double w[3] = {vx + qw * tx + (qy * tz - qz * ty), vy + qw * ty + (qz * tx - qx * tz),
                                 vz + qw * tz + (qx * ty - qy * tx)};
            const double size = std::hypot(w[0], w[1], w[2]), flat = std::hypot(w[0], w[2]);
            if (name == "spin") out[i] = size;
            else if (name.size() == 6 && name[4] == '.') out[i] = w[name[5] - 'x'];
            else if (name == "spin_heading" && flat > 1e-3)
                out[i] = std::fmod(std::atan2(w[0], w[2]) * 180 / std::numbers::pi + 360, 360);
            else if (name == "spin_tilt" && size > 1e-3) out[i] = std::atan2(w[1], flat) * 180 / std::numbers::pi;
        }
    } else if (name == "accel_long" || name == "accel_lat" || name == "accel_vert" || name.rfind("accel.", 0) == 0) {
        // The velocity changes only at a PSI (at 264 fps every second frame repeats it), so differentiate between
        // PSI frames over the physics clock and hold the value in between. Without physics there is nothing to hold.
        // Three axes: along and across the horizontal velocity (the vertical speed is in neither, so a falling ball
        // does not read as speeding up), and the vertical axis.
        // And the world axes (accel.x, .y, .z).
        const bool lat = name == "accel_lat", vert = name == "accel_vert";
        const int axis = name.rfind("accel.", 0) == 0 ? name[6] - 'x' : -1;
        int64_t last = -1;
        double hold = kNaN;
        for (int64_t i = 0; i < n; ++i) {
            if (std::isnan(vel(i, 0))) {
                last = -1, hold = kNaN;
            } else if (raw(f_psis, 0, i) > 0) {
                if (last >= 0) {
                    double dt = raw(f_ivp, 0, i) - raw(f_ivp, 0, last);
                    if (dt > 0) {
                        double a[3], v[3];
                        for (int c = 0; c < 3; ++c) v[c] = vel(i, c), a[c] = (v[c] - vel(last, c)) / dt;
                        double h = std::hypot(v[0], v[2]);
                        if (axis >= 0)
                            hold = a[axis];
                        else if (vert)
                            hold = a[1];
                        else if (lat)
                            hold = h > 1e-3 ? (a[0] * v[2] - a[2] * v[0]) / h : kNaN;
                        else
                            hold = h > 1e-3 ? (a[0] * v[0] + a[2] * v[2]) / h : kNaN;
                    }
                }
                last = i;
            }
            out[i] = hold;
        }
    } else if (name == "distance") {
        double d = 0;
        for (int64_t i = 0; i < n; ++i) {
            if (i > 0 && !jumped(i)) {
                double step =
                    std::hypot(pos(i, 0) - pos(i - 1, 0), pos(i, 1) - pos(i - 1, 1), pos(i, 2) - pos(i - 1, 2));
                if (!std::isnan(step)) d += step;
            }
            out[i] = d;
        }
    } else if (name == "height") {
        // Resting on something: the distance from the centre to the lowest contact point under it (the vertical line
        // from the centre misses the surface on an edge, a bank or a pair of rails). Otherwise the highest walkable
        // surface below. A contact is under the ball when its point lies below the centre by at least a quarter of its
        // distance from it (an assumption, docs/core.md: rails ridden give 0.35 and more on SR01, side contacts in the
        // air up to 0.24 on HS04).
        static const int f_point[BTS_TRACE_CONTACTS] = {
            bts::field_index("contact0.point"), bts::field_index("contact1.point"), bts::field_index("contact2.point"),
            bts::field_index("contact3.point")};
        for (int64_t i = 0; i < n; ++i) {
            double x = pos(i, 0), y = pos(i, 1), z = pos(i, 2);
            if (std::isnan(x)) continue;
            double low_y = INFINITY, low_d = kNaN;
            for (int c = 0; c < BTS_TRACE_CONTACTS; ++c) {
                double py = raw(f_point[c], 1, i);  // NaN past contact_count
                double d = std::hypot(raw(f_point[c], 0, i) - x, py - y, raw(f_point[c], 2, i) - z);
                if (y - py >= d / 4 && py < low_y) low_y = py, low_d = d;
            }
            if (!std::isnan(low_d)) {
                out[i] = low_d;
            } else if (level_data) {
                // The vertical line from the centre; where it meets nothing (over a gap, between rails, past a floor
                // edge), the ball as a sphere dropped straight down: height = y - y_t + r, r at touchdown.
                double fy = level_data->floor_y(x, y, z);
                if (std::isnan(fy)) fy = level_data->sphere_rest_y(x, y, z, bts::kBallRadius) - bts::kBallRadius;
                out[i] = y - fy;
            }
        }
    } else if (name == "contact") {
        for (int64_t i = 0; i < n; ++i) {
            if (!physics(i)) continue;
            bool air = (static_cast<uint32_t>(raw(f_flags, 0, i)) & BTS_TF_AIRBORNE) || raw(f_nc, 0, i) == 0;
            out[i] = air ? 0 : raw(f_kind, 0, i);
        }
    } else if (name == "pressure") {
        int fp[BTS_TRACE_CONTACTS];
        for (int c = 0; c < BTS_TRACE_CONTACTS; ++c)
            fp[c] = bts::field_index(("contact" + std::to_string(c) + ".pressure").c_str());
        for (int64_t i = 0; i < n; ++i) {
            if (!physics(i)) continue;
            double s = 0;
            for (int c = 0; c < BTS_TRACE_CONTACTS; ++c) {
                double p = raw(fp[c], 0, i);
                if (!std::isnan(p)) s += p;
            }
            out[i] = s;
        }
    } else if (name == "hs") {
        // The level bonus is 100 x the level number: the retail score screen's value on every finished reference
        // record (levels 1 to 12; `hs_level_bonus` of their metadata). The small balls in flight are hs_pending.
        const double bonus = level > 0 ? 100.0 * level : 0.0;
        for (int64_t i = 0; i < n; ++i)
            out[i] = raw(f_points, 0, i) + raw(f_lives, 0, i) * raw(f_bonus, 0, i) + bonus;
    } else if (name == "hs_pending") {
        // Each small ball adds 20 points when it reaches the ball; the game's final score adds 20 for each one still
        // in flight at the end (docs/engine.md 3.2: hs + this equals the retail HS on every finished reference record).
        static const int f_followers = bts::field_index("followers");
        for (int64_t i = 0; i < n; ++i) out[i] = 20.0 * raw(f_followers, 0, i);
    } else if (name == "hs_total") {
        const auto &hs = derived("hs"), &pending = derived("hs_pending");
        for (int64_t i = 0; i < n; ++i) out[i] = hs[size_t(i)] + pending[size_t(i)];
    } else if (name == "hs_glow") {
        std::vector<int64_t> at;  // frames of the EXTRA_POINT events, the stale ones for the stale frames
        for (const auto* list : {&events, &stale_events})
            for (const auto& e : *list)
                if (e.ev.kind == BTS_EV_EXTRA_POINT && e.ev.frame >= 0 && e.ev.frame < n) at.push_back(e.ev.frame);
        std::sort(at.begin(), at.end());
        static const int f_time = bts::field_index("game_time_ms");
        size_t k = 0;
        int64_t last = -1;
        for (int64_t i = 0; i < n; ++i) {
            for (; k < at.size() && at[k] <= i; ++k) last = at[k];
            double since = last < 0 ? kNaN : raw(f_time, 0, i) - (last > 0 ? raw(f_time, 0, last - 1) : 0.0);
            out[i] = bts::score_glow(since);
        }
    } else if (name == "psi_phase") {
        // The physics runs at 132 PSIs per game second (design 2). Up to 132 fps a frame runs whole PSIs: its count.
        // Above, a PSI falls every fps / 132 frames: the frame's place in that cycle, 1 on a frame that ran one.
        // Assumption: the place counts from the last frame that ran a PSI, not from the timer's own phase.
        static const int f_delta = bts::field_index("delta_ms");
        int64_t last = -1;
        for (int64_t i = 0; i < n; ++i) {
            double d = raw(f_delta, 0, i);
            if (d > 0) out[i] = 1000.0 / d < 132.5 ? raw(f_psis, 0, i) : double(i - last);
            if (raw(f_psis, 0, i) > 0) last = i;
        }
    } else if (name == "camera_quarter") {
        // Assumption (the GUI's reading before this channel): the game's camera turns in quarter turns, so its yaw's
        // nearest quarter names the view; SR01's yaw takes three values, each within 2e-6 rad of a quarter.
        static const int f_yaw = bts::field_index("camera_yaw");
        for (int64_t i = 0; i < n; ++i) {
            if (!(static_cast<uint32_t>(raw(f_flags, 0, i)) & BTS_TF_CAMERA)) continue;
            double q = std::round(raw(f_yaw, 0, i) / (std::numbers::pi / 2));
            out[i] = std::fmod(std::fmod(q, 4) + 4, 4);
        }
    } else if (name == "sector_time_ms") {
        static const int f_sr = bts::field_index("sr_ms");
        std::vector<int64_t> lit;  // frames of the current version's checkpoint events
        for (const auto& e : events)
            if (e.ev.kind == BTS_EV_SECTOR) lit.push_back(e.ev.frame);
        std::sort(lit.begin(), lit.end());
        size_t k = 0;
        double start = 0;
        for (int64_t i = 0; i < n; ++i) {
            for (; k < lit.size() && lit[k] <= i; ++k)
                if (lit[k] >= 0 && lit[k] < n && raw(f_sr, 0, lit[k]) >= 0) start = raw(f_sr, 0, lit[k]);
            double sr = raw(f_sr, 0, i);
            if (sr >= 0) out[i] = sr - start;
        }
    } else if (name.rfind("acc.", 0) == 0) {
        const bts::ChannelDesc* d = bts::find_channel(name);
        const std::string term = name.substr(4, name.size() - 6);
        int t = 0;
        while (t < int(bts::force_terms().size()) && term != bts::force_terms()[size_t(t)].id) ++t;
        const auto& all = forces();
        for (int64_t i = 0; i < n; ++i) out[i] = all[size_t(i)].term[t][d->component];
    } else if (name.rfind("key.", 0) == 0) {
        int bit = bts::find_channel(name)->component;
        for (int64_t i = 0; i < n; ++i) out[i] = static_cast<uint32_t>(raw(f_keys, 0, i)) >> bit & 1u;
    }
}

void bts_trace::channel(const std::string& name, int64_t first, int64_t n, double* out) const {
    const bts::ChannelDesc* c = bts::find_channel(name);
    if (!c) bts::fail(BTS_E_NOT_FOUND, "no channel " + name);
    if (first < 0 || n < 0 || first + n > count) bts::fail(BTS_E_RANGE, "frames outside the trace");
    if (c->derived) {
        const auto& d = derived(name);
        std::copy(d.begin() + first, d.begin() + first + n, out);
    } else {
        for (int64_t i = 0; i < n; ++i) out[i] = raw(c->field, c->component, first + i);
    }
}

double bts_trace::sr_f32() const {
    if (state != BTS_TRACE_COMPLETE || end_reason != BTS_END_FINISH || !(sr_ms >= 0) || valid != count || !count)
        return -1;
    static const int f_delta = bts::field_index("delta_ms"), f_sr = bts::field_index("sr_ms");
    static const int f_flags = bts::field_index("flags");
    // The deltas of the frames the timer counted, summed in float32; then the tail frames after the last record
    // (LevelFinish's), which repeat its delta. The engine does not send their count (bts_proto.h): it is what the
    // double SR gained after the last record, in deltas.
    float sum = 0;
    for (int64_t i = 0; i < count; ++i)
        if (static_cast<uint32_t>(raw(f_flags, 0, i)) & BTS_TF_SR_RUNNING) sum += static_cast<float>(raw(f_delta, 0, i));
    float last = static_cast<float>(raw(f_delta, 0, count - 1));
    double last_sr = raw(f_sr, 0, count - 1);
    if (last > 0 && last_sr >= 0)
        for (int64_t k = std::llround((sr_ms - last_sr) / last); k > 0; --k) sum += last;
    return sum;
}

const bts_trace::Event& bts_trace::event_at(int64_t index, bool* stale) const {
    if (merged_generation_ != generation) {
        merged_.clear();
        for (const auto& e : events) merged_.push_back({&e, false});
        for (const auto& e : stale_events) merged_.push_back({&e, true});
        std::stable_sort(merged_.begin(), merged_.end(),
                         [](const auto& a, const auto& b) { return a.first->ev.frame < b.first->ev.frame; });
        merged_generation_ = generation;
    }
    *stale = merged_[size_t(index)].second;
    return *merged_[size_t(index)].first;
}
