#include "setup.hpp"

#include "app.hpp"
#include "ui.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <map>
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
//
// `value` is what the wizard works with: its checks run for it, off the UI thread, whenever it changes. So it changes
// only when the user has finished with the field (Enter, or the field left) and the text is another one than before,
// or when Browse chose; never with a key. What is being typed meanwhile is the field's own.
bool path_field(App& app, const char* id, std::string& value, bool folder, bool focus) {
    struct Typing {
        std::string text;      // what the field shows
        bool editing = false;  // the field had the keyboard when it was last drawn
        int frame = -2;        // ...which was in this frame
    };
    static std::map<std::string, Typing> fields;
    Typing& t = fields[id];
    // A field that was not drawn in the frame before (its page or the wizard was closed) starts anew: what was
    // being typed then is dropped.
    if (t.frame + 1 != ImGui::GetFrameCount()) t.editing = false;
    t.frame = ImGui::GetFrameCount();
    if (!t.editing) t.text = value;  // the value moved by other means (Browse, a page opened again)
    const ImGuiStyle& st = ImGui::GetStyle();
    std::string browse = std::string(tr("Browse…", "浏览…")) + "##" + id;
    float bw = ImGui::CalcTextSize(tr("Browse…", "浏览…")).x + st.FramePadding.x * 2;
    if (focus) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - bw - st.ItemSpacing.x);
    bool enter = ImGui::InputTextWithHint((std::string("##") + id).c_str(), folder ? tr("a folder", "一个目录") : tr("a file", "一个文件"),
                                          t.text.data(), t.text.capacity() + 1,
                                          ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_EnterReturnsTrue, grow, &t.text);
    const bool active = ImGui::IsItemActive();
    // The typing ended (Enter, or the keyboard went elsewhere; Escape put the old text back): the text, if it is
    // another one, is the value now.
    if ((enter || (t.editing && !active)) && t.text != value) value = t.text;
    t.editing = active && !enter;
    ImGui::SameLine();
    if (ImGui::Button(browse.c_str())) {
        // The dialog's answer comes in a later App::poll(); the wizard (in App) outlives it.
        auto apply = [&value](const std::string& p) { value = p; };
        if (folder) app.dialog_folder(apply);
        else app.dialog_open(App::Files::any, apply);
    }
    // What the page shows below is still for the value, not for the text being typed.
    if (active && t.text != value && !value.empty())
        ui::note(tr("Press Enter to check this path. What is below is for the path before.",
                    "按回车检查这个路径。下面显示的是修改前那个路径的结果。"));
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

bool scale_slider(App& app, float width) {
    static int held = -1;  // the slider's value while it is held: the layout must not move under the mouse
    int percent = held >= 0 ? held : int(app.ui_scale * 100 + 0.5f);
    ImGui::SetNextItemWidth(width);
    const int lowest = int(App::kMinScale * 100), highest = int(App::kMaxScale * 100);
    if (ImGui::SliderInt("##ui_scale", &percent, lowest, highest, "%d%%", ImGuiSliderFlags_AlwaysClamp))
        held = std::clamp((percent + 2) / 5 * 5, lowest, highest);  // steps of 5 %, a typed value too
    if (held < 0 || ImGui::IsItemActive()) return false;
    app.ui_scale = std::clamp(float(held) / 100, App::kMinScale, App::kMaxScale);
    held = -1;
    return true;
}

std::string scale_setting(float scale) {
    const int percent = int(scale * 100 + 0.5f);
    if (percent == 100) return "";
    char text[16];
    std::snprintf(text, sizeof text, "%g", double(percent) / 100);
    return text;
}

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

namespace {

template <class T> bool finished(const std::future<T>& f) {
    return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}
template <class T> bool running(const std::future<T>& f) { return f.valid() && !finished(f); }

const char* or_null(const std::string& s) { return s.empty() ? nullptr : s.c_str(); }

// The core's strings are thread-local to the worker: copied here, before the thread ends.
GameCopy::Check run_copy_check(std::string copy, std::string mod) {
    GameCopy::Check c;
    c.copy = copy;
    c.mod = mod;
    const bts_game_item* items = nullptr;
    int32_t n = 0;
    bts_retail_copy_info i{};
    i.struct_size = sizeof i;
    c.status = bts_retail_copy_check(copy.c_str(), or_null(mod), &items, &n, &i);
    if (c.status != BTS_OK) {
        c.error = bts_last_error();
        return c;
    }
    c.ok = i.ok != 0;
    for (int32_t k = 0; k < n; ++k)
        c.items.push_back({items[k].id, items[k].path, items[k].detail, items[k].required != 0, items[k].state});
    c.player_version = i.player_version ? i.player_version : "";
    c.bml_version = i.bml_version ? i.bml_version : "";
    c.mod_build = i.mod_build ? i.mod_build : "";
    c.other_mods = i.other_mods ? i.other_mods : "";
    c.conflicts = i.conflicts ? i.conflicts : "";
    c.bml_supported = i.bml_supported != 0;
    c.mod_state = i.mod_state;
    c.width = i.width, c.height = i.height, c.fullscreen = i.fullscreen, c.skip_opening = i.skip_opening;
    c.running_pid = i.running_pid;
    return c;
}

}  // namespace

