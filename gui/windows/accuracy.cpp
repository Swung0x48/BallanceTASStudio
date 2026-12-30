// Accuracy (design 13, docs/engine.md 10): the current record's accuracy quirks, from the core's quirk list. Every
// change is one undoable edit (bts_record_quirk_set), which re-simulates the record from frame 0.
#include "windows/windows.hpp"

#include "app.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using ui::tr;

namespace {

// The Chinese text of the core's English-only strings, by quirk id (the label comes from the core's name_zh). An id
// missing here shows the core's English.
struct ZhText {
    const char* id;
    const char* description;
    const char* basis;
    const char* locked_reason;
};
const ZhText kZh[] = {
    {"legacy_edit", "关卡加载前移除三个 Ball_Explosion 脚本的第一个 Set Position，旧球的碎片不再物理化，与 TASSupport 的旧版模式相同。",
     "打开即 TASSupport 在关卡加载时的做法；37 个参考记录在此设置下通过。", ""},
    {"reset_precision", "每次加载关卡时把 x87 模型重置为 24 位精度，与 BallanceMMO 的主机相同。",
     "关闭即 2002 原版：进程第一次建立凸包前为 24 位，之后为 64 位；TAS 回放需要关闭。", ""},
    {"orig_random", "变球器爆炸脚本保留引擎自己的 Random 块，而不是 BallanceMMO 的确定性版本；2002 后端总是保留。",
     "关闭是默认值；37 个参考记录在此设置下通过。", ""},
    {"view_update", "原版游戏每次绘制画面时，都会让加分小球转向镜头。小球的位置会因此挪动一点点。极端情况下，"
                    "你可能提前或晚一帧捡到小球。",
     "默认开启，与原版一致。关闭后模拟更快，但录制的记录在原版游戏中回放时可能有差异。此设置不影响 2002 引擎和原版游戏。", ""},
    {"extra_x87", "TT Extra（分数球的六个小球）按 2002 TT_Gravity_RT.dll 的 x87 代码计算，轨道轴用 Intel CPU 的 rsqrtss；关闭则用 Ballanced 的 float 代码。",
     "用 capstone 读过 DLL 的代码；打开时 32/32 个判定记录的 ExtraPoint 事件与原版相同，关闭时 13/32。假设：原版机器是 Intel CPU。", ""},
    {"default_mat", "合成加载时由渲染管理器创建 Default Mat；关闭则在第一次需要它的绘制时才创建（不绘制的引擎永远不创建）。",
     "假设：原版在第一次绘制时创建（未测量）；18 个显示模式下打开和关闭逐字节相同。", ""},
    {"screen_modes", "ScreenModes 列表的行数（NULL 光栅器的 18 个模式，超过 18 时从头重复）。每行占用一个 CK id，所以行数会改变之后所有的 id 和脚本运行的顺序。",
     "原版列出玩家自己的 D3D8 驱动模式。18 让 SR08 与原版一致，5 在 7171 帧偏离，28 加 Default Mat 跟随 HS09 到结尾。假设：只有行数有影响。", ""},
    {"physicalize_bounded_read", "源码物理的 Physicalize 只读纸球旧版 12 字节局部变量 2（Concave Count）的前 4 字节。",
     "限长相同的 2002 DLL 在 SR09 的全部 18 246 行上与原版相同；没有输出改变。",
     "关闭会在 Physicalize 的栈上越过一个 int 写 8 字节（未定义行为，效果取决于编译器的栈帧布局）。"},
    {"phys2002_bounded_read", "2002 physics_RT.dll 的 Physicalize（在 RVA 0x28E1 打补丁）只读纸球旧版局部变量 2 的前 4 字节。",
     "有了它，SR09 在全部 18 246 行上与原版相同，包括纸球重生之后。",
     "关闭会让 2002 DLL 在第 9 关第一次纸球重生时崩溃。"},
    {"crt_seed", "引擎启动后用 1 作为 C 运行库 rand() 的种子。", "球不依赖 rand()；装饰物依赖。",
     "原版用时钟作为 rand() 的种子，任何运行都无法重复。"},
};

const ZhText* zh_of(const char* id) {
    for (const ZhText& z : kZh)
        if (std::strcmp(z.id, id) == 0) return &z;
    return nullptr;
}

const char* label(const bts_quirk_info& q) { return ui::chinese() && *q.name_zh ? q.name_zh : q.name; }
const char* description(const bts_quirk_info& q) {
    const ZhText* z = ui::chinese() ? zh_of(q.id) : nullptr;
    return z ? z->description : q.description;
}
const char* basis(const bts_quirk_info& q) {
    const ZhText* z = ui::chinese() ? zh_of(q.id) : nullptr;
    return z ? z->basis : q.basis;
}
const char* locked_reason(const bts_quirk_info& q) {
    const ZhText* z = ui::chinese() ? zh_of(q.id) : nullptr;
    return z && *z->locked_reason ? z->locked_reason : q.locked_reason;
}

// The core's list (fixed for the library, static strings): read once.
const std::vector<bts_quirk_info>& quirks() {
    static const std::vector<bts_quirk_info> list = [] {
        std::vector<bts_quirk_info> v;
        for (int32_t i = 0; i < bts_quirk_count(); ++i) {
            bts_quirk_info q{};
            if (bts_quirk_at(i, &q) == BTS_OK) v.push_back(q);
        }
        return v;
    }();
    return list;
}

int32_t value_of(const App& app, bts_record_id record, const bts_quirk_info& q) {
    int32_t v = q.default_value;
    if (bts_record_quirk_get(app.project, record, q.id, &v) != BTS_OK) v = q.default_value;
    return v;
}

std::vector<const bts_quirk_info*> changed(const App& app, bts_record_id record) {
    std::vector<const bts_quirk_info*> out;
    if (!record) return out;
    for (const bts_quirk_info& q : quirks())
        if (!q.locked && value_of(app, record, q) != q.default_value) out.push_back(&q);
    return out;
}

struct State {
    bts_record_id record = 0;
    std::string open_count;  // a count quirk whose number field is shown while it still holds the default
    int32_t field = 0;       // the count field's text while it is being edited
    bool editing = false;
    bool count_moved = false;  // the open count left its default: tick "use the default" again when it comes back
} g;

bool set(App& app, bts_record_id record, const bts_quirk_info& q, int32_t value) {
    if (value == value_of(app, record, q)) return false;
    char what[96];
    std::snprintf(what, sizeof what, "quirk %s", q.id);
    if (!app.edited(bts_record_quirk_set(app.project, record, q.id, value), what)) return false;
    char line[160];
    std::snprintf(line, sizeof line, tr("%s: %s = %d (re-simulates)", "%s：%s = %d（重新模拟）"), app.name(record).c_str(),
                  q.id, value);
    app.log_line(0, line);
    return true;
}

void heading(const char* text) {
    ImGui::Spacing();
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", text);
}

// The backend note of a quirk that applies to one backend only.
const char* backend_note(const bts_quirk_info& q) {
    uint32_t soft = 1u << BTS_BACKEND_X87SOFT, dll = 1u << BTS_BACKEND_PHYS2002;
    if ((q.backends & (soft | dll)) == soft) return tr("x87-soft only", "仅 x87-soft");
    if ((q.backends & (soft | dll)) == dll) return tr("2002 DLL only", "仅 2002 DLL");
    return nullptr;
}

void tooltip(const bts_quirk_info& q) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    if (!ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", label(q));
    if (std::strcmp(q.id, "view_update") != 0) ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", q.id);
    ImGui::Spacing();
    ImGui::TextUnformatted(description(q));
    ImGui::Spacing();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s %s", tr("Basis:", "依据："), basis(q));
    if (q.kind == BTS_QUIRK_COUNT)
        ImGui::TextColored(ui::col::vec(ui::col::dim), tr("Default %d, range %d to %d.", "默认 %d，范围 %d 到 %d。"),
                           q.default_value, q.min_value, q.max_value);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// applies: the quirk applies to the project's backend. One that does not is shown greyed and cannot be changed: a
// change would re-simulate with no effect on the run.
void switch_row(App& app, bts_record_id record, const bts_quirk_info& q, bool applies) {
    bool on = value_of(app, record, q) != 0;
    ImGui::BeginDisabled(q.locked != 0 || !applies);
    if (ImGui::Checkbox(label(q), &on)) set(app, record, q, on ? 1 : 0);
    ImGui::EndDisabled();
    tooltip(q);
    if (!q.locked && on != (q.default_value != 0)) {
        ImGui::SameLine();
        ui::badge(tr("changed", "已修改"), ui::col::warn, ui::col::warn_bg);
    }
    if (const char* b = applies ? nullptr : backend_note(q)) {
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::faint), "(%s)", b);
    }
    ImGui::Indent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
    ui::note(q.locked ? locked_reason(q) : description(q));
    if (std::strcmp(q.id, "view_update") == 0) ui::note(basis(q));
    ImGui::Unindent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
}

