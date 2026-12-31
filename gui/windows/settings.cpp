// Settings (design 13): project settings (stored in the project file) and user settings (this machine, the core's
// settings file). Every change is applied at once; user settings are saved at once.
#include "windows/windows.hpp"

#include "app.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>
#include <imgui_internal.h>  // GetKeyChordName

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <map>
#include <string>

using ui::tr;

namespace {

const char* const kPalettes[] = {"viridis", "turbo", "diverging", "grey"};

void heading(const char* text) {
    ImGui::Spacing();
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", text);
}

std::string user_setting(const char* key) {
    const char* v = nullptr;
    return bts_settings_get(key, &v) == BTS_OK && v ? v : "";
}

bool set_user_setting(App& app, const std::string& key, const std::string& value) {
    if (user_setting(key.c_str()) == value) return false;
    return app.check(bts_settings_set(key.c_str(), value.empty() ? nullptr : value.c_str()), key.c_str()) &&
           app.check(bts_settings_save(), "save settings");
}

// A text field showing `value` that hands back the text when an edit ends (true, *out set). Each field keeps its own
// buffer, which follows `value` while the field is not being edited. hint: shown greyed while the field is empty.
bool text_field(const std::string& id, const std::string& value, float width, std::string* out, const char* hint = "") {
    static std::map<std::string, std::array<char, 1024>> buffers;
    auto [it, fresh] = buffers.try_emplace(id);
    std::array<char, 1024>& buf = it->second;
    if (fresh) std::snprintf(buf.data(), buf.size(), "%s", value.c_str());
    ImGui::SetNextItemWidth(width);
    ImGui::InputTextWithHint(("##" + id).c_str(), hint, buf.data(), buf.size());
    bool done = ImGui::IsItemDeactivatedAfterEdit();
    if (done) *out = buf.data();
    if (!ImGui::IsItemActive()) std::snprintf(buf.data(), buf.size(), "%s", value.c_str());
    return done;
}

// The command-line option that overrides a setting in this run ("" if none) and its name: --engine and --game-root
// are the backend's the run started with (App::engine_override), --render-engine the Game View's.
std::string override_of(App& app, const std::string& key, const char** option) {
    *option = key == "engine.render" ? "--render-engine" : key.rfind("engine.", 0) == 0 ? "--engine" : "--game-root";
    if (key == "engine.render") return app.options().render_engine;
    for (const char* b : {"x87soft", "phys2002"}) {
        if (key == std::string("engine.") + b) return app.engine_override(b);
        if (key == std::string("game_root.") + b) return app.game_root_override(b);
    }
    return "";
}

void dim_text(uint32_t colour, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(colour));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

// What a path really is: an engine (kind >= 0) as the core resolves it, a game folder as the core checks it.
enum class Path { engine, game_folder, folder };

// overridden: a command-line option is used instead in this run, so a missing engine here is no error now.
void path_status(App& app, const std::string& id, Path what, int kind, const std::string& value, bool overridden = false) {
    if (what == Path::engine) {
        setup::Engine e = setup::resolve(kind, value);
        if (e.source == BTS_ENGINE_SOURCE_BUNDLED) {
            ui::badge(tr("bundled", "自带"), ui::col::soft, ui::col::field);
            ImGui::SameLine();
            dim_text(ui::col::faint, e.build.empty() ? e.path : e.build);
            ui::tip(e.path.c_str());
        } else if (e.source == BTS_ENGINE_SOURCE_NONE) {
            dim_text(overridden ? ui::col::faint : ui::col::error,
                     std::string(tr("not set, and no bundled engine at ", "未设置，自带引擎也不在 ")) + e.bundled);
        } else {
            ui::mark(e.exists);
            ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
            dim_text(e.exists ? ui::col::ok : ui::col::error, e.exists ? tr("found", "存在") : tr("not found", "不存在"));
        }
        return;
    }
    if (value.empty()) return;  // the empty field says "not set" already
    if (what == Path::folder) {
        bool found = SDL_GetPathInfo(value.c_str(), nullptr);
        return dim_text(found ? ui::col::ok : ui::col::error, found ? tr("found", "存在") : tr("not found", "不存在"));
    }
    const setup::FolderCheck::Result* r = app.folder_checks[id].get(setup::absolute(value), kind);
    if (!r) return dim_text(ui::col::faint, tr("checking…", "正在检查…"));
    std::string bad;
    for (const setup::FolderCheck::Item& i : r->items)
        if (i.required && i.state != BTS_GAME_ITEM_OK) bad += (bad.empty() ? "" : ", ") + i.path;
    ui::mark(r->ok);
    ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
    if (r->ok) dim_text(ui::col::ok, tr("a Ballance game folder", "是 Ballance 游戏目录"));
    else dim_text(ui::col::error, r->error.empty() ? std::string(tr("missing or different: ", "缺少或不同：")) + bad : r->error);
}

// A path setting: the value in use when a command-line option overrides it (greyed, marked), the field with a Browse
// button, and below it what the path is (bundled engine, found, a game folder that passes the check, ...). A changed
// path is saved; the session's (every one but the render engine, whose Game View reopens by itself) takes effect
// when the user restarts the engines.
void path_setting(App& app, const std::string& key, Path what, int kind = 0) {
    const ImGuiStyle& st = ImGui::GetStyle();
    // Opened on this row (the shell's open_settings): scroll to it once and light it for two seconds.
    if (app.settings_row == key) {
        double now = double(SDL_GetTicksNS()) * 1e-9;
        if (app.settings_row_shown == 0) ImGui::SetScrollHereY(0.3f), app.settings_row_shown = now;
        if (now - app.settings_row_shown < 2.0) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ui::col::rgb(ui::col::warn_bg));
        else app.settings_row.clear();
    }
    const char* option = "";
    std::string given = what == Path::folder ? "" : override_of(app, key, &option);
    if (!given.empty()) {
        ui::badge(tr("given on the command line", "由命令行指定"), ui::col::soft, ui::col::field);
        ImGui::SameLine();
        dim_text(ui::col::faint, given);
        path_status(app, key + "#option", what, kind, given);
        char line[200];
        std::snprintf(line, sizeof line, tr("This run uses the value of %s. The setting below takes effect in a run started without it.",
                                            "本次运行使用 %s 的值。下面的设置在不带该选项启动时生效。"), option);
        ui::note(line);
    }
    std::string value = user_setting(key.c_str()), hint = tr("not set", "未设置");
    if (what == Path::engine && value.empty()) {
        setup::Engine e = setup::resolve(kind, "");
        if (e.source == BTS_ENGINE_SOURCE_BUNDLED) hint = e.path;
    }
    float browse = ImGui::CalcTextSize(tr("Browse…", "浏览…")).x + st.FramePadding.x * 2;
    auto apply = [&app, key](const std::string& p) {
        if (set_user_setting(app, key, p) && key != "engine.render") app.engine_settings_changed();
    };
    std::string text;
    if (text_field(key, value, ImGui::GetContentRegionAvail().x - browse - st.ItemSpacing.x, &text, hint.c_str())) apply(text);
    ImGui::SameLine();
    if (ImGui::Button((std::string(tr("Browse…", "浏览…")) + "##" + key).c_str())) {
        if (what != Path::engine) app.dialog_folder(apply);
        else app.dialog_open(App::Files::any, apply);
    }
    path_status(app, key, what, kind, value, !given.empty());  // an empty engine setting: the bundled engine instead
}

