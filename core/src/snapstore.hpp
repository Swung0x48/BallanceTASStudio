// The snapshot store (docs/snapshots.md, "The store"): one folder that every engine of every session writes its
// snapshots into and restores from, kept between sessions and held to a size. API thread only.
//
// A snapshot is named by what it is valid for, so nothing ever has to be invalidated: the world it was taken in (the
// engine executable, the game files, the level and its options), its frame s, and the input frames [0, s). A record
// fits a snapshot when its world is that world and its first s frames hash to the same value; an edit after s leaves
// the snapshot fitting, an edit before s makes the record fit other files, or none.
//
// Beside each snapshot the core keeps the trace records of the frames up to it since the snapshot before it, so a
// record opened later gets its trace from the store up to its last snapshot and only plays the rest.
//
// While a record is open its snapshots are loose files, one each, as the engines write them, in the folder of their
// world (<store>/<world>/). When the record is closed they become one file, its pack (<store>/<world>-<slot>.pack:
// the files of its snapshots, their traces and the world's collision surfaces as one zstd stream), and the world's
// loose files go once nothing uses the world any more. Opening a record unpacks the packs that hold a snapshot its
// input fits. The slot is only the pack's place (the record's file or name): what a pack's snapshots are valid for is
// still in their names, so a pack that another record took over costs a replay, never a wrong restore.
#pragma once

#include "common.hpp"
#include "project.hpp"

#include <bts_proto.h>

#include <chrono>
#include <map>
#include <set>

namespace bts {

struct SnapKey {
    uint64_t world = 0;  // the engine, the game files, the level and its options
    int64_t frame = 0;   // s
    uint64_t input = 0;  // input_hash of frames [0, s)
    bool operator==(const SnapKey&) const = default;
};

// The hash of the first n frames of an input, and of every prefix a caller walks: start with input_hash_start(),
// add frames in order, read the value at any point.
uint64_t input_hash_start();
uint64_t input_hash_add(uint64_t h, const bts_frame& f);
uint64_t hash_mix(uint64_t h, const void* data, size_t size);
uint64_t hash_text(uint64_t h, const std::string& text);
// What a file is: its path, size and time of last change. A file that is not there hashes as such.
uint64_t hash_file_identity(uint64_t h, const fs::path& path);
// The game files a level is built from, as their names, sizes and times (the folder's top files and "3D Entities").
uint64_t game_identity(const fs::path& game_root);
// The place of a record's pack in the store: its .tas file, or its name when it has none. Two records that share a
// place take the pack from each other, which costs the loser a replay.
uint64_t record_slot(const Record& r);

// At startup, before opening a store. Opening it would also load packs, clean up strays and enforce the budget.
struct SnapshotFiles {
    uint64_t count = 0, bytes = 0;
};
SnapshotFiles snapshot_files(const fs::path& dir, bool clear);

class SnapStore {
public:
    struct Entry {
        SnapKey key;
        std::string file;        // its name in the folder
        uint64_t bytes = 0;      // the snapshot and its trace file together
        int64_t trace_from = -1; // its trace file holds the records of [trace_from, key.frame); -1: none
        uint64_t trace_input = 0;  // input_hash of frames [0, trace_from): the snapshot its trace starts at
    };

    // The store of a folder (<config dir>/snapshots unless the setting snapshot_dir or a session's option names
    // another), one object per folder for the life of the process. budget_bytes: the files together at most (0: no
    // limit); the last opener's value holds. The first opening scans the folder.
    static SnapStore& open(const fs::path& dir, uint64_t budget_bytes);

