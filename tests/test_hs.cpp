// The HS channels on synthetic traces: the score, the small score balls in flight, and the score box glow.
#include "common.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace {

// n records at a frame rate, with the game time summed in double from the float deltas as the engine does.
std::vector<bts_trace_record> records(int64_t n, int fps) {
    std::vector<bts_trace_record> recs(static_cast<size_t>(n));
    double game = 0;
    for (int64_t i = 0; i < n; ++i) {
        bts_trace_record& r = recs[size_t(i)];
        r.frame = i;
        r.delta_ms = 1000.0f / float(fps);
        game += r.delta_ms;
        r.game_time_ms = game;
    }
    return recs;
}

std::vector<double> channel(bts_trace* t, const char* name, int64_t n) {
    std::vector<double> v(static_cast<size_t>(n));
    REQUIRE_OK(bts_trace_channel(t, name, 0, n, v.data()));
    return v;
}

// The glow of a trace with EXTRA_POINT events at these frames.
std::vector<double> glow(int64_t n, int fps, const std::vector<int64_t>& events) {
    auto recs = records(n, fps);
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_create(4, recs.data(), n, nullptr, &t));
    for (int64_t e : events) REQUIRE_OK(bts_trace_add_event(t, BTS_EV_EXTRA_POINT, e, 20, 0, ""));
    auto v = channel(t, "hs_glow", n);
    bts_trace_free(t);
    return v;
}

int64_t lit(const std::vector<double>& g) {
    int64_t c = 0;
    for (double v : g) c += v > 0;
    return c;
}

}  // namespace

TEST_CASE("hs channels: the collected score, the small balls in flight and their sum") {
    auto recs = records(4, 132);
    const int32_t points[] = {1000, 1100, 1120, 1140}, followers[] = {0, 6, 5, 4};
    for (size_t i = 0; i < recs.size(); ++i) {
        recs[i].points = points[i];
        recs[i].lives = 3;
        recs[i].life_bonus = 200;
        recs[i].followers = uint8_t(followers[i]);
    }
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_create(4, recs.data(), 4, nullptr, &t));
    auto hs = channel(t, "hs", 4), count = channel(t, "followers", 4), pending = channel(t, "hs_pending", 4),
         total = channel(t, "hs_total", 4);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(hs[i] == points[i] + 3 * 200 + 400);  // level 4's bonus
        CHECK(count[i] == followers[i]);
        CHECK(pending[i] == 20 * followers[i]);
        CHECK(total[i] == hs[i] + pending[i]);
    }
    CHECK(total[3] == 1140 + 600 + 400 + 80);
    bts_trace_free(t);

    // An engine that does not count the small balls writes 0: the total is the collected score.
    recs[3].followers = 0;
    REQUIRE_OK(bts_trace_create(4, recs.data(), 4, nullptr, &t));
    CHECK(channel(t, "hs_total", 4)[3] == channel(t, "hs", 4)[3]);
    bts_trace_free(t);

    // The channel list names them with a meaning.
    bool seen[4] = {};
    const char* names[] = {"followers", "hs_pending", "hs_total", "hs_glow"};
    for (int32_t i = 0; i < bts_channel_count(); ++i) {
        bts_channel_info c{};
        REQUIRE_OK(bts_channel_at(i, &c));
        for (int k = 0; k < 4; ++k)
            if (std::string(c.name) == names[k]) {
                seen[k] = true;
                CHECK(std::string(c.description) != "trace field");
            }
    }
    for (bool s : seen) CHECK(s);
}

TEST_CASE("hs_glow: lit from the score message's frame for 500 ms of game time, as the game's score box") {
    SUBCASE("no events: never lit") { CHECK(lit(glow(200, 132, {})) == 0); }

    SUBCASE("one event: full minus the frame's own delta at the event, dark from 500 ms on") {
        auto g = glow(200, 132, {10});
        CHECK(g[9] == 0);
        CHECK(g[10] == doctest::Approx(1 - (1000.0 / 132) / 500));
        CHECK(g[74] > 0);  // 65 deltas: 492 ms
        CHECK(g[74] < 0.02);
        CHECK(g[75] == 0);  // 66 deltas: 500 ms within rounding
        CHECK(lit(g) == 65);
    }

    SUBCASE("the frames lit at the measured rates: 65 at 132 fps, 119 at 240, 131 at 264") {
        CHECK(lit(glow(400, 132, {50})) == 65);
        CHECK(lit(glow(400, 240, {50})) == 119);
        CHECK(lit(glow(400, 264, {50})) == 131);
    }

    SUBCASE("a new event restarts the fade at full, whatever is left of the last one") {
        auto g = glow(200, 132, {10, 13});
        CHECK(g[12] < g[10]);
        CHECK(g[13] == doctest::Approx(g[10]));
        CHECK(g[13 + 64] > 0);
        CHECK(g[13 + 65] == 0);
        CHECK(lit(g) == 3 + 65);
    }

    SUBCASE("an event at the first frame counts from the start of the game time") {
        auto g = glow(200, 132, {0});
        CHECK(g[0] == doctest::Approx(1 - (1000.0 / 132) / 500));
        CHECK(lit(g) == 65);
    }

    SUBCASE("an event at the last frame lights it") {
        auto g = glow(100, 132, {99});
        CHECK(g[98] == 0);
        CHECK(g[99] == doctest::Approx(1 - (1000.0 / 132) / 500));
    }

    SUBCASE("the same answer for any frame read alone, as when scrubbing backwards") {
        auto recs = records(200, 240);
        bts_trace* t = nullptr;
        REQUIRE_OK(bts_trace_create(4, recs.data(), 200, nullptr, &t));
        REQUIRE_OK(bts_trace_add_event(t, BTS_EV_EXTRA_POINT, 60, 100, 0, ""));
        REQUIRE_OK(bts_trace_add_event(t, BTS_EV_EXTRA_POINT, 20, 20, 0, ""));  // added out of order
        auto whole = channel(t, "hs_glow", 200);
        for (int64_t f = 199; f >= 0; --f) {
            double one = -1;
            REQUIRE_OK(bts_trace_channel(t, "hs_glow", f, 1, &one));
            CHECK(one == whole[size_t(f)]);
        }
        CHECK(whole[59] > 0);
        CHECK(whole[60] > whole[59]);
        bts_trace_free(t);
    }
}
