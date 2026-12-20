// Compare (design 12.3 and 13, the Compare mockup): a reference and one or more compared records; summary tiles for the
// first compared record; delta-t, the distance between the balls, the lateral offset and the speed over the distance
// along the reference (ImPlot); the split table.
//
// The first compared record is App::compare_other (the Map shows that pair); further ones follow it in the project
// setting compare.others. Each side is a trace (TraceRef): a record's headless trace, or its original game's trace
// once the record has run to its end in the game (App::game_run); the game's are listed after compare.others
// (App::compare_games) and are not saved. With a record's two traces as the pair, the verify of the game against
// the headless run shows above the tiles. The comparisons are the App's (App::comparison), copied out when they
// change. The charts draw each line decimated to the plot's pixel columns. Hovering a chart reports the frame of the
// current record at that distance (when the current record is one of the compared ones); a click moves the playhead
// there.
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <implot.h>

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using ui::tr;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Line colours by role (compare_colour, shared with the Compare workspace's other windows): the reference grey, the
// compared records in order.
const uint32_t kRefColour = compare_colour(0);
uint32_t colour_of(size_t k) { return compare_colour(k + 1); }

struct Split {
    int32_t kind = 0, sector = 0;
    std::string name;
    int64_t frame_ref = -1, frame_other = -1;
    double t_ref = kNaN, t_other = kNaN;  // the comparison's clock, ms
};

// What a chart draws of one line: per pixel column of the visible x range the smallest and largest value, in their
// order along the line, and a NaN where the column has one (so gaps stay); one sample past each edge. Kept until the
// line, the range or the width changes.
struct Plotted {
    uint64_t version = 0;
    double x0 = 0, x1 = 0, scale = 1;  // the factor the values are shown at (the speed's time unit)
    int width = 0;
    std::vector<double> x, y;
};

// One compared record: its comparison with the reference, copied out of the App's.
struct Line {
    TraceRef id;
    uint64_t serial = 0;  // App::comparison's serial of the copy (0 = none yet)
    std::string error;    // why the core could not compare
    std::vector<int64_t> frame;                      // frame of this record at each sample
    std::vector<double> s, dt, gap, lateral, speed;  // dt in seconds
    std::vector<std::pair<double, double>> diverged; // stretches of s where the routes diverge
    std::vector<Split> splits;
    double sr_ms = -1, hs = kNaN;
    bool running = false;
    Plotted plotted[4];  // per chart
};

struct State {
    TraceRef ref;
    std::string ref_key;
    double ref_made = -1;
    std::vector<double> ref_s, ref_speed;  // per frame of the reference
    double ref_sr_ms = -1, ref_hs = kNaN;
    bool ref_running = false;
    uint64_t versions = 0;                 // counts the copies of the reference, for Plotted::version
    uint64_t ref_version = 0;
    Plotted ref_plotted;                   // the reference's speed
    int32_t level = 0;
    std::vector<Line> lines;               // in the order of compared()
    double x_min = 0, x_max = 1;           // the charts' shared distance range
    bool fit = true;                       // fit that range to the routes once they are there
} g;

// ---- Data ------------------------------------------------------------------------------------------------------------

// A trace's identity for the caches, and its info. "" when there is no such trace.
std::string trace_key(App& app, TraceRef id, bts_trace_info& ti) { return app.trace_key(id, ti); }

// What a game trace's name says besides: stale once the record changed after the game played it.
std::string label(App& app, TraceRef id) {
    std::string n = app.trace_name(id);
    if (id.game && app.game_run_stale(id.record)) n += ui::tr(" (stale)", "（已过期）");
    return n;
}

// Recompute when the key moved, at most every 0.25 s while a trace is running (as App::comparison does).
bool due(const std::string& old_key, double made, const std::string& key, bool running) {
    return key != old_key && (made < 0 || !running || ImGui::GetTime() - made >= 0.25);
}

double headless_hs(const bts_trace* t, int64_t valid) {
    // The core's "hs_total": points + lives x life_bonus + the level bonus, plus 20 for each small score ball in
    // flight, as the game counts the score at the level end.
    double hs = kNaN;
    if (!t || valid <= 0 || bts_trace_channel(t, "hs_total", valid - 1, 1, &hs) != BTS_OK) return kNaN;
    return hs;
}

void update_reference(App& app, const std::string& key, const bts_trace_info& ti) {
    if (app.compare_reference_ref() != g.ref) g.fit = true;
    g.ref_running = ti.state == BTS_TRACE_RUNNING;
    if (app.compare_reference_ref() == g.ref && !due(g.ref_key, g.ref_made, key, ti.state == BTS_TRACE_RUNNING)) return;
    g.ref = app.compare_reference_ref();
    g.ref_key = key;
    g.ref_made = ImGui::GetTime();
    g.ref_version = ++g.versions;
    g.level = ti.level ? ti.level : app.info(g.ref.record).level;
    const bts_trace* t = app.trace_of(g.ref);
    int64_t n = t ? ti.valid_frames : 0;
    // The reference line's arc length at each reference frame is its "distance" channel: both add the ball's 3D steps
    // and skip jumps (docs/core.md). The core does not hand out the comparison's own per-frame s of the reference.
    g.ref_s.assign(size_t(n), kNaN);
    g.ref_speed.assign(size_t(n), kNaN);
    if (n > 0) {
        bts_trace_channel(t, "distance", 0, n, g.ref_s.data());
        bts_trace_channel(t, "speed", 0, n, g.ref_speed.data());
    }
    g.ref_sr_ms = t ? ti.sr_ms : -1;
    g.ref_hs = headless_hs(t, n);
}

// Copies the App's comparison of the line's record when it changed (one bts_compare per change, shared with the Map
// and the Dashboard).
void update_line(App& app, Line& l) {
    uint64_t serial = 0;
    std::string error;
    const bts_comparison* c = app.comparison(app.compare_reference_ref(), l.id, &serial, &error);
    if (serial == l.serial) return;
    Line fresh;
    fresh.id = l.id, fresh.serial = serial, fresh.error = error;
    l = std::move(fresh);
    bts_trace_info ti{};
    const bts_trace* b = app.trace_of(l.id);
    if (!b || bts_trace_info_get(b, &ti) != BTS_OK) return;
    l.running = ti.state == BTS_TRACE_RUNNING;
    l.sr_ms = ti.sr_ms;
    l.hs = headless_hs(b, ti.valid_frames);
    if (!c) return;  // not simulated yet, too few positions, or an error
    bts_compare_curve cv{};
    const bts_split* splits = nullptr;
    int32_t split_count = 0;
    if (bts_comparison_curve(c, &cv) == BTS_OK && cv.count > 0) {
        size_t n = size_t(cv.count);
        l.frame.assign(cv.frame, cv.frame + n);
        l.s.assign(cv.s, cv.s + n);
        l.gap.assign(cv.gap, cv.gap + n);
        l.lateral.assign(cv.lateral, cv.lateral + n);
        l.dt.resize(n);
        for (size_t i = 0; i < n; ++i) l.dt[i] = cv.dt_ms[i] / 1000.0;
        std::vector<double> speed(size_t(ti.valid_frames), kNaN);
        bts_trace_channel(b, "speed", 0, ti.valid_frames, speed.data());
        l.speed.resize(n);
        for (size_t i = 0; i < n; ++i)
            l.speed[i] = cv.frame[i] >= 0 && cv.frame[i] < ti.valid_frames ? speed[size_t(cv.frame[i])] : kNaN;
        // A diverged frame holds its s, so a stretch runs from the held s to the s where the routes meet again.
        for (size_t i = 0; i < n; ++i) {
            if (!cv.diverged[i] || (i > 0 && cv.diverged[i - 1])) continue;
            size_t j = i;
            while (j < n && cv.diverged[j]) ++j;
            l.diverged.emplace_back(cv.s[i], j < n ? cv.s[j] : cv.s[n - 1]);
        }
    }
    if (bts_comparison_splits(c, &splits, &split_count) == BTS_OK)
        for (int32_t i = 0; i < split_count; ++i) {
            const bts_split& s = splits[i];
            l.splits.push_back({s.kind, s.sector, s.name ? s.name : "", s.frame_ref, s.frame_other, s.time_ref_ms,
                                s.time_other_ms});
        }
}

// Fills `p` with what a plot `width` pixels wide over [x0, x1] can show of the line (xs ascending), unless it holds
// that already. Below four samples a column the samples are taken as they are.
const Plotted& plot_points(Plotted& p, uint64_t version, const std::vector<double>& xs, const std::vector<double>& ys,
                           double x0, double x1, int width, double scale = 1) {
    if (p.version == version && p.x0 == x0 && p.x1 == x1 && p.width == width && p.scale == scale) return p;
    p.version = version, p.x0 = x0, p.x1 = x1, p.width = width, p.scale = scale;
    p.x.clear(), p.y.clear();
    size_t n = std::min(xs.size(), ys.size());
    size_t a = size_t(std::lower_bound(xs.begin(), xs.begin() + std::ptrdiff_t(n), x0) - xs.begin());
    size_t b = size_t(std::upper_bound(xs.begin(), xs.begin() + std::ptrdiff_t(n), x1) - xs.begin());
    a = a > 0 ? a - 1 : 0, b = std::min(b + 1, n);
    double per = (x1 - x0) / double(std::max(width, 1));
    auto take = [&](size_t i) { p.x.push_back(xs[i]), p.y.push_back(ys[i] * scale); };
    if (b - a <= size_t(width) * 4 || !(per > 0)) {
        for (size_t i = a; i < b; ++i) take(i);
        return p;
    }
    constexpr size_t none = SIZE_MAX;
    for (size_t i = a; i < b;) {
        double column = std::floor((xs[i] - x0) / per);
        size_t lo = none, hi = none, gap = none, j = i;
        for (; j < b && std::floor((xs[j] - x0) / per) == column; ++j) {
            if (std::isnan(ys[j])) {
                if (gap == none) gap = j;
            } else {
                if (lo == none || ys[j] < ys[lo]) lo = j;
                if (hi == none || ys[j] > ys[hi]) hi = j;
            }
        }
        if (j == i) {  // a NaN distance: a column of its own
            take(i++);
            continue;
        }
        size_t pick[3] = {lo, hi, gap};
        std::sort(pick, pick + 3);
        for (int k = 0; k < 3; ++k)
            if (pick[k] != none && (k == 0 || pick[k] != pick[k - 1])) take(pick[k]);
        i = j;
    }
    return p;
}

// The current record's frame at distance s, or -1 when the current record is not one of the compared ones.
int64_t frame_at(bts_record_id id, double s) {
    if (id && id == g.ref.record && !g.ref_s.empty()) {
        size_t i = size_t(std::lower_bound(g.ref_s.begin(), g.ref_s.end(), s) - g.ref_s.begin());
        return int64_t(std::min(i, g.ref_s.size() - 1));
    }
    for (const Line& l : g.lines)
        if (id && l.id.record == id && !l.s.empty()) {
            size_t i = size_t(std::lower_bound(l.s.begin(), l.s.end(), s) - l.s.begin());
            return l.frame[std::min(i, l.s.size() - 1)];
        }
    return -1;
}

// Distance s of frame f of a record, NaN if unknown.
double s_at(bts_record_id id, int64_t f) {
    if (f < 0 || !id) return kNaN;
    if (id == g.ref.record) return f < int64_t(g.ref_s.size()) ? g.ref_s[size_t(f)] : kNaN;
    for (const Line& l : g.lines)
        if (l.id.record == id) {
            auto it = std::lower_bound(l.frame.begin(), l.frame.end(), f);
            return it != l.frame.end() && *it == f ? l.s[size_t(it - l.frame.begin())] : kNaN;
        }
    return kNaN;
}

// The value of ys at distance s (the first sample at or past it).
double value_at(const std::vector<double>& xs, const std::vector<double>& ys, double s) {
    if (xs.empty()) return kNaN;
    size_t i = size_t(std::lower_bound(xs.begin(), xs.end(), s) - xs.begin());
    return ys[std::min(i, xs.size() - 1)];
}

// ---- Splits ----------------------------------------------------------------------------------------------------------

struct Row {
    int32_t kind = 0, sector = 0;
    std::string name;
    int64_t frame_ref = -1;
    double t_ref = kNaN;
    std::vector<double> t;  // per line
};

std::string split_label(const Row& r) {
    if (r.kind == BTS_SPLIT_SECTOR) return g.level ? std::to_string(g.level) + "-" + std::to_string(r.sector)
                                                   : tr("sector ", "小节 ") + std::to_string(r.sector);
    if (r.kind == BTS_SPLIT_FINISH) return tr("finish", "终点");
    return r.name;
}

std::string start_label() { return g.level ? std::to_string(g.level) + "-1" : tr("start", "起点"); }

// The splits of every comparison in one list, in the reference's order (a sector only one record reached included).
std::vector<Row> merged_splits() {
    std::vector<Row> rows;
    for (size_t k = 0; k < g.lines.size(); ++k)
        for (const Split& s : g.lines[k].splits) {
            auto it = std::find_if(rows.begin(), rows.end(), [&](const Row& r) {
                return r.kind == s.kind && r.sector == s.sector && r.name == s.name;
            });
            if (it == rows.end()) {
                rows.push_back({s.kind, s.sector, s.name, s.frame_ref, s.t_ref, std::vector<double>(g.lines.size(), kNaN)});
                it = rows.end() - 1;
            }
            it->t[k] = s.t_other;
        }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        auto rank = [](const Row& r) {
            return std::make_pair(r.kind == BTS_SPLIT_FINISH, r.frame_ref < 0 ? INT64_MAX : r.frame_ref);
        };
        return rank(a) < rank(b);
    });
    return rows;
}

