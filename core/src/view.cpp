#include "view.hpp"

#include "session.hpp"
#include "trace.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

using namespace bts;

namespace {

template <class T>
std::atomic_ref<T> at(T& v) {
    return std::atomic_ref<T>(v);
}

uint64_t align64(uint64_t v) { return (v + 63) & ~uint64_t{63}; }

// A target this far past the engine's frame is a jump, not playback: a preview is shown while the engine gets there.
constexpr int64_t kFarAhead = 600;
// The engines of the view are paced by the view and a poser never finishes its frame: no stall kill (they are
// stopped by quit, BYE or their handle).
constexpr int kNoStall = 24 * 3600 * 1000;
constexpr int64_t kInputHeadroom = 16384;
// During playback the picture may lag the playhead by this many frames and still count as the current one (the engine
// draws the target it was given while the playhead moves on: 2-3 frames at 264 fps).
constexpr int64_t kFollowLag = 64;
// The most one poll adds to the stall clock (the GUI polls every UI frame, at least every 100 ms).
constexpr int kHangPollMs = 1000;
// The engine resets the physics clock before this frame (bts_msg_load.reset_frame: the core always sends the default,
// engine.cpp).
constexpr int64_t kClockReset = 1;
// The longest a restore of the exact engine (the cancel of its run, then the RESTORE's answer) may take before the view
// gives up on it and replays from the load; the view's hang timeout when that is shorter. The engine's own stall
// limit does not apply: the view's engines have none.
constexpr int kRestoreWaitMs = 10000;

// "bts-engine x87soft bts-render-ba5ba279-b4f7dde3" -> "ba5ba279": the BallanceMMO commit of a HELLO build string.
std::string commit_of(const std::string& build) {
    std::string id = build.substr(build.find_last_of(' ') + 1);
    size_t a = id.find('-'), b = a == std::string::npos ? a : id.find('-', a + 1);
    size_t c = b == std::string::npos ? b : id.find('-', b + 1);
    return c == std::string::npos ? "" : id.substr(b + 1, c - b - 1);
}

int64_t first_difference(const std::vector<bts_frame>& a, const std::vector<bts_frame>& b) {
    size_t n = std::min(a.size(), b.size()), i = 0;
    while (i < n && std::memcmp(&a[i], &b[i], sizeof(bts_frame)) == 0) ++i;
    return static_cast<int64_t>(i);
}

}  // namespace

bts_view::bts_view(ViewSpec spec) : spec_(std::move(spec)), signal_(std::make_shared<Signal>()) {
    spec_.engine.stall_timeout_ms = kNoStall;
    if (spec_.snapshot_interval_ms > 0 && spec_.snapshot_budget_bytes > 0 && !spec_.snapshot_dir.empty()) {
        store_ = &SnapStore::open(spec_.snapshot_dir, spec_.snapshot_budget_bytes);
        // the render engine and the game files; the picture size is part of what a render engine's state holds
        world_base_ = hash_file_identity(input_hash_start(), spec_.engine.exe);
        const uint64_t game = game_identity(spec_.engine.game_root);
        world_base_ = hash_mix(world_base_, &game, sizeof game);
        const int32_t size[] = {spec_.width, spec_.height};
        world_base_ = hash_mix(world_base_, size, sizeof size);
        for (const std::string& a : spec_.engine.extra_args) world_base_ = hash_text(world_base_, a);
    }
}

bts_view::~bts_view() {
    for (auto* p : {&exact_, &spare_, &poser_})
        if (*p) retire(std::move(*p));
    graveyard_.clear();  // each Engine's destructor joins its worker (BYE, then the handle after 3 s)
    // No engine writes any more: the record's states become its pack, then the loose files go.
    pack_current();
    if (store_)
        for (uint64_t w : worlds_) store_->release(w);
}

void bts_view::pack_current() {
    if (!store_ || frames_.empty() || !worlds_.count(world_of(key_))) return;
    const bool keep = !faulted_.count({project_, record_}) && !session_faulted_;
    store_->pack(world_of(key_), slot_, keep ? frames_ : std::vector<bts_frame>{});
}

uint32_t bts_view::run_flags() const {
    return BTS_RUN_WAIT_FOR_INPUT | BTS_RUN_STOP_AT_GAMEOVER | (spec_.past_finish ? 0u : BTS_RUN_STOP_AT_FINISH);
}

const std::vector<bts_trace_record>& bts_view::records() const {
    static const std::vector<bts_trace_record> none;
    return exact_ ? exact_->records : none;
}

void bts_view::engines(std::vector<bts_engine_state>& out) {
    out.clear();
    engine_builds_.clear();
    auto add = [&](ViewProc* p, int32_t role) {
        if (!p || !p->engine) return;
        bts_engine_state s = engine_state(*p->engine, role);
        if (role == BTS_ENGINE_ROLE_VIEW || role == BTS_ENGINE_ROLE_VIEW_PREVIEW) s.record = record_;
        if (role == BTS_ENGINE_ROLE_VIEW) s.frame = p->written - 1;  // the last frame its run has written; -1: none
        engine_builds_.push_back(p->engine->build());
        out.push_back(s);
    };
    add(exact_.get(), BTS_ENGINE_ROLE_VIEW);
    add(spare_.get(), BTS_ENGINE_ROLE_VIEW_SPARE);
    add(poser_.get(), BTS_ENGINE_ROLE_VIEW_PREVIEW);
    for (auto& p : graveyard_) add(p.get(), BTS_ENGINE_ROLE_ENDING);
    for (size_t i = 0; i < out.size(); ++i) out[i].build = engine_builds_[i].c_str();
}

std::unique_ptr<ViewProc> bts_view::launch() {
    auto p = std::make_unique<ViewProc>();
    const uint64_t pixels = uint64_t(spec_.width) * uint64_t(spec_.height) * 4;
    // the header, the ghost block (bts_view_ghosts.h), the probe block (bts_view_probe.h), the script block
    // (bts_view_script.h), then the picture slots
    const uint64_t first = align64(BTS_VIEW_SCRIPT_OFFSET + sizeof(bts_view_script_block)), slot = align64(pixels);
    const uint64_t total = first + slot * BTS_VIEW_SLOTS;
    p->mem = os::create_shared_memory(os::unique_name() + "-v", static_cast<size_t>(total));
    bts_view_header* h = p->h();
    std::memset(h, 0, sizeof *h);
    h->magic = BTS_VIEW_MAGIC;
    h->version = BTS_VIEW_VERSION;
    h->total_size = total;
    h->width = static_cast<uint32_t>(spec_.width);
    h->height = static_cast<uint32_t>(spec_.height);
    h->target = -1;
    h->engine_frame = -1;
    for (int i = 0; i < BTS_VIEW_SLOTS; ++i) h->slots[i].offset = first + slot * static_cast<uint64_t>(i);
    auto* gb = reinterpret_cast<bts_view_ghost_block*>(p->mem->data() + BTS_VIEW_GHOST_OFFSET);
    std::memset(gb, 0, sizeof *gb);
    gb->magic = BTS_VIEW_GHOST_MAGIC;
    gb->version = BTS_VIEW_GHOST_VERSION;
    write_ghosts(*p);
    bts_view_probe_block* pb = p->probe();
    std::memset(pb, 0, sizeof *pb);
    pb->magic = BTS_VIEW_PROBE_MAGIC;
    pb->version = BTS_VIEW_PROBE_VERSION;
    write_watch(*p);
    bts_view_script_block* sb = p->script();
    std::memset(sb, 0, offsetof(bts_view_script_block, states));  // (the rest is the engine's, zero as made)
    sb->magic = BTS_VIEW_SCRIPT_MAGIC;
    sb->version = BTS_VIEW_SCRIPT_VERSION;
    write_script_watch(*p);
    p->id = ++next_proc_;
    EngineSpec es = spec_.engine;
    es.extra_args.insert(es.extra_args.end(), {"--render", std::to_string(spec_.width) + "x" + std::to_string(spec_.height),
                                                "--view-shm", p->mem->name()});
    p->key = key_;
    p->engine = std::make_unique<Engine>(es, key_, static_cast<int64_t>(frames_.size()) + kInputHeadroom, false, signal_);
    // Sent once it has loaded; an engine without snapshots gets nothing and ends after its run as before.
    if (snapshots()) {
        const uint64_t w = world_of(key_);
        if (worlds_.insert(w).second) store_->hold(w);
        p->engine->configure(spec_.snapshot_interval_ms, store_->dir_of(w));
    }
    return p;
}

