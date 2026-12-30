#include "snapstore.hpp"

#include <miniz.h>
#include <zstd.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <regex>

namespace bts {

namespace {

constexpr uint64_t kFnvStart = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;
constexpr char kTraceMagic[8] = {'B', 'T', 'S', 'S', 'E', 'G', '3', 0};
constexpr char kPackMagic[8] = {'B', 'T', 'S', 'P', 'A', 'C', 'K', '1'};
// A pack's stream: level 1 with long-distance matching in a 16 MB window. Neighbouring snapshots are mostly the
// same bytes a few megabytes apart, which the long matcher finds and the level's own window does not.
constexpr int kPackLevel = 1, kPackWindowLog = 24;

// A pack: this header, the table (per file: its size as uint64, its name's length as uint16, the name), then one
// zstd stream of the files' bytes in the table's order.
struct PackHeader {
    char magic[8];
    uint32_t count;
    uint32_t table_bytes;
    uint64_t plain_bytes;
};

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

std::string world_name(uint64_t world) {
    char name[24];
    std::snprintf(name, sizeof name, "%016" PRIx64, world);
    return name;
}

bool parse_world(const std::string& name, uint64_t& world) {
    unsigned long long w = 0;
    int used = 0;
    if (name.size() != 16 || std::sscanf(name.c_str(), "%16llx%n", &w, &used) != 1 || used != 16) return false;
    world = w;
    return world_name(world) == name;
}

bool is_surface(const std::string& name) { return name.rfind("surface-", 0) == 0 && name.ends_with(".bin"); }

void touch(const fs::path& p) {
    std::error_code ec;
    fs::last_write_time(p, fs::file_time_type::clock::now(), ec);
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

uint64_t record_slot(const Record& r) {
    return hash_text(input_hash_start(), r.tas_path.empty() ? r.name : path_to_utf8(r.tas_path));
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

SnapshotFiles snapshot_files(const fs::path& dir, bool clear) {
    // Check each component of the absolute path, including a link above a custom snapshot folder.
    fs::path prefix = dir.root_path();
    for (const auto& part : dir.relative_path()) {
        prefix /= part;
        if (!fs::is_directory(fs::symlink_status(prefix))) return {};
    }

    // Only names the writers produce, including interrupted writes and unpacks. The folder may be shared with
    // unrelated files. An engine's tag is bts-<pid>-<counter>.
    const std::regex pack(R"([0-9a-f]{16}-[0-9a-f]{16}\.pack(\.part)?)");
    const std::string tag = "bts-[1-9][0-9]{0,9}-[1-9][0-9]{0,9}";
    const std::regex pending(tag + R"(-[1-9][0-9]{0,9}\.snap(\.part)?)");
    const std::regex surface("surface-[0-9a-f]{16}-(0|[1-9][0-9]{0,19})\\.bin"
                             "(\\.unpack(\\.tmp)?|\\." + tag + "\\.part)?");
    auto loose = [&](uint64_t world, std::string name) {
        if (name.starts_with("bts-")) return std::regex_match(name, pending);
        if (name.starts_with("surface-")) return std::regex_match(name, surface);
        if (name.ends_with(".unpack.tmp") || name.ends_with(".trc.tmp")) name.erase(name.rfind('.'));
        if (name.ends_with(".unpack")) name.erase(name.rfind('.'));
        if (name.ends_with(".trc")) name.replace(name.rfind('.'), std::string::npos, ".snap");
        SnapKey key;
        return parse_name(name, key) && key.world == world;
    };

    SnapshotFiles size;
    std::string errors;
    auto report = [&](const fs::path& path, std::error_code ec) {
        if (!ec || ec == std::errc::no_such_file_or_directory) return;
        if (!errors.empty()) errors += '\n';
        errors += path_to_utf8(path) + ": " + ec.message();
    };
    auto file = [&](const fs::directory_entry& entry) {
        std::error_code ec;
        if (clear) {
            fs::remove(entry.path(), ec);
        } else {
            const auto bytes = entry.file_size(ec);
            if (!ec) ++size.count, size.bytes += bytes;
        }
        report(entry.path(), ec);
    };
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path path = it->path();
        const std::string name = path_to_utf8(path.filename());
        uint64_t world = 0;
        const bool is_world = parse_world(name, world);
        if (!is_world && !std::regex_match(name, pack)) continue;
        const auto status = it->symlink_status(ec);
        report(path, ec);
        if (!is_world && fs::is_regular_file(status)) {
            file(*it);
        } else if (is_world && fs::is_directory(status)) {
            bool found = false;
            std::error_code err;
            for (fs::directory_iterator entry(path, err); !err && entry != end; entry.increment(err)) {
                if (!loose(world, path_to_utf8(entry->path().filename()))) continue;
                if (fs::is_regular_file(entry->symlink_status(err))) {
                    found = true;
                    file(*entry);
                }
                report(entry->path(), err);
            }
            report(path, err);
            if (clear && found) fs::remove(path, err);  // only succeeds if empty
        }
    }
    report(dir, ec);
    if (!errors.empty()) fail(BTS_E_IO, errors);
    return size;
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

fs::path SnapStore::world_dir(uint64_t world) const { return dir_ / world_name(world); }

fs::path SnapStore::dir_of(uint64_t world) {
    const fs::path dir = world_dir(world);
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

// What the folder holds: the packs, and per world a folder of loose files (a session that ended without closing
// leaves its own). Half a pack that is old goes; no other file of the folder is touched (the folder is the user's
// to name, and may hold what is not the store's).
void SnapStore::scan() {
    entries_.clear();
    by_world_.clear();
    pinned_.clear();
    packs_.clear();
    shared_.clear();
    total_ = 0;
    ++generation_;
    std::error_code ec;
    const auto now = std::chrono::system_clock::now();
    std::vector<fs::path> strays;
    std::vector<uint64_t> worlds;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        const std::string name = path_to_utf8(p.filename());
        uint64_t world = 0;
        if (it->is_directory(ec)) {
            if (parse_world(name, world)) worlds.push_back(world);
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        Pack pack;
        if (p.extension() == ".pack" && read_pack(p, pack)) {
            total_ += pack.bytes;
            packs_.emplace(name, std::move(pack));
        } else if (name.ends_with(".pack.part") && now - file_time(p) > std::chrono::hours(1)) {
            strays.push_back(p);
        }
    }
    for (const fs::path& p : strays) fs::remove(p, ec);
    for (uint64_t world : worlds) scan_world(world);
    evict();
}

// A loose snapshot file of a world's folder, with the trace beside it, into the index. False: no snapshot's name.
bool SnapStore::load_loose(uint64_t world, const std::string& name) {
    SnapKey key;
    if (!parse_name(name, key) || key.world != world) return false;
    if (entries_.count(name)) return true;
    const fs::path p = world_dir(world) / path_from_utf8(name);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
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
    return true;
}

// A world's folder: its snapshots under their own names and its surface files. Anything else there that is old (a
// file an engine wrote for a session that ended without the core naming it, half a file) goes, and so does a trace
// file without its snapshot. A folder without a snapshot is nothing.
void SnapStore::scan_world(uint64_t world) {
    const fs::path dir = world_dir(world);
    std::error_code ec;
    const auto now = std::chrono::system_clock::now();
    std::vector<fs::path> strays, traces;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path p = it->path();
        const std::string name = path_to_utf8(p.filename());
        if (load_loose(world, name)) continue;
        if (is_surface(name)) {
            const uint64_t n = file_bytes(p);   // a collision surface the world's snapshots share
            shared_[world] += n, total_ += n;
        } else if (p.extension() == ".trc") {
            traces.push_back(p);
        } else if (now - file_time(p) > std::chrono::hours(1)) {
            strays.push_back(p);
        }
    }
    for (fs::path snap : traces) {
        const fs::path trace = snap;
        snap.replace_extension(".snap");
        if (!entries_.count(path_to_utf8(snap.filename()))) strays.push_back(trace);
    }
    for (const fs::path& p : strays) fs::remove(p, ec);
    if (!by_world_.count(world)) drop_loose(world);
}

void SnapStore::hold(uint64_t world) { ++holds_[world]; }

void SnapStore::release(uint64_t world) {
    auto it = holds_.find(world);
    if (it == holds_.end() || --it->second > 0) return;
    holds_.erase(it);
    drop_loose(world);
}

// Every loose file of a world, and its folder.
void SnapStore::drop_loose(uint64_t world) {
    if (auto w = by_world_.find(world); w != by_world_.end()) {
        for (const auto& [frame, names] : w->second)
            for (const std::string& n : names) {
                total_ -= std::min(total_, entries_[n].e.bytes);
                entries_.erase(n);
            }
        by_world_.erase(w);
    }
    if (auto s = shared_.find(world); s != shared_.end()) {
        total_ -= std::min(total_, s->second);
        shared_.erase(s);
    }
    // the folder's files, then the folder (a world's folder holds files only; anything else there is not the store's)
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(world_dir(world), ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) files.push_back(it->path());
    for (const fs::path& p : files) fs::remove(p, ec);
    fs::remove(world_dir(world), ec);
    ++generation_;
}

size_t SnapStore::count() const {
    if (count_at_ == generation_) return count_;
    size_t n = entries_.size();
    std::set<std::string> seen;
    for (const auto& [file, pack] : packs_)
        for (const SnapKey& key : pack.snaps) {
            const std::string name = name_of(key);
            if (!entries_.count(name) && seen.insert(name).second) ++n;
        }
    count_ = n, count_at_ = generation_;
    return n;
}

// ---------------------------------------------------------------------------------------------------------------------
// Packs

bool SnapStore::read_pack(const fs::path& file, Pack& out) {
    const std::string name = path_to_utf8(file.filename());
    unsigned long long world = 0, slot = 0;
    if (std::sscanf(name.c_str(), "%16llx-%16llx.pack", &world, &slot) != 2) return false;
    std::ifstream in(file, std::ios::binary);
    PackHeader h{};
    if (!in.read(reinterpret_cast<char*>(&h), sizeof h) || std::memcmp(h.magic, kPackMagic, sizeof h.magic) ||
        h.table_bytes > (64u << 20))
        return false;
    std::vector<char> table(h.table_bytes);
    if (!in.read(table.data(), static_cast<std::streamsize>(table.size()))) return false;
    out = Pack{};
    out.file = name;
    out.world = world;
    size_t at = 0;
    uint64_t plain = 0;
    for (uint32_t i = 0; i < h.count; ++i) {
        uint64_t size = 0;
        uint16_t length = 0;
        if (at + sizeof size + sizeof length > table.size()) return false;
        std::memcpy(&size, table.data() + at, sizeof size), at += sizeof size;
        std::memcpy(&length, table.data() + at, sizeof length), at += sizeof length;
        if (at + length > table.size()) return false;
        Item item{std::string(table.data() + at, length), size};
        at += length;
        // a name is a file of the world's folder and nothing else
        if (item.name.empty() || item.name.find_first_of("/\\:") != std::string::npos || item.name[0] == '.') return false;
        SnapKey key;
        if (parse_name(item.name, key)) {
            if (key.world != world) return false;
            out.snaps.push_back(key);
        }
        plain += size;
        out.items.push_back(std::move(item));
    }
    if (at != table.size() || plain != h.plain_bytes) return false;
    out.body = sizeof h + table.size();
    out.bytes = file_bytes(file);
    out.used = file_time(file);
    return out.bytes > out.body;
}

// The files `items` of a world's folder as the pack `name`, written beside its name and moved there.
bool SnapStore::write_pack(const std::string& name, uint64_t world, const std::vector<Item>& items, Pack& out) const {
    std::vector<char> table;
    PackHeader h{};
    std::memcpy(h.magic, kPackMagic, sizeof h.magic);
    h.count = static_cast<uint32_t>(items.size());
    for (const Item& item : items) {
        const uint16_t length = static_cast<uint16_t>(item.name.size());
        const char* p = reinterpret_cast<const char*>(&item.size);
        table.insert(table.end(), p, p + sizeof item.size);
        p = reinterpret_cast<const char*>(&length);
        table.insert(table.end(), p, p + sizeof length);
        table.insert(table.end(), item.name.begin(), item.name.end());
        h.plain_bytes += item.size;
    }
    h.table_bytes = static_cast<uint32_t>(table.size());
    const fs::path file = dir_ / path_from_utf8(name);
    fs::path part = file;
    part += ".part";
    std::error_code ec;
    const std::unique_ptr<ZSTD_CCtx, size_t (*)(ZSTD_CCtx*)> ctx(ZSTD_createCCtx(), ZSTD_freeCCtx);
    bool ok = ctx != nullptr;
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(&h), sizeof h);
        f.write(table.data(), static_cast<std::streamsize>(table.size()));
        if (ok) {
            ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_compressionLevel, kPackLevel);
            ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_enableLongDistanceMatching, 1);
            ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_windowLog, kPackWindowLog);
        }
        std::vector<char> buf(ZSTD_CStreamOutSize());
        // one input after the other, the last call ending the frame
        auto feed = [&](const uint8_t* data, size_t size, bool last) {
            ZSTD_inBuffer src{data, size, 0};
            for (;;) {
                ZSTD_outBuffer dst{buf.data(), buf.size(), 0};
                const size_t left = ZSTD_compressStream2(ctx.get(), &dst, &src, last ? ZSTD_e_end : ZSTD_e_continue);
                if (ZSTD_isError(left)) return false;
                f.write(buf.data(), static_cast<std::streamsize>(dst.pos));
                if (last ? left == 0 : src.pos == src.size) return true;
            }
        };
        for (size_t i = 0; ok && i < items.size(); ++i) {
            std::vector<uint8_t> data;
            try {
                data = read_file(world_dir(world) / path_from_utf8(items[i].name));
            } catch (const std::exception&) {
                ok = false;
            }
            ok = ok && data.size() == items[i].size && feed(data.data(), data.size(), false);
        }
        ok = ok && feed(nullptr, 0, true);
        f.close();
        ok = ok && !f.fail();
    }
    if (ok) fs::rename(part, file, ec);
    if (!ok || ec) {
        fs::remove(part, ec);
        return false;
    }
    return read_pack(file, out);
}

