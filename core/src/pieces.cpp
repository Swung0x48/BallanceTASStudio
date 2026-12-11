#include "pieces.hpp"

#include <bts_proto.h>

#include <cstdio>
#include <cstring>
#include <fstream>

namespace bts {

namespace {

// pieces.bin: entries of [magic "BTPC"][payload bytes, u32][payload], a payload as BTS_MSG_PIECE carries it.
constexpr uint32_t kMagic = 0x43505442u;

uint64_t piece_hash(const uint8_t* data, size_t size) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = offsetof(bts_msg_piece, point_count); i < size; ++i) h = (h ^ data[i]) * 1099511628211ull;
    return h ? h : 1;
}

}  // namespace

bool PieceTable::take(const uint8_t* data, size_t size, uint64_t* id) {
    if (size < sizeof(bts_msg_piece)) return false;
    bts_msg_piece h;
    std::memcpy(&h, data, sizeof h);
    if (h.point_count == 0 || h.point_count > 65535 || h.triangle_count > 65535 ||
        size != sizeof h + size_t(h.point_count) * 12 + size_t(h.triangle_count) * 6 || h.id != piece_hash(data, size))
        return false;
    *id = h.id;
    if (pieces_.count(h.id)) return false;
    Piece p;
    p.points.resize(size_t(h.point_count) * 3);
    p.triangles.resize(size_t(h.triangle_count) * 3);
    std::memcpy(p.points.data(), data + sizeof h, p.points.size() * 4);
    std::memcpy(p.triangles.data(), data + sizeof h + p.points.size() * 4, p.triangles.size() * 2);
    for (uint16_t t : p.triangles)
        if (t >= h.point_count) return false;
    pieces_.emplace(h.id, std::move(p));
    return true;
}

void PieceTable::open(const fs::path& file) {
    file_ = file;
    if (file_.empty()) return;
    std::ifstream in(file_, std::ios::binary);
    std::vector<uint8_t> payload;
    for (uint32_t head[2]; in.read(reinterpret_cast<char*>(head), sizeof head);) {
        if (head[0] != kMagic || head[1] > (1u << 22)) break;
        payload.resize(head[1]);
        if (!in.read(reinterpret_cast<char*>(payload.data()), std::streamsize(payload.size()))) break;
        uint64_t id = 0;
        take(payload.data(), payload.size(), &id);
    }
}

void PieceTable::add(const std::vector<uint8_t>& payload) {
    uint64_t id = 0;
    if (!take(payload.data(), payload.size(), &id) || file_.empty()) return;
    std::error_code ec;
    fs::create_directories(file_.parent_path(), ec);
    std::ofstream out(file_, std::ios::binary | std::ios::app);
    const uint32_t head[2] = {kMagic, uint32_t(payload.size())};
    out.write(reinterpret_cast<const char*>(head), sizeof head);
    out.write(reinterpret_cast<const char*>(payload.data()), std::streamsize(payload.size()));
}

const Piece* PieceTable::find(uint64_t id) const {
    auto it = pieces_.find(id);
    return it == pieces_.end() ? nullptr : &it->second;
}

}  // namespace bts