void bts_view::retire(std::unique_ptr<ViewProc> p) {
    if (!p) return;
    at(p->h()->quit).store(1);
    p->engine->retire();
    graveyard_.push_back(std::move(p));
}

void bts_view::make_poser(std::unique_ptr<ViewProc> p) {
    bts_view_header* h = p->h();
    at(h->target).store(-1);
    at(h->mode).store(BTS_VIEW_MODE_POSE, std::memory_order_release);
    // It turns at its next tick: one more frame if it waits at the end of its input.
    if (p->released >= static_cast<int64_t>(frames_.size()) ||
        p->engine->write_ahead(p->released, frames_.data(), p->released, p->released + 1) != Engine::Ahead::Written) {
        retire(std::move(p));
        return;
    }
    ++p->released;
    p->posing = true;
    poser_ = std::move(p);
}

void bts_view::note_event(const char* what, int64_t frame) {
    event_ = std::string(what) + " to frame " + std::to_string(frame) + (why_.empty() ? "" : ": " + why_);
    why_.clear();
    ++event_serial_;
}

void bts_view::start(int64_t frame) {
    target_at_ = Clock::now();
    if (exact_) {
        const bool poses = can_pose(*exact_);
        // Its records serve the previews while they are of this version (set_target keeps an older version's prefix).
        if (exact_->version == version_ && exact_->records.size() > pose_records_.size()) pose_records_ = exact_->records;
        if (poses) make_poser(std::move(exact_));
        else retire(std::move(exact_));
    }
    const bool spare = spare_ && spare_->engine->idle() && spare_->key == key_ &&
                       spare_->engine->capacity() >= static_cast<int64_t>(frames_.size());
    if (spare)
        exact_ = std::move(spare_);
    else
        exact_ = launch();
    retire(std::move(spare_));
    exact_->version = version_;
    checked_ = 0;
    want_preview_ = spec_.preview;
    progress_frame_ = -2;
    stalled_ = Clock::duration::zero();
    last_poll_ = Clock::now();
    note_event(spare ? "the spare render engine runs" : "a new render engine runs", frame);
    if (start_from_state(frame)) return;  // the answer's run goes to the target (advance_restore, run_from_state)
    at(exact_->h()->target).store(frame, std::memory_order_release);
    const int64_t n = frame + 1;
    exact_->engine->start_run(next_run_++, run_flags(),
                              std::vector<bts_frame>(frames_.begin(), frames_.begin() + n));
    exact_->run_given = true;
    exact_->released = n;
}

// An engine in the level with the ball in play can pose; one still at the start would show the spawn effect. Its
// frame's record decides (the last one it played).
bool bts_view::can_pose(ViewProc& p) const {
    if (!spec_.preview || poser_ || p.done || p.phase != ViewProc::Phase::run || p.records.empty()) return false;
    // Without snapshots the records end at the engine's frame (the last one taken), as before.
    size_t i = p.records.size() - 1;
    if (snapshots()) {
        const int64_t played = at(p.h()->engine_frame).load(std::memory_order_acquire);
        i = std::min(i, static_cast<size_t>(std::max<int64_t>(played, 0)));
    }
    return (p.records[i].flags & BTS_TF_INGAME) != 0;
}

// The newest state the engine holds at or before frame that a restore may use, or -1. Not after the records of this
// version (the run from the state appends to them), not after an edit since the last restore (stale_from: the
// restore's drop_after removes those states first). While the engine runs, the records it has played and the view has
// not taken yet count (they come before its DONE); once it stopped, only the records taken.
int64_t bts_view::restore_point(ViewProc& p, int64_t frame) const {
    if (!restores() || !p.engine->snapshots() || !p.error.empty() || p.dead || p.posing ||
        at(p.h()->failed).load() || p.end_reason == BTS_END_ERROR ||
        p.engine->capacity() < static_cast<int64_t>(frames_.size()))
        return -1;
    int64_t played = static_cast<int64_t>(p.records.size());
    if (p.phase == ViewProc::Phase::run && !p.done)
        played = std::max(played, std::min(at(p.h()->engine_frame).load(std::memory_order_acquire) + 1, p.cut));
    // the records known without playing them: a state among them takes them (take_known)
    if (p.version == version_) played = std::max(played, std::min(static_cast<int64_t>(known_.size()), p.cut));
    const int64_t limit = std::min(frame, played);
    int64_t best = -1;
    for (const auto& e : fitting())
        if (e.key.frame <= limit) best = e.key.frame;
    return best;
}

uint64_t bts_view::world_of(const LoadKey& key) const {
    uint64_t world = hash_mix(world_base_, &key.level, sizeof key.level);
    world = hash_text(world, key.ball_order);
    if (!key.map_hash.empty()) world = hash_text(world, "map:" + key.map_hash);   // a custom map is another world
    const int32_t q[] = {key.quirks.legacy_edit, key.quirks.reset_precision, key.quirks.orig_random,
                         key.quirks.extra_x87,   key.quirks.default_mat,     key.quirks.screen_modes, key.quirks.view_update};
    return hash_mix(world, q, sizeof q);
}

std::vector<SnapStore::Entry> bts_view::fitting() const {
    if (!store_) return {};
    return store_->fit(world_of(key_), frames_);
}

// The states the exact engine took become the store's, named by the record's input before them. One taken on frames
// an edit has since changed fits nothing: it goes.
void bts_view::adopt(ViewProc& p, const EngineOutput& out) {
    if (out.saved.empty() || !store_) return;
    const uint64_t world = world_of(p.key);   // the engine's own: its files are in that world's folder
    for (const EngineOutput::Saved& s : out.saved) {
        if (s.frame <= 0 || s.frame > p.cut || s.frame > static_cast<int64_t>(frames_.size())) {
            store_->discard(world, s.file);
            continue;
        }
        // the records since the state before it beside it, when the engine's records reach it (a later view rebuilds
        // its records from them: known_records)
        int64_t from = 0;
        for (const auto& e : store_->fit(world, frames_))
            if (e.key.frame < s.frame) from = e.key.frame;
        const bool traced = static_cast<int64_t>(p.records.size()) >= s.frame && p.version == version_;
        uint64_t h = input_hash_start(), from_input = h;
        for (int64_t f = 0; f < s.frame; ++f) {
            if (f == from) from_input = h;
            h = input_hash_add(h, frames_[static_cast<size_t>(f)]);
        }
        store_->adopt(s.file, SnapKey{world, s.frame, h}, s.bytes, traced ? from : -1, traced ? from_input : 0,
                      traced ? p.records.data() + from : nullptr);
    }
}

void bts_view::known_records(const std::vector<SnapStore::Entry>& fit, std::vector<bts_trace_record>& out) {
    out.clear();
    std::vector<bts_trace_record> part;
    for (const auto& e : fit) {   // ascending: each trace goes on from the state before it
        const int64_t have = static_cast<int64_t>(out.size());
        if (e.key.frame <= have) continue;
        if (e.trace_from < 0 || e.trace_from > have || !store_->trace(e, part)) break;  // a gap
        // (a trace that starts before `have` was joined from an earlier state's: the same records again)
        for (int64_t f = have; f < e.key.frame; ++f) out.push_back(part[static_cast<size_t>(f - e.trace_from)]);
    }
    if (pose_records_.size() > out.size()) out = pose_records_;
}

