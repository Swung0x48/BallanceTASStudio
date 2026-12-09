// The engine client and the scheduler against the fake engine: streaming, cancel and restart, edits ahead of the
// playhead, the prefix determinism check, an engine crash and a hung engine.
#include "common.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <thread>

namespace {

struct Harness {
    bts_project* p = nullptr;
    bts_session* s = nullptr;
    std::vector<bts_notice> seen;  // every notice so far (texts copied below)
    std::vector<std::string> texts;

    explicit Harness(std::vector<std::string> args = {}, int stall_ms = 0, bts_project* shared = nullptr) {
        p = shared;
        if (!p) REQUIRE_OK(bts_project_new(&p));
        owns_project = !shared;
        std::string scratch = u8(test_dir() / "scratch");
        argstore = std::move(args);
        for (auto& a : argstore) argv.push_back(a.c_str());
        bts_session_options o{sizeof o};
        o.engine_path = BTS_FAKE_ENGINE;
        o.scratch_dir = scratch.c_str();
        o.engine_args = argv.data();
        o.engine_arg_count = int32_t(argv.size());
        o.pool_size = 2;
        o.stall_timeout_ms = stall_ms;
        o.load_timeout_ms = 20000;
        o.savestate_interval_ms = -1;  // these cases are about runs from frame 0 (test_savestate.cpp has the others)
        REQUIRE_OK(bts_session_open(p, &o, &s));
    }
    ~Harness() {
        bts_session_close(s);
        if (owns_project) bts_project_close(p);
    }

    bts_record_id record(int64_t frames, double rate, uint32_t keys) {
        bts_record_id r = 0;
        REQUIRE_OK(bts_record_create(p, "r", 1, frames, rate, &r));
        if (keys) REQUIRE_OK(bts_edit_set_keys(p, r, 0, frames, keys, keys));
        return r;
    }

    // Polls until pred() holds; fails after timeout_ms.
    void until(const std::function<bool()>& pred, int timeout_ms = 20000) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!pred()) {
            REQUIRE_MESSAGE(std::chrono::steady_clock::now() < end, "timed out");
            bts_session_wait(s, 20);
            bts_notice n[64];
            int32_t count = 0;
            REQUIRE_OK(bts_session_poll(s, n, 64, &count));
            for (int32_t i = 0; i < count; ++i) {
                seen.push_back(n[i]);
                texts.emplace_back(n[i].text);
            }
        }
    }
    int count(int32_t kind) const {
        int c = 0;
        for (const auto& n : seen) c += n.kind == kind;
        return c;
    }
    const bts_notice* last(int32_t kind) const {
        for (auto it = seen.rbegin(); it != seen.rend(); ++it)
            if (it->kind == kind) return &*it;
        return nullptr;
    }
    std::string text_of(int32_t kind) const {
        for (size_t i = seen.size(); i-- > 0;)
            if (seen[i].kind == kind) return texts[i];
        return {};
    }
    bts_trace* trace(bts_record_id r) {
        bts_trace* t = nullptr;
        REQUIRE_OK(bts_trace_get(s, r, &t));
        return t;
    }
    bts_trace_info info(bts_record_id r) {
        bts_trace_info i{};
        REQUIRE_OK(bts_trace_info_get(trace(r), &i));
        return i;
    }
    std::vector<double> channel(bts_record_id r, const char* name) {
        bts_trace* t = trace(r);
        std::vector<double> v(size_t(bts_trace_frames_ready(t)));
        REQUIRE_OK(bts_trace_channel(t, name, 0, int64_t(v.size()), v.data()));
        return v;
    }

private:
    bool owns_project = true;
    std::vector<std::string> argstore;
    std::vector<const char*> argv;
};

uint64_t fnv(uint64_t h, const void* p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
    return h;
}

// A fresh, unhurried simulation of the record's current frames in its own session, for comparison.
std::vector<double> reference_x(bts_project* p, bts_record_id r) {
    Harness h({"--finish-z", "1e9"}, 0, p);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; });
    return h.channel(r, "pos.x");
}

bool same_bits(const std::vector<double>& a, const std::vector<double>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(double)) == 0;
}

}  // namespace

