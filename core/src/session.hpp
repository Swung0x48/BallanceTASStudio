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

    bts_session(bts::Project* project, const bts::EngineSpec& spec, int pool_size, bool spare, int debounce_ms);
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
};
