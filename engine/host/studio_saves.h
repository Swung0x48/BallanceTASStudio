// The snapshots this engine keeps in its memory: reCK2's service (reck2/CKSnapshotManager.h) holds the world of each,
// and this class decides which frames get one and which one goes when they need more than the budget.
//
// A snapshot of frame s is the world before frame s is played, so it depends on the input frames [0, s) alone. A
// restore is checked before anything changes and refused with the reason; when it fails after that, the engine is
// lost and must not play on.
#pragma once

#include "snapshot_adapter.hpp"
#include "headless_engine.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class BtsHostAccess {   // a friend of headless_engine
public:
    static uint64_t &ticks(bmmo::sim::headless_engine &e) { return e.ticks_; }
};

#if BMMO_CK_SNAPSHOTS

namespace bts_ss { struct ck_witness; }

namespace studio_saves {

constexpr size_t DEFAULT_BUDGET = size_t{512} << 20;

// The host's part of a snapshot, one support of the service.
struct host_part {
    std::function<void(std::vector<uint8_t> &)> save;   // the host's members as bytes
    // The members from such bytes. Without `apply` nothing changes: it only says whether they fit this engine.
    std::function<bool(const std::vector<uint8_t> &, bool apply, std::string &error)> load;
    uint32_t *random;   // the game's rand()
    uint64_t *ticks;    // the engine's tick count
};

struct config {
    double interval_ms = 0;    // game time between snapshots; 0: none are kept
    size_t budget_bytes = 0;   // 0: no bound
    bool verify = true;        // after a restore take the world again and compare
};

struct capture_info {
    int64_t frame = -1;
    double ms = 0;
    size_t total = 0;
};

struct restore_info {
    bool ok = false, lost = false;   // refused: neither, and nothing changed
    std::string reason;
    int64_t frame = -1;
    std::vector<int64_t> dropped;    // what drop_after removed first
    size_t states_held = 0;
    double ms = 0;
    std::string witness;             // the gate's: the witness after the restore against the snapshot's
};

class engine_saves {
public:
    engine_saves(CKContext *ctx, std::string needs, host_part host, bool witness);
    ~engine_saves();   // before the context goes

    void configure(const config &c, double game_time_ms);
    bool keeping() const { return config_.interval_ms > 0; }
    // Before frame `frame` is played: takes the first snapshot as soon as the level is `ready`, then one whenever the
    // game time passes a multiple of the interval. True when one was taken.
    bool maybe_capture(int64_t frame, double game_time_ms, bool ready, std::string &error);
    bool capture_now(int64_t frame, std::string &error);
    // The newest snapshot at or before frame_max, after drop_after(drop) (whatever the outcome).
    restore_info restore(int64_t frame_max, int64_t drop = -1);
    // Drops every snapshot after `frame` and returns their frames; none when it is negative. After an edit whose first
    // changed input frame is k that is drop_after(k): the snapshot of frame k was taken before frame k was played.
    std::vector<int64_t> drop_after(int64_t frame);

    std::vector<int64_t> frames() const;
    size_t total_bytes() const;
    size_t budget_bytes() const { return config_.budget_bytes; }
    const capture_info &last_capture() const { return last_; }
    bool lost() const { return lost_; }
    const std::string &lost_reason() const { return lost_reason_; }
    int captures_put_off() const { return put_off_; }   // times one was due while objects waited for their deletion
    const std::vector<int64_t> &dropped() const { return dropped_; }   // for the budget, in the order they went
    std::vector<int64_t> take_new_drops();                             // those not handed out yet
    // The history in order: 'c' a snapshot with its bytes, 'b' one dropped for the budget, 'a' drop_after with how
    // many it dropped, 'r' a restore.
    struct store_event {
        char kind;
        int64_t frame;
        size_t bytes;
    };
    const std::vector<store_event> &store_log() const { return log_; }

    // The gate: from now on a snapshot due at a frame that has one is compared with it and not kept, and no frame
    // gets a new one.
    void set_compare_existing(bool on) { comparing_ = on; }
    int compared() const { return compared_; }
    int differing() const { return differing_; }
    int witness_differing() const { return witness_differing_; }
    const std::string &first_difference() const { return first_difference_; }
    const std::string &first_witness_difference() const { return first_witness_; }
    // The witness itself: did taking one change the world, and are two taken in a row equal?
    struct witness_check {
        int changed_world = 0, unstable = 0, objects = -1, skipped = -1;
        std::string change, instability;
    };
    const witness_check &witness_report() const { return witness_report_; }
    void clear_first_difference() { first_difference_.clear(), first_witness_.clear(); }

private:
    struct held {
        CKSNAPSHOT number = 0;
        size_t bytes = 0;
        double next_mark = 0;   // the game time the next snapshot is due at
        std::shared_ptr<bts_ss::ck_witness> witness;
    };
    bool open(std::string &error);
    CKSnapshotResult save(int64_t frame, std::string &error);
    bool compare(int64_t frame, const held &now);
    void take_witness(int64_t frame, held &now);
    void thin();
    void lose(const std::string &why);

    CKContext *ctx_;
    std::string needs_;
    std::unique_ptr<CKSnapshotSupport> host_;
    const bool with_witness_;
    CKSnapshotManager *service_ = nullptr;
    config config_;
    std::map<int64_t, held> held_;
    double next_mark_ = 0;
    capture_info last_;
    bool lost_ = false, comparing_ = false;
    std::string lost_reason_, first_difference_, first_witness_;
    std::vector<int64_t> dropped_;
    size_t drops_handed_ = 0;
    std::vector<store_event> log_;
    witness_check witness_report_;
    int put_off_ = 0, compared_ = 0, differing_ = 0, witness_differing_ = 0;
};

}  // namespace studio_saves

#endif
