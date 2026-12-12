#include "retail.hpp"

#include "hash.hpp"
#include "settings.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>

using namespace bts;

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}

std::string first_line(const fs::path& file) {
    std::ifstream in(file);
    std::string line;
    std::getline(in, line);
    return trim(line);
}

// Whether a Windows executable is 32-bit x86, read from its PE header (the machine field). The focus guard is x86
// code: it serves the game, never a 64-bit stand-in such as the tests' fake player.
bool is_x86_executable(const fs::path& exe) {
    std::ifstream in(exe, std::ios::binary);
    char dos[64] = {};
    if (!in.read(dos, sizeof dos) || dos[0] != 'M' || dos[1] != 'Z') return false;
    uint32_t pe = 0;
    std::memcpy(&pe, dos + 0x3C, 4);
    char head[6] = {};
    if (!in.seekg(pe) || !in.read(head, sizeof head) || std::memcmp(head, "PE\0\0", 4) != 0) return false;
    return uint8_t(head[4]) == 0x4C && uint8_t(head[5]) == 0x01;  // IMAGE_FILE_MACHINE_I386, little-endian
}

// Bin/Player.ini: "Key=Value" lines under [Section] headers; keys are unique across the file and read without case.
std::map<std::string, std::string> read_player_ini(const fs::path& file) {
    std::map<std::string, std::string> out;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || trim(line).rfind('[', 0) == 0) continue;
        out[lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
    }
    return out;
}

int32_t ini_int(const std::map<std::string, std::string>& ini, const char* key) {
    auto it = ini.find(key);
    if (it == ini.end() || it->second.empty()) return -1;
    try {
        return std::stoi(it->second);
    } catch (const std::exception&) {
        return -1;
    }
}

// ModLoader/Configs/BML.cfg (BML+ 0.3.12 and 0.3.14 write the same form): "Category {", then "<type> <Key> <value>"
// lines, then "}". Returns "Category.Key" -> value.
std::map<std::string, std::string> read_bml_cfg(const fs::path& file) {
    std::map<std::string, std::string> out;
    std::ifstream in(file);
    std::string category;
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.back() == '{') {
            category = trim(line.substr(0, line.size() - 1));
            continue;
        }
        if (line == "}") {
            category.clear();
            continue;
        }
        size_t a = line.find(' ');
        size_t b = a == std::string::npos ? a : line.find(' ', a + 1);
        if (b == std::string::npos) continue;
        out[category + "." + line.substr(a + 1, b - a - 1)] = trim(line.substr(b + 1));
    }
    return out;
}

// "btsio-0314-52093bdc" -> "0.3.14": the BML+ release the mod build's SDK is.
std::string sdk_release(const std::string& build) {
    if (build.size() < 10 || build.rfind("btsio-", 0) != 0) return "";
    std::string sdk = build.substr(6, 4);
    if (!std::all_of(sdk.begin(), sdk.end(), [](char c) { return c >= '0' && c <= '9'; })) return "";
    return std::string(1, sdk[0]) + "." + sdk[1] + "." + std::to_string(std::stoi(sdk.substr(2)));
}

// A BML+ FileVersion ("0.3.14+a630008") of the release a mod build was made for.
bool bml_matches(const std::string& version, const std::string& release) {
    if (release.empty() || version.rfind(release, 0) != 0) return false;
    return version.size() == release.size() || !std::isdigit(static_cast<unsigned char>(version[release.size()]));
}

// The mods that drive the game's input themselves: playing is refused while one is in the copy.
const char* const kConflicts[] = {"BallrainIO", "TASSupport", "BallanceTAS"};

bool is_mod_file(const fs::path& p) {
    std::string ext = lower(path_to_utf8(p.extension()));
    return ext == ".bmodp" || ext == ".bmod";
}

std::string conflict_of(const fs::path& p) {
    for (const char* c : kConflicts)
        if (lower(path_to_utf8(p.stem())) == lower(c)) return c;
    return "";
}

fs::path player_exe(const fs::path& copy) { return copy / "Bin" / "Player.exe"; }

uint64_t running_player(const fs::path& copy) {
    auto pids = os::processes_of(player_exe(copy));
    return pids.empty() ? 0 : pids.front();
}

// The conflicting mods in a copy's ModLoader/Mods, as " A.bmodp B.bmodp"; "" when none.
std::string conflicts_in(const fs::path& copy) {
    std::error_code ec;
    std::string out;
    for (const auto& e : fs::directory_iterator(copy / "ModLoader" / "Mods", ec))
        if (is_mod_file(e.path()) && !conflict_of(e.path()).empty()) out += " " + path_to_utf8(e.path().filename());
    return out;
}

}  // namespace

