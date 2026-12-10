// The btstudio CLI as a child process against the fake engine: every command's JSON object, the exit codes, a REPL
// session whose edits re-simulate and whose undo gives the first trace back, and snapshots (how each run started, the
// states held, the re-check from frame 0). On Windows also the retail commands against the fake player
// (bts_fake_player as Player.exe of a synthetic game copy).
#include "common.hpp"

#include <yyjson.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace {

struct Doc {
    std::shared_ptr<yyjson_doc> doc;
    yyjson_val* root() const { return yyjson_doc_get_root(doc.get()); }
    yyjson_val* operator[](const char* path) const { return yyjson_ptr_get(root(), path); }
    std::string str(const char* path) const {
        const char* s = yyjson_get_str((*this)[path]);
        return s ? s : "";
    }
    double num(const char* path) const { return yyjson_get_num((*this)[path]); }
    bool ok() const { return yyjson_get_bool((*this)["/ok"]); }
};

struct Run {
    int exit = -1;
    std::vector<Doc> out;  // one JSON object per stdout line
};

std::string shell_quote(const std::string& s) {
#ifdef _WIN32
    return "\"" + s + "\"";
#else
    return "'" + s + "'";
#endif
}

// Runs btstudio --json with the fake engine and a settings directory of its own; input (if any) goes to stdin.
Run cli(const std::vector<std::string>& args, const std::string& input = {}) {
    std::string cmd = shell_quote(BTS_CLI) + " --json --config-dir " + shell_quote(u8(test_dir() / "cli-config")) + " --engine " +
                      shell_quote(BTS_FAKE_ENGINE);
    for (const auto& a : args) cmd += " " + shell_quote(a);
    if (!input.empty()) {
        std::string in = u8(test_dir() / "cli-input.txt");
        std::ofstream(in, std::ios::binary) << input;
        cmd += " < " + shell_quote(in);
    }
#ifdef _WIN32
    FILE* p = _popen(("\"" + cmd + "\"").c_str(), "rb");  // cmd /c strips the outer quotes
#else
    FILE* p = popen(cmd.c_str(), "r");
#endif
    REQUIRE(p);
    std::string text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, p)) > 0;) text.append(buf, n);
    Run r;
#ifdef _WIN32
    r.exit = _pclose(p);
#else
    int st = pclose(p);
    r.exit = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
    for (size_t start = 0, end; (end = text.find('\n', start)) != std::string::npos; start = end + 1) {
        yyjson_doc* d = yyjson_read(text.data() + start, end - start, 0);
        REQUIRE_MESSAGE(d, text.substr(start, end - start));
        r.out.push_back({std::shared_ptr<yyjson_doc>(d, yyjson_doc_free)});
    }
    return r;
}

// One JSON object and its exit code.
Doc one(const std::vector<std::string>& args, int exit) {
    Run r = cli(args);
    REQUIRE(r.out.size() == 1);
    CHECK_MESSAGE(r.exit == exit, args[0]);
    return r.out[0];
}

// A record held from frame 10 on; LevelFinish comes when the fake ball passes z = 150.
std::string make_tas(const char* name, double rate, uint32_t keys) {
    bts_project* p = nullptr;
    REQUIRE_OK(bts_project_new(&p));
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, name, 1, 3000, rate, &r));
    REQUIRE_OK(bts_edit_set_keys(p, r, 10, 2990, keys, keys));
    std::string path = u8(test_dir() / (std::string(name) + ".tas"));
    REQUIRE_OK(bts_record_export_tas(p, r, path.c_str()));
    bts_project_close(p);
    return path;
}

std::string hash_in_process(const std::string& tas) {
    bts_project* p = nullptr;
    REQUIRE_OK(bts_project_new(&p));
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_import_tas(p, tas.c_str(), 1, &r));
    bts_session_options o{sizeof o};
    o.engine_path = BTS_FAKE_ENGINE;
    o.spare = -1;
    bts_session* s = nullptr;
    REQUIRE_OK(bts_session_open(p, &o, &s));
    REQUIRE_OK(bts_session_simulate(s, r, BTS_PRIORITY_EDITING, 0));
    bts_notice n[16];
    int32_t c = 0;
    do {
        bts_session_wait(s, 50);
        REQUIRE_OK(bts_session_poll(s, n, 16, &c));
    } while (bts_session_busy(s));
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_get(s, r, &t));
    bts_trace_info i{};
    REQUIRE_OK(bts_trace_info_get(t, &i));
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(i.trace_hash));
    bts_session_close(s);
    bts_project_close(p);
    return buf;
}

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
}  // namespace

