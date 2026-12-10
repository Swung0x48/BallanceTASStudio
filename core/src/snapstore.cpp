#include "snapstore.hpp"

#include <miniz.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>

namespace bts {

namespace {

constexpr uint64_t kFnvStart = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;
constexpr char kTraceMagic[8] = {'B', 'T', 'S', 'S', 'E', 'G', '3', 0};

struct TraceHeader {
    char magic[8];
    uint32_t record_size;
    uint32_t reserved;
    int64_t from, to;
    uint64_t from_input;  // input_hash of frames [0, from)
};

fs::path trace_path(const fs::path& snap) {
    fs::path p = snap;
    p.replace_extension(".trc");
    return p;
}

uint64_t file_bytes(const fs::path& p) {
    std::error_code ec;
    const auto n = fs::file_size(p, ec);
    return ec ? 0 : static_cast<uint64_t>(n);
}

std::chrono::system_clock::time_point file_time(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return {};
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
}

// <world:16 hex>-<frame>-<input:16 hex>.snap
bool parse_name(const std::string& name, SnapKey& key) {
    unsigned long long world = 0, input = 0;
    long long frame = 0;
    int used = 0;
    if (std::sscanf(name.c_str(), "%16llx-%lld-%16llx.snap%n", &world, &frame, &input, &used) != 3 ||
        used != static_cast<int>(name.size()) || frame <= 0 || name.size() < 16 + 1 + 1 + 1 + 16 + 5 || name[16] != '-')
        return false;
    key = SnapKey{world, frame, input};
    return SnapStore::name_of(key) == name;
}

}  // namespace

uint64_t hash_mix(uint64_t h, const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) h = (h ^ p[i]) * kFnvPrime;
    return h;
}

uint64_t hash_text(uint64_t h, const std::string& text) {
    const uint64_t n = text.size();
    return hash_mix(hash_mix(h, &n, sizeof n), text.data(), text.size());
}

uint64_t input_hash_start() { return kFnvStart; }

uint64_t input_hash_add(uint64_t h, const bts_frame& f) {
    // the frame's own fields, not its padding
    h = hash_mix(h, &f.delta_ms, sizeof f.delta_ms);
    return hash_mix(h, &f.keys, sizeof f.keys);
}

uint64_t hash_file_identity(uint64_t h, const fs::path& path) {
    std::error_code ec;
    const uint64_t size = static_cast<uint64_t>(fs::file_size(path, ec));
    const int64_t time = ec ? -1 : static_cast<int64_t>(fs::last_write_time(path, ec).time_since_epoch().count());
    h = hash_text(h, path_to_utf8(path.filename()));
    h = hash_mix(h, &size, sizeof size);
    return hash_mix(h, &time, sizeof time);
}

uint64_t game_identity(const fs::path& game_root) {
    uint64_t h = kFnvStart;
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::directory_iterator it(game_root, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) files.push_back(it->path());
    for (fs::recursive_directory_iterator it(game_root / "3D Entities", ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) files.push_back(it->path());
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files) {
        h = hash_text(h, path_to_utf8(f.lexically_relative(game_root)));
        h = hash_file_identity(h, f);
    }
    return h;
}

std::string SnapStore::name_of(const SnapKey& key) {
    char name[80];
    std::snprintf(name, sizeof name, "%016" PRIx64 "-%" PRId64 "-%016" PRIx64 ".snap", key.world, key.frame, key.input);
    return name;
}

SnapStore& SnapStore::open(const fs::path& folder, uint64_t budget_bytes) {
    // One object per folder for the life of the process: every session and view of a folder shares its index.
    static std::map<fs::path, std::unique_ptr<SnapStore>> stores;
    const fs::path dir = fs::absolute(folder).lexically_normal();
    std::unique_ptr<SnapStore>& slot = stores[dir];
    if (!slot) slot.reset(new SnapStore);
    SnapStore& store = *slot;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (store.dir_ != dir) {
        store.dir_ = dir;
        store.scan();
    }
    if (store.budget_ != budget_bytes) {
        store.budget_ = budget_bytes;
        store.evict();
    }
    return store;
}