namespace bts {

std::string mod_build_id(const fs::path& mod) {
    std::error_code ec;
    if (!fs::is_regular_file(mod, ec)) return "";
    if (std::string id = first_line(mod.parent_path() / "BUILD_ID"); id.rfind("btsio-", 0) == 0) return id;
    // The mod names its build in HELLO, so the id is in the binary: "btsio-" 4 digits "-" 8 hex digits.
    std::vector<uint8_t> data = read_file(mod);
    const std::string pat = "btsio-";
    auto it = data.begin();
    while ((it = std::search(it, data.end(), pat.begin(), pat.end())) != data.end()) {
        size_t at = size_t(it - data.begin());
        if (at + 19 <= data.size()) {
            std::string id(data.begin() + at, data.begin() + at + 19);
            bool ok = id[10] == '-';
            for (size_t i = 6; i < 19 && ok; ++i)
                if (i != 10) ok = std::isxdigit(static_cast<unsigned char>(id[i])) != 0;
            if (ok) return id;
        }
        ++it;
    }
    return "";
}

namespace {

// How the build in a copy that is not byte-equal to the Studio's file is named. The mod's binary is not byte for byte
// reproducible (a rebuild of the same sources differs in its time stamp), so the same id can name other bytes.
std::string other_build(const fs::path& installed, const std::string& studio_id) {
    const std::string id = mod_build_id(installed);
    if (id.empty()) return "a build of unknown id";
    if (id == studio_id) return "a rebuild with the same id " + id + " but other bytes";
    return "build " + id;
}

// Why the mod cannot go into this copy, "" when it can: a mod BML+ would not load, or a copy a run would refuse for its
// mods, is not a useful install. (A running Player.exe is refused separately: that one passes.)
std::string install_refusal(const fs::path& copy, const fs::path& mod, bts_status* code) {
    std::error_code ec;
    *code = BTS_E_NOT_FOUND;
    if (!fs::is_directory(copy / "ModLoader" / "Mods", ec))
        return "the game copy has no ModLoader/Mods folder (BML+ is not installed in it)";
    const fs::path bml = copy / "BuildingBlocks" / "BMLPlus.dll";
    if (!fs::is_regular_file(bml, ec)) return "the game copy has no BuildingBlocks/BMLPlus.dll (BML+ is not installed in it)";
    *code = BTS_E_NOT_READY;
    const std::string release = sdk_release(mod_build_id(mod)), version = os::file_version(bml);
    if (!bml_matches(version, release))
        return "the game copy's BML+ is " + (version.empty() ? std::string("of unknown version") : version) +
               (release.empty() ? ", and this mod file names no BML+ release"
                                : ", and this build of the mod is made for BML+ " + release) +
               ": it would not load there";
    if (std::string c = conflicts_in(copy); !c.empty())
        return "the game copy has mods that also drive the game's input:" + c +
               "; remove them from its ModLoader/Mods folder first";
    return "";
}

}  // namespace

RetailCopyCheck check_retail_copy(const fs::path& copy, const fs::path& mod) {
    RetailCopyCheck c;
    RetailCopyInfo& info = c.info;
    std::error_code ec;
    auto item = [&](const char* id, const std::string& path, bool required, int32_t state, std::string detail) {
        c.check.items.push_back({id, path, std::move(detail), required, state});
    };
    auto present = [&](const fs::path& p) { return fs::is_regular_file(p, ec); };

    // The player and its Player.ini (Ballrain sets the picture size in Bin/Player.ini and gets it; assumption that the
    // player reads that one and not the root's).
    const fs::path exe = player_exe(copy);
    info.player_version = present(exe) ? os::file_version(exe) : "";
    item("player_exe", "Bin/Player.exe", true, present(exe) ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_MISSING,
         info.player_version.empty() ? "" : "version " + info.player_version);
    const fs::path ini_file = copy / "Bin" / "Player.ini";
    auto ini = read_player_ini(ini_file);
    info.width = ini_int(ini, "width"), info.height = ini_int(ini, "height");
    info.fullscreen = ini_int(ini, "fullscreen"), info.skip_opening = ini_int(ini, "skipopening");
    if (!present(ini_file)) {
        item("player_ini", "Bin/Player.ini", true, BTS_GAME_ITEM_MISSING, "");
    } else {
        item("player_ini", "Bin/Player.ini", true, BTS_GAME_ITEM_OK,
             "Language=" + (ini.count("language") ? ini["language"] : std::string("(not set)")));
        // A hidden start of a full-screen game is not supported (assumption: it would take the screen).
        item("fullscreen", "Bin/Player.ini", true, info.fullscreen == 0 ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_BAD,
             info.fullscreen == 0 ? "FullScreen=0"
                                  : "FullScreen=" + std::to_string(info.fullscreen) +
                                        ": the game must run in a window; set FullScreen=0 in Bin/Player.ini");
        const bool shape = info.width > 0 && info.height > 0 && int64_t(info.width) * 3 == int64_t(info.height) * 4;
        item("picture_shape", "Bin/Player.ini", false, shape ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_BAD,
             std::to_string(info.width) + " x " + std::to_string(info.height) +
                 (shape ? "" : ": not 4:3; the pictures are letterboxed"));
        item("skip_opening", "Bin/Player.ini", false, info.skip_opening == 0 ? BTS_GAME_ITEM_BAD : BTS_GAME_ITEM_OK,
             info.skip_opening == 0 ? "SkipOpening=0: the intro plays at every start of the game"
                                    : "SkipOpening=" + std::to_string(info.skip_opening));
    }

    // The 2002 physics and the retail VxMath.dll, as the 2002 backend checks them.
    for (const GameItem& g : check_game(copy, BTS_ENGINE_KIND_PHYS2002, true).items)
        if (g.id == "vxmath_dll" || g.id == "physics_rt_dll") c.check.items.push_back(g);

    // BML+.
    const fs::path bml = copy / "BuildingBlocks" / "BMLPlus.dll";
    const std::string build = mod_build_id(mod), release = sdk_release(build);
    info.bml_version = present(bml) ? os::file_version(bml) : "";
    info.bml_supported = bml_matches(info.bml_version, release);
    if (!present(bml))
        item("bmlplus_dll", "BuildingBlocks/BMLPlus.dll", true, BTS_GAME_ITEM_MISSING, "BML+ is not installed");
    else
        item("bmlplus_dll", "BuildingBlocks/BMLPlus.dll", true, info.bml_supported ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_BAD,
             "version " + (info.bml_version.empty() ? std::string("unknown") : info.bml_version) +
                 (info.bml_supported ? "" : release.empty() ? "; the mod's BML+ release is not known"
                                                            : "; the mod is built for BML+ " + release));

    // BML.cfg: Overclock rewires the spawn and respawn delays, which moves frames (docs/retail-design.md 7). BML+ writes
    // the file on its first start; without it its default, off, applies, but only where BML+ is installed.
    const fs::path cfg_file = copy / "ModLoader" / "Configs" / "BML.cfg";
    if (!present(cfg_file) && !present(bml)) {
        item("bml_cfg", "ModLoader/Configs/BML.cfg", true, BTS_GAME_ITEM_MISSING,
             "BML+ is not installed, so it has no settings yet");
    } else if (!present(cfg_file)) {
        item("bml_cfg", "ModLoader/Configs/BML.cfg", true, BTS_GAME_ITEM_OK,
             "not written yet: BML+ writes it at its first start, with Overclock off");
    } else {
        auto cfg = read_bml_cfg(cfg_file);
        auto value = [&](const char* key) { return cfg.count(key) ? cfg[key] : std::string("(not set)"); };
        const std::string oc = value("Tweak.Overclock");
        const bool ok = oc == "0" || oc == "(not set)";
        item("bml_cfg", "ModLoader/Configs/BML.cfg", true, ok ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_BAD,
             "Overclock " + oc + ", FixLifeBallFreeze " + value("Tweak.FixLifeBallFreeze") + ", UnlockFrameRate " +
                 value("Graphics.UnlockFrameRate") +
                 (ok ? "" : ": Overclock moves the spawn and respawn frames; set it off in BML+'s settings"));
    }

    // The mod: the resolved build, byte for byte.
    const fs::path installed = copy / path_from_utf8(kModInCopy);
    if (!present(installed)) {
        item("mod", kModInCopy, true, BTS_GAME_ITEM_MISSING, "the mod BTStudioIO is not installed in this copy");
    } else {
        info.mod_build = mod_build_id(installed);
        const bool same = !mod.empty() && present(mod) && sha256_file(installed) == sha256_file(mod);
        info.mod_state = same ? 1 : 2;
        item("mod", kModInCopy, true, same ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_BAD,
             same ? "build " + build
             : mod.empty() || !present(mod)
                 ? "build " + (info.mod_build.empty() ? std::string("unknown") : info.mod_build) +
                       "; the Studio's own mod was not found to compare"
                 : other_build(installed, build) + ", not the Studio's file" +
                       (build.empty() || build == info.mod_build ? std::string() : " (build " + build + ")") +
                       ": install it again");
    }

    // Other mods: those that drive the game themselves are refused, the rest listed.
    std::vector<fs::path> mods;
    for (const auto& e : fs::directory_iterator(copy / "ModLoader" / "Mods", ec))
        if (e.is_regular_file(ec) && is_mod_file(e.path()) && e.path().filename() != kModFileName) mods.push_back(e.path());
    std::sort(mods.begin(), mods.end());
    for (const char* name : kConflicts) {
        std::string found;
        for (const auto& m : mods)
            if (conflict_of(m) == name) found = path_to_utf8(m.filename());
        std::string id = "conflict_" + lower(name);
        item(id.c_str(), found.empty() ? std::string("ModLoader/Mods/") + name + ".bmodp" : "ModLoader/Mods/" + found,
             true, found.empty() ? BTS_GAME_ITEM_OK : BTS_GAME_ITEM_BAD,
             found.empty() ? "" : "present: it also drives the game's input; remove it from ModLoader/Mods");
        if (!found.empty()) info.conflicts += found + "\n";
    }
    for (const auto& m : mods)
        if (conflict_of(m).empty()) info.other_mods += path_to_utf8(m.filename()) + "\n";

    // The game files the x87-soft backend reads (the level files reported, not required).
    for (GameItem& g : check_game(copy, BTS_ENGINE_KIND_X87SOFT, false).items) c.check.items.push_back(std::move(g));

    c.check.ok = true;
    for (const GameItem& g : c.check.items)
        if (g.required && g.state != BTS_GAME_ITEM_OK) c.check.ok = false;
    info.running_pid = running_player(copy);
    info.ok = c.check.ok;
    return c;
}

std::string install_plan(const fs::path& copy, const fs::path& mod) {
    std::error_code ec;
    const fs::path target = (copy / path_from_utf8(kModInCopy)).make_preferred();
    std::string build = mod_build_id(mod);
    std::string text = "Install the mod BTStudioIO" + (build.empty() ? std::string() : " (build " + build + ")") +
                       " into the game copy " + path_to_utf8(copy) + ":\n";
    text += "  copy " + path_to_utf8(mod) + "\n  to   " + path_to_utf8(target);
    const bool same = fs::is_regular_file(target, ec) && sha256_file(target) == sha256_file(mod);
    if (!fs::is_regular_file(target, ec)) text += " (new file)\n";
    else if (same) text += " (already this build: nothing to do)\n";
    else text += " (replaces " + other_build(target, build) + ")\n";
    text += "Nothing else in the copy changes.";
    // When nothing would be written, the copy's other problems are the copy check's to report, not a refusal.
    bts_status code = BTS_OK;
    if (std::string why = same ? std::string() : install_refusal(copy, mod, &code); !why.empty())
        text += "\nRefused: " + why + ".";
    else if (uint64_t pid = running_player(copy))
        text += "\nRefused now: the copy's Player.exe runs (process " + std::to_string(pid) + "); close the game first.";
    return text;
}

void install_mod(const fs::path& copy, const fs::path& mod) {
    std::error_code ec;
    if (!fs::is_regular_file(mod, ec)) fail(BTS_E_NOT_FOUND, "the mod file is missing: " + path_to_utf8(mod));
    const fs::path target = copy / path_from_utf8(kModInCopy);
    const bool same = fs::is_regular_file(target, ec) && sha256_file(target) == sha256_file(mod);  // as install_plan
    bts_status code = BTS_OK;
    if (std::string why = same ? std::string() : install_refusal(copy, mod, &code); !why.empty())
        fail(code, why + ": " + path_to_utf8(copy));
    if (uint64_t pid = running_player(copy))
        fail(BTS_E_BUSY, "the game copy's Player.exe runs (process " + std::to_string(pid) + "); close the game first");
    std::vector<uint8_t> data = read_file(mod);
    write_file(target, data.data(), data.size());
}

void uninstall_mod(const fs::path& copy) {
    if (uint64_t pid = running_player(copy))
        fail(BTS_E_BUSY, "the game copy's Player.exe runs (process " + std::to_string(pid) + "); close the game first");
    std::error_code ec;
    fs::remove(copy / path_from_utf8(kModInCopy), ec);
    if (ec) fail(BTS_E_IO, "cannot remove " + path_to_utf8(copy / path_from_utf8(kModInCopy)) + ": " + ec.message());
}

LoadKey retail_load_key(const Record& r) {
    if (!r.map.path.empty()) fail(BTS_E_UNSUPPORTED, "the original game cannot play a custom map");
    LoadKey k;
    k.level = r.level;
    k.ball_order = "";
    k.quirks.legacy_edit = r.quirks.legacy_edit;
    k.quirks.reset_precision = 0;
    k.quirks.orig_random = 1;
    k.quirks.extra_x87 = 1;
    k.quirks.default_mat = 1;
    k.quirks.screen_modes = -1;
    return k;
}

}  // namespace bts

