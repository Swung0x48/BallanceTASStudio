// The per-user settings file (design 13): machine-specific values that never go into a project.
#pragma once

#include "common.hpp"

#include <map>
#include <mutex>

namespace bts {

struct UserSettings {
    fs::path file;
    std::map<std::string, std::string> values;
    bool loaded = false;
    // The file's "version": the TAS Studio version it is marked with ("" when it has none: 1.9.1 and earlier wrote
    // none). A save keeps the mark; only a new file gets this program's, and migrate() moves it to this program's.
    std::string version;
    bool exists = false;  // the file was there at the load, or has been written since

    // A missing file is an empty one; a malformed one throws and leaves the settings unloaded.
    void load(const fs::path& config_dir);
    void save();
    void migrate();
    std::string get(const std::string& key, const std::string& def = "") const;
    static bool known(const std::string& key);
};

// The library's settings, loaded on first use (from the directory of the last load, else the platform's). Access under
// settings_mutex().
UserSettings& user_settings();
void load_user_settings(const fs::path& config_dir);  // bts_init: this directory instead of the platform's
std::mutex& settings_mutex();

// The snapshot settings (docs/snapshots.md), read under settings_mutex(). interval_ms 0: off.
struct SnapshotSettings {
    uint32_t interval_ms = 0;      // snapshots: seconds of game time (default 2), or "off"
    uint64_t memory_mb = 512;      // snapshot_memory_mb: the most the snapshots of one engine take
    int homes = 2;                 // snapshot_homes
};
SnapshotSettings snapshot_settings(const UserSettings& s);

// Where TAS Studio 1.12 and earlier kept snapshots as files (old_snapshots.hpp): the folder a file of theirs names, else
// <config dir>/snapshots.
fs::path old_snapshot_folder(const UserSettings& s);

// Deletes the settings file and empties the settings, also while the file does not parse. Under settings_mutex().
void clear_user_settings();

// "1.10.0" against "1.9.1", number by number (a missing number is 0): -1, 0 or 1.
int compare_versions(const std::string& a, const std::string& b);

fs::path platform_config_dir();
// The directory of the settings file in use (bts_init's, else the platform's), whether or not the file parses.
fs::path user_config_dir();

}  // namespace bts
