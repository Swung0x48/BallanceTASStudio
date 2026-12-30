#include "engine.hpp"
#include "bts_view_update.h"

#include "bts_retail.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace bts {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint64_t kEventCapacity = 8u << 20;
uint64_t align64(uint64_t v) { return (v + 63) & ~uint64_t{63}; }

template <class T>
std::atomic_ref<T> at(T& v) {
    return std::atomic_ref<T>(v);
}

int64_t ms_since(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

}  // namespace

Engine::Engine(const EngineSpec& spec, LoadKey key, int64_t capacity, bool export_level, std::shared_ptr<Signal> signal)
    : spec_(spec), key_(std::move(key)), export_level_(export_level), signal_(std::move(signal)) {
    // Whole input pages, so the page generations cover every frame.
    capacity_ = (std::max<int64_t>(capacity, 1) + BTS_INPUT_PAGE_FRAMES - 1) / BTS_INPUT_PAGE_FRAMES * BTS_INPUT_PAGE_FRAMES;
    unique_ = os::unique_name();
    scratch_ = spec_.scratch_dir / unique_;

    uint64_t cap = static_cast<uint64_t>(capacity_);
    bts_shm_header h{};
    h.magic = BTS_SHM_MAGIC;
    h.proto_version = BTS_PROTO_VERSION;
    h.input_offset = align64(sizeof(bts_shm_header));
    h.input_capacity = cap;
    h.pagegen_offset = align64(h.input_offset + cap * sizeof(bts_input_frame));
    h.trace_offset = align64(h.pagegen_offset + cap / BTS_INPUT_PAGE_FRAMES * 4);
    h.trace_capacity = cap;
    h.trace_record_size = sizeof(bts_trace_record);
    h.event_offset = align64(h.trace_offset + cap * sizeof(bts_trace_record));
    h.event_capacity = kEventCapacity;
    h.total_size = h.event_offset + kEventCapacity;
    shm_ = os::create_shared_memory(unique_, static_cast<size_t>(h.total_size));
    std::memcpy(shm_->data(), &h, sizeof h);

    std::error_code ec;
    fs::create_directories(scratch_, ec);
    channel_ = os::create_channel(unique_, scratch_);
    thread_ = std::thread([this] { work(); });
}

Engine::~Engine() {
    retire();
    if (thread_.joinable()) thread_.join();
}

void Engine::start_run(uint32_t run_id, uint32_t run_flags, const std::vector<bts_frame>& frames) {
    bts_shm_header* h = header();
    // The input area holds capacity() frames; the caller sizes the engine for the record, so this is a backstop.
    const bool fits = static_cast<int64_t>(frames.size()) <= capacity_;
    if (fits) {
        std::memcpy(shm_->data() + h->input_offset, frames.data(), frames.size() * sizeof(bts_frame));
        at(h->input_count).store(frames.size());
    }
    bool failed;
    {
        std::lock_guard lock(mutex_);
        run_id_ = run_id;
        run_flags_ = run_flags;
        run_requested_ = true;
        run_open_ = true;
        done_taken_ = false;
        between_ = false;
        cancel_ = false;
        if (!fits && !failed_) {
            failed_ = true;
            error_ = "the record has " + std::to_string(frames.size()) + " frames, more than the engine's input holds (" +
                     std::to_string(capacity_) + ")";
            stop_ = true;
        }
        // The worker failed before it saw this run, so it made no DONE for it.
        failed = failed_;
        if (failed) end_with_error(out_, 0);
    }
    run_given_ = true;
    cv_.notify_all();
    if (failed) signal_->notify();
}

