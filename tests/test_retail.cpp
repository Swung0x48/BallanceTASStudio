// Retail playback against the fake player (bts_fake_player, copied to Bin/Player.exe of a synthetic game copy): the
// launch as the game sees it, HELLO refusals, the LOAD retail gets, RESULT and DONE, a crash, a stall, a game ended
// before its main menu, a copy in use, the install plan, install and uninstall, and the copy check (docs/retail.md,
// docs/retail-design.md 9, S2). Windows only, as the game. The last case plays a record in the real game and runs only
// when asked for (see there).
#include "common.hpp"

#include <btstudio/btstudio_internal.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <thread>
#include <tuple>

#ifdef _WIN32
#include <windows.h>

namespace {

using Knobs = std::map<std::string, std::string>;

void touch(const fs::path& p, const std::string& content = "x") {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << content;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

const char* kIni = "[Graphics]\nWidth=640\nHeight=480\nFullScreen=0\n[Game]\nLanguage=1\nSkipOpening=1\n";
const char* kCfg = "# Configuration File\nGraphics {\n\tB UnlockFrameRate 1\n}\nTweak {\n\tB FixLifeBallFreeze 1\n\tB Overclock 0\n}\n";

void write_knobs(const fs::path& copy, const Knobs& knobs) {
    std::ofstream out(copy / "Bin" / "fake_player.txt");
    for (const auto& [k, v] : knobs) out << k << ' ' << v << '\n';
}

// A game copy with the fake player as Player.exe (and as BMLPlus.dll, for its version), the game files the x87-soft
// check wants, made-up 2002 DLLs and no mod installed.
fs::path make_copy(const std::string& name, const Knobs& knobs = {}) {
    fs::path root = test_dir() / ("retail_" + name);
    fs::remove_all(root);
    fs::create_directories(root / "Bin");
    fs::create_directories(root / "BuildingBlocks");
    fs::create_directories(root / "ModLoader" / "Mods");
    fs::copy_file(BTS_FAKE_PLAYER, root / "Bin" / "Player.exe");
    fs::copy_file(BTS_FAKE_PLAYER, root / "BuildingBlocks" / "BMLPlus.dll");
    touch(root / "Bin" / "Player.ini", kIni);
    touch(root / "Bin" / "VxMath.dll");
    touch(root / "BuildingBlocks" / "physics_RT.dll");
    touch(root / "ModLoader" / "Configs" / "BML.cfg", kCfg);
    for (const char* f : {"base.cmo", "Database.tdb", "3D Entities/Gameplay.nmo", "3D Entities/Menu.nmo",
                          "3D Entities/Sound.nmo", "3D Entities/Language.nmo", "3D Entities/Balls.nmo",
                          "3D Entities/Levelinit.nmo", "3D Entities/Camera.nmo", "3D Entities/AnimTrafo.nmo",
                          "3D Entities/MenuLevel.nmo", "3D Entities/Musicfiles.nmo", "3D Entities/PH/P_Box.nmo"})
        touch(root / fs::path(std::u8string(reinterpret_cast<const char8_t*>(f))));
    write_knobs(root, knobs);
    return root;
}

// A mod file: any bytes that carry a build id, as the real mod carries its own for HELLO.
fs::path mod_file(const std::string& id = "btsio-0314-0123abcd") {
    fs::path p = test_dir() / ("retail_mod_" + id) / "BTStudioIO.bmodp";
    touch(p, "MZ test mod " + id + " end");
    return p;
}

void install(const fs::path& copy, const fs::path& mod) {
    REQUIRE_OK(bts_retail_install(u8(copy).c_str(), u8(mod).c_str()));
}

// fake_player_seen.txt: "key value" lines (the last of a key wins).
std::map<std::string, std::string> seen(const fs::path& copy) {
    std::map<std::string, std::string> out;
    std::ifstream in(copy / "Bin" / "fake_player_seen.txt");
    for (std::string line; std::getline(in, line);) {
        size_t sp = line.find(' ');
        if (sp != std::string::npos) out[line.substr(0, sp)] = line.substr(sp + 1);
    }
    return out;
}

int64_t running_pid(const fs::path& copy) {
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info info{sizeof info};
    REQUIRE_OK(bts_retail_copy_check(u8(copy).c_str(), nullptr, &items, &count, &info));
    return info.running_pid;
}

const bts_game_item* find_item(const fs::path& copy, const std::string& id, bts_retail_copy_info* info = nullptr,
                               const char* mod = nullptr) {
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info local{sizeof local};
    REQUIRE_OK(bts_retail_copy_check(u8(copy).c_str(), mod, &items, &count, info ? info : &local));
    for (int32_t i = 0; i < count; ++i)
        if (id == items[i].id) return &items[i];
    return nullptr;
}

// A project with one record that reaches the fake's finish (up held), a retail handle on the copy.
struct Retail {
    bts_project* p = nullptr;
    bts_record_id r = 0;
    bts_retail* h = nullptr;
    bts_retail_status st{};
    std::string copy_text, mod_text, scratch = u8(test_dir() / "retail_scratch");

    Retail(const fs::path& copy, const fs::path& mod, int64_t frames = 3000,
           const std::function<void(bts_retail_options&)>& tweak = {}) {
        REQUIRE_OK(bts_project_new(&p));
        REQUIRE_OK(bts_record_create(p, "r", 1, frames, 264, &r));
        REQUIRE_OK(bts_edit_set_keys(p, r, 0, frames, BTS_KEY_UP, BTS_KEY_UP));
        copy_text = u8(copy), mod_text = u8(mod);
        bts_retail_options o{sizeof o};
        o.copy = copy_text.c_str();
        o.mod_path = mod_text.c_str();
        o.scratch_dir = scratch.c_str();
        if (tweak) tweak(o);
        REQUIRE_OK(bts_retail_open(&o, &h));
    }
    ~Retail() {
        bts_retail_close(h);
        bts_project_close(p);
    }
    bts_status play(bts_record_id record = 0) { return bts_retail_set_target(h, p, record ? record : r, 0, BTS_RETAIL_TO_END); }
    void finish() {
        REQUIRE_OK(bts_retail_wait(h, 30000));
        poll();
    }
    void poll() {
        st.struct_size = sizeof st;
        REQUIRE_OK(bts_retail_poll(h, nullptr, &st));
    }
    std::string message() const { return st.message ? st.message : ""; }
};

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// A paced handle with pictures (64 x 48) on a copy whose fake player never finishes the level unless asked to.
struct Paced : Retail {
    explicit Paced(const fs::path& copy, const fs::path& mod, int hang_ms = 0)
        : Retail(copy, mod, 3000, [hang_ms](bts_retail_options& o) {
              o.width = 64, o.height = 48;
              o.hang_timeout_ms = hang_ms;
          }) {}
    // Seek (flags 0) or follow, then wait until the target's picture is there.
    void seek(int64_t frame, uint32_t flags = 0) {
        REQUIRE_OK(bts_retail_set_target(h, p, r, frame, flags));
        REQUIRE_OK(bts_retail_wait(h, 30000));
        poll();
    }
    bts_trace_record record(int64_t frame) {
        const bts_trace* tr = nullptr;
        REQUIRE_OK(bts_retail_trace(h, &tr));
        bts_trace_record rec{};
        REQUIRE_OK(bts_trace_frame(tr, frame, &rec));
        return rec;
    }
    // The fake player's synthetic picture of frame f: every pixel (f & 255, f >> 8 & 255, 0, 255).
    bool picture_of(int64_t f) const {
        if (!st.rgba || st.frame != f || st.width != 64 || st.height != 48 || st.stride != 64 * 4) return false;
        for (int i = 0; i < 64 * 48; ++i)
            if (st.rgba[4 * i] != uint8_t(f) || st.rgba[4 * i + 1] != uint8_t(f >> 8) || st.rgba[4 * i + 2] != 0 ||
                st.rgba[4 * i + 3] != 255)
                return false;
        return true;
    }
};

}  // namespace

TEST_CASE("retail: the game starts hidden in Bin with the environment, plays the record and reports") {
    // An inheritable handle in this process: the game must not get it.
    // Named, so the game can tell that very event from another object that has the same handle value there.
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    const std::string ev_name = "bts-test-inherit-" + std::to_string(GetCurrentProcessId());
    HANDLE ev = CreateEventW(&sa, TRUE, TRUE, std::wstring(ev_name.begin(), ev_name.end()).c_str());
    fs::path copy = make_copy("launch", {{"tail_frames", "3"}, {"hs", "1234"},
                                         {"inherit", std::to_string(reinterpret_cast<uintptr_t>(ev))},
                                         {"inherit_name", ev_name}});
    fs::path mod = mod_file();
    install(copy, mod);
    // A stale view block name in this process's environment is not passed on (a batch run has none).
    SetEnvironmentVariableW(L"BTS_RETAIL_VIEW_SHM", L"stale");
    {
        Retail t(copy, mod);
        REQUIRE_OK(t.play());
        t.finish();
        SetEnvironmentVariableW(L"BTS_RETAIL_VIEW_SHM", nullptr);
        CHECK_MESSAGE(t.st.state == BTS_RETAIL_ENDED, t.message());
        CHECK(t.st.launches == 1);
        CHECK(t.st.last_launch_ms >= 0);
        CHECK(std::string(t.st.engine_build).find("BTStudioIO") == 0);

        auto s = seen(copy);
        CHECK(s["cwd_ok"] == "1");
        CHECK(s["hidden"] == "1");
        CHECK(s["in_job"] == "1");
        CHECK(s["kill_on_close"] == "1");
        CHECK(s["job_processes"] == "1");  // the game's own job, not one the test runner sits in
        CHECK(s["inherited"] == "0");
        CHECK(s["inherit_selfcheck"] == "1");  // the probe could have said 1
        // The bare value may name another signaled object of the game: reported, not a failure (the spawn inherits nothing).
        if (s["inherited_raw"] != s["inherited"]) MESSAGE("inherit probe: the handle value names another object in the game");
        CHECK(s["env_BTS_RETAIL_PIPE"].rfind("bts-", 0) == 0);
        CHECK(s["env_BTS_RETAIL_SHM"].rfind("Local\\bts-", 0) == 0);
        CHECK(s["env_BTS_RETAIL_VIEW_SHM"] == "(unset)");
        CHECK(s["env_BTS_RETAIL_OPTIONS"] == "(unset)");
        CHECK(s["env_BTS_RETAIL_PARENT_PID"] == std::to_string(GetCurrentProcessId()));
        // Table 4.3: level, LEGACY_EDIT | ORIG_RANDOM | EXTRA_X87 | DEFAULT_MAT, every int negative, seed 0, screen
        // modes negative, the SR tail 0 (the default), no ball order.
        const uint32_t flags = BTS_LOAD_LEGACY_EDIT | BTS_LOAD_ORIG_RANDOM | BTS_LOAD_EXTRA_X87 | BTS_LOAD_DEFAULT_MAT;
        CHECK(s["load"] == "1 " + std::to_string(flags) + " -1 -1 -1 -1 0 -1 0 []");

        bts_retail_run_result res{sizeof res};
        REQUIRE_OK(bts_retail_get_result(t.h, &res));
        CHECK(res.end_reason == BTS_END_FINISH);
        CHECK(res.finish_frame > 0);
        CHECK(res.frames == res.finish_frame);
        CHECK(res.sr_tail_frames == 3);
        CHECK(res.sr_ms > 0);
        CHECK(res.sr_at_finish == res.sr_ms);
        CHECK(res.movement_check_0 == 4);
        CHECK(res.rand_seed_0 == 3560118427u);
        CHECK(res.hs == 1234);  // the level was finished
        CHECK(res.ms_run == 4);
        CHECK(res.trace_hash != 0);
        CHECK(std::string(res.error).empty());

        const bts_trace* tr = nullptr;
        REQUIRE_OK(bts_retail_trace(t.h, &tr));
        bts_trace_info ti{};
        REQUIRE_OK(bts_trace_info_get(tr, &ti));
        CHECK(ti.state == BTS_TRACE_COMPLETE);
        CHECK(ti.frames == res.frames);
        CHECK(ti.valid_frames == res.frames);
        CHECK(ti.finish_frame == res.finish_frame);
        CHECK(ti.sr_ms == res.sr_ms);
        CHECK(ti.trace_hash == res.trace_hash);
        CHECK(bts_trace_event_count(tr) >= 3);  // LEVEL_START, SR_START, LEVEL_FINISH (and sectors)
        bts_trace_record last{};
        REQUIRE_OK(bts_trace_frame(tr, ti.frames - 1, &last));
        CHECK(last.frame == ti.frames - 1);

        // Another record (legacy edit off) is a new game, started once the first has exited.
        bts_record_id r2 = 0;
        REQUIRE_OK(bts_record_create(t.p, "r2", 1, 3000, 264, &r2));
        REQUIRE_OK(bts_edit_set_keys(t.p, r2, 0, 3000, BTS_KEY_UP, BTS_KEY_UP));
        REQUIRE_OK(bts_record_quirk_set(t.p, r2, "legacy_edit", 0));
        write_knobs(copy, {{"hs", "1234"}, {"finish_z", "1e9"}});  // this game does not finish the level
        REQUIRE_OK(t.play(r2));
        t.finish();
        CHECK_MESSAGE(t.st.state == BTS_RETAIL_ENDED, t.message());
        CHECK(t.st.launches == 2);
        bts_retail_run_result res2{sizeof res2};
        REQUIRE_OK(bts_retail_get_result(t.h, &res2));
        CHECK(res2.end_reason == BTS_END_INPUT);
        CHECK(res2.hs == -1);  // the mod's sum adds a level bonus the game awards only at a level's end
        CHECK(seen(copy)["load"] == "1 " + std::to_string(flags & ~uint32_t{BTS_LOAD_LEGACY_EDIT}) + " -1 -1 -1 -1 0 -1 0 []");
        // The same record again changes nothing.
        REQUIRE_OK(t.play(r2));
        t.poll();
        CHECK(t.st.launches == 2);
        CHECK(t.st.state == BTS_RETAIL_ENDED);
    }
    CloseHandle(ev);
    CHECK(running_pid(copy) == 0);
}

TEST_CASE("retail: a copy of the game's trace keeps its run end after the handle closes and verifies as the trace") {
    fs::path copy = make_copy("trace_copy", {{"tail_frames", "3"}});
    fs::path mod = mod_file();
    install(copy, mod);
    bts_trace* kept = nullptr;
    bts_trace* built = nullptr;
    bts_trace_info want{};
    int64_t events = 0;
    {
        Retail t(copy, mod);
        REQUIRE_OK(t.play());
        t.finish();
        REQUIRE(t.st.state == BTS_RETAIL_ENDED);
        const bts_trace* tr = nullptr;
        REQUIRE_OK(bts_retail_trace(t.h, &tr));
        REQUIRE_OK(bts_trace_info_get(tr, &want));
        events = bts_trace_event_count(tr);
        // The source's caches warm (the merged event list, a derived channel) before the copy.
        bts_event_info first{};
        REQUIRE_OK(bts_trace_event(tr, 0, &first));
        std::vector<double> warm(size_t(want.valid_frames));
        REQUIRE_OK(bts_trace_channel(tr, "speed", 0, want.valid_frames, warm.data()));
        REQUIRE_OK(bts_trace_copy(tr, &kept));
        // The records and events alone (all bts_trace_create can take) lose the run end: the verify then reads the SR
        // and the hash as different from the game's own trace.
        std::vector<bts_trace_record> recs(size_t(want.frames));
        for (int64_t i = 0; i < want.frames; ++i) REQUIRE_OK(bts_trace_frame(tr, i, &recs[size_t(i)]));
        REQUIRE_OK(bts_trace_create(want.level, recs.data(), want.frames, nullptr, &built));
        for (int64_t i = 0; i < events; ++i) {
            bts_event_info e{};
            REQUIRE_OK(bts_trace_event(tr, i, &e));
            REQUIRE_OK(bts_trace_add_event(built, e.kind, e.frame, e.a, e.b, e.text));
        }
        bts_retail_verify v{sizeof v};
        REQUIRE_OK(bts_retail_verify_traces(tr, built, &v));
        CHECK(v.first_ball_difference == -1);
        CHECK(v.finish_equal == 1);  // from the LEVEL_FINISH event
        CHECK(v.sr_equal == 0);
        CHECK(v.hash_equal == 0);
        REQUIRE_OK(bts_retail_verify_traces(tr, kept, &v));
        CHECK(v.first_ball_difference == -1);
        CHECK(v.sr_equal == 1);
        CHECK(v.hash_equal == 1);
    }
    // The handle and its trace are gone; the copy keeps everything.
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(kept, &ti));
    CHECK(ti.state == BTS_TRACE_COMPLETE);
    CHECK(ti.version == want.version);
    CHECK(ti.frames == want.frames);
    CHECK(ti.valid_frames == want.valid_frames);
    CHECK(ti.finish_frame == want.finish_frame);
    CHECK(ti.finish_frame > 0);
    CHECK(ti.sr_ms == want.sr_ms);
    CHECK(ti.trace_hash == want.trace_hash);
    CHECK(ti.end_reason == BTS_END_FINISH);
    CHECK(std::string(ti.engine_build).find("BTStudioIO") == 0);
    CHECK(bts_trace_event_count(kept) == events);
    bts_event_info e{};
    REQUIRE_OK(bts_trace_event(kept, events - 1, &e));
    CHECK(e.frame >= 0);
    std::vector<double> speed(size_t(ti.valid_frames));
    REQUIRE_OK(bts_trace_channel(kept, "speed", 0, ti.valid_frames, speed.data()));
    bts_retail_verify v{sizeof v};
    REQUIRE_OK(bts_retail_verify_traces(kept, kept, &v));
    CHECK(v.first_ball_difference == -1);
    CHECK(v.first_other_difference == -1);
    CHECK((v.finish_equal && v.sr_equal && v.hash_equal));
    CHECK(running_pid(copy) == 0);
    bts_trace_free(kept);
    bts_trace_free(built);
}

