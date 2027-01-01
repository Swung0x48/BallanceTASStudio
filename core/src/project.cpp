#include "project.hpp"

#include "hash.hpp"
#include "tas.hpp"

#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace bts {

namespace {

bool same_frame(const bts_frame& a, const bts_frame& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

bool key_held(const bts_frame& f, int32_t key) { return (f.keys >> key & 1u) != 0; }

void check_key(int32_t key) {
    if (key < 0 || key > 8) fail(BTS_E_ARG, "key " + std::to_string(key) + " is not an editable key (0..8)");
}

void check_level(int32_t level) {
    if (level < 0 || level > 13) fail(BTS_E_ARG, "level must be 1..13 (0 = unknown), not " + std::to_string(level));
}

// A .tas path as one name per file: canonical (links, relative parts and, on Windows, the real case resolved) as far
// as it exists, so two spellings of one file compare equal.
fs::path file_key(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    if (ec) c = p.lexically_normal();
#if defined(_WIN32) || defined(__APPLE__)
    // Case-insensitive file systems (Windows, macOS by default): the part of a path that does not exist yet keeps the
    // case it was written in, so the key folds it (ASCII letters).
    auto s = c.native();
    for (auto& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<std::remove_reference_t<decltype(ch)>>(ch - 'A' + 'a');
    c = fs::path(s);
#endif
    return c;
}

// A record of n frames may grow by `add` frames only up to what a .tas holds.
void check_grow(int64_t n, int64_t add) {
    if (add > kMaxFrames - n)
        fail(BTS_E_RANGE, "the record would be longer than " + std::to_string(kMaxFrames) + " frames, the most a .tas holds");
}

// Settings with a value of their own; the compare.* keys (kCompareKeys) are kept in the file's "compare" object.
struct SettingKey {
    const char* key;
    bool number;     // a positive number, written to the file as a number
    bool zero = false;  // 0 is allowed too (playback_speed: unlimited; view.display_rate: every picture)
};
const SettingKey kSettingKeys[] = {{"backend", false},
                                   {"default_rate", true},
                                   {"playback_speed", true, true},
                                   {"view.display_rate", true, true}};

// The Compare settings: the pair (reference, the others) and the GUI's alignment of the Compare workspace ("position"
// or nothing; whether pauses are folded, "on" or nothing; the anchor kinds used, "none" for none; the anchors removed;
// the pairs of frames marked by hand, as name=frame|name=frame..., pairs separated by commas, record names holding
// neither).
const char* const kCompareKeys[] = {"compare.reference",     "compare.others",      "compare.align", "compare.fold_pauses",
                                    "compare.anchors.kinds", "compare.anchors.off", "compare.anchors.manual"};
bool is_compare_key(const std::string& key) {
    return std::find(std::begin(kCompareKeys), std::end(kCompareKeys), key) != std::end(kCompareKeys);
}

bool parse_number(const std::string& s, double* out) {
    char* end = nullptr;
    *out = std::strtod(s.c_str(), &end);
    return !s.empty() && *end == 0 && std::isfinite(*out);
}

// A record name is also a file stem (design 6.2) and an item of the comma-separated compare.others.
bool name_char_ok(char c) { return static_cast<unsigned char>(c) >= 0x20 && !std::strchr(",/\\:*?\"<>|", c); }

std::vector<std::string> split_commas(const std::string& s) {
    std::vector<std::string> out;
    for (size_t start = 0; start < s.size();) {
        size_t comma = std::min(s.find(',', start), s.size());
        if (comma > start) out.push_back(s.substr(start, comma - start));
        start = comma + 1;
    }
    return out;
}

}  // namespace

float rate_delta(double rate) {
    float d = bts_rate_delta(rate);
    if (!(rate > 0) || !(d > 0) || !std::isfinite(d))
        fail(BTS_E_ARG, "the rate gives no usable frame delta (1000 / rate must be a positive, finite float)");
    return d;
}

// ---------------------------------------------------------------------------------------------------------------------
// Records

void Record::build_tracks() const {
    if (tracks_version == version && tracks_cuts == cuts_version && !clips.empty()) return;
    clips.assign(32, {});
    rate_runs.clear();
    int64_t n = static_cast<int64_t>(frames.size());
    for (int b = 0; b < 32; ++b) {
        auto& out = clips[b];
        auto cut = cuts.find(b);
        const std::set<int64_t>* splits = cut != cuts.end() ? &cut->second : nullptr;
        int64_t start = -1;
        for (int64_t i = 0; i <= n; ++i) {
            bool held = i < n && (frames[i].keys >> b & 1u);
            if (held && start >= 0 && splits && splits->count(i)) {  // a split: one clip ends, the next starts here
                out.push_back({start, i - start});
                start = i;
            }
            if (held && start < 0) start = i;
            if (!held && start >= 0) {
                out.push_back({start, i - start});
                start = -1;
            }
        }
    }
    for (int64_t i = 0; i < n;) {
        int64_t j = i + 1;
        while (j < n && std::memcmp(&frames[j].delta_ms, &frames[i].delta_ms, 4) == 0) ++j;
        rate_runs.push_back({i, j - i, frames[i].delta_ms, 0});
        i = j;
    }
    tracks_version = version;
    tracks_cuts = cuts_version;
}

double Record::game_time_ms() const {
    double t = 0;
    for (const auto& f : frames) t += f.delta_ms;
    return t;
}

// ---------------------------------------------------------------------------------------------------------------------
// Project basics

Project::Project() {
    settings = {{"backend", "x87soft"}, {"default_rate", "264"}, {"playback_speed", "1"}};
}

Record& Project::record(int32_t id) {
    for (auto& r : records)
        if (r->id == id) return *r;
    fail(BTS_E_NOT_FOUND, "no record " + std::to_string(id));
}

const Record& Project::record(int32_t id) const { return const_cast<Project*>(this)->record(id); }

Record* Project::find(const std::string& name) {
    for (auto& r : records)
        if (r->name == name) return r.get();
    return nullptr;
}

std::string Project::unique_name(const std::string& base) const {
    std::string stem = base.empty() ? "record" : base;
    auto taken = [&](const std::string& n) {
        return std::any_of(records.begin(), records.end(), [&](const auto& r) { return r->name == n; });
    };
    if (!taken(stem)) return stem;
    for (int i = 2;; ++i)
        if (!taken(stem + "-" + std::to_string(i))) return stem + "-" + std::to_string(i);
}

Record& Project::add_record(std::string name, int32_t level, std::vector<bts_frame> frames) {
    check_level(level);
    for (char& c : name)
        if (!name_char_ok(c)) c = '_';
    auto r = std::make_unique<Record>();
    r->id = next_record_id++;
    r->name = unique_name(name);
    r->level = level;
    r->frames = std::move(frames);
    records.push_back(std::move(r));
    dirty = true;
    return *records.back();
}

void Project::rename_record(Record& r, const std::string& name) {
    if (name.empty() || !std::all_of(name.begin(), name.end(), name_char_ok))
        fail(BTS_E_ARG, "a record name is not empty and has none of , / \\ : * ? \" < > |");
    Record* other = find(name);
    if (other && other != &r) fail(BTS_E_ARG, "another record is named " + name);
    rename_in_compare(r.name, &name);
    r.name = name;
    dirty = true;
}

void Project::set_props(Record& r, int32_t level, uint32_t colour, std::string ball_order, const std::string& label) {
    check_level(level);
    if (ball_order == "ckid") ball_order.clear();
    colour &= 0xFFFFFFu;
    if (level == r.level && colour == r.colour && ball_order == r.ball_order) return;
    Change c;
    c.kind = Change::PropsSet;
    c.record = r.id;
    c.props_before = {r.level, r.colour, r.ball_order, r.map};
    c.props_after = {level, colour, std::move(ball_order), r.map};
    std::vector<Change> changes;
    changes.push_back(std::move(c));
    execute(label, std::move(changes));
}

void Project::set_map(Record& r, MapRef map, const std::string& label) {
    if (map == r.map) return;
    Change c;
    c.kind = Change::PropsSet;
    c.record = r.id;
    c.props_before = {r.level, r.colour, r.ball_order, r.map};
    c.props_after = {r.level, r.colour, r.ball_order, std::move(map)};
    std::vector<Change> changes;
    changes.push_back(std::move(c));
    execute(label, std::move(changes));
}

// The custom map file now: BTS_MAP_NONE without one, OK when it is there with the hash it had when it was chosen,
// MISSING when it is not there, CHANGED when its content differs. Hashed again only when its size or time moved.
int32_t Record::check_map() const {
    if (map.path.empty()) return map_state = BTS_MAP_NONE;
    std::error_code ec;
    const uintmax_t size = fs::file_size(map.path, ec);
    if (ec) return map_state = BTS_MAP_MISSING;
    const fs::file_time_type time = fs::last_write_time(map.path, ec);
    if (map_state != BTS_MAP_NONE && size == map_seen_size && time == map_seen_time) return map_state;
    map_seen_size = size, map_seen_time = time;
    std::string h;
    try {
        h = sha256_file(map.path);
    } catch (const std::exception&) {
        return map_state = BTS_MAP_MISSING;
    }
    return map_state = h == map.hash ? BTS_MAP_OK : BTS_MAP_CHANGED;
}

int32_t Project::map_mark_add(int32_t level, const float pos[3], const std::string& name, const std::string& kind) {
    Change c;
    c.kind = Change::MapMarkSet;
    c.marker_id = next_map_mark_id++;
    MapMark m;
    m.id = c.marker_id;
    m.level = level;
    std::copy(pos, pos + 3, m.pos);
    m.name = name;
    m.kind = kind;
    c.mark_after = m;
    std::vector<Change> changes;
    changes.push_back(std::move(c));
    execute("add map mark", std::move(changes));
    return m.id;
}

void Project::map_mark_remove(int32_t id) {
    auto it = std::find_if(map_marks.begin(), map_marks.end(), [&](const MapMark& m) { return m.id == id; });
    if (it == map_marks.end()) fail(BTS_E_NOT_FOUND, "no map mark " + std::to_string(id));
    Change c;
    c.kind = Change::MapMarkSet;
    c.marker_id = id;
    c.mark_before = *it;
    std::vector<Change> changes;
    changes.push_back(std::move(c));
    execute("remove map mark", std::move(changes));
}

void Project::set_quirk(int32_t rec, const std::string& id, int32_t value) {
    Record& r = record(rec);
    const QuirkDef& q = settable_quirk(id, value);
    if (r.quirks.*q.field == value) return;
    Change c;
    c.kind = Change::QuirkSet;
    c.record = rec;
    c.quirks_before = c.quirks_after = r.quirks;
    c.quirks_after.*q.field = value;
    std::vector<Change> changes;
    changes.push_back(std::move(c));
    execute("quirk " + id, std::move(changes));
}

void Project::rename_in_compare(const std::string& from, const std::string* to) {
    if (auto it = settings.find("compare.reference"); it != settings.end() && it->second == from) {
        if (to)
            it->second = *to;
        else
            settings.erase(it);
    }
    if (auto it = settings.find("compare.others"); it != settings.end()) {
        std::string list;
        for (const auto& n : split_commas(it->second)) {
            if (n == from && !to) continue;
            list += (list.empty() ? "" : ",") + (n == from ? *to : n);
        }
        it->second = list;
    }
    // the pairs marked by hand name their records; a pair without the record removed is no pair any more
    if (auto it = settings.find("compare.anchors.manual"); it != settings.end()) {
        std::string pairs;
        for (const auto& pair : split_commas(it->second)) {
            std::string items;
            bool gone = false;
            for (size_t a = 0; a <= pair.size();) {
                size_t b = std::min(pair.find('|', a), pair.size());
                std::string item = pair.substr(a, b - a);
                const size_t eq = item.rfind('=');
                if (eq != std::string::npos && item.substr(0, eq) == from) {
                    if (!to) gone = true;
                    else item = *to + item.substr(eq);
                }
                if (!item.empty()) items += (items.empty() ? "" : "|") + item;
                a = b + 1;
            }
            if (!gone) pairs += (pairs.empty() ? "" : ",") + items;
        }
        it->second = pairs;
    }
}

void Project::set_setting(const std::string& key, const char* value) {
    auto def = std::find_if(std::begin(kSettingKeys), std::end(kSettingKeys), [&](const auto& k) { return key == k.key; });
    if (def == std::end(kSettingKeys) && !is_compare_key(key))
        fail(BTS_E_ARG, "unknown project setting " + key);
    if (!value) {
        settings.erase(key);
    } else {
        double d = 0;
        if (key == "backend" && std::strcmp(value, "x87soft") != 0 && std::strcmp(value, "phys2002") != 0)
            fail(BTS_E_ARG, "backend is x87soft or phys2002, not " + std::string(value));
        bool ok = parse_number(value, &d) && (d > 0 || (def != std::end(kSettingKeys) && def->zero && d == 0));
        if (def != std::end(kSettingKeys) && def->number && !ok)
            fail(BTS_E_ARG, key + " must be a " + (def->zero ? "non-negative" : "positive") + " number, not " + value);
        if (key == "default_rate") rate_delta(d);
        settings[key] = value;
    }
    dirty = true;
}

void Project::remove_record(int32_t id) {
    std::string name = record(id).name;
    // The group's changes to the record could no longer be undone.
    if (group_depth_) fail(BTS_E_BUSY, "an edit group is open");
    for (auto* l : listeners) l->record_removed(id);
    rename_in_compare(name, nullptr);
    std::erase_if(markers, [&](const Marker& m) { return m.record == id; });
    std::erase_if(records, [&](const auto& r) { return r->id == id; });
    // Undo steps that touch the record can no longer be applied.
    auto touches = [&](const Command& c) {
        return std::any_of(c.changes.begin(), c.changes.end(), [&](const Change& ch) {
            return ch.record == id || (ch.before && ch.before->record == id) || (ch.after && ch.after->record == id);
        });
    };
    std::erase_if(undo_stack, touches);
    std::erase_if(redo_stack, touches);
    dirty = true;
}

float Project::default_delta() const {
    double rate = 264;
    if (auto it = settings.find("default_rate"); it != settings.end()) rate = std::atof(it->second.c_str());
    return bts_rate_delta(rate > 0 ? rate : 264);
}

void Project::check_range(const Record& r, int64_t first, int64_t count) const {
    int64_t n = static_cast<int64_t>(r.frames.size());
    if (first < 0 || count < 0 || first > n || count > n - first)
        fail(BTS_E_RANGE, std::to_string(count) + " frames from frame " + std::to_string(first) +
                              " are outside the record (" + std::to_string(n) + " frames)");
}

// ---------------------------------------------------------------------------------------------------------------------
// Commands and undo

void Project::apply(const Change& c, bool forward) {
    if (c.kind == Change::Splice) {
        Record& r = record(c.record);
        const auto& from = forward ? c.removed : c.inserted;
        const auto& to = forward ? c.inserted : c.removed;
        int64_t old_count = static_cast<int64_t>(r.frames.size());
        auto at = r.frames.begin() + c.at;
        r.frames.erase(at, at + static_cast<int64_t>(from.size()));
        r.frames.insert(r.frames.begin() + c.at, to.begin(), to.end());
        ++r.version;
        r.modified = true;
        dirty = true;
        // Splices are trimmed to what differs, so frame c.at is the first changed one.
        for (auto* l : listeners) l->record_changed(c.record, c.at, old_count, static_cast<int64_t>(r.frames.size()));
    } else if (c.kind == Change::QuirkSet) {
        // What a run loads changed: every frame is stale, as after set_load_key.
        Record& r = record(c.record);
        r.quirks = forward ? c.quirks_after : c.quirks_before;
        ++r.version;
        dirty = true;
        int64_t n = static_cast<int64_t>(r.frames.size());
        for (auto* l : listeners) l->record_changed(c.record, 0, n, n);
    } else if (c.kind == Change::PropsSet) {
        Record& r = record(c.record);
        const RecordProps& to = forward ? c.props_after : c.props_before;
        bool load = to.level != r.level || to.ball_order != r.ball_order || !(to.map == r.map);
        r.level = to.level;
        r.colour = to.colour;
        r.ball_order = to.ball_order;
        if (!(to.map == r.map)) r.map = to.map, r.map_state = 0;
        dirty = true;
        if (load) {  // what a run loads changed: every frame is stale (the colour alone changes no run)
            ++r.version;
            int64_t n = static_cast<int64_t>(r.frames.size());
            for (auto* l : listeners) l->record_changed(c.record, 0, n, n);
        }
    } else if (c.kind == Change::CutSet) {
        Record& r = record(c.record);
        const auto& to = forward ? c.cuts_after : c.cuts_before;
        if (to.empty()) r.cuts.erase(c.cut_key);
        else r.cuts[c.cut_key] = to;
        ++r.cuts_version;
        dirty = true;
    } else if (c.kind == Change::MapMarkSet) {
        const auto& target = forward ? c.mark_after : c.mark_before;
        auto it = std::find_if(map_marks.begin(), map_marks.end(),
                               [&](const MapMark& m) { return m.id == c.marker_id; });
        if (target) {
            if (it != map_marks.end())
                *it = *target;
            else
                map_marks.push_back(*target);
        } else if (it != map_marks.end()) {
            map_marks.erase(it);
        }
        dirty = true;
    } else {
        const auto& target = forward ? c.after : c.before;
        auto it = std::find_if(markers.begin(), markers.end(), [&](const Marker& m) { return m.id == c.marker_id; });
        if (target) {
            if (it != markers.end())
                *it = *target;
            else
                markers.push_back(*target);
        } else if (it != markers.end()) {
            markers.erase(it);
        }
        dirty = true;
    }
}

void Project::execute(const std::string& label, std::vector<Change> changes) {
    std::vector<CutEdit> edits = std::move(cut_edits_);
    cut_edits_.clear();
    if (changes.empty()) return;
    // The clip splits of the records whose frames change, before the change.
    std::map<int32_t, std::map<int32_t, std::set<int64_t>>> before;
    for (const auto& c : changes)
        if (c.kind == Change::Splice) before.try_emplace(c.record, record(c.record).cuts);
    for (const auto& e : edits) before.try_emplace(e.record, record(e.record).cuts);
    for (const auto& c : changes) apply(c, true);
    // The splits follow the frames: shifted by each splice (one inside frames removed or replaced by another count
    // goes), changed as the edit asks, and kept only between two frames that hold the key.
    for (auto& [rec, old] : before) {
        std::map<int32_t, std::set<int64_t>> now = old;
        for (const auto& c : changes) {
            if (c.kind != Change::Splice || c.record != rec) continue;
            const int64_t removed = static_cast<int64_t>(c.removed.size()), inserted = static_cast<int64_t>(c.inserted.size());
            for (auto& [key, set] : now) {
                std::set<int64_t> next;
                for (int64_t f : set) {
                    if (removed == 0) next.insert(f >= c.at ? f + inserted : f);  // frames inserted before f move it
                    else if (f <= c.at) next.insert(f);
                    else if (f >= c.at + removed) next.insert(f + inserted - removed);
                    else if (removed == inserted) next.insert(f);
                }
                set = std::move(next);
            }
        }
        for (const auto& e : edits) {
            if (e.record != rec) continue;
            auto& set = now[e.key];
            set.erase(set.lower_bound(e.lo), set.upper_bound(e.hi));
            set.insert(e.add.begin(), e.add.end());
        }
        const Record& r = record(rec);
        const int64_t n = static_cast<int64_t>(r.frames.size());
        std::set<int32_t> keys;
        for (const auto& [key, set] : old) keys.insert(key);
        for (const auto& [key, set] : now) keys.insert(key);
        for (int32_t key : keys) {
            std::set<int64_t> kept;
            if (auto it = now.find(key); it != now.end())
                for (int64_t f : it->second)
                    if (f > 0 && f < n && key_held(r.frames[f - 1], key) && key_held(r.frames[f], key)) kept.insert(f);
            auto o = old.find(key);
            const std::set<int64_t> was = o != old.end() ? o->second : std::set<int64_t>{};
            if (kept == was) continue;  // (a splice does not touch the record's splits: they are still `was`)
            Change c;
            c.kind = Change::CutSet;
            c.record = rec;
            c.cut_key = key;
            c.cuts_before = was;
            c.cuts_after = kept;
            apply(c, true);
            changes.push_back(std::move(c));
        }
    }
    if (group_) {
        for (auto& c : changes) group_->changes.push_back(std::move(c));
        return;
    }
    undo_stack.push_back({label, std::move(changes)});
    redo_stack.clear();
}

void Project::begin(const std::string& label) {
    if (group_depth_++ == 0) group_ = Command{label, {}};
}

void Project::end() {
    if (group_depth_ == 0) fail(BTS_E_ARG, "bts_edit_end without bts_edit_begin");
    if (--group_depth_ > 0) return;
    Command c = std::move(*group_);
    group_.reset();
    if (!c.changes.empty()) {
        undo_stack.push_back(std::move(c));
        redo_stack.clear();
    }
}

void Project::abort() {
    if (group_depth_ == 0) fail(BTS_E_ARG, "bts_edit_abort without bts_edit_begin");
    Command c = std::move(*group_);
    group_.reset();
    group_depth_ = 0;
    for (auto it = c.changes.rbegin(); it != c.changes.rend(); ++it) apply(*it, false);
}

void Project::merge_last(const std::string& label) {
    if (group_depth_) fail(BTS_E_BUSY, "an edit group is open");
    if (undo_stack.size() < 2) fail(BTS_E_NOTHING, "fewer than two undo steps");
    Command last = std::move(undo_stack.back());
    undo_stack.pop_back();
    Command& into = undo_stack.back();
    for (auto& c : last.changes) into.changes.push_back(std::move(c));
    into.label = label;
}

void Project::undo() {
    if (group_depth_) fail(BTS_E_BUSY, "an edit group is open");
    if (undo_stack.empty()) fail(BTS_E_NOTHING, "nothing to undo");
    Command c = std::move(undo_stack.back());
    undo_stack.pop_back();
    for (auto it = c.changes.rbegin(); it != c.changes.rend(); ++it) apply(*it, false);
    redo_stack.push_back(std::move(c));
}

void Project::redo() {
    if (group_depth_) fail(BTS_E_BUSY, "an edit group is open");
    if (redo_stack.empty()) fail(BTS_E_NOTHING, "nothing to redo");
    Command c = std::move(redo_stack.back());
    redo_stack.pop_back();
    for (const auto& ch : c.changes) apply(ch, true);
    undo_stack.push_back(std::move(c));
}

void Project::push_splice(std::vector<Change>& out, int32_t rec, int64_t at, int64_t count,
                          std::vector<bts_frame> frames,
                          const std::vector<std::pair<double, int64_t>>* time_map) {
    Record& r = record(rec);
    int64_t n_new = static_cast<int64_t>(frames.size());
    check_grow(static_cast<int64_t>(r.frames.size()), n_new - count);
    int64_t total_after = static_cast<int64_t>(r.frames.size()) - count + n_new;

    // Marker changes are computed against the frames before the splice and applied after it.
    std::vector<Change> marker_changes;
    for (const auto& m : markers) {
        if (m.record != rec) continue;
        int64_t f = m.frame;
        if (f >= at + count)
            f += n_new - count;
        else if (f >= at && count != n_new) {
            int64_t off = f - at;
            if (time_map) {
                // time_map[i] = (old frame offset, new frame offset) for every old offset in the range.
                off = (*time_map)[static_cast<size_t>(off)].second;
            }
            f = at + std::min(off, std::max<int64_t>(n_new - 1, 0));
        }
        f = std::clamp<int64_t>(f, 0, std::max<int64_t>(total_after - 1, 0));
        if (f != m.frame) {
            Change c;
            c.kind = Change::MarkerSet;
            c.marker_id = m.id;
            c.before = m;
            c.after = m;
            c.after->frame = f;
            marker_changes.push_back(std::move(c));
        }
    }

    // Trim the common prefix and suffix, so the splice holds only what changes and `at` is the first changed frame.
    const bts_frame* old_begin = r.frames.data() + at;
    int64_t p = 0, lim = std::min(count, n_new);
    while (p < lim && same_frame(old_begin[p], frames[static_cast<size_t>(p)])) ++p;
    int64_t q = 0;
    while (q < lim - p && same_frame(old_begin[count - 1 - q], frames[static_cast<size_t>(n_new - 1 - q)])) ++q;
    if (p == count && p == n_new) {
        for (auto& c : marker_changes) out.push_back(std::move(c));
        return;
    }
    Change c;
    c.kind = Change::Splice;
    c.record = rec;
    c.at = at + p;
    c.removed.assign(old_begin + p, old_begin + count - q);
    c.inserted.assign(frames.begin() + p, frames.end() - q);
    out.push_back(std::move(c));
    for (auto& mc : marker_changes) out.push_back(std::move(mc));
}

// ---------------------------------------------------------------------------------------------------------------------
// Edit operations

void Project::set_keys(int32_t rec, int64_t first, int64_t count, uint32_t mask, uint32_t value) {
    if (mask & ~uint32_t{BTS_KEYS_EDITABLE}) fail(BTS_E_ARG, "mask has key bits that cannot be edited");
    Record& r = record(rec);
    check_range(r, first, count);
    std::vector<bts_frame> seg(r.frames.begin() + first, r.frames.begin() + first + count);
    for (auto& f : seg) f.keys = (f.keys & ~mask) | (value & mask);
    std::vector<Change> ch;
    push_splice(ch, rec, first, count, std::move(seg));
    execute("set keys", std::move(ch));
}

void Project::set_frames(int32_t rec, int64_t first, int64_t count, const bts_frame* src) {
    Record& r = record(rec);
    check_range(r, first, count);
    if (count && !src) fail(BTS_E_ARG, "no frames");
    check_deltas(src, static_cast<size_t>(count), BTS_E_ARG);
    std::vector<Change> ch;
    push_splice(ch, rec, first, count, std::vector<bts_frame>(src, src + count));
    execute("set frames", std::move(ch));
}

void Project::insert_frames(int32_t rec, int64_t at, int64_t count, const bts_frame* src) {
    Record& r = record(rec);
    check_range(r, at, 0);
    if (count < 0) fail(BTS_E_ARG, "negative count");
    check_grow(static_cast<int64_t>(r.frames.size()), count);
    std::vector<bts_frame> seg;
    if (src) {
        check_deltas(src, static_cast<size_t>(count), BTS_E_ARG);
        seg.assign(src, src + count);
    } else {
        float d = default_delta();
        if (at > 0)
            d = r.frames[at - 1].delta_ms;
        else if (!r.frames.empty())
            d = r.frames[0].delta_ms;
        seg.assign(static_cast<size_t>(count), bts_frame{d, 0});
    }
    std::vector<Change> ch;
    push_splice(ch, rec, at, 0, std::move(seg));
    execute("insert frames", std::move(ch));
}

void Project::delete_frames(int32_t rec, int64_t first, int64_t count) {
    Record& r = record(rec);
    check_range(r, first, count);
    std::vector<Change> ch;
    push_splice(ch, rec, first, count, {});
    execute("delete frames", std::move(ch));
}

void Project::move_run(int32_t rec, int32_t key, int64_t s, int64_t d, int32_t mode) {
    check_key(key);
    Record& r = record(rec);
    int64_t n = static_cast<int64_t>(r.frames.size());
    // a clip starts where the key goes down or at a split, and ends where it goes up or at the next split
    if (s < 0 || s >= n || !key_held(r.frames[s], key) || (s > 0 && key_held(r.frames[s - 1], key) && !r.is_cut(key, s)))
        fail(BTS_E_NOT_FOUND, "no clip of key " + std::to_string(key) + " starts at frame " + std::to_string(s));
    int64_t e = s + 1;
    while (e < n && key_held(r.frames[e], key) && !r.is_cut(key, e)) ++e;
    uint32_t bit = 1u << key;
    std::vector<Change> ch;
    if (d == 0) return;
    if (mode == BTS_MOVE_OVERWRITE) {
        if (d < -s || d > n - e) fail(BTS_E_RANGE, "the clip would leave the record");
        int64_t lo = std::min(s, s + d), hi = std::max(e, e + d);
        std::vector<bts_frame> seg(r.frames.begin() + lo, r.frames.begin() + hi);
        for (int64_t i = s; i < e; ++i) seg[static_cast<size_t>(i - lo)].keys &= ~bit;
        for (int64_t i = s + d; i < e + d; ++i) seg[static_cast<size_t>(i - lo)].keys |= bit;
        push_splice(ch, rec, lo, hi - lo, std::move(seg));
        // the clip stays a clip of its own where it lands: no split inside it, one at each end (kept where the key
        // is held on both sides)
        cut_edits_.push_back({rec, key, lo, hi, {s + d, e + d}});
    } else if (mode == BTS_MOVE_RIPPLE) {
        if (d > 0) {
            check_grow(n, d);
            bts_frame fill = r.frames[s > 0 ? s - 1 : s];
            fill.keys &= ~bit;
            push_splice(ch, rec, s, 0, std::vector<bts_frame>(static_cast<size_t>(d), fill));
        } else {
            if (d < -s) fail(BTS_E_RANGE, "the clip would leave the record");
            for (int64_t i = s + d; i < s; ++i)
                if (key_held(r.frames[i], key)) fail(BTS_E_RANGE, "the frames to remove hold the key");
            push_splice(ch, rec, s + d, -d, {});
        }
    } else {
        fail(BTS_E_ARG, "unknown move mode");
    }
    execute("move clip", std::move(ch));
}

void Project::move_edge(int32_t rec, int32_t key, int64_t e, int64_t d, int32_t mode) {
    check_key(key);
    Record& r = record(rec);
    int64_t n = static_cast<int64_t>(r.frames.size());
    // Outside the record the key counts as released, so a clip touching the start or the end has an edge there.
    auto held = [&](int64_t i) { return i >= 0 && i < n && key_held(r.frames[i], key); };
    const bool split = held(e - 1) && held(e) && r.is_cut(key, e);  // between two clips of a split run
    if (e < 0 || e > n || (held(e - 1) == held(e) && !split))
        fail(BTS_E_NOT_FOUND, "key " + std::to_string(key) + " has no edge at frame " + std::to_string(e));
    if (d == 0) return;
    uint32_t bit = 1u << key;
    bool left = held(e - 1);  // the state before the edge; the state after it is !left (a split: held on both)
    std::vector<Change> ch;
    if (split && mode == BTS_MOVE_OVERWRITE) {
        // a rolling edit: the split moves inside the held run, between the splits next to it; the frames stay
        int64_t a = e - 1, b = e + 1;
        while (a > 0 && held(a - 1) && !r.is_cut(key, a)) --a;
        while (b < n && held(b) && !r.is_cut(key, b)) ++b;
        if (e + d <= a || e + d >= b) fail(BTS_E_RANGE, "the split would leave the clips it is between");
        Change c;
        c.kind = Change::CutSet;
        c.record = rec;
        c.cut_key = key;
        c.cuts_before = r.cuts.at(key);
        c.cuts_after = c.cuts_before;
        c.cuts_after.erase(e);
        c.cuts_after.insert(e + d);
        execute("move split", {std::move(c)});
        return;
    }
    if (mode == BTS_MOVE_OVERWRITE) {
        if (d < -e || d > n - e) fail(BTS_E_RANGE, "the edge would leave the record");
        int64_t lo = std::min(e, e + d), hi = std::max(e, e + d);
        std::vector<bts_frame> seg(r.frames.begin() + lo, r.frames.begin() + hi);
        bool state = d > 0 ? left : !left;
        for (auto& f : seg) f.keys = state ? f.keys | bit : f.keys & ~bit;
        push_splice(ch, rec, lo, hi - lo, std::move(seg));
    } else if (mode == BTS_MOVE_RIPPLE) {
        if (d > 0) {
            check_grow(n, d);
            bts_frame fill = r.frames[std::max<int64_t>(e - 1, 0)];
            if (!left) fill.keys &= ~bit;  // at frame 0: the first frame with the key released
            push_splice(ch, rec, e, 0, std::vector<bts_frame>(static_cast<size_t>(d), fill));
        } else {
            if (d < -e) fail(BTS_E_RANGE, "the edge would leave the record");
            push_splice(ch, rec, e + d, -d, {});
        }
    } else {
        fail(BTS_E_ARG, "unknown move mode");
    }
    execute("move edge", std::move(ch));
}

void Project::split_clip(int32_t rec, int32_t key, int64_t frame, bool split) {
    check_key(key);
    Record& r = record(rec);
    const int64_t n = static_cast<int64_t>(r.frames.size());
    const bool inside = frame > 0 && frame < n && key_held(r.frames[frame - 1], key) && key_held(r.frames[frame], key);
    const bool there = r.is_cut(key, frame);
    if (split && !inside)
        fail(BTS_E_NOT_FOUND, "key " + std::to_string(key) + " is not held on both frames " + std::to_string(frame - 1) +
                                  " and " + std::to_string(frame));
    if (!split && !there)
        fail(BTS_E_NOT_FOUND, "key " + std::to_string(key) + " has no split at frame " + std::to_string(frame));
    if (split && there) return;
    Change c;
    c.kind = Change::CutSet;
    c.record = rec;
    c.cut_key = key;
    if (there || r.cuts.count(key)) c.cuts_before = r.cuts.at(key);
    c.cuts_after = c.cuts_before;
    if (split) c.cuts_after.insert(frame);
    else c.cuts_after.erase(frame);
    execute(split ? "split clip" : "join clips", {std::move(c)});
}

std::vector<bts_frame> resample(const std::vector<bts_frame>& seg, float new_delta, bts_rate_report* report) {
    int64_t n = static_cast<int64_t>(seg.size());
    std::vector<double> t(static_cast<size_t>(n) + 1, 0.0);
    for (int64_t i = 0; i < n; ++i) t[i + 1] = t[i] + seg[i].delta_ms;
    double nd = new_delta;
    if (!(t[n] / nd <= static_cast<double>(kMaxFrames)))  // also NaN
        fail(BTS_E_RANGE, "the new rate would give more than " + std::to_string(kMaxFrames) + " frames");
    int64_t m = n ? std::max<int64_t>(1, std::llround(t[n] / nd)) : 0;
    std::vector<bts_frame> out(static_cast<size_t>(m), bts_frame{new_delta, n ? seg[0].keys : 0});
    bts_rate_report rep{};
    rep.old_frames = n;
    rep.new_frames = m;
    rep.old_time_ms = t[n];
    rep.new_time_ms = static_cast<double>(m) * nd;
    struct Edge {
        int64_t idx;
        bool state;
    };
    for (int b = 0; b < 32 && n; ++b) {
        std::vector<Edge> edges;
        for (int64_t i = 1; i < n; ++i) {
            bool s = seg[i].keys >> b & 1u;
            if (s == static_cast<bool>(seg[i - 1].keys >> b & 1u)) continue;
            int64_t idx = std::clamp<int64_t>(std::llround(t[i] / nd), 0, m);
            double shift = std::abs(static_cast<double>(idx) * nd - t[i]);
            rep.max_shift_ms = std::max(rep.max_shift_ms, shift);
            if (shift > 1e-6) ++rep.edges_moved;
            edges.push_back({idx, s});
        }
        rep.edges += static_cast<int32_t>(edges.size());
        bool state = seg[0].keys >> b & 1u;
        size_t e = 0;
        int32_t kept = 0;
        for (int64_t j = 0; j < m; ++j) {
            bool prev = state;
            while (e < edges.size() && edges[e].idx <= j) state = edges[e++].state;
            if (j > 0 && state != prev) ++kept;
            out[j].keys = state ? out[j].keys | (1u << b) : out[j].keys & ~(1u << b);
        }
        rep.edges_lost += static_cast<int32_t>(edges.size()) - kept;
    }
    if (report) *report = rep;
    return out;
}

void Project::set_rate(int32_t rec, int64_t first, int64_t count, double rate, int32_t mode, bts_rate_report* report) {
    float nd = rate_delta(rate);
    Record& r = record(rec);
    check_range(r, first, count);
    std::vector<bts_frame> seg(r.frames.begin() + first, r.frames.begin() + first + count);
    std::vector<Change> ch;
    if (mode == BTS_RATE_KEEP_FRAMES) {
        bts_rate_report rep{};
        rep.old_frames = rep.new_frames = count;
        for (auto& f : seg) {
            rep.old_time_ms += f.delta_ms;
            f.delta_ms = nd;
            rep.new_time_ms += nd;
        }
        if (report) *report = rep;
        push_splice(ch, rec, first, count, std::move(seg));
    } else if (mode == BTS_RATE_KEEP_GAME_TIME) {
        auto out = resample(seg, nd, report);
        // Markers inside the range keep their game time.
        std::vector<std::pair<double, int64_t>> map(static_cast<size_t>(count));
        double t = 0;
        for (int64_t i = 0; i < count; ++i) {
            map[i] = {t, std::min<int64_t>(std::llround(t / nd), static_cast<int64_t>(out.size()) - 1)};
            t += seg[i].delta_ms;
        }
        push_splice(ch, rec, first, count, std::move(out), &map);
    } else {
        fail(BTS_E_ARG, "unknown rate mode");
    }
    execute("change rate", std::move(ch));
}

void Project::rate_report(int32_t rec, int64_t first, int64_t count, double rate, int32_t mode,
                          bts_rate_report* report) const {
    float nd = rate_delta(rate);
    const Record& r = record(rec);
    check_range(r, first, count);
    std::vector<bts_frame> seg(r.frames.begin() + first, r.frames.begin() + first + count);
    if (mode == BTS_RATE_KEEP_FRAMES) {
        bts_rate_report rep{};
        rep.old_frames = rep.new_frames = count;
        for (const auto& f : seg) rep.old_time_ms += f.delta_ms, rep.new_time_ms += nd;
        *report = rep;
    } else if (mode == BTS_RATE_KEEP_GAME_TIME) {
        resample(seg, nd, report);
    } else {
        fail(BTS_E_ARG, "unknown rate mode");
    }
}

void Project::copy(int32_t rec, int64_t first, int64_t count, uint32_t tracks) {
    Record& r = record(rec);
    check_range(r, first, count);
    if (!count || !tracks) fail(BTS_E_ARG, "nothing to copy");
    clipboard.assign(r.frames.begin() + first, r.frames.begin() + first + count);
    clipboard_tracks = tracks;
}

void Project::cut(int32_t rec, int64_t first, int64_t count, uint32_t tracks) {
    copy(rec, first, count, tracks);
    if (tracks == BTS_TRACK_ALL) {
        std::vector<Change> ch;
        push_splice(ch, rec, first, count, {});
        execute("cut", std::move(ch));
    } else {
        uint32_t mask = tracks & BTS_KEYS_EDITABLE;
        Record& r = record(rec);
        std::vector<bts_frame> seg(r.frames.begin() + first, r.frames.begin() + first + count);
        for (auto& f : seg) f.keys &= ~mask;
        std::vector<Change> ch;
        push_splice(ch, rec, first, count, std::move(seg));
        execute("cut", std::move(ch));
    }
}

void Project::paste(int32_t rec, int64_t at, int32_t mode, int32_t rate_mode, bts_rate_report* report) {
    if (clipboard.empty()) fail(BTS_E_NOTHING, "the clipboard is empty");
    Record& r = record(rec);
    check_range(r, at, 0);
    int64_t n = static_cast<int64_t>(r.frames.size());
    float target = n ? r.frames[std::min(at, n - 1)].delta_ms : default_delta();
    // Only editable key bits are pasted; a ripple paste of every track inserts the frames as copied (design 6.1).
    uint32_t kmask = clipboard_tracks & BTS_KEYS_EDITABLE;
    bool with_delta = clipboard_tracks & BTS_TRACK_DELTA;
    bool whole = clipboard_tracks == BTS_TRACK_ALL;

    std::vector<bts_frame> clip = clipboard;
    if (!with_delta) {
        bool differs = std::any_of(clip.begin(), clip.end(),
                                   [&](const bts_frame& f) { return std::memcmp(&f.delta_ms, &target, 4) != 0; });
        if (differs) {
            if (rate_mode == BTS_RATE_ASK) fail(BTS_E_RATE_MISMATCH, "the clipboard's rate differs from the target's");
            if (rate_mode == BTS_RATE_KEEP_GAME_TIME) clip = resample(clip, target, report);
        }
    }
    int64_t len = static_cast<int64_t>(clip.size());
    std::vector<Change> ch;
    if (mode == BTS_MOVE_OVERWRITE) {
        int64_t replaced = std::min(len, n - at);
        std::vector<bts_frame> seg(r.frames.begin() + at, r.frames.begin() + at + replaced);
        seg.resize(static_cast<size_t>(len), bts_frame{target, 0});
        for (int64_t i = 0; i < len; ++i) {
            seg[i].keys = (seg[i].keys & ~kmask) | (clip[i].keys & kmask);
            if (with_delta) seg[i].delta_ms = clip[i].delta_ms;
        }
        push_splice(ch, rec, at, replaced, std::move(seg));
    } else if (mode == BTS_MOVE_RIPPLE) {
        std::vector<bts_frame> seg(static_cast<size_t>(len));
        for (int64_t i = 0; i < len; ++i)
            seg[i] = whole ? clip[i] : bts_frame{with_delta ? clip[i].delta_ms : target, clip[i].keys & kmask};
        push_splice(ch, rec, at, 0, std::move(seg));
    } else {
        fail(BTS_E_ARG, "unknown paste mode");
    }
    execute("paste", std::move(ch));
}

// ---------------------------------------------------------------------------------------------------------------------
// Markers

int32_t Project::marker_add(int32_t rec, int64_t frame, const std::string& name, uint32_t colour) {
    Record& r = record(rec);
    if (frame < 0 || frame >= static_cast<int64_t>(std::max<size_t>(r.frames.size(), 1)))
        fail(BTS_E_RANGE, "marker frame outside the record");
    Change c;
    c.kind = Change::MarkerSet;
    c.marker_id = next_marker_id++;
    c.after = Marker{c.marker_id, rec, frame, name, colour & 0xFFFFFFu};
    std::vector<Change> ch;
    ch.push_back(std::move(c));
    execute("add marker", std::move(ch));
    return next_marker_id - 1;
}

void Project::marker_remove(int32_t id) {
    auto it = std::find_if(markers.begin(), markers.end(), [&](const Marker& m) { return m.id == id; });
    if (it == markers.end()) fail(BTS_E_NOT_FOUND, "no marker " + std::to_string(id));
    Change c;
    c.kind = Change::MarkerSet;
    c.marker_id = id;
    c.before = *it;
    std::vector<Change> ch;
    ch.push_back(std::move(c));
    execute("remove marker", std::move(ch));
}

void Project::marker_update(int32_t id, int64_t frame, const char* name, uint32_t colour) {
    auto it = std::find_if(markers.begin(), markers.end(), [&](const Marker& m) { return m.id == id; });
    if (it == markers.end()) fail(BTS_E_NOT_FOUND, "no marker " + std::to_string(id));
    const Record& r = record(it->record);
    if (frame < 0 || frame >= static_cast<int64_t>(std::max<size_t>(r.frames.size(), 1)))
        fail(BTS_E_RANGE, "marker frame outside the record");
    Change c;
    c.kind = Change::MarkerSet;
    c.marker_id = id;
    c.before = *it;
    c.after = *it;
    c.after->frame = frame;
    if (name) c.after->name = name;
    c.after->colour = colour & 0xFFFFFFu;
    if (c.after->frame == it->frame && c.after->name == it->name && c.after->colour == it->colour) return;
    std::vector<Change> ch;
    ch.push_back(std::move(c));
    execute("edit marker", std::move(ch));
}

// ---------------------------------------------------------------------------------------------------------------------
// Project file (design 6.2)

namespace {

std::string json_str(yyjson_val* v, const char* key, const char* def = "") {
    yyjson_val* x = yyjson_obj_get(v, key);
    return yyjson_is_str(x) ? yyjson_get_str(x) : def;
}

std::string number_text(double d) {
    char buf[32];
    if (d == std::floor(d) && std::abs(d) < 1e15)
        std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(d));
    else
        std::snprintf(buf, sizeof buf, "%.17g", d);
    return buf;
}

// "view.display_rate" is "display_rate" inside the object "view".
std::pair<std::string, std::string> split_key(const std::string& key) {
    size_t dot = key.find('.');
    return dot == std::string::npos ? std::pair{std::string(), key} : std::pair{key.substr(0, dot), key.substr(dot + 1)};
}

// lexically_relative compares names exactly; on Windows a drive letter or folder written in another case would make
// the path absolute (with the user's folders in it), so both sides are made canonical first.
fs::path relative_to(const fs::path& p, const fs::path& dir) {
    std::error_code e1, e2;
    fs::path cp = fs::weakly_canonical(p, e1), cd = fs::weakly_canonical(dir, e2);
    fs::path rel = e1 || e2 ? p.lexically_relative(dir) : cp.lexically_relative(cd);
    return rel.empty() ? p : rel;
}

}  // namespace

std::unique_ptr<Project> Project::open(const fs::path& file) {
    auto data = read_file(file);
    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_opts(reinterpret_cast<char*>(data.data()), data.size(), 0, nullptr, &err);
    if (!doc) fail(BTS_E_FORMAT, path_to_utf8(file) + ": " + err.msg + " at byte " + std::to_string(err.pos));
    std::unique_ptr<yyjson_doc, void (*)(yyjson_doc*)> hold(doc, yyjson_doc_free);
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) fail(BTS_E_FORMAT, "a project file is a JSON object");
    if (yyjson_get_int(yyjson_obj_get(root, "format")) != 1) fail(BTS_E_FORMAT, "unsupported project format");

