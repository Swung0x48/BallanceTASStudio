// Static level data from the engine's level blob (bts_proto.h, design 9.3).
#pragma once

#include "common.hpp"

#include <memory>
#include <mutex>

struct bts_level {
    int32_t level = 0;
    std::vector<std::string> names;
    std::vector<bts_level_object> objects;
    struct Mesh {
        bts_level_mesh header;
        std::vector<float> vertices;     // 3 per vertex
        std::vector<uint32_t> triangles;  // 3 per triangle
    };
    std::vector<Mesh> meshes;
    float bbox_min[3] = {0, 0, 0}, bbox_max[3] = {0, 0, 0};

    // Highest walkable surface (floor, wood, rail) at (x, z) at or below y + 0.5; NaN if none.
    double floor_y(double x, double y, double z) const;
    // Where floor_y finds nothing: the highest centre height y_t <= y + 0.5 at which a sphere of radius r over (x, z),
    // dropped straight down, first touches a walkable triangle (its face, an edge or a vertex); NaN if none.
    double sphere_rest_y(double x, double y, double z, double r) const;
    // Grows b (x_min, z_min, x_max, z_max) to take in the walkable meshes.
    void grow_walkable_bounds(double b[4]) const;

private:
    // A uniform grid over x and z of walkable triangles, built on first use.
    struct Grid {
        double x0 = 0, z0 = 0, cell = 4;
        int nx = 0, nz = 0;
        std::vector<std::vector<uint32_t>> cells;          // indices into tris
        std::vector<std::pair<uint32_t, uint32_t>> tris;  // (mesh, triangle)
    };
    mutable Grid grid_;
    mutable std::once_flag grid_once_;
    void build_grid() const;
};

namespace bts {
// Throws BTS_E_FORMAT on a malformed blob.
std::unique_ptr<bts_level> parse_level(const uint8_t* data, size_t size);
bool walkable(uint32_t mesh_class);
}  // namespace bts