void count_row(App& app, bts_record_id record, const bts_quirk_info& q, bool applies) {
    ImGui::BeginDisabled(!applies);
    int32_t v = value_of(app, record, q);
    if (g.open_count == q.id && v != q.default_value) g.count_moved = true;
    if (g.open_count == q.id && v == q.default_value && g.count_moved && !g.editing) g.open_count.clear();
    bool open = g.open_count == q.id;
    bool use_default = v == q.default_value && !open;
    char text[96];
    std::snprintf(text, sizeof text, tr("%s: use the default (%d)", "%s：使用默认值（%d）"), label(q), q.default_value);
    if (ImGui::Checkbox(text, &use_default)) {
        if (use_default) {
            g.open_count.clear();
            set(app, record, q, q.default_value);
        } else {
            g.open_count = q.id;
            g.count_moved = false;
        }
    }
    tooltip(q);
    if (v != q.default_value) {
        ImGui::SameLine();
        ui::badge(tr("changed", "已修改"), ui::col::warn, ui::col::warn_bg);
    }
    if (const char* b = applies ? nullptr : backend_note(q)) {
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::faint), "(%s)", b);
    }
    float indent = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::Indent(indent);
    if (!use_default) {
        // The field commits when it loses focus after an edit, or on Enter; the presets at once.
        if (!g.editing) g.field = v;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        ImGui::InputInt("##count", &g.field, 0, 0);
        g.editing = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            if (g.field < q.min_value) g.field = q.min_value;
            if (g.field > q.max_value) g.field = q.max_value;
            set(app, record, q, g.field);
        }
        tooltip(q);
        for (int32_t preset : {5, 18, 28}) {
            if (preset < q.min_value || preset > q.max_value) continue;
            ImGui::SameLine();
            char p[16];
            std::snprintf(p, sizeof p, "%d", preset);
            if (ui::toggle_button(p, v == preset)) set(app, record, q, preset);
        }
    }
    ui::note(description(q));
    ImGui::Unindent(indent);
    ImGui::EndDisabled();
}

}  // namespace

