// The engine client (design 8.2): one engine process, its control channel and its shared-memory block, driven by a
// worker thread. The API thread starts runs, writes edits ahead of the playhead, cancels, and takes the output the
// worker collected; it never touches the pipe.
#pragma once

#include "common.hpp"
#include "os.hpp"
#include "quirks.hpp"

#include "bts_snapshot.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

namespace bts {

// The 2002 physics_RT.dll a PHYS2002 engine must report in HELLO (docs/engine.md 8.2; the engine refuses to load any
// other file, and the core checks the claim).
inline constexpr const char* kPhys2002Sha256 = "e72e4afcfa5c33a7d3d27776137f8c997b3c52d89d8a8a4745f1ca21e45893ec";

// Wakes a session waiting in bts_session_wait when any of its engines has output.
struct Signal {
    std::mutex m;
    std::condition_variable cv;
    bool raised = false;
    void notify() {
        {
            std::lock_guard lock(m);
            raised = true;
        }
        cv.notify_all();
    }
};

struct EngineSpec {
    fs::path exe;
    std::vector<std::string> extra_args;
    fs::path scratch_dir;
    fs::path game_root;
    uint32_t backend_flag = BTS_ENGINE_X87_SOFT;
    int load_timeout_ms = 120000;
    int stall_timeout_ms = 20000;
    // host: the engine host's command line. retail: Player.exe of a game copy with no arguments, the pipe and the block
    // named in its environment (bts_retail.h), started by the SpawnOptions form of os::spawn (docs/retail-design.md 6).
    enum class Launch { host, retail } launch = Launch::host;
    fs::path cwd;                                          // retail: <copy>/Bin
    std::vector<std::pair<std::string, std::string>> env;  // retail: added to the environment
    bool hidden = true;                                    // retail
    fs::path focus_start, focus_hook;                      // retail, hidden: os::SpawnOptions' focus guard
};

// What an engine is loaded with; a spare engine serves a run only with the same key.
struct LoadKey {
    int32_t level = 0;
    std::string ball_order;
    Quirks quirks;
    fs::path map;          // a custom map loaded into the level's slot (the engine's --map); empty: the level's own
    std::string map_hash;  // its sha256, so a changed file is another key
    bool operator==(const LoadKey&) const = default;
};

// The answer to Engine::restore (proto/bts_snapshot.h, SNAP_RESTORED).
struct RestoreResult {
    enum class Outcome {
        ok,       // the engine is at the snapshot of `frame`; the next run plays from there
        refused,  // nothing changed
        lost,     // the restore failed after it began, or its check differed: the engine is unusable
        failed    // no answer: the engine did not answer within the stall limit (it was killed), ended, or the answer
                  // was malformed. The engine is failed.
    };
    Outcome outcome = Outcome::failed;
    int64_t frame = -1;         // s on ok, else -1
    uint32_t restore_us = 0;    // the engine's time for the restore and its check
    std::string reason;         // refused, lost, failed: why
};

// Everything the worker collected since the last take().
struct EngineOutput {
    std::vector<bts_trace_record> records;  // records[i] is frame first_frame + i
    int64_t first_frame = 0;
    std::vector<uint8_t> events;  // whole bts_event records
    std::vector<std::pair<int32_t, std::string>> logs;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> extra;  // retail-only messages (bts_retail.h), in order
    std::vector<uint8_t> level_blob;
    bool has_level = false;
    std::vector<std::vector<uint8_t>> pieces;  // BTS_MSG_PIECE payloads, in order
    bool caught_up = false;  // a live run has played all its input (set on each transition)
    bool done = false;
    bts_msg_done done_msg{};
    std::string error;
    // The answer to the last Engine::restore, once it came. On ok, records and events taken from the engine before the
    // restore and not yet taken are dropped, so the next records of this engine start at frame s.
    std::optional<RestoreResult> restored;
};

class Engine {
public:
    Engine(const EngineSpec& spec, LoadKey key, int64_t capacity, bool export_level, std::shared_ptr<Signal> signal);
    ~Engine();  // retires and joins

    const LoadKey& key() const { return key_; }
    int64_t capacity() const { return capacity_; }
    // Not failed, no run given yet.
    bool idle() const { return !failed_ && !run_given_; }
    bool worker_done() const { return worker_done_; }

