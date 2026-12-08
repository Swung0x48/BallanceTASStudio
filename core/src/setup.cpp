#include "setup.hpp"

#include "hash.hpp"
#include "retail.hpp"
#include "settings.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <optional>

namespace bts {

namespace {

const char* kind_name(int32_t kind) {
    static const char* const names[] = {"x87soft", "phys2002", "render"};
    return names[kind];
}
// The package's directory per kind (docs/core.md "The bundled layout").
const char* flavour(int32_t kind) {
    static const char* const names[] = {"x64soft", "x86p2002", "render"};
    return names[kind];
}
const char* engine_label(int32_t kind) {
    static const char* const names[] = {"x87-soft", "2002 physics", "render"};
    return names[kind];
}

#ifdef _WIN32
constexpr const char* kEngineFile = "BallanceMMOSimTool.exe";
#else
constexpr const char* kEngineFile = "BallanceMMOSimTool";
#endif

std::string first_line(const fs::path& file) {
    std::ifstream in(file);
    std::string line;
    std::getline(in, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

// ---- the game folder check: what the engine host opens under --root (docs/core.md lists the source of each line) ----

enum Digest : uint8_t { kNoDigest, kSha256, kMd5 };
constexpr uint32_t kAll = 1u << BTS_ENGINE_KIND_X87SOFT | 1u << BTS_ENGINE_KIND_PHYS2002 | 1u << BTS_ENGINE_KIND_RENDER;
constexpr uint32_t kSoft = 1u << BTS_ENGINE_KIND_X87SOFT | 1u << BTS_ENGINE_KIND_RENDER;
constexpr uint32_t k2002 = 1u << BTS_ENGINE_KIND_PHYS2002;

struct ItemDef {
    const char* id;
    const char* path;      // relative, '/' separators, the retail spelling
    bool required;
    bool exact;            // opened by this exact name; else found as CK finds files (case ignored off Windows)
    bool directory;
    Digest digest;
    const char* want;
    uint32_t kinds;
};

const ItemDef kItems[] = {
    {"base_cmo", "base.cmo", true, true, false, kNoDigest, nullptr, kAll},
    {"database", "Database.tdb", true, true, false, kNoDigest, nullptr, kAll},
    {"gameplay_nmo", "3D Entities/Gameplay.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"menu_nmo", "3D Entities/Menu.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"sound_nmo", "3D Entities/Sound.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"language_nmo", "3D Entities/Language.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"balls_nmo", "3D Entities/Balls.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"levelinit_nmo", "3D Entities/Levelinit.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"camera_nmo", "3D Entities/Camera.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"animtrafo_nmo", "3D Entities/AnimTrafo.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"menulevel_nmo", "3D Entities/MenuLevel.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"musicfiles_nmo", "3D Entities/Musicfiles.nmo", true, false, false, kNoDigest, nullptr, kAll},
    {"ph", "3D Entities/PH", true, false, true, kNoDigest, nullptr, kAll},
    // The x86 engine's 2002 physics and the retail VxMath.dll it takes FromMatrix from: both refused unless retail.
    {"physics_rt_dll", "BuildingBlocks/physics_RT.dll", true, false, false, kSha256, kPhys2002Sha256, k2002},
    {"vxmath_dll", "Bin/VxMath.dll", true, false, false, kSha256,
     "bd17dddb747c943e6e090471305aeda7f87cfbca401b3fada36be400285973a2", k2002},
    // One level each: a missing or changed file affects only that level's runs. MD5s: BallanceMMO's
    // original_map_hashes.
    {"level_01", "3D Entities/Level/Level_01.NMO", false, false, false, kMd5, "a364b408fffaab4344806b427e37f1a7", kAll},
    {"level_02", "3D Entities/Level/Level_02.NMO", false, false, false, kMd5, "e90b2f535c8bf881e9cb83129fba241d", kAll},
    {"level_03", "3D Entities/Level/Level_03.NMO", false, false, false, kMd5, "22f895812942f954bab73a2924181d0d", kAll},
    {"level_04", "3D Entities/Level/Level_04.NMO", false, false, false, kMd5, "478faf2e028a7f352694fb2ab7326fec", kAll},
    {"level_05", "3D Entities/Level/Level_05.NMO", false, false, false, kMd5, "5797e3a9489a1cd6213c38c7ffcfb02a", kAll},
    {"level_06", "3D Entities/Level/Level_06.NMO", false, false, false, kMd5, "0dde7ec92927563bb2f34b8799b49e4c", kAll},
    {"level_07", "3D Entities/Level/Level_07.NMO", false, false, false, kMd5, "3473005097612bd0c0e9de5c4ea2e5de", kAll},
    {"level_08", "3D Entities/Level/Level_08.NMO", false, false, false, kMd5, "8b81694d53e6c5c87a6c7a5fa2e39a8d", kAll},
    {"level_09", "3D Entities/Level/Level_09.NMO", false, false, false, kMd5, "21283cde62e0f6d3847de85ae5abd147", kAll},
    {"level_10", "3D Entities/Level/Level_10.NMO", false, false, false, kMd5, "d80f54ffaa19be193a455908f8ff6e1d", kAll},
    {"level_11", "3D Entities/Level/Level_11.NMO", false, false, false, kMd5, "47f936f45540d67a0a1865eac334d2db", kAll},
    {"level_12", "3D Entities/Level/Level_12.NMO", false, false, false, kMd5, "2a1d29359b9802d4c6501dd2088884db", kAll},
    {"level_13", "3D Entities/Level/Level_13.NMO", false, false, false, kMd5, "9b5be1ca6a92ce56683fa208dd3453b4", kAll},
    // Level 1 only (the tutorial).
    {"tutorial_nmo", "3D Entities/Tutorial.nmo", false, false, false, kNoDigest, nullptr, kAll},
    {"tutorial1_txt", "Text/Tutorial1.txt", false, false, false, kNoDigest, nullptr, kAll},
    {"tutorial2_txt", "Text/Tutorial2.txt", false, false, false, kNoDigest, nullptr, kAll},
    {"tutorial3_txt", "Text/Tutorial3.txt", false, false, false, kNoDigest, nullptr, kAll},
    {"tutorial4_txt", "Text/Tutorial4.txt", false, false, false, kNoDigest, nullptr, kAll},
    // Searched but not needed by a run: the engine's working directory (else the root), textures and sounds.
    {"bin", "Bin", false, false, true, kNoDigest, nullptr, kSoft},
    {"textures", "Textures", false, false, true, kNoDigest, nullptr, kAll},
    {"sounds", "Sounds", false, false, true, kNoDigest, nullptr, kAll},
};

bool ascii_iequal(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               auto low = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
               return low(x) == low(y);
           });
}

// The item's path as found under root (with the spelling on disk), or nothing. CK finds a file component by component,
// the exact name first and then any entry equal but for ASCII case (CKPathManager.cpp, off Windows only; Windows file
// names ignore case anyway).
std::optional<std::string> find_item(const fs::path& root, const ItemDef& d) {
    std::error_code ec;
    auto is = [&](const fs::path& p, bool dir) { return dir ? fs::is_directory(p, ec) : fs::is_regular_file(p, ec); };
    if (is(root / path_from_utf8(d.path), d.directory)) return std::string(d.path);
    if (d.exact) return std::nullopt;
    fs::path cur = root;
    std::string found, rel = d.path;
    for (size_t start = 0; start <= rel.size();) {
        size_t end = std::min(rel.find('/', start), rel.size());
        std::string name = rel.substr(start, end - start);
        bool last = end == rel.size(), dir = !last || d.directory;
        fs::path next = cur / path_from_utf8(name);
        if (!is(next, dir)) {
            next.clear();
            for (const auto& e : fs::directory_iterator(cur, ec)) {
                std::string n = path_to_utf8(e.path().filename());
                if (ascii_iequal(n, name) && is(e.path(), dir)) {
                    next = e.path(), name = n;
                    break;
                }
            }
            if (next.empty()) return std::nullopt;
        }
        found += (found.empty() ? "" : "/") + name;
        cur = next;
        start = end + 1;
    }
    return found;
}

}  // namespace

void check_kind(int32_t kind) {
    if (kind < BTS_ENGINE_KIND_X87SOFT || kind > BTS_ENGINE_KIND_RENDER) fail(BTS_E_ARG, "unknown engine kind");
}

void check_any_kind(int32_t kind) {
    if (kind != BTS_ENGINE_KIND_RETAIL) check_kind(kind);
}

std::string game_root_setting(int32_t kind) {
    if (kind == BTS_ENGINE_KIND_RETAIL) return "retail.copy";
    return std::string("game_root.") + (kind == BTS_ENGINE_KIND_PHYS2002 ? "phys2002" : "x87soft");
}

ResolvedEngine resolve_engine(int32_t kind, const std::string& explicit_path, const fs::path& base_dir) {
    check_any_kind(kind);
    ResolvedEngine e;
    e.kind = kind;
    // The retail kind resolves the mod the same way (docs/retail-design.md 3.2): its setting and bundled place differ.
    const bool retail = kind == BTS_ENGINE_KIND_RETAIL;
    e.setting = retail ? std::string("retail.mod") : std::string("engine.") + kind_name(kind);
    if (!base_dir.empty())
        e.bundled = retail ? base_dir / "mod" / kModFileName : base_dir / "engine" / flavour(kind) / kEngineFile;
    std::error_code ec;
    // Absolute: an engine runs in its own scratch directory, where a relative path would point elsewhere.
    if (!explicit_path.empty()) {
        e.source = BTS_ENGINE_SOURCE_OPTION;
        e.path = fs::absolute(path_from_utf8(explicit_path), ec);
    } else {
        std::string setting;
        {
            std::lock_guard lock(settings_mutex());
            setting = user_settings().get(e.setting);
        }
        if (!setting.empty()) {
            e.source = BTS_ENGINE_SOURCE_SETTING;
            e.path = fs::absolute(path_from_utf8(setting), ec);
        } else if (!e.bundled.empty() && fs::is_regular_file(e.bundled, ec)) {
            e.source = BTS_ENGINE_SOURCE_BUNDLED;
            e.path = e.bundled;
            e.build_id = first_line(e.bundled.parent_path() / "BUILD_ID");
        }
    }
    e.exists = !e.path.empty() && fs::is_regular_file(e.path, ec);
    // The mod carries its build id (it names it in HELLO), so it is known whatever the source.
    if (retail && e.exists && e.build_id.empty()) e.build_id = mod_build_id(e.path);
    return e;
}

ResolvedEngine resolve_engine(int32_t kind, const std::string& explicit_path) {
    static const fs::path base = os::module_dir();
    return resolve_engine(kind, explicit_path, base);
}

fs::path engine_or_fail(const ResolvedEngine& e) {
    if (e.path.empty() && e.kind == BTS_ENGINE_KIND_RETAIL)
        fail(BTS_E_NOT_FOUND, "no mod BTStudioIO: the setting " + e.setting + " is empty and there is no bundled mod at " +
                                  (e.bundled.empty() ? std::string("(unknown)") : path_to_utf8(e.bundled)));
    if (e.path.empty())
        fail(BTS_E_NOT_FOUND, std::string("no ") + engine_label(e.kind) + " engine: the setting " + e.setting +
                                  " is empty and there is no bundled engine at " +
                                  (e.bundled.empty() ? std::string("(unknown)") : path_to_utf8(e.bundled)));
    return e.path;
}

std::string not_a_folder(const fs::path& root) {
    std::error_code ec;
    if (fs::is_directory(root, ec)) return "";
    return fs::exists(root, ec) ? "is a file" : "does not exist";
}

GameCheck check_game(const fs::path& root, int32_t kind, bool required_only) {
    check_kind(kind);
    GameCheck c;
    c.ok = true;
    for (const ItemDef& d : kItems) {
        if (!(d.kinds & (1u << kind)) || (required_only && !d.required)) continue;
        GameItem it;
        it.id = d.id;
        it.path = d.path;
        it.required = d.required;
        auto found = root.empty() ? std::nullopt : find_item(root, d);
        if (!found) {
            it.state = BTS_GAME_ITEM_MISSING;
        } else {
            it.path = *found;
            if (d.digest != kNoDigest) {
                fs::path file = root / path_from_utf8(*found);
                std::string h = d.digest == kSha256 ? sha256_file(file) : md5_file(file);
                if (h != d.want) {
                    it.state = BTS_GAME_ITEM_WRONG_HASH;
                    it.detail = std::string(d.digest == kSha256 ? "sha256 " : "md5 ") + (h.empty() ? "<unreadable>" : h) +
                                ", want " + d.want;
                }
            }
        }
        if (it.required && it.state != BTS_GAME_ITEM_OK) c.ok = false;
        c.items.push_back(std::move(it));
    }
    return c;
}

}  // namespace bts

// ---------------------------------------------------------------------------------------------------------------------
// The probe

using namespace bts;

namespace {

// The last lines of an engine log, at most 64 KiB read.
std::string log_tail(const fs::path& file, int lines) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return "";
    in.seekg(0, std::ios::end);
    std::streamoff size = in.tellg();
    std::streamoff from = std::max<std::streamoff>(0, size - 65536);
    in.seekg(from);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    size_t pos = text.size();
    while (pos > 0 && (text[pos - 1] == '\n' || text[pos - 1] == '\r')) --pos;
    text.resize(pos);
    for (int n = 0; pos > 0; --pos)
        if (text[pos - 1] == '\n' && ++n == lines) break;
    return text.substr(pos);
}

}  // namespace