TEST_CASE("retail: a HELLO without the retail flag or with another physics_RT.dll is refused") {
    fs::path mod = mod_file();
    for (auto [knob, value, want] :
         {std::tuple<const char*, const char*, const char*>{"no_retail_flag", "1", "not the Studio's retail mod"},
          {"physics", "abc", "physics_RT.dll is not the 2002 one"},
          {"proto", "2", "the mod BTStudioIO in the game copy speaks another version of the Studio's messages; install "
                         "the mod that came with this Studio"}}) {
        fs::path copy = make_copy(std::string("hello_") + knob, {{knob, value}});
        install(copy, mod);
        Retail t(copy, mod);
        REQUIRE_OK(t.play());
        t.finish();
        CHECK(t.st.state == BTS_RETAIL_FAILED);
        CHECK_MESSAGE(contains(t.message(), want), t.message());
        bts_retail_run_result res{sizeof res};
        REQUIRE_OK(bts_retail_get_result(t.h, &res));
        CHECK(res.end_reason == BTS_END_ERROR);
        CHECK(std::string(res.error) == t.message());
    }
}

TEST_CASE("retail: the mod's refusal (LOADED ok 0) is the error text") {
    fs::path mod = mod_file();
    fs::path copy = make_copy("refuse", {{"refuse", "cannot open the shared block Local\\bts-x (error 2)"}});
    install(copy, mod);
    {
        Retail t(copy, mod);
        REQUIRE_OK(t.play());
        t.finish();
        CHECK(t.st.state == BTS_RETAIL_FAILED);
        CHECK_MESSAGE(contains(t.message(), "the mod BTStudioIO refused the run: cannot open the shared block Local\\bts-x"),
                      t.message());
        CHECK(contains(t.message(), "ModLoader.log"));
    }
    // A visible start: the fake refuses it, so the hidden check above is not vacuous.
    fs::path copy2 = make_copy("visible");
    install(copy2, mod);
    Retail t(copy2, mod, 3000, [](bts_retail_options& o) { o.flags = BTS_RETAIL_VISIBLE | BTS_RETAIL_KEEP_FOCUS; });
    REQUIRE_OK(t.play());
    t.finish();
    CHECK_MESSAGE(contains(t.message(), "the window was not started hidden"), t.message());
    CHECK(seen(copy2)["env_BTS_RETAIL_OPTIONS"] == "keep_focus");
}