// Time spent in each split (from the previous split the record reached) and, per line, the gain against the reference
// (the change of the delta since the previous split both reached; negative = the compared record gained).
struct Segments {
    std::vector<double> ref;
    std::vector<std::vector<double>> line, gain;
};

Segments segments(const std::vector<Row>& rows) {
    Segments out;
    out.line.resize(g.lines.size());
    out.gain.resize(g.lines.size());
    double prev_ref = 0;
    for (const Row& r : rows) {
        out.ref.push_back(r.t_ref - prev_ref);
        if (!std::isnan(r.t_ref)) prev_ref = r.t_ref;
    }
    for (size_t k = 0; k < g.lines.size(); ++k) {
        double prev = 0, prev_delta = 0;
        for (const Row& r : rows) {
            double d = r.t[k] - r.t_ref;
            out.line[k].push_back(r.t[k] - prev);
            out.gain[k].push_back(d - prev_delta);
            if (!std::isnan(r.t[k])) prev = r.t[k];
            if (!std::isnan(d)) prev_delta = d;
        }
    }
    return out;
}

// ---- Drawing ---------------------------------------------------------------------------------------------------------

void swatch(uint32_t colour) {
    float h = ImGui::GetFontSize() * 0.75f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float y = p.y + (ImGui::GetFrameHeight() - h) * 0.5f;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + h, y + h), ui::col::rgb(colour), 2.0f);
    ImGui::Dummy(ImVec2(h, ImGui::GetFrameHeight()));
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
}