void bts_view::take_known(ViewProc& p, int64_t s) {
    if (static_cast<int64_t>(p.records.size()) >= s || static_cast<int64_t>(known_.size()) < s) return;
    p.records.insert(p.records.end(), known_.begin() + static_cast<std::ptrdiff_t>(p.records.size()),
                     known_.begin() + static_cast<std::ptrdiff_t>(s));
}

bool bts_view::start_from_state(int64_t frame) {
    if (std::exchange(replay_once_, false) || !restores()) return false;
    ViewProc& e = *exact_;
    const std::vector<SnapStore::Entry> fit = fitting();
    // The records known without playing them: a restore needs them up to its state, and a far seek forward inside
    // them restores too (restore_point).
    known_records(fit, known_);
    for (auto it = fit.rbegin(); it != fit.rend(); ++it) {
        if (it->key.frame <= 0 || it->key.frame > frame || it->key.frame > static_cast<int64_t>(known_.size())) continue;
        if (!e.engine->restore(it->file, it->key.frame, frames_)) return false;
        take_known(e, it->key.frame);
        e.written = it->key.frame;
        e.answer.reset();
        e.ask_max = frame;
        e.asked_version = version_;
        e.own_frame = 0;
        e.forward = false;
        e.asked_again = true;  // a refusal falls back to the load (the engine has nothing to go back to)
        e.phase = ViewProc::Phase::answer;
        waited_ = Clock::duration::zero();
        return true;
    }
    return false;
}

// Docs/snapshots.md 11. A seek back restores the exact engine in place when it has a state at or before the target
// (about 0.1 s; a new engine would first boot and load, about 1 s). Without one the target is replayed by a new
// engine (start: from a stored state when one fits), and the old one becomes the poser when it can pose.
void bts_view::seek(int64_t frame) {
    if (exact_ && exact_->phase == ViewProc::Phase::run && restore_point(*exact_, frame) >= 0)
        begin_restore();
    else
        start(frame);
}

// The target served is the one current when the RESTORE goes out (and again when its answer comes).
void bts_view::begin_restore() {
    ViewProc& e = *exact_;
    note_event("a restore from a snapshot", drawn_target());
    target_at_ = Clock::now();
    at(e.h()->target).store(-1, std::memory_order_release);  // the old run draws nothing more
    e.answer.reset();
    e.ask_max = Engine::kNoFrame;
    e.asked_again = false;
    waited_ = Clock::duration::zero();
    want_preview_ = spec_.preview;
    if (e.done) {
        e.phase = ViewProc::Phase::ask;  // its run ended (FINISH or GAMEOVER): it waits between runs
    } else {
        e.phase = ViewProc::Phase::cancel;
        e.engine->cancel();
    }
    advance_restore();
}

// Called after each drain of the exact engine. Every failure (no state, a refusal, a lost restore, a dead engine, the
// engine's own error) ends in fall_back(): a refused engine changed nothing but refuses every run until a restore
// succeeds, so it is retired, as the session does. The wait's limit is checked in poll.
void bts_view::advance_restore() {
    if (!exact_) return;
    ViewProc& e = *exact_;
    if (e.phase == ViewProc::Phase::cancel && !e.error.empty()) {
        why_ = "the engine failed before its restore: " + e.error;
        fall_back();  // it failed before its DONE came
        return;
    }
    if (e.phase == ViewProc::Phase::ask) {
        const int64_t max = std::min(drawn_target(), e.ask_max);
        const int64_t point = max < 0 ? -1 : restore_point(e, max);
        // The engine's frame: the next one it would play (its last played + 1). A state past it is a restore forward.
        const int64_t own = at(e.h()->engine_frame).load(std::memory_order_acquire) + 1;
        bool sent = false;
        for (const auto& s : fitting())
            if (point >= 0 && s.key.frame == point) sent = e.engine->restore(s.file, s.key.frame, frames_);
        if (!sent) {
            why_ = "no snapshot could be sent for the restore";
            fall_back();
            return;
        }
        take_known(e, point);
        e.asked_version = version_;
        e.own_frame = own;
        e.forward = point > own;
        e.ask_max = max;
        e.phase = ViewProc::Phase::answer;
        return;
    }
    if (e.phase != ViewProc::Phase::answer || !e.answer) return;
    const RestoreResult r = *e.answer;
    e.answer.reset();
    if (r.outcome == RestoreResult::Outcome::ok) {
        // The target moved back past the state, or an edit since the RESTORE went out made it stale (its drop_after
        // did not know the edit): ask again with what is known now.
        if (r.frame > drawn_target() || e.asked_version != version_ || r.frame > static_cast<int64_t>(e.records.size())) {
            e.phase = ViewProc::Phase::ask;
            e.ask_max = Engine::kNoFrame;
            advance_restore();
            return;
        }
        run_from_state(r.frame);
        return;
    }
    // A refused restore forward (the engine may refuse one, docs/snapshots.md 6.3) changed nothing; a restore at or
    // before the engine's own frame unlocks it, and the run from there plays forward to the target. Asked once.
    if (r.outcome == RestoreResult::Outcome::refused && e.forward && !e.asked_again && e.own_frame > 0) {
        e.asked_again = true;
        e.phase = ViewProc::Phase::ask;
        e.ask_max = e.own_frame;
        advance_restore();
        return;
    }
    why_ = std::string(r.outcome == RestoreResult::Outcome::refused ? "the restore was refused" : "the restore was lost") +
           (r.reason.empty() ? "" : " (" + r.reason + ")");
    fall_back();  // refused, lost, or no answer
}

// The engine is at state s (its view block's engine_frame is s - 1): a run from there to the target, drawing only it.
void bts_view::run_from_state(int64_t s) {
    ViewProc& e = *exact_;
    const int64_t t = drawn_target();
    bts_view_header* h = e.h();
    e.seen = at(h->published).load(std::memory_order_acquire);  // a picture of the run before is not this run's
    at(h->target).store(t, std::memory_order_release);
    const int64_t n = t + 1;
    e.engine->start_run(next_run_++, run_flags(),
                        std::vector<bts_frame>(frames_.begin(), frames_.begin() + n));
    e.phase = ViewProc::Phase::run;
    e.released = n;
    e.version = version_;
    e.cut = Engine::kNoFrame;
    e.written = s;
    e.first_state = std::min(e.first_state, s);
    e.done = false;
    e.end_reason = 0;
    checked_ = std::min(checked_, s);  // the records from s are written again: checked again
    progress_frame_ = -2;
    stalled_ = Clock::duration::zero();
    last_poll_ = Clock::now();
}

bool bts_view::restores() const {
    return snapshots() && !session_faulted_ && !faulted_.count({project_, record_});
}

// Fail closed for pictures: a render run that continued from a state and differs from the session's trace is not shown
// on. Its pictures and records from its first state on go, the record is never restored again in this view, and the
// target is replayed from the load (the replay is checked again from that state on).
void bts_view::restore_fault() {
    const int64_t from = exact_->first_state;
    why_ = "the run from a snapshot differs from the trace at frame " + std::to_string(mismatch_frame_) + " (" +
           mismatch_field_ + ")";
    faulted_.insert({project_, record_});
    for (auto it = cache_.lower_bound(from); it != cache_.end();) it = cache_.erase(it);
    if (shown_ && shown_->frame >= from) shown_.reset();
    if (preview_ && preview_->frame >= from) preview_.reset();
    if (pose_records_.size() > static_cast<size_t>(from)) pose_records_.resize(static_cast<size_t>(from));
    if (known_.size() > static_cast<size_t>(from)) known_.resize(static_cast<size_t>(from));
    mismatch_frame_ = -1;
    mismatch_field_.clear();
    checked_ = std::min(checked_, from);
    end_ = -1;  // found by the run that differed
    end_tried_ = false;
    retire(std::move(exact_));
    start(drawn_target());
}

