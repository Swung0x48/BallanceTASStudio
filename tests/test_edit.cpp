// The edit model (design 7): every operation, undo and redo, markers following the frames, rate changes, the
// project file and the user settings.
#include "common.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace {

struct Snapshot {
    std::vector<bts_frame> frames;
    std::vector<std::pair<int64_t, std::string>> markers;
    bool operator==(const Snapshot& o) const {
        return frames.size() == o.frames.size() &&
               std::memcmp(frames.data(), o.frames.data(), frames.size() * sizeof(bts_frame)) == 0 && markers == o.markers;
    }
};

Snapshot snap(bts_project* p, bts_record_id r) {
    Snapshot s{frames_of(p, r), {}};
    const bts_marker* m = nullptr;
    int32_t n = 0;
    REQUIRE_OK(bts_marker_list(p, r, &m, &n));
    for (int32_t i = 0; i < n; ++i) s.markers.emplace_back(m[i].frame, m[i].name);
    return s;
}

std::vector<std::pair<int64_t, int64_t>> clips(bts_project* p, bts_record_id r, int key) {
    const bts_clip* c = nullptr;
    int64_t n = 0;
    REQUIRE_OK(bts_record_clips(p, r, key, &c, &n));
    std::vector<std::pair<int64_t, int64_t>> out;
    for (int64_t i = 0; i < n; ++i) out.emplace_back(c[i].first, c[i].count);
    return out;
}

using Clips = std::vector<std::pair<int64_t, int64_t>>;
constexpr int UP = 0, LEFT = 2, RIGHT = 3;

bts_project* new_project() {
    bts_project* p = nullptr;
    REQUIRE_OK(bts_project_new(&p));
    return p;
}

}  // namespace

TEST_CASE("edits move markers, and undo and redo restore frames and markers exactly") {
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "e", 1, 100, 264, &r));
    REQUIRE_OK(bts_edit_set_keys(p, r, 10, 20, BTS_KEY_UP, BTS_KEY_UP));
    REQUIRE_OK(bts_marker_add(p, r, 50, "a", 0xff0000, nullptr));
    REQUIRE_OK(bts_marker_add(p, r, 5, "b", 0x00ff00, nullptr));
    Snapshot s0 = snap(p, r);
    CHECK(clips(p, r, UP) == Clips{{10, 20}});

    REQUIRE_OK(bts_edit_insert_frames(p, r, 20, 10, nullptr));  // splits the clip, shifts "a"
    CHECK(clips(p, r, UP) == Clips{{10, 10}, {30, 10}});
    CHECK(frames_of(p, r)[20].delta_ms == bts_rate_delta(264));
    CHECK(snap(p, r).markers == decltype(s0.markers){{5, "b"}, {60, "a"}});

    REQUIRE_OK(bts_edit_delete_frames(p, r, 0, 8));  // "b" was inside: it goes to the cut
    CHECK(clips(p, r, UP) == Clips{{2, 10}, {22, 10}});
    CHECK(snap(p, r).markers == decltype(s0.markers){{0, "b"}, {52, "a"}});

    REQUIRE_OK(bts_edit_move_run(p, r, UP, 2, 5, BTS_MOVE_OVERWRITE));
    CHECK(clips(p, r, UP) == Clips{{7, 10}, {22, 10}});
    CHECK(frames_of(p, r).size() == 102);

    REQUIRE_OK(bts_edit_move_run(p, r, UP, 22, -3, BTS_MOVE_RIPPLE));
    CHECK(clips(p, r, UP) == Clips{{7, 10}, {19, 10}});
    CHECK(frames_of(p, r).size() == 99);
    CHECK(snap(p, r).markers == decltype(s0.markers){{0, "b"}, {49, "a"}});
    Snapshot s4 = snap(p, r);

    // Ripple left over frames holding the key would merge clips; it is refused and changes nothing.
    CHECK(bts_edit_move_run(p, r, UP, 19, -3, BTS_MOVE_RIPPLE) == BTS_E_RANGE);
    CHECK(bts_edit_move_run(p, r, UP, 8, 1, BTS_MOVE_OVERWRITE) == BTS_E_NOT_FOUND);
    CHECK(bts_edit_set_keys(p, r, 90, 20, BTS_KEY_UP, 0) == BTS_E_RANGE);

    int32_t undo = 0;
    const char* label = nullptr;
    REQUIRE_OK(bts_edit_history(p, &undo, nullptr, &label, nullptr));
    CHECK(undo == 7);  // set keys, two markers, four edits
    CHECK(std::string(label) == "move clip");
    for (int i = 0; i < 4; ++i) REQUIRE_OK(bts_edit_undo(p));
    CHECK(snap(p, r) == s0);
    for (int i = 0; i < 4; ++i) REQUIRE_OK(bts_edit_redo(p));
    CHECK(snap(p, r) == s4);
    CHECK(bts_edit_redo(p) == BTS_E_NOTHING);
    bts_project_close(p);
}