Engine::Ahead Engine::write_ahead(int64_t k, const bts_frame* frames, int64_t old_count, int64_t new_count) {
    bts_shm_header* h = header();
    // The input may only grow (the proto never lowers input_count) and must fit the block.
    if (new_count < old_count || new_count > capacity_) return Ahead::Restart;
    // The host publishes frames_consumed after its read (engine/host/studio_host.cpp), so the frame at
    // frames_consumed may be in flight. Frames at or past the old input_count were never readable.
    int64_t old_input = static_cast<int64_t>(at(h->input_count).load());
    auto ahead = [&] { return k >= old_input || k > static_cast<int64_t>(at(h->frames_consumed).load()); };
    if (!ahead()) return Ahead::Restart;
    auto* gens = reinterpret_cast<uint32_t*>(shm_->data() + h->pagegen_offset);
    auto* input = reinterpret_cast<bts_frame*>(shm_->data() + h->input_offset);
    int64_t p0 = k / BTS_INPUT_PAGE_FRAMES, p1 = (std::max(new_count, k + 1) - 1) / BTS_INPUT_PAGE_FRAMES;
    // Seqlock: every touched page odd, write, even again (seq_cst). The recheck catches a frame the engine finished
    // reading from the old input while the pages were being rewritten.
    for (int64_t p = p0; p <= p1; ++p) at(gens[p]).fetch_add(1);
    if (new_count > k) std::memcpy(input + k, frames + k, size_t(new_count - k) * sizeof(bts_frame));
    if (new_count > old_count) at(h->input_count).store(static_cast<uint64_t>(new_count));
    for (int64_t p = p0; p <= p1; ++p) at(gens[p]).fetch_add(1);
    if (!ahead()) return Ahead::Restart;
    input_grew_ = true;
    return Ahead::Written;
}

// ---- Snapshots (proto/bts_snapshot.h) ----

bool Engine::snapshots() const {
    std::lock_guard lock(mutex_);
    return ss_capable_;
}

int32_t Engine::activity() const {
    std::lock_guard lock(mutex_);
    if (worker_done_ || failed_) return BTS_ENGINE_ENDED;
    if (build_.empty()) return BTS_ENGINE_STARTING;
    if (!loaded_seen_) return BTS_ENGINE_LOADING;
    if (restore_waiting_) return BTS_ENGINE_RESTORING;
    return run_open_ ? BTS_ENGINE_PLAYING : BTS_ENGINE_WAITING;
}

bts_engine_state engine_state(const Engine& e, int32_t role) {
    bts_engine_state s{};
    s.role = role;
    s.activity = e.activity();
    s.level = e.key().level;
    s.pid = e.pid();
    s.frame = s.frames = -1;
    const bts_snap_usage held = e.usage();
    s.states = static_cast<int32_t>(held.count);
    s.state_bytes = held.total_bytes;
    // Not of a process that ended: its handle would still answer on Windows, and its id may be another process's by now.
    s.memory_bytes = s.activity == BTS_ENGINE_ENDED ? 0 : os::process_memory(s.pid);
    s.build = "";
    return s;
}

void Engine::configure(uint32_t interval_ms, uint64_t budget_bytes) {
    {
        std::lock_guard lock(mutex_);
        config_ = bts_msg_snap_config{BTS_SNAPSHOT_VERSION, interval_ms, budget_bytes, BTS_SNAP_VERIFY, 0};
        keep_runs_ = interval_ms > 0;
    }
    cv_.notify_all();
}

std::vector<int64_t> Engine::snapshot_frames() const {
    std::lock_guard lock(mutex_);
    return {held_.begin(), held_.end()};
}

int64_t Engine::snapshot_before(int64_t frame) const {
    std::lock_guard lock(mutex_);
    auto it = held_.upper_bound(frame);
    return it == held_.begin() ? -1 : *std::prev(it);
}

bool Engine::holds_after(int64_t frame) const {
    std::lock_guard lock(mutex_);
    return held_.upper_bound(frame) != held_.end();
}

void Engine::input_changed(int64_t k) {
    {
        std::lock_guard lock(mutex_);
        held_.erase(held_.upper_bound(k), held_.end());
        drop_ = std::min(drop_, k);  // until it is sent, no snapshot after it is taken note of (SNAP_SAVED)
        drop_after_run_ = run_open_;
    }
    cv_.notify_all();
}

bts_snap_usage Engine::usage() const {
    std::lock_guard lock(mutex_);
    return usage_;
}

