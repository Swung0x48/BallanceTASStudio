// The game view (design 10, docs/core.md "Game view"): pictures of one record drawn by the render engine. One engine
// plays the record from its load and draws the frame the view asks for; an older engine that has gone past the target
// turns into a poser that renders previews from trace records while the new one replays. With snapshots on, a seek
// back (or far forward inside the frames already played) puts the same engine back to its newest state at or before
// the target instead, and a new engine (a view opened, a record shown again, the first seek back) continues from the
// newest state the store holds at or before the target whose records before it are known: an older engine's, or the
// traces kept beside the states, which a record's pack keeps between runs of the program (docs/snapshots.md 11).
// Whatever goes wrong there ends in a replay from the load. Runs on the API thread.
#pragma once

#include "engine.hpp"
#include "snapstore.hpp"
#include "project.hpp"

#include <bts_view_probe.h>

#include <array>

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
    bool past_finish = false;  // the runs play the input past LevelFinish (bts_view_options.past_finish)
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
    uint64_t id = 0;          // this process's number in the view (a pick names the engine it went to)
    bts_view_header* h() { return reinterpret_cast<bts_view_header*>(mem->data()); }
    bts_view_probe_block* probe() { return reinterpret_cast<bts_view_probe_block*>(mem->data() + BTS_VIEW_PROBE_OFFSET); }
    bts_view_script_block* script() { return reinterpret_cast<bts_view_script_block*>(mem->data() + BTS_VIEW_SCRIPT_OFFSET); }
};

struct ViewPicture {
    int64_t frame = -1;
    uint32_t kind = 0;  // bts_view_picture_kind
    int width = 0, height = 0;
    double render_ms = 0;
    uint64_t ghosts = 0;  // the ghosts' serial it was drawn with (bts_view_ghosts.h; 0: none)
    std::vector<uint8_t> rgba;
    // the watched bodies at its frame (bts_view_probe.h), from an engine that reports them
    std::array<bts_view_body, BTS_VIEW_WATCHES> bodies{};
    // the watched scripts' activity at its frame (bts_view_script.h; none: no script watched, or an engine that does
    // not report them)
    struct Scripts {
        int64_t frame = -1;
        uint32_t behavior_total = 0, link_total = 0, values_cut = 0;
        std::vector<bts_view_script_behavior> behaviors;  // as many as the engine stored (no fixed arrays: a picture
        std::vector<bts_view_script_link> links;          // in the cache holds only what came with it)
        std::vector<unsigned char> values;
    };
    std::shared_ptr<const Scripts> scripts;
};

}  // namespace bts

struct bts_view {
    using Clock = std::chrono::steady_clock;

    explicit bts_view(bts::ViewSpec spec);
    ~bts_view();

