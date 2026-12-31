// The scheduler (design 8.3). Runs on the API thread: edits arrive as ProjectListener calls, engine output is merged
// into the traces in poll(), and runs start in priority order as the pool frees up.
#pragma once

#include "engine.hpp"
#include "level.hpp"
#include "pieces.hpp"
#include "project.hpp"
#include "trace.hpp"

#include <chrono>
#include <deque>
#include <map>
#include <optional>

struct bts_session final : bts::ProjectListener {
    using Clock = std::chrono::steady_clock;

    // Snapshots (docs/snapshots.md): off when interval_ms is 0 or the backend keeps none.
    struct Snapshots {
        uint32_t interval_ms = 0;   // game time between two of them
        uint64_t budget_bytes = 0;  // the most one engine's snapshots take in its memory
        int homes = 2;              // idle engines kept with their record's snapshots, at most
    };

    bts_session(bts::Project* project, const bts::EngineSpec& spec, int pool_size, bool spare, int debounce_ms,
                Snapshots snapshots);
    ~bts_session() override;

    void simulate(int32_t record, int32_t priority, uint32_t flags);
    void cancel(int32_t record);
    bts_trace* trace(int32_t record);
    // The level data the engines exported, by level and custom map (its hash; "" for the level's own file).
    const bts_level* level(int32_t level, const std::string& map_hash = {}) const;
    const bts::Piece* piece(uint64_t id) const { return pieces_.find(id); }
    const bts::Project& project() const { return *project_; }
    void poll(bts_notice* out, int32_t max, int32_t* count);
    bts_status wait(int32_t timeout_ms);
    bool busy() const;
    // The backend's engine flag (BTS_ENGINE_X87_SOFT or BTS_ENGINE_PHYS2002).
    uint32_t backend_flag() const { return spec_.backend_flag; }
    // Unique in the process: a session opened later at the same address is another session (the view's check).
    const uint64_t serial;

    // bts_session_snapshots and bts_session_verify.
    void snapshot_info(int32_t record, bts_snapshot_info& out);
    // bts_session_snapshot_frames: the frames of the snapshots an edit could continue from now, ascending.
    std::vector<int64_t> snapshot_frames(int32_t record);
    // A check found a run of the record that continued from a snapshot wrong: its snapshots are off for the session
    // (the Game View then restores nothing for it either).
    bool snapshots_faulted(int32_t record) const {
        auto it = tracked_.find(record);
        return it != tracked_.end() && it->second.ss_fault;
    }
    void verify(int32_t record);
    // bts_session_get_info and bts_session_engines. The texts stay valid until the next call of the same function.
    void info(bts_session_info& out);
    void engines(std::vector<bts_engine_state>& out);

    // ---- One engine with the Game View (docs/core.md "One engine"). The view calls these in its poll. ----
    // It shows frame `want` of the record, in pictures from a view block of block_size bytes. While these calls keep
    // coming the record's runs play on render engines the view gives. False: the two have an engine each.
    bool share(int32_t record, int64_t want, size_t block_size);
    bool needs_engine(int32_t record) const;
    void run_on(int32_t record, std::shared_ptr<bts::Engine> engine);
    // The record's render engine (null: none, or it is stopping or restoring).
    struct Drawing {
        std::shared_ptr<bts::Engine> engine;
        bool playing = false;  // in a run; its pictures after the first `drawn` are that run's
        bool rests = false;    // the trace is complete and the engine has played all of it
        uint64_t drawn = 0;
    };
    Drawing drawing(int32_t record) const;
    // behind: the engine has to go to a snapshot before `want` for its picture.
    // holds: it stays there although the trace is not complete.
    void show(int32_t record, bool behind, bool holds, bool follows);
    // Playback while the trace waits for the engine: the view keeps the engine, its run given `released` input frames
    // and played `played`, and the trace gets another. Null: no such case.
    std::shared_ptr<bts::Engine> split(int32_t record, int64_t& released, int64_t& played);
    const std::shared_ptr<bts::Signal>& signal() const { return signal_; }

