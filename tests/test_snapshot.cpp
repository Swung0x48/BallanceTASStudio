// Snapshots in the scheduler (docs/snapshots.md) against the fake engine's restore model: an edit behind the playhead
// continues from the newest snapshot at or before it, none that an edit made wrong is ever used, every way a restore can
// fail ends in a replay from frame 0, the checks catch an engine that is wrong after a restore, and with snapshots off
// nothing changes.
#include "common.hpp"

#include <fstream>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <thread>

namespace {

struct Harness {
    bts_project* p = nullptr;
    bts_session* s = nullptr;
    std::vector<bts_notice> seen;  // every notice so far (texts copied below)
    std::vector<std::string> texts;

    struct Options {
        std::vector<std::string> args;
        int32_t interval_ms = 500;  // -1: off
        int32_t budget_mb = 0;
        int stall_ms = 0;
        int32_t backend = BTS_BACKEND_X87SOFT;
        bts_project* shared = nullptr;
    };

    explicit Harness(Options o) {
        p = o.shared;
        if (!p) REQUIRE_OK(bts_project_new(&p));
        owns_project = !o.shared;
        std::string scratch = u8(test_dir() / "scratch");
        argstore = std::move(o.args);
        for (auto& a : argstore) argv.push_back(a.c_str());
        bts_session_options so{sizeof so};
        so.backend = o.backend;
        so.engine_path = BTS_FAKE_ENGINE;
        so.scratch_dir = scratch.c_str();
        so.engine_args = argv.data();
        so.engine_arg_count = int32_t(argv.size());
        so.pool_size = 2;
        so.stall_timeout_ms = o.stall_ms;
        so.load_timeout_ms = 20000;
        so.snapshot_interval_ms = o.interval_ms;
        so.snapshot_memory_mb = o.budget_mb;
        REQUIRE_OK(bts_session_open(p, &so, &s));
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

    void poll() {
        bts_notice n[64];
        int32_t count = 0;
        REQUIRE_OK(bts_session_poll(s, n, 64, &count));
        for (int32_t i = 0; i < count; ++i) {
            seen.push_back(n[i]);
            texts.emplace_back(n[i].text);
        }
    }
    // Polls until pred() holds; fails after timeout_ms.
    void until(const std::function<bool()>& pred, int timeout_ms = 30000) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!pred()) {
            REQUIRE_MESSAGE(std::chrono::steady_clock::now() < end, "timed out");
            bts_session_wait(s, 20);
            poll();
        }
    }
    // Polls for a while without a condition (an engine dying while idle, a re-check that may start).
    void idle_for(int ms) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            bts_session_wait(s, 20);
            poll();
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
    // Log lines (the fake engine's among them) holding `part`.
    int logs(const std::string& part) const {
        int c = 0;
        for (size_t i = 0; i < seen.size(); ++i) c += seen[i].kind == BTS_NOTICE_LOG && texts[i].find(part) != std::string::npos;
        return c;
    }
    std::string last_log(const std::string& part) const {
        for (size_t i = seen.size(); i-- > 0;)
            if (seen[i].kind == BTS_NOTICE_LOG && texts[i].find(part) != std::string::npos) return texts[i];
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
    bts_snapshot_info states(bts_record_id r) {
        bts_snapshot_info i{sizeof i};
        REQUIRE_OK(bts_session_snapshots(s, r, &i));
        return i;
    }
    // The record's trace is complete and nothing runs for it.
    void settle(bts_record_id r, int timeout_ms = 60000) {
        until([&] { return info(r).state == BTS_TRACE_COMPLETE && !bts_session_busy(s); }, timeout_ms);
    }

private:
    bool owns_project = true;
    std::vector<std::string> argstore;
    std::vector<const char*> argv;
};

// Everything a trace holds that a run decides: its records byte for byte, its events, and its run's end.
struct TraceCopy {
    bts_trace_info info{};
    std::vector<bts_trace_record> records;
    struct Ev {
        int32_t kind, a, b;
        int64_t frame;
        std::string text;
        bool operator==(const Ev&) const = default;
    };
    std::vector<Ev> events;
};

TraceCopy copy_of(bts_trace* t) {
    TraceCopy c;
    REQUIRE_OK(bts_trace_info_get(t, &c.info));
    c.records.resize(size_t(c.info.frames));
    for (int64_t f = 0; f < c.info.frames; ++f) REQUIRE_OK(bts_trace_frame(t, f, &c.records[size_t(f)]));
    for (int64_t e = 0; e < bts_trace_event_count(t); ++e) {
        bts_event_info ev{};
        REQUIRE_OK(bts_trace_event(t, e, &ev));
        c.events.push_back({ev.kind, ev.a, ev.b, ev.frame, ev.text});
    }
    return c;
}

// A fresh simulation of the record's current frames in a session of its own, without snapshots.
TraceCopy reference(bts_project* p, bts_record_id r, std::vector<std::string> args) {
    Harness::Options o;
    o.args = std::move(args);
    o.interval_ms = -1;
    o.shared = p;
    Harness h(o);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    return copy_of(h.trace(r));
}

// The trace equals a replay of the record from frame 0, frame by frame, event by event and in the run's end.
void check_equal(Harness& h, bts_record_id r, const std::vector<std::string>& args) {
    TraceCopy got = copy_of(h.trace(r)), want = reference(h.p, r, args);
    CHECK(got.info.state == BTS_TRACE_COMPLETE);
    CHECK(got.info.frames == want.info.frames);
    CHECK(got.info.valid_frames == want.info.valid_frames);
    CHECK(got.info.end_reason == want.info.end_reason);
    CHECK(got.info.finish_frame == want.info.finish_frame);
    CHECK(std::memcmp(&got.info.sr_ms, &want.info.sr_ms, sizeof got.info.sr_ms) == 0);
    CHECK(got.info.trace_hash == want.info.trace_hash);
    REQUIRE(got.records.size() == want.records.size());
    int64_t first_diff = -1;
    for (size_t f = 0; f < got.records.size() && first_diff < 0; ++f)
        if (std::memcmp(&got.records[f], &want.records[f], sizeof got.records[f]) != 0) first_diff = int64_t(f);
    CHECK(first_diff == -1);
    CHECK(got.events == want.events);
}

int64_t ready(Harness& h, bts_record_id r) { return bts_trace_frames_ready(h.trace(r)); }

const std::vector<std::string> kFar = {"--finish-z", "1e9"};

std::vector<std::string> far_with(std::vector<std::string> more) {
    std::vector<std::string> a = kFar;
    a.insert(a.end(), more.begin(), more.end());
    return a;
}

}  // namespace