bool Engine::between_runs() const {
    std::lock_guard lock(mutex_);
    return ss_capable_ && between_ && done_taken_ && run_given_ && loaded_seen_ && !restore_untaken_ && !failed_ &&
           !lost_ && !stop_;
}

bool Engine::restore(int64_t frame, const std::vector<bts_frame>& frames) {
    if (!between_runs() || snapshot_before(frame) < 0 || static_cast<int64_t>(frames.size()) > capacity_) return false;
    bts_shm_header* h = header();
    std::memcpy(shm_->data() + h->input_offset, frames.data(), frames.size() * sizeof(bts_frame));
    at(h->input_count).store(frames.size());
    {
        std::lock_guard lock(mutex_);
        restore_ = frame;
        restore_waiting_ = restore_untaken_ = true;
    }
    cv_.notify_all();
    return true;
}

void Engine::cancel() {
    std::lock_guard lock(mutex_);
    if (run_requested_) at(header()->cancel_run_id).store(uint64_t{run_id_} + 1);   // run id + 1: 0 is "none"
    cancel_ = true;
    cv_.notify_all();
}

void Engine::retire() {
    stop_ = true;
    cancel();
}

EngineOutput Engine::take() {
    std::lock_guard lock(mutex_);
    EngineOutput o = std::move(out_);
    out_ = EngineOutput{};
    if (o.done) done_taken_ = true;
    if (o.restored) restore_untaken_ = false;
    return o;
}

void Engine::push(const std::function<void(EngineOutput&)>& f) {
    {
        std::lock_guard lock(mutex_);
        f(out_);
    }
    signal_->notify();
}

void Engine::end_with_error(EngineOutput& o, int64_t frames_played) {
    run_open_ = false;
    o.done = true;
    o.done_msg = {};
    o.done_msg.run_id = run_id_;
    o.done_msg.end_reason = BTS_END_ERROR;
    o.done_msg.frames_played = frames_played;
    o.done_msg.finish_frame = -1;
    o.done_msg.sr_ms = -1;
    std::snprintf(o.done_msg.error, sizeof o.done_msg.error, "%s", error_.c_str());
    o.error = error_;
}

bool Engine::send(uint32_t type, const void* payload, uint32_t size) {
    bts_msg_header mh{type, size};
    return channel_->write(&mh, sizeof mh) && (!size || channel_->write(payload, size));
}

bool Engine::pump(int wait_ms) {
    auto end = Clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        int64_t avail = channel_->available();
        if (avail < 0) return false;
        if (avail > 0) {
            size_t old = rx_.size(), n = static_cast<size_t>(std::min<int64_t>(avail, 1 << 20));
            rx_.resize(old + n);
            if (!channel_->read(rx_.data() + old, n)) return false;
            size_t pos = 0;
            while (rx_.size() - pos >= sizeof(bts_msg_header)) {
                bts_msg_header mh;
                std::memcpy(&mh, rx_.data() + pos, sizeof mh);
                if (mh.length > (64u << 20)) fail(BTS_E_ENGINE, "engine sent a message of " + std::to_string(mh.length) + " bytes");
                if (rx_.size() - pos - sizeof mh < mh.length) break;
                std::vector<uint8_t> payload(rx_.begin() + pos + sizeof mh, rx_.begin() + pos + sizeof mh + mh.length);
                pos += sizeof mh + mh.length;
                handle(mh.type, payload);
            }
            rx_.erase(rx_.begin(), rx_.begin() + pos);
            continue;
        }
        if (Clock::now() >= end) return true;
        os::sleep_ms(1);
    }
}

