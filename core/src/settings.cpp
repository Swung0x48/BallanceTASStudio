#include "settings.hpp"

#include <yyjson.h>

#include <algorithm>
#include <cstdlib>

namespace bts {

namespace {
// (A key a file holds but this list lacks, such as an older build's cache_dir, is kept as it is and never read.)
const char* const kKeys[] = {"game_root.x87soft", "game_root.phys2002", "engine.x87soft", "engine.phys2002", "pool_size",
                             "scratch_dir",       "language",
                             "engine.render",     "view.size",   // the Game View's render engine and picture size
                             "ui.scale",          // the GUI's interface scale: a factor, 0.75 to 2 (default 1)
                             "retail.copy",       "retail.mod",  // the game copy for retail runs; the mod ("" = bundled)
                             // Snapshots: seconds of game time between states (default 2) or "off"; the states of a
                             // session's engines together in MB (default 1024); idle home engines kept (default 2).
                             "snapshots",        "snapshot_budget_mb", "snapshot_homes"};

// Keys release 1.0 spelled differently: {the old name, its name now}.
const char* const kRenamed[][2] = {{"savestates", "snapshots"},
                                   {"savestate_budget_mb", "snapshot_budget_mb"},
                                   {"savestate_homes", "snapshot_homes"}};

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

std::string UserSettings::current(const std::string& key) {
    for (const auto& r : kRenamed)
        if (key == r[0]) return r[1];
    return key;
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
    std::error_code ec;
    if (fs::exists(file, ec)) {
        auto data = read_file(file);
        yyjson_read_err err{};
        yyjson_doc* doc = yyjson_read_opts(reinterpret_cast<char*>(data.data()), data.size(), 0, nullptr, &err);
        if (!doc) fail(BTS_E_FORMAT, path_to_utf8(file) + ": " + err.msg);
        size_t i, max;
        yyjson_val *k, *v;
        yyjson_obj_foreach(yyjson_doc_get_root(doc), i, max, k, v) {
            if (yyjson_is_str(v)) read[yyjson_get_str(k)] = yyjson_get_str(v);
        }
        yyjson_doc_free(doc);
    }
    // A value under a key's old name moves to its name now, where that holds none; the next save writes it so.
    for (const auto& r : kRenamed) {
        if (auto old = read.find(r[0]); old != read.end()) {
            read.emplace(r[1], old->second);
            read.erase(old);
        }
    }
    values = std::move(read);
    loaded = true;
}

void UserSettings::save() const {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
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

SnapshotSettings snapshot_settings(const UserSettings& s) {
    SnapshotSettings out;
    // Unset: a state every 2 s, 1024 MB, 2 homes. snapshots: an empty value or "on" is the default too, and any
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
    if (number(s.get("snapshot_budget_mb"), v)) out.budget_mb = static_cast<uint64_t>(v);
    if (std::string h = s.get("snapshot_homes"); h == "0") out.homes = 0;
    else if (number(h, v)) out.homes = static_cast<int>(std::min(v, 64.0));
    return out;
}

fs::path user_config_dir() {
    const UserSettings& s = instance();
    return s.file.empty() ? platform_config_dir() : s.file.parent_path();
}

}  // namespace bts
