// Comparison (design 12.3): distance alignment against a reference route, metrics and split times.
#include "compare.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace bts {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

struct Vertex {
    double p[3];
    double t, t_leave, speed, s;  // t: arrival; t_leave: the last frame there (the ball stood still until then)
    bool jump;  // reached by a jump (bts_trace::jumped) or across frames without a position: the segment into it is
                // not part of the route, as the distance channel and the map break there too
};

struct Projection {
    double d = INFINITY, u = 0;
    size_t seg = 0;
};

// Closest point of segment a-b to p.
Projection project(const Vertex& a, const Vertex& b, const double* p, size_t seg) {
    double ab[3], ap[3], len2 = 0, dot = 0;
    for (int c = 0; c < 3; ++c) {
        ab[c] = b.p[c] - a.p[c], ap[c] = p[c] - a.p[c];
        len2 += ab[c] * ab[c], dot += ab[c] * ap[c];
    }
    double u = len2 > 0 ? std::clamp(dot / len2, 0.0, 1.0) : 0.0, d2 = 0;
    for (int c = 0; c < 3; ++c) {
        double q = a.p[c] + u * ab[c] - p[c];
        d2 += q * q;
    }
    return {std::sqrt(d2), u, seg};
}

double lerp(double a, double b, double u) { return a + (b - a) * u; }

// Reference segments in a coarse 3D grid, to find where a diverged route meets the reference again.
struct SegmentGrid {
    double cell;
    std::unordered_map<uint64_t, std::vector<size_t>> cells;
    static uint64_t key(int64_t x, int64_t y, int64_t z) {
        return (uint64_t(x & 0x1FFFFF) << 42) | (uint64_t(y & 0x1FFFFF) << 21) | uint64_t(z & 0x1FFFFF);
    }
    int64_t idx(double v) const { return static_cast<int64_t>(std::floor(v / cell)); }
    SegmentGrid(const std::vector<Vertex>& v, double c) : cell(c) {
        for (size_t k = 0; k + 1 < v.size(); ++k) {
            int64_t lo[3], hi[3];
            for (int a = 0; a < 3; ++a) lo[a] = idx(std::min(v[k].p[a], v[k + 1].p[a])), hi[a] = idx(std::max(v[k].p[a], v[k + 1].p[a]));
            // Jumps are not route. The box of a segment is filled cell by cell, so one over many cells (only a line
            // that keeps BTS_TF_IVP across a teleport has one) is left out to bound the cost; the window search still
            // matches it.
            if (v[k + 1].jump || (hi[0] - lo[0] + 1) * (hi[1] - lo[1] + 1) * (hi[2] - lo[2] + 1) > 64) continue;
            for (int64_t x = lo[0]; x <= hi[0]; ++x)
                for (int64_t y = lo[1]; y <= hi[1]; ++y)
                    for (int64_t z = lo[2]; z <= hi[2]; ++z) cells[key(x, y, z)].push_back(k);
        }
    }
};

int64_t first_event(const bts_trace& tr, int32_t kind, int32_t a, bool any_a) {
    for (int64_t i = 0; i < tr.event_count(); ++i) {
        bool stale;
        const auto& e = tr.event_at(i, &stale);
        if (!stale && int32_t(e.ev.kind) == kind && (any_a || e.ev.a == a)) return e.ev.frame;
    }
    return -1;
}

// A record's clock, so the finish split is the SR difference (design 12.3): from its SR start (the first SR_START
// event) the SR timer, which a pause stops; before it, game time shifted to meet the timer. Without an SR start, game
// time.
std::vector<double> race_clock(const bts_trace& tr) {
    static const int f_time = field_index("game_time_ms"), f_sr = field_index("sr_ms");
    int64_t start = first_event(tr, BTS_EV_SR_START, 0, true);
    if (start >= tr.valid) start = -1;  // an event ahead of the frames a running run has delivered
    double zero = start >= 0 ? tr.raw(f_time, 0, start) - tr.raw(f_sr, 0, start) : 0;
    std::vector<double> t(size_t(tr.valid));
    for (int64_t i = 0; i < tr.valid; ++i)
        t[size_t(i)] = start >= 0 && i >= start ? tr.raw(f_sr, 0, i) : tr.raw(f_time, 0, i) - zero;
    return t;
}

}  // namespace

