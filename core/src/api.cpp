// The C boundary: argument checks, exceptions to status codes, views into core-owned memory.
#include "hash.hpp"
#include "common.hpp"
#include "compare.hpp"
#include "map.hpp"
#include "old_snapshots.hpp"
#include "project.hpp"
#include "retail.hpp"
#include "session.hpp"
#include "settings.hpp"
#include "setup.hpp"
#include "tas.hpp"
#include "view.hpp"

#include <btstudio/btstudio_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

using namespace bts;

struct bts_project {
    std::unique_ptr<Project> p;
    mutable std::string path_text;  // bts_project_path (replaced only when the path changes)
};

namespace {

// Copies an options struct of any size the caller knows (struct_size) into a zeroed struct of ours.
template <class T>
T options(const T* in) {
    T out{};
    if (in) {
        if (in->struct_size < sizeof(uint32_t)) fail(BTS_E_ARG, "options struct_size is not set");
        std::memcpy(&out, in, std::min<size_t>(in->struct_size, sizeof(T)));
    }
    out.struct_size = sizeof(T);
    return out;
}

void need(const void* p, const char* what) {
    if (!p) fail(BTS_E_ARG, std::string(what) + " is null");
}

Project& proj(bts_project* p) {
    need(p, "project");
    return *p->p;
}
const Project& proj(const bts_project* p) {
    need(p, "project");
    return *p->p;
}

std::string str(const char* s) { return s ? s : ""; }

OldSnapshots old_snapshot_files(bool clear) {
    fs::path folder;
    {
        std::lock_guard lock(settings_mutex());
        folder = old_snapshot_folder(user_settings());
    }
    return old_snapshots(folder, clear);
}

// Copies a filled result struct into the caller's, as far as the caller's struct_size reaches.
template <class T>
void give(const T& value, T* out) {
    need(out, "out");
    if (out->struct_size < sizeof(uint32_t)) fail(BTS_E_ARG, "out struct_size is not set");
    uint32_t size = std::min<uint32_t>(out->struct_size, sizeof(T));
    std::memcpy(out, &value, size);
    out->struct_size = size;
}

void windows_only() {
#ifndef _WIN32
    fail(BTS_E_UNSUPPORTED, "playback in the original game is supported on Windows only");
#endif
}

// The game copy: the argument, else the setting retail.copy; it must be a folder.
fs::path retail_copy(const char* copy) {
    std::string root = str(copy);
    if (!copy) {
        std::lock_guard lock(settings_mutex());
        root = user_settings().get("retail.copy");
    }
    if (root.empty()) fail(BTS_E_NOT_FOUND, "no game copy: the setting retail.copy is empty");
    fs::path folder = fs::absolute(path_from_utf8(root));
    if (std::string why = not_a_folder(folder); !why.empty())
        fail(BTS_E_NOT_FOUND, "the game copy " + why + ": " + path_to_utf8(folder));
    return folder;
}

// The mod by the engine rule; it must exist.
fs::path retail_mod(const char* mod_path) {
    ResolvedEngine e = resolve_engine(BTS_ENGINE_KIND_RETAIL, str(mod_path));
    fs::path mod = engine_or_fail(e);
    if (!e.exists) fail(BTS_E_NOT_FOUND, "the mod BTStudioIO is missing: " + path_to_utf8(mod));
    return mod;
}

void engine_info(const ResolvedEngine& e, bts_engine_info* out) {
    thread_local std::string path, setting, bundled, build_id;
    path = path_to_utf8(e.path), setting = e.setting, bundled = path_to_utf8(e.bundled), build_id = e.build_id;
    bts_engine_info i{sizeof i, e.kind, e.source, e.exists, path.c_str(), setting.c_str(), bundled.c_str(),
                      build_id.c_str()};
    give(i, out);
}

}  // namespace