TEST_SUITE("cli") {

TEST_CASE("one-shot commands print one JSON object and exit with the documented codes") {
    std::string a = make_tas("cli_a", 132, BTS_KEY_UP);
    std::string b = make_tas("cli_b", 264, BTS_KEY_UP | BTS_KEY_RIGHT);

    Doc info = one({"info", a}, 0);
    CHECK(info.ok());
    CHECK(info.num("/result/frames") == 3000);
    CHECK(info.num("/result/rates/0/rate") == 132);
    CHECK(info.str("/result/keys/0/key") == "up");
    CHECK(info.num("/result/keys/0/frames") == 2990);
    CHECK(info.num("/result/keys/0/first") == 10);

    Doc sim = one({"sim", a, "--level", "1"}, 0);
    CHECK(sim.str("/result/state") == "complete");
    CHECK(sim.str("/result/end_reason") == "finish");
    CHECK(sim.num("/result/finish_frame") == sim.num("/result/frames"));
    CHECK(sim.str("/result/trace_hash") == hash_in_process(a));
    // The HS parts: what the box holds (level 1's bonus 100), the small balls in flight (the fake engine's count is
    // frame % 7), and the sum the game counts at the level end.
    CHECK(sim.num("/result/hs_collected") ==
          sim.num("/result/points") + sim.num("/result/lives") * sim.num("/result/life_bonus") + 100);
    CHECK(sim.num("/result/followers") == double((int64_t(sim.num("/result/frames")) - 1) % 7));
    CHECK(sim.num("/result/followers") > 0);
    CHECK(sim.num("/result/hs_pending") == 20 * sim.num("/result/followers"));
    CHECK(sim.num("/result/hs_headless") == sim.num("/result/hs_collected") + sim.num("/result/hs_pending"));

    Doc trace = one({"trace", a, "--level", "1", "--fields", "pos,speed", "--from", "10", "--to", "20", "--every", "5"}, 0);
    CHECK(trace.num("/result/row_count") == 2);
    CHECK(yyjson_arr_size(trace["/result/fields"]) == 5);  // frame, pos.x, pos.y, pos.z, speed
    CHECK(trace.num("/result/rows/1/0") == 15);

    std::string raw = u8(test_dir() / "cli_a.raw");
    Doc raw_trace = one({"trace", a, "--level", "1", "--raw", raw, "--from", "10", "--to", "20", "--every", "5"}, 0);
    CHECK(raw_trace.num("/result/row_count") == 2);
    std::ifstream rf(raw, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(rf)), std::istreambuf_iterator<char>());
    REQUIRE(bytes.size() == 2 * sizeof(bts_trace_record));
    bts_trace_record rec;
    std::memcpy(&rec, bytes.data() + sizeof rec, sizeof rec);
    CHECK(rec.frame == 15);

    Doc events = one({"events", a, "--level", "1"}, 0);
    yyjson_val* list = events["/result/events"];
    CHECK(std::string(yyjson_get_str(yyjson_obj_get(yyjson_arr_get_last(list), "kind"))) == "level_finish");

    // -o leaves the input alone; without it the input is rewritten.
    std::string out = u8(test_dir() / "cli_edited.tas");
    Doc edit = one({"edit", a, "--set-keys", "0:10", "right=1", "--delete", "2900:", "-o", out}, 0);
    CHECK(edit.num("/result/frames_after") == 2900);
    CHECK(one({"info", a}, 0).num("/result/frames") == 3000);
    CHECK(one({"info", out}, 0).num("/result/keys/3/frames") == 10);
    one({"edit", out, "--insert", "0:100"}, 0);
    CHECK(one({"info", out}, 0).num("/result/frames") == 3000);

    std::string curve = u8(test_dir() / "cli_curve.csv");
    Doc cmp = one({"compare", a, b, "--level", "1", "--splits", "--delta-curve", curve}, 0);
    CHECK(cmp.str("/result/reference/record") == "cli_a");
    CHECK(cmp.str("/result/other/record") == "cli_b");
    CHECK(cmp.str("/result/splits/0/kind") == "sector");
    std::string header;
    std::getline(std::ifstream(curve), header);
    CHECK(header == "frame,s,time_ms,dt_ms,lateral,speed_diff,gap,diverged");

    std::string png = u8(test_dir() / "cli_map.png");
    one({"map", a, "--level", "1", "--png", png, "--colour", "speed"}, 0);
    char sig[4] = {};
    std::ifstream(png, std::ios::binary).read(sig, 4);
    CHECK(std::string(sig + 1, 3) == "PNG");

    CHECK(one({"render", a}, 3).str("/error/code") == "not_available");
    CHECK(one({"retail", "play", a}, 2).str("/error/code") == "usage");  // no --level
    // The paced options a batch run would ignore are refused before the game copy is looked at.
    const std::string pics = u8(test_dir() / "cli_pics");
    for (const auto& [option, value] : {std::pair<std::string, std::string>{"--size", "960x720"}, {"--pause-ms", "300"},
                                        {"--pictures", pics}})
        CHECK(one({"retail", "play", a, "--level", "1", option, value}, 2).str("/error/message").find(option + " needs") == 0);
    CHECK(one({"retail", "play", a, "--level", "1", "--draw-all", "--pause-ms", "300"}, 2).str("/error/code") == "usage");
    CHECK(one({"retail", "bogus"}, 2).str("/error/code") == "usage");
    CHECK(one({"sim", a}, 2).str("/error/code") == "usage");  // no --level
    CHECK(one({"sim", a, "--level", "1", "--bogus"}, 2).str("/error/code") == "usage");
    CHECK(one({"sim", u8(test_dir() / "missing.tas"), "--level", "1"}, 1).str("/error/code") == "BTS_E_NOT_FOUND");
    CHECK(one({"trace", a, "--level", "1", "--fields", "speed", "--from", "5", "--to", "3"}, 2).str("/error/code") == "usage");
    Run none = cli({});  // --json and no command: still one object
    REQUIRE(none.out.size() == 1);
    CHECK(none.exit == 2);
}

TEST_CASE("quirk options set the record's quirks; the summary names them") {
    std::string a = make_tas("cli_quirks", 132, BTS_KEY_UP);
    Doc list = one({"quirks"}, 0);
    CHECK(list.str("/result/quirks/0/id") == "legacy_edit");
    Doc plain = one({"sim", a, "--level", "1"}, 0);
    CHECK(yyjson_get_bool(plain["/result/quirks/extra_x87"]));
    CHECK(plain.num("/result/quirks/screen_modes") == 18);
    Doc rows = one({"sim", a, "--level", "1", "--screen-modes", "5", "--extra-x87", "off"}, 0);
    CHECK(rows.num("/result/quirks/screen_modes") == 5);
    CHECK_FALSE(yyjson_get_bool(rows["/result/quirks/extra_x87"]));
    CHECK(rows.str("/result/trace_hash") != plain.str("/result/trace_hash"));
    CHECK(one({"sim", a, "--level", "1", "--extra-x87", "maybe"}, 2).str("/error/code") == "usage");
    CHECK(one({"sim", a, "--level", "1", "--crt-seed", "off"}, 2).str("/error/code") == "usage");  // locked
    CHECK(one({"sim", a, "--level", "1", "--screen-modes", "0"}, 1).str("/error/code") == "BTS_E_ARG");
}

TEST_CASE("an engine that cannot start fails the command with the run's summary") {
    std::string a = make_tas("cli_fail", 132, BTS_KEY_UP);
    Doc d = one({"sim", a, "--level", "1", "--engine", u8(test_dir() / "no-such-engine.exe")}, 1);
    CHECK_FALSE(d.ok());
    CHECK(d.str("/error/code") == "BTS_E_ENGINE");
    CHECK(d.str("/result/state") == "failed");
}

// The files the x87-soft game folder check requires, with made-up contents.
fs::path cli_game() {
    fs::path game = test_dir() / "cli-game";
    for (const char* f : {"base.cmo", "Database.tdb", "Gameplay.nmo", "Menu.nmo", "Sound.nmo", "Language.nmo", "Balls.nmo",
                          "Levelinit.nmo", "Camera.nmo", "AnimTrafo.nmo", "MenuLevel.nmo", "Musicfiles.nmo", "PH/P_Box.nmo"}) {
        fs::path p = std::string(f).find(".nmo") != std::string::npos ? game / "3D Entities" / f : game / f;
        fs::create_directories(p.parent_path());
        std::ofstream(p) << "x";
    }
    return game;
}

