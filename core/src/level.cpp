#include "level.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace bts {

bool walkable(uint32_t mesh_class) {
    return mesh_class == BTS_MESH_FLOOR || mesh_class == BTS_MESH_WOOD || mesh_class == BTS_MESH_RAIL;
}

namespace {
struct Reader {
    const uint8_t* p;
    size_t left;
    void take(void* out, size_t n) {
        if (n > left) fail(BTS_E_FORMAT, "level blob is truncated");
        std::memcpy(out, p, n);
        p += n;
        left -= n;
    }
    template <class T>
    T get() {
        T v;
        take(&v, sizeof v);
        return v;
    }
    void need(uint64_t n) const {
        if (n > left) fail(BTS_E_FORMAT, "level blob is truncated");
    }
};

void check_finite(const float* v, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (!std::isfinite(v[i])) fail(BTS_E_FORMAT, "level blob: a coordinate is not finite");
}
}  // namespace

std::unique_ptr<bts_level> parse_level(const uint8_t* data, size_t size) {
    Reader rd{data, size};
    auto h = rd.get<bts_level_header>();
    if (h.magic != BTS_LEVEL_MAGIC || h.version != 1) fail(BTS_E_FORMAT, "not a version 1 level blob");
    auto lv = std::make_unique<bts_level>();
    lv->level = h.level;
    size_t names_start = rd.left;
    for (uint32_t i = 0; i < h.name_count; ++i) {
        auto len = rd.get<uint32_t>();
        rd.need(len);
        std::string s(len, '\0');
        rd.take(s.data(), len);
        lv->names.push_back(std::move(s));
    }
    if (names_start - rd.left != h.names_bytes) fail(BTS_E_FORMAT, "level blob: names_bytes does not match the names");
    auto check_name = [&](uint32_t n) {
        if (n != 0xFFFFFFFFu && n >= h.name_count) fail(BTS_E_FORMAT, "level blob: name index out of range");
    };
    rd.need(uint64_t(h.object_count) * sizeof(bts_level_object));
    lv->objects.resize(h.object_count);
    for (auto& o : lv->objects) {
        rd.take(&o, sizeof o);
        check_name(o.name);
        check_finite(o.matrix, 12), check_finite(o.bbox_min, 3), check_finite(o.bbox_max, 3);
    }
    float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (uint32_t m = 0; m < h.mesh_count; ++m) {
        bts_level::Mesh mesh;
        rd.take(&mesh.header, sizeof mesh.header);
        check_name(mesh.header.name);
        rd.need(uint64_t(mesh.header.vertex_count) * 12 + uint64_t(mesh.header.triangle_count) * 12);
        mesh.vertices.resize(size_t(mesh.header.vertex_count) * 3);
        rd.take(mesh.vertices.data(), mesh.vertices.size() * 4);
        check_finite(mesh.vertices.data(), mesh.vertices.size());
        mesh.triangles.resize(size_t(mesh.header.triangle_count) * 3);
        rd.take(mesh.triangles.data(), mesh.triangles.size() * 4);
        for (uint32_t t : mesh.triangles)
            if (t >= mesh.header.vertex_count) fail(BTS_E_FORMAT, "level blob: triangle index out of range");
        // the player balls' meshes are in their own space: not part of the level's extent
        for (size_t i = 0; mesh.header.mesh_class != BTS_MESH_BALL && i < mesh.vertices.size(); ++i) {
            lo[i % 3] = std::min(lo[i % 3], mesh.vertices[i]);
            hi[i % 3] = std::max(hi[i % 3], mesh.vertices[i]);
        }
        lv->meshes.push_back(std::move(mesh));
    }
    if (rd.left) fail(BTS_E_FORMAT, "level blob has " + std::to_string(rd.left) + " trailing bytes");
    if (lo[0] <= hi[0])
        for (int i = 0; i < 3; ++i) lv->bbox_min[i] = lo[i], lv->bbox_max[i] = hi[i];
    return lv;
}

}  // namespace bts

void bts_level::grow_walkable_bounds(double b[4]) const {
    for (const auto& m : meshes) {
        if (!bts::walkable(m.header.mesh_class)) continue;
        for (size_t i = 0; i < m.vertices.size(); i += 3) {
            b[0] = std::min<double>(b[0], m.vertices[i]), b[2] = std::max<double>(b[2], m.vertices[i]);
            b[1] = std::min<double>(b[1], m.vertices[i + 2]), b[3] = std::max<double>(b[3], m.vertices[i + 2]);
        }
    }
}