// SameLine, or a new line when an item of width w does not fit.
void flow(float w) {
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
}

std::string secs(double ms, bool sign = false) {
    if (std::isnan(ms)) return "-";
    char buf[32];
    std::snprintf(buf, sizeof buf, sign ? "%+.3f" : "%.3f", ms / 1000.0);
    return buf;
}

// Blue when the compared record did better, orange when worse (the mockup).
uint32_t delta_colour(double d, bool more_is_better = false) {
    if (std::isnan(d) || d == 0) return ui::col::soft;
    return (d < 0) != more_is_better ? ui::col::info : ui::col::warn;
}

// A tooltip wrapped to a readable width (the verify's lines are long).
void wrapped_tip(const std::string& text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// The traces a picker offers: each record's headless trace, and its game trace when it has one.
std::vector<TraceRef> choices(App& app) {
    std::vector<TraceRef> out;
    for (int32_t i = 0, n = bts_project_record_count(app.project); i < n; ++i) {
        bts_record_id id = bts_project_record_at(app.project, i);
        out.push_back({id, false});
        if (app.game_run(id)) out.push_back({id, true});
    }
    return out;
}

// A game trace's tooltip: what it is, and what may differ from a headless run without a fault.
void game_tip(App& app, TraceRef id, const char* first = nullptr) {
    if (!id.game) {
        if (first) ui::tip(first);
        return;
    }
    std::string t = first ? std::string(first) + "\n\n" : "";
    t += tr("The original game's run of this record to its end.", "这个记录在原版游戏中玩到结束的那次运行。");
    if (app.game_run_stale(id.record))
        t += tr(" Stale: the record was changed after it; play it to the end in the original game again.",
                "已过期：之后记录又被修改了；请在原版游戏中重新玩到结束。");
    t += std::string("\n") + known_differences();
    wrapped_tip(t);
}

// What the charts compare, read only (chosen with the toolbar's Compared records…): the reference, and the compared
// records; a click on one shows it in the tiles, the split deltas and the Map.
void pickers(App& app, std::vector<TraceRef>& ids) {
    float em = ImGui::GetFontSize();
    const TraceRef ref = app.compare_reference_ref();
    swatch(kRefColour);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Reference", "参考"));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(app.info(ref.record).id ? label(app, ref).c_str() : "-");
    game_tip(app, ref);
    flow(em * 10);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Compared", "被比较"));
    for (size_t k = 0; k < ids.size(); ++k) {
        std::string name = label(app, ids[k]);
        flow(ImGui::CalcTextSize(name.c_str()).x + em * 2);
        ImGui::PushID(int(ids[k].record) * 2 + int(ids[k].game));
        swatch(colour_of(k));
        if (ImGui::Button(name.c_str()) && k > 0) {
            std::rotate(ids.begin(), ids.begin() + std::ptrdiff_t(k), ids.begin() + std::ptrdiff_t(k) + 1);
            app.set_compare_list(ids);
        }
        game_tip(app, ids[k],
                 k == 0 ? tr("The tiles, the split deltas and the Map show this record.", "汇总、分段差和地图显示这条记录。")
                        : tr("Click to show this record in the tiles, the split deltas and the Map.",
                             "点击让汇总、分段差和地图显示这条记录。"));
        ImGui::PopID();
    }
}

}  // namespace

