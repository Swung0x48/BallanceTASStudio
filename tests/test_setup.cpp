// Engines and setup: the engine rule, the game folder check, readiness and the probe (docs/core.md "Engines and setup").
#include "common.hpp"

#include <btstudio/btstudio_internal.h>

#include <fstream>

namespace {

void touch(const fs::path& p, const std::string& content = "x") {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << content;
}

#ifdef _WIN32
const char* kExe = "BallanceMMOSimTool.exe";
#else
const char* kExe = "BallanceMMOSimTool";
#endif

// The files the x87-soft backend needs (the required items of bts_game_check), with made-up contents.
fs::path game_folder(const std::string& name) {
    fs::path root = test_dir() / name;
    for (const char* f : {"base.cmo", "Database.tdb", "3D Entities/Gameplay.nmo", "3D Entities/Menu.nmo",
                          "3D Entities/Sound.nmo", "3D Entities/Language.nmo", "3D Entities/Balls.nmo",
                          "3D Entities/Levelinit.nmo", "3D Entities/Camera.nmo", "3D Entities/AnimTrafo.nmo",
                          "3D Entities/MenuLevel.nmo", "3D Entities/Musicfiles.nmo", "3D Entities/PH/P_Box.nmo"})
        touch(root / fs::path(std::u8string(reinterpret_cast<const char8_t*>(f))));
    return root;
}

const bts_game_item* item(const bts_game_item* items, int32_t count, const std::string& id) {
    for (int32_t i = 0; i < count; ++i)
        if (id == items[i].id) return &items[i];
    return nullptr;
}

}  // namespace

TEST_CASE("setup: an engine comes from the option, else the setting, else the bundled engine") {
    fs::path base = test_dir() / "bundle";
    fs::path bundled = base / "engine" / "x64soft" / kExe;
    touch(bundled);
    touch(base / "engine" / "x64soft" / "BUILD_ID", "bts-x64soft-test\n");
    std::string b = u8(base);
    bts_engine_info e{sizeof e};

    REQUIRE_OK(bts_engine_resolve_at(b.c_str(), BTS_ENGINE_KIND_X87SOFT, nullptr, &e));
    CHECK(e.source == BTS_ENGINE_SOURCE_BUNDLED);
    CHECK(e.exists == 1);
    CHECK(fs::path(e.path) == bundled);
    CHECK(std::string(e.build_id) == "bts-x64soft-test");

    // A set setting wins, even when its file is missing: only an empty setting falls through to the bundled engine.
    std::string missing = u8(test_dir() / "elsewhere" / kExe);
    REQUIRE_OK(bts_settings_set("engine.x87soft", missing.c_str()));
    REQUIRE_OK(bts_engine_resolve_at(b.c_str(), BTS_ENGINE_KIND_X87SOFT, nullptr, &e));
    CHECK(e.source == BTS_ENGINE_SOURCE_SETTING);
    CHECK(e.exists == 0);
    CHECK(std::string(e.path) == missing);
    CHECK(std::string(e.build_id).empty());

    std::string option = u8(bundled);
    REQUIRE_OK(bts_engine_resolve_at(b.c_str(), BTS_ENGINE_KIND_X87SOFT, option.c_str(), &e));
    CHECK(e.source == BTS_ENGINE_SOURCE_OPTION);
    CHECK(e.exists == 1);
    REQUIRE_OK(bts_settings_set("engine.x87soft", nullptr));

    // Nothing: the bundled place looked at is still named.
    REQUIRE_OK(bts_engine_resolve_at(b.c_str(), BTS_ENGINE_KIND_RENDER, nullptr, &e));
    CHECK(e.source == BTS_ENGINE_SOURCE_NONE);
    CHECK(std::string(e.path).empty());
    CHECK(fs::path(e.bundled_path) == base / "engine" / "render" / kExe);
    CHECK(std::string(e.setting) == "engine.render");
}