void bts_level::build_grid() const {
    Grid& g = grid_;
    double e[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY};
    grow_walkable_bounds(e);
    if (!(e[0] <= e[2])) return;
    // At most about a million cells, however far apart the vertices are.
    while (((e[2] - e[0]) / g.cell + 1) * ((e[3] - e[1]) / g.cell + 1) > double(1 << 20)) g.cell *= 2;
    g.x0 = e[0], g.z0 = e[1];
    g.nx = static_cast<int>(std::ceil((e[2] - e[0]) / g.cell)) + 1;
    g.nz = static_cast<int>(std::ceil((e[3] - e[1]) / g.cell)) + 1;
    g.cells.assign(size_t(g.nx) * g.nz, {});
    for (uint32_t mi = 0; mi < meshes.size(); ++mi) {
        const auto& m = meshes[mi];
        if (!bts::walkable(m.header.mesh_class)) continue;
        for (uint32_t t = 0; t < m.header.triangle_count; ++t) {
            const float* v[3];
            for (int k = 0; k < 3; ++k) v[k] = &m.vertices[size_t(m.triangles[t * 3 + k]) * 3];
            double a = std::min({v[0][0], v[1][0], v[2][0]}), b = std::max({v[0][0], v[1][0], v[2][0]});
            double c = std::min({v[0][2], v[1][2], v[2][2]}), d = std::max({v[0][2], v[1][2], v[2][2]});
            uint32_t ref = static_cast<uint32_t>(g.tris.size());
            g.tris.emplace_back(mi, t);
            for (int ix = int((a - g.x0) / g.cell); ix <= int((b - g.x0) / g.cell) && ix < g.nx; ++ix)
                for (int iz = int((c - g.z0) / g.cell); iz <= int((d - g.z0) / g.cell) && iz < g.nz; ++iz)
                    g.cells[size_t(iz) * g.nx + ix].push_back(ref);
        }
    }
}

double bts_level::floor_y(double x, double y, double z) const {
    std::call_once(grid_once_, [this] { build_grid(); });
    const Grid& g = grid_;
    double best = std::numeric_limits<double>::quiet_NaN();
    if (g.cells.empty()) return best;
    double fx = std::floor((x - g.x0) / g.cell), fz = std::floor((z - g.z0) / g.cell);
    if (!(fx >= 0 && fz >= 0 && fx < g.nx && fz < g.nz)) return best;  // NaN included
    int ix = static_cast<int>(fx), iz = static_cast<int>(fz);
    for (uint32_t ref : g.cells[size_t(iz) * g.nx + ix]) {
        const auto& m = meshes[g.tris[ref].first];
        uint32_t t = g.tris[ref].second;
        const float* a = &m.vertices[size_t(m.triangles[t * 3]) * 3];
        const float* b = &m.vertices[size_t(m.triangles[t * 3 + 1]) * 3];
        const float* c = &m.vertices[size_t(m.triangles[t * 3 + 2]) * 3];
        // Barycentric coordinates in the x-z plane; vertical triangles have no area there and are skipped.
        double d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
        if (std::abs(d) < 1e-12) continue;
        double l0 = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d;
        double l1 = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d;
        double l2 = 1 - l0 - l1;
        const double eps = -1e-9;
        if (l0 < eps || l1 < eps || l2 < eps) continue;
        double h = l0 * a[1] + l1 * b[1] + l2 * c[1];
        if (h <= y + 0.5 && !(h <= best)) best = h;
    }
    return best;
}