// The Compare workspace's choice of records (the toolbar's Compared records…): one row per record, and per record
// that ran in the original game one for that run; the reference (one) and the compared (any of the reference's level).
void win::compare_records_popup(App& app) {
    const float em = ImGui::GetFontSize();
    const std::vector<TraceRef> all = choices(app);
    if (all.empty()) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("No record open.", "没有打开的记录。"));
        return;
    }
    const TraceRef ref = app.compare_reference_ref();
    const bts_record_info ref_info = app.info(ref.record);
    std::vector<TraceRef> ids = app.compare_list();
    if (ImGui::BeginTable("##compare_records", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0, std::min(em * 22, ImGui::GetFrameHeightWithSpacing() * float(all.size() + 1) + em)))) {
        ImGui::TableSetupColumn(tr("Record", "记录"));
        ImGui::TableSetupColumn(tr("Level", "关卡"));
        ImGui::TableSetupColumn(tr("Reference", "参考"));
        ImGui::TableSetupColumn(tr("Compared", "对比"));
        ImGui::TableHeadersRow();
        for (const TraceRef& r : all) {
            const bts_record_info ri = app.info(r.record);
            const auto at = std::find(ids.begin(), ids.end(), r);
            const bool is_ref = r == ref, listed = at != ids.end();
            ImGui::PushID(int(r.record) * 2 + int(r.game));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (is_ref) swatch(kRefColour);
            else if (listed) swatch(colour_of(size_t(at - ids.begin())));
            else ImGui::Dummy(ImVec2(em * 0.75f + ImGui::GetStyle().ItemInnerSpacing.x, ImGui::GetFrameHeight())), ImGui::SameLine(0, 0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label(app, r).c_str());
            game_tip(app, r);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%d", ri.level);
            ImGui::TableNextColumn();
            if (ImGui::RadioButton("##ref", is_ref) && !is_ref) {
                app.compare_reference = r.record, app.compare_reference_game = r.game;
                // the compared stay those of the new reference's level
                std::vector<TraceRef> kept;
                for (const TraceRef& t : ids)
                    if (!(t == r) && app.info(t.record).level == ri.level) kept.push_back(t);
                app.set_compare_list(kept);
            }
            ImGui::TableNextColumn();
            // another level, or another map in the same level's place (a custom map against the original level)
            const bool other_level = ref_info.id && ref_info.level && ri.level &&
                                     (ri.level != ref_info.level || std::strcmp(ri.map_hash, ref_info.map_hash) != 0);
            bool on = listed;
            ImGui::BeginDisabled(is_ref || other_level);
            if (ImGui::Checkbox("##cmp", &on)) {
                if (on) ids.push_back(r);
                else ids.erase(std::find(ids.begin(), ids.end(), r));
                app.set_compare_list(ids);
            }
            ImGui::EndDisabled();
            if (other_level) ui::tip(tr("Another level or map than the reference's", "与参考记录不是同一关或同一张图"));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

namespace {

// What keeps the charts empty: records not simulated (with a button to simulate them), runs still going, errors.
bool waiting(App& app, const std::vector<TraceRef>& ids) {
    std::vector<TraceRef> all{app.compare_reference_ref()};
    all.insert(all.end(), ids.begin(), ids.end());
    std::vector<bts_record_id> idle;
    bool running = false;
    for (TraceRef id : all) {
        bts_trace_info ti{};
        std::string key = trace_key(app, id, ti);
        if (ti.state == BTS_TRACE_RUNNING) running = true;
        else if (!id.game && (key.empty() || ti.valid_frames <= 0)) idle.push_back(id.record);
        if (ti.error && *ti.error && ti.valid_frames <= 0)
            ImGui::TextColored(ui::col::vec(ui::col::error), "%s: %s", app.trace_name(id).c_str(), ti.error);
    }
    for (const Line& l : g.lines)
        if (!l.error.empty())
            ImGui::TextColored(ui::col::vec(ui::col::error), "%s: %s", app.trace_name(l.id).c_str(), l.error.c_str());
    if (!idle.empty()) {
        std::string names;
        for (bts_record_id id : idle) names += (names.empty() ? "" : ", ") + app.name(id);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ui::col::vec(ui::col::warn), "%s %s", tr("Not simulated:", "未模拟："), names.c_str());
        ImGui::SameLine();
        if (ImGui::Button(tr("Simulate", "模拟")))
            for (bts_record_id id : idle) app.simulate(id);
    }
    bool ready = !g.lines.empty() && !g.lines[0].s.empty();
    if (running && !ready) ui::note(tr("Simulating…", "模拟中…"));
    return !ready;
}

// With a record's headless and game traces as the pair: the verify of the game against the headless run (as
// Records shows it). A click on it moves the playhead to the first frame where the ball differs.
void verify_strip(App& app, const std::vector<TraceRef>& ids) {
    const TraceRef ref = app.compare_reference_ref();
    if (ids.empty() || ids[0].record != ref.record || ids[0].game == ref.game) return;
    const App::GameVerify& v = app.game_verify(ref.record);
    if (v.state == App::GameVerify::State::none) return;
    using S = App::GameVerify::State;
    const uint32_t colour = v.state == S::waiting ? ui::col::dim
                            : v.state == S::stale  ? ui::col::warn
                            : v.equal()            ? ui::col::ok
                                                   : ui::col::error;
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Verify:", "验证："));
    ImGui::SameLine();
    const std::vector<std::string> lines = verify_details(v);
    std::string text = verify_line(v) + (v.frame() >= 0 ? tr(" · click to go there", " · 点击跳到那里") : "");
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(colour));
    if (ImGui::Selectable((text + "##verify").c_str(), false, 0, ImVec2(ImGui::CalcTextSize(text.c_str()).x, 0)) &&
        v.frame() >= 0) {
        if (app.record != ref.record) app.select_record(ref.record);
        app.seek(v.frame());
    }
    ImGui::PopStyleColor();
    std::string tip;
    for (const std::string& l : lines) tip += (tip.empty() ? "" : "\n") + l;
    if (v.frame() >= 0) tip += tr("\nClick to move the playhead there.", "\n点击把播放头移到那里。");
    wrapped_tip(tip);
}

void tile(const char* id, const char* label, const std::string& value, uint32_t colour, const std::string& sub,
          ImVec2 size) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::col::vec(ui::col::title));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", label);
    ui::push_mono(ImGui::GetStyle().FontSizeBase * 1.45f);
    ImGui::TextColored(ui::col::vec(colour), "%s", value.c_str());
    ui::pop_font();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", sub.c_str());
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// The HS column's name: with the original game on a side its figure is the game's trace counted as the headless HS is,
// not the headless run's HS (the game's own HS is in Records).
const char* hs_label(bool game) {
    return game ? tr("HS (headless count)", "HS（按无头算法）") : tr("HS (headless)", "HS（无头）");
}

