#include "session.hpp"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <utility>

using bts::Engine;
using bts::EngineOutput;
using bts::Record;
using bts::RestoreResult;

namespace {
// Room for frames appended while a run plays, so most edits ahead of the playhead fit the shared block.
constexpr int64_t kInputHeadroom = 16384;
constexpr int64_t kMinCapacity = 65536;
// What a run of the record loads: an engine serves only runs with its key.
bts::LoadKey load_key(const Record& r) { return {r.level, r.ball_order, r.quirks, r.map.path, r.map.hash}; }

// Input frames an engine must hold for a run of the record: a live run gets headroom for appends.
int64_t input_need(const Record& r, uint32_t sim_flags) {
    return static_cast<int64_t>(r.frames.size()) + (sim_flags & BTS_SIM_LIVE ? kInputHeadroom : 0);
}

uint32_t run_flags(uint32_t sim_flags) {
    uint32_t flags = 0;
    if (sim_flags & BTS_SIM_LIVE) flags |= BTS_RUN_WAIT_FOR_INPUT;
    if (!(sim_flags & BTS_SIM_NO_STOP_AT_FINISH)) flags |= BTS_RUN_STOP_AT_FINISH;
    if (!(sim_flags & BTS_SIM_NO_STOP_AT_GAMEOVER)) flags |= BTS_RUN_STOP_AT_GAMEOVER;
    return flags;
}

uint64_t next_serial() {
    static std::atomic<uint64_t> n{0};
    return ++n;
}

uint64_t fnv(uint64_t h, const void* p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
    return h;
}

// The engine's TraceHash (bts_msg_done) over the trace's frames [0, n): FNV-1a 64 over each record's frame index and
// ball matrix.
uint64_t trace_hash(const bts_trace& tr, int64_t n) {
    uint64_t h = 1469598103934665603ull;
    bts_trace_record rec;
    for (int64_t f = 0; f < n; ++f) {
        tr.get(f, &rec);
        h = fnv(fnv(h, &rec.frame, sizeof rec.frame), rec.ball_matrix, sizeof rec.ball_matrix);
    }
    return h;
}

// "" when the event equals the cached one, else what differs.
std::string event_differs(const bts_event& ev, const std::string& text, const bts_trace::Event& cached) {
    if (ev.kind != cached.ev.kind || ev.frame != cached.ev.frame)
        return "an event of kind " + std::to_string(ev.kind) + " at frame " + std::to_string(ev.frame) +
               " where the cached trace has kind " + std::to_string(cached.ev.kind) + " at frame " +
               std::to_string(cached.ev.frame);
    if (ev.a != cached.ev.a || ev.b != cached.ev.b || text != cached.text)
        return "the event of kind " + std::to_string(ev.kind) + " at frame " + std::to_string(ev.frame) +
               " differs from the cached one";
    return {};
}

// The view block of a render engine, null of another.
bts_view_header* view_block(const Engine& e) {
    return e.pictures ? reinterpret_cast<bts_view_header*>(e.pictures->data()) : nullptr;
}

const char* failure_text(RestoreResult::Outcome o) {
    switch (o) {
        case RestoreResult::Outcome::refused: return "the engine refused the restore: ";
        case RestoreResult::Outcome::lost: return "the restore failed in the engine: ";
        default: return "the engine did not answer the restore: ";
    }
}
}  // namespace

bts_session::bts_session(bts::Project* project, const bts::EngineSpec& spec, int pool_size, bool spare, int debounce_ms,
                         Snapshots snapshots)
    : serial(next_serial()), project_(project), spec_(spec), pool_size_(pool_size), keep_spare_(spare),
      debounce_(debounce_ms), signal_(std::make_shared<bts::Signal>()), ss_(snapshots) {
    // Only the x87-soft engines keep snapshots; the 2002-physics backend never gets a snapshot message.
    ss_on_ = ss_.interval_ms > 0 && ss_.budget_bytes > 0 && spec_.backend_flag == BTS_ENGINE_X87_SOFT;
    ss_.homes = std::max(ss_.homes, 0);
    project_->listeners.push_back(this);
}