TEST_CASE("snapshots: the files of older versions are measured and cleared, and nothing else in their folder") {
    const fs::path dir = test_dir() / "custom-store", world = dir / "0123456789abcdef";
    const std::string pack = "0123456789abcdef-fedcba9876543210.pack";
    const std::string base = "0123456789abcdef-12-fedcba9876543210";
    const std::string surface = "surface-1234567890abcdef-128.bin";
    const std::vector<fs::path> files = {
        dir / pack, dir / (pack + ".part"), dir / "pieces.bin", world / (base + ".snap"), world / (base + ".trc"),
        world / (base + ".trc.tmp"), world / (base + ".snap.unpack"), world / (base + ".trc.unpack.tmp"),
        world / surface, world / (surface + ".bts-432-1.part"), world / "bts-432-1-2.snap",
        world / "bts-432-1-3.snap.part", dir / "1111111111111111" / (surface + ".unpack.tmp")};
    const std::vector<fs::path> keep = {
        dir / "other.pack", dir / "other.pack.part", dir / "other" / pack, dir / (base + ".snap"),
        world / "record.tas", world / "other.trc", world / "other.snap", world / "surface-mine.bin",
        world / "ffffffffffffffff-12-fedcba9876543210.snap", world / "subfolder" / surface};
    auto write = [](const fs::path& p) {
        fs::create_directories(p.parent_path());
        REQUIRE(std::ofstream(p, std::ios::binary).write("abc", 3).good());
    };
    for (const auto& p : files) write(p);
    for (const auto& p : keep) write(p);
    fs::resize_file(files.back(), 0);  // an interrupted write still counts
    std::error_code ec;
    const fs::path link = dir / "2222222222222222";
    fs::create_directory_symlink(world / "subfolder", link, ec);  // Windows may need permission

    // the settings of an older version name the folder
    {
        std::ofstream out(test_dir() / "settings.json", std::ios::binary);
        out << "{\"snapshot_dir\": \"" << fs::path(dir).generic_string() << "\", \"snapshot_budget_mb\": \"64\"}";
    }
    const std::string config = u8(test_dir());
    const bts_init_options init{sizeof init, config.c_str()};
    REQUIRE_OK(bts_init(&init));
    uint64_t count = 0, bytes = 0;
    CHECK_OK(bts_old_snapshots_size(&count, &bytes));
    CHECK(count == files.size());
    CHECK(bytes == (files.size() - 1) * 3);
    for (const auto& p : files) CHECK(fs::exists(p));
    CHECK_OK(bts_old_snapshots_clear());
    CHECK_FALSE(fs::exists(dir / "1111111111111111"));
    CHECK_OK(bts_old_snapshots_size(&count, &bytes));
    CHECK(count == 0);
    CHECK(bytes == 0);
    CHECK_OK(bts_old_snapshots_clear());
    for (const auto& p : files) CHECK_FALSE(fs::exists(p));
    for (const auto& p : keep) CHECK(fs::is_regular_file(p));
    REQUIRE_OK(bts_init(&init));
    const char* value = nullptr;
    REQUIRE_OK(bts_settings_get("snapshot_dir", &value));
    CHECK(value == nullptr);  // the folder's key went with its files
    REQUIRE_OK(bts_settings_migrate());
    REQUIRE_OK(bts_settings_get("snapshot_budget_mb", &value));
    CHECK(value == nullptr);  // and an update leaves the disk size behind
    REQUIRE_OK(bts_settings_clear());
    if (!ec) CHECK(fs::is_symlink(link));
}

