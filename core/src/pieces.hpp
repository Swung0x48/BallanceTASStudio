// The collision pieces the engines report (BTS_MSG_PIECE, docs/core.md "Collision pieces"), kept by id for the session.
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
    // A BTS_MSG_PIECE payload: kept when it is whole and its id is its hash.
    void add(const std::vector<uint8_t>& payload);
    const Piece* find(uint64_t id) const;

private:
    std::unordered_map<uint64_t, Piece> pieces_;
};

}  // namespace bts
