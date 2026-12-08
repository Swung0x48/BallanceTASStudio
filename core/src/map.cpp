// The top-down map (design 13, Map): floors shaded by height, rails, objects and routes coloured by a channel.
// x runs to the right and z upward; z is never flipped (the game is left-handed, so this is the view from above).
#include "map.hpp"

#include <miniz.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bts {

namespace {

struct Rgb {
    double r, g, b;
};

const std::vector<Rgb>& palette_stops(const std::string& name) {
    static const std::vector<Rgb> viridis = {{68, 1, 84}, {59, 82, 139}, {33, 145, 140}, {94, 201, 98}, {253, 231, 37}};
    static const std::vector<Rgb> turbo = {{48, 18, 59}, {70, 131, 247}, {27, 229, 181}, {165, 251, 57}, {250, 165, 46},
                                           {190, 22, 4}};
    static const std::vector<Rgb> diverging = {{59, 76, 192}, {221, 221, 221}, {180, 4, 38}};
    static const std::vector<Rgb> grey = {{40, 40, 40}, {240, 240, 240}};
    if (name == "turbo") return turbo;
    if (name == "diverging") return diverging;
    if (name == "grey") return grey;
    return viridis;
}

Rgb palette(const std::vector<Rgb>& stops, double u) {
    u = std::clamp(u, 0.0, 1.0) * double(stops.size() - 1);
    size_t i = std::min(static_cast<size_t>(u), stops.size() - 2);
    double f = u - double(i);
    return {stops[i].r + (stops[i + 1].r - stops[i].r) * f, stops[i].g + (stops[i + 1].g - stops[i].g) * f,
            stops[i].b + (stops[i + 1].b - stops[i].b) * f};
}

Rgb object_colour(uint32_t kind) {
    switch (kind) {
        case BTS_OBJ_SPAWN: return {80, 220, 80};
        case BTS_OBJ_CHECKPOINT: return {255, 140, 0};
        case BTS_OBJ_RESET_POINT: return {200, 120, 40};
        case BTS_OBJ_AIRSHIP: return {255, 255, 255};
        case BTS_OBJ_EXTRA_POINT: return {90, 160, 255};
        case BTS_OBJ_EXTRA_LIFE: return {255, 90, 200};
        case BTS_OBJ_TRAFO_WOOD: return {190, 130, 60};
        case BTS_OBJ_TRAFO_STONE: return {150, 150, 150};
        case BTS_OBJ_TRAFO_PAPER: return {240, 240, 210};
        case BTS_OBJ_FAN: return {120, 240, 240};
        case BTS_OBJ_PROP_BALL: return {170, 110, 70};
        case BTS_OBJ_MODULE: return {230, 230, 90};
        default: return {160, 160, 160};
    }
}

struct Canvas {
    int w, h;
    double x0, z1, px;  // world x of column 0, world z of row 0, world units per pixel
    std::vector<uint8_t>& rgba;
    double col(double x) const { return (x - x0) / px; }
    double row(double z) const { return (z1 - z) / px; }
    void set(int c, int r, Rgb k) {
        if (c < 0 || r < 0 || c >= w || r >= h) return;
        uint8_t* p = &rgba[(size_t(r) * w + c) * 4];
        p[0] = uint8_t(std::clamp(k.r, 0.0, 255.0)), p[1] = uint8_t(std::clamp(k.g, 0.0, 255.0));
        p[2] = uint8_t(std::clamp(k.b, 0.0, 255.0)), p[3] = 255;
    }
    void disc(double c, double r, double radius, Rgb k) {
        for (int y = int(std::floor(r - radius)); y <= int(std::ceil(r + radius)); ++y)
            for (int x = int(std::floor(c - radius)); x <= int(std::ceil(c + radius)); ++x)
                if ((x + 0.5 - c) * (x + 0.5 - c) + (y + 0.5 - r) * (y + 0.5 - r) <= radius * radius) set(x, y, k);
    }
    void line(double c0, double r0, double c1, double r1, double width, Rgb k) {
        double len = std::hypot(c1 - c0, r1 - r0);
        int steps = std::max(1, int(len * 2));
        for (int i = 0; i <= steps; ++i) {
            double u = double(i) / steps;
            disc(c0 + (c1 - c0) * u, r0 + (r1 - r0) * u, std::max(width / 2, 0.5), k);
        }
    }
};

}  // namespace