TEST_CASE("score ball facing defaults to the game and separates traces and snapshots in one session") {
    bool found = false;
    for (int i = 0; i < bts_quirk_count(); ++i) {
        bts_quirk_info q{};
        REQUIRE_OK(bts_quirk_at(i, &q));
        if (std::strcmp(q.id, "view_update")) continue;
        found = true;
        CHECK(q.default_value == 1);
        CHECK(q.backends == (1u << BTS_BACKEND_X87SOFT));
    }
    REQUIRE(found);
    Harness h({});
    const auto r = h.record(1500, 132, BTS_KEY_UP);
    int32_t value = 0;
    REQUIRE_OK(bts_record_quirk_get(h.p, r, "view_update", &value));
    CHECK(value == 1);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    const auto original = h.info(r).trace_hash;
    REQUIRE(h.states(r).states > 0);

    REQUIRE_OK(bts_record_quirk_set(h.p, r, "view_update", 0));
    CHECK(bts_trace_frames_ready(h.trace(r)) == 0);
    CHECK(h.states(r).states == 0);
    h.settle(r);
    CHECK(h.info(r).trace_hash != original);  // the fake encodes the LOAD switch in the trajectory
    REQUIRE_OK(bts_edit_undo(h.p));
    h.settle(r);
    CHECK(h.info(r).trace_hash == original);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
}

TEST_CASE("the 2002 backend never receives the score ball facing option") {
    Harness::Options options{{"--phys2002"}};
    options.backend = BTS_BACKEND_PHYS2002;
    Harness h(options);
    const auto r = h.record(500, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    const auto baseline = h.info(r).trace_hash;
    REQUIRE_OK(bts_record_quirk_set(h.p, r, "view_update", 0));
    h.settle(r);
    CHECK(h.info(r).trace_hash == baseline);
}

TEST_CASE("snapshots: an edit behind the playhead continues from the newest state at or before it") {
    Harness h({kFar});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
    bts_snapshot_info ss = h.states(r);
    CHECK(ss.enabled == 1);
    CHECK(ss.states > 30);  // one per 500 ms of game time: about one per 66 frames of 3000
    CHECK(ss.bytes == uint64_t(ss.states) * (100u << 10));
    CHECK(ss.oldest_frame > 0);
    CHECK(ss.newest_frame <= 3000);
    CHECK(h.logs("fake engine: snapshot CONFIG interval 500") == 1);

    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    const int64_t s = h.last(BTS_NOTICE_RESTORED)->first;
    CHECK(s <= 1000);
    CHECK(s > 1000 - 70);
    CHECK(h.last(BTS_NOTICE_RESTORED)->code == 1500);  // the fake's restore time in microseconds
    CHECK(h.last_log("fake engine: DROP") == "fake engine: DROP after 1000");
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == s);
    // The continued run's trace notices start at the state.
    for (size_t i = h.seen.size(); i-- > 0;) {
        if (h.seen[i].kind == BTS_NOTICE_RUN_STARTED) break;
        if (h.seen[i].kind == BTS_NOTICE_TRACE) CHECK(h.seen[i].first >= s);
    }
    CHECK(h.info(r).determinism_errors == 0);
    ss = h.states(r);
    CHECK(ss.restores == 1);
    CHECK(ss.last_restore_frame == s);
    CHECK(ss.last_restore_ms == doctest::Approx(1.5));
    CHECK(ss.refusals == 0);
    check_equal(h, r, kFar);

    // The same engine serves the next edit too: it stayed the record's home.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 2);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first > 1900);
    CHECK(h.logs("fake engine: snapshot CONFIG") == 1);  // one engine, configured once
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    check_equal(h, r, kFar);
}