int win::accuracy_changed(const App& app, bts_record_id record) { return int(changed(app, record).size()); }

bool win::accuracy_badge(const App& app, bts_record_id record) {
    std::vector<const bts_quirk_info*> list = changed(app, record);
    if (list.empty()) return false;
    // The badge, then a button over it, so it takes the hover and the click from a row's selectable beneath it.
    ImGui::PushID(int(record));
    ImVec2 p = ImGui::GetCursorScreenPos();
    ui::badge(tr("QUIRKS", "非默认"), ui::col::warn, ui::col::warn_bg);
    ImGui::SetCursorScreenPos(p);
    bool clicked = ImGui::InvisibleButton("##quirks", ImGui::GetItemRectSize());
    ImGui::PopID();
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) return clicked;
    std::string text = tr("Runs with non-default accuracy quirks:", "使用非默认的精确度设置：");
    for (const bts_quirk_info* q : list) {
        char line[160];
        std::snprintf(line, sizeof line, "\n  %s = %d (%s %d)", label(*q), value_of(app, record, *q),
                      tr("default", "默认"), q->default_value);
        text += line;
    }
    text += tr("\nClick: the Accuracy window.", "\n点击：打开精确度窗口。");
    ImGui::SetTooltip("%s", text.c_str());
    return clicked;
}