bts_session::~bts_session() {
    std::erase(project_->listeners, this);
    // Tell every engine to stop first, then join them, so they shut down in parallel.
    std::vector<std::shared_ptr<Engine>> all = std::move(graveyard_);
    for (auto& [id, t] : tracked_) {
        if (t.run) all.push_back(std::move(t.run->engine));
        if (t.home) all.push_back(std::move(t.home));
    }
    if (recheck_) all.push_back(std::move(recheck_->engine));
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
        t.trace->level_data = level(r.level, r.map.hash);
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

void bts_session::retire(std::shared_ptr<Engine> engine) {
    if (!engine) return;
    engine->retire();
    graveyard_.push_back(std::move(engine));
}

void bts_session::simulate(int32_t record, int32_t priority, uint32_t flags) {
    Tracked& t = track(record);
    const Record& r = project_->record(record);
    if (r.level < 1 || r.level > 13) bts::fail(BTS_E_ARG, "record " + r.name + " has no level (1..13)");
    // a custom map runs only as it was chosen: a file that went or changed is chosen again first (bts_record_set map)
    if (const int32_t m = r.check_map(); m == BTS_MAP_MISSING)
        bts::fail(BTS_E_NOT_FOUND, "the custom map of record " + r.name + " is not there: " + bts::path_to_utf8(r.map.path));
    else if (m == BTS_MAP_CHANGED)
        bts::fail(BTS_E_ARG, "the custom map of record " + r.name + " has changed since it was chosen: " +
                                 bts::path_to_utf8(r.map.path));
    t.priority = priority;
    t.flags = flags;
    t.wanted = true;
    if (flags & BTS_SIM_VIEWED) t.unseen = 0;
    // A run still ending after a cancel does not count; the new one starts when it is gone.
    if ((!t.run || t.run->ending) && !complete(t)) {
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
        if (!t.run->restoring) t.run->engine->cancel();  // a restore is answered first; the run is then not started
    }
    if ((!t.run || t.run->shows) && t.trace->state == BTS_TRACE_RUNNING) t.trace->state = BTS_TRACE_CANCELLED;
}

bts_trace* bts_session::trace(int32_t record) { return track(record).trace.get(); }

const bts_level* bts_session::level(int32_t level, const std::string& map_hash) const {
    auto it = levels_.find({level, map_hash});
    return it == levels_.end() ? nullptr : it->second.get();
}

bool bts_session::busy() const {
    // The automatic re-check from frame 0 does not count: it is background work that nothing waits for.
    return std::any_of(tracked_.begin(), tracked_.end(),
                       [](const auto& kv) { return (kv.second.run && !kv.second.run->quiet) || (kv.second.wanted && kv.second.need_run); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapshots (docs/snapshots.md)

bool bts_session::keeps_states(const Tracked& t) const { return ss_on_ && !t.ss_fault && !t.no_capability; }

const Engine* bts_session::holder(const Tracked& t) { return t.run ? t.run->engine.get() : t.home.get(); }

// A new engine for the record: it takes snapshots while it plays, when the record keeps them.
std::shared_ptr<Engine> bts_session::launch(const Tracked& t) {
    const Record& r = project_->record(t.record);
    return std::make_shared<Engine>(spec_, load_key(r), std::max(input_need(r, t.flags) + kInputHeadroom, kMinCapacity),
                                    !levels_.count({r.level, r.map.hash}), signal_);
}

void bts_session::to_home(Tracked& t, std::shared_ptr<Engine> engine) {
    retire(std::move(t.home));
    t.home = std::move(engine);
    t.home_used = Clock::now();
    // Idle homes hold memory only; past the limit the least recently used goes.
    for (;;) {
        Tracked* oldest = nullptr;
        int homes = 0;
        for (auto& [id, o] : tracked_)
            if (o.home && !viewed(o)) {
                ++homes;
                if (!oldest || o.home_used < oldest->home_used) oldest = &o;
            }
        if (homes <= ss_.homes || !oldest) break;
        retire(std::move(oldest->home));
    }
}

void bts_session::keep(Tracked& t, std::shared_ptr<Engine> engine, bool usable) {
    if (usable && keeps_states(t) && engine->snapshots() && engine->key() == load_key(project_->record(t.record)))
        to_home(t, std::move(engine));
    else
        retire(std::move(engine));
}

// A check found a run that continued from a snapshot wrong (or the engine's own check did): the record keeps no more
// snapshots in this session, and the caller replays it from frame 0.
void bts_session::snapshot_fault(Tracked& t, int64_t frame, const std::string& text) {
    bts_trace& tr = *t.trace;
    ++tr.determinism_errors;
    if (tr.first_mismatch < 0 || frame < tr.first_mismatch) tr.first_mismatch = frame;
    notify(BTS_NOTICE_DETERMINISM, t.record, frame, 1, 1, text + "; snapshots are off for this record from now on");
    t.ss_fault = true;
    t.restored_version = 0;
    retire(std::move(t.home));
}

// The trace from `frame` on cannot be trusted: it is stale, and a wanted record is played again (from frame 0 once its
// snapshots are off), its run checking the frames before `frame`.
void bts_session::replay_from(Tracked& t, int64_t frame) {
    bts_trace& tr = *t.trace;
    if (frame < tr.valid) {
        tr.invalidate(frame);
        notify(BTS_NOTICE_INVALIDATED, t.record, frame);
    }
    tr.state = BTS_TRACE_STALE;
    if (t.wanted) {
        t.need_run = true;
        t.due = Clock::now();
    }
}

void bts_session::set_running(Tracked& t) {
    t.caught_up = false;
    if (t.run->quiet) return;
    const Record& r = project_->record(t.record);
    t.trace->state = BTS_TRACE_RUNNING;
    t.trace->version = r.version;
    t.trace->level = r.level;
    t.trace->level_data = level(r.level, r.map.hash);
    t.trace->error.clear();
}

void bts_session::begin_run(Tracked& t, std::shared_ptr<Engine> engine, int64_t first, int64_t check_limit, bool shows) {
    const Record& r = project_->record(t.record);
    Run run;
    run.id = next_run_id_++;
    run.version = r.version;
    run.check_limit = check_limit;
    run.live = t.flags & BTS_SIM_LIVE;
    run.flags = run_flags(t.flags);
    if (first > 0) {
        // The run continues from the snapshot of frame `first`: the frames up to check_limit and their events are
        // checked against the cache (docs/snapshots.md, "Checks").
        run.restored_from = run.played = first;
        for (const auto& e : t.trace->events)
            if (e.ev.frame >= first && e.ev.frame < check_limit) run.expect.push_back(e);
    }
    run.shows = shows;
    run.quiet = shows || complete(t);
    // The last tick's events of a run that was stopped there come again.
    if (!run.quiet && std::erase_if(t.trace->events, [&](const auto& e) { return e.ev.frame >= check_limit; }))
        ++t.trace->generation;
    if (bts_view_header* h = view_block(*engine)) {
        run.drawn = std::atomic_ref(h->published).load(std::memory_order_acquire);
        std::atomic_ref(h->target).store(viewed(t) ? t.want : -1, std::memory_order_release);
    }
    if (shows) {
        run.released = t.want + 1;
        engine->start_run(run.id, run.flags | BTS_RUN_WAIT_FOR_INPUT,
                          std::vector<bts_frame>(r.frames.begin(), r.frames.begin() + run.released));
    } else {
        engine->start_run(run.id, run.flags, r.frames);
    }
    run.engine = std::move(engine);
    t.run = std::move(run);
    set_running(t);
    if (t.run->quiet) return;
    if (!std::exchange(t.resumes, false)) notify(BTS_NOTICE_RUN_STARTED, t.record, first, 0, static_cast<int32_t>(t.run->id));
}

// The answer to a restore of a run that is still wanted (not discarded).
void bts_session::restored(Tracked& t, const RestoreResult& rr) {
    Run& run = *t.run;
    run.restoring = false;
    const Record& r = project_->record(t.record);
    std::shared_ptr<Engine> engine = std::move(run.engine);
    const int64_t v = run.frame_max;
    const bool shows = run.shows, quiet = run.quiet;
    const bool user_cancel = run.ending || (shows && !picture_possible(t, rr.frame));  // (or the view moved on)
    t.run.reset();
    if (rr.outcome == RestoreResult::Outcome::ok) {
        ++t.restores;
        t.last_restore_frame = rr.frame;
        t.last_restore_ms = rr.restore_us / 1000.0;
        if (user_cancel) {
            // Cancelled while the restore was under way: the engine stays home, no run starts.
            bts_trace& tr = *t.trace;
            if (!quiet)
                tr.state = tr.version == r.version && tr.valid == static_cast<int64_t>(r.frames.size()) ? BTS_TRACE_COMPLETE
                                                                                                       : BTS_TRACE_CANCELLED;
            to_home(t, std::move(engine));
            return;
        }
        if (!quiet && !t.resumes)
            notify(BTS_NOTICE_RESTORED, t.record, rr.frame, 0, static_cast<int32_t>(std::min<uint32_t>(rr.restore_us, INT32_MAX)));
        begin_run(t, std::move(engine), rr.frame, v, shows);
        return;
    }
    // Refused, lost, no answer: the engine goes, and the record is played again from frame 0 on a fresh engine.
    const int32_t code = rr.outcome == RestoreResult::Outcome::refused ? BTS_RESTORE_FAILURE_REFUSED
                         : rr.outcome == RestoreResult::Outcome::lost  ? BTS_RESTORE_FAILURE_LOST
                                                                       : BTS_RESTORE_FAILURE_NO_ANSWER;
    ++t.refusals;
    t.last_refusal = rr.reason;
    notify(BTS_NOTICE_RESTORE_REFUSED, t.record, v, 0, code, rr.reason);
    if (engine->pictures) t.apart = true;
    retire(std::move(engine));
    // A lost restore is the engine's own check (or the restore itself) failing: the record's snapshots go off.
    if (rr.outcome == RestoreResult::Outcome::lost) snapshot_fault(t, v, failure_text(rr.outcome) + rr.reason);
    if (quiet) return;  // (the trace, if it still needs a run, has it due)
    if (user_cancel) {
        t.trace->state = BTS_TRACE_CANCELLED;
        return;
    }
    start(t);
}

// The output of a run an edit cancelled (or of a restore an edit overtook): nothing of it is merged. When it has ended
// (or the restore answered), its engine becomes the record's home again if it can still restore.
void bts_session::merge_discarded(Tracked& t, EngineOutput& out) {
    Run& run = *t.run;
    bool ended = false, usable = false;
    if (out.restored) {
        run.restoring = false;
        ended = true;
        usable = out.restored->outcome == RestoreResult::Outcome::ok;
        if (out.restored->outcome == RestoreResult::Outcome::lost) snapshot_fault(t, run.frame_max, failure_text(out.restored->outcome) + out.restored->reason);
    } else if (out.done && !run.restoring) {
        ended = true;
        usable = out.done_msg.end_reason != BTS_END_ERROR;
    }
    if (!ended) return;
    std::shared_ptr<Engine> engine = std::move(run.engine);
    t.run.reset();
    keep(t, std::move(engine), usable);
}

// ---------------------------------------------------------------------------------------------------------------------
// One engine with the Game View (docs/core.md "One engine")

bool bts_session::complete(const Tracked& t) const {
    return t.trace->state == BTS_TRACE_COMPLETE && t.trace->version == project_->record(t.record).version;
}

bool bts_session::viewed(const Tracked& t) const {
    return t.unseen < kUnseen && t.wanted && !t.apart && keeps_states(t) && !(t.flags & BTS_SIM_LIVE);
}

bool bts_session::draws(const Tracked& t, const Engine* e) {
    return e && e->pictures && e->pictures->size() == t.block_size;
}

// The view's engine also plays a record whose trace another engine made: it needs the snapshots.
bool bts_session::due(const Tracked& t) const {
    if (!t.wanted || t.run) return false;
    if (t.need_run) return t.due <= Clock::now();
    return viewed(t) && complete(t) && !(draws(t, t.home.get()) && t.home->whole);
}

// The view's frame has a trace, and the snapshot of frame s is before it.
bool bts_session::picture_possible(const Tracked& t, int64_t s) { return s >= 0 && s <= t.want && t.want < t.trace->valid; }

bool bts_session::picture_due(const Tracked& t) const {
    return t.behind && !t.run && viewed(t) && draws(t, t.home.get()) && picture_possible(t, t.home->snapshot_before(t.want));
}

bool bts_session::share(int32_t record, int64_t want, size_t block_size) {
    auto it = tracked_.find(record);
    if (it == tracked_.end()) return false;
    Tracked& t = it->second;
    t.unseen = 0;
    t.want = want;
    t.block_size = block_size;
    t.home_used = Clock::now();
    if (!viewed(t)) return false;
    const Engine* e = holder(t);
    if (draws(t, e) && !(t.run && (t.run->ending || t.run->restoring)))
        std::atomic_ref(view_block(*e)->target).store(want, std::memory_order_release);
    return true;
}

bool bts_session::needs_engine(int32_t record) const {
    const Tracked& t = tracked_.at(record);
    return viewed(t) && due(t) && !draws(t, t.home.get());
}

void bts_session::run_on(int32_t record, std::shared_ptr<Engine> engine) {
    Tracked& t = tracked_.at(record);
    retire(std::move(t.home));
    t.need_run = false;
    begin_run(t, std::move(engine), 0, t.trace->valid, false);
}

bts_session::Drawing bts_session::drawing(int32_t record) const {
    const Tracked& t = tracked_.at(record);
    if (!draws(t, holder(t)) || (t.run && (t.run->ending || t.run->restoring))) return {};
    if (!t.run) return {t.home, false, complete(t) && t.home->whole, 0};
    return {t.run->engine, true, t.run->shows && complete(t) && t.run->engine->whole, t.run->drawn};
}

void bts_session::stop(Tracked& t) {
    if (t.run->ending || t.run->restoring) return;
    t.run->ending = t.run->yields = true;
    t.run->engine->cancel();
}

void bts_session::show(int32_t record, bool behind, bool holds, bool follows) {
    Tracked& t = tracked_.at(record);
    t.behind = behind;
    t.follows = follows;
    if (!t.run) return;
    Run& run = *t.run;
    if (behind || (run.shows && t.need_run && (t.want >= t.trace->valid || !(holds || follows)))) return stop(t);
    if (!run.shows || t.want < run.released || t.want >= t.trace->valid) return;
    const auto& frames = project_->record(record).frames;
    if (run.engine->write_ahead(run.released, frames.data(), run.released, t.want + 1) == Engine::Ahead::Written)
        run.released = t.want + 1;
}

std::shared_ptr<Engine> bts_session::split(int32_t record, int64_t& released, int64_t& played) {
    Tracked& t = tracked_.at(record);
    if (!t.need_run || !t.follows || !t.run || !t.run->shows || t.run->ending || t.run->restoring) return nullptr;
    released = t.run->released, played = t.run->played;
    std::shared_ptr<Engine> engine = std::move(t.run->engine);
    t.run.reset();
    return engine;
}

// ---------------------------------------------------------------------------------------------------------------------
// Edits

void bts_session::record_changed(int32_t record, int64_t first, int64_t old_count, int64_t new_count) {
    auto it = tracked_.find(record);
    if (it == tracked_.end()) return;
    Tracked& t = it->second;
    const Record& r = project_->record(record);
    last_edited_ = record;
    // The idle engine: its snapshots past the edit go. One loaded with another level or other options cannot serve.
    if (t.home && t.home->key() != load_key(r)) retire(std::move(t.home));
    if (t.home) t.home->input_changed(first);
    // The re-check from frame 0 plays an older version: an edit cancels it.
    if (recheck_ && recheck_->record == record) drop_recheck(false);
    t.check = BTS_SNAPSHOT_CHECK_NONE;
    t.check_forced = false;
    t.restored_version = 0;
    t.resumes = false;
    // A run whose level, ball order or quirks changed cannot follow (set_load_key, set_quirk). Nor can one whose
    // engine holds snapshots past the edit, from an earlier pass: they have to go first.
    if (t.run && !t.run->ending && !t.run->restoring && !t.run->quiet && t.run->engine->key() == load_key(r) &&
        !t.run->engine->holds_after(first) &&
        t.run->engine->write_ahead(first, r.frames.data(), old_count, new_count) == Engine::Ahead::Written) {
        // Ahead of the playhead: the running engine plays the edited frames, nothing restarts. Cached frames from
        // `first` on are stale all the same, and the run takes them instead of checking them.
        t.run->version = r.version;
        t.run->check_limit = std::min(t.run->check_limit, first);
        std::erase_if(t.run->expect, [&](const bts_trace::Event& e) { return e.ev.frame >= first; });
        t.run->expect_next = std::min(t.run->expect_next, t.run->expect.size());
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
        // An engine that keeps the record's states is cancelled and waited for, and stays its home; any other goes.
        Run& run = *t.run;
        if (keeps_states(t) && run.engine->snapshots() && run.engine->key() == load_key(r)) {
            run.engine->input_changed(first);
            if (run.shows && t.follows && !run.ending && !run.restoring && first >= run.released) {
                // Playback before the edit goes on (split).
            } else if (!run.discard) {
                run.discard = run.ending = true;
                if (!run.restoring) run.engine->cancel();
            }
        } else {
            retire(std::move(run.engine));
            t.run.reset();
        }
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
    retire(std::move(it->second.home));
    if (recheck_ && recheck_->record == record) drop_recheck(false);
    tracked_.erase(it);
}

// ---------------------------------------------------------------------------------------------------------------------
// Merging engine output

void bts_session::take_level(EngineOutput& out, const bts::LoadKey& key) {
    for (auto& [lvl, text] : out.logs) notify(BTS_NOTICE_LOG, 0, 0, 0, lvl, std::move(text));
    out.logs.clear();
    for (const auto& p : out.pieces) pieces_.add(p);
    out.pieces.clear();
    if (!out.has_level) return;
    try {
        auto lv = bts::parse_level(out.level_blob.data(), out.level_blob.size());
        int32_t n = lv->level;
        const std::pair<int32_t, std::string> lk{n, key.map_hash};
        if (levels_.count(lk)) return;
        levels_[lk] = std::move(lv);
        for (auto& [id, t] : tracked_)
            if (t.trace->level == n && project_->record(id).map.hash == key.map_hash)
                t.trace->level_data = levels_[lk].get(), ++t.trace->generation;
        notify(BTS_NOTICE_LEVEL, 0, 0, 0, n);
    } catch (const bts::Error& e) {
        notify(BTS_NOTICE_LOG, 0, 0, 0, 3, std::string("level blob rejected: ") + e.what());
    }
}

void bts_session::merge(Tracked& t) {
    Run& run = *t.run;
    EngineOutput out = run.engine->take();
    take_level(out, run.engine->key());  // also for a discarded run: the level blob comes only once
    if (run.discard) return merge_discarded(t, out);
    if (run.restoring) {
        if (out.restored) restored(t, *out.restored);
        return;
    }
    bts_trace& tr = *t.trace;
    if (std::string b = run.engine->build(); !b.empty()) tr.engine_build = b;
    const bool from_state = run.restored_from >= 0;

    int64_t n = static_cast<int64_t>(out.records.size());
    for (int64_t i = 0; i < n; ++i) {
        int64_t f = out.first_frame + i;
        const bts_trace_record& rec = out.records[size_t(i)];
        if (f < run.check_limit && f < tr.count) {
            // Re-simulated frames before the edit point must equal the cache (design 8.3).
            std::string field = tr.differs(f, rec);
            if (field.empty()) continue;
            if (from_state) {
                // A run that continued from a snapshot and differs: it cannot be trusted (check 1).
                if (i) {
                    tr.advance_valid(f);
                    notify(BTS_NOTICE_TRACE, t.record, out.first_frame, i);
                }
                snapshot_fault(t, f, "frame " + std::to_string(f) + " after the snapshot of frame " +
                                          std::to_string(run.restored_from) + ": " + field +
                                          " differs from the cached trace");
                retire(std::move(run.engine));
                t.run.reset();
                replay_from(t, f);
                return;
            }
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
        if (!run.quiet) notify(BTS_NOTICE_TRACE, t.record, out.first_frame, n);
    }

    // A restored run's events below the edit point are checked in order against the cache's (check 1).
    std::string event_fault;
    int64_t event_fault_frame = -1;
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
        if (run.quiet && ev.frame >= run.check_limit) continue;  // (the last tick's: the trace has them)
        if (ev.frame < run.check_limit) {  // the cache already has the events before the edit point
            if (from_state && event_fault.empty()) {
                if (run.expect_next >= run.expect.size())
                    event_fault = "an event of kind " + std::to_string(ev.kind) + " at frame " + std::to_string(ev.frame) +
                                  " is not in the cached trace";
                else
                    event_fault = event_differs(ev, text, run.expect[run.expect_next++]);
                if (!event_fault.empty()) event_fault_frame = ev.frame;
            }
            continue;
        }
        if (ev.kind == BTS_EV_WARNING) notify(BTS_NOTICE_LOG, t.record, ev.frame, 0, 2, text);
        tr.add_event(ev, std::move(text));
    }
    // Once the run has played past the edit point every cached event before it must have come again. The engine
    // publishes a frame's record before that frame's events, so a batch that ends with the record of the frame before
    // the edit point may not hold its events yet: decide on DONE, or once a later record shows they were published.
    const int64_t played = out.done ? out.done_msg.frames_played : out.first_frame + n;
    run.played = std::max(run.played, played);
    const bool past_edit = out.done ? played >= run.check_limit : played > run.check_limit;
    if (from_state && event_fault.empty() && !run.events_checked && past_edit) {
        run.events_checked = true;
        if (run.expect_next < run.expect.size()) {
            const bts_trace::Event& missing = run.expect[run.expect_next];
            event_fault_frame = missing.ev.frame;
            event_fault = "the event of kind " + std::to_string(missing.ev.kind) + " at frame " +
                          std::to_string(missing.ev.frame) + " did not come again";
        }
    }
    if (!event_fault.empty()) {
        const int64_t from = run.restored_from;
        snapshot_fault(t, event_fault_frame, "after the snapshot of frame " + std::to_string(from) + ": " + event_fault);
        retire(std::move(run.engine));
        t.run.reset();
        replay_from(t, from);
        return;
    }

    if (out.caught_up && !run.quiet) {
        t.caught_up = true;
        notify(BTS_NOTICE_CAUGHT_UP, t.record, tr.count);
    }
    if (out.done) finish_run(t, out.done_msg, out.error);
}

void bts_session::finish_run(Tracked& t, const bts_msg_done& d, const std::string& error) {
    bts_trace& tr = *t.trace;
    const Record& r = project_->record(t.record);
    bool current = t.run->version == r.version;
    std::shared_ptr<Engine> engine = std::move(t.run->engine);
    const bool quiet = t.run->quiet, shows = t.run->shows, drew = engine->pictures != nullptr;
    if (d.end_reason == BTS_END_ERROR && drew) {
        // Perhaps only the drawing fails: from now on a headless engine makes the trace, and the view has its own.
        t.apart = true;
        notify(BTS_NOTICE_LOG, t.record, 0, 0, 2, "the Game View and the simulation have an engine each from now on: " +
                                                      (error.empty() ? std::string(d.error) : error));
        t.run.reset();
        retire(std::move(engine));
        if (!quiet) replay_from(t, tr.valid);
        return;
    }
    if (shows || (d.end_reason == BTS_END_CANCELLED && (quiet || t.run->yields))) {
        if (!quiet) {  // the rest is played after the picture
            t.need_run = t.resumes = t.wanted;
            t.due = Clock::now();
            if (!t.wanted) tr.state = BTS_TRACE_CANCELLED;
        }
        t.run.reset();
        return keep(t, std::move(engine), d.end_reason != BTS_END_ERROR);
    }
    int64_t frames = static_cast<int64_t>(r.frames.size());
    const int64_t from_state = t.run->restored_from;
    // A run that continued from a snapshot reports the TraceHash of the whole run from frame 0; the cache's frames
    // before the state and the run's after it must give the same (check 3).
    bool hash_fault = false;
    if (from_state >= 0 && d.end_reason != BTS_END_ERROR && d.frames_played > 0 && tr.valid >= d.frames_played &&
        tr.count >= d.frames_played)
        hash_fault = trace_hash(tr, d.frames_played) != d.trace_hash;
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
    if (!quiet) notify(BTS_NOTICE_RUN_FINISHED, t.record, d.frames_played, 0, d.end_reason, tr.error);
    t.run.reset();
    if (hash_fault) {
        snapshot_fault(t, from_state, "the run that continued from the snapshot of frame " + std::to_string(from_state) +
                                           " ended with another TraceHash than its frames give");
        retire(std::move(engine));
        replay_from(t, from_state);
        return;
    }
    if (engine->loaded() && !engine->snapshots()) t.no_capability = true;
    // An engine that holds the record's states stays its home: after FINISH, GAMEOVER, the end of the input or a cancel,
    // not after an error.
    engine->whole = complete(t);
    keep(t, std::move(engine), d.end_reason != BTS_END_ERROR);
    // (a trace the render engine made is checked from frame 0 too: no second engine has played it)
    if ((from_state >= 0 || drew) && !quiet && complete(t)) t.restored_version = r.version;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scheduling

void bts_session::start(Tracked& t) {
    const Record& r = project_->record(t.record);
    const bool shows = picture_due(t);
    if (!shows) t.need_run = false;
    t.behind = false;
    const bts::LoadKey key = load_key(r);
    const int64_t need = input_need(r, t.flags);
    // The record's own engine goes back to its newest snapshot at or before the trace's valid frames and plays on.
    const int64_t v = t.trace->valid;
    std::shared_ptr<Engine> engine = std::move(t.home);
    if (engine && keeps_states(t) && engine->key() == key && engine->capacity() >= need && engine->restore(shows ? t.want : v, r.frames)) {
        Run run;
        run.shows = shows;
        run.quiet = shows || complete(t);
        run.version = r.version;
        run.check_limit = v;
        run.frame_max = v;
        run.live = t.flags & BTS_SIM_LIVE;
        run.restoring = true;
        run.engine = std::move(engine);
        t.run = std::move(run);
        set_running(t);
        return;
    }
    // Otherwise another engine replays the record from frame 0: everything still valid is simulated again and checked.
    retire(std::move(engine));
    if (viewed(t)) {  // the view gives an engine (run_on)
        t.need_run = !complete(t);
        return;
    }
    if (spare_ && spare_->idle() && spare_->key() == key && spare_->capacity() >= need) engine = std::move(spare_);
    else engine = launch(t);
    if (keeps_states(t)) engine->configure(ss_.interval_ms, ss_.budget_bytes);
    begin_run(t, std::move(engine), 0, v, false);
}

void bts_session::schedule() {
    std::vector<Tracked*> ready;
    int running = 0;
    bool ending = false;  // a cancelled or released run will give its engine back
    for (auto& [id, t] : tracked_) {
        if (picture_due(t)) start(t);
        if (t.run && !t.run->shows) ++running, ending = ending || t.run->ending;
        if (due(t) && !needs_engine(id)) ready.push_back(&t);
    }
    // The re-check from frame 0 runs at background priority: it gives its engine to any run that needs one.
    if (recheck_ && !ready.empty() && running + 1 >= pool_size_) drop_recheck(true);
    if (recheck_) ++running;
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
        if (!first && !viewed(*t)) first = t;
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
            spare_ = std::make_shared<Engine>(spec_, key, capacity, !levels_.count({r.level, r.map.hash}), signal_);
        }
    }
    // The re-check from frame 0 (check 4), one at a time: one asked for by bts_session_verify as soon as the pool has
    // room, otherwise a complete version that a restored run made, once the pool is idle.
    if (!ss_on_ || recheck_) return;
    bool waiting = false;
    for (auto& [id, t] : tracked_) waiting = waiting || (t.wanted && t.need_run);
    Tracked* pick = nullptr;
    for (auto& [id, t] : tracked_) {
        const Record& r = project_->record(t.record);
        if ((t.run && !t.run->shows) || !complete(t)) continue;
        if (t.check == BTS_SNAPSHOT_CHECK_PENDING && t.check_forced) {
            if (running < pool_size_) {
                pick = &t;
                break;
            }
            continue;
        }
        const bool due = t.check == BTS_SNAPSHOT_CHECK_PENDING ||
                         (t.check == BTS_SNAPSHOT_CHECK_NONE && t.restored_version == r.version && !t.ss_fault);
        if (due && running == 0 && !waiting && !pick) pick = &t;
    }
    if (pick) start_recheck(*pick);
}

void bts_session::start_recheck(Tracked& t) {
    const Record& r = project_->record(t.record);
    // A fresh engine that never gets a CONFIG: it keeps no snapshots and plays the version from frame 0.
    auto engine = std::make_shared<Engine>(spec_, load_key(r),
                                           std::max(static_cast<int64_t>(r.frames.size()) + kInputHeadroom, kMinCapacity),
                                           false, signal_);
    engine->start_run(next_run_id_++, run_flags(t.flags & ~uint32_t{BTS_SIM_LIVE}), r.frames);
    Recheck rc;
    rc.record = t.record;
    rc.version = r.version;
    rc.engine = std::move(engine);
    recheck_ = std::move(rc);
    t.check = BTS_SNAPSHOT_CHECK_PENDING;
}

// again: the check is wanted still (its engine went to a run); otherwise an edit or the record's removal cancelled it.
void bts_session::drop_recheck(bool again) {
    if (!recheck_) return;
    auto it = tracked_.find(recheck_->record);
    if (it != tracked_.end() && !again) {
        it->second.check = BTS_SNAPSHOT_CHECK_NONE;
        it->second.check_forced = false;
    }
    retire(std::move(recheck_->engine));
    recheck_.reset();
}

void bts_session::drain_recheck() {
    if (!recheck_) return;
    Recheck& rc = *recheck_;
    EngineOutput out = rc.engine->take();
    take_level(out, rc.engine->key());
    auto it = tracked_.find(rc.record);
    if (it == tracked_.end() || it->second.trace->version != rc.version) return drop_recheck(false);
    Tracked& t = it->second;
    const bts_trace& tr = *t.trace;
    std::string fault;
    int64_t fault_frame = -1;
    for (size_t i = 0; i < out.records.size() && fault.empty(); ++i) {
        const int64_t f = out.first_frame + int64_t(i);
        if (f >= tr.count) fault = "frame " + std::to_string(f) + " is past the end of the trace";
        else if (std::string field = tr.differs(f, out.records[i]); !field.empty())
            fault = "frame " + std::to_string(f) + ": " + field + " differs";
        if (!fault.empty()) fault_frame = f;
        rc.next_frame = f + 1;
    }
    for (size_t pos = 0; fault.empty() && pos + sizeof(bts_event) <= out.events.size();) {
        bts_event ev;
        std::memcpy(&ev, out.events.data() + pos, sizeof ev);
        if (ev.size < sizeof ev || ev.size % 8 || pos + ev.size > out.events.size() || sizeof ev + ev.text_length > ev.size)
            break;
        std::string text(reinterpret_cast<const char*>(out.events.data() + pos + sizeof ev), ev.text_length);
        pos += ev.size;
        if (rc.next_event >= tr.events.size())
            fault = "an event of kind " + std::to_string(ev.kind) + " at frame " + std::to_string(ev.frame) +
                    " is not in the trace";
        else
            fault = event_differs(ev, text, tr.events[rc.next_event++]);
        if (!fault.empty()) fault_frame = ev.frame;
    }
    if (fault.empty() && out.done) {
        const bts_msg_done& d = out.done_msg;
        if (d.end_reason == BTS_END_ERROR || d.end_reason == BTS_END_CANCELLED) {
            // The check could not be made (the engine failed); that is no fault of the snapshots.
            notify(BTS_NOTICE_LOG, t.record, 0, 0, 2,
                   "the check of the record from frame 0 could not run: " + (out.error.empty() ? std::string(d.error) : out.error));
            t.check = BTS_SNAPSHOT_CHECK_NONE;
            t.check_forced = false;
            t.restored_version = 0;  // not tried again for this version
            retire(std::move(rc.engine));
            recheck_.reset();
            return;
        }
        const bool end_equal = tr.end_reason == BTS_END_CANCELLED || d.end_reason == tr.end_reason;
        if (d.frames_played != tr.count) fault = "it played " + std::to_string(d.frames_played) + " frames, the trace has " + std::to_string(tr.count);
        else if (!end_equal) fault = "it ended for another reason";
        else if (d.finish_frame != tr.finish_frame) fault = "its LevelFinish frame differs";
        else if (std::memcmp(&d.sr_ms, &tr.sr_ms, sizeof d.sr_ms) != 0) fault = "its SR time differs";
        else if (d.trace_hash != tr.trace_hash) fault = "its TraceHash differs";
        else if (rc.next_event != tr.events.size()) fault = "an event of the trace did not come";
        if (!fault.empty()) fault_frame = std::max<int64_t>(t.last_restore_frame, 0);
        if (fault.empty()) {
            t.check = BTS_SNAPSHOT_CHECK_PASSED;
            t.check_forced = false;
            retire(std::move(rc.engine));
            recheck_.reset();
            return;
        }
    }
    if (fault.empty()) return;
    // The trace a restored run made differs from the record played from frame 0: the snapshots were wrong.
    retire(std::move(rc.engine));
    recheck_.reset();
    snapshot_fault(t, fault_frame, "the check from frame 0: " + fault);
    t.check = BTS_SNAPSHOT_CHECK_FAULT;
    t.check_forced = false;
    replay_from(t, std::min(fault_frame, t.trace->valid));
}

void bts_session::pump() {
    std::erase_if(graveyard_, [](const auto& e) { return e->worker_done(); });
    if (spare_) {
        EngineOutput out = spare_->take();
        take_level(out, spare_->key());
        if (!out.error.empty()) {
            notify(BTS_NOTICE_LOG, 0, 0, 0, 3, "spare engine failed: " + out.error);
            retire(std::move(spare_));
        }
    }
    for (auto& [id, t] : tracked_) {
        if (t.run) merge(t);
        if (t.run && t.run->shows && !viewed(t)) stop(t);
        if (t.home) {
            // An idle home engine: its log lines, and its death (found here, or at the next edit) without a notice.
            EngineOutput out = t.home->take();
            take_level(out, t.home->key());
            if (!out.error.empty() || t.home->worker_done()) retire(std::move(t.home));
        }
    }
    drain_recheck();
    schedule();
}

void bts_session::poll(bts_notice* out, int32_t max, int32_t* count) {
    for (auto& [id, t] : tracked_) t.unseen = std::min(t.unseen + 1, kUnseen);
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
        if (!t.run || t.run->shows) continue;
        ++running;
        ending = ending || t.run->ending;
        caught_up = caught_up || (t.run->live && t.caught_up && !t.run->ending);
    }
    // A caught-up live run the next poll's schedule() releases for queued work (none while a run is already ending).
    bool releasable = caught_up && !ending;
    for (const auto& [id, t] : tracked_) {
        if (!t.wanted || !t.need_run || t.run || needs_engine(id)) continue;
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

// ---------------------------------------------------------------------------------------------------------------------
// The C API's snapshot calls

void bts_session::snapshot_info(int32_t record, bts_snapshot_info& o) {
    o = bts_snapshot_info{};
    o.struct_size = sizeof o;
    o.oldest_frame = o.newest_frame = o.last_restore_frame = -1;
    o.last_restore_ms = -1;
    o.last_refusal = "";
    auto it = tracked_.find(record);
    if (it == tracked_.end()) return;
    Tracked& t = it->second;
    o.enabled = keeps_states(t);
    o.restores = t.restores;
    o.refusals = t.refusals;
    o.check = t.check;
    o.last_restore_frame = t.last_restore_frame;
    o.last_restore_ms = t.last_restore_ms;
    o.last_refusal = t.last_refusal.c_str();
    if (!o.enabled) return;
    const Engine* e = holder(t);
    if (!e) return;
    const std::vector<int64_t> frames = e->snapshot_frames();
    o.states = static_cast<int32_t>(frames.size());
    o.bytes = e->usage().total_bytes;
    if (!frames.empty()) o.oldest_frame = frames.front(), o.newest_frame = frames.back();
}

// What the next restore could choose from.
std::vector<int64_t> bts_session::snapshot_frames(int32_t record) {
    auto it = tracked_.find(record);
    if (it == tracked_.end() || !keeps_states(it->second)) return {};
    const Engine* e = holder(it->second);
    return e ? e->snapshot_frames() : std::vector<int64_t>{};
}

void bts_session::verify(int32_t record) {
    if (!ss_on_) bts::fail(BTS_E_UNSUPPORTED, "this session keeps no snapshots");
    const Record& r = project_->record(record);
    auto it = tracked_.find(record);
    if (it == tracked_.end() || it->second.trace->state != BTS_TRACE_COMPLETE || it->second.trace->version != r.version)
        bts::fail(BTS_E_NOT_READY, "record " + r.name + " has no complete trace of its current version");
    Tracked& t = it->second;
    if (recheck_ && recheck_->record == record) return;  // already being checked
    t.check = BTS_SNAPSHOT_CHECK_PENDING;
    t.check_forced = true;
    pump();
}

// ---------------------------------------------------------------------------------------------------------------------
// The C API's inspector calls

void bts_session::info(bts_session_info& o) {
    o = bts_session_info{};
    o.struct_size = sizeof o;
    o.backend = spec_.backend_flag == BTS_ENGINE_PHYS2002 ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
    o.pool_size = pool_size_;
    o.spare = keep_spare_;
    if (ss_on_) {
        o.snapshot_homes = ss_.homes;
        o.snapshot_interval_ms = static_cast<int32_t>(std::min<uint32_t>(ss_.interval_ms, INT32_MAX));
        o.snapshot_budget_bytes = ss_.budget_bytes;
        for (const auto& [id, t] : tracked_)
            if (const Engine* e = holder(t)) o.snapshot_bytes += e->usage().total_bytes, o.snapshot_count += static_cast<int32_t>(e->usage().count);
    }
    info_texts_ = {bts::path_to_utf8(spec_.exe), bts::path_to_utf8(spec_.game_root), bts::path_to_utf8(spec_.scratch_dir)};
    o.engine_path = info_texts_[0].c_str();
    o.game_root = info_texts_[1].c_str();
    o.scratch_dir = info_texts_[2].c_str();
}

void bts_session::engines(std::vector<bts_engine_state>& out) {
    out.clear();
    engine_builds_.clear();
    // frame: how far the run or the re-check has played; -1 for an engine that plays nothing.
    auto add = [&](Engine* e, int32_t role, int32_t record, int64_t frame) {
        if (!e) return;
        bts_engine_state s = bts::engine_state(*e, role);
        s.record = record;
        if (frame >= 0) s.frame = frame, s.frames = static_cast<int64_t>(project_->record(record).frames.size());
        engine_builds_.push_back(e->build());
        out.push_back(s);
    };
    for (auto& [id, t] : tracked_) {
        if (t.run) add(t.run->engine.get(), t.run->shows ? BTS_ENGINE_ROLE_VIEW : BTS_ENGINE_ROLE_RUN, id, t.run->played);
        add(t.home.get(), BTS_ENGINE_ROLE_HOME, id, -1);
    }
    if (recheck_) add(recheck_->engine.get(), BTS_ENGINE_ROLE_CHECK, recheck_->record, recheck_->next_frame);
    add(spare_.get(), BTS_ENGINE_ROLE_SPARE, 0, -1);
    for (auto& e : graveyard_) add(e.get(), BTS_ENGINE_ROLE_ENDING, 0, -1);
    for (size_t i = 0; i < out.size(); ++i) out[i].build = engine_builds_[i].c_str();
}