void bts_view::fall_back() {
    const int64_t t = drawn_target();
    replay_once_ = true;  // the restore failed: the next engine plays from the load, not from another stored state
    if (exact_->version == version_ && exact_->records.size() > pose_records_.size()) pose_records_ = exact_->records;
    retire(std::move(exact_));
    start(t);
}

// An edit of the record (frames from keep changed) with snapshots: the exact engine stays. Its states after keep are
// stale from now on (the next RESTORE drops them), its records are cut at keep. A run that has not read frame keep
// gets the changed frames and goes on; otherwise the target is reached by a restore (or a replay). False: snapshots
// cannot serve, start() as without them.
bool bts_view::edit_in_place(int64_t keep) {
    ViewProc& e = *exact_;
    if (!restores() || !e.engine->snapshots() || !e.error.empty() || e.dead || e.posing || at(e.h()->failed).load() ||
        e.engine->capacity() < static_cast<int64_t>(frames_.size()))
        return false;
    if (static_cast<int64_t>(e.records.size()) > keep) e.records.resize(static_cast<size_t>(keep));
    e.written = std::min(e.written, keep);
    e.cut = std::min(e.cut, keep);
    if (e.phase != ViewProc::Phase::run) return true;  // the restore under way: its answer is checked against the edit
    const int64_t frame = drawn_target();
    const int64_t played = at(e.h()->engine_frame).load(std::memory_order_acquire);
    bool goes_on = !e.done && keep > played && static_cast<int64_t>(frames_.size()) >= e.released;
    if (goes_on && keep < e.released)
        goes_on = e.engine->write_ahead(keep, frames_.data(), e.released, e.released) == Engine::Ahead::Written;
    if (!goes_on) {
        why_ = "an edit before the engine's frame";
        seek(frame);
        return true;
    }
    e.version = version_;
    e.cut = Engine::kNoFrame;  // the run reads the edited frames from here on
    if (exact_picture(frame)) return true;  // its picture is from before the edit
    if (frame <= played) {
        why_ = "an edit, the target behind the engine";
        seek(frame);
        return true;
    }
    target_at_ = Clock::now();
    at(e.h()->target).store(frame, std::memory_order_release);
    release_to(frame);
    return true;
}

// Raises the exact engine's input to frame + 1 (the target was written first).
void bts_view::release_to(int64_t frame) {
    if (frame + 1 <= exact_->released) return;
    if (exact_->engine->write_ahead(exact_->released, frames_.data(), exact_->released, frame + 1) == Engine::Ahead::Written)
        exact_->released = frame + 1;
    else
        why_ = "its input could not be written ahead", start(frame);
}

// The run's last frame, once the exact engine of this version stopped at LevelFinish or GameOver. After LevelFinish
// the engine plays a few more ticks while the SR timer runs (the host's SR tail, at most 32 by default) and draws a
// target that falls among them, but those ticks have no trace record and could never be checked: their pictures go,
// and a target past the last record is past the end (PAST_END) like any other.
void bts_view::note_end() {
    if (end_ < 0 && exact_ && exact_->done && exact_->phase == ViewProc::Phase::run && exact_->error.empty() &&
        exact_->version == version_ &&
        !exact_->records.empty() && !at(exact_->h()->failed).load()) {
        end_ = static_cast<int64_t>(exact_->records.size()) - 1;
        cache_.erase(cache_.upper_bound(end_), cache_.end());
        if (shown_ && shown_->frame > end_) shown_.reset();
    }
}

int64_t bts_view::drawn_target() const { return end_ >= 0 && target_ > end_ ? end_ : target_; }

void bts_view::set_target(const Project& project, int32_t record, int64_t frame, uint32_t flags) {
    const Record& r = project.record(record);
    follow_ = (flags & BTS_VIEW_FOLLOW) != 0;
    if (r.frames.empty()) {
        target_ = -1;
        return;
    }
    frame = std::clamp<int64_t>(frame, 0, static_cast<int64_t>(r.frames.size()) - 1);
    LoadKey key{r.level, r.ball_order, r.quirks, r.map.path, r.map.hash};
    const bool same = &project == project_ && record == record_ && key == key_;
    // The frames too: another project opened at the same address can have a record with the same id and version.
    const bool changed = !same || r.version != version_ || r.frames.size() != frames_.size() ||
                         std::memcmp(r.frames.data(), frames_.data(), frames_.size() * sizeof(bts_frame)) != 0;
    if (changed) {
        // Another record, or this one changed: pictures and records past the first changed frame are refused.
        const int64_t keep = same ? first_difference(frames_, r.frames) : 0;
        if (exact_ && exact_->version == version_ && exact_->records.size() > pose_records_.size())
            pose_records_ = exact_->records;
        if (pose_records_.size() > static_cast<size_t>(keep)) pose_records_.resize(static_cast<size_t>(keep));
        if (known_.size() > static_cast<size_t>(keep)) known_.resize(static_cast<size_t>(keep));
        for (auto it = cache_.begin(); it != cache_.end();) it = it->first >= keep ? cache_.erase(it) : std::next(it);
        if (preview_ && preview_->frame >= keep) preview_.reset();
        if (shown_ && shown_->frame >= keep) shown_.reset();
        if (!same) {
            retire(std::move(exact_));  // their level, quirks or record are another's
            retire(std::move(poser_));
            pack_current();             // the record shown before keeps its states for later
        }
        project_ = &project;
        record_ = record;
        key_ = key;
        version_ = r.version;
        frames_ = r.frames;
        if (!same && snapshots()) {
            // what the store keeps of this record (its pack, from an earlier view or run) becomes loose files
            slot_ = record_slot(r);
            const uint64_t w = world_of(key_);
            if (worlds_.insert(w).second) store_->hold(w);
            store_->unpack_for(w, frames_);
        }
        end_ = -1;
        end_tried_ = false;
        failed_ = hung_ = false;
        message_.clear();
        mismatch_frame_ = -1;
        mismatch_field_.clear();
        target_ = frame;
        if (same && exact_ && edit_in_place(keep)) return;
        why_ = same ? "the record was edited" : "another record";
        start(frame);
        return;
    }
    if (frame == target_) return;
    target_ = frame;
    target_at_ = Clock::now();
    note_end();
    frame = drawn_target();  // past the run's end (LevelFinish or GameOver, once known): its last frame
    // A failed engine is tried again by the next move of the target: a hung one by any move (a retry fails again only
    // after another hang_ms), another failure by a seek, not by playback (it would start an engine per UI frame).
    if (failed_ && (hung_ || !follow_)) {
        failed_ = hung_ = false;
        message_.clear();
        retire(std::move(exact_));  // not the poser: its state is not trusted
        why_ = "the failed engine is tried again";
        start(frame);
        return;
    }
    if (failed_ || exact_picture(frame)) return;
    if (exact_ && exact_->phase != ViewProc::Phase::run) return;  // a restore under way: its run goes to the target
    if (redraw_here(frame)) return;
    if (!exact_ || exact_->done) {
        seek(frame);
        return;
    }
    const int64_t played = at(exact_->h()->engine_frame).load(std::memory_order_acquire);
    if (frame <= played) {
        why_ = "the target is behind the engine's frame " + std::to_string(played);
        seek(frame);  // behind the engine: a restore, or a replay from the load
        return;
    }
    // Far ahead inside the frames already played: a state more than kFarAhead frames on saves playing them.
    if (!follow_ && frame - played > kFarAhead && restore_point(*exact_, frame) > played + 1 + kFarAhead) {
        why_ = "far ahead of the engine";
        begin_restore();
        return;
    }
    at(exact_->h()->target).store(frame, std::memory_order_release);
    release_to(frame);
    if (!follow_ && frame - played > kFarAhead) want_preview_ = spec_.preview;
}

void bts_view::set_ghosts(const std::vector<bts_view_ghost>& ghosts) {
    const size_t n = std::min(ghosts.size(), size_t(BTS_VIEW_GHOSTS));
    if (ghosts_.size() == n && (n == 0 || std::memcmp(ghosts_.data(), ghosts.data(), n * sizeof(bts_view_ghost)) == 0)) return;
    ghosts_.assign(ghosts.begin(), ghosts.begin() + static_cast<std::ptrdiff_t>(n));
    extras_changed();
}