// ---------------------------------------------------------------------------------------------------------------------
// The handle

namespace {

template <class T>
std::atomic_ref<T> at(T& v) {
    return std::atomic_ref<T>(v);
}

uint64_t align64(uint64_t v) { return (v + 63) & ~uint64_t{63}; }

// Paced runs wait for input for as long as the playhead rests: the engine client's stall rule is off for them, and the
// handle's own hang rule (the view's) applies instead.
constexpr int kNoStall = 24 * 3600 * 1000;
// A paced game's input block holds the record and this much more, so a record that grows while it plays does not
// need a new game (bounded by kRetailMaxFrames: the block lives in the 32-bit game).
constexpr int64_t kInputHeadroom = 16384;
// During playback the picture may lag the playhead by this many frames and still count as the current one (view.cpp).
constexpr int64_t kFollowLag = 64;
// The most one poll adds to the hang clock (view.cpp).
constexpr int kHangPollMs = 1000;
// Exact pictures kept by frame (as bts_view keeps them).
constexpr size_t kCacheSize = 16;

int64_t first_difference(const std::vector<bts_frame>& a, const std::vector<bts_frame>& b) {
    size_t n = std::min(a.size(), b.size()), i = 0;
    while (i < n && std::memcmp(&a[i], &b[i], sizeof(bts_frame)) == 0) ++i;
    return static_cast<int64_t>(i);
}

}  // namespace

bts_retail::bts_retail(RetailSpec spec) : spec_(std::move(spec)) {}

bts_retail::~bts_retail() = default;  // each Engine retires and joins: BYE, then the process handle after 3 s

void bts_retail::set_target(const Project& project, int32_t record, int64_t frame, uint32_t flags) {
    if (!(flags & BTS_RETAIL_TO_END)) return set_paced_target(project, record, frame, flags);
    const Record& r = project.record(record);
    LoadKey key = retail_load_key(r);
    const bool same = !paced_ && &project == project_ && record == record_ && r.version == version_ && key == key_ &&
                      r.frames.size() == frames_.size() &&
                      std::memcmp(r.frames.data(), frames_.data(), frames_.size() * sizeof(bts_frame)) == 0;
    if (same && state_ != BTS_RETAIL_FAILED) return;

    retire_game();
    paced_ = follow_ = false;
    project_ = &project;
    record_ = record;
    version_ = r.version;
    key_ = key;
    frames_ = r.frames;
    trace_ = std::make_unique<bts_trace>();
    trace_->level = r.level;
    trace_->version = r.version;
    done_ = has_result_ = run_given_ = loaded_ = false;
    done_msg_ = {};
    result_ = {};
    message_.clear(), build_.clear(), error_.clear(), result_error_.clear();
    logs_.clear();
    fps_ = -1;
    relaunch_ = false;
    cache_.clear();
    shown_.reset();
    state_ = BTS_RETAIL_LAUNCHING;
    pending_ = true;

    if (r.level < 1 || r.level > 13) failed("the record has no level (1..13) to play");
    else if (frames_.empty()) failed("the record has no frames");
    else if (int64_t(frames_.size()) > kRetailMaxFrames)
        failed("the record has " + std::to_string(frames_.size()) + " frames; the original game plays at most " +
               std::to_string(kRetailMaxFrames) + " in one run");
    if (state_ == BTS_RETAIL_FAILED) {
        pending_ = false;
        fail(r.level < 1 || r.level > 13 ? BTS_E_ARG : BTS_E_RANGE, message_);
    }
    // One Player.exe per copy: the launch waits for a retired game of this handle to end (update()).
    if (std::erase_if(exiting_, [](const auto& e) { return e->worker_done(); }); exiting_.empty()) {
        pending_ = false;
        try {
            launch();
        } catch (const Error& e) {
            failed(e.what());
            throw;
        }
    }
}

