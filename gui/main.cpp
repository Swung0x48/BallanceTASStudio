// btstudio-gui: SDL3 window, OpenGL 3.2 core context, Dear ImGui with docking, and the main loop. The --screenshot
// mode runs hidden, renders into an off-screen target and writes a PNG (docs/gui.md).
#include "app.hpp"
#include "gl.hpp"
#include "shell.hpp"
#include "ui.hpp"
#include "windows/windows.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <implot.h>
#include <miniz.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

const char* kUsage =
    "usage: btstudio-gui [FILE] [options]\n"
    "  FILE, --open FILE    a project (.btsproj) or a record (.tas) to open\n"
    "  --level N            the level of a .tas, taken without asking (else the import dialog asks, preset to\n"
    "                       the level guessed from its name)\n"
    "  --config-dir DIR     user settings and layout directory (default: the platform's config directory)\n"
    "  --engine EXE         engine executable (overrides the setting engine.<backend>)\n"
    "  --game-root DIR      game copy (overrides the setting game_root.<backend>)\n"
    "  --render-engine EXE  the Game View's render engine (overrides the setting engine.render)\n"
    "  --lang en|zh         UI language for this run\n"
    "debug:\n"
    "  --screenshot OUT.png run hidden, wait for the runs to end, render and write the window to a PNG, exit\n"
    "  --frames N           frames rendered before the capture (default 3)\n"
    "  --size WxH           window size in pixels (default 1600x1000)\n"
    "  --scale S            display scale of the capture (default 1)\n"
    "  --layout PRESET|FILE a layout preset (standard, picture, compact, analysis; default standard) or a layout\n"
    "                       ini to load\n"
    "  --focus ID[,ID...]   open these windows and bring them to the front (timeline, map, records, ...)\n"
    "  --frame K            move the playhead to frame K before the capture\n"
    "  --save-layout FILE   also write the layout ini there (load it again with --layout FILE)\n"
    "  --timeout S          give up waiting for runs after S seconds (default 300); also the most a 'picture'\n"
    "                       line and the capture wait for the original game's picture\n"
    "  --input FILE         after the runs, play this input script, one step per frame (docs/gui.md)\n"
    "  --ask-level 0|1      ask for the level of an imported .tas (default: 1, and 0 in a --screenshot run,\n"
    "                       which then takes a guessed level without asking)\n"
    "  --engine-arg ARG     one more argument on every simulation engine's command line (repeat it for more)\n"
    "  --ask-settings 0|1   ask what to do with an older version's settings file (default: 1, and 0 in a\n"
    "                       --screenshot run, which then leaves the file as it is)\n";

struct Args {
    std::string file, screenshot, layout = "standard", save_layout, config_dir, engine, game_root, focus, lang, input;
    std::string render_engine;
    std::vector<std::string> engine_args;
    int level = 0, frames = 3, width = 1600, height = 1000, ask_level = -1, ask_settings = -1;
    int64_t frame = -1;
    double timeout = 300;
    float scale = 1;
};

bool parse(int argc, char** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        std::string k = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (k.empty() || k[0] != '-') {
            a.file = k;
            continue;
        }
        if (k == "--help" || k == "-h") return false;
        if (!(v = next())) return false;
        if (k == "--level") a.level = std::atoi(v);
        else if (k == "--open") a.file = v;
        else if (k == "--config-dir") a.config_dir = v;
        else if (k == "--engine") a.engine = v;
        else if (k == "--game-root") a.game_root = v;
        else if (k == "--render-engine") a.render_engine = v;
        else if (k == "--engine-arg") a.engine_args.push_back(v);
        else if (k == "--lang") a.lang = v;
        else if (k == "--screenshot") a.screenshot = v;
        else if (k == "--frames") a.frames = std::max(1, std::atoi(v));
        else if (k == "--size") {
            if (std::sscanf(v, "%dx%d", &a.width, &a.height) != 2 || a.width < 200 || a.height < 200) return false;
        } else if (k == "--layout") a.layout = v;
        else if (k == "--focus") a.focus = v;
        else if (k == "--frame") a.frame = std::atoll(v);
        else if (k == "--save-layout") a.save_layout = v;
        else if (k == "--timeout") a.timeout = std::atof(v);
        else if (k == "--scale") {
            a.scale = float(std::atof(v));
            if (!(a.scale >= 0.5f && a.scale <= 4.0f)) return false;
        }
        else if (k == "--input") a.input = v;
        else if (k == "--ask-level") a.ask_level = std::atoi(v) != 0;
        else if (k == "--ask-settings") a.ask_settings = std::atoi(v) != 0;
        else return false;
    }
    return true;
}