// The first compared record against the reference (the mockup's tiles).
void tiles(const std::vector<Row>& rows, const Segments& seg) {
    const Line& l = g.lines[0];
    float em = ImGui::GetFontSize(), gap = ImGui::GetStyle().ItemSpacing.x;
    float avail = ImGui::GetContentRegionAvail().x;
    // six to a row, or three, two or one: each at least 9 em (a value at 1.45 times the font)
    int per_row = avail >= 6 * em * 9 ? 6 : avail >= 3 * em * 9 ? 3 : avail >= 2 * em * 9 ? 2 : 1, placed = 0;
    ImVec2 size((avail - gap * float(per_row - 1)) / float(per_row),
                ImGui::GetTextLineHeightWithSpacing() * 2 + em * 1.45f + ImGui::GetStyle().WindowPadding.y * 2);
    auto next = [&] {
        if (placed++ % per_row) ImGui::SameLine();
    };

    char buf[96];
    // Final SR
    std::snprintf(buf, sizeof buf, "→ %s", ui::sr(l.sr_ms).c_str());
    next();
    tile("##sr", tr("Final SR", "最终 SR"), ui::sr(g.ref_sr_ms), ui::col::bright, buf, size);
    // Delta at the finish: the finish split takes the runs' SR, so it is the SR delta when both finished
    auto fin = std::find_if(rows.begin(), rows.end(), [](const Row& r) { return r.kind == BTS_SPLIT_FINISH; });
    double d = fin != rows.end() ? fin->t[0] - fin->t_ref : kNaN;
    std::string sub = tr("not both finished", "未都到终点");
    if (!std::isnan(d) && l.sr_ms >= 0 && g.ref_sr_ms >= 0)
        sub = std::abs(d - (l.sr_ms - g.ref_sr_ms)) < 0.5 ? tr("= SR delta", "= SR 差")
                                                            : tr("SR delta ", "SR 差 ") + secs(l.sr_ms - g.ref_sr_ms, true);
    next();
    tile("##finish", tr("Δt at finish", "终点时间差"), std::isnan(d) ? "-" : secs(d, true) + " s", delta_colour(d), sub,
         size);
    // Largest loss in one split
    double worst = 0;
    std::string where;
    for (size_t i = 0; i < rows.size(); ++i)
        if (seg.gain[0][i] > worst) {
            worst = seg.gain[0][i];
            where = (i ? split_label(rows[i - 1]) : start_label()) + " → " + split_label(rows[i]);
        }
    next();
    tile("##loss", tr("Largest loss", "最大损失"), worst > 0 ? secs(worst, true) + " s" : "-",
         worst > 0 ? ui::col::warn : ui::col::soft, where, size);
    // Largest lateral offset where the routes are shared
    double lateral = 0;
    for (double v : l.lateral)
        if (!std::isnan(v)) lateral = std::max(lateral, std::abs(v));
    std::snprintf(buf, sizeof buf, "%.1f u", lateral);
    next();
    tile("##lateral", tr("Max lateral offset", "最大横向偏移"), buf, ui::col::bright, "", size);
    // Diverging stretches and the sectors they start in
    std::string at;
    for (const auto& [a, b] : l.diverged) {
        (void)b;
        std::string name = start_label();
        for (const Row& r : rows)
            if (r.frame_ref >= 0 && r.kind == BTS_SPLIT_SECTOR && r.frame_ref < int64_t(g.ref_s.size()) &&
                g.ref_s[size_t(r.frame_ref)] <= a)
                name = split_label(r);
        if (at.find(name) == std::string::npos) at += (at.empty() ? "" : " ") + name;
    }
    std::snprintf(buf, sizeof buf, "%zu", l.diverged.size());
    next();
    tile("##diverge", tr("Routes diverge", "路线分歧"), buf, l.diverged.empty() ? ui::col::bright : ui::col::accent,
         l.diverged.empty() ? "" : at, size);
    // Headless HS
    auto hs = [](double v) { return std::isnan(v) ? std::string("-") : std::to_string(std::lround(v)); };
    next();
    tile("##hs", hs_label(g.ref.game || l.id.game), hs(g.ref_hs), ui::col::bright, "→ " + hs(l.hs), size);
}

