// Compare workspace: the dashboards side by side. One column per record of the shared axis (the reference first),
// each at the frame it shows at the Compare playhead (App::compare_axis): SR, the time against the reference at the
// same place (the Compare curves' Δt), speed, sector, points, lives, HS, ball, height and keys. A record that waits
// for the others at an anchor says so in its head.
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using ui::tr;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

double channel_at(const bts_trace* t, const char* name, int64_t f) {
    double v = kNaN;
    if (t && bts_trace_channel(t, name, f, 1, &v) != BTS_OK) v = kNaN;
    return v;
}

std::string num(const char* fmt, double v) {
    if (!std::isfinite(v)) return "–";
    char b[48];
    std::snprintf(b, sizeof b, fmt, v);
    return b;
}

std::string keys_text(uint32_t k) {
    static const struct {
        uint32_t bit;
        const char* en;
        const char* zh;
    } names[] = {{BTS_KEY_UP, "Up", "上"},     {BTS_KEY_DOWN, "Down", "下"},          {BTS_KEY_LEFT, "Left", "左"},
                 {BTS_KEY_RIGHT, "Right", "右"}, {BTS_KEY_SHIFT, "Shift", "Shift"}, {BTS_KEY_SPACE, "Space", "空格"}};
    std::string s;
    for (const auto& n : names)
        if (k & n.bit) s += (s.empty() ? "" : " ") + std::string(tr(n.en, n.zh));
    return s.empty() ? "–" : s;
}

// The Δt of a compared trace against the reference at its frame f (the comparison's curve), NaN where it has none.
double dt_at(App& app, TraceRef ref, TraceRef t, int64_t f) {
    uint64_t serial = 0;
    std::string error;
    const bts_comparison* c = app.comparison(ref, t, &serial, &error);
    bts_compare_curve curve{};
    if (!c || bts_comparison_curve(c, &curve) != BTS_OK || curve.count <= 0) return kNaN;
    const int64_t* end = curve.frame + curve.count;
    const int64_t* at = std::lower_bound(curve.frame, end, f);
    return at != end && *at == f ? curve.dt_ms[at - curve.frame] : kNaN;
}

}  // namespace

void win::compare_dashboard(App& app) {
    const App::CompareAxis& axis = app.compare_axis();
    if (axis.records.empty()) {
        ui::note(tr("Choose a reference and the records to compare (the toolbar's Compared records…, or the Records "
                    "list's menu).",
                    "请先选择参考记录和对比记录（工具栏的“对比记录…”，或“记录”列表的右键菜单）。"));
        return;
    }
    const align::Layout& L = axis.layout;
    const int cols = int(axis.records.size());
    if (!ImGui::BeginTable("##cmp_dash", cols + 1,
                           ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit |
                               ImGuiTableFlags_ScrollX))
        return;
    const float em = ImGui::GetFontSize();
    ImGui::TableSetupColumn("##what", ImGuiTableColumnFlags_WidthFixed, em * 6.5f);
    // a column wide enough for its name and the widest value (SR, game time)
    for (int k = 0; k < cols; ++k) {
        const std::string name = app.trace_name(axis.records[size_t(k)]);
        ImGui::TableSetupColumn(name.c_str(), ImGuiTableColumnFlags_WidthFixed,
                                std::max(em * 7.0f, ImGui::CalcTextSize(name.c_str()).x + em * 1.5f));
    }

    struct Col {
        const bts_trace* t = nullptr;
        int64_t f = 0;
        bool have = false;
        bts_trace_record r{};
        uint32_t keys = 0;
        double waiting = 0;  // left until the others reach the anchor (0: playing)
    };
    std::vector<Col> c(static_cast<size_t>(cols));
    for (int k = 0; k < cols; ++k) {
        Col& x = c[size_t(k)];
        const TraceRef id = axis.records[size_t(k)];
        x.t = app.trace_of(id);
        x.f = L.frame_at(size_t(k), app.compare_t);
        bts_trace_info ti{};
        x.have = x.t && bts_trace_info_get(x.t, &ti) == BTS_OK && x.f < ti.frames &&
                 bts_trace_frame(x.t, x.f, &x.r) == BTS_OK;
        const bts_frame* frames = nullptr;
        int64_t n = 0;
        if (!id.game && bts_record_frames(app.project, id.record, &frames, &n) == BTS_OK && x.f < n) x.keys = frames[x.f].keys;
        else if (x.have) x.keys = x.r.keys;
        for (const align::Layout::Gap& g : L.gaps(size_t(k)))
            if (app.compare_t >= g.from && app.compare_t < g.to) x.waiting = g.to - app.compare_t;
    }

    // Head: each record's colour and name, and whether it waits.
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    ImGui::TableNextColumn();
    ui::note(L.position ? tr("same place", "同一位置") : tr("same time", "同一时间"));
    for (int k = 0; k < cols; ++k) {
        ImGui::TableNextColumn();
        ImGui::TextColored(ui::col::vec(compare_colour(size_t(k))), "%s%s", k == 0 ? "◆ " : "● ",
                           app.trace_name(axis.records[size_t(k)]).c_str());
        if (c[size_t(k)].waiting > 0)
            ImGui::TextColored(ui::col::vec(ui::col::warn), tr("waits %s", "等待 %s"), app.compare_span_text(c[size_t(k)].waiting).c_str());
    }
    auto row = [&](const char* label, auto value) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", label);
        for (int k = 0; k < cols; ++k) {
            ImGui::TableNextColumn();
            ui::push_mono();
            ImGui::TextUnformatted(value(size_t(k), c[size_t(k)]).c_str());
            ui::pop_font();
        }
    };
    row(tr("Frame", "帧"), [](size_t, const Col& x) { return ui::frames(x.f); });
    row("SR", [](size_t, const Col& x) { return x.have && x.r.sr_ms >= 0 ? ui::sr(x.r.sr_ms) : std::string("–"); });
    row(tr("Δt vs ref.", "相对参考"), [&](size_t k, const Col& x) {
        if (k == 0) return std::string("–");
        const double dt = dt_at(app, axis.records[0], axis.records[k], x.f);
        return std::isfinite(dt) ? (dt >= 0 ? "+" : "") + num("%.3f s", dt / 1000.0) : std::string("–");
    });
    row(tr("Speed", "速度"), [](size_t, const Col& x) { return num("%.2f", channel_at(x.t, "speed", x.f)); });
    row(tr("Sector", "小节"), [](size_t, const Col& x) { return x.have && x.r.sector > 0 ? std::to_string(x.r.sector) : std::string("–"); });
    row(tr("Points", "分数"), [](size_t, const Col& x) { return x.have ? std::to_string(x.r.points) : std::string("–"); });
    row(tr("Lives", "生命"), [](size_t, const Col& x) { return x.have ? std::to_string(x.r.lives) : std::string("–"); });
    row("HS", [](size_t, const Col& x) { return num("%.0f", channel_at(x.t, "hs", x.f)); });
    row(tr("Ball", "球"), [](size_t, const Col& x) {
        return x.have && (x.r.flags & BTS_TF_BALL) ? std::string(ui::ball_name(x.r.ball_type)) : std::string("–");
    });
    row(tr("Height", "高度"), [](size_t, const Col& x) { return num("%.1f", channel_at(x.t, "height", x.f)); });
    row(tr("Keys", "按键"), [](size_t, const Col& x) { return keys_text(x.keys); });
    row(tr("Game time", "游戏时间"), [](size_t, const Col& x) { return x.have ? ui::seconds(x.r.game_time_ms) : std::string("–"); });
    ImGui::EndTable();
}
