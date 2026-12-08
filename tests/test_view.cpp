// The game view against the fake engine's picture mode: a target forward, a seek back (a new run from the load), the
// check against the session's trace, and an edit refusing the pictures past it.
#include "common.hpp"

#include <chrono>
#include <functional>

namespace {

struct ViewHarness {
    bts_project* p = nullptr;
    bts_session* s = nullptr;
    bts_view* v = nullptr;
    bts_view_status st{};
    bts_record_id r = 0;
    std::string scratch = u8(test_dir() / "scratch");

    // keys_up_from >= 0: the up key held from that frame, so the ball reaches the fake engine's finish (LevelFinish).
    // hang_ms > 0: the view's hang timeout (bts_view_options.hang_timeout_ms).
    explicit ViewHarness(std::vector<std::string> view_args = {}, int64_t keys_up_from = -1, int32_t hang_ms = 0) {
        REQUIRE_OK(bts_project_new(&p));
        REQUIRE_OK(bts_record_create(p, "r", 1, 3000, 264, &r));
        if (keys_up_from >= 0) REQUIRE_OK(bts_edit_set_keys(p, r, keys_up_from, 3000 - keys_up_from, BTS_KEY_UP, BTS_KEY_UP));
        reopen();
        args = std::move(view_args);
        for (auto& a : args) argv.push_back(a.c_str());
        bts_view_options vo{sizeof vo};
        vo.engine_path = BTS_FAKE_ENGINE;
        vo.scratch_dir = scratch.c_str();
        vo.width = 64;
        vo.height = 48;
        vo.preview = -1;  // the fake engine does not pose
        vo.engine_args = argv.data();
        vo.engine_arg_count = int32_t(argv.size());
        vo.hang_timeout_ms = hang_ms;
        REQUIRE_OK(bts_view_open(&vo, &v));
    }
    ~ViewHarness() {
        bts_view_close(v);
        bts_session_close(s);
        bts_project_close(p);
    }
    // A new session (the old one closed first, as the GUI's restart does) with these fake engine arguments and
    // backend, simulating the record; the view keeps its render run.
    void reopen(std::vector<std::string> engine_args = {}, int32_t backend = BTS_BACKEND_X87SOFT) {
        if (s) bts_session_close(s), s = nullptr;
        session_args = std::move(engine_args);
        session_argv.clear();
        for (auto& a : session_args) session_argv.push_back(a.c_str());
        bts_session_options so{sizeof so};
        so.backend = backend;
        so.engine_path = BTS_FAKE_ENGINE;
        so.scratch_dir = scratch.c_str();
        so.pool_size = 1;
        so.engine_args = session_argv.data();
        so.engine_arg_count = int32_t(session_argv.size());
        REQUIRE_OK(bts_session_open(p, &so, &s));
        REQUIRE_OK(bts_session_simulate(s, r, BTS_PRIORITY_VIEW, 0));
        // The session alone (the view may not be open yet).
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        bts_notice n[64];
        int32_t count = 0;
        do {
            REQUIRE_MESSAGE(std::chrono::steady_clock::now() < end, "timed out");
            bts_session_wait(s, 5);
            REQUIRE_OK(bts_session_poll(s, n, 64, &count));
        } while (bts_session_busy(s));
    }
    void poll() {
        bts_notice n[64];
        int32_t count = 0;
        REQUIRE_OK(bts_session_poll(s, n, 64, &count));
        st.struct_size = sizeof st;
        REQUIRE_OK(bts_view_poll(v, s, &st));
    }
    // Polls for ms of wall time.
    void idle(int ms) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (poll(); std::chrono::steady_clock::now() < end; poll()) bts_session_wait(s, 5);
    }
    void until(const std::function<bool()>& pred) {
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        for (poll(); !pred(); poll()) {
            REQUIRE_MESSAGE(std::chrono::steady_clock::now() < end, "timed out");
            bts_session_wait(s, 5);
        }
    }
    // Waits for the exact picture of frame f and checks that it is that frame's.
    void exact(int64_t f) {
        REQUIRE_OK(bts_view_set_target(v, p, r, f, 0));
        until([&] { return st.state == BTS_VIEW_READY || st.state == BTS_VIEW_FAILED; });
        REQUIRE_MESSAGE(st.state == BTS_VIEW_READY, st.message);
        CHECK(st.frame == f);
        CHECK((st.flags & BTS_VIEW_EXACT) != 0);
        REQUIRE(st.rgba);
        CHECK(st.width == 64);
        CHECK(st.rgba[0] == uint8_t(f));
        CHECK(st.rgba[1] == uint8_t(f >> 8));
        CHECK(st.rgba[3] == 255);
    }

private:
    std::vector<std::string> args, session_args;
    std::vector<const char*> argv, session_argv;
};

}  // namespace