TEST_CASE("retail: a hidden start of the 32-bit game needs the focus guard beside the mod; a visible one does not") {
    // The fake player is 64-bit, so the cases above start it without the guard. Here Bin/Player.exe is only the
    // header of a 32-bit executable: the rule is decided before anything starts.
    fs::path mod = mod_file("btsio-0314-0000beef");
    fs::path copy = make_copy("guard");
    std::string pe(0x48, '\0');
    pe[0] = 'M', pe[1] = 'Z', pe[0x3C] = 0x40;
    pe.replace(0x40, 6, std::string("PE\0\0\x4C\x01", 6));  // IMAGE_FILE_MACHINE_I386
    touch(copy / "Bin" / "Player.exe", pe);
    install(copy, mod);
    {
        Retail t(copy, mod);
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK_MESSAGE(contains(bts_last_error(), "has no BTStudioIO_start.exe"), bts_last_error());
        CHECK(contains(bts_last_error(), "start the game visible"));
        touch(mod.parent_path() / "BTStudioIO_start.exe");
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK_MESSAGE(contains(bts_last_error(), "has no BTStudioIO_nofocus.dll"), bts_last_error());
    }
    // Visible: no guard is asked for; the start itself then fails (the header is no program).
    Retail t(copy, mod, 3000, [](bts_retail_options& o) { o.flags = BTS_RETAIL_VISIBLE; });
    REQUIRE_OK(t.play());
    t.finish();
    CHECK(t.st.state == BTS_RETAIL_FAILED);
    CHECK_MESSAGE(contains(t.message(), "cannot start"), t.message());
    CHECK_MESSAGE(!contains(t.message(), "BTStudioIO_nofocus.dll"), t.message());
}

TEST_CASE("retail: a crash during the run names the exit code, the dump and the log, and keeps the records") {
    fs::path mod = mod_file();
    fs::path copy = make_copy("crash", {{"crash_at", "50"}, {"crash_dump", "1"}});
    install(copy, mod);
    Retail t(copy, mod);
    REQUIRE_OK(t.play());
    t.finish();
    CHECK(t.st.state == BTS_RETAIL_FAILED);
    std::string pid = seen(copy)["pid"];
    CHECK_MESSAGE(contains(t.message(), "the game exited with code 3 during the run, after 50 frames"), t.message());
    CHECK_MESSAGE(contains(t.message(), "crash-" + pid + ".dmp"), t.message());
    CHECK(contains(t.message(), "ModLoader.log"));
    const bts_trace* tr = nullptr;
    REQUIRE_OK(bts_retail_trace(t.h, &tr));
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(tr, &ti));
    CHECK(ti.frames == 50);
    CHECK(ti.state == BTS_TRACE_FAILED);
}

TEST_CASE("retail: a stalled game is ended by its PID") {
    fs::path mod = mod_file();
    fs::path copy = make_copy("stall", {{"hang_at", "30"}});
    install(copy, mod);
    Retail t(copy, mod, 3000, [](bts_retail_options& o) { o.stall_timeout_ms = 1000; });
    REQUIRE_OK(t.play());
    t.finish();
    CHECK(t.st.state == BTS_RETAIL_FAILED);
    CHECK_MESSAGE(contains(t.message(), "made no progress for 1000 ms and was killed (PID " + seen(copy)["pid"] + ")"),
                  t.message());
    CHECK(running_pid(copy) == 0);
}

TEST_CASE("retail: a game that stops after its last record, before the end of the run, is ended by its PID") {
    // Every input frame has its record, so nothing is owed but the end itself: a game stuck in its SR tail or in a
    // dialog at the end must still meet the stall rule.
    fs::path mod = mod_file();
    fs::path copy = make_copy("hang_before_done", {{"hang_before_done", "1"}});
    install(copy, mod);
    {
        Retail t(copy, mod, 50, [](bts_retail_options& o) { o.stall_timeout_ms = 1000; });
        REQUIRE_OK(t.play());
        auto start = std::chrono::steady_clock::now();
        t.finish();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
        CHECK(t.st.state == BTS_RETAIL_FAILED);
        CHECK_MESSAGE(contains(t.message(), "made no progress for 1000 ms and was killed (PID " + seen(copy)["pid"] + ")"),
                      t.message());
        const bts_trace* tr = nullptr;
        REQUIRE_OK(bts_retail_trace(t.h, &tr));
        bts_trace_info ti{};
        REQUIRE_OK(bts_trace_info_get(tr, &ti));
        CHECK(ti.frames == 50);
    }
    CHECK(running_pid(copy) == 0);
    // A failed retail run leaves no folder in the scratch directory (the game writes nothing there).
    CHECK(fs::is_empty(test_dir() / "retail_scratch"));
}

TEST_CASE("retail: a game that has not reached its main menu is ended at once") {
    fs::path mod = mod_file();
    fs::path copy = make_copy("noload", {{"no_loaded", "1"}});
    install(copy, mod);
    {
        auto t = std::make_unique<Retail>(copy, mod);
        REQUIRE_OK(t->play());
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            REQUIRE(std::chrono::steady_clock::now() < end);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            t->poll();
        } while (t->st.engine_build[0] == 0);  // HELLO came: the game waits for its main menu
        CHECK(t->st.state == BTS_RETAIL_LAUNCHING);
        CHECK(running_pid(copy) != 0);
        auto before = std::chrono::steady_clock::now();
        t.reset();
        CHECK(std::chrono::steady_clock::now() - before < std::chrono::milliseconds(2500));  // no BYE wait
    }
    CHECK(running_pid(copy) == 0);

    // The load timeout says what did not happen, in the user's terms.
    Retail t(copy, mod, 3000, [](bts_retail_options& o) { o.load_timeout_ms = 800; });
    REQUIRE_OK(t.play());
    t.finish();
    CHECK(t.st.state == BTS_RETAIL_FAILED);
    CHECK_MESSAGE(contains(t.message(), "did not reach its main menu within 800 ms"), t.message());
    CHECK(running_pid(copy) == 0);
}