void bts_view::set_camera(const bts_view_camera& c) {
    if (std::memcmp(&c, &camera_, sizeof c) == 0) return;  // (no padding: seven 4-byte fields)
    camera_ = c;
    extras_changed();
}

// The ghosts or the camera changed: their serial (0: no ghost and the game's camera), written to every engine.
void bts_view::extras_changed() {
    uint64_t serial = 0;
    if (!ghosts_.empty() || camera_.mode != BTS_CAMERA_GAME) {
        serial = hash_mix(input_hash_start(), ghosts_.data(), ghosts_.size() * sizeof(bts_view_ghost));
        if (camera_.mode != BTS_CAMERA_GAME) serial = hash_mix(serial, &camera_, sizeof camera_);
        if (!serial) serial = 1;
    }
    // The watches too: their reports come with the pictures, so another set draws the target again.
    if (std::any_of(watch_.begin(), watch_.end(), [](uint32_t w) { return w != 0; })) {
        serial = hash_mix(serial ? serial : input_hash_start(), watch_.data(), sizeof watch_);
        if (!serial) serial = 1;
    }
    // and the scripts watched: their activity comes with the pictures too
    if (std::any_of(script_watch_.begin(), script_watch_.end(), [](uint32_t w) { return w != 0; })) {
        serial = hash_mix(serial ? serial : input_hash_start(), script_watch_.data(), sizeof script_watch_);
        if (!serial) serial = 1;
    }
    ghost_serial_ = serial;
    for (ViewProc* p : {exact_.get(), poser_.get(), spare_.get()})
        if (p) write_ghosts(*p);
    preview_.reset();  // posed with the ghosts or the camera before
}

void bts_view::set_watch(const std::vector<uint32_t>& objects) {
    std::array<uint32_t, BTS_VIEW_WATCHES> w{};
    size_t n = 0;
    for (uint32_t o : objects)
        if (o && n < w.size() && std::find(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(n), o) == w.begin() + static_cast<std::ptrdiff_t>(n))
            w[n++] = o;
    std::sort(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(n));  // the same set, the same serial
    if (w == watch_) return;
    watch_ = w;
    for (ViewProc* p : {exact_.get(), poser_.get(), spare_.get()})
        if (p) write_watch(*p);
    extras_changed();
}

void bts_view::write_watch(ViewProc& p) {
    bts_view_probe_block* pb = p.probe();
    at(pb->seq).fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    for (int k = 0; k < BTS_VIEW_WATCHES; ++k) at(pb->watch[k]).store(watch_[size_t(k)]);
    at(pb->seq).fetch_add(1, std::memory_order_release);
}

void bts_view::pick(int64_t frame, float x, float y) {
    pick_ = bts_view_pick_info{};
    pick_name_.clear();
    pick_message_.clear();
    pick_engine_ = 0;
    pick_.frame = frame;
    const ViewPicture* pic = exact_picture(frame);
    ViewProc* e = exact_.get();
    const bool reads = e && at(e->probe()->engine_reads).load(std::memory_order_acquire) != 0;
    if (!reads || !pic || e->phase != ViewProc::Phase::run || at(e->h()->engine_frame).load() != frame) {
        pick_.state = BTS_VIEW_PICK_FAILED;
        pick_message_ = !e ? "no render engine"
                        : !reads ? "this render engine cannot pick (an older engine)"
                        : "the picture of this frame is not the one the render engine stands at";
        return;
    }
    bts_view_probe_block* pb = e->probe();
    pb->pick_frame = frame;
    pb->pick_extras = pic->ghosts;
    pb->pick_x = x;
    pb->pick_y = y;
    pick_seq_ = at(pb->pick_seq).fetch_add(1, std::memory_order_acq_rel) + 1;
    pick_engine_ = e->id;
    pick_at_ = Clock::now();
    pick_.state = BTS_VIEW_PICK_PENDING;
}

void bts_view::pick_result(bts_view_pick_info& out) {
    if (pick_.state == BTS_VIEW_PICK_PENDING) {
        ViewProc* e = exact_.get();
        if (!e || e->id != pick_engine_ || !e->error.empty() || at(e->h()->failed).load()) {
            pick_.state = BTS_VIEW_PICK_FAILED;
            pick_message_ = "the render engine changed before it answered";
        } else if (at(e->probe()->pick_done).load(std::memory_order_acquire) != pick_seq_ &&
                   Clock::now() - pick_at_ > std::chrono::seconds(2)) {
            pick_.state = BTS_VIEW_PICK_FAILED;  // it no longer waits at the picture (it ended, or moved on)
            pick_message_ = "the render engine did not answer";
        } else if (bts_view_probe_block* pb = e->probe(); at(pb->pick_done).load(std::memory_order_acquire) == pick_seq_) {
            pick_.state = BTS_VIEW_PICK_DONE;
            pick_.kind = static_cast<int32_t>(pb->pick_kind);
            pick_.object = pb->pick_object;
            pick_name_.assign(pb->pick_name, strnlen(pb->pick_name, sizeof pb->pick_name));
        }
    }
    out = pick_;
    out.name = pick_name_.c_str();
    out.message = pick_message_.c_str();
}

void bts_view::set_script_watch(const std::vector<uint32_t>& scripts) {
    std::array<uint32_t, BTS_VIEW_SCRIPT_WATCHES> w{};
    size_t n = 0;
    for (uint32_t o : scripts)
        if (o && n < w.size() && std::find(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(n), o) == w.begin() + static_cast<std::ptrdiff_t>(n))
            w[n++] = o;
    std::sort(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(n));  // the same set, the same serial
    if (w == script_watch_) return;
    script_watch_ = w;
    for (ViewProc* p : {exact_.get(), poser_.get(), spare_.get()})
        if (p) write_script_watch(*p);
    extras_changed();
}

void bts_view::write_script_watch(ViewProc& p) {
    bts_view_script_block* sb = p.script();
    at(sb->seq).fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    for (int k = 0; k < BTS_VIEW_SCRIPT_WATCHES; ++k) at(sb->watch[k]).store(script_watch_[size_t(k)]);
    at(sb->seq).fetch_add(1, std::memory_order_release);
}

void bts_view::script_request(int32_t kind, uint32_t arg) {
    script_ = bts_view_script_answer{};
    script_text_.clear();
    script_message_.clear();
    script_engine_ = 0;
    script_.kind = kind;
    script_.arg = arg;
    script_.frame = -1;
    ViewProc* e = exact_.get();
    if (kind < BTS_SCRIPT_LIST || kind > BTS_SCRIPT_GRAPH) {
        script_.state = BTS_VIEW_SCRIPT_FAILED;
        script_message_ = "no such request";
        return;
    }
    if (!e || !at(e->script()->engine_reads).load(std::memory_order_acquire)) {
        script_.state = BTS_VIEW_SCRIPT_FAILED;
        script_message_ = !e ? "no render engine"
                          : !at(e->h()->attached).load(std::memory_order_acquire) ? "the render engine is starting"
                                                                                   : "this render engine cannot show scripts (an older engine)";
        return;
    }
    bts_view_script_block* sb = e->script();
    sb->req_kind = static_cast<uint32_t>(kind);
    sb->req_arg = arg;
    script_seq_ = at(sb->req_seq).fetch_add(1, std::memory_order_acq_rel) + 1;
    script_engine_ = e->id;
    script_at_ = Clock::now();
    script_.state = BTS_VIEW_SCRIPT_PENDING;
}