std::vector<uint8_t>& render_map(const bts_level* level, const bts_map_route* routes, int32_t route_count,
                                 const bts_map_options& o, int32_t* width, int32_t* height, double* pixel_size) {
    thread_local std::vector<uint8_t> rgba;
    uint32_t layers = o.layers ? o.layers : uint32_t{BTS_MAP_ALL};

    struct RouteData {
        const bts_map_route* r;
        int64_t first, last;
        std::vector<double> x, z, value;
    };
    std::vector<RouteData> rd;
    for (int32_t i = 0; i < route_count; ++i) {
        const bts_map_route& r = routes[i];
        if (!r.trace) fail(BTS_E_ARG, "a route has no trace");
        int64_t n = r.trace->count;
        int64_t first = std::clamp<int64_t>(r.first, 0, n), last = r.count < 0 ? n : std::clamp<int64_t>(r.first + r.count, first, n);
        RouteData d{&r, first, last, {}, {}, {}};
        d.x.resize(size_t(last - first));
        d.z.resize(d.x.size());
        r.trace->channel("pos.x", first, last - first, d.x.data());
        r.trace->channel("pos.z", first, last - first, d.z.data());
        if (r.channel) {
            d.value.resize(d.x.size());
            r.trace->channel(r.channel, first, last - first, d.value.data());
        } else if (r.values) {
            d.value.assign(d.x.size(), NAN);
            for (int64_t f = first; f < std::min(last, r.value_count); ++f) d.value[size_t(f - first)] = r.values[f];
        }
        rd.push_back(std::move(d));
    }

    // Bounds: the walkable meshes and the routes, unless given.
    double x0 = INFINITY, z0 = INFINITY, x1 = -INFINITY, z1 = -INFINITY;
    bool given = o.bounds[0] != 0 || o.bounds[1] != 0 || o.bounds[2] != 0 || o.bounds[3] != 0;
    if (given) {
        x0 = o.bounds[0], z0 = o.bounds[1], x1 = o.bounds[2], z1 = o.bounds[3];
    } else {
        if (level) {
            double b[4] = {x0, z0, x1, z1};
            level->grow_walkable_bounds(b);
            x0 = b[0], z0 = b[1], x1 = b[2], z1 = b[3];
        }
        for (const auto& d : rd)
            for (size_t i = 0; i < d.x.size(); ++i)
                if (!std::isnan(d.x[i])) {
                    x0 = std::min(x0, d.x[i]), x1 = std::max(x1, d.x[i]);
                    z0 = std::min(z0, d.z[i]), z1 = std::max(z1, d.z[i]);
                }
        if (!(x0 <= x1)) fail(BTS_E_NOT_READY, "nothing to draw: no level meshes and no route positions");
        double margin = o.margin > 0 ? o.margin : 4.0;
        x0 -= margin, z0 -= margin, x1 += margin, z1 += margin;
    }
    if (!(x1 > x0) || !(z1 > z0)) fail(BTS_E_ARG, "empty map bounds");
    int w = o.width_px > 0 ? o.width_px : 1600;
    double px = (x1 - x0) / w;
    // The epsilon keeps an exact fit (10 units at 0.1 per pixel) from gaining a row to rounding.
    int h = o.height_px > 0 ? o.height_px : std::max(1, int(std::ceil((z1 - z0) / px - 1e-9)));
    if (o.height_px > 0) px = std::max(px, (z1 - z0) / h);
    if (int64_t(w) * h > (int64_t(1) << 28)) fail(BTS_E_ARG, "map image too large");
    rgba.assign(size_t(w) * h * 4, 0);
    for (size_t i = 0; i < rgba.size(); i += 4) rgba[i] = 22, rgba[i + 1] = 24, rgba[i + 2] = 28, rgba[i + 3] = 255;
    Canvas cv{w, h, x0, z1, px, rgba};

    if (level && (layers & (BTS_MAP_FLOORS | BTS_MAP_RAILS))) {
        // Keep the highest walkable surface per pixel, as seen from above.
        std::vector<float> top(size_t(w) * h, -INFINITY);
        std::vector<uint8_t> cls(size_t(w) * h, 0);
        for (const auto& m : level->meshes) {
            uint32_t mc = m.header.mesh_class;
            if (!walkable(mc)) continue;
            if (mc == BTS_MESH_RAIL ? !(layers & BTS_MAP_RAILS) : !(layers & BTS_MAP_FLOORS)) continue;
            for (uint32_t t = 0; t < m.header.triangle_count; ++t) {
                double c[3], r[3], y[3];
                for (int k = 0; k < 3; ++k) {
                    const float* v = &m.vertices[size_t(m.triangles[t * 3 + k]) * 3];
                    c[k] = cv.col(v[0]), r[k] = cv.row(v[2]), y[k] = v[1];
                }
                double d = (r[1] - r[2]) * (c[0] - c[2]) + (c[2] - c[1]) * (r[0] - r[2]);
                if (std::abs(d) < 1e-12) continue;
                int cmin = std::max(0, int(std::floor(std::min({c[0], c[1], c[2]})))),
                    cmax = std::min(w - 1, int(std::ceil(std::max({c[0], c[1], c[2]}))));
                int rmin = std::max(0, int(std::floor(std::min({r[0], r[1], r[2]})))),
                    rmax = std::min(h - 1, int(std::ceil(std::max({r[0], r[1], r[2]}))));
                for (int yy = rmin; yy <= rmax; ++yy)
                    for (int xx = cmin; xx <= cmax; ++xx) {
                        double pc = xx + 0.5, pr = yy + 0.5;
                        double l0 = ((r[1] - r[2]) * (pc - c[2]) + (c[2] - c[1]) * (pr - r[2])) / d;
                        double l1 = ((r[2] - r[0]) * (pc - c[2]) + (c[0] - c[2]) * (pr - r[2])) / d;
                        double l2 = 1 - l0 - l1;
                        if (l0 < 0 || l1 < 0 || l2 < 0) continue;
                        float hy = float(l0 * y[0] + l1 * y[1] + l2 * y[2]);
                        size_t idx = size_t(yy) * w + xx;
                        if (hy > top[idx]) top[idx] = hy, cls[idx] = uint8_t(mc);
                    }
            }
        }
        float ylo = INFINITY, yhi = -INFINITY;
        for (size_t i = 0; i < top.size(); ++i)
            if (cls[i]) ylo = std::min(ylo, top[i]), yhi = std::max(yhi, top[i]);
        for (int yy = 0; yy < h; ++yy)
            for (int xx = 0; xx < w; ++xx) {
                size_t idx = size_t(yy) * w + xx;
                if (!cls[idx]) continue;
                double shade = 0.35 + 0.55 * (yhi > ylo ? (top[idx] - ylo) / (yhi - ylo) : 0.5);
                Rgb k = cls[idx] == BTS_MESH_RAIL   ? Rgb{235, 235, 245}
                        : cls[idx] == BTS_MESH_WOOD ? Rgb{255 * shade, 190 * shade, 120 * shade}
                                                    : Rgb{235 * shade, 235 * shade, 240 * shade};
                cv.set(xx, yy, k);
            }
    }

    if (level && (layers & BTS_MAP_DEATH_ZONES))
        for (const auto& ob : level->objects) {
            if (ob.kind != BTS_OBJ_DEATH_ZONE) continue;
            double c0 = cv.col(ob.bbox_min[0]), c1 = cv.col(ob.bbox_max[0]);
            double r0 = cv.row(ob.bbox_max[2]), r1 = cv.row(ob.bbox_min[2]);
            Rgb red{200, 40, 40};
            cv.line(c0, r0, c1, r0, 1, red), cv.line(c1, r0, c1, r1, 1, red);
            cv.line(c1, r1, c0, r1, 1, red), cv.line(c0, r1, c0, r0, 1, red);
        }
    if (level && (layers & BTS_MAP_OBJECTS))
        for (const auto& ob : level->objects) {
            if (ob.kind == BTS_OBJ_OTHER || ob.kind == BTS_OBJ_DEATH_ZONE || ob.kind == BTS_OBJ_PLAYER_BALL) continue;
            cv.disc(cv.col(ob.matrix[9]), cv.row(ob.matrix[11]), 4, Rgb{20, 20, 20});
            cv.disc(cv.col(ob.matrix[9]), cv.row(ob.matrix[11]), 3, object_colour(ob.kind));
        }

    for (const auto& d : rd) {
        const bts_map_route& r = *d.r;
        const bool coloured = r.channel || r.values;
        double lo = r.range_min, hi = r.range_max;
        if (coloured && !(hi > lo)) {
            lo = INFINITY, hi = -INFINITY;
            for (double v : d.value)
                if (!std::isnan(v)) lo = std::min(lo, v), hi = std::max(hi, v);
        }
        const auto& stops = palette_stops(r.palette ? r.palette : "viridis");
        uint32_t c = r.colour;
        Rgb solid{double(c >> 16 & 255), double(c >> 8 & 255), double(c & 255)};
        double line_w = r.width_px > 0 ? r.width_px : 2;
        for (size_t i = 1; i < d.x.size(); ++i) {
            if (std::isnan(d.x[i - 1]) || std::isnan(d.x[i]) || r.trace->jumped(d.first + int64_t(i))) continue;
            Rgb k = solid;
            if (coloured) {
                double v = d.value[i];
                if (std::isnan(v)) continue;
                k = palette(stops, hi > lo ? (v - lo) / (hi - lo) : 0.5);
            }
            cv.line(cv.col(d.x[i - 1]), cv.row(d.z[i - 1]), cv.col(d.x[i]), cv.row(d.z[i]), line_w, k);
        }
    }
    *width = w;
    *height = h;
    if (pixel_size) *pixel_size = px;
    return rgba;
}

void write_png(const fs::path& path, const uint8_t* rgba, int32_t w, int32_t h) {
    size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(rgba, w, h, 4, &len, 6, MZ_FALSE);
    if (!png) fail(BTS_E_IO, "PNG encoding failed");
    try {
        write_file(path, png, len);
    } catch (...) {
        mz_free(png);
        throw;
    }
    mz_free(png);
}

}  // namespace bts
