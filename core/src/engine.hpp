// The engine client (design 8.2): one engine process, its control channel and its shared-memory block, driven by a
// worker thread. The API thread starts runs, writes edits ahead of the playhead, cancels, and takes the output the
// worker collected; it never touches the pipe.
#pragma once

#include "common.hpp"
#include "os.hpp"
#include "quirks.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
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
    bool operator==(const LoadKey&) const = default;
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
    bool caught_up = false;  // a live run has played all its input (set on each transition)
    bool done = false;
    bts_msg_done done_msg{};
    std::string error;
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

    // Writes the input and asks for RUN (sent once the engine has loaded).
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

private:
    void work();
    void run_engine();
    bool pump(int wait_ms);                 // reads messages; false when the channel closed
    void handle(uint32_t type, std::vector<uint8_t>& payload);
    bool send(uint32_t type, const void* payload, uint32_t size);
    void copy_shared();                     // new trace records and events -> output
    void push(const std::function<void(EngineOutput&)>& f);
    void end_with_error(EngineOutput& o, int64_t frames_played);  // a DONE with BTS_END_ERROR; mutex_ held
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

    std::mutex mutex_;
    std::condition_variable cv_;
    EngineOutput out_;
    std::string error_;  // why the worker failed (set with failed_, under mutex_)
    bool run_requested_ = false;
    uint32_t run_id_ = 0, run_flags_ = 0;
    std::atomic<bool> stop_{false}, cancel_{false}, failed_{false}, worker_done_{false}, input_grew_{false};
    std::string build_, physics_sha256_;
    uint32_t proto_version_ = 0;
    std::atomic<bool> loaded_seen_{false};
    std::atomic<uint64_t> pid_{0};
    bool run_given_ = false;  // API thread only

    // Worker state.
    std::vector<uint8_t> rx_;
    bool hello_ = false, loaded_ = false, done_ = false, level_pending_ = false;
    uint64_t seen_records_ = 0, seen_event_bytes_ = 0;
    bool caught_up_ = false;
    std::thread thread_;
};

}  // namespace bts