// Tick labels of one width in the mono font, so the stacked charts' plot areas line up.
int axis_format(double value, char* buf, int size, void* format) {
    return std::snprintf(buf, size_t(size), static_cast<const char*>(format), value);
}

struct Chart {
    const char* title;
    const char* sub;
    const char* format;
    std::vector<double> Line::*y;
};

// The four charts over the distance along the reference, sharing one x range. Reports the distance under the mouse
// (NaN if none) and a click (a release without a drag, which pans).
void charts(App& app, const std::vector<Row>& rows, float height, double& hover_s, bool& clicked) {
    const Chart defs[] = {
        {tr("Δt over distance", "按距离的时间差"), tr("compared − reference, s", "被比较 − 参考，秒"), "%+7.2f", &Line::dt},
        {tr("Distance between the balls", "两球距离"), tr("at the same time, u", "同一时刻，单位"), "%7.1f", &Line::gap},
        {tr("Lateral offset from the reference", "相对参考线的横向偏移"),
         tr("u · + = right of the reference (player view)", "单位 · + = 参考线右侧（玩家视角）"), "%+7.1f", &Line::lateral},
        {tr("Speed over distance", "按距离的速度"), tr("u/s · grey = reference", "单位/秒 · 灰色 = 参考"), "%7.1f", &Line::speed},
    };
    float em = ImGui::GetFontSize(), title_h = ImGui::GetTextLineHeightWithSpacing();
    float spacing = ImGui::GetStyle().ItemSpacing.y;
    float each = std::max(em * 5.0f, (height - 4 * (title_h + spacing) - title_h) / 4);

    // The whole route, until the runs have ended (or the user pans or zooms once they have).
    if (g.fit) {
        double end = g.ref_s.empty() ? 0 : g.ref_s.back();
        bool running = g.ref_running;
        for (const Line& l : g.lines) {
            if (!l.s.empty()) end = std::max(end, l.s.back());
            running = running || l.running;
        }
        if (end > 0) g.x_min = 0, g.x_max = end, g.fit = running;
    }
    std::vector<std::pair<double, std::string>> marks;  // split positions on the reference line
    for (const Row& r : rows)
        if (r.frame_ref >= 0 && r.frame_ref < int64_t(g.ref_s.size()))
            marks.emplace_back(g.ref_s[size_t(r.frame_ref)], split_label(r));
    double play_s = s_at(app.record, app.frame), hover_now = s_at(app.record, app.hover_frame);

    ImPlot::PushStyleColor(ImPlotCol_FrameBg, ui::col::vec(0, 0.0f));
    ImPlot::PushStyleColor(ImPlotCol_PlotBg, ui::col::vec(0x12151a));
    ImPlot::PushStyleColor(ImPlotCol_PlotBorder, ui::col::vec(ui::col::border));
    ImPlot::PushStyleColor(ImPlotCol_AxisGrid, ui::col::vec(ui::col::border));
    ImPlot::PushStyleColor(ImPlotCol_AxisText, ui::col::vec(ui::col::dim));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotMinSize, ImVec2(em * 8, em * 4));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(em * 0.3f, em * 0.3f));
    for (int c = 0; c < 4; ++c) {
        const Chart& d = defs[c];
        bool last = c == 3, speed = d.y == &Line::speed;
        const double unit = speed ? ui::per_s(1.0) : 1.0;  // the speed per the time unit
        ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", d.title);
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", d.sub);
        ui::push_mono();
        ImGui::PushID(c);
        if (ImPlot::BeginPlot("##chart", ImVec2(-1, each + (last ? title_h : 0)),
                              ImPlotFlags_NoTitle | ImPlotFlags_NoLegend | ImPlotFlags_NoMenus |
                                  ImPlotFlags_NoMouseText)) {
            ImPlot::SetupAxes(nullptr, nullptr, last ? 0 : ImPlotAxisFlags_NoTickLabels,
                              ImPlotAxisFlags_AutoFit | ImPlotAxisFlags_RangeFit);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f u");
            ImPlot::SetupAxisFormat(ImAxis_Y1, axis_format, const_cast<char*>(d.format));
            ImPlot::SetupAxisLinks(ImAxis_X1, &g.x_min, &g.x_max);
            ImPlot::SetupFinish();

            ImDrawList* dl = ImPlot::GetPlotDrawList();
            ImVec2 top = ImPlot::GetPlotPos(), size = ImPlot::GetPlotSize();
            auto x_of = [](double s) { return ImPlot::PlotToPixels(s, 0.0).x; };
            auto vline = [&](double s, ImU32 colour) {
                if (!std::isnan(s)) dl->AddLine(ImVec2(x_of(s), top.y), ImVec2(x_of(s), top.y + size.y), colour);
            };
            // Under the lines: where the first compared route leaves the reference's, and the splits.
            ImPlot::PushPlotClipRect();
            for (const auto& [a, b] : g.lines[0].diverged)
                dl->AddRectFilled(ImVec2(x_of(a), top.y), ImVec2(std::max(x_of(b), x_of(a) + 2), top.y + size.y),
                                  ui::col::rgb(ui::col::accent, 34));
            for (const auto& [s, label] : marks) {
                vline(s, ui::col::rgb(0x4a5160));
                if (c == 0) dl->AddText(ImVec2(x_of(s) + em * 0.2f, top.y + em * 0.07f), ui::col::rgb(ui::col::dim), label.c_str());
            }
            ImPlot::PopPlotClipRect();

            // The lines, at most a few points per pixel column (a whole HS route is 65 000 samples per line).
            ImPlotRect range = ImPlot::GetPlotLimits();
            int width = int(std::ceil(size.x));
            ImPlotSpec spec;
            spec.Flags = ImPlotItemFlags_NoLegend;
            spec.LineColor = ui::col::vec(kRefColour);
            spec.LineWeight = 1.5f;
            if (speed) {
                const Plotted& p = plot_points(g.ref_plotted, g.ref_version, g.ref_s, g.ref_speed, range.X.Min,
                                               range.X.Max, width, unit);
                ImPlot::PlotLine("##ref", p.x.data(), p.y.data(), int(p.x.size()), spec);
            } else {
                double zero = 0;
                spec.Flags |= ImPlotInfLinesFlags_Horizontal;
                ImPlot::PlotInfLines("##ref", &zero, 1, spec);
                spec.Flags = ImPlotItemFlags_NoLegend;
            }
            for (size_t k = g.lines.size(); k-- > 0;) {  // the first compared record on top
                Line& l = g.lines[k];
                spec.LineColor = ui::col::vec(colour_of(k));
                spec.LineWeight = k == 0 ? 2.0f : 1.5f;
                ImGui::PushID(int(k));
                const Plotted& p = plot_points(l.plotted[c], l.serial, l.s, l.*d.y, range.X.Min, range.X.Max, width, unit);
                ImPlot::PlotLine("##line", p.x.data(), p.y.data(), int(p.x.size()), spec);
                ImGui::PopID();
            }

            ImPlot::PushPlotClipRect();
            vline(hover_now, ui::col::rgb(ui::col::accent, 170));
            vline(play_s, ui::col::rgb(0xffffff));
            ImPlot::PopPlotClipRect();

            if (ImPlot::IsPlotHovered()) {
                double s = ImPlot::GetPlotMousePos().x;
                hover_s = s;
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::GetIO().MouseDragMaxDistanceSqr[0] < 16)
                    clicked = true;
                ImGui::BeginTooltip();
                ImGui::TextColored(ui::col::vec(ui::col::dim), "%.1f u", s);
                auto row = [&](uint32_t colour, const std::string& name, double v) {
                    char buf[32];
                    if (std::isnan(v)) std::snprintf(buf, sizeof buf, "      -");
                    else axis_format(v, buf, sizeof buf, const_cast<char*>(d.format));
                    ImGui::TextColored(ui::col::vec(colour), "%s  %s", buf, name.c_str());
                };
                if (speed) row(kRefColour, app.trace_name(g.ref), value_at(g.ref_s, g.ref_speed, s) * unit);
                for (size_t i = 0; i < g.lines.size(); ++i)
                    row(colour_of(i), app.trace_name(g.lines[i].id), value_at(g.lines[i].s, g.lines[i].*d.y, s) * unit);
                ImGui::EndTooltip();
            }
            ImPlot::EndPlot();
        }
        ImGui::PopID();
        ui::pop_font();
    }
    ImPlot::PopStyleVar(2);
    ImPlot::PopStyleColor(5);
}

