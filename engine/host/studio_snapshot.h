// The snapshots of one engine (x87-soft source physics): the capture of a state, the physics half (BallanceMMO's IVP
// blob, the PreSimulate queue, the body set with its birth log, the force and joint blocks, the physics globals), a
// state as a file any engine process of this build restores, the restore sequence and its verify. The CK half is
// studio_ck_state.*, the host's own members are the host's (studio_host.cpp hands them in as bytes). Over the
// protocol a state is written to the core's store folder and not kept here; the gates' batch modes keep states in
// memory.
//
// A restore is checked first and refused, with the reason, before anything changes; once it has started, any failure,
// or a verify (a capture right after the restore) that differs from the stored state, makes the engine lost: it must
// not play on.
//
// Compiled out in the x86p2002 build, which keeps no snapshots.
#pragma once

#ifndef BTS_PHYS2002_HOST

#include "studio_ck_state.h"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

class CKContext;
class CKIpionManager;
namespace bmmo::sim { class headless_engine; }

namespace bts_ss {

struct config {
    double interval_ms = 2000;   // game time between states (0: none taken; the birth log still listens)
    bool verify = true;          // after every restore, capture again and compare with the stored state
    // Gate and test switches (batch only):
    bool witness = false;        // keep the witness (ck_witness) with every state and compare it as the states are
    ck_options options;          // parts a restore leaves out (negative controls)
    bool corrupt = false;        // every restore stores the ball one ulp off in its state (negative control)
    size_t budget_bytes = 0;     // the states' bytes an engine keeps at most (0: no bound); over it, see thin()
    bool names = false;          // keep the names of the objects as every state found them, for export_states
    std::string test;            // test switches, ";"-separated (test_spec_ok):
                                 //   globals@F=K/T  before frame F: gravity times K, time factor T (T < 0: kept)
                                 //   omit-globals   restores leave out the physics globals (a negative control)
                                 //   tamper         the first restore first checks the state with each of five stored
                                 //                  fields altered; each must be refused with the world unchanged
                                 //   omit-surfaces  restores leave the named collision surfaces as they are (neither
                                 //                  dropped nor made again) and do not compare them (a negative control)
                                 //   lose           every restore fails after its apply, so the engine is lost (a
                                 //                  negative control of the protocol's lost answer)
};

// Whether a test-switch list (config::test) is well formed; why not in `why`.
bool test_spec_ok(const std::string &spec, std::string &why);

// The host's own members as bytes (save), and back (load: false with an error leaves the engine lost).
struct host_half {
    std::function<void(bytes &)> save;
    std::function<bool(const bytes &, std::string &)> load;
    std::function<std::string()> ball;   // the active ball's entity name (the corruption test moves it)
};

struct state;   // studio_snapshot.cpp

struct capture_info {
    int64_t frame = -1;
    double ms = 0;
    size_t host = 0, ck = 0, blob = 0, physics = 0, total = 0;
    size_t ck_parts[CK_PART_COUNT] = {};
    size_t script_image = 0;
};

struct restore_info {
    bool ok = false, lost = false;   // refused: !ok && !lost (nothing changed)
    std::string reason;
    int64_t frame = -1;              // the state restored
    std::vector<int64_t> dropped;    // the states drop_after removed before the state was chosen
    size_t states_held = 0;          // the states held after drop_after (whatever the outcome)
    double ms = 0, verify_ms = 0;
    int born = 0, dead_cells = 0, bodies_destroyed = 0, bodies_revived = 0, blocks_reset = 0, springs_made = 0;
    int calculators_parsed = 0;      // Calculators whose expression the restore changed (their node stack parsed again)
    int unborn = 0;                  // objects of the state the world did not have, made first (a restore forward)
    int surfaces_dropped = 0;        // named collision surfaces dropped (gained after the state, or not the state's)
    int surfaces_made = 0;           // named collision surfaces of the state built again by a body made again
    std::string witness;             // the witness after the restore against the state's (gate, --ss-witness)
    std::string born_classes;
};

class engine_states {
public:
    engine_states(const config &c, bmmo::sim::headless_engine &engine, CKIpionManager *physics, uint32_t *rand_state,
                  host_half host);
    ~engine_states();