// What the folder holds: the snapshots under their own names. Anything else there that is old (a file an engine wrote
// for a session that ended without the core naming it, half a file) goes.
void SnapStore::scan() {
    entries_.clear();
    by_world_.clear();
    pinned_.clear();
    total_ = shared_ = 0;
    ++generation_;
    std::error_code ec;
    const auto now = std::chrono::system_clock::now();
    std::vector<fs::path> strays;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path p = it->path();
        const std::string name = path_to_utf8(p.filename());
        SnapKey key;
        if (parse_name(name, key)) {
            Held h;
            h.e.key = key;
            h.e.file = name;
            h.e.bytes = file_bytes(p);
            h.used = file_time(p);
            std::ifstream in(trace_path(p), std::ios::binary);
            TraceHeader th{};
            if (in.read(reinterpret_cast<char*>(&th), sizeof th) && !std::memcmp(th.magic, kTraceMagic, sizeof th.magic) &&
                th.record_size == sizeof(bts_trace_record) && th.to == key.frame && th.from >= 0 && th.from < th.to) {
                h.e.trace_from = th.from;
                h.e.trace_input = th.from_input;
                h.e.bytes += file_bytes(trace_path(p));
            }
            total_ += h.e.bytes;
            by_world_[key.world][key.frame].insert(name);
            entries_.emplace(name, std::move(h));
        } else if (name.rfind("surface-", 0) == 0 && p.extension() == ".bin") {
            shared_ += file_bytes(p);   // a collision surface the snapshots share
        } else if (p.extension() != ".trc" && now - file_time(p) > std::chrono::hours(1)) {
            strays.push_back(p);
        }
    }
    // a trace file without its snapshot is nothing
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        fs::path snap = it->path();
        if (snap.extension() != ".trc") continue;
        snap.replace_extension(".snap");
        if (!entries_.count(path_to_utf8(snap.filename()))) strays.push_back(it->path());
    }
    for (const fs::path& p : strays) fs::remove(p, ec);
    total_ += shared_;
    if (entries_.empty()) drop_shared();
    evict();
}

std::vector<SnapStore::Entry> SnapStore::fit(uint64_t world, const std::vector<bts_frame>& frames) {
    std::vector<Entry> out;
    auto w = by_world_.find(world);
    if (w == by_world_.end()) return out;
    const auto now = std::chrono::system_clock::now();
    uint64_t h = input_hash_start();
    int64_t at = 0;
    const int64_t n = static_cast<int64_t>(frames.size());
    for (auto& [frame, names] : w->second) {
        if (frame > n) break;
        for (; at < frame; ++at) h = input_hash_add(h, frames[static_cast<size_t>(at)]);
        const auto it = names.find(name_of(SnapKey{world, frame, h}));
        if (it == names.end()) continue;
        Held& held = entries_[*it];
        // the file's own time follows now and then, so the order of use outlives the process
        if (now - held.used > std::chrono::minutes(10)) {
            std::error_code ec;
            fs::last_write_time(dir_ / path_from_utf8(held.e.file), fs::file_time_type::clock::now(), ec);
        }
        held.used = now;
        out.push_back(held.e);
    }
    return out;
}

// The trace records of [from, h's frame) beside the snapshot. False: none is there afterwards.
bool SnapStore::write_trace(Held& h, int64_t from, uint64_t from_input, const bts_trace_record* records) {
    const fs::path file = trace_path(dir_ / path_from_utf8(h.e.file));
    std::error_code ec;
    if (h.e.trace_from >= 0) {
        const uint64_t was = file_bytes(file);
        h.e.bytes -= std::min(h.e.bytes, was);
        total_ -= std::min(total_, was);
        h.e.trace_from = -1;
    }
    if (from < 0 || from >= h.e.key.frame || !records) {
        fs::remove(file, ec);
        return false;
    }
    const size_t count = static_cast<size_t>(h.e.key.frame - from);
    mz_ulong packed = mz_compressBound(static_cast<mz_ulong>(count * sizeof(bts_trace_record)));
    std::vector<uint8_t> out(sizeof(TraceHeader) + packed);
    TraceHeader th{};
    std::memcpy(th.magic, kTraceMagic, sizeof th.magic);
    th.record_size = sizeof(bts_trace_record);
    th.from = from, th.to = h.e.key.frame;
    th.from_input = from_input;
    std::memcpy(out.data(), &th, sizeof th);
    // the records deflated (neighbouring frames differ little)
    if (mz_compress2(out.data() + sizeof th, &packed, reinterpret_cast<const unsigned char*>(records),
                     static_cast<mz_ulong>(count * sizeof(bts_trace_record)), 1) != MZ_OK) {
        fs::remove(file, ec);
        return false;
    }
    out.resize(sizeof th + packed);
    try {
        write_file(file, out.data(), out.size());
    } catch (const std::exception&) {
        fs::remove(file, ec);
        return false;  // a snapshot without its trace still serves an edit
    }
    h.e.trace_from = from;
    h.e.trace_input = from_input;
    h.e.bytes += out.size();
    total_ += out.size();
    return true;
}

bool SnapStore::adopt(const std::string& name, const SnapKey& key, uint64_t written_bytes, int64_t trace_from,
                      uint64_t trace_input, const bts_trace_record* records) {
    std::error_code ec;
    const fs::path written = dir_ / path_from_utf8(name);
    // what the engine wrote beyond the state's own file are surface files, whatever becomes of the state
    const uint64_t own = file_bytes(written);
    if (written_bytes > own) shared_ += written_bytes - own, total_ += written_bytes - own;
    const std::string final_name = name_of(key);
    const fs::path file = dir_ / final_name;
    if (entries_.count(final_name)) {  // the same snapshot again (another engine, an earlier session): one is enough
        fs::remove(written, ec);
        entries_[final_name].used = std::chrono::system_clock::now();
        return true;
    }
    fs::rename(written, file, ec);
    if (ec) {
        fs::remove(written, ec);
        return false;
    }
    Held h;
    h.e.key = key;
    h.e.file = final_name;
    h.e.bytes = file_bytes(file);
    h.used = std::chrono::system_clock::now();
    total_ += h.e.bytes;
    write_trace(h, trace_from, trace_input, records);
    by_world_[key.world][key.frame].insert(final_name);
    entries_.emplace(final_name, std::move(h));
    ++generation_;
    evict();
    return entries_.count(final_name) != 0;
}

