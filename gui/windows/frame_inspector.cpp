// Frame Inspector (design 13): the frame at the playhead. Its delta, rate and keys come from the record and can be
// edited; below them every trace field of the frame, grouped, with a context menu to copy a value, a row or all.
#include "windows/windows.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using ui::tr;

namespace {

// ---- The field table: the core's channels, vectors folded into one row, in groups -----------------------------------

enum Group { time, ball, contacts, camera, score, forces, derived, other, group_count };

const char* group_name(int g) {
    switch (g) {
        case time: return tr("Time", "时间");
        case ball: return tr("Ball", "球");
        case contacts: return tr("Contacts", "接触");
        case camera: return tr("Camera", "视角");
        case score: return tr("Score", "分数");
        case forces: return tr("Forces", "受力");
        case derived: return tr("Derived", "派生");
        default: return tr("Other", "其他");
    }
}

struct Row {
    std::string name;            // "ivp_pos", "contact0.normal", "speed"
    std::string unit, description;
    std::vector<int32_t> channels;  // one per component (index as bts_channel_at)
    int group = other;
    bool is_derived = false;
    int contact = -1;            // contact slot of a contactN.* row
};

bool starts(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

int group_of(const std::string& base, bool is_derived) {
    // the split of the last PSI's acceleration (acc.*) and the engine's terms it is made from
    if (starts(base, "acc."))
        return forces;
    for (const char* n : {"push_keys", "push_other", "inv_mass", "damp_scale", "gravity", "psi_dt"})
        if (base == n) return forces;
    if (is_derived) return derived;
    if (starts(base, "contact") || starts(base, "piece")) return contacts;
    if (starts(base, "camera")) return camera;
    for (const char* n : {"sector", "points", "lives", "life_bonus", "followers"})
        if (base == n) return score;
    for (const char* n : {"frame", "delta_ms", "keys", "game_time_ms", "sr_ms", "ivp_time", "psi_count",
                          "psis_this_frame", "flags"})
        if (base == n) return time;
    if (starts(base, "ball") || starts(base, "ivp_") || base == "velocity" || base == "angular_velocity") return ball;
    return other;
}

// Built once from bts_channel_at, so fields the core adds show up by themselves.
const std::vector<Row>& rows() {
    static std::vector<Row> list = [] {
        std::vector<Row> out;
        for (int32_t i = 0, n = bts_channel_count(); i < n; ++i) {
            bts_channel_info c{};
            if (bts_channel_at(i, &c) != BTS_OK) continue;
            std::string name = c.name, base = name;
            size_t dot = name.rfind('.');
            if (dot != std::string::npos) {
                std::string last = name.substr(dot + 1);
                bool component = last == "x" || last == "y" || last == "z" || last == "w" ||
                                 last.find_first_not_of("0123456789") == std::string::npos;
                if (component) base = name.substr(0, dot);
            }
            if (!out.empty() && out.back().name == base) {
                out.back().channels.push_back(i);
                continue;
            }
            Row r;
            r.name = base;
            r.unit = c.unit ? c.unit : "";
            r.description = c.description ? c.description : "";
            r.channels.push_back(i);
            r.group = group_of(base, c.derived != 0);
            r.is_derived = c.derived != 0;
            if (starts(base, "contact") && base.size() > 7 && std::isdigit(static_cast<unsigned char>(base[7])))
                r.contact = base[7] - '0';
            if (starts(base, "piece") && base.size() > 5 && std::isdigit(static_cast<unsigned char>(base[5])))
                r.contact = base[5] - '0';
            out.push_back(std::move(r));
        }
        return out;
    }();
    return list;
}

struct State {
    // An open edit of the delta or the rate: the frame it started on and the value typed so far.
    bool delta_active = false, rate_active = false;
    int64_t edit_frame = -1;
    double delta = 0, rate = 0;
    int editor_frame = -1;  // ImGui frame count when the fields were last drawn
} g;

// ---- Formatting -----------------------------------------------------------------------------------------------------

// For the screen: integers whole, others to 6 significant digits. For the clipboard: every digit a double has.
std::string number(double v, bool full) {
    if (std::isnan(v)) return "–";
    char buf[48];
    if (std::fabs(v) < 1e15 && v == std::floor(v)) std::snprintf(buf, sizeof buf, "%.0f", v);
    else std::snprintf(buf, sizeof buf, full ? "%.17g" : "%.6g", v);
    return buf;
}

// A row's values at the reading's frame, speeds and accelerations per the time unit (ui::rate_power); "…" for a
// derived row the reading has not copied for this frame yet.
std::string values(const Reading& o, const Row& row, bool full) {
    if (row.is_derived && !o.derived_ready()) return "…";
    std::string s;
    for (size_t i = 0; i < row.channels.size(); ++i)
        s += (i ? (full ? "\t" : "  ") : "") + number(ui::in_time_unit(row.name, o.value(row.channels[i])), full);
    return s;
}

std::string flag_names(uint32_t f) {
    static const char* const names[] = {"ball", "ivp", "airborne", "ingame", "paused", "finished", "sr", "camera"};
    std::string s;
    for (int i = 0; i < 8; ++i)
        if (f & (1u << i)) s += (s.empty() ? "" : " ") + std::string(names[i]);
    return s.empty() ? "–" : s;
}

bool row_visible(const Row& row, const Reading& o) { return row.contact < 0 || row.contact < o.r.contact_count; }

std::string all_text(App& app) {
    const Reading& o = app.reading();
    std::string s = "playhead\t" + std::to_string(o.frame) + "\n";
    const bts_frame* frames = nullptr;
    int64_t count = 0;
    if (bts_record_frames(app.project, app.record, &frames, &count) == BTS_OK && o.frame < count) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "record.delta_ms\t%.9g\nrecord.keys\t%u\n", double(frames[o.frame].delta_ms),
                      frames[o.frame].keys);
        s += buf;
    }
    if (!o.have) return s;
    for (const Row& row : rows())
        if (row_visible(row, o)) s += row.name + "\t" + values(o, row, true) + "\n";
    return s;
}

