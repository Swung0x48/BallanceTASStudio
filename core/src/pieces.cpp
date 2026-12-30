#include "pieces.hpp"

#include <bts_proto.h>

#include <cstring>

namespace bts {

namespace {

uint64_t piece_hash(const uint8_t* data, size_t size) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = offsetof(bts_msg_piece, point_count); i < size; ++i) h = (h ^ data[i]) * 1099511628211ull;
    return h ? h : 1;
}

}  // namespace

void PieceTable::add(const std::vector<uint8_t>& payload) {
    const uint8_t* data = payload.data();
    const size_t size = payload.size();
    if (size < sizeof(bts_msg_piece)) return;
    bts_msg_piece h;
    std::memcpy(&h, data, sizeof h);
    if (h.point_count == 0 || h.point_count > 65535 || h.triangle_count > 65535 ||
        size != sizeof h + size_t(h.point_count) * 12 + size_t(h.triangle_count) * 6 || h.id != piece_hash(data, size) || pieces_.count(h.id))
        return;
    Piece p;
    p.points.resize(size_t(h.point_count) * 3);
    p.triangles.resize(size_t(h.triangle_count) * 3);
    std::memcpy(p.points.data(), data + sizeof h, p.points.size() * 4);
    std::memcpy(p.triangles.data(), data + sizeof h + p.points.size() * 4, p.triangles.size() * 2);
    for (uint16_t t : p.triangles)
        if (t >= h.point_count) return;
    pieces_.emplace(h.id, std::move(p));
}

const Piece* PieceTable::find(uint64_t id) const {
    auto it = pieces_.find(id);
    return it == pieces_.end() ? nullptr : &it->second;
}

}  // namespace bts
