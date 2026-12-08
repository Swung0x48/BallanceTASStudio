// Distance alignment on synthetic routes (a loop that crosses itself, a shortcut), the lateral sign, splits, and the
// map's orientation.
#include "common.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

namespace {

using P = std::array<double, 3>;

// A trace through the points, one frame each, `ms` of game time per frame. Velocity is the finite difference in
// physics time (2x game time, design 2). With sr_start >= 0 the SR timer counts from that frame on (and the trace has
// the SR_START event).
bts_trace* make_trace(const std::vector<P>& pts, double ms, int64_t sr_start = -1) {
    std::vector<bts_trace_record> recs(pts.size());
    double t = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        bts_trace_record& r = recs[i];
        t += ms;
        r.frame = int64_t(i);
        r.delta_ms = float(ms);
        r.game_time_ms = t;
        r.sr_ms = sr_start >= 0 && int64_t(i) >= sr_start ? ms * double(int64_t(i) - sr_start + 1) : -1;
        r.ivp_time = t * 0.002;
        r.psis_this_frame = 1;
        r.psi_count = uint32_t(i + 1);
        r.flags = BTS_TF_BALL | BTS_TF_IVP;
        r.ball_matrix[0] = r.ball_matrix[4] = r.ball_matrix[8] = 1;
        for (int c = 0; c < 3; ++c) r.ball_matrix[9 + c] = float(pts[i][c]);
        const P& prev = pts[i ? i - 1 : 0];
        for (int c = 0; c < 3; ++c) r.velocity[c] = float((pts[i][c] - prev[c]) / (ms * 0.002));
    }
    bts_trace* tr = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), int64_t(recs.size()), nullptr, &tr));
    if (sr_start >= 0) REQUIRE_OK(bts_trace_add_event(tr, BTS_EV_SR_START, sr_start, 0, 0, nullptr));
    return tr;
}

void line(std::vector<P>& out, P a, P b, double step) {
    double len = std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) + (b[2] - a[2]) * (b[2] - a[2]));
    int n = int(std::round(len / step));
    for (int i = out.empty() ? 0 : 1; i <= n; ++i) {
        double u = double(i) / n;
        out.push_back({a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u, a[2] + (b[2] - a[2]) * u});
    }
}

bts_compare_curve curve_of(bts_comparison* c) {
    bts_compare_curve cv{};
    REQUIRE_OK(bts_comparison_curve(c, &cv));
    return cv;
}

}  // namespace

TEST_CASE("alignment on a loop never jumps back across the crossing") {
    // Up a stick to the origin, once around a circle of radius 20 back through the origin, then on.
    std::vector<P> pts;
    line(pts, {0, 0, -60}, {0, 0, 0}, 0.25);
    const double pi = std::numbers::pi;
    int n = int(2 * pi * 20 / 0.25);
    for (int i = 1; i <= n; ++i) {
        double th = pi - 2 * pi * i / n;
        pts.push_back({20 + 20 * std::cos(th), 0, 20 * std::sin(th)});
    }
    pts.back() = {0, 0, 0};
    line(pts, {0, 0, 0}, {0, 0, 60}, 0.25);

    bts_trace* ref = make_trace(pts, 2.0);
    bts_trace* other = make_trace(pts, 2.2);  // the same line, 10 % slower
    bts_comparison* c = nullptr;
    REQUIRE_OK(bts_compare(ref, other, nullptr, &c));
    auto cv = curve_of(c);
    REQUIRE(cv.count == int64_t(pts.size()));
    double s = 0;
    int jumps = 0;
    for (int64_t i = 0; i < cv.count; ++i) {
        CHECK(cv.diverged[i] == 0);
        if (i > 0) {
            // The trace holds float positions; the arc length is summed from those.
            double dx = double(float(pts[i][0])) - double(float(pts[i - 1][0]));
            double dz = double(float(pts[i][2])) - double(float(pts[i - 1][2]));
            s += std::sqrt(dx * dx + dz * dz);
        }
        if (std::abs(cv.s[i] - s) > 1e-9) ++jumps;
        CHECK(cv.dt_ms[i] == doctest::Approx(0.2 * (i + 1)).epsilon(1e-9));
    }
    CHECK(jumps == 0);
    bts_comparison_free(c);
    bts_trace_free(ref);
    bts_trace_free(other);
}