// Every caller's path is taken as its absolute form here, so two callers that spell one folder differently (the text
// as typed, with a trailing separator or the system's separators, and the absolute path) ask for the same thing.
const Engine& GameCopy::resolved_mod(const std::string& mod_in) {
    const std::string mod = absolute(mod_in);
    if (!mod_known_ || mod_for_ != mod) mod_info_ = resolve(BTS_ENGINE_KIND_RETAIL, mod), mod_for_ = mod, mod_known_ = true;
    return mod_info_;
}

const GameCopy::Check* GameCopy::get(const std::string& copy_in, const std::string& mod_in) {
    const std::string copy = absolute(copy_in), mod = absolute(mod_in);
    if (finished(check_job_)) {
        last_ = check_job_.get();
        have_ = true;
    }
    if (copy.empty()) {
        none_ = Check{};
        return &none_;
    }
    if (have_ && last_.copy == copy && last_.mod == mod) return &last_;
    // One check at a time: the newest copy asked for is checked when the running one has ended.
    if (!check_job_.valid()) check_job_ = std::async(std::launch::async, run_copy_check, copy, mod);
    return nullptr;
}

void GameCopy::ask(Action action, const std::string& copy_in, const std::string& mod_in) {
    if (plan_job_.valid() || act_.valid()) return;  // the buttons are off while one runs
    const std::string copy = absolute(copy_in), mod = absolute(mod_in);
    asked_ = action;
    copy_ = copy;
    mod_ = mod;
    plan_ready_ = done_ready_ = false;
    plan_job_ = std::async(std::launch::async, [action, copy, mod] {
        Job j;
        j.action = action;
        if (action == Action::install) {
            const char* text = nullptr;
            j.status = bts_retail_install_plan(copy.c_str(), or_null(mod), &text);
            j.text = j.status == BTS_OK && text ? text : bts_last_error();
        } else {
            // The core has no plan for a removal: the copy as it is now, which the dialog words.
            j.check = run_copy_check(copy, mod);
            j.status = j.check.status;
            j.text = j.check.error;
        }
        return j;
    });
}

void GameCopy::confirm() {
    if (!plan_ready_ || act_.valid()) return;
    const Action action = asked_;
    asked_ = Action::none;
    act_ = std::async(std::launch::async, [action, copy = copy_, mod = mod_] {
        Job j;
        j.action = action;
        j.status = action == Action::install ? bts_retail_install(copy.c_str(), or_null(mod)) : bts_retail_uninstall(copy.c_str());
        if (j.status != BTS_OK) j.text = bts_last_error();
        return j;
    });
}

bool GameCopy::busy() const { return running(check_job_) || running(plan_job_) || running(act_); }

bool GameCopy::acting() const { return running(act_); }

bool GameCopy::poll() {
    if (finished(plan_job_)) plan_ = plan_job_.get(), plan_ready_ = true;
    if (!finished(act_)) return false;
    done_ = act_.get();
    done_ready_ = true;
    recheck();  // the copy changed (or was found in use): the next look checks it again
    return true;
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
    copy_ = user_setting("retail.copy");
    mod_.clear();
    copy_shown_ = install_offered_ = false;
    install_mod_ = true;
    game_copy_.recheck();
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
    pages_.push_back(Page::retail);  // optional; outside Windows it only says that the original game needs Windows
    pages_.push_back(Page::check);
}

bool Wizard::busy() const {
    bool b = check_.busy() || check2002_.busy() || game_copy_.busy();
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
        // Optional: only an install or a removal on its way holds it.
        case Page::retail: return !game_copy_.acting() && game_copy_.asked() == GameCopy::Action::none;
        // The 2002 probe, when there is one, has ended too: Finish writes the 2002 folder only if it passed.
        case Page::check:
            return probes_[BTS_ENGINE_KIND_X87SOFT].result().state == BTS_PROBE_OK &&
                   !(probed_[BTS_ENGINE_KIND_PHYS2002] && probes_[BTS_ENGINE_KIND_PHYS2002].result().state == BTS_PROBE_RUNNING);
    }
    return false;
}

// Enter in a page's field: on to the next page. The folder just typed is checked first, off the UI thread, so the
// step may have to wait for that: it is taken when the check has ended and passed (the footer looks).
void Wizard::enter_pressed(App& app) {
    if (can_go_on(app)) go(app, 1);
    else go_when_checked_ = busy();
}