void Engine::handle(uint32_t type, std::vector<uint8_t>& payload) {
    switch (type) {
        case BTS_MSG_HELLO: {
            bts_msg_hello hello{};
            if (payload.size() < sizeof hello) fail(BTS_E_ENGINE, "short HELLO");
            std::memcpy(&hello, payload.data(), sizeof hello);
            hello.build[sizeof hello.build - 1] = 0;
            if (hello.proto_version != BTS_PROTO_VERSION)
                fail(BTS_E_ENGINE, "engine speaks protocol " + std::to_string(hello.proto_version) + ", the core " +
                                       std::to_string(BTS_PROTO_VERSION));
            if (!(hello.engine_flags & spec_.backend_flag))
                fail(BTS_E_ENGINE, std::string(retail() ? "the game's mod is not the Studio's retail mod: "
                                                        : "engine is not the requested backend: ") + hello.build);
            hello.physics_sha256[sizeof hello.physics_sha256 - 1] = 0;
            if ((spec_.backend_flag & (BTS_ENGINE_PHYS2002 | BTS_ENGINE_RETAIL)) &&
                std::strcmp(hello.physics_sha256, kPhys2002Sha256) != 0)
                fail(BTS_E_ENGINE, std::string(retail() ? "the game copy's" : "the engine's") +
                                       " physics_RT.dll is not the 2002 one (sha256 " +
                                       (hello.physics_sha256[0] ? hello.physics_sha256 : "none") + ")");
            {
                std::lock_guard lock(mutex_);
                build_ = hello.build;
                physics_sha256_ = hello.physics_sha256;
                proto_version_ = hello.proto_version;
                ss_capable_ = (hello.engine_flags & BTS_ENGINE_SNAPSHOTS_HELD) != 0;
            }
            hello_ = true;
            break;
        }
        case BTS_MSG_LOADED: {
            bts_msg_loaded l{};
            if (payload.size() < sizeof l) fail(BTS_E_ENGINE, "short LOADED");
            std::memcpy(&l, payload.data(), sizeof l);
            l.error[sizeof l.error - 1] = 0;
            if (!l.ok && retail()) fail(BTS_E_ENGINE, std::string("the mod BTStudioIO refused the run: ") + l.error);
            if (!l.ok) fail(BTS_E_ENGINE, std::string("the engine could not load level ") + std::to_string(key_.level) +
                                              ": " + l.error);
            loaded_ = true;
            // bts-engine sends LEVEL during the first RUN (level_bytes 0); an engine that has the blob at LOADED may
            // say so and send it next.
            level_pending_ = l.level_bytes > 0;
            break;
        }
        case BTS_MSG_LEVEL:
            level_pending_ = false;
            push([&](EngineOutput& o) {
                o.level_blob = std::move(payload);
                o.has_level = true;
            });
            break;
        case BTS_MSG_PIECE:
            push([&](EngineOutput& o) { o.pieces.push_back(std::move(payload)); });
            break;
        case BTS_MSG_LOG: {
            bts_msg_log lg{};
            if (payload.size() < sizeof lg) break;
            std::memcpy(&lg, payload.data(), sizeof lg);
            std::string text(reinterpret_cast<const char*>(payload.data()) + sizeof lg,
                             std::min<size_t>(lg.length, payload.size() - sizeof lg));
            push([&](EngineOutput& o) { o.logs.emplace_back(lg.level, std::move(text)); });
            break;
        }
        case BTS_MSG_DONE: {
            bts_msg_done d{};
            if (payload.size() < sizeof d) fail(BTS_E_ENGINE, "short DONE");
            std::memcpy(&d, payload.data(), sizeof d);
            d.error[sizeof d.error - 1] = 0;
            // Only the current run can end, so any other id is a protocol error.
            if (d.run_id != run_id_) fail(BTS_E_ENGINE, "engine sent DONE for run " + std::to_string(d.run_id) +
                                                           ", not " + std::to_string(run_id_));
            copy_shared();
            done_ = true;
            push([&](EngineOutput& o) {
                o.done = true;
                o.done_msg = d;
                if (d.end_reason == BTS_END_ERROR) o.error = d.error;
                run_open_ = false;
                // An engine that keeps snapshots waits for a RESTORE or another run; any other ends here.
                between_ = keep_runs_ && ss_capable_ && !lost_;
                if (between_) run_requested_ = false;
            });
            break;
        }
        case BTS_MSG_SNAP_SAVED: {
            bts_msg_snap_saved m{};
            if (payload.size() < sizeof m) fail(BTS_E_ENGINE, "short SNAP_SAVED");
            std::memcpy(&m, payload.data(), sizeof m);
            // The records of the frames before the snapshot go out first, so whoever restores it has them.
            copy_shared();
            push([&](EngineOutput&) {
                if (m.frame <= drop_) held_.insert(m.frame);
                take_usage(m.usage, payload, sizeof m);
            });
            break;
        }
        case BTS_MSG_SNAP_USAGE: {
            bts_msg_snap_usage m{};
            if (payload.size() < sizeof m) fail(BTS_E_ENGINE, "short SNAP_USAGE");
            std::memcpy(&m, payload.data(), sizeof m);
            push([&](EngineOutput&) { take_usage(m.usage, payload, sizeof m); });
            break;
        }
        case BTS_MSG_SNAP_RESTORED: {
            bts_msg_snap_restored m{};
            if (payload.size() < sizeof m) fail(BTS_E_ENGINE, "short SNAP_RESTORED");
            std::memcpy(&m, payload.data(), sizeof m);
            m.reason[sizeof m.reason - 1] = 0;
            int64_t want;
            {
                std::lock_guard lock(mutex_);
                if (!restore_waiting_) {
                    out_.logs.emplace_back(2, "the engine answered a restore that was not asked for");
                    break;
                }
                want = restore_want_;
            }
            RestoreResult r;
            r.restore_us = m.restore_us;
            r.reason = m.reason;
            if (m.outcome == BTS_RESTORE_OK) {
                // Fail closed: another frame than the snapshot the restore was to go to, or an answer that
                // does not fit the shared block, ends the engine.
                bts_shm_header* h = header();
                const bool fits = m.frame == want && m.frame >= 0 &&
                                  static_cast<uint64_t>(m.frame) <= h->trace_capacity && m.event_bytes <= h->event_capacity &&
                                  at(h->trace_count).load(std::memory_order_acquire) == static_cast<uint64_t>(m.frame) &&
                                  at(h->event_bytes).load(std::memory_order_acquire) == m.event_bytes;
                if (!fits)
                    fail(BTS_E_ENGINE, "engine restored frame " + std::to_string(m.frame) + " and not its snapshot of frame " +
                                           std::to_string(want));
                r.outcome = RestoreResult::Outcome::ok;
                r.frame = m.frame;
                seen_records_ = static_cast<uint64_t>(m.frame);
                seen_event_bytes_ = m.event_bytes;
                caught_up_ = false;
            } else if (m.outcome == BTS_RESTORE_REFUSED) {
                r.outcome = RestoreResult::Outcome::refused;
            } else if (m.outcome == BTS_RESTORE_LOST) {
                r.outcome = RestoreResult::Outcome::lost;
            } else {
                fail(BTS_E_ENGINE, "engine answered a restore with outcome " + std::to_string(m.outcome));
            }
            if (r.reason.empty() && r.outcome != RestoreResult::Outcome::ok) r.reason = "no reason given";
            push([&](EngineOutput& o) {
                if (r.outcome == RestoreResult::Outcome::ok) {
                    // Output of the earlier run not yet taken is dropped: the next records start at s.
                    o.records.clear();
                    o.events.clear();
                    o.first_frame = 0;
                    o.caught_up = false;
                }
                if (r.outcome == RestoreResult::Outcome::lost) lost_ = true, held_.clear();
                o.restored = r;
                restore_waiting_ = false;
            });
            break;
        }
        default:
            if (type >= BTS_MSG_RETAIL_FIRST && type <= BTS_MSG_RETAIL_LAST) {
                push([&](EngineOutput& o) { o.extra.emplace_back(type, std::move(payload)); });
                break;
            }
            push([&](EngineOutput& o) {
                o.logs.emplace_back(2, (retail() ? "the mod sent an unknown message " : "unknown engine message ") +
                                           std::to_string(type));
            });
    }
}

