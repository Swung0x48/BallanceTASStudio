// The game view against the fake engine's picture mode: a target forward, a seek back (a new run from the load), the
// check against the session's trace, and an edit refusing the pictures past it. With snapshots on, seeks back restore
// the render engine (docs/snapshots.md 11), and every way a restore can fail ends in a replay from the load.
#include "common.hpp"

#include <cmath>
#include <algorithm>
#include <chrono>
#include <functional>
#include <random>
#include <set>
#include <thread>

namespace {

struct ViewHarness {
    bts_project* p = nullptr;
    bts_session* s = nullptr;
    bts_view* v = nullptr;
    bts_view_status st{};
    bts_record_id r = 0;
    std::string scratch = u8(test_dir() / "scratch");

    // keys_up_from >= 0: the up key held from that frame, so the ball reaches the fake engine's finish (LevelFinish).
    // hang_ms > 0: the view's hang timeout (bts_view_options.hang_timeout_ms). snapshots: the setting "snapshots"
    // while the view opens (the view reads it there; the session keeps the setting it had), "" = as set.
    // preview: posed previews (the fake engine never answers a pose, but the poser rule applies).
    explicit ViewHarness(std::vector<std::string> view_args = {}, int64_t keys_up_from = -1, int32_t hang_ms = 0,
                         const char* snapshots = "", bool preview = false) {
        REQUIRE_OK(bts_project_new(&p));
        REQUIRE_OK(bts_record_create(p, "r", 1, 3000, 264, &r));
        if (keys_up_from >= 0) REQUIRE_OK(bts_edit_set_keys(p, r, keys_up_from, 3000 - keys_up_from, BTS_KEY_UP, BTS_KEY_UP));
        reopen();
        args = std::move(view_args);
        for (auto& a : args) argv.push_back(a.c_str());
        snapshots_ = snapshots;
        vo.engine_path = BTS_FAKE_ENGINE;
        vo.scratch_dir = scratch.c_str();
        vo.width = 64;
        vo.height = 48;
        vo.preview = preview ? 0 : -1;  // the fake engine does not pose
        vo.engine_args = argv.data();
        vo.engine_arg_count = int32_t(argv.size());
        vo.hang_timeout_ms = hang_ms;
        open_view();
    }
    // The view closed and opened again with the same options (as the GUI's next run does): what it keeps of the
    // record is in the store.
    void reopen_view() {
        bts_view_close(v);
        v = nullptr;
        open_view();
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
    // Waits for the exact picture of frame f (of record rec, 0 = r) and checks that it is that frame's.
    void exact(int64_t f, bts_record_id rec = 0) {
        REQUIRE_OK(bts_view_set_target(v, p, rec ? rec : r, f, 0));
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

    // The records the view holds of the record (bts_view_records).
    int64_t records() {
        const bts_trace_record* recs = nullptr;
        int64_t n = -1;
        REQUIRE_OK(bts_view_records(v, &recs, &n));
        return n;
    }
    // Until the view holds n records (they come a little after the picture). A restore keeps the records past the
    // target and a replay from the load starts them again, so a wrong one never gets there.
    void wait_records(int64_t n) {
        int64_t have = -1;
        INFO("records: want " << n << ", have " << have);
        until([&] { return (have = records()) == n; });
        CHECK(records() == n);
        idle(50);  // the engine's state list comes through the same worker as its records: let it catch up
    }
    // Until the session is idle and the view's run is checked against its trace up to the shown frame.
    void checked() {
        idle(100);  // the records the run wrote last reach the view
        until([&] { return bts_session_busy(s) == 0; });
        until([&] { return st.mismatch_frame >= 0 || (st.flags & BTS_VIEW_UNCHECKED) == 0; });
        CHECK(st.mismatch_frame == -1);
        CHECK((st.flags & BTS_VIEW_MISMATCH) == 0);
    }

private:
    // Each harness keeps its view's snapshots in a folder of its own: the store keeps them between views (a record's
    // pack), and the records of every case are alike.
    void open_view() {
        static int harnesses = 0;
        if (snapshot_dir_.empty()) snapshot_dir_ = u8(test_dir() / ("view-snapshots-" + std::to_string(++harnesses)));
        if (*snapshots_) REQUIRE_OK(bts_settings_set("snapshots", snapshots_));
        REQUIRE_OK(bts_settings_set("snapshot_dir", snapshot_dir_.c_str()));
        const bts_status opened = bts_view_open(&vo, &v);
        if (*snapshots_) REQUIRE_OK(bts_settings_set("snapshots", nullptr));
        REQUIRE_OK(bts_settings_set("snapshot_dir", nullptr));
        REQUIRE_OK(opened);
    }
    std::string snapshot_dir_;
    bts_view_options vo{sizeof vo};
    const char* snapshots_ = "";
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

// snapshots: the setting while each view opens ("off" or an interval in seconds); with them on the replay of the last
// frame after a run that found the end restores the render engine.
static void past_end_shows_last_frame(const char* snapshots) {
    ViewHarness h({}, 0, 0, snapshots);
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
    REQUIRE_OK(bts_settings_set("snapshots", snapshots));
    const bts_status opened = bts_view_open(&vo, &h.v);
    REQUIRE_OK(bts_settings_set("snapshots", nullptr));
    REQUIRE_OK(opened);
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 2999, 0));
    h.until([&] { return h.st.state == BTS_VIEW_PAST_END || h.st.state == BTS_VIEW_FAILED; });
    REQUIRE(h.st.rgba);
    CHECK(h.st.frame == last);
    CHECK(h.st.rgba[0] == uint8_t(last));
    CHECK(h.st.mismatch_frame == -1);  // checked against the session's trace, camera_dir included
}

TEST_CASE("view: a target past the run's end shows the run's last frame") {
    SUBCASE("snapshots off") { past_end_shows_last_frame("off"); }
    SUBCASE("snapshots on") { past_end_shows_last_frame("0.5"); }
}

TEST_CASE("view: past_finish plays the input past LevelFinish") {
    ViewHarness h({}, 0);
    h.until([&] { return bts_session_busy(h.s) == 0; });
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_get(h.s, h.r, &t));
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(t, &ti));
    const int64_t last = ti.frames - 1;  // the session's run stopped at LevelFinish
    REQUIRE(last < 2900);
    bts_view_close(h.v);
    bts_view_options vo{sizeof vo};
    vo.engine_path = BTS_FAKE_ENGINE;
    vo.scratch_dir = h.scratch.c_str();
    vo.width = 64;
    vo.height = 48;
    vo.preview = -1;
    vo.past_finish = 1;
    REQUIRE_OK(bts_view_open(&vo, &h.v));
    // A frame after the finish has a picture of its own, and the run's records go on past the finish.
    h.exact(2900);
    CHECK(h.st.frame == 2900);
    CHECK(h.st.rgba[0] == uint8_t(2900));
    CHECK((h.st.flags & BTS_VIEW_OLD) == 0);
    const bts_trace_record* recs = nullptr;
    int64_t n = 0;
    h.until([&] { return bts_view_records(h.v, &recs, &n) == BTS_OK && n == 2901; });  // the run's trace, 0..2900
    REQUIRE(n == 2901);
    CHECK((recs[2900].flags & BTS_TF_FINISHED) != 0);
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
static void sr_tail_is_past_end(const char* snapshots) {
    ViewHarness h({"--tail-frames", "5"}, 0, 0, snapshots);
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

TEST_CASE("view: a target in the SR tail after LevelFinish is past the run's end") {
    SUBCASE("snapshots off") { sr_tail_is_past_end("off"); }
    SUBCASE("snapshots on") { sr_tail_is_past_end("0.5"); }
}

// ---- Snapshots (docs/snapshots.md 11): the fake render engine keeps a state every 0.5 s of game time (every 132
// frames at 264 fps: states at frames 133, 265, ..., 397, ..., 925, ...). A restored seek back keeps the records the view holds past the target
// (they are of the same version); a replay from the load starts them again, so the count tells the two apart.

namespace {

// The frames at which the fake engine takes its states for these frames and interval (its rule: after frame i, when
// the summed deltas reach the next multiple of the interval, a state at i + 1).
std::set<int64_t> state_marks(const std::vector<bts_frame>& frames, double interval_ms) {
    std::set<int64_t> marks;
    double game = 0, next = interval_ms;
    for (size_t i = 0; i < frames.size(); ++i) {
        game += frames[i].delta_ms;
        if (game >= next) {
            while (game >= next) next += interval_ms;
            marks.insert(int64_t(i) + 1);
        }
    }
    return marks;
}

}  // namespace

TEST_CASE("view: with snapshots a seek back restores the render engine") {
    ViewHarness h({}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);  // restored from the state at 397: the records past it stay
    CHECK(h.st.engine_frame == 400);
    h.wait_records(2501);
    h.exact(2500);  // the cache
    h.exact(1000);
    h.wait_records(2501);
    h.exact(100);  // before the first state: a replay from the load
    h.wait_records(101);
    h.exact(2000);  // forward: the same run goes on
    h.wait_records(2001);
    h.checked();
    // Repeated seeks, back and forward, to seeded targets inside the frames played.
    std::mt19937 rng(20261209);
    std::uniform_int_distribution<int64_t> pick(0, 2000);
    for (int i = 0; i < 16; ++i) {
        const int64_t t = pick(rng);
        h.exact(t);
        CHECK(h.st.engine_frame == t);
        
    }
    h.exact(1999);
    h.checked();
    CHECK(h.st.last_seek_ms >= 0);
}

// The fake render engine plays at most 1000 frames/s here, so playing on from 400 to 2 300 takes
// over 1.9 s; a restore to the state at 2245 plays 56 frames. The limit sits between the two.
TEST_CASE("view: a far seek forward inside the frames played restores") {
    ViewHarness h({"--frame-sleep-us", "1000"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);  // the view learns the engine's states with its records
    h.exact(400);
    h.wait_records(2501);
    h.exact(2300);
    CHECK(h.st.last_seek_ms < 1200);
    h.wait_records(2501);
    h.exact(2400);  // near ahead: the run goes on
    h.checked();
}

TEST_CASE("view: snapshots off, or an engine without them, replays every seek back from the load") {
    for (int mode = 0; mode < 2; ++mode) {
        CAPTURE(mode);
        ViewHarness h(mode ? std::vector<std::string>{"--no-snapshots"} : std::vector<std::string>{}, -1, 0,
                      mode ? "0.5" : "off");
        h.until([&] { return bts_session_busy(h.s) == 0; });
        h.exact(2500);
        h.exact(400);
        h.wait_records(401);
        h.exact(300);
        h.wait_records(301);
        h.checked();
    }
}

// A refusal, a lost restore, a restore with no answer and an engine that died while it waited after its run: each
// ends in a replay from the load, with nothing failed.
TEST_CASE("view: a restore that fails replays from the load") {
    const std::vector<std::vector<std::string>> knobs = {
        {"--refuse-restore", "1"}, {"--lose-restore", "1"}, {"--restore-delay-ms", "4000"}};
    for (const auto& k : knobs) {
        CAPTURE(k[0]);
        ViewHarness h(k, -1, 1000, "0.5");  // the restore's wait is the hang timeout (1 s) here
        h.until([&] { return bts_session_busy(h.s) == 0; });
        h.exact(2500);
        h.wait_records(2501);
        h.exact(400);
        h.wait_records(401);
        h.exact(300);  // the replaying engine has the same knob
        h.wait_records(301);
        h.checked();
    }
    // The run stops at LevelFinish, and the engine waits there for a restore; it dies 200 ms later.
    ViewHarness h({"--die-idle-ms", "200"}, 0, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_get(h.s, h.r, &t));
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(t, &ti));
    const int64_t last = ti.frames - 1;
    REQUIRE(last > 400);
    h.exact(last);
    h.wait_records(last + 1);
    h.idle(600);
    CHECK(h.st.state == BTS_VIEW_READY);
    CHECK(h.st.frame == last);
    h.exact(last - 200);
    h.wait_records(last - 199);
    h.checked();
}

// A restore forward the engine refuses (here every one: --refuse-forward) changed nothing: the view asks once more at
// the engine's own frame (400 + 1: the state at 397) and plays forward from there to the target, with no replay from
// the load (which would leave 2301 records, not 2501).
TEST_CASE("view: a refused restore forward is asked again at the engine's frame") {
    ViewHarness h({"--frame-sleep-us", "1000", "--refuse-forward"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);
    h.wait_records(2501);
    h.exact(2300);  // far ahead: the restore forward is refused, the one at 401 serves
    h.wait_records(2501);
    h.exact(1000);  // and back again: the engine restores as before
    h.wait_records(2501);
    h.checked();
}

// The same with many log lines right behind every restore's answer: the core's reader is still reading them when the view
// takes the refusal and asks again. The second RESTORE must still go out and be answered (it once waited for an answer
// to a message never sent, until the view's restore wait gave up and replayed from the load: 2301 records).
TEST_CASE("view: a restore asked right after the last one's answer is sent") {
    ViewHarness h({"--frame-sleep-us", "1000", "--refuse-forward", "--log-after-restore-kb", "32768"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);
    h.wait_records(2501);
    h.exact(2300);
    h.wait_records(2501);
    h.checked();
}

// Fail closed for pictures: a render run that continued from a state and differs from the session's trace (here the
// fake render engine's restored runs are wrong from the state on) is not shown on. The view replays the target from
// the load and never restores that record again; the replays from the load are right.
TEST_CASE("view: a restored render run that differs from the trace replays from the load, and restores end") {
    ViewHarness h({"--wrong-after-restore", "-1"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 400, 0));
    h.wait_records(401);  // the restored run (2501 records) differed: replayed from the load
    h.exact(400);
    h.checked();
    h.exact(300);  // a seek back: no restore any more
    h.wait_records(301);
    h.exact(1000);
    h.exact(500);
    h.wait_records(501);
    h.checked();
}

// The session turned the record's snapshots off (its own engine's restored run was wrong): the view restores nothing
// for that record either, although its render engine's restores are right.
TEST_CASE("view: a record whose snapshots the session turned off is not restored") {
    ViewHarness h({}, -1, 0, "0.5");
    REQUIRE_OK(bts_settings_set("snapshots", "0.5"));
    h.reopen({"--wrong-after-restore", "-1"});
    REQUIRE_OK(bts_settings_set("snapshots", nullptr));
    bts_snapshot_info ss{sizeof ss};
    REQUIRE_OK(bts_session_snapshots(h.s, h.r, &ss));
    REQUIRE(ss.enabled == 1);
    REQUIRE_OK(bts_edit_set_keys(h.p, h.r, 2000, 10, BTS_KEY_UP, BTS_KEY_UP));
    h.until([&] {
        bts_snapshot_info i{sizeof i};
        return bts_session_snapshots(h.s, h.r, &i) == BTS_OK && i.enabled == 0 && bts_session_busy(h.s) == 0;
    });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);
    h.wait_records(401);  // a replay from the load
    h.checked();
}

// The stale state only the view can reach: after a restore back the engine holds states ahead of its playhead; an edit
// ahead of the playhead (here: the deltas from frame 1000 on doubled, so the states' frames move) makes those states
// stale although the engine never played the edited frames. The next restore must drop them (drop_after = the
// edit's frame): without it the old input's state at an old mark t would serve the seek to t and the run would
// differ from the session's trace.
TEST_CASE("view: an edit ahead of the playhead, then a seek back") {
    ViewHarness h({}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);
    h.wait_records(2501);
    std::vector<bts_frame> f = frames_of(h.p, h.r);
    const std::set<int64_t> old_marks = state_marks(f, 500);
    for (size_t i = 1000; i < f.size(); ++i) f[i].delta_ms *= 2;
    const std::set<int64_t> new_marks = state_marks(f, 500);
    REQUIRE_OK(bts_edit_set_frames(h.p, h.r, 1000, int64_t(f.size()) - 1000, f.data() + 1000));
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 400, 0));
    h.poll();
    h.wait_records(1000);  // cut at the edit; the run waits at 400 and goes on with the new frames
    h.exact(1500);
    h.wait_records(1501);
    h.idle(100);  // the states of the run to 1500 are known
    // An old mark in (1000, 1500] that is no new mark, with a new mark before it.
    int64_t target = -1;
    for (int64_t m : old_marks)
        if (m > 1000 && m <= 1500 && !new_marks.count(m) && new_marks.lower_bound(1001) != new_marks.end() &&
            *new_marks.lower_bound(1001) < m)
            target = m;
    REQUIRE(target > 0);
    h.exact(target);
    h.wait_records(1501);
    h.checked();
    h.exact(1500);
    h.checked();
}

// An edit while the RESTORE is on its way: its drop_after did not know the edit, so the state it answers with (925) is
// after the edit (700) and must not be played from; the view asks again. Played from 925 the records would stop at
// the edit (the run's records would not join them).
TEST_CASE("view: an edit while a restore is on its way") {
    ViewHarness h({"--restore-delay-ms", "500"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    REQUIRE_OK(bts_view_set_target(h.v, h.p, h.r, 1000, 0));
    h.idle(150);
    REQUIRE_OK(bts_edit_set_keys(h.p, h.r, 700, 10, BTS_KEY_UP, BTS_KEY_UP));
    h.exact(1000);
    h.wait_records(1001);
    h.checked();
}

// An edit behind the playhead: the engine is restored to a state before the edit in place. Played at most 1000
// frames/s (a replay to 2 900 measured 3.9 s), the restore to the state at 2641 plays 260 frames. The limit sits
// between the two.
TEST_CASE("view: an edit behind the playhead restores before it") {
    ViewHarness h({"--frame-sleep-us", "1000"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2900);
    h.wait_records(2901);
    REQUIRE_OK(bts_edit_set_keys(h.p, h.r, 2700, 10, BTS_KEY_UP, BTS_KEY_UP));
    h.exact(2900);
    CHECK(h.st.last_seek_ms < 2000);
    h.wait_records(2901);
    h.checked();
}

TEST_CASE("view: a record switch starts another engine; its seeks back restore it") {
    ViewHarness h({}, -1, 0, "0.5");
    bts_record_id r2 = 0;
    REQUIRE_OK(bts_record_create(h.p, "r2", 1, 3000, 264, &r2));
    REQUIRE_OK(bts_edit_set_keys(h.p, r2, 0, 3000, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);
    h.wait_records(2501);
    h.exact(2000, r2);  // another record: a new engine from the load
    h.wait_records(2001);
    h.exact(500, r2);
    h.wait_records(2001);
    h.exact(400);  // and back: a new engine again
    h.wait_records(401);
    h.exact(2000);
    h.wait_records(2001);
    h.exact(1200);
    h.wait_records(2001);
    h.checked();
}

// The poser rule with snapshots: a seek back that a state serves restores the exact engine in place, also the first
// one (the records past the target stay); a seek back before the first state replays from the load with a new engine,
// and the old one becomes the poser.
TEST_CASE("view: with previews a seek back restores in place, and a replay makes the poser") {
    ViewHarness h({}, -1, 0, "0.5", true);
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(400);
    h.wait_records(2501);
    h.exact(100);   // before the first state: a new engine from the load
    h.wait_records(101);
    h.exact(1500);
    h.wait_records(1501);
    h.exact(600);
    h.wait_records(1501);
    h.checked();
}

// The first seek back with previews restores the state at 2245 instead of playing 2 300 frames from the load (over
// 2.3 s at the fake engine's 1000 frames/s here).
TEST_CASE("view: the first seek back restores") {
    ViewHarness h({"--frame-sleep-us", "1000"}, -1, 0, "0.5", true);
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.exact(2300);
    CHECK(h.st.last_seek_ms < 1200);
    h.wait_records(2501);
    h.checked();
    h.exact(2450);  // forward from there: the same run goes on
    h.checked();
}

// A view opened again (the GUI's next run of the program) gets the record's states from its pack, with the records
// before them from the traces beside them: a far target restores instead of playing from the load.
TEST_CASE("view: a view opened later continues from the states the record's pack keeps") {
    ViewHarness h({"--frame-sleep-us", "1000"}, -1, 0, "0.5");
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(2500);
    h.wait_records(2501);
    h.reopen_view();
    h.exact(2300);
    CHECK(h.st.last_seek_ms < 1200);
    h.wait_records(2301);
    h.checked();
    h.exact(100);  // before the first state: from the load
    h.wait_records(101);
    h.checked();
}

// Ghosts with an engine that does not read the ghost block (the fake engine): its pictures stay exact, with no
// endless redraw, before and after the ghosts change.
TEST_CASE("view: ghosts set for an engine without them leave its pictures exact") {
    ViewHarness h;
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(500);
    bts_ghost g{};
    g.ball_type = BTS_BALL_WOOD;
    g.colour = 0x4aa8ff;
    g.matrix[0] = g.matrix[4] = g.matrix[8] = 1.0f;
    REQUIRE_OK(bts_view_set_ghosts(h.v, &g, 1));
    h.exact(500);
    h.exact(800);
    g.matrix[9] = 3.0f;
    REQUIRE_OK(bts_view_set_ghosts(h.v, &g, 1));
    h.exact(800);
    REQUIRE_OK(bts_view_set_ghosts(h.v, nullptr, 0));
    h.exact(300);
    CHECK(bts_view_set_ghosts(h.v, nullptr, 2) == BTS_E_ARG);
    h.checked();
}

// The own camera with an engine that does not read the ghost block: pictures stay exact; bad values are refused.
TEST_CASE("view: the own camera set for an engine without it leaves its pictures exact") {
    ViewHarness h;
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(400);
    bts_view_camera c{BTS_CAMERA_ORBIT, 30.0f, 10.0f, 1.5f, {0, 0, 0}};
    REQUIRE_OK(bts_view_set_camera(h.v, &c));
    h.exact(400);
    h.exact(600);
    bts_view_camera f{BTS_CAMERA_FREE, 90.0f, 20.0f, 1.0f, {1.0f, 2.0f, 3.0f}};
    REQUIRE_OK(bts_view_set_camera(h.v, &f));
    h.exact(500);
    REQUIRE_OK(bts_view_set_camera(h.v, nullptr));
    h.exact(200);
    c.distance = 20.0f;
    CHECK(bts_view_set_camera(h.v, &c) == BTS_E_ARG);
    c.distance = 1.0f, c.yaw = std::nanf("");
    CHECK(bts_view_set_camera(h.v, &c) == BTS_E_ARG);
    f.pitch = 95.0f;
    CHECK(bts_view_set_camera(h.v, &f) == BTS_E_ARG);
    c.mode = 7;
    CHECK(bts_view_set_camera(h.v, &c) == BTS_E_ARG);
    h.checked();
}

// Bodies with an engine that does not read the probe block: a pick fails at once and says why, a watch leaves the
// pictures exact and reports nothing, and bad arguments are refused.
TEST_CASE("view: picks and watches with an engine without them") {
    ViewHarness h;
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(400);
    REQUIRE_OK(bts_view_pick(h.v, 400, 10.0f, 20.0f));
    bts_view_pick_info r{};
    REQUIRE_OK(bts_view_pick_result(h.v, &r));
    CHECK(r.state == BTS_VIEW_PICK_FAILED);
    CHECK(std::string(r.message).find("cannot pick") != std::string::npos);
    CHECK(bts_view_pick(h.v, 400, std::nanf(""), 0.0f) == BTS_E_ARG);
    const uint32_t watch[] = {77, 0, 77, 12};
    REQUIRE_OK(bts_view_set_watch(h.v, watch, 4));
    h.exact(400);
    h.exact(600);
    bts_view_body b{};
    CHECK(bts_view_body_get(h.v, 77, &b) == BTS_E_NOT_FOUND);
    const float* pts = nullptr;
    const uint16_t* tris = nullptr;
    int32_t np = 0, nt = 0;
    CHECK(bts_view_body_shape(h.v, 77, &pts, &np, &tris, &nt) == BTS_E_NOT_FOUND);
    CHECK(bts_view_set_watch(h.v, nullptr, 1) == BTS_E_ARG);
    REQUIRE_OK(bts_view_set_watch(h.v, nullptr, 0));
    h.exact(300);
    h.checked();
}

// Scripts with an engine that does not read the script block: a request fails at once and says why, a watch leaves
// the pictures exact and reports nothing, and bad arguments are refused.
TEST_CASE("view: script requests and watches with an engine without them") {
    ViewHarness h;
    h.until([&] { return bts_session_busy(h.s) == 0; });
    h.exact(400);
    REQUIRE_OK(bts_view_script_request(h.v, BTS_SCRIPT_LIST, 0, 400));
    bts_view_script_answer a{};
    REQUIRE_OK(bts_view_script_result(h.v, &a));
    CHECK(a.state == BTS_VIEW_SCRIPT_FAILED);
    CHECK(std::string(a.message).find("cannot show scripts") != std::string::npos);
    REQUIRE_OK(bts_view_script_request(h.v, 9, 0, 400));
    REQUIRE_OK(bts_view_script_result(h.v, &a));
    CHECK(a.state == BTS_VIEW_SCRIPT_FAILED);
    const uint32_t watch[] = {55, 0, 55};
    REQUIRE_OK(bts_view_set_script_watch(h.v, watch, 3));
    h.exact(400);
    const bts_view_script_state* st = nullptr;
    CHECK(bts_view_script_state_get(h.v, &st) == BTS_E_NOT_FOUND);
    CHECK(bts_view_set_script_watch(h.v, nullptr, 2) == BTS_E_ARG);
    REQUIRE_OK(bts_view_set_script_watch(h.v, nullptr, 0));
    h.exact(300);
    h.checked();
}
