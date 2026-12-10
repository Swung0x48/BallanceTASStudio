// The scheduler (design 8.3). Runs on the API thread: edits arrive as ProjectListener calls, engine output is merged
// into the traces in poll(), and runs start in priority order as the pool frees up.
#pragma once

#include "engine.hpp"
#include "level.hpp"
#include "project.hpp"
#include "trace.hpp"

#include <chrono>
#include <deque>
#include <map>
#include <optional>

struct bts_session final : bts::ProjectListener {
    using Clock = std::chrono::steady_clock;

    // Savestates (docs/savestates.md 7, 10): off when interval_ms is 0 or the backend keeps none.
    struct Savestates {
        uint32_t interval_ms = 0;   // game time between states
        uint64_t budget_bytes = 0;  // the states of all the session's engines together
        int homes = 2;              // idle home engines kept at most
    };

    bts_session(bts::Project* project, const bts::EngineSpec& spec, int pool_size, bool spare, int debounce_ms,
                Savestates savestates);
    ~bts_session() override;

    void simulate(int32_t record, int32_t priority, uint32_t flags);
    void cancel(int32_t record);
    bts_trace* trace(int32_t record);
    const bts_level* level(int32_t level) const;
    void poll(bts_notice* out, int32_t max, int32_t* count);
    bts_status wait(int32_t timeout_ms);
    bool busy() const;
    // The backend's engine flag (BTS_ENGINE_X87_SOFT or BTS_ENGINE_PHYS2002).
    uint32_t backend_flag() const { return spec_.backend_flag; }
    // Unique in the process: a session opened later at the same address is another session (the view's check).
    const uint64_t serial;

    // bts_session_savestates and bts_session_verify.
    void savestate_info(int32_t record, bts_savestate_info& out);
    // bts_session_savestate_frames: the frames of the states an edit could continue from now, ascending.
    std::vector<int64_t> savestate_frames(int32_t record) const;
    // A check found a run of the record that continued from a savestate wrong: its savestates are off for the session
    // (the Game View then restores nothing for it either).
    bool savestates_faulted(int32_t record) const {
        auto it = tracked_.find(record);
        return it != tracked_.end() && it->second.ss_fault;
    }
    void verify(int32_t record);
    // bts_session_get_info and bts_session_engines. The texts stay valid until the next call of the same function.
    void info(bts_session_info& out);
    void engines(std::vector<bts_engine_state>& out);

    void record_changed(int32_t record, int64_t first, int64_t old_count, int64_t new_count) override;
    void record_removed(int32_t record) override;

private:
    struct Run {
        std::unique_ptr<bts::Engine> engine;
        uint32_t id = 0;
        uint64_t version = 0;     // the record version the engine's input matches
        int64_t check_limit = 0;  // frames below this were valid at the start and are checked, not taken
        bool live = false;
        bool ending = false;      // cancelled by the user or released from the pool; its DONE is still wanted
        bool mismatch_reported = false;
        uint32_t flags = 0;       // the RUN's flags
        // Savestates. restoring: a RESTORE was sent and the run starts when it answers OK. discard: an edit behind the
        // playhead cancelled it; nothing of its output is merged, and its engine stays the record's home.
        bool restoring = false;
        bool discard = false;
        int64_t frame_max = 0;        // restoring: the frame asked for (the trace's valid frames then)
        int64_t restored_from = -1;   // s when the run continues from a savestate, else -1
        int64_t played = 0;           // how far the engine has played (bts_session_engines); the trace's valid count
                                      // stays at the edit point while a replay checks the frames before it
        std::vector<bts_trace::Event> expect;  // a restored run: the cached events of frames [s, check_limit), in order
        size_t expect_next = 0;
        bool events_checked = false;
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
        // Savestates: the engine that holds the record's states between runs (while a run plays, it is the run's).
        std::unique_ptr<bts::Engine> home;
        Clock::time_point home_used{};
        bool ss_fault = false;        // a check found a restored run wrong: no more savestates for the record
        bool no_capability = false;   // its engine keeps no savestates
        uint64_t restored_version = 0;  // the version whose complete trace a restored run made (0: none)
        int32_t check = BTS_SAVESTATE_CHECK_NONE;  // the re-check from frame 0 of the current version
        bool check_forced = false;    // asked for by bts_session_verify
        int32_t restores = 0, refusals = 0;
        int64_t last_restore_frame = -1;
        double last_restore_ms = -1;
        std::string last_refusal;
    };
    // The re-check from frame 0 (docs/savestates.md 10, check 4): one at a time, on an engine without savestates.
    struct Recheck {
        int32_t record = 0;
        uint64_t version = 0;
        std::unique_ptr<bts::Engine> engine;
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
    void take_level(bts::EngineOutput& out);
    void retire(std::unique_ptr<bts::Engine> engine);
    void begin_run(Tracked& t, std::unique_ptr<bts::Engine> engine, int64_t first, int64_t check_limit);
    void restored(Tracked& t, const bts::RestoreResult& rr);
    void merge_discarded(Tracked& t, bts::EngineOutput& out);
    bool keeps_states(const Tracked& t) const;
    void to_home(Tracked& t, std::unique_ptr<bts::Engine> engine);
    void savestate_fault(Tracked& t, int64_t frame, const std::string& text);
    void replay_from(Tracked& t, int64_t frame);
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
    std::unique_ptr<bts::Engine> spare_;
    std::vector<std::unique_ptr<bts::Engine>> graveyard_;
    std::map<int32_t, std::unique_ptr<bts_level>> levels_;
    std::deque<Notice> notices_;
    std::vector<Notice> delivered_;  // keeps the texts of the last poll alive
    int32_t last_edited_ = 0;
    uint32_t next_run_id_ = 1;
    Savestates ss_;
    bool ss_on_ = false;
    uint64_t engine_budget_ = 0;  // CONFIG's budget: the session's, split over the engines that can hold states
    std::optional<Recheck> recheck_;
    std::vector<std::string> info_texts_, engine_builds_;  // info() and engines()' texts
};
