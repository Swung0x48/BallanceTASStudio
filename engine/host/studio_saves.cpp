#include "studio_saves.h"

#if BMMO_CK_SNAPSHOTS

#include "studio_ck_state.h"

#include <chrono>
#include <cmath>
#include <utility>

namespace studio_saves {
namespace {

// The context's from its registration on, as every manager is.
class host_manager final : public CKBaseManager, public CKSnapshotSupport {
public:
    host_manager(CKContext *ctx, const host_part &host)
        : CKBaseManager(ctx, CKGUID(0x3a8d51c7, 0x6f20b4e9), const_cast<CKSTRING>("Studio Host State")), host_(host) {
        ctx->RegisterNewManager(this);
    }
    CKDWORD GetValidFunctionsMask() override { return 0; }

    CKSTRING Save(CKSnapshotWriter &out) const override {
        std::vector<uint8_t> bytes;
        host_.save(bytes);
        const auto size = static_cast<CKDWORD>(bytes.size());
        const bool ok = out.Write(&size, sizeof(size)) && out.Write(bytes.data(), size) &&
                        out.Write(host_.random, sizeof(*host_.random)) && out.Write(host_.ticks, sizeof(*host_.ticks));
        return ok ? nullptr : say("the host's part cannot be written");
    }
    CKSTRING Check(CKSnapshotReader &in) const override { return read(in, false); }
    CKSTRING Load(CKSnapshotReader &in) override { return read(in, true); }

private:
    CKSTRING read(CKSnapshotReader &in, bool apply) const {
        CKDWORD size = 0;
        uint32_t random = 0;
        uint64_t ticks = 0;
        std::vector<uint8_t> bytes;
        if (!in.Read(&size, sizeof(size)) || size > in.Remaining()) return say("the host's part is cut short");
        bytes.resize(size);
        if (!in.Read(bytes.data(), size) || !in.Read(&random, sizeof(random)) || !in.Read(&ticks, sizeof(ticks)))
            return say("the host's part is cut short");
        std::string why;
        if (!host_.load(bytes, apply, why)) return say(why);
        if (apply) *host_.random = random, *host_.ticks = ticks;
        return nullptr;
    }
    CKSTRING say(const std::string &why) const {
        error_ = why;
        return const_cast<CKSTRING>(error_.c_str());
    }
    host_part host_;
    mutable std::string error_;
};

double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

}  // namespace

engine_saves::engine_saves(CKContext *ctx, std::string needs, host_part host, bool witness)
    : ctx_(ctx), needs_(std::move(needs)), host_(std::move(host)), with_witness_(witness) {}

engine_saves::~engine_saves() {
    if (service_) CKDestroySnapshotManager(service_);
}

// With the first snapshot, so that an engine that keeps none is one without this service.
bool engine_saves::open(std::string &error) {
    if (service_) return true;
    service_ = bmmo::sim::create_snapshots(ctx_, needs_.c_str());
    if (!service_) {
        error = "this engine cannot keep snapshots of what it was started for (" + needs_ + ")";
        return false;
    }
    auto *host = new host_manager(ctx_, host_);
    if (service_->AddSupport(host, host) == CKSNAPSHOT_OK) return true;
    error = service_->GetLastErrorText();
    CKDestroySnapshotManager(std::exchange(service_, nullptr));
    return false;
}

void engine_saves::configure(const config &c, double game_time_ms) {
    if (c.interval_ms <= 0) drop_after(0), config_ = c;
    // The same interval keeps its mark; another counts from now.
    if (c.interval_ms > 0 && c.interval_ms != config_.interval_ms)
        next_mark_ = (std::floor(game_time_ms / c.interval_ms) + 1) * c.interval_ms;
    config_ = c;
    thin();
}

bool engine_saves::maybe_capture(int64_t frame, double game_time_ms, bool ready, std::string &error) {
    if (!keeping() || !ready || lost_ || (!held_.empty() && game_time_ms < next_mark_)) return false;
    const double mark = std::exchange(next_mark_, (std::floor(game_time_ms / config_.interval_ms) + 1) * config_.interval_ms);
    const CKSnapshotResult result = save(frame, error);
    if (result == CKSNAPSHOT_BUSY) {   // an object waits for its deletion: the next frame is tried
        next_mark_ = mark;
        error.clear();
        ++put_off_;
    }
    return result == CKSNAPSHOT_OK;
}

bool engine_saves::capture_now(int64_t frame, std::string &error) { return save(frame, error) == CKSNAPSHOT_OK; }

CKSnapshotResult engine_saves::save(int64_t frame, std::string &error) {
    if (comparing_ && !held_.count(frame)) return CKSNAPSHOT_OK;
    const auto start = std::chrono::steady_clock::now();
    if (!open(error)) return CKSNAPSHOT_REFUSED;
    CKSnapshotResult result = CKSNAPSHOT_OK;
    held now;
    now.number = service_->Save(&result);
    if (!now.number) {
        error = "no snapshot could be taken at frame " + std::to_string(frame) + ": " + service_->GetLastErrorText();
        if (result == CKSNAPSHOT_LOST) lose(error);
        return result;
    }
    last_ = {frame, ms_since(start), static_cast<size_t>(service_->GetSize(now.number))};
    now.bytes = last_.total;
    now.next_mark = next_mark_;
    if (with_witness_) take_witness(frame, now);
    if (comparing_) {
        compare(frame, now);
        service_->Free(now.number);
        return CKSNAPSHOT_OK;
    }
    if (const auto old = held_.find(frame); old != held_.end()) service_->Free(old->second.number);
    held_[frame] = std::move(now);
    log_.push_back({'c', frame, last_.total});
    thin();
    return CKSNAPSHOT_OK;
}

void engine_saves::take_witness(int64_t frame, held &now) {
    now.witness = std::make_shared<bts_ss::ck_witness>();
    BtsCkAccess::witness(ctx_, *now.witness);
    witness_report_.objects = static_cast<int>(now.witness->chunks.size());
    witness_report_.skipped = now.witness->skipped;
    const std::string at = "frame " + std::to_string(frame) + ": ";
    bts_ss::ck_witness twice;
    BtsCkAccess::witness(ctx_, twice);
    if (const std::string d = BtsCkAccess::compare_witness(ctx_, *now.witness, twice); !d.empty()) {
        if (!witness_report_.unstable++) witness_report_.instability = at + d;
    }
    const CKSNAPSHOT after = service_->Save();
    if (!after || !service_->Compare(now.number, after)) {
        if (!witness_report_.changed_world++) witness_report_.change = at + service_->GetLastErrorText();
    }
    if (after) service_->Free(after);
}

bool engine_saves::compare(int64_t frame, const held &now) {
    const held &kept = held_.at(frame);
    ++compared_;
    const bool same = service_->Compare(kept.number, now.number, CKSNAPSHOT_ANY_LIFE);
    if (!same) {
        ++differing_;
        if (first_difference_.empty())
            first_difference_ = "frame " + std::to_string(frame) + ": " + service_->GetLastErrorText();
    }
    if (kept.witness && now.witness) {
        const std::string d = BtsCkAccess::compare_witness(ctx_, *kept.witness, *now.witness);
        if (!d.empty()) {
            ++witness_differing_;
            if (first_witness_.empty()) first_witness_ = "frame " + std::to_string(frame) + ": " + d;
        }
    }
    return same;
}

// Over the budget the snapshot goes whose neighbors are then the closest together (of equals the older one): a
// restore costs the frames played after it, so the largest gap bounds it. The first and the newest stay.
void engine_saves::thin() {
    while (config_.budget_bytes && held_.size() > 2 && total_bytes() > config_.budget_bytes) {
        auto best = held_.end();
        int64_t gap = 0;
        for (auto it = std::next(held_.begin()); std::next(it) != held_.end(); ++it) {
            const int64_t g = std::next(it)->first - std::prev(it)->first;
            if (best == held_.end() || g < gap) best = it, gap = g;
        }
        log_.push_back({'b', best->first, best->second.bytes});
        dropped_.push_back(best->first);
        service_->Free(best->second.number);
        held_.erase(best);
    }
}

std::vector<int64_t> engine_saves::drop_after(int64_t frame) {
    std::vector<int64_t> out;
    if (frame < 0) return out;
    const auto from = held_.upper_bound(frame);
    for (auto it = from; it != held_.end(); ++it) {
        out.push_back(it->first);
        service_->Free(it->second.number);
    }
    held_.erase(from, held_.end());
    log_.push_back({'a', frame, out.size()});
    return out;
}

void engine_saves::lose(const std::string &why) {
    lost_ = true;
    lost_reason_ = why;
    held_.clear();
}

restore_info engine_saves::restore(int64_t frame_max, int64_t drop) {
    restore_info out;
    out.dropped = drop_after(drop);
    out.states_held = held_.size();
    if (lost_) {
        out.lost = true;
        out.reason = "an earlier restore failed (" + lost_reason_ + ")";
        return out;
    }
    auto it = held_.upper_bound(frame_max);
    if (it == held_.begin()) {
        out.reason = "there is no snapshot at or before frame " + std::to_string(frame_max);
        return out;
    }
    --it;
    const auto start = std::chrono::steady_clock::now();
    const CKSnapshotResult result = service_->Load(it->second.number, config_.verify ? CKSNAPSHOT_VERIFY : 0);
    out.ms = ms_since(start);
    out.frame = it->first;
    if (result != CKSNAPSHOT_OK) {
        const CKSTRING why = service_->GetLastErrorText();
        out.reason = "the snapshot of frame " + std::to_string(out.frame) +
                     (result == CKSNAPSHOT_LOST ? " could not be restored: " : " does not fit the game as it is now: ") +
                     (why ? why : "");
        out.lost = result == CKSNAPSHOT_LOST;
        if (out.lost) lose(out.reason);
        return out;
    }
    next_mark_ = it->second.next_mark;
    if (it->second.witness) {
        bts_ss::ck_witness now;
        BtsCkAccess::witness(ctx_, now);
        out.witness = BtsCkAccess::compare_witness(ctx_, *it->second.witness, now);
    }
    log_.push_back({'r', out.frame, 0});
    out.ok = true;
    return out;
}

std::vector<int64_t> engine_saves::frames() const {
    std::vector<int64_t> out;
    for (const auto &[frame, s] : held_) out.push_back(frame);
    return out;
}

size_t engine_saves::total_bytes() const {
    size_t n = 0;
    for (const auto &[frame, s] : held_) n += s.bytes;
    return n;
}

std::vector<int64_t> engine_saves::take_new_drops() {
    std::vector<int64_t> out(dropped_.begin() + static_cast<std::ptrdiff_t>(drops_handed_), dropped_.end());
    drops_handed_ = dropped_.size();
    return out;
}

}  // namespace studio_saves

#endif