TEST_CASE("a run streams its trace, finishes at LevelFinish and exports the level") {
    Harness h({"--frame-sleep-us", "300"});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; });

    // Streamed: several contiguous batches from frame 0.
    int64_t next = 0;
    for (const auto& n : h.seen)
        if (n.kind == BTS_NOTICE_TRACE) {
            CHECK(n.first == next);
            next = n.first + n.count;
        }
    CHECK(h.count(BTS_NOTICE_TRACE) > 1);
    CHECK(h.last(BTS_NOTICE_RUN_FINISHED)->code == BTS_END_FINISH);

    bts_trace_info i = h.info(r);
    CHECK(i.state == BTS_TRACE_COMPLETE);
    CHECK(i.frames == next);
    CHECK(i.finish_frame == i.frames);  // the run stops with the LevelFinish frame (n = index + 1)
    CHECK(std::string(i.engine_build) == "bts-fake-engine 1");
    CHECK(i.determinism_errors == 0);

    // The engine's TraceHash, recomputed from the stored records: every record arrived intact.
    uint64_t hash = 1469598103934665603ull;
    for (int64_t f = 0; f < i.frames; ++f) {
        bts_trace_record rec{};
        REQUIRE_OK(bts_trace_frame(h.trace(r), f, &rec));
        CHECK(rec.frame == f);
        hash = fnv(fnv(hash, &f, 8), rec.ball_matrix, sizeof rec.ball_matrix);
    }
    CHECK(hash == i.trace_hash);

    bool sector2 = false, finish = false;
    for (int64_t e = 0; e < bts_trace_event_count(h.trace(r)); ++e) {
        bts_event_info ev{};
        REQUIRE_OK(bts_trace_event(h.trace(r), e, &ev));
        sector2 |= ev.kind == BTS_EV_SECTOR && ev.a == 2;
        finish |= ev.kind == BTS_EV_LEVEL_FINISH && ev.frame == i.frames - 1;
    }
    CHECK(sector2);
    CHECK(finish);

    // The level arrived; the ball rolls about 2 units above the floor (the fake engine adds the quirks); the map draws it.
    h.until([&] { return h.count(BTS_NOTICE_LEVEL) > 0; });
    const bts_level* lv = nullptr;
    REQUIRE_OK(bts_level_get(h.s, 1, &lv));
    CHECK(h.channel(r, "height")[100] == doctest::Approx(2).epsilon(0.01));  // plus the quirks' few thousandths
    bts_map_route route{};
    route.trace = h.trace(r);
    route.count = -1;
    route.channel = "speed";
    std::string png = u8(test_dir() / "level.png");
    CHECK_OK(bts_map_render_png(lv, &route, 1, nullptr, png.c_str()));

    // Frames after the finish were never played: editing them changes nothing and starts nothing.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2900, 10, BTS_KEY_LEFT, BTS_KEY_LEFT));
    bts_notice n[8];
    int32_t c = 0;
    REQUIRE_OK(bts_session_poll(h.s, n, 8, &c));
    CHECK(bts_session_busy(h.s) == 0);
    CHECK(h.info(r).state == BTS_TRACE_COMPLETE);
}

TEST_CASE("an edit behind the playhead cancels the run; rapid edits restart it once; the prefix is checked") {
    Harness h({"--frame-sleep-us", "1000", "--finish-z", "1e9"});
    bts_record_id r = h.record(1500, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return bts_trace_frames_ready(h.trace(r)) >= 300; });

    // Five edits with no poll in between: one invalidation per edit, one restart after the debounce.
    for (int k = 0; k < 5; ++k) REQUIRE_OK(bts_edit_set_keys(h.p, r, 100 + k * 10, 5, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    CHECK(bts_trace_frames_ready(h.trace(r)) == 100);  // valid up to the first edit; the rest is stale
    CHECK(h.info(r).frames >= 300);
    int started = h.count(BTS_NOTICE_RUN_STARTED);
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; }, 60000);
    CHECK(h.count(BTS_NOTICE_RUN_STARTED) == started + 1);
    CHECK(h.count(BTS_NOTICE_INVALIDATED) == 1);  // later edits were already inside the stale part
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    bts_trace_info i = h.info(r);
    CHECK(i.state == BTS_TRACE_COMPLETE);
    CHECK(i.frames == 1500);

    // The re-run checks frames below 1400. An edit at 1300 is still ahead of it, and the cache from 1300 is stale.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1400, 5, BTS_KEY_LEFT, BTS_KEY_LEFT));
    started = h.count(BTS_NOTICE_RUN_STARTED);
    h.until([&] { return h.count(BTS_NOTICE_RUN_STARTED) > started; });
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1300, 5, BTS_KEY_LEFT, BTS_KEY_LEFT));
    CHECK(bts_trace_frames_ready(h.trace(r)) == 1300);
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 1; }, 60000);
    CHECK(h.count(BTS_NOTICE_EDIT_AHEAD) == 1);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    CHECK(h.info(r).state == BTS_TRACE_COMPLETE);
    CHECK(same_bits(h.channel(r, "pos.x"), reference_x(h.p, r)));
}

