// The frame around the windows: menu bar, toolbar, dock space and default layout, shortcuts, dialogs, and the window
// list. It owns no data; everything is in App.
#pragma once

#include "app.hpp"

#include <imgui.h>

#include <string>
#include <vector>

struct App;

namespace shell {

// The edges a window can be auto-hidden on (sidebars.cpp).
enum Edge : int { edge_none = -1, edge_left, edge_right, edge_bottom };

struct Window {
    const char* id;        // stable: the ImGui id ("Title###id"), the layout ini and --focus use it
    const char* en;
    const char* zh;
    void (*draw)(App&);
    ImGuiWindowFlags flags;
    bool open;
    bool compare = false;  // a window of the Compare workspace (else of the Edit workspace)
    bool visible = false;  // drawn last UI frame (open, its workspace shown, and its tab in front)
    bool floating = false; // not in a dock node last UI frame
    int hidden = edge_none;  // auto-hidden on this edge: a tab there, slid out over the layout on a click
    float hidden_size = 0;   // slid out: its width (sides) or height (bottom), as last dragged (0: a default)
    ImGuiID dock_before = 0; // the dock node it was in before it was hidden (its pin docks it there again)
    bool asked = false;    // opened by open_window (a menu, --focus) since the last reset: a first layout keeps it open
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

// Registers the layout ini's GUI preferences (window visibility, the layout preset, recent files). Before the first frame.
void install(App& app);

// Layout presets (layouts.cpp): each lays out both workspaces and says which windows are open.
struct Preset {
    const char* id;  // "standard", "picture", "compact", "analysis": the layout ini and --layout use it
    const char* en;
    const char* zh;
    const char* tip_en;
    const char* tip_zh;
};
const std::vector<Preset>& presets();
int preset();                          // the chosen one's index
int preset_index(const std::string& id);  // -1: none of that id
void apply_preset(int index);          // chooses it and lays both workspaces out with it (each when next shown)
void choose_preset(int index);         // only chooses it: the layout changes at the next reset
void reset_layout();                   // lays both workspaces out again with the chosen preset
void dock_space(App& app);             // the shown workspace's dock space (laid out first when due)
void before_window(Window& w);         // before a window's Begin: an overlay's place, a floating window's limits
ImGuiWindowFlags window_flags(const Window& w);  // its Begin flags (a slid-out window's added)
bool picture_mode(bool compare);       // the workspace's picture window draws the picture alone (Big picture)
ImGuiID dockspace_id(bool compare);    // the workspace's dock space
void dock_next(const char* id, ImGuiID node);  // the window goes into this dock node at its next Begin

// Auto-hidden windows (sidebars.cpp), as Visual Studio's tool windows.
bool slid_out(const Window& w);        // hidden and slid out now (drawn)
void slide_in();                       // slides the window out back to its tab
void auto_hide(Window& w, int edge);
void pin(Window& w, ImGuiID dockspace);  // docks it again: in the node it left, else in the dock space
void edge_strips(App& app);            // the edges' tabs; before the dock space, whose room they take
std::string window_title(const Window& w);  // its Begin title: the name, padded on a docked tab for the pin
bool docking_off(const Window& w);     // dragged over an edge band: ImGui's dock targets are off for it
void slide_out_place(Window& w);       // before a slid-out window's Begin: its place along its edge
void slide_out_header(Window& w);      // inside it: its name, Dock and Hide
void window_menu(Window& w);           // after a window's Begin: the right-click menu of its tab or title (Auto hide)
void window_pin(Window& w);            // after a window's Begin: the pin on its tab or title (Auto hide)
void edge_drop(App& app);              // after the windows: a dragged window dropped on an edge band is hidden there
void slide_out_end(App& app);          // after the windows: a click elsewhere slides it back
void hidden_prefs_read(const std::string& value);  // the layout file's Hidden= line
std::string hidden_prefs_write();
void after_window(Window& w);
ImVec2 view_size();                    // the main window's size, kept in the layout file for the floating windows
void set_view_size(ImVec2 size);
void focus_taken(const std::string& id);  // a window was focused: its tab in front, the preset no longer picks there          // inside it, after Begin: whether it floats; kept inside the main window

// The welcome guide (guide.cpp): what the windows are for, the layout presets, a tour of the windows.
void open_guide(App& app);
bool guide_open();
void draw_guide(App& app);
// One UI frame: everything between ImGui::NewFrame and ImGui::Render.
void draw(App& app);

}  // namespace shell
