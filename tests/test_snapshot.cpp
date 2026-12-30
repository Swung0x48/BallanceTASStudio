// Snapshots in the scheduler (docs/snapshots.md 7, 10) against the fake engine's restore model: an edit behind the
// playhead continues from the newest state at or before it, every way a restore can fail ends in a replay from frame 0,
// the four checks catch an engine that is wrong after a restore, and with snapshots off nothing changes.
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
    std::string store;             // its snapshot folder

    struct Options {
        std::vector<std::string> args;
        int32_t interval_ms = 500;  // -1: off
        int32_t budget_mb = 0;
        int stall_ms = 0;
        int32_t backend = BTS_BACKEND_X87SOFT;
        bts_project* shared = nullptr;
        std::string store;          // the snapshot folder; "": one of this harness alone, empty at its start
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
        so.snapshot_budget_mb = o.budget_mb;
        static int stores = 0;
        store = o.store.empty() ? u8(test_dir() / ("snapshots-" + std::to_string(++stores))) : o.store;
        if (o.store.empty()) fs::remove_all(fs::u8path(store));
        so.snapshot_dir = store.c_str();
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

TEST_CASE("snapshots: before opening a session, measure and clear only store files in the configured folder") {
    const fs::path dir = test_dir() / "custom-store", world = dir / "0123456789abcdef";
    const std::string pack = "0123456789abcdef-fedcba9876543210.pack";
    const std::string base = "0123456789abcdef-12-fedcba9876543210";
    const std::string surface = "surface-1234567890abcdef-128.bin";
    const std::vector<fs::path> files = {
        dir / pack, dir / (pack + ".part"), world / (base + ".snap"), world / (base + ".trc"),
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

    REQUIRE_OK(bts_settings_set("snapshot_dir", u8(dir).c_str()));
    uint64_t count = 0, bytes = 0;
    CHECK_OK(bts_snapshot_store_size(&count, &bytes));
    CHECK(count == files.size());
    CHECK(bytes == (files.size() - 1) * 3);
    for (const auto& p : files) CHECK(fs::exists(p));
    CHECK_OK(bts_snapshot_store_clear());
    CHECK_FALSE(fs::exists(dir / "1111111111111111"));
    CHECK_OK(bts_snapshot_store_size(&count, &bytes));
    CHECK(count == 0);
    CHECK(bytes == 0);
    CHECK_OK(bts_snapshot_store_clear());
    for (const auto& p : files) CHECK_FALSE(fs::exists(p));
    for (const auto& p : keep) CHECK(fs::is_regular_file(p));
    if (!ec) CHECK(fs::is_symlink(link));
    REQUIRE_OK(bts_settings_set("snapshot_dir", nullptr));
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
    CHECK(ss.bytes > uint64_t(ss.states) * (100u << 10));  // each state's file, and the trace records beside it
    CHECK(ss.bytes < uint64_t(ss.states) * (200u << 10));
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
    CHECK(h.last_log("RESTORE frame ").find("RESTORE frame " + std::to_string(s) + " file ") != std::string::npos);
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

// What a store folder holds: its packs (files) and its worlds' folders of loose files.
struct Folder {
    int packs = 0, worlds = 0, other = 0;
    uintmax_t pack_bytes = 0;
    fs::file_time_type pack_time{};
    fs::path pack;
};
Folder folder(const std::string& store) {
    Folder f;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(store), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) ++f.worlds;
        else if (it->path().extension() == ".pack")
            ++f.packs, f.pack = it->path(), f.pack_bytes = fs::file_size(it->path(), ec), f.pack_time = fs::last_write_time(it->path(), ec);
        else ++f.other;
    }
    return f;
}

TEST_CASE("snapshots: a later session with the same folder gets the trace from it and plays only what follows") {
    const std::string store = u8(test_dir() / "snapshots-kept");
    fs::remove_all(fs::u8path(store));
    int32_t states = 0;
    {
        Harness::Options o{kFar};
        o.store = store;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
        states = h.states(r).states;
        REQUIRE(states > 30);
        // while the record is open its snapshots are loose files in its world's folder
        const Folder open = folder(store);
        CHECK(open.packs == 0);
        CHECK(open.worlds == 1);
    }
    // closed: the record's snapshots are one file, and nothing else is left
    const Folder closed = folder(store);
    CHECK(closed.packs == 1);
    CHECK(closed.worlds == 0);
    CHECK(closed.other == 0);
    {   // another session, another engine process, the same record: nothing before its last snapshot is played
        Harness::Options o{kFar};
        o.store = store;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
        const int64_t s = h.last(BTS_NOTICE_RESTORED)->first;
        CHECK(s > 2900);
        CHECK(h.count(BTS_NOTICE_RUN_STARTED) == 1);
        CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == s);
        CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
        CHECK(h.states(r).states == states);
        CHECK(folder(store).worlds == 1);   // unpacked
        check_equal(h, r, kFar);  // the trace read from the folder and the frames played equal a run from frame 0
    }
    {   // nothing changed while it was open: the pack is the file it was
        const Folder again = folder(store);
        CHECK(again.packs == 1);
        CHECK(again.worlds == 0);
        CHECK(again.pack == closed.pack);
        CHECK(again.pack_bytes == closed.pack_bytes);
    }
    {   // a record that differs from frame 1500 on shares what comes before
        Harness::Options o{kFar};
        o.store = store;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1500, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1500);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first > 1500 - 70);
        CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
        check_equal(h, r, kFar);
    }
    {   // That record has the same name, so its pack took the first one's place: the first record finds the part they
        // share and plays the rest again. Then an edit continues from a snapshot of an earlier session.
        CHECK(folder(store).packs == 1);
        Harness::Options o{kFar};
        o.store = store;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        REQUIRE(h.count(BTS_NOTICE_RESTORED) == 1);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1500);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first > 1500 - 70);
        check_equal(h, r, kFar);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        h.settle(r);
        REQUIRE(h.count(BTS_NOTICE_RESTORED) == 2);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1000);
        CHECK(h.last(BTS_NOTICE_RESTORED)->first > 1000 - 70);
        CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
        check_equal(h, r, kFar);
    }
}