// fill: the table scrolls inside the space left (beside the charts); else it takes the height of its rows.
void split_table(App& app, const std::vector<Row>& rows, const Segments& seg, bool fill) {
    float em = ImGui::GetFontSize();
    size_t n = g.lines.size();
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", tr("Splits", "分段"));
    ImGui::SameLine();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("at each sector start, markers, finish", "每个小节起点、标记、终点"));
    float note_h = ImGui::GetTextLineHeightWithSpacing() * 3;
    if (ImGui::BeginTable("##splits", int(2 + 2 * n),
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollX |
                              ImGuiTableFlags_SizingFixedFit | (fill ? ImGuiTableFlags_ScrollY : 0),
                          ImVec2(0, fill ? std::max(ImGui::GetContentRegionAvail().y - note_h, em * 8) : 0))) {
        ImGui::TableSetupScrollFreeze(1, fill ? 1 : 0);
        ImGui::TableSetupColumn(tr("Split", "分段"), ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
        ImGui::TableSetupColumn(tr("Ref", "参考"), ImGuiTableColumnFlags_WidthFixed, em * 4.2f);
        for (size_t k = 0; k < n; ++k) {
            std::string name = app.trace_name(g.lines[k].id);
            ImGui::TableSetupColumn(name.c_str(), ImGuiTableColumnFlags_WidthFixed, em * 4.2f);
            ImGui::TableSetupColumn(("Δ##" + std::to_string(k)).c_str(), ImGuiTableColumnFlags_WidthFixed, em * 3.8f);
        }
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        for (int c = 0; c < int(2 + 2 * n); ++c) {
            ImGui::TableSetColumnIndex(c);
            // the record columns carry their line colour
            if (c >= 2 && c % 2 == 0) swatch(colour_of(size_t(c - 2) / 2));
            if (c == 1) swatch(kRefColour);
            ImGui::TableHeader(ImGui::TableGetColumnName(c));
            if (c >= 2 && c % 2 == 0) ui::tip(ImGui::TableGetColumnName(c));
        }

        auto cell = [](const std::string& text, uint32_t colour) {
            ImGui::TableNextColumn();
            float w = ImGui::CalcTextSize(text.c_str()).x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - w));
            ImGui::TextColored(ui::col::vec(colour), "%s", text.c_str());
        };
        for (size_t i = 0; i < rows.size(); ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            std::string label = (i ? split_label(rows[i - 1]) : start_label()) + " → " + split_label(rows[i]);
            ImGui::TextUnformatted(label.c_str());
            // the best time in this split across the records
            double best = seg.ref[i];
            int finite = !std::isnan(seg.ref[i]);
            for (size_t k = 0; k < n; ++k)
                if (!std::isnan(seg.line[k][i])) best = std::isnan(best) ? seg.line[k][i] : std::min(best, seg.line[k][i]), ++finite;
            auto time_colour = [&](double v) { return finite > 1 && v == best ? ui::col::ok : ui::col::text; };
            ui::push_mono();
            cell(secs(seg.ref[i]), time_colour(seg.ref[i]));
            for (size_t k = 0; k < n; ++k) {
                cell(secs(seg.line[k][i]), time_colour(seg.line[k][i]));
                cell(secs(seg.gain[k][i], true), delta_colour(seg.gain[k][i]));
            }
            ui::pop_font();
        }
        // Totals: SR and the headless HS (more is better)
        auto total = [&](const char* label, double ref, auto value, bool hs) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", label);
            auto text = [&](double v, bool sign) {
                if (std::isnan(v)) return std::string("-");
                if (!hs) return sign ? secs(v, sign) : ui::sr(v);
                char buf[32];
                std::snprintf(buf, sizeof buf, sign ? "%+.0f" : "%.0f", v);
                return std::string(buf);
            };
            ui::push_mono();
            cell(text(ref, false), ui::col::text);
            for (size_t k = 0; k < n; ++k) {
                double v = value(g.lines[k]);
                cell(text(v, false), ui::col::text);
                cell(text(v - ref, true), delta_colour(v - ref, hs));
            }
            ui::pop_font();
        };
        auto sr = [](double ms) { return ms < 0 ? kNaN : ms; };
        total("SR", sr(g.ref_sr_ms), [&](const Line& l) { return sr(l.sr_ms); }, false);
        // A game trace's HS here is its records counted as the headless HS is (its score on a single frame may be one
        // point off, a known difference); the game's own HS is in the Records window.
        const bool game = g.ref.game || std::any_of(g.lines.begin(), g.lines.end(), [](const Line& l) { return l.id.game; });
        total(hs_label(game), g.ref_hs, [](const Line& l) { return l.hs; }, true);
        if (game)
            wrapped_tip(tr("For the original game: its trace's points, lives and small score balls counted as the headless HS "
                       "counts them. The game's own HS is in the Records window. On single frames the game's points are "
                       "one higher (it takes a 500 ms point off one frame later), a known difference, not a fault.",
                       "对原版游戏：按无头 HS 的算法，用它轨迹里的分数、生命和小分数球计算。游戏自己的 HS 在记录窗口里。"
                       "个别帧上原版游戏的分数高一分（它每 500 毫秒扣的一分晚一帧扣），这是已知的不同，不是错误。"));
        ImGui::EndTable();
    }
    ui::note(tr("Time in each split; Δ = gain (blue) or loss (orange) of the compared record within it; green = the best "
                "time of the split. Where the routes diverge, Δt is defined only at the shared splits.",
                "每段用时；Δ = 被比较记录在该段的领先（蓝）或落后（橙）；绿色 = 该段最快。路线分歧处，时间差只在共同的分段点有定义。"));
}

}  // namespace