void bts_view::script_result(bts_view_script_answer& out) {
    if (script_.state == BTS_VIEW_SCRIPT_PENDING) {
        ViewProc* e = exact_.get();
        if (!e || e->id != script_engine_ || !e->error.empty() || at(e->h()->failed).load()) {
            script_.state = BTS_VIEW_SCRIPT_FAILED;
            script_message_ = "the render engine changed before it answered";
        } else if (bts_view_script_block* sb = e->script(); at(sb->done).load(std::memory_order_acquire) == script_seq_) {
            script_.state = BTS_VIEW_SCRIPT_DONE;
            script_.status = static_cast<int32_t>(sb->status);
            script_.frame = sb->answer_frame;
            const uint64_t n = std::min<uint64_t>(sb->answer_bytes, BTS_VIEW_SCRIPT_ANSWER_BYTES);
            script_text_.assign(sb->answer, static_cast<size_t>(n));
        } else if (Clock::now() - script_at_ > std::chrono::seconds(5)) {
            script_.state = BTS_VIEW_SCRIPT_FAILED;  // (it answers between ticks and while it waits: it is stuck)
            script_message_ = "the render engine did not answer";
        }
    }
    out = script_;
    out.text = script_text_.c_str();
    out.bytes = static_cast<int64_t>(script_text_.size());
    out.message = script_message_.c_str();
}

bool bts_view::script_state(bts_view_script_activity& out) const {
    // (a posed preview's world is another frame's: it has none)
    if (!shown_ || shown_->kind != BTS_VIEW_PIC_EXACT || !shown_->scripts) return false;
    const ViewPicture::Scripts& s = *shown_->scripts;
    out = bts_view_script_activity{};
    out.frame = s.frame;
    out.behavior_count = static_cast<uint32_t>(s.behaviors.size());
    out.link_count = static_cast<uint32_t>(s.links.size());
    out.behavior_total = s.behavior_total;
    out.link_total = s.link_total;
    out.value_bytes = static_cast<uint32_t>(s.values.size());
    out.values_cut = s.values_cut;
    out.behaviors = s.behaviors.data();
    out.links = s.links.data();
    out.values = s.values.data();
    return true;
}

bool bts_view::body(uint32_t object, bts_view_body& out) const {
    // (a posed preview's world is another frame's: its reports are empty)
    if (!shown_ || !object || shown_->kind != BTS_VIEW_PIC_EXACT) return false;
    for (const bts_view_body& b : shown_->bodies)
        if (b.object == object) {
            out = b;
            return true;
        }
    return false;
}

bool bts_view::shape(uint32_t object, const std::vector<float>*& points, const std::vector<uint16_t>*& triangles) {
    ViewProc* e = exact_.get();
    if (e && object && at(e->probe()->engine_reads).load(std::memory_order_acquire)) {
        for (bts_view_shape& s : e->probe()->shapes) {
            if (at(s.object).load() != object) continue;
            const uint64_t seq = at(s.seq).load(std::memory_order_acquire);
            if (seq & 1) break;
            const uint32_t np = std::min<uint32_t>(s.point_count, BTS_VIEW_SHAPE_POINTS),
                           nt = std::min<uint32_t>(s.triangle_count, BTS_VIEW_SHAPE_TRIANGLES);
            std::vector<float> pts(s.points, s.points + size_t(np) * 3);
            std::vector<uint16_t> tris(s.triangles, s.triangles + size_t(nt) * 3);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (at(s.seq).load() != seq || at(s.object).load() != object) break;
            if (std::any_of(tris.begin(), tris.end(), [&](uint16_t i) { return i >= np; })) break;
            if (shapes_.size() > 16) shapes_.clear();
            shapes_[object] = {std::move(pts), std::move(tris)};
            break;
        }
    }
    auto it = shapes_.find(object);
    if (it == shapes_.end()) return false;
    points = &it->second.first;
    triangles = &it->second.second;
    return true;
}

void bts_view::write_ghosts(ViewProc& p) {
    auto* gb = reinterpret_cast<bts_view_ghost_block*>(p.mem->data() + BTS_VIEW_GHOST_OFFSET);
    at(gb->seq).fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    gb->count = static_cast<uint32_t>(ghosts_.size());
    if (!ghosts_.empty()) std::memcpy(gb->ghosts, ghosts_.data(), ghosts_.size() * sizeof(bts_view_ghost));
    gb->camera = static_cast<uint32_t>(camera_.mode);
    gb->yaw = camera_.yaw, gb->pitch = camera_.pitch, gb->distance = camera_.distance;
    std::memcpy(gb->pos, camera_.pos, sizeof gb->pos);
    gb->serial = ghost_serial_;
    at(gb->seq).fetch_add(1, std::memory_order_release);
}

bool bts_view::redraw_here(int64_t frame) {
    if (!exact_ || frame < 0) return false;
    ViewProc& e = *exact_;
    if (e.phase != ViewProc::Phase::run || !e.error.empty() || e.dead || e.posing || at(e.h()->failed).load() ||
        !redraws(e) || at(e.h()->engine_frame).load(std::memory_order_acquire) != frame)
        return false;
    if (e.done ? e.end_reason == BTS_END_ERROR : e.released != frame + 1) return false;  // not standing there
    const auto now = Clock::now();
    if (redraw_frame_ != frame || redraw_serial_ != ghost_serial_) {
        redraw_frame_ = frame;
        redraw_serial_ = ghost_serial_;
        redraw_at_ = now;
    } else if (now - redraw_at_ > std::chrono::seconds(2)) {
        return false;  // no picture came: as without the redraw (a restore, or a replay)
    }
    at(e.h()->target).store(frame, std::memory_order_release);
    return true;
}

bool bts_view::redraws(ViewProc& p) const {
    auto* gb = reinterpret_cast<bts_view_ghost_block*>(p.mem->data() + BTS_VIEW_GHOST_OFFSET);
    return at(gb->engine_reads).load(std::memory_order_acquire) != 0;
}

void bts_view::drain(ViewProc& p) {
    EngineOutput o = p.engine->take();
    // A run cancelled for a restore still hands over the records it played (below an edit's frame); a run from a
    // state writes over the records from s.
    const size_t first = static_cast<size_t>(o.first_frame);
    size_t n = o.records.size();
    if (p.cut != Engine::kNoFrame) n = static_cast<size_t>(std::clamp<int64_t>(p.cut - o.first_frame, 0, static_cast<int64_t>(n)));
    if ((p.phase == ViewProc::Phase::run || p.phase == ViewProc::Phase::cancel) && n > 0 && first <= p.records.size()) {
        if (p.records.size() < first + n) p.records.resize(first + n);
        std::copy(o.records.begin(), o.records.begin() + static_cast<std::ptrdiff_t>(n),
                  p.records.begin() + static_cast<std::ptrdiff_t>(first));
        p.written = std::max(p.written, static_cast<int64_t>(first + n));
    }
    adopt(p, o);  // after the records: a state's trace beside it is taken from them
    const bool was_done = p.done;
    if (o.done) {
        p.end_reason = o.done_msg.end_reason;
        if (p.phase == ViewProc::Phase::cancel) {
            p.phase = ViewProc::Phase::ask;  // cancelled for a restore: no end of the record
        } else {
            p.done = true;
        }
    }
    if (!o.error.empty()) {
        // An engine that waits between runs (snapshots) and fails there: its picture stands, the next seek replays.
        if (snapshots() && was_done && !o.done && p.phase == ViewProc::Phase::run && p.end_reason != BTS_END_ERROR)
            p.dead = true;
        else p.error = o.error;
    }
    if (o.restored) p.answer = o.restored;
    if (!p.unlinked && at(p.h()->attached).load(std::memory_order_acquire)) {
        p.mem->unlink();
        p.unlinked = true;
    }
    at(p.h()->core_beat).store(++beat_);
}

