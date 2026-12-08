// Legacy .tas (design 6.1): u32 uncompressed size, then a zlib stream of 8-byte frames (f32 delta ms, u32 keys).
#pragma once

#include "common.hpp"

namespace bts {

// The longest record a .tas holds: 2^25 frames, about three days of game time. Edits that would make a record longer
// are refused, so a project always saves.
constexpr int64_t kMaxFrames = int64_t{1} << 25;

// Throws `status` unless every frame's delta is finite and >= 0 (zero is allowed: TASSupport plays what a file holds).
void check_deltas(const bts_frame* frames, size_t count, bts_status status);

// Throws BTS_E_FORMAT unless the header equals the decompressed length, the length is a multiple of 8, nothing follows
// the stream and the deltas pass check_deltas.
std::vector<bts_frame> tas_decode(const uint8_t* data, size_t size);
// zlib level 9.
std::vector<uint8_t> tas_encode(const std::vector<bts_frame>& frames);

// BTS_E_FORMAT as tas_decode.
std::vector<bts_frame> raw_decode(const uint8_t* data, size_t size);

}  // namespace bts
