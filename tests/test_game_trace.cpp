// The original game's trace beside the headless one in the GUI: how the GUI reads the verify (gui/verify.hpp: the
// verdict, the GUI's frame of a difference, the known one-frame-late point, the stale rule), and bts_trace_copy, which
// the GUI uses to keep the game's trace after the game's handle has closed (docs/gui.md, "The original game's trace
// beside the headless one"). Platform-neutral: no game runs here.
#include "common.hpp"

#include "../gui/verify.hpp"

#include <cmath>
#include <cstring>

namespace {

// A run of n frames, the ball rolling along x; a LEVEL_START event, then the sector events, then LevelFinish.
bts_trace* make_run(int64_t n) {
    std::vector<bts_trace_record> recs(static_cast<size_t>(n));
    for (int64_t i = 0; i < n; ++i) {
        bts_trace_record& r = recs[size_t(i)];
        r.frame = i;
        r.delta_ms = 1000.0f / 264;
        r.game_time_ms = double(i + 1) * r.delta_ms;
        r.sr_ms = double(i) * r.delta_ms;
        r.flags = BTS_TF_BALL | BTS_TF_INGAME | BTS_TF_SR_RUNNING;
        r.sector = 1 + int32_t(i / 100);
        r.points = 1000;
        r.lives = 3;
        r.ball_matrix[0] = r.ball_matrix[4] = r.ball_matrix[8] = 1;
        r.ball_matrix[9] = 0.25f * float(i);
    }
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), n, nullptr, &t));
    REQUIRE_OK(bts_trace_add_event(t, BTS_EV_LEVEL_START, 0, 1, 0, nullptr));
    for (int64_t i = 100; i < n; i += 100) REQUIRE_OK(bts_trace_add_event(t, BTS_EV_SECTOR, i, int32_t(1 + i / 100), 0, nullptr));
    REQUIRE_OK(bts_trace_add_event(t, BTS_EV_LEVEL_FINISH, n - 1, 0, 0, "finish"));
    return t;
}

bts_retail_verify result(int64_t compared, int64_t ball, bool finish, bool sr, int64_t other = -1, const char* field = "") {
    bts_retail_verify v{};
    v.struct_size = sizeof v;
    v.frames_compared = compared;
    v.first_ball_difference = ball;
    v.finish_equal = finish, v.sr_equal = sr, v.hash_equal = ball < 0;
    v.first_other_difference = other;
    v.other_field = field;
    return v;
}

}  // namespace

TEST_CASE("game trace: the GUI's reading of the verify") {
    using verify::Verdict;
    // Equal: the ball, LevelFinish and the SR, as `retail play --verify`; no frame to go to.
    verify::Reading r = verify::read(result(500, -1, true, true), 500, 500);
    CHECK(r.verdict == Verdict::equal);
    CHECK(r.frame == -1);
    CHECK(r.other_frame == -1);
    CHECK_FALSE(r.known_points);
    // The core's n is the frame + 1: a ball difference at n 121 is the GUI's frame 120.
    r = verify::read(result(500, 121, true, true), 500, 500);
    CHECK(r.verdict == Verdict::ball);
    CHECK(r.frame == 120);
    // A frame only one run played (n = frames compared + 1): the shorter run ended there.
    r = verify::read(result(300, 301, false, false), 300, 500);
    CHECK(r.verdict == Verdict::game_ended_first);
    CHECK(r.frame == 300);
    r = verify::read(result(300, 301, false, false), 500, 300);
    CHECK(r.verdict == Verdict::headless_ended_first);
    // The same n with runs of one length is a real ball difference at the last frame compared + 1.
    r = verify::read(result(300, 301, true, true), 300, 300);
    CHECK(r.verdict == Verdict::ball);
    // The ball equal: LevelFinish first, then the SR.
    CHECK(verify::read(result(500, -1, false, false), 500, 500).verdict == Verdict::finish);
    CHECK(verify::read(result(500, -1, true, false), 500, 500).verdict == Verdict::sr);
    // The first secondary difference: the game's late 500 ms point is known, and does not make the runs differ.
    r = verify::read(result(500, -1, true, true, 1001, "points"), 500, 500);
    CHECK(r.verdict == Verdict::equal);
    CHECK(r.known_points);
    CHECK(r.other_frame == 1000);
    r = verify::read(result(500, -1, true, true, 7, "sector"), 500, 500);
    CHECK_FALSE(r.known_points);
    CHECK(r.other_frame == 6);
    // Stale once the record's version moved on.
    CHECK_FALSE(verify::stale(4, 4));
    CHECK(verify::stale(4, 5));
    CHECK(verify::stale(5, 4));
}

