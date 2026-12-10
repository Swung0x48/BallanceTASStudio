// The game view (design 10, docs/core.md "Game view"): pictures of one record drawn by the render engine. One engine
// plays the record from its load and draws the frame the view asks for; an older engine that has gone past the target
// turns into a poser that renders previews from trace records while the new one replays. With snapshots on, a seek
// back (or far forward inside the frames already played) puts the same engine back to its newest state at or before
// the target instead (docs/snapshots.md 11); whatever goes wrong there ends in a replay from the load. Runs on the
// API thread.
#pragma once

#include "engine.hpp"
#include "snapstore.hpp"
#include "project.hpp"

#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

struct bts_session;

namespace bts {

struct ViewSpec {
    EngineSpec engine;  // the render engine; its extra args get --render WxH and --view-shm
    int width = 960, height = 720;
    bool spare = true;    // keep a booted engine for the next restart
    bool preview = true;  // posed previews while the exact picture is on its way
    int cache = 16;       // exact pictures kept by frame
    int hang_ms = 60000;  // the exact engine owes frames and has not moved for this long of polling: it failed
    uint32_t snapshot_interval_ms = 0;   // game time between the render engine's states; 0: snapshots off
    uint64_t snapshot_budget_bytes = 0;  // the store folder's size
    fs::path snapshot_dir;               // the store folder (the sessions' own)
};

// One render engine process and its view block (bts_proto.h).
struct ViewProc {
    std::unique_ptr<os::SharedMemory> mem;
    std::unique_ptr<Engine> engine;
    LoadKey key;
    uint64_t version = 0;  // the record version of its run's input
    bool run_given = false;
    int64_t released = 0;                   // input frames written
    // The trace of this record version the engine played (record i = frame i). A restore keeps the records past its
    // state (they are of the same version) and the run from it writes over them; an edit cuts them at its frame.
    std::vector<bts_trace_record> records;
    // Records below it are the current run's, or from before the state it started from; the ones past it are an
    // earlier run's, kept until the current run writes them again (and checked again only then).
    int64_t written = 0;
    bool done = false;                      // DONE came (FINISH, GAMEOVER, INPUT or an error)
    std::string error;
    bool unlinked = false;
    uint64_t seen = 0;  // pictures copied
    bool posing = false;
    // A restore in progress (docs/snapshots.md 11): the run is being cancelled, the RESTORE is to be sent, or its
    // answer is awaited. Records and pictures that come meanwhile are not taken.
    enum class Phase { run, cancel, ask, answer } phase = Phase::run;
    int64_t ask_max = -1;       // the frame the restore to send (ask) or sent (answer) may not pass
    uint64_t asked_version = 0; // the record version the restore sent was chosen for
    std::optional<RestoreResult> answer;
    uint32_t end_reason = 0;    // the DONE's end reason, once done
    bool dead = false;          // it failed while it waited after its run's DONE: no restore, the next seek replays
    int64_t cut = Engine::kNoFrame;  // an edit's frame: records at or past it from the run before a restore are not taken
    // The lowest state a run of this engine continued from (kNoFrame: every run of it played from the load). Records
    // and pictures from it on may come from a restored run.
    int64_t first_state = Engine::kNoFrame;
    int64_t own_frame = -1;   // the engine's frame when the RESTORE went out (a restore past it goes forward)
    bool forward = false;     // the restore sent goes forward of own_frame
    bool asked_again = false; // a refused restore forward was asked again at own_frame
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
    void engines(std::vector<bts_engine_state>& out);  // bts_view_engines

private:
    std::unique_ptr<bts::ViewProc> launch();
    bool snapshots() const { return spec_.snapshot_interval_ms > 0 && spec_.snapshot_budget_bytes > 0 && store_; }
    // The store's snapshots that fit the record's input now. They are the render engine's own: a snapshot is for
    // the engine build that took it, so the sessions' engines' files never fit here.
    std::vector<bts::SnapStore::Entry> fitting() const;
    void adopt(bts::ViewProc& p, const bts::EngineOutput& out);
    // Restores may serve the current record: snapshots on, and no fault found for it (by the view or the session).
    bool restores() const;
    // A restored render run differs from the session's trace: the record's restores end for the life of the view and
    // the target is replayed from the load.
    void restore_fault();
    void start(int64_t frame);  // a new exact run to `frame` (the old one becomes the poser or retires)
    // To `frame` behind the exact engine's frame (or past a run that ended): a restore when one can serve, else start.
    void seek(int64_t frame);
    bool can_pose(bts::ViewProc& p) const;
    int64_t restore_point(bts::ViewProc& p, int64_t frame) const;  // the state a restore to frame would use, or -1
    void begin_restore();       // cancel the exact run, then RESTORE for the target
    void advance_restore();     // the exact engine's restore, one step further when it can go
    void run_from_state(int64_t s);
    void fall_back();           // the restore failed: retire the exact engine and replay from the load
    bool edit_in_place(int64_t keep);  // an edit of the record at frame keep, with the exact engine kept
    void retire(std::unique_ptr<bts::ViewProc> p);
    void make_poser(std::unique_ptr<bts::ViewProc> p);
    void release_to(int64_t frame);
    void drain(bts::ViewProc& p);
    bool copy_picture(bts::ViewProc& p, bts::ViewPicture& out);
    void request_preview(bts_session* session);
    // True when it found a difference in frames a restored run wrote (a fault of the restore, not of the record).
    bool check(bts_session* session);
    const bts::ViewPicture* exact_picture(int64_t frame) const;
    void note_end();
    int64_t drawn_target() const;  // the target, or the run's last frame when the target is past it
    std::string failure_text(bts::ViewProc& p) const;

    bts::ViewSpec spec_;
    std::shared_ptr<bts::Signal> signal_;
    bts::SnapStore* store_ = nullptr;
    uint64_t world_base_ = 0;
    uint64_t world_of(const bts::LoadKey& key) const;  // what a state of an engine with this load is taken in
    std::set<uint64_t> worlds_;  // the worlds whose folders the view's engines write into (held in the store)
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
    std::vector<std::string> engine_builds_;  // engines()' texts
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
    Clock::duration waited_{};  // polling time the exact engine's restore has waited (each poll counts at most 1 s)
    uint64_t beat_ = 0;
    // Records (of a project) whose restored render run differed from the session's trace: never restored again.
    std::set<std::pair<const bts::Project*, int32_t>> faulted_;
    bool session_faulted_ = false;  // the session turned the current record's snapshots off (bts_session::snapshots_faulted)
};