// The labels' column: 11.5 em, or 40 % of a narrow window (the labels wrap), at least 6 em.
float label_column() {
    const float em = ImGui::GetFontSize();
    return std::max(em * 6.0f, std::min(em * 11.5f, ImGui::GetContentRegionAvail().x * 0.4f));
}

void row_label(const char* text) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::dim));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
    ImGui::TableNextColumn();
}

// ---------------------------------------------------------------------------------------------------------------------

void project_tab(App& app) {
    heading(tr("Physics backend", "物理后端"));
    std::string backend = app.project_setting("backend");
    if (ImGui::RadioButton(tr("x87-soft (every platform)", "x87-soft（所有平台）"), backend != "phys2002"))
        app.set_project_setting("backend", "x87soft");
#if defined(_WIN32)
    if (ImGui::RadioButton(tr("2002 physics_RT.dll (Windows, x86 engine process)", "2002 physics_RT.dll（Windows，x86 引擎进程）"),
                           backend == "phys2002"))
        app.set_project_setting("backend", "phys2002");
#else
    ImGui::BeginDisabled();
    ImGui::RadioButton(tr("2002 physics_RT.dll (Windows only)", "2002 physics_RT.dll（仅 Windows）"), false);
    ImGui::EndDisabled();
#endif

    heading(tr("TAS frame rate for new frames", "新帧的 TAS 帧率"));
    double rate = std::atof(app.project_setting("default_rate").c_str());
    bool preset = false;
    for (int fps : ui::kRates) {
        char label[32];
        std::snprintf(label, sizeof label, "%d · %gx", fps, fps / 132.0);
        if (ui::toggle_button(label, rate == fps)) app.set_project_setting("default_rate", std::to_string(fps));
        preset = preset || rate == fps;
        ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
    }
    double custom = rate;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
    if (ImGui::InputDouble(tr("custom fps", "自定义 fps"), &custom, 0, 0, "%g", ImGuiInputTextFlags_EnterReturnsTrue) &&
        custom > 0) {
        char v[32];
        std::snprintf(v, sizeof v, "%g", custom);
        app.set_project_setting("default_rate", v);
    }
    if (!preset && rate > 0) ui::note(ui::rate_label(rate).c_str());
    ui::note(tr("Written into each frame's delta. Changes the trajectory. 264 fps = 2 frames per PSI; 66 fps = 2 PSIs "
                "per frame.",
                "写入每一帧的 delta，会改变轨迹。264 fps = 每 PSI 2 帧；66 fps = 每帧 2 个 PSI。"));

    heading(tr("Playback speed", "播放速度"));
    double speed = app.playback_speed();
    int index = 2;
    for (int i = 0; i < int(std::size(kSpeeds)); ++i)
        if (std::fabs(kSpeeds[i] - speed) < 1e-9) index = i;
    std::string speed_label = ui::speed_label(kSpeeds[index]);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("##speed", &index, 0, int(std::size(kSpeeds)) - 1, speed_label.c_str()))
        app.set_playback_speed(kSpeeds[index]);
    ui::note(tr("0.25x to unlimited, in game time. Never changes the result.", "0.25 倍到不限速，按游戏时间计。不会改变结果。"));

    heading(tr("Game View", "游戏画面"));
    if (ImGui::BeginTable("view", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, label_column());
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
        row_label(tr("Display rate", "显示速率"));
        auto rate_text = [](int r) {
            return r > 0 ? "≤ " + std::to_string(r) + tr(" pictures / s", " 张 / 秒") : std::string(tr("every picture", "每一张"));
        };
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##display", rate_text(app.display_rate()).c_str())) {
            for (int r : {30, 60, 120, 0})
                if (ImGui::Selectable(rate_text(r).c_str(), r == app.display_rate())) app.set_display_rate(r);
            ImGui::EndCombo();
        }
        ImGui::EndTable();
    }

    heading(tr("Ball-ball contact order", "球与球接触顺序"));
    bts_record_info cur = app.current();
    if (!cur.id) {
        ui::note(tr("Per record; select a record.", "按记录设置；请先选择记录。"));
    } else {
        std::string order = cur.ball_order;
        bool retail = order.rfind("retail:", 0) == 0;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
        if (ImGui::BeginCombo("##order", order.empty() || order == "ckid" ? "ckid (default)" : order.c_str())) {
            if (ImGui::Selectable("ckid (default)", order.empty() || order == "ckid"))
                app.edited(bts_record_set(app.project, cur.id, "ball_order", "ckid"), "ball order");
            if (ImGui::Selectable("retail:<seed>", retail) && !retail)
                app.edited(bts_record_set(app.project, cur.id, "ball_order", "retail:0"), "ball order");
            ImGui::EndCombo();
        }
        if (retail) {
            ImGui::SameLine();
            int seed = std::atoi(order.c_str() + 7);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.5f);
            if (ImGui::InputInt(tr("seed", "种子"), &seed, 1, 100, ImGuiInputTextFlags_EnterReturnsTrue))
                app.edited(bts_record_set(app.project, cur.id, "ball_order", ("retail:" + std::to_string(seed)).c_str()),
                          "ball order");
        }
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::dim), tr("for %s", "用于 %s"), cur.name);
        ui::note(tr("The order of ball-ball contact pairs. Changing it re-simulates the record (undoable).",
                    "球与球接触对的顺序。修改后会重新模拟该记录（可撤销）。"));
    }

    heading(tr("Route colour", "路线着色"));
    const bts_colour_rule* rules = nullptr;
    int32_t count = 0;
    bts_colour_rule_list(app.project, &rules, &count);
    std::vector<bts_colour_rule> list(rules, rules + count);
    std::vector<std::string> channels, palettes;
    for (const auto& r : list) channels.push_back(r.channel), palettes.push_back(r.palette);
    if (ImGui::BeginTable("rules", 5, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn(tr("Channel", "通道"));
        ImGui::TableSetupColumn(tr("Palette", "调色板"));
        ImGui::TableSetupColumn(tr("Min", "最小"));
        ImGui::TableSetupColumn(tr("Max", "最大"));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(int(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(channels[i].c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##pal", palettes[i].c_str())) {
                for (const char* p : kPalettes)
                    if (ImGui::Selectable(p, palettes[i] == p))
                        app.edited(bts_colour_rule_set(app.project, channels[i].c_str(), p, list[i].range_min,
                                                      list[i].range_max), "colour rule");
                ImGui::EndCombo();
            }
            // the range is kept per physics second and shown in the time unit
            const double unit = ui::in_time_unit(channels[i], 1.0);
            double lo = list[i].range_min * unit, hi = list[i].range_max * unit;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            bool edit = ImGui::InputDouble("##lo", &lo, 0, 0, "%g", ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            edit |= ImGui::InputDouble("##hi", &hi, 0, 0, "%g", ImGuiInputTextFlags_EnterReturnsTrue);
            if (edit)
                app.edited(bts_colour_rule_set(app.project, channels[i].c_str(), palettes[i].c_str(), lo / unit, hi / unit),
                           "colour rule");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) app.edited(bts_colour_rule_remove(app.project, channels[i].c_str()), "colour rule");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.5f);
    if (ImGui::BeginCombo("##add_rule", tr("Add a channel…", "添加通道…"))) {
        for (int32_t i = 0; i < bts_channel_count(); ++i) {
            bts_channel_info ci{};
            if (bts_channel_at(i, &ci) != BTS_OK) continue;
            if (ImGui::Selectable(ci.name)) app.edited(bts_colour_rule_set(app.project, ci.name, "viridis", 0, 0), "colour rule");
            if (*ci.description) ui::tip(ci.description);
        }
        ImGui::EndCombo();
    }
    ui::note(tr("Min = max: the range of the route.", "最小 = 最大：使用路线自身的范围。"));
}

// A tooltip for the item above, wrapped to a readable width.
void long_tip(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled) || !ImGui::BeginTooltip())
        return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// The snapshot rows of the user table: the switch, the interval and the memory (the user settings snapshots, seconds
// of game time or "off", and snapshot_memory_mb), and the files older versions left. The session reads them when it opens, so a change (the
// switch at once, a number when its field is left) takes effect when the user restarts the engines.
void snapshot_rows(App& app) {
    static double interval = 2.0;  // shown, and written when the switch goes on, while the setting is "off"
    const double kDefaultInterval = 2.0, kMinInterval = 0.5, kMaxInterval = 600;
    const int kDefaultMemory = 512, kMinMemory = 64, kMaxMemory = 1 << 16;
    const std::string value = user_setting("snapshots");
    const bool by_default = value.empty() || value == "on";  // unset or "on": on, every kDefaultInterval seconds
    char* end = nullptr;
    double secs = by_default ? kDefaultInterval : std::strtod(value.c_str(), &end);
    const bool on = by_default || (end && *end == 0 && secs > 0 && secs < 1e9);
    if (on) interval = secs;
    auto seconds_text = [](double s) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", s);
        return std::string(buf);
    };
    const float em = ImGui::GetFontSize(), field = em * 6;

    const char* switch_tip = tr("After an edit the simulation continues from a stored moment of the game near the edit "
                                "instead of replaying the record from its start. Uses memory. On by default. The 2002 DLL "
                                "backend does not keep snapshots.",
                                "修改输入后，从修改处附近保存的时刻继续模拟，不必从头重放整个记录。会占用内存。默认开启。"
                                "2002 DLL 后端不保存快照。");
    row_label(tr("Snapshots", "快照"));
    long_tip(switch_tip);
    bool want = on;
    if (ImGui::Checkbox(tr("On", "开启"), &want) && set_user_setting(app, "snapshots", want ? seconds_text(interval) : "off"))
        app.engine_settings_changed();
    long_tip(switch_tip);

    const char* interval_tip = tr("Game time between two snapshots. A shorter interval leaves less to simulate again after "
                                  "an edit and uses more memory. Default 2 s.",
                                  "两个快照之间的游戏时间。间隔越短，修改后需要重新模拟的越少，占用的内存越多。默认 2 秒。");
    row_label(tr("Snapshot interval", "快照间隔"));
    long_tip(interval_tip);
    ImGui::BeginDisabled(!on);
    float f = float(interval);
    ImGui::SetNextItemWidth(field);
    ImGui::InputFloat("##ss_interval", &f, 0, 0, "%g");
    long_tip(interval_tip);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        interval = std::isfinite(f) && f > 0 ? std::clamp(double(f), kMinInterval, kMaxInterval) : kDefaultInterval;
        if (on && set_user_setting(app, "snapshots", seconds_text(interval))) app.engine_settings_changed();
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("s of game time", "秒（游戏时间）"));
    ImGui::EndDisabled();

    const char* memory_tip = tr("How much snapshot data each engine may hold in memory (its process grows by somewhat "
                                "more). The Game View has an engine of its own. When it is full, snapshots are thinned out and stay spread over the whole "
                                "record. Snapshots go when their engine closes, so a record opened again plays from "
                                "its start once. Default 512 MB.",
                                "每个引擎的内存中最多保存多少快照数据（进程实际占用会更多一些）。游戏画面使用自己的引擎。用满后会抽掉一部分快照，留下的"
                                "仍分布在整个记录上。引擎关闭后快照随之消失，所以再次打开记录时会从头模拟一次。"
                                "默认 512 MB。");
    row_label(tr("Snapshot memory", "快照内存"));
    long_tip(memory_tip);
    ImGui::BeginDisabled(!on);
    int memory = std::atoi(user_setting("snapshot_memory_mb").c_str());
    if (memory <= 0) memory = kDefaultMemory;
    ImGui::SetNextItemWidth(field);
    ImGui::InputInt("##ss_memory", &memory, 0, 0);
    long_tip(memory_tip);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        memory = memory > 0 ? std::clamp(memory, kMinMemory, kMaxMemory) : kDefaultMemory;
        if (set_user_setting(app, "snapshot_memory_mb", memory == kDefaultMemory ? "" : std::to_string(memory)))
            app.engine_settings_changed();
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("MB in each engine", "MB（每个引擎）"));
    ImGui::EndDisabled();

    static bool measured = false;
    if (!measured) app.measure_old_snapshots(), measured = true;
    const char* old_tip = tr("Snapshot files that older versions of TAS Studio left on the disk. This version does not use "
                             "them; an older version makes them again when it needs them.",
                             "旧版本 TAS Studio 留在磁盘上的快照文件。这个版本不使用它们；旧版本需要时会重新生成。");
    row_label(tr("Old snapshot files", "旧快照文件"));
    long_tip(old_tip);
    ImGui::BeginDisabled(app.old_snapshot_size.empty());
    if (ImGui::Button(tr("Delete##old_snapshots", "删除##old_snapshots"))) app.delete_old_snapshots();
    long_tip(old_tip);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(app.old_snapshot_size.empty() ? tr("none", "无") : app.old_snapshot_size.c_str());
}