TEST_CASE("a group is one undo step; clip edges move in both modes") {
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "g", 1, 100, 132, &r));
    Snapshot s0 = snap(p, r);
    REQUIRE_OK(bts_edit_begin(p, "paint"));
    REQUIRE_OK(bts_edit_set_keys(p, r, 10, 10, BTS_KEY_RIGHT, BTS_KEY_RIGHT));
    REQUIRE_OK(bts_edit_move_edge(p, r, RIGHT, 20, 5, BTS_MOVE_OVERWRITE));
    REQUIRE_OK(bts_edit_move_edge(p, r, RIGHT, 10, -3, BTS_MOVE_OVERWRITE));
    REQUIRE_OK(bts_edit_end(p));
    CHECK(clips(p, r, RIGHT) == Clips{{7, 18}});
    int32_t undo = 0;
    REQUIRE_OK(bts_edit_history(p, &undo, nullptr, nullptr, nullptr));
    CHECK(undo == 1);

    REQUIRE_OK(bts_edit_move_edge(p, r, RIGHT, 25, -10, BTS_MOVE_RIPPLE));  // removes frames 15..24
    CHECK(clips(p, r, RIGHT) == Clips{{7, 8}});
    CHECK(frames_of(p, r).size() == 90);
    REQUIRE_OK(bts_edit_move_edge(p, r, RIGHT, 15, 2, BTS_MOVE_RIPPLE));  // two more copies of frame 14
    CHECK(clips(p, r, RIGHT) == Clips{{7, 10}});
    CHECK(bts_edit_move_edge(p, r, RIGHT, 30, 1, BTS_MOVE_OVERWRITE) == BTS_E_NOT_FOUND);
    // The record's ends are edges only of a clip that touches them.
    CHECK(bts_edit_move_edge(p, r, RIGHT, 92, -5, BTS_MOVE_OVERWRITE) == BTS_E_NOT_FOUND);
    REQUIRE_OK(bts_edit_set_keys(p, r, 0, 3, BTS_KEY_UP, BTS_KEY_UP));
    REQUIRE_OK(bts_edit_move_edge(p, r, UP, 0, 1, BTS_MOVE_OVERWRITE));
    CHECK(clips(p, r, UP) == Clips{{1, 2}});
    REQUIRE_OK(bts_edit_undo(p));
    REQUIRE_OK(bts_edit_undo(p));

    // An aborted group leaves no step and keeps the redo history; a record cannot be removed inside a group.
    REQUIRE_OK(bts_edit_undo(p));
    Snapshot s1 = snap(p, r);
    REQUIRE_OK(bts_edit_begin(p, "drag"));
    REQUIRE_OK(bts_edit_move_edge(p, r, RIGHT, 7, 3, BTS_MOVE_RIPPLE));
    CHECK(bts_record_remove(p, r) == BTS_E_BUSY);
    REQUIRE_OK(bts_edit_abort(p));
    CHECK(snap(p, r) == s1);
    int32_t redo = 0;
    REQUIRE_OK(bts_edit_history(p, &undo, &redo, nullptr, nullptr));
    CHECK(undo == 2);
    CHECK(redo == 3);

    REQUIRE_OK(bts_edit_undo(p));
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(snap(p, r) == s0);
    bts_project_close(p);
}

TEST_CASE("rate changes: keep frames, keep game time, and the report of moved and lost edges") {
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "rate", 1, 100, 132, &r));
    REQUIRE_OK(bts_edit_set_keys(p, r, 10, 10, BTS_KEY_UP, BTS_KEY_UP));
    REQUIRE_OK(bts_edit_set_keys(p, r, 33, 1, BTS_KEY_UP, BTS_KEY_UP));
    Snapshot s132 = snap(p, r);

    bts_rate_report rep{};
    REQUIRE_OK(bts_edit_set_rate(p, r, 0, 100, 264, BTS_RATE_KEEP_GAME_TIME, &rep));
    CHECK(rep.new_frames == 200);
    CHECK(rep.edges == 4);
    CHECK(rep.edges_moved == 0);
    CHECK(rep.edges_lost == 0);
    CHECK(rep.old_time_ms == rep.new_time_ms);
    CHECK(clips(p, r, UP) == Clips{{20, 20}, {66, 2}});

    REQUIRE_OK(bts_edit_set_rate(p, r, 0, 200, 132, BTS_RATE_KEEP_GAME_TIME, &rep));
    CHECK(snap(p, r) == s132);  // even edges: lossless back

    // 66 fps: the one-frame clip at 33 cannot survive; its start moves by one 132 fps frame and merges with its end.
    REQUIRE_OK(bts_edit_set_rate(p, r, 0, 100, 66, BTS_RATE_KEEP_GAME_TIME, &rep));
    CHECK(rep.new_frames == 50);
    CHECK(rep.edges == 4);
    CHECK(rep.edges_lost == 2);
    CHECK(rep.edges_moved == 1);
    CHECK(rep.max_shift_ms == doctest::Approx(bts_rate_delta(132)));
    CHECK(clips(p, r, UP) == Clips{{5, 5}});
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(snap(p, r) == s132);

    REQUIRE_OK(bts_edit_set_rate(p, r, 0, 10, 264, BTS_RATE_KEEP_FRAMES, &rep));
    CHECK(rep.new_frames == 10);
    CHECK(rep.new_time_ms == doctest::Approx(rep.old_time_ms / 2));
    const bts_rate_run* runs = nullptr;
    int64_t nruns = 0;
    REQUIRE_OK(bts_record_rate_runs(p, r, &runs, &nruns));
    REQUIRE(nruns == 2);
    CHECK(runs[0].count == 10);
    CHECK(runs[0].delta_ms == bts_rate_delta(264));
    bts_project_close(p);
}