std::unique_ptr<bts_comparison> compare_traces(const bts_trace& ref, const bts_trace& other, const bts_compare_options& o) {
    double window = o.window > 0 ? o.window : 30.0;
    double diverge = o.diverge_distance > 0 ? o.diverge_distance : 4.0;
    if (ref.level && other.level && ref.level != other.level) fail(BTS_E_ARG, "the traces are of different levels");
    auto c = std::make_unique<bts_comparison>();
    const std::vector<double> rclock = race_clock(ref), oclock = race_clock(other);

    // The reference line: the ball positions, with the frames where the ball stands still merged into one vertex.
    const auto &rx = ref.derived("pos.x"), &ry = ref.derived("pos.y"), &rz = ref.derived("pos.z");
    const auto& rspeed = ref.derived("speed");
    std::vector<Vertex> v;
    std::vector<double> ref_s(size_t(ref.valid), kNaN);
    for (int64_t i = 0; i < ref.valid; ++i) {
        if (std::isnan(rx[i])) continue;
        double t = rclock[size_t(i)];
        Vertex x{{rx[i], ry[i], rz[i]}, t, t, rspeed[i], 0, ref.jumped(i) || (i > 0 && std::isnan(rx[i - 1]))};
        if (!v.empty()) {
            double d = std::hypot(x.p[0] - v.back().p[0], x.p[1] - v.back().p[1], x.p[2] - v.back().p[2]);
            if (d < 1e-9) {
                v.back().t_leave = t;
                ref_s[size_t(i)] = v.back().s;
                continue;
            }
            x.s = v.back().s + (x.jump ? 0 : d);
        }
        v.push_back(x);
        ref_s[size_t(i)] = x.s;
    }
    if (v.size() < 2) fail(BTS_E_NOT_READY, "the reference has fewer than two ball positions");
    SegmentGrid grid(v, std::max(diverge, 4.0));

    // The reference's time at point u of segment k. On a vertex where it stood still, the moment of its stay closest
    // to the other record's time t, so two balls waiting at the same place are level.
    auto t_ref_at = [&](size_t k, double u, double t) {
        const Vertex &a = v[k], &b = v[k + 1];
        if (u <= 0) return std::clamp(t, a.t, a.t_leave);
        if (u >= 1) return std::clamp(t, b.t, b.t_leave);
        return lerp(a.t_leave, b.t, u);
    };
    auto t_at_s = [&](double s, double t) {
        auto it = std::lower_bound(v.begin(), v.end(), s, [](const Vertex& a, double x) { return a.s < x; });
        if (it == v.begin()) return t_ref_at(0, 0, t);
        if (it == v.end()) return t_ref_at(v.size() - 2, 1, t);
        size_t k = size_t(it - v.begin()) - 1;  // v[k].s < s <= v[k + 1].s
        return t_ref_at(k, (s - v[k].s) / (v[k + 1].s - v[k].s), t);
    };
    // Reference position at a time of the comparison's clock (for the gap at the same time). Where the reference's SR
    // timer stands still (a pause, a death) it has no one position at that time.
    auto ref_pos_at_t = [&](double t, double* p) {
        int64_t lo = 0, hi = ref.valid - 1;
        if (hi < 0 || t < rclock[0] || t > rclock[size_t(hi)]) return false;
        while (hi - lo > 1) {
            int64_t mid = (lo + hi) / 2;
            (rclock[size_t(mid)] <= t ? lo : hi) = mid;
        }
        double t0 = rclock[size_t(lo)], t1 = rclock[size_t(hi)];
        if (t1 == t0 || (lo > 0 && rclock[size_t(lo - 1)] == t)) return false;
        double u = (t - t0) / (t1 - t0);
        const double* cols[3] = {rx.data(), ry.data(), rz.data()};
        for (int a = 0; a < 3; ++a) p[a] = lerp(cols[a][lo], cols[a][hi], u);
        return !std::isnan(p[0]);
    };

    const auto &ox = other.derived("pos.x"), &oy = other.derived("pos.y"), &oz = other.derived("pos.z");
    const auto& ospeed = other.derived("speed");
    size_t seg = 0;
    double s_cur = 0;
    for (int64_t j = 0; j < other.valid; ++j) {
        if (std::isnan(ox[j])) continue;
        double p[3] = {ox[j], oy[j], oz[j]};
        double t = oclock[size_t(j)];
        // Forward-only, windowed: never back across a loop, never far ahead to a later pass of the same place.
        Projection best;
        size_t k = seg;
        for (; k + 1 < v.size() && v[k].s <= s_cur + window; ++k) {
            if (v[k + 1].jump) continue;
            Projection q = project(v[k], v[k + 1], p, k);
            if (q.d < best.d) best = q;
        }
        bool on = best.d <= diverge;
        Projection lateral_from = best;
        if (!on) {
            // Diverged (a shortcut, or a wide line): rejoin at the nearest-in-order reference segment ahead.
            Projection rejoin;
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dz = -1; dz <= 1; ++dz) {
                        auto it = grid.cells.find(SegmentGrid::key(grid.idx(p[0]) + dx, grid.idx(p[1]) + dy, grid.idx(p[2]) + dz));
                        if (it == grid.cells.end()) continue;
                        for (size_t sk : it->second) {
                            if (sk < k || (rejoin.d <= diverge && sk >= rejoin.seg)) continue;
                            Projection q = project(v[sk], v[sk + 1], p, sk);
                            if (q.d <= diverge) rejoin = q;
                        }
                    }
            if (rejoin.d <= diverge) best = rejoin, on = true, lateral_from = rejoin;
        }
        double t_ref = kNaN, sp_ref = kNaN;
        if (on) {
            const Vertex &a = v[best.seg], &b = v[best.seg + 1];
            double s = lerp(a.s, b.s, best.u);
            seg = best.seg;
            if (s >= s_cur) {
                s_cur = s;
                t_ref = t_ref_at(best.seg, best.u, t);
            } else {
                t_ref = t_at_s(s_cur, t);
            }
            sp_ref = lerp(a.speed, b.speed, best.u);
        }
        double lat = kNaN;
        if (lateral_from.d < INFINITY) {
            const Vertex &a = v[lateral_from.seg], &b = v[lateral_from.seg + 1];
            double dx = b.p[0] - a.p[0], dz = b.p[2] - a.p[2], h = std::hypot(dx, dz);
            double qx = p[0] - lerp(a.p[0], b.p[0], lateral_from.u), qz = p[2] - lerp(a.p[2], b.p[2], lateral_from.u);
            // Travelling along +z, +x is the player's right: right = (dz, -dx) / |d|.
            if (h > 1e-9) lat = (qx * dz - qz * dx) / h;
        }
        double gp[3], gap = kNaN;
        if (ref_pos_at_t(t, gp)) gap = std::sqrt((gp[0] - p[0]) * (gp[0] - p[0]) + (gp[1] - p[1]) * (gp[1] - p[1]) +
                                                 (gp[2] - p[2]) * (gp[2] - p[2]));
        c->frame.push_back(j);
        c->s.push_back(s_cur);
        c->time.push_back(t);
        c->dt.push_back(on ? t - t_ref : kNaN);
        c->lateral.push_back(lat);
        c->speed_diff.push_back(on ? ospeed[j] - sp_ref : kNaN);
        c->gap.push_back(gap);
        c->diverged.push_back(on ? 0 : 1);
    }

    // Splits: sector starts, markers on the reference, the finish.
    // A finished run's SR ends with the timer's tail after LevelFinish (frames with no record), so the finish split
    // takes the SR itself.
    auto split_time = [&](const bts_trace& tr, const std::vector<double>& clock, int64_t f, bool finish) {
        if (finish && f >= 0 && tr.state == BTS_TRACE_COMPLETE && tr.end_reason == BTS_END_FINISH && tr.sr_ms >= 0)
            return tr.sr_ms;
        return f >= 0 && f < tr.valid ? clock[size_t(f)] : kNaN;
    };
    std::vector<int32_t> sectors;
    for (const bts_trace* tr : {&ref, &other})
        for (int64_t i = 0; i < tr->event_count(); ++i) {
            bool stale;
            const auto& e = tr->event_at(i, &stale);
            if (!stale && e.ev.kind == BTS_EV_SECTOR) sectors.push_back(e.ev.a);
        }
    std::sort(sectors.begin(), sectors.end());
    sectors.erase(std::unique(sectors.begin(), sectors.end()), sectors.end());
    for (int32_t sct : sectors) {
        bts_split sp{};
        sp.kind = BTS_SPLIT_SECTOR;
        sp.sector = sct;
        sp.frame_ref = first_event(ref, BTS_EV_SECTOR, sct, false);
        sp.frame_other = first_event(other, BTS_EV_SECTOR, sct, false);
        c->split_names.push_back("sector " + std::to_string(sct));
        c->splits.push_back(sp);
    }
    for (int32_t m = 0; m < o.marker_count; ++m) {
        int64_t f = o.marker_frames[m];
        bts_split sp{};
        sp.kind = BTS_SPLIT_MARKER;
        sp.frame_ref = f >= 0 && f < ref.valid ? f : -1;
        sp.frame_other = -1;
        sp.time_other_ms = kNaN;
        double sm = sp.frame_ref >= 0 ? ref_s[size_t(f)] : kNaN;
        for (size_t i = 0; !std::isnan(sm) && i < c->s.size(); ++i) {
            if (c->diverged[i] || c->s[i] < sm) continue;
            sp.frame_other = c->frame[i];
            sp.time_other_ms = c->time[i];
            if (i > 0 && c->s[i] > c->s[i - 1])
                sp.time_other_ms = lerp(c->time[i - 1], c->time[i], (sm - c->s[i - 1]) / (c->s[i] - c->s[i - 1]));
            break;
        }
        c->split_names.push_back(o.marker_names && o.marker_names[m] ? o.marker_names[m] : "marker");
        c->splits.push_back(sp);
    }
    {
        bts_split sp{};
        sp.kind = BTS_SPLIT_FINISH;
        sp.frame_ref = first_event(ref, BTS_EV_LEVEL_FINISH, 0, true);
        sp.frame_other = first_event(other, BTS_EV_LEVEL_FINISH, 0, true);
        c->split_names.push_back("finish");
        c->splits.push_back(sp);
    }
    for (size_t i = 0; i < c->splits.size(); ++i) {
        bts_split& sp = c->splits[i];
        bool finish = sp.kind == BTS_SPLIT_FINISH;
        sp.time_ref_ms = split_time(ref, rclock, sp.frame_ref, finish);
        if (sp.kind != BTS_SPLIT_MARKER) sp.time_other_ms = split_time(other, oclock, sp.frame_other, finish);
        sp.delta_ms = sp.time_other_ms - sp.time_ref_ms;
    }
    // Order by the reference's time (splits it never reached last), then the gain against the previous split.
    std::vector<size_t> order(c->splits.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        double ta = c->splits[a].time_ref_ms, tb = c->splits[b].time_ref_ms;
        if (std::isnan(ta) || std::isnan(tb)) return !std::isnan(ta) && std::isnan(tb);
        return ta < tb;
    });
    std::vector<bts_split> sorted;
    std::vector<std::string> names;
    double prev = 0;
    for (size_t i : order) {
        bts_split sp = c->splits[i];
        sp.gain_ms = std::isnan(sp.delta_ms) ? kNaN : sp.delta_ms - prev;
        if (!std::isnan(sp.delta_ms)) prev = sp.delta_ms;
        sorted.push_back(sp);
        names.push_back(c->split_names[i]);
    }
    c->splits = std::move(sorted);
    c->split_names = std::move(names);
    for (size_t i = 0; i < c->splits.size(); ++i) c->splits[i].name = c->split_names[i].c_str();
    return c;
}

}  // namespace bts