void user_tab(App& app) {
    // The setup state, and the wizard one click away.
    const App::Setup& su = app.setup();
    ui::mark(su.ready);
    ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
    if (su.ready) ImGui::TextColored(ui::col::vec(ui::col::ok), "%s", tr("Set up: the x87-soft backend can run.", "已设置：x87-soft 后端可以运行。"));
    else ImGui::TextColored(ui::col::vec(ui::col::error), "%s", tr("Not set up yet:", "尚未设置完成："));
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Setup wizard…", "设置向导…"))) app.wizard.open(app);
    if (!su.ready) ui::note(su.message.c_str());
    // A project on the 2002 backend: whether that one can run too.
    if (app.backend() == "phys2002") {
        const App::Setup& r = app.run_setup();
        ui::mark(r.ready);
        ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
        if (r.ready) ImGui::TextColored(ui::col::vec(ui::col::ok), "%s", tr("The 2002 DLL backend of this project can run.", "这个工程的 2002 DLL 后端可以运行。"));
        else ImGui::TextColored(ui::col::vec(ui::col::error), "%s", tr("The 2002 DLL backend of this project cannot run yet:", "这个工程的 2002 DLL 后端还不能运行："));
        if (!r.ready) ui::note(r.message.c_str());
    }
    // Changed settings the running engines did not read: nothing restarts until the user says so.
    if (win::engines_wait(app)) {
        ImGui::TextColored(ui::col::vec(ui::col::warn), "%s",
                           tr("Changed settings take effect when the engines restart; every record is then simulated again.",
                              "已修改的设置需要重启引擎才能生效；重启后会重新模拟所有记录。"));
        ImGui::SameLine();
        const bool restart = ImGui::SmallButton(tr("Restart engines", "重启引擎"));
        if (!app.engine_settings_problem().empty()) {
            ImGui::TextColored(ui::col::vec(ui::col::error), "%s",
                               tr("With these settings the engines will not start:", "按现在的设置，引擎将无法启动："));
            ui::note(app.engine_settings_problem().c_str());
        }
        if (restart) app.restart_session();
    }
    ImGui::Spacing();

    if (ImGui::BeginTable("user", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, label_column());
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        row_label(tr("Ballance game folder (x87-soft)", "Ballance 游戏目录（x87-soft）"));
        path_setting(app, "game_root.x87soft", Path::game_folder, BTS_ENGINE_KIND_X87SOFT);
        row_label(tr("Engine (x87-soft)", "引擎（x87-soft）"));
        path_setting(app, "engine.x87soft", Path::engine, BTS_ENGINE_KIND_X87SOFT);
        row_label(tr("Render engine (Game View)", "渲染引擎（游戏画面）"));
        path_setting(app, "engine.render", Path::engine, BTS_ENGINE_KIND_RENDER);
#if defined(_WIN32)
        row_label(tr("Ballance game folder (2002)", "Ballance 游戏目录（2002）"));
        path_setting(app, "game_root.phys2002", Path::game_folder, BTS_ENGINE_KIND_PHYS2002);
        row_label(tr("Engine (2002, x86)", "引擎（2002，x86）"));
        path_setting(app, "engine.phys2002", Path::engine, BTS_ENGINE_KIND_PHYS2002);
#endif
        row_label(tr("Engine processes", "引擎进程数"));
        static int held = -1;  // the slider's value while it is held: saved when it is let go, and only if it differs
        int pool = held >= 0 ? held : std::atoi(user_setting("pool_size").c_str());
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderInt("##pool", &pool, 0, 16, pool ? "%d" : tr("auto (cores - 2, at most 8)", "自动（核心数 - 2，最多 8）")))
            held = pool;
        if (held >= 0 && !ImGui::IsItemActive()) {
            if (set_user_setting(app, "pool_size", held ? std::to_string(held) : "")) app.engine_settings_changed();
            held = -1;
        }
        snapshot_rows(app);
        row_label(tr("Scratch folder", "临时目录"));
        path_setting(app, "scratch_dir", Path::folder);
        row_label(tr("Language", "语言"));
        if (ImGui::RadioButton("English", !app.chinese)) app.chinese = false, set_user_setting(app, "language", "en");
        ImGui::SameLine();
        if (ImGui::RadioButton(ui::cjk() ? "中文" : "Chinese", app.chinese)) app.chinese = true, set_user_setting(app, "language", "zh");
        row_label(tr("Time unit", "时间单位"));
        const char* unit_tip = tr("The second speeds, spins and accelerations are shown per, everywhere. The level runs "
                                  "the physics at twice the game's time, so per game second, as the game's own "
                                  "speedometer and the community's speedometer mods measure, a speed is twice the "
                                  "physics one and an acceleration four times (gravity 80 instead of 20). Never "
                                  "changes the result. Default: physics time.",
                                  "速度、转速和加速度按哪种秒显示，所有窗口都按这个设置。关卡让物理时间以游戏时间的两倍运行，"
                                  "所以按游戏秒计（游戏自带的速度计和社区的速度计 mod 都这样算），速度是按物理秒计的两倍，"
                                  "加速度是四倍（重力是 80 而不是 20）。不会改变结果。默认：物理时间。");
        if (ImGui::RadioButton(tr("Game time", "游戏时间"), ui::game_seconds()))
            ui::set_game_seconds(true), set_user_setting(app, "time_unit", "game");
        long_tip(unit_tip);
        ImGui::SameLine();
        if (ImGui::RadioButton(tr("Physics time", "物理时间"), !ui::game_seconds()))
            ui::set_game_seconds(false), set_user_setting(app, "time_unit", "physics");
        long_tip(unit_tip);
        row_label(tr("Interface scale", "界面缩放"));
        const char* scale_tip = tr("The size of the text and the controls, on top of the display's own scaling. Applied when "
                                   "the slider is let go. Default 100%.",
                                   "文字和控件的大小，在显示器自身缩放的基础上再调整。松开滑块后生效。默认 100%。");
        long_tip(scale_tip);
        const bool scaled = setup::scale_slider(app, -1);
        long_tip(scale_tip);
        if (scaled) set_user_setting(app, "ui.scale", setup::scale_setting(app.ui_scale));
        ImGui::EndTable();
    }
    ui::note(tr("A change of an engine, a game folder, the processes, the snapshots or the scratch folder takes effect "
                "when the engines restart. The engines never restart by themselves: after such a change a Restart "
                "engines button appears at the top of this page (also Simulate > Restart engines).",
                "修改引擎、游戏目录、进程数、快照或临时目录后，需要重启引擎才能生效。程序不会自行重启引擎："
                "修改后本页顶部会出现“重启引擎”按钮（也可以用“模拟”菜单的“重启引擎”）。"));

    heading(tr("Key bindings", "快捷键"));
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, label_column());
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("d", ImGuiTableColumnFlags_WidthFixed);
        // A binding is set by pressing it: a click on the row's button waits for the next key (with the modifiers held
        // at that moment); Esc or a click elsewhere leaves it as it was. While a row waits, the shell's shortcuts stand
        // back (App::capturing_key), so the key pressed is not also carried out.
        static std::string waiting;  // the action whose row waits for a key
        for (const shell::KeyAction& a : shell::key_actions()) {
            ImGui::PushID(a.id);
            row_label(tr(a.en, a.zh));
            std::string key = std::string("key.") + a.id;
            const ImGuiKeyChord chord = shell::key_chord(a.id);
            const bool waits = waiting == a.id;
            if (waits) ImGui::PushStyleColor(ImGuiCol_Button, ui::col::vec(ui::col::warn_bg));
            std::string label = waits ? tr("Press the key… (Esc cancels)", "请按下要用的键…（Esc 取消）")
                                      : chord ? ImGui::GetKeyChordName(chord) : tr("(none)", "（无）");
            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));  // reads like the fields above
            bool clicked = ImGui::Button((label + "###bind").c_str(), ImVec2(-1, 0));
            ImGui::PopStyleVar();
            bool hovered = ImGui::IsItemHovered();
            if (waits) ImGui::PopStyleColor();
            if (clicked) waiting = waits ? "" : a.id;
            if (waits && !clicked) {
                app.capturing_key = true;
                const ImGuiIO& io = ImGui::GetIO();
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || (ImGui::IsMouseClicked(0) && !hovered)) {
                    waiting.clear();
                } else {
                    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_GamepadStart; ++k) {
                        if (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper) continue;  // modifiers are not keys
                        if (!ImGui::IsKeyPressed(ImGuiKey(k), false)) continue;
                        ImGuiKeyChord c = k | (io.KeyCtrl ? ImGuiMod_Ctrl : 0) | (io.KeyShift ? ImGuiMod_Shift : 0) |
                                          (io.KeyAlt ? ImGuiMod_Alt : 0) | (io.KeySuper ? ImGuiMod_Super : 0);
                        set_user_setting(app, key, ImGui::GetKeyChordName(c));
                        waiting.clear();
                        break;
                    }
                }
            }
            // The same key on two actions: both rows say so (the first in the list would win).
            for (const shell::KeyAction& b : shell::key_actions())
                if (chord && std::strcmp(a.id, b.id) != 0 && shell::key_chord(b.id) == chord)
                    ImGui::TextColored(ui::col::vec(ui::col::warn), "%s%s", tr("Also bound to: ", "与此重复："), tr(b.en, b.zh));
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(user_setting(key.c_str()).empty());
            if (ImGui::SmallButton(tr("default", "默认"))) set_user_setting(app, key, "");
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ui::note(tr("Click a key, then press the one you want, with Ctrl, Shift or Alt held if you like. Esc cancels.",
                "点击按键框，再按下想用的键，可以同时按住 Ctrl、Shift 或 Alt。Esc 取消。"));

    ImGui::Spacing();
    ImGui::TextColored(ui::col::vec(ui::col::faint), "%s %s", tr("Settings file:", "设置文件："), bts_settings_path());
    if (ImGui::Button(tr("Clear settings and restart…", "清除设置并重启…"))) app.clear_asked = true;
    ui::tip(tr("Deletes the settings and the window layout and starts the Studio again, as at its first start. "
               "It asks first.",
               "删除设置和窗口布局，然后重新启动本软件，和第一次启动时一样。会先询问。"));
}

