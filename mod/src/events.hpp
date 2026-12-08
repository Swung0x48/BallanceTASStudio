#pragma once
// Events, the SR timer and the per-frame bookkeeping, as the headless host derives them (docs/retail-design.md 2
// "Events", 5.3): the Wait Message and Switch On Message blocks BML+ 0.3.12's hooks sit behind, read from the game
// itself rather than from BML's event callbacks.

#include "bts_proto.h"

#include "CKAll.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace btsio {

// Objects by name with their CK ids cached (Host::cached, Host::cell, Host::current_ball).
class Lookup {
public:
    void set_context(CKContext *ctx) { ctx_ = ctx; }
    CKContext *context() const { return ctx_; }
    CKObject *cached(const char *name, CK_CLASSID cid);
    int cell(const char *array, int row, int col);
    CK3dEntity *current_ball();   // CurrentLevel[0][1]

private:
    CKContext *ctx_ = nullptr;
    std::unordered_map<std::string, CK_ID> ids_;
};

class Events {
public:
    void set_level(int level) { level_ = level; }
    // The block lookup of Host::find_blocks, without sampling (B4); the error names the missing block.
    bool find_blocks(Lookup &lookup, std::string &error);
    // Gameplay_Ingame's local "ActiveBall" (BallrainIO OnLoadScript).
    void set_active_ball_param(CKParameter *p) { active_param_id_ = p ? p->GetID() : 0; }
    // Frame 0's time hook, state armed (5.3 step 0): the Wait Message outputs and the codes of frame 0.
    void baseline();
    // F1 of frame k + 1 for record k (5.3 steps 1 to 7): applies frame k's events and delta d_k, the points
    // bookkeeping with r.points, then r's sr_ms and flags and the hash, and reads frame k + 1's codes.
    void finish(bts_trace_record &r, float d);
    // F1 after a tail tick (5.4): that tick's events and delta, then the next codes; no record.
    void tail(float d);
    // Before each run's first frame and each tail frame: the frame the next events belong to.
    void set_event_frame(int64_t f) { event_frame_ = f; }

    const std::vector<uint8_t> &bytes() const { return events_; }
    bool finished() const { return finish_index_ >= 0; }
    int64_t finish_frame() const { return finish_index_ < 0 ? -1 : finish_index_ + 1; }
    bool game_over() const { return game_over_; }
    bool sr_running() const { return sr_running_; }
    double sr() const { return sr_started_ ? sr_ : -1.0; }
    uint64_t hash() const { return hash_; }

private:
    enum Code : uint8_t {
        COUNTER_ON, COUNTER_OFF, PAUSE, UNPAUSE, START_LEVEL, CHECKPOINT, BALL_OFF, EXTRA_POINT, LIFE_UP, FINISH,
        GAME_OVER, BALLNAV_ON, BALLNAV_OFF, CAMNAV_ON, CAMNAV_OFF
    };
    void after_tick(float d);
    void read_messages();
    void apply(Code code);
    void event(uint32_t kind, int32_t a = 0, int32_t b = 0);
    CK3dEntity *active_ball();

    struct SwitchWatch {
        CK_ID script, block, owner;
        int message;
        Code code;
    };
    struct WaitWatch {
        CK_ID block;
        Code code;
        bool active;   // the output the message manager activated, not yet processed
    };
    Lookup *lookup_ = nullptr;
    int level_ = 0;
    std::vector<SwitchWatch> switches_;
    std::vector<WaitWatch> waits_;
    std::vector<Code> pending_;   // Switch On Message codes of the next frame
    std::vector<uint8_t> events_;
    int64_t event_frame_ = 0;
    double sr_ = 0;
    bool sr_running_ = false, sr_started_ = false, paused_ = false, ballnav_ = false, dead_ = false;
    bool game_over_ = false;
    int64_t finish_index_ = -1;
    int32_t points_before_ = 0;
    int32_t extra_gain_ = 0;
    uint64_t hash_ = 1469598103934665603ull;
    CK_ID active_param_id_ = 0, active_ball_id_ = 0;
};

}  // namespace btsio
