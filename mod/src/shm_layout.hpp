#pragma once
// The shared block's layout against the bytes that are mapped (proto/bts_proto.h "Shared memory"): the mod reads and
// writes at the header's offsets, so every area the header names must lie inside the block before the first access.
// Header-only and free of Windows and CK, so the Studio's offline tests check it (tests/test_retail.cpp).

#include "bts_proto.h"

#include <cstdint>
#include <string>

namespace btsio {

// "" when the header's areas fit; otherwise what does not. All arithmetic is 64-bit and checked before it can wrap
// (the mod is a 32-bit process; the header's fields are 64-bit).
inline std::string shm_layout_error(const bts_shm_header &h, uint64_t mapped) {
    const uint64_t header = sizeof(bts_shm_header);
    if (mapped < header) return "the shared block is smaller than its header";
    if (h.total_size < header || h.total_size > mapped)
        return "the shared block says it holds " + std::to_string(h.total_size) + " bytes, but " +
               std::to_string(mapped) + " are mapped";
    // `count` items of `size` bytes at `offset`, after the header and inside total_size.
    auto fits = [&](uint64_t offset, uint64_t count, uint64_t size) {
        return offset >= header && offset <= h.total_size && count <= (h.total_size - offset) / size;
    };
    const uint64_t pages = h.input_capacity / BTS_INPUT_PAGE_FRAMES + (h.input_capacity % BTS_INPUT_PAGE_FRAMES != 0);
    if (!fits(h.input_offset, h.input_capacity, sizeof(bts_input_frame)))
        return "the shared block's input area lies outside the block";
    if (h.pagegen_offset % 4 != 0 || !fits(h.pagegen_offset, pages, 4))
        return "the shared block's page generations lie outside the block";
    if (!fits(h.trace_offset, h.trace_capacity, sizeof(bts_trace_record)))
        return "the shared block's trace area lies outside the block";
    if (!fits(h.event_offset, h.event_capacity, 1)) return "the shared block's event area lies outside the block";
    return "";
}

}  // namespace btsio