TEST_CASE("retail: a copy whose game runs is refused and left alone") {
    fs::path mod = mod_file();
    fs::path copy = make_copy("inuse", {{"inert_ms", "20000"}});
    install(copy, mod);
    // The game started by hand (no Studio environment): the fake stays up as the plain game would.
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    std::wstring exe = (copy / "Bin" / "Player.exe").wstring(), cwd = (copy / "Bin").wstring();
    REQUIRE(CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi));
    {
        Retail t(copy, mod);
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        // Running, and done writing what it saw ("pid" is its last line before it idles).
        while (running_pid(copy) == 0 || !seen(copy).count("pid")) {
            REQUIRE(std::chrono::steady_clock::now() < end);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(running_pid(copy) == int64_t(pi.dwProcessId));
        CHECK(t.play() == BTS_E_BUSY);
        CHECK(contains(bts_last_error(), "process " + std::to_string(pi.dwProcessId)));
        t.poll();
        CHECK(t.st.state == BTS_RETAIL_FAILED);
        CHECK(contains(t.message(), "in use"));
        CHECK(bts_retail_install(t.copy_text.c_str(), t.mod_text.c_str()) == BTS_E_BUSY);
        CHECK(bts_retail_uninstall(t.copy_text.c_str()) == BTS_E_BUSY);
        const char* plan = nullptr;
        REQUIRE_OK(bts_retail_install_plan(t.copy_text.c_str(), t.mod_text.c_str(), &plan));
        CHECK(contains(plan, "Refused now"));
        CHECK(WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT);  // left alone
        // A start by hand is in no job of the core's: the job seen in the launch case is the spawn's own.
        auto by_hand = seen(copy);
        CHECK(by_hand["env_BTS_RETAIL_PIPE"] == "(unset)");
        CHECK((by_hand["in_job"] == "0" || by_hand["job_processes"] != "1"));
        MESSAGE("started by hand: in_job ", by_hand["in_job"], ", kill_on_close ", by_hand["kill_on_close"],
                ", job_processes ", by_hand["job_processes"]);  // std::string values print as text

        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 5000);
        // Retried once the copy is free.
        write_knobs(copy, {});
        REQUIRE_OK(t.play());
        t.finish();
        CHECK_MESSAGE(t.st.state == BTS_RETAIL_ENDED, t.message());
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

TEST_CASE("retail: install plan, install and uninstall touch only the mod file") {
    fs::path copy = make_copy("install");
    fs::path mod = mod_file();
    auto listing = [&] {
        std::map<std::string, std::string> out;
        for (const auto& e : fs::recursive_directory_iterator(copy))
            if (e.is_regular_file()) out[u8(fs::relative(e.path(), copy))] = slurp(e.path());
        return out;
    };
    const auto before = listing();
    const std::string c = u8(copy), m = u8(mod);
    const char* plan = nullptr;
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), m.c_str(), &plan));
    CHECK(contains(plan, "btsio-0314-0123abcd"));
    CHECK(contains(plan, "(new file)"));
    CHECK(contains(plan, "Nothing else in the copy changes."));
    CHECK(listing() == before);

    REQUIRE_OK(bts_retail_install(c.c_str(), m.c_str()));
    auto after = listing();
    const std::string installed = u8(fs::path("ModLoader") / "Mods" / "BTStudioIO.bmodp");
    CHECK(after[installed] == slurp(mod));
    after.erase(installed);
    CHECK(after == before);
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), m.c_str(), &plan));
    CHECK(contains(plan, "already this build"));
    bts_retail_copy_info info{sizeof info};
    const bts_game_item* it = find_item(copy, "mod", &info, m.c_str());
    REQUIRE(it);
    CHECK(it->state == BTS_GAME_ITEM_OK);
    CHECK(info.mod_state == 1);
    CHECK(std::string(info.mod_build) == "btsio-0314-0123abcd");

    // Another build in the copy: reported, and a run is refused until it is installed again.
    fs::path other = mod_file("btsio-0314-89abcdef");
    it = find_item(copy, "mod", &info, u8(other).c_str());
    CHECK(it->state == BTS_GAME_ITEM_BAD);
    CHECK(info.mod_state == 2);
    {
        Retail t(copy, other);
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK(contains(bts_last_error(), "another build of the mod BTStudioIO (build btsio-0314-0123abcd, this "
                                         "Studio's is btsio-0314-89abcdef)"));
    }
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), u8(other).c_str(), &plan));
    CHECK(contains(plan, "replaces build btsio-0314-0123abcd"));

    // A rebuild of the same sources: the same id, other bytes (the mod is not byte-reproducible). Refused as the other
    // build is, and the texts say what differs instead of naming one id twice.
    fs::path rebuild = test_dir() / "retail_mod_rebuild" / "BTStudioIO.bmodp";
    touch(rebuild, "MZ test mod btsio-0314-0123abcd end, linked at another time");
    it = find_item(copy, "mod", &info, u8(rebuild).c_str());
    CHECK(it->state == BTS_GAME_ITEM_BAD);
    CHECK(contains(it->detail, "a rebuild with the same id btsio-0314-0123abcd but other bytes"));
    {
        Retail t(copy, rebuild);
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK(contains(bts_last_error(), "(a rebuild with the same id btsio-0314-0123abcd but other bytes)"));
    }
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), u8(rebuild).c_str(), &plan));
    CHECK(contains(plan, "replaces a rebuild with the same id"));

    // A copy the mod would not load in, or one a run refuses for its mods: the plan says so and nothing is written.
    fs::path m0312 = mod_file("btsio-0312-0123abcd");
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), u8(m0312).c_str(), &plan));
    CHECK(contains(plan, "Refused: the game copy's BML+ is 0.3.14+fake, and this build of the mod is made for BML+ "
                         "0.3.12: it would not load there."));
    CHECK(bts_retail_install(c.c_str(), u8(m0312).c_str()) == BTS_E_NOT_READY);
    CHECK(contains(bts_last_error(), "made for BML+ 0.3.12"));
    touch(copy / "ModLoader" / "Mods" / "TASSupport.bmod");
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), u8(other).c_str(), &plan));
    CHECK(contains(plan, "Refused: the game copy has mods that also drive the game's input: TASSupport.bmod;"));
    CHECK(bts_retail_install(c.c_str(), u8(other).c_str()) == BTS_E_NOT_READY);
    CHECK(slurp(copy / "ModLoader" / "Mods" / "BTStudioIO.bmodp") == slurp(mod));
    // The same build already there: nothing to write, so nothing refused.
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), m.c_str(), &plan));
    CHECK(contains(plan, "already this build"));
    CHECK(!contains(plan, "Refused"));
    REQUIRE_OK(bts_retail_install(c.c_str(), m.c_str()));
    fs::remove(copy / "ModLoader" / "Mods" / "TASSupport.bmod");

    REQUIRE_OK(bts_retail_uninstall(c.c_str()));
    CHECK(listing() == before);
    find_item(copy, "mod", &info, m.c_str());
    CHECK(info.mod_state == 0);
    {
        Retail t(copy, mod);
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK(contains(bts_last_error(), "not installed"));
    }

    // A copy without BML+'s ModLoader/Mods: refused, nothing made.
    fs::remove_all(copy / "ModLoader" / "Mods");
    CHECK(bts_retail_install(c.c_str(), m.c_str()) == BTS_E_NOT_FOUND);
    CHECK(!fs::exists(copy / "ModLoader" / "Mods"));
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), m.c_str(), &plan));
    CHECK(contains(plan, "Refused: the game copy has no ModLoader/Mods folder"));

    // No BML+ at all.
    fs::create_directories(copy / "ModLoader" / "Mods");
    fs::remove(copy / "BuildingBlocks" / "BMLPlus.dll");
    CHECK(bts_retail_install(c.c_str(), m.c_str()) == BTS_E_NOT_FOUND);
    CHECK(contains(bts_last_error(), "no BuildingBlocks/BMLPlus.dll"));
    CHECK(fs::is_empty(copy / "ModLoader" / "Mods"));
}

