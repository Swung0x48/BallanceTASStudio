// The Compare workspace's shared time axis (docs/gui.md, "Compare workspace"): where every compared record stands at
// a point of the axis.
//
// Same frame: the axis is the frame number; a record that has ended stays at its last frame.
// Same place: anchors are moments every record passes (the SR start, a checkpoint lit, a ball change, a score ball
// taken, the level finish, or a pair of frames the user marked), matched against the reference. Between two anchors
// each record plays at its own pace, one axis step a frame; a record that reaches the next anchor sooner waits there
// (a gap of its own on the axis) until the slowest has reached it, and from the anchor all go on together. Nothing
// is stretched or interpolated: every record runs one frame per axis step wherever it is not waiting, so a gap is
// exactly the frames it was ahead.
//
// Pure C++ on the core's C API types: the GUI computes it, the tests check it.
#pragma once

#include <btstudio/btstudio.h>

#include <cstdint>
#include <set>
#include <string>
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
};

// The events of a trace that can be anchors (kStart, kSector, kBall, kPoint, kFinish).
std::vector<Event> events_of(const bts_trace* trace);

struct Options {
    bool position = false;            // same place (anchors); false: same frame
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
    bool position = false;
    int64_t length = 0;               // axis steps
    std::vector<int64_t> frames;      // per record, its length
    std::vector<Anchor> anchors;      // every anchor found in all records, in the reference's order, with its state
    // The segments between the used anchors: their start on the axis, and per record the first frame and the frames
    // it plays in the segment; the segment lasts as long as its longest record.
    struct Segment {
        int64_t start = 0, length = 0;
        std::vector<int64_t> first, count;
    };
    std::vector<Segment> segments;

    // The frame record r shows at axis step t (clamped to the axis; a waiting record shows the anchor's frame).
    int64_t frame_at(size_t r, int64_t t) const;
    // The axis step where record r plays frame f (the first one, if it waits there).
    int64_t step_of(size_t r, int64_t f) const;
    // Record r waits during [from, to) of each of these.
    struct Gap {
        int64_t from, to;
    };
    std::vector<Gap> gaps(size_t r) const;
};

// records[0] is the reference.
Layout build(const std::vector<Input>& records, const Options& o);

}  // namespace align