TEST_CASE("a shortcut is flagged as diverged and rejoins further along the reference") {
    std::vector<P> a, b;
    line(a, {0, 0, 0}, {0, 0, 100}, 0.5);
    line(a, {0, 0, 100}, {50, 0, 100}, 0.5);
    line(a, {50, 0, 100}, {50, 0, 0}, 0.5);
    line(b, {0, 0, 0}, {0, 0, 50}, 0.5);
    line(b, {0, 0, 50}, {50, 0, 50}, 0.5);
    line(b, {50, 0, 50}, {50, 0, 0}, 0.5);
    bts_trace* ref = make_trace(a, 5);
    bts_trace* other = make_trace(b, 5);
    bts_comparison* c = nullptr;
    REQUIRE_OK(bts_compare(ref, other, nullptr, &c));
    auto cv = curve_of(c);
    int diverged = 0, after = 0;
    for (int64_t i = 0; i < cv.count; ++i) {
        const P& p = b[size_t(i)];
        // Diverged exactly where the shortcut is more than 4 units from the U (samples on the border are skipped).
        bool middle = p[2] == 50 && p[0] > 4 && p[0] < 46;
        if (std::abs(p[0] - 4) > 0.1 && std::abs(p[0] - 46) > 0.1) CHECK_MESSAGE(bool(cv.diverged[i]) == middle, "frame " << i);
        diverged += cv.diverged[i];
        if (p[0] == 50) {
            // On the last leg: s along the reference's U, and the time saved is the 100 units skipped.
            CHECK(cv.s[i] == doctest::Approx(200 + (50 - p[2])));
            CHECK(cv.dt_ms[i] == doctest::Approx(-1000));
            ++after;
        }
        if (cv.diverged[i]) CHECK(std::isnan(cv.dt_ms[i]));
    }
    CHECK(diverged > 0);
    CHECK(after == 101);
    bts_comparison_free(c);
    bts_trace_free(ref);
    bts_trace_free(other);
}

TEST_CASE("lateral offset is positive to the player's right; splits give the time delta per sector") {
    std::vector<P> a, right, left;
    line(a, {0, 0, 0}, {0, 0, 100}, 0.5);
    line(right, {1, 0, 0}, {1, 0, 100}, 0.5);
    line(left, {-1, 0, 0}, {-1, 0, 100}, 0.5);
    bts_trace* ref = make_trace(a, 5);
    bts_trace* r = make_trace(right, 4);
    bts_trace* l = make_trace(left, 5);
    REQUIRE_OK(bts_trace_add_event(ref, BTS_EV_SECTOR, 99, 2, 0, nullptr));
    REQUIRE_OK(bts_trace_add_event(r, BTS_EV_SECTOR, 99, 2, 0, nullptr));
    REQUIRE_OK(bts_trace_add_event(ref, BTS_EV_LEVEL_FINISH, 199, 0, 0, nullptr));
    REQUIRE_OK(bts_trace_add_event(r, BTS_EV_LEVEL_FINISH, 199, 0, 0, nullptr));

    int64_t marker = 149;
    const char* name = "three quarters";
    bts_compare_options o{sizeof o};
    o.marker_frames = &marker;
    o.marker_names = &name;
    o.marker_count = 1;
    bts_comparison* c = nullptr;
    REQUIRE_OK(bts_compare(ref, r, &o, &c));
    auto cv = curve_of(c);
    CHECK(cv.lateral[50] == doctest::Approx(1));
    CHECK(cv.dt_ms[199] == doctest::Approx(4.0 * 200 - 5.0 * 200));
    const bts_split* sp = nullptr;
    int32_t n = 0;
    REQUIRE_OK(bts_comparison_splits(c, &sp, &n));
    REQUIRE(n == 3);
    CHECK(sp[0].kind == BTS_SPLIT_SECTOR);
    CHECK(sp[0].delta_ms == doctest::Approx(-100));
    CHECK(sp[1].kind == BTS_SPLIT_MARKER);
    CHECK(std::string(sp[1].name) == name);
    CHECK(sp[1].delta_ms == doctest::Approx(-150));
    CHECK(sp[1].gain_ms == doctest::Approx(-50));
    CHECK(sp[2].kind == BTS_SPLIT_FINISH);
    CHECK(sp[2].delta_ms == doctest::Approx(-200));
    bts_comparison_free(c);

    REQUIRE_OK(bts_compare(ref, l, nullptr, &c));
    CHECK(curve_of(c).lateral[50] == doctest::Approx(-1));
    bts_comparison_free(c);
    bts_trace_free(ref);
    bts_trace_free(r);
    bts_trace_free(l);
}