// A pack's files into its world's folder (one that is there already stays as it is), its snapshots into the index.
bool SnapStore::unpack(Pack& pack) {
    std::vector<uint8_t> data;
    try {
        data = read_file(dir_ / path_from_utf8(pack.file));
    } catch (const std::exception&) {
        return false;
    }
    if (data.size() <= pack.body) return false;
    const fs::path dir = dir_of(pack.world);
    const std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> ctx(ZSTD_createDCtx(), ZSTD_freeDCtx);
    if (!ctx) return false;
    std::error_code ec;
    size_t item = 0;
    std::vector<uint8_t> cur;
    bool ok = true;
    // the stream's bytes fill one file after the other
    auto finish = [&] {
        while (ok && item < pack.items.size() && cur.size() == pack.items[item].size) {
            const Item& it = pack.items[item];
            const fs::path file = dir / path_from_utf8(it.name);
            if (!fs::exists(file, ec)) {
                fs::path part = file;
                part += ".unpack";
                try {
                    write_file(part, cur.data(), cur.size());
                    fs::rename(part, file, ec);
                    if (ec) fs::remove(part, ec);
                    else if (is_surface(it.name)) shared_[pack.world] += it.size, total_ += it.size;
                } catch (const std::exception&) {
                    ok = false;
                }
            }
            cur.clear();
            ++item;
        }
    };
    finish();   // empty files at the start
    std::vector<uint8_t> buf(ZSTD_DStreamOutSize());
    ZSTD_inBuffer src{data.data() + pack.body, data.size() - pack.body, 0};
    while (ok && item < pack.items.size()) {
        ZSTD_outBuffer dst{buf.data(), buf.size(), 0};
        const size_t left = ZSTD_decompressStream(ctx.get(), &dst, &src);
        if (ZSTD_isError(left) || (dst.pos == 0 && src.pos == src.size)) {
            ok = false;   // the stream is damaged, or ends before the files do
            break;
        }
        for (size_t at = 0; ok && at < dst.pos;) {
            if (item >= pack.items.size()) {
                ok = false;
                break;
            }
            const size_t take = std::min<uint64_t>(dst.pos - at, pack.items[item].size - cur.size());
            cur.insert(cur.end(), buf.data() + at, buf.data() + at + take);
            at += take;
            finish();
        }
    }
    // whatever was written whole is a snapshot like any other; half a pack still serves
    for (const SnapKey& key : pack.snaps) load_loose(pack.world, name_of(key));
    pack.used = std::chrono::system_clock::now();
    touch(dir_ / path_from_utf8(pack.file));
    ++generation_;
    return ok;
}

