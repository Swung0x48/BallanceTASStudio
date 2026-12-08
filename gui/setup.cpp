#include "setup.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>

using ui::tr;

namespace setup {
namespace {

double now_s() { return double(SDL_GetTicksNS()) * 1e-9; }

std::string user_setting(const char* key) {
    const char* v = nullptr;
    return bts_settings_get(key, &v) == BTS_OK && v ? v : "";
}

// ImGui text input on a std::string (as imgui_stdlib does): the buffer grows with the text.
int grow(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(d->UserData);
        s->resize(size_t(d->BufTextLen));
        d->Buf = s->data();
    }
    return 0;
}

// A path field with a Browse button (a native folder or file dialog). Enter in the field returns true.
bool path_field(App& app, const char* id, std::string& value, bool folder, bool focus) {
    const ImGuiStyle& st = ImGui::GetStyle();
    std::string browse = std::string(tr("Browse…", "浏览…")) + "##" + id;
    float bw = ImGui::CalcTextSize(tr("Browse…", "浏览…")).x + st.FramePadding.x * 2;
    if (focus) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - bw - st.ItemSpacing.x);
    bool enter = ImGui::InputTextWithHint((std::string("##") + id).c_str(), folder ? tr("a folder", "一个目录") : tr("a file", "一个文件"),
                                          value.data(), value.capacity() + 1,
                                          ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_EnterReturnsTrue, grow, &value);
    ImGui::SameLine();
    if (ImGui::Button(browse.c_str())) {
        // The dialog's answer comes in a later App::poll(); the wizard (in App) outlives it.
        auto apply = [&value](const std::string& p) { value = p; };
        if (folder) app.dialog_folder(apply);
        else app.dialog_open(App::Files::any, apply);
    }
    return enter;
}

void text(const char* t) { ImGui::TextWrapped("%s", t); }

void heading(const char* t) {
    ImGui::Spacing();
    ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", t);
}

// A tick or a cross, then the text wrapped beside it.
void check_line(bool ok, const std::string& t, uint32_t colour = ui::col::text) {
    ui::mark(ok);
    ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(colour));
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
}

const char* kind_name(int kind) {
    switch (kind) {
        case BTS_ENGINE_KIND_X87SOFT: return tr("x87-soft engine", "x87-soft 引擎");
        case BTS_ENGINE_KIND_PHYS2002: return tr("2002 physics engine (x86)", "2002 物理引擎（x86）");
        default: return tr("Render engine (Game View)", "渲染引擎（游戏画面）");
    }
}

// Where an engine comes from, in a few words. picked: the user chose it on the Engines page (the core sees it as an
// explicit path, like a command-line option).
std::string engine_line(const Engine& e, bool picked = false) {
    if (picked) return std::string(tr("chosen here: ", "在此选择：")) + e.path;
    switch (e.source) {
        case BTS_ENGINE_SOURCE_BUNDLED:
            return std::string(tr("bundled", "自带")) + (e.build.empty() ? "" : " · " + e.build);
        case BTS_ENGINE_SOURCE_SETTING: return std::string(tr("from the settings: ", "来自设置：")) + e.path;
        case BTS_ENGINE_SOURCE_OPTION: return std::string(tr("given on the command line: ", "由命令行指定：")) + e.path;
        default: return tr("none", "无");
    }
}

// The amber primary button (Next, Finish); disabled ones look like any disabled button.
bool primary(const char* label, bool enabled, float width) {
    ImGui::BeginDisabled(!enabled);
    if (enabled) {
        ImGui::PushStyleColor(ImGuiCol_Button, ui::col::vec(ui::col::accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::col::vec(0xf0b848));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::col::vec(0xc88a20));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::on_accent));
    }
    bool pressed = ImGui::Button(label, ImVec2(width, 0));
    if (enabled) ImGui::PopStyleColor(4);
    ImGui::EndDisabled();
    return pressed;
}

const FolderCheck::Item* find(const FolderCheck::Result* r, const char* id) {
    if (r)
        for (const FolderCheck::Item& i : r->items)
            if (i.id == id) return &i;
    return nullptr;
}