// ---- Editors --------------------------------------------------------------------------------------------------------

// A key cap that toggles one key bit of the frame. Arrows are drawn icons, the rest labels.
void key_toggle(App& app, const bts_frame& fr, uint32_t bit, const char* label, ui::Icon icon, ImVec2 size) {
    ImGui::PushID(int(bit));
    bool on = (fr.keys & bit) != 0;
    if (ImGui::InvisibleButton("##key", size))
        app.edited(bts_edit_set_keys(app.project, app.record, app.frame, 1, bit, on ? 0u : bit), "set key");
    bool hovered = ImGui::IsItemHovered();
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    uint32_t bg = on ? (hovered ? 0xf0b848u : ui::col::accent) : (hovered ? ui::col::field_hover : ui::col::field);
    dl->AddRectFilled(a, b, ui::col::rgb(bg), 3.0f);
    ImU32 fg = ui::col::rgb(on ? ui::col::on_accent : 0x8a93a3);
    if (label) {
        ImVec2 s = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(c.x - s.x * 0.5f, c.y - s.y * 0.5f), fg, label);
    } else {
        ui::draw_icon(dl, icon, c, size.y * 0.45f, fg);
    }
    ImGui::PopID();
}

// The keys of the frame: the arrows as the keyboard's inverted T, then Shift, Space, Q, Esc and Enter beside them,
// or under them when the column is too narrow for both (decided from the column's width alone).
void key_editor(App& app, const bts_frame& fr) {
    float h = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x * 0.4f;
    ImVec2 sq(h * 1.2f, h);
    auto wide = [&](const char* s) { return ImVec2(ImGui::CalcTextSize(s).x + h * 0.8f, h); };
    const float arrows = sq.x * 3 + gap * 2;
    const float others = std::max(wide("Shift").x + wide("Space").x + gap, wide("Q").x + wide("Esc").x + wide("Enter").x + gap * 2);
    const bool beside = arrows + h * 0.5f + others <= ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorPos();
    ImGui::SetCursorPos(ImVec2(p.x + sq.x + gap, p.y));
    key_toggle(app, fr, BTS_KEY_UP, nullptr, ui::Icon::up, sq);
    ImGui::SetCursorPos(ImVec2(p.x, p.y + h + gap));
    key_toggle(app, fr, BTS_KEY_LEFT, nullptr, ui::Icon::left, sq);
    ImGui::SameLine(0, gap);
    key_toggle(app, fr, BTS_KEY_DOWN, nullptr, ui::Icon::down, sq);
    ImGui::SameLine(0, gap);
    key_toggle(app, fr, BTS_KEY_RIGHT, nullptr, ui::Icon::right, sq);
    float x = beside ? p.x + arrows + h * 0.5f : p.x;
    if (!beside) p.y += (h + gap) * 2 + gap;
    ImGui::SetCursorPos(ImVec2(x, p.y));
    key_toggle(app, fr, BTS_KEY_SHIFT, "Shift", ui::Icon::up, wide("Shift"));
    ImGui::SameLine(0, gap);
    key_toggle(app, fr, BTS_KEY_SPACE, "Space", ui::Icon::up, wide("Space"));
    ImGui::SetCursorPos(ImVec2(x, p.y + h + gap));
    key_toggle(app, fr, BTS_KEY_Q, "Q", ui::Icon::up, wide("Q"));
    ImGui::SameLine(0, gap);
    key_toggle(app, fr, BTS_KEY_ESC, "Esc", ui::Icon::up, wide("Esc"));
    ImGui::SameLine(0, gap);
    key_toggle(app, fr, BTS_KEY_ENTER, "Enter", ui::Icon::up, wide("Enter"));
    if (uint32_t unknown = fr.keys & ~uint32_t(BTS_KEYS_EDITABLE)) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), tr("other key bits 0x%x (kept, not editable)",
                                                          "其他按键位 0x%x（保留，不可编辑）"), unknown);
    }
}

