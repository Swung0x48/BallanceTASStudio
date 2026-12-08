// The dockable windows of design 13. Each draws the inside of its window from the App and issues edits through the C
// API; the shell does Begin / End, the title and the docking (docs/gui.md, "Window contract").
#pragma once

#include <btstudio/btstudio.h>

struct App;

namespace win {

void timeline(App& app);
void frame_inspector(App& app);
void game_view(App& app);
void map(App& app);
void dashboard(App& app);
void compare(App& app);
void records(App& app);
void settings(App& app);
void accuracy(App& app);

// The current state of a record's accuracy quirks, for the Records list and the toolbar: the number set away from
// their defaults, and a "QUIRKS" badge with a tooltip naming them (nothing when all are at their defaults; true when
// it was clicked).
int accuracy_changed(const App& app, bts_record_id record);
bool accuracy_badge(const App& app, bts_record_id record);
void log(App& app);

// Ends the Timeline's key-paint undo group, if one is open. The shell calls it while the Timeline is not drawn and
// before an undo or redo, so the group never blocks them.
void timeline_end_paint(App& app);

}  // namespace win