TEST_CASE("copy and paste of a track subset across rates") {
    bts_project* p = new_project();
    bts_record_id a = 0, b = 0;
    REQUIRE_OK(bts_record_create(p, "a", 1, 50, 132, &a));
    REQUIRE_OK(bts_record_create(p, "b", 1, 40, 264, &b));
    REQUIRE_OK(bts_edit_set_keys(p, a, 5, 10, BTS_KEY_UP, BTS_KEY_UP));
    REQUIRE_OK(bts_edit_set_keys(p, a, 0, 50, BTS_KEY_LEFT, BTS_KEY_LEFT));
    REQUIRE_OK(bts_edit_copy(p, a, 5, 10, BTS_KEY_UP));

    CHECK(bts_edit_paste(p, b, 0, BTS_MOVE_OVERWRITE, BTS_RATE_ASK, nullptr) == BTS_E_RATE_MISMATCH);
    REQUIRE_OK(bts_edit_paste(p, b, 0, BTS_MOVE_OVERWRITE, BTS_RATE_KEEP_FRAMES, nullptr));
    CHECK(clips(p, b, UP) == Clips{{0, 10}});
    CHECK(clips(p, b, LEFT).empty());
    CHECK(frames_of(p, b)[0].delta_ms == bts_rate_delta(264));
    REQUIRE_OK(bts_edit_undo(p));

    bts_rate_report rep{};
    REQUIRE_OK(bts_edit_paste(p, b, 0, BTS_MOVE_OVERWRITE, BTS_RATE_KEEP_GAME_TIME, &rep));
    CHECK(rep.new_frames == 20);
    CHECK(clips(p, b, UP) == Clips{{0, 20}});
    CHECK(frames_of(p, b).size() == 40);

    REQUIRE_OK(bts_edit_paste(p, b, 40, BTS_MOVE_RIPPLE, BTS_RATE_KEEP_FRAMES, nullptr));
    CHECK(frames_of(p, b).size() == 50);
    CHECK(clips(p, b, UP) == Clips{{0, 20}, {40, 10}});

    REQUIRE_OK(bts_edit_cut(p, a, 0, 5, BTS_TRACK_ALL));
    CHECK(frames_of(p, a).size() == 45);
    CHECK(clips(p, a, UP) == Clips{{0, 10}});
    bts_project_close(p);
}