bts_probe::bts_probe(const bts_probe_options& o) {
    kind = o.kind;
    level = o.level > 0 ? o.level : 1;
    try {
        check_kind(kind);
        if (level > 13) fail(BTS_E_ARG, "level " + std::to_string(level) + " is not 1..13");
        ResolvedEngine e = resolve_engine(kind, o.engine_path ? o.engine_path : "");
        source = e.source;
        EngineSpec spec;
        spec.exe = engine_or_fail(e);
        path = path_to_utf8(spec.exe);
        if (!e.exists) fail(BTS_E_NOT_FOUND, "the engine is missing: " + path);
        std::string root, scratch;
        {
            std::lock_guard lock(settings_mutex());
            const UserSettings& us = user_settings();
            root = o.game_root ? o.game_root : us.get(game_root_setting(kind));
            scratch = o.scratch_dir ? o.scratch_dir : us.get("scratch_dir");
        }
        if (root.empty()) fail(BTS_E_NOT_FOUND, "no game folder: the setting " + game_root_setting(kind) + " is empty");
        spec.game_root = fs::absolute(path_from_utf8(root));
        // The scratch directory of sessions and views: the engine's working directory and log, never the game folder.
        spec.scratch_dir = fs::absolute(scratch.empty() ? fs::temp_directory_path() / "btstudio" : path_from_utf8(scratch));
        spec.backend_flag = kind == BTS_ENGINE_KIND_PHYS2002 ? BTS_ENGINE_PHYS2002 : BTS_ENGINE_X87_SOFT;
        if (o.load_timeout_ms > 0) spec.load_timeout_ms = o.load_timeout_ms;
        for (int32_t i = 0; i < o.engine_arg_count; ++i) spec.extra_args.push_back(o.engine_args[i] ? o.engine_args[i] : "");
        std::error_code ec;
        fs::create_directories(spec.scratch_dir, ec);
        // The engine's default run: the record defaults (ball order ckid, default quirks).
        engine = std::make_unique<Engine>(spec, LoadKey{level, "", Quirks{}}, 1, false, signal);
    } catch (const std::exception& e) {
        error = e.what();
        state = BTS_PROBE_FAILED;
        total_ms = 0;
    }
}