// Paced playback (docs/retail-design.md 7, "Behaviour of set_target"), after bts_view::set_target: another record
// starts a new game; an edit ahead of the game is written into its input (no new game); an edit or a target behind
// it starts a new game once both have been still for settle_ms; a target ahead is released to.
void bts_retail::set_paced_target(const Project& project, int32_t record, int64_t frame, uint32_t flags) {
    const Record& r = project.record(record);
    if (r.level < 1 || r.level > 13) fail(BTS_E_ARG, "the record has no level (1..13) to play");
    if (r.frames.empty()) fail(BTS_E_RANGE, "the record has no frames");
    if (int64_t(r.frames.size()) > kRetailMaxFrames)
        fail(BTS_E_RANGE, "the record has " + std::to_string(r.frames.size()) + " frames; the original game plays at most " +
                              std::to_string(kRetailMaxFrames) + " in one run");
    frame = std::clamp<int64_t>(frame, 0, int64_t(r.frames.size()) - 1);
    follow_ = (flags & BTS_RETAIL_FOLLOW) != 0;
    const LoadKey key = retail_load_key(r);
    const bool same = paced_ && &project == project_ && record == record_ && key == key_;
    const auto now = Clock::now();

    if (!same) {
        // Another record (or a batch run before): a new game and a new trace. A copy that cannot play is said at once
        // when no game of this handle is still exiting (that one would read as the copy in use).
        retire_game();
        paced_ = true;
        project_ = &project;
        record_ = record;
        version_ = r.version;
        key_ = key;
        frames_ = r.frames;
        trace_ = std::make_unique<bts_trace>();
        trace_->level = r.level;
        trace_->version = r.version;
        done_ = has_result_ = false;
        done_msg_ = {};
        result_ = {};
        message_.clear(), build_.clear(), error_.clear(), result_error_.clear();
        logs_.clear();
        fps_ = -1;
        cache_.clear();
        shown_.reset();
        end_ = -1;
        end_tried_ = hung_ = false;
        prefix_difference_ = -1;
        target_ = frame;
        state_ = BTS_RETAIL_LAUNCHING;
        relaunch_edit_ = edit_due_ = false;
        stale_from_ = INT64_MAX;
        relaunch_ = pending_ = false;
        if (std::erase_if(exiting_, [](const auto& e) { return e->worker_done(); }); exiting_.empty()) {
            try {
                preflight();
            } catch (const Error& e) {
                failed(e.what());  // the next seek tries again
                throw;
            }
        }
        relaunch(true);
        return;
    }

    const bool changed = r.version != version_ || r.frames.size() != frames_.size() ||
                         std::memcmp(r.frames.data(), frames_.data(), frames_.size() * sizeof(bts_frame)) != 0;
    if (changed) {
        // The frames from the first changed one on: their pictures, records and events are not this version's.
        const int64_t keep = first_difference(frames_, r.frames);
        frames_ = r.frames;
        version_ = r.version;
        for (auto it = cache_.begin(); it != cache_.end();) it = it->first >= keep ? cache_.erase(it) : std::next(it);
        if (shown_ && shown_->frame >= keep) shown_.reset();
        trace_->invalidate(keep);
        trace_->version = version_;
        if (end_ >= keep) end_ = -1, end_tried_ = false;
        bool written = false;
        if (engine_ && !done_) {
            // Ahead of the game: the input it has not read yet is rewritten in place (write_ahead's rule).
            if (keep >= released_) written = true;
            else if (int64_t(frames_.size()) >= released_)
                written = engine_->write_ahead(keep, frames_.data(), released_, released_) == Engine::Ahead::Written;
        } else if (end_ >= 0 && keep > end_) {
            written = true;  // the run ended before the edit: nothing it played changes
        }
        // The note says what became of the latest edit; a failure's reason is kept until a new game starts.
        if (state_ != BTS_RETAIL_FAILED)
            message_ = written ? "edit applied ahead of the game at frame " + std::to_string(keep) : std::string();
        if (!written) {
            relaunch_edit_ = edit_due_ = true;
            stale_from_ = std::min(stale_from_, keep);
            relaunch(false);
        }
    }

    if (frame == target_ && !changed) return;
    target_ = frame;
    if (state_ == BTS_RETAIL_FAILED) {
        // A failed game is tried again by a seek, or by any move after a hang; not by playback, which would start a
        // game per UI frame.
        if (!hung_ && follow_) return;
        state_ = BTS_RETAIL_LAUNCHING;
        message_.clear();
        hung_ = false;
        relaunch(false);
        return;
    }
    if (relaunch_) {
        // A target that lies ahead of the running game on this version needs none (a backward scrub that came back).
        if (!relaunch_edit_ && engine_ && !done_ && frame > played()) relaunch_ = false;
        else changed_at_ = now;
        if (relaunch_) return;
    }
    const int64_t want = drawn_target();
    if (cache_.count(want)) return;
    if (engine_ && !done_) {
        if (want > played()) release_to(want);
        else relaunch(false);  // behind the game and not kept: played again from the start
    } else if (end_ >= 0 && target_ > end_) {
        if (!end_tried_) end_tried_ = true, relaunch(false);  // the run's last frame, drawn once
    } else {
        relaunch(false);
    }
}

void bts_retail::relaunch(bool now) {
    relaunch_ = true;
    changed_at_ = now ? Clock::now() - std::chrono::milliseconds(spec_.settle_ms) : Clock::now();
}

int64_t bts_retail::played() const {
    int64_t p = run_records_ - 1;
    if (view_) p = std::max<int64_t>(p, at(reinterpret_cast<bts_view_header*>(view_->data())->engine_frame).load());
    return p;
}

int64_t bts_retail::drawn_target() const { return end_ >= 0 && target_ > end_ ? end_ : target_; }

void bts_retail::retire_game() {
    if (engine_) {
        engine_->retire();
        exiting_.push_back(std::move(engine_));
    }
    view_.reset();
}

void bts_retail::release_to(int64_t frame) {
    if (view_) at(reinterpret_cast<bts_view_header*>(view_->data())->target).store(frame, std::memory_order_release);
    if (!run_given_ || frame + 1 <= released_) return;
    const int64_t n = std::min<int64_t>(frame + 1, int64_t(frames_.size()));
    if (engine_->write_ahead(released_, frames_.data(), released_, n) == Engine::Ahead::Written) released_ = n;
    else relaunch(true);  // beyond the input block of this game
}

