// The snapshot files that TAS Studio 1.12 and earlier kept on disk. Nothing reads them any more; the user is offered to
// delete them (after an update, and in Settings).
#pragma once

#include "common.hpp"

#include <cstdint>

namespace bts {

struct OldSnapshots {
    uint64_t files = 0, bytes = 0;
};
// The files in the folder that carry the names those versions gave them, counted, or with clear deleted (0 then), with
// the folders this empties. Nothing else is touched, and no link is followed. What cannot be read or deleted is
// skipped and reported (BTS_E_IO) after the rest.
OldSnapshots old_snapshots(const fs::path& dir, bool clear);

}  // namespace bts