TEST_CASE("retail: the copy check") {
    fs::path copy = make_copy("check");
    fs::path mod = mod_file();
    install(copy, mod);
    const std::string m = u8(mod);
    bts_retail_copy_info info{sizeof info};
    auto state = [&](const char* id) {
        const bts_game_item* it = find_item(copy, id, &info, m.c_str());
        REQUIRE_MESSAGE(it, id);
        return it->state;
    };
    CHECK(state("player_exe") == BTS_GAME_ITEM_OK);
    CHECK(std::string(info.player_version) == "0.3.14+fake");
    CHECK(std::string(info.bml_version) == "0.3.14+fake");
    CHECK(info.bml_supported == 1);
    CHECK(state("bmlplus_dll") == BTS_GAME_ITEM_OK);
    CHECK(state("fullscreen") == BTS_GAME_ITEM_OK);
    CHECK(state("picture_shape") == BTS_GAME_ITEM_OK);
    CHECK(state("skip_opening") == BTS_GAME_ITEM_OK);
    CHECK(state("bml_cfg") == BTS_GAME_ITEM_OK);
    CHECK(state("mod") == BTS_GAME_ITEM_OK);
    CHECK(state("conflict_ballrainio") == BTS_GAME_ITEM_OK);
    CHECK(state("base_cmo") == BTS_GAME_ITEM_OK);
    CHECK(info.width == 640);
    CHECK(info.height == 480);
    CHECK(info.fullscreen == 0);
    CHECK(info.skip_opening == 1);
    CHECK(info.running_pid == 0);
    // Made-up 2002 DLLs: the only required items that fail.
    CHECK(state("physics_rt_dll") == BTS_GAME_ITEM_WRONG_HASH);
    CHECK(state("vxmath_dll") == BTS_GAME_ITEM_WRONG_HASH);
    CHECK(info.ok == 0);
    // bts_game_check reads the same list for the retail kind.
    const bts_game_item* items = nullptr;
    int32_t count = 0, ok = 0;
    REQUIRE_OK(bts_game_check(u8(copy).c_str(), BTS_ENGINE_KIND_RETAIL, &items, &count, &ok));
    CHECK(count > 20);
    CHECK(ok == 0);

    // A mod built for another BML+ release.
    find_item(copy, "bmlplus_dll", &info, u8(mod_file("btsio-0312-0123abcd")).c_str());
    CHECK(info.bml_supported == 0);

    // Player.ini: full screen is refused (and so is a run), another shape and the intro are warnings.
    touch(copy / "Bin" / "Player.ini", "[Graphics]\nWidth=1600\nHeight=900\nFullScreen=1\n[Game]\nSkipOpening=0\n");
    CHECK(state("fullscreen") == BTS_GAME_ITEM_BAD);
    const bts_game_item* shape = find_item(copy, "picture_shape", &info, m.c_str());
    CHECK(shape->state == BTS_GAME_ITEM_BAD);
    CHECK(shape->required == 0);
    CHECK(find_item(copy, "skip_opening", &info, m.c_str())->required == 0);
    CHECK(state("skip_opening") == BTS_GAME_ITEM_BAD);
    {
        Retail t(copy, mod);
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK(contains(bts_last_error(), "FullScreen=1"));
    }
    touch(copy / "Bin" / "Player.ini", kIni);

    // BML.cfg: Overclock on is refused; no file is BML+'s default (off).
    touch(copy / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB Overclock 1\n}\n");
    CHECK(state("bml_cfg") == BTS_GAME_ITEM_BAD);
    fs::remove(copy / "ModLoader" / "Configs" / "BML.cfg");
    CHECK(state("bml_cfg") == BTS_GAME_ITEM_OK);
    // ... but not where BML+ itself is missing: then there is no loader whose default could apply.
    fs::rename(copy / "BuildingBlocks" / "BMLPlus.dll", copy / "BuildingBlocks" / "BMLPlus.dll.off");
    CHECK(state("bmlplus_dll") == BTS_GAME_ITEM_MISSING);
    CHECK(state("bml_cfg") == BTS_GAME_ITEM_MISSING);
    fs::rename(copy / "BuildingBlocks" / "BMLPlus.dll.off", copy / "BuildingBlocks" / "BMLPlus.dll");

    // Mods: one that drives the game is refused (and so is a run), others are listed.
    touch(copy / "ModLoader" / "Mods" / "BallrainIO.bmodp");
    touch(copy / "ModLoader" / "Mods" / "Other.bmodp");
    touch(copy / "ModLoader" / "Mods" / "helper.dll");
    CHECK(state("conflict_ballrainio") == BTS_GAME_ITEM_BAD);
    CHECK(std::string(info.conflicts) == "BallrainIO.bmodp\n");
    CHECK(std::string(info.other_mods) == "Other.bmodp\n");
    {
        Retail t(copy, mod);
        CHECK(t.play() == BTS_E_NOT_READY);
        CHECK(contains(bts_last_error(), "BallrainIO.bmodp"));
    }
}

TEST_CASE("retail: the mod resolves as engine kind 3; what is not supported says so") {
    fs::path base = test_dir() / "retail_bundle";
    touch(base / "mod" / "BTStudioIO.bmodp");
    touch(base / "mod" / "BUILD_ID", "btsio-0314-feedbeef\n");
    std::string b = u8(base);
    bts_engine_info e{sizeof e};
    REQUIRE_OK(bts_engine_resolve_at(b.c_str(), BTS_ENGINE_KIND_RETAIL, nullptr, &e));
    CHECK(e.source == BTS_ENGINE_SOURCE_BUNDLED);
    CHECK(fs::path(e.path) == base / "mod" / "BTStudioIO.bmodp");
    CHECK(std::string(e.build_id) == "btsio-0314-feedbeef");
    CHECK(std::string(e.setting) == "retail.mod");
    std::string other = u8(mod_file());
    REQUIRE_OK(bts_settings_set("retail.mod", other.c_str()));
    REQUIRE_OK(bts_engine_resolve_at(b.c_str(), BTS_ENGINE_KIND_RETAIL, nullptr, &e));
    CHECK(e.source == BTS_ENGINE_SOURCE_SETTING);
    CHECK(std::string(e.build_id) == "btsio-0314-0123abcd");  // read from the file: the mod names its build in HELLO
    REQUIRE_OK(bts_settings_set("retail.mod", nullptr));
    CHECK(bts_settings_set("retail.copy", "x") == BTS_OK);
    REQUIRE_OK(bts_settings_set("retail.copy", nullptr));
    CHECK(std::string(bts_status_name(BTS_E_UNSUPPORTED)) == "BTS_E_UNSUPPORTED");

    fs::path copy = make_copy("unsupported");
    Retail t(copy, mod_file(), 10);
    {
        bts_retail_options o{sizeof o};
        o.copy = t.copy_text.c_str();
        o.mod_path = t.mod_text.c_str();
        o.width = 640, o.height = 480;
        bts_retail* pictures = nullptr;
        CHECK_OK(bts_retail_open(&o, &pictures));  // pictures of a paced run (the paced cases below)
        bts_retail_close(pictures);
        pictures = nullptr;
        o.height = 400;
        CHECK(bts_retail_open(&o, &pictures) == BTS_E_ARG);  // only 4:3
        CHECK(pictures == nullptr);
    }
    bts_retail_verify v{sizeof v};
    const bts_trace* tr = nullptr;
    CHECK(bts_retail_trace(t.h, &tr) == BTS_E_NOT_READY);
    bts_trace* standalone = nullptr;
    bts_trace_record rec{};
    REQUIRE_OK(bts_trace_create(1, &rec, 1, nullptr, &standalone));
    CHECK_OK(bts_retail_verify_traces(standalone, standalone, &v));  // the comparison itself: test_retail_verify.cpp
    CHECK(v.first_ball_difference == -1);
    bts_trace_free(standalone);
    bts_retail_run_result res{sizeof res};
    CHECK(bts_retail_get_result(t.h, &res) == BTS_E_NOT_READY);
    // A record longer than one game holds.
    bts_record_id big = 0;
    REQUIRE_OK(bts_record_create(t.p, "big", 1, 131073, 264, &big));
    CHECK(bts_retail_set_target(t.h, t.p, big, 0, BTS_RETAIL_TO_END) == BTS_E_RANGE);
}