void bts_retail::preflight() const {
    std::error_code ec;
    const fs::path exe = player_exe(spec_.copy);
    if (!fs::is_regular_file(exe, ec)) fail(BTS_E_NOT_FOUND, "the game copy has no Bin/Player.exe: " + path_to_utf8(spec_.copy));
    // Read only: a Player.exe of this copy that runs is not ours (ours have ended before a launch) and is left alone.
    if (uint64_t pid = running_player(spec_.copy))
        fail(BTS_E_BUSY, "the game copy is in use: its Player.exe runs as process " + std::to_string(pid) +
                             "; close that game first (" + path_to_utf8(spec_.copy) + ")");
    const fs::path installed = spec_.copy / path_from_utf8(kModInCopy);
    if (!fs::is_regular_file(installed, ec))
        fail(BTS_E_NOT_READY, "the mod BTStudioIO is not installed in the game copy " + path_to_utf8(spec_.copy) +
                                  "; install it first");
    if (sha256_file(installed) != sha256_file(spec_.mod)) {
        const std::string mine = mod_build_id(spec_.mod), theirs = other_build(installed, mine);
        fail(BTS_E_NOT_READY, "the game copy holds another build of the mod BTStudioIO (" + theirs +
                                  (mine.empty() || mod_build_id(installed) == mine ? std::string()
                                                                                   : ", this Studio's is " + mine) +
                                  "); install it again");
    }
    if (std::string conflicts = conflicts_in(spec_.copy); !conflicts.empty())
        fail(BTS_E_NOT_READY, "the game copy has mods that also drive the game's input:" + conflicts +
                                  "; remove them from its ModLoader/Mods folder first");
    auto ini = read_player_ini(spec_.copy / "Bin" / "Player.ini");
    if (int32_t full = ini_int(ini, "fullscreen"); full > 0)
        fail(BTS_E_NOT_READY, "the game copy's Bin/Player.ini has FullScreen=" + std::to_string(full) +
                                  "; the game must run in a window (FullScreen=0)");
    if (focus_guarded())
        for (const char* name : {kFocusStart, kFocusHook})
            if (!fs::is_regular_file(spec_.mod.parent_path() / name, ec))
                fail(BTS_E_NOT_READY, std::string("the mod's folder has no ") + name + " (" +
                                          path_to_utf8(spec_.mod.parent_path()) +
                                          "): without it the hidden game could take the keyboard focus. Use a "
                                          "complete build of the mod, or start the game visible");
}

bool bts_retail::focus_guarded() const {
    return !(spec_.flags & BTS_RETAIL_VISIBLE) && is_x86_executable(player_exe(spec_.copy));
}

void bts_retail::launch() {
    preflight();
    EngineSpec es;
    es.launch = EngineSpec::Launch::retail;
    es.exe = player_exe(spec_.copy);
    es.cwd = spec_.copy / "Bin";  // started elsewhere the player fails ("Failed to initialize player!")
    es.scratch_dir = spec_.scratch_dir;
    es.backend_flag = BTS_ENGINE_RETAIL;
    es.load_timeout_ms = spec_.load_timeout_ms;
    es.stall_timeout_ms = paced_ ? kNoStall : spec_.stall_timeout_ms;
    es.hidden = !(spec_.flags & BTS_RETAIL_VISIBLE);
    if (focus_guarded()) {
        es.focus_start = spec_.mod.parent_path() / kFocusStart;
        es.focus_hook = spec_.mod.parent_path() / kFocusHook;
    }
    std::string options;
    auto option = [&](const std::string& word) { options += (options.empty() ? "" : ",") + word; };
    if (spec_.flags & BTS_RETAIL_KEEP_FOCUS) option(BTS_RETAIL_OPT_KEEP_FOCUS);
    if (spec_.flags & BTS_RETAIL_SOUND) option(BTS_RETAIL_OPT_SOUND);
    // The mod's diagnosis word (mod/src/player.cpp): it also draws and reads back every frame of a run with pictures.
    if (paced_ && spec_.width > 0 && (spec_.flags & BTS_RETAIL_DRAW_ALL)) option("draw_every=1");

    // A paced run with pictures gets a view block (bts_view_header, as the render engine's): the target, the frame
    // played and two picture slots. A batch run has none, and an empty value removes a variable this process carries.
    std::string view_name;
    view_.reset();
    seen_ = 0;
    unlinked_ = false;
    const int64_t target = paced_ ? drawn_target() : -1;
    if (paced_ && spec_.width > 0) {
        const uint64_t first = align64(sizeof(bts_view_header));
        const uint64_t slot = align64(uint64_t(spec_.width) * uint64_t(spec_.height) * 4);
        const uint64_t total = first + slot * BTS_VIEW_SLOTS;
        view_ = os::create_shared_memory(os::unique_name() + "-v", static_cast<size_t>(total));
        auto* h = reinterpret_cast<bts_view_header*>(view_->data());
        std::memset(h, 0, sizeof *h);
        h->magic = BTS_VIEW_MAGIC;
        h->version = BTS_VIEW_VERSION;
        h->total_size = total;
        h->width = static_cast<uint32_t>(spec_.width);
        h->height = static_cast<uint32_t>(spec_.height);
        h->target = target;
        h->engine_frame = -1;
        for (int i = 0; i < BTS_VIEW_SLOTS; ++i) h->slots[i].offset = first + slot * static_cast<uint64_t>(i);
        view_name = view_->name();
    }
    es.env = {{BTS_RETAIL_ENV_PARENT_PID, std::to_string(os::current_pid())},
              {BTS_RETAIL_ENV_OPTIONS, options},
              {BTS_RETAIL_ENV_VIEW_SHM, view_name}};
    std::error_code ec;
    fs::create_directories(es.scratch_dir, ec);
    const int64_t capacity = paced_ ? std::min<int64_t>(int64_t(frames_.size()) + kInputHeadroom, kRetailMaxFrames)
                                    : static_cast<int64_t>(frames_.size());
    engine_ = std::make_unique<Engine>(es, key_, capacity, false, signal_);
    launched_at_ = Clock::now();
    ++launches_;
    done_ = has_result_ = run_given_ = loaded_ = edit_due_ = false;
    stale_from_ = INT64_MAX;
    done_msg_ = {};
    result_ = {};
    launch_target_ = target;
    released_ = 0;
    run_records_ = 0;
    reached_ = false;
    progress_frame_ = -2;
    stalled_ = Clock::duration::zero();
    last_poll_ = Clock::now();
    // The first RUN goes out the moment LOADED comes (the worker sends it), as the references never waited at the
    // menu (docs/retail-design.md 5.1, M1); only the diagnosis delay holds it.
    if (spec_.run_delay_ms <= 0) {
        if (paced_) {
            released_ = target + 1;
            engine_->start_run(next_run_++, BTS_RUN_WAIT_FOR_INPUT | BTS_RUN_STOP_AT_FINISH | BTS_RUN_STOP_AT_GAMEOVER,
                               std::vector<bts_frame>(frames_.begin(), frames_.begin() + released_));
        } else {
            engine_->start_run(next_run_++, BTS_RUN_STOP_AT_FINISH | BTS_RUN_STOP_AT_GAMEOVER, frames_);
        }
        run_given_ = true;
    }
}

void bts_retail::failed(const std::string& text) {
    state_ = BTS_RETAIL_FAILED;
    message_ = text;
    if (trace_) {
        trace_->state = BTS_TRACE_FAILED;
        trace_->error = text;
    }
}