TEST_CASE("game trace: a copy keeps the records, events and channels after its source is gone") {
    bts_trace* src = make_run(450);
    // Warm the source's caches first (the merged event list, a derived channel): the copy must not use them.
    std::vector<double> speed(450), copy_speed(450), distance(450);
    REQUIRE_OK(bts_trace_channel(src, "speed", 0, 450, speed.data()));
    REQUIRE_OK(bts_trace_channel(src, "distance", 0, 450, distance.data()));
    const int64_t events = bts_trace_event_count(src);
    REQUIRE(events == 6);
    bts_event_info last{};
    REQUIRE_OK(bts_trace_event(src, events - 1, &last));
    bts_trace_info want{};
    REQUIRE_OK(bts_trace_info_get(src, &want));

    bts_trace* copy = nullptr;
    REQUIRE_OK(bts_trace_copy(src, &copy));
    // Change the source (an event at frame 10 moves the others along its list): a copy that still pointed into the
    // source's events would read them shifted. The source is freed once the copy has been read.
    REQUIRE_OK(bts_trace_add_event(src, BTS_EV_SECTOR, 10, 99, 0, "gone"));

    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(copy, &ti));
    CHECK(ti.state == want.state);
    CHECK(ti.level == 1);
    CHECK(ti.frames == 450);
    CHECK(ti.valid_frames == 450);
    CHECK(ti.version == want.version);
    CHECK(ti.sr_ms == want.sr_ms);
    CHECK(ti.trace_hash == want.trace_hash);
    REQUIRE(bts_trace_event_count(copy) == events);
    for (int64_t i = 0; i < events; ++i) {
        bts_event_info e{};
        REQUIRE_OK(bts_trace_event(copy, i, &e));
        CHECK(e.frame >= 0);
        CHECK(e.frame < 450);
        if (i == events - 1) {
            CHECK(e.kind == BTS_EV_LEVEL_FINISH);
            CHECK(e.frame == 449);
            CHECK(std::string(e.text) == "finish");
        }
    }
    bts_trace_free(src);
    REQUIRE_OK(bts_trace_channel(copy, "speed", 0, 450, copy_speed.data()));
    for (size_t i = 0; i < speed.size(); ++i)
        CHECK(std::memcmp(&speed[i], &copy_speed[i], sizeof(double)) == 0);
    bts_trace_record rec{};
    REQUIRE_OK(bts_trace_frame(copy, 400, &rec));
    CHECK(rec.ball_matrix[9] == 100.0f);

    // A copy verifies against a copy of itself as equal, and against a run that moves one frame as different there.
    bts_trace* again = nullptr;
    REQUIRE_OK(bts_trace_copy(copy, &again));
    bts_retail_verify v{sizeof v};
    REQUIRE_OK(bts_retail_verify_traces(copy, again, &v));
    verify::Reading r = verify::read(v, 450, 450);
    CHECK(r.verdict == verify::Verdict::equal);
    CHECK(v.hash_equal == 1);
    bts_trace_free(again);
    bts_trace_free(copy);

    bts_trace* a = make_run(450);
    std::vector<bts_trace_record> recs(450);
    for (int64_t i = 0; i < 450; ++i) REQUIRE_OK(bts_trace_frame(a, i, &recs[size_t(i)]));
    recs[200].ball_matrix[9] = std::nextafter(recs[200].ball_matrix[9], 1e30f);
    bts_trace* b = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), 450, nullptr, &b));
    REQUIRE_OK(bts_trace_add_event(b, BTS_EV_LEVEL_FINISH, 449, 0, 0, nullptr));
    bts_trace* kept = nullptr;
    REQUIRE_OK(bts_trace_copy(b, &kept));
    bts_trace_free(b);
    REQUIRE_OK(bts_retail_verify_traces(kept, a, &v));
    r = verify::read(v, 450, 450);
    CHECK(r.verdict == verify::Verdict::ball);
    CHECK(r.frame == 200);
    bts_trace_free(kept);
    bts_trace_free(a);
}