void Engine::take_usage(const bts_snap_usage& usage, const std::vector<uint8_t>& payload, size_t head) {
    const size_t n = std::min<size_t>(usage.dropped_count, (payload.size() - head) / sizeof(int64_t));
    for (size_t i = 0; i < n; ++i) {
        int64_t frame;
        std::memcpy(&frame, payload.data() + head + i * sizeof frame, sizeof frame);
        held_.erase(frame);
    }
    usage_ = usage;
}

void Engine::copy_shared() {
    bts_shm_header* h = header();
    uint64_t tc = at(h->trace_count).load(std::memory_order_acquire);
    uint64_t eb = at(h->event_bytes).load(std::memory_order_acquire);
    if (tc > h->trace_capacity || eb > h->event_capacity) fail(BTS_E_ENGINE, "engine counters past the shared block");
    if (tc <= seen_records_ && eb <= seen_event_bytes_) return;
    std::vector<bts_trace_record> recs(static_cast<size_t>(tc - seen_records_));
    if (!recs.empty())
        std::memcpy(recs.data(), shm_->data() + h->trace_offset + seen_records_ * sizeof(bts_trace_record),
                    recs.size() * sizeof(bts_trace_record));
    std::vector<uint8_t> ev(shm_->data() + h->event_offset + seen_event_bytes_, shm_->data() + h->event_offset + eb);
    int64_t start = static_cast<int64_t>(seen_records_);
    seen_records_ = tc;
    seen_event_bytes_ = eb;
    push([&](EngineOutput& o) {
        if (o.records.empty()) o.first_frame = start;
        o.records.insert(o.records.end(), recs.begin(), recs.end());
        o.events.insert(o.events.end(), ev.begin(), ev.end());
    });
}