bool bts_view::copy_picture(ViewProc& p, ViewPicture& out) {
    bts_view_header* h = p.h();
    const uint64_t n = at(h->published).load(std::memory_order_acquire);
    if (n == p.seen || n == 0) return false;
    bts_view_slot& s = h->slots[(n - 1) % BTS_VIEW_SLOTS];
    const uint64_t seq = at(s.seq).load(std::memory_order_acquire);
    if (seq & 1) return false;  // being written: the next poll
    out.frame = s.frame;
    out.kind = s.kind;
    out.width = static_cast<int>(s.width);
    out.height = static_cast<int>(s.height);
    out.render_ms = s.render_ms;
    // the ghosts it was drawn with; an engine that does not read the ghost block draws none, whatever is set
    out.ghosts = redraws(p) ? at(reinterpret_cast<bts_view_ghost_block*>(p.mem->data() + BTS_VIEW_GHOST_OFFSET)
                                     ->slot_serial[(n - 1) % BTS_VIEW_SLOTS]).load()
                            : ghost_serial_;
    const size_t bytes = size_t(out.width) * size_t(out.height) * 4;
    if (out.width != spec_.width || out.height != spec_.height || s.offset + bytes > h->total_size) return false;
    out.rgba.resize(bytes);
    std::memcpy(out.rgba.data(), p.mem->data() + s.offset, bytes);
    // the bodies the engine wrote with it (inside the slot's seq), when it reads the probe block
    if (at(p.probe()->engine_reads).load(std::memory_order_acquire))
        std::memcpy(out.bodies.data(), p.probe()->bodies[(n - 1) % BTS_VIEW_SLOTS], sizeof(bts_view_body) * BTS_VIEW_WATCHES);
    // and the scripts' activity, when scripts are watched and the engine reports them (only the entries stored)
    if (std::any_of(script_watch_.begin(), script_watch_.end(), [](uint32_t w) { return w != 0; }) &&
        at(p.script()->engine_reads).load(std::memory_order_acquire)) {
        const bts_view_script_state& in = p.script()->states[(n - 1) % BTS_VIEW_SLOTS];
        auto st = std::make_shared<ViewPicture::Scripts>();
        st->frame = in.frame;
        st->behavior_total = in.behavior_total;
        st->link_total = in.link_total;
        st->values_cut = in.values_cut;
        const uint32_t nb = std::min<uint32_t>(in.behavior_count, BTS_VIEW_SCRIPT_BEHAVIORS),
                       nl = std::min<uint32_t>(in.link_count, BTS_VIEW_SCRIPT_LINKS),
                       nv = std::min<uint32_t>(in.value_bytes, BTS_VIEW_SCRIPT_VALUE_BYTES);
        st->behaviors.assign(in.behaviors, in.behaviors + nb);
        st->links.assign(in.links, in.links + nl);
        st->values.assign(in.values, in.values + nv);
        out.scripts = std::move(st);
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    if (at(s.seq).load() != seq) return false;
    p.seen = n;
    return true;
}

const ViewPicture* bts_view::exact_picture(int64_t frame) const {
    auto it = cache_.find(frame);
    return it == cache_.end() || it->second->ghosts != ghost_serial_ ? nullptr : it->second.get();
}

// The engine's own reason when it gave one (the view block), else the core's error plus the engine log's last
// "render:" line.
std::string bts_view::failure_text(ViewProc& p) const {
    bts_view_header* h = p.h();
    if (at(h->failed).load()) {
        char text[sizeof h->error + 1] = {};
        std::memcpy(text, h->error, sizeof h->error);
        return text;
    }
    std::string text = p.error.empty() ? "the render engine stopped" : p.error;
    size_t at_log = text.find("(engine log: ");
    if (at_log != std::string::npos) {
        std::ifstream in(path_from_utf8(text.substr(at_log + 13, text.size() - at_log - 14)));
        std::string line, last, last_any;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("render:", 0) == 0) last = line;
            if (!line.empty()) last_any = line;
        }
        // An engine without the picture mode stops at --view-shm ("unknown arguments"): its last line says so.
        if (last.empty()) last = last_any;
        if (!last.empty()) text += "; " + last;
    }
    return text;
}

void bts_view::request_preview(bts_session* session) {
    const int64_t want = drawn_target();
    if (!want_preview_ || !poser_ || want < 0 || exact_picture(want)) return;
    bts_view_header* h = poser_->h();
    if (at(h->pose_done).load(std::memory_order_acquire) != at(h->pose_seq).load()) return;  // one at a time
    bts_trace_record r{};
    const size_t t = static_cast<size_t>(want);
    if (exact_ && t < exact_->records.size()) r = exact_->records[t];
    else if (t < pose_records_.size()) r = pose_records_[t];
    else if (t < known_.size()) r = known_[t];
    else {
        // The session's trace (a forward jump). Its camera_dir is the direction to the camera's target in every build
        // (protocol 3), the one Render() turns the camera to, so the record poses as it is.
        bts_trace* tr = session ? session->trace(record_) : nullptr;
        if (!tr || tr->version != version_ || want >= tr->valid) return;
        tr->get(want, &r);
        if (!(r.flags & BTS_TF_BALL)) return;
    }
    std::memcpy(&h->pose_record, &r, sizeof r);
    at(h->pose_seq).fetch_add(1, std::memory_order_release);
    want_preview_ = false;
}

// The render run against the session's trace of the same record version: every field, camera_dir included (since
// protocol 3 it does not depend on drawing), must be equal, frame by frame. The render engine is x87-soft: against a
// 2002 session the clock before its reset (ivp_time of the frames before kClockReset) differs by design and is left
// out (docs/engine.md 8.4: the only field that differs, on all 37 reference records); every other field is compared.
bool bts_view::check(bts_session* session) {
    // Another session, or none: the verdict was against another trace (another backend, perhaps).
    const uint64_t serial = session ? session->serial : 0;
    if (serial != checked_session_) {
        checked_session_ = serial;
        checked_ = 0;
        mismatch_frame_ = -1;
        mismatch_field_.clear();
    }
    bts_trace* tr = session && exact_ ? session->trace(record_) : nullptr;
    covered_ = 0;
    if (!tr || tr->version != version_ || exact_->version != version_) return false;
    if (checked_version_ != version_) checked_version_ = version_, checked_ = 0;
    if (mismatch_frame_ < 0 && !build_.empty() && !tr->engine_build.empty() &&
        commit_of(build_) != commit_of(tr->engine_build)) {
        mismatch_frame_ = 0;
        mismatch_field_ = "engine build (" + build_ + " / " + tr->engine_build + ")";
    }
    covered_ = tr->valid;
    static const int ivp_time = field_index("ivp_time");
    const bool phys2002 = session->backend_flag() == BTS_ENGINE_PHYS2002;
    const int64_t n = std::min({static_cast<int64_t>(exact_->records.size()), tr->valid, exact_->written});
    for (; checked_ < n && mismatch_frame_ < 0; ++checked_) {
        const int skip = phys2002 && checked_ < kClockReset ? ivp_time : -1;
        std::string field = tr->differs(checked_, exact_->records[static_cast<size_t>(checked_)], skip);
        if (!field.empty()) {
            mismatch_frame_ = checked_, mismatch_field_ = field;
            return checked_ >= exact_->first_state;  // in frames a restored run wrote
        }
    }
    return false;
}

