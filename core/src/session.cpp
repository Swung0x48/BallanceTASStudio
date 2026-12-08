#include "session.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

using bts::Engine;
using bts::EngineOutput;
using bts::Record;

namespace {
// Room for frames appended while a run plays, so most edits ahead of the playhead fit the shared block.
constexpr int64_t kInputHeadroom = 16384;
constexpr int64_t kMinCapacity = 65536;

// What a run of the record loads: an engine serves only runs with its key.
bts::LoadKey load_key(const Record& r) { return {r.level, r.ball_order, r.quirks}; }

// Input frames an engine must hold for a run of the record: a live run gets headroom for appends.
int64_t input_need(const Record& r, uint32_t sim_flags) {
    return static_cast<int64_t>(r.frames.size()) + (sim_flags & BTS_SIM_LIVE ? kInputHeadroom : 0);
}

uint64_t next_serial() {
    static std::atomic<uint64_t> n{0};
    return ++n;
}
}  // namespace

bts_session::bts_session(bts::Project* project, const bts::EngineSpec& spec, int pool_size, bool spare, int debounce_ms)
    : serial(next_serial()), project_(project), spec_(spec), pool_size_(pool_size), keep_spare_(spare),
      debounce_(debounce_ms), signal_(std::make_shared<bts::Signal>()) {
    project_->listeners.push_back(this);
}

bts_session::~bts_session() {
    std::erase(project_->listeners, this);
    // Tell every engine to stop first, then join them, so they shut down in parallel.
    std::vector<std::unique_ptr<Engine>> all = std::move(graveyard_);
    for (auto& [id, t] : tracked_)
        if (t.run) all.push_back(std::move(t.run->engine));
    if (spare_) all.push_back(std::move(spare_));
    for (auto& e : all) e->retire();
    all.clear();
}

bts_session::Tracked& bts_session::track(int32_t record) {
    const Record& r = project_->record(record);
    auto [it, inserted] = tracked_.try_emplace(record);
    Tracked& t = it->second;
    if (inserted) {
        t.record = record;
        t.trace = std::make_unique<bts_trace>();
        t.trace->level = r.level;
        t.trace->version = r.version;
        t.trace->level_data = level(r.level);
    }
    return t;
}

void bts_session::notify(int32_t kind, int32_t record, int64_t first, int64_t count, int32_t code, std::string text) {
    Notice n;
    n.n.kind = kind;
    n.n.record = record;
    n.n.first = first;
    n.n.count = count;
    n.n.code = code;
    n.text = std::move(text);
    notices_.push_back(std::move(n));
}

void bts_session::retire(std::unique_ptr<Engine> engine) {
    if (!engine) return;
    engine->retire();
    graveyard_.push_back(std::move(engine));
}

void bts_session::simulate(int32_t record, int32_t priority, uint32_t flags) {
    Tracked& t = track(record);
    const Record& r = project_->record(record);
    if (r.level < 1 || r.level > 13) bts::fail(BTS_E_ARG, "record " + r.name + " has no level (1..13)");
    t.priority = priority;
    t.flags = flags;
    t.wanted = true;
    bool current = t.trace->state == BTS_TRACE_COMPLETE && t.trace->version == r.version;
    // A run still ending after a cancel does not count; the new one starts when it is gone.
    if ((!t.run || t.run->ending) && !current) {
        t.need_run = true;
        t.due = Clock::now();
    }
    pump();
}

void bts_session::cancel(int32_t record) {
    auto it = tracked_.find(record);
    if (it == tracked_.end()) return;
    Tracked& t = it->second;
    t.wanted = false;
    t.need_run = false;
    if (t.run && !t.run->ending) {
        t.run->ending = true;
        t.run->engine->cancel();
    }
}

bts_trace* bts_session::trace(int32_t record) { return track(record).trace.get(); }

const bts_level* bts_session::level(int32_t level) const {
    auto it = levels_.find(level);
    return it == levels_.end() ? nullptr : it->second.get();
}