void win::accuracy(App& app) {
    bts_record_info cur = app.current();
    if (!cur.id) {
        ui::note(tr("Accuracy quirks are set per record; select a record.", "精确度设置按记录保存；请先选择记录。"));
        return;
    }
    if (g.record != cur.id) g.record = cur.id, g.open_count.clear(), g.count_moved = false;

    // The record it applies to, its badge and the last run.
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Record", "记录"));
    ImGui::SameLine();
    ImGui::TextColored(ui::col::vec(ui::col::bright), tr("%s · Level %d", "%s · 第 %d 关"), cur.name, cur.level);
    ImGui::SameLine();
    int n = accuracy_changed(app, cur.id);
    if (n) win::accuracy_badge(app, cur.id);
    else ui::badge(tr("DEFAULTS", "默认"), ui::col::ok, ui::col::ok_bg);
    ImGui::SameLine();
    ImGui::BeginDisabled(n == 0);
    if (ImGui::Button(tr("Reset to defaults", "恢复默认"))) {
        // One undo step for the whole reset.
        if (app.check(bts_edit_begin(app.project, "quirks: reset to defaults"), "reset quirks")) {
            for (const bts_quirk_info& q : quirks())
                if (!q.locked) set(app, cur.id, q, q.default_value);
            app.check(bts_edit_end(app.project), "reset quirks");
        }
        g.open_count.clear();
    }
    ImGui::EndDisabled();

    bts_trace* t = app.trace(cur.id);
    bts_trace_info ti{};
    if (t && bts_trace_info_get(t, &ti) == BTS_OK && ti.end_reason >= 0) {
        ui::push_mono();
        char run[128];
        if (ti.sr_ms >= 0)
            std::snprintf(run, sizeof run, "SR %s · TraceHash %016" PRIx64, ui::sr(ti.sr_ms).c_str(), ti.trace_hash);
        else
            std::snprintf(run, sizeof run, "TraceHash %016" PRIx64, ti.trace_hash);
        ImGui::TextColored(ui::col::vec(ti.state == BTS_TRACE_COMPLETE ? ui::col::dim : ui::col::faint), "%s %s",
                           tr("Last run:", "上次运行："), run);
        ui::pop_font();
    }
    ui::note(tr("Each change is one undo step (Ctrl+Z) and simulates the record again from frame 0. The defaults are "
                "the settings the reference records pass with; hover a quirk for its basis.",
                "每次修改是一个撤销步骤（Ctrl+Z），并从第 0 帧重新模拟该记录。默认值是参考记录通过时的设置；"
                "悬停查看每项的依据。"));

    std::string backend = app.backend();
    uint32_t bit = 1u << (backend == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT);

    heading(tr("Switches", "开关"));
    for (const bts_quirk_info& q : quirks()) {
        if (q.locked || q.kind != BTS_QUIRK_SWITCH) continue;
        ImGui::PushID(q.id);
        switch_row(app, cur.id, q, (q.backends & bit) != 0);
        ImGui::PopID();
    }

    heading(tr("Counts", "数量"));
    for (const bts_quirk_info& q : quirks()) {
        if (q.locked || q.kind != BTS_QUIRK_COUNT) continue;
        ImGui::PushID(q.id);
        count_row(app, cur.id, q, (q.backends & bit) != 0);
        ImGui::PopID();
    }

    heading(tr("Ball-ball contact order", "球与球接触顺序"));
    ImGui::AlignTextToFramePadding();
    ui::push_mono();
    ImGui::TextUnformatted(*cur.ball_order ? cur.ball_order : "ckid");
    ui::pop_font();
    ImGui::SameLine();
    if (ImGui::Button(tr("Change in Settings…", "在设置中修改…"))) shell::open_window(app, "settings");
    ui::note(tr("A property of the record: set in Settings; a change is one undo step.",
                "这是记录的属性：在设置中修改；每次修改是一步撤销。"));

    heading(tr("Always on", "始终打开"));
    for (const bts_quirk_info& q : quirks()) {
        if (!q.locked) continue;
        ImGui::PushID(q.id);
        switch_row(app, cur.id, q, (q.backends & bit) != 0);
        ImGui::PopID();
    }
}