TEST_CASE("snapshots: an event published after the record of the frame before the edit is no fault") {
    // The engine publishes a frame's record before its events. Here frame 999's event comes 300 ms after its record,
    // so the continued run's batch that ends at the edit point's frame 1000 does not hold it yet: the check of the
    // events before the edit point must wait for them instead of reporting the event as missing.
    const auto args = far_with({"--late-event-at", "999", "300"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first < 999);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    CHECK(h.info(r).determinism_errors == 0);
    CHECK(h.states(r).enabled == 1);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: a run that finished the level restores too, and an edit before every state replays from 0") {
    Harness h({{}});  // the fake's LevelFinish at z = 150
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    REQUIRE(h.info(r).end_reason == BTS_END_FINISH);
    REQUIRE(h.info(r).frames > 300);

    REQUIRE_OK(bts_edit_set_keys(h.p, r, 250, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 250);
    CHECK(h.info(r).end_reason == BTS_END_FINISH);
    check_equal(h, r, {});

    // Before the first state (about frame 66): nothing to go back to, so a replay from frame 0, asked of no engine.
    const int restores = h.logs("RESTORE frame ");
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 30, 10, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.logs("RESTORE frame ") == restores);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    check_equal(h, r, {});
}

TEST_CASE("snapshots: a finish found again after a longer version keeps the events of its last tick") {
    const std::vector<std::string> args = {"--tail-frames", "3", "--tail-event"};
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    const int64_t finish = h.info(r).frames;
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 250, 2750, BTS_KEY_UP, 0));
    h.settle(r);
    REQUIRE(h.info(r).frames > finish);
    REQUIRE_OK(bts_edit_undo(h.p));
    h.settle(r);
    CHECK(h.info(r).frames == finish);
    check_equal(h, r, args);
    REQUIRE_OK(bts_session_verify(h.s, r));
    h.until([&] { return h.states(r).check == BTS_SNAPSHOT_CHECK_PASSED; });
}

TEST_CASE("snapshots: a refused restore replays from frame 0 by itself") {
    const auto args = far_with({"--refuse-restore", "1"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORE_REFUSED) == 1);
    const bts_notice* n = h.last(BTS_NOTICE_RESTORE_REFUSED);
    CHECK(n->first == 1000);
    CHECK(n->code == BTS_RESTORE_FAILURE_REFUSED);
    CHECK(h.text_of(BTS_NOTICE_RESTORE_REFUSED) == "asked to refuse the restore");
    CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    CHECK(h.count(BTS_NOTICE_ENGINE_ERROR) == 0);
    bts_snapshot_info ss = h.states(r);
    CHECK(ss.refusals == 1);
    CHECK(ss.enabled == 1);  // a refusal is no fault: the replaying engine keeps states again
    CHECK(std::string(ss.last_refusal) == "asked to refuse the restore");
    CHECK(ss.states > 0);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: a lost restore turns the record's snapshots off and replays from frame 0") {
    const auto args = far_with({"--lose-restore", "1"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORE_REFUSED) == 1);
    CHECK(h.last(BTS_NOTICE_RESTORE_REFUSED)->code == BTS_RESTORE_FAILURE_LOST);
    // The engine's own check after the restore is one of the four checks (check 2).
    REQUIRE(h.count(BTS_NOTICE_DETERMINISM) == 1);
    CHECK(h.last(BTS_NOTICE_DETERMINISM)->code == 1);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    CHECK(h.states(r).enabled == 0);
    check_equal(h, r, args);

    // Off for the record: the next edit asks no engine for a restore, and no engine keeps states for it.
    const int asked = h.logs("RESTORE frame "), configured = h.logs("snapshot CONFIG");
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.settle(r);
    CHECK(h.logs("RESTORE frame ") == asked);
    CHECK(h.logs("snapshot CONFIG") == configured);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: a restore that gets no answer in time is given up and the record replays from frame 0") {
    const auto args = far_with({"--restore-delay-ms", "3000"});
    Harness::Options o{args};
    o.stall_ms = 500;
    Harness h(o);
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.until([&] { return h.count(BTS_NOTICE_RESTORE_REFUSED) == 1; });
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(2500));
    CHECK(h.last(BTS_NOTICE_RESTORE_REFUSED)->code == BTS_RESTORE_FAILURE_NO_ANSWER);
    CHECK(h.text_of(BTS_NOTICE_RESTORE_REFUSED).find("did not answer a restore within 500 ms") != std::string::npos);
    h.settle(r);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    CHECK(h.count(BTS_NOTICE_ENGINE_ERROR) == 0);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: the snapshots end with their engine: one that died while idle is replaced by a replay from frame 0") {
    const auto args = far_with({"--die-idle-ms", "200"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    h.idle_for(700);  // the home engine exits after 200 ms without a message
    const size_t before = h.seen.size();
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.count(BTS_NOTICE_ENGINE_ERROR) == 0);
    for (size_t i = before; i < h.seen.size(); ++i) CHECK(h.seen[i].kind != BTS_NOTICE_DETERMINISM);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    CHECK(h.logs("fake engine: snapshot CONFIG") == 2);  // the second engine was configured too
    CHECK(h.states(r).enabled == 1);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: a record that grew past its engine's input replays from frame 0 on a larger engine") {
    Harness h({kFar});
    bts_record_id r = h.record(3000, 264, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    // The engine's input holds 65 536 frames (at least the record plus 16 384); the record grows past it.
    REQUIRE_OK(bts_edit_insert_frames(h.p, r, 1000, 70000, nullptr));
    h.settle(r, 120000);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    CHECK(h.logs("fake engine: snapshot CONFIG") == 2);
    CHECK(h.info(r).frames == 73000);
    check_equal(h, r, kFar);
}

TEST_CASE("snapshots: debounced edits restore once, to a state at or before the first of them") {
    Harness h({kFar});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    const int started = h.count(BTS_NOTICE_RUN_STARTED);
    for (int64_t k : {2000, 1500, 1800, 1200, 2500}) REQUIRE_OK(bts_edit_set_keys(h.p, r, k, 5, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RUN_STARTED) == started + 1);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.logs("RESTORE frame ") == 1);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1200);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first > 1200 - 70);
    check_equal(h, r, kFar);
}