    // Writes the input and asks for RUN (sent once the engine has loaded, after a pending CONFIG). Input longer than
    // capacity() fails the engine: the run ends at once with an error.
    void start_run(uint32_t run_id, uint32_t run_flags, const std::vector<bts_frame>& frames);
    // An edit of the running record: frames [k, new_count) changed. Written into the shared block when it lies ahead
    // of the playhead (checked again after the write); otherwise the run has to restart.
    enum class Ahead { Written, Restart };
    Ahead write_ahead(int64_t k, const bts_frame* frames, int64_t old_count, int64_t new_count);
    void cancel();
    // Stop without waiting for results. A loaded engine is sent BYE and killed by PID if it does not exit within 3 s;
    // one still starting or loading is killed at once.
    void retire();
    EngineOutput take();
    std::string build() {  // HELLO's build string ("" before HELLO)
        std::lock_guard lock(mutex_);
        return build_;
    }
    // HELLO's protocol version (0 before HELLO) and physics_sha256 ("" if none).
    std::pair<uint32_t, std::string> hello_info() {
        std::lock_guard lock(mutex_);
        return {proto_version_, physics_sha256_};
    }
    // LOADED has come (and the level blob it announced): the engine waits for a run.
    bool loaded() const { return loaded_seen_; }
    // Its scratch directory (kept when the engine failed; engine.log is there).
    const fs::path& scratch() const { return scratch_; }
    // The process id once started (0 before), from any thread.
    uint64_t pid() const { return pid_; }
    // How long a run or a restore may stand still before the process is killed (EngineSpec's until this is called).
    void set_stall_timeout(int ms) { stall_ms_ = ms; }
    static constexpr int kNoStall = 24 * 3600 * 1000;
    // A render engine's view block (bts_proto.h), set by the view that launched it: it lives as long as the engine.
    std::shared_ptr<os::SharedMemory> pictures;
    // It has played its record to the end: its snapshots serve every frame.
    bool whole = false;
    // What the process is doing now (bts_engine_activity), for an inspector.
    int32_t activity() const;

    // ---- Snapshots (proto/bts_snapshot.h). Every call is on the API thread; the worker sends the messages. ----
    // They live in the engine's process and end with it. An engine that plays on never holds one that an edit made
    // wrong: whoever changes the input calls input_changed, and does not write ahead of the playhead while
    // holds_after says that the engine has snapshots past the change (of an earlier pass over those frames).

    // HELLO set BTS_ENGINE_SNAPSHOTS_HELD (false before HELLO, and for the 2002-physics engine and the retail game).
    bool snapshots() const;
    // Asks for a snapshot every interval of game time (0: none), of at most budget_bytes together. Sent once the
    // engine has loaded and is between runs; without the capability nothing is sent.
    void configure(uint32_t interval_ms, uint64_t budget_bytes);
    // The frames of the snapshots a restore can choose from, ascending.
    std::vector<int64_t> snapshot_frames() const;
    // The newest of them at or before `frame`; -1: none.
    int64_t snapshot_before(int64_t frame) const;
    bool holds_after(int64_t frame) const;
    // Input frame k is the first that differs from what the engine was given: the snapshots after k go (at once
    // here, in the engine before its next restore or run). The one of k was taken before k was played and stays.
    void input_changed(int64_t k);
    // What they take, as the engine last said.
    bts_snap_usage usage() const;
    // The engine has loaded, has played at least one run, the DONE of its last run has come and been taken by take(),
    // no restore is outstanding (its answer taken too), and it has not failed or lost a restore: a restore or a new run
    // may follow. Only an engine with the capability that was configured with an interval above 0 waits for more after
    // a DONE; every other engine ends after its run, and this stays false for it.
    bool between_runs() const;
    // Asks the engine to go to its newest snapshot at or before `frame`, with the input `frames` (written into the
    // shared block first). False when it cannot be asked (not between_runs(), no such snapshot, the input does not
    // fit): nothing is sent. True: the answer comes as EngineOutput::restored, within the stall limit (no answer:
    // outcome failed, and the process is killed). The take() that carries it holds no records, events, DONE or level
    // of an earlier run; it may hold log lines. After ok the next start_run plays from that snapshot: start_run still
    // writes the whole input [0, n), and the run's records start there. After any other outcome the caller retires
    // the engine.
    bool restore(int64_t frame, const std::vector<bts_frame>& frames);
    static constexpr int64_t kNoFrame = std::numeric_limits<int64_t>::max();

private:
    void work();
    void run_engine();
    bool pump(int wait_ms);                 // reads messages; false when the channel closed
    void handle(uint32_t type, std::vector<uint8_t>& payload);
    bool send(uint32_t type, const void* payload, uint32_t size);
    void copy_shared();                     // new trace records and events -> output
    void push(const std::function<void(EngineOutput&)>& f);
    void end_with_error(EngineOutput& o, int64_t frames_played);  // a DONE with BTS_END_ERROR; mutex_ held
    [[noreturn]] void exited(const std::string& when);  // the process ended: fails with its exit code
    void play_run();                        // one RUN, until its DONE (or stop)
    void do_restore(int64_t frame);         // one SNAP_RESTORE, until its answer
    void take_usage(const bts_snap_usage& usage, const std::vector<uint8_t>& payload, size_t head);  // mutex_ held
    bts_shm_header* header() { return reinterpret_cast<bts_shm_header*>(shm_->data()); }
    bool retail() const { return spec_.launch == EngineSpec::Launch::retail; }
    std::string who() const { return retail() ? "the game" : "engine"; }  // the subject of the failure texts