std::string bts_retail::failure_text(const std::string& error) const {
    // The engine client's wording names protocol steps; the waits are said here in the user's terms.
    auto has = [&](const char* part) { return error.find(part) != std::string::npos; };
    const int t = spec_.load_timeout_ms;
    const std::string limit = t % 1000 ? std::to_string(t) + " ms" : std::to_string(t / 1000) + " s";
    const bool early = has("connect") || has("waiting for HELLO");  // the mod never answered
    std::string text = error;
    if (has("timed out waiting for LOADED")) text = "the game did not reach its main menu within " + limit;
    else if (has("timed out waiting for HELLO") || has("did not connect within"))
        text = "the mod BTStudioIO did not answer within " + limit;
    // The engine client's checks of what the other side sent; here the other side is the mod, built for another
    // version of the Studio or broken.
    const std::pair<const char*, const char*> unreadable[] = {
        {"engine speaks protocol", "speaks another version of the Studio's messages"},
        {"short HELLO", "sent a message too short"},
        {"short LOADED", "sent a message too short"},
        {"short DONE", "sent a message too short"},
        {"engine sent a message of", "sent a message too long"},
        {"engine sent DONE for run", "ended another run than the one it was given"},
        {"engine counters past the shared block", "wrote more frames than the shared memory holds"}};
    for (auto [part, what] : unreadable)
        if (has(part))
            text = std::string("the mod BTStudioIO in the game copy ") + what +
                   "; install the mod that came with this Studio into the copy again";
    for (auto [from, to] : {std::pair<const char*, const char*>{"while waiting for HELLO", "before the mod BTStudioIO answered"},
                            {"while waiting for LOADED", "before it reached its main menu"}})
        if (size_t at = text.find(from); at != std::string::npos) text.replace(at, std::strlen(from), to);
    std::error_code ec;
    if (early) {
        text += ". Check that BML+ loads the mod (the copy check), and start the game visible to see a dialog it may "
                "show. A crash in d3d8.dll at the start comes from an overlay (such as RivaTuner Statistics Server) "
                "hooking the game: close the overlay and try again";
    }
    if (!logs_.empty()) text += ". The mod's last line: " + logs_.back();
    if (uint64_t pid = engine_ ? engine_->pid() : 0) {
        fs::path dump = spec_.copy / "Bin" / ("crash-" + std::to_string(pid) + ".dmp");
        if (fs::is_regular_file(dump, ec)) text += ". The game wrote a crash dump: " + path_to_utf8(dump);
    }
    text += ". The game's log: " + path_to_utf8(spec_.copy / "ModLoader" / "ModLoader.log");
    return text;
}

void bts_retail::finish(const bts_msg_done& d, const std::string& error) {
    done_ = true;
    done_msg_ = d;
    bts_trace& t = *trace_;
    t.end_reason = d.end_reason;
    t.finish_frame = d.finish_frame;
    t.sr_ms = d.sr_ms;
    t.trace_hash = d.trace_hash;
    t.engine_build = build_;
    if (has_result_ && result_.ms_run > 0) fps_ = double(d.frames_played) * 1000.0 / result_.ms_run;
    if (d.end_reason == BTS_END_ERROR) {
        result_error_ = failure_text(error.empty() ? std::string(d.error) : error);
        failed(result_error_);
    } else {
        state_ = BTS_RETAIL_ENDED;
        t.state = BTS_TRACE_COMPLETE;
    }
}

void bts_retail::update() {
    std::erase_if(exiting_, [](const auto& e) { return e->worker_done(); });
    if (paced_) return update_paced();
    if (pending_ && exiting_.empty()) {
        pending_ = false;
        try {
            launch();
        } catch (const Error& e) {
            failed(e.what());
        }
    }
    if (!engine_) return;
    if (!loaded_ && engine_->loaded()) {
        loaded_ = true;
        loaded_at_ = Clock::now();
        last_launch_ms_ = std::chrono::duration<double, std::milli>(loaded_at_ - launched_at_).count();
    }
    if (!run_given_ && loaded_ && Clock::now() - loaded_at_ >= std::chrono::milliseconds(spec_.run_delay_ms)) {
        engine_->start_run(next_run_++, BTS_RUN_STOP_AT_FINISH | BTS_RUN_STOP_AT_GAMEOVER, frames_);
        run_given_ = true;
    }
    if (build_.empty()) build_ = engine_->build();

    EngineOutput o = engine_->take();
    bts_trace& t = *trace_;
    for (size_t i = 0; i < o.records.size(); ++i) t.put(o.first_frame + int64_t(i), o.records[i]);
    if (!o.records.empty()) t.advance_valid(t.count), t.state = BTS_TRACE_RUNNING;
    for (size_t pos = 0; pos + sizeof(bts_event) <= o.events.size();) {
        bts_event ev;
        std::memcpy(&ev, o.events.data() + pos, sizeof ev);
        if (ev.size < sizeof ev || ev.size % 8 || pos + ev.size > o.events.size() || sizeof ev + ev.text_length > ev.size)
            break;  // malformed: the rest of the batch is dropped, as a session does
        t.add_event(ev, std::string(reinterpret_cast<const char*>(o.events.data() + pos + sizeof ev), ev.text_length));
        pos += ev.size;
    }
    for (auto& [level, text] : o.logs) {
        logs_.push_back(text);
        if (logs_.size() > 64) logs_.pop_front();
    }
    for (auto& [type, payload] : o.extra)
        if (type == BTS_MSG_RETAIL_RESULT && payload.size() >= sizeof result_) {
            std::memcpy(&result_, payload.data(), sizeof result_);
            has_result_ = true;
        }
    if (o.done && !done_) finish(o.done_msg, o.error);
    else if (!o.error.empty() && !done_) {
        result_error_ = failure_text(o.error);
        failed(result_error_);
    }
    if (done_ || state_ == BTS_RETAIL_FAILED) {
        // The worker sends BYE after DONE and ends the process by its handle 3 s later; it is kept until then.
        engine_->retire();
        exiting_.push_back(std::move(engine_));
        return;
    }
    state_ = !loaded_ ? BTS_RETAIL_LAUNCHING : t.count == 0 ? BTS_RETAIL_MENU : BTS_RETAIL_FAST_FORWARD;
}

// The newest picture of the view block, when it is whole (the slot's seqlock, as bts_view::copy_picture).
void bts_retail::take_picture() {
    auto* h = reinterpret_cast<bts_view_header*>(view_->data());
    if (!unlinked_ && at(h->attached).load(std::memory_order_acquire)) view_->unlink(), unlinked_ = true;
    const uint64_t n = at(h->published).load(std::memory_order_acquire);
    if (n == seen_ || n == 0) return;
    bts_view_slot& s = h->slots[(n - 1) % BTS_VIEW_SLOTS];
    const uint64_t seq = at(s.seq).load(std::memory_order_acquire);
    if (seq & 1) return;  // being written: the next poll
    auto pic = std::make_shared<RetailPicture>();
    pic->frame = s.frame;
    pic->width = static_cast<int>(s.width);
    pic->height = static_cast<int>(s.height);
    const size_t bytes = size_t(pic->width) * size_t(pic->height) * 4;
    if (pic->width != spec_.width || pic->height != spec_.height || s.kind != BTS_VIEW_PIC_EXACT ||
        s.offset + bytes > h->total_size)
        return;
    pic->rgba.resize(bytes);
    std::memcpy(pic->rgba.data(), view_->data() + s.offset, bytes);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (at(s.seq).load() != seq) return;
    seen_ = n;
    if (pic->frame >= int64_t(frames_.size())) return;
    cache_[pic->frame] = pic;
    const int64_t want = drawn_target();
    while (cache_.size() > kCacheSize) {
        auto drop = cache_.begin();  // the frame furthest from the target goes
        if (std::abs(std::prev(cache_.end())->first - want) > std::abs(drop->first - want)) drop = std::prev(cache_.end());
        cache_.erase(drop);
    }
}