TEST_CASE("project file and user settings round trip") {
    fs::path dir = test_dir() / "proj";
    fs::create_directories(dir);
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "main", 1, 50, 264, &r));
    REQUIRE_OK(bts_edit_set_keys(p, r, 3, 4, BTS_KEY_SPACE, BTS_KEY_SPACE));
    REQUIRE_OK(bts_marker_add(p, r, 20, "spiral entry", 0x40c0ff, nullptr));
    float pos[3] = {12.5f, 3.0f, -40.0f};
    REQUIRE_OK(bts_map_mark_add(p, 1, pos, "jump", "keypoint", nullptr));
    REQUIRE_OK(bts_colour_rule_set(p, "speed", "viridis", 0, 40));
    REQUIRE_OK(bts_project_set_setting(p, "default_rate", "132"));
    REQUIRE_OK(bts_project_set_setting(p, "compare.reference", "main"));
    // the Compare workspace's alignment
    REQUIRE_OK(bts_project_set_setting(p, "compare.align", "position"));
    REQUIRE_OK(bts_project_set_setting(p, "compare.fold_pauses", "on"));
    REQUIRE_OK(bts_project_set_setting(p, "compare.anchors.kinds", "start,sector"));
    REQUIRE_OK(bts_project_set_setting(p, "compare.anchors.off", "sector:3,ball:0"));
    REQUIRE_OK(bts_project_set_setting(p, "compare.anchors.manual", "main=12|other=15,main=30|other=31"));
    CHECK(bts_project_set_setting(p, "no.such", "1") == BTS_E_ARG);
    REQUIRE_OK(bts_record_set(p, r, "colour", "#e0a030"));
    // Levels are checked as on open, so a saved project always opens again.
    CHECK(bts_record_create(p, "x", 99, 1, 264, nullptr) == BTS_E_ARG);
    CHECK(bts_record_create(p, "x", -1, 1, 264, nullptr) == BTS_E_ARG);
    CHECK(bts_record_set(p, r, "level", "abc") == BTS_E_ARG);
    CHECK(bts_record_set(p, r, "level", "14") == BTS_E_ARG);
    std::string file = u8(dir / "p.btsproj");
    REQUIRE_OK(bts_project_save(p, file.c_str()));
    CHECK(fs::exists(dir / "main.tas"));
    auto saved = frames_of(p, r);
    bts_project_close(p);

    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    REQUIRE(bts_project_record_count(p) == 1);
    r = bts_project_record_at(p, 0);
    bts_record_info info{};
    REQUIRE_OK(bts_record_info_get(p, r, &info));
    CHECK(std::string(info.name) == "main");
    CHECK(info.level == 1);
    CHECK(info.colour == 0xe0a030);
    auto loaded = frames_of(p, r);
    REQUIRE(loaded.size() == saved.size());
    CHECK(std::memcmp(loaded.data(), saved.data(), saved.size() * sizeof(bts_frame)) == 0);
    const bts_marker* m = nullptr;
    int32_t n = 0;
    REQUIRE_OK(bts_marker_list(p, 0, &m, &n));
    REQUIRE(n == 1);
    CHECK(m[0].frame == 20);
    CHECK(std::string(m[0].name) == "spiral entry");
    const bts_map_mark* mm = nullptr;
    REQUIRE_OK(bts_map_mark_list(p, 1, &mm, &n));
    REQUIRE(n == 1);
    CHECK(mm[0].pos[2] == -40.0f);
    const bts_colour_rule* cr = nullptr;
    REQUIRE_OK(bts_colour_rule_list(p, &cr, &n));
    REQUIRE(n == 1);
    CHECK(cr[0].range_max == 40);
    const char* v = nullptr;
    REQUIRE_OK(bts_project_get_setting(p, "default_rate", &v));
    CHECK(std::string(v) == "132");
    REQUIRE_OK(bts_project_get_setting(p, "compare.reference", &v));
    CHECK(std::string(v) == "main");
    REQUIRE_OK(bts_project_get_setting(p, "compare.align", &v));
    CHECK(std::string(v) == "position");
    REQUIRE_OK(bts_project_get_setting(p, "compare.fold_pauses", &v));
    CHECK(std::string(v) == "on");
    REQUIRE_OK(bts_project_get_setting(p, "compare.anchors.kinds", &v));
    CHECK(std::string(v) == "start,sector");
    REQUIRE_OK(bts_project_get_setting(p, "compare.anchors.off", &v));
    CHECK(std::string(v) == "sector:3,ball:0");
    REQUIRE_OK(bts_project_get_setting(p, "compare.anchors.manual", &v));
    CHECK(std::string(v) == "main=12|other=15,main=30|other=31");
    CHECK(!bts_project_dirty(p));
    CHECK(bts_project_set_setting(p, "backend", "bogus") == BTS_E_ARG);
    std::string text;
    std::getline(std::ifstream(file), text, '\0');
    CHECK(text.find("\"default_rate\": 132,") != std::string::npos);

    // A record renamed away from its file does not lend it to a new record of the old name; compare follows renames.
    REQUIRE_OK(bts_record_set(p, r, "name", "old"));
    CHECK(bts_record_set(p, r, "name", "a,b") == BTS_E_ARG);
    bts_record_id r2 = 0;
    REQUIRE_OK(bts_record_create(p, "main", 1, 7, 264, &r2));
    REQUIRE_OK(bts_project_save(p, nullptr));
    REQUIRE_OK(bts_project_get_setting(p, "compare.reference", &v));
    CHECK(std::string(v) == "old");
    REQUIRE_OK(bts_project_get_setting(p, "compare.anchors.manual", &v));
    CHECK(std::string(v) == "old=12|other=15,old=30|other=31");
    bts_project_close(p);
    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    REQUIRE_OK(bts_record_find(p, "old", &r));
    CHECK(frames_of(p, r).size() == 50);
    REQUIRE_OK(bts_record_find(p, "main", &r2));
    CHECK(frames_of(p, r2).size() == 7);
    bts_project_close(p);

    // A project file naming one .tas twice: save gives the later record a file of its own, and nothing is lost.
    std::getline(std::ifstream(file), text, '\0');
    text.replace(text.find("main-2.tas"), 10, "main.tas");
    std::ofstream(file, std::ios::trunc) << text;
    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    REQUIRE_OK(bts_record_find(p, "main", &r2));
    REQUIRE_OK(bts_edit_delete_frames(p, r2, 0, 15));
    REQUIRE_OK(bts_project_save(p, nullptr));
    bts_project_close(p);
    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    REQUIRE_OK(bts_record_find(p, "old", &r));
    CHECK(frames_of(p, r).size() == 50);
    REQUIRE_OK(bts_record_find(p, "main", &r2));
    CHECK(frames_of(p, r2).size() == 35);
    bts_project_close(p);

    REQUIRE_OK(bts_settings_set("pool_size", "3"));
    CHECK(bts_settings_set("no_such_setting", "1") == BTS_E_ARG);
    REQUIRE_OK(bts_settings_save());
    CHECK(fs::exists(test_dir() / "settings.json"));
    // A settings file that does not parse is never saved over.
    fs::path bad = test_dir() / "bad-config";
    fs::create_directories(bad);
    std::ofstream(bad / "settings.json") << "{\"pool_size\": \"2\",}";
    std::string bad_dir = u8(bad);
    bts_init_options ob{sizeof ob, bad_dir.c_str()};
    CHECK(bts_init(&ob) == BTS_E_FORMAT);
    CHECK(bts_settings_set("pool_size", "4") == BTS_E_FORMAT);
    CHECK(bts_settings_save() == BTS_E_FORMAT);
    CHECK(fs::file_size(bad / "settings.json") == 19);
    std::string cfg = u8(test_dir());
    bts_init_options o{sizeof o, cfg.c_str()};
    REQUIRE_OK(bts_init(&o));
    REQUIRE_OK(bts_settings_get("pool_size", &v));
    REQUIRE(v);
    CHECK(std::string(v) == "3");
    REQUIRE_OK(bts_settings_set("pool_size", nullptr));
}

