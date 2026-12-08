#include "tas.hpp"

#include <miniz.h>

#include <cmath>
#include <cstring>

namespace bts {

static_assert(sizeof(bts_frame) == 8 && sizeof(bts_frame) == sizeof(bts_input_frame));

namespace {
// Anything larger is a corrupt header.
constexpr uint32_t kMaxBytes = static_cast<uint32_t>(kMaxFrames * sizeof(bts_frame));
}  // namespace

void check_deltas(const bts_frame* frames, size_t count, bts_status status) {
    for (size_t i = 0; i < count; ++i)
        if (!(frames[i].delta_ms >= 0) || !std::isfinite(frames[i].delta_ms))
            fail(status, "frame " + std::to_string(i) + " has delta " + std::to_string(frames[i].delta_ms) +
                             " ms; a delta is finite and >= 0");
}

std::vector<bts_frame> tas_decode(const uint8_t* data, size_t size) {
    if (size < 4 + 2) fail(BTS_E_FORMAT, "too short for a legacy .tas");
    uint32_t expected = 0;
    std::memcpy(&expected, data, 4);
    if (expected % 8) fail(BTS_E_FORMAT, "header length " + std::to_string(expected) + " is not a multiple of 8");
    if (expected > kMaxBytes) fail(BTS_E_FORMAT, "header length " + std::to_string(expected) + " is implausible");

    // One spare byte: output past `expected` means the stream holds more than the header says.
    std::vector<uint8_t> out(static_cast<size_t>(expected) + 1);
    mz_stream z{};
    if (mz_inflateInit(&z) != MZ_OK) fail(BTS_E_FORMAT, "inflate init failed");
    z.next_in = data + 4;
    z.avail_in = static_cast<unsigned int>(size - 4);
    z.next_out = out.data();
    z.avail_out = static_cast<unsigned int>(out.size());
    int rc = mz_inflate(&z, MZ_FINISH);
    size_t produced = z.total_out, consumed = z.total_in;
    mz_inflateEnd(&z);
    if (produced > expected)
        fail(BTS_E_FORMAT, "the stream holds more than the header's " + std::to_string(expected) + " bytes");
    if (rc != MZ_STREAM_END) fail(BTS_E_FORMAT, "the zlib stream is corrupt or truncated");
    if (produced != expected)
        fail(BTS_E_FORMAT, "header says " + std::to_string(expected) + " bytes, stream holds " + std::to_string(produced));
    if (consumed != size - 4) fail(BTS_E_FORMAT, std::to_string(size - 4 - consumed) + " bytes follow the zlib stream");

    std::vector<bts_frame> frames(expected / 8);
    if (expected) std::memcpy(frames.data(), out.data(), expected);
    check_deltas(frames.data(), frames.size(), BTS_E_FORMAT);
    return frames;
}

std::vector<uint8_t> tas_encode(const std::vector<bts_frame>& frames) {
    size_t n = frames.size() * sizeof(bts_frame);
    if (n > kMaxBytes) fail(BTS_E_RANGE, "record too long for a .tas");
    mz_ulong cap = mz_compressBound(static_cast<mz_ulong>(n));
    std::vector<uint8_t> out(4 + cap);
    uint32_t header = static_cast<uint32_t>(n);
    std::memcpy(out.data(), &header, 4);
    mz_ulong len = cap;
    if (mz_compress2(out.data() + 4, &len, reinterpret_cast<const unsigned char*>(frames.data()), static_cast<mz_ulong>(n),
                     MZ_BEST_COMPRESSION) != MZ_OK)
        fail(BTS_E_IO, "compression failed");
    out.resize(4 + len);
    return out;
}

std::vector<bts_frame> raw_decode(const uint8_t* data, size_t size) {
    if (size % 8) fail(BTS_E_FORMAT, "raw frame file length " + std::to_string(size) + " is not a multiple of 8");
    if (size > kMaxBytes) fail(BTS_E_FORMAT, "raw frame file holds more frames than a .tas can");
    std::vector<bts_frame> frames(size / 8);
    if (size) std::memcpy(frames.data(), data, size);
    check_deltas(frames.data(), frames.size(), BTS_E_FORMAT);
    return frames;
}

}  // namespace bts
