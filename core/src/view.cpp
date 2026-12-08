#include "view.hpp"

#include "session.hpp"
#include "trace.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>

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
}

bts_view::~bts_view() {
    for (auto* p : {&exact_, &spare_, &poser_})
        if (*p) retire(std::move(*p));
    graveyard_.clear();  // each Engine's destructor joins its worker (BYE, then the handle after 3 s)
}

const std::vector<bts_trace_record>& bts_view::records() const {
    static const std::vector<bts_trace_record> none;
    return exact_ ? exact_->records : none;
}

std::unique_ptr<ViewProc> bts_view::launch() {
    auto p = std::make_unique<ViewProc>();
    const uint64_t pixels = uint64_t(spec_.width) * uint64_t(spec_.height) * 4;
    const uint64_t first = align64(sizeof(bts_view_header)), slot = align64(pixels);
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
    EngineSpec es = spec_.engine;
    es.extra_args.insert(es.extra_args.end(), {"--render", std::to_string(spec_.width) + "x" + std::to_string(spec_.height),
                                                "--view-shm", p->mem->name()});
    p->key = key_;
    p->engine = std::make_unique<Engine>(es, key_, static_cast<int64_t>(frames_.size()) + kInputHeadroom, false, signal_);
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

void bts_view::start(int64_t frame) {
    target_at_ = Clock::now();
    if (exact_) {
        // An engine in the level with the ball in play can pose; one still at the start would show the spawn effect.
        bool can_pose = spec_.preview && !poser_ && !exact_->done && !exact_->records.empty() &&
                        (exact_->records.back().flags & BTS_TF_INGAME);
        // Its records serve the previews while they are of this version (set_target keeps an older version's prefix).
        if (exact_->version == version_ && exact_->records.size() > pose_records_.size()) pose_records_ = exact_->records;
        if (can_pose) make_poser(std::move(exact_));
        else retire(std::move(exact_));
    }
    if (spare_ && spare_->engine->idle() && spare_->key == key_ && spare_->engine->capacity() >= static_cast<int64_t>(frames_.size()))
        exact_ = std::move(spare_);
    else
        exact_ = launch();
    retire(std::move(spare_));
    at(exact_->h()->target).store(frame, std::memory_order_release);
    const int64_t n = frame + 1;
    exact_->engine->start_run(next_run_++, BTS_RUN_WAIT_FOR_INPUT | BTS_RUN_STOP_AT_FINISH | BTS_RUN_STOP_AT_GAMEOVER,
                              std::vector<bts_frame>(frames_.begin(), frames_.begin() + n));
    exact_->run_given = true;
    exact_->version = version_;
    progress_frame_ = -2;
    stalled_ = Clock::duration::zero();
    last_poll_ = Clock::now();
    exact_->released = n;
    checked_ = 0;
    want_preview_ = spec_.preview;
}

// Raises the exact engine's input to frame + 1 (the target was written first).
void bts_view::release_to(int64_t frame) {
    if (frame + 1 <= exact_->released) return;
    if (exact_->engine->write_ahead(exact_->released, frames_.data(), exact_->released, frame + 1) == Engine::Ahead::Written)
        exact_->released = frame + 1;
    else
        start(frame);
}

// The run's last frame, once the exact engine of this version stopped at LevelFinish or GameOver. After LevelFinish
// the engine plays a few more ticks while the SR timer runs (the host's SR tail, at most 32 by default) and draws a
// target that falls among them, but those ticks have no trace record and could never be checked: their pictures go,
// and a target past the last record is past the end (PAST_END) like any other.
void bts_view::note_end() {
    if (end_ < 0 && exact_ && exact_->done && exact_->error.empty() && exact_->version == version_ &&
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
    LoadKey key{r.level, r.ball_order, r.quirks};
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
        for (auto it = cache_.begin(); it != cache_.end();) it = it->first >= keep ? cache_.erase(it) : std::next(it);
        if (preview_ && preview_->frame >= keep) preview_.reset();
        if (shown_ && shown_->frame >= keep) shown_.reset();
        if (!same) {
            retire(std::move(exact_));  // their level, quirks or record are another's
            retire(std::move(poser_));
        }
        project_ = &project;
        record_ = record;
        key_ = key;
        version_ = r.version;
        frames_ = r.frames;
        end_ = -1;
        end_tried_ = false;
        failed_ = hung_ = false;
        message_.clear();
        mismatch_frame_ = -1;
        mismatch_field_.clear();
        target_ = frame;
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
        start(frame);
        return;
    }
    if (failed_ || cache_.count(frame)) return;
    if (!exact_ || exact_->done) {
        start(frame);
        return;
    }
    const int64_t played = at(exact_->h()->engine_frame).load(std::memory_order_acquire);
    if (frame <= played) {
        start(frame);  // behind the engine: replay from the load
        return;
    }
    at(exact_->h()->target).store(frame, std::memory_order_release);
    release_to(frame);
    if (!follow_ && frame - played > kFarAhead) want_preview_ = spec_.preview;
}

void bts_view::drain(ViewProc& p) {
    EngineOutput o = p.engine->take();
    if (!o.records.empty() && o.first_frame == static_cast<int64_t>(p.records.size()))
        p.records.insert(p.records.end(), o.records.begin(), o.records.end());
    if (o.done) p.done = true;
    if (!o.error.empty()) p.error = o.error;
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
    const size_t bytes = size_t(out.width) * size_t(out.height) * 4;
    if (out.width != spec_.width || out.height != spec_.height || s.offset + bytes > h->total_size) return false;
    out.rgba.resize(bytes);
    std::memcpy(out.rgba.data(), p.mem->data() + s.offset, bytes);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (at(s.seq).load() != seq) return false;
    p.seen = n;
    return true;
}

const ViewPicture* bts_view::exact_picture(int64_t frame) const {
    auto it = cache_.find(frame);
    return it == cache_.end() ? nullptr : it->second.get();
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
void bts_view::check(bts_session* session) {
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
    if (!tr || tr->version != version_) return;
    if (checked_version_ != version_) checked_version_ = version_, checked_ = 0;
    if (mismatch_frame_ < 0 && !build_.empty() && !tr->engine_build.empty() &&
        commit_of(build_) != commit_of(tr->engine_build)) {
        mismatch_frame_ = 0;
        mismatch_field_ = "engine build (" + build_ + " / " + tr->engine_build + ")";
    }
    covered_ = tr->valid;
    static const int ivp_time = field_index("ivp_time");
    const bool phys2002 = session->backend_flag() == BTS_ENGINE_PHYS2002;
    const int64_t n = std::min<int64_t>(static_cast<int64_t>(exact_->records.size()), tr->valid);
    for (; checked_ < n && mismatch_frame_ < 0; ++checked_) {
        const int skip = phys2002 && checked_ < kClockReset ? ivp_time : -1;
        std::string field = tr->differs(checked_, exact_->records[static_cast<size_t>(checked_)], skip);
        if (!field.empty()) mismatch_frame_ = checked_, mismatch_field_ = field;
    }
}

void bts_view::poll(bts_session* session, bts_view_status* out) {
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
        if (build_.empty()) build_ = exact_->engine->build();
        // engine_frame before the pictures: the engine publishes a frame's picture before it stores the frame.
        const int64_t played = at(exact_->h()->engine_frame).load(std::memory_order_acquire);
        auto pic = std::make_shared<ViewPicture>();
        if (copy_picture(*exact_, *pic) && pic->kind == BTS_VIEW_PIC_EXACT && (end_ < 0 || pic->frame <= end_)) {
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
        const bool error = !exact_->error.empty() || at(exact_->h()->failed).load();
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
        const bool owed = !exact_->done && exact_->released > played + 1;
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
        if (!failed_ && want >= 0 && played >= want && !exact_picture(want) && !exact_->done) start(want);
        // A target past the run's end, found when the run stopped there: replay to the run's last frame, once.
        else if (!failed_ && exact_->done && end_ >= 0 && target_ > end_ && !exact_picture(end_) && !end_tried_) {
            end_tried_ = true;
            start(end_);
        }
    }
    request_preview(session);
    // A spare for the next restart, once the exact engine has delivered (it would compete with its boot).
    if (spec_.spare && !spare_ && exact_ && !failed_ && exact_picture(drawn_target()))
        spare_ = launch();
    if (exact_) check(session);

    // The picture to show: the target's exact one, its preview, or the last one shown.
    std::shared_ptr<ViewPicture> pick;
    uint32_t flags = 0;
    auto newest = cache_.upper_bound(target_);
    const int64_t want = drawn_target();
    if (target_ >= 0 && cache_.count(target_)) pick = cache_[target_], flags = BTS_VIEW_EXACT;
    else if (want != target_ && cache_.count(want))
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
    else if (end_ >= 0 && target_ > end_ && (exact_picture(end_) || (end_tried_ && exact_->done)))
        s.state = BTS_VIEW_PAST_END;  // with the last frame's picture, or none when its replay gave none
    else if (s.engine_frame < 0) s.state = BTS_VIEW_STARTING;
    else s.state = BTS_VIEW_SEEKING;
    s.progress = want > 0 ? static_cast<int32_t>(std::clamp<int64_t>((s.engine_frame + 1) * 1000 / (want + 1), 0, 1000)) : 0;
    s.message = message_.c_str();
    s.engine_build = build_.c_str();
    s.mismatch_frame = mismatch_frame_;
    s.mismatch_field = mismatch_field_.c_str();
    s.last_seek_ms = last_seek_ms_;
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