TEST_CASE("the settings file's version mark: new, unmarked, older, newer; migrate and clear") {
    auto state_of = [](const fs::path& dir, std::string* version = nullptr) {
        const std::string d = u8(dir);
        bts_init_options o{sizeof o, d.c_str()};
        REQUIRE_OK(bts_init(&o));
        const char* v = nullptr;
        int32_t state = -1;
        REQUIRE_OK(bts_settings_version(&v, &state));
        if (version) *version = v;
        return state;
    };
    const fs::path dir = test_dir() / "version-config", file = dir / "settings.json";
    fs::create_directories(dir);
    std::string version;
    // No file: the first save marks it with this version.
    CHECK(state_of(dir) == BTS_SETTINGS_NO_FILE);
    REQUIRE_OK(bts_settings_set("language", "zh"));
    REQUIRE_OK(bts_settings_save());
    CHECK(state_of(dir, &version) == BTS_SETTINGS_CURRENT);
    CHECK(version == BTS_VERSION);
    // A file without a mark (1.9.1 and earlier) is older, and a save keeps it unmarked.
    std::ofstream(file) << "{\"language\": \"zh\", \"pool_size\": \"3\"}";
    CHECK(state_of(dir, &version) == BTS_SETTINGS_OLDER);
    CHECK(version.empty());
    CHECK(bts_settings_set("version", "9.9.9") == BTS_E_ARG);
    REQUIRE_OK(bts_settings_set("pool_size", "4"));
    REQUIRE_OK(bts_settings_save());
    CHECK(state_of(dir) == BTS_SETTINGS_OLDER);
    // Numbers, not text: 1.10 is newer than 1.9.
    std::ofstream(file) << "{\"version\": \"0.10.0\", \"pool_size\": \"3\"}";
    CHECK(state_of(dir, &version) == BTS_SETTINGS_OLDER);
    CHECK(version == "0.10.0");
    std::ofstream(file) << "{\"version\": \"99.0\", \"pool_size\": \"3\"}";
    CHECK(state_of(dir) == BTS_SETTINGS_NEWER);
    REQUIRE_OK(bts_settings_save());
    CHECK(state_of(dir, &version) == BTS_SETTINGS_NEWER);
    CHECK(version == "99.0");
    // Migrate: every value kept, the mark this version's; the mark is not a setting.
    REQUIRE_OK(bts_settings_migrate());
    CHECK(state_of(dir, &version) == BTS_SETTINGS_CURRENT);
    CHECK(version == BTS_VERSION);
    const char* v = nullptr;
    REQUIRE_OK(bts_settings_get("pool_size", &v));
    REQUIRE(v);
    CHECK(std::string(v) == "3");
    const char *k = nullptr, *kv = nullptr;
    REQUIRE_OK(bts_settings_at(0, &k, &kv));
    CHECK(bts_settings_at(1, &k, &kv) == BTS_E_NOT_FOUND);
    // Clear: no file, no values; also while the file does not parse.
    REQUIRE_OK(bts_settings_clear());
    CHECK(!fs::exists(file));
    REQUIRE_OK(bts_settings_get("pool_size", &v));
    CHECK(v == nullptr);
    CHECK(state_of(dir) == BTS_SETTINGS_NO_FILE);
    std::ofstream(file) << "{\"pool_size\": \"2\",}";
    const std::string d = u8(dir);
    bts_init_options o{sizeof o, d.c_str()};
    CHECK(bts_init(&o) == BTS_E_FORMAT);
    REQUIRE_OK(bts_settings_clear());
    CHECK(!fs::exists(file));
    REQUIRE_OK(bts_settings_set("pool_size", "2"));
    // Back to the tests' own directory.
    const std::string cfg = u8(test_dir());
    bts_init_options back{sizeof back, cfg.c_str()};
    REQUIRE_OK(bts_init(&back));
}