// A number field committed when it loses focus after an edit, to the frame it was opened on (g.edit_frame): one edit,
// one undo step. Returns true on that commit, with the value in *out.
bool number_field(const char* id, bool& active, double& value, double current, const char* format, int64_t frame,
                  double* out, const char* unit) {
    if (!active) value = current;
    // 7.5 em, less when the column leaves less room beside the unit
    const float room = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(unit).x - ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(std::max(ImGui::GetFontSize() * 3.0f, std::min(ImGui::GetFontSize() * 7.5f, room)));
    ui::push_mono();
    ImGui::InputDouble(id, &value, 0, 0, format);
    ui::pop_font();
    if (ImGui::IsItemActivated()) {
        active = true;
        g.edit_frame = frame;
    }
    bool commit = ImGui::IsItemDeactivatedAfterEdit() && value != current;
    if (ImGui::IsItemDeactivated()) active = false;
    *out = value;
    return commit;
}

void timing_editor(App& app) {
    // The frame being edited: the playhead, or the frame an open field started on if the playhead has moved since.
    int64_t target = g.delta_active || g.rate_active ? g.edit_frame : app.frame;
    const bts_frame* frames = nullptr;
    int64_t count = 0;
    // The fields' state is only good while they are drawn every UI frame (a hidden tab drops their focus unseen).
    int now = ImGui::GetFrameCount();
    if (g.editor_frame != now - 1) g.delta_active = g.rate_active = false;
    g.editor_frame = now;
    if (bts_record_frames(app.project, app.record, &frames, &count) != BTS_OK || target >= count) {
        g.delta_active = g.rate_active = false;
        return;
    }
    const bts_frame fr = frames[target];
    double fps = fr.delta_ms > 0 ? 1000.0 / double(fr.delta_ms) : 0;
    double v = 0;

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Delta", "帧间隔"));
    ImGui::TableNextColumn();
    if (number_field("##delta", g.delta_active, g.delta, double(fr.delta_ms), "%.9g", app.frame, &v, "ms")) {
        bts_frame nf = fr;
        nf.delta_ms = float(v);
        app.edited(bts_edit_set_frames(app.project, app.record, target, 1, &nf), "set delta");
    }
    ImGui::SameLine();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "ms");
    ui::tip(tr("The frame's delta in milliseconds, as written into the .tas.", "这一帧写入 .tas 的帧间隔（毫秒）。"));

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Rate", "帧率"));
    ImGui::TableNextColumn();
    if (number_field("##rate", g.rate_active, g.rate, std::round(fps * 1e4) / 1e4, "%.6g", app.frame, &v, "fps") && v > 0)
        app.edited(bts_edit_set_rate(app.project, app.record, target, 1, v, BTS_RATE_KEEP_FRAMES, nullptr), "set rate");
    ImGui::SameLine();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "fps");
    if (fps > 0) ui::tip(ui::rate_label(fps).c_str());
}