void SnapStore::remove_pack(const std::string& file) {
    auto it = packs_.find(file);
    if (it == packs_.end()) return;
    std::error_code ec;
    fs::remove(dir_ / path_from_utf8(file), ec);
    total_ -= std::min(total_, it->second.bytes);
    packs_.erase(it);
    ++generation_;
}

void SnapStore::unpack_for(uint64_t world, const std::vector<bts_frame>& frames) {
    // the frames at which a pack of the world holds a snapshot, and the names the record's input gives them
    std::set<int64_t> at;
    for (const auto& [file, pack] : packs_)
        if (pack.world == world)
            for (const SnapKey& key : pack.snaps) at.insert(key.frame);
    std::set<std::string> fits;
    uint64_t h = input_hash_start();
    int64_t done = 0;
    for (int64_t frame : at) {
        if (frame > static_cast<int64_t>(frames.size())) break;
        for (; done < frame; ++done) h = input_hash_add(h, frames[static_cast<size_t>(done)]);
        fits.insert(name_of(SnapKey{world, frame, h}));
    }
    bool any = false;
    for (auto& [file, pack] : packs_) {
        if (pack.world != world) continue;
        const bool wanted = std::any_of(pack.snaps.begin(), pack.snaps.end(), [&](const SnapKey& key) {
            const std::string name = name_of(key);
            return fits.count(name) && !entries_.count(name);
        });
        if (wanted) unpack(pack), any = true;
    }
    if (any) evict();
}

