// The game view (design 10, docs/core.md "Game view"): pictures of one record drawn by the render engine. One engine
// plays the record from its load and draws the frame the view asks for; an older engine that has gone past the target
// turns into a poser that renders previews from trace records while the new one replays. Runs on the API thread.
#pragma once

#include "engine.hpp"
#include "project.hpp"

#include <chrono>
#include <map>
#include <memory>

struct bts_session;

namespace bts {

struct ViewSpec {
    EngineSpec engine;  // the render engine; its extra args get --render WxH and --view-shm
    int width = 960, height = 720;
    bool spare = true;    // keep a booted engine for the next restart
    bool preview = true;  // posed previews while the exact picture is on its way
    int cache = 16;       // exact pictures kept by frame
    int hang_ms = 60000;  // the exact engine owes frames and has not moved for this long of polling: it failed
};

// One render engine process and its view block (bts_proto.h).
struct ViewProc {
    std::unique_ptr<os::SharedMemory> mem;
    std::unique_ptr<Engine> engine;
    LoadKey key;
    uint64_t version = 0;  // the record version of its run's input
    bool run_given = false;
    int64_t released = 0;                   // input frames written
    std::vector<bts_trace_record> records;  // the run's trace so far (record i = frame i)
    bool done = false;                      // DONE came (FINISH, GAMEOVER, INPUT or an error)
    std::string error;
    bool unlinked = false;
    uint64_t seen = 0;  // pictures copied
    bool posing = false;
    bts_view_header* h() { return reinterpret_cast<bts_view_header*>(mem->data()); }
};

struct ViewPicture {
    int64_t frame = -1;
    uint32_t kind = 0;  // bts_view_picture_kind
    int width = 0, height = 0;
    double render_ms = 0;
    std::vector<uint8_t> rgba;
};

}  // namespace bts

struct bts_view {
    using Clock = std::chrono::steady_clock;

    explicit bts_view(bts::ViewSpec spec);
    ~bts_view();

    void set_target(const bts::Project& project, int32_t record, int64_t frame, uint32_t flags);
    void poll(bts_session* session, bts_view_status* out);
    const std::vector<bts_trace_record>& records() const;

private:
    std::unique_ptr<bts::ViewProc> launch();
    void start(int64_t frame);  // a new exact run to `frame` (the old one becomes the poser or retires)
    void retire(std::unique_ptr<bts::ViewProc> p);
    void make_poser(std::unique_ptr<bts::ViewProc> p);
    void release_to(int64_t frame);
    void drain(bts::ViewProc& p);
    bool copy_picture(bts::ViewProc& p, bts::ViewPicture& out);
    void request_preview(bts_session* session);
    void check(bts_session* session);
    const bts::ViewPicture* exact_picture(int64_t frame) const;
    void note_end();
    int64_t drawn_target() const;  // the target, or the run's last frame when the target is past it
    std::string failure_text(bts::ViewProc& p) const;

    bts::ViewSpec spec_;
    std::shared_ptr<bts::Signal> signal_;
    uint32_t next_run_ = 1;

    // What the pictures are of.
    const bts::Project* project_ = nullptr;
    int32_t record_ = 0;
    uint64_t version_ = 0;
    bts::LoadKey key_;
    std::vector<bts_frame> frames_;
    int64_t target_ = -1;
    bool follow_ = false;
    int64_t end_ = -1;        // the run's last frame (it stopped at LevelFinish or GameOver), -1 until known
    bool end_tried_ = false;  // the replay to end_ for a target past it was made

    std::unique_ptr<bts::ViewProc> exact_, spare_, poser_;
    std::vector<std::unique_ptr<bts::ViewProc>> graveyard_;
    std::vector<bts_trace_record> pose_records_;  // an older run's records still valid for posing
    bool want_preview_ = false;

    std::map<int64_t, std::shared_ptr<bts::ViewPicture>> cache_;  // exact pictures of the current version
    std::shared_ptr<bts::ViewPicture> preview_, shown_;
    uint32_t shown_flags_ = 0;
    uint64_t serial_ = 0;

    bool failed_ = false;
    bool hung_ = false;  // failed_ by the hang check (any move of the target retries)
    std::string message_, build_, mismatch_field_;
    int64_t checked_ = 0, mismatch_frame_ = -1;
    int64_t covered_ = 0;  // frames of the session's trace of this version
    uint64_t checked_version_ = 0;
    uint64_t checked_session_ = 0;  // the serial of the session checked against (0: none)
    Clock::time_point target_at_{};
    int64_t progress_frame_ = -2;     // the exact engine's frame when it last moved
    Clock::duration stalled_{};       // polling time since then while it owed frames (each poll counts at most 1 s)
    Clock::time_point last_poll_{};
    double last_seek_ms_ = -1;
    uint64_t beat_ = 0;
};