void SnapStore::discard(const std::string& name) {
    std::error_code ec;
    fs::remove(dir_ / path_from_utf8(name), ec);
}

void SnapStore::remove(const SnapKey& key) { erase(name_of(key)); }

void SnapStore::erase(const std::string& name) {
    auto it = entries_.find(name);
    if (it == entries_.end()) return;
    const Entry gone = it->second.e;
    // Its trace goes on in every snapshot whose trace started at it: theirs then starts where its own did (or they
    // have none, when it had none).
    std::vector<bts_trace_record> own;
    const bool have = trace(gone, own);
    if (auto w = by_world_.find(gone.key.world); w != by_world_.end())
        for (auto& [frame, names] : w->second) {
            if (frame <= gone.key.frame) continue;
            for (const std::string& n : names) {
                Held& next = entries_[n];
                if (next.e.trace_from != gone.key.frame || next.e.trace_input != gone.key.input) continue;
                std::vector<bts_trace_record> rest;
                // ...as long as the joined trace stays smaller than the snapshot it lies beside: a folder too small
                // for a record's trace keeps the snapshots (an edit needs them) and lets the trace go.
                const uint64_t snap = file_bytes(dir_ / path_from_utf8(next.e.file));
                if (have && trace(next.e, rest) && (own.size() + rest.size()) * sizeof(bts_trace_record) <= snap) {
                    std::vector<bts_trace_record> all = own;
                    all.insert(all.end(), rest.begin(), rest.end());
                    write_trace(next, gone.trace_from, gone.trace_input, all.data());
                } else {
                    write_trace(next, -1, 0, nullptr);
                }
            }
        }
    std::error_code ec;
    const fs::path file = dir_ / path_from_utf8(name);
    fs::remove(file, ec);
    fs::remove(trace_path(file), ec);
    it = entries_.find(name);
    total_ -= std::min(total_, it->second.e.bytes);
    auto& frames = by_world_[gone.key.world];
    frames[gone.key.frame].erase(name);
    if (frames[gone.key.frame].empty()) frames.erase(gone.key.frame);
    if (frames.empty()) by_world_.erase(gone.key.world);
    entries_.erase(it);
    ++generation_;
    if (entries_.empty()) drop_shared();
}

void SnapStore::drop_shared() {
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec))
        if (path_to_utf8(it->path().filename()).rfind("surface-", 0) == 0) files.push_back(it->path());
    for (const fs::path& p : files) fs::remove(p, ec);
    total_ -= std::min(total_, shared_);
    shared_ = 0;
}

// Over the size: of the snapshots used longest ago (those of one time of use: one record's, looked up together), the
// one whose loss leaves the smallest gap between its neighbours goes, never the first or the last of them; a group
// of one or two loses its older one. Then the next, until the folder fits.
void SnapStore::evict() {
    while (budget_ && total_ > budget_) {
        bool any = false;
        std::chrono::system_clock::time_point when{};
        for (const auto& [name, h] : entries_)
            if (!pinned_.count(name) && (!any || h.used < when)) any = true, when = h.used;
        if (!any) return;
        std::vector<const Held*> group;   // by world, then frame
        for (const auto& [name, h] : entries_)
            if (!pinned_.count(name) && h.used == when) group.push_back(&h);
        std::sort(group.begin(), group.end(), [](const Held* a, const Held* b) {
            return a->e.key.world != b->e.key.world ? a->e.key.world < b->e.key.world : a->e.key.frame < b->e.key.frame;
        });
        const Held* victim = group.front();
        int64_t best = -1;
        for (size_t k = 1; k + 1 < group.size(); ++k) {
            if (group[k - 1]->e.key.world != group[k + 1]->e.key.world) continue;
            const int64_t gap = group[k + 1]->e.key.frame - group[k - 1]->e.key.frame;
            if (best < 0 || gap < best) best = gap, victim = group[k];
        }
        erase(std::string(victim->e.file));
    }
}

bool SnapStore::trace(const Entry& e, std::vector<bts_trace_record>& out) const {
    if (e.trace_from < 0) return false;
    const size_t count = static_cast<size_t>(e.key.frame - e.trace_from);
    std::vector<uint8_t> data;
    try {
        data = read_file(trace_path(dir_ / path_from_utf8(e.file)));
    } catch (const std::exception&) {
        return false;
    }
    if (data.size() < sizeof(TraceHeader)) return false;
    out.resize(count);
    mz_ulong got = static_cast<mz_ulong>(count * sizeof(bts_trace_record));
    if (count && (mz_uncompress(reinterpret_cast<unsigned char*>(out.data()), &got, data.data() + sizeof(TraceHeader),
                                static_cast<mz_ulong>(data.size() - sizeof(TraceHeader))) != MZ_OK ||
                  got != count * sizeof(bts_trace_record)))
        return false;
    return true;
}

}  // namespace bts
