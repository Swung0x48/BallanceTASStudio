// Optional batch utilities supplied by the build. The engine only sees
// the two existing store interfaces. A dump may create objects at shutdown.
#pragma once

#include <filesystem>
#include <memory>
#include <string_view>
#include "CKAll.h"
#include "PhysicsHullProvider.h"

#ifndef BTS_ALLOCATOR_NAME
#define BTS_ALLOCATOR_NAME "system"
#endif

namespace studio_tools {

struct Files : CKUnpackedFiles {
    virtual ~Files() = default;
    virtual void write() = 0;
    int taken = 0, unpacked = 0, written = 0, refused = 0;
};

struct Hulls : PhysicsHullProvider {
    virtual ~Hulls() = default;
    virtual void write() = 0;
    int taken = 0, built = 0, written = 0, refused = 0;
};

#ifdef BTS_BATCH_TOOLS
std::unique_ptr<Files> files(const std::filesystem::path &folder);
std::unique_ptr<Hulls> hulls(const std::filesystem::path &folder, std::string_view build, bool keep);
bool dump(CKContext &context, const std::filesystem::path &path, bool last);
#else
inline std::unique_ptr<Files> files(const std::filesystem::path &) { return {}; }
inline std::unique_ptr<Hulls> hulls(const std::filesystem::path &, std::string_view, bool) { return {}; }
inline bool dump(CKContext &, const std::filesystem::path &, bool) { return false; }
#endif

}  // namespace studio_tools
