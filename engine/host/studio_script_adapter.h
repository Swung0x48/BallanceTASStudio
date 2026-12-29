#pragma once

#include "game_scripts.hpp"
#include <filesystem>
#include <map>

namespace studio_scripts {

using host_needs::Fallback;

struct Library {
    std::string file, refused;
    uint64_t scripts;
};

struct Missing {
    std::string script, why, not_stitched;
    bool printable = false, waits = false, stitched = false;
    size_t operations = 0, bytes = 0, by_call = 0;
    double microseconds = 0;
};

struct Libraries {
    std::vector<Library> libraries;
    std::vector<Missing> missing, not_printed;
};

using Counts = std::map<std::string, uint64_t>;
using Runs = std::map<std::string, Counts>;

std::string prepare(bmmo::sim::headless_engine &engine, host_needs::Options &options,
                    bool libraries, bool print, bool check, std::function<bool(std::string &)> choose);
bool add(CKContext &context, const std::filesystem::path &dir, std::string &error);
bool print_to(CKContext &context, const std::filesystem::path &dir, std::string &error);
bool resolve(CKContext &context, Fallback choice, std::string &error);
Libraries libraries(CKContext &context);
Counts totals(CKContext &context);
Runs runs(CKContext &context);
void check_links(CKContext &context, std::vector<std::string> &wrong);

}  // namespace studio_scripts