void Engine::work() {
    std::string error;
    try {
        run_engine();
    } catch (const Error& e) {
        error = e.what();
    } catch (const std::exception& e) {
        error = e.what();
    }
    if (!error.empty()) {
        if (process_ && !retail()) error += " (engine log: " + path_to_utf8(scratch_ / "engine.log") + ")";
        // Decided under one lock with start_run: a run given after this point gets its DONE there.
        bool had_run, had_restore;
        {
            std::lock_guard lock(mutex_);
            failed_ = true;
            error_ = error;
            had_run = run_open_;
            had_restore = restore_waiting_;
            restore_waiting_ = false;
            restore_.reset();
            held_.clear();
        }
        if (had_run) {
            try {
                copy_shared();
            } catch (const Error&) {
            }
        }
        push([&](EngineOutput& o) {
            if (had_run) end_with_error(o, static_cast<int64_t>(seen_records_));
            else o.error = error;
            if (had_restore) {
                // A restore that got no answer: it timed out, the engine ended, or the answer was malformed.
                RestoreResult r;
                r.outcome = RestoreResult::Outcome::failed;
                r.reason = error;
                o.restored = r;
            }
        });
    }
    if (process_) {
        // A loaded engine exits when told BYE. One that has not loaded yet holds nothing worth a clean exit, and an
        // engine that has not connected would not even read the BYE: both are killed at once.
        bool clean = loaded_ && send(BTS_MSG_BYE, nullptr, 0) && process_->wait(3000);
        if (!clean) process_->kill();
    }
    channel_.reset();
    std::error_code ec;
    if (!failed_) fs::remove_all(scratch_, ec);
    else if (retail()) fs::remove(scratch_, ec);  // nothing to keep: the game logs into its copy, and only if empty
    worker_done_ = true;
    signal_->notify();
}

void Engine::exited(const std::string& when) {
    int code = process_->exit_code();
    char hex[16];
    std::snprintf(hex, sizeof hex, "0x%08X", static_cast<unsigned>(code));
    // Negative codes are Windows exception codes (0xC0000005 is an access violation): shown in hex.
    std::string text = who() + " exited with code " + (code < 0 ? std::string(hex) : std::to_string(code)) + " " + when;
    if (!hello_ && spec_.game_root.empty() && !retail()) text += "; no game root was given";
    fail(BTS_E_ENGINE, text);
}