// Clear the settings and restart (App::restart_clear), once the engines have closed: the settings file and the
// layout are deleted, and the program starts again with the same options, but without an --input script (a check's,
// which the new run must not play again).
void restart_cleared(int argc, char** argv, const std::string& ini) {
    if (bts_settings_clear() != BTS_OK) std::fprintf(stderr, "btstudio-gui: %s\n", bts_last_error());
    if (!ini.empty() && SDL_GetPathInfo(ini.c_str(), nullptr) && !SDL_RemovePath(ini.c_str()))
        std::fprintf(stderr, "btstudio-gui: cannot delete %s: %s\n", ini.c_str(), SDL_GetError());
    std::string self = argc > 0 ? argv[0] : "btstudio-gui";
    if (const char* base = SDL_GetBasePath()) self = base + self.substr(self.find_last_of("/\\") + 1);
    std::vector<std::string> args{self};
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--input") == 0) ++i;
        else args.emplace_back(argv[i]);
    }
    std::vector<const char*> list;
    for (const std::string& s : args) list.push_back(s.c_str());
    list.push_back(nullptr);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, list.data());
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_Process* p = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!p) std::fprintf(stderr, "btstudio-gui: cannot start again: %s\n", SDL_GetError());
    else SDL_DestroyProcess(p);
}

bool write_png(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h) {
    size_t size = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(rgba.data(), w, h, 4, &size, 6, MZ_FALSE);
    if (!png) return false;
    size_t slash = path.find_last_of("/\\");
    if (slash != std::string::npos) SDL_CreateDirectory(path.substr(0, slash).c_str());
    bool ok = SDL_SaveFile(path.c_str(), png, size);
    mz_free(png);
    return ok;
}

// --input: a screenshot run's mouse and keys, one step per UI frame (docs/gui.md, "Screenshot mode").
struct Script {
    std::vector<std::string> steps;
    size_t next = 0;
    int wait = 0;
    bool idle = false;       // "idle": wait until App::busy() is false, at most timeout_s
    uint64_t idle_ns = 0;    // when that wait began
    bool picture = false;    // "picture": wait for the Game View (win::game_view_settled; Compare: its picture), at most timeout_s
    uint64_t picture_ns = 0; // when that wait began
    double timeout_s = 300;  // --timeout, or the script's "timeout S"
    bool probe = false;      // "probe": wait for the setup wizard's and Settings' folder checks and probes
    uint64_t until_ns = 0;   // "sleep MS"
};

bool load_script(const std::string& path, Script& s) {
    size_t size = 0;
    char* text = static_cast<char*>(SDL_LoadFile(path.c_str(), &size));
    if (!text) return false;
    std::string all(text, size), line;
    SDL_free(text);
    for (size_t i = 0; i <= all.size(); ++i) {
        if (i < all.size() && all[i] != '\n') {
            if (all[i] != '\r') line += all[i];
            continue;
        }
        if (!line.empty() && line[0] != '#') s.steps.push_back(line);
        line.clear();
    }
    return true;
}

// Runs the next step; false once the script has ended. Keys and buttons go through ImGui's input queue, which spreads
// a press and a release given in one step over two frames.
void take_drop(App& app, const std::vector<std::string>& paths);

