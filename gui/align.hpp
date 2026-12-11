// The Compare workspace's shared axis (docs/gui.md, "Compare workspace"): where every compared record stands at
// a point of the axis.
//
// The axis is game time (milliseconds): each frame of a record lasts its own delta on it, so every record runs at the
// same speed whatever its frame rate. With Options::fold_pauses the frames while the game is paused take no time on
// it: a pause is cut out.
// Same time: every record at the same game time since its start; a record that has ended stays at its last frame
// (with equal frame deltas this is the same frame number).
// Same place: anchors are moments every record passes (the SR start, a
// checkpoint lit, a ball change, a score ball taken, the level finish, or a pair of frames the user marked), matched
// against the reference. Between two anchors each record plays its own frames at their own deltas; a record that
// reaches the next anchor sooner waits there (a gap of its own on the axis) until the slowest has reached it, and from
// the anchor all go on together. Nothing is stretched or interpolated: wherever a record does not wait, the axis runs
// at the speed of its game time, the same for every record whatever its frame rate, so a gap is exactly the game time
// it was ahead.
//
// Pure C++ on the core's C API types: the GUI computes it, the tests check it.
#pragma once

#include <btstudio/btstudio.h>

#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace align {

enum Kind { kStart, kSector, kBall, kPoint, kFinish, kManual, kKinds };

const char* kind_id(Kind k);  // "start", "sector", ... as the project setting compare.anchors.kinds spells them

// A moment of one record that may become an anchor.
struct Event {
    Kind kind = kStart;
    int64_t frame = 0;  // the frame it happened in
    int32_t a = 0;      // the sector lit, the new ball type
    float p[3] = {};    // the ball's position then
    bool has_p = false;
};

struct Input {
    int64_t frames = 0;         // the record's length
    std::vector<Event> events;  // in frame order
    // The game time each frame takes (ms). Missing or short: 1000/264 for the rest.
    std::vector<float> delta_ms;
    // The frames the game is paused in, [from, to): with Options::fold_pauses they take no time on the axis.
    std::vector<std::pair<int64_t, int64_t>> paused;
};

// The paused stretches of a trace: from a pause to the resume (the frames in between neither run the physics nor the SR
// timer), the last one to `frames` when the record ends paused.
std::vector<std::pair<int64_t, int64_t>> pauses_of(const bts_trace* trace, int64_t frames);

// The events of a trace that can be anchors (kStart, kSector, kBall, kPoint, kFinish).
std::vector<Event> events_of(const bts_trace* trace);

struct Options {
    bool position = false;            // same place (anchors); false: same time
    bool fold_pauses = false;         // the paused frames take no time on the axis
    uint32_t kinds = (1u << kStart) | (1u << kSector) | (1u << kBall) | (1u << kFinish) | (1u << kManual);
    std::set<std::string> off;        // anchors the user removed (their keys)
    // Pairs the user marked: per anchor one frame per record, in the records' order (-1: not marked yet; such an
    // anchor is not used).
    std::vector<std::vector<int64_t>> manual;
    float radius = 4.0f;              // a ball change or a score ball matches within this distance of the reference's
};

struct Anchor {
    std::string key;             // stable over edits that do not change what it is ("sector:3", "ball:2", "manual:0")
    Kind kind = kStart;
    std::vector<int64_t> frame;  // per record
    enum State { used, off, out_of_order } state = used;
};

struct Layout {
    bool position = false;            // same place (anchors); false: same time
    double length = 0;                // the axis' length
    std::vector<int64_t> frames;      // per record, its length
    std::vector<Anchor> anchors;      // every anchor found in all records, in the reference's order, with its state
    // Per record, where each frame starts in the record's own game time (the deltas before it), its length + 1
    // entries.
    std::vector<std::vector<double>> starts;
    // The segments between the used anchors: their start on the axis and length (the longest record's), and per
    // record the first frame and the frames it plays in the segment.
    struct Segment {
        double start = 0, length = 0;
        std::vector<int64_t> first, count;
    };
    std::vector<Segment> segments;

    // The frame record r shows at axis point t (clamped to the axis; a waiting record shows the anchor's frame).
    int64_t frame_at(size_t r, double t) const;
    // Where frame f of record r starts on the axis (the first point, if it waits there), and how long it lasts there.
    double pos_of(size_t r, int64_t f) const;
    double width_of(size_t r, int64_t f) const;
    // Whether record r waits at axis point t.
    bool waits(size_t r, double t) const;
    // Record r waits during [from, to) of each of these.
    struct Gap {
        double from, to;
    };
    std::vector<Gap> gaps(size_t r) const;
};

// records[0] is the reference.
Layout build(const std::vector<Input>& records, const Options& o);

}  // namespace align