    const fs::path& dir() const { return dir_; }
    // The folder of a world's loose files (made when it is not there): what the world's engines get as their store.
    fs::path dir_of(uint64_t world);
    // A session or a view begins and ends using a world. When the last use ends the world's loose files go: what
    // its records' closing packed is in their packs, and the rest fits nothing any more. Call release only after
    // the engines of the world have ended.
    void hold(uint64_t world);
    void release(uint64_t world);
    // A record is opened: every pack of its world that holds a snapshot its input fits is unpacked into loose files.
    void unpack_for(uint64_t world, const std::vector<bts_frame>& frames);
    // A record is closed: the loose snapshots its input fits, their traces and the world's surface files become the
    // pack of `slot`, written anew only when it would differ from the pack there. With no fitting snapshot the
    // slot's pack goes (frames empty: the record's snapshots are not to be kept).
    void pack(uint64_t world, uint64_t slot, const std::vector<bts_frame>& frames);
    // The loose snapshots a record of `world` with this input can continue from, ascending by frame. Marks them used.
    std::vector<Entry> fit(uint64_t world, const std::vector<bts_frame>& frames);
    // Takes the file an engine wrote (`name` in the folder) as the snapshot of `key`, with the trace records of
    // [trace_from, key.frame) beside it (count = key.frame - trace_from; none when trace_from < 0; trace_input: the
    // input hash of frames [0, trace_from)). A snapshot of the key held already keeps its file and the new one
    // goes. Then makes room (below). False: nothing was taken (the file is gone).
    //
    // Over its size the folder loses what was used longest ago, never a pinned snapshot or the pack of a world in
    // use: a pack goes whole, loose snapshots one at a time. Where
    // several were last used together (one record's, looked up in one go) the one goes whose loss leaves the
    // smallest gap between its neighbours, never the first or the last of them, so what stays is spread evenly.
    // The trace records of a snapshot that goes are joined to those of every snapshot whose trace started at it, so
    // the trace up to a later snapshot stays whole, as long as the joined trace is smaller than that snapshot's file;
    // past that the later snapshot loses its trace (a record opened later then plays from the snapshot before it).
    //
    // written: the bytes the engine wrote for the state (SAVED's): its file and the collision surface files it made
    // for it (surface-*.bin), which the snapshots of a level share. Those count towards the folder's size and stay
    // while any snapshot is left; with the last one they all go.
    bool adopt(const std::string& name, const SnapKey& key, uint64_t written, int64_t trace_from, uint64_t trace_input,
               const bts_trace_record* records);
    // A file an engine of `world` wrote that nothing fits (a cancelled run's): removed.
    void discard(uint64_t world, const std::string& name);
    // A snapshot that proved unusable (a restore of it was refused): removed with its trace.
    void remove(const SnapKey& key);
    // The trace records beside a snapshot (key.frame - trace_from of them); false when they do not read.
    bool trace(const Entry& e, std::vector<bts_trace_record>& out) const;
    // While pinned (a restore of it is under way) a file is not removed for size. A Pin holds one for as long as it
    // lives, so a run that is dropped while its restore is out lets go by itself.
    class Pin {
    public:
        Pin() = default;
        Pin(SnapStore& store, const SnapKey& key) : store_(&store), name_(name_of(key)) { store.pinned_.insert(name_); }
        Pin(Pin&& o) noexcept : store_(o.store_), name_(std::move(o.name_)) { o.store_ = nullptr; }
        Pin& operator=(Pin&& o) noexcept {
            release();
            store_ = o.store_, name_ = std::move(o.name_);
            o.store_ = nullptr;
            return *this;
        }
        ~Pin() { release(); }
        void release() {
            if (!store_) return;
            if (auto it = store_->pinned_.find(name_); it != store_->pinned_.end()) store_->pinned_.erase(it);
            store_ = nullptr;
        }

    private:
        SnapStore* store_ = nullptr;
        std::string name_;
    };

    uint64_t bytes() const { return total_; }   // loose files and packs together
    size_t count() const;                       // the snapshots held, loose or in a pack
    uint64_t budget() const { return budget_; }
    // Raised by every change of what the folder holds (callers cache fit() by it).
    uint64_t generation() const { return generation_; }

    static std::string name_of(const SnapKey& key);  // <world>-<frame>-<input>.snap

private:
    struct Held {
        Entry e;
        std::chrono::system_clock::time_point used;
    };
    struct Item {   // one file of a pack
        std::string name;
        uint64_t size = 0;
        bool operator==(const Item&) const = default;
    };
    struct Pack {
        std::string file;  // its name in the store folder
        uint64_t world = 0;
        uint64_t bytes = 0, body = 0;   // the file's size; where its zstd stream starts
        std::chrono::system_clock::time_point used;
        std::vector<Item> items;        // in the stream's order
        std::vector<SnapKey> snaps;     // the snapshots among them
    };
    void scan();
    void scan_world(uint64_t world);
    bool load_loose(uint64_t world, const std::string& name);
    void evict();
    void erase(const std::string& name);
    void drop_loose(uint64_t world);
    bool write_trace(Held& h, int64_t from, uint64_t from_input, const bts_trace_record* records);
    fs::path world_dir(uint64_t world) const;
    fs::path path_of(const Entry& e) const { return world_dir(e.key.world) / path_from_utf8(e.file); }
    static bool read_pack(const fs::path& file, Pack& out);
    bool write_pack(const std::string& name, uint64_t world, const std::vector<Item>& items, Pack& out) const;
    bool unpack(Pack& pack);
    void remove_pack(const std::string& file);

    fs::path dir_;
    uint64_t budget_ = 0, total_ = 0, generation_ = 1;
    std::map<uint64_t, uint64_t> shared_;  // by world: its loose surface files' bytes, part of total_
    std::map<uint64_t, int> holds_;        // by world: the sessions and views using it
    mutable size_t count_ = 0;             // count() as of generation count_at_
    mutable uint64_t count_at_ = 0;
    std::map<std::string, Pack> packs_;    // by file name
    std::map<std::string, Held> entries_;  // the loose snapshots, by file name
    std::map<uint64_t, std::map<int64_t, std::set<std::string>>> by_world_;  // world -> frame -> names
    std::multiset<std::string> pinned_;
};

}  // namespace bts