TEST_CASE("view: forward, back, checked against the trace, edits") {
    ViewHarness h;
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(1000);
    CHECK((h.st.flags & (BTS_VIEW_MISMATCH | BTS_VIEW_UNCHECKED)) == 0);
    h.exact(2500);  // forward: the same run goes on
    CHECK(h.st.engine_frame == 2500);
    h.exact(400);   // back: a new run from the load
    CHECK(h.st.engine_frame == 400);
    const bts_trace_record* recs = nullptr;
    int64_t n = 0;
    h.until([&] { return bts_view_records(h.v, &recs, &n) == BTS_OK && n == 401; });  // the run's trace, 0..400
    CHECK(h.st.mismatch_frame == -1);
    h.exact(2500);  // the cache: the earlier picture of 2500 comes at once
    CHECK(h.st.engine_frame == 400);

    // An edit at frame 1500: the cached picture of 2500 is refused, 1000 is not.
    REQUIRE_OK(bts_edit_set_keys(h.p, h.r, 1500, 10, BTS_KEY_UP, BTS_KEY_UP));
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 2500, 0));
    h.poll();
    CHECK(!(h.st.state == BTS_VIEW_READY && h.st.frame == 2500));
    h.exact(2500);
}

TEST_CASE("view: a render run that differs from the trace is marked") {
    ViewHarness h({"--jitter-from", "100"});  // frames from 100 on depend on the process id
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(50);
    CHECK((h.st.flags & BTS_VIEW_MISMATCH) == 0);
    h.exact(300);
    h.until([&] { return h.st.mismatch_frame >= 0; });
    CHECK(h.st.mismatch_frame == 100);
    CHECK((h.st.flags & BTS_VIEW_MISMATCH) != 0);
}

TEST_CASE("view: a target past the run's end shows the run's last frame") {
    ViewHarness h({}, 0);
    h.until([&] { return bts_session_busy(h.s) == 0; });
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_get(h.s, h.r, &t));
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(t, &ti));
    const int64_t last = ti.frames - 1;  // the session's run stopped at LevelFinish
    REQUIRE(last > 100);
    REQUIRE(last < 2900);
    h.exact(last);  // the finishing frame itself is drawn
    // A target past the end: first after a run that stopped there, then with the end already known.
    for (int64_t target : {int64_t(2900), int64_t(2950)}) {
        REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, target, 0));
        h.until([&] { return h.st.state == BTS_VIEW_PAST_END || h.st.state == BTS_VIEW_FAILED; });
        CHECK(h.st.target == target);
        REQUIRE(h.st.rgba);
        CHECK(h.st.frame == last);
        CHECK((h.st.flags & (BTS_VIEW_EXACT | BTS_VIEW_OLD)) == (BTS_VIEW_EXACT | BTS_VIEW_OLD));
        CHECK(h.st.rgba[0] == uint8_t(last));
        CHECK(h.st.rgba[1] == uint8_t(last >> 8));
    }
    // A fresh view: the end is found by the run to the target, then the last frame is replayed.
    bts_view_close(h.v);
    bts_view_options vo{sizeof vo};
    vo.engine_path = BTS_FAKE_ENGINE;
    vo.scratch_dir = h.scratch.c_str();
    vo.width = 64;
    vo.height = 48;
    vo.preview = -1;
    REQUIRE_OK(bts_view_open(&vo, &h.v));
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 2999, 0));
    h.until([&] { return h.st.state == BTS_VIEW_PAST_END || h.st.state == BTS_VIEW_FAILED; });
    REQUIRE(h.st.rgba);
    CHECK(h.st.frame == last);
    CHECK(h.st.rgba[0] == uint8_t(last));
    CHECK(h.st.mismatch_frame == -1);  // checked against the session's trace, camera_dir included
}

// The GUI's fault: an engine that waits at its target owes nothing, so a pause longer than the hang timeout followed
// by a step, a short seek forward or playback is not a hang (it failed at once: the clock ran from the last frame
// played, not from the moment frames were owed).
TEST_CASE("view: a pause longer than the hang timeout is not a hang") {
    ViewHarness h({}, -1, 1000);
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(100);
    h.idle(1600);
    CHECK(h.st.state == BTS_VIEW_READY);
    h.exact(101);  // a step forward
    h.idle(1600);
    h.exact(150);  // a short seek forward
    h.idle(1600);
    for (int64_t f = 151; f <= 160; ++f) {  // playback
        REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, f, BTS_VIEW_FOLLOW));
        h.poll();
        REQUIRE(h.st.state != BTS_VIEW_FAILED);
    }
    h.exact(160);
}

