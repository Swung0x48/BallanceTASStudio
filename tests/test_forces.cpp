// The split of the ball's acceleration in a PSI (the acc.* channels, docs/core.md "Forces") on synthetic records.
#include "common.hpp"

#include <cmath>

namespace {

double at(bts_trace* t, const char* channel, int64_t frame) {
    double v = 0;
    REQUIRE_OK(bts_trace_channel(t, channel, frame, 1, &v));
    return v;
}

}  // namespace

TEST_CASE("the acceleration splits into gravity, the keys' push, damping and the contact") {
    // A wood ball (mass 1.9, damping 0.9) at one PSI a frame of 1/66 physics second: frame 1 in the air with a key
    // held, frame 2 on a floor (normal pointing down from the ball) that takes away the fall of one PSI, frame 3 two
    // PSIs in one frame.
    const double dt = 1.0 / 66, scale = 1 - dt * 0.9, inv = 1 / 1.9, push = 0.43;
    std::vector<bts_trace_record> recs(4);
    double v[3] = {10, 0, 0};
    for (size_t i = 0; i < recs.size(); ++i) {
        bts_trace_record& r = recs[i];
        r.frame = int64_t(i);
        r.delta_ms = 1000.0f / 132;
        r.psis_this_frame = i == 3 ? 2 : 1;
        r.ivp_time = dt * double(i) + (i == 3 ? dt : 0);
        r.flags = BTS_TF_BALL | BTS_TF_IVP | BTS_TF_FORCES;
        r.push_keys[0] = float(push);
        r.inv_mass = float(inv);
        r.damp_scale = float(scale);
        r.gravity[1] = -20;
        r.psi_dt = float(dt);
        if (i > 0) {
            double next[3];
            for (int c = 0; c < 3; ++c) next[c] = v[c] * double(r.damp_scale);
            next[0] += double(r.push_keys[0]) * double(r.inv_mass);
            next[1] += -20.0 * double(r.psi_dt);
            if (i == 2) next[1] += 20.0 * double(r.psi_dt);  // the floor holds the ball up
            for (int c = 0; c < 3; ++c) v[c] = next[c];
        }
        if (i == 2) {
            r.contact_count = r.contact_total = 1;
            r.contacts[0].normal[1] = -1;
        } else {
            r.flags |= BTS_TF_AIRBORNE;
        }
        for (int c = 0; c < 3; ++c) r.velocity[c] = float(v[c]);
    }
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), int64_t(recs.size()), nullptr, &t));
    const double tol = 4e-3;  // the record's floats, in u/s²
    CHECK(std::isnan(at(t, "acc.total.x", 0)));  // no PSI before the first
    CHECK(at(t, "acc.keys.x", 1) == doctest::Approx(push * inv / dt).epsilon(1e-6));
    CHECK(at(t, "acc.gravity.y", 1) == doctest::Approx(-20));
    CHECK(at(t, "acc.damping.x", 1) == doctest::Approx(10 * (scale - 1) / dt).epsilon(1e-5));
    CHECK(std::abs(at(t, "acc.contact.y", 1)) < tol);
    CHECK(std::abs(at(t, "acc.contact.x", 1)) < tol);
    // on the floor: the contact is the support, +20 u/s² up (it cancels gravity), and no friction
    CHECK(at(t, "acc.contact.y", 2) == doctest::Approx(20).epsilon(1e-3));
    CHECK(at(t, "acc.normal.y", 2) == doctest::Approx(20).epsilon(1e-3));
    CHECK(std::abs(at(t, "acc.friction.x", 2)) < tol);
    // two PSIs in the frame: the total and the pushes, no damping or contact
    CHECK(!std::isnan(at(t, "acc.total.x", 3)));
    CHECK(!std::isnan(at(t, "acc.keys.x", 3)));
    CHECK(std::isnan(at(t, "acc.damping.x", 3)));
    CHECK(std::isnan(at(t, "acc.contact.y", 3)));
    bts_trace_free(t);
}

TEST_CASE("spin: the core's rot_speed in world axes, its size, the axis's heading and tilt") {
    // Frame 0: the core turned 90 degrees about world y (q = (0, sin 45, 0, cos 45)), so its x axis is world -z: a
    // rot_speed of 7.5 about the core's x is 7.5 about world -z (axis heading 180, level). Frame 1: no turn, the
    // rot_speed (3, 4, 0): axis heading 90 (+x), tilt atan(4/3) up. Frame 2: no physics object.
    std::vector<bts_trace_record> recs(3);
    const double h = std::sqrt(0.5);
    for (size_t i = 0; i < recs.size(); ++i) {
        recs[i].frame = int64_t(i);
        recs[i].delta_ms = 1000.0f / 132;
        recs[i].flags = BTS_TF_BALL | (i < 2 ? BTS_TF_IVP : 0);
        recs[i].ivp_quat[3] = 1;
    }
    recs[0].ivp_quat[1] = h, recs[0].ivp_quat[3] = h;
    recs[0].angular_velocity[0] = 7.5f;
    recs[1].angular_velocity[0] = 3, recs[1].angular_velocity[1] = 4;
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), int64_t(recs.size()), nullptr, &t));
    CHECK(at(t, "spin", 0) == doctest::Approx(7.5));
    CHECK(std::abs(at(t, "spin.x", 0)) < 1e-9);
    CHECK(at(t, "spin.z", 0) == doctest::Approx(-7.5));
    CHECK(at(t, "spin_heading", 0) == doctest::Approx(180));
    CHECK(std::abs(at(t, "spin_tilt", 0)) < 1e-9);
    CHECK(at(t, "spin", 1) == doctest::Approx(5));
    CHECK(at(t, "spin_heading", 1) == doctest::Approx(90));
    CHECK(at(t, "spin_tilt", 1) == doctest::Approx(std::atan2(4.0, 3.0) * 180 / 3.14159265358979323846));
    CHECK(std::isnan(at(t, "spin", 2)));
    CHECK(std::isnan(at(t, "spin_heading", 2)));
    bts_trace_free(t);
}
