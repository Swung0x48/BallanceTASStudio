#include "reading.hpp"

#include "app.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// The derived copy covers this many frames before and after the playhead: playing and stepping read from it.
constexpr int64_t kBefore = 2048, kAfter = 6144;

struct Channel {
    std::string name;
    bool derived;
};

const std::vector<Channel>& channels() {
    static const std::vector<Channel> list = [] {
        std::vector<Channel> out;
        for (int32_t i = 0, n = bts_channel_count(); i < n; ++i) {
            bts_channel_info c{};
            if (bts_channel_at(i, &c) == BTS_OK) out.push_back({c.name, c.derived != 0});
            else out.push_back({"", false});
        }
        return out;
    }();
    return list;
}

}  // namespace

int32_t channel_index(const char* name) {
    static const std::unordered_map<std::string, int32_t> index = [] {
        std::unordered_map<std::string, int32_t> m;
        for (size_t i = 0; i < channels().size(); ++i) m[channels()[i].name] = int32_t(i);
        return m;
    }();
    auto it = index.find(name);
    return it == index.end() ? -1 : it->second;
}

double Reading::value(int32_t channel) const {
    if (channel < 0 || size_t(channel) >= channels().size()) return kNaN;
    if (channels()[size_t(channel)].derived) return derived_at(channel, frame);
    return size_t(channel) < raw_.size() ? raw_[size_t(channel)] : kNaN;
}

double Reading::value(const char* name) const { return value(channel_index(name)); }

// A frame that was stale at the copy and is valid now has been simulated again: the copy holds its old values.
bool Reading::copied(int64_t f) const {
    return derived_record_ == record && f >= lo_ && f < hi_ && (f < copied_valid_ || f >= valid_);
}

double Reading::derived_at(int32_t channel, int64_t f) const {
    if (channel < 0 || size_t(channel) >= derived_.size() || !copied(f)) return kNaN;
    const std::vector<double>& v = derived_[size_t(channel)];
    return size_t(f - lo_) < v.size() ? v[size_t(f - lo_)] : kNaN;
}

bool Reading::derived_ready() const { return have && copied(frame); }

void Reading::refresh(App& app) {
    bool moved = from_record_ != app.record || from_frame_ != app.frame || from_changes_ != app.changes;
    if (!moved && (derived_ready() || !have)) return;
    from_record_ = app.record, from_frame_ = app.frame, from_changes_ = app.changes;

    // The raw part: the frame's record, raw channels, events and contact names. Cheap, so read whenever anything moved.
    const std::vector<Channel>& list = channels();
    record = app.record, frame = app.frame;
    have = stale = false;
    r = bts_trace_record{};
    keys = 0;
    events.clear();
    contact_names.clear();
    raw_.assign(list.size(), kNaN);
    level = app.current().level;
    const bts_frame* frames = nullptr;
    int64_t count = 0;
    if (bts_record_frames(app.project, record, &frames, &count) == BTS_OK && frame < count) keys = frames[frame].keys;
    bts_trace* t = app.trace(record);
    bts_trace_info ti{};
    if (!t || bts_trace_info_get(t, &ti) != BTS_OK || frame >= ti.frames || bts_trace_frame(t, frame, &r) != BTS_OK)
        return;
    have = true;
    valid_ = ti.valid_frames;
    stale = frame >= ti.valid_frames;
    keys = r.keys;
    if (ti.level) level = ti.level;
    for (size_t i = 0; i < list.size(); ++i)
        if (!list[i].derived && bts_trace_channel(t, list[i].name.c_str(), frame, 1, &raw_[i]) != BTS_OK) raw_[i] = kNaN;
    const bts_level* data = app.level_data(record);
    for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) {
        const char* name = data && r.contacts[i].other != 0xFFFFFFFFu ? bts_level_name(data, r.contacts[i].other) : nullptr;
        contact_names.push_back(name ? name : "");
    }
    for (int64_t i = 0, n = bts_trace_event_count(t); i < n; ++i) {
        bts_event_info e{};
        if (bts_trace_event(t, i, &e) != BTS_OK || e.frame > frame) break;
        if (e.frame == frame) events.push_back({e.kind, e.a, e.b, e.text ? e.text : ""});
    }

    // The derived part. The first read after the trace changed makes the core compute each derived channel over the
    // whole trace, so while a run streams in (changes moves every UI frame) the copy is taken at most four times a
    // second; in between, frames inside the copy read from it.
    double now = double(SDL_GetTicksNS()) * 1e-9;
    bool covered = copied(frame);
    bool newer = derived_record_ != record || derived_changes_ != app.changes;
    bool throttled = ti.state == BTS_TRACE_RUNNING && derived_record_ == record && now - derived_time_ < 0.25;
    if ((covered && !newer) || throttled) return;
    lo_ = std::max<int64_t>(0, frame - kBefore);
    hi_ = std::min<int64_t>(ti.frames, frame + kAfter);
    derived_.assign(list.size(), {});
    for (size_t i = 0; i < list.size(); ++i) {
        if (!list[i].derived) continue;
        derived_[i].assign(size_t(hi_ - lo_), kNaN);
        bts_trace_channel(t, list[i].name.c_str(), lo_, hi_ - lo_, derived_[i].data());
    }
    derived_record_ = record;
    copied_valid_ = ti.valid_frames;
    derived_changes_ = app.changes;
    derived_time_ = now;
    ++derived_serial;
}

void psi_phase(const bts_trace* t, int64_t first, int64_t count, double* n, double* k) {
    std::fill(n, n + count, kNaN);
    std::fill(k, k + count, kNaN);
    std::vector<double> delta(size_t(std::max<int64_t>(count, 0)));
    // n is the core's psi_phase channel; k the cycle length the frame's rate gives.
    if (count <= 0 || bts_trace_channel(t, "psi_phase", first, count, n) != BTS_OK ||
        bts_trace_channel(t, "delta_ms", first, count, delta.data()) != BTS_OK)
        return;
    for (int64_t i = 0; i < count; ++i) {
        double fps = delta[size_t(i)] > 0 ? 1000.0 / delta[size_t(i)] : 0;
        if (fps > 0) k[i] = fps < 132.5 ? 1.0 : fps / 132.0;
    }
}
