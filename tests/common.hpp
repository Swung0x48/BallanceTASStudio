// Shared helpers of the core's tests (C API only).
#pragma once

#include <btstudio/btstudio.h>
#include <doctest.h>

#include <filesystem>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <string>
#include <vector>

namespace fs = std::filesystem;

// A per-process temporary directory; the settings file goes there, never into the user's config directory.
inline fs::path test_dir() {
    static fs::path dir = [] {
        fs::path d = fs::temp_directory_path() / ("btstudio-tests-" + std::to_string(
#ifdef _WIN32
                                                      _getpid()
#else
                                                      getpid()
#endif
                                                          ));
        fs::create_directories(d);
        return d;
    }();
    return dir;
}

inline std::string u8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

#define CHECK_OK(expr) CHECK_MESSAGE((expr) == BTS_OK, bts_last_error())
#define REQUIRE_OK(expr) REQUIRE_MESSAGE((expr) == BTS_OK, bts_last_error())

inline std::vector<bts_frame> frames_of(bts_project* p, bts_record_id r) {
    const bts_frame* f = nullptr;
    int64_t n = 0;
    REQUIRE_OK(bts_record_frames(p, r, &f, &n));
    return std::vector<bts_frame>(f, f + n);
}