    auto p = std::make_unique<Project>();
    p->path = fs::absolute(file);
    fs::path dir = p->path.parent_path();
    yyjson_val* st = yyjson_obj_get(root, "settings");
    for (const auto& k : kSettingKeys) {
        auto [group, leaf] = split_key(k.key);
        yyjson_val* v = yyjson_obj_get(group.empty() ? st : yyjson_obj_get(st, group.c_str()), leaf.c_str());
        if (!yyjson_is_str(v) && !yyjson_is_num(v)) continue;
        try {
            p->set_setting(k.key, yyjson_is_str(v) ? yyjson_get_str(v) : number_text(yyjson_get_num(v)).c_str());
        } catch (const Error& e) {
            fail(BTS_E_FORMAT, path_to_utf8(file) + ": " + e.what());
        }
    }

    size_t i, max;
    yyjson_val* v;
    yyjson_arr_foreach(yyjson_obj_get(root, "records"), i, max, v) {
        std::string name = json_str(v, "id");
        std::string tas = json_str(v, "tas");
        if (tas.empty()) fail(BTS_E_FORMAT, "record " + name + " has no tas path");
        int64_t level = yyjson_get_sint(yyjson_obj_get(v, "level"));
        if (level < 0 || level > 13) fail(BTS_E_FORMAT, "record " + name + " has level " + std::to_string(level));
        fs::path tp = dir / path_from_utf8(tas);
        auto bytes = read_file(tp);
        Record& r = p->add_record(name, static_cast<int32_t>(level), tas_decode(bytes.data(), bytes.size()));
        r.tas_path = tp.lexically_normal();
        colour_from_string(json_str(v, "colour", "#e0a030"), &r.colour);
        r.ball_order = json_str(v, "ball_order");
        if (r.ball_order == "ckid") r.ball_order.clear();
        // a custom map: its file relative to the project (or absolute on another drive) and the hash it had
        if (yyjson_val* m = yyjson_obj_get(v, "map"); yyjson_is_obj(m)) {
            const std::string map_file = json_str(m, "file");
            if (map_file.empty()) fail(BTS_E_FORMAT, "record " + name + " has a map without a file");
            r.map.path = (dir / path_from_utf8(map_file)).lexically_normal();
            r.map.hash = json_str(m, "sha256");
        }
        r.notes = json_str(v, "notes");
        // Clip splits, [key, frame] pairs; one that is not between two frames holding the key (the .tas changed) goes.
        size_t ci, cmax;
        yyjson_val* cv;
        yyjson_arr_foreach(yyjson_obj_get(v, "cuts"), ci, cmax, cv) {
            if (!yyjson_is_arr(cv) || yyjson_arr_size(cv) != 2) fail(BTS_E_FORMAT, "record " + name + ": a cut is not [key, frame]");
            const int64_t key = yyjson_get_sint(yyjson_arr_get(cv, 0)), f = yyjson_get_sint(yyjson_arr_get(cv, 1));
            const int64_t n = static_cast<int64_t>(r.frames.size());
            if (key >= 0 && key < 32 && f > 0 && f < n && key_held(r.frames[f - 1], int32_t(key)) &&
                key_held(r.frames[f], int32_t(key)))
                r.cuts[int32_t(key)].insert(f), ++r.cuts_version;  // (the clips may have been listed already)
        }
        // A quirk the file leaves out keeps its default (files from before the quirks have none).
        size_t qi, qmax;
        yyjson_val *qk, *qv;
        yyjson_obj_foreach(yyjson_obj_get(v, "quirks"), qi, qmax, qk, qv) {
            std::string id = yyjson_get_str(qk);
            if (id == "extra_x87") {  // a switch of older files; every record now runs as with it on
                if (yyjson_is_false(qv)) p->had_float_score_balls = true;
                continue;
            }
            const QuirkDef* q = find_quirk(id);
            bool is_switch = q && q->info.kind == BTS_QUIRK_SWITCH;
            if (!q || !q->field || !(is_switch ? yyjson_is_bool(qv) : yyjson_is_int(qv)))
                fail(BTS_E_FORMAT, "record " + name + ": quirk " + id + " is not a settable " +
                                       (is_switch ? "switch (true or false)" : "quirk with a whole number"));
            int64_t value = is_switch ? int64_t{yyjson_get_bool(qv)} : yyjson_get_sint(qv);
            if (value < q->info.min_value || value > q->info.max_value)
                fail(BTS_E_FORMAT, "record " + name + ": quirk " + id + " is out of range");
            r.quirks.*q->field = static_cast<int32_t>(value);
        }
    }
    yyjson_arr_foreach(yyjson_obj_get(root, "markers"), i, max, v) {
        Record* r = p->find(json_str(v, "record"));
        if (!r) fail(BTS_E_FORMAT, "a marker names an unknown record");
        Marker m;
        m.id = p->next_marker_id++;
        m.record = r->id;
        // The .tas may have been shortened outside the Studio: a marker past its end goes to the last frame.
        m.frame = std::clamp<int64_t>(yyjson_get_sint(yyjson_obj_get(v, "frame")), 0,
                                      std::max<int64_t>(static_cast<int64_t>(r->frames.size()) - 1, 0));
        m.name = json_str(v, "name");
        colour_from_string(json_str(v, "colour", "#40c0ff"), &m.colour);
        p->markers.push_back(m);
    }
    yyjson_arr_foreach(yyjson_obj_get(root, "map_marks"), i, max, v) {
        MapMark m;
        m.id = p->next_map_mark_id++;
        m.level = static_cast<int32_t>(yyjson_get_int(yyjson_obj_get(v, "level")));
        yyjson_val* pos = yyjson_obj_get(v, "pos");
        for (size_t k = 0; k < 3; ++k) m.pos[k] = static_cast<float>(yyjson_get_num(yyjson_arr_get(pos, k)));
        m.name = json_str(v, "name");
        m.kind = json_str(v, "kind");
        p->map_marks.push_back(m);
    }
    if (yyjson_val* c = yyjson_obj_get(root, "compare"); yyjson_is_obj(c)) {
        p->settings["compare.reference"] = json_str(c, "reference");
        std::string others;
        yyjson_arr_foreach(yyjson_obj_get(c, "others"), i, max, v) {
            if (!others.empty()) others += ",";
            others += yyjson_get_str(v) ? yyjson_get_str(v) : "";
        }
        p->settings["compare.others"] = others;
        if (std::string a = json_str(c, "align"); !a.empty()) p->settings["compare.align"] = a;
        if (yyjson_get_bool(yyjson_obj_get(c, "fold_pauses"))) p->settings["compare.fold_pauses"] = "on";
        auto list = [&](const char* name, const char* key, const char* empty) {
            yyjson_val* arr = yyjson_obj_get(c, name);
            if (!yyjson_is_arr(arr)) return;
            std::string s;
            size_t j, jmax;
            yyjson_val* w;
            yyjson_arr_foreach(arr, j, jmax, w) {
                if (yyjson_is_str(w)) s += (s.empty() ? "" : ",") + std::string(yyjson_get_str(w));
            }
            p->settings[key] = s.empty() ? empty : s;
        };
        list("anchor_kinds", "compare.anchors.kinds", "none");
        list("anchors_off", "compare.anchors.off", "");
        if (yyjson_val* arr = yyjson_obj_get(c, "anchors_manual"); yyjson_is_arr(arr)) {
            std::string pairs;
            size_t j, jmax;
            yyjson_val* pair;
            yyjson_arr_foreach(arr, j, jmax, pair) {
                std::string items;
                size_t q, qmax;
                yyjson_val *k, *f;
                yyjson_obj_foreach(pair, q, qmax, k, f) {
                    items += (items.empty() ? "" : "|") + std::string(yyjson_get_str(k)) + "=" +
                             std::to_string(yyjson_get_int(f));
                }
                if (!items.empty()) pairs += (pairs.empty() ? "" : ",") + items;
            }
            p->settings["compare.anchors.manual"] = pairs;
        }
    }
    yyjson_arr_foreach(yyjson_obj_get(root, "colour_rules"), i, max, v) {
        ColourRule cr;
        cr.channel = json_str(v, "channel");
        cr.palette = json_str(v, "palette", "viridis");
        yyjson_val* range = yyjson_obj_get(v, "range");
        cr.lo = yyjson_get_num(yyjson_arr_get(range, 0));
        cr.hi = yyjson_get_num(yyjson_arr_get(range, 1));
        p->colour_rules.push_back(cr);
    }
    for (auto& r : p->records) r->modified = false;
    p->dirty = p->had_float_score_balls;
    return p;
}