TEST_CASE("snapshots: the loose files stay while another session uses the world, and a pack cut short still serves") {
    const std::string store = u8(test_dir() / "snapshots-two");
    fs::remove_all(fs::u8path(store));
    {
        Harness::Options o{kFar};
        o.store = store;
        auto first = std::make_unique<Harness>(o);
        bts_record_id r1 = first->record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(first->s, r1, BTS_PRIORITY_EDITING, 0));
        first->settle(r1);
        Harness second(o);   // the same folder and world, at the same time
        bts_record_id r2 = second.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(second.s, r2, BTS_PRIORITY_EDITING, 0));
        second.settle(r2);
        REQUIRE(second.count(BTS_NOTICE_RESTORED) == 1);
        // A program that ended without closing leaves the folder as it is now, loose files and no pack: a later
        // session takes them as they are and packs them when it closes.
        const std::string left = u8(test_dir() / "snapshots-left");
        fs::remove_all(fs::u8path(left));
        fs::copy(fs::u8path(store), fs::u8path(left), fs::copy_options::recursive);
        {
            Harness::Options lo{kFar};
            lo.store = left;
            Harness later(lo);
            bts_record_id r = later.record(3000, 132, BTS_KEY_UP);
            REQUIRE_OK(bts_session_simulate(later.s, r, BTS_PRIORITY_EDITING, 0));
            later.settle(r);
            REQUIRE(later.count(BTS_NOTICE_RESTORED) == 1);
            CHECK(later.last(BTS_NOTICE_RESTORED)->first > 2900);
            check_equal(later, r, kFar);
        }
        CHECK(folder(left).packs == 1);
        CHECK(folder(left).worlds == 0);
        first.reset();   // packs its record; the second session still restores the loose files
        CHECK(folder(store).packs == 1);
        CHECK(folder(store).worlds == 1);
        REQUIRE_OK(bts_edit_set_keys(second.p, r2, 2000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        second.settle(r2);
        REQUIRE(second.count(BTS_NOTICE_RESTORED) == 2);
        CHECK(second.last(BTS_NOTICE_RESTORED)->first > 2000 - 70);
        check_equal(second, r2, kFar);
    }
    Folder f = folder(store);
    REQUIRE(f.packs == 1);
    CHECK(f.worlds == 0);
    // The pack loses its second half. What unpacks whole is used, the rest is played again, and nothing is reported.
    fs::resize_file(f.pack, f.pack_bytes / 2);
    {
        Harness::Options o{kFar};
        o.store = store;
        Harness h(o);
        bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
        CHECK(h.count(BTS_NOTICE_RESTORED) <= 1);
        check_equal(h, r, kFar);
    }
    CHECK(folder(store).packs == 1);
    CHECK(folder(store).worlds == 0);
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
    const int restores = h.logs("RESTORE frame_max");
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 30, 10, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.logs("RESTORE frame_max") == restores);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == 0);
    check_equal(h, r, {});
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
    const int asked = h.logs("RESTORE frame_max"), configured = h.logs("snapshot CONFIG");
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.settle(r);
    CHECK(h.logs("RESTORE frame_max") == asked);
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

