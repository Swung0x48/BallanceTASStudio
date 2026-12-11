#include "align.hpp"

#include <algorithm>
#include <cmath>

namespace align {

const char* kind_id(Kind k) {
    static const char* const ids[kKinds] = {"start", "sector", "ball", "point", "finish", "manual"};
    return k >= 0 && k < kKinds ? ids[k] : "";
}

std::vector<Event> events_of(const bts_trace* trace) {
    std::vector<Event> out;
    if (!trace) return out;
    for (int64_t i = 0, n = bts_trace_event_count(trace); i < n; ++i) {
        bts_event_info e{};
        if (bts_trace_event(trace, i, &e) != BTS_OK) continue;
        Event v;
        switch (e.kind) {
            case BTS_EV_SR_START: v.kind = kStart; break;
            case BTS_EV_SECTOR: v.kind = kSector; break;
            case BTS_EV_BALL_CHANGE: v.kind = kBall; break;
            case BTS_EV_EXTRA_POINT: v.kind = kPoint; break;
            case BTS_EV_LEVEL_FINISH: v.kind = kFinish; break;
            default: continue;
        }
        v.frame = e.frame;
        v.a = e.a;
        bts_trace_record r{};
        if (bts_trace_frame(trace, e.frame, &r) == BTS_OK && (r.flags & BTS_TF_BALL)) {
            v.p[0] = r.ball_matrix[9], v.p[1] = r.ball_matrix[10], v.p[2] = r.ball_matrix[11];
            v.has_p = true;
        }
        out.push_back(v);
    }
    return out;
}

std::vector<std::pair<int64_t, int64_t>> pauses_of(const bts_trace* trace, int64_t frames) {
    std::vector<std::pair<int64_t, int64_t>> out;
    if (!trace) return out;
    int64_t from = -1;
    for (int64_t i = 0, n = bts_trace_event_count(trace); i < n; ++i) {
        bts_event_info e{};
        if (bts_trace_event(trace, i, &e) != BTS_OK || e.kind != BTS_EV_PAUSE) continue;
        if (e.a && from < 0) from = e.frame;
        else if (!e.a && from >= 0) out.push_back({from, e.frame}), from = -1;
    }
    if (from >= 0 && from < frames) out.push_back({from, frames});
    return out;
}

namespace {

std::vector<const Event*> of_kind(const Input& in, Kind k) {
    std::vector<const Event*> out;
    for (const Event& e : in.events)
        if (e.kind == k) out.push_back(&e);
    return out;
}

bool near(const Event& a, const Event& b, float radius) {
    if (!a.has_p || !b.has_p) return false;
    const float dx = a.p[0] - b.p[0], dy = a.p[1] - b.p[1], dz = a.p[2] - b.p[2];
    return dx * dx + dy * dy + dz * dz <= radius * radius;
}

// The first event of a kind (with this `a` when match_a), or -1.
int64_t first_of(const Input& in, Kind k, bool match_a, int32_t a) {
    for (const Event& e : in.events)
        if (e.kind == k && (!match_a || e.a == a)) return e.frame;
    return -1;
}

// The events of a kind the reference has in order (ball changes, score balls), matched in another record in the same
// order: each to the first unmatched one after the previous match that is close enough (and of the same new ball).
std::vector<int64_t> match_in_order(const Input& ref, const Input& other, Kind k, bool match_a, float radius) {
    const std::vector<const Event*> want = of_kind(ref, k), have = of_kind(other, k);
    std::vector<int64_t> out(want.size(), -1);
    size_t from = 0;
    for (size_t i = 0; i < want.size(); ++i)
        for (size_t j = from; j < have.size(); ++j)
            if ((!match_a || have[j]->a == want[i]->a) && near(*want[i], *have[j], radius)) {
                out[i] = have[j]->frame;
                from = j + 1;
                break;
            }
    return out;
}

}  // namespace

Layout build(const std::vector<Input>& records, const Options& o) {
    Layout L;
    L.position = o.position;
    const size_t n = records.size();
    for (const Input& r : records) L.frames.push_back(std::max<int64_t>(r.frames, 0));
    if (n == 0) return L;

    std::vector<int64_t> cuts;  // per used anchor, one frame per record (flattened: anchor k, record r at k * n + r)
    if (o.position) {
        // Every anchor the reference has that each record has too.
        std::vector<Anchor> found;
        auto add = [&](std::string key, Kind kind, std::vector<int64_t> frames) {
            if (std::any_of(frames.begin(), frames.end(), [](int64_t f) { return f < 0; })) return;
            Anchor a;
            a.key = std::move(key), a.kind = kind, a.frame = std::move(frames);
            found.push_back(std::move(a));
        };
        const Input& ref = records[0];
        for (Kind k : {kStart, kFinish}) {
            std::vector<int64_t> f;
            for (const Input& r : records) f.push_back(first_of(r, k, false, 0));
            add(kind_id(k), k, f);
        }
        std::set<int32_t> sectors;
        for (const Event* e : of_kind(ref, kSector)) {
            if (!sectors.insert(e->a).second) continue;
            std::vector<int64_t> f;
            for (const Input& r : records) f.push_back(first_of(r, kSector, true, e->a));
            add("sector:" + std::to_string(e->a), kSector, f);
        }
        for (Kind k : {kBall, kPoint}) {
            const size_t count = of_kind(ref, k).size();
            std::vector<std::vector<int64_t>> per(n);
            for (size_t r = 0; r < n; ++r) {
                if (r == 0) {
                    for (const Event* e : of_kind(ref, k)) per[0].push_back(e->frame);
                } else {
                    per[r] = match_in_order(ref, records[r], k, k == kBall, o.radius);
                }
            }
            for (size_t i = 0; i < count; ++i) {
                std::vector<int64_t> f;
                for (size_t r = 0; r < n; ++r) f.push_back(per[r][i]);
                add(std::string(kind_id(k)) + ":" + std::to_string(i), k, f);
            }
        }
        for (size_t i = 0; i < o.manual.size(); ++i) {
            if (o.manual[i].size() != n) continue;
            add("manual:" + std::to_string(i), kManual, o.manual[i]);
        }
        // In the reference's order; one that would send any record back in time is out of order.
        std::stable_sort(found.begin(), found.end(), [](const Anchor& a, const Anchor& b) { return a.frame[0] < b.frame[0]; });
        std::vector<int64_t> last(n, -1);
        for (Anchor& a : found) {
            if (!(o.kinds & (1u << a.kind)) || o.off.count(a.key)) {
                a.state = Anchor::off;
                continue;
            }
            bool ok = true;
            for (size_t r = 0; r < n; ++r) ok = ok && a.frame[r] > last[r] && a.frame[r] < std::max<int64_t>(L.frames[r], 1);
            if (!ok) {
                a.state = Anchor::out_of_order;
                continue;
            }
            for (size_t r = 0; r < n; ++r) cuts.push_back(a.frame[r]), last[r] = a.frame[r];
        }
        L.anchors = std::move(found);
    }

    // Where each frame starts in the record's own game time: the deltas before it, a paused frame's not counted when
    // pauses are folded.
    const std::vector<std::pair<int64_t, int64_t>> none;
    for (size_t r = 0; r < n; ++r) {
        std::vector<double> st(size_t(L.frames[r]) + 1, 0.0);
        const auto& pauses = o.fold_pauses ? records[r].paused : none;
        size_t p = 0;
        for (int64_t f = 0; f < L.frames[r]; ++f) {
            while (p < pauses.size() && pauses[p].second <= f) ++p;
            const bool paused = p < pauses.size() && f >= pauses[p].first;
            const std::vector<float>& d = records[r].delta_ms;
            const double w = paused ? 0.0 : size_t(f) < d.size() && d[size_t(f)] > 0 ? double(d[size_t(f)]) : 1000.0 / 264;
            st[size_t(f) + 1] = st[size_t(f)] + w;
        }
        L.starts.push_back(std::move(st));
    }

    // The segments: from frame 0 to the first anchor, between anchors, and from the last anchor to each record's end.
    const size_t used = cuts.size() / n;
    double start = 0;
    for (size_t k = 0; k <= used; ++k) {
        Layout::Segment s;
        s.start = start;
        for (size_t r = 0; r < n; ++r) {
            const int64_t from = k == 0 ? 0 : cuts[(k - 1) * n + r];
            const int64_t to = k == used ? L.frames[r] : cuts[k * n + r];
            s.first.push_back(from);
            s.count.push_back(std::max<int64_t>(to - from, 0));
            const std::vector<double>& st = L.starts[r];
            s.length = std::max(s.length, st[size_t(from + s.count.back())] - st[size_t(from)]);
        }
        start += s.length;
        L.segments.push_back(std::move(s));
    }
    L.length = start;
    return L;
}

namespace {
constexpr double kEps = 1e-9;
}

int64_t Layout::frame_at(size_t r, double t) const {
    if (segments.empty() || r >= frames.size() || frames[r] <= 0) return 0;
    t = std::clamp(t, 0.0, std::max(length, 0.0));
    // the last segment that starts at or before t (segments of length 0 share a start with the next)
    size_t k = size_t(std::upper_bound(segments.begin(), segments.end(), t + kEps,
                                       [](double v, const Segment& s) { return v < s.start; }) -
                      segments.begin());
    k = k ? k - 1 : 0;
    const Segment& s = segments[k];
    const std::vector<double>& st = starts[r];
    const int64_t first = s.first[r], end = first + s.count[r];
    const double base = st[size_t(first)], at = base + (t - s.start);
    int64_t f;
    if (at < st[size_t(end)] - kEps) {
        // the frame whose span holds `at`
        f = int64_t(std::upper_bound(st.begin() + first, st.begin() + end + 1, at + kEps) - st.begin()) - 1;
    } else {
        f = k + 1 < segments.size() ? end : end - 1;  // waiting at the next anchor, or at the end
    }
    return std::clamp<int64_t>(f, 0, frames[r] - 1);
}

double Layout::pos_of(size_t r, int64_t f) const {
    if (segments.empty() || r >= frames.size() || frames[r] <= 0) return 0;
    f = std::clamp<int64_t>(f, 0, frames[r] - 1);
    const std::vector<double>& st = starts[r];
    for (const Segment& s : segments)
        if (f >= s.first[r] && f < s.first[r] + s.count[r]) return s.start + (st[size_t(f)] - st[size_t(s.first[r])]);
    return length;
}

double Layout::width_of(size_t r, int64_t f) const {
    if (r >= frames.size() || f < 0 || f >= frames[r]) return 1000.0 / 264;
    return starts[r][size_t(f) + 1] - starts[r][size_t(f)];
}

bool Layout::waits(size_t r, double t) const {
    for (const Gap& g : gaps(r))
        if (t >= g.from - kEps && t < g.to - kEps) return true;
    return false;
}

std::vector<Layout::Gap> Layout::gaps(size_t r) const {
    std::vector<Gap> out;
    if (r >= frames.size()) return out;
    for (const Segment& s : segments) {
        const double own = starts[r][size_t(s.first[r] + s.count[r])] - starts[r][size_t(s.first[r])];
        // (a wait below a microsecond is the float sums of different frame rates, not a wait)
        if (own < s.length - 1e-3) out.push_back({s.start + own, s.start + s.length});
    }
    return out;
}

}  // namespace align