void Project::save(const fs::path* target) {
    fs::path file = target ? fs::absolute(*target) : path;
    if (file.empty()) fail(BTS_E_ARG, "the project has no path yet");
    fs::path dir = file.parent_path();

    // Two records never write one file. A project file written by hand may name one twice: the later record gets a
    // free path, as a new record does.
    std::vector<fs::path> keys;
    for (auto& r : records) {
        fs::path k = r->tas_path.empty() ? fs::path() : file_key(r->tas_path);
        if (!k.empty() && std::find(keys.begin(), keys.end(), k) != keys.end()) {
            r->tas_path.clear();
            r->modified = true;
            k.clear();
        }
        keys.push_back(k);
    }

    // The frames live in .tas files beside the project (design 6.2); write the ones that changed first.
    for (auto& r : records) {
        fs::path tas = r->tas_path.empty() ? free_tas_path(dir, r->name) : r->tas_path;
        if (r->modified || !fs::exists(tas)) {
            auto bytes = tas_encode(r->frames);
            write_file(tas, bytes.data(), bytes.size());
            r->modified = false;
        }
        r->tas_path = tas;  // only once written: a failed save leaves the record without a path
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    std::unique_ptr<yyjson_mut_doc, void (*)(yyjson_mut_doc*)> hold(doc, yyjson_mut_doc_free);
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "format", 1);

    yyjson_mut_val* st = yyjson_mut_obj_add_obj(doc, root, "settings");
    for (const auto& k : kSettingKeys) {
        auto it = settings.find(k.key);
        if (it == settings.end()) continue;
        auto [group, leaf] = split_key(k.key);
        yyjson_mut_val* obj = group.empty() ? st : yyjson_mut_obj_get(st, group.c_str());
        if (!obj) yyjson_mut_obj_add(st, yyjson_mut_strcpy(doc, group.c_str()), obj = yyjson_mut_obj(doc));
        yyjson_mut_val* value = yyjson_mut_strcpy(doc, it->second.c_str());
        double d = 0;
        if (k.number && parse_number(it->second, &d))  // whole numbers stay integers ("default_rate": 264)
            value = d == std::floor(d) && d < 9e15 ? yyjson_mut_sint(doc, static_cast<int64_t>(d)) : yyjson_mut_real(doc, d);
        yyjson_mut_obj_add(obj, yyjson_mut_strcpy(doc, leaf.c_str()), value);
    }

    yyjson_mut_val* recs = yyjson_mut_obj_add_arr(doc, root, "records");
    for (const auto& r : records) {
        yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, recs);
        yyjson_mut_obj_add_strcpy(doc, o, "id", r->name.c_str());
        yyjson_mut_obj_add_int(doc, o, "level", r->level);
        std::u8string g = relative_to(r->tas_path, dir).generic_u8string();
        std::string rels(g.begin(), g.end());
        yyjson_mut_obj_add_strcpy(doc, o, "tas", rels.c_str());
        yyjson_mut_obj_add_strcpy(doc, o, "colour", colour_to_string(r->colour).c_str());
        yyjson_mut_obj_add_strcpy(doc, o, "ball_order", r->ball_order.empty() ? "ckid" : r->ball_order.c_str());
        if (!r->map.path.empty()) {
            yyjson_mut_val* m = yyjson_mut_obj_add_obj(doc, o, "map");
            std::u8string mg = relative_to(r->map.path, dir).generic_u8string();
            std::string mrel(mg.begin(), mg.end());
            yyjson_mut_obj_add_strcpy(doc, m, "file", mrel.c_str());
            yyjson_mut_obj_add_strcpy(doc, m, "sha256", r->map.hash.c_str());
        }
        yyjson_mut_val* q = yyjson_mut_obj_add_obj(doc, o, "quirks");
        for (const QuirkDef& d : quirk_table()) {
            if (!d.field) continue;
            int32_t value = r->quirks.*d.field;
            if (d.info.kind == BTS_QUIRK_SWITCH)
                yyjson_mut_obj_add_bool(doc, q, d.info.id, value != 0);
            else
                yyjson_mut_obj_add_int(doc, q, d.info.id, value);
        }
        yyjson_mut_obj_add_strcpy(doc, o, "notes", r->notes.c_str());
        if (!r->cuts.empty()) {
            yyjson_mut_val* cuts = yyjson_mut_obj_add_arr(doc, o, "cuts");
            for (const auto& [key, set] : r->cuts)
                for (int64_t f : set) {
                    yyjson_mut_val* pair = yyjson_mut_arr_add_arr(doc, cuts);
                    yyjson_mut_arr_add_int(doc, pair, key);
                    yyjson_mut_arr_add_int(doc, pair, f);
                }
        }
    }
    yyjson_mut_val* mk = yyjson_mut_obj_add_arr(doc, root, "markers");
    for (const auto& m : markers) {
        yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, mk);
        yyjson_mut_obj_add_strcpy(doc, o, "record", record(m.record).name.c_str());
        yyjson_mut_obj_add_int(doc, o, "frame", m.frame);
        yyjson_mut_obj_add_strcpy(doc, o, "name", m.name.c_str());
        yyjson_mut_obj_add_strcpy(doc, o, "colour", colour_to_string(m.colour).c_str());
    }
    yyjson_mut_val* mm = yyjson_mut_obj_add_arr(doc, root, "map_marks");
    for (const auto& m : map_marks) {
        yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, mm);
        yyjson_mut_obj_add_int(doc, o, "level", m.level);
        yyjson_mut_val* pos = yyjson_mut_obj_add_arr(doc, o, "pos");
        for (float c : m.pos) yyjson_mut_arr_add_real(doc, pos, c);
        yyjson_mut_obj_add_strcpy(doc, o, "name", m.name.c_str());
        yyjson_mut_obj_add_strcpy(doc, o, "kind", m.kind.c_str());
    }
    yyjson_mut_val* cmp = yyjson_mut_obj_add_obj(doc, root, "compare");
    auto ref = settings.find("compare.reference");
    yyjson_mut_obj_add_strcpy(doc, cmp, "reference", ref == settings.end() ? "" : ref->second.c_str());
    yyjson_mut_val* others = yyjson_mut_obj_add_arr(doc, cmp, "others");
    if (auto o = settings.find("compare.others"); o != settings.end())
        for (const auto& name : split_commas(o->second)) yyjson_mut_arr_add_strcpy(doc, others, name.c_str());
    if (auto a = settings.find("compare.align"); a != settings.end() && !a->second.empty())
        yyjson_mut_obj_add_strcpy(doc, cmp, "align", a->second.c_str());
    if (auto f = settings.find("compare.fold_pauses"); f != settings.end() && f->second == "on")
        yyjson_mut_obj_add_bool(doc, cmp, "fold_pauses", true);
    if (auto k = settings.find("compare.anchors.kinds"); k != settings.end() && !k->second.empty()) {
        yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, cmp, "anchor_kinds");
        if (k->second != "none")
            for (const auto& n : split_commas(k->second)) yyjson_mut_arr_add_strcpy(doc, arr, n.c_str());
    }
    if (auto o = settings.find("compare.anchors.off"); o != settings.end() && !o->second.empty()) {
        yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, cmp, "anchors_off");
        for (const auto& n : split_commas(o->second)) yyjson_mut_arr_add_strcpy(doc, arr, n.c_str());
    }
    if (auto m = settings.find("compare.anchors.manual"); m != settings.end() && !m->second.empty()) {
        yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, cmp, "anchors_manual");
        for (const auto& pair : split_commas(m->second)) {
            yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, arr);
            for (size_t a = 0; a < pair.size();) {
                size_t b = std::min(pair.find('|', a), pair.size());
                const std::string item = pair.substr(a, b - a);
                const size_t eq = item.rfind('=');
                if (eq != std::string::npos)
                    yyjson_mut_obj_add(o, yyjson_mut_strcpy(doc, item.substr(0, eq).c_str()),
                                       yyjson_mut_int(doc, std::atoll(item.c_str() + eq + 1)));
                a = b + 1;
            }
        }
    }
    yyjson_mut_val* rules = yyjson_mut_obj_add_arr(doc, root, "colour_rules");
    for (const auto& cr : colour_rules) {
        yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, rules);
        yyjson_mut_obj_add_strcpy(doc, o, "channel", cr.channel.c_str());
        yyjson_mut_obj_add_strcpy(doc, o, "palette", cr.palette.c_str());
        yyjson_mut_val* range = yyjson_mut_obj_add_arr(doc, o, "range");
        yyjson_mut_arr_add_real(doc, range, cr.lo);
        yyjson_mut_arr_add_real(doc, range, cr.hi);
    }

    size_t len = 0;
    char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
    if (!text) fail(BTS_E_IO, "JSON write failed");
    std::string out(text, len);
    std::free(text);
    out += "\n";
    write_file(file, out.data(), out.size());
    path = file;
    dirty = had_float_score_balls = false;
}

const Record* Project::tas_user(const fs::path& tas, const Record* except) const {
    fs::path k = file_key(tas);
    for (const auto& r : records)
        if (r.get() != except && !r->tas_path.empty() && file_key(r->tas_path) == k) return r.get();
    return nullptr;
}

fs::path Project::free_tas_path(const fs::path& dir, const std::string& name) const {
    auto taken = [&](const fs::path& p) {
        std::error_code ec;
        return fs::exists(p, ec) || tas_user(p);
    };
    fs::path p = dir / path_from_utf8(name + ".tas");
    for (int i = 2; taken(p); ++i) p = dir / path_from_utf8(name + "-" + std::to_string(i) + ".tas");
    return p;
}

}  // namespace bts
