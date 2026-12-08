// File digests for the game folder check: SHA-256 (the engine's own check of the 2002 DLLs) and MD5 (BallanceMMO's
// table of the original level files).
#pragma once

#include "common.hpp"

namespace bts {

// Lower-case hex digest of a file's bytes; "" if the file cannot be read.
std::string sha256_file(const fs::path& path);
std::string md5_file(const fs::path& path);

}  // namespace bts