TEST_CASE("snapshots: a run the user cancelled keeps its engine, and simulating again continues from a state") {
    const auto args = far_with({"--frame-sleep-us", "300"});
    Harness h({args});
    bts_record_id r = h.record(8000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.until([&] { return ready(h, r) >= 1500; });
    REQUIRE_OK(bts_session_cancel(h.s, r));
    h.until([&] { return h.count(BTS_NOTICE_RUN_FINISHED) == 1; });
    CHECK(h.last(BTS_NOTICE_RUN_FINISHED)->code == BTS_END_CANCELLED);
    CHECK(h.info(r).state == BTS_TRACE_CANCELLED);
    bts_snapshot_info ss = h.states(r);
    CHECK(ss.states > 10);  // the home engine is kept
    const int64_t valid = ready(h, r);

    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= valid);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first > valid - 70);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == h.last(BTS_NOTICE_RESTORED)->first);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: an edit ahead of a run that went back uses no snapshot of the pass before") {
    // The engine went back to about 400 and still holds the first pass's snapshots up to 3000, taken on the old frames.
    // Frames inserted at 1700 move every later one, so the new pass takes its snapshots at other frames and would
    // replace none of the old: they have to go.
    const auto args = far_with({"--frame-sleep-us", "200"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 400, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.until([&] { return h.count(BTS_NOTICE_RESTORED) == 1 && ready(h, r) > 450; });
    REQUIRE(ready(h, r) < 1500);
    std::vector<bts_frame> slow(31, bts_frame{});
    for (auto& f : slow) f.delta_ms = 3.0f, f.keys = BTS_KEY_LEFT;
    REQUIRE_OK(bts_edit_insert_frames(h.p, r, 1700, int64_t(slow.size()), slow.data()));
    CHECK(h.states(r).newest_frame <= 1700);  // at once
    h.settle(r);
    check_equal(h, r, args);
    for (int64_t k : {2900, 2500, 1900}) {  // each continues from a snapshot of the new pass
        REQUIRE_OK(bts_edit_set_keys(h.p, r, k, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.settle(r);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first <= k);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first > k - 70);
    }
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    check_equal(h, r, args);
    // With no snapshot past the edit the running engine takes it without a restart, as ever.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 100, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.until([&] { return ready(h, r) > 200; });
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2900, 20, BTS_KEY_LEFT, BTS_KEY_LEFT));
    CHECK(h.count(BTS_NOTICE_EDIT_AHEAD) == 1);
    h.settle(r);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: past the idle engines the session keeps, the record used longest ago replays from frame 0") {
    REQUIRE_OK(bts_settings_set("snapshot_homes", "1"));
    Harness h({kFar});
    bts_record_id a = h.record(1000, 132, BTS_KEY_UP), b = h.record(1000, 132, BTS_KEY_RIGHT);
    for (bts_record_id r : {a, b}) {
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
    }
    CHECK(h.states(a).states == 0);
    CHECK(h.states(b).states > 0);
    REQUIRE_OK(bts_edit_set_keys(h.p, a, 900, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(a);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
    CHECK(h.states(a).states > 0);  // and it is the one kept now
    CHECK(h.states(b).states == 0);
    check_equal(h, a, kFar);
    REQUIRE_OK(bts_settings_set("snapshot_homes", nullptr));
}

TEST_CASE("snapshots: an engine wrong after a restore is caught by every check that can see it") {
    // Each case: the fake engine's fault, the frame of the edit, and what the DETERMINISM notice names.
    struct Case {
        const char* name;
        std::vector<std::string> knob;
        const char* names;
    };
    const Case cases[] = {
        {"frames after the state (check 1)", {"--wrong-after-restore", "-1"}, "differs from the cached trace"},
        {"events after the state (check 1)", {"--wrong-event-after-restore"}, "an event of kind 100"},
        {"the run's TraceHash (check 3)", {"--wrong-hash-after-restore"}, "TraceHash"},
        {"frames past the edit (check 4, the re-check from frame 0)", {"--wrong-after-restore", "2000"}, "the check from frame 0"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        const auto args = far_with(c.knob);
        Harness h({args});
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.until([&] { return h.count(BTS_NOTICE_DETERMINISM) > 0; });
        REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
        REQUIRE(h.last(BTS_NOTICE_RESTORED)->first < 1000);  // frames [s, 1000) are compared
        CHECK(h.count(BTS_NOTICE_DETERMINISM) == 1);
        CHECK(h.last(BTS_NOTICE_DETERMINISM)->code == 1);
        CHECK(h.text_of(BTS_NOTICE_DETERMINISM).find(c.names) != std::string::npos);
        h.settle(r);
        // The record ends with a replay from frame 0 and its snapshots off.
        CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
        bts_snapshot_info ss = h.states(r);
        CHECK(ss.enabled == 0);
        if (std::string(c.names) == "the check from frame 0") CHECK(ss.check == BTS_SNAPSHOT_CHECK_FAULT);
        check_equal(h, r, args);
    }
}

TEST_CASE("snapshots: the re-check from frame 0 passes a right restore, on request too, and an edit cancels it") {
    Harness h({kFar});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    CHECK(bts_session_verify(h.s, r) == BTS_E_NOT_READY);  // no trace yet
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    CHECK(h.states(r).check == BTS_SNAPSHOT_CHECK_NONE);  // a run from frame 0 needs no re-check
    REQUIRE_OK(bts_session_verify(h.s, r));
    h.until([&] { return h.states(r).check == BTS_SNAPSHOT_CHECK_PASSED; });

    // A restored run: checked by itself once the pool is idle.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    CHECK(h.states(r).check == BTS_SNAPSHOT_CHECK_NONE);
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    h.until([&] { return h.states(r).check == BTS_SNAPSHOT_CHECK_PASSED; });
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);

    // An edit while a re-check waits or runs cancels it; the new version is checked after its own restore.
    REQUIRE_OK(bts_session_verify(h.s, r));
    CHECK(h.states(r).check == BTS_SNAPSHOT_CHECK_PENDING);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    CHECK(h.states(r).check == BTS_SNAPSHOT_CHECK_NONE);
    h.settle(r);
    h.until([&] { return h.states(r).check == BTS_SNAPSHOT_CHECK_PASSED; });
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    check_equal(h, r, kFar);
}

TEST_CASE("snapshots: a small budget keeps few snapshots, spread over the record, and restores still work") {
    Harness::Options o{kFar};
    o.budget_mb = 1;  // ten of the fake's 100 KB snapshots
    Harness h(o);
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    bts_snapshot_info ss = h.states(r);
    CHECK(ss.states >= 2);
    CHECK(ss.states <= 10);
    CHECK(ss.bytes <= 1u << 20);
    CHECK(ss.oldest_frame < 100);    // never the first
    CHECK(ss.newest_frame > 2900);   // the newest stays
    {   // spread: no gap of more than a third of the record
        int64_t held[64];
        int32_t n = 0;
        REQUIRE_OK(bts_session_snapshot_frames(h.s, r, held, 64, &n));
        for (int32_t i = 1; i < n; ++i) CHECK(held[i] - held[i - 1] < 1000);
    }
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1500, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1500);
    check_equal(h, r, kFar);
}