void Engine::run_engine() {
    // The host's command line (engine/host/studio_host.h). Unknown arguments go to SimTool's parser, so the scratch
    // directory is the working directory rather than an argument.
    std::vector<std::string> args = {"--studio-host", "--pipe", channel_->name(), "--shm", shm_->name()};
    if (!spec_.game_root.empty()) args.insert(args.end(), {"--root", path_to_utf8(spec_.game_root)});
    if (!key_.map.empty()) args.insert(args.end(), {"--map", path_to_utf8(key_.map)});
    args.insert(args.end(), spec_.extra_args.begin(), spec_.extra_args.end());
    if (stop_) return;
    if (retail()) {
        os::SpawnOptions so{spec_.cwd, spec_.env, spec_.hidden, spec_.focus_start, spec_.focus_hook};
        so.env.insert(so.env.end(), {{BTS_RETAIL_ENV_PIPE, channel_->name()}, {BTS_RETAIL_ENV_SHM, shm_->name()}});
        process_ = os::spawn(spec_.exe, {}, so);
    } else {
        process_ = os::spawn(spec_.exe, args, scratch_, scratch_ / "engine.log");
    }
    pid_ = process_->pid();

    auto deadline = Clock::now() + std::chrono::milliseconds(spec_.load_timeout_ms);
    // In short slices, so a retired engine that never connects does not hold up its session's close.
    while (!channel_->accept(50, process_.get())) {
        if (!process_->running()) exited("before it connected");
        if (stop_) return;
        if (Clock::now() > deadline)
            fail(BTS_E_ENGINE, who() + " did not connect within " + std::to_string(spec_.load_timeout_ms) + " ms");
    }
    auto wait_for = [&](const char* what, auto pred) {
        while (!pred()) {
            if (stop_) return false;
            if (!pump(1)) {
                process_->wait(1000);
                exited(std::string("while waiting for ") + what);
            }
            if (pred()) break;
            if (!process_->running()) exited(std::string("while waiting for ") + what);
            if (Clock::now() > deadline)
                fail(BTS_E_ENGINE, who() + " timed out waiting for " + what);
        }
        return true;
    };
    if (!wait_for("HELLO", [&] { return hello_; })) return;
    channel_->unlink();
    shm_->unlink();

    bts_msg_load load{};
    load.level = key_.level;
    load.boot_ticks = load.offset_ticks = load.reset_frame = load.movement_check = -1;
    load.load_flags = quirk_load_flags(key_.quirks) | (export_level_ ? uint32_t{BTS_LOAD_EXPORT_LEVEL} : 0u);
    if (spec_.backend_flag == BTS_ENGINE_X87_SOFT && key_.quirks.view_update)
        load.load_flags |= BTS_LOAD_VIEW_UPDATE;
    load.screen_modes = key_.quirks.screen_modes;
    std::snprintf(load.ball_order, sizeof load.ball_order, "%s", key_.ball_order.c_str());
    if (!send(BTS_MSG_LOAD, &load, sizeof load)) exited("while loading");
    if (!wait_for("LOADED", [&] { return loaded_ && !level_pending_; })) return;
    loaded_seen_ = true;

    // Loaded: wait for a run (a spare engine waits here until it gets one). An engine that keeps snapshots comes
    // back here after each DONE, for a CONFIG, a RESTORE or the next run; any other engine ends after its run.
    for (;;) {
        for (;;) {
            std::optional<bts_msg_snap_config> config;
            std::optional<int64_t> restore;
            bts_msg_snap_drop drop{};
            bool run;
            {
                std::unique_lock lock(mutex_);
                cv_.wait_for(lock, std::chrono::milliseconds(50), [&] {
                    return run_requested_ || stop_.load() || config_ || restore_ || drop_ != kNoFrame;
                });
                if (stop_) return;
                config = std::exchange(config_, std::nullopt);
                restore = std::exchange(restore_, std::nullopt);
                run = run_requested_;
                drop.first_changed = run && drop_after_run_ ? kNoFrame : std::exchange(drop_, kNoFrame);
                if (restore) {
                    auto it = held_.upper_bound(*restore);
                    restore_want_ = it == held_.begin() ? -1 : *std::prev(it);
                }
            }
            // Without the capability nothing is sent: such an engine is used as one that never heard of snapshots.
            if (snapshots()) {
                if (config && !send(BTS_MSG_SNAP_CONFIG, &*config, sizeof *config)) exited("while it was configured");
                if (drop.first_changed != kNoFrame && !send(BTS_MSG_SNAP_DROP, &drop, sizeof drop))
                    exited("at an edit");
            }
            if (restore) {
                do_restore(*restore);
                if (stop_) return;
                continue;
            }
            if (run) break;
            if (!pump(0) || !process_->running()) exited("while idle");
        }
        play_run();
        if (stop_ || !done_) return;
        {
            std::lock_guard lock(mutex_);
            if (!between_) return;
        }
        done_ = false;
    }
}