bts_probe::~bts_probe() = default;  // the Engine retires and joins

void bts_probe::update() {
    if (state != BTS_PROBE_RUNNING) return;
    EngineOutput o = engine->take();
    if (!o.error.empty() && error.empty()) error = o.error;
    auto ms = [&] { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); };
    if (engine->loaded() && !bye) {
        // Loaded: that is the proof. The engine is sent BYE (by the worker, which then waits up to 3 s for the exit).
        load_ms = ms();
        bye = true;
        engine->retire();
    }
    if (!engine->worker_done()) return;
    total_ms = ms();
    build = engine->build();
    auto [p, sha] = engine->hello_info();
    proto = p;
    physics_sha256 = sha;
    if (cancelled && !bye) {
        state = BTS_PROBE_CANCELLED;
    } else if (bye && error.empty()) {
        state = BTS_PROBE_OK;
    } else {
        state = BTS_PROBE_FAILED;
        if (error.empty()) error = "the engine ended before LOADED";
        log_tail = ::log_tail(engine->scratch() / "engine.log", 20);
    }
}

bts_status bts_probe::wait(int timeout_ms) {
    // In slices: the engine raises the signal for its output and its end, but not for LOADED (that would wake every
    // session waiting on its engines for nothing), so the slice is what notices the load.
    auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        update();
        if (state != BTS_PROBE_RUNNING) return BTS_OK;
        auto now = Clock::now();
        if (now >= end) return BTS_E_TIMEOUT;
        std::unique_lock lock(signal->m);
        signal->cv.wait_until(lock, std::min(end, now + std::chrono::milliseconds(20)), [&] { return signal->raised; });
        signal->raised = false;
    }
}

void bts_probe::cancel() {
    if (state != BTS_PROBE_RUNNING || cancelled) return;
    cancelled = true;
    engine->retire();
}

void bts_probe::fill(bts_probe_result* out) {
    update();
    bts_probe_result r{};
    r.struct_size = std::min<uint32_t>(out->struct_size, sizeof r);
    r.state = state;
    r.kind = kind;
    r.level = level;
    r.engine_source = source;
    r.proto_version = proto;
    r.load_ms = load_ms;
    r.total_ms = total_ms;
    r.engine_path = path.c_str();
    r.engine_build = build.c_str();
    r.physics_sha256 = physics_sha256.c_str();
    r.error = error.c_str();
    r.log_tail = log_tail.c_str();
    std::memcpy(out, &r, r.struct_size);
}