TEST_CASE("snapshots: off, nothing is sent; on by default; the settings switch them") {
    for (int32_t interval : {-1, 0}) {  // off by the option, and by the setting "off"
        CAPTURE(interval);
        if (interval == 0) REQUIRE_OK(bts_settings_set("snapshots", "off"));
        Harness::Options o{kFar};
        o.interval_ms = interval;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.settle(r);
        CHECK(h.logs("fake engine: snapshot message") == 0);
        CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
        CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
        bts_snapshot_info ss = h.states(r);
        CHECK(ss.enabled == 0);
        CHECK(ss.states == 0);
        CHECK(std::string(ss.last_refusal).empty());
        CHECK(bts_session_verify(h.s, r) == BTS_E_UNSUPPORTED);
    }
    // No setting, an empty one and "on": on, a state every 2 s of game time.
    for (const char* value : {static_cast<const char*>(nullptr), "", "on"}) {
        CAPTURE(value ? value : "(unset)");
        REQUIRE_OK(bts_settings_set("snapshots", value));
        Harness::Options o{kFar};
        o.interval_ms = 0;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(h.logs("fake engine: snapshot CONFIG interval 2000 ") == 1);
        CHECK(h.states(r).enabled == 1);
    }
    // The settings: seconds of game time (more milliseconds than 32 bits hold: the most they hold), or off.
    for (auto [value, config] : {std::pair{"0.5", "interval 500 "}, std::pair{"5000000", "interval 4294967295 "}}) {
        CAPTURE(value);
        REQUIRE_OK(bts_settings_set("snapshots", value));
        Harness::Options o{kFar};
        o.interval_ms = 0;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(h.logs(std::string("fake engine: snapshot CONFIG ") + config) == 1);
        CHECK(h.states(r).enabled == 1);
    }
    REQUIRE_OK(bts_settings_set("snapshots", "off"));
    REQUIRE_OK(bts_settings_set("snapshots", nullptr));
}

