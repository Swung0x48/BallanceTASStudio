// Engines and setup: the engine rule, the game folder check, readiness and the probe (docs/core.md "Engines and setup").
#include "common.hpp"

#include <btstudio/btstudio_internal.h>

#include "../gui/copy_gate.hpp"

#include <fstream>
#include <iterator>
#include <map>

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

// The original game's game copy as the setup wizard's page and Settings → Original game show it: bts_game_check of
// kind 3 (the same items as bts_retail_copy_check, which also gives the versions), item by item, in the states a
// user meets. The page shows each item's state and its detail, with a fallback of its own only for a MISSING item
// with no detail. Windows only: the fake player stands in for Player.exe and BMLPlus.dll (their FileVersion).
#ifdef BTS_FAKE_PLAYER
namespace {

// A synthetic game copy: the fake player as the player and as BML+ 0.3.14, a windowed 4:3 Player.ini, Overclock off,
// the x87-soft game files, and made-up 2002 DLLs (their sha256 is not the retail one: those two items are WRONG_HASH
// in every case here, so `ok` stays 0; a real copy is needed for an all-OK answer).
fs::path retail_copy(const std::string& name) {
    fs::path root = game_folder("setup_copy_" + name);
    fs::create_directories(root / "Bin");
    fs::create_directories(root / "ModLoader" / "Mods");
    fs::copy_file(BTS_FAKE_PLAYER, root / "Bin" / "Player.exe", fs::copy_options::overwrite_existing);
    fs::create_directories(root / "BuildingBlocks");
    fs::copy_file(BTS_FAKE_PLAYER, root / "BuildingBlocks" / "BMLPlus.dll", fs::copy_options::overwrite_existing);
    touch(root / "Bin" / "Player.ini", "[Graphics]\nWidth=1024\nHeight=768\nFullScreen=0\n[Game]\nSkipOpening=1\n");
    touch(root / "Bin" / "VxMath.dll");
    touch(root / "BuildingBlocks" / "physics_RT.dll");
    touch(root / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB FixLifeBallFreeze 1\n\tB Overclock 0\n}\n");
    return root;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

fs::path retail_mod(const std::string& id) {
    fs::path p = test_dir() / ("setup_mod_" + id) / "BTStudioIO.bmodp";
    touch(p, "MZ test mod " + id + " end");
    return p;
}

// The kind-3 items as the wizard's page reads them, by id; *ok is the page's headline.
std::map<std::string, bts_game_item> copy_items(const fs::path& copy, const fs::path& mod, int32_t* ok,
                                                bts_retail_copy_info* info = nullptr) {
    REQUIRE_OK(bts_settings_set("retail.mod", u8(mod).c_str()));  // bts_game_check compares with the engine rule's mod
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    REQUIRE_OK(bts_game_check(u8(copy).c_str(), BTS_ENGINE_KIND_RETAIL, &items, &count, ok));
    std::map<std::string, bts_game_item> out;
    std::vector<std::string> ids;
    for (int32_t i = 0; i < count; ++i) out[items[i].id] = items[i], ids.push_back(items[i].id);
    // The copy check (the page's versions, the mod's state) has the same items, in the same order and states.
    bts_retail_copy_info local{sizeof local};
    REQUIRE_OK(bts_retail_copy_check(u8(copy).c_str(), nullptr, &items, &count, info ? info : &local));
    REQUIRE(size_t(count) == ids.size());
    for (int32_t i = 0; i < count; ++i) {
        CHECK(ids[size_t(i)] == items[i].id);
        CHECK(out[items[i].id].state == items[i].state);
    }
    // bts_game_check's strings last until its next call on this thread: the map's are from the copy check's call.
    for (int32_t i = 0; i < count; ++i) out[items[i].id] = items[i];
    REQUIRE_OK(bts_settings_set("retail.mod", nullptr));
    return out;
}

// The GUI's reading of the copy check before a game plays (gui/copy_gate.hpp): the items that refuse a run, joined.
copy_gate::Verdict gate(const fs::path& copy, const fs::path& mod, std::string* joined) {
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info info{sizeof info};
    REQUIRE_OK(bts_retail_copy_check(u8(copy).c_str(), u8(mod).c_str(), &items, &count, &info));
    copy_gate::Verdict v = copy_gate::read(items, count, info);
    joined->clear();
    for (const std::string& b : v.blocking) *joined += b + "|";
    return v;
}

}  // namespace

TEST_CASE("setup: the original game's copy check, item by item, as the wizard's page and Settings show it") {
    fs::path copy = retail_copy("items");
    fs::path mod = retail_mod("btsio-0314-0123abcd");
    const std::string c = u8(copy), m = u8(mod);
    int32_t ok = 0;
    bts_retail_copy_info info{sizeof info};
    auto state = [](const std::map<std::string, bts_game_item>& items, const char* id) {
        auto it = items.find(id);
        REQUIRE_MESSAGE(it != items.end(), id);
        return it->second.state;
    };
    auto detail = [](const std::map<std::string, bts_game_item>& items, const char* id) {
        return std::string(items.at(id).detail);
    };
    const char* retail_ids[] = {"player_exe", "player_ini", "fullscreen", "picture_shape", "skip_opening", "bmlplus_dll",
                                "bml_cfg", "mod", "conflict_ballrainio", "conflict_tassupport", "conflict_ballancetas"};

    // Ready but for the made-up 2002 DLLs: the mod installed (the page's Install), every item of the original game OK.
    REQUIRE_OK(bts_retail_install(c.c_str(), m.c_str()));
    auto items = copy_items(copy, mod, &ok, &info);
    for (const char* id : retail_ids) CHECK_MESSAGE(state(items, id) == BTS_GAME_ITEM_OK, id);
    CHECK(state(items, "physics_rt_dll") == BTS_GAME_ITEM_WRONG_HASH);
    CHECK(state(items, "vxmath_dll") == BTS_GAME_ITEM_WRONG_HASH);
    CHECK(ok == 0);
    CHECK(info.mod_state == 1);
    CHECK(std::string(info.mod_build) == "btsio-0314-0123abcd");
    CHECK(std::string(info.bml_version) == "0.3.14+fake");
    CHECK(info.bml_supported == 1);
    CHECK(info.width == 1024);
    CHECK(info.height == 768);
    CHECK(info.fullscreen == 0);
    CHECK(info.running_pid == 0);
    CHECK(detail(items, "mod") == "build btsio-0314-0123abcd");
    CHECK(contains(detail(items, "player_exe"), "version 0.3.14+fake"));
    CHECK(contains(detail(items, "bml_cfg"), "Overclock 0"));
    std::string why;
    copy_gate::Verdict v = gate(copy, mod, &why);
    CHECK_MESSAGE(v.blocking.empty(), why);  // another hash is a warning for a run, not a refusal
    CHECK(!v.install_helps);                 // the mod is there

    // Settings reads the copy from the setting retail.copy: the same answer.
    REQUIRE_OK(bts_settings_set("retail.copy", c.c_str()));
    {
        const bts_game_item* list = nullptr;
        int32_t n = 0, ok2 = -1;
        REQUIRE_OK(bts_settings_set("retail.mod", m.c_str()));
        REQUIRE_OK(bts_game_check(nullptr, BTS_ENGINE_KIND_RETAIL, &list, &n, &ok2));
        CHECK(size_t(n) == items.size());
        CHECK(ok2 == ok);
        REQUIRE_OK(bts_settings_set("retail.mod", nullptr));
    }
    REQUIRE_OK(bts_settings_set("retail.copy", nullptr));

    // The mod missing (the page's Remove): MISSING with a detail that says so.
    REQUIRE_OK(bts_retail_uninstall(c.c_str()));
    items = copy_items(copy, mod, &ok, &info);
    CHECK(state(items, "mod") == BTS_GAME_ITEM_MISSING);
    CHECK(contains(detail(items, "mod"), "not installed"));
    CHECK(info.mod_state == 0);
    v = gate(copy, mod, &why);
    CHECK(why == "ModLoader/Mods/BTStudioIO.bmodp: the mod BTStudioIO is not installed in this copy|");
    CHECK(v.install_helps);
    {
        const char* text = nullptr;
        REQUIRE_OK(bts_retail_install_plan(c.c_str(), m.c_str(), &text));
        CHECK(!copy_gate::plan_refused(text));
    }

    // Another build of the mod: BAD, naming the build in the copy, and "install it again".
    REQUIRE_OK(bts_retail_install(c.c_str(), u8(retail_mod("btsio-0314-89abcdef")).c_str()));
    items = copy_items(copy, mod, &ok, &info);
    CHECK(state(items, "mod") == BTS_GAME_ITEM_BAD);
    CHECK(contains(detail(items, "mod"), "build btsio-0314-89abcdef"));
    CHECK(contains(detail(items, "mod"), "install it again"));
    CHECK(info.mod_state == 2);
    v = gate(copy, mod, &why);
    CHECK(v.blocking.size() == 1);
    CHECK(contains(why, "ModLoader/Mods/BTStudioIO.bmodp: "));
    CHECK(v.install_helps);
    REQUIRE_OK(bts_retail_install(c.c_str(), m.c_str()));

    // A mod built for another BML+ release: BML+ is BAD and says which release the mod needs.
    fs::path m0312 = retail_mod("btsio-0312-0123abcd");
    items = copy_items(copy, m0312, &ok, &info);
    CHECK(state(items, "bmlplus_dll") == BTS_GAME_ITEM_BAD);
    CHECK(contains(detail(items, "bmlplus_dll"), "built for BML+ 0.3.12"));
    CHECK(info.bml_supported == 0);
    const char* plan = nullptr;
    REQUIRE_OK(bts_retail_install_plan(c.c_str(), u8(m0312).c_str(), &plan));
    CHECK(contains(plan, "Refused: the game copy's BML+ is 0.3.14+fake"));
    CHECK(copy_gate::plan_refused(plan));  // the dialogs hold Install back
    v = gate(copy, m0312, &why);  // refused before any game, with the mod's line (another build) too; no install offer
    CHECK(contains(why, "BuildingBlocks/BMLPlus.dll: version 0.3.14+fake; the mod is built for BML+ 0.3.12|"));
    CHECK(!v.install_helps);

    // Overclock on: BML.cfg is BAD and says to turn it off.
    touch(copy / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB Overclock 1\n}\n");
    items = copy_items(copy, mod, &ok, &info);
    CHECK(state(items, "bml_cfg") == BTS_GAME_ITEM_BAD);
    CHECK(contains(detail(items, "bml_cfg"), "Overclock 1"));
    CHECK(contains(detail(items, "bml_cfg"), "set it off"));
    v = gate(copy, mod, &why);  // the game's own start does not look at Overclock: this refusal is the only one
    CHECK(v.blocking.size() == 1);
    CHECK(contains(why, "ModLoader/Configs/BML.cfg: Overclock 1"));
    CHECK(!v.install_helps);
    touch(copy / "ModLoader" / "Configs" / "BML.cfg", "Tweak {\n\tB Overclock 0\n}\n");

    // A conflicting mod: BAD, named, with what to do; the other mods only listed.
    touch(copy / "ModLoader" / "Mods" / "BallrainIO.bmodp");
    touch(copy / "ModLoader" / "Mods" / "CameraUtilities.bmodp");
    items = copy_items(copy, mod, &ok, &info);
    CHECK(state(items, "conflict_ballrainio") == BTS_GAME_ITEM_BAD);
    CHECK(contains(detail(items, "conflict_ballrainio"), "remove it from ModLoader/Mods"));
    CHECK(std::string(info.conflicts) == "BallrainIO.bmodp\n");
    CHECK(std::string(info.other_mods) == "CameraUtilities.bmodp\n");
    v = gate(copy, mod, &why);
    CHECK(v.blocking.size() == 1);
    CHECK(contains(why, "ModLoader/Mods/BallrainIO.bmodp: present"));
    fs::remove(copy / "ModLoader" / "Mods" / "BTStudioIO.bmodp");
    CHECK(!gate(copy, mod, &why).install_helps);  // the install would be refused beside a conflicting mod
    fs::remove(copy / "ModLoader" / "Mods" / "BallrainIO.bmodp");
    fs::remove(copy / "ModLoader" / "Mods" / "CameraUtilities.bmodp");
    REQUIRE_OK(bts_retail_install(c.c_str(), m.c_str()));

    // Full screen in Player.ini (read, never written): BAD; another shape and the intro are warnings (not required).
    const std::string ini = "[Graphics]\nWidth=1600\nHeight=900\nFullScreen=1\n[Game]\nSkipOpening=0\n";
    touch(copy / "Bin" / "Player.ini", ini);
    items = copy_items(copy, mod, &ok, &info);
    CHECK(state(items, "fullscreen") == BTS_GAME_ITEM_BAD);
    CHECK(contains(detail(items, "fullscreen"), "set FullScreen=0"));
    CHECK(state(items, "picture_shape") == BTS_GAME_ITEM_BAD);
    CHECK(items.at("picture_shape").required == 0);
    CHECK(state(items, "skip_opening") == BTS_GAME_ITEM_BAD);
    CHECK(items.at("skip_opening").required == 0);
    v = gate(copy, mod, &why);  // full screen refuses; the shape and the intro do not
    CHECK(v.blocking.size() == 1);
    CHECK(contains(why, "Bin/Player.ini: FullScreen=1"));
    std::ifstream in(copy / "Bin" / "Player.ini", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == ini);
    touch(copy / "Bin" / "Player.ini", "[Graphics]\nWidth=1024\nHeight=768\nFullScreen=0\n[Game]\nSkipOpening=1\n");

    // No BML+ (and no BML.cfg it would write): MISSING with a detail, BML.cfg missing too (no loader, so no default);
    // the install is refused.
    fs::remove(copy / "BuildingBlocks" / "BMLPlus.dll");
    fs::remove(copy / "ModLoader" / "Configs" / "BML.cfg");
    items = copy_items(copy, mod, &ok, &info);
    CHECK(state(items, "bmlplus_dll") == BTS_GAME_ITEM_MISSING);
    CHECK(contains(detail(items, "bmlplus_dll"), "BML+ is not installed"));
    CHECK(state(items, "bml_cfg") == BTS_GAME_ITEM_MISSING);
    CHECK(std::string(info.bml_version).empty());
    CHECK(bts_retail_install(c.c_str(), u8(retail_mod("btsio-0314-89abcdef")).c_str()) == BTS_E_NOT_FOUND);
    CHECK(contains(bts_last_error(), "no BuildingBlocks/BMLPlus.dll"));
    v = gate(copy, mod, &why);
    CHECK(contains(why, "BuildingBlocks/BMLPlus.dll: BML+ is not installed|"));
    CHECK(contains(why, "ModLoader/Configs/BML.cfg: "));
    CHECK(!v.install_helps);

    // Every item that is not OK has a detail for the page, except a missing player or Player.ini (the page's own text).
    fs::remove(copy / "Bin" / "Player.exe");
    items = copy_items(copy, mod, &ok, &info);
    for (const char* id : retail_ids) {
        const bts_game_item& it = items.at(id);
        if (it.state == BTS_GAME_ITEM_OK) continue;
        if (std::string(id) == "player_exe") CHECK(std::string(it.detail).empty());
        else CHECK_MESSAGE(!std::string(it.detail).empty(), id);
    }
    CHECK(state(items, "player_exe") == BTS_GAME_ITEM_MISSING);

    // A folder that is not there: one reason (the page shows it under its heading), no items.
    const bts_game_item* none = nullptr;
    int32_t n = 0;
    CHECK(bts_retail_copy_check(u8(test_dir() / "no-such-copy").c_str(), m.c_str(), &none, &n, nullptr) == BTS_E_NOT_FOUND);
    CHECK(contains(bts_last_error(), "no-such-copy"));
}
#endif