    void set_target(const bts::Project& project, int32_t record, int64_t frame, uint32_t flags);
    // The ghost balls drawn into the pictures from now on (at most BTS_VIEW_GHOSTS; none: an empty list). A picture
    // is the exact one of a frame only when it was drawn with the ghosts set now.
    void set_ghosts(const std::vector<bts_view_ghost>& ghosts);
    // The Game View's own camera (bts_view_set_camera, checked there).
    void set_camera(const bts_view_camera& camera);
    // Bodies (bts_view_probe.h): the objects watched (at most BTS_VIEW_WATCHES; 0 entries ignored), a pick of the
    // picture of frame at its pixel (x, y), its answer, a watched body's report in the picture of the last poll, and
    // its collision shape (points in its core's space, kept until the next call).
    void set_watch(const std::vector<uint32_t>& objects);
    void pick(int64_t frame, float x, float y);
    void pick_result(bts_view_pick_info& out);
    bool body(uint32_t object, bts_view_body& out) const;
    bool shape(uint32_t object, const std::vector<float>*& points, const std::vector<uint16_t>*& triangles);
    // Scripts (bts_view_script.h): a request to the exact engine and its answer, the scripts watched, and their
    // activity with the picture of the last poll.
    void set_script_watch(const std::vector<uint32_t>& scripts);
    void script_request(int32_t kind, uint32_t arg);
    void script_result(bts_view_script_answer& out);
    bool script_state(bts_view_script_activity& out) const;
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
    // The new exact engine gets the records known without playing them, then restores the newest stored state at or
    // before frame that they reach, instead of playing from the load. False: it plays from the load (no such state,
    // or replay_once_), with those records known.
    bool start_from_state(int64_t frame);
    // The records of this version from frame 0 known without playing them: the traces the store keeps beside its
    // states, chained from frame 0, or an older engine's (pose_records_) when they reach further. fit: fitting().
    void known_records(const std::vector<bts::SnapStore::Entry>& fit, std::vector<bts_trace_record>& out);
    // A restore to state s: the engine's records before s that it has not played are taken from known_.
    void take_known(bts::ViewProc& p, int64_t s);
    // The current record's states become its pack (none when its restores faulted), so a later view, also in a later
    // run of the program, continues from them.
    void pack_current();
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
    uint32_t run_flags() const;  // a run's flags: it waits for input, stops at GameOver and (unless past_finish) at LevelFinish
    void drain(bts::ViewProc& p);
    bool copy_picture(bts::ViewProc& p, bts::ViewPicture& out);
    void write_ghosts(bts::ViewProc& p);  // the ghosts and the camera set now into its block
    void write_watch(bts::ViewProc& p);   // the watches into its probe block
    void write_script_watch(bts::ViewProc& p);  // the script watches into its script block
    std::array<uint32_t, BTS_VIEW_SCRIPT_WATCHES> script_watch_{};
    // The script request asked: the engine it went to, its number, when, and its answer.
    uint64_t script_engine_ = 0, script_seq_ = 0;
    Clock::time_point script_at_{};
    bts_view_script_answer script_{};
    std::string script_text_, script_message_;
    // The pick asked (pick()): the engine it went to (its id; 0: none), its request number, and its answer.
    uint64_t pick_engine_ = 0, pick_seq_ = 0, next_proc_ = 0;
    Clock::time_point pick_at_{};
    bts_view_pick_info pick_{};
    std::string pick_name_, pick_message_;
    std::map<uint32_t, std::pair<std::vector<float>, std::vector<uint16_t>>> shapes_;  // shape(): by object
    void extras_changed();
    // The engine draws a frame again when the ghosts change while it waits at it (it read the ghost block).
    bool redraws(bts::ViewProc& p) const;
    // The exact engine stands at frame (waiting for input there, or between runs after its run ended) and draws it
    // again for the ghosts set now: the target written, true while that picture may still come (2 s).
    bool redraw_here(int64_t frame);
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
    uint64_t slot_ = 0;          // the current record's pack place (record_slot)
    bool replay_once_ = false;   // a restore failed: the next start plays from the load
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
    std::vector<bts_trace_record> known_;  // records of this version known without playing them (known_records)
    bool want_preview_ = false;

    std::map<int64_t, std::shared_ptr<bts::ViewPicture>> cache_;  // exact pictures of the current version
    std::vector<bts_view_ghost> ghosts_;  // set_ghosts
    bts_view_camera camera_{};            // set_camera
    std::array<uint32_t, BTS_VIEW_WATCHES> watch_{};  // set_watch
    uint64_t ghost_serial_ = 0;           // their serial, with the watches (0: none)
    uint64_t end_serial_ = 0;             // the ghosts the replay to end_ was made for
    uint64_t replay_serial_ = ~0ull;      // the ghosts an ended run was last replayed for
    int64_t redraw_frame_ = -1;           // redraw_here: the frame and ghosts asked for, and since when
    uint64_t redraw_serial_ = 0;
    Clock::time_point redraw_at_{};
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
    // Why the next start() or begin_restore() happens (set by its caller), and the last such event said in the
    // status (bts_view_status.event), raised by event_serial_.
    std::string why_, event_;
    uint64_t event_serial_ = 0;
    void note_event(const char* what, int64_t frame);
    Clock::duration waited_{};  // polling time the exact engine's restore has waited (each poll counts at most 1 s)
    uint64_t beat_ = 0;
    // Records (of a project) whose restored render run differed from the session's trace: never restored again.
    std::set<std::pair<const bts::Project*, int32_t>> faulted_;
    bool session_faulted_ = false;  // the session turned the current record's snapshots off (bts_session::snapshots_faulted)
};