void set_env(const char* name, const char* value) {  // value nullptr: unset
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

TEST_CASE("check exits 0 only when the x87soft backend can run") {
    Doc ok = one({"check", "--game-root", u8(cli_game())}, 0);
    CHECK(yyjson_get_bool(ok["/result/backends/x87soft/usable"]));
    CHECK(ok.str("/result/backends/x87soft/engine/source") == "option");
    // A folder with nothing in it: the missing files. The engine resolves (--engine), so the message names only the
    // game folder.
    fs::create_directories(test_dir() / "cli-empty-game");
    Doc bad = one({"check", "--game-root", u8(test_dir() / "cli-empty-game")}, 1);
    CHECK(bad.str("/error/code") == "not_ready");
    CHECK(bad.str("/result/backends/x87soft/problems/0").find("base.cmo missing") != std::string::npos);
    CHECK(bad.str("/error/message") == "not usable: x87soft (set it with btstudio settings game_root.x87soft DIR)");
    // A folder that is not there: said so, once.
    Doc none = one({"check", "--game-root", u8(test_dir() / "cli-no-game")}, 1);
    CHECK(none.str("/result/backends/x87soft/problems/0").find("does not exist") != std::string::npos);
    CHECK(none.str("/result/backends/x87soft/game_check_error").find("does not exist") != std::string::npos);
    CHECK(none.str("/error/message").find("engine.") == std::string::npos);
}

TEST_CASE("check: the render probe gets --game-root, and --timeout bounds a probe") {
    std::string game = u8(cli_game());
    REQUIRE(cli({"settings", "engine.render", BTS_FAKE_ENGINE}).exit == 0);
    // No game_root.x87soft setting: the render probe runs only on the folder given.
    Doc ok = one({"check", "--probe", "--game-root", game}, 0);
    CHECK(ok.str("/result/backends/x87soft/probe/state") == "ok");
    CHECK(ok.str("/result/render/probe/state") == "ok");

    // An engine that never says HELLO (the core's own load timeout is 120 s).
    set_env("BTS_FAKE_NO_HELLO", "1");
    auto start = std::chrono::steady_clock::now();
    Doc late = one({"check", "--probe", "--timeout", "1", "--game-root", game}, 1);
    std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
    set_env("BTS_FAKE_NO_HELLO", nullptr);
    CHECK(took.count() < 30);
    CHECK(late.str("/result/backends/x87soft/probe/state") == "cancelled");
    CHECK(late.str("/result/backends/x87soft/probe/error").find("--timeout 1 s") != std::string::npos);
    CHECK(late.str("/result/render/probe/state") == "cancelled");
    CHECK(late.str("/error/message") == "not usable: x87soft (its probe failed: see backends.x87soft.probe)");
    REQUIRE(cli({"settings", "--unset", "engine.render"}).exit == 0);
}

TEST_CASE("the REPL keeps the project, the session and the undo history") {
    std::string a = make_tas("cli_repl", 132, BTS_KEY_UP);
    Run r = cli({"repl"}, "open " + shell_quote(a) + " --level 1\n"
                          "sim\n"
                          "edit --set-keys 50:80 right=1\n"
                          "wait\n"
                          "seek 60\n"
                          "undo\n"
                          "wait cli_repl\n"
                          "nonsense\n"
                          "quit\n"
                          "sim\n");
    CHECK(r.exit == 0);
    REQUIRE(r.out.size() == 9);  // the ready object, then one per command up to quit
    const char* names[] = {"repl", "open", "sim", "edit", "wait", "seek", "undo", "wait", "nonsense"};
    for (size_t i = 0; i < 9; ++i) CHECK(r.out[i].str("/command") == names[i]);
    for (size_t i = 0; i < 8; ++i) CHECK_MESSAGE(r.out[i].ok(), names[i]);
    CHECK(r.out[8].str("/error/code") == "usage");

    std::string first = r.out[2].str("/result/trace_hash");
    std::string edited = r.out[4].str("/result/records/0/trace_hash");
    CHECK(edited != first);  // the edit behind the finish re-simulated the record
    CHECK(r.out[5].num("/result/values/key.right") == 1);
    CHECK(r.out[6].str("/result/undone") == "edit");
    CHECK(r.out[7].str("/result/records/0/trace_hash") == first);
    CHECK(r.out[7].num("/result/records/0/determinism_errors") == 0);
}

// ---- snapshots ---------------------------------------------------------------------------------------------------

namespace {

// The fake engine with more knobs for the CLI's sessions (BTS_FAKE_ENGINE_ARGS), unset again at the end of a scope.
struct FakeKnobs {
    explicit FakeKnobs(const char* knobs) { set_env("BTS_FAKE_ENGINE_ARGS", knobs); }
    ~FakeKnobs() { set_env("BTS_FAKE_ENGINE_ARGS", nullptr); }
};

// The REPL's replies in order.
struct Replies {
    Run run;
    explicit Replies(Run r) : run(std::move(r)) {}
    const Doc& at(size_t i) const { return run.out.at(i); }
};

// The trace hash and frames of a fresh one-shot run of `tas` without snapshots.
std::pair<std::string, double> fresh(const std::string& tas) {
    Doc d = one({"sim", tas, "--level", "1", "--snapshots", "off"}, 0);
    CHECK(d["/result/run_start"] == nullptr);
    return {d.str("/result/trace_hash"), d.num("/result/frames")};
}

// `tas` with keys set on frames [first, first + count) by the CLI's own edit, written to `out`.
std::string edited(const std::string& tas, const std::string& range, const std::string& keys, const std::string& out) {
    std::string path = u8(test_dir() / out);
    one({"edit", tas, "--set-keys", range, keys, "-o", path}, 0);
    return path;
}

}  // namespace

TEST_CASE("snapshots: wait, status and states say how a run started; verify re-checks from frame 0") {
    std::string a = make_tas("cli_ss", 132, BTS_KEY_UP);  // LevelFinish at about frame 325; a state every 66 frames
    Replies r(cli({"repl", "--snapshots", "0.5"}, "open " + shell_quote(a) + " --level 1\n"
                                                    "sim\n"
                                                    "status\n"
                                                    "edit --set-keys 250:280 right=1\n"
                                                    "wait\n"
                                                    "states\n"
                                                    "verify\n"
                                                    "status\n"
                                                    "edit --set-keys 30:40 left=1\n"
                                                    "wait\n"
                                                    "states\n"));
    CHECK(r.run.exit == 0);
    REQUIRE(r.run.out.size() == 12);
    const char* names[] = {"repl", "open", "sim", "status", "edit", "wait", "states", "verify", "status", "edit", "wait",
                           "states"};
    for (size_t i = 0; i < 12; ++i) {
        CHECK(r.at(i).str("/command") == names[i]);
        CHECK_MESSAGE(r.at(i).ok(), names[i]);
    }
    // The first run: from frame 0, the record's first in the session; the states it keeps.
    const Doc& sim = r.at(2);
    CHECK(sim.num("/result/run_start/from_frame") == 0);
    CHECK_FALSE(yyjson_get_bool(sim["/result/run_start/from_snapshot"]));
    CHECK(yyjson_is_null(sim["/result/run_start/restore_ms"]));
    CHECK(sim.str("/result/run_start/reason") == "first_run");
    CHECK(yyjson_get_bool(sim["/result/snapshots/enabled"]));
    CHECK(sim.num("/result/snapshots/states") >= 3);
    CHECK(sim.num("/result/snapshots/oldest_frame") > 0);
    CHECK(sim.num("/result/snapshots/bytes") == sim.num("/result/snapshots/states") * 102400);
    CHECK(sim.str("/result/snapshots/check") == "none");
    CHECK_FALSE(yyjson_get_bool(r.at(3)["/result/busy"]));
    CHECK(r.at(3).str("/result/records/0/run_start/reason") == "first_run");

    // An edit behind the playhead continues from the newest state at or before it.
    const Doc& wait = r.at(5);
    const double from = wait.num("/result/records/0/run_start/from_frame");
    CHECK(yyjson_get_bool(wait["/result/records/0/run_start/from_snapshot"]));
    CHECK(from > 180);
    CHECK(from <= 250);
    CHECK(wait.num("/result/records/0/run_start/restore_ms") == doctest::Approx(1.5));  // the fake's restore time
    CHECK(yyjson_is_null(wait["/result/records/0/run_start/reason"]));
    CHECK(wait.num("/result/records/0/snapshots/restores") == 1);
    CHECK(wait.num("/result/records/0/snapshots/last_restore_frame") == from);
    CHECK(wait.num("/result/records/0/determinism_errors") == 0);
    // The continued run equals a fresh run of the edited record from frame 0, without snapshots.
    auto [hash, frames] = fresh(edited(a, "250:280", "right=1", "cli_ss_e1.tas"));
    CHECK(wait.str("/result/records/0/trace_hash") == hash);
    CHECK(wait.num("/result/records/0/frames") == frames);

    const Doc& states = r.at(6);
    CHECK(states.str("/result/record") == "cli_ss");
    CHECK(states.num("/result/interval_s") == doctest::Approx(0.5));
    CHECK(states.num("/result/states") >= 3);
    CHECK(states.num("/result/restores") == 1);
    CHECK(states.num("/result/run_start/from_frame") == from);

    const Doc& verify = r.at(7);
    CHECK(verify.str("/result/check") == "passed");
    CHECK(yyjson_is_null(verify["/result/difference"]));
    CHECK(verify.str("/result/trace_hash") == hash);
    CHECK(verify.str("/result/snapshots/check") == "passed");
    CHECK(r.at(8).str("/result/records/0/snapshots/check") == "passed");

    // An edit before the first state: played again from frame 0, and why.
    const Doc& again = r.at(10);
    CHECK(again.num("/result/records/0/run_start/from_frame") == 0);
    CHECK(again.str("/result/records/0/run_start/reason") == "no_state");
    CHECK(again.str("/result/records/0/run_start/reason_text") == "no snapshot at or before frame 30");
    CHECK(r.at(11).str("/result/run_start/reason") == "no_state");
}

TEST_CASE("snapshots: on by default in the REPL, states and verify; another one-shot command keeps none without the "
          "option; bad values are usage errors") {
    std::string a = make_tas("cli_ss_off", 132, BTS_KEY_UP);
    // No option, no setting. A one-shot sim plays the record once: no snapshots, the run summary as before.
    Doc plain = one({"sim", a, "--level", "1"}, 0);
    CHECK(plain["/result/run_start"] == nullptr);
    CHECK(plain["/result/snapshots"] == nullptr);
    // states, verify and the REPL follow the default: on, a state every 2 s of game time.
    Doc held = one({"states", a, "--level", "1"}, 0);
    CHECK(held.num("/result/interval_s") == 2);
    CHECK(held.num("/result/states") == 1);
    CHECK(one({"verify", a, "--level", "1"}, 0).str("/result/check") == "passed");
    Replies r(cli({"repl"}, "open " + shell_quote(a) + " --level 1\nsim\n"));
    REQUIRE(r.run.out.size() == 3);
    CHECK(r.at(2).str("/result/run_start/reason") == "first_run");
    CHECK(yyjson_get_bool(r.at(2)["/result/snapshots/enabled"]));
    // The setting off: states holds none, and verify has nothing to check against.
    REQUIRE(cli({"settings", "snapshots", "off"}).exit == 0);
    Doc none = one({"states", a, "--level", "1"}, 0);
    CHECK(yyjson_is_null(none["/result/interval_s"]));
    CHECK(none.num("/result/states") == 0);
    Doc no = one({"verify", a, "--level", "1"}, 1);
    CHECK(no.str("/error/code") == "BTS_E_UNSUPPORTED");
    CHECK(no.str("/error/message").find("--snapshots on") != std::string::npos);
    // The settings on and empty: as no setting. A number the core does not take (1e9 and up): off.
    for (const char* value : {"on", ""}) {
        REQUIRE(cli({"settings", "snapshots", value}).exit == 0);
        CHECK(one({"states", a, "--level", "1"}, 0).num("/result/interval_s") == 2);
        CHECK(one({"sim", a, "--level", "1"}, 0)["/result/run_start"] == nullptr);
    }
    REQUIRE(cli({"settings", "snapshots", "1e9"}).exit == 0);
    CHECK(yyjson_is_null(one({"states", a, "--level", "1"}, 0)["/result/interval_s"]));
    REQUIRE(cli({"settings", "--unset", "snapshots"}).exit == 0);
    // A REPL line that changes a setting the session read leaves the session alone and says so; the commands keep
    // reporting what the session does. `restart` closes it, and the next run follows the settings.
    Replies changed(cli({"repl"}, "open " + shell_quote(a) + " --level 1\nsim\nsettings pool_size 2\nstates\n"
                                  "settings snapshots off\nstates\nsim\nrestart\nsim\n"
                                  "settings --unset snapshots\nrestart\nsim\n"));
    REQUIRE(changed.run.out.size() == 13);
    CHECK(changed.at(2).str("/result/run_start/reason") == "first_run");
    CHECK(changed.at(3).str("/result/note").find("when the engines restart") != std::string::npos);
    CHECK(changed.at(4).num("/result/states") == 1);
    CHECK(changed.at(5).str("/result/note").find("when the engines restart") != std::string::npos);
    CHECK(changed.at(6).num("/result/states") == 1);
    CHECK(changed.at(6).num("/result/interval_s") == 2);
    CHECK(yyjson_get_bool(changed.at(7)["/result/snapshots/enabled"]));
    CHECK(yyjson_get_bool(changed.at(8)["/result/closed"]));
    CHECK(changed.at(9)["/result/run_start"] == nullptr);
    CHECK(changed.at(10).str("/result/note").find("when the engines restart") != std::string::npos);
    CHECK(yyjson_get_bool(changed.at(12)["/result/snapshots/enabled"]));
    CHECK(one({"settings", "--unset", "pool_size"}, 0)["/result/note"] == nullptr);  // one-shot: no session to keep
    // A line that changes nothing a session reads has no note: a snapshot setting that --snapshots overrides, and
    // an engine setting left as it is.
    Replies kept(cli({"repl", "--snapshots", "0.5"}, "open " + shell_quote(a) + " --level 1\nsim\n"
                                                      "settings snapshots 7\nsettings --unset snapshots\n"
                                                      "settings --unset pool_size\nstates\n"
                                                      "settings pool_size 3\nsettings pool_size 0\n"
                                                      "settings engine.phys2002 none\n"));
    REQUIRE(kept.run.out.size() == 10);
    CHECK(kept.at(3)["/result/note"] == nullptr);
    CHECK(kept.at(5)["/result/note"] == nullptr);
    CHECK(kept.at(6).num("/result/states") >= 3);
    // A value put back to what the session read (0 is the automatic count it started with) waits for nothing, and
    // neither does a row of the backend the session does not run.
    CHECK(kept.at(7)["/result/note"] != nullptr);
    CHECK(kept.at(8)["/result/note"] == nullptr);
    CHECK(kept.at(9)["/result/note"] == nullptr);
    REQUIRE(cli({"settings", "--unset", "pool_size"}).exit == 0);
    REQUIRE(cli({"settings", "--unset", "engine.phys2002"}).exit == 0);
    CHECK(one({"settings", "--unset", "snapshots", "pool_size", "3"}, 2).str("/error/code") == "usage");
    REQUIRE(cli({"settings", "--unset", "snapshots"}).exit == 0);

    Doc on = one({"sim", a, "--level", "1", "--snapshots", "on"}, 0);
    CHECK(on.str("/result/run_start/reason") == "first_run");
    CHECK(yyjson_get_bool(on["/result/snapshots/enabled"]));
    Doc st = one({"states", a, "--level", "1", "--snapshots", "on"}, 0);
    CHECK(st.num("/result/interval_s") == 2);
    CHECK(st.num("/result/states") == 1);  // 325 frames at 132 per second: one state at 2 s of game time
    REQUIRE(yyjson_arr_size(st["/result/frames"]) == 1);  // its frame, as bts_session_snapshot_frames lists it
    CHECK(double(yyjson_get_sint(yyjson_arr_get(st["/result/frames"], 0))) == st.num("/result/oldest_frame"));
    // One-shot verify: the record is simulated, then played again from frame 0 on a fresh engine.
    Doc v = one({"verify", a, "--level", "1", "--snapshots", "on"}, 0);
    CHECK(v.str("/result/check") == "passed");
    CHECK(v.str("/result/trace_hash") == plain.str("/result/trace_hash"));

    // A smaller budget keeps fewer states.
    Doc many = one({"states", a, "--level", "1", "--snapshots", "0.1"}, 0);
    Doc few = one({"states", a, "--level", "1", "--snapshots", "0.1", "--snapshot-budget", "1"}, 0);
    CHECK(many.num("/result/states") > 10);
    CHECK(few.num("/result/states") < many.num("/result/states"));
    CHECK(few.num("/result/bytes") <= 1 << 20);

    // The setting gives states its interval, and a one-shot sim still keeps none without the option; --snapshots off
    // wins over the setting.
    REQUIRE(cli({"settings", "snapshots", "0.5"}).exit == 0);
    CHECK(one({"sim", a, "--level", "1"}, 0)["/result/run_start"] == nullptr);
    CHECK(one({"states", a, "--level", "1"}, 0).num("/result/interval_s") == doctest::Approx(0.5));
    CHECK(yyjson_is_null(one({"states", a, "--level", "1", "--snapshots", "off"}, 0)["/result/interval_s"]));
    REQUIRE(cli({"settings", "--unset", "snapshots"}).exit == 0);

    // Release 1.0's spellings still work: the option, the setting by name, and a settings file that holds the old key
    // (the key's name now wins where the file holds both).
    CHECK(one({"states", a, "--level", "1", "--savestates", "0.1", "--savestate-budget", "1"}, 0).num("/result/states") ==
          few.num("/result/states"));
    REQUIRE(cli({"settings", "savestates", "0.5"}).exit == 0);
    CHECK(one({"settings", "snapshots"}, 0).str("/result/values/snapshots") == "0.5");
    const fs::path file = test_dir() / "cli-config" / "settings.json";
    const std::string before = slurp(file);
    touch(file, "{\"savestates\": \"0.25\", \"savestate_budget_mb\": \"7\"}\n");
    CHECK(one({"states", a, "--level", "1"}, 0).num("/result/interval_s") == doctest::Approx(0.25));
    CHECK(one({"settings", "snapshot_budget_mb"}, 0).str("/result/values/snapshot_budget_mb") == "7");
    touch(file, "{\"savestates\": \"0.25\", \"snapshots\": \"off\"}\n");
    CHECK(yyjson_is_null(one({"states", a, "--level", "1"}, 0)["/result/interval_s"]));
    touch(file, before);
    REQUIRE(cli({"settings", "--unset", "snapshots"}).exit == 0);

    for (auto bad : std::vector<std::vector<std::string>>{{"--snapshots", "0"}, {"--snapshots", "maybe"},
                                                          {"--snapshots", "-2"}, {"--snapshot-budget", "0"},
                                                          {"--snapshot-budget", "1.5"}}) {
        std::vector<std::string> args = {"sim", a, "--level", "1"};
        args.insert(args.end(), bad.begin(), bad.end());
        std::string what = bad[0] + " " + bad[1];
        CHECK_MESSAGE(one(args, 2).str("/error/code") == "usage", what);
    }
    CHECK(one({"help"}, 0).str("/result").find("--snapshots off|on|SECONDS") != std::string::npos);
    Run states_repl = cli({"status"});
    CHECK(states_repl.exit == 2);  // status reports a REPL's runs
}

TEST_CASE("engines: the REPL lists what its session runs with and its engine processes") {
    std::string a = make_tas("cli_engines", 132, BTS_KEY_UP);
    Replies r(cli({"repl"}, "open " + shell_quote(a) + " --level 1\nengines\nsim\nengines\nrestart\nengines\n"));
    REQUIRE(r.run.out.size() == 7);
    for (size_t i = 0; i < 7; ++i) CHECK(r.at(i).ok());
    // No session yet: nothing is started to answer.
    CHECK(yyjson_is_null(r.at(2)["/result/session"]));
    CHECK(yyjson_arr_size(r.at(2)["/result/engines"]) == 0);
    // After a run: the session, and the record's engine waiting with its snapshot.
    const Doc& e = r.at(4);
    CHECK(e.str("/result/session/backend") == "x87soft");
    CHECK(e.str("/result/session/engine").find("bts_fake_engine") != std::string::npos);
    CHECK(e.num("/result/session/pool_size") >= 1);
    CHECK(e.num("/result/session/snapshots/interval_s") == 2);
    REQUIRE(yyjson_arr_size(e["/result/engines"]) >= 1);
    CHECK(e.str("/result/engines/0/role") == "home");
    CHECK(e.str("/result/engines/0/activity") == "waiting");
    CHECK(e.str("/result/engines/0/record") == "cli_engines");
    CHECK(e.num("/result/engines/0/states") == 1);
    CHECK(e.num("/result/engines/0/pid") > 0);
    CHECK(yyjson_is_null(e["/result/engines/0/frame"]));
    CHECK(yyjson_is_null(r.at(6)["/result/session"]));
    CHECK(one({"engines"}, 2).str("/error/code") == "usage");  // the REPL's own command
}

TEST_CASE("snapshots: a refused or lost restore replays from frame 0, and wait says why") {
    std::string a = make_tas("cli_ss_refused", 132, BTS_KEY_UP);
    std::string script = "open " + shell_quote(a) + " --level 1\nsim\nedit --set-keys 250:280 right=1\nwait\n"
                         "edit --set-keys 200:210 left=1\nwait\n";
    auto [hash, frames] = fresh(edited(edited(a, "250:280", "right=1", "cli_ss_r1.tas"), "200:210", "left=1", "cli_ss_r2.tas"));
    {
        FakeKnobs knobs("--refuse-restore 1");
        Replies r(cli({"repl", "--snapshots", "0.5"}, script));
        REQUIRE(r.run.out.size() == 7);
        for (size_t i = 0; i < 7; ++i) CHECK(r.at(i).ok());
        const Doc& w = r.at(4);
        CHECK(w.num("/result/records/0/run_start/from_frame") == 0);
        CHECK(w.str("/result/records/0/run_start/reason") == "refused");
        CHECK(w.str("/result/records/0/run_start/reason_text").rfind("the engine refused the restore: ", 0) == 0);
        CHECK(w.str("/result/records/0/notices/0/kind") == "restore_refused");
        CHECK(w.num("/result/records/0/snapshots/refusals") == 1);
        CHECK(yyjson_get_bool(w["/result/records/0/snapshots/enabled"]));  // a refusal keeps them on
        CHECK(r.at(6).str("/result/records/0/run_start/reason") == "refused");
        CHECK(r.at(6).str("/result/records/0/trace_hash") == hash);
    }
    {
        FakeKnobs knobs("--lose-restore 1");
        Replies r(cli({"repl", "--snapshots", "0.5"}, script));
        REQUIRE(r.run.out.size() == 7);
        const Doc& w = r.at(4);
        CHECK(w.str("/result/records/0/run_start/reason") == "lost");
        CHECK(w.str("/result/records/0/run_start/reason_text").rfind("the restore failed: ", 0) == 0);
        CHECK_FALSE(yyjson_get_bool(w["/result/records/0/snapshots/enabled"]));  // a lost restore turns them off
        // The next edit: snapshots are off for the record, and wait says so.
        const Doc& w2 = r.at(6);
        CHECK(w2.str("/result/records/0/run_start/reason") == "off");
        CHECK(w2.str("/result/records/0/run_start/reason_text").find("an earlier restore could not be put back") !=
              std::string::npos);
        CHECK(w2.str("/result/records/0/trace_hash") == hash);
    }
    {
        // The engine that held the states ends while idle (1 ms after its run; verify, a run from frame 0 on a fresh
        // engine slowed to 0.4 ms a frame, over 100 ms, lets the session see that it ended: the core looks at an idle
        // engine every 50 ms): the edit is played from frame 0 with no notice, and the reason names the engine, not a
        // missing state (the polls after its end see no states).
        FakeKnobs knobs("--die-idle-ms 1 --frame-sleep-us 400");
        std::string died = "open " + shell_quote(a) + " --level 1\nsim\nverify\nstatus\nedit --set-keys 250:280 right=1\n"
                           "wait\n";
        Replies r(cli({"repl", "--snapshots", "0.5"}, died));
        REQUIRE(r.run.out.size() == 7);
        for (size_t i = 0; i < 7; ++i) CHECK(r.at(i).ok());
        const Doc& w = r.at(6);
        CHECK(w.num("/result/records/0/run_start/from_frame") == 0);
        CHECK(w.str("/result/records/0/run_start/reason") == "no_engine");
        CHECK(yyjson_arr_size(w["/result/records/0/notices"]) == 0);
        CHECK(w.str("/result/records/0/trace_hash") == fresh(edited(a, "250:280", "right=1", "cli_ss_d1.tas")).first);
    }
}

TEST_CASE("snapshots: verify finds an engine that is wrong after a restore, and the record is played again") {
    std::string a = make_tas("cli_ss_wrong", 132, BTS_KEY_UP);
    FakeKnobs knobs("--wrong-after-restore 260");  // frames past the edit: only the check from frame 0 sees them
    Replies r(cli({"repl", "--snapshots", "0.5"}, "open " + shell_quote(a) + " --level 1\nsim\n"
                                                    "edit --set-keys 250:280 right=1\nwait\nverify\nstatus\n"));
    REQUIRE(r.run.out.size() == 7);
    CHECK(yyjson_get_bool(r.at(4)["/result/records/0/run_start/from_snapshot"]));
    const Doc& v = r.at(5);
    CHECK_FALSE(v.ok());
    CHECK(v.str("/error/code") == "mismatch");
    CHECK(v.str("/result/check") == "fault");
    CHECK(v.str("/result/difference/text").find("the check from frame 0") != std::string::npos);
    CHECK_FALSE(yyjson_get_bool(v["/result/snapshots/enabled"]));
    auto [hash, frames] = fresh(edited(a, "250:280", "right=1", "cli_ss_w1.tas"));
    CHECK(v.str("/result/trace_hash") == hash);  // the replay from frame 0
    const Doc& s = r.at(6);
    CHECK(s.str("/result/records/0/run_start/reason") == "fault");
    CHECK(s.str("/result/records/0/trace_hash") == hash);
}

#ifdef _WIN32
// ---- retail, against the fake player ----------------------------------------------------------------------------

namespace {

// A game copy as test_retail.cpp makes one: the fake player as Bin/Player.exe (and as BMLPlus.dll, for its version),
// Player.ini, BML.cfg, made-up 2002 DLLs (a wrong hash: a warning for play) and the game files; no mod.
fs::path retail_copy(const std::string& name, const std::string& knobs = "") {
    fs::path root = test_dir() / ("cli_retail_" + name);
    fs::remove_all(root);
    fs::create_directories(root / "Bin");
    fs::create_directories(root / "ModLoader" / "Mods");
    fs::create_directories(root / "BuildingBlocks");
    fs::copy_file(BTS_FAKE_PLAYER, root / "Bin" / "Player.exe");
    fs::copy_file(BTS_FAKE_PLAYER, root / "BuildingBlocks" / "BMLPlus.dll");
    touch(root / "Bin" / "Player.ini", "[Graphics]\nWidth=640\nHeight=480\nFullScreen=0\n[Game]\nSkipOpening=1\n");
    touch(root / "Bin" / "VxMath.dll");
    touch(root / "BuildingBlocks" / "physics_RT.dll");
    touch(root / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB Overclock 0\n}\n");
    for (const char* f : {"base.cmo", "Database.tdb", "3D Entities/Gameplay.nmo", "3D Entities/Menu.nmo",
                          "3D Entities/Sound.nmo", "3D Entities/Language.nmo", "3D Entities/Balls.nmo",
                          "3D Entities/Levelinit.nmo", "3D Entities/Camera.nmo", "3D Entities/AnimTrafo.nmo",
                          "3D Entities/MenuLevel.nmo", "3D Entities/Musicfiles.nmo", "3D Entities/PH/P_Box.nmo"})
        touch(root / f);
    touch(root / "Bin" / "fake_player.txt", knobs);
    return root;
}

std::string retail_mod() {
    fs::path p = test_dir() / "cli_retail_mod" / "BTStudioIO.bmodp";
    touch(p, "MZ test mod btsio-0314-0123abcd end");
    return u8(p);
}

// fake_player_seen.txt: "key value" lines, the last of a key wins.
std::map<std::string, std::string> seen(const fs::path& copy) {
    std::map<std::string, std::string> out;
    std::ifstream in(copy / "Bin" / "fake_player_seen.txt");
    for (std::string line; std::getline(in, line);)
        if (size_t sp = line.find(' '); sp != std::string::npos) out[line.substr(0, sp)] = line.substr(sp + 1);
    return out;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}  // namespace

TEST_CASE("retail check, install and uninstall: without --yes nothing changes") {
    fs::path copy = retail_copy("install");
    const std::string c = u8(copy), mod = retail_mod();
    const fs::path installed = copy / "ModLoader" / "Mods" / "BTStudioIO.bmodp";

    Doc check = one({"retail", "check", "--copy", c, "--mod", mod}, 1);
    CHECK(check.str("/error/code") == "not_ready");
    CHECK(check.str("/result/mod_state") == "missing");
    CHECK(check.str("/result/player_version") == "0.3.14+fake");
    CHECK(yyjson_get_bool(check["/result/bml_supported"]));
    CHECK(check.str("/result/mod/path") == mod);
    CHECK(has(check.str("/error/message"), "ModLoader/Mods/BTStudioIO.bmodp"));

    Doc plan = one({"retail", "install", "--copy", c, "--mod", mod}, 1);
    CHECK(plan.str("/error/code") == "confirm");
    CHECK(has(plan.str("/result/plan"), "(new file)"));
    CHECK_FALSE(yyjson_get_bool(plan["/result/changed"]));
    CHECK_FALSE(fs::exists(installed));
    Doc done = one({"retail", "install", "--copy", c, "--mod", mod, "--yes"}, 0);
    CHECK(yyjson_get_bool(done["/result/changed"]));
    CHECK(slurp(installed) == slurp(fs::path(mod)));
    CHECK_FALSE(yyjson_get_bool(one({"retail", "install", "--copy", c, "--mod", mod, "--yes"}, 0)["/result/changed"]));

    // Installed; the made-up 2002 DLLs are what is left (the copy check counts them, play only warns).
    check = one({"retail", "check", "--copy", c, "--mod", mod}, 1);
    CHECK(check.str("/result/mod_state") == "installed");
    CHECK(check.str("/result/mod_build") == "btsio-0314-0123abcd");
    CHECK(has(check.str("/error/message"), "physics_RT.dll"));
    CHECK_FALSE(has(check.str("/error/message"), "BTStudioIO"));

    Doc remove = one({"retail", "uninstall", "--copy", c}, 1);
    CHECK(remove.str("/error/code") == "confirm");
    CHECK(has(remove.str("/result/plan"), "btsio-0314-0123abcd"));
    CHECK(fs::exists(installed));
    CHECK(yyjson_get_bool(one({"retail", "uninstall", "--copy", c, "--yes"}, 0)["/result/changed"]));
    CHECK_FALSE(fs::exists(installed));
    CHECK(has(one({"retail", "uninstall", "--copy", c}, 1).str("/result/plan"), "not installed"));

    CHECK(one({"retail", "check", "--copy", c, "--yes"}, 2).str("/error/code") == "usage");
    CHECK(one({"retail", "install", "--copy", c, "--level", "1"}, 2).str("/error/code") == "usage");
    CHECK(one({"retail", "check", "--copy", u8(test_dir() / "cli_retail_none")}, 1).str("/error/code") == "BTS_E_NOT_FOUND");
}

TEST_CASE("retail play: the run, its files and --verify") {
    fs::path copy = retail_copy("play", "tail_frames 3\n");
    const std::string c = u8(copy), mod = retail_mod();
    one({"retail", "install", "--copy", c, "--mod", mod, "--yes"}, 0);
    std::string tas = make_tas("cli_retail", 264, BTS_KEY_UP);
    const std::string raw = u8(test_dir() / "cli_retail.raw"), text = u8(test_dir() / "cli_retail.txt"),
                      events = u8(test_dir() / "cli_retail_events.json");

    Doc d = one({"retail", "play", tas, "--level", "1", "--copy", c, "--mod", mod, "--raw", raw, "--trace-text", text,
                 "--events", events, "--verify", "--backend", "x87soft"}, 0);
    CHECK_MESSAGE(d.ok(), d.str("/error/message"));
    CHECK(d.str("/result/state") == "ended");
    CHECK(d.str("/result/end_reason") == "finish");
    const int64_t frames = int64_t(d.num("/result/frames"));
    CHECK(frames > 10);
    CHECK(d.num("/result/finish_frame") == frames);
    CHECK(d.num("/result/sr_tail_frames") == 3);
    CHECK(d.num("/result/sr_ms") > 0);
    CHECK(d.str("/result/trace_hash").size() == 16);
    CHECK(yyjson_get_bool(d["/result/cold_start"]));
    CHECK(yyjson_get_bool(d["/result/legacy_edit"]));
    CHECK(yyjson_is_null(d["/result/hs"]));  // the fake player reads no HS
    CHECK(has(d.str("/result/engine_build"), "BTStudioIO"));
    CHECK(d.str("/result/mod_build") == "btsio-0314-0123abcd");
    CHECK(d.num("/result/run_s") == 0.004);
    // The made-up DLLs and the missing level file: warnings, not a refusal (other levels' files are not named).
    CHECK(yyjson_arr_size(d["/result/copy_warnings"]) == 3);
    CHECK(has(d.str("/result/copy_warnings/2"), "Level_01.NMO"));
    CHECK(has(d.str("/result/copy_warnings/0") + d.str("/result/copy_warnings/1"), "physics_RT.dll"));

    // --raw: every record; --trace-text: SimTool's lines, n = frame + 1; --events: what btstudio events prints.
    CHECK(fs::file_size(raw) == uint64_t(frames) * sizeof(bts_trace_record));
    std::ifstream tf(text, std::ios::binary);
    std::string first, line;
    std::getline(tf, first);
    int64_t lines = 1;
    while (std::getline(tf, line)) ++lines;
    CHECK(lines == frames);  // the fake's ball exists in every frame
    CHECK(first.rfind("1 Ball_Wood 1 0 0 0 1 0 0 0 1 ", 0) == 0);
    CHECK(first.find('\r') == std::string::npos);
    std::string ev = slurp(events);
    yyjson_doc* evd = yyjson_read(ev.data(), ev.size(), 0);
    REQUIRE(evd);
    yyjson_val* list = yyjson_obj_get(yyjson_doc_get_root(evd), "events");
    CHECK(std::string(yyjson_get_str(yyjson_obj_get(yyjson_arr_get_last(list), "kind"))) == "level_finish");
    CHECK(yyjson_get_int(yyjson_obj_get(yyjson_arr_get_last(list), "n")) == frames);
    yyjson_doc_free(evd);

    // The headless run of the same record: the fake engine's LOAD carries the record's quirks, the game's its own
    // (the fake's ball height depends on them), so the ball differs from the first frame and the rest is reported.
    CHECK(d.str("/result/verify/backend") == "x87soft");
    CHECK(d.str("/result/verify/headless/state") == "complete");
    CHECK_FALSE(yyjson_get_bool(d["/result/verify/equal"]));
    CHECK(d.num("/result/verify/first_ball_difference") == 1);
    CHECK(d.num("/result/verify/frames_compared") == frames);
    CHECK(d.num("/result/verify/max_position_error") > 0);

    // The record's legacy edit reaches the game; its other quirks do not.
    one({"retail", "play", tas, "--level", "1", "--copy", c, "--mod", mod, "--legacy-edit", "off", "--extra-x87", "off"}, 0);
    CHECK(seen(copy)["load"] == "1 " + std::to_string(BTS_LOAD_ORIG_RANDOM | BTS_LOAD_EXTRA_X87 | BTS_LOAD_DEFAULT_MAT) +
                                    " -1 -1 -1 -1 0 -1 0 []");

    // Overclock on: refused before the game starts, with the copy check as the result.
    fs::remove(copy / "Bin" / "fake_player_seen.txt");
    touch(copy / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB Overclock 1\n}\n");
    Doc oc = one({"retail", "play", tas, "--level", "1", "--copy", c, "--mod", mod}, 1);
    CHECK(oc.str("/error/code") == "BTS_E_NOT_READY");
    CHECK(has(oc.str("/error/message"), "Overclock"));
    CHECK(oc.str("/result/copy") == c);
    CHECK_FALSE(fs::exists(copy / "Bin" / "fake_player_seen.txt"));
    touch(copy / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB Overclock 0\n}\n");

    // A game that crashes: the command fails, the result holds the frames played and the files are written.
    touch(copy / "Bin" / "fake_player.txt", "crash_at 50\n");
    Doc crash = one({"retail", "play", tas, "--level", "1", "--copy", c, "--mod", mod, "--raw", raw}, 1);
    CHECK(crash.str("/error/code") == "BTS_E_ENGINE");
    CHECK(has(crash.str("/error/message"), "exited with code 3"));
    CHECK(crash.str("/result/state") == "failed");
    CHECK(crash.str("/result/end_reason") == "error");
    CHECK(crash.num("/result/frames") == 50);
    CHECK(yyjson_is_null(crash["/result/trace_hash"]));
    CHECK(fs::file_size(raw) == 50 * sizeof(bts_trace_record));
    CHECK(yyjson_is_null(one({"retail", "check", "--copy", c, "--mod", mod}, 1)["/result/running_pid"]));

    // --timeout: a game that never reaches its main menu is stopped; no result, no game left.
    touch(copy / "Bin" / "fake_player.txt", "no_loaded 1\n");
    auto start = std::chrono::steady_clock::now();
    Doc late = one({"retail", "play", tas, "--level", "1", "--copy", c, "--mod", mod, "--timeout", "1"}, 1);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    CHECK(late.str("/error/code") == "BTS_E_TIMEOUT");
    CHECK(has(late.str("/error/message"), "--timeout 1 s"));
    CHECK(yyjson_is_null(late["/result"]));
    CHECK(yyjson_is_null(one({"retail", "check", "--copy", c, "--mod", mod}, 1)["/result/running_pid"]));
}

TEST_CASE("check: the retail entry never counts; --probe starts the game to its main menu") {
    std::string game = u8(cli_game());
    REQUIRE(cli({"settings", "engine.render", BTS_FAKE_ENGINE}).exit == 0);  // as the render probe test does
    // No copy set: said so, and check still passes on x87soft.
    Doc none = one({"check", "--game-root", game}, 0);
    CHECK(yyjson_is_null(none["/result/retail/copy"]));
    CHECK(has(none.str("/result/retail/problems/0"), "retail.copy"));
    CHECK_FALSE(yyjson_get_bool(none["/result/retail/usable"]));

    fs::path copy = retail_copy("probe");
    const std::string c = u8(copy), mod = retail_mod();
    Doc missing = one({"check", "--game-root", game, "--copy", c, "--mod", mod, "--probe"}, 0);
    CHECK(missing.str("/result/retail/mod_state") == "missing");
    CHECK_FALSE(yyjson_get_bool(missing["/result/retail/usable"]));
    CHECK(missing["/result/retail/probe"] == nullptr);  // a copy that cannot play is not started
    CHECK_FALSE(fs::exists(copy / "Bin" / "fake_player_seen.txt"));

    one({"retail", "install", "--copy", c, "--mod", mod, "--yes"}, 0);
    Doc ok = one({"check", "--game-root", game, "--copy", c, "--mod", mod, "--probe"}, 0);
    CHECK(ok.str("/result/retail/probe/state") == "ok");
    CHECK(has(ok.str("/result/retail/probe/engine_build"), "BTStudioIO"));
    CHECK(ok.num("/result/retail/probe/load_ms") >= 0);
    CHECK(yyjson_get_bool(ok["/result/retail/usable"]));
    CHECK(ok.str("/result/retail/items/0/state") == "ok");
    auto s = seen(copy);
    CHECK(s["load"].rfind("1 ", 0) == 0);  // the game got its LOAD and reached the menu; no run followed
    // The game was asked to exit: the copy is free.
    Doc after = one({"retail", "check", "--copy", c, "--mod", mod}, 1);
    CHECK(yyjson_is_null(after["/result/running_pid"]));

    // A game that never reaches its main menu: the probe fails, check does not.
    touch(copy / "Bin" / "fake_player.txt", "no_loaded 1\n");
    Doc late = one({"check", "--game-root", game, "--copy", c, "--mod", mod, "--probe", "--timeout", "1"}, 0);
    CHECK(late.str("/result/retail/probe/state") == "cancelled");
    CHECK(has(late.str("/result/retail/probe/error"), "--timeout 1 s"));
    CHECK(yyjson_is_null(one({"retail", "check", "--copy", c, "--mod", mod}, 1)["/result/running_pid"]));
    REQUIRE(cli({"settings", "--unset", "engine.render"}).exit == 0);
}
#endif  // _WIN32

}  // TEST_SUITE
