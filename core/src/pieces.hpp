// The collision pieces the engines report (BTS_MSG_PIECE, docs/core.md "Collision pieces"): kept by id for the
// session, and in pieces.bin in the snapshot folder so that a trace read back from the store finds its pieces.
#pragma once

#include "common.hpp"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bts {

struct Piece {
    std::vector<float> points;       // x, y, z each, the object's own space
    std::vector<uint16_t> triangles; // 3 point indices each
};

class PieceTable {
public:
    // file: where the pieces are kept between sessions (empty: in memory only). Entries of the file are read now; a
    // torn or foreign tail (two processes may append to it) ends the reading.
    void open(const fs::path& file);
    // A BTS_MSG_PIECE payload: kept (and appended to the file) when it is whole, its id is its hash and it is new.
    void add(const std::vector<uint8_t>& payload);
    const Piece* find(uint64_t id) const;

private:
    fs::path file_;
    std::unordered_map<uint64_t, Piece> pieces_;
    bool take(const uint8_t* data, size_t size, uint64_t* id);
};

}  // namespace bts