TEST_CASE("view: a hung render engine fails, and a seek starts it again") {
    ViewHarness h({"--hang-at", "500"}, -1, 1000);  // the fake render engine stops answering before frame 500
    h.until([&] { return bts_session_busy(h.s) == 0; });
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 800, 0));
    h.until([&] { return h.st.state == BTS_VIEW_FAILED; });
    CHECK(h.st.engine_frame == 499);
    CHECK(std::string(h.st.message).find("made no progress for 1 s (at frame 499)") != std::string::npos);
    h.exact(300);  // a seek: a new engine, which plays to 300
    // Playback after a hang retries too (once per hang: the retry fails again only after the timeout).
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 700, 0));
    h.until([&] { return h.st.state == BTS_VIEW_FAILED; });
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 301, BTS_VIEW_FOLLOW));
    // (while following, the newest picture within 64 frames, 300, stands in until 301's comes)
    h.until([&] { return (h.st.state == BTS_VIEW_READY && h.st.frame == 301) || h.st.state == BTS_VIEW_FAILED; });
    CHECK(h.st.state == BTS_VIEW_READY);
}

TEST_CASE("view: the picture is 4:3") {
    bts_view_options vo{sizeof vo};
    vo.engine_path = BTS_FAKE_ENGINE;
    vo.width = 1280;
    vo.height = 720;
    bts_view* v = nullptr;
    CHECK(bts_view_open(&vo, &v) == BTS_E_ARG);
    vo.width = 1024;
    vo.height = 768;
    REQUIRE_OK(bts_view_open(&vo, &v));
    bts_view_close(v);
}

TEST_CASE("view: a missing render engine is named") {
    bts_view_options vo{sizeof vo};
    vo.engine_path = "no-such-render-engine.exe";
    bts_view* v = nullptr;
    CHECK(bts_view_open(&vo, &v) == BTS_E_NOT_FOUND);
    CHECK(std::string(bts_last_error()).find("no-such-render-engine") != std::string::npos);
}

// Fault F1: the render engine is x87-soft, and a 2002 session's frame 0 has another ivp_time (the clock before the
// reset, docs/engine.md 8.4). Fault F2: the verdict followed the view across a session restart.
TEST_CASE("view: a 2002 session's clock before the reset is no mismatch, and a new session is checked anew") {
    const std::vector<std::string> clock = {"--ivp0", "1e-9"};  // the session's frame 0 ivp_time differs from the view's
    std::vector<std::string> phys2002 = clock;
    phys2002.push_back("--phys2002");
    ViewHarness h;
    h.reopen(phys2002, BTS_BACKEND_PHYS2002);
    h.exact(500);
    CHECK(h.st.mismatch_frame == -1);
    CHECK((h.st.flags & (BTS_VIEW_MISMATCH | BTS_VIEW_UNCHECKED)) == 0);

    // The same difference against an x87-soft session is one (the rule is the backend's), found by a new session.
    h.reopen(clock);
    h.until([&] { return h.st.mismatch_frame >= 0; });
    CHECK(h.st.mismatch_frame == 0);
    CHECK(std::string(h.st.mismatch_field) == "ivp_time");
    CHECK((h.st.flags & BTS_VIEW_MISMATCH) != 0);

    // And back: the stale verdict goes with the session it was against.
    h.reopen(phys2002, BTS_BACKEND_PHYS2002);
    h.until([&] { return h.st.mismatch_frame == -1 && (h.st.flags & BTS_VIEW_UNCHECKED) == 0; });
    CHECK((h.st.flags & BTS_VIEW_MISMATCH) == 0);
}

TEST_CASE("view: under a 2002 session every other field is still compared") {
    ViewHarness h({"--jitter-from", "100"});
    h.reopen({"--phys2002", "--ivp0", "1e-9"}, BTS_BACKEND_PHYS2002);
    h.exact(300);
    h.until([&] { return h.st.mismatch_frame >= 0; });
    CHECK(h.st.mismatch_frame == 100);
    CHECK(std::string(h.st.mismatch_field) != "ivp_time");
}

// The host plays the SR tail after LevelFinish (ticks with no trace record) and draws a target among them: such a
// target got an exact picture that could never be checked, and never came to PAST_END (SR01 at 20588).
TEST_CASE("view: a target in the SR tail after LevelFinish is past the run's end") {
    ViewHarness h({"--tail-frames", "5"}, 0);
    h.until([&] { return bts_session_busy(h.s) == 0; });
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_get(h.s, h.r, &t));
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(t, &ti));
    const int64_t last = ti.frames - 1;
    REQUIRE(last > 100);
    REQUIRE(last + 5 < 3000);
    // The end found by the run to the target (a fresh view), then with the end known.
    for (int64_t target : {last + 2, last + 1, last + 5}) {
        REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, target, 0));
        h.until([&] { return h.st.state == BTS_VIEW_PAST_END || h.st.state == BTS_VIEW_FAILED; });
        REQUIRE(h.st.rgba);
        CHECK(h.st.frame == last);
        CHECK((h.st.flags & (BTS_VIEW_EXACT | BTS_VIEW_OLD | BTS_VIEW_UNCHECKED)) == (BTS_VIEW_EXACT | BTS_VIEW_OLD));
        CHECK(h.st.rgba[0] == uint8_t(last));
        CHECK(h.st.rgba[1] == uint8_t(last >> 8));
    }
    h.exact(last);
    CHECK((h.st.flags & BTS_VIEW_UNCHECKED) == 0);
}