TEST_CASE("retail paced: a seek forward and an edit ahead of the game keep one game; pictures only at the targets") {
    fs::path copy = make_copy("paced_ahead", {{"finish_z", "1e9"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod);
    t.seek(100);
    CHECK_MESSAGE(t.st.state == BTS_RETAIL_PLAYING, t.message());
    CHECK(t.st.engine_frame == 100);
    CHECK(t.st.target == 100);
    CHECK(t.st.flags == BTS_VIEW_EXACT);
    CHECK(t.picture_of(100));
    auto s = seen(copy);
    CHECK(s["env_BTS_RETAIL_VIEW_SHM"].rfind("Local\\bts-", 0) == 0);
    CHECK(s["run_flags"] == std::to_string(BTS_RUN_WAIT_FOR_INPUT | BTS_RUN_STOP_AT_FINISH | BTS_RUN_STOP_AT_GAMEOVER));
    // The game waits at its target: no frame past it is played or recorded.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    t.poll();
    CHECK(t.st.engine_frame == 100);

    t.seek(400);  // forward: released to, not started again
    CHECK(t.st.launches == 1);
    CHECK(t.picture_of(400));
    const uint64_t serial = t.st.serial;
    t.poll();
    CHECK(t.st.serial == serial);  // the same picture

    // An edit ahead of the game is written into its input: the frames from 1000 on are played with LEFT.
    REQUIRE_OK(bts_edit_set_keys(t.p, t.r, 1000, 200, BTS_KEY_LEFT, BTS_KEY_LEFT));
    t.seek(1200);
    CHECK(t.st.launches == 1);
    CHECK(contains(t.message(), "ahead of the game at frame 1000"));
    CHECK(t.picture_of(1200));
    CHECK((t.record(999).keys & BTS_KEY_LEFT) == 0);
    CHECK((t.record(1000).keys & BTS_KEY_LEFT) != 0);
    CHECK(seen(copy)["drawn"] == "100,400,1200");  // only the targets were drawn
    // FOLLOW: playback moves the target with the playhead in the same game.
    for (int64_t f = 1201; f <= 1240; f += 13) t.seek(f, BTS_RETAIL_FOLLOW);
    CHECK(t.st.launches == 1);
    CHECK(t.picture_of(1240));
}

TEST_CASE("retail paced: an edit behind the game starts one new game, which plays to the target and checks the prefix") {
    fs::path copy = make_copy("paced_behind", {{"finish_z", "1e9"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod);
    t.seek(100);
    t.seek(1200);
    REQUIRE(t.st.launches == 1);
    const bts_trace_record before = t.record(150);

    // A short step back within the pictures kept needs no game; an edit ahead of the game, taken with it, is noted.
    REQUIRE_OK(bts_edit_set_keys(t.p, t.r, 1300, 10, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 100, 0));
    t.poll();
    CHECK(t.picture_of(100));
    CHECK(t.st.state == BTS_RETAIL_PLAYING);
    CHECK_MESSAGE(t.message() == "edit applied ahead of the game at frame 1300", t.message());

    REQUIRE_OK(bts_edit_set_keys(t.p, t.r, 200, 100, BTS_KEY_LEFT, BTS_KEY_LEFT));
    const auto asked = std::chrono::steady_clock::now();
    t.seek(1500);
    CHECK_MESSAGE(t.st.state == BTS_RETAIL_PLAYING, t.message());
    CHECK(t.st.launches == 2);
    CHECK_MESSAGE(t.message().empty(), t.message());  // the note was the replaced game's
    CHECK(std::chrono::steady_clock::now() - asked >= std::chrono::milliseconds(400));  // the settle time
    CHECK(t.picture_of(1500));
    CHECK(seen(copy)["drawn"] == "1500");  // the new game drew the target only: frames before it were skipped
    CHECK(t.st.prefix_difference == -1);   // its frames 0..199 equal the earlier game's
    const bts_trace_record after = t.record(150);
    CHECK(std::memcmp(&before, &after, sizeof before) == 0);
    CHECK((t.record(250).keys & BTS_KEY_LEFT) != 0);
    // A picture of the old version past the edit is not shown as this version's.
    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 400, 0));
    t.poll();
    CHECK((t.st.flags & BTS_VIEW_OLD) != 0);
    CHECK(t.st.frame != 400);
    REQUIRE_OK(bts_retail_wait(t.h, 30000));
    t.poll();
    CHECK(t.st.launches == 3);  // behind the game and not kept: a new game
    CHECK(t.picture_of(400));
}

TEST_CASE("retail paced: a new game that differs from the earlier one says where") {
    fs::path copy = make_copy("paced_prefix", {{"finish_z", "1e9"}, {"jitter_from", "500"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod);
    t.seek(1000);
    REQUIRE_OK(bts_edit_set_keys(t.p, t.r, 800, 10, BTS_KEY_LEFT, BTS_KEY_LEFT));
    t.seek(900);
    CHECK(t.st.launches == 2);
    CHECK(t.st.prefix_difference == 500);  // the fake's frames from 500 on depend on its process
    CHECK(t.picture_of(900));
}

TEST_CASE("retail paced: a pause longer than the hang timeout is not a hang; a game that stops while it owes frames is ended") {
    fs::path copy = make_copy("paced_hang", {{"finish_z", "1e9"}, {"hang_at", "300"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod, 1000);
    t.seek(100);
    for (auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500); std::chrono::steady_clock::now() < end;) {
        t.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK_MESSAGE(t.st.state == BTS_RETAIL_PLAYING, t.message());
    CHECK(t.st.launches == 1);

    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 500, 0));
    for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
         t.st.state != BTS_RETAIL_FAILED && std::chrono::steady_clock::now() < end;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        t.poll();
    }
    REQUIRE(t.st.state == BTS_RETAIL_FAILED);
    CHECK(contains(t.message(), "made no progress for 1 s"));
    CHECK(contains(t.message(), "at frame 299"));
    // Ended by its handle: BYE is not answered by a hung game.
    for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
         running_pid(copy) != 0 && std::chrono::steady_clock::now() < end;)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(running_pid(copy) == 0);
}

TEST_CASE("retail paced: a target past the run's end shows its last frame, drawn by one more game") {
    // The fake finishes the level (up held), then plays 3 SR tail ticks with an event in the last. It takes 1.5 s to
    // exit, longer than the settle time, so the game that draws the end is due while the first one still exits.
    fs::path copy = make_copy("paced_end", {{"tail_frames", "3"}, {"tail_event", "1"}, {"exit_ms", "1500"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod);
    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 2999, 0));
    for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);; ) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        const bts_status w = bts_retail_wait(t.h, 1000);
        REQUIRE((w == BTS_OK || w == BTS_E_TIMEOUT));
        t.poll();
        if (w == BTS_OK) CHECK(t.st.state != BTS_RETAIL_LAUNCHING);  // a due game is no end to wait for
        if (t.st.rgba && t.st.state == BTS_RETAIL_ENDED) break;
    }
    bts_retail_run_result res{sizeof res};
    REQUIRE_OK(bts_retail_get_result(t.h, &res));
    CHECK(res.end_reason == BTS_END_FINISH);
    const int64_t last = res.finish_frame - 1;
    CHECK(t.st.launches == 2);
    CHECK(t.st.engine_frame == last);
    CHECK(t.st.flags == (BTS_VIEW_EXACT | BTS_VIEW_OLD));  // not the target's: the run's last frame
    CHECK(t.picture_of(last));
    CHECK(t.st.state == BTS_RETAIL_ENDED);
    // The second game played the whole run again: its events, the tail's past the last record included, are not added
    // a second time.
    const bts_trace* tr = nullptr;
    REQUIRE_OK(bts_retail_trace(t.h, &tr));
    int tail = 0, starts = 0;
    for (int64_t e = 0; e < bts_trace_event_count(tr); ++e) {
        bts_event_info ev{};
        REQUIRE_OK(bts_trace_event(tr, e, &ev));
        if (ev.stale) continue;
        tail += ev.kind == BTS_EV_BALLNAV && ev.frame == last + 3;
        starts += ev.kind == BTS_EV_LEVEL_START;
    }
    CHECK(tail == 1);
    CHECK(starts == 1);
}

TEST_CASE("retail paced: records the game sends after an edit behind it are not taken for the new version") {
    // The picture comes straight from the view block, the records through the engine's worker, so right after the
    // target's picture the last records may still be on their way. An edit behind the game at that moment: what they
    // bring is the old version's, and the new game must find the frames from the edit on not played (no difference
    // reported against the old version's records). Several tries, as the window is short.
    fs::path copy = make_copy("paced_late_records", {{"finish_z", "1e9"}, {"frame_sleep_us", "1000"}});
    fs::path mod = mod_file();
    install(copy, mod);
    for (int run = 0; run < 3; ++run) {
        CAPTURE(run);
        Paced t(copy, mod);
        REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 1500, 0));
        // Polled without a pause, to edit as soon as the picture is there.
        for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30); !t.picture_of(1500);) {
            if (std::chrono::steady_clock::now() >= end) FAIL("no picture of 1500");
            t.poll();
        }
        REQUIRE_OK(bts_edit_set_keys(t.p, t.r, 500, 100, BTS_KEY_LEFT, BTS_KEY_LEFT));
        REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 1500, 0));
        for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);; ) {
            REQUIRE(std::chrono::steady_clock::now() < end);
            const bts_status w = bts_retail_wait(t.h, 1000);
            REQUIRE((w == BTS_OK || w == BTS_E_TIMEOUT));
            t.poll();
            if (t.st.launches == 2 && t.picture_of(1500) && w == BTS_OK) break;
        }
        CHECK(t.st.prefix_difference == -1);
        CHECK((t.record(550).keys & BTS_KEY_LEFT) != 0);
    }
}

TEST_CASE("retail paced: an edit of frames an ended run played takes its result away until the new game ends") {
    // The run finishes at the fake's finish; an edit of 100..2899 (DOWN held) changes frames it played, and the new
    // game does not finish. The ended run's result must not be given for the new version, neither while the new game
    // is due (the settle time, then the old game's 1.5 s exit) nor once it plays.
    fs::path copy = make_copy("paced_end_edit", {{"exit_ms", "1500"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod);
    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 2999, 0));
    for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);; ) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        const bts_status w = bts_retail_wait(t.h, 1000);
        REQUIRE((w == BTS_OK || w == BTS_E_TIMEOUT));
        t.poll();
        if (t.st.rgba && t.st.state == BTS_RETAIL_ENDED) break;
    }
    bts_retail_run_result res{sizeof res};
    REQUIRE_OK(bts_retail_get_result(t.h, &res));
    REQUIRE(res.end_reason == BTS_END_FINISH);
    const int32_t games = t.st.launches;

    REQUIRE_OK(bts_edit_set_keys(t.p, t.r, 100, 2800, BTS_KEY_DOWN, BTS_KEY_DOWN));
    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 2999, 0));
    for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);; ) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        t.poll();
        res = bts_retail_run_result{sizeof res};
        CHECK_MESSAGE(bts_retail_get_result(t.h, &res) == BTS_E_NOT_READY, t.st.state, " game ", t.st.launches);
        if (t.st.state == BTS_RETAIL_PLAYING && t.st.launches > games && t.picture_of(2999)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(t.st.launches == games + 1);
}