// The original game: the game copy and the mod (the settings retail.copy and retail.mod), the copy check item by item,
// the mod's install and removal with the plan first, and playback in the original game (docs/gui.md, "Setting up the
// original game"). Nothing here starts the game but the Play button, which hands the Game View the original game.
void original_game_tab(App& app) {
#if !defined(_WIN32)
    (void)app;
    setup::windows_only_text();
#else
    setup::game_copy_text();
    ImGui::Spacing();
    const std::string copy = user_setting("retail.copy"), mod = user_setting("retail.mod");
    if (ImGui::BeginTable("original", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, label_column());
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        const ImGuiStyle& st = ImGui::GetStyle();
        const float browse = ImGui::CalcTextSize(tr("Browse…", "浏览…")).x + st.FramePadding.x * 2;
        // A change takes effect at once: the Game View opens the game with the new copy or mod by itself.
        auto row = [&](const char* label, const char* key, const std::string& value, const std::string& hint, bool folder) {
            row_label(label);
            std::string text;
            if (text_field(key, value, ImGui::GetContentRegionAvail().x - browse - st.ItemSpacing.x, &text, hint.c_str()))
                set_user_setting(app, key, text.empty() ? "" : setup::absolute(text));
            ImGui::SameLine();
            if (ImGui::Button((std::string(tr("Browse…", "浏览…")) + "##" + key).c_str())) {
                auto apply = [&app, k = std::string(key)](const std::string& p) { set_user_setting(app, k, p); };
                if (folder) app.dialog_folder(apply);
                else app.dialog_open(App::Files::any, apply);
            }
        };
        row(tr("Game copy", "原版游戏目录"), "retail.copy", copy, tr("not set", "未设置"), true);
        // Empty: the field shows the bundled mod greyed, if there is one (resolved once, as the line below reads it).
        std::string hint = tr("not set: BTStudioIO.bmodp", "未设置：BTStudioIO.bmodp");
        if (mod.empty())
            if (const setup::Engine& m = app.game_copy.resolved_mod(""); m.source == BTS_ENGINE_SOURCE_BUNDLED) hint = m.path;
        row(tr("Mod file", "模组文件"), "retail.mod", mod, hint, false);
        ImGui::EndTable();
    }
    ui::note(tr("An empty mod file means BTStudioIO.bmodp beside the Studio's program, if it is there.",
                "模组文件留空表示使用本软件程序旁边的 BTStudioIO.bmodp（如果有）。"));
    ImGui::Spacing();
    setup::game_copy_view(app, app.game_copy, copy, mod);

    heading(tr("Play", "播放"));
    const bool record = app.current().id != 0;
    ImGui::BeginDisabled(!record);
    if (ImGui::Button(tr("Play in the original game", "在原版游戏中播放"))) {
        app.set_original_game(true);
        shell::open_window(app, "game_view");
    }
    ImGui::EndDisabled();
    if (!record) ui::tip(tr("Open or import a record first.", "请先打开或导入一个记录。"));
    ImGui::SameLine();
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s",
                       app.original_game() ? tr("The Game View shows the original game.", "游戏画面正在显示原版游戏。")
                                           : tr("The Game View shows the headless render.", "游戏画面正在显示无头渲染。"));
    ui::note(tr("The game runs hidden and muted and plays the current record up to the playhead; the Game View shows its "
                "own pictures. Edits ahead of the game apply as it plays. An edit of frames it has already played, or a "
                "step back past its kept pictures, starts a new game, which catches up to the playhead without drawing "
                "(a few seconds).",
                "游戏隐藏、静音运行，把当前记录播放到播放头；游戏画面显示游戏自己的画面。在游戏前方的修改会在播放中生效。"
                "修改游戏已玩过的帧，或退回到保留的画面之外，会开始新的一局，它不绘制画面地追赶到播放头（几秒钟）。"));
#endif
}

}  // namespace

void win::settings(App& app) {
    // The User tab (the paths) on the first opening in a run and when asked for a row; else the tab last chosen.
    bool to_user = !app.settings_seen || (!app.settings_row.empty() && app.settings_row_shown == 0);
    app.settings_seen = true;
    if (!ImGui::BeginTabBar("settings_tabs")) return;
    if (ImGui::BeginTabItem(tr("Project", "工程"))) {
        if (ImGui::BeginChild("project")) project_tab(app);
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("User", "用户"), nullptr, to_user ? ImGuiTabItemFlags_SetSelected : 0)) {
        if (ImGui::BeginChild("user")) user_tab(app);
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("Original game", "原版游戏"))) {
        if (ImGui::BeginChild("original")) {
            ImGui::PushTextWrapPos(0.0f);
            original_game_tab(app);
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}