TEST_CASE("engines: what the session runs with, and its engine processes") {
    Harness h({kFar});
    bts_session_info si{sizeof si};
    REQUIRE_OK(bts_session_get_info(h.s, &si));
    CHECK(si.backend == BTS_BACKEND_X87SOFT);
    CHECK(si.pool_size >= 1);
    CHECK(si.snapshot_interval_ms > 0);
    CHECK(si.snapshot_budget_bytes == uint64_t(512) << 20);
    CHECK(std::string(si.engine_path).find("bts_fake_engine") != std::string::npos);
    CHECK(std::string(si.scratch_dir).size() > 0);

    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    bts_engine_state e[8]{};
    int32_t n = 0;
    REQUIRE_OK(bts_session_engines(h.s, e, 8, &n));
    REQUIRE(n >= 1);
    REQUIRE(n <= 8);
    // The record's engine waits with the level loaded; and holds its snapshots.
    const bts_engine_state* home = nullptr;
    for (int32_t i = 0; i < n; ++i)
        if (e[i].role == BTS_ENGINE_ROLE_HOME && e[i].record == r) home = &e[i];
    REQUIRE(home);
    const bts_snapshot_info held = h.states(r);
    CHECK(home->activity == BTS_ENGINE_WAITING);
    CHECK(home->pid != 0);
    CHECK(home->level == 1);
    CHECK(home->frame == -1);
    CHECK(home->states == held.states);
    CHECK(home->states > 0);
    CHECK(home->state_bytes == uint64_t(home->states) * (100u << 10));
    REQUIRE_OK(bts_session_get_info(h.s, &si));
    CHECK(si.snapshot_count == held.states);
    CHECK(si.snapshot_bytes == held.bytes);
    CHECK(std::string(home->build).size() > 0);
#if defined(_WIN32) || defined(__linux__)
    CHECK(home->memory_bytes > 0);
#endif
    // The count alone, and a buffer that holds fewer.
    int32_t m = 0;
    REQUIRE_OK(bts_session_engines(h.s, nullptr, 0, &m));
    CHECK(m == n);
    CHECK(bts_session_engines(h.s, nullptr, 1, &m) == BTS_E_ARG);
    CHECK(bts_session_engines(h.s, e, -1, &m) == BTS_E_ARG);
}

TEST_CASE("snapshots: an engine without the capability and the 2002 backend get no snapshot message") {
    SUBCASE("an x87-soft engine that keeps none") {
        const auto args = far_with({"--no-snapshots"});
        Harness h({args});
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(h.states(r).enabled == 0);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.settle(r);
        CHECK(h.logs("fake engine: snapshot message") == 0);
        CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
        CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
        check_equal(h, r, args);
    }
    SUBCASE("the 2002-physics backend") {
        const auto args = far_with({"--phys2002"});
        Harness::Options o{args};
        o.backend = BTS_BACKEND_PHYS2002;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.settle(r);
        CHECK(h.logs("fake engine: snapshot message") == 0);
        CHECK(h.count(BTS_NOTICE_RESTORED) == 0);
        CHECK(h.states(r).enabled == 0);
        CHECK(bts_session_verify(h.s, r) == BTS_E_UNSUPPORTED);
    }
}

namespace {

// bts_session_snapshot_frames into a buffer larger than any test's list.
std::vector<int64_t> frames_held(Harness& h, bts_record_id r) {
    std::vector<int64_t> v(4096, -7);
    int32_t n = -1;
    REQUIRE_OK(bts_session_snapshot_frames(h.s, r, v.data(), int32_t(v.size()), &n));
    REQUIRE(n >= 0);
    REQUIRE(n <= int32_t(v.size()));
    v.resize(size_t(n));
    return v;
}

bool ascending(const std::vector<int64_t>& v) {
    return std::adjacent_find(v.begin(), v.end(), [](int64_t a, int64_t b) { return a >= b; }) == v.end();
}

// The newest frame of v at or before k (-1: none).
int64_t at_or_before(const std::vector<int64_t>& v, int64_t k) {
    auto it = std::upper_bound(v.begin(), v.end(), k);
    return it == v.begin() ? -1 : *std::prev(it);
}

}  // namespace

