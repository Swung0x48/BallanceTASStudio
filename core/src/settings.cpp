#include "settings.hpp"

#include <yyjson.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace bts {

namespace {
// (A key a file holds but this list lacks, such as an older build's cache_dir, is kept as it is and never read.)
const char* const kKeys[] = {"game_root.x87soft", "game_root.phys2002", "engine.x87soft", "engine.phys2002", "pool_size",
                             "scratch_dir",       "language",
                             "engine.render",     "view.size",   // the Game View's render engine and picture size
                             "ui.scale",          // the GUI's interface scale: a factor, 0.75 to 2 (default 1)
                             "time_unit",         // the GUI's rates per "game" or "physics" second (default physics)
                             "retail.copy",       "retail.mod",  // the game copy for retail runs; the mod ("" = bundled)
                             // Snapshots: seconds of game time between two (default 2) or "off"; the most memory they
                             // take in one engine, in MB (default 512); idle engines that keep theirs (default 2).
                             "snapshots",        "snapshot_memory_mb", "snapshot_homes"};
// TAS Studio 1.12 and earlier kept snapshots as files: the most they took on disk, and their folder.
constexpr char kOldBudget[] = "snapshot_budget_mb", kOldFolder[] = "snapshot_dir";

[[maybe_unused]] fs::path env_path(const char* name) {
    const char* v = std::getenv(name);
    return v && *v ? path_from_utf8(v) : fs::path();
}
}  // namespace

fs::path platform_config_dir() {
#if defined(_WIN32)
    // _wgetenv: %APPDATA% may hold characters outside the ANSI code page.
    const wchar_t* appdata = _wgetenv(L"APPDATA");
    fs::path base = appdata ? fs::path(appdata) : fs::temp_directory_path();
#elif defined(__APPLE__)
    fs::path base = env_path("HOME") / "Library" / "Application Support";
#else
    fs::path base = env_path("XDG_CONFIG_HOME");
    if (base.empty()) base = env_path("HOME") / ".config";
#endif
    return base / "BallanceTASStudio";
}

bool UserSettings::known(const std::string& key) {
    if (key.rfind("key.", 0) == 0 && key.size() > 4) return true;
    for (const char* k : kKeys)
        if (key == k) return true;
    return false;
}

void UserSettings::load(const fs::path& config_dir) {
    // Unloaded until the file reads: a malformed file is retried (and fails) on every later call and never saved over.
    file = config_dir / "settings.json";
    loaded = false;
    std::map<std::string, std::string> read;
    std::string mark;
    std::error_code ec;
    const bool there = fs::exists(file, ec);
    if (there) {
        auto data = read_file(file);
        yyjson_read_err err{};
        yyjson_doc* doc = yyjson_read_opts(reinterpret_cast<char*>(data.data()), data.size(), 0, nullptr, &err);
        if (!doc) fail(BTS_E_FORMAT, path_to_utf8(file) + ": " + err.msg);
        size_t i, max;
        yyjson_val *k, *v;
        yyjson_obj_foreach(yyjson_doc_get_root(doc), i, max, k, v) {
            if (!yyjson_is_str(v)) continue;
            if (std::strcmp(yyjson_get_str(k), "version") == 0) mark = yyjson_get_str(v);
            else read[yyjson_get_str(k)] = yyjson_get_str(v);
        }
        yyjson_doc_free(doc);
    }
    values = std::move(read);
    version = std::move(mark);
    exists = there;
    loaded = true;
}

void UserSettings::save() {
    if (!exists) version = BTS_VERSION;  // a new file is this program's
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    if (!version.empty()) yyjson_mut_obj_add_strcpy(doc, root, "version", version.c_str());
    for (const auto& [key, value] : values)
        yyjson_mut_obj_add(root, yyjson_mut_strcpy(doc, key.c_str()), yyjson_mut_strcpy(doc, value.c_str()));
    size_t len = 0;
    char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
    yyjson_mut_doc_free(doc);
    if (!text) fail(BTS_E_IO, "JSON write failed");
    std::string out(text, len);
    std::free(text);
    out += "\n";
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    write_file(file, out.data(), out.size());
    exists = true;
}

void UserSettings::migrate() {
    // Every key this version knows reads as an older version wrote it, so the values stay as they are. The size of the
    // old snapshot files says nothing about memory; their folder's key goes with the files (bts_old_snapshots_clear).
    values.erase(kOldBudget);
    version = BTS_VERSION;
    save();
}

int compare_versions(const std::string& a, const std::string& b) {
    const char *p = a.c_str(), *q = b.c_str();
    for (int i = 0; i < 4; ++i) {
        char *pe = nullptr, *qe = nullptr;
        const unsigned long x = std::strtoul(p, &pe, 10), y = std::strtoul(q, &qe, 10);
        if (x != y) return x < y ? -1 : 1;
        p = *pe == '.' ? pe + 1 : pe;
        q = *qe == '.' ? qe + 1 : qe;
    }
    return 0;
}

std::string UserSettings::get(const std::string& key, const std::string& def) const {
    auto it = values.find(key);
    return it == values.end() ? def : it->second;
}

std::mutex& settings_mutex() {
    static std::mutex m;
    return m;
}

namespace {
UserSettings& instance() {
    static UserSettings s;
    return s;
}
}  // namespace

UserSettings& user_settings() {
    UserSettings& s = instance();
    if (!s.loaded) s.load(s.file.empty() ? platform_config_dir() : s.file.parent_path());
    return s;
}

void load_user_settings(const fs::path& config_dir) { instance().load(config_dir); }

void clear_user_settings() {
    UserSettings& s = instance();
    const fs::path file = (s.file.empty() ? platform_config_dir() : s.file.parent_path()) / "settings.json";
    std::error_code ec;
    fs::remove(file, ec);
    if (ec && fs::exists(file)) fail(BTS_E_IO, path_to_utf8(file) + ": " + ec.message());
    s.file = file;
    s.values.clear();
    s.version.clear();
    s.exists = false;
    s.loaded = true;
}

SnapshotSettings snapshot_settings(const UserSettings& s) {
    SnapshotSettings out;
    // Unset: a snapshot every 2 s, 512 MB, 2 homes. snapshots: an empty value or "on" is the default too, and any
    // other value that does not read as a positive number is off.
    auto number = [](const std::string& text, double& v) {
        char* end = nullptr;
        v = std::strtod(text.c_str(), &end);
        return !text.empty() && end && *end == 0 && v > 0 && v < 1e9;
    };
    double v;
    std::string every = s.get("snapshots");
    if (every.empty() || every == "on") every = "2";
    if (number(every, v)) out.interval_ms = static_cast<uint32_t>(std::clamp(v * 1000 + 0.5, 1.0, 4294967295.0));
    if (number(s.get("snapshot_memory_mb"), v)) out.memory_mb = static_cast<uint64_t>(std::max(v, 1.0));
    if (std::string h = s.get("snapshot_homes"); h == "0") out.homes = 0;
    else if (number(h, v)) out.homes = static_cast<int>(std::min(v, 64.0));
    return out;
}

fs::path old_snapshot_folder(const UserSettings& s) {
    const std::string dir = s.get(kOldFolder);
    return fs::absolute(dir.empty() ? s.file.parent_path() / "snapshots" : path_from_utf8(dir));
}

fs::path user_config_dir() {
    const UserSettings& s = instance();
    return s.file.empty() ? platform_config_dir() : s.file.parent_path();
}

}  // namespace bts