    // Starts the physics event log's recipe listener: called before the level loads, so every body's birth is known.
    void start_birth_log();
    // A new configuration (the protocol's CONFIG), from the next capture on: interval 0 drops every state and takes
    // no more. Another interval than before makes the next state due at its next multiple after game_time_ms (the same
    // interval keeps the mark it had). A lower budget thins the states at once; those drops go out with the next
    // take_new_drops().
    void configure(double interval_ms, size_t budget_bytes, bool verify, double game_time_ms);
    bool keeping() const { return config_.interval_ms > 0; }
    // The budget drops (dropped()) not handed out yet, oldest first.
    std::vector<int64_t> take_new_drops();
    // After every frame f: the bodies made in it go into the birth log.
    void after_frame(int64_t f);
    // At the top of the frame loop, before frame `frame` is read: takes a state when the game time crossed the next
    // interval mark and `ready` (the level is built and has started). Returns true when one was taken.
    bool maybe_capture(int64_t frame, double game_time_ms, bool ready, std::string &error);
    bool capture_now(int64_t frame, std::string &error);

    // Restores the newest state at or before frame_max. First, whatever the outcome, drops every state after
    // drop_after (none when it is negative): the caller's rule for states an edit made stale. A state s depends on
    // the input frames [0, s) only, so an edit whose first changed frame is k leaves the states s <= k valid; the
    // caller passes the lowest first changed frame of every edit since the last restore (the edit of this restore
    // included), or -1 when there was none.
    restore_info restore(int64_t frame_max, int64_t drop_after = -1);
    // Drops every state after `frame` (none when it is negative); returns the frames dropped, oldest first.
    std::vector<int64_t> drop_after(int64_t frame);

    std::vector<int64_t> frames() const;
    // ---- A state as a file any engine process of this build restores (docs/snapshots.md, "The store") ----
    // The build id written into every file and asked of every file read.
    void set_build(const std::string &id) { build_ = id; }
    // The states' scripts come from this image and go back through it (--script-image); set before the first capture.
    void set_script_source(script_source *source) { scripts_ = source; }
    // Store mode (IPC): every state taken is written to `dir` as <tag>-<n>.snap and not kept in memory, and the
    // first state is taken at the first frame the first-state rule allows, whatever the interval, and kept as the
    // baseline only. Every engine that plays the same input takes that first state at the same frame, so the
    // files they write and read are stored against equal first states. "": in memory, as the gates use it.
    void set_store(const std::string &dir, const std::string &tag) { store_dir_ = dir, store_tag_ = tag; }
    bool has_first_state() const { return base_ != nullptr; }
    // The file of the last state taken in store mode (frame -1: the capture wrote none).
    struct saved_file {
        int64_t frame = -1;
        size_t bytes = 0;
        std::string name;
    };
    const saved_file &last_saved() const { return saved_; }
    // Restores the state a file holds (this engine's or another's). Refused, with nothing changed, when the file
    // does not read, is another build's or is stored against another first state.
    restore_info restore_file(const std::string &path);
    // The gates' tools: every state held into `dir` (state_<frame>.snap); one of them taken back into the store;
    // each compared, field by field, with the state this engine holds at the same frame.
    bool export_states(const std::string &dir, std::string &error) const;
    bool import_state(const std::string &dir, int64_t frame, std::string &error);
    std::string census(const std::string &dir) const;
    struct birth;
    size_t total_bytes() const;
    // The engine's first-state baseline every state is stored against (object table, lists, picture records) and the
    // named collision surfaces' bytes the states share, counted once and not in total_bytes().
    size_t baseline_bytes() const;
    // The frames of the states dropped to stay within the budget, in the order they went.
    const std::vector<int64_t> &dropped() const { return dropped_; }
    // What happened to the store, in order, so that a reader can replay its rules: a capture kept ('c', its frame and
    // bytes; a capture at a frame that holds a state replaces it), a state dropped for the budget ('b', its frame), a
    // drop_after ('a', its frame and the number of states it dropped), a restore that succeeded ('r', its frame).
    struct store_event {
        char kind;
        int64_t frame;
        size_t bytes;
    };
    const std::vector<store_event> &store_log() const { return log_; }
    size_t budget_bytes() const { return config_.budget_bytes; }
    // A stored state as text: each part of the comparison form in hex, the physics bookkeeping, the blob's size and
    // hash. Empty when no state is held at `frame`.
    std::string dump(int64_t frame) const;
    const capture_info &last_capture() const { return last_; }
    bool lost() const { return lost_; }
    const std::string &lost_reason() const { return lost_reason_; }
    // Frames at which a capture was due but put off because a deferred deletion was pending.
    int captures_put_off() const { return put_off_; }