TEST_CASE("quirks: the listed table, an undoable edit per record, and the project file") {
    // The table: ids are unique, switchable ones have a range, locked ones a reason.
    REQUIRE(bts_quirk_count() > 0);
    std::vector<std::string> ids;
    for (int32_t i = 0; i < bts_quirk_count(); ++i) {
        bts_quirk_info q{};
        REQUIRE_OK(bts_quirk_at(i, &q));
        CHECK(std::find(ids.begin(), ids.end(), q.id) == ids.end());
        ids.push_back(q.id);
        CHECK(q.min_value <= q.default_value);
        CHECK(q.default_value <= q.max_value);
        CHECK((q.locked != 0) == (*q.locked_reason != 0));
        CHECK(*q.description);
        CHECK(*q.basis);
    }
    CHECK(bts_quirk_at(bts_quirk_count(), nullptr) == BTS_E_ARG);

    fs::path dir = test_dir() / "quirks";
    fs::create_directories(dir);
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "q", 1, 10, 264, &r));
    auto value = [&](const char* id) {
        int32_t v = -1;
        REQUIRE_OK(bts_record_quirk_get(p, r, id, &v));
        return v;
    };
    auto version = [&] {
        bts_record_info i{};
        REQUIRE_OK(bts_record_info_get(p, r, &i));
        return i.version;
    };
    CHECK(value("view_update") == 1);
    CHECK(value("screen_modes") == 18);
    CHECK(value("default_mat") == 1);
    CHECK(value("crt_seed") == 1);  // locked: reads on
    CHECK(bts_record_quirk_set(p, r, "crt_seed", 0) == BTS_E_ARG);
    CHECK(bts_record_quirk_set(p, r, "no_such", 1) == BTS_E_ARG);
    CHECK(bts_record_quirk_set(p, r, "screen_modes", 0) == BTS_E_ARG);
    CHECK(bts_record_quirk_set(p, r, "default_mat", 2) == BTS_E_ARG);

    // Each change is one undo step and raises the version; setting the same value adds none.
    uint64_t v0 = version();
    REQUIRE_OK(bts_record_quirk_set(p, r, "screen_modes", 5));
    REQUIRE_OK(bts_record_quirk_set(p, r, "screen_modes", 5));
    REQUIRE_OK(bts_record_quirk_set(p, r, "default_mat", 0));
    CHECK(version() == v0 + 2);
    int32_t undo = 0;
    const char* label = nullptr;
    REQUIRE_OK(bts_edit_history(p, &undo, nullptr, &label, nullptr));
    CHECK(undo == 2);
    CHECK(std::string(label) == "quirk default_mat");
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(value("default_mat") == 1);
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(value("screen_modes") == 18);
    REQUIRE_OK(bts_edit_redo(p));
    REQUIRE_OK(bts_edit_redo(p));
    CHECK(value("screen_modes") == 5);
    CHECK(value("default_mat") == 0);

    REQUIRE_OK(bts_record_quirk_set(p, r, "view_update", 0));
    // The file keeps every settable quirk; a file without them (older projects) loads the defaults.
    std::string file = u8(dir / "q.btsproj");
    REQUIRE_OK(bts_project_save(p, file.c_str()));
    bts_project_close(p);
    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    r = bts_project_record_at(p, 0);
    CHECK(value("screen_modes") == 5);
    CHECK(value("default_mat") == 0);
    CHECK(value("view_update") == 0);
    CHECK(bts_project_had_float_score_balls(p) == 0);
    bts_project_close(p);
    std::string text;
    std::getline(std::ifstream(file), text, '\0');
    size_t at = text.find("\"quirks\"");
    REQUIRE(at != std::string::npos);
    auto with_quirks = [&](const std::string& quirks) {
        std::string t = text;
        t.replace(at, t.find('}', at) + 1 - at, quirks);
        std::ofstream(file, std::ios::trunc) << t;
        return bts_project_open(file.c_str(), &p);
    };
    REQUIRE_OK(with_quirks("\"quirks\": {}"));
    r = bts_project_record_at(p, 0);
    CHECK(value("view_update") == 1);
    CHECK(value("screen_modes") == 18);
    CHECK(value("default_mat") == 1);
    bts_project_close(p);
    // The removed switch "extra_x87": on is read over; off too, but the project says so until the file is written anew.
    REQUIRE_OK(with_quirks("\"quirks\": {\"extra_x87\": true, \"screen_modes\": 5}"));
    r = bts_project_record_at(p, 0);
    CHECK(value("screen_modes") == 5);
    CHECK(bts_project_had_float_score_balls(p) == 0);
    CHECK(bts_project_dirty(p) == 0);
    bts_project_close(p);
    REQUIRE_OK(with_quirks("\"quirks\": {\"extra_x87\": false, \"screen_modes\": 5}"));
    r = bts_project_record_at(p, 0);
    CHECK(value("screen_modes") == 5);
    CHECK(bts_project_had_float_score_balls(p) == 1);
    CHECK(bts_project_dirty(p) == 1);
    REQUIRE_OK(bts_project_save(p, file.c_str()));
    bts_project_close(p);
    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    CHECK(bts_project_had_float_score_balls(p) == 0);
    CHECK(bts_project_dirty(p) == 0);
    bts_project_close(p);
    CHECK(with_quirks("\"quirks\": {\"no_such\": true}") == BTS_E_FORMAT);
    CHECK(with_quirks("\"quirks\": {\"crt_seed\": false}") == BTS_E_FORMAT);
    CHECK(with_quirks("\"quirks\": {\"screen_modes\": 0}") == BTS_E_FORMAT);
    CHECK(with_quirks("\"quirks\": {\"default_mat\": 0}") == BTS_E_FORMAT);  // a switch is true or false
}