TEST_CASE("retail paced: a GameOver ends the run with no HS but its parts, and shows the last frame") {
    // The fake ends the run in GameOver after frame 1500 (the GUI's ended state); its RESULT carries an hs, which the
    // core drops because the level was not finished. With the digits knob the picture also shows its frame number
    // (the GUI's screenshots), white in the upper part, the frame's colour below.
    fs::path copy =
        make_copy("paced_gameover", {{"gameover_at", "1500"}, {"finish_z", "1e9"}, {"hs", "999"}, {"digits", "1"}});
    fs::path mod = mod_file();
    install(copy, mod);
    Paced t(copy, mod);
    REQUIRE_OK(bts_retail_set_target(t.h, t.p, t.r, 2500, 0));
    for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);; ) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        const bts_status w = bts_retail_wait(t.h, 1000);
        REQUIRE((w == BTS_OK || w == BTS_E_TIMEOUT));
        t.poll();
        if (t.st.rgba && t.st.state == BTS_RETAIL_ENDED) break;
    }
    bts_retail_run_result res{sizeof res};
    REQUIRE_OK(bts_retail_get_result(t.h, &res));
    CHECK(res.end_reason == BTS_END_GAMEOVER);
    CHECK(res.frames == 1501);
    CHECK(res.finish_frame == -1);
    CHECK(res.hs == -1);
    CHECK(t.st.engine_frame == 1500);
    CHECK(t.st.frame == 1500);
    CHECK(t.st.flags == (BTS_VIEW_EXACT | BTS_VIEW_OLD));
    // 64 x 48: digit cells of 2 px from (5, 4); "1" lights its middle column in the top row.
    auto px = [&](int x, int y) { return t.st.rgba + 4 * (y * 64 + x); };
    CHECK((px(7, 4)[0] == 255 && px(7, 4)[1] == 255 && px(7, 4)[2] == 255));
    CHECK((px(32, 40)[0] == uint8_t(1500) && px(32, 40)[1] == uint8_t(1500 >> 8) && px(32, 40)[2] == 0));
}

// Whether a window of a process running `exe` is visible, and whether one has the foreground (read only).
struct GameWindows {
    fs::path exe;
    std::map<DWORD, bool> ours;  // pid -> runs exe
    bool visible = false, foreground = false;

    bool is_game(DWORD pid) {
        auto it = ours.find(pid);
        if (it != ours.end()) return it->second;
        bool game = false;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            wchar_t path[32768];
            DWORD n = 32768;
            std::error_code ec;
            if (QueryFullProcessImageNameW(h, 0, path, &n)) game = fs::equivalent(fs::path(path), exe, ec);
            CloseHandle(h);
        }
        return ours[pid] = game;
    }
    void sample() {
        visible = foreground = false;
        EnumWindows(
            [](HWND w, LPARAM self) -> BOOL {
                auto* g = reinterpret_cast<GameWindows*>(self);
                DWORD pid = 0;
                GetWindowThreadProcessId(w, &pid);
                if (IsWindowVisible(w) && g->is_game(pid)) g->visible = true;
                return TRUE;
            },
            reinterpret_cast<LPARAM>(this));
        DWORD pid = 0;
        if (HWND f = GetForegroundWindow()) GetWindowThreadProcessId(f, &pid);
        foreground = pid && is_game(pid);
    }
};

// The real game, once, when asked: BTS_RETAIL_LIVE_COPY (a development copy with the mod installed),
// BTS_RETAIL_LIVE_MOD (that mod build), BTS_RETAIL_LIVE_TAS and BTS_RETAIL_LIVE_LEVEL (the record), BTS_RETAIL_LIVE_OUT
// (a folder for trace.raw, events.txt and result.txt). Run with: btstudio_tests --test-case="retail live*" --no-skip
TEST_CASE("retail live: a record in the original game" * doctest::skip()) {
    const char* copy = std::getenv("BTS_RETAIL_LIVE_COPY");
    const char* mod = std::getenv("BTS_RETAIL_LIVE_MOD");
    const char* tas = std::getenv("BTS_RETAIL_LIVE_TAS");
    const char* level = std::getenv("BTS_RETAIL_LIVE_LEVEL");
    const char* out_dir = std::getenv("BTS_RETAIL_LIVE_OUT");
    REQUIRE_MESSAGE((copy && mod && tas && level && out_dir), "set the BTS_RETAIL_LIVE_* variables");
    fs::path out = fs::path(std::u8string(reinterpret_cast<const char8_t*>(out_dir)));
    fs::create_directories(out);
    std::string scratch = u8(out / "scratch");

    bts_project* p = nullptr;
    REQUIRE_OK(bts_project_new(&p));
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_import_tas(p, tas, std::atoi(level), &r));
    bts_retail_options o{sizeof o};
    o.copy = copy;
    o.mod_path = mod;
    o.scratch_dir = scratch.c_str();
    bts_retail* h = nullptr;
    REQUIRE_OK(bts_retail_open(&o, &h));
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_OK(bts_retail_set_target(h, p, r, 0, BTS_RETAIL_TO_END));
    bts_retail_status st{sizeof st};
    double menu_ms = -1;
    GameWindows windows{fs::path(std::u8string(reinterpret_cast<const char8_t*>(copy))) / "Bin" / "Player.exe"};
    int samples = 0, visible = 0, foreground = 0;
    double fg_first = -1, fg_last = -1;  // ms from the start: the first and last sample with the game in front
    for (;;) {
        bts_status w = bts_retail_wait(h, 50);
        st.struct_size = sizeof st;
        REQUIRE_OK(bts_retail_poll(h, nullptr, &st));
        windows.sample();
        ++samples, visible += windows.visible, foreground += windows.foreground;
        if (windows.foreground) {
            fg_last = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (fg_first < 0) fg_first = fg_last;
        }
        if (menu_ms < 0 && st.state >= BTS_RETAIL_MENU)
            menu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (w == BTS_OK) break;
        REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::minutes(5));
    }
    const double total_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    bts_retail_run_result res{sizeof res};
    REQUIRE_OK(bts_retail_get_result(h, &res));
    const bts_trace* tr = nullptr;
    REQUIRE_OK(bts_retail_trace(h, &tr));
    bts_trace_info ti{};
    REQUIRE_OK(bts_trace_info_get(tr, &ti));
    {
        std::ofstream raw(out / "trace.raw", std::ios::binary);
        for (int64_t i = 0; i < ti.frames; ++i) {
            bts_trace_record rec{};
            REQUIRE_OK(bts_trace_frame(tr, i, &rec));
            raw.write(reinterpret_cast<const char*>(&rec), sizeof rec);
        }
        std::ofstream ev(out / "events.txt");
        for (int64_t i = 0; i < bts_trace_event_count(tr); ++i) {
            bts_event_info e{};
            REQUIRE_OK(bts_trace_event(tr, i, &e));
            ev << e.frame << ' ' << e.kind << ' ' << e.a << ' ' << e.b << '\n';
        }
    }
    char text[2048];
    std::snprintf(text, sizeof text,
                  "state %d; end_reason %d; frames %lld; finish_frame %lld; sr_ms %.17g; sr_at_finish %.17g; "
                  "sr_tail_frames %d; trace_hash %016llx; delta_mismatches %u; key_blocked_frames %u; "
                  "movement_check_0 %u; rand_seed_0 %u; menu_wait_ms %u; mod ms_to_hello %.1f ms_to_loaded %.1f "
                  "ms_load %.1f ms_run %.1f; fps %.0f; core: start to main menu %.0f ms (poll %.0f ms), total %.0f ms; "
                  "launches %d; window samples %d, visible %d, foreground %d (first %.0f ms, last %.0f ms); "
                  "build %s; error %s",
                  st.state, res.end_reason, (long long)res.frames, (long long)res.finish_frame, res.sr_ms,
                  res.sr_at_finish, res.sr_tail_frames, (unsigned long long)res.trace_hash, res.delta_mismatches,
                  res.key_blocked_frames, res.movement_check_0, res.rand_seed_0, res.menu_wait_ms, res.ms_to_hello,
                  res.ms_to_loaded, res.ms_load, res.ms_run, res.frames_per_second, st.last_launch_ms, menu_ms,
                  total_ms, st.launches, samples, visible, foreground, fg_first, fg_last, st.engine_build, res.error);
    auto c0 = std::chrono::steady_clock::now();
    bts_retail_close(h);
    const double close_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    const int64_t left = running_pid(fs::path(std::u8string(reinterpret_cast<const char8_t*>(copy))));
    std::ofstream(out / "result.txt") << text << "; close " << close_ms << " ms; Player.exe of the copy left: " << left
                                      << '\n';
    MESSAGE(text);
    MESSAGE("close ms ", close_ms, "; left ", left);
    bts_project_close(p);
    CHECK(res.end_reason == BTS_END_FINISH);
    CHECK(left == 0);
    CHECK(visible == 0);
    CHECK(foreground == 0);
}