void SnapStore::pack(uint64_t world, uint64_t slot, const std::vector<bts_frame>& frames) {
    char name[48];
    std::snprintf(name, sizeof name, "%016" PRIx64 "-%016" PRIx64 ".pack", world, slot);
    const fs::path dir = world_dir(world);
    std::vector<Item> items;
    for (const Entry& e : fit(world, frames)) {
        const fs::path snap = dir / path_from_utf8(e.file);
        items.push_back({e.file, file_bytes(snap)});
        if (e.trace_from >= 0) items.push_back({path_to_utf8(trace_path(snap).filename()), file_bytes(trace_path(snap))});
    }
    if (items.empty()) {
        remove_pack(name);
        return;
    }
    std::vector<Item> surfaces;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (const std::string n = path_to_utf8(it->path().filename()); is_surface(n))
            surfaces.push_back({n, file_bytes(it->path())});
    // the surfaces first: every snapshot that unpacks from a pack cut short then has the ones it names
    std::sort(surfaces.begin(), surfaces.end(), [](const Item& a, const Item& b) { return a.name < b.name; });
    items.insert(items.begin(), surfaces.begin(), surfaces.end());
    if (auto old = packs_.find(name); old != packs_.end() && old->second.items == items) {
        old->second.used = std::chrono::system_clock::now();   // nothing changed since it was unpacked
        touch(dir_ / path_from_utf8(name));
        return;
    }
    Pack made;
    if (!write_pack(name, world, items, made)) return;   // the pack there before, if any, stays
    if (auto old = packs_.find(name); old != packs_.end()) total_ -= std::min(total_, old->second.bytes);
    total_ += made.bytes;
    packs_[name] = std::move(made);
    ++generation_;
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
            fs::last_write_time(path_of(held.e), fs::file_time_type::clock::now(), ec);
        }
        held.used = now;
        out.push_back(held.e);
    }
    return out;
}