// ---- Window ---------------------------------------------------------------------------------------------------------

void label_row(const char* label, const std::string& value, bool mono = false) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", label);
    ImGui::TableNextColumn();
    if (mono) ui::push_mono();
    ImGui::TextWrapped("%s", value.c_str());
    if (mono) ui::pop_font();
}

void summary(App& app, const bts_frame& fr) {
    const Reading& o = app.reading();
    const bts_trace_record& r = o.r;
    if (!ImGui::BeginTable("##summary", 2, ImGuiTableFlags_SizingStretchProp)) return;
    // The label column as wide as its longest label (in this language and font), at most 6 em.
    float labels = 0;
    for (const char* l : {tr("Delta", "帧间隔"), tr("Rate", "帧率"), tr("Keys", "按键"), tr("Game time", "游戏时间"),
                          tr("Contact", "接触"), tr("Events", "事件"), tr("Flags", "标志"), tr("Ball", "球")})
        labels = std::max(labels, ImGui::CalcTextSize(l).x);
    ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed,
                            std::min(ImGui::GetFontSize() * 6.0f, labels + ImGui::GetFontSize() * 0.8f));
    ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
    timing_editor(app);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Keys", "按键"));
    ImGui::TableNextColumn();
    key_editor(app, fr);
    if (o.have) {
        label_row(tr("Game time", "游戏时间"), ui::seconds(r.game_time_ms), true);
        label_row("SR", r.sr_ms >= 0 ? ui::sr(r.sr_ms) : "–", true);
        label_row(tr("Ball", "球"), r.flags & BTS_TF_BALL ? ui::ball_name(r.ball_type) : "–");
        std::string contact;
        if (!(r.flags & BTS_TF_IVP)) contact = "–";
        else if (r.contact_count == 0) contact = ui::airborne();
        for (int i = 0; i < r.contact_count && i < BTS_TRACE_CONTACTS; ++i) {
            char p[48];
            std::snprintf(p, sizeof p, tr(" · pressure %.1f", " · 压力 %.1f"), double(r.contacts[i].pressure));
            if (i) contact += "\n";
            contact += ui::contact_name(int(r.contacts[i].kind));
            if (!o.contact_names[size_t(i)].empty()) contact += " · " + o.contact_names[size_t(i)];
            contact += p;
        }
        if (r.contact_total > r.contact_count) {
            char more[48];
            std::snprintf(more, sizeof more, tr("\n(%d contacts, %d stored)", "\n（共 %d 个接触，记录了 %d 个）"),
                          r.contact_total, r.contact_count);
            contact += more;
        }
        label_row(tr("Contact", "接触"), contact);
        label_row(tr("Flags", "标志"), flag_names(r.flags));
        std::string events;
        for (const Reading::Event& e : o.events)
            events += (events.empty() ? "" : "\n") + ui::event_text(e.kind, e.a, e.b, e.text.c_str());
        label_row(tr("Events", "事件"), events.empty() ? "–" : events);
    }
    ImGui::EndTable();
}