TEST_CASE("snapshots: a home engine that died while idle is replaced, and the new engine restores the same files") {
    const auto args = far_with({"--die-idle-ms", "200"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    h.idle_for(700);  // the home engine exits after 200 ms without a message
    const size_t before = h.seen.size();
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 1000, 50, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    // The snapshots are the store's, not the engine's: a fresh engine loads the level and restores one.
    CHECK(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.count(BTS_NOTICE_ENGINE_ERROR) == 0);
    for (size_t i = before; i < h.seen.size(); ++i) CHECK(h.seen[i].kind != BTS_NOTICE_DETERMINISM);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == h.last(BTS_NOTICE_RESTORED)->first);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1000);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first > 1000 - 70);
    CHECK(h.logs("fake engine: snapshot CONFIG") == 2);  // the second engine was configured too
    CHECK(h.states(r).enabled == 1);
    check_equal(h, r, args);
}

TEST_CASE("snapshots: a record that grew past its engine's input continues on a larger engine") {
    Harness h({kFar});
    bts_record_id r = h.record(3000, 264, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    // The engine's input holds 65 536 frames (at least the record plus 16 384); the record grows past it.
    REQUIRE_OK(bts_edit_insert_frames(h.p, r, 1000, 70000, nullptr));
    h.settle(r, 120000);
    // Its home engine cannot hold the input, so a larger one loads the level and restores a state before the edit.
    CHECK(h.count(BTS_NOTICE_RESTORED) == 1);
    CHECK(h.count(BTS_NOTICE_RESTORE_REFUSED) == 0);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 1000);
    CHECK(h.last(BTS_NOTICE_RUN_STARTED)->first == h.last(BTS_NOTICE_RESTORED)->first);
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
    // Long enough that the cancel comes before the end also where the store's folder is slow (a network drive).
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

TEST_CASE("snapshots: after an edit ahead of the playhead the states taken on the old frames fit no more") {
    const auto args = far_with({"--frame-sleep-us", "200"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    // Back to a state near 400; while the continued run plays, an edit ahead of its playhead reaches it directly.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 400, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.until([&] { return h.count(BTS_NOTICE_RESTORED) == 1 && ready(h, r) > 450; });
    REQUIRE(ready(h, r) < 1800);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.poll();
    CHECK(h.count(BTS_NOTICE_EDIT_AHEAD) == 1);
    // At once, while the run has not reached the edit: the states the first run took after frame 2000 were taken on
    // other frames, so none of them fits the record now.
    {
        int64_t held[256];
        int32_t n = 0;
        REQUIRE_OK(bts_session_snapshot_frames(h.s, r, held, 256, &n));
        REQUIRE(n > 0);
        if (ready(h, r) < 2000) CHECK(held[std::min(n, 256) - 1] <= 2000);
    }
    h.settle(r);
    CHECK(h.count(BTS_NOTICE_RESTORED) == 1);
    check_equal(h, r, args);
    // An edit at 2500: the run that went on took states on the edited frames, and the newest at or before 2500 serves.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2500, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 2);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first <= 2500);
    CHECK(h.last(BTS_NOTICE_RESTORED)->first > 2000);
    CHECK(h.count(BTS_NOTICE_DETERMINISM) == 0);
    check_equal(h, r, args);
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

TEST_CASE("snapshots: a small folder keeps few states, spread over the record, and restores still work") {
    Harness::Options o{kFar};
    o.budget_mb = 1;  // about 7 of the fake's 100 KB states with their trace records
    Harness h(o);
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    bts_snapshot_info ss = h.states(r);
    CHECK(ss.states >= 2);
    CHECK(ss.states <= 9);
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
    CHECK(std::string(si.snapshot_dir) == h.store);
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
    // The record's engine waits with the level loaded; the snapshots it wrote are the store's.
    const bts_engine_state* home = nullptr;
    for (int32_t i = 0; i < n; ++i)
        if (e[i].role == BTS_ENGINE_ROLE_HOME && e[i].record == r) home = &e[i];
    REQUIRE(home);
    const bts_snapshot_info held = h.states(r);
    CHECK(home->activity == BTS_ENGINE_WAITING);
    CHECK(home->pid != 0);
    CHECK(home->level == 1);
    CHECK(home->frame == -1);
    CHECK(home->states == held.states);  // what this engine wrote: every state of the record here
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

TEST_CASE("snapshots: the frames listed after an edit ahead of a restored run are the ones the next restore takes from") {
    const auto args = far_with({"--frame-sleep-us", "200"});
    Harness h({args});
    bts_record_id r = h.record(3000, 132, BTS_KEY_UP);
    REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
    h.settle(r);
    // Back to a state near 400, then an edit at 2000 ahead of the continued run's playhead.
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 400, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.until([&] { return h.count(BTS_NOTICE_RESTORED) == 1 && ready(h, r) > 450; });
    REQUIRE(ready(h, r) < 1800);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2000, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    h.poll();
    REQUIRE(h.count(BTS_NOTICE_EDIT_AHEAD) == 1);
    h.settle(r);
    // The run played on to 3000 on the edited frames, so the states past 2000 are of the record as it is now: every
    // one listed can be restored, and the list is all the record has.
    CHECK(h.states(r).newest_frame > 2000);
    const std::vector<int64_t> held = frames_held(h, r);
    REQUIRE(!held.empty());
    CHECK(int32_t(held.size()) == h.states(r).states);
    REQUIRE_OK(bts_edit_set_keys(h.p, r, 2500, 20, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    h.settle(r);
    REQUIRE(h.count(BTS_NOTICE_RESTORED) == 2);
    int64_t want = -1;
    for (int64_t f : held)
        if (f <= 2500) want = f;
    CHECK(h.last(BTS_NOTICE_RESTORED)->first == want);
    CHECK(want > 2000);
    check_equal(h, r, args);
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

TEST_CASE("collision pieces: kept by id, in the store folder for the next session, a torn tail ignored") {
    const std::string store = u8(test_dir() / "snapshots-pieces");
    fs::remove_all(fs::u8path(store));
    uint64_t id = 0;
    {
        Harness::Options o{kFar};
        o.args.push_back("--piece");
        o.store = store;
        Harness h(o);
        bts_record_id r = h.record(400, 132, BTS_KEY_UP);
        REQUIRE_OK(bts_session_simulate(h.s, r, BTS_PRIORITY_EDITING, 0));
        h.settle(r);
        bts_trace_record rec{};
        REQUIRE_OK(bts_trace_frame(h.trace(r), 10, &rec));
        id = rec.pieces[0].id;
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
    // a torn entry after the whole one (another process cut off while appending)
    {
        std::ofstream f(fs::u8path(store) / "pieces.bin", std::ios::binary | std::ios::app);
        const uint32_t head[2] = {0x43505442u, 100};
        f.write(reinterpret_cast<const char*>(head), sizeof head);
        f.write("torn", 4);
    }
    // the next session knows the piece before any run
    Harness::Options o{kFar};
    o.store = store;
    Harness h(o);
    bts_piece_view v{};
    REQUIRE_OK(bts_piece_get(h.s, id, &v));
    CHECK(v.point_count == 3);
}
