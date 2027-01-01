// Records, the edit model with undo (design 7), markers, map marks, colour rules and the project file (design 6.2).
#pragma once

#include "common.hpp"
#include "quirks.hpp"

#include <map>
#include <set>
#include <memory>
#include <optional>

namespace bts {

// A custom map: a level file of the user's (an .nmo) that the engines load into the record's level slot instead of the
// slot's own file; the slot still decides the start ball, the sky, the music and the level bonus.
struct MapRef {
    fs::path path;     // absolute; empty: the original level
    std::string hash;  // sha256 of the file when it was chosen (hex)
    bool operator==(const MapRef& o) const { return path == o.path && hash == o.hash; }
};

struct Record {
    int32_t id = 0;
    std::string name;
    int32_t level = 0;
    MapRef map;
    fs::path tas_path;
    uint32_t colour = 0xE0A030;
    std::string ball_order;  // "" = "ckid"
    Quirks quirks;
    std::string notes;
    std::vector<bts_frame> frames;
    // Where a key's held run is split into clips (the Timeline's razor): frame c splits it between c - 1 and c, both
    // holding the key. Edits keep them with the frames (Project::execute); a split no longer between two held frames
    // goes. Not part of `version` (no run depends on them); cuts_version is raised by every change.
    std::map<int32_t, std::set<int64_t>> cuts;
    uint64_t cuts_version = 0;
    bool is_cut(int32_t key, int64_t frame) const {
        auto it = cuts.find(key);
        return it != cuts.end() && it->second.count(frame);
    }
    uint64_t version = 1;  // raised by every change of the frames, the level, the ball order or a quirk
    bool modified = false;

    // tas_path as UTF-8 for bts_record_info (replaced only when the path changes, so earlier views stay valid).
    mutable std::string tas_text;
    // The map file as found when last looked at (bts_map_state), by its size and time; the path as UTF-8.
    mutable std::string map_text;
    mutable int32_t map_state = 0;
    mutable uintmax_t map_seen_size = 0;
    mutable fs::file_time_type map_seen_time{};
    int32_t check_map() const;
    // Derived tracks, rebuilt when version changes.
    mutable uint64_t tracks_version = 0, tracks_cuts = 0;
    mutable std::vector<std::vector<bts_clip>> clips;  // per key bit (32)
    mutable std::vector<bts_rate_run> rate_runs;
    void build_tracks() const;
    double game_time_ms() const;
};

struct Marker {
    int32_t id = 0;
    int32_t record = 0;
    int64_t frame = 0;
    std::string name;
    uint32_t colour = 0x40C0FF;
};

struct MapMark {
    int32_t id = 0;
    int32_t level = 0;
    float pos[3] = {};
    std::string name, kind;
};

struct ColourRule {
    std::string channel, palette;
    double lo = 0, hi = 0;
};

// The record properties an edit changes as one (level, colour, ball order).
struct RecordProps {
    int32_t level = 0;
    uint32_t colour = 0;
    std::string ball_order;
    MapRef map;
};

// One invertible primitive change. A command is a list of them; undo applies the inverses in reverse order.
struct Change {
    enum Kind { Splice, MarkerSet, QuirkSet, PropsSet, MapMarkSet, CutSet } kind = Splice;
    // Splice: frames [at, at + removed.size()) of `record` become `inserted`.
    int32_t record = 0;
    int64_t at = 0;
    std::vector<bts_frame> removed, inserted;
    // MarkerSet: the marker `marker_id` goes from `before` to `after` (nullopt = absent).
    int32_t marker_id = 0;
    std::optional<Marker> before, after;
    // QuirkSet: `quirks` of `record` goes from `quirks_before` to `quirks_after`.
    Quirks quirks_before, quirks_after;
    // PropsSet: the properties of `record` go from `props_before` to `props_after`.
    RecordProps props_before, props_after;
    // MapMarkSet: the map mark `marker_id` goes from `mark_before` to `mark_after` (nullopt = absent).
    std::optional<MapMark> mark_before, mark_after;
    // CutSet: the clip splits of `cut_key` in `record` go from `cuts_before` to `cuts_after`.
    int32_t cut_key = 0;
    std::set<int64_t> cuts_before, cuts_after;
};

struct Command {
    std::string label;
    std::vector<Change> changes;
};

// Sessions follow the project's edits through this interface (all on the project's thread).
class ProjectListener {
public:
    virtual ~ProjectListener() = default;
    // Frames from `first` on may differ; the record had old_count frames and has new_count now.
    virtual void record_changed(int32_t record, int64_t first, int64_t old_count, int64_t new_count) = 0;
    virtual void record_removed(int32_t record) = 0;
};

class Project {
public:
    Project();
    static std::unique_ptr<Project> open(const fs::path& path);
    void save(const fs::path* path);

    fs::path path;
    bool dirty = false;
    bool had_float_score_balls = false;  // the opened file had the removed switch "extra_x87" off in a record
    // The project settings (btstudio.h) as text; set_setting checks every value.
    std::map<std::string, std::string> settings;
    void set_setting(const std::string& key, const char* value);  // value null removes the key

    std::vector<std::unique_ptr<Record>> records;
    std::vector<Marker> markers;
    std::vector<MapMark> map_marks;
    std::vector<ColourRule> colour_rules;
    std::vector<ProjectListener*> listeners;

