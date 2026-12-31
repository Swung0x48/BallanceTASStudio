// One engine for the trace and the Game View (docs/core.md "One engine"), against the fake engine: who has the engine
// at a seek, an edit, a playback and a failure, and that the trace is the one a session makes alone.
#include "common.hpp"

#include <chrono>
#include <functional>
#include <utility>

namespace {

struct Shared {
    bts_project* p = nullptr;
    bts_session* s = nullptr;
    bts_view* v = nullptr;
    bts_view_status st{};
    bts_record_id r = 0;
    int faults = 0;  // determinism notices
    std::string scratch = u8(test_dir() / "scratch");
    std::vector<std::string> args;

    explicit Shared(std::vector<std::string> view_args = {}, const std::vector<std::string>& session_args = {})
        : args(std::move(view_args)) {
        REQUIRE_OK(bts_settings_set("snapshots", "1"));
        REQUIRE_OK(bts_project_new(&p));
        REQUIRE_OK(bts_record_create(p, "r", 1, 3000, 264, &r));
        bts_session_options so{sizeof so};
        so.engine_path = BTS_FAKE_ENGINE;
        so.scratch_dir = scratch.c_str();
        std::vector<const char*> argv;
        for (auto& a : session_args) argv.push_back(a.c_str());
        so.engine_args = argv.data();
        so.engine_arg_count = int32_t(argv.size());
        REQUIRE_OK(bts_session_open(p, &so, &s));
        open_view();
        REQUIRE_OK(bts_settings_set("snapshots", nullptr));
    }
    ~Shared() {
        bts_view_close(v);
        bts_session_close(s);
        bts_project_close(p);
    }
    void open_view() {
        std::vector<const char*> argv;
        for (auto& a : args) argv.push_back(a.c_str());
        bts_view_options vo{sizeof vo};
        vo.engine_path = BTS_FAKE_ENGINE;
        vo.scratch_dir = scratch.c_str();
        vo.width = 64, vo.height = 48;
        vo.preview = -1;
        vo.engine_args = argv.data();
        vo.engine_arg_count = int32_t(argv.size());
        vo.share = 1;
        REQUIRE_OK(bts_view_open(&vo, &v));
    }
    void simulate() { REQUIRE_OK(bts_session_simulate(s, r, BTS_PRIORITY_EDITING, BTS_SIM_VIEWED)); }
    void target(int64_t f, uint32_t flags = 0) { REQUIRE_OK(bts_view_set_target(v, p, r, f, flags)); }
    void poll() {
        bts_notice n[64];
        int32_t count = 0;
        REQUIRE_OK(bts_session_poll(s, n, 64, &count));
        for (int32_t i = 0; i < count; ++i) faults += n[i].kind == BTS_NOTICE_DETERMINISM;
        st.struct_size = sizeof st;
        if (v) REQUIRE_OK(bts_view_poll(v, s, &st));
    }
    void until(const std::function<bool()>& pred) {
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        for (poll(); !pred(); poll()) {
            REQUIRE_MESSAGE(std::chrono::steady_clock::now() < end, "timed out");
            bts_session_wait(s, 2);
        }
    }
    void picture(int64_t f) {
        target(f);
        until([&] { return st.state == BTS_VIEW_READY || st.state == BTS_VIEW_FAILED; });
        REQUIRE_MESSAGE(st.state == BTS_VIEW_READY, st.message);
        REQUIRE(st.frame == f);
        CHECK(st.rgba[0] == uint8_t(f));
        CHECK(st.rgba[1] == uint8_t(f >> 8));
    }
    bts_trace_info trace() {
        bts_trace* t = nullptr;
        REQUIRE_OK(bts_trace_get(s, r, &t));
        bts_trace_info i{};
        REQUIRE_OK(bts_trace_info_get(t, &i));
        return i;
    }
    void complete() {
        until([&] { return !bts_session_busy(s); });
        CHECK(trace().state == BTS_TRACE_COMPLETE);
        CHECK(trace().frames == 3000);
    }
    // The engines of the record, without spares, ending ones and the check from frame 0.
    int engines() {
        int n = 0;
        for (const bool of_view : {false, true}) {
            bts_engine_state e[16];
            int32_t count = 0;
            if (of_view && !v) break;
            REQUIRE_OK(of_view ? bts_view_engines(v, e, 16, &count) : bts_session_engines(s, e, 16, &count));
            for (int32_t i = 0; i < count; ++i)
                n += e[i].role == BTS_ENGINE_ROLE_RUN || e[i].role == BTS_ENGINE_ROLE_HOME || e[i].role == BTS_ENGINE_ROLE_VIEW;
        }
        return n;
    }
    // The TraceHash of the record as it is now, from a session of its own.
    uint64_t hash_alone() {
        bts_session_options so{sizeof so};
        so.engine_path = BTS_FAKE_ENGINE;
        so.scratch_dir = scratch.c_str();
        so.snapshot_interval_ms = -1;
        bts_session* alone = nullptr;
        REQUIRE_OK(bts_session_open(p, &so, &alone));
        REQUIRE_OK(bts_session_simulate(alone, r, BTS_PRIORITY_EDITING, 0));
        bts_notice n[64];
        int32_t count = 0;
        while (bts_session_busy(alone)) bts_session_wait(alone, 20), bts_session_poll(alone, n, 64, &count);
        bts_trace* t = nullptr;
        REQUIRE_OK(bts_trace_get(alone, r, &t));
        bts_trace_info i{};
        REQUIRE_OK(bts_trace_info_get(t, &i));
        bts_session_close(alone);
        return i.trace_hash;
    }
    void edit(int64_t f) { REQUIRE_OK(bts_edit_set_keys(p, r, f, 10, BTS_KEY_UP, BTS_KEY_UP)); }
};

}  // namespace