void Wizard::go(App& app, int step) {
    go_when_checked_ = false;
    game_copy_.cancel();  // an install or removal dialog left open goes with its page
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
    game_copy_.cancel();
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
    auto set = [&app](const char* key, const std::string& value) {
        if (user_setting(key) != value) app.check(bts_settings_set(key, value.c_str()), key);
    };
    set("language", app.chinese ? "zh" : "en");
    if (scale_changed_) set("ui.scale", scale_setting(app.ui_scale));
    if (unit_changed_) set("time_unit", ui::game_seconds() ? "game" : "physics");
    set("game_root.x87soft", absolute(root_));
    // The 2002 folder only when its probe passed: a folder that failed would make every 2002 run fail.
    if (probed_[BTS_ENGINE_KIND_PHYS2002] && probes_[BTS_ENGINE_KIND_PHYS2002].result().state == BTS_PROBE_OK)
        set("game_root.phys2002", absolute(other2002_ ? root2002_ : root_));
    for (int k : {BTS_ENGINE_KIND_X87SOFT, BTS_ENGINE_KIND_RENDER})
        if (!pick_[k].empty()) set(k == BTS_ENGINE_KIND_X87SOFT ? "engine.x87soft" : "engine.render", absolute(pick_[k]));
#if defined(_WIN32)
    // The original game's copy as typed (whatever its check says: the Game View says what it lacks), and the mod only
    // when one was chosen here (empty: the bundled one).
    if (!copy_.empty()) set("retail.copy", absolute(copy_));
    if (!mod_.empty()) set("retail.mod", absolute(mod_));
#endif
    app.check(bts_settings_save(), "save settings");
    // The values written replace the command-line options that would otherwise still override them in this run.
    app.drop_overrides(!pick_[BTS_ENGINE_KIND_X87SOFT].empty(), true, !pick_[BTS_ENGINE_KIND_RENDER].empty());
    app.log_line(1, tr("setup finished: settings saved", "设置完成：已保存设置"));
    app.engine_settings_changed();  // with a session open the engines restart on the user's word, as after Settings
#if defined(_WIN32)
    // The mod, as the original game's page said it would be: the core's plan decides, and refuses a folder it cannot
    // go into (no BML+, a mod that also drives the game, a game of that folder running).
    if (install_offered_ && install_mod_ && !copy_.empty() && !app.game_running()) {
        const std::string copy = absolute(copy_), mod = mod_.empty() ? "" : absolute(mod_);
        const char* plan = nullptr;
        const char* mod_arg = mod.empty() ? nullptr : mod.c_str();
        if (bts_retail_install_plan(copy.c_str(), mod_arg, &plan) != BTS_OK)
            app.log_line(2, std::string(tr("original game: the mod was not installed: ", "原版游戏：模组未安装：")) + bts_last_error());
        else if (copy_gate::plan_refused(plan ? plan : ""))
            app.log_line(2, tr("original game: the mod was not installed: ", "原版游戏：模组未安装：") + std::string(plan));
        else if (bts_retail_install(copy.c_str(), mod_arg) != BTS_OK)
            app.log_line(2, std::string(tr("original game: the mod was not installed: ", "原版游戏：模组未安装：")) + bts_last_error());
        else
            app.log_line(1, std::string(tr("original game: the mod BTStudioIO is installed in ", "原版游戏：BTStudioIO 模组已安装到 ")) + copy);
    }
#endif
    close(app);
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing

namespace {

const char* page_name(int page) {
    static const char* const en[] = {"Welcome", "Ballance game folder", "Engines", "2002 physics", "Mod installation", "Check"};
    static const char* const zh[] = {"欢迎", "Ballance 游戏目录", "引擎", "2002 物理", "模组安装", "检查"};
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
    heading(tr("Interface scale", "界面缩放"));
    // Applied when the slider is let go, kept with the rest at Finish.
    const bool scaled = scale_slider(app, ImGui::GetFontSize() * 22);
    ui::tip(tr("The size of the text and the controls. Applied when the slider is let go.",
               "文字和控件的大小。松开滑块后生效。"));
    if (scaled) scale_changed_ = true;
    heading(tr("Time unit", "时间单位"));
    // Applied at once, kept with the rest at Finish (as the Settings row, the user setting time_unit).
    const char* unit_tip = tr("The second speeds, spins and accelerations are shown per. The level runs the physics at "
                              "twice the game's time, so per game second, as the game's own speedometer and the "
                              "community's speedometer mods measure, a speed is twice the physics one and an "
                              "acceleration four times. Never changes the result.",
                              "速度、转速和加速度按哪种秒显示。关卡让物理时间以游戏时间的两倍运行，所以按游戏秒计（游戏自带的"
                              "速度计和社区的速度计 mod 都这样算），速度是按物理秒计的两倍，加速度是四倍。不会改变结果。");
    if (ui::toggle_button(tr("Game time", "游戏时间"), ui::game_seconds())) ui::set_game_seconds(true), unit_changed_ = true;
    ui::tip(unit_tip);
    ImGui::SameLine();
    if (ui::toggle_button(tr("Physics time", "物理时间"), !ui::game_seconds())) ui::set_game_seconds(false), unit_changed_ = true;
    ui::tip(unit_tip);
    ImGui::Spacing();
    ui::note(tr("All three can be changed later in Settings.", "语言、缩放和时间单位以后都可以在“设置”里更改。"));
}

void Wizard::page_game(App& app) {
    text(tr("Ballance TAS Studio simulates records with the game's own files, so it needs your own copy of Ballance: no "
            "game file comes with it. Choose the folder that holds base.cmo, Database.tdb and the 3D Entities folder. "
            "The software reads these files; it does not change them.",
            "Ballance TAS Studio 用游戏自己的文件模拟记录，所以需要你自己的 Ballance：本软件不附带任何游戏文件。"
            "请选择包含 base.cmo、Database.tdb 和 3D Entities 目录的文件夹。本软件只读取这些文件，不会修改它们。"));
    heading(tr("Ballance game folder", "Ballance 游戏目录"));
    if (path_field(app, "wiz_root", root_, true, entered_)) enter_pressed(app);
    std::string root = absolute(root_);
    const FolderCheck::Result* r = check_.get(root, BTS_ENGINE_KIND_X87SOFT);
    ImGui::Spacing();
    if (root.empty()) return ui::note(tr("Type the folder and press Enter, or choose it with Browse.", "输入目录后按回车，或用“浏览”选择。"));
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

// ---------------------------------------------------------------------------------------------------------------------
// The original game's game copy: shared by the wizard's page and Settings → Original game

namespace {

// What an item of the copy check is, in the user's words; "" for the game files the x87-soft check lists too (they
// are summed up in a line, as on the game folder page). The labels name the requirement, which the mark says is met or
// not; a conflicting mod is named by what was found, since "no other mod" under a cross reads as a double negative.
const char* copy_item_label(const std::string& id, bool ok) {
    if (id == "player_exe") return tr("The game's player (BallancePlayer)", "游戏播放器（BallancePlayer）");
    if (id == "player_ini") return tr("The player's settings file", "播放器设置文件");
    if (id == "fullscreen") return tr("The game runs in a window, not full screen", "游戏以窗口运行，不是全屏");
    if (id == "picture_shape") return tr("Picture shape 4:3", "画面比例 4:3");
    if (id == "skip_opening") return tr("The intro is skipped", "跳过片头");
    if (id == "vxmath_dll") return tr("VxMath.dll, the original file", "VxMath.dll（原版文件）");
    if (id == "physics_rt_dll") return tr("The physics of 2002 (physics_RT.dll)", "2002 年的物理（physics_RT.dll）");
    if (id == "bmlplus_dll") return tr("The mod loader BML+", "模组加载器 BML+");
    if (id == "bml_cfg") return tr("BML+ settings: Overclock off", "BML+ 设置：Overclock（超频）关闭");
    if (id == "mod") return tr("The mod BTStudioIO", "BTStudioIO 模组");
    if (id.rfind("conflict_", 0) == 0)
        return ok ? tr("No other mod that drives the game", "没有其他控制游戏的模组")
                  : tr("Another mod drives the game", "有其他控制游戏的模组");
    return "";
}

// What to do about an item that is not OK, where the core's own text does not say it.
const char* copy_item_todo(const FolderCheck::Item& i) {
    if (i.id == "player_exe" || i.id == "player_ini")
        return tr("This folder is not a game copy with BallancePlayer: choose another folder.",
                  "这个目录不是装有 BallancePlayer 的原版游戏目录：请选择其他目录。");
    if (i.id == "vxmath_dll" || i.id == "physics_rt_dll")
        return tr("The copy needs the original file of the 2002 game: copy it from an original Ballance installation.",
                  "原版游戏目录需要 2002 年原版游戏的这个文件：请从原版 Ballance 安装目录中复制。");
    if (i.id == "bmlplus_dll" && i.state == BTS_GAME_ITEM_MISSING)
        return tr("Install BML+ into the copy (the release the mod is made for).", "请在原版游戏目录中安装 BML+（模组所需的版本）。");
    if (i.id == "bmlplus_dll")
        return tr("Install that BML+ release into the copy, or choose the mod file made for this one.",
                  "请在原版游戏目录中安装那个版本的 BML+，或者选择为这个版本制作的模组文件。");
    if (i.id == "mod") return tr("Install the mod with the button below.", "请用下面的按钮安装模组。");
    // The core's detail says what to do in English; in Chinese it is said again (no line in English).
    if (i.id == "fullscreen") return tr("", "游戏必须以窗口运行：请在 Bin/Player.ini 中设置 FullScreen=0。");
    if (i.id == "picture_shape") return tr("", "画面不是 4:3，会加上黑边：请在 Bin/Player.ini 中设置 4:3 的分辨率。");
    if (i.id == "skip_opening") return tr("", "每次启动游戏都会播放片头：请在 Bin/Player.ini 中设置 SkipOpening=1。");
    if (i.id == "bml_cfg" && i.state == BTS_GAME_ITEM_BAD)
        return tr("", "Overclock（超频）会改变出生和重生的帧：请在 BML+ 的设置中把它关闭。");
    if (i.id.rfind("conflict_", 0) == 0) return tr("", "它也控制游戏的输入：请把它从 ModLoader/Mods 中移走。");
    return "";
}

// A tick, a red cross (required) or an amber cross (a warning), on the text line.
void item_mark(int state, bool required) {
    if (state == BTS_GAME_ITEM_OK || required) return ui::mark(state == BTS_GAME_ITEM_OK);
    float em = ImGui::GetFontSize();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetTextLineHeight();
    ui::draw_icon(ImGui::GetWindowDrawList(), ui::Icon::cross, ImVec2(p.x + em * 0.5f, p.y + h * 0.5f), em * 0.7f,
                  ui::col::rgb(ui::col::warn));
    ImGui::Dummy(ImVec2(em, h));
}

// A failed install or removal, or a check that could not run: a heading by the core's status, then its text.
std::string refusal_heading(bts_status s) {
    switch (s) {
        case BTS_E_BUSY: return tr("The game copy is in use: ", "原版游戏目录正在使用中：");
        case BTS_E_NOT_FOUND: return tr("Not found: ", "没有找到：");
        case BTS_E_NOT_READY: return tr("The mod cannot go into this copy: ", "模组不能装入这个原版游戏目录：");
        case BTS_E_UNSUPPORTED: return tr("Not supported on this system: ", "这个系统不支持：");
        default: return tr("Failed: ", "失败：");
    }
}

std::string lines_to_list(const std::string& lines) {
    std::string out;
    size_t start = 0;
    while (start < lines.size()) {
        size_t end = lines.find('\n', start);
        if (end == std::string::npos) end = lines.size();
        if (end > start) out += (out.empty() ? "" : ", ") + lines.substr(start, end - start);
        start = end + 1;
    }
    return out;
}

// The dialog of an install or a removal: the plan first (the core's for an install, word for word; for a removal the
// one file, as the copy check found it), then the action or Cancel. Nothing else in the copy changes.
void game_copy_dialog(App& app, GameCopy& gc) {
    const char* id = "###game_copy_job";
    const GameCopy::Action action = gc.asked();
    if (action != GameCopy::Action::none && !ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    const bool install = action == GameCopy::Action::install;
    std::string title = std::string(install ? tr("Install the mod BTStudioIO", "安装 BTStudioIO 模组")
                                            : tr("Remove the mod BTStudioIO", "移除 BTStudioIO 模组")) + id;
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    if (action == GameCopy::Action::none) {  // closed from elsewhere (the wizard went on)
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const GameCopy::Job* plan = gc.plan();
    // A game of the Studio that started while the dialog was open holds the action back, as the panel's buttons do.
    const bool game = app.game_running();
    bool can = plan && plan->status == BTS_OK && !game && !(install && copy_gate::plan_refused(plan->text));
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40);
    if (!plan) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Checking the game copy…", "正在检查原版游戏目录…"));
    } else if (plan->status != BTS_OK) {
        ImGui::TextColored(ui::col::vec(ui::col::error), "%s", (refusal_heading(plan->status) + plan->text).c_str());
    } else if (install) {
        ImGui::TextUnformatted(plan->text.c_str());
    } else {
        const GameCopy::Check& c = plan->check;
        // The paths as the install plan names them (the system's separators).
        std::string copy = c.copy, file = c.copy + "/ModLoader/Mods/BTStudioIO.bmodp";
#if defined(_WIN32)
        std::replace(copy.begin(), copy.end(), '/', '\\');
        std::replace(file.begin(), file.end(), '/', '\\');
#endif
        std::string t;
        if (c.mod_state == 0) {
            t = std::string(tr("The mod BTStudioIO is not installed in the game copy ", "原版游戏目录 ")) + copy +
                tr(": there is nothing to remove.", " 中没有安装 BTStudioIO 模组：没有可移除的内容。");
            can = false;
        } else {
            const std::string build = c.mod_build.empty() ? "" : std::string(tr(" (build ", "（版本 ")) + c.mod_build + tr(")", "）");
            t = ui::chinese() ? "从原版游戏目录 " + copy + " 移除 BTStudioIO 模组" + build + "："
                              : "Remove the mod BTStudioIO" + build + " from the game copy " + copy + ":";
            t += std::string("\n  ") + tr("delete ", "删除 ") + file + "\n" +
                 tr("Nothing else in the copy changes.", "原版游戏目录中的其他内容都不会改变。");
            if (c.running_pid > 0)
                t += std::string("\n") + tr("Refused now: the copy's Player.exe runs (process ", "现在会被拒绝：这个目录的 Player.exe 正在运行（进程 ") +
                     std::to_string(c.running_pid) + tr("); close the game first.", "）；请先关闭游戏。");
        }
        ImGui::TextUnformatted(t.c_str());
    }
    if (game)
        ImGui::TextColored(ui::col::vec(ui::col::warn), "%s",
                           tr("The Studio plays in the original game now: this waits until that game is closed.",
                              "本软件正在原版游戏中播放：要等这局游戏关闭之后。"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImVec2 bs(ImGui::GetFontSize() * 7, 0);
    ImGui::BeginDisabled(!can);
    if (ImGui::Button(install ? tr("Install", "安装") : tr("Remove", "移除"), bs)) {
        gc.confirm();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel", "取消"), bs)) {
        gc.cancel();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace

void game_copy_text() {
    text(tr("The original game plays in a Ballance folder that has BallancePlayer and BML+. The Studio writes only its "
            "mod BTStudioIO into that folder; what the folder still needs is listed below. To keep your own game as it "
            "is, use a copy of the Ballance folder.",
            "原版游戏在一个装有 BallancePlayer 和 BML+ 的 Ballance 目录中运行。本软件只向这个目录写入 BTStudioIO 模组；"
            "目录还缺什么，下面会列出。不想改动自己的游戏，可以复制一份 Ballance 目录来用。"));
}

void windows_only_text() {
    check_line(false, tr("Playing in the original game needs Windows: the game's own player, Player.exe, is a Windows "
                         "program. On this system the Studio simulates records with its own engines only.",
                         "在原版游戏中播放需要 Windows：游戏自己的播放器 Player.exe 是 Windows 程序。在这个系统上，"
                         "本软件只用自己的引擎模拟记录。"),
               ui::col::dim);
}

void game_copy_view(App& app, GameCopy& gc, const std::string& copy_in, const std::string& mod_in,
                    const bool* install_at_finish) {
    const bool wizard = install_at_finish != nullptr;
    // The Game View's game opened or closed (or its own install ran): the copy may have changed, check it again.
    gc.follow(app.retail().generation);
    if (gc.poll()) {
        const GameCopy::Job& d = *gc.done();
        const bool install = d.action == GameCopy::Action::install;
        // A Game View that refused the copy tries it again; a game that plays is left alone (a refused action
        // changed nothing, and an install into another copy is not its business).
        if (d.status == BTS_OK && app.retail_refused()) app.retry_retail();
        if (d.status == BTS_OK)
            app.log_line(1, install ? tr("original game: the mod BTStudioIO is installed", "原版游戏：BTStudioIO 模组已安装")
                                    : tr("original game: the mod BTStudioIO is removed", "原版游戏：BTStudioIO 模组已移除"));
        else
            app.log_line(2, std::string(install ? tr("original game: the mod was not installed: ", "原版游戏：模组未安装：")
                                                : tr("original game: the mod was not removed: ", "原版游戏：模组未移除：")) + d.text);
    }
    const std::string copy = absolute(copy_in), mod = absolute(mod_in);

    // The mod the Studio installs and compares with: a line of its own only when it is not the one that comes with
    // the Studio, or is not there (else it is one of the details).
    const Engine& m = gc.resolved_mod(mod);
    std::string mod_line;
    {
        uint32_t c = ui::col::dim;
        if (m.source == BTS_ENGINE_SOURCE_NONE)
            mod_line = std::string(tr("No mod file: none comes with this Studio at ", "没有模组文件：本软件在 ")) + m.bundled +
                tr(". Choose BTStudioIO.bmodp; BTStudioIO_start.exe and BTStudioIO_nofocus.dll must be in its folder.",
                   " 没有附带模组。请选择 BTStudioIO.bmodp；BTStudioIO_start.exe 和 BTStudioIO_nofocus.dll 必须和它在同一个文件夹中。"), c = ui::col::error;
        else if (!m.exists)
            mod_line = std::string(tr("The mod file is not there: ", "模组文件不存在：")) + m.path, c = ui::col::error;
        else
            mod_line = std::string(m.source == BTS_ENGINE_SOURCE_BUNDLED ? tr("The mod that comes with this Studio", "本软件附带的模组")
                                                                         : tr("The mod file", "模组文件")) +
                (m.build.empty() ? "" : " · " + m.build) + (m.source == BTS_ENGINE_SOURCE_BUNDLED ? "" : " · " + m.path);
        if (!m.exists || m.source != BTS_ENGINE_SOURCE_BUNDLED) {
            check_line(m.exists, mod_line, c);
            mod_line.clear();
        }
    }

    const GameCopy::Check* r = gc.get(copy, mod);
    // The core refuses an install into a copy without the BML+ release the mod is made for, or with a mod that also
    // drives the game (its plan says so); the button says it first, and the mod's line does not send the user to it.
    // The plan stays the authority.
    // (Only for a copy that was checked: no copy is not "no BML+".)
    const bool checked = r && !copy.empty() && r->error.empty();
    const bool no_bml = checked && (r->bml_version.empty() || !r->bml_supported);
    const bool conflict = checked && !r->conflicts.empty();
    if (copy.empty()) {
        ui::note(tr("Type the game copy's folder and press Enter, or choose it with Browse.", "输入原版游戏目录后按回车，或用“浏览”选择。"));
    } else if (!r) {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Checking the game copy…", "正在检查原版游戏目录…"));
    } else if (!r->error.empty()) {
        check_line(false, refusal_heading(r->status) + r->error, ui::col::error);
    } else {
        // The wizard's Finish installs the mod when its switch is on and the mod can go in: the missing mod is then
        // no fault to list, and a folder that lacks nothing else is as good as ready.
        const bool mod_at_finish = wizard && *install_at_finish && m.exists && !no_bml && !conflict;
        int bad = 0;
        bool mod_missing = false;
        for (const FolderCheck::Item& i : r->items) {
            if (!i.required || i.state == BTS_GAME_ITEM_OK) continue;
            if (i.id == "mod" && mod_at_finish) mod_missing = true;
            else ++bad;
        }
        const bool at_finish = mod_missing && bad == 0;
        char head[200];
        if (r->ok) std::snprintf(head, sizeof head, "%s", tr("This game copy is ready to play.", "这个原版游戏目录可以播放了。"));
        else if (at_finish) std::snprintf(head, sizeof head, "%s", tr("This game copy lacks only the mod, which Finish installs.",
                                                                     "这个原版游戏目录只差模组，点“完成”时安装。"));
        else std::snprintf(head, sizeof head, tr("This game copy cannot play yet. Items below that need attention: %d.",
                                                 "这个原版游戏目录还不能播放：下面有 %d 项需要处理。"), bad);
        check_line(r->ok || at_finish, head, r->ok ? ui::col::ok : at_finish ? ui::col::text : ui::col::error);

        // The versions as read.
        std::string facts = std::string("BallancePlayer ") + (r->player_version.empty() ? "?" : r->player_version) + " · BML+ " +
                            (r->bml_version.empty() ? tr("not installed", "未安装") : r->bml_version) + " · ";
        facts += r->mod_state == 1   ? std::string(tr("mod installed, build ", "模组已安装，版本 ")) + r->mod_build
                 : r->mod_state == 2 ? std::string(tr("another build of the mod installed", "装有另一个版本的模组")) +
                                           (r->mod_build.empty() ? "" : " (" + r->mod_build + ")")
                                     : std::string(tr("mod not installed", "模组未安装"));
        ui::note(facts.c_str());
        if (r->running_pid > 0)
            check_line(false, std::string(tr("The copy's game runs now (process ", "这个目录的游戏正在运行（进程 ")) +
                                  std::to_string(r->running_pid) + tr("): install and remove wait until it is closed.",
                                                                      "）：安装和移除要等它关闭之后。"),
                       ui::col::warn);

        // One item: its mark, its name, where it is and what was found, and what to do when it is not OK.
        auto item_line = [&](const FolderCheck::Item& i) {
            const bool ok = i.state == BTS_GAME_ITEM_OK;
            item_mark(i.state, i.required);
            ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
            ImGui::TextColored(ui::col::vec(ok ? ui::col::soft : i.required ? ui::col::error : ui::col::warn), "%s",
                               copy_item_label(i.id, ok));
            ImGui::SameLine();
            // (the wizard installs the mod at Finish, with its switch above: no button to point at)
            const char* todo = !ok && !(i.id == "mod" && (no_bml || conflict || wizard)) ? copy_item_todo(i) : "";
            // The core's detail is an English sentence. Where the line below says the same in the user's language
            // (those items have no English line of their own), the file alone is named here.
            const bool said_below = *todo && (i.id == "fullscreen" || i.id == "picture_shape" || i.id == "skip_opening" ||
                                              i.id == "bml_cfg" || i.id.rfind("conflict_", 0) == 0);
            std::string d = i.path;
            if (said_below) {
            } else if (!i.detail.empty()) d += " · " + i.detail;
            else if (i.state == BTS_GAME_ITEM_MISSING) d += tr(" · missing", " · 缺少");
            if (i.state == BTS_GAME_ITEM_WRONG_HASH) d = i.path + tr(" · not the original file: ", " · 不是原版文件：") + i.detail;
            ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::faint));
            ImGui::TextWrapped("%s", d.c_str());
            ImGui::PopStyleColor();
            if (!ok)
                if (*todo) {
                    ImGui::Indent(ImGui::GetFontSize() * 1.3f);
                    ui::note(todo);
                    ImGui::Unindent(ImGui::GetFontSize() * 1.3f);
                }
        };
        // What needs attention, item by item; the game files that are missing in a line.
        std::string files_bad;
        int levels = 0, levels_ok = 0, passed = 0;
        for (const FolderCheck::Item& i : r->items) {
            if (!*copy_item_label(i.id, i.state == BTS_GAME_ITEM_OK)) {
                if (i.id.rfind("level_", 0) == 0) ++levels, levels_ok += i.state == BTS_GAME_ITEM_OK;
                else if (i.required && i.state != BTS_GAME_ITEM_OK) files_bad += (files_bad.empty() ? "" : ", ") + i.path;
                continue;
            }
            if (i.state == BTS_GAME_ITEM_OK) ++passed;
            else if (!(mod_at_finish && i.id == "mod")) item_line(i);
        }
        if (!files_bad.empty())
            check_line(false, std::string(tr("Game files missing: ", "缺少游戏文件：")) + files_bad, ui::col::error);
        // Everything else the check read, for whoever wants to see it.
        char more[120];
        std::snprintf(more, sizeof more, tr("Details (%d checks passed)###copy_details", "详细信息（%d 项检查通过）###copy_details"),
                      passed + (files_bad.empty() ? 1 : 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(ui::col::dim));
        const bool open = ImGui::TreeNodeEx(more, ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
        ImGui::PopStyleColor();
        if (open) {
            ImGui::Indent(ImGui::GetFontSize() * 1.3f);
            for (const FolderCheck::Item& i : r->items)
                if (i.state == BTS_GAME_ITEM_OK && *copy_item_label(i.id, true)) item_line(i);
            if (files_bad.empty()) check_line(true, tr("The game's files are all there.", "游戏文件齐全。"), ui::col::soft);
            if (!mod_line.empty()) check_line(true, mod_line, ui::col::soft);
            char line[240];
            std::snprintf(line, sizeof line, tr("Level files that are the retail ones: %d of %d.", "与原版相同的关卡文件：%d / %d。"),
                          levels_ok, levels);
            ui::note(line);
            if (r->width > 0 || r->fullscreen >= 0 || r->skip_opening >= 0) {
                std::snprintf(line, sizeof line,
                              tr("Bin/Player.ini, as read (the Studio never edits it): %d x %d, FullScreen=%d, SkipOpening=%d",
                                 "Bin/Player.ini 的内容（本软件从不修改它）：%d x %d，FullScreen=%d，SkipOpening=%d"),
                              r->width, r->height, r->fullscreen, r->skip_opening);
                ui::note(line);
            }
            if (!r->other_mods.empty())
                ui::note((std::string(tr("Other mods in the copy (they stay): ", "目录中的其他模组（保持不变）：")) +
                          lines_to_list(r->other_mods)).c_str());
            ImGui::Unindent(ImGui::GetFontSize() * 1.3f);
        }
    }

    // Install, remove, check again; then what the last of these did.
    ImGui::Spacing();
    const bool idle = !gc.busy() && gc.asked() == GameCopy::Action::none;
    // The Studio's own game plays from a copy, or is on its way or closing: the copy's files stay as they are until
    // it has ended (the core refuses only once Player.exe runs).
    const bool game = app.game_running();
    if (!wizard) {
        ImGui::BeginDisabled(!idle || !r || copy.empty() || !r->error.empty() || !m.exists || no_bml || conflict || game);
        if (ImGui::Button(tr("Install the mod…", "安装模组…"))) gc.ask(GameCopy::Action::install, copy, mod);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!idle || !r || copy.empty() || !r->error.empty() || r->mod_state == 0 || game);
        if (ImGui::Button(tr("Remove the mod…", "移除模组…"))) gc.ask(GameCopy::Action::remove, copy, mod);
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(!idle || copy.empty());
    if (ImGui::Button(tr("Check again", "重新检查"))) gc.recheck();
    ImGui::EndDisabled();
    if (game && idle && !(r && r->running_pid > 0))  // the copy's own running game is said above
        ui::note(tr("The Studio plays in the original game now: install and remove wait until that game is closed (the "
                    "Game View on another source, or the run to the end over).",
                    "本软件正在原版游戏中播放：安装和移除要等这局游戏关闭（游戏画面切换到其他来源，或玩到结束的运行完成）。"));
    else if (no_bml && idle)
        ui::note(tr("The mod can be installed once the copy has the BML+ release it is made for (see BML+ above).",
                    "原版游戏目录装有模组所需版本的 BML+ 之后才能安装模组（见上面的 BML+ 一项）。"));
    else if (conflict && idle)
        ui::note(tr("The mod can be installed once the other mods that drive the game are removed (see above).",
                    "移走其他控制游戏的模组之后才能安装模组（见上面）。"));
    if (gc.acting() && gc.plan()) {
        ImGui::TextColored(ui::col::vec(ui::col::accent), "%s",
                           gc.plan()->action == GameCopy::Action::install ? tr("Installing the mod BTStudioIO…", "正在安装 BTStudioIO 模组…")
                                                                          : tr("Removing the mod BTStudioIO…", "正在移除 BTStudioIO 模组…"));
    } else if (const GameCopy::Job* d = gc.done()) {
        if (d->status == BTS_OK)
            check_line(true, d->action == GameCopy::Action::install ? tr("The mod BTStudioIO is installed in the copy.", "BTStudioIO 模组已装入原版游戏目录。")
                                                                    : tr("The mod BTStudioIO is removed from the copy.", "BTStudioIO 模组已从原版游戏目录移除。"),
                       ui::col::ok);
        else
            check_line(false, std::string(d->status == BTS_E_BUSY ? refusal_heading(d->status)
                                          : d->action == GameCopy::Action::install ? tr("The mod was not installed: ", "模组没有安装：")
                                                                                   : tr("The mod was not removed: ", "模组没有移除：")) + d->text,
                       ui::col::error);
    }
    game_copy_dialog(app, gc);
}

void Wizard::page_retail(App& app) {
#if !defined(_WIN32)
    (void)app;
    windows_only_text();
#else
    text(tr("Optional: play a record in the original game itself and see the game's own picture in the Game View.",
            "可选：在原版游戏本身里播放记录，并在“游戏画面”中看到游戏自己的画面。"));
    game_copy_text();
    // The Ballance folder chosen on the first page is the one the original game plays in, unless another is typed.
    if (!copy_shown_ && copy_.empty()) copy_ = root_;
    copy_shown_ = true;
    heading(tr("Game copy", "原版游戏目录"));
    if (path_field(app, "wiz_copy", copy_, true, entered_)) enter_pressed(app);
    // Finish installs the mod where it can go and is not yet (the right build of it): said here first, right under
    // the folder, with a switch. While the folder is still being checked the switch shows too.
    {
        const GameCopy::Check* r = copy_.empty() ? nullptr : game_copy_.get(copy_, mod_);
        const bool can = r && r->error.empty() && r->mod_state != 1 && !r->bml_version.empty() && r->bml_supported &&
                         r->conflicts.empty();
        if (!copy_.empty() && game_copy_.resolved_mod(mod_).exists && (!r || can)) {
            install_offered_ = true;
            ImGui::Checkbox(tr("Install the mod BTStudioIO into this folder when I press Finish",
                               "点“完成”时把 BTStudioIO 模组安装到这个目录"),
                            &install_mod_);
            ui::note(tr("One file, ModLoader/Mods/BTStudioIO.bmodp. It does nothing while you play the game yourself.",
                        "只写入一个文件：ModLoader/Mods/BTStudioIO.bmodp。你自己玩游戏时它不起作用。"));
        } else {
            install_offered_ = false;
        }
    }
    // The mod comes with the Studio: a field for another file only when none does, or when one was chosen.
    if (!mod_.empty() || game_copy_.resolved_mod(mod_).source != BTS_ENGINE_SOURCE_BUNDLED) {
        heading(tr("Mod file (BTStudioIO.bmodp)", "模组文件（BTStudioIO.bmodp）"));
        path_field(app, "wiz_mod", mod_, false, false);
    }
    ImGui::Spacing();
    game_copy_view(app, game_copy_, copy_, mod_, &install_mod_);
    ImGui::Spacing();
    ui::note(tr("This page can be skipped: Settings → Original game has it too.", "这一页可以跳过：以后在 设置 → 原版游戏 中也能设置。"));
#endif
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
#if defined(_WIN32)
        if (!copy_.empty()) saved += std::string(tr(", the game copy for the original game ", "，原版游戏使用的原版游戏目录 ")) + absolute(copy_);
        if (!copy_.empty() && install_offered_ && install_mod_)
            saved += tr(" (the mod BTStudioIO is installed into it)", "（BTStudioIO 模组会安装到其中）");
        if (!mod_.empty()) saved += std::string(tr(", the mod file ", "，模组文件 ")) + absolute(mod_);
#endif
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
            case Page::retail: page_retail(app); break;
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
    // Enter was pressed in the page's field and its folder had to be checked first: the check is over.
    if (go_when_checked_ && !moved && !busy()) {
        go_when_checked_ = false;
        if (ok && action == none && !last) action = next;
    }
    // Enter is not Next while the install or removal dialog of the original game's page is up.
    if (ok && action == none && !moved && !ImGui::IsAnyItemActive() && game_copy_.asked() == GameCopy::Action::none &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
        action = next;
    if (action == leave || (action == next && last)) ui::close_modal();
    ImGui::EndPopup();
    if (action == leave) close(app);
    else if (action == back) go(app, -1);
    else if (action == next) last ? finish(app) : go(app, 1);
}

}  // namespace setup