    Record& record(int32_t id);
    const Record& record(int32_t id) const;
    Record* find(const std::string& name);
    // The name is made legal (no , / \ : * ? " < > | or control characters) and unique. The level must be 0..13.
    Record& add_record(std::string name, int32_t level, std::vector<bts_frame> frames);
    void remove_record(int32_t id);
    // Refuses an illegal or taken name; compare.reference and compare.others follow the rename.
    void rename_record(Record& r, const std::string& name);
    // An edit (one undo step): level, colour and ball order. A change of the level or the ball order (what a run loads)
    // makes the record's traces stale from frame 0; ball_order "ckid" is stored as "".
    void set_props(Record& r, int32_t level, uint32_t colour, std::string ball_order, const std::string& label);
    void set_map(Record& r, MapRef map, const std::string& label);
    // Map marks, as edits.
    int32_t map_mark_add(int32_t level, const float pos[3], const std::string& name, const std::string& kind);
    void map_mark_remove(int32_t id);
    // An edit (one undo step): the record's quirk `id` becomes `value` (bts_record_quirk_set).
    void set_quirk(int32_t rec, const std::string& id, int32_t value);
    std::string unique_name(const std::string& base) const;
    // The record (other than `except`) whose .tas is this file, or null. Two records never share one file.
    const Record* tas_user(const fs::path& tas, const Record* except = nullptr) const;
    float default_delta() const;

    // Edits (design 7.2). Each throws Error on bad arguments and records one undo step (or joins the open group).
    void set_keys(int32_t rec, int64_t first, int64_t count, uint32_t mask, uint32_t value);
    void set_frames(int32_t rec, int64_t first, int64_t count, const bts_frame* src);
    void insert_frames(int32_t rec, int64_t at, int64_t count, const bts_frame* src);
    void delete_frames(int32_t rec, int64_t first, int64_t count);
    void move_run(int32_t rec, int32_t key, int64_t run_start, int64_t delta, int32_t mode);
    void move_edge(int32_t rec, int32_t key, int64_t edge, int64_t delta, int32_t mode);
    // Splits the clip of `key` holding frames frame - 1 and frame there (split), or joins the two clips a split at
    // frame makes (!split): bts_edit_split.
    void split_clip(int32_t rec, int32_t key, int64_t frame, bool split);
    void set_rate(int32_t rec, int64_t first, int64_t count, double rate, int32_t mode, bts_rate_report* report);
    // set_rate's report without the change (bts_edit_rate_report).
    void rate_report(int32_t rec, int64_t first, int64_t count, double rate, int32_t mode,
                     bts_rate_report* report) const;
    void copy(int32_t rec, int64_t first, int64_t count, uint32_t tracks);
    void cut(int32_t rec, int64_t first, int64_t count, uint32_t tracks);
    void paste(int32_t rec, int64_t at, int32_t mode, int32_t rate_mode, bts_rate_report* report);

    int32_t marker_add(int32_t rec, int64_t frame, const std::string& name, uint32_t colour);
    void marker_remove(int32_t id);
    void marker_update(int32_t id, int64_t frame, const char* name, uint32_t colour);

    void begin(const std::string& label);
    void end();
    void abort();  // undoes the open group's changes and closes it; neither history stack changes
    void undo();
    void redo();
    // The newest undo step joins the one before it, labelled `label` (bts_edit_merge_last).
    void merge_last(const std::string& label);

    std::vector<Command> undo_stack, redo_stack;
    std::vector<bts_frame> clipboard;
    uint32_t clipboard_tracks = 0;

    // Views handed out through the C API (valid until the next call that changes them).
    mutable std::vector<bts_marker> marker_view;
    mutable std::vector<bts_map_mark> map_mark_view;
    mutable std::vector<bts_colour_rule> colour_rule_view;

    int32_t next_record_id = 1, next_marker_id = 1, next_map_mark_id = 1;

private:
    // Cut changes an edit asks for beyond what its splices imply (move_run's clip boundaries): after the frames
    // change, splits in [lo, hi] go and those in `add` come, before execute() drops the ones no longer valid.
    struct CutEdit {
        int32_t record = 0, key = 0;
        int64_t lo = 0, hi = -1;
        std::vector<int64_t> add;
    };
    std::vector<CutEdit> cut_edits_;
    std::optional<Command> group_;
    int group_depth_ = 0;

    void execute(const std::string& label, std::vector<Change> changes);
    void apply(const Change& c, bool forward);
    // A splice of [at, at + count) to `frames`, trimmed to what really differs; none if nothing does. Markers of the
    // record move with the frames: after the range by the length change, inside it to `at` (or by time_map).
    void push_splice(std::vector<Change>& out, int32_t rec, int64_t at, int64_t count, std::vector<bts_frame> frames,
                     const std::vector<std::pair<double, int64_t>>* time_map = nullptr);
    void check_range(const Record& r, int64_t first, int64_t count) const;
    // compare.reference and compare.others follow a rename (to) or drop a removed record (to null).
    void rename_in_compare(const std::string& from, const std::string* to);
    // "<name>.tas" in dir, else "<name>-2.tas", ...: never a file that exists or that another record uses.
    fs::path free_tas_path(const fs::path& dir, const std::string& name) const;
};

// The delta of a rate (bts_rate_delta); refuses a rate whose delta is not a positive, finite float.
float rate_delta(double rate);

// Resamples frames to new_delta keeping game time: each key edge moves to the nearest new frame (design 7.2).
std::vector<bts_frame> resample(const std::vector<bts_frame>& seg, float new_delta, bts_rate_report* report);

}  // namespace bts