namespace {

// The highest centre height at which a sphere of radius r on the vertical line through (x, z) touches triangle abc
// (NaN if the line passes farther than r from it).
double sphere_touch_y(const float* a, const float* b, const float* c, double x, double z, double r) {
    double best = -INFINITY;
    const float* v[3] = {a, b, c};
    // Vertices.
    for (const float* p : v) {
        double d2 = (p[0] - x) * (p[0] - x) + (p[2] - z) * (p[2] - z);
        if (d2 <= r * r) best = std::max(best, p[1] + std::sqrt(r * r - d2));
    }
    // Edges: the centre C = (x, h, z) is at distance r from the line A + t e where |(C - A) x e| = r |e|; with
    // w = C - A = w0 + h u, u = (0, 1, 0), the part of w across e is quadratic in h. The touch is the larger root, and
    // counts only where its foot t lies on the segment.
    for (int k = 0; k < 3; ++k) {
        const float* p = v[k];
        const float* q = v[(k + 1) % 3];
        double e[3] = {double(q[0]) - p[0], double(q[1]) - p[1], double(q[2]) - p[2]};
        double ee = e[0] * e[0] + e[1] * e[1] + e[2] * e[2];
        if (ee <= 0) continue;
        double w0[3] = {x - p[0], -double(p[1]), z - p[2]};
        double w0e = w0[0] * e[0] + w0[1] * e[1] + w0[2] * e[2];
        double ue = e[1];
        // u_perp = u - (ue / ee) e, w0_perp = w0 - (w0e / ee) e
        double A = 1 - ue * ue / ee;                      // |u_perp|^2
        double B = 2 * (w0[1] - w0e * ue / ee);           // 2 w0_perp . u_perp
        double C = (w0[0] * w0[0] + w0[1] * w0[1] + w0[2] * w0[2]) - w0e * w0e / ee - r * r;
        if (A < 1e-12) continue;  // a vertical edge: its upper vertex is the touch
        double disc = B * B - 4 * A * C;
        if (disc < 0) continue;
        double h = (-B + std::sqrt(disc)) / (2 * A);
        double t = (w0e + h * ue) / ee;
        if (t >= 0 && t <= 1) best = std::max(best, h);
    }
    // Face: the touch point is C - r n (n the upward unit normal) and must lie inside the triangle.
    double e1[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
    double e2[3] = {double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
    double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 0) {
        for (double& k : n) k /= len;
        if (n[1] < 0)
            for (double& k : n) k = -k;
        if (n[1] > 1e-9) {
            double h = (r + n[0] * a[0] + n[1] * a[1] + n[2] * a[2] - n[0] * x - n[2] * z) / n[1];
            double pt[3] = {x - r * n[0], h - r * n[1], z - r * n[2]};
            // Inside test by barycentric coordinates in the plane.
            double w[3] = {pt[0] - a[0], pt[1] - a[1], pt[2] - a[2]};
            double d11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2];
            double d12 = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2];
            double d22 = e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2];
            double dw1 = w[0] * e1[0] + w[1] * e1[1] + w[2] * e1[2], dw2 = w[0] * e2[0] + w[1] * e2[1] + w[2] * e2[2];
            double den = d11 * d22 - d12 * d12;
            if (den > 0) {
                double s = (d22 * dw1 - d12 * dw2) / den, u = (d11 * dw2 - d12 * dw1) / den;
                if (s >= -1e-9 && u >= -1e-9 && s + u <= 1 + 1e-9) best = std::max(best, h);
            }
        }
    }
    return best == -INFINITY ? std::numeric_limits<double>::quiet_NaN() : best;
}

}  // namespace

double bts_level::sphere_rest_y(double x, double y, double z, double r) const {
    std::call_once(grid_once_, [this] { build_grid(); });
    const Grid& g = grid_;
    double best = std::numeric_limits<double>::quiet_NaN();
    if (g.cells.empty() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return best;
    // Every cell the footprint [x - r, x + r] x [z - r, z + r] overlaps, clamped to the grid (a centre just outside
    // the grid can still be over a triangle's edge).
    double fx0 = std::floor((x - r - g.x0) / g.cell), fx1 = std::floor((x + r - g.x0) / g.cell);
    double fz0 = std::floor((z - r - g.z0) / g.cell), fz1 = std::floor((z + r - g.z0) / g.cell);
    if (fx1 < 0 || fz1 < 0 || fx0 >= g.nx || fz0 >= g.nz) return best;
    int ix0 = static_cast<int>(std::max(fx0, 0.0)), ix1 = static_cast<int>(std::min(fx1, double(g.nx - 1)));
    int iz0 = static_cast<int>(std::max(fz0, 0.0)), iz1 = static_cast<int>(std::min(fz1, double(g.nz - 1)));
    for (int iz = iz0; iz <= iz1; ++iz)
        for (int ix = ix0; ix <= ix1; ++ix)
            for (uint32_t ref : g.cells[size_t(iz) * g.nx + ix]) {
                const auto& m = meshes[g.tris[ref].first];
                uint32_t t = g.tris[ref].second;
                double h = sphere_touch_y(&m.vertices[size_t(m.triangles[t * 3]) * 3],
                                          &m.vertices[size_t(m.triangles[t * 3 + 1]) * 3],
                                          &m.vertices[size_t(m.triangles[t * 3 + 2]) * 3], x, z, r);
                if (h <= y + 0.5 && !(h <= best)) best = h;
            }
    return best;
}