// The trace records of [from, h's frame) beside the snapshot. False: none is there afterwards.
bool SnapStore::write_trace(Held& h, int64_t from, uint64_t from_input, const bts_trace_record* records) {
    const fs::path file = trace_path(path_of(h.e));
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
    const fs::path written = world_dir(key.world) / path_from_utf8(name);
    // what the engine wrote beyond the state's own file are surface files, whatever becomes of the state
    const uint64_t own = file_bytes(written);
    if (written_bytes > own) shared_[key.world] += written_bytes - own, total_ += written_bytes - own;
    const std::string final_name = name_of(key);
    const fs::path file = world_dir(key.world) / final_name;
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

void SnapStore::discard(uint64_t world, const std::string& name) {
    std::error_code ec;
    fs::remove(world_dir(world) / path_from_utf8(name), ec);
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
                // ...as long as the joined trace stays smaller than the snapshot it lies beside, both as stored (the
                // records deflated): a folder too small for a record's trace keeps the snapshots (an edit needs them)
                // and lets the trace go.
                const uint64_t snap = file_bytes(path_of(next.e));
                const uint64_t joined = file_bytes(trace_path(path_of(gone))) + file_bytes(trace_path(path_of(next.e)));
                if (have && trace(next.e, rest) && joined <= snap) {
                    std::vector<bts_trace_record> all = own;
                    all.insert(all.end(), rest.begin(), rest.end());
                    write_trace(next, gone.trace_from, gone.trace_input, all.data());
                } else {
                    write_trace(next, -1, 0, nullptr);
                }
            }
        }
    std::error_code ec;
    const fs::path file = path_of(gone);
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
    // a world nothing uses and without a snapshot: its surface files and its folder go
    if (!by_world_.count(gone.key.world) && !holds_.count(gone.key.world)) drop_loose(gone.key.world);
}

// Over the size, what was used longest ago goes. A pack of a world nothing uses goes whole. Of the loose snapshots
// used longest ago (those of one time of use: one record's, looked up together), the one whose loss leaves the
// smallest gap between its neighbours goes, never the first or the last of them; a group of one or two loses its
// older one. Then the next, until the folder fits.
void SnapStore::evict() {
    while (budget_ && total_ > budget_) {
        bool any = false;
        std::chrono::system_clock::time_point when{};
        for (const auto& [name, h] : entries_)
            if (!pinned_.count(name) && (!any || h.used < when)) any = true, when = h.used;
        const Pack* oldest = nullptr;
        for (const auto& [file, pack] : packs_)
            if (!holds_.count(pack.world) && (!oldest || pack.used < oldest->used)) oldest = &pack;
        if (oldest && (!any || oldest->used <= when)) {
            remove_pack(std::string(oldest->file));
            continue;
        }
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
        data = read_file(trace_path(path_of(e)));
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