// The copy check of a real game copy, read only (no game is started): BTS_RETAIL_LIVE_COPY and BTS_RETAIL_LIVE_MOD.
// Run with: btstudio_tests --test-case="retail live: the copy check*" --no-skip
TEST_CASE("retail live: the copy check of a real copy" * doctest::skip()) {
    const char* copy = std::getenv("BTS_RETAIL_LIVE_COPY");
    const char* mod = std::getenv("BTS_RETAIL_LIVE_MOD");
    REQUIRE_MESSAGE((copy && mod), "set BTS_RETAIL_LIVE_COPY and BTS_RETAIL_LIVE_MOD");
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info info{sizeof info};
    REQUIRE_OK(bts_retail_copy_check(copy, mod, &items, &count, &info));
    for (int32_t i = 0; i < count; ++i)
        if (items[i].state != BTS_GAME_ITEM_OK || std::string(items[i].detail).size())
            MESSAGE(std::string(items[i].id), " ", std::string(items[i].path), " required ", items[i].required,
                    " state ", items[i].state, ": ", std::string(items[i].detail));
    MESSAGE("ok ", info.ok, "; player ", std::string(info.player_version), "; BML+ ", std::string(info.bml_version),
            " supported ", info.bml_supported, "; mod state ", info.mod_state, " build ", std::string(info.mod_build),
            "; other mods [", std::string(info.other_mods), "]; conflicts [", std::string(info.conflicts), "]; ",
            info.width, " x ", info.height, " full screen ", info.fullscreen, " skip opening ", info.skip_opening,
            "; running ", info.running_pid, "; items ", count);
    const char* plan = nullptr;
    REQUIRE_OK(bts_retail_install_plan(copy, mod, &plan));
    MESSAGE(std::string(plan));
    CHECK(info.ok == 1);
    CHECK(info.mod_state == 1);
    CHECK(info.bml_supported == 1);
}

#endif  // _WIN32

// The mod's check of the shared block's layout before its first access (mod/src/shm_layout.hpp, header-only, so it is
// tested here on every platform): the core's own layout passes, an area past the mapped bytes does not.
#include "../mod/src/shm_layout.hpp"

// The mod's picture conversion (mod/src/picture.hpp, header-only): the game's back buffer into the view block's RGBA,
// row 0 at the top, scaled to the block's size with the source's shape kept and black bars around it.
#include "../mod/src/picture.hpp"

TEST_CASE("retail: the mod's picture is the back buffer scaled to the view block, RGBA, letterboxed") {
    auto box = std::make_unique<btsio::Letterbox>();
    // A 4:3 source of 32-bit pixels (B, G, R, X in memory: masks 0xFF0000, 0xFF00, 0xFF), twice the target's size:
    // each target pixel is the average of 2 x 2 source pixels. Row y of the source has red y, column x has green x.
    const int sw = 8, sh = 6, dw = 4, dh = 3;
    std::vector<uint8_t> src(size_t(sw) * sh * 4), dst(size_t(dw) * dh * 4, 7);
    for (int y = 0; y < sh; ++y)
        for (int x = 0; x < sw; ++x) {
            uint8_t* p = &src[(size_t(y) * sw + x) * 4];
            p[0] = 9, p[1] = uint8_t(10 * x), p[2] = uint8_t(10 * y), p[3] = 0x55;
        }
    REQUIRE(box->plan(sw, sh, dw, dh));
    CHECK(box->image_width() == dw);
    CHECK(box->image_height() == dh);
    box->draw(src.data(), sw * 4, btsio::PixelFormat{}, dst.data());
    for (int y = 0; y < dh; ++y)
        for (int x = 0; x < dw; ++x) {
            const uint8_t* p = &dst[(size_t(y) * dw + x) * 4];
            CHECK(p[0] == 10 * (2 * y) + 5);   // red: the average of rows 2y and 2y + 1 (row 0 at the top)
            CHECK(p[1] == 10 * (2 * x) + 5);   // green
            CHECK(p[2] == 9);                  // blue
            CHECK(p[3] == 255);                // alpha: always opaque
        }
    // A 16:9 source in a 4:3 block: full width, bars above and below, black and opaque.
    REQUIRE(box->plan(16, 9, 8, 6));
    CHECK(box->image_width() == 8);
    CHECK(box->image_height() == 5);   // 8 * 9 / 16 = 4.5, rounded
    CHECK(box->image_y() == 0);
    std::vector<uint8_t> wide(16 * 9 * 4, 200), out(8 * 6 * 4, 7);
    box->draw(wide.data(), 16 * 4, btsio::PixelFormat{}, out.data());
    const uint8_t* bar = &out[size_t(5 * 8) * 4];  // the last row
    CHECK((bar[0] == 0 && bar[1] == 0 && bar[2] == 0 && bar[3] == 255));
    CHECK((out[0] == 200 && out[3] == 255));
    // A 5:4 source (1280 x 1024) in 4:3: full height, bars left and right.
    REQUIRE(box->plan(1280, 1024, 960, 720));
    CHECK(box->image_height() == 720);
    CHECK(box->image_width() == 900);
    CHECK(box->image_x() == 30);
    // 16-bit 565 pixels widen to 8 bits (31 -> 255), and a smaller source repeats pixels.
    const uint16_t px = uint16_t((31u << 11) | (0u << 5) | 16u);
    std::vector<uint8_t> small(2 * 2 * 2), big(4 * 3 * 4);
    for (int i = 0; i < 4; ++i) std::memcpy(&small[size_t(i) * 2], &px, 2);
    REQUIRE(box->plan(2, 2, 4, 3));
    box->draw(small.data(), 4, btsio::PixelFormat{2, 0xF800, 0x07E0, 0x001F}, big.data());
    const uint8_t* q = &big[(1 * 4 + 1) * 4];
    CHECK((q[0] == 255 && q[1] == 0 && q[2] == 131 && q[3] == 255));
    CHECK_FALSE(box->plan(0, 10, 4, 3));
    CHECK_FALSE(box->plan(5000, 10, 4, 3));
}

TEST_CASE("retail: the mod refuses a shared block whose areas lie outside it") {
    constexpr uint64_t kFrames = 2 * BTS_INPUT_PAGE_FRAMES;
    auto align64 = [](uint64_t v) { return (v + 63) / 64 * 64; };
    bts_shm_header h{};   // as core/src/engine.cpp lays it out
    h.input_offset = align64(sizeof(bts_shm_header));
    h.input_capacity = kFrames;
    h.pagegen_offset = align64(h.input_offset + kFrames * sizeof(bts_input_frame));
    h.trace_offset = align64(h.pagegen_offset + kFrames / BTS_INPUT_PAGE_FRAMES * 4);
    h.trace_capacity = kFrames;
    h.event_offset = align64(h.trace_offset + kFrames * sizeof(bts_trace_record));
    h.event_capacity = 1 << 20;
    h.total_size = h.event_offset + h.event_capacity;
    const uint64_t mapped = (h.total_size + 4095) / 4096 * 4096;
    auto contains = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };
    CHECK(btsio::shm_layout_error(h, mapped).empty());
    CHECK(btsio::shm_layout_error(h, h.total_size).empty());

    CHECK(contains(btsio::shm_layout_error(h, h.total_size - 1), "are mapped"));
    CHECK(contains(btsio::shm_layout_error(h, 16), "smaller than its header"));
    auto bad = [&](auto edit) {
        bts_shm_header b = h;
        edit(b);
        return btsio::shm_layout_error(b, mapped);
    };
    CHECK(contains(bad([](bts_shm_header& b) { b.trace_capacity = (b.total_size - b.trace_offset) / sizeof(bts_trace_record) + 1; }),
                   "trace area"));
    CHECK(contains(bad([](bts_shm_header& b) { b.event_capacity += 1; }), "event area"));
    CHECK(contains(bad([](bts_shm_header& b) { b.input_capacity = b.total_size; }), "input area"));
    CHECK(contains(bad([](bts_shm_header& b) { b.pagegen_offset = b.total_size - 4; }), "page generations"));
    CHECK(contains(bad([](bts_shm_header& b) { b.pagegen_offset += 2; }), "page generations"));
    CHECK(contains(bad([](bts_shm_header& b) { b.input_offset = 0; }), "input area"));
    // Values that would wrap a 64-bit sum (or a 32-bit size_t) are refused, not wrapped.
    CHECK(contains(bad([](bts_shm_header& b) { b.trace_offset = ~0ull - 8; }), "trace area"));
    CHECK(contains(bad([](bts_shm_header& b) { b.event_capacity = ~0ull; }), "event area"));
    CHECK(contains(bad([](bts_shm_header& b) { b.input_capacity = ~0ull / 4; }), "input area"));
}