TEST_CASE("balls waiting at the same place are level; times count from the SR start") {
    // Both wait at the start, the reference for 50 frames and the other for 80, then roll the same line equally fast.
    std::vector<P> a(50, P{0, 0, 0}), b(80, P{0, 0, 0});
    line(a, {0, 0, 0}, {0, 0, 50}, 0.5);
    line(b, {0, 0, 0}, {0, 0, 50}, 0.5);
    bts_trace* ref = make_trace(a, 5);
    bts_trace* other = make_trace(b, 5);
    bts_comparison* c = nullptr;
    REQUIRE_OK(bts_compare(ref, other, nullptr, &c));
    auto cv = curve_of(c);
    CHECK(cv.dt_ms[49] == doctest::Approx(0));       // both still waiting
    CHECK(cv.dt_ms[79] == doctest::Approx(150));     // the reference left 30 frames ago
    CHECK(cv.dt_ms[cv.count - 1] == doctest::Approx(150));
    bts_comparison_free(c);
    bts_trace_free(ref);
    bts_trace_free(other);

    // With the SR timer starting when each ball leaves, they are level all along.
    ref = make_trace(a, 5, 50);
    other = make_trace(b, 5, 80);
    REQUIRE_OK(bts_compare(ref, other, nullptr, &c));
    cv = curve_of(c);
    CHECK(cv.dt_ms[79] == doctest::Approx(0));
    CHECK(cv.dt_ms[cv.count - 1] == doctest::Approx(0));
    CHECK(cv.time[80] == doctest::Approx(5));
    bts_comparison_free(c);
    bts_trace_free(ref);
    bts_trace_free(other);
}

TEST_CASE("a level blob with a coordinate that is not finite is refused") {
    struct {
        bts_level_header h;
        bts_level_mesh m;
        float v[9];
        uint32_t t[3];
    } blob{{BTS_LEVEL_MAGIC, 1, 1, 0, 0, 0, 1, 0},
           {0xFFFFFFFFu, BTS_MESH_FLOOR, 1, 3, 1, 0},
           {0, 0, 0, 1, 0, 0, 0, 0, 1},
           {0, 1, 2}};
    bts_level* lv = nullptr;
    REQUIRE_OK(bts_level_parse(&blob, sizeof blob, &lv));
    double y = -1;
    CHECK_OK(bts_level_floor_y(lv, 0.2, 1, 0.2, &y));
    CHECK(y == 0);
    bts_level_free(lv);
    blob.v[3] = NAN;
    CHECK(bts_level_parse(&blob, sizeof blob, &lv) == BTS_E_FORMAT);
}