void Engine::do_restore(int64_t frame) {
    const bts_msg_snap_restore m{frame};
    if (!send(BTS_MSG_SNAP_RESTORE, &m, sizeof m)) exited("at a restore");
    // The answer has the stall limit of a run: an engine that does not answer in time is killed.
    auto start = Clock::now();
    for (;;) {
        bool open = pump(1);
        {
            // Answered. A restore pending again was asked after this one's answer was taken (restore() needs that), and
            // it set restore_waiting_ again: it is not this one's, so the caller's loop sends it.
            std::lock_guard lock(mutex_);
            if (!restore_waiting_ || restore_) return;
        }
        if (stop_) return;
        if (!open || !process_->running()) {
            process_->wait(1000);
            exited("during a restore");
        }
        if (ms_since(start) > spec_.stall_timeout_ms) {
            process_->kill();
            fail(BTS_E_ENGINE, who() + " did not answer a restore within " + std::to_string(spec_.stall_timeout_ms) +
                                   " ms and was killed (PID " + std::to_string(process_->pid()) + ")");
        }
    }
}

void Engine::play_run() {
    bts_msg_run run{};
    {
        std::lock_guard lock(mutex_);
        run.run_id = run_id_;
        run.run_flags = run_flags_;
    }
    run.end_frame = -1;
    caught_up_ = false;
    if (!send(BTS_MSG_RUN, &run, sizeof run)) exited("at the start of the run");
    bool live = run.run_flags & BTS_RUN_WAIT_FOR_INPUT;

    bts_shm_header* h = header();
    auto last_progress = Clock::now();
    bool cancel_sent = false;
    for (;;) {
        uint64_t before = seen_records_ + seen_event_bytes_;
        copy_shared();
        bool open = pump(0);
        if (done_) return;
        if (stop_) return;
        if (cancel_ && !cancel_sent) {
            bts_msg_cancel c{run.run_id, 0};
            send(BTS_MSG_CANCEL, &c, sizeof c);
            cancel_sent = true;
            last_progress = Clock::now();
        }
        if (!open || !process_->running()) {
            process_->wait(1000);
            copy_shared();
            if (done_) return;
            exited("during the run, after " + std::to_string(seen_records_) + " frames");
        }
        uint64_t input = at(h->input_count).load();
        // New input re-arms the caught-up notice, even when the engine plays it before this loop looks again.
        if (input_grew_.exchange(false)) caught_up_ = false;
        if (live) {
            bool caught = seen_records_ == input && at(h->frames_consumed).load() == input;
            if (caught != caught_up_) {
                caught_up_ = caught;
                if (caught) push([](EngineOutput& o) { o.caught_up = true; });
            }
        }
        // The stall clock runs only while the engine owes something, so a live run may wait for input for any time. A
        // batch run owes its DONE until it comes, even with every record in: the retail game plays its SR tail and
        // reads its results after the last record, and may hang or sit in a hidden dialog there.
        bool outstanding = !live || seen_records_ < input || cancel_sent;
        if (!outstanding || seen_records_ + seen_event_bytes_ != before) last_progress = Clock::now();
        if (ms_since(last_progress) > spec_.stall_timeout_ms) {
            process_->kill();
            copy_shared();
            fail(BTS_E_ENGINE, who() + " made no progress for " + std::to_string(spec_.stall_timeout_ms) +
                                   " ms and was killed (PID " + std::to_string(process_->pid()) + ")");
        }
        // Records accumulate in the shared block; collecting them every millisecond or so is enough.
        os::sleep_ms(1);
    }
}

}  // namespace bts