    void record_changed(int32_t record, int64_t first, int64_t old_count, int64_t new_count) override;
    void record_removed(int32_t record) override;

private:
    struct Run {
        std::shared_ptr<bts::Engine> engine;
        uint32_t id = 0;
        uint64_t version = 0;     // the record version the engine's input matches
        int64_t check_limit = 0;  // frames below this were valid at the start and are checked, not taken
        bool live = false;
        bool ending = false;      // cancelled by the user or released from the pool; its DONE is still wanted
        bool mismatch_reported = false;
        uint32_t flags = 0;       // the RUN's flags
        // Snapshots. restoring: a RESTORE was sent and the run starts when it answers OK. discard: an edit behind the
        // playhead cancelled it; nothing of its output is merged, and its engine stays the record's home.
        bool restoring = false;
        bool discard = false;
        int64_t frame_max = 0;        // restoring: the trace's valid frames when it was asked (the run's check limit)
        int64_t restored_from = -1;   // s when the run continues from a snapshot, else -1
        int64_t played = 0;           // how far the engine has played (bts_session_engines); the trace's valid count
                                      // stays at the edit point while a replay checks the frames before it
        std::vector<bts_trace::Event> expect;  // a restored run: the cached events of frames [s, check_limit), in order
        size_t expect_next = 0;
        bool events_checked = false;
        // With the Game View. quiet: every frame is checked, nothing of the trace changes: the trace is complete and
        // the engine plays for its snapshots, or (shows) the run draws the view's frame and waits there.
        bool quiet = false, shows = false;
        bool yields = false;    // the trace's run, stopped for a picture; the rest is played later
        int64_t released = 0;   // shows: the input frames given
        uint64_t drawn = 0;     // pictures its engine had published when it started
    };
    struct Tracked {
        int32_t record = 0;
        int32_t priority = BTS_PRIORITY_BACKGROUND;
        uint32_t flags = 0;
        bool wanted = false;  // follow edits and keep the trace current
        bool need_run = false;
        Clock::time_point due{};
        bool caught_up = false;
        std::unique_ptr<bts_trace> trace;
        std::optional<Run> run;
        // Snapshots: the engine that last played the record, kept between runs with the record's snapshots in its
        // memory (while a run plays, it is the run's). Every edit reaches it, so all of them fit the record.
        std::shared_ptr<bts::Engine> home;
        Clock::time_point home_used{};
        bool ss_fault = false;        // a check found a restored run wrong: no more snapshots for the record
        bool no_capability = false;   // its engine keeps no snapshots
        uint64_t restored_version = 0;  // the version whose complete trace a restored run made (0: none)
        int32_t check = BTS_SNAPSHOT_CHECK_NONE;  // the re-check from frame 0 of the current version
        bool check_forced = false;    // asked for by bts_session_verify
        int32_t restores = 0, refusals = 0;
        int64_t last_restore_frame = -1;
        double last_restore_ms = -1;
        std::string last_refusal;
        // With the Game View: what it last asked for.
        int unseen = kUnseen;    // polls since then
        int64_t want = -1;
        size_t block_size = 0;
        bool behind = false, follows = false;
        bool resumes = false;    // the next run goes on with one that yielded: no notices
        bool apart = false;      // the shared engine failed: two engines
    };
    // The view's word holds for this many polls without a call (it closed, is hidden, or shows another record).
    static constexpr int kUnseen = 30;
    // The re-check from frame 0 (docs/snapshots.md, "Checks"): one at a time, on an engine without snapshots.
    struct Recheck {
        int32_t record = 0;
        uint64_t version = 0;
        std::shared_ptr<bts::Engine> engine;
        int64_t next_frame = 0;
        size_t next_event = 0;
    };
    struct Notice {
        bts_notice n{};
        std::string text;
    };

    Tracked& track(int32_t record);
    void pump();
    void merge(Tracked& t);
    void finish_run(Tracked& t, const bts_msg_done& d, const std::string& error);
    void schedule();
    void start(Tracked& t);
    void take_level(bts::EngineOutput& out, const bts::LoadKey& key);
    void retire(std::shared_ptr<bts::Engine> engine);
    void begin_run(Tracked& t, std::shared_ptr<bts::Engine> engine, int64_t first, int64_t check_limit, bool shows);
    void restored(Tracked& t, const bts::RestoreResult& rr);
    void merge_discarded(Tracked& t, bts::EngineOutput& out);
    bool keeps_states(const Tracked& t) const;
    static const bts::Engine* holder(const Tracked& t);  // the engine with the record's snapshots, or null
    std::shared_ptr<bts::Engine> launch(const Tracked& t);
    void to_home(Tracked& t, std::shared_ptr<bts::Engine> engine);
    void snapshot_fault(Tracked& t, int64_t frame, const std::string& text);
    void replay_from(Tracked& t, int64_t frame);
    bool complete(const Tracked& t) const;                      // the trace is the current version's whole one
    bool viewed(const Tracked& t) const;                        // the view shares its engine
    static bool draws(const Tracked& t, const bts::Engine* e);  // a render engine with the view's picture size
    bool due(const Tracked& t) const;                           // the trace, or the view's engine, needs a run
    static bool picture_possible(const Tracked& t, int64_t snapshot);
    bool picture_due(const Tracked& t) const;                   // the idle engine goes to the view's frame
    void set_running(Tracked& t);
    void stop(Tracked& t);
    void keep(Tracked& t, std::shared_ptr<bts::Engine> engine, bool usable);  // as the record's home, or retire it
    void start_recheck(Tracked& t);
    void drain_recheck();
    void drop_recheck(bool again);
    void notify(int32_t kind, int32_t record, int64_t first = 0, int64_t count = 0, int32_t code = 0,
                std::string text = {});

    bts::Project* project_;
    bts::EngineSpec spec_;
    int pool_size_;
    bool keep_spare_;
    std::chrono::milliseconds debounce_;
    std::shared_ptr<bts::Signal> signal_;
    std::map<int32_t, Tracked> tracked_;
    std::shared_ptr<bts::Engine> spare_;
    std::vector<std::shared_ptr<bts::Engine>> graveyard_;
    std::map<std::pair<int32_t, std::string>, std::unique_ptr<bts_level>> levels_;
    bts::PieceTable pieces_;
    std::deque<Notice> notices_;
    std::vector<Notice> delivered_;  // keeps the texts of the last poll alive
    int32_t last_edited_ = 0;
    uint32_t next_run_id_ = 1;
    Snapshots ss_;
    bool ss_on_ = false;
    std::optional<Recheck> recheck_;
    std::vector<std::string> info_texts_, engine_builds_;  // info() and engines()' texts
};