    // The gate: a capture at a frame that already holds a state does not replace it but is compared with it (state
    // equality of a continuation with the straight run). Counts and the first difference.
    void set_compare_existing(bool on) { compare_existing_ = on; }
    int compared() const { return compared_; }
    int differing() const { return differing_; }
    int witness_differing() const { return witness_differing_; }
    // Captures after which the witness had changed the state (the witness is read only when this stays 0).
    int witness_changed() const { return witness_changed_; }
    const std::string &first_witness_change() const { return first_witness_change_; }
    // Captures whose witness, taken twice with nothing between, differed (the witness is reproducible when this
    // stays 0).
    int witness_unstable() const { return witness_unstable_; }
    // At the last kept capture with the witness: the objects it saved and those its fixed list left out (-1: none).
    int witness_objects() const { return witness_objects_; }
    int witness_skipped() const { return witness_skipped_; }
    const std::string &first_witness_unstable() const { return first_witness_unstable_; }
    const std::string &first_difference() const { return first_difference_; }
    const std::string &first_witness_difference() const { return first_witness_; }
    void clear_first_difference() { first_difference_.clear(), first_witness_.clear(); }

private:
    // `checks`: with the witness on, also take the witness twice and the state again after it (the read-only checks
    // of a capture that is kept; a capture compared with a kept state or a verify needs the witness once).
    bool capture(state &s, int64_t frame, std::string &error, bool checks = false);
    restore_info restore_state(state &s, restore_info out);
    bool write_state_file(const state &s, const std::string &path, size_t &size, std::string &error) const;
    std::unique_ptr<state> read_state_file(const std::string &path, std::string &error) const;
    std::string compare(const state &a, const state &b, const ck_options &o = {}) const;
    // Over the budget, the state whose removal leaves the smallest gap between its neighbours goes (ties: the older
    // one), never the oldest or the newest: a restore's cost is the frames played after it, bounded by the largest
    // gap, so even spacing keeps the worst case low.
    void thin();

    config config_;
    bmmo::sim::headless_engine &engine_;
    CKContext *ctx_;
    CKIpionManager *phys_;
    uint32_t *rand_state_;
    host_half host_;
    script_source *scripts_ = nullptr;
    std::shared_ptr<const ck_baseline> base_;
    std::map<int64_t, std::unique_ptr<state>> states_;
    std::vector<int64_t> dropped_;
    std::vector<store_event> log_;
    std::vector<birth> *births_;   // every body's births, in order, with the frame that made it
    std::string build_, store_dir_, store_tag_;
    // The collision surface files this engine knows to be in a store folder, and the ones it has read.
    mutable std::set<std::string> surfaces_written_;
    mutable std::map<std::string, std::shared_ptr<const bytes>> surfaces_read_;
    int store_seq_ = 0;
    // config::names: every object's path at the last state, and names.txt so far.
    std::unordered_map<uint32_t, std::string> names_;
    std::string names_text_;
    void note_names(int64_t frame);
    saved_file saved_;
    std::map<std::string, size_t> lifetime_;   // per body name, the index of its current life's birth in births_
    std::set<std::string> surface_names_;   // every collision surface name a birth has used (the physics' cache keys)
    std::unordered_map<uint64_t, std::weak_ptr<const bytes>> surface_pool_;   // compact surfaces the states hold, by FNV-1a
    // Per surface name, the bytes and FNV-1a its compact surface had at the last capture: a capture compares the live
    // bytes with them and hashes only bytes it has not seen.
    struct surface_seen {
        std::shared_ptr<const bytes> b;
        uint64_t id = 0;
    };
    std::map<std::string, surface_seen> surface_seen_;
    size_t drops_handed_ = 0;   // dropped_ entries take_new_drops() handed out
    double next_mark_;
    bool lost_ = false;
    std::string lost_reason_;
    int put_off_ = 0;
    capture_info last_;
    bool compare_existing_ = false;
    int compared_ = 0, differing_ = 0, witness_differing_ = 0;
    int witness_changed_ = 0, witness_unstable_ = 0, witness_objects_ = -1, witness_skipped_ = -1;
    bool in_witness_check_ = false;
    std::string first_witness_change_, first_witness_unstable_;
    std::string first_difference_, first_witness_;
    // test switches (config::test)
    struct globals_change {
        int64_t frame;
        double gravity_scale;
        double factor;
    };
    std::vector<globals_change> globals_changes_;
    bool omit_globals_ = false, tamper_ = false, omit_surfaces_ = false, test_lose_ = false;
    void test_hooks(int64_t frame);
    void tamper_check(const state &s);
    void rewire_check(const ck_state &ck, bool ahead);
    // The gate's census (with the witness) of the blocks that read or write a scene's initial conditions: per
    // prototype the frames after the first state in which one executed (reported once per prototype).
    std::map<std::string, int64_t> ic_seen_;
};

}  // namespace bts_ss

#endif