TEST_CASE("record properties and map marks are undoable; merge_last; the rate change's dry run") {
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "props", 1, 20, 264, &r));
    auto info = [&] {
        bts_record_info i{};
        REQUIRE_OK(bts_record_info_get(p, r, &i));
        return i;
    };
    uint64_t v0 = info().version;
    REQUIRE_OK(bts_record_set(p, r, "colour", "#102030"));
    CHECK(info().version == v0);  // a colour changes no run
    REQUIRE_OK(bts_record_set(p, r, "level", "5"));
    REQUIRE_OK(bts_record_set(p, r, "ball_order", "retail:3"));
    CHECK(info().version > v0);
    CHECK(bts_record_set(p, r, "level", "+7") == BTS_E_ARG);
    CHECK(bts_record_set(p, r, "level", " 5") == BTS_E_ARG);
    const char* label = nullptr;
    REQUIRE_OK(bts_edit_history(p, nullptr, nullptr, &label, nullptr));
    CHECK(std::string(label) == "ball order");
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(std::string(info().ball_order) == "ckid");
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(info().level == 1);
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(info().colour == 0xE0A030u);
    REQUIRE_OK(bts_edit_redo(p));
    CHECK(info().colour == 0x102030u);

    const float pos[3] = {1, 2, 3};
    int32_t mark = 0;
    REQUIRE_OK(bts_map_mark_add(p, 1, pos, "a", "keypoint", &mark));
    const bts_map_mark* marks = nullptr;
    int32_t n = 0;
    REQUIRE_OK(bts_map_mark_remove(p, mark));
    REQUIRE_OK(bts_map_mark_list(p, 0, &marks, &n));
    CHECK(n == 0);
    REQUIRE_OK(bts_edit_undo(p));
    REQUIRE_OK(bts_map_mark_list(p, 0, &marks, &n));
    REQUIRE(n == 1);
    CHECK(marks[0].id == mark);
    CHECK(std::string(marks[0].name) == "a");

    // Two key edits become one step.
    int32_t steps = 0;
    REQUIRE_OK(bts_edit_set_keys(p, r, 0, 2, 1, 1));
    REQUIRE_OK(bts_edit_set_keys(p, r, 2, 2, 1, 1));
    REQUIRE_OK(bts_edit_history(p, &steps, nullptr, nullptr, nullptr));
    REQUIRE_OK(bts_edit_merge_last(p, "paint"));
    int32_t merged = 0;
    REQUIRE_OK(bts_edit_history(p, &merged, nullptr, &label, nullptr));
    CHECK(merged == steps - 1);
    CHECK(std::string(label) == "paint");
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(clips(p, r, UP).empty());

    // The dry run reports what the change reports and leaves the record alone.
    bts_rate_report dry{}, real{};
    uint64_t before = info().version;
    REQUIRE_OK(bts_edit_rate_report(p, r, 4, 10, 132, BTS_RATE_KEEP_GAME_TIME, &dry));
    CHECK(info().version == before);
    CHECK(info().frames == 20);
    CHECK(bts_edit_rate_report(p, r, 4, 100, 132, BTS_RATE_KEEP_GAME_TIME, &dry) == BTS_E_RANGE);
    REQUIRE_OK(bts_edit_rate_report(p, r, 4, 10, 132, BTS_RATE_KEEP_GAME_TIME, &dry));
    REQUIRE_OK(bts_edit_set_rate(p, r, 4, 10, 132, BTS_RATE_KEEP_GAME_TIME, &real));
    CHECK(std::memcmp(&dry, &real, sizeof dry) == 0);
    CHECK(dry.new_frames == 5);

    // "0" is unlimited playback and every picture; it survives a save and an open. default_rate stays positive.
    REQUIRE_OK(bts_project_set_setting(p, "playback_speed", "0"));
    REQUIRE_OK(bts_project_set_setting(p, "view.display_rate", "0"));
    CHECK(bts_project_set_setting(p, "default_rate", "0") == BTS_E_ARG);
    CHECK(bts_project_set_setting(p, "view.display_rate", "-1") == BTS_E_ARG);
    CHECK(bts_project_set_setting(p, "view.width", "960") == BTS_E_ARG);  // not a project setting: the size is view.size
    fs::path dir = test_dir() / "props";
    fs::create_directories(dir);
    std::string file = u8(dir / "p.btsproj");
    REQUIRE_OK(bts_project_save(p, file.c_str()));
    bts_project_close(p);
    REQUIRE_OK(bts_project_open(file.c_str(), &p));
    const char* v = nullptr;
    REQUIRE_OK(bts_project_get_setting(p, "playback_speed", &v));
    CHECK(std::string(v) == "0");
    REQUIRE_OK(bts_project_get_setting(p, "view.display_rate", &v));
    CHECK(std::string(v) == "0");
    bts_project_close(p);
}

TEST_CASE("a custom map: set, saved beside the project, undone, and its file checked (missing, changed)") {
    fs::path dir = test_dir() / "proj-map";
    fs::remove_all(dir);
    fs::create_directories(dir / "maps");
    const fs::path map = dir / "maps" / u8"地图 one.nmo";
    { std::ofstream(map, std::ios::binary) << "level file bytes"; }
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "main", 3, 50, 264, &r));
    bts_record_info i{};
    REQUIRE_OK(bts_record_info_get(p, r, &i));
    CHECK(std::string(i.map_path).empty());
    CHECK(i.map_state == BTS_MAP_NONE);
    const uint64_t v0 = i.version;
    REQUIRE_OK(bts_record_set(p, r, "map", u8(map).c_str()));
    REQUIRE_OK(bts_record_info_get(p, r, &i));
    CHECK(fs::u8path(i.map_path) == map);
    CHECK(std::string(i.map_hash).size() == 64);
    CHECK(i.map_state == BTS_MAP_OK);
    CHECK(i.version > v0);  // a run of another map: the trace is stale
    CHECK(i.level == 3);    // the slot stays
    CHECK(bts_record_set(p, r, "map", u8(dir / "none.nmo").c_str()) == BTS_E_IO);
    // saved relative to the project, read back with its hash
    const std::string file = u8(dir / "m.btsproj");
    REQUIRE_OK(bts_project_save(p, file.c_str()));
    bts_project* q = nullptr;
    REQUIRE_OK(bts_project_open(file.c_str(), &q));
    bts_record_id rq = bts_project_record_at(q, 0);
    bts_record_info iq{};
    REQUIRE_OK(bts_record_info_get(q, rq, &iq));
    CHECK(fs::u8path(iq.map_path) == map);
    CHECK(std::string(iq.map_hash) == i.map_hash);
    CHECK(iq.map_state == BTS_MAP_OK);
    // the file changed, then gone: the record says so (an offline file)
    { std::ofstream(map, std::ios::binary) << "other bytes, longer"; }
    REQUIRE_OK(bts_record_info_get(q, rq, &iq));
    CHECK(iq.map_state == BTS_MAP_CHANGED);
    fs::remove(map);
    REQUIRE_OK(bts_record_info_get(q, rq, &iq));
    CHECK(iq.map_state == BTS_MAP_MISSING);
    bts_project_close(q);
    // undo gives the original level back
    REQUIRE_OK(bts_edit_undo(p));
    REQUIRE_OK(bts_record_info_get(p, r, &i));
    CHECK(std::string(i.map_path).empty());
    bts_project_close(p);
}