void bts_retail::update_paced() {
    const auto now = Clock::now();
    // A due relaunch: the old game is asked to exit, and the new one starts when it has (one Player.exe per copy).
    if (relaunch_ && now - changed_at_ >= std::chrono::milliseconds(spec_.settle_ms)) {
        relaunch_ = relaunch_edit_ = false;
        retire_game();
        if (state_ == BTS_RETAIL_FAILED) state_ = BTS_RETAIL_LAUNCHING, hung_ = false;
        message_.clear();  // a failure's reason or an edit's note belonged to the game being replaced
        // The trace keeps what is valid for this version; the new game's records below it are compared, not taken,
        // and so are its events, which also come past the last record (the SR tail's): those of an ended run of this
        // version are in the trace too.
        accept_from_ = events_from_ = trace_->valid;
        for (const auto& e : trace_->events) events_from_ = std::max<int64_t>(events_from_, e.ev.frame + 1);
        prefix_difference_ = -1;
        pending_ = true;
    }
    if (pending_ && exiting_.empty()) {
        pending_ = false;
        try {
            launch();
        } catch (const Error& e) {
            failed(e.what());
        }
    }
    if (!engine_) return;
    if (!loaded_ && engine_->loaded()) {
        loaded_ = true;
        loaded_at_ = Clock::now();
        last_launch_ms_ = std::chrono::duration<double, std::milli>(loaded_at_ - launched_at_).count();
    }
    if (!run_given_ && loaded_ && Clock::now() - loaded_at_ >= std::chrono::milliseconds(spec_.run_delay_ms)) {
        released_ = launch_target_ + 1;
        engine_->start_run(next_run_++, BTS_RUN_WAIT_FOR_INPUT | BTS_RUN_STOP_AT_FINISH | BTS_RUN_STOP_AT_GAMEOVER,
                           std::vector<bts_frame>(frames_.begin(), frames_.begin() + released_));
        run_given_ = true;
    }
    if (run_given_ && drawn_target() + 1 > released_ && !relaunch_) release_to(drawn_target());
    if (build_.empty()) build_ = engine_->build();

    EngineOutput o = engine_->take();
    bts_trace& t = *trace_;
    if (!o.records.empty() && run_records_ == 0) first_record_at_ = now;
    for (size_t i = 0; i < o.records.size(); ++i) {
        const int64_t f = o.first_frame + int64_t(i);
        bts_trace_record rec = o.records[i];
        run_records_ = std::max(run_records_, f + 1);
        if (f >= stale_from_) continue;  // played before the edit reached it (the picture can come before its record)
        if (f < accept_from_ && f < t.count) {
            // The prefix an earlier game of this version played: compared, not taken (retail is not single-valued;
            // a difference is reported, and the new game's frames replace the old from there). Frame 0's clock is the
            // menu's and differs between starts (docs/retail-design.md 10).
            if (f == 0) {
                bts_trace_record old;
                t.get(0, &old);
                rec.ivp_time = old.ivp_time;
                rec.psis_this_frame = old.psis_this_frame;
            }
            if (t.differs(f, rec).empty()) continue;
            if (prefix_difference_ < 0) prefix_difference_ = f;
            t.invalidate(f);
            accept_from_ = events_from_ = f;
            rec = o.records[i];
        }
        t.put(f, rec);
    }
    const int64_t taken = std::min(run_records_, stale_from_);
    if (!o.records.empty() && taken > accept_from_) t.advance_valid(taken), t.state = BTS_TRACE_RUNNING;
    for (size_t pos = 0; pos + sizeof(bts_event) <= o.events.size();) {
        bts_event ev;
        std::memcpy(&ev, o.events.data() + pos, sizeof ev);
        if (ev.size < sizeof ev || ev.size % 8 || pos + ev.size > o.events.size() || sizeof ev + ev.text_length > ev.size)
            break;
        if (ev.frame >= events_from_ && ev.frame < stale_from_)  // the prefix's are in the trace already
            t.add_event(ev, std::string(reinterpret_cast<const char*>(o.events.data() + pos + sizeof ev), ev.text_length));
        pos += ev.size;
    }
    for (auto& [level, text] : o.logs) {
        logs_.push_back(text);
        if (logs_.size() > 64) logs_.pop_front();
    }
    for (auto& [type, payload] : o.extra)
        if (type == BTS_MSG_RETAIL_RESULT && payload.size() >= sizeof result_) {
            std::memcpy(&result_, payload.data(), sizeof result_);
            has_result_ = true;
        }
    if (view_) {
        take_picture();
        auto* h = reinterpret_cast<bts_view_header*>(view_->data());
        if (at(h->failed).load(std::memory_order_acquire) && state_ != BTS_RETAIL_FAILED) {
            char text[sizeof h->error + 1] = {};
            std::memcpy(text, h->error, sizeof h->error);
            failed(std::string("the game's picture could not be read: ") + text);
        }
    }
    const int64_t p = played();
    if (!reached_ && p >= launch_target_ && run_records_ > 0) {
        reached_ = true;
        const double ms = std::chrono::duration<double, std::milli>(now - first_record_at_).count();
        if (ms > 0) fps_ = double(p + 1) * 1000.0 / ms;
    }
    if (o.done && !done_) finish(o.done_msg, o.error);
    else if (!o.error.empty() && !done_ && state_ != BTS_RETAIL_FAILED) {
        result_error_ = failure_text(o.error);
        failed(result_error_);
    }

    // The hang rule of the view (43bf37e): no new frame for hang_timeout_ms of polling while frames are owed; a
    // paused playhead owes none, and a poll counts at most kHangPollMs.
    const bool owed = loaded_ && !done_ && released_ > p + 1;
    if (p != progress_frame_ || !owed) {
        progress_frame_ = p;
        stalled_ = Clock::duration::zero();
    } else {
        stalled_ += std::min<Clock::duration>(now - last_poll_, std::chrono::milliseconds(kHangPollMs));
    }
    last_poll_ = now;
    if (state_ != BTS_RETAIL_FAILED && owed && stalled_ > std::chrono::milliseconds(spec_.hang_timeout_ms)) {
        hung_ = true;
        failed("the game made no progress for " + std::to_string(spec_.hang_timeout_ms / 1000) + " s (at frame " +
               std::to_string(p) + ") and was ended");
    }

    if (done_ || state_ == BTS_RETAIL_FAILED) {
        if (done_ && state_ != BTS_RETAIL_FAILED) {
            end_ = run_records_ - 1;
            for (auto it = cache_.upper_bound(end_); it != cache_.end();) it = cache_.erase(it);
            // A target past the end, or one the run did not draw: the end's picture (once), or the target again, after
            // the settle time like any relaunch (a caller that only wanted the run's end has its result before).
            if (spec_.width > 0 && drawn_target() <= end_ && !cache_.count(drawn_target()) &&
                !(target_ > end_ && end_tried_)) {
                if (target_ > end_) end_tried_ = true;
                relaunch(false);
            }
        }
        retire_game();  // after DONE: BYE, and the process handle 3 s later
        return;
    }
    state_ = !loaded_ ? BTS_RETAIL_LAUNCHING
             : run_records_ == 0 ? BTS_RETAIL_MENU
             : p < drawn_target() ? BTS_RETAIL_FAST_FORWARD
                                  : BTS_RETAIL_PLAYING;
}