void win::compare(App& app) {
    bool games = false;
    for (int32_t i = 0, n = bts_project_record_count(app.project); i < n && !games; ++i)
        games = app.game_run(bts_project_record_at(app.project, i)) != nullptr;
    if (bts_project_record_count(app.project) < 2 && !games) {
        ui::note(tr("Open two or more records of one level to compare them (File menu, or drop .tas files on the window).",
                    "打开同一关卡的两条或更多记录来对比（文件菜单，或把 .tas 文件拖到窗口上）。"));
        return;
    }
    std::vector<TraceRef> ids = app.compare_list();
    if (!app.compare_other && !ids.empty()) app.compare_other = ids[0].record, app.compare_other_game = ids[0].game;
    pickers(app, ids);

    std::vector<Line> lines;
    for (TraceRef id : ids) {
        auto it = std::find_if(g.lines.begin(), g.lines.end(), [&](const Line& l) { return l.id == id; });
        if (it != g.lines.end()) lines.push_back(std::move(*it));
        else lines.emplace_back().id = id;
    }
    g.lines = std::move(lines);
    if (!app.compare_reference || ids.empty()) {
        ui::note(tr("Choose a reference and at least one record to compare with it (the toolbar's Compared records…, or "
                    "the Records window's context menu).",
                    "选择一条参考记录和至少一条被比较的记录（工具栏的“对比记录…”，或“记录”窗口的右键菜单）。"));
        return;
    }

    bts_trace_info ref_info{};
    std::string ref_key = trace_key(app, app.compare_reference_ref(), ref_info);
    update_reference(app, ref_key, ref_info);
    for (Line& l : g.lines) update_line(app, l);
    verify_strip(app, ids);
    if (waiting(app, ids)) return;

    std::vector<Row> rows = merged_splits();
    Segments seg = segments(rows);
    tiles(rows, seg);

    // Charts beside the split table when there is room; else the charts, then the table, and the window scrolls.
    float em = ImGui::GetFontSize(), spacing = ImGui::GetStyle().ItemSpacing.x;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float n = float(g.lines.size());  // the split table's columns: 7.5 + 4.2 + n * (4.2 + 3.8) em, each with padding
    float table_w = em * (11.7f + 8.0f * n) + ImGui::GetStyle().CellPadding.x * 2 * (2 + 2 * n) +
                    ImGui::GetStyle().ScrollbarSize + 2;
    double hover_s = kNaN;
    bool clicked = false;
    if (avail.x - table_w >= em * 28) {
        float h = std::max(avail.y, em * 24);
        ImGui::BeginChild("##charts", ImVec2(avail.x - table_w - spacing, h));
        charts(app, rows, h, hover_s, clicked);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##split_table", ImVec2(0, h));
        split_table(app, rows, seg, true);
        ImGui::EndChild();
    } else {
        float table_h = ImGui::GetFrameHeightWithSpacing() * float(rows.size() + 4) + ImGui::GetTextLineHeightWithSpacing() * 4;
        charts(app, rows, std::max(avail.y - table_h, em * 26), hover_s, clicked);
        split_table(app, rows, seg, false);
    }

    // The shared cursor: the frame of the current record at the hovered distance; a click moves the playhead (to the
    // reference when the current record is not compared here).
    if (!std::isnan(hover_s)) {
        if (int64_t f = frame_at(app.record, hover_s); f >= 0) app.hover(f);
        if (clicked) {
            if (frame_at(app.record, hover_s) < 0) app.select_record(g.ref.record);
            app.seek(frame_at(app.record, hover_s));
        }
    }
}
