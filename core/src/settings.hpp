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

    // A missing file is an empty one; a malformed one throws and leaves the settings unloaded.
    void load(const fs::path& config_dir);
    void save() const;
    std::string get(const std::string& key, const std::string& def = "") const;
    static bool known(const std::string& key);
};

// The library's settings, loaded on first use (from the directory of the last load, else the platform's). Access under
// settings_mutex().
UserSettings& user_settings();
void load_user_settings(const fs::path& config_dir);  // bts_init: this directory instead of the platform's
std::mutex& settings_mutex();

fs::path platform_config_dir();
// The directory of the settings file in use (bts_init's, else the platform's), whether or not the file parses.
fs::path user_config_dir();

}  // namespace bts