TEST_CASE("share: one engine makes the trace, the pictures and the edits") {
    Shared h;
    h.simulate();
    h.picture(1200);
    h.complete();
    CHECK(h.trace().trace_hash == h.hash_alone());
    h.picture(2700);
    h.picture(600);
    h.picture(2999);
    CHECK(h.engines() == 1);
    h.picture(1700);
    h.edit(1500);
    h.picture(1700);
    h.complete();
    CHECK(h.trace().trace_hash == h.hash_alone());
    h.picture(900);
    CHECK(h.engines() == 1);
    h.picture(20);  // before the first snapshot: another engine, until the target is past one again
    CHECK(h.engines() == 2);
    h.picture(800);
    CHECK(h.engines() == 1);
    CHECK(h.faults == 0);
}

TEST_CASE("share: a picture behind the playhead comes before the trace is complete") {
    Shared h({"--frame-sleep-us", "1000"});
    h.simulate();
    h.target(2900);
    h.until([&] { return h.trace().frames > 1500; });
    h.picture(700);
    CHECK(h.trace().state == BTS_TRACE_RUNNING);
    CHECK(h.trace().frames < 3000);
    h.picture(1000);
    h.complete();
    CHECK(h.engines() == 1);
    CHECK(h.trace().trace_hash == h.hash_alone());
    CHECK(h.faults == 0);
}

TEST_CASE("share: playback while the trace is incomplete has its own engine until it stops") {
    Shared h({"--frame-sleep-us", "500"});
    h.simulate();
    h.picture(400);
    h.until([&] { return h.trace().frames > 1000; });
    int64_t f = 400;
    const auto play = [&] { h.target(f = std::min<int64_t>(f + 5, 2999), BTS_VIEW_FOLLOW); };
    h.until([&] { return play(), h.engines() == 2; });
    h.edit(f + 200);  // ahead of the playback
    h.until([&] { return play(), !bts_session_busy(h.s); });
    CHECK(h.engines() == 2);
    h.picture(f);
    h.until([&] { return h.engines() == 1; });
    h.complete();
    CHECK(h.trace().trace_hash == h.hash_alone());
    CHECK(h.faults == 0);
}

TEST_CASE("share: a view opened later, and closed again") {
    Shared h;
    REQUIRE_OK(bts_session_simulate(h.s, h.r, BTS_PRIORITY_EDITING, 0));
    bts_view* v = std::exchange(h.v, nullptr);
    h.complete();
    h.v = v;
    h.picture(2000);
    CHECK(h.trace().state == BTS_TRACE_COMPLETE);  // the engine plays the record without the trace changing
    h.until([&] {
        bts_snapshot_info i{sizeof i};
        REQUIRE_OK(bts_session_snapshots(h.s, h.r, &i));
        return h.engines() == 1 && i.newest_frame > 2500;
    });
    bts_view_close(std::exchange(h.v, nullptr));
    h.edit(1500);
    h.complete();
    CHECK(h.trace().trace_hash == h.hash_alone());
    CHECK(h.engines() == 1);
    h.open_view();
    h.picture(1600);
    CHECK(h.engines() == 1);
    CHECK(h.faults == 0);
}

TEST_CASE("share: the events of the last tick stay single when the record is played again for its snapshots") {
    const std::vector<std::string> args = {"--tail-frames", "3", "--tail-event"};
    Shared h(args, args);
    REQUIRE_OK(bts_edit_set_keys(h.p, h.r, 0, 3000, BTS_KEY_UP, BTS_KEY_UP));  // finishes
    REQUIRE_OK(bts_session_simulate(h.s, h.r, BTS_PRIORITY_EDITING, 0));
    bts_view* v = std::exchange(h.v, nullptr);
    h.until([&] { return !bts_session_busy(h.s); });
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_get(h.s, h.r, &t));
    REQUIRE(h.trace().finish_frame > 0);
    const int64_t events = bts_trace_event_count(t);
    h.v = v;
    h.target(3000);
    h.until([&] { return h.st.state == BTS_VIEW_PAST_END && h.engines() == 1; });
    REQUIRE_OK(bts_session_verify(h.s, h.r));  // (starts once the engine has played the record)
    bts_snapshot_info i{sizeof i};
    h.until([&] { return bts_session_snapshots(h.s, h.r, &i) == BTS_OK && i.check >= BTS_SNAPSHOT_CHECK_PASSED; });
    CHECK(i.check == BTS_SNAPSHOT_CHECK_PASSED);
    CHECK(bts_trace_event_count(t) == events);
}

TEST_CASE("share: when the shared engine fails, the trace and the pictures have an engine each") {
    for (const std::vector<std::string>& args : {std::vector<std::string>{"--refuse-restore", "1"}, {"--lose-restore", "1"},
                                                 {"--wrong-after-restore", "700"}, {"--no-snapshots"}}) {
        INFO(args[0]);
        Shared h(args);
        h.simulate();
        h.picture(2000);
        h.complete();
        h.picture(1000);
        h.edit(900);
        h.picture(1100);
        h.complete();
        CHECK(h.trace().trace_hash == h.hash_alone());
    }
    Shared h({"--crash-at", "1500"});  // the render engine never gets past it
    h.simulate();
    h.target(1000);
    h.complete();
    CHECK(h.trace().trace_hash == h.hash_alone());
}
