// The frame at the playhead, read from the current record's trace for the Dashboard and the Frame Inspector, and the
// GUI's PSI phase rule (docs/gui.md, "Dashboard and Frame Inspector").
#pragma once

#include <btstudio/btstudio.h>

#include <cstdint>
#include <string>
#include <vector>

struct App;

struct Reading {
    struct Event {
        int32_t kind, a, b;
        std::string text;
    };

    bts_record_id record = 0;
    int64_t frame = -1;          // the frame read: always the playhead after App::reading()
    bool have = false;           // the trace holds this frame
    bool stale = false;          // ... from an older version of the record
    bts_trace_record r{};
    uint32_t keys = 0;           // the trace's keys, or the record's own where the trace has no frame
    int32_t level = 0;
    std::vector<Event> events;               // at this frame
    std::vector<std::string> contact_names;  // per stored contact, "" if unknown
    uint64_t derived_serial = 0;             // moves when the derived channels were copied from the trace again

    // A channel's value at this frame (index as bts_channel_at; NaN where there is none). Raw channels are read with
    // the frame. Derived ones come from a copy of a window around the playhead, taken again at most four times a
    // second while the trace runs: NaN (and derived_ready() false) for a frame the copy does not cover, or that was
    // stale when it was copied and has been simulated again since.
    double value(int32_t channel) const;
    double value(const char* name) const;
    double derived_at(int32_t channel, int64_t f) const;  // NaN outside the copy
    bool derived_ready() const;

    void refresh(App& app);  // App::reading() calls it; it reads again only what moved

private:
    bts_record_id from_record_ = 0;
    int64_t from_frame_ = -1;
    uint64_t from_changes_ = 0;
    std::vector<double> raw_;                  // per channel (NaN for the derived ones)
    int64_t valid_ = 0;                        // the trace's valid frames at the last refresh
    // The derived copy: frames [lo_, hi_) of each derived channel, taken at derived_time_ when changes was
    // derived_changes_.
    bts_record_id derived_record_ = 0;
    int64_t lo_ = 0, hi_ = 0, copied_valid_ = 0;  // copied_valid_: the trace's valid frames at the copy
    uint64_t derived_changes_ = 0;
    double derived_time_ = -1;
    std::vector<std::vector<double>> derived_;  // per channel (empty for the raw ones)
    bool copied(int64_t f) const;               // the copy holds frame f as the trace has it now
};

int32_t channel_index(const char* name);  // -1 if the core has no such channel

// PSI phase, the GUI's reading (an assumption until the core has a channel; docs/gui.md). Above 132 fps a PSI comes
// every k = fps / 132 frames, and n counts the frames since the last frame before this one that held a PSI, so the
// frame holding the PSI reads k / k. At 132 fps and below, n is the number of PSIs the frame holds and k = 1. Fills
// n[i] and k[i] for frames [first, first + count) of the trace (NaN where it has no value).
void psi_phase(const bts_trace* t, int64_t first, int64_t count, double* n, double* k);