extern "C" {

// ---------------------------------------------------------------------------------------------------------------------
// Library and settings

BTS_API uint32_t bts_api_version(void) { return BTS_API_VERSION; }
BTS_API const char* bts_last_error(void) { return last_error_text(); }

BTS_API const char* bts_status_name(bts_status s) {
    switch (s) {
        case BTS_OK: return "BTS_OK";
        case BTS_E_ARG: return "BTS_E_ARG";
        case BTS_E_IO: return "BTS_E_IO";
        case BTS_E_FORMAT: return "BTS_E_FORMAT";
        case BTS_E_ENGINE: return "BTS_E_ENGINE";
        case BTS_E_CANCELLED: return "BTS_E_CANCELLED";
        case BTS_E_BUSY: return "BTS_E_BUSY";
        case BTS_E_NOT_FOUND: return "BTS_E_NOT_FOUND";
        case BTS_E_NOT_READY: return "BTS_E_NOT_READY";
        case BTS_E_RANGE: return "BTS_E_RANGE";
        case BTS_E_RATE_MISMATCH: return "BTS_E_RATE_MISMATCH";
        case BTS_E_NOTHING: return "BTS_E_NOTHING";
        case BTS_E_TIMEOUT: return "BTS_E_TIMEOUT";
        case BTS_E_UNSUPPORTED: return "BTS_E_UNSUPPORTED";
        default: return "BTS_E_UNKNOWN";
    }
}

BTS_API bts_status bts_init(const bts_init_options* o) {
    return guard([&] {
        auto opt = options(o);
        std::lock_guard lock(settings_mutex());
        load_user_settings(opt.config_dir ? path_from_utf8(opt.config_dir) : platform_config_dir());
    });
}

BTS_API const char* bts_config_dir(void) {
    std::lock_guard lock(settings_mutex());
    thread_local std::string s;
    s.clear();
    guard([&] { s = path_to_utf8(user_config_dir()); });
    return s.c_str();
}

BTS_API const char* bts_settings_path(void) {
    std::lock_guard lock(settings_mutex());
    thread_local std::string s;
    s.clear();
    guard([&] { s = path_to_utf8(user_settings().file); });  // "" when the file does not parse
    return s.c_str();
}

BTS_API bts_status bts_settings_get(const char* key, const char** value) {
    return guard([&] {
        need(key, "key"), need(value, "value");
        std::lock_guard lock(settings_mutex());
        auto& v = user_settings().values;
        auto it = v.find(key);
        *value = it == v.end() ? nullptr : it->second.c_str();
    });
}

BTS_API bts_status bts_settings_set(const char* key, const char* value) {
    return guard([&] {
        need(key, "key");
        if (!UserSettings::known(key)) fail(BTS_E_ARG, std::string("unknown setting ") + key);
        std::lock_guard lock(settings_mutex());
        if (value)
            user_settings().values[key] = value;
        else
            user_settings().values.erase(key);
    });
}

BTS_API bts_status bts_settings_save(void) {
    return guard([&] {
        std::lock_guard lock(settings_mutex());
        user_settings().save();
    });
}

BTS_API bts_status bts_settings_version(const char** version, int32_t* state) {
    return guard([&] {
        need(version, "version"), need(state, "state");
        std::lock_guard lock(settings_mutex());
        const UserSettings& s = user_settings();
        *version = s.version.c_str();
        if (!s.exists) *state = BTS_SETTINGS_NO_FILE;
        else if (s.version.empty()) *state = BTS_SETTINGS_OLDER;
        else {
            const int c = compare_versions(s.version, BTS_VERSION);
            *state = c < 0 ? BTS_SETTINGS_OLDER : c > 0 ? BTS_SETTINGS_NEWER : BTS_SETTINGS_CURRENT;
        }
    });
}

BTS_API bts_status bts_settings_migrate(void) {
    return guard([&] {
        std::lock_guard lock(settings_mutex());
        user_settings().migrate();
    });
}

BTS_API bts_status bts_settings_clear(void) {
    return guard([&] {
        std::lock_guard lock(settings_mutex());
        clear_user_settings();
    });
}

BTS_API bts_status bts_old_snapshots_size(uint64_t* files, uint64_t* bytes) {
    return guard([&] {
        need(files, "files"), need(bytes, "bytes");
        const OldSnapshots size = old_snapshot_files(false);
        *files = size.files;
        *bytes = size.bytes;
    });
}

BTS_API bts_status bts_old_snapshots_clear(void) {
    return guard([&] {
        old_snapshot_files(true);
        std::lock_guard lock(settings_mutex());
        UserSettings& s = user_settings();
        if (s.values.erase("snapshot_dir")) s.save();  // the folder's key goes with its files
    });
}

BTS_API bts_status bts_settings_at(int32_t index, const char** key, const char** value) {
    return guard([&] {
        need(key, "key"), need(value, "value");
        std::lock_guard lock(settings_mutex());
        auto& v = user_settings().values;
        if (index < 0 || index >= static_cast<int32_t>(v.size())) fail(BTS_E_NOT_FOUND, "no such setting index");
        auto it = std::next(v.begin(), index);
        *key = it->first.c_str();
        *value = it->second.c_str();
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Engines and setup (setup.hpp)

BTS_API bts_status bts_engine_resolve(int32_t kind, const char* engine_path, bts_engine_info* out) {
    return guard([&] {
        need(out, "out");
        engine_info(resolve_engine(kind, str(engine_path)), out);
    });
}

BTS_API bts_status bts_engine_resolve_at(const char* base_dir, int32_t kind, const char* engine_path,
                                         bts_engine_info* out) {
    return guard([&] {
        need(out, "out");
        engine_info(resolve_engine(kind, str(engine_path), path_from_utf8(str(base_dir))), out);
    });
}

BTS_API const char* bts_engine_bundled_path(int32_t kind) {
    thread_local std::string s;
    s.clear();
    if (kind >= BTS_ENGINE_KIND_X87SOFT && kind <= BTS_ENGINE_KIND_RETAIL) {
        // An explicit path skips the settings: this never fails on a malformed settings file.
        guard([&] { s = path_to_utf8(resolve_engine(kind, ".").bundled); });
    }
    return s.c_str();
}

BTS_API bts_status bts_game_check(const char* game_root, int32_t kind, const bts_game_item** items, int32_t* count,
                                  int32_t* ok) {
    return guard([&] {
        need(items, "items"), need(count, "count"), need(ok, "ok");
        check_any_kind(kind);
        std::string root = str(game_root);
        if (!game_root) {
            std::lock_guard lock(settings_mutex());
            root = user_settings().get(game_root_setting(kind));
            if (root.empty())
                fail(BTS_E_NOT_FOUND, std::string(kind == BTS_ENGINE_KIND_RETAIL ? "no game copy" : "no game folder") +
                                          ": the setting " + game_root_setting(kind) + " is empty");
        }
        const fs::path folder = root.empty() ? fs::path() : fs::absolute(path_from_utf8(root));
        if (!folder.empty())
            if (std::string why = not_a_folder(folder); !why.empty())
                fail(BTS_E_NOT_FOUND, "the game folder " + why + ": " + path_to_utf8(folder));
        thread_local GameCheck check;
        thread_local std::vector<bts_game_item> view;
        check = kind == BTS_ENGINE_KIND_RETAIL ? check_retail_copy(folder, resolve_engine(kind, "").path).check
                                               : check_game(folder, kind, false);
        view.clear();
        for (const GameItem& it : check.items)
            view.push_back({it.id.c_str(), it.path.c_str(), it.required, it.state, it.detail.c_str()});
        *items = view.data();
        *count = static_cast<int32_t>(view.size());
        *ok = check.ok;
    });
}

BTS_API bts_status bts_backend_ready(const bts_session_options* o, bts_ready_info* out) {
    return guard([&] {
        need(out, "out");
        auto opt = options(o);
        if (opt.backend != BTS_BACKEND_X87SOFT && opt.backend != BTS_BACKEND_PHYS2002) fail(BTS_E_ARG, "unknown backend");
        ResolvedEngine e = resolve_engine(opt.backend, str(opt.engine_path));
        std::string root = str(opt.game_root);
        if (!opt.game_root) {
            std::lock_guard lock(settings_mutex());
            root = user_settings().get(game_root_setting(opt.backend));
        }
        uint32_t problems = 0;
        std::string message;
        if (e.path.empty()) {
            problems |= BTS_READY_NO_ENGINE;
            try {
                engine_or_fail(e);
            } catch (const Error& x) {
                message += std::string(x.what()) + "\n";
            }
        } else if (!e.exists) {
            problems |= BTS_READY_ENGINE_MISSING;
            message += "the engine is missing: " + path_to_utf8(e.path) +
                       (e.source == BTS_ENGINE_SOURCE_SETTING ? " (setting " + e.setting + ")" : std::string()) + "\n";
        }
        fs::path game = root.empty() ? fs::path() : fs::absolute(path_from_utf8(root));
        if (game.empty()) {
            problems |= BTS_READY_NO_GAME_ROOT;
            message += "no game folder: the setting " + game_root_setting(opt.backend) + " is empty\n";
        } else if (std::string why = not_a_folder(game); !why.empty()) {
            problems |= BTS_READY_GAME_ROOT_BAD;
            message += "the game folder " + path_to_utf8(game) + " " + why + "\n";
        } else {
            GameCheck c = check_game(game, opt.backend, true);
            if (!c.ok) {
                problems |= BTS_READY_GAME_ROOT_BAD;
                message += "the game folder " + path_to_utf8(game) + " fails the check:";
                for (const GameItem& it : c.items)
                    if (it.state != BTS_GAME_ITEM_OK)
                        message += std::string(" ") + it.path + (it.state == BTS_GAME_ITEM_MISSING ? " missing;" : " (" + it.detail + ");");
                message.back() = '\n';
            }
        }
        if (!message.empty()) message.pop_back();
        thread_local std::string path, game_text, text;
        path = path_to_utf8(e.path), game_text = path_to_utf8(game), text = message;
        bts_ready_info r{sizeof r, problems == 0, problems, e.source, path.c_str(), game_text.c_str(), text.c_str()};
        give(r, out);
    });
}

BTS_API bts_status bts_probe_start(const bts_probe_options* o, bts_probe** out) {
    return guard([&] {
        need(out, "out");
        auto opt = options(o);
        check_kind(opt.kind);
        if (opt.level < 0 || opt.level > 13) fail(BTS_E_ARG, "level is 0..13");
        *out = new bts_probe(opt);
    });
}
BTS_API bts_status bts_probe_poll(bts_probe* p, bts_probe_result* out) {
    return guard([&] {
        need(p, "probe"), need(out, "out");
        if (out->struct_size < sizeof(uint32_t)) fail(BTS_E_ARG, "out struct_size is not set");
        p->fill(out);
    });
}
BTS_API bts_status bts_probe_wait(bts_probe* p, int32_t timeout_ms) {
    if (!p) return BTS_E_ARG;
    bts_status st = p->wait(std::max(timeout_ms, 0));
    if (st == BTS_E_TIMEOUT) set_last_error("timeout");
    return st;
}
BTS_API void bts_probe_cancel(bts_probe* p) {
    if (p) p->cancel();
}
BTS_API void bts_probe_close(bts_probe* p) { delete p; }

// ---------------------------------------------------------------------------------------------------------------------
// Projects and records

BTS_API bts_status bts_project_new(bts_project** out) {
    return guard([&] {
        need(out, "out");
        *out = new bts_project{std::make_unique<Project>(), {}};
    });
}

BTS_API bts_status bts_project_open(const char* path, bts_project** out) {
    return guard([&] {
        need(path, "path"), need(out, "out");
        *out = new bts_project{Project::open(path_from_utf8(path)), {}};
    });
}

BTS_API int32_t bts_project_had_float_score_balls(const bts_project* p) { return p && p->p->had_float_score_balls; }

BTS_API bts_status bts_project_save(bts_project* p, const char* path) {
    return guard([&] {
        fs::path target = path ? path_from_utf8(path) : fs::path();
        proj(p).save(path ? &target : nullptr);
    });
}

BTS_API void bts_project_close(bts_project* p) { delete p; }

BTS_API const char* bts_project_path(const bts_project* p) {
    if (!p) return "";
    if (std::string s = path_to_utf8(p->p->path); s != p->path_text) p->path_text = s;
    return p->path_text.c_str();
}

BTS_API int32_t bts_project_dirty(const bts_project* p) {
    if (!p) return 0;
    bool any = p->p->dirty;
    for (const auto& r : p->p->records) any = any || r->modified;
    return any;
}

BTS_API bts_status bts_project_get_setting(const bts_project* p, const char* key, const char** value) {
    return guard([&] {
        need(key, "key"), need(value, "value");
        const auto& s = proj(p).settings;
        auto it = s.find(key);
        *value = it == s.end() ? nullptr : it->second.c_str();
    });
}

BTS_API bts_status bts_project_set_setting(bts_project* p, const char* key, const char* value) {
    return guard([&] {
        need(key, "key");
        proj(p).set_setting(key, value);
    });
}

BTS_API bts_status bts_record_import_tas(bts_project* p, const char* tas_path, int32_t level, bts_record_id* out) {
    return guard([&] {
        need(tas_path, "tas_path");
        fs::path path = fs::absolute(path_from_utf8(tas_path));
        auto bytes = read_file(path);
        auto frames = tas_decode(bytes.data(), bytes.size());
        Project& pr = proj(p);
        bool shared = pr.tas_user(path) != nullptr;
        Record& r = pr.add_record(path_to_utf8(path.stem()), level, std::move(frames));
        // Two records never share a .tas: a file another record uses is not this one's; it gets a path on save.
        if (shared)
            r.modified = true;
        else
            r.tas_path = path;
        if (out) *out = r.id;
    });
}

BTS_API bts_status bts_record_import_raw(bts_project* p, const char* raw_path, int32_t level, bts_record_id* out) {
    return guard([&] {
        need(raw_path, "raw_path");
        fs::path path = fs::absolute(path_from_utf8(raw_path));
        auto bytes = read_file(path);
        Record& r = proj(p).add_record(path_to_utf8(path.stem()), level, raw_decode(bytes.data(), bytes.size()));
        // The frames are saved as a .tas beside the project, never back into the raw file.
        r.modified = true;
        if (out) *out = r.id;
    });
}

BTS_API bts_status bts_record_create(bts_project* p, const char* name, int32_t level, int64_t frame_count, double rate,
                                     bts_record_id* out) {
    return guard([&] {
        if (frame_count < 0) fail(BTS_E_ARG, "frame_count must be >= 0");
        if (frame_count > kMaxFrames) fail(BTS_E_RANGE, "a .tas holds at most " + std::to_string(kMaxFrames) + " frames");
        float delta = rate_delta(rate);
        Record& r = proj(p).add_record(str(name), level, std::vector<bts_frame>(size_t(frame_count), bts_frame{delta, 0}));
        r.modified = true;
        if (out) *out = r.id;
    });
}

BTS_API bts_status bts_record_remove(bts_project* p, bts_record_id record) {
    return guard([&] { proj(p).remove_record(record); });
}

BTS_API bts_status bts_record_export_tas(bts_project* p, bts_record_id record, const char* tas_path) {
    return guard([&] {
        need(tas_path, "tas_path");
        const Project& pr = proj(p);
        // Another record's file would be overwritten here and lose that record's frames on its next save.
        if (const Record* o = pr.tas_user(fs::absolute(path_from_utf8(tas_path)), &pr.record(record)))
            fail(BTS_E_ARG, "record " + o->name + " uses " + std::string(tas_path));
        auto bytes = tas_encode(pr.record(record).frames);
        write_file(path_from_utf8(tas_path), bytes.data(), bytes.size());
    });
}

BTS_API bts_status bts_record_export_raw(bts_project* p, bts_record_id record, const char* raw_path) {
    return guard([&] {
        need(raw_path, "raw_path");
        const auto& f = proj(p).record(record).frames;
        write_file(path_from_utf8(raw_path), f.data(), f.size() * sizeof(bts_frame));
    });
}

BTS_API int32_t bts_project_record_count(const bts_project* p) {
    return p ? static_cast<int32_t>(p->p->records.size()) : 0;
}

BTS_API bts_record_id bts_project_record_at(const bts_project* p, int32_t index) {
    if (!p || index < 0 || index >= static_cast<int32_t>(p->p->records.size())) return 0;
    return p->p->records[size_t(index)]->id;
}

BTS_API bts_status bts_record_find(const bts_project* p, const char* name, bts_record_id* out) {
    return guard([&] {
        need(name, "name"), need(out, "out");
        Record* r = const_cast<Project&>(proj(p)).find(name);
        if (!r) fail(BTS_E_NOT_FOUND, std::string("no record named ") + name);
        *out = r->id;
    });
}

BTS_API bts_status bts_record_info_get(const bts_project* p, bts_record_id record, bts_record_info* out) {
    return guard([&] {
        need(out, "out");
        const Record& r = proj(p).record(record);
        if (std::string s = path_to_utf8(r.tas_path); s != r.tas_text) r.tas_text = s;
        out->id = r.id;
        out->name = r.name.c_str();
        out->level = r.level;
        out->tas_path = r.tas_text.c_str();
        out->colour = r.colour;
        out->ball_order = r.ball_order.empty() ? "ckid" : r.ball_order.c_str();
        out->notes = r.notes.c_str();
        out->frames = static_cast<int64_t>(r.frames.size());
        out->version = r.version;
        out->game_time_ms = r.game_time_ms();
        uint32_t unknown = 0;
        for (const auto& f : r.frames) unknown |= f.keys & ~uint32_t{BTS_KEYS_EDITABLE};
        out->unknown_keys = unknown;
        out->modified = r.modified;
        {
            std::u8string u = r.map.path.u8string();
            std::string text(u.begin(), u.end());
            if (text != r.map_text) r.map_text = std::move(text);
        }
        out->map_path = r.map_text.c_str();
        out->map_hash = r.map.hash.c_str();
        out->map_state = r.check_map();
    });
}

BTS_API bts_status bts_record_set(bts_project* p, bts_record_id record, const char* key, const char* value) {
    return guard([&] {
        need(key, "key"), need(value, "value");
        Project& pr = proj(p);
        Record& r = pr.record(record);
        std::string k = key, v = value;
        if (k == "name") {
            pr.rename_record(r, v);
        } else if (k == "level") {
            bool digits = !v.empty() && v.size() <= 2 &&
                          std::all_of(v.begin(), v.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
            long level = digits ? std::strtol(v.c_str(), nullptr, 10) : -1;
            if (level < 0 || level > 13)
                fail(BTS_E_ARG, "level must be a number 1..13 (0 = unknown), not \"" + v + "\"");
            pr.set_props(r, static_cast<int32_t>(level), r.colour, r.ball_order, "level");
        } else if (k == "colour") {
            uint32_t colour = 0;
            if (!colour_from_string(v, &colour)) fail(BTS_E_ARG, "colour must be #rrggbb");
            pr.set_props(r, r.level, colour, r.ball_order, "colour");
        } else if (k == "ball_order") {
            pr.set_props(r, r.level, r.colour, v, "ball order");
        } else if (k == "map") {
            // a custom map by its file, hashed now ("": the original level again)
            MapRef m;
            if (!v.empty()) {
                m.path = fs::absolute(path_from_utf8(v)).lexically_normal();
                std::error_code ec;
                if (!fs::is_regular_file(m.path, ec)) fail(BTS_E_IO, "no map file " + v);
                m.hash = bts::sha256_file(m.path);
            }
            pr.set_map(r, std::move(m), "custom map");
        } else if (k == "notes") {
            r.notes = v;
        } else if (k == "tas") {
            fs::path tas = v.empty() ? fs::path() : fs::absolute(path_from_utf8(v));
            if (const Record* o = tas.empty() ? nullptr : pr.tas_user(tas, &r))
                fail(BTS_E_ARG, "record " + o->name + " already uses " + v);
            r.tas_path = tas;
            r.modified = true;
        } else {
            fail(BTS_E_ARG, "unknown record property " + k);
        }
        pr.dirty = true;
    });
}

BTS_API int32_t bts_quirk_count(void) { return static_cast<int32_t>(bts::quirk_table().size()); }

BTS_API bts_status bts_quirk_at(int32_t index, bts_quirk_info* out) {
    return guard([&] {
        need(out, "out");
        if (index < 0 || index >= bts_quirk_count()) fail(BTS_E_NOT_FOUND, "no such quirk index");
        *out = bts::quirk_table()[size_t(index)].info;
    });
}

BTS_API bts_status bts_record_quirk_get(const bts_project* p, bts_record_id record, const char* id, int32_t* value) {
    return guard([&] {
        need(id, "id"), need(value, "value");
        const Record& r = proj(p).record(record);
        const bts::QuirkDef* q = bts::find_quirk(id);
        if (!q) fail(BTS_E_ARG, std::string("unknown quirk ") + id);
        *value = q->field ? r.quirks.*q->field : 1;
    });
}

BTS_API bts_status bts_record_quirk_set(bts_project* p, bts_record_id record, const char* id, int32_t value) {
    return guard([&] {
        need(id, "id");
        proj(p).set_quirk(record, id, value);
    });
}

BTS_API bts_status bts_record_frames(const bts_project* p, bts_record_id record, const bts_frame** frames,
                                     int64_t* count) {
    return guard([&] {
        need(frames, "frames"), need(count, "count");
        const Record& r = proj(p).record(record);
        *frames = r.frames.data();
        *count = static_cast<int64_t>(r.frames.size());
    });
}

BTS_API bts_status bts_record_clips(const bts_project* p, bts_record_id record, int32_t key, const bts_clip** clips,
                                    int64_t* count) {
    return guard([&] {
        need(clips, "clips"), need(count, "count");
        if (key < 0 || key > 31) fail(BTS_E_ARG, "key must be a bit index 0..31");
        const Record& r = proj(p).record(record);
        r.build_tracks();
        *clips = r.clips[size_t(key)].data();
        *count = static_cast<int64_t>(r.clips[size_t(key)].size());
    });
}

BTS_API bts_status bts_record_rate_runs(const bts_project* p, bts_record_id record, const bts_rate_run** runs,
                                        int64_t* count) {
    return guard([&] {
        need(runs, "runs"), need(count, "count");
        const Record& r = proj(p).record(record);
        r.build_tracks();
        *runs = r.rate_runs.data();
        *count = static_cast<int64_t>(r.rate_runs.size());
    });
}

BTS_API float bts_rate_delta(double rate) { return static_cast<float>(1000.0 / rate); }

// ---------------------------------------------------------------------------------------------------------------------
// Editing

BTS_API bts_status bts_edit_begin(bts_project* p, const char* label) {
    return guard([&] { proj(p).begin(str(label)); });
}
BTS_API bts_status bts_edit_end(bts_project* p) {
    return guard([&] { proj(p).end(); });
}
BTS_API bts_status bts_edit_abort(bts_project* p) {
    return guard([&] { proj(p).abort(); });
}
BTS_API bts_status bts_edit_set_keys(bts_project* p, bts_record_id r, int64_t first, int64_t count, uint32_t mask,
                                     uint32_t value) {
    return guard([&] { proj(p).set_keys(r, first, count, mask, value); });
}
BTS_API bts_status bts_edit_set_frames(bts_project* p, bts_record_id r, int64_t first, int64_t count,
                                       const bts_frame* src) {
    return guard([&] { proj(p).set_frames(r, first, count, src); });
}
BTS_API bts_status bts_edit_insert_frames(bts_project* p, bts_record_id r, int64_t at, int64_t count,
                                          const bts_frame* src) {
    return guard([&] { proj(p).insert_frames(r, at, count, src); });
}
BTS_API bts_status bts_edit_delete_frames(bts_project* p, bts_record_id r, int64_t first, int64_t count) {
    return guard([&] { proj(p).delete_frames(r, first, count); });
}
BTS_API bts_status bts_edit_move_run(bts_project* p, bts_record_id r, int32_t key, int64_t run_start, int64_t delta,
                                     int32_t mode) {
    return guard([&] { proj(p).move_run(r, key, run_start, delta, mode); });
}
BTS_API bts_status bts_edit_move_edge(bts_project* p, bts_record_id r, int32_t key, int64_t edge, int64_t delta,
                                      int32_t mode) {
    return guard([&] { proj(p).move_edge(r, key, edge, delta, mode); });
}
BTS_API bts_status bts_edit_split(bts_project* p, bts_record_id r, int32_t key, int64_t frame, int32_t split) {
    return guard([&] { proj(p).split_clip(r, key, frame, split != 0); });
}
BTS_API bts_status bts_edit_set_rate(bts_project* p, bts_record_id r, int64_t first, int64_t count, double rate,
                                     int32_t mode, bts_rate_report* report) {
    return guard([&] { proj(p).set_rate(r, first, count, rate, mode, report); });
}
BTS_API bts_status bts_edit_rate_report(const bts_project* p, bts_record_id r, int64_t first, int64_t count, double rate,
                                        int32_t mode, bts_rate_report* report) {
    return guard([&] {
        need(report, "report");
        proj(p).rate_report(r, first, count, rate, mode, report);
    });
}
BTS_API bts_status bts_edit_copy(bts_project* p, bts_record_id r, int64_t first, int64_t count, uint32_t tracks) {
    return guard([&] { proj(p).copy(r, first, count, tracks); });
}
BTS_API bts_status bts_edit_cut(bts_project* p, bts_record_id r, int64_t first, int64_t count, uint32_t tracks) {
    return guard([&] { proj(p).cut(r, first, count, tracks); });
}
BTS_API bts_status bts_edit_paste(bts_project* p, bts_record_id r, int64_t at, int32_t mode, int32_t rate_mode,
                                  bts_rate_report* report) {
    return guard([&] { proj(p).paste(r, at, mode, rate_mode, report); });
}
BTS_API bts_status bts_clipboard_info(const bts_project* p, int64_t* frames, uint32_t* tracks, float* delta_ms) {
    return guard([&] {
        const Project& pr = proj(p);
        if (frames) *frames = static_cast<int64_t>(pr.clipboard.size());
        if (tracks) *tracks = pr.clipboard_tracks;
        if (delta_ms) *delta_ms = pr.clipboard.empty() ? 0.f : pr.clipboard[0].delta_ms;
    });
}
BTS_API bts_status bts_edit_merge_last(bts_project* p, const char* label) {
    return guard([&] { proj(p).merge_last(str(label)); });
}
BTS_API bts_status bts_edit_undo(bts_project* p) {
    return guard([&] { proj(p).undo(); });
}
BTS_API bts_status bts_edit_redo(bts_project* p) {
    return guard([&] { proj(p).redo(); });
}
BTS_API bts_status bts_edit_history(const bts_project* p, int32_t* undo_steps, int32_t* redo_steps,
                                    const char** undo_label, const char** redo_label) {
    return guard([&] {
        const Project& pr = proj(p);
        if (undo_steps) *undo_steps = static_cast<int32_t>(pr.undo_stack.size());
        if (redo_steps) *redo_steps = static_cast<int32_t>(pr.redo_stack.size());
        if (undo_label) *undo_label = pr.undo_stack.empty() ? "" : pr.undo_stack.back().label.c_str();
        if (redo_label) *redo_label = pr.redo_stack.empty() ? "" : pr.redo_stack.back().label.c_str();
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Markers, map marks, colour rules

BTS_API bts_status bts_marker_add(bts_project* p, bts_record_id r, int64_t frame, const char* name, uint32_t colour,
                                  int32_t* id_out) {
    return guard([&] {
        int32_t id = proj(p).marker_add(r, frame, str(name), colour);
        if (id_out) *id_out = id;
    });
}
BTS_API bts_status bts_marker_remove(bts_project* p, int32_t id) {
    return guard([&] { proj(p).marker_remove(id); });
}
BTS_API bts_status bts_marker_update(bts_project* p, int32_t id, int64_t frame, const char* name, uint32_t colour) {
    return guard([&] { proj(p).marker_update(id, frame, name, colour); });
}
BTS_API bts_status bts_marker_list(const bts_project* p, bts_record_id record, const bts_marker** markers,
                                   int32_t* count) {
    return guard([&] {
        need(markers, "markers"), need(count, "count");
        const Project& pr = proj(p);
        auto& view = pr.marker_view;
        view.clear();
        for (const auto& m : pr.markers)
            if (!record || m.record == record) view.push_back({m.id, m.record, m.frame, m.name.c_str(), m.colour, 0});
        std::stable_sort(view.begin(), view.end(), [](const bts_marker& a, const bts_marker& b) { return a.frame < b.frame; });
        *markers = view.data();
        *count = static_cast<int32_t>(view.size());
    });
}

BTS_API bts_status bts_map_mark_add(bts_project* p, int32_t level, const float pos[3], const char* name,
                                    const char* kind, int32_t* id_out) {
    return guard([&] {
        need(pos, "pos");
        int32_t id = proj(p).map_mark_add(level, pos, str(name), str(kind));
        if (id_out) *id_out = id;
    });
}
BTS_API bts_status bts_map_mark_remove(bts_project* p, int32_t id) {
    return guard([&] { proj(p).map_mark_remove(id); });
}
BTS_API bts_status bts_map_mark_list(const bts_project* p, int32_t level, const bts_map_mark** marks, int32_t* count) {
    return guard([&] {
        need(marks, "marks"), need(count, "count");
        const Project& pr = proj(p);
        auto& view = pr.map_mark_view;
        view.clear();
        for (const auto& m : pr.map_marks)
            if (!level || m.level == level)
                view.push_back({m.id, m.level, {m.pos[0], m.pos[1], m.pos[2]}, 0, m.name.c_str(), m.kind.c_str()});
        *marks = view.data();
        *count = static_cast<int32_t>(view.size());
    });
}

BTS_API bts_status bts_colour_rule_set(bts_project* p, const char* channel, const char* palette, double lo, double hi) {
    return guard([&] {
        need(channel, "channel");
        if (!find_channel(channel)) fail(BTS_E_NOT_FOUND, std::string("no channel ") + channel);
        Project& pr = proj(p);
        std::erase_if(pr.colour_rules, [&](const ColourRule& c) { return c.channel == channel; });
        pr.colour_rules.push_back({channel, palette ? palette : "viridis", lo, hi});
        pr.dirty = true;
    });
}
BTS_API bts_status bts_colour_rule_remove(bts_project* p, const char* channel) {
    return guard([&] {
        need(channel, "channel");
        Project& pr = proj(p);
        if (!std::erase_if(pr.colour_rules, [&](const ColourRule& c) { return c.channel == channel; }))
            fail(BTS_E_NOT_FOUND, std::string("no colour rule for ") + channel);
        pr.dirty = true;
    });
}
BTS_API bts_status bts_colour_rule_list(const bts_project* p, const bts_colour_rule** rules, int32_t* count) {
    return guard([&] {
        need(rules, "rules"), need(count, "count");
        const Project& pr = proj(p);
        auto& view = pr.colour_rule_view;
        view.clear();
        for (const auto& c : pr.colour_rules) view.push_back({c.channel.c_str(), c.palette.c_str(), c.lo, c.hi});
        *rules = view.data();
        *count = static_cast<int32_t>(view.size());
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Sessions

BTS_API bts_status bts_session_open(bts_project* p, const bts_session_options* o, bts_session** out) {
    return guard([&] {
        need(out, "out");
        Project& pr = proj(p);
        auto opt = options(o);
        EngineSpec spec;
        const char* backend = opt.backend == BTS_BACKEND_PHYS2002 ? "phys2002" : "x87soft";
        if (opt.backend != BTS_BACKEND_X87SOFT && opt.backend != BTS_BACKEND_PHYS2002) fail(BTS_E_ARG, "unknown backend");
        spec.backend_flag = opt.backend == BTS_BACKEND_PHYS2002 ? BTS_ENGINE_PHYS2002 : BTS_ENGINE_X87_SOFT;
        // A missing file is left to the runs, which report it as an engine error.
        spec.exe = engine_or_fail(resolve_engine(opt.backend, str(opt.engine_path)));
        int pool;
        SnapshotSettings ss;
        {
            std::lock_guard lock(settings_mutex());
            const UserSettings& us = user_settings();
            ss = snapshot_settings(us);
            // Absolute: the engine runs in its own scratch directory, where a relative path would point elsewhere.
            std::string root = opt.game_root ? opt.game_root : us.get(std::string("game_root.") + backend);
            spec.game_root = root.empty() ? fs::path() : fs::absolute(path_from_utf8(root));
            std::string scratch = opt.scratch_dir ? opt.scratch_dir : us.get("scratch_dir");
            spec.scratch_dir = fs::absolute(scratch.empty() ? fs::temp_directory_path() / "btstudio" : path_from_utf8(scratch));
            pool = opt.pool_size > 0 ? opt.pool_size : std::atoi(us.get("pool_size", "0").c_str());
        }
        if (pool <= 0) pool = os::default_pool_size();
        for (int32_t i = 0; i < opt.engine_arg_count; ++i) spec.extra_args.push_back(str(opt.engine_args[i]));
        if (opt.load_timeout_ms > 0) spec.load_timeout_ms = opt.load_timeout_ms;
        if (opt.stall_timeout_ms > 0) spec.stall_timeout_ms = opt.stall_timeout_ms;
        std::error_code ec;
        fs::create_directories(spec.scratch_dir, ec);
        // Snapshots: the options win over the settings (0 = the setting, interval -1 = off).
        bts_session::Snapshots sv;
        sv.interval_ms = opt.snapshot_interval_ms > 0 ? static_cast<uint32_t>(opt.snapshot_interval_ms)
                         : opt.snapshot_interval_ms < 0 ? 0u
                                                         : ss.interval_ms;
        sv.budget_bytes = (opt.snapshot_memory_mb > 0 ? static_cast<uint64_t>(opt.snapshot_memory_mb) : ss.memory_mb) << 20;
        sv.homes = ss.homes;
        *out = new bts_session(&pr, spec, pool, opt.spare >= 0, opt.debounce_ms > 0 ? opt.debounce_ms : 30, sv);
    });
}

BTS_API void bts_session_close(bts_session* s) { delete s; }

BTS_API bts_status bts_session_simulate(bts_session* s, bts_record_id record, int32_t priority, uint32_t flags) {
    return guard([&] {
        need(s, "session");
        s->simulate(record, priority, flags);
    });
}
BTS_API bts_status bts_session_cancel(bts_session* s, bts_record_id record) {
    return guard([&] {
        need(s, "session");
        s->cancel(record);
    });
}
BTS_API bts_status bts_session_poll(bts_session* s, bts_notice* out, int32_t max, int32_t* count) {
    return guard([&] {
        need(s, "session"), need(count, "count");
        if (max > 0) need(out, "out");
        s->poll(out, std::max(max, 0), count);
    });
}
BTS_API bts_status bts_session_wait(bts_session* s, int32_t timeout_ms) {
    if (!s) return BTS_E_ARG;
    bts_status st = s->wait(std::max(timeout_ms, 0));
    if (st == BTS_E_TIMEOUT) set_last_error("timeout");
    return st;
}
BTS_API int32_t bts_session_busy(bts_session* s) { return s && s->busy(); }

// The record's snapshots: what its engine holds, its restores and refusals, the re-check from frame 0.
BTS_API bts_status bts_session_snapshots(bts_session* s, bts_record_id record, bts_snapshot_info* out) {
    return guard([&] {
        need(s, "session");
        bts_snapshot_info info{};
        s->snapshot_info(record, info);
        give(info, out);
    });
}
BTS_API bts_status bts_session_get_info(bts_session* s, bts_session_info* out) {
    return guard([&] {
        need(s, "session");
        bts_session_info info{};
        s->info(info);
        give(info, out);
    });
}
namespace {
// bts_session_engines and bts_view_engines: all of them counted, as many as fit copied.
void give_engines(const std::vector<bts_engine_state>& rows, bts_engine_state* out, int32_t capacity, int32_t* count) {
    need(count, "count");
    if (capacity < 0) fail(BTS_E_ARG, "capacity is negative");
    if (capacity > 0) need(out, "out");
    *count = static_cast<int32_t>(rows.size());
    std::copy_n(rows.begin(), std::min(rows.size(), static_cast<size_t>(capacity)), out);
}
}  // namespace
BTS_API bts_status bts_session_engines(bts_session* s, bts_engine_state* out, int32_t capacity, int32_t* count) {
    return guard([&] {
        need(s, "session");
        std::vector<bts_engine_state> rows;
        s->engines(rows);
        give_engines(rows, out, capacity, count);
    });
}
// The frames of the record's snapshots an edit could continue from now (all of them counted, as many as fit copied).
BTS_API bts_status bts_session_snapshot_frames(bts_session* s, bts_record_id record, int64_t* frames, int32_t capacity,
                                                int32_t* count) {
    return guard([&] {
        need(s, "session"), need(count, "count");
        if (capacity < 0) fail(BTS_E_ARG, "capacity is negative");
        if (capacity > 0) need(frames, "frames");
        std::vector<int64_t> held = s->snapshot_frames(record);
        *count = static_cast<int32_t>(held.size());
        if (capacity > 0) std::copy_n(held.begin(), std::min<size_t>(held.size(), size_t(capacity)), frames);
    });
}
BTS_API bts_status bts_session_verify(bts_session* s, bts_record_id record) {
    return guard([&] {
        need(s, "session");
        s->verify(record);
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Game view (view.hpp)

BTS_API bts_status bts_view_open(const bts_view_options* o, bts_view** out) {
    return guard([&] {
        need(out, "out");
        auto opt = options(o);
        ViewSpec spec;
        ResolvedEngine engine = resolve_engine(BTS_ENGINE_KIND_RENDER, str(opt.engine_path));
        spec.engine.exe = engine_or_fail(engine);
        if (!engine.exists) fail(BTS_E_NOT_FOUND, "the render engine is missing: " + path_to_utf8(spec.engine.exe));
        {
            std::lock_guard lock(settings_mutex());
            const UserSettings& us = user_settings();
            std::string root = opt.game_root ? opt.game_root : us.get("game_root.x87soft");
            spec.engine.game_root = root.empty() ? fs::path() : fs::absolute(path_from_utf8(root));
            std::string scratch = opt.scratch_dir ? opt.scratch_dir : us.get("scratch_dir");
            spec.engine.scratch_dir = fs::absolute(scratch.empty() ? fs::temp_directory_path() / "btstudio" : path_from_utf8(scratch));
            // Snapshots as the sessions' engines keep them.
            SnapshotSettings ss = snapshot_settings(us);
            spec.snapshot_interval_ms = ss.interval_ms;
            spec.snapshot_budget_bytes = ss.memory_mb << 20;
        }
        if (opt.width < 0 || opt.height < 0 || opt.width > 4096 || opt.height > 4096) fail(BTS_E_ARG, "bad picture size");
        if (opt.width > 0 || opt.height > 0) {
            // The game's picture is 4:3 (its projection); another shape would be stretched, so it is refused.
            if (int64_t(opt.width) * 3 != int64_t(opt.height) * 4) fail(BTS_E_ARG, "the picture size must be 4:3");
            spec.width = opt.width, spec.height = opt.height;
        }
        for (int32_t i = 0; i < opt.engine_arg_count; ++i) spec.engine.extra_args.push_back(str(opt.engine_args[i]));
        if (opt.load_timeout_ms > 0) spec.engine.load_timeout_ms = opt.load_timeout_ms;
        spec.spare = opt.spare >= 0;
        spec.preview = opt.preview >= 0;
        if (opt.cache > 0) spec.cache = opt.cache;
        if (opt.hang_timeout_ms > 0) spec.hang_ms = opt.hang_timeout_ms;
        spec.past_finish = opt.past_finish != 0;
        spec.share = opt.share != 0;
        if (spec.past_finish) spec.snapshot_interval_ms = 0;  // it plays forward to its end once
        std::error_code ec;
        fs::create_directories(spec.engine.scratch_dir, ec);
        *out = new bts_view(std::move(spec));
    });
}
BTS_API void bts_view_close(bts_view* v) { delete v; }
BTS_API bts_status bts_view_set_target(bts_view* v, bts_project* p, bts_record_id record, int64_t frame, uint32_t flags) {
    return guard([&] {
        need(v, "view");
        v->set_target(proj(p), record, frame, flags);
    });
}
BTS_API bts_status bts_view_set_ghosts(bts_view* v, const bts_ghost* ghosts, int32_t count) {
    return guard([&] {
        need(v, "view");
        if (count < 0 || (count > 0 && !ghosts)) fail(BTS_E_ARG, "ghosts: a count below 0, or no array");
        std::vector<bts_view_ghost> list;
        for (int32_t i = 0; i < count && i < BTS_VIEW_GHOSTS; ++i) {
            bts_view_ghost g{};
            g.ball_type = ghosts[i].ball_type > 0 ? static_cast<uint32_t>(ghosts[i].ball_type) : 0u;
            g.colour = ghosts[i].colour & 0xFFFFFFu;
            std::memcpy(g.matrix, ghosts[i].matrix, sizeof g.matrix);
            list.push_back(g);
        }
        v->set_ghosts(list);
    });
}
BTS_API bts_status bts_view_set_camera(bts_view* v, const bts_view_camera* c) {
    return guard([&] {
        need(v, "view");
        bts_view_camera cam{};
        if (c) cam = *c;
        if (cam.mode < BTS_CAMERA_GAME || cam.mode > BTS_CAMERA_FREE) fail(BTS_E_ARG, "camera: unknown mode");
        if (cam.mode != BTS_CAMERA_GAME && !(std::isfinite(cam.yaw) && std::isfinite(cam.pitch)))
            fail(BTS_E_ARG, "camera: yaw and pitch must be finite");
        if (cam.mode == BTS_CAMERA_ORBIT && !(cam.distance >= 0.2f && cam.distance <= 8.0f))
            fail(BTS_E_ARG, "camera: distance 0.2 to 8");
        if (cam.mode == BTS_CAMERA_FREE &&
            !(std::isfinite(cam.pos[0]) && std::isfinite(cam.pos[1]) && std::isfinite(cam.pos[2]) && std::fabs(cam.pitch) <= 89.0f))
            fail(BTS_E_ARG, "camera: a finite position and a pitch within 89 degrees");
        if (cam.mode == BTS_CAMERA_GAME) cam = bts_view_camera{};
        if (cam.mode != BTS_CAMERA_ORBIT) cam.distance = 1;
        if (cam.mode != BTS_CAMERA_FREE) cam.pos[0] = cam.pos[1] = cam.pos[2] = 0;
        v->set_camera(cam);
    });
}
BTS_API bts_status bts_view_poll(bts_view* v, bts_session* s, bts_view_status* out) {
    return guard([&] {
        need(v, "view"), need(out, "out");
        v->poll(s, out);
    });
}
BTS_API bts_status bts_view_engines(bts_view* v, bts_engine_state* out, int32_t capacity, int32_t* count) {
    return guard([&] {
        need(v, "view");
        std::vector<bts_engine_state> rows;
        v->engines(rows);
        give_engines(rows, out, capacity, count);
    });
}
BTS_API bts_status bts_view_pick(bts_view* v, int64_t frame, float x, float y) {
    return guard([&] {
        need(v, "view");
        if (!(std::isfinite(x) && std::isfinite(y))) fail(BTS_E_ARG, "pick: x and y must be finite");
        v->pick(frame, x, y);
    });
}
BTS_API bts_status bts_view_pick_result(bts_view* v, bts_view_pick_info* out) {
    return guard([&] {
        need(v, "view"), need(out, "out");
        v->pick_result(*out);
    });
}
BTS_API bts_status bts_view_set_watch(bts_view* v, const uint32_t* objects, int32_t count) {
    return guard([&] {
        need(v, "view");
        if (count < 0 || (count > 0 && !objects)) fail(BTS_E_ARG, "watch: a count below 0, or no array");
        v->set_watch(std::vector<uint32_t>(objects, objects + count));
    });
}
BTS_API bts_status bts_view_script_request(bts_view* v, int32_t kind, uint32_t arg) {
    return guard([&] {
        need(v, "view");
        v->script_request(kind, arg);
    });
}
BTS_API bts_status bts_view_script_result(bts_view* v, bts_view_script_answer* out) {
    return guard([&] {
        need(v, "view"), need(out, "out");
        v->script_result(*out);
    });
}
BTS_API bts_status bts_view_set_script_watch(bts_view* v, const uint32_t* scripts, int32_t count) {
    return guard([&] {
        need(v, "view");
        if (count < 0 || (count > 0 && !scripts)) fail(BTS_E_ARG, "script watch: a count below 0, or no array");
        v->set_script_watch(std::vector<uint32_t>(scripts, scripts + count));
    });
}
BTS_API bts_status bts_view_script_state_get(bts_view* v, bts_view_script_activity* out) {
    return guard([&] {
        need(v, "view"), need(out, "out");
        if (!v->script_state(*out)) fail(BTS_E_NOT_FOUND, "no script activity with this picture");
    });
}
BTS_API bts_status bts_view_body_get(bts_view* v, uint32_t object, bts_view_body* out) {
    return guard([&] {
        need(v, "view"), need(out, "out");
        if (!v->body(object, *out)) fail(BTS_E_NOT_FOUND, "no report of object " + std::to_string(object) + " with this picture");
    });
}
BTS_API bts_status bts_view_body_shape(bts_view* v, uint32_t object, const float** points, int32_t* point_count,
                                       const uint16_t** triangles, int32_t* triangle_count) {
    return guard([&] {
        need(v, "view"), need(points, "points"), need(point_count, "point_count"), need(triangles, "triangles"),
            need(triangle_count, "triangle_count");
        const std::vector<float>* p = nullptr;
        const std::vector<uint16_t>* t = nullptr;
        if (!v->shape(object, p, t)) fail(BTS_E_NOT_FOUND, "no shape of object " + std::to_string(object) + " yet");
        *points = p->data();
        *point_count = static_cast<int32_t>(p->size() / 3);
        *triangles = t->data();
        *triangle_count = static_cast<int32_t>(t->size() / 3);
    });
}
BTS_API bts_status bts_view_records(bts_view* v, const bts_trace_record** records, int64_t* count) {
    return guard([&] {
        need(v, "view"), need(records, "records"), need(count, "count");
        const auto& r = v->records();
        *records = r.data();
        *count = static_cast<int64_t>(r.size());
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Retail (retail.hpp)

BTS_API bts_status bts_retail_copy_check(const char* copy, const char* mod_path, const bts_game_item** items,
                                         int32_t* count, bts_retail_copy_info* info) {
    return guard([&] {
        need(items, "items"), need(count, "count");
        fs::path folder = retail_copy(copy);
        // The check also runs without a mod to compare with (the mod item then says so).
        thread_local RetailCopyCheck c;
        thread_local std::vector<bts_game_item> view;
        c = check_retail_copy(folder, resolve_engine(BTS_ENGINE_KIND_RETAIL, str(mod_path)).path);
        view.clear();
        for (const GameItem& it : c.check.items)
            view.push_back({it.id.c_str(), it.path.c_str(), it.required, it.state, it.detail.c_str()});
        *items = view.data();
        *count = static_cast<int32_t>(view.size());
        if (info) {
            const RetailCopyInfo& i = c.info;
            bts_retail_copy_info r{sizeof r};
            r.ok = i.ok;
            r.player_version = i.player_version.c_str();
            r.bml_version = i.bml_version.c_str();
            r.bml_supported = i.bml_supported;
            r.mod_state = i.mod_state;
            r.mod_build = i.mod_build.c_str();
            r.other_mods = i.other_mods.c_str();
            r.conflicts = i.conflicts.c_str();
            r.width = i.width, r.height = i.height, r.fullscreen = i.fullscreen, r.skip_opening = i.skip_opening;
            r.running_pid = static_cast<int64_t>(i.running_pid);
            give(r, info);
        }
    });
}

BTS_API bts_status bts_retail_install_plan(const char* copy, const char* mod_path, const char** text) {
    return guard([&] {
        need(text, "text");
        thread_local std::string plan;
        plan = install_plan(retail_copy(copy), retail_mod(mod_path));
        *text = plan.c_str();
    });
}

BTS_API bts_status bts_retail_install(const char* copy, const char* mod_path) {
    return guard([&] {
        windows_only();
        install_mod(retail_copy(copy), retail_mod(mod_path));
    });
}

BTS_API bts_status bts_retail_uninstall(const char* copy) {
    return guard([&] {
        windows_only();
        uninstall_mod(retail_copy(copy));
    });
}

BTS_API bts_status bts_retail_open(const bts_retail_options* o, bts_retail** out) {
    return guard([&] {
        need(out, "out");
        windows_only();
        auto opt = options(o);
        RetailSpec spec;
        spec.copy = retail_copy(opt.copy);
        spec.mod = retail_mod(opt.mod_path);
        {
            std::lock_guard lock(settings_mutex());
            std::string scratch = opt.scratch_dir ? opt.scratch_dir : user_settings().get("scratch_dir");
            spec.scratch_dir = fs::absolute(scratch.empty() ? fs::temp_directory_path() / "btstudio" : path_from_utf8(scratch));
        }
        if (opt.width < 0 || opt.height < 0 || opt.width > 4096 || opt.height > 4096) fail(BTS_E_ARG, "bad picture size");
        if ((opt.width > 0 || opt.height > 0) && int64_t(opt.width) * 3 != int64_t(opt.height) * 4)
            fail(BTS_E_ARG, "the picture size must be 4:3");
        spec.width = opt.width, spec.height = opt.height;
        if (opt.load_timeout_ms > 0) spec.load_timeout_ms = opt.load_timeout_ms;
        if (opt.stall_timeout_ms > 0) spec.stall_timeout_ms = opt.stall_timeout_ms;
        if (opt.hang_timeout_ms > 0) spec.hang_timeout_ms = opt.hang_timeout_ms;
        spec.run_delay_ms = std::max(opt.run_delay_ms, 0);
        spec.flags = opt.flags;
        *out = new bts_retail(std::move(spec));
    });
}
BTS_API void bts_retail_close(bts_retail* r) { delete r; }
BTS_API bts_status bts_retail_set_target(bts_retail* r, bts_project* p, bts_record_id record, int64_t frame, uint32_t flags) {
    return guard([&] {
        need(r, "retail");
        r->set_target(proj(p), record, frame, flags);
    });
}
BTS_API bts_status bts_retail_poll(bts_retail* r, bts_session*, bts_retail_status* out) {
    return guard([&] {
        need(r, "retail"), need(out, "out");
        if (out->struct_size < sizeof(uint32_t)) fail(BTS_E_ARG, "out struct_size is not set");
        r->poll(out);
    });
}
BTS_API bts_status bts_retail_wait(bts_retail* r, int32_t timeout_ms) {
    if (!r) return BTS_E_ARG;
    bts_status st = BTS_OK;
    bts_status g = guard([&] { st = r->wait(std::max(timeout_ms, 0)); });
    if (g != BTS_OK) return g;
    if (st == BTS_E_TIMEOUT) set_last_error("timeout");
    return st;
}
BTS_API bts_status bts_retail_trace(bts_retail* r, const bts_trace** out) {
    return guard([&] {
        need(r, "retail"), need(out, "out");
        if (!r->trace()) fail(BTS_E_NOT_READY, "no run yet");
        *out = r->trace();
    });
}
BTS_API bts_status bts_retail_get_result(bts_retail* r, bts_retail_run_result* out) {
    return guard([&] {
        need(r, "retail"), need(out, "out");
        if (out->struct_size < sizeof(uint32_t)) fail(BTS_E_ARG, "out struct_size is not set");
        if (!r->result(out)) fail(BTS_E_NOT_READY, "the run has not ended");
    });
}
BTS_API bts_status bts_retail_verify_traces(const bts_trace* retail, const bts_trace* headless, bts_retail_verify* out) {
    return guard([&] {
        need(retail, "retail"), need(headless, "headless"), need(out, "out");
        verify_retail_traces(retail, headless, out);
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Traces

BTS_API bts_status bts_trace_get(bts_session* s, bts_record_id record, bts_trace** out) {
    return guard([&] {
        need(s, "session"), need(out, "out");
        *out = s->trace(record);
    });
}

BTS_API bts_status bts_trace_create(int32_t level, const bts_trace_record* records, int64_t count,
                                    const bts_level* level_data, bts_trace** out) {
    return guard([&] {
        need(out, "out");
        if (count < 0 || (count && !records)) fail(BTS_E_ARG, "no records");
        auto t = std::make_unique<bts_trace>();
        t->standalone = true;
        t->level = level;
        t->level_data = level_data;
        for (int64_t i = 0; i < count; ++i) t->put(i, records[i]);
        t->valid = count;
        t->state = BTS_TRACE_COMPLETE;
        *out = t.release();
    });
}

BTS_API bts_status bts_trace_add_event(bts_trace* t, int32_t kind, int64_t frame, int32_t a, int32_t b, const char* text) {
    return guard([&] {
        need(t, "trace");
        if (!t->standalone) fail(BTS_E_ARG, "only standalone traces take events");
        bts_event ev{};
        ev.kind = static_cast<uint32_t>(kind);
        ev.frame = frame;
        ev.a = a;
        ev.b = b;
        std::string s = str(text);
        ev.text_length = static_cast<uint32_t>(s.size());
        ev.size = static_cast<uint32_t>((sizeof ev + s.size() + 7) / 8 * 8);
        t->add_event(ev, s);
        std::stable_sort(t->events.begin(), t->events.end(),
                         [](const auto& x, const auto& y) { return x.ev.frame < y.ev.frame; });
    });
}

BTS_API void bts_trace_free(bts_trace* t) {
    if (t && t->standalone) delete t;
}

BTS_API bts_status bts_trace_copy(const bts_trace* t, bts_trace** out) {
    return guard([&] {
        need(t, "trace"), need(out, "out");
        auto c = std::make_unique<bts_trace>(*t);
        c->standalone = true;
        c->level_data = nullptr;  // the owner's (a session's levels): the copy may outlive it
        // The derived channels and the merged event list are caches of the source (the latter points into its events):
        // a new generation makes the copy build its own.
        ++c->generation;
        *out = c.release();
    });
}

BTS_API bts_status bts_trace_info_get(const bts_trace* t, bts_trace_info* out) {
    return guard([&] {
        need(t, "trace"), need(out, "out");
        out->state = t->state;
        out->level = t->level;
        out->frames = t->count;
        out->valid_frames = t->valid;
        out->version = t->version;
        out->end_reason = t->end_reason;
        out->determinism_errors = t->determinism_errors;
        out->first_mismatch = t->first_mismatch;
        out->finish_frame = t->finish_frame;
        out->sr_ms = t->sr_ms;
        out->trace_hash = t->trace_hash;
        out->error = t->error.c_str();
        out->engine_build = t->engine_build.c_str();
    });
}

BTS_API bts_status bts_trace_sr_f32(const bts_trace* t, double* ms) {
    return guard([&] {
        need(t, "trace"), need(ms, "ms");
        *ms = t->sr_f32();
        if (*ms < 0) fail(BTS_E_NOT_READY, "no finished run of the record's current version");
    });
}

BTS_API int64_t bts_trace_frames_ready(const bts_trace* t) { return t ? t->valid : 0; }

BTS_API bts_status bts_trace_frame(const bts_trace* t, int64_t index, bts_trace_record* out) {
    return guard([&] {
        need(t, "trace"), need(out, "out");
        if (index < 0 || index >= t->count) fail(BTS_E_RANGE, "frame outside the trace");
        t->get(index, out);
    });
}

BTS_API int32_t bts_channel_count(void) { return static_cast<int32_t>(channels().size()); }

BTS_API bts_status bts_channel_at(int32_t index, bts_channel_info* out) {
    return guard([&] {
        need(out, "out");
        if (index < 0 || index >= bts_channel_count()) fail(BTS_E_NOT_FOUND, "no such channel index");
        const ChannelDesc& c = channels()[size_t(index)];
        *out = {c.name.c_str(), c.unit.c_str(), c.description.c_str(), c.derived, 0};
    });
}

BTS_API bts_status bts_trace_channel(const bts_trace* t, const char* channel, int64_t first, int64_t count, double* out) {
    return guard([&] {
        need(t, "trace"), need(channel, "channel");
        if (count) need(out, "out");
        t->channel(channel, first, count, out);
    });
}

BTS_API int64_t bts_trace_event_count(const bts_trace* t) { return t ? t->event_count() : 0; }

BTS_API bts_status bts_trace_event(const bts_trace* t, int64_t index, bts_event_info* out) {
    return guard([&] {
        need(t, "trace"), need(out, "out");
        if (index < 0 || index >= t->event_count()) fail(BTS_E_RANGE, "no such event");
        bool stale = false;
        const auto& e = t->event_at(index, &stale);
        *out = {static_cast<int32_t>(e.ev.kind), stale, e.ev.frame, e.ev.a, e.ev.b, e.text.c_str()};
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Levels

BTS_API bts_status bts_level_get(bts_session* s, int32_t level, const bts_level** out) {
    return guard([&] {
        need(s, "session"), need(out, "out");
        *out = s->level(level);
        if (!*out) fail(BTS_E_NOT_READY, "level " + std::to_string(level) + " has not been exported yet");
    });
}
BTS_API bts_status bts_level_get_for_record(bts_session* s, bts_record_id record, const bts_level** out) {
    return guard([&] {
        need(s, "session"), need(out, "out");
        const Record& r = s->project().record(record);
        *out = s->level(r.level, r.map.hash);
        if (!*out) fail(BTS_E_NOT_READY, "the level of record " + r.name + " has not been exported yet");
    });
}
BTS_API bts_status bts_piece_get(bts_session* s, uint64_t id, bts_piece_view* out) {
    return guard([&] {
        need(s, "session"), need(out, "out");
        const Piece* p = s->piece(id);
        if (!p) fail(BTS_E_NOT_FOUND, "no collision piece " + std::to_string(id));
        *out = {uint32_t(p->points.size() / 3), uint32_t(p->triangles.size() / 3), p->points.data(), p->triangles.data()};
    });
}
BTS_API bts_status bts_level_parse(const void* data, size_t size, bts_level** out) {
    return guard([&] {
        need(data, "data"), need(out, "out");
        *out = parse_level(static_cast<const uint8_t*>(data), size).release();
    });
}
BTS_API void bts_level_free(bts_level* l) { delete l; }

BTS_API bts_status bts_level_info_get(const bts_level* l, bts_level_info* out) {
    return guard([&] {
        need(l, "level"), need(out, "out");
        out->level = l->level;
        out->name_count = static_cast<uint32_t>(l->names.size());
        out->object_count = static_cast<uint32_t>(l->objects.size());
        out->mesh_count = static_cast<uint32_t>(l->meshes.size());
        std::memcpy(out->bbox_min, l->bbox_min, sizeof out->bbox_min);
        std::memcpy(out->bbox_max, l->bbox_max, sizeof out->bbox_max);
    });
}
BTS_API const char* bts_level_name(const bts_level* l, uint32_t index) {
    return l && index < l->names.size() ? l->names[index].c_str() : nullptr;
}
BTS_API bts_status bts_level_object_at(const bts_level* l, uint32_t index, bts_level_object* out) {
    return guard([&] {
        need(l, "level"), need(out, "out");
        if (index >= l->objects.size()) fail(BTS_E_RANGE, "no such object");
        *out = l->objects[index];
    });
}
BTS_API bts_status bts_level_mesh_at(const bts_level* l, uint32_t index, bts_mesh_view* out) {
    return guard([&] {
        need(l, "level"), need(out, "out");
        if (index >= l->meshes.size()) fail(BTS_E_RANGE, "no such mesh");
        const auto& m = l->meshes[index];
        *out = {m.header, m.vertices.data(), m.triangles.data()};
    });
}
BTS_API bts_status bts_level_floor_y(const bts_level* l, double x, double y, double z, double* out) {
    return guard([&] {
        need(l, "level"), need(out, "out");
        *out = l->floor_y(x, y, z);
        if (std::isnan(*out)) fail(BTS_E_NOT_FOUND, "no floor below the point");
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Comparison and map

BTS_API bts_status bts_compare(const bts_trace* reference, const bts_trace* other, const bts_compare_options* o,
                               bts_comparison** out) {
    return guard([&] {
        need(reference, "reference"), need(other, "other"), need(out, "out");
        auto opt = options(o);
        if (opt.marker_count && !opt.marker_frames) fail(BTS_E_ARG, "marker_frames is null");
        *out = compare_traces(*reference, *other, opt).release();
    });
}
BTS_API void bts_comparison_free(bts_comparison* c) { delete c; }

BTS_API bts_status bts_comparison_curve(const bts_comparison* c, bts_compare_curve* out) {
    return guard([&] {
        need(c, "comparison"), need(out, "out");
        *out = {static_cast<int64_t>(c->frame.size()), c->frame.data(), c->s.data(), c->time.data(), c->dt.data(),
                c->lateral.data(), c->speed_diff.data(), c->gap.data(), c->diverged.data()};
    });
}
BTS_API bts_status bts_comparison_splits(const bts_comparison* c, const bts_split** splits, int32_t* count) {
    return guard([&] {
        need(c, "comparison"), need(splits, "splits"), need(count, "count");
        *splits = c->splits.data();
        *count = static_cast<int32_t>(c->splits.size());
    });
}

BTS_API bts_status bts_map_render(const bts_level* level, const bts_map_route* routes, int32_t route_count,
                                  const bts_map_options* o, const uint8_t** rgba, int32_t* width, int32_t* height,
                                  double* pixel_size) {
    return guard([&] {
        need(rgba, "rgba"), need(width, "width"), need(height, "height");
        if (route_count < 0 || (route_count && !routes)) fail(BTS_E_ARG, "no routes");
        *rgba = render_map(level, routes, route_count, options(o), width, height, pixel_size).data();
    });
}

BTS_API bts_status bts_map_render_png(const bts_level* level, const bts_map_route* routes, int32_t route_count,
                                      const bts_map_options* o, const char* png_path) {
    return guard([&] {
        need(png_path, "png_path");
        if (route_count < 0 || (route_count && !routes)) fail(BTS_E_ARG, "no routes");
        int32_t w = 0, h = 0;
        auto& rgba = render_map(level, routes, route_count, options(o), &w, &h, nullptr);
        write_png(path_from_utf8(png_path), rgba.data(), w, h);
    });
}

}  // extern "C"