FolderCheck::Result run_check(std::string root, int kind) {
    FolderCheck::Result r;
    r.root = root;
    r.kind = kind;
    const bts_game_item* items = nullptr;
    int32_t n = 0, ok = 0;
    if (bts_game_check(root.c_str(), kind, &items, &n, &ok) != BTS_OK) {
        r.error = bts_last_error();
        return r;
    }
    r.ok = ok != 0;
    for (int32_t i = 0; i < n; ++i)
        r.items.push_back({items[i].id, items[i].path, items[i].detail, items[i].required != 0, items[i].state});
    return r;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------

std::string absolute(const std::string& path) {
    if (path.empty()) return path;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::absolute(fs::path(std::u8string(path.begin(), path.end())), ec);
    if (ec) return path;
    std::u8string u = p.lexically_normal().generic_u8string();
    std::string s(u.begin(), u.end());
    if (s.size() > 1 && s.back() == '/' && s[s.size() - 2] != ':') s.pop_back();
    return s;
}

Engine resolve(int kind, const std::string& explicit_path) {
    bts_engine_info i{};
    i.struct_size = sizeof i;
    Engine e;
    if (bts_engine_resolve(kind, explicit_path.empty() ? nullptr : explicit_path.c_str(), &i) != BTS_OK) return e;
    // The strings are the core's thread-local ones: copied before the next call.
    e.source = i.source;
    e.exists = i.exists != 0;
    e.path = i.path ? i.path : "";
    e.setting = i.setting ? i.setting : "";
    e.bundled = i.bundled_path ? i.bundled_path : "";
    e.build = i.build_id ? i.build_id : "";
    return e;
}

const FolderCheck::Result* FolderCheck::get(const std::string& root, int kind) {
    if (job_.valid() && job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        last_ = job_.get();
        have_ = true;
    }
    if (root.empty()) {
        none_ = Result{};
        none_.kind = kind;
        return &none_;
    }
    if (have_ && last_.root == root && last_.kind == kind) return &last_;
    if (!job_.valid()) job_ = std::async(std::launch::async, run_check, root, kind);
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------

Probe::~Probe() {
    if (!probe_) return;
    bts_probe_cancel(probe_);
    bts_probe_close(probe_);
}

void Probe::start(int kind, const std::string& engine, const std::string& root) {
    kind_ = kind;
    engine_ = engine;
    root_ = root;
    r_ = Result{};
    r_.state = BTS_PROBE_RUNNING;
    started_ = now_s();
    pending_ = true;
    if (probe_) bts_probe_cancel(probe_);  // the next polls close it, then start this one
    else launch();
}

void Probe::launch() {
    pending_ = false;
    bts_probe_options o{};
    o.struct_size = sizeof o;
    o.kind = kind_;
    o.engine_path = engine_.empty() ? nullptr : engine_.c_str();
    o.game_root = root_.c_str();
    if (bts_probe_start(&o, &probe_) != BTS_OK) {
        probe_ = nullptr;
        r_.state = BTS_PROBE_FAILED;
        r_.error = bts_last_error();
    }
}

void Probe::stop() {
    pending_ = false;
    if (probe_) bts_probe_cancel(probe_);
    r_ = Result{};
}

void Probe::poll() {
    if (probe_) {
        bts_probe_result r{};
        r.struct_size = sizeof r;
        bool got = bts_probe_poll(probe_, &r) == BTS_OK;
        // A probe being replaced or stopped keeps its answer to itself.
        if (got && !pending_ && r_.state != -1) {
            r_.state = r.state;
            r_.engine = r.engine_path ? r.engine_path : "";
            r_.build = r.engine_build ? r.engine_build : "";
            r_.error = r.error ? r.error : "";
            r_.log_tail = r.log_tail ? r.log_tail : "";
            r_.load_ms = r.load_ms;
            r_.total_ms = r.total_ms;
        }
        if (!got || r.state != BTS_PROBE_RUNNING) {
            bts_probe_close(probe_);
            probe_ = nullptr;
        }
    }
    if (!probe_ && pending_) launch();
}

// ---------------------------------------------------------------------------------------------------------------------

std::string Wizard::engine_for(App& app, int kind) const {
    if (!pick_[kind].empty()) return absolute(pick_[kind]);
    if (kind == BTS_ENGINE_KIND_RENDER) return app.options().render_engine;
    // --engine is the engine of the backend the run started with.
    return app.engine_override(kind == BTS_ENGINE_KIND_X87SOFT ? "x87soft" : "phys2002");
}

void Wizard::open(App& app, std::function<void()> then) {
    if (open_) return;
    open_ = entered_ = true;
    page_ = 0;
    then_ = std::move(then);
    root_ = user_setting("game_root.x87soft");
    if (root_.empty()) root_ = app.game_root_override("x87soft");
    root2002_ = user_setting("game_root.phys2002");
    other2002_ = !root2002_.empty() && absolute(root2002_) != absolute(root_);
    use2002_ = touched2002_ = false;
    for (int k = 0; k < 3; ++k) {
        pick_[k].clear();
        probes_[k].stop();
        probed_[k] = false;
    }
    pages_ = {Page::language, Page::game};
    if (!resolve(BTS_ENGINE_KIND_X87SOFT, engine_for(app, BTS_ENGINE_KIND_X87SOFT)).exists ||
        !resolve(BTS_ENGINE_KIND_RENDER, engine_for(app, BTS_ENGINE_KIND_RENDER)).exists)
        pages_.push_back(Page::engines);
#if defined(_WIN32)
    if (resolve(BTS_ENGINE_KIND_PHYS2002, engine_for(app, BTS_ENGINE_KIND_PHYS2002)).exists) pages_.push_back(Page::phys2002);
#endif
    pages_.push_back(Page::check);
}

bool Wizard::busy() const {
    bool b = check_.busy() || check2002_.busy();
    for (const Probe& p : probes_) b = b || p.busy();
    return b;
}

bool Wizard::can_go_on(App& app) {
    switch (pages_[page_]) {
        case Page::language: return true;
        case Page::game: {
            const FolderCheck::Result* r = check_.get(absolute(root_), BTS_ENGINE_KIND_X87SOFT);
            return r && r->ok;
        }
        case Page::engines: return resolve(BTS_ENGINE_KIND_X87SOFT, engine_for(app, BTS_ENGINE_KIND_X87SOFT)).exists;
        case Page::phys2002: {
            // Not before the check has answered: its answer sets the default of the checkbox.
            const FolderCheck::Result* r = check2002_.get(absolute(other2002_ ? root2002_ : root_), BTS_ENGINE_KIND_PHYS2002);
            return r && (!use2002_ || r->ok);
        }
        // The 2002 probe, when there is one, has ended too: Finish writes the 2002 folder only if it passed.
        case Page::check:
            return probes_[BTS_ENGINE_KIND_X87SOFT].result().state == BTS_PROBE_OK &&
                   !(probed_[BTS_ENGINE_KIND_PHYS2002] && probes_[BTS_ENGINE_KIND_PHYS2002].result().state == BTS_PROBE_RUNNING);
    }
    return false;
}

void Wizard::go(App& app, int step) {
    if (pages_[page_] == Page::check)
        for (Probe& p : probes_) p.stop();
    page_ = size_t(std::clamp<int>(int(page_) + step, 0, int(pages_.size()) - 1));
    entered_ = true;
    if (pages_[page_] == Page::check) start_probes(app);
}

void Wizard::start_probes(App& app) {
    std::string root = absolute(root_);
    for (int k = 0; k < 3; ++k) probed_[k] = false;
    probed_[BTS_ENGINE_KIND_X87SOFT] = true;
    probes_[BTS_ENGINE_KIND_X87SOFT].start(BTS_ENGINE_KIND_X87SOFT, engine_for(app, BTS_ENGINE_KIND_X87SOFT), root);
    if (resolve(BTS_ENGINE_KIND_RENDER, engine_for(app, BTS_ENGINE_KIND_RENDER)).exists) {
        probed_[BTS_ENGINE_KIND_RENDER] = true;
        probes_[BTS_ENGINE_KIND_RENDER].start(BTS_ENGINE_KIND_RENDER, engine_for(app, BTS_ENGINE_KIND_RENDER), root);
    }
    if (use2002_ && std::find(pages_.begin(), pages_.end(), Page::phys2002) != pages_.end()) {
        probed_[BTS_ENGINE_KIND_PHYS2002] = true;
        probes_[BTS_ENGINE_KIND_PHYS2002].start(BTS_ENGINE_KIND_PHYS2002, engine_for(app, BTS_ENGINE_KIND_PHYS2002),
                                                absolute(other2002_ ? root2002_ : root_));
    }
}

void Wizard::close(App& app) {
    open_ = false;
    for (Probe& p : probes_) p.stop();
    app.refresh_setup();
    if (then_) {
        auto then = std::move(then_);
        then_ = nullptr;
        then();
    }
}

void Wizard::finish(App& app) {
    // Only what the user chose: an engine path only when one was picked because none resolved; never the bundled one.
    auto set = [&app](const char* key, const std::string& value) { app.check(bts_settings_set(key, value.c_str()), key); };
    set("language", app.chinese ? "zh" : "en");
    set("game_root.x87soft", absolute(root_));
    // The 2002 folder only when its probe passed: a folder that failed would make every 2002 run fail.
    if (probed_[BTS_ENGINE_KIND_PHYS2002] && probes_[BTS_ENGINE_KIND_PHYS2002].result().state == BTS_PROBE_OK)
        set("game_root.phys2002", absolute(other2002_ ? root2002_ : root_));
    for (int k : {BTS_ENGINE_KIND_X87SOFT, BTS_ENGINE_KIND_RENDER})
        if (!pick_[k].empty()) set(k == BTS_ENGINE_KIND_X87SOFT ? "engine.x87soft" : "engine.render", absolute(pick_[k]));
    app.check(bts_settings_save(), "save settings");
    // The values written replace the command-line options that would otherwise still override them in this run.
    app.drop_overrides(!pick_[BTS_ENGINE_KIND_X87SOFT].empty(), true, !pick_[BTS_ENGINE_KIND_RENDER].empty());
    app.log_line(1, tr("setup finished: settings saved", "设置完成：已保存设置"));
    app.restart_session();
    close(app);
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing

namespace {

const char* page_name(int page) {
    static const char* const en[] = {"Language", "Ballance game folder", "Engines", "2002 physics", "Check"};
    static const char* const zh[] = {"语言", "Ballance 游戏目录", "引擎", "2002 物理", "检查"};
    return tr(en[page], zh[page]);
}

}  // namespace

void Wizard::steps() {
    float em = ImGui::GetFontSize();
    for (size_t i = 0; i < pages_.size(); ++i) {
        if (i) ImGui::SameLine(0, em * 0.6f);
        char t[96];
        std::snprintf(t, sizeof t, "%zu  %s", i + 1, page_name(int(pages_[i])));
        uint32_t c = i == page_ ? ui::col::accent : i < page_ ? ui::col::soft : ui::col::faint;
        ImGui::TextColored(ui::col::vec(c), "%s", t);
        if (i + 1 < pages_.size()) {
            ImGui::SameLine(0, em * 0.6f);
            ImGui::TextColored(ui::col::vec(ui::col::faint), "›");
        }
    }
}

void Wizard::page_language(App& app) {
    text(tr("Welcome to Ballance TAS Studio. These few steps set up what it needs before it can simulate a record: your "
            "own Ballance game folder and the engines. Nothing is saved until Finish.",
            "欢迎使用 Ballance TAS Studio。下面几步会设置模拟记录之前必需的内容：你自己的 Ballance 游戏目录和引擎。"
            "点“完成”之前不会保存任何设置。"));
    heading(tr("Language", "语言"));
    if (ui::toggle_button("English", !app.chinese)) app.chinese = false;
    ImGui::SameLine();
    // "中文" needs the CJK font, which loads only once Chinese is chosen (between frames).
    if (ui::toggle_button(ui::cjk() ? "中文" : "Chinese", app.chinese)) app.chinese = true;
    ui::note(tr("The language can be changed later in View → Language and in Settings.",
                "以后可以在 视图 → 语言 或设置中更改语言。"));
}

void Wizard::page_game(App& app) {
    text(tr("Ballance TAS Studio simulates records with the game's own files, so it needs your own copy of Ballance: no "
            "game file comes with it. Choose the folder that holds base.cmo, Database.tdb and the 3D Entities folder. "
            "The software reads these files; it does not change them.",
            "Ballance TAS Studio 用游戏自己的文件模拟记录，所以需要你自己的 Ballance：本软件不附带任何游戏文件。"
            "请选择包含 base.cmo、Database.tdb 和 3D Entities 目录的文件夹。本软件只读取这些文件，不会修改它们。"));
    heading(tr("Ballance game folder", "Ballance 游戏目录"));
    if (path_field(app, "wiz_root", root_, true, entered_) && can_go_on(app)) go(app, 1);
    std::string root = absolute(root_);
    const FolderCheck::Result* r = check_.get(root, BTS_ENGINE_KIND_X87SOFT);
    ImGui::Spacing();
    if (root.empty()) return ui::note(tr("Type the folder, or choose it with Browse.", "输入目录，或用“浏览”选择。"));
    if (!r) return ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Checking the folder…", "正在检查目录…"));
    if (!r->error.empty()) return check_line(false, r->error, ui::col::error);
    int bad = 0;
    for (const FolderCheck::Item& i : r->items) bad += i.required && i.state != BTS_GAME_ITEM_OK;
    char head[160];
    if (r->ok) std::snprintf(head, sizeof head, "%s", tr("This is a Ballance game folder.", "这是一个 Ballance 游戏目录。"));
    else std::snprintf(head, sizeof head, tr("This folder cannot be used: required files are missing (%d).",
                                             "这个目录不能使用：缺少必需的文件（%d 个）。"), bad);
    check_line(r->ok, head, r->ok ? ui::col::ok : ui::col::error);
    ImGui::Spacing();
    // The required items in two columns, so they fit at 1280 x 800.
    if (ImGui::BeginTable("items", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (const FolderCheck::Item& i : r->items) {
            if (!i.required) continue;
            ImGui::TableNextColumn();
            ui::mark(i.state == BTS_GAME_ITEM_OK);
            ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
            ImGui::TextColored(ui::col::vec(i.state == BTS_GAME_ITEM_OK ? ui::col::soft : ui::col::error), "%s", i.path.c_str());
            if (!i.detail.empty()) ui::tip(i.detail.c_str());
        }
        ImGui::EndTable();
    }
    // The optional items in a line or two: needed by one level only, or by no run.
    int levels = 0, levels_ok = 0;
    std::string other;
    for (const FolderCheck::Item& i : r->items) {
        if (i.required) continue;
        if (i.id.rfind("level_", 0) == 0) ++levels, levels_ok += i.state == BTS_GAME_ITEM_OK;
        if (i.state == BTS_GAME_ITEM_OK) continue;
        other += (other.empty() ? "" : ", ") + i.path +
                 (i.state == BTS_GAME_ITEM_WRONG_HASH ? tr(" (not the retail file)", "（不是原版文件）") : "");
    }
    char line[160];
    std::snprintf(line, sizeof line, tr("Level files that are the retail ones: %d of %d.", "与原版相同的关卡文件：%d / %d。"),
                  levels_ok, levels);
    ImGui::Spacing();
    ui::note(line);
    if (!other.empty())
        ui::note((std::string(tr("Missing or different (only some runs need them): ", "缺少或不同（只有部分运行需要）：")) + other).c_str());
}

void Wizard::page_engines(App& app) {
    text(tr("The engines run the simulation. A package of Ballance TAS Studio carries them in its engine folder, beside "
            "the program; here at least one was not found. Choose the engine file yourself.",
            "引擎负责运行模拟。Ballance TAS Studio 的发行包把引擎放在程序旁边的 engine 目录里；这里至少有一个引擎没有找到。"
            "请自己选择引擎文件。"));
    for (int kind : {BTS_ENGINE_KIND_X87SOFT, BTS_ENGINE_KIND_RENDER}) {
        ImGui::PushID(kind);
        Engine e = resolve(kind, engine_for(app, kind));
        heading(kind_name(kind));
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", kind == BTS_ENGINE_KIND_X87SOFT ? tr("required", "必需") : tr("optional", "可选"));
        if (kind == BTS_ENGINE_KIND_RENDER)
            ui::note(tr("Without it the Game View has no picture; everything else works.", "没有它，游戏画面没有图像；其他功能照常。"));
        if (e.exists && pick_[kind].empty()) {
            check_line(true, engine_line(e));
            ImGui::PopID();
            continue;
        }
        if (pick_[kind].empty()) {
            std::string why;
            if (e.source == BTS_ENGINE_SOURCE_NONE)
                why = std::string(tr("Not found. The bundled engine was looked for at ", "没有找到。自带引擎的位置应为 ")) + e.bundled;
            else if (e.source == BTS_ENGINE_SOURCE_SETTING)
                why = std::string(tr("The setting ", "设置 ")) + e.setting + tr(" names a file that is not there: ", " 指向的文件不存在：") + e.path;
            else why = std::string(tr("The command line names a file that is not there: ", "命令行指定的文件不存在：")) + e.path;
            check_line(false, why, ui::col::dim);
        }
        path_field(app, "wiz_engine", pick_[kind], false, entered_ && kind == BTS_ENGINE_KIND_X87SOFT);
        if (!pick_[kind].empty())
            check_line(e.exists, e.exists ? std::string(tr("found", "存在")) : std::string(tr("not found: ", "不存在：")) + e.path,
                       e.exists ? ui::col::soft : ui::col::error);
        ImGui::PopID();
    }
}

void Wizard::page_phys2002(App& app) {
    text(tr("The 2002 backend runs the game's original physics, the physics_RT.dll of 2002, in an x86 engine process "
            "(Windows only). It is optional: the x87-soft backend runs every record.",
            "2002 后端在 x86 引擎进程中运行游戏原本的物理，即 2002 年的 physics_RT.dll（仅 Windows）。它是可选的："
            "x87-soft 后端可以运行所有记录。"));
    Engine e = resolve(BTS_ENGINE_KIND_PHYS2002, engine_for(app, BTS_ENGINE_KIND_PHYS2002));
    ImGui::TextColored(ui::col::vec(ui::col::dim), "%s: %s", kind_name(BTS_ENGINE_KIND_PHYS2002), engine_line(e).c_str());
    std::string folder = absolute(other2002_ ? root2002_ : root_);
    const FolderCheck::Result* r = check2002_.get(folder, BTS_ENGINE_KIND_PHYS2002);
    if (r && !touched2002_) use2002_ = r->ok;  // on by default only when the folder passes
    ImGui::Spacing();
    if (ImGui::Checkbox(tr("Also set up the 2002 physics backend", "同时设置 2002 物理后端"), &use2002_)) touched2002_ = true;
    ImGui::BeginDisabled(!use2002_);
    ImGui::Indent();
    if (ImGui::RadioButton(tr("The same Ballance game folder", "使用同一个 Ballance 游戏目录"), !other2002_)) other2002_ = false;
    if (ImGui::RadioButton(tr("Another folder:", "另一个目录："), other2002_)) {
        other2002_ = true;
        if (root2002_.empty()) root2002_ = root_;
    }
    if (other2002_) path_field(app, "wiz_root2002", root2002_, true, false);
    ImGui::Unindent();
    ImGui::Spacing();
    if (!r) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Checking the folder…", "正在检查目录…"));
    } else if (!r->error.empty()) {
        check_line(false, r->error, ui::col::error);
    } else {
        // physics_RT.dll first: the backend is only the game's physics when it is the 2002 file itself.
        const FolderCheck::Item* dll = find(r, "physics_rt_dll");
        const FolderCheck::Item* vx = find(r, "vxmath_dll");
        if (dll) {
            if (dll->state == BTS_GAME_ITEM_OK)
                check_line(true, std::string(dll->path) + tr(" is the original 2002 file (its sha256 matches).",
                                                             " 是 2002 年的原版文件（sha256 一致）。"));
            else if (dll->state == BTS_GAME_ITEM_WRONG_HASH)
                check_line(false, std::string(dll->path) + tr(" is not the original 2002 file: ", " 不是 2002 年的原版文件：") +
                                      dll->detail, ui::col::error);
            else check_line(false, std::string(dll->path) + tr(" was not found.", " 没有找到。"), ui::col::error);
        }
        if (vx) {
            if (vx->state == BTS_GAME_ITEM_OK) check_line(true, vx->path + tr(" is the retail file.", " 是原版文件。"));
            else if (vx->state == BTS_GAME_ITEM_WRONG_HASH)
                check_line(false, vx->path + tr(" is not the retail file: ", " 不是原版文件：") + vx->detail, ui::col::error);
            else check_line(false, vx->path + tr(" was not found.", " 没有找到。"), ui::col::error);
        }
        std::string missing;
        for (const FolderCheck::Item& i : r->items)
            if (i.required && i.state != BTS_GAME_ITEM_OK && &i != dll && &i != vx) missing += (missing.empty() ? "" : ", ") + i.path;
        if (!missing.empty()) check_line(false, tr("Also missing: ", "还缺少：") + missing, ui::col::error);
    }
    ImGui::EndDisabled();
}

void Wizard::page_check(App& app) {
    text(tr("Each engine is now started with your game folder and loads level 1, to see that it really runs.",
            "现在用你的游戏目录启动每个引擎并载入第 1 关，确认它确实能运行。"));
    for (int kind : {BTS_ENGINE_KIND_X87SOFT, BTS_ENGINE_KIND_RENDER, BTS_ENGINE_KIND_PHYS2002}) {
        if (!probed_[kind] && kind == BTS_ENGINE_KIND_PHYS2002) continue;
        Engine e = resolve(kind, engine_for(app, kind));
        heading(kind_name(kind));
        if (!probed_[kind]) {
            check_line(false, tr("No render engine: the Game View will have no picture.", "没有渲染引擎：游戏画面将没有图像。"),
                       ui::col::dim);
            continue;
        }
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", engine_line(e, !pick_[kind].empty()).c_str());
        const Probe::Result& r = probes_[kind].result();
        char t[256];
        switch (r.state) {
            case BTS_PROBE_OK:
                std::snprintf(t, sizeof t, tr("Ready: level 1 loaded in %.2f s · build %s", "就绪：第 1 关载入用时 %.2f 秒 · 版本 %s"),
                              r.load_ms / 1000.0, r.build.c_str());
                check_line(true, t, ui::col::ok);
                break;
            case BTS_PROBE_FAILED:
                check_line(false, r.error, ui::col::error);
                if (!r.log_tail.empty()) {
                    ui::push_mono();
                    ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::dim));
                    ImGui::TextWrapped("%s", r.log_tail.c_str());
                    ImGui::PopStyleColor();
                    ui::pop_font();
                }
                ui::note(kind == BTS_ENGINE_KIND_RENDER
                             ? tr("The Game View will have no picture until this works. Go Back to check the folder, or "
                                  "choose the render engine in Settings later.",
                                  "在这里成功之前，游戏画面没有图像。可以返回检查目录，或以后在设置中选择渲染引擎。")
                             : tr("Go Back to choose another folder or engine, then check again.",
                                  "请返回选择其他目录或引擎，然后重新检查。"));
                break;
            case BTS_PROBE_CANCELLED: ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Stopped.", "已停止。")); break;
            default:
                std::snprintf(t, sizeof t, tr("Loading level 1… %.1f s", "正在载入第 1 关… %.1f 秒"), now_s() - probes_[kind].started());
                ImGui::TextColored(ui::col::vec(ui::col::accent), "%s", t);
                break;
        }
    }
    ImGui::Spacing();
    bool running = false;
    for (const Probe& p : probes_) running = running || p.busy();
    ImGui::BeginDisabled(running);
    if (ImGui::Button(tr("Check again", "重新检查"))) start_probes(app);
    ImGui::EndDisabled();
    ImGui::Spacing();
    int x87 = probes_[BTS_ENGINE_KIND_X87SOFT].result().state;
    if (x87 == BTS_PROBE_OK) {
        std::string saved = std::string(tr("Finish saves the language and the Ballance game folder ", "“完成”会保存语言和 Ballance 游戏目录 ")) +
                            absolute(root_);
        if (probed_[BTS_ENGINE_KIND_PHYS2002]) {
            int state = probes_[BTS_ENGINE_KIND_PHYS2002].result().state;
            if (state == BTS_PROBE_OK) saved += tr(", also for the 2002 backend", "，也用于 2002 后端");
            else if (state == BTS_PROBE_FAILED)
                saved += tr(" (not for the 2002 backend: its check failed)", "（不用于 2002 后端：它的检查未通过）");
        }
        for (int k : {BTS_ENGINE_KIND_X87SOFT, BTS_ENGINE_KIND_RENDER})
            if (!pick_[k].empty()) saved += std::string(tr(", and the engine ", "，以及引擎 ")) + absolute(pick_[k]);
        saved += tr(". Bundled engines are found by themselves and are not written into the settings.",
                    "。自带引擎会被自动找到，不写入设置。");
        ui::note(saved.c_str());
    } else if (x87 == BTS_PROBE_FAILED) {
        ui::note(tr("Without a working x87-soft engine nothing can be simulated. You can still leave the setup unfinished: "
                    "the main window then says that it is not set up and offers this wizard again.",
                    "没有能运行的 x87-soft 引擎就无法模拟。仍然可以不完成设置就退出：主窗口会说明尚未设置，并可再次打开本向导。"));
    }
}

void Wizard::draw(App& app) {
    for (Probe& p : probes_) p.poll();
    if (!open_) return;
    const char* id = "###setup_wizard";
    // Opened again when something closed it (a focus request on the first frames): it stays until it is left.
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGuiViewport* vp = ImGui::GetMainViewport();
    float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 50, vp->Size.x * 0.94f), std::min(em * 36, vp->Size.y * 0.92f)), ImGuiCond_Always);
    std::string title = std::string(tr("Setup wizard", "设置向导")) + id;
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr,
                                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
        return;
    steps();
    ImGui::Separator();
    const ImGuiStyle& st = ImGui::GetStyle();
    float footer = ImGui::GetFrameHeight() + st.ItemSpacing.y * 2 + st.SeparatorSize;
    Page page = pages_[page_];
    if (ImGui::BeginChild("page", ImVec2(0, -footer))) {
        ImGui::PushTextWrapPos(0.0f);
        switch (page) {
            case Page::language: page_language(app); break;
            case Page::game: page_game(app); break;
            case Page::engines: page_engines(app); break;
            case Page::phys2002: page_phys2002(app); break;
            case Page::check: page_check(app); break;
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    const bool moved = page != pages_[page_];  // Enter in a field went on already: the new page is entered next frame
    if (!moved) entered_ = false;
    ImGui::Separator();

    // Footer: leave on the left; Back and Next (Finish) on the right. Enter is Next.
    bool last = page_ + 1 == pages_.size();
    bool ok = can_go_on(app);
    float bw = em * 7.5f;
    enum { none, leave, back, next } action = none;
    float end = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    if (ImGui::Button(app.setup().ready ? tr("Cancel", "取消") : tr("Set up later", "稍后再设置"), ImVec2(em * 10, 0)))
        action = leave;
    ImGui::SameLine(end - bw * 2 - st.ItemSpacing.x);
    ImGui::BeginDisabled(page_ == 0);
    if (ImGui::Button(tr("Back", "上一步"), ImVec2(bw, 0))) action = back;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (primary(last ? tr("Finish", "完成") : tr("Next", "下一步"), ok, bw)) action = next;
    if (ok && action == none && !moved && !ImGui::IsAnyItemActive() &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
        action = next;
    if (action == leave || (action == next && last)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (action == leave) close(app);
    else if (action == back) go(app, -1);
    else if (action == next) last ? finish(app) : go(app, 1);
}

}  // namespace setup
