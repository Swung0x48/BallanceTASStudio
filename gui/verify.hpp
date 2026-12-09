// How the GUI reads the verify of the original game's trace against the headless one (bts_retail_verify_traces), apart
// from its words, so tests/test_game_trace.cpp can check it: the verdict, the GUI's frame of a difference (the core's
// n minus 1) and whether the first secondary difference is the game's known one-frame-late point (docs/retail.md, "Full
// trace fields and HS"). The words are App's (verify_line, verify_details in gui/app.cpp).
#pragma once

#include <btstudio/btstudio.h>

#include <cstdint>
#include <cstring>

namespace verify {

enum class Verdict {
    equal,                 // as `btstudio retail play --verify`: the ball on every frame, LevelFinish and the SR
    ball,                  // the ball differs from `frame` on
    game_ended_first,      // the ball equal on every frame both played; the game's run ended at `frame` - 1
    headless_ended_first,  // the same, the headless run ended first
    finish,                // the ball equal, LevelFinish at another frame
    sr                     // the ball and LevelFinish equal, the SR not
};

struct Reading {
    Verdict verdict = Verdict::equal;
    int64_t frame = -1;          // the GUI frame the playhead goes to: the first frame whose ball differs, -1
    int64_t other_frame = -1;    // the GUI frame of the first secondary difference, -1
    bool known_points = false;   // that difference is `points`: the game takes a 500 ms point off one frame later
};

// frames_game and frames_headless: the valid frames of each trace.
inline Reading read(const bts_retail_verify& v, int64_t frames_game, int64_t frames_headless) {
    Reading r;
    if (v.first_ball_difference > 0) r.frame = v.first_ball_difference - 1;
    if (v.first_other_difference > 0) {
        r.other_frame = v.first_other_difference - 1;
        r.known_points = v.other_field && std::strcmp(v.other_field, "points") == 0;
    }
    if (v.first_ball_difference > 0) {
        // The core counts a frame only one run played as a ball difference: one run ended there.
        if (v.first_ball_difference == v.frames_compared + 1 && frames_game != frames_headless)
            r.verdict = frames_game < frames_headless ? Verdict::game_ended_first : Verdict::headless_ended_first;
        else
            r.verdict = Verdict::ball;
    } else if (!v.finish_equal) {
        r.verdict = Verdict::finish;
    } else if (!v.sr_equal) {
        r.verdict = Verdict::sr;
    }
    return r;
}

// A game trace belongs to the record version the game played: any later version makes it stale, as a headless trace.
inline bool stale(uint64_t played_version, uint64_t record_version) { return played_version != record_version; }

}  // namespace verify
