// The dockable windows of design 13. Each draws the inside of its window from the App and issues edits through the C
// API; the shell does Begin / End, the title and the docking (docs/gui.md, "Window contract").
#pragma once

#include <btstudio/btstudio.h>
#include <imgui.h>

#include <string>
#include <vector>

struct App;

namespace win {

void timeline(App& app);
void frame_inspector(App& app);
void game_view(App& app);
void map(App& app);
// Force analysis: the ball at the playhead as a turned wire frame in a view the user turns, with the terms of its
// acceleration as arrows. Up to kForceWindows of these windows, each with its own view: force, force2, force3, force4
// (ids force_window_id).
constexpr int kForceWindows = 4;
void force_analysis(App& app);
void force_analysis2(App& app);
void force_analysis3(App& app);
void force_analysis4(App& app);
const char* force_window_id(int n);
// The Compare workspace's Force analysis: every record of the shared axis side by side, at the frame it shows at the
// Compare playhead, the views turned together.
void compare_force_analysis(App& app);
// A view cube turned a view in this UI frame or the last: it eases over several frames, so keep drawing.
bool force_moving();
void dashboard(App& app);
// The Script debugger (gui/windows/scripts.cpp, docs/gui.md "Script debugger"): the scripts of an object picked in the
// Game View, or of the whole level, drawn as their behavior graphs with each frame's activity; the object a pick gave.
void scripts(App& app);
void scripts_set_object(App& app, uint32_t object, const std::string& name);
bool scripts_moving();  // a row's Follow moved its view this UI frame or the last (keep drawing)
void compare(App& app);
// The Compare workspace (docs/gui.md, "Compare workspace"): every window shows the reference and the compared records
// at the shared axis' playhead (App::compare_axis).
void compare_map(App& app);
void compare_timeline(App& app);
void compare_dashboard(App& app);
void compare_views(App& app);
void compare_views_close();  // its render engines, when the window is not drawn
// The Compare picture has arrived for the playhead with the ghosts set now (as game_view_settled; screenshot scripts),
// and its state in one line.
bool compare_views_settled(App& app);
std::string compare_views_report();
// Bodies in the Compare workspace (docs/gui.md "Force analysis"): its Force analysis window's pick in the Compare
// picture (its aim button; again: cancel; playback stops), whether the picture can pick now (why not), the note the
// pick left, and the body the window analyses in record k of the axis (0: the reference): its report and collision
// shape from a render engine that stands in that record's world at the frame it shows (the picture's for the
// reference, a small one of its own for each compared record), or why there is none.
void compare_view_pick_start(App& app);
void compare_view_pick_cancel();
bool compare_view_picking();
const std::string& compare_view_pick_note();
bool compare_view_can_pick(const App& app, std::string* why);
bool compare_view_body(App& app, size_t k, uint32_t object, bts_view_body& out, std::string& why);
bool compare_view_shape(size_t k, uint32_t object, const float*& points, int32_t& point_count, const uint16_t*& triangles,
                        int32_t& triangle_count);
// The Game View's own camera (gui/windows/view_camera.cpp, bts_view_set_camera): the game's camera, its 90-degree
// turns, an orbit about the ball, or a free camera. Only the picture changes.
struct ViewCamera {
    enum Mode { game, turn90, orbit, free } mode = game;
    int quarter = 0;                         // turn90: quarter turns to the right (0..3)
    float drag = 0;                          // turn90: the sideways drag not turned yet, pixels
    float yaw = 0, pitch = 0, distance = 1;  // orbit
    float free_yaw = 0, free_pitch = 0;      // free: where it looks (0 = +z, 90 = +x; degrees below the horizontal)
    float pos[3] = {};                       // free: its place in the world while it does not follow
    float offset[3] = {};                    // free: its place relative to the ball while it follows
    bool follow = true, placed = false;
};
// What the view is asked for (r: the trace's record of the frame shown, for the ball; may be null).
bts_view_camera to_view_camera(const ViewCamera& c, const bts_trace_record* r);
// The mode combo and its buttons (90° turns) or Follow (free), on the current line.
void view_camera_controls(ViewCamera& c, const bts_trace_record* r);
float view_camera_controls_width(const ViewCamera& c);  // their width on one line, for a row that wraps
// The picture box's input, as the box's item (in place of a Dummy of its size), and the corner's note on the camera.
void view_camera_input(ViewCamera& c, ImVec2 p, ImVec2 size, const bts_trace_record* r);
void compare_records_popup(App& app);  // the toolbar's Compared records…: the reference and the compared
void records(App& app);
void settings(App& app);
void accuracy(App& app);

// The current state of a record's accuracy quirks, for the Records list and the toolbar: the number set away from
// their defaults, and a "QUIRKS" badge with a tooltip naming them (nothing when all are at their defaults; true when
// it was clicked).
int accuracy_changed(const App& app, bts_record_id record);
bool accuracy_badge(const App& app, bts_record_id record);
void log(App& app);
void engines(App& app);

// Ends the Timeline's key-paint undo group, if one is open. The shell calls it while the Timeline is not drawn and
// before an undo or redo, so the group never blocks them.
void timeline_end_paint(App& app);

// The Game View's render engines and picture: dropped when the window is closed (the shell) and at exit (main). The
// original game is the App's: it closes it itself when the window is closed (App::game_view_open).
void game_view_close();
// Called each UI frame while the Game View is open but not drawn (a hidden tab): it still follows a restart of the
// engines.
void game_view_hidden(const App& app);
// A changed setting waits for the user's restart of the engines: the session's (App::engine_settings_wait) or the
// open Game View's own.
bool engines_wait(const App& app);
// The Game View's render engine processes now (bts_view_engines; none while no view is open), for the Engines window.
void game_view_engines(std::vector<bts_engine_state>& out);
// Whether the Game View has nothing more coming for the playhead: its exact picture is shown (with checked: and
// compared with the session's trace), or the view failed, the frame is past the run's end and its last frame is
// shown, or there is no view or the window is not drawn. With the original game as the source: App::retail_settled
// and its picture uploaded. A screenshot script's "picture" line and a screenshot's capture wait for it.
bool game_view_settled(App& app, bool checked = true);
bool game_view_waiting(App& app);      // a view or game is open and not settled: keep drawing frames, do not sleep
std::string game_view_report(App& app);  // the source's state, picture frame and flags in one line (screenshot scripts)

// Bodies in the Game View's picture (bts_view_probe.h; docs/gui.md "Force analysis"): Force analysis window n's pick
// (its aim button; the same window again cancels; the Game View comes to the front and playback stops), whether the
// Game View can pick now (why not), the note the pick left (a click on a floor, ...), and a watched body's report with
// the picture shown and its collision shape (core space; a sphere has none).
// window kScriptPick: the Script debugger's pick (any body; its scripts)
constexpr int kScriptPick = -2;
void game_view_pick_start(App& app, int window);
void game_view_pick_cancel();
int game_view_picking();  // the window picking, -1 none
const std::string& game_view_pick_note();
bool game_view_can_pick(const App& app, std::string* why);
bool game_view_body(uint32_t object, bts_view_body& out);
// The Game View's render view while it is drawn (null: closed, a hidden tab, the original game) and the frame and
// flags of the picture it shows.
bts_view* game_view_handle();
bool game_view_picture(int64_t& frame, uint32_t& flags);
bool game_view_shape(uint32_t object, const float*& points, int32_t& point_count, const uint16_t*& triangles,
                     int32_t& triangle_count);
// The objects the open Edit Force analysis windows analyse (none for the ball: the Game View watches these), and a
// pick's outcome for window n (object 0: the player ball again).
std::vector<uint32_t> force_watches();
uint32_t compare_force_watch();  // the object the Compare Force analysis window analyses while open (0: the balls)
// window -1: the Compare workspace's window
void force_set_target(App& app, int window, uint32_t object, const std::string& name);
// The pick mode over a picture (the Game View's, the Compare picture's), as the picture box's item: a cross at the
// mouse over the picture and a banner over its bottom (head, the note under it). True when the picture was clicked,
// (fx, fy) the place in it from its top left, 0..1.
bool pick_overlay(const char* id, ImVec2 p, ImVec2 size, ImVec2 pic_at, ImVec2 pic, const char* head,
                  const std::string& note, float& fx, float& fy);

}  // namespace win
