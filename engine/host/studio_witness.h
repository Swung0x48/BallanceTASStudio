// The gate's second look at the world (--ss-witness), beside the snapshots and with none of their code: the hash of what
// CKSaveObjectState writes of every object, and every member of the 3D entities. What a snapshot forgets, it sees.
#pragma once

#include "snapshot_adapter.hpp"

#if BMMO_CK_SNAPSHOTS

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class CKContext;

namespace studio_witness {

struct Witness {
    std::vector<std::pair<uint32_t, uint64_t>> chunks;     // id, the hash of the chunk's buffer
    std::vector<uint32_t> section_at;                      // per chunk its first entry in `sections`, and the end
    std::vector<std::pair<uint32_t, uint64_t>> sections;   // identifier, the hash of the section
    std::vector<uint8_t> entities;
    std::vector<std::pair<uint32_t, size_t>> entity_at;    // each entity's first byte in `entities`
    int skipped = 0;                                       // objects the fixed list leaves out
};

// `other_world`: to be compared with a witness of another run. Then the parameters that hold numbers of the process or what the
// machine is doing are left out too.
void take(CKContext *ctx, Witness &out, bool other_world = false);
// What differs, or "".
std::string compare(CKContext *ctx, const Witness &a, const Witness &b);

}  // namespace studio_witness

#endif