void fields(App& app) {
    const Reading& o = app.reading();
    const std::vector<Row>& list = rows();
    for (int grp = 0; grp < group_count; ++grp) {
        bool any = false;
        for (const Row& row : list) any = any || (row.group == grp && row_visible(row, o));
        if (!any) continue;
        ImGui::PushID(grp);
        ImGuiTreeNodeFlags open = grp == time || grp == derived ? ImGuiTreeNodeFlags_DefaultOpen : 0;
        if (ImGui::CollapsingHeader(group_name(grp), open) &&
            ImGui::BeginTable("##fields", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
            // the names' column: 8.5 em, or 45 % of a narrow window (the names are cut, the values wrap)
            ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed,
                                    std::max(ImGui::GetFontSize() * 4.0f,
                                             std::min(ImGui::GetFontSize() * 8.5f, ImGui::GetContentRegionAvail().x * 0.45f)));
            ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
            for (size_t i = 0; i < list.size(); ++i) {
                const Row& row = list[i];
                if (row.group != grp || !row_visible(row, o)) continue;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(int(i));
                ImGui::Selectable(row.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns);
                if (!row.description.empty() || !row.unit.empty())
                    ui::tip((row.description + (row.unit.empty() ? "" : " [" + row.unit + "]") +
                             (ui::rate_power(row.name) ? std::string(tr("; shown per ", "；显示为按")) + ui::second_name() +
                                                             tr("", "计")
                                                       : "")).c_str());
                if (ImGui::BeginPopupContextItem("##copy")) {
                    if (ImGui::MenuItem(tr("Copy value", "复制值")))
                        ImGui::SetClipboardText(values(o, row, true).c_str());
                    if (ImGui::MenuItem(tr("Copy row", "复制这一行")))
                        ImGui::SetClipboardText((row.name + "\t" + values(o, row, true)).c_str());
                    if (ImGui::MenuItem(tr("Copy all fields", "复制全部字段")))
                        ImGui::SetClipboardText(all_text(app).c_str());
                    ImGui::EndPopup();
                }
                ImGui::PopID();
                ImGui::TableNextColumn();
                ui::push_mono();
                std::string v = values(o, row, false);
                if (!row.unit.empty() && v != "–" && v != "…") v += " " + row.unit;
                if (v == "…") ui::tip(tr("Being read again while the run goes on.", "模拟进行中，正在重新读取。"));
                ImGui::TextWrapped("%s", v.c_str());
                ui::pop_font();
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }
}

}  // namespace

void win::frame_inspector(App& app) {
    bts_record_info cur = app.current();
    if (!cur.id || cur.frames == 0) {
        ui::note(tr("No frame. Open a .tas or a project.", "没有帧。请打开 .tas 或工程。"));
        return;
    }
    // The playhead's frame, read again whenever the frame, the record or the trace moved (App::reading).
    const Reading& o = app.reading();

    // A copy of the record's frame: an edit below changes the record and ends the view.
    bts_frame fr{};
    const bts_frame* frames = nullptr;
    int64_t count = 0;
    if (bts_record_frames(app.project, app.record, &frames, &count) == BTS_OK && o.frame < count) fr = frames[o.frame];

    ui::push_mono(ImGui::GetStyle().FontSizeBase * 1.15f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::bright), "#%s", ui::frames(o.frame).c_str());
    ui::pop_font();
    ImGui::SameLine();
    if (!o.have) ui::badge(tr("NOT SIMULATED", "未模拟"), ui::col::dim, ui::col::field);
    else if (o.stale) ui::badge(tr("STALE", "过期"), ui::col::warn, ui::col::warn_bg);
    else ui::badge(tr("FRESH", "最新"), ui::col::ok, ui::col::ok_bg);
    // Copy all at the right end of the line, or on the next line when the frame number of the record's last frame
    // and the widest badge leave no room for it (so it does not move as the playhead or the state changes).
    const char* copy = tr("Copy all", "全部复制");
    const ImGuiStyle& st = ImGui::GetStyle();
    const float copy_w = ImGui::CalcTextSize(copy).x + st.FramePadding.x * 2;
    ui::push_mono(ImGui::GetStyle().FontSizeBase * 1.15f);
    const float head = ImGui::CalcTextSize(("#" + ui::frames(std::max<int64_t>(0, cur.frames - 1))).c_str()).x;
    ui::pop_font();
    const float badge = ImGui::CalcTextSize(tr("NOT SIMULATED", "未模拟")).x + st.FramePadding.x * 2;
    if (head + badge + copy_w + st.ItemSpacing.x * 2 <= ImGui::GetWindowWidth() - st.WindowPadding.x * 2) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - copy_w));
    }
    if (ImGui::Button(copy)) ImGui::SetClipboardText(all_text(app).c_str());
    ui::tip(tr("Copy every field of this frame as tab-separated text, at full precision.",
               "把这一帧的全部字段复制为制表符分隔的文本（完整精度）。"));

    summary(app, fr);
    if (!o.have) {
        ui::note(tr("The trace has no state for this frame yet.", "轨迹里还没有这一帧的状态。"));
        return;
    }
    ImGui::Spacing();
    // An edit in summary() makes the reading change on its next use, in fields(): pop what was pushed.
    bool stale = o.stale;
    if (stale) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.6f);
    fields(app);
    if (stale) ImGui::PopStyleVar();
}