TEST_CASE("height: a sphere where the line from the centre meets nothing (a rail pair, a floor edge)") {
    // A floor x in [-20, 0], z in [-20, 20] at y = 0; two rails (strips 0.1 wide at y = 0) with inner edges at
    // x = -1.2 and 1.2 over z in [30, 60].
    struct {
        bts_level_header h;
        bts_level_mesh fm;
        float fv[12];
        uint32_t ft[6];
        bts_level_mesh rm;
        float rv[24];
        uint32_t rt[12];
    } blob{{BTS_LEVEL_MAGIC, 1, 1, 0, 0, 0, 2, 0},
           {0xFFFFFFFFu, BTS_MESH_FLOOR, 1, 4, 2, 0},
           {-20, 0, -20, 0, 0, -20, 0, 0, 20, -20, 0, 20},
           {0, 1, 2, 0, 2, 3},
           {0xFFFFFFFFu, BTS_MESH_RAIL, 1, 8, 4, 0},
           {-1.3f, 0, 30, -1.2f, 0, 30, -1.2f, 0, 60, -1.3f, 0, 60, 1.2f, 0, 30, 1.3f, 0, 30, 1.3f, 0, 60, 1.2f, 0, 60},
           {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7}};
    bts_level* lv = nullptr;
    REQUIRE_OK(bts_level_parse(&blob, sizeof blob, &lv));
    // Over the floor, between the rails, past the floor edge, too low past the edge (the touch is more than 0.5 above
    // the centre), and over nothing.
    const double pts[][3] = {{-5, 3, 0}, {0, 3, 45}, {1, 5, 0}, {1, 1, 0}, {10, 3, 0}};
    std::vector<bts_trace_record> recs(std::size(pts));
    for (size_t i = 0; i < recs.size(); ++i) {
        bts_trace_record& r = recs[i];
        r.frame = int64_t(i);
        r.delta_ms = 4;
        r.flags = BTS_TF_BALL;
        r.ball_matrix[0] = r.ball_matrix[4] = r.ball_matrix[8] = 1;
        for (int c = 0; c < 3; ++c) r.ball_matrix[9 + c] = float(pts[i][c]);
    }
    bts_trace* tr = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), int64_t(recs.size()), lv, &tr));
    double h[std::size(pts)];
    REQUIRE_OK(bts_trace_channel(tr, "height", 0, int64_t(std::size(pts)), h));
    CHECK(h[0] == doctest::Approx(3));                     // the line from the centre: unchanged
    CHECK(h[1] == doctest::Approx(3 - 1.6 + 2));           // rests on both inner edges at sqrt(4 - 1.2^2) = 1.6
    CHECK(h[2] == doctest::Approx(5 - std::sqrt(3.0) + 2));  // rests on the edge at sqrt(4 - 1) = 1.732
    CHECK(std::isnan(h[3]));
    CHECK(std::isnan(h[4]));
    bts_trace_free(tr);
    bts_level_free(lv);
}

TEST_CASE("map: x to the right, z upward") {
    std::vector<P> pts;
    line(pts, {0, 0, 0}, {10, 0, 10}, 0.1);
    bts_trace* t = make_trace(pts, 5);
    bts_map_route route{};
    route.trace = t;
    route.count = -1;
    route.colour = 0xff0000;
    route.width_px = 3;
    bts_map_options o{sizeof o};
    o.width_px = 100;
    o.bounds[0] = 0, o.bounds[1] = 0, o.bounds[2] = 10, o.bounds[3] = 10;
    const uint8_t* px = nullptr;
    int32_t w = 0, h = 0;
    REQUIRE_OK(bts_map_render(nullptr, &route, 1, &o, &px, &w, &h, nullptr));
    REQUIRE(w == 100);
    REQUIRE(h == 100);
    auto red = [&](int col, int row) { return px[(size_t(row) * w + col) * 4] == 255 && px[(size_t(row) * w + col) * 4 + 1] == 0; };
    CHECK(red(97, 2));   // (10, 10): right and top
    CHECK(red(2, 97));   // (0, 0): left and bottom
    CHECK(!red(97, 97));
    CHECK(!red(2, 2));

    // Coloured by values per frame (the top of viridis), as a comparison's Δt would be.
    std::vector<double> values(pts.size(), 1.0);
    bts_map_route by_value = route;
    by_value.values = values.data();
    by_value.value_count = int64_t(values.size());
    by_value.range_max = 1;
    REQUIRE_OK(bts_map_render(nullptr, &by_value, 1, &o, &px, &w, &h, nullptr));
    CHECK(px[(size_t(2) * w + 97) * 4] == 253);
    CHECK(px[(size_t(2) * w + 97) * 4 + 1] == 231);

    std::string png = u8(test_dir() / "map.png");
    REQUIRE_OK(bts_map_render_png(nullptr, &route, 1, &o, png.c_str()));
    FILE* f = std::fopen(png.c_str(), "rb");
    REQUIRE(f);
    unsigned char sig[8] = {};
    CHECK(std::fread(sig, 1, 8, f) == 8);
    std::fclose(f);
    CHECK(std::memcmp(sig, "\x89PNG\r\n\x1a\n", 8) == 0);
    bts_trace_free(t);
}