bool script_step(Script& s, App& app) {
    ImGuiIO& io = ImGui::GetIO();
    if (s.wait > 0) return --s.wait, true;
    // A run that never ends (a stalled engine) must not hold the script forever: at most timeout_s, then said.
    if (s.idle && app.busy() && double(SDL_GetTicksNS() - s.idle_ns) * 1e-9 < s.timeout_s) return true;
    if (s.idle && app.busy()) std::fprintf(stderr, "idle: still busy after --timeout: %s\n", app.status().c_str());
    s.idle = false;
    // In the Compare workspace: its one picture.
    const bool compare = app.workspace == App::Workspace::compare;
    const auto settled = [&] { return compare ? win::compare_views_settled(app) : win::game_view_settled(app); };
    if (s.picture && !settled() && double(SDL_GetTicksNS() - s.picture_ns) * 1e-9 < s.timeout_s) return true;
    if (s.picture)
        std::fprintf(stderr, "picture: %s%s\n", settled() ? "" : "not settled within --timeout: ",
                     compare ? win::compare_views_report().c_str() : win::game_view_report(app).c_str());
    s.picture = false;
    if (s.probe && app.setup_busy()) return true;
    s.probe = false;
    if (s.until_ns && SDL_GetTicksNS() < s.until_ns) return true;
    s.until_ns = 0;
    if (s.next >= s.steps.size()) return false;
    const std::string& line = s.steps[s.next++];
    char word[32] = {}, arg[64] = {};
    float x = 0, y = 0;
    std::sscanf(line.c_str(), "%31s %63s", word, arg);
    std::string w = word;
    int button = std::strcmp(arg, "right") == 0 ? 1 : std::strcmp(arg, "middle") == 0 ? 2 : 0;
    ImGuiKeyChord chord = 0;
    auto mods = [&](bool down) {
        for (ImGuiKey mod : {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiMod_Super})
            if (chord & mod) io.AddKeyEvent(mod, down);
    };
    if (w == "move" && std::sscanf(line.c_str(), "%*s %f %f", &x, &y) == 2) {
        io.AddMousePosEvent(x, y);
    } else if (w == "down" || w == "up") {
        io.AddMouseButtonEvent(button, w == "down");
    } else if (w == "click") {
        io.AddMouseButtonEvent(button, true);
        io.AddMouseButtonEvent(button, false);
    } else if (w == "wheel" && std::sscanf(line.c_str(), "%*s %f %f", &y, &x) >= 1) {
        io.AddMouseWheelEvent(x, y);
    } else if ((w == "hold" || w == "release") && (SDL_strcasecmp(arg, "Ctrl") == 0 || SDL_strcasecmp(arg, "Shift") == 0 ||
                                                   SDL_strcasecmp(arg, "Alt") == 0)) {
        ImGuiKey mod = SDL_strcasecmp(arg, "Ctrl") == 0 ? ImGuiMod_Ctrl : SDL_strcasecmp(arg, "Shift") == 0 ? ImGuiMod_Shift : ImGuiMod_Alt;
        io.AddKeyEvent(mod, w == "hold");
    } else if ((w == "key" || w == "hold" || w == "release") && shell::parse_chord(arg, &chord)) {
        ImGuiKey key = ImGuiKey(chord & ~ImGuiMod_Mask_);
        if (w != "release") mods(true), io.AddKeyEvent(key, true);
        if (w != "hold") io.AddKeyEvent(key, false), mods(false);
    } else if (w == "text" && line.size() > 5) {
        io.AddInputCharactersUTF8(line.c_str() + 5);
    } else if (w == "wait") {
        s.wait = std::max(0, std::atoi(arg) - 1);
    } else if (w == "idle") {
        s.idle = true;
        s.idle_ns = SDL_GetTicksNS();
    } else if (w == "picture") {
        s.picture = true;
        s.picture_ns = SDL_GetTicksNS();
    } else if (w == "timeout") {
        s.timeout_s = std::max(0.0, std::atof(arg));  // from here: an idle or picture line's and the capture's wait
    } else if (w == "source") {
        app.set_original_game(std::strcmp(arg, "original") == 0);
    } else if (w == "edit") {
        // edit FRAME COUNT KEY on|off: a key set or released on frames of the current record, as a window's edit.
        long long first = 0, count = 0;
        char key[16] = {}, value[8] = {};
        static const std::pair<const char*, uint32_t> keys[] = {{"up", BTS_KEY_UP},       {"down", BTS_KEY_DOWN},
                                                                {"left", BTS_KEY_LEFT},   {"right", BTS_KEY_RIGHT},
                                                                {"shift", BTS_KEY_SHIFT}, {"space", BTS_KEY_SPACE}};
        uint32_t mask = 0;
        if (std::sscanf(line.c_str(), "%*s %lld %lld %15s %7s", &first, &count, key, value) == 4)
            for (auto [name, bit] : keys)
                if (std::strcmp(key, name) == 0) mask = bit;
        if (mask && app.record)
            app.edited(bts_edit_set_keys(app.project, app.record, first, count, mask, std::strcmp(value, "on") == 0 ? mask : 0),
                       "input script edit");
        else
            app.log_line(2, "input script: cannot read \"" + line + "\"");
    } else if (w == "probe") {
        s.probe = true;
    } else if (w == "wizard") {
        app.wizard.open(app);
    } else if (w == "guide") {
        shell::open_guide(app);
    } else if (w == "layout" && shell::preset_index(arg) >= 0) {
        shell::apply_preset(shell::preset_index(arg));
    } else if (w == "sleep") {
        s.until_ns = SDL_GetTicksNS() + uint64_t(std::max(0, std::atoi(arg))) * 1000000ull;
    } else if (w == "drop") {
        // files dropped on the window together, separated by '|' (the rest of the line: paths may hold spaces)
        std::vector<std::string> paths;
        for (const char* p = line.c_str() + std::min<size_t>(line.size(), 5); *p;) {
            const char* bar = std::strchr(p, '|');
            paths.emplace_back(p, bar ? size_t(bar - p) : std::strlen(p));
            p = bar ? bar + 1 : p + std::strlen(p);
        }
        take_drop(app, paths);
    } else if (w == "workspace") {
        shell::show_workspace(app, std::strcmp(arg, "compare") == 0 ? App::Workspace::compare : App::Workspace::edit);
    } else if (w == "seek") {
        app.seek(std::atoll(arg));
    } else {
        app.log_line(2, "input script: cannot read \"" + line + "\"");
    }
    return true;
}