TEST_CASE("edits ahead of the playhead reach a live run without a restart") {
    Harness h({"--frame-sleep-us", "1000", "--finish-z", "1e9"});
    bts_record_id r = h.record(1500, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, BTS_SIM_LIVE));
    h.until([&] { return bts_trace_frames_ready(h.trace(r)) >= 50; });
    REQUIRE(bts_trace_frames_ready(h.trace(r)) < 1000);

    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1200, 100, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    REQUIRE_OK(bts_edit_insert_frames(h.p, r, 1500, 200, nullptr));
    bts_notice n[16];
    int32_t c = 0;
    REQUIRE_OK(bts_session_poll(h.s, n, 16, &c));
    for (int32_t i = 0; i < c; ++i) h.seen.push_back(n[i]), h.texts.emplace_back(n[i].text);
    CHECK(h.count(BTS_NOTICE_EDIT_AHEAD) == 2);
    CHECK(h.count(BTS_NOTICE_INVALIDATED) == 0);

    h.until([&] { return h.count(BTS_NOTICE_CAUGHT_UP) > 0 && bts_trace_frames_ready(h.trace(r)) == 1700; }, 60000);
    CHECK(h.count(BTS_NOTICE_RUN_STARTED) == 1);
    CHECK(h.count(BTS_NOTICE_RUN_FINISHED) == 0);  // it waits for more input
    auto live = h.channel(r, "pos.x");
    CHECK(live[1250] > live[1199]);  // the right key edited ahead was played
    CHECK(h.channel(r, "accel_lat_g")[1210] > 0);  // pushed right while rolling along +z: to the player's right
    CHECK(same_bits(live, reference_x(h.p, r)));

    REQUIRE_OK(bts_session_cancel(h.s, r));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; });
    CHECK(h.last(BTS_NOTICE_RUN_FINISHED)->code == BTS_END_CANCELLED);
    CHECK(h.info(r).state == BTS_TRACE_COMPLETE);  // it had played every frame
}

TEST_CASE("a live run that caught up reports catching up again after frames are appended") {
    Harness h({"--finish-z", "1e9"}, 500);
    bts_record_id r = h.record(300, 264, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, BTS_SIM_LIVE));
    h.until([&] { return h.count(BTS_NOTICE_CAUGHT_UP) == 1; });
    // Waiting for input longer than the stall timeout is not a stall.
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    for (int k = 1; k <= 3; ++k) {
        // The unthrottled engine may play the new frames before the worker looks again; the notice still comes.
        REQUIRE_OK(bts_edit_insert_frames(h.p, r, 200 + 100 * k, 100, nullptr));
        h.until([&] { return h.count(BTS_NOTICE_CAUGHT_UP) == 1 + k; });
        CHECK(bts_trace_frames_ready(h.trace(r)) == 300 + 100 * k);
    }
    CHECK(h.count(BTS_NOTICE_EDIT_AHEAD) == 3);
    CHECK(h.count(BTS_NOTICE_RUN_STARTED) == 1);

    // A run falling due while caught-up live runs hold the whole pool wakes bts_session_wait at once: the next poll
    // releases one of them for it, and only one.
    bts_record_id b = h.record(300, 264, 0);
    REQUIRE_OK(bts_session_simulate(h.s, b, BTS_PRIORITY_BACKGROUND, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) == 1; });
    bts_record_id r2 = h.record(300, 264, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r2, BTS_PRIORITY_EDITING, BTS_SIM_LIVE));
    h.until([&] { return h.count(BTS_NOTICE_CAUGHT_UP) == 5; });
    REQUIRE_OK(bts_edit_set_keys(h.p, b, 100, 10, BTS_KEY_LEFT, BTS_KEY_LEFT));  // due after the 30 ms debounce
    bts_notice n[64];
    int32_t count = 0;
    REQUIRE_OK(bts_session_poll(h.s, n, 64, &count));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    auto t0 = std::chrono::steady_clock::now();
    CHECK(bts_session_wait(h.s, 2000) == BTS_OK);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(1000));
    h.until([&] { return h.count(BTS_NOTICE_RUN_STARTED) == 4; });
    CHECK(h.info(r).state == BTS_TRACE_COMPLETE);  // released after catching up
    CHECK(h.info(r2).state == BTS_TRACE_RUNNING);
}

