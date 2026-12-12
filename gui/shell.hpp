// The frame around the windows: menu bar, toolbar, dock space and default layout, shortcuts, dialogs, and the window
// list. It owns no data; everything is in App.
#pragma once

#include "app.hpp"

#include <imgui.h>

#include <string>
#include <vector>

struct App;

namespace shell {

struct Window {
    const char* id;        // stable: the ImGui id ("Title###id"), the layout ini and --focus use it
    const char* en;
    const char* zh;
    void (*draw)(App&);
    ImGuiWindowFlags flags;
    bool open;
    bool compare = false;  // a window of the Compare workspace (else of the Edit workspace)
    bool reset_open = true;  // open after "Reset layout" (else closed: the windows opened on demand)
    bool visible = false;  // drawn last UI frame (open, its workspace shown, and its tab in front)
};
std::vector<Window>& windows();
// Opens it and brings it to the front, its workspace shown ("wizard": the setup wizard).
void open_window(App& app, const char* id);
// Opens it docked into a dock node (a window's GetWindowDockID; 0: where it was last, or floating) and brings it to
// the front.
void open_window_beside(App& app, const char* id, ImGuiID dock);
bool window_open(const char* id);
// Shows a workspace: its windows and its layout.
void show_workspace(App& app, App::Workspace ws);
// Opens Settings on its User tab, scrolled to a row and lit for a moment (a setting key, e.g. "game_root.x87soft").
void open_settings(App& app, const std::string& row = "");
// "Setup wizard…" and "Settings…" buttons on one line, for a message about a missing engine or game folder.
void setup_buttons(App& app, const std::string& row);

// Keyboard shortcuts. A user setting key.<id> overrides the default ("Ctrl+S", "K", "Period", ...).
struct KeyAction {
    const char* id;
    const char* en;
    const char* zh;
    const char* chord;     // default
};
const std::vector<KeyAction>& key_actions();
ImGuiKeyChord key_chord(const char* action);
// An arrow key or Space, with or without Shift: the keys the Timeline's key paint takes (Shift is one of them).
bool is_paint_key(ImGuiKeyChord chord);
bool parse_chord(const std::string& text, ImGuiKeyChord* out);

// Registers the layout ini's GUI preferences (window visibility, display rate, recent files). Before the first frame.
void install(App& app);
void reset_layout();
// One UI frame: everything between ImGui::NewFrame and ImGui::Render.
void draw(App& app);

}  // namespace shell