    EngineSpec spec_;
    LoadKey key_;
    int64_t capacity_;
    bool export_level_;
    std::shared_ptr<Signal> signal_;
    std::string unique_;
    fs::path scratch_;

    std::unique_ptr<os::SharedMemory> shm_;
    std::unique_ptr<os::Channel> channel_;
    std::unique_ptr<os::Process> process_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    EngineOutput out_;
    std::string error_;  // why the worker failed (set with failed_, under mutex_)
    bool run_requested_ = false;
    bool run_open_ = false;  // a run was given and its DONE not yet pushed (under mutex_)
    uint32_t run_id_ = 0, run_flags_ = 0;
    std::atomic<int> stall_ms_;
    std::atomic<bool> stop_{false}, cancel_{false}, failed_{false}, worker_done_{false}, input_grew_{false};
    std::string build_, physics_sha256_;
    uint32_t proto_version_ = 0;
    std::atomic<bool> loaded_seen_{false};
    std::atomic<uint64_t> pid_{0};
    bool run_given_ = false;  // API thread only

    // Snapshots, under mutex_ (proto/bts_snapshot.h). The worker serves several runs only while the engine has the
    // capability and was configured with an interval (keep_runs_); every other engine ends after its DONE.
    bool ss_capable_ = false;                  // HELLO set BTS_ENGINE_SNAPSHOTS_HELD
    bool keep_runs_ = false;                   // the last configure() asked for snapshots
    std::optional<bts_msg_snap_config> config_;    // configure() called, not yet sent
    int64_t drop_ = kNoFrame;                  // input_changed() called, SNAP_DROP not yet sent: its frame
    bool drop_after_run_ = false;              // ...called while a run was open: sent after that run
    std::optional<int64_t> restore_;           // restore() called, not yet sent: its frame
    int64_t restore_want_ = -1;                // the snapshot the restore sent must go to
    bool restore_waiting_ = false;             // restore() called, its answer not yet pushed
    bool restore_untaken_ = false;             // restore() called, its answer not yet taken
    std::set<int64_t> held_;                   // the snapshots a restore can choose from
    bts_snap_usage usage_{};
    bool between_ = false;                     // the worker waits for a run after a DONE (keep_runs_)
    bool done_taken_ = false;                  // the last run's DONE went out through take()
    bool lost_ = false;                        // a restore answered LOST: the engine is unusable

    // Worker state.
    std::vector<uint8_t> rx_;
    bool hello_ = false, loaded_ = false, done_ = false, level_pending_ = false;
    uint64_t seen_records_ = 0, seen_event_bytes_ = 0;
    bool caught_up_ = false;
    std::thread thread_;
};

// An engine's row for bts_session_engines / bts_view_engines: everything but the record, the frames and the build
// text, which the caller knows or keeps.
bts_engine_state engine_state(const Engine& e, int32_t role);

}  // namespace bts