bool bts_retail::target_ready() const {
    if (!paced_ || relaunch_ || pending_) return false;
    // The target's record too (pictures come straight from the view block, records through the engine client).
    const int64_t want = drawn_target();
    if (!trace_ || trace_->valid <= want) return false;
    if (spec_.width > 0) return cache_.count(want) || (end_ >= 0 && target_ > end_ && end_tried_ && !engine_);
    return played() >= want;
}

void bts_retail::poll(bts_retail_status* out) {
    update();
    const int64_t played_frames = trace_ ? trace_->count : 0;
    bts_retail_status s{};
    s.struct_size = sizeof s;
    if (paced_) {
        const int64_t want = drawn_target();
        s.state = relaunch_ || pending_ ? (state_ == BTS_RETAIL_FAILED ? state_ : BTS_RETAIL_LAUNCHING)
                  : !engine_ && state_ != BTS_RETAIL_FAILED && done_ ? BTS_RETAIL_ENDED
                                                                      : state_;
        s.engine_frame = engine_ ? played() : end_;
        s.target = target_;
        s.fast_forward_to = want;
        s.progress = want >= 0 && engine_ ? int32_t(std::clamp<int64_t>((played() + 1) * 1000 / (want + 1), 0, 1000)) : 0;
        s.prefix_difference = prefix_difference_;
        // The picture: the target's, the run's last frame's for a target past it, during playback the newest a few
        // frames behind, else the last one shown, marked OLD.
        std::shared_ptr<RetailPicture> pick;
        uint32_t flags = 0;
        auto newest = cache_.upper_bound(target_);
        if (cache_.count(target_)) pick = cache_[target_], flags = BTS_VIEW_EXACT;
        else if (want != target_ && cache_.count(want)) pick = cache_[want], flags = BTS_VIEW_EXACT | BTS_VIEW_OLD;
        else if (follow_ && newest != cache_.begin() && target_ - std::prev(newest)->first <= kFollowLag)
            pick = std::prev(newest)->second, flags = BTS_VIEW_EXACT;
        else if (shown_) pick = shown_, flags = BTS_VIEW_EXACT | BTS_VIEW_OLD;
        if (pick != shown_ || flags != shown_flags_) ++serial_;
        shown_ = pick;
        shown_flags_ = flags;
        if (pick) {
            s.rgba = pick->rgba.data();
            s.width = pick->width;
            s.height = pick->height;
            s.stride = pick->width * 4;
            s.frame = pick->frame;
        } else {
            s.frame = -1;
        }
        s.flags = flags;
        s.serial = serial_;
    } else {
        s.state = state_;
        s.progress = frames_.empty() ? 0 : int32_t(std::min<int64_t>(1000, played_frames * 1000 / int64_t(frames_.size())));
        s.target = frames_.empty() ? -1 : int64_t(frames_.size()) - 1;
        s.engine_frame = played_frames - 1;
        s.fast_forward_to = s.target;
        s.prefix_difference = -1;
        s.frame = -1;
    }
    s.message = message_.c_str();
    s.engine_build = build_.c_str();
    s.launches = launches_;
    s.last_launch_ms = last_launch_ms_;
    s.last_fast_forward_fps = fps_;
    s.headless_difference = -1;
    s.headless_field = "";
    uint32_t size = std::min<uint32_t>(out->struct_size, sizeof s);
    std::memcpy(out, &s, size);
    out->struct_size = size;
}

bts_status bts_retail::wait(int timeout_ms) {
    // In slices: the engine raises the signal for its output and its end, but not for LOADED or a picture.
    auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        update();
        // A due game (relaunch_, then pending_ until the old one has exited) is not an end: poll says LAUNCHING then.
        if (state_ == BTS_RETAIL_IDLE || state_ == BTS_RETAIL_FAILED ||
            (state_ == BTS_RETAIL_ENDED && !relaunch_ && !pending_) || target_ready())
            return BTS_OK;
        auto now = Clock::now();
        if (now >= end) return BTS_E_TIMEOUT;
        std::unique_lock lock(signal_->m);
        signal_->cv.wait_until(lock, std::min(end, now + std::chrono::milliseconds(paced_ ? 2 : 20)),
                               [&] { return signal_->raised; });
        signal_->raised = false;
    }
}

bool bts_retail::result(bts_retail_run_result* out) {
    update();
    if (state_ != BTS_RETAIL_ENDED && state_ != BTS_RETAIL_FAILED) return false;
    if (paced_ && !done_ && state_ != BTS_RETAIL_FAILED) return false;
    // An ended run (or one that ends before the new game starts) that played the frames an edit changed: its result is
    // the earlier version's.
    if (paced_ && edit_due_ && state_ != BTS_RETAIL_FAILED) return false;
    const bts_retail_result& m = result_;
    bts_retail_run_result r{};
    r.struct_size = sizeof r;
    r.end_reason = done_ ? done_msg_.end_reason : BTS_END_ERROR;
    r.frames = done_ ? done_msg_.frames_played : (trace_ ? trace_->count : 0);
    r.finish_frame = done_ ? done_msg_.finish_frame : -1;
    r.sr_ms = done_ ? done_msg_.sr_ms : -1;
    r.trace_hash = done_ ? done_msg_.trace_hash : 0;
    const bool got = has_result_;
    r.sr_at_finish = got && m.level_finished ? m.sr_at_finish : -1;
    r.sr_tail_frames = got ? m.sr_tail_frames : 0;
    r.points = got ? m.points : -1;
    r.lives = got ? m.lives : -1;
    r.life_bonus = got ? m.life_bonus : -1;
    r.level_bonus = got ? m.level_bonus : -1;
    r.followers = got ? m.followers : -1;
    // The level bonus is the game's only at a level's end, as the references' meta.json `hs` (null after a GameOver):
    // a run that did not finish has no HS; its parts are still reported.
    r.hs = got && m.level_finished ? m.hs : -1;
    r.bml_hs = got ? m.bml_hs : -1;
    r.delta_mismatches = m.delta_mismatches;
    r.fpu_restores = m.fpu_restores;
    r.key_blocked_frames = m.key_blocked_frames;
    r.movement_check_0 = m.movement_check_0;
    r.rand_seed_0 = m.rand_seed_0;
    r.menu_wait_ms = m.menu_wait_ms;
    r.ms_to_hello = got ? m.ms_to_hello : -1;
    r.ms_to_loaded = got ? m.ms_to_loaded : -1;
    r.ms_load = got ? m.ms_load : -1;
    r.ms_run = got ? m.ms_run : -1;
    r.frames_per_second = paced_ ? (got && m.ms_run > 0 ? double(r.frames) * 1000.0 / m.ms_run : -1) : fps_;
    if (result_error_.empty() && state_ == BTS_RETAIL_FAILED) result_error_ = message_;
    r.error = r.end_reason == BTS_END_ERROR ? result_error_.c_str() : "";
    uint32_t size = std::min<uint32_t>(out->struct_size, sizeof r);
    std::memcpy(out, &r, size);
    out->struct_size = size;
    return true;
}