// The system's UI language for a first start: Chinese when the first preferred language is "zh" (SDL_GetPreferredLocales:
// GetUserPreferredUILanguages on Windows, LANG then LANGUAGE elsewhere).
// Dropped files: .tas files are imported together (App::request_imports); a project opens (the first one, after
// "save changes?"), and the .tas files dropped with it go into it.
void take_drop(App& app, const std::vector<std::string>& paths) {
    std::vector<std::string> tas;
    std::string project;
    for (const std::string& p : paths) {
        const bool is_tas = p.size() > 4 && (p.substr(p.size() - 4) == ".tas" || p.substr(p.size() - 4) == ".TAS");
        if (is_tas) tas.push_back(p);
        else if (project.empty()) project = p;
    }
    if (project.empty()) return app.request_imports(tas);
    app.after_saving([&app, project, tas] {
        if (app.open(project) && !tas.empty()) app.request_imports(tas);
    });
}

bool system_chinese() {
    int count = 0;
    SDL_Locale** locales = SDL_GetPreferredLocales(&count);
    bool zh = locales && count > 0 && locales[0]->language && SDL_strcmp(locales[0]->language, "zh") == 0;
    SDL_free(locales);
    return zh;
}

std::string window_title(App& app) {
    std::string path = bts_project_path(app.project);
    std::string name = path.empty() ? ui::tr("unsaved project", "未保存的工程") : path.substr(path.find_last_of("/\\") + 1);
    return name + (bts_project_dirty(app.project) ? " *" : "") + " — Ballance TAS Studio";
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    if (!parse(argc, argv, a)) {
        std::fputs(kUsage, stderr);
        return 2;
    }
    const bool shot = !a.screenshot.empty();

    bts_init_options init{sizeof init, a.config_dir.empty() ? nullptr : a.config_dir.c_str()};
    std::string init_error = bts_init(&init) == BTS_OK ? "" : bts_last_error();
    if (bts_api_version() != BTS_API_VERSION) {
        std::fprintf(stderr, "btstudio-gui: library API version %u, expected %u\n", bts_api_version(), BTS_API_VERSION);
        return 1;
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "btstudio-gui: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    // OpenGL 3.2 core, forward compatible: the same context on Windows, Linux and macOS.
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    float scale = shot ? a.scale : 1.0f;
    int width = a.width, height = a.height;
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN;
    // A screenshot run's window is never shown, and it must never take the foreground either (the user works beside
    // it): WS_EX_NOACTIVATE keeps it out of the window Windows activates when the one in front closes or is minimized.
    // Its input comes from --input, not from a focus.
    if (shot) flags |= SDL_WINDOW_NOT_FOCUSABLE;
    if (!shot) {
        SDL_DisplayID display = SDL_GetPrimaryDisplay();
        scale = SDL_GetDisplayContentScale(display);
        if (scale <= 0) scale = 1.0f;
        SDL_Rect usable{};
        width = int(float(width) * scale);
        height = int(float(height) * scale);
        if (SDL_GetDisplayUsableBounds(display, &usable)) {
            width = std::min(width, usable.w * 9 / 10);
            height = std::min(height, usable.h * 9 / 10);
        }
        flags |= SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    }
    SDL_Window* window = SDL_CreateWindow("Ballance TAS Studio", width, height, flags);
    SDL_GLContext context = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!context) {
        std::fprintf(stderr, "btstudio-gui: no OpenGL 3.2 context: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_MakeCurrent(window, context);
    SDL_GL_SetSwapInterval(shot ? 0 : 1);
    if (!gl::load()) {
        std::fprintf(stderr, "btstudio-gui: OpenGL functions missing\n");
        return 1;
    }
    if (!shot) {
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        SDL_ShowWindow(window);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;  // no multi-viewports: nothing leaves the main window
    // The layout is per user, beside the core's settings file; never written by a --screenshot run.
    std::string ini;
    io.IniFilename = nullptr;
    if (!shot && *bts_config_dir()) {
        std::string dir = bts_config_dir();
        SDL_CreateDirectory(dir.c_str());
        ini = dir + "/gui-layout.ini";
        io.IniFilename = ini.c_str();
    }
    // No layout file yet: the first start (or the layout was deleted). The welcome guide opens once the setup wizard,
    // if any, has closed.
    const bool first_start = !ini.empty() && !SDL_GetPathInfo(ini.c_str(), nullptr);

    auto app = std::make_unique<App>(AppOptions{window, a.engine, a.game_root, a.render_engine, a.engine_args,
                                                    a.ask_level < 0 ? !shot : a.ask_level != 0});
    // The log in a file beside the settings (a --screenshot run's too, in its --config-dir).
    if (*bts_config_dir()) app->open_log_file(bts_config_dir());
    if (!init_error.empty()) app->log_line(3, init_error);
    if (!a.lang.empty()) app->chinese = a.lang == "zh";
    shell::install(*app);
    if (const int p = shell::preset_index(a.layout); p >= 0) shell::choose_preset(p);
    else ImGui::LoadIniSettingsFromDisk(a.layout.c_str());
    float applied = scale * app->ui_scale;  // the display's scale and the user's (Settings)
    ui::setup(applied);
    // The language can change from the menu or Settings; fonts change only between frames.
    auto apply_language = [&] {
        if (ui::chinese() != app->chinese && !ui::set_chinese(app->chinese))
            app->log_line(2, "no Chinese font found on this system; Chinese text shows as '?'");
    };
    apply_language();
    ImGui_ImplSDL3_InitForOpenGL(window, context);
    ImGui_ImplOpenGL3_Init("#version 150");

    gl::Target target;
    if (shot) {
        int fw = 0, fh = 0;
        SDL_GetWindowSizeInPixels(window, &fw, &fh);
        if (!target.create(fw, fh)) {
            std::fprintf(stderr, "btstudio-gui: no off-screen target\n");
            return 1;
        }
    }

    // The setup wizard (docs/gui.md): when the x87-soft backend cannot run with these options and settings. A launcher
    // that passes both --engine and --game-root has set up the run itself. The file named here opens after it.
    auto open_file = [&app, file = a.file, level = a.level] {
        if (!file.empty()) app->open(file, level);
        app->bind_overrides();  // --engine / --game-root are now the started project's backend's
    };
    auto start_up = [&app, open_file, launcher = !a.engine.empty() && !a.game_root.empty(), lang = a.lang, first_start] {
        if (!app->setup().ready && !launcher) {
            const char* l = nullptr;
            if (lang.empty() && !(bts_settings_get("language", &l) == BTS_OK && l && *l)) app->chinese = system_chinese();
            app->wizard.open(*app, open_file);
        } else {
            open_file();
        }
        if (first_start) shell::open_guide(*app);
    };
    // A settings file of an older version: the shell asks first whether to migrate it or to clear and restart, and
    // starts once it is migrated (docs/gui.md, "Settings from an older version").
    const char* mark = "";
    int32_t settings_state = BTS_SETTINGS_NO_FILE;
    if (init_error.empty() && bts_settings_version(&mark, &settings_state) == BTS_OK &&
        settings_state == BTS_SETTINGS_OLDER && (a.ask_settings < 0 ? !shot : a.ask_settings != 0)) {
        app->settings_older = true;
        app->settings_older_version = mark;
        app->settings_then = start_up;
    } else {
        if (settings_state == BTS_SETTINGS_NEWER)
            app->log_line(1, std::string("the settings file was made by TAS Studio ") + mark + ", newer than this one");
        start_up();
    }
    for (size_t start = 0; start < a.focus.size();) {
        size_t comma = a.focus.find(',', start);
        if (comma == std::string::npos) comma = a.focus.size();
        shell::open_window(*app, a.focus.substr(start, comma - start).c_str());
        start = comma + 1;
    }

    Script script;
    if (!a.input.empty() && !load_script(a.input, script)) app->log_line(3, "cannot read the input script " + a.input);

    // Screenshot: wait for the runs, play the input script (if any), then render a.frames more frames and capture the
    // last one.
    int settle = 0;
    bool waited = false, script_ran = false, capture_late = false;
    uint64_t capture_wait_ns = 0;
    script.timeout_s = a.timeout;
    double started = double(SDL_GetTicksNS()) * 1e-9;
    uint64_t last = SDL_GetTicksNS();
    std::string title;
    int rc = 0;
    std::vector<double> frame_ms;  // screenshot: the cost of the UI frames after the runs (CPU and GL submission)
    bool dropping = false;         // between a drop's BEGIN and COMPLETE
    std::vector<std::string> dropped;
    // While playing: each second's UI frames, longest swap and the Game View's state at the debug level, and at the
    // info level when the frames were few.
    uint64_t pace_since = 0, pace_swap_max = 0;
    int pace_frames = 0;
    while (!app->quit) {
        if (!shot && !app->playing && !app->busy() && !win::game_view_waiting(*app) && !app->setup_busy() &&
            !win::force_moving() && !win::scripts_moving())
            SDL_WaitEventTimeout(nullptr, 100);
        if (shot && app->busy()) bts_session_wait(app->session, 20);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (shot) continue;
            // Moved to a display with another scale: sizes and fonts follow (between frames).
            if (e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) {
                float s = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(window));
                if (s > 0) scale = s;
            }
            if (e.type == SDL_EVENT_QUIT ||
                (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(window)))
                app->after_saving([&] { app->quit = true; });
            // A drop of several files comes as BEGIN, one FILE each, COMPLETE: they are taken together.
            if (e.type == SDL_EVENT_DROP_BEGIN) dropping = true, dropped.clear();
            if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) dropped.emplace_back(e.drop.data);
            if ((e.type == SDL_EVENT_DROP_COMPLETE || (e.type == SDL_EVENT_DROP_FILE && !dropping)) && !dropped.empty()) {
                take_drop(*app, dropped);
                dropped.clear();
            }
            if (e.type == SDL_EVENT_DROP_COMPLETE) dropping = false;
        }
        if (!shot && (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)) {
            SDL_Delay(20);
            app->poll();
            continue;
        }

        uint64_t now = SDL_GetTicksNS();
        app->poll();
        const double poll_ms = double(SDL_GetTicksNS() - now) * 1e-6;
        app->advance(double(now - last) * 1e-9);
        last = now;
        apply_language();
        if (applied != scale * app->ui_scale) ui::set_scale(applied = scale * app->ui_scale);
        if (std::string t = window_title(*app); t != title) SDL_SetWindowTitle(window, (title = t).c_str());

        bool scripted = shot && waited && script_step(script, *app);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        shell::draw(*app);
        ImGui::Render();
        int fw = int(io.DisplaySize.x * io.DisplayFramebufferScale.x);
        int fh = int(io.DisplaySize.y * io.DisplayFramebufferScale.y);
        if (shot) target.bind();
        gl::clear(fw, fh, ui::col::vec(ui::col::app_bg));
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (shot && waited) {
            double ms = double(SDL_GetTicksNS() - now) * 1e-6;
            frame_ms.push_back(ms);
            // A slow frame goes to the log with its time and the share of App::poll (the session's notices, the
            // games), so it can be matched with what happened around it.
            if (ms > 30) {
                char t[120];
                std::snprintf(t, sizeof t, "screenshot: slow UI frame %.1f ms (App::poll %.1f ms)", ms, poll_ms);
                app->log_line(0, t);
            }
        }
        if (!shot) {
            const uint64_t swap0 = SDL_GetTicksNS();
            SDL_GL_SwapWindow(window);
            const uint64_t t = SDL_GetTicksNS();
            if (app->playing) {
                if (!pace_since) pace_since = t, pace_frames = 0, pace_swap_max = 0;
                ++pace_frames;
                pace_swap_max = std::max(pace_swap_max, t - swap0);
                if (t - pace_since >= 1000000000ull) {
                    char line[300];
                    const ImVec2 m = ImGui::GetIO().MousePos;
                    std::snprintf(line, sizeof line,
                                  "playback: %s%d UI frames in %.1f s (longest swap %.0f ms), playhead %lld, mouse %s (%.0f, %.0f), "
                                  "focus %s; ",
                                  pace_frames < 20 ? "only " : "", pace_frames, double(t - pace_since) * 1e-9,
                                  double(pace_swap_max) * 1e-6, static_cast<long long>(app->frame),
                                  SDL_GetMouseFocus() == window ? "in" : "out", m.x, m.y,
                                  SDL_GetKeyboardFocus() == window ? "in" : "out");
                    app->log_line(pace_frames < 20 ? 1 : 0, line + win::game_view_report(*app));
                    pace_since = t, pace_frames = 0, pace_swap_max = 0;
                }
            } else {
                pace_since = 0;
            }
            continue;
        }

        double spent = double(SDL_GetTicksNS()) * 1e-9 - started;
        if (!waited) {
            if (app->busy() && spent < a.timeout) continue;
            if (app->busy()) app->log_line(2, "screenshot: runs still going after --timeout; capturing anyway");
            if (a.frame >= 0) app->seek(a.frame);
            waited = true;
            continue;  // this frame was drawn before the seek; the frames counted start with the next one
        }
        // A focus shows from the frame after it (the shell holds focuses back while the wizard is up).
        if (!app->focus.empty() && !app->wizard.is_open()) settle = 0;
        if (scripted) {
            settle = 0;
            script_ran = true;
            continue;
        }
        // The original game never ends by itself (it waits at the playhead): the capture waits until its picture of
        // the playhead is there, or the run ended, or it failed or was refused, at most --timeout from here; then it
        // is taken as it is, with the status line saying where the game was. Not while playing (a new target each
        // frame).
        if (app->original_game() && !app->playing && !win::game_view_settled(*app)) {
            if (!capture_wait_ns) capture_wait_ns = SDL_GetTicksNS();
            if (double(SDL_GetTicksNS() - capture_wait_ns) * 1e-9 < script.timeout_s) {
                settle = 0;
                continue;
            }
            if (!capture_late)
                app->log_line(2, "screenshot: the original game did not settle within --timeout; capturing anyway");
            capture_late = true;
        }
        // A script's last line may be a click, whose release reaches the windows a frame later: two frames after it.
        if (++settle < std::max(a.frames, script_ran ? 2 : 1)) continue;
        if (app->original_game()) std::fprintf(stderr, "game view: %s\n", win::game_view_report(*app).c_str());
        if (!a.save_layout.empty()) ImGui::SaveIniSettingsToDisk(a.save_layout.c_str());
        std::vector<uint8_t> rgba;
        if (target.read(rgba) && write_png(a.screenshot, rgba, target.width(), target.height())) {
            std::fprintf(stderr, "wrote %s (%dx%d)\n", a.screenshot.c_str(), target.width(), target.height());
            if (!frame_ms.empty()) {
                double sum = 0;
                for (double ms : frame_ms) sum += ms;
                std::sort(frame_ms.begin(), frame_ms.end());
                std::fprintf(stderr, "UI frames after the runs: %zu, %.2f ms mean, %.2f ms median, %.2f ms max\n",
                             frame_ms.size(), sum / double(frame_ms.size()), frame_ms[frame_ms.size() / 2],
                             frame_ms.back());
            }
        } else {
            std::fprintf(stderr, "btstudio-gui: cannot write %s: %s\n", a.screenshot.c_str(), SDL_GetError());
            rc = 1;
        }
        static const char* const kLevel[] = {"DEBUG", "INFO", "WARN", "ERROR"};
        for (const LogLine& l : app->log)
            std::fprintf(stderr, "%s %-5s %s\n", l.time.c_str(), kLevel[std::clamp(l.level, 0, 3)], l.text.c_str());
        break;
    }

    // Closing the engines may wait: an engine that had loaded is sent BYE and given up to 3 s to exit (a session's,
    // the Game View's, a setup probe's). The window goes at once, so closing the program does not look stalled.
    SDL_HideWindow(window);
    win::game_view_close();  // its render engines, and its texture while the GL context lives
    win::compare_views_close();
    app->set_original_game(false);  // the original game (~App closes it too): here, so a slow exit has no window
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImPlot::DestroyContext();
    const bool restart = app->restart_clear;
    if (restart) {
        app->log_line(1, "clearing the settings and starting again");
        io.IniFilename = nullptr;  // the layout is deleted, not written
    }
    ImGui::DestroyContext();  // writes the layout ini, which reads the App
    app.reset();
    SDL_GL_DestroyContext(context);
    SDL_DestroyWindow(window);
    if (restart) restart_cleared(argc, argv, ini);
    SDL_Quit();
    return rc;
}