bool bts_session::busy() const {
    return std::any_of(tracked_.begin(), tracked_.end(),
                       [](const auto& kv) { return kv.second.run || (kv.second.wanted && kv.second.need_run); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Edits

void bts_session::record_changed(int32_t record, int64_t first, int64_t old_count, int64_t new_count) {
    auto it = tracked_.find(record);
    if (it == tracked_.end()) return;
    Tracked& t = it->second;
    const Record& r = project_->record(record);
    last_edited_ = record;
    // A run whose level, ball order or quirks changed cannot follow (set_load_key, set_quirk).
    if (t.run && !t.run->ending && t.run->engine->key() == load_key(r) &&
        t.run->engine->write_ahead(first, r.frames.data(), old_count, new_count) == Engine::Ahead::Written) {
        // Ahead of the playhead: the running engine plays the edited frames, nothing restarts. Cached frames from
        // `first` on are stale all the same, and the run takes them instead of checking them.
        t.run->version = r.version;
        t.run->check_limit = std::min(t.run->check_limit, first);
        t.trace->version = r.version;
        t.caught_up = false;
        if (first < t.trace->valid) {
            t.trace->invalidate(first);
            notify(BTS_NOTICE_INVALIDATED, record, first);
        }
        notify(BTS_NOTICE_EDIT_AHEAD, record, first);
        return;
    }
    if (t.run) {
        retire(std::move(t.run->engine));
        t.run.reset();
    }
    t.trace->version = r.version;
    // A run that stopped at LevelFinish or GameOver never played the frames after it; editing them changes nothing.
    bool past_end = t.trace->state == BTS_TRACE_COMPLETE &&
                    (t.trace->end_reason == BTS_END_FINISH || t.trace->end_reason == BTS_END_GAMEOVER) &&
                    first >= t.trace->count;
    if (past_end) return;
    if (first < t.trace->valid) {
        t.trace->invalidate(first);
        notify(BTS_NOTICE_INVALIDATED, record, first);
    }
    t.trace->state = BTS_TRACE_STALE;
    if (t.wanted) {
        t.need_run = true;
        t.due = Clock::now() + debounce_;
    }
}

void bts_session::record_removed(int32_t record) {
    auto it = tracked_.find(record);
    if (it == tracked_.end()) return;
    if (it->second.run) retire(std::move(it->second.run->engine));
    tracked_.erase(it);
}

// ---------------------------------------------------------------------------------------------------------------------
// Merging engine output

void bts_session::take_level(EngineOutput& out) {
    for (auto& [lvl, text] : out.logs) notify(BTS_NOTICE_LOG, 0, 0, 0, lvl, std::move(text));
    out.logs.clear();
    if (!out.has_level) return;
    try {
        auto lv = bts::parse_level(out.level_blob.data(), out.level_blob.size());
        int32_t n = lv->level;
        if (levels_.count(n)) return;
        levels_[n] = std::move(lv);
        for (auto& [id, t] : tracked_)
            if (t.trace->level == n) t.trace->level_data = levels_[n].get(), ++t.trace->generation;
        notify(BTS_NOTICE_LEVEL, 0, 0, 0, n);
    } catch (const bts::Error& e) {
        notify(BTS_NOTICE_LOG, 0, 0, 0, 3, std::string("level blob rejected: ") + e.what());
    }
}

void bts_session::merge(Tracked& t) {
    Run& run = *t.run;
    EngineOutput out = run.engine->take();
    take_level(out);
    bts_trace& tr = *t.trace;
    if (std::string b = run.engine->build(); !b.empty()) tr.engine_build = b;

    int64_t n = static_cast<int64_t>(out.records.size());
    for (int64_t i = 0; i < n; ++i) {
        int64_t f = out.first_frame + i;
        const bts_trace_record& rec = out.records[size_t(i)];
        if (f < run.check_limit && f < tr.count) {
            // Re-simulated frames before the edit point must equal the cache (design 8.3).
            std::string field = tr.differs(f, rec);
            if (field.empty()) continue;
            ++tr.determinism_errors;
            if (tr.first_mismatch < 0 || f < tr.first_mismatch) tr.first_mismatch = f;
            if (!run.mismatch_reported) {
                run.mismatch_reported = true;
                notify(BTS_NOTICE_DETERMINISM, t.record, f, 1, 0,
                       "frame " + std::to_string(f) + ": " + field + " differs from the cached trace");
            }
        }
        tr.put(f, rec);
    }
    if (n) {
        tr.advance_valid(out.first_frame + n);
        notify(BTS_NOTICE_TRACE, t.record, out.first_frame, n);
    }

    for (size_t pos = 0; pos + sizeof(bts_event) <= out.events.size();) {
        bts_event ev;
        std::memcpy(&ev, out.events.data() + pos, sizeof ev);
        if (ev.size < sizeof ev || ev.size % 8 || pos + ev.size > out.events.size() ||
            sizeof ev + ev.text_length > ev.size) {
            notify(BTS_NOTICE_LOG, t.record, 0, 0, 3, "malformed event record; the rest of the batch is dropped");
            break;
        }
        std::string text(reinterpret_cast<const char*>(out.events.data() + pos + sizeof ev), ev.text_length);
        pos += ev.size;
        if (ev.frame < run.check_limit) continue;  // the cache already has the events before the edit point
        if (ev.kind == BTS_EV_WARNING) notify(BTS_NOTICE_LOG, t.record, ev.frame, 0, 2, text);
        tr.add_event(ev, std::move(text));
    }

    if (out.caught_up) {
        t.caught_up = true;
        notify(BTS_NOTICE_CAUGHT_UP, t.record, tr.count);
    }
    if (out.done) finish_run(t, out.done_msg, out.error);
}

void bts_session::finish_run(Tracked& t, const bts_msg_done& d, const std::string& error) {
    bts_trace& tr = *t.trace;
    const Record& r = project_->record(t.record);
    bool current = t.run->version == r.version;
    int64_t frames = static_cast<int64_t>(r.frames.size());
    tr.end_reason = d.end_reason;
    tr.finish_frame = d.finish_frame;
    tr.sr_ms = d.sr_ms;
    tr.trace_hash = d.trace_hash;
    switch (d.end_reason) {
        case BTS_END_INPUT:
        case BTS_END_FINISH:
        case BTS_END_GAMEOVER:
        case BTS_END_END_FRAME:
            if (current) {
                tr.truncate(tr.valid);  // stale frames past the new end
                tr.state = BTS_TRACE_COMPLETE;
                if (d.end_reason == BTS_END_INPUT && d.frames_played < frames) {
                    // The record grew after the engine had already run out of input.
                    tr.state = BTS_TRACE_STALE;
                    t.need_run = t.wanted;
                    t.due = Clock::now();
                }
            } else {
                tr.state = BTS_TRACE_STALE;
                t.need_run = t.wanted;
                t.due = Clock::now();
            }
            break;
        case BTS_END_CANCELLED:
            // A live run released after catching up has played everything.
            tr.state = current && tr.valid == frames ? BTS_TRACE_COMPLETE : BTS_TRACE_CANCELLED;
            break;
        default:
            tr.state = BTS_TRACE_FAILED;
            tr.error = error.empty() ? std::string(d.error) : error;
            notify(BTS_NOTICE_ENGINE_ERROR, t.record, d.frames_played, 0, 0, tr.error);
    }
    notify(BTS_NOTICE_RUN_FINISHED, t.record, d.frames_played, 0, d.end_reason, tr.error);
    retire(std::move(t.run->engine));
    t.run.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Scheduling

void bts_session::start(Tracked& t) {
    const Record& r = project_->record(t.record);
    t.need_run = false;
    bts::LoadKey key = load_key(r);
    bool live = t.flags & BTS_SIM_LIVE;
    int64_t need = input_need(r, t.flags);
    std::unique_ptr<Engine> engine;
    if (spare_ && spare_->idle() && spare_->key() == key && spare_->capacity() >= need) engine = std::move(spare_);
    if (!engine)
        engine = std::make_unique<Engine>(spec_, key, std::max(need + kInputHeadroom, kMinCapacity),
                                          !levels_.count(r.level), signal_);
    uint32_t flags = 0;
    if (live) flags |= BTS_RUN_WAIT_FOR_INPUT;
    if (!(t.flags & BTS_SIM_NO_STOP_AT_FINISH)) flags |= BTS_RUN_STOP_AT_FINISH;
    if (!(t.flags & BTS_SIM_NO_STOP_AT_GAMEOVER)) flags |= BTS_RUN_STOP_AT_GAMEOVER;

    Run run;
    run.id = next_run_id_++;
    run.version = r.version;
    // Phase 1 replays from frame 0; everything still valid is re-simulated and checked.
    run.check_limit = t.trace->valid;
    run.live = live;
    engine->start_run(run.id, flags, r.frames);
    run.engine = std::move(engine);
    t.run = std::move(run);
    t.caught_up = false;
    t.trace->state = BTS_TRACE_RUNNING;
    t.trace->version = r.version;
    t.trace->level = r.level;
    t.trace->level_data = level(r.level);
    t.trace->error.clear();
    notify(BTS_NOTICE_RUN_STARTED, t.record, 0, 0, static_cast<int32_t>(t.run->id));
}

void bts_session::schedule() {
    auto now = Clock::now();
    std::vector<Tracked*> ready;
    int running = 0;
    bool ending = false;  // a cancelled or released run will give its engine back
    for (auto& [id, t] : tracked_) {
        if (t.run) ++running, ending = ending || t.run->ending;
        if (t.wanted && t.need_run && !t.run && t.due <= now) ready.push_back(&t);
    }
    auto rank = [&](const Tracked* t) { return t->record == last_edited_ ? -1 : t->priority; };
    std::stable_sort(ready.begin(), ready.end(), [&](auto* a, auto* b) { return rank(a) < rank(b); });
    const Tracked* first = nullptr;
    for (Tracked* t : ready) {
        if (running >= pool_size_) {
            // A live run that has caught up holds an engine only to wait; release one for queued work, unless a run
            // ending already frees an engine for it.
            for (auto& [id, o] : tracked_)
                if (!ending && o.run && o.run->live && o.caught_up && !o.run->ending) {
                    o.run->ending = true;
                    o.run->engine->cancel();
                    break;
                }
            break;
        }
        start(*t);
        if (!first) first = t;
        ++running;
    }
    // Keep one engine booted with the key of the first-ranked run and room for its input, so its next run (usually the
    // same record after an edit) skips the launch. Once per pass, so runs of several levels started in one pass do not
    // churn the spare.
    if (first && keep_spare_) {
        const Record& r = project_->record(first->record);
        bts::LoadKey key = load_key(r);
        if (!(spare_ && spare_->idle() && spare_->key() == key && spare_->capacity() >= input_need(r, first->flags))) {
            retire(std::move(spare_));
            int64_t capacity = std::max(static_cast<int64_t>(r.frames.size()) * 2 + kInputHeadroom, kMinCapacity);
            spare_ = std::make_unique<Engine>(spec_, key, capacity, !levels_.count(r.level), signal_);
        }
    }
}

void bts_session::pump() {
    std::erase_if(graveyard_, [](const auto& e) { return e->worker_done(); });
    if (spare_) {
        EngineOutput out = spare_->take();
        take_level(out);
        if (!out.error.empty()) {
            notify(BTS_NOTICE_LOG, 0, 0, 0, 3, "spare engine failed: " + out.error);
            retire(std::move(spare_));
        }
    }
    for (auto& [id, t] : tracked_)
        if (t.run) merge(t);
    schedule();
}

void bts_session::poll(bts_notice* out, int32_t max, int32_t* count) {
    pump();
    delivered_.clear();
    int32_t n = 0;
    while (n < max && !notices_.empty()) {
        delivered_.push_back(std::move(notices_.front()));
        notices_.pop_front();
        ++n;
    }
    for (int32_t i = 0; i < n; ++i) {
        out[i] = delivered_[size_t(i)].n;
        out[i].text = delivered_[size_t(i)].text.c_str();
    }
    *count = n;
}

bts_status bts_session::wait(int32_t timeout_ms) {
    if (!notices_.empty()) return BTS_OK;
    auto now = Clock::now();
    auto deadline = now + std::chrono::milliseconds(timeout_ms);
    bool due = false;
    int running = 0;
    bool ending = false, caught_up = false;
    for (const auto& [id, t] : tracked_) {
        if (!t.run) continue;
        ++running;
        ending = ending || t.run->ending;
        caught_up = caught_up || (t.run->live && t.caught_up && !t.run->ending);
    }
    // A caught-up live run the next poll's schedule() releases for queued work (none while a run is already ending).
    bool releasable = caught_up && !ending;
    for (const auto& [id, t] : tracked_) {
        if (!t.wanted || !t.need_run || t.run) continue;
        // A run already due gets an engine in the next poll if the pool has room, or that poll releases a caught-up
        // live run for it. Otherwise the run waits for a running engine to finish, which raises the signal.
        if (t.due <= now) {
            if (running < pool_size_ || releasable) return BTS_OK;
        } else if (t.due < deadline) {
            deadline = t.due, due = true;
        }
    }
    std::unique_lock lock(signal_->m);
    bool raised = signal_->cv.wait_until(lock, deadline, [&] { return signal_->raised; });
    signal_->raised = false;
    return raised || due ? BTS_OK : BTS_E_TIMEOUT;
}