TEST_CASE("setup: the game folder check finds missing files and a wrong 2002 DLL") {
    fs::path root = game_folder("game_check");
    std::string r = u8(root);
    const bts_game_item* items = nullptr;
    int32_t count = 0, ok = 0;
    REQUIRE_OK(bts_game_check(r.c_str(), BTS_ENGINE_KIND_X87SOFT, &items, &count, &ok));
    CHECK(ok == 1);
    // A level file is per level: missing, but not required.
    REQUIRE(item(items, count, "level_01"));
    CHECK(item(items, count, "level_01")->state == BTS_GAME_ITEM_MISSING);
    CHECK(item(items, count, "level_01")->required == 0);
    CHECK_FALSE(item(items, count, "physics_rt_dll"));  // phys2002 only

    // The 2002 backend also needs the retail physics_RT.dll and VxMath.dll: these are not.
    touch(root / "BuildingBlocks" / "physics_RT.dll", "not the 2002 file");
    touch(root / "Bin" / "VxMath.dll", "not retail");
    REQUIRE_OK(bts_game_check(r.c_str(), BTS_ENGINE_KIND_PHYS2002, &items, &count, &ok));
    CHECK(ok == 0);
    const bts_game_item* dll = item(items, count, "physics_rt_dll");
    REQUIRE(dll);
    CHECK(dll->state == BTS_GAME_ITEM_WRONG_HASH);
    CHECK(dll->required == 1);
    CHECK(std::string(dll->detail).find("want e72e4afcfa5c33a7") != std::string::npos);

    fs::remove(root / "3D Entities" / "Gameplay.nmo");
    REQUIRE_OK(bts_game_check(r.c_str(), BTS_ENGINE_KIND_X87SOFT, &items, &count, &ok));
    CHECK(ok == 0);
    CHECK(item(items, count, "gameplay_nmo")->state == BTS_GAME_ITEM_MISSING);

    // Readiness gives the same answer, with the reasons.
    bts_session_options so{sizeof so};
    so.engine_path = BTS_FAKE_ENGINE;
    so.game_root = r.c_str();
    bts_ready_info ri{sizeof ri};
    REQUIRE_OK(bts_backend_ready(&so, &ri));
    CHECK(ri.ready == 0);
    CHECK(ri.problems == BTS_READY_GAME_ROOT_BAD);
    CHECK(std::string(ri.message).find("Gameplay.nmo missing") != std::string::npos);
    touch(root / "3D Entities" / "Gameplay.nmo");
    REQUIRE_OK(bts_backend_ready(&so, &ri));
    CHECK(ri.ready == 1);
}

// A path that is not there is one reason, not 13 missing files (the wizard and the CLI show the core's text).
TEST_CASE("setup: a game folder that does not exist is said so") {
    std::string r = u8(test_dir() / "no-such-game");
    const bts_game_item* items = nullptr;
    int32_t count = 0, ok = 0;
    CHECK(bts_game_check(r.c_str(), BTS_ENGINE_KIND_X87SOFT, &items, &count, &ok) == BTS_E_NOT_FOUND);
    CHECK(std::string(bts_last_error()).find("the game folder does not exist: ") != std::string::npos);
    CHECK(std::string(bts_last_error()).find("no-such-game") != std::string::npos);
    std::string file = u8(test_dir() / "game-file");
    touch(file);
    CHECK(bts_game_check(file.c_str(), BTS_ENGINE_KIND_X87SOFT, &items, &count, &ok) == BTS_E_NOT_FOUND);
    CHECK(std::string(bts_last_error()).find("the game folder is a file: ") != std::string::npos);

    bts_session_options so{sizeof so};
    so.engine_path = BTS_FAKE_ENGINE;
    so.game_root = r.c_str();
    bts_ready_info ri{sizeof ri};
    REQUIRE_OK(bts_backend_ready(&so, &ri));
    CHECK(ri.problems == BTS_READY_GAME_ROOT_BAD);
    CHECK(std::string(ri.message).find("does not exist") != std::string::npos);
    CHECK(std::string(ri.message).find("missing") == std::string::npos);
}

namespace {

bts_probe_result probe(const std::vector<const char*>& args, const char* engine = BTS_FAKE_ENGINE,
                       int32_t timeout_ms = 0) {
    std::string root = u8(test_dir());
    bts_probe_options o{sizeof o};
    o.kind = BTS_ENGINE_KIND_X87SOFT;
    o.engine_path = engine;
    o.game_root = root.c_str();
    o.load_timeout_ms = timeout_ms;
    o.engine_args = args.data();
    o.engine_arg_count = int32_t(args.size());
    bts_probe* p = nullptr;
    REQUIRE_OK(bts_probe_start(&o, &p));
    CHECK_OK(bts_probe_wait(p, 30000));
    bts_probe_result r{sizeof r};
    REQUIRE_OK(bts_probe_poll(p, &r));
    // Copy the strings out before the probe goes.
    static thread_local std::string error, tail, build;
    error = r.error, tail = r.log_tail, build = r.engine_build;
    r.error = error.c_str(), r.log_tail = tail.c_str(), r.engine_build = build.c_str();
    bts_probe_close(p);
    return r;
}

}  // namespace

TEST_CASE("setup: the probe loads a level, and says why when the engine cannot") {
    bts_probe_result r = probe({});
    CHECK(r.state == BTS_PROBE_OK);
    CHECK(r.proto_version == BTS_PROTO_VERSION);
    CHECK(std::string(r.engine_build) == "bts-fake-engine 1");
    CHECK(r.level == 1);
    CHECK(r.load_ms >= 0);
    CHECK(r.total_ms >= r.load_ms);

    r = probe({}, "no-such-engine.exe");
    CHECK(r.state == BTS_PROBE_FAILED);
    CHECK(std::string(r.error).find("no-such-engine.exe") != std::string::npos);

    r = probe({"--exit-early", "3"});
    CHECK(r.state == BTS_PROBE_FAILED);
    CHECK(std::string(r.error).find("exited with code 3") != std::string::npos);
    CHECK(std::string(r.log_tail).find("exiting early") != std::string::npos);

    r = probe({"--no-hello"}, BTS_FAKE_ENGINE, 1500);
    CHECK(r.state == BTS_PROBE_FAILED);
    CHECK(std::string(r.error).find("HELLO") != std::string::npos);
    CHECK(r.load_ms < 0);
}