TEST_CASE("snapshots: the frames of the states held are the ones a restore chooses from") {
    const auto args = far_with({"--frame-sleep-us", "200"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    CHECK(frames_held(h, r).empty());  // not simulated yet
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    const std::vector<int64_t> before = frames_held(h, r);
    const bts_snapshot_info ss = h.states(r);
    REQUIRE(ss.states > 30);
    CHECK(int32_t(before.size()) == ss.states);
    CHECK(before.front() == ss.oldest_frame);
    CHECK(before.back() == ss.newest_frame);
    CHECK(ascending(before));
    for (size_t i = 1; i < before.size(); ++i) {  // one per 500 ms of game time: about 66 frames apart
        CHECK(before[i] - before[i - 1] >= 60);
        CHECK(before[i] - before[i - 1] <= 70);
    }

    // An edit behind the playhead: from the edit until the continued run takes new states, no frame past it is listed.
    const int64_t k = 1000;
    const int64_t want = at_or_before(before, k);
    REQUIRE(want > 0);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, k, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (h.count(BTS_NOTICE_RESTORED) == 0) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        for (int64_t f : frames_held(h, r)) CHECK(f <= k);
        bts_session_wait(h.s, 5);
        h.poll();
    }
    // The restore went to the newest listed state at or before the edit.
    CHECK(h.last(BTS_NOTICE_RESTORED)->first == want);
    // The continued run takes its states again from there: the list fills from left to right while it plays.
    int64_t newest = -1;
    bool partly = false;
    while (h.info(r).state != BTS_TRACE_COMPLETE || bts_session_busy(h.s)) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        std::vector<int64_t> now = frames_held(h, r);
        CHECK(ascending(now));
        if (!now.empty()) {
            CHECK(now.back() >= newest);
            newest = now.back();
            partly = partly || (now.back() > k && now.back() < before.back());
        }
        bts_session_wait(h.s, 5);
        h.poll();
    }
    CHECK(partly);
    // The edit changed no delta, so the continued run took its states at the same frames as the first run.
    CHECK(frames_held(h, r) == before);
}

TEST_CASE("snapshots: no frames are listed when no state can be used") {
    SUBCASE("snapshots off") {
        Harness::Options o{kFar};
        o.interval_ms = -1;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(frames_held(h, r).empty());
    }
    SUBCASE("an engine that keeps none") {
        Harness h({far_with({"--no-snapshots"})});
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(frames_held(h, r).empty());
    }
    SUBCASE("the 2002-physics backend") {
        Harness::Options o{far_with({"--phys2002"})};
        o.backend = BTS_BACKEND_PHYS2002;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(frames_held(h, r).empty());
    }
    SUBCASE("snapshots off for the record after a fault") {
        Harness h({far_with({"--lose-restore", "1"})});
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(!frames_held(h, r).empty());
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.settle(r);
        REQUIRE(h.states(r).enabled == 0);
        CHECK(frames_held(h, r).empty());
    }
    SUBCASE("a record the session does not follow") {
        Harness h({kFar});
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        CHECK(frames_held(h, r).empty());
        CHECK(frames_held(h, r + 1000).empty());
    }
}

TEST_CASE("snapshots: the frames list reports its full count to a buffer too small for it") {
    Harness h({kFar});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    const std::vector<int64_t> all = frames_held(h, r);
    REQUIRE(all.size() > 3);
    int32_t n = -1;
    REQUIRE_OK(bts_session_snapshot_frames(h.s, r, nullptr, 0, &n));  // the size only
    CHECK(n == int32_t(all.size()));
    int64_t buf[4] = {-7, -7, -7, -7};
    n = -1;
    REQUIRE_OK(bts_session_snapshot_frames(h.s, r, buf, 2, &n));
    CHECK(n == int32_t(all.size()));
    CHECK(buf[0] == all[0]);
    CHECK(buf[1] == all[1]);
    CHECK(buf[2] == -7);  // nothing written past the capacity
    CHECK(buf[3] == -7);
    CHECK(bts_session_snapshot_frames(h.s, r, buf, -1, &n) == BTS_E_ARG);
    CHECK(bts_session_snapshot_frames(h.s, r, nullptr, 2, &n) == BTS_E_ARG);
    CHECK(bts_session_snapshot_frames(h.s, r, buf, 2, nullptr) == BTS_E_ARG);
    CHECK(bts_session_snapshot_frames(nullptr, r, buf, 2, &n) == BTS_E_ARG);
}

TEST_CASE("collision pieces: kept by id") {
    Harness::Options o{kFar};
    o.args.push_back("--piece");
    Harness h(o);
    bts_record_id r = h.record(400, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    bts_trace_record rec{};
    REQUIRE_OK(bts_trace_frame(h.trace(r), 10, &rec));
    const uint64_t id = rec.pieces[0].id;
    REQUIRE(id != 0);
    CHECK(rec.pieces[0].feature == BTS_PIECE_TRIANGLE);
    bts_piece_view v{};
    REQUIRE_OK(bts_piece_get(h.s, id, &v));
    CHECK(v.point_count == 3);
    CHECK(v.triangle_count == 1);
    CHECK(v.points[3] == 3.0f);
    CHECK(bts_piece_get(h.s, id + 1, &v) == BTS_E_NOT_FOUND);
    CHECK(bts_piece_get(h.s, 0, &v) == BTS_E_NOT_FOUND);
}
