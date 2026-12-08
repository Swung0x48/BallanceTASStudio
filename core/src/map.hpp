#pragma once

#include "level.hpp"
#include "trace.hpp"

namespace bts {
// RGBA8, row 0 at the largest z. The buffer is thread-local and lives until the next call on the thread.
std::vector<uint8_t>& render_map(const bts_level* level, const bts_map_route* routes, int32_t route_count,
                                 const bts_map_options& o, int32_t* width, int32_t* height, double* pixel_size);
void write_png(const fs::path& path, const uint8_t* rgba, int32_t w, int32_t h);
}  // namespace bts