TEST_CASE("clip splits: split, move one half, roll the split, ripple, undo, join, and the project file") {
    bts_project* p = new_project();
    bts_record_id r = 0;
    REQUIRE_OK(bts_record_create(p, "s", 1, 100, 264, &r));
    REQUIRE_OK(bts_edit_set_keys(p, r, 10, 30, BTS_KEY_UP, BTS_KEY_UP));  // up held on [10, 40)
    const Snapshot s0 = snap(p, r);
    const auto undo_steps = [&] {
        int32_t u = 0, rd = 0;
        const char *ul = "", *rl = "";
        bts_edit_history(p, &u, &rd, &ul, &rl);
        return u;
    };
    const int32_t steps0 = undo_steps();
    CHECK(bts_edit_split(p, r, UP, 10, 1) == BTS_E_NOT_FOUND);  // frame 9 does not hold the key
    CHECK(bts_edit_split(p, r, UP, 40, 1) == BTS_E_NOT_FOUND);
    REQUIRE_OK(bts_edit_split(p, r, UP, 25, 1));
    CHECK(clips(p, r, UP) == Clips{{10, 15}, {25, 15}});
    CHECK(snap(p, r) == s0);  // the frames do not change
    // the second clip alone moves right (overwrite): a gap opens, each stays a clip
    REQUIRE_OK(bts_edit_move_run(p, r, UP, 25, 5, BTS_MOVE_OVERWRITE));
    CHECK(clips(p, r, UP) == Clips{{10, 15}, {30, 15}});
    // back left past where it was: it overwrites the end of the first clip and stays split from it
    REQUIRE_OK(bts_edit_move_run(p, r, UP, 30, -10, BTS_MOVE_OVERWRITE));
    CHECK(clips(p, r, UP) == Clips{{10, 10}, {20, 15}});
    // the split rolls inside the run (overwrite edge), not past the clips beside it
    REQUIRE_OK(bts_edit_move_edge(p, r, UP, 20, 3, BTS_MOVE_OVERWRITE));
    CHECK(clips(p, r, UP) == Clips{{10, 13}, {23, 12}});
    CHECK(bts_edit_move_edge(p, r, UP, 23, -13, BTS_MOVE_OVERWRITE) == BTS_E_RANGE);
    // ripple at the split: the first clip grows by 4, the second follows
    REQUIRE_OK(bts_edit_move_edge(p, r, UP, 23, 4, BTS_MOVE_RIPPLE));
    CHECK(clips(p, r, UP) == Clips{{10, 17}, {27, 12}});
    // frames inserted before both move the split with them; frames removed across it drop it
    REQUIRE_OK(bts_edit_insert_frames(p, r, 0, 5, nullptr));
    CHECK(clips(p, r, UP) == Clips{{15, 17}, {32, 12}});
    const Snapshot s1 = snap(p, r);
    REQUIRE_OK(bts_edit_delete_frames(p, r, 30, 4));
    CHECK(clips(p, r, UP) == Clips{{15, 25}});
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(clips(p, r, UP) == Clips{{15, 17}, {32, 12}});
    CHECK(snap(p, r) == s1);
    // join, and the join undone
    CHECK(bts_edit_split(p, r, UP, 31, 0) == BTS_E_NOT_FOUND);
    REQUIRE_OK(bts_edit_split(p, r, UP, 32, 0));
    CHECK(clips(p, r, UP) == Clips{{15, 29}});
    REQUIRE_OK(bts_edit_undo(p));
    CHECK(clips(p, r, UP) == Clips{{15, 17}, {32, 12}});
    // the project file keeps the split; a record version does not move for a split
    bts_record_info before{};
    REQUIRE_OK(bts_record_info_get(p, r, &before));
    REQUIRE_OK(bts_edit_split(p, r, UP, 20, 1));
    bts_record_info after{};
    REQUIRE_OK(bts_record_info_get(p, r, &after));
    CHECK(after.version == before.version);
    const fs::path dir = test_dir() / "cuts";
    fs::create_directories(dir);
    const std::string file = (dir / "c.btsproj").string(), tas = (dir / "s.tas").string();
    REQUIRE_OK(bts_record_export_tas(p, r, tas.c_str()));
    REQUIRE_OK(bts_record_set(p, r, "tas", tas.c_str()));
    REQUIRE_OK(bts_project_save(p, file.c_str()));
    bts_project* q = nullptr;
    REQUIRE_OK(bts_project_open(file.c_str(), &q));
    bts_record_id rq = 0;
    REQUIRE_OK(bts_record_find(q, "s", &rq));
    CHECK(clips(q, rq, UP) == Clips{{15, 5}, {20, 12}, {32, 12}});
    bts_project_close(q);
    // undo every step since the keys were set: the frames and the clips are as then
    while (undo_steps() > steps0) REQUIRE_OK(bts_edit_undo(p));
    CHECK(clips(p, r, UP) == Clips{{10, 30}});
    CHECK(snap(p, r) == s0);
    bts_project_close(p);
}