TEST_CASE("a frame that differs before the edit point is reported as a determinism error") {
    Harness h({"--jitter-from", "200", "--finish-z", "1e9"});
    bts_record_id r = h.record(1000, 264, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; });
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 600, 10, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 1; });
    REQUIRE(h.count(BTS_NOTICE_DETERMINISM) == 1);
    CHECK(h.last(BTS_NOTICE_DETERMINISM)->first == 200);
    CHECK(h.text_of(BTS_NOTICE_DETERMINISM).find("ball_matrix") != std::string::npos);
    bts_trace_info i = h.info(r);
    CHECK(i.first_mismatch == 200);
    CHECK(i.determinism_errors == 400);  // frames 200..599
}

TEST_CASE("an engine crash keeps the partial trace") {
    Harness h({"--crash-at", "700", "--finish-z", "1e9"});
    bts_record_id r = h.record(2000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; });
    CHECK(h.last(BTS_NOTICE_RUN_FINISHED)->code == BTS_END_ERROR);
    CHECK(h.count(BTS_NOTICE_ENGINE_ERROR) == 1);
    CHECK(h.text_of(BTS_NOTICE_ENGINE_ERROR).find("exited with code 3") != std::string::npos);
    bts_trace_info i = h.info(r);
    CHECK(i.state == BTS_TRACE_FAILED);
    CHECK(i.valid_frames == 700);
    CHECK(bts_session_busy(h.s) == 0);  // no automatic retry
}

// The GUI tells a failed run from one never made by the trace info (Records, fault F3): a run whose engine never
// connected is FAILED with no frame and the engine's reason.
TEST_CASE("a run whose engine exits before it connects is a failed trace with its error") {
    Harness h({"--exit-early", "2"});
    bts_record_id r = h.record(500, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; });
    bts_trace_info i = h.info(r);
    CHECK(i.state == BTS_TRACE_FAILED);
    CHECK(i.frames == 0);
    CHECK(i.end_reason == BTS_END_ERROR);
    CHECK(std::string(i.error).find("exited with code 2 before it connected") != std::string::npos);
}

TEST_CASE("an engine that stops answering is killed after the stall timeout") {
    Harness h({"--hang-at", "300", "--finish-z", "1e9"}, 500);
    bts_record_id r = h.record(2000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) > 0; }, 15000);
    CHECK(h.last(BTS_NOTICE_RUN_FINISHED)->code == BTS_END_ERROR);
    CHECK(h.text_of(BTS_NOTICE_ENGINE_ERROR).find("no progress") != std::string::npos);
    CHECK(h.info(r).valid_frames == 300);
}

TEST_CASE("a quirk change re-simulates the record from frame 0 with the new quirks; undo restores the TraceHash") {
    Harness h;
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) == 1; });
    REQUIRE(h.info(r).state == BTS_TRACE_COMPLETE);
    const uint64_t original = h.info(r).trace_hash;

    // The fake engine moves the ball by the LOAD's quirks, so a run that used them has another TraceHash.
    REQUIRE_OK(bts_record_quirk_set(h.p, r, "screen_modes", 28));
    CHECK(bts_trace_frames_ready(h.trace(r)) == 0);  // every frame is stale
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) == 2; });
    CHECK(h.info(r).state == BTS_TRACE_COMPLETE);
    CHECK(h.info(r).trace_hash != original);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);  // nothing of the old run is checked against the new one

    REQUIRE_OK(bts_edit_undo(h.p));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) == 3; });
    CHECK(h.info(r).state == BTS_TRACE_COMPLETE);
    CHECK(h.info(r).trace_hash == original);
}