void bts_view::poll(bts_session* session, bts_view_status* out) {
    session_faulted_ = session && project_ && session->snapshots_faulted(record_);
    for (auto it = graveyard_.begin(); it != graveyard_.end();) it = (*it)->engine->worker_done() ? graveyard_.erase(it) : std::next(it);
    if (spare_) drain(*spare_);
    if (poser_) {
        drain(*poser_);
        auto pic = std::make_shared<ViewPicture>();
        if (copy_picture(*poser_, *pic)) preview_ = pic;
        if (poser_->engine->worker_done() || at(poser_->h()->failed).load()) retire(std::move(poser_));
    }
    if (exact_) {
        drain(*exact_);
        advance_restore();  // may replace the exact engine (a failed restore replays from the load)
        if (exact_->phase != ViewProc::Phase::run) {
            // A restore that takes too long (a hung engine) is given up: the replay from the load serves the target.
            const auto now = Clock::now();
            waited_ += std::min<Clock::duration>(now - last_poll_, std::chrono::milliseconds(kHangPollMs));
            last_poll_ = now;
            if (waited_ > std::chrono::milliseconds(std::min(spec_.hang_ms, kRestoreWaitMs)))
                why_ = "the restore took too long", fall_back();
        }
        const bool restoring = exact_->phase != ViewProc::Phase::run;
        if (build_.empty()) build_ = exact_->engine->build();
        // engine_frame before the pictures: the engine publishes a frame's picture before it stores the frame.
        const int64_t played = at(exact_->h()->engine_frame).load(std::memory_order_acquire);
        auto pic = std::make_shared<ViewPicture>();
        if (!restoring && copy_picture(*exact_, *pic) && pic->kind == BTS_VIEW_PIC_EXACT && (end_ < 0 || pic->frame <= end_)) {
            if (pic->frame == drawn_target())
                last_seek_ms_ = std::chrono::duration<double, std::milli>(Clock::now() - target_at_).count();
            cache_[pic->frame] = pic;
            const int64_t want = drawn_target();
            while (static_cast<int>(cache_.size()) > std::max(spec_.cache, 1)) {
                auto drop = cache_.begin();  // the frame furthest from the target goes
                if (std::abs(std::prev(cache_.end())->first - want) > std::abs(drop->first - want)) drop = std::prev(cache_.end());
                cache_.erase(drop);
            }
        }
        const bool error = !restoring && (!exact_->error.empty() || at(exact_->h()->failed).load());
        if (error && !failed_) {
            failed_ = true;
            message_ = failure_text(*exact_);
        }
        // A hung exact engine (a driver or a display server that never returns): no new frame for hang_ms of polls
        // while it owes some. The clock runs only while frames are owed (an engine waiting at its target owes none, so
        // a pause of any length is not a stall), and a poll counts at most kHangPollMs (a view not polled - a hidden
        // tab, a suspended machine - gave the engine no chance to be seen moving). The poser is exempt (it never
        // finishes its frame).
        const auto now = Clock::now();
        const bool owed = !restoring && !exact_->done && exact_->released > played + 1;
        if (played != progress_frame_ || !owed) {
            progress_frame_ = played;
            stalled_ = Clock::duration::zero();
        } else {
            stalled_ += std::min<Clock::duration>(now - last_poll_, std::chrono::milliseconds(kHangPollMs));
        }
        last_poll_ = now;
        if (!failed_ && owed && stalled_ > std::chrono::milliseconds(spec_.hang_ms)) {
            failed_ = true;
            hung_ = true;
            message_ = "the render engine made no progress for " + std::to_string(spec_.hang_ms / 1000) +
                       " s (at frame " + std::to_string(played) + ")";
        }
        // The target passed without its picture (it was moved while the engine played it): replay to it.
        note_end();
        const int64_t want = drawn_target();
        if (restoring) {
        } else if (!failed_ && want >= 0 && !exact_picture(want) && redraw_here(want)) {
            // It stands at the target: it draws the frame again with the ghosts set now (bts_view_ghosts.h).
        } else if (!failed_ && want >= 0 && played >= want && !exact_picture(want) && !exact_->done) {
            why_ = "the engine passed the target (frame " + std::to_string(played) + ") without its picture";
            seek(want);
        } else if (!failed_ && exact_->done && end_ >= 0 && target_ > end_ && !exact_picture(end_) &&
                   (!end_tried_ || (ghost_serial_ != end_serial_ && cache_.count(end_)))) {
            // A target past the run's end, found when the run stopped there: to the run's last frame, once (and
            // again for other ghosts).
            end_tried_ = true;
            end_serial_ = ghost_serial_;
            why_ = "the run's last frame";
            seek(end_);
        } else if (!failed_ && exact_->done && want >= 0 && (end_ < 0 || want <= end_) && !exact_picture(want) &&
                   cache_.count(want) && ghost_serial_ != replay_serial_) {
            // The run has ended and the ghosts changed: the frame is drawn again (a restore, or a replay), once for
            // these ghosts.
            replay_serial_ = ghost_serial_;
            why_ = "the ghosts or the camera changed after the run's end";
            seek(want);
        }
    }
    request_preview(session);
    // A spare for the next restart, once the exact engine has delivered (it would compete with its boot).
    if (spec_.spare && !spare_ && exact_ && !failed_ && exact_picture(drawn_target()))
        spare_ = launch();
    if (exact_ && check(session)) restore_fault();

    // The picture to show: the target's exact one, its preview, or the last one shown.
    std::shared_ptr<ViewPicture> pick;
    uint32_t flags = 0;
    auto newest = cache_.upper_bound(target_);
    const int64_t want = drawn_target();
    if (target_ >= 0 && exact_picture(target_)) pick = cache_[target_], flags = BTS_VIEW_EXACT;
    else if (want != target_ && exact_picture(want))
        pick = cache_[want], flags = BTS_VIEW_EXACT | BTS_VIEW_OLD;  // past the run's end: its last frame
    else if (follow_ && newest != cache_.begin() && target_ - std::prev(newest)->first <= kFollowLag)
        pick = std::prev(newest)->second, flags = BTS_VIEW_EXACT;  // playback: the engine's newest, a few frames behind
    else if (preview_ && preview_->frame == want) pick = preview_, flags = BTS_VIEW_PREVIEW;
    else if (shown_) pick = shown_, flags = (shown_flags_ & (BTS_VIEW_EXACT | BTS_VIEW_PREVIEW)) | BTS_VIEW_OLD;
    if (pick && (flags & BTS_VIEW_EXACT)) {
        if (mismatch_frame_ >= 0 && pick->frame >= mismatch_frame_) flags |= BTS_VIEW_MISMATCH;
        else if (pick->frame >= covered_) flags |= BTS_VIEW_UNCHECKED;  // (its record may be a poll behind: compared then)
    }
    if (pick != shown_ || flags != shown_flags_) ++serial_;
    shown_ = pick;
    shown_flags_ = flags;

    bts_view_status s{};
    s.target = target_;
    s.engine_frame = exact_ ? at(exact_->h()->engine_frame).load() : -1;
    if (failed_) s.state = BTS_VIEW_FAILED;
    else if (!exact_ || target_ < 0) s.state = BTS_VIEW_IDLE;
    else if ((flags & BTS_VIEW_EXACT) && !(flags & BTS_VIEW_OLD)) s.state = BTS_VIEW_READY;
    // Past the end with the last frame's picture, or with none when its replay gave none. A restore for that frame
    // keeps the done of the run that found the end until the run from the state starts: that replay has not ended.
    else if (end_ >= 0 && target_ > end_ &&
             (exact_picture(end_) || (end_tried_ && exact_->done && exact_->phase == ViewProc::Phase::run)))
        s.state = BTS_VIEW_PAST_END;
    else if (s.engine_frame < 0) s.state = BTS_VIEW_STARTING;
    else s.state = BTS_VIEW_SEEKING;
    s.progress = want > 0 ? static_cast<int32_t>(std::clamp<int64_t>((s.engine_frame + 1) * 1000 / (want + 1), 0, 1000)) : 0;
    s.message = message_.c_str();
    s.engine_build = build_.c_str();
    s.mismatch_frame = mismatch_frame_;
    s.mismatch_field = mismatch_field_.c_str();
    s.last_seek_ms = last_seek_ms_;
    s.event = event_.c_str();
    s.event_serial = event_serial_;
    if (pick) {
        s.rgba = pick->rgba.data();
        s.width = pick->width;
        s.height = pick->height;
        s.stride = pick->width * 4;
        s.frame = pick->frame;
    } else {
        s.frame = -1;
    }
    s.flags = flags;
    s.serial = serial_;
    // An older, shorter struct gets what fits (its struct_size says how much).
    const uint32_t size = out->struct_size >= sizeof(uint32_t) ? std::min<uint32_t>(out->struct_size, sizeof s) : sizeof s;
    s.struct_size = size;
    std::memcpy(out, &s, size);
}

