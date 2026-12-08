# btstudio-gui — the GUI

The GUI is a front end on the core library: SDL3, OpenGL 3.2 core, Dear ImGui (docking branch) and ImPlot
(design.md §1, §13). It reaches the core only through the C API in `core/include/btstudio/btstudio.h`, like the CLI.
It holds no simulation, file-format or analysis code.

## Build and run

The GUI is off by default. Turn it on with `-DBTS_BUILD_GUI=ON`; it needs the submodules `third_party/SDL`,
`third_party/imgui` and `third_party/implot` (`git submodule update --init`).

```
cmake -S . -B <build dir> -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBTS_BUILD_GUI=ON
cmake --build <build dir> --target btstudio-gui
<build dir>/bin/btstudio-gui [FILE] [options]
```

On Windows, configure from a shell where `vcvarsall.bat x64` has run (MSVC x64). SDL3 is built static from
`third_party/SDL`, so the executable needs only `btstudio.dll` (or `libbtstudio.so` / `.dylib`) beside it. On Linux,
SDL needs the X11 and/or Wayland development packages at build time.

| Option | Meaning |
|---|---|
| `FILE`, `--open FILE` | a project (`.btsproj`) or a record (`.tas`) to open; a `.tas` opens in a new in-memory project |
| `--level N` | the level of a `.tas`, taken without asking. Without it the import dialog always asks (a `.tas` does not hold its level), preset to the level guessed from the file or folder name (`SR01…`, `HS05…`, `Level_3`) when there is one, else to 1. A `--screenshot` run takes a guessed level without asking unless `--ask-level 1` is given |
| `--config-dir DIR` | the user settings and layout directory (default: the core's per-user config directory) |
| `--engine EXE`, `--game-root DIR` | override the user settings `engine.<backend>` and `game_root.<backend>` for this run, for the backend the run started with only: the backend of the project the command line opened (x87-soft without a file). After a switch to the other backend its settings (or its bundled engine) are used, and switching back uses the options again. `--game-root` also feeds the Game View, whatever backend it belongs to |
| `--render-engine EXE` | the Game View's render engine (overrides the user setting `engine.render`) |
| `--lang en\|zh` | UI language for this run |

The user settings (engine per backend, the render engine `engine.render`, Ballance game folder per backend, pool
size, language, key bindings, the Game View picture size `view.size`) are set in the setup wizard, the Settings window
and the Game View and stored by the core (`bts_settings_*`). An empty engine setting means the engine bundled beside
the core library (docs/core.md, "Engines and setup"). The Game View display rate is the project setting `view.display_rate`. The dock
layout, the open windows and the recent files are kept in `gui-layout.ini` beside the core's settings file.

### Screenshot mode (the smoke check)

```
btstudio-gui [FILE] --screenshot OUT.png [--frames N] [--size WxH] [--scale S] [--layout default|FILE.ini]
             [--save-layout FILE] [--focus ID[,ID...]] [--frame K] [--timeout S] [--config-dir DIR]
             [--engine EXE --game-root DIR] [--input SCRIPT]
```

The window stays hidden and the GUI draws into an off-screen framebuffer. It waits until no run is running or due
(at most `--timeout`, default 300 s), moves the playhead to `--frame`, renders `--frames` more frames after the seek
(default 3; at least two after an `--input` script, whose last click lands a frame later), writes the PNG, prints the
log to stderr and exits (0 on success). It never reads or writes the user's layout file; `--layout FILE.ini` loads a
saved layout instead of the default one, and `--save-layout FILE` writes the layout at the capture. `--focus` opens
windows by id and brings their tabs to the front, one per frame, before the capture. The capture is at display scale
1 unless `--scale S` (0.5 to 4) is given; the size stays `--size` pixels.

Besides the log, stderr gets one line on the UI frames drawn after the runs ended: their count and the mean, median
and largest time each took (CPU and GL submission). With a large `--frames` it measures a window's cost. On Windows
the executable is a GUI program with no console of its own: read stderr through a pipe or a redirect (`2>&1 | ...`).

Every automated run must pass `--screenshot` (a run without it shows a window on the desktop), and should use a
scratch `--config-dir` so it does not touch the user's settings. A run with an empty `--config-dir` and without both
`--engine` and `--game-root` (or a bundled engine and a game folder that passes) opens the setup wizard first; the
capture does not wait for it, so such a run shows the wizard unless its script finishes or leaves it.

`--input SCRIPT` drives the mouse and keyboard, so drags, menus and shortcuts can be checked. The script starts after
the runs have ended and the playhead has moved to `--frame`; it runs one line per UI frame, and the capture follows
its last line. Coordinates are window pixels (the capture's pixels). Lines:

| Line | Effect |
|---|---|
| `move X Y` | the mouse moves there |
| `down [left\|right\|middle]`, `up [...]`, `click [...]` | a button press, release, or both |
| `wheel DY [DX]` | wheel notches (positive DY = up) |
| `key CHORD` | a key pressed and released, e.g. `Ctrl+C`, `Delete`, `M`, `Period` (names as in Settings → User) |
| `hold CHORD`, `release CHORD` | a key, or `Ctrl`, `Shift` or `Alt` alone, held down or let go |
| `text STRING` | the rest of the line typed into the focused text field |
| `wait N` | N UI frames with no input |
| `idle` | wait until no run is running or due (after an edit, for a re-simulated trace) |
| `picture` | wait until the Game View shows the playhead's exact picture, compared with the session's trace (or failed, or, past the run's end, the run's last frame); at once when the Game View is not drawn (closed or a hidden tab). Prints a `picture:` line with the view's state, frame and flags to stderr (`not drawn ...` when the Game View was not drawn) |
| `seek K` | move the playhead to frame K |
| `sleep MS` | keep drawing frames for MS milliseconds of wall time (`wait N` counts frames, which in a screenshot run are not a time) |
| `probe` | wait until no game folder check (the wizard's, Settings') and no engine probe of the wizard is running |
| `wizard` | open the setup wizard (as Help → Setup wizard…; `--focus wizard` does the same at start) |
| `# ...` | a comment |

ImGui spreads a press and a release given on one line over two frames, so `click` works. A menu opens only after
the mouse has rested on it for a frame or two: put `wait 2` after a `move` onto a menu item.

Example, a reference record simulated and the Records tab in front:

```
btstudio-gui <reference dir>/SR01_1_14_457_264/record.tas --engine <engine> --game-root <game copy> \
    --config-dir <scratch>/cfg --focus records --frame 9216 --screenshot shots/sr01.png
```

## Source layout

| File | Content |
|---|---|
| `gui/main.cpp` | arguments, SDL window, GL context, ImGui and ImPlot set-up, the main loop, `--screenshot` |
| `gui/app.hpp`, `app.cpp` | `App`: the project, the session, the current record and playhead, the shared view state, the log, actions, the setup state |
| `gui/setup.hpp`, `setup.cpp` | the setup wizard, the game folder check off the UI thread (`setup::FolderCheck`) and the engine probe (`setup::Probe`) it shares with Settings |
| `gui/shell.hpp`, `shell.cpp` | menu bar, toolbar, dock space and default layout, shortcuts, the import / unsaved / about dialogs, the window list |
| `gui/ui.hpp`, `ui.cpp` | the mockups' colours, fonts, `tr()`, the names of balls, contacts and events, number formats, badges, vector icons, toggle buttons, the transport buttons |
| `gui/reading.hpp`, `reading.cpp` | the playhead's frame as the Dashboard and the Frame Inspector read it (`App::reading()`), and the GUI's PSI phase rule |
| `gui/gl.hpp`, `gl.cpp` | RGBA textures for pictures (`gl::Texture`), the off-screen target |
| `gui/windows/windows.hpp` | the window functions |
| `gui/windows/<name>.cpp` | one window each: `timeline`, `frame_inspector`, `game_view`, `map`, `dashboard`, `compare`, `records`, `settings`, `accuracy`, `log` |

## The frame

Each UI frame, in this order:

1. SDL events go to ImGui.
2. `App::poll()`: results of file dialogs run their callbacks; the session's notices are merged (`bts_session_poll`)
   and turned into log lines; `App::changes` is raised if anything came.
3. `App::advance(dt)`: the playback clock moves the playhead by `dt × playback speed` of game time, frame by frame
   using the record's deltas.
4. `shell::draw()`: shortcuts, menu bar, toolbar, dock space, then every open window, then the modal dialogs.
5. Render. In screenshot mode, into the off-screen target.

## Window contract

A window is one function `void win::<name>(App& app)` in `gui/windows/<name>.cpp`. The shell calls `Begin` with the
title `"<translated title>###<id>"` and `End`; the function draws only the inside. It runs only when the window is
visible. A window agent edits only its own file. If a window needs something from the shell or `App` that is not
there, ask for it rather than adding a parallel mechanism.

### What a window may read and write

| `App` member | Read | Write |
|---|---|---|
| `project`, `session` | yes, to call the C API | never close or replace them |
| `record` | the current record (0 = none) | through `select_record(id)` |
| `frame`, `playing` | the playhead | through `seek()`, `step()`, `toggle_play()`; `seek()` and `step()` stop playback, so every click, scrub or jump the user makes stops it, in every window |
| `selection` | frame range and tracks (`BTS_TRACK_*`) of the current record | yes |
| `hover_frame` | the frame under the mouse in any window last UI frame (-1 = none), e.g. to mark it on the map | report yours with `hover(f)` every frame the mouse is over a frame |
| `drag_mode` | `BTS_MOVE_OVERWRITE` / `BTS_MOVE_RIPPLE` | the timeline's toolbar |
| `compare_reference`, `compare_other` | the Compare pair (`compare_other` is the first compared record; see Compare) | yes; the App writes them into the project's `compare.*` settings |
| `changes` | a counter: rebuild caches when it moves | raised by `edited()` |
| `log` | the lines | add with `log_line()` |
| `display_rate`, `chinese` | preferences | Settings |

`frame` is always inside the current record (`[0, frames)`, 0 when it is empty) and `selection` always lies inside
it: the App clamps both at the start of every frame and after every edit, undo and redo made through it.

Per-window UI state (zoom, scroll, open popups, cached textures) lives in a `static` struct in the window's own file,
in an anonymous namespace.

The `Begin` flags of each window are fixed in the shell's window list (`shell.cpp`, `windows()`): the Timeline, Map
and Game View have no scrollbar and no mouse-wheel scrolling of the window, so they can use the wheel for zoom;
the others scroll normally. Ask the shell owner to change a window's flags.

### Issuing edits

Windows call the C API's edit functions directly; the session follows the project's edits by itself (it re-simulates
the record from the edit point, or hands an edit ahead of the playhead to the running engine). Wrap every edit in
`App::edited`, which logs a failure and raises `changes`:

```cpp
app.edited(bts_edit_set_keys(app.project, app.record, first, count, BTS_KEY_SHIFT, BTS_KEY_SHIFT), "set keys");
```

A drag is one undo step: `bts_edit_begin` at the start, edits while dragging, `bts_edit_end` on release, or
`bts_edit_abort` on Escape. Undo and redo are `app.undo()` / `app.redo()` (Edit menu, Ctrl+Z / Ctrl+Y).

### Getting trace data

- `app.trace(id)` returns the record's `bts_trace*` in the session, or null when there is no session. Fetch it again
  every UI frame and never keep it, nor any view, string or array taken from it: `bts_session_poll` (step 2 of the
  next frame) and every edit, undo or redo of the record change it.
- `bts_trace_info_get` gives the state, `frames` (current and stale), `valid_frames` (of the current version), SR,
  the finish frame and errors. Frames in `[valid_frames, frames)` are stale: draw them dimmed (design 8.3).
- `bts_trace_frame(t, i, &record)` gives one frame's record; `bts_trace_channel(t, "speed", first, count, out)` fills
  doubles for a range (NaN where a value does not exist); `bts_channel_count` / `bts_channel_at` list the channels.
- Events: `bts_trace_event_count`, `bts_trace_event` (sorted by frame, stale ones flagged).
- Level data: `app.level_data(level)` returns null until the session has exported the level (`BTS_NOTICE_LEVEL`).
- Comparisons against `compare_reference`: `app.comparison(other, &serial, &error)`, one per compared record, with
  the reference's markers as split points; `app.comparison()` is the Compare pair's. Each is recomputed when either
  trace or the markers change (at most every 0.25 s while one is running), so the Map, the Dashboard and Compare share
  one `bts_compare` per change. Null until both have frames, or when the core cannot compare (`error`). `serial` moves
  with every recomputation: a window that copies data out of a comparison copies again when it moves. The comparisons
  belong to the App: do not free them. One no window asked for in 5 s is dropped.
- The playhead's frame of the current record: `app.reading()` (see Dashboard and Frame Inspector).
- The record's own frames: `bts_record_frames`, `bts_record_clips` (per key), `bts_record_rate_runs`. These views
  stay valid until the record changes, which can happen in your own window's edit call: fetch again after an edit.
- Anything expensive derived from a trace (a map image, a long channel array) is cached in the window and rebuilt when
  `app.changes` moves (and the record or level changed). While a trace is RUNNING, `changes` moves every frame:
  rebuild at most a few times a second then, and once more when the run ends. `bts_map_render` returns RGBA; upload it into a
  `gl::Texture` and draw it with `ImGui::Image(tex.id(), size)`.

### Look and text

- Colours: `ui::col::*` are the mockups' colours (`ui::col::vec()` for ImGui styles, `ui::col::rgb()` for draw lists).
  Key tracks and map symbols have their own (`key_up`, `score_ball`, `checkpoint`, ...).
- Sizes: write widths, heights, gaps and offsets in multiples of `ImGui::GetFontSize()` or `GetFrameHeight()` (or
  `CalcTextSize` plus padding), not pixels, so they follow the display scale. Check with `--scale 1.5` and `--scale 2`
  shots: scale 1 hides fixed pixel sizes.
- Fonts: the UI font is the default; `ui::push_mono(size)` / `ui::pop_font()` for numbers, frames and times. Sizes go
  through ImGui 1.92's `PushFont(font, size)`, so any size is crisp. The size is unscaled: write
  `ImGui::GetStyle().FontSizeBase * k`, never `GetFontSize() * k`, which has the display scale in it already and
  would apply it twice. (Draw-list calls such as `AddText(font, size, ...)` and `CalcTextSizeA` take final pixels, so
  `GetFontSize() * k` is right there.)
- Names: `ui::ball_name`, `ui::contact_name`, `ui::airborne` and `ui::event_text` / `ui::event_colour` give the one
  wording of balls, contact kinds and trace events in both languages; every window uses them. The stopper contact keeps
  the English word, as BallanceMMO's glossary-zh.md does (护栏 is a railing, a rail; 挡板 is a mechanism, 双向挡板).
- Controls: `ui::toggle_button(label, on, look)` for on / off buttons (chip, segment, or the quiet segment of the
  Timeline's drag mode); `ui::transport(app, id)` for the playback buttons (the toolbar and the Game View);
  `ui::kRates` and `kSpeeds` (app.hpp) are the rates and playback speeds every menu offers, `ui::speed_label` names a
  speed.
- Numbers: `ui::frames(n)` writes "20 587", `ui::seconds(ms)` writes "34.913 s", `ui::rate_label(fps)` writes
  "264 fps · 2x · 2 frames/PSI".
- Small helpers: `ui::badge`, `ui::note` (dim wrapped text), `ui::tip` (hover tooltip), `ui::icon_button` and
  `ui::draw_icon` (play, pause, arrows: drawn with the draw list, so they never depend on a font). The Keys display
  draws the arrow keys as the keyboard's inverted T (up above down, left and right beside down), as the Main mockup
  shows; use `ui::draw_icon` with `Icon::up` / `down` / `left` / `right` for the arrows.
- Text: every string the user sees goes through `tr("English", "中文")`, written inline at the call site. Chinese uses
  the game's terms (docs/design.md §2): 分数球 score ball, 生命球 extra life, 盘点 checkpoint, 变球器 trafo,
  小节 sector, 飞船 airship, 机关 mechanism, 钢轨 rail, 死亡区 death zone. Format strings keep the same `%`
  arguments in both languages.
- Fonts come from the system at run time (nothing is bundled): Segoe UI, Segoe UI Symbol and Consolas on Windows;
  Helvetica, Apple Symbols and Menlo on macOS; Noto Sans or DejaVu on Linux (the Debian / Ubuntu, Arch and Fedora
  paths). A CJK font is merged in at start in either UI language, so a typed path or a record name with Chinese
  characters reads in the English UI too: Microsoft YaHei on Windows; Hiragino Sans GB or STHeiti on
  macOS (PingFang is not in /System/Library/Fonts on recent macOS, so it is not tried); Noto Sans CJK (Fedora:
  `google-noto-sans-cjk-fonts`, not the variable `-vf` package) or WenQuanYi on Linux. Without one, Chinese text
  shows as '?' and, when Chinese is chosen, the log says so. The macOS and Fedora paths are untested. The atlas
  rasterises glyphs on first use, so the cost is the font file held in memory: on one Windows machine (Microsoft
  YaHei, 19.7 MB) a `--screenshot` run with no record took 309-369 ms with it and 306-457 ms without (6 and 10 runs,
  no difference beyond the noise), with a peak working set of 102.3-102.9 MB against 82.9-84.0 MB. So it is loaded at
  start, not on first need.
- The display scale is read at start, and again when the window moves to a display with another scale
  (`SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED`): sizes and font scale follow.

### The Game View's picture source

`gui/windows/game_view.cpp` drives the core's game view (docs/core.md "Game view"). The view is opened when the
window is first drawn with the headless source chosen (the render engine: `--render-engine`, else the user setting
`engine.render`, set in Settings → User, else the bundled one; the game folder: `--game-root`, else `game_root.x87soft`), and closed when
the window is closed (the shell calls `win::game_view_close`) or the GUI exits. A change of the engine, the game folder
or the picture size reopens it. Each UI frame the window sets the target to the playhead (`BTS_VIEW_FOLLOW` while
playing) and polls; neither call waits, and the main loop does not sleep while the view still waits for a picture
(`win::game_view_waiting`).

- The picture (RGBA8, row 0 at the top) goes into a `gl::Texture` when its serial changes, while playing at most
  `display_rate` times per second, and is drawn letterboxed under the trace's score and SR.
- The badge: EXACT (the engine's own frame), PREVIEW (posed: ball and camera from the trace, the rest another frame's;
  also written on the picture), OTHER FRAME (the last picture, until the playhead's arrives; its frame is written on the
  picture), NO PICTURE. DIFFERS FROM TRACE when the core found the render run different from the session's trace.
- The size combo offers 640 x 480 to 1440 x 1080, all 4:3, the game's shape (the user setting `view.size`; default
  960 x 720). There is no other shape.
- The status line under the picture: starting, replaying to frame N with the percentage, the frame and the time its
  picture took, playing, past the run's end (with the run's last frame shown, OTHER FRAME, and its number in the
  line), or the failure with its reason. After a failure the next seek (a click or drag on the scrub bar or the
  Timeline, a frame key, Home / End) starts a new render engine; after "made no progress" (a hung engine) pressing
  play does too. A new record or an edit also starts one. With no render engine it gives the core's reason (the setting and the
  bundled path looked at), also inside the picture area, with the "Setup wizard…" and "Settings…" buttons (Settings
  opens on the render engine row). The line wraps at the window's width (a reason that names a path is long); the
  picture gets the height its lines leave.
- The check against the session's trace starts again whenever the session changes (`bts_view_poll` is given the
  session in use every frame; a backend switch or a restart opens a new one), so a verdict of one backend never stays
  on the other's. A script's `picture` line waits for that check only while the record has a trace that can reach the
  frame: with no session (the project's backend is not set up) or after a failed run it takes the picture as it is,
  flagged UNCHECKED.
- While the x87-soft setup has no Ballance game folder that passes the check (`App::setup()`), the view is not
  opened at all: a bundled render engine would start and fail for want of a game folder. The picture area says
  "Not set up" with the same two buttons (Settings on the game folder row).

### Dashboard and Frame Inspector

Both show the frame at the playhead from one shared reading, `app.reading()` (`gui/reading.cpp`), so they always show
the same frame, and the Frame Inspector's header and editors show the frame its fields are of.

- The raw part (`bts_trace_frame`, the raw channels at the frame, the frame's events and contact names) is read again
  whenever the frame, the record or `changes` moved. It is cheap, so stepping and playing while a run streams in
  never lag.
- Derived channels are the expensive part: the first read after the trace changed makes the core compute each one
  over the whole trace. The reading copies every derived channel for a window around the playhead (2 048 frames
  before, 6 144 after), again when `changes` moved, but at most four times a second while the trace runs. Frames in
  the window read from the copy; a frame outside it, or one simulated again since the copy (it was stale then),
  shows "…" for its derived values until the next copy (at most 0.25 s). So at the head of a streaming run (playback
  speed "unlimited") the derived values show only on the frames a copy lands on.
- A frame in the stale part is marked STALE and drawn dimmed; a frame the trace does not reach yet is NOT SIMULATED.

- The Dashboard's keys are the keys the trace executed (the record's where the trace has no frame). The Frame
  Inspector's delta, rate and keys are the record's own and editable. The delta and rate fields commit when they lose
  focus after an edit, to the frame they were opened on: `bts_edit_set_frames` for the delta, `bts_edit_set_rate`
  (keep frames) for the rate, one undo step each. Each key cap is one `bts_edit_set_keys` on that frame.
- The Frame Inspector lists every channel of `bts_channel_at`, with vector components folded into one row, in groups.
  Contacts past `contact_count` are hidden. Its context menu and its Copy all button copy at full precision
  (`%.17g`), tab-separated.
- Three readings rest on **assumptions** (the first two are now core channels, `psi_phase` and `camera_quarter`, with
  the same rules; the Dashboard still computes the camera reading itself, with the offset in degrees):
  - **PSI phase** (`psi_phase()` in reading.hpp, also the Map's colouring): n is the core's `psi_phase` channel
    (docs/core.md); above 132 fps it shows `n / k` with k = fps / 132, at 132 fps and below the PSIs the frame ran.
  - **Camera**: `camera_yaw`'s nearest quarter turn Q0..Q3 and the offset from it in degrees.
  - **Pressure bar**: full scale is the 99th percentile of the record's positive `pressure` values (SR01: about 54,
    while single spikes reach 190).
- **Sector time** is SR time since the last `BTS_EV_SECTOR` at or before the frame (since the SR start in sector 1).
  When the current record is the Compare pair's `other`, the Dashboard also shows the comparison's Δt at the frame
  and the delta at the last split passed.
- **HS** is the core's `hs` at the frame; while small score balls are in flight (`hs_pending` > 0) the tile reads
  `hs + hs_pending` ("1949 + 120", the second part in a quieter colour). Tiles have a fixed size and the value keeps
  its size when the second part comes and goes; the second part is drawn smaller where the room after the value is
  short (down to 0.7 of the size, as in the default layout at 1600 × 1000), and anything past the tile is clipped. The tile's background is blended from its
  own colour towards `ui::col::score_glow` (0x9a6b06, the game's box interior measured under full glow) by the core's
  `hs_glow` at the frame, so it lights and fades on exactly the frames the game's score box does (docs/core.md), from
  the trace alone: scrubbing back, stepping and `--screenshot --frame K` give the same tile as playing to K. The
  numbers are frame f's, like the Points tile; the game's box shows Points of frame f − 1 (it changes on the frame of
  the score message, one frame after Points rises), so at a pickup the tile's split moves one frame before the box's
  number and its glow. The Game View's playback picture is a few frames behind the playhead, so while playing the
  tile can lead the picture by those frames.
- The Records window's HS cell and Compare's HS tile and split-table total show `hs_total` at the last valid frame
  (the score as the game counts it at the level end); the Records tooltip gives the parts. The log line of a finished
  run ends with "HS total (collected + pending in flight)", or "HS total" when nothing is in flight.

### Compare

The Compare window (design 12.3, the Compare mockup) compares one or more records with a reference. The first compared
record is `compare_other`, the pair the Map and the Dashboard show; further ones follow it in the project setting
`compare.others` (comma-separated names, which the App keeps when `compare_other` changes). The comparisons are the
App's (`app.comparison(id)`); the window copies the curves and splits out of each when its serial moves.

- Pickers: the reference, the compared records (click one to make it the first; × removes it) and Add (records of
  another level are disabled). Lines have colours by role: the reference grey, the first compared record blue, the
  others green, purple, ... (records all start with the same colour).
- Tiles, for the first compared record: final SR, Δt at the finish (the finish split takes the runs' SR, so it equals
  the SR delta when both finished), the largest loss in one split, the largest lateral offset, the number of stretches
  where the routes diverge (and the sectors they start in), and the headless HS.
- Charts over the distance s along the reference line, with one shared x range (wheel zooms, drag pans, double-click
  fits): Δt (NaN gaps where diverged), the distance between the balls at the same time, the lateral offset (+ = right
  of the reference, player view) and the speed of all records. Split positions are thin lines (labelled on the first
  chart), the first compared record's diverged stretches are shaded, the playhead is white and the hover cursor amber.
  Each line is drawn decimated: per pixel column of the visible range its smallest and largest value in their order
  along the line (and a NaN where the column has one, so Δt's gaps stay), one sample past each edge, kept until the
  line, the range or the plot width changes. The tooltip, the hover and the click read the full arrays. On HS12
  (65 252 frames, `--focus compare --frames 300`) a whole UI frame took 17 ms (one compared record) and 46 ms (two)
  on average before, and 3.6 ms and 3.9 ms after.
- Hovering a chart reports the current record's frame at that s with `hover()` (when the current record is the
  reference or a compared one); a click without a drag moves the playhead there (switching to the reference first when
  the current record is neither). The reference's s per frame is its `distance` channel, which equals the
  comparison's arc length (checked on SR01: 20 484 samples, largest difference 0).
- Split table: the time spent in each split (from the previous split the record reached) per record, the best time
  of the split in green, and per compared record the gain (the change of its delta since the previous split; blue =
  gained, orange = lost); then SR and the headless HS with their deltas. Rows are the union of all comparisons'
  splits in the reference's order; sectors read "1-2", as in the game.
- Beside the charts when the window is wide enough, else below them (the window then scrolls).

### Map

The Map (`gui/windows/map.cpp`, design 12.2, 13) draws from above with x to the right and z upward, as the core's
`bts_map_render` does, but as vectors with the draw list, so it stays sharp at any zoom (level 13: about 2 ms a frame).

- The level comes from the session's level data, so it appears after the first run of the level loads it. Floor, wood
  and rail triangles are drawn lowest first and shaded by height; walls seen edge-on are left out. When zoomed out,
  the rail tubes' long edges are drawn as lines, so thin rails stay visible. Death zones are faint red boxes. Objects
  use the mockup's symbols, and hovering one names it with its sector.
- Routes: the current record, the records ticked under Routes (same level), and in Δt mode the Compare pair. The
  current record is coloured by the chosen channel. The project's colour rule for the channel gives the palette and
  range; without one the palette is viridis and the range runs from the 2nd to the 98th percentile. Contact and ball
  type use fixed colours per kind. Two colourings are the GUI's own: **Arrow keys** (the key state of design 12.2)
  colours by the arrow keys the record's frame executed, as the player steers: none, up, down, left, right, the four
  diagonals, or opposite keys held together (Shift, Space, Q, Esc and Enter are not shown); **PSI phase** colours by
  n / k of the Dashboard's PSI phase on a fixed 0 to 1 scale (1 = a frame that holds a PSI; an assumption, see
  Dashboard). The other routes take their record colours; a colour already in use is replaced by
  a free one. In Δt mode the compared record is coloured by the comparison's Δt and the reference is grey and dashed.
  As in the core's map, the line breaks where the game moves the ball (more than a unit without physics). Stale frames
  are dashed and dimmed. Routes are rebuilt when their trace changes, at most four times a second while it runs.
- Mouse: hovering shows the nearest frame of the current record (reported with `hover()`), and a click seeks to it
  (and stops playback, as everywhere). Drag to pan; the wheel zooms about the cursor. The right button adds a map mark
  at the highest floor under the cursor, or a marker at the nearest frame, or removes the mark or marker under the
  cursor. Adding or removing a map mark is an edit (undoable). The view keeps
  fitting the level until you pan or zoom. Fit fits it again, and Follow keeps the ball in the middle.
- The ball at the playhead is white, dimmed on a stale frame. Its camera direction is drawn from the camera position
  to the ball (the Map does not read the trace's `camera_dir`, the direction to the camera's target, yet).
- The colouring, the ticked records and the layers are not saved between runs.

### Timeline

The Timeline (`gui/windows/timeline.cpp`, design 7, 13) is the record as a non-linear editor, laid out as the Main
mockup: a ruler, then the Markers, Events and Rate lanes and the key tracks Up, Down, Left, Right, Shift and Space.
Q, Esc and Enter share one thin row until its label is clicked, which gives each its own track.

- **Lanes.** A key track draws each run of held frames as a clip, with its length in frames when it fits. The Rate lane
  shows runs of equal delta, labelled as in the toolbar ("264 fps · 2x · 2 frames/PSI", or "264" when short), and
  marks the first 6 frames after a rate change, where the 2002 delta smoothing settles (design 7.2). A run whose PSI
  ratio is not whole is labelled in orange, and runs narrower than 3 px join into one hatched span. Events come from
  the trace, and stale ones are dimmed. An event's label stops before the next event's line: it is cut with "…", or
  left out when less than 3 em is left (the tooltip names the event); events on one pixel share the first one's
  label. Zoomed in to 6 px a frame or more, small ticks mark the frames that run a PSI.
  Frames the last edit made stale (`[valid_frames, …)`) are hatched in amber behind a dashed line.
- **Speed.** Only the frames in view are drawn. Below one pixel a frame, clips closer than a pixel join into one span,
  and the walk skips the clips that span covers (a binary search), so the cost follows the pixels, not the clips. On a
  66 000-frame record the window takes 0.05–0.6 ms a frame at every zoom (2.6 ms the worst single frame), measured with
  `--input`.
- **Mouse.**
  - The wheel zooms at the cursor (from the whole record to 48 px a frame). Shift+wheel, a horizontal wheel, the
    middle button or the scroll bar under the lanes scroll the view.
  - Ruler: press or drag to scrub. This only moves the playhead over the cached trace and never waits for an engine.
    Shift+drag on the ruler selects frames on every track.
  - Key tracks: drag a clip to move it (`bts_edit_move_run`), or one of its ends to trim (`bts_edit_move_edge`), in the
    header's drag mode (overwrite or ripple). Drag empty cells to select frames × tracks; a selection that includes
    the Markers or Events lane covers every track. A plain click moves the playhead and clears the selection. Shift
    extends the selection, Ctrl+drag paints one key on or off, and a double-click toggles the key at that frame.
  - Clips narrower than 4 px are not grabbed; zoom in to drag them.
  - Markers: drag a marker to move it, click it to seek, double-click it to rename it, or double-click empty space to
    add one.
  - Labels: click a track's label to select the whole track.
  - Right-click opens the context menu: the clip (select, release), cut, copy, paste over or inserting at that frame,
    release the selected keys, delete frames, insert frames, change the rate of the selection or of the rate run
    under the mouse, markers, select all and zoom.
- **Change rate** (design 7.2, the Settings mockup's dialog): a modal with the target rate, keep frames or keep game
  time, and the core's report for that choice: frames and game time before and after, key edges moved and lost, the
  largest move, and the ~6 frames the delta smoothing takes to settle. Apply makes the change (one undo step; the
  report also goes to the Log). The core has no dry run, and a change made and aborted in the project
  (`bts_edit_begin`, `bts_edit_set_rate`, `bts_edit_abort`) would make the session simulate the record again and mark
  the project modified. So the report comes from the same `bts_edit_set_rate` on a copy of the record's frames in a
  scratch project that no session follows, once per choice; until Apply nothing changes and nothing runs.
- **Drags.** A drag is one undo step. The group holds a single edit made from the state at the press: each mouse move
  aborts the group and applies the move again with the total delta, so a clip never eats what it passes over. The
  delta is clamped first, so the core is never asked for an impossible move. Esc cancels (`bts_edit_abort`). Overwrite
  drags snap to the playhead, markers, events, other keys' clip edges and, zoomed in, PSI frames (Alt: no snap). The
  targets are taken at the press, because the drag re-simulates the trace whose events they include.
  Ripple drags do not snap, because they shift the very things they would snap to.
- **Keys** (the Timeline focused): Ctrl+C, Ctrl+X, Ctrl+V (paste over at the playhead), Ctrl+Shift+V (paste
  inserting), Delete (release the selected keys, or delete the frames when every track is selected), Shift+Delete
  (delete the frames), Ctrl+A, M (add or remove a marker at the playhead), F (zoom to the selection or the record), and
  Esc. A paste whose rate differs from the target asks whether to keep frames or game time (`BTS_RATE_ASK`).
- **Key paint** (the header button, off by default). While it is on and the Timeline has focus, each frame the playhead
  moves onto, by playing or stepping, takes the state of the arrow keys, Shift and Space: held or released. One
  playback is one undo step. Q, Esc and Enter are not painted. The shell's step and play shortcuts want their exact
  modifiers, so while Shift is held the Timeline takes those keys itself.
- **Keyframes.** Design 7.1 counts markers and clip edges as keyframes. They are toggled with M at the playhead and by
  double-clicking a cell.
- The view (zoom, scroll, expanded keys, snap, key paint) is not saved between runs. It fits the whole record when
  the current record changes.

### Accuracy

The Accuracy window (精确度; `gui/windows/accuracy.cpp`, design 13, docs/engine.md 10) sets the current record's
accuracy quirks. It is built from the core's quirk list (`bts_quirk_count` / `bts_quirk_at`), not from text in the
GUI: a quirk the core adds shows up with its English description. The Chinese label is the core's `name_zh`; the
Chinese description, basis and locked reason come from a table in the window keyed by quirk id, with the core's
English as the fallback.

- The header names the record it applies to, a DEFAULTS or QUIRKS badge, Reset to defaults, and the last run's SR and
  TraceHash (the engine's, which covers only the ball: a quirk that changes something else leaves it equal).
- Switches: one checkbox each, with the description below; the tooltip gives the id, the description and the basis.
  A quirk that does not apply to the project's backend says so ("x87-soft only") and is greyed: it cannot be ticked,
  since a change would re-simulate with no effect. Its current value still shows.
- Counts (display modes): a checkbox "use the default (18)"; unticked, a number field (committed when it loses focus
  or on Enter, clamped to the range) and the presets 5, 18 and 28. Greyed like a switch on a backend it does not
  apply to.
- The ball-ball contact order (a record property, not a quirk) is shown with a button that opens Settings.
- Always on: the locked quirks, ticked and disabled, each with its reason.
- Every change is `bts_record_quirk_set`: one undo step (Ctrl+Z, labelled `quirk <id>`) that re-simulates the record
  from frame 0. Reset to defaults is one undo step for all of them (`bts_edit_begin` / `bts_edit_end`).
- A record with any non-default quirk shows a QUIRKS badge (非默认) beside its name in Records and after the record
  selector in the toolbar; its tooltip lists the quirks and their values, and a click on either badge opens the
  window.
- The window is closed by default and docks as a tab beside Settings (View → Accuracy, or `--focus accuracy`).

## Setup wizard

`gui/setup.cpp`. It leads a new user through what the software cannot run without: their own Ballance game folder,
and an engine when none is bundled. Every decision comes from the core (docs/core.md, "Engines and setup"):
`bts_backend_ready`, `bts_engine_resolve`, `bts_game_check` and the probe; the GUI repeats none of those rules.

**When it opens.** At start, after the command-line options are applied, the App asks `bts_backend_ready` whether
the x87-soft backend can run (with `--engine` / `--game-root`, which belong to no backend yet). If not, the wizard opens before anything else, and a file named on the command line is opened when the wizard
closes (finished or left). A run that passes both `--engine` and `--game-root` never sees it (the launcher has set
up the run itself), and neither does a complete configuration. There is no "first run" flag. It opens again from Edit →
Setup wizard…, Help → Setup wizard…, the button at the top of Settings → User, the banner, and the Game View's
message. The answer is cached in `App::setup()` (x87-soft, which the wizard and the Game View need) and
`App::run_setup()` (the project's backend, the one simulations use; the same answer on x87-soft), refreshed at start,
when a project opens, when the project's backend changes (toolbar, Settings, undo), by every `restart_session()` (which
every change of an engine or game folder in Settings makes) and when the wizard closes, never per frame. For the 2002
backend `bts_backend_ready` covers a missing `game_root.phys2002`, a missing engine, and a folder whose
`physics_RT.dll` is not the 2002 file.

**Left unfinished.** "Set up later" (稍后再设置; Cancel when the setup was already complete) closes it on any page.
The main window then shows a red line under the toolbar: "Not set up yet, so nothing can be simulated:" and the problems
in words (no x87-soft engine, the engine file missing, no Ballance game folder, the folder fails the check; the core's
message, with paths and setting names, in its tooltip), with "Setup wizard…" and "Settings…" on the right (Settings
opens on the row of the first problem, scrolled to it and lit for two seconds). The same line, with the core's error,
shows when the engines of a session could not start (`App::session_error`). Nothing waits on the setup: the windows
work and the Game View stays closed.

**A backend that is not set up is not run.** `App::simulate` only follows a record while the project's backend is not
ready: no engine is started only to fail, the log has one warning per record ("not simulated: the backend … is not set
up"), Records shows "failed" with the reason in its tooltip, and the toolbar says "Not set up". Once the setup is done
(the wizard's Finish, a Settings change, a switch to a backend that is ready) `restart_session()` simulates the
followed records, the record named on the command line included. A 2002 project that cannot run gets the same red line
naming the 2002 problem ("The 2002 DLL backend is not set up, so this project cannot be simulated: no game folder for
2002; …" or "the 2002 game folder fails the check (physics_RT.dll must be the 2002 file)"), and its Settings… button
opens on the 2002 row (`game_root.phys2002`, or `engine.phys2002` when the engine is the problem). On a 2002 project
that runs while the Game View has no game folder (no `--game-root`, and `game_root.x87soft` missing or failing), the
line says the Game View has no picture. A run that fails after the check
passed (the engine exits) shows "failed" with the core's error too, also before its first frame. The log line
"starting engines, backend …" is written when the session opens; the engines come up with the first run.

**Pages** (the step list at the top names the pages of this opening; Back, Next, and Set up later or Cancel at
the bottom; Enter is Next when Next is enabled):

1. Language: English or Chinese, applied at once. When the settings have no `language` and no `--lang` is given, the
   default follows the system's UI language: Chinese when the first entry of `SDL_GetPreferredLocales` is `zh`
   (Windows: `GetUserPreferredUILanguages`; elsewhere `LANG`, then `LANGUAGE`). Only an opening of the wizard at start
   applies this default, so every other run keeps English unless set.
2. Ballance game folder: a typed path field (focused, so a script types into it) and Browse… (the native folder
   dialog Settings uses). The text says the software needs the user's own copy, ships no game file, and reads the
   files without changing them (see the basis below). Under it the check runs on a worker thread
   (`setup::FolderCheck`, since `bts_game_check` hashes about 20 MB) whenever the path changes, and shows the required
   items, each with a tick or a cross and its relative path (two columns), then one line on the level files that
   match the retail ones and one on the optional items that are missing or different. Next is enabled when every
   required item passes. No registry key is read: none could be verified in code to hold the install folder, so the
   wizard offers no "Find" suggestion.
3. Engines: only when the x87-soft or the render engine does not resolve to an existing file when the wizard opens.
   Per engine: found (and where from), or the reason (where the bundled engine was looked for, or the setting or
   option naming a missing file), and a path field with Browse…. x87-soft is required for Next; the render engine is
   optional ("without it the Game View has no picture"). With the bundled engines found there is no such page; the
   check page names them (bundled, build id).
4. 2002 physics: Windows only, and only when the x86 2002 engine resolves. A checkbox to also set up the 2002 DLL
   backend, the same Ballance game folder by default or another folder, and the check of that folder for the 2002
   backend in words: whether `BuildingBlocks/physics_RT.dll` is the original 2002 file (its sha256) and `Bin/VxMath.dll`
   the retail one, with the digests when not. The checkbox is ticked by default only when the folder passes; Next waits
   for the check's answer.
5. Check: starts a probe (`bts_probe_start`) for x87-soft, for the render engine when it resolves, and for the 2002
   backend when it is ticked, all at once, polled once per UI frame (`setup::Probe`), so the window never freezes. Each
   shows the engine (bundled with its build id, from the settings, given on the command line, or chosen here), then
   "Loading level 1… N s", then a tick with the time to LOADED and the engine's build string, or a cross with the error,
   the last lines of the engine's log and what to do. Check again reruns them. Finish is enabled when x87-soft passed
   and the 2002 probe (when there is one) has ended; the text says what Finish will save, and that the 2002 folder is
   not saved when its probe failed. A failed render or 2002 probe does not block Finish.

Probes are never closed from a UI frame while running: leaving the page or the wizard cancels them, and a later poll
closes the handle once the engine has ended (`bts_probe_close` would wait up to about 3 s for a loaded engine). A
probe still running at exit is cancelled and closed by `~Probe`; the window is hidden before any engine is closed at
exit (probes, the session, the Game View), so that wait, when an engine is slow to exit after BYE, happens with no
window on screen.

**What Finish writes** (`bts_settings_set`, then `bts_settings_save`): `language`, `game_root.x87soft` (absolute,
`/` separators), `game_root.phys2002` when the 2002 backend was ticked and its probe passed, and `engine.x87soft` / `engine.render` only
when the user chose an engine on the Engines page. It never writes a bundled engine's path: an empty engine setting
means the bundled one. The command-line options the written values replace (`--game-root`, and `--engine` /
`--render-engine` for a chosen engine) stop overriding them for the rest of the run, the engines restart, and the
command-line file opens.

**Basis of the game folder text.** The engine opens `base.cmo` and the other files under the game folder and changes
its working directory to `<root>/Bin` (`third_party/BallanceMMO/BallanceMMOServer/sim/headless_engine.cpp:126-147`);
the engine is started in its own scratch directory with its log there, never in the game folder (docs/core.md,
"Engine processes"); the 2002 host maps `physics_RT.dll` without changing it (`engine/host/x86p2002/phys2002.h:5`).
That no run writes into the game folder is an assumption from reading the code (the game's own scripts could save
`Database.tdb` through "TT Save Database", which a one-level TAS run does not reach); no run against a read-only game
folder has been made.

**Settings → User.** The window opens on the User tab the first time in a run (and whenever a message opens it on a
row); after that on the tab last chosen. The top line says whether x87-soft is set up, with the "Setup wizard…"
button and, when not, the core's message; on a 2002 project a second line says whether its 2002 backend can run. An
empty game folder or scratch folder row says "not set" once, in its field. Every path row shows the value that is really used:

- The three engine rows: an empty field shows the resolved bundled engine's path greyed, and under it a "bundled" mark
  with the build id (the path in a tooltip); with no bundled engine, "not set, and no bundled engine at <path>". A
  set path shows found or not found.
- The Ballance game folder rows (x87-soft, 2002): under the field the core's check of that folder (run off the UI
  thread): "a Ballance game folder", or the required items missing or different.
- A row a command-line option overrides in this run (`--engine` and `--game-root` on the rows of the backend they
  belong to,
  `--render-engine` on the render engine row) first shows the option's value greyed with a "given on the command line"
  mark and its own status, then the line "This run uses the value of --engine. The setting below takes effect in a run
  started without it.", then the setting's field as usual.

**Scripts.** The wizard is a modal, centred, with the same size rules at every window size, so coordinates are stable
for a size. Its path field takes the keyboard when a page opens, so `text PATH`, `probe`, `key Enter` goes on. The
`probe` line waits for the folder checks and the probes; `wizard` opens the wizard. While it is open the shell holds
`--focus` requests back (a focus would take the keys from the modal) and the capture does not wait for them. Example,
the whole setup with the bundled engines, then a record:

```
# btstudio-gui <reference dir>/SR01_1_14_457_264/record.tas --config-dir <empty dir> --screenshot shot.png --input this
wait 2
key Enter
wait 3
text <game copy>
probe
wait 2
key Enter
wait 3
probe
wait 2
key Enter
wait 3
probe
wait 2
key Enter
wait 3
idle
seek 15000
wait 2
picture
```

(The third Enter leaves the 2002 page, which shows only on Windows with the x86 engine; the fourth is Finish.)

## Default layout and toolbar

The Main mockup: Game View (with Compare, Settings and Accuracy as tabs), Map and Dashboard on top; Timeline (with Records and
Log as tabs) and Frame Inspector below. View → Reset layout restores it.

- The toolbar's Edit and Compare buttons bring those windows to the front; Compare is lit while the Compare window
  is in view. Retail is disabled until phase 3.
- The frame and game time sit in a slot as wide as the record's last frame needs, so nothing moves with the playhead.
  The run status ("Simulating · 44% · 9 216 / 20 590 · 0.12 s", with the record's name only when it is not the
  current one) is right-aligned after it, as in the mockup, when the toolbar has room for a whole line (about 24 em);
  otherwise the menu bar shows it, left of the project name (at 1600 px and below). The place depends only on the
  width and the record, so it does not move during a run. A line that still does not fit is cut with "…" and shown
  whole in a tooltip.
- Changing the current record moves the playhead to frame 0 (the same frame number is another place in a record at
  another rate).
- The Records window's level and colour and Settings' ball-ball contact order are record properties, which the core
  does not undo (`bts_record_set`); the level menu and the contact-order note say so. A colour is set once, when the
  colour picker's drag ends.

## Shortcuts

Defaults, each changeable in Settings → User by clicking the key and pressing the new one, with its modifiers held (Esc
cancels; while a row waits for its key no shortcut is carried out; a key bound to two actions is marked on both rows;
stored as the user setting `key.<action>`): Open Ctrl+O, Save Ctrl+S,
Undo Ctrl+Z, Redo Ctrl+Y, Play / pause Space (and K as a second key), previous / next frame Comma / Period, to start /
end Home / End, Simulate record F5. While the Timeline's key paint is on and the Timeline has focus, the arrow keys
and Space are game keys: a shortcut bound to one of them does nothing then, so K plays and pauses there. Shift, Q,
Esc and Enter have no default shortcut. While a text
field is being edited, Ctrl+Z and Ctrl+Y are the field's own; the other shortcuts with Ctrl still work. The frame keys
and Home / End stop playback, as every other move of the playhead does. The Help menu's ImGui and ImPlot demos are in
debug builds only.

Undo and redo first end the Timeline's key-paint group if one is open (`win::timeline_end_paint`), so they undo the
paint so far instead of failing with `BTS_E_BUSY`; the shell also ends it when the Timeline is not drawn (a hidden
tab, a closed window).

## Checks

The smoke check is a set of screenshot runs on reference records with the real engine, each looked at:

- a `.tas` opened and simulated, at several frames (in the middle, at a ball change, past LevelFinish: NOT SIMULATED);
- an edit through `--input` (a Frame Inspector key cap), then the re-simulated trace; the same caught mid-run (STALE
  badges, the Map's dashed route, the Timeline's hatch, the toolbar status); then Ctrl+Z over another window, which
  gives the first TraceHash back;
- key paint while playing, then Ctrl+Z (no `BTS_E_BUSY`);
- Ctrl+Z inside the Delta field after a project edit: the field's text goes back, the project edit stays;
- a project of three SR01 records and one of two: Compare, the Dashboard's Δt after switching to the compared record
  in Records, a click in a Compare chart moving the playhead, and the Map in Δt mode;
- hovering the Compare charts, the Map and the Timeline: each marks the frame in the other two;
- `--lang zh`, and English to Chinese through View → Language at run time;
- 1600 × 1000, 1440 × 900 and 1920 × 1080 (the toolbar's frame text and run status do not overlap);
- `--scale 1.5` and `--scale 2` (the windows, toolbar, dialogs and badges follow the scale);
- stepping while a run streams in: the Frame Inspector's header, its fields and the Dashboard show the same frame;
- Compare on HS12 with one and two compared records, `--frames 300`: the UI frame time on stderr;
- the HS tile on HS01_4736_1_32_258 with the Game View exact (`picture`): frame 7000 "1949 + 120" (6 small balls in
  flight, no glow), 6653 dark and 6654 lit (the score ball's +100 message), each as the game's box, 6656 lit, 6772
  (the rule's last lit frame, glow 0.008, the tile and the game's box both look dark) and 6773 (dark), 8475 during the
  pause menu (lit, "2318 + 400", the game's box lit too) at 1280 × 800 and at `--scale 1.5`, the last frame 23 429
  "4496 + 240" (4736, the game's final HS), the tooltip in English and Chinese; with an engine that writes no count,
  the last frame "4496" and 6656 lit as before;
- Accuracy (`--focus accuracy`, English and `--lang zh`): display modes 5 on SR08 through `--input` (untick the
  default, click 5) re-simulates to SR 1:59.602 and LevelFinish at 32 984 instead of SR 0:40.287 and game over at 14 745,
  with the QUIRKS badge in the window, Records and the toolbar; Ctrl+Z gives TraceHash 5e8a000f338eb8b7 back;
- the Game View with the render engine (`--render-engine`, `--focus game_view`): SR01 and HS04 exact (`picture`),
  during playback (`key K`, `sleep 1500`), after a seek back (`seek 5000` then `sleep 400`: PREVIEW; then `picture`:
  EXACT), in English and Chinese, and with a missing engine; `--frames 300` with the picture on for the UI frame time;
  a render engine without the picture mode (FAILED, quoting its "unknown arguments"); HS04 at frame 45 000, past its
  LevelFinish (the last frame, 39 792, marked OTHER FRAME, and the status saying so); SR08 with the Accuracy window
  docked beside the Game View (`--layout` with the window in the Map's node), display modes 5 clicked there and the
  playhead at 20 000, which only a rows-5 run reaches (EXACT, checked against the re-simulated trace);
- the setup wizard: with no engine beside the build and an empty config (the Engines page, English and Chinese,
  and a non-engine file picked there: the check's failure); with the engines bundled: every page in both languages, a
  wrong folder (crosses), the finished check, Finish writing `language` and the game folders and no engine path, then
  a record on the command line opening after Finish with an EXACT picture; a second start with that config (no
  wizard); `--engine` with `--game-root` (no wizard); leaving it unfinished (the banner and the Game View's message),
  then the banner's Settings… (the engine row lit); Settings with `--engine`, `--render-engine`, `--game-root` and with
  the bundle; 1280 × 800 and `--scale 1.5`;
- the 2002 backend: a 2002 project with no `game_root.phys2002` and with a changed `physics_RT.dll` (the red line
  naming the 2002 problem, Records "failed" with the reason in its tooltip, English and Chinese, Settings… opening on
  the 2002 row, no engine started), and with both set (EXACT, TraceHash 9457cc005e379549 for SR01); the toolbar switch
  in both orders (x87-soft → 2002 → x87-soft and 2002 → x87-soft → 2002: three EXACT pictures each, no DIFFERS FROM
  TRACE); `--engine` / `--game-root` for x87-soft with an empty config, then 2002 (its problem, not x87-soft's, on the
  red line; the Game View stays) and back (runs again), and the same options for 2002 on a 2002 project, then
  x87-soft; the Accuracy window on 2002 (the x87-soft-only quirks greyed); "Set up later" with SR01 on the command line
  (one warning, no engine, no ERROR line), then the wizard finished (SR01 simulated, EXACT); a Chinese path typed in
  the English wizard; a 2002 probe that fails (an x87-soft engine set as `engine.phys2002`) and Finish (no
  `game_root.phys2002` written); the Game View's long status line at 1000 × 800 (wrapped);
- the change-rate dialog: the engines stay idle behind it (no STALE badge, no run status); after Cancel the project
  is not modified and there is nothing to undo.

## Not done yet

- The Game View's retail source (phase 3). A seek back replays the record from the load (no savestates): about
  1-2 s in SR01, 6 s near the end of HS04 (47 818 frames). The playback picture is the engine's newest, a few
  frames behind the playhead.
- Playback speed "unlimited" jumps to the newest simulated frame; the picture does not pace it.
- Compare aligns by distance only (the mockup's "Align by: game time" is not built). At the default size its split
  table sits below the charts and needs the window's scroll. Reference lines (design 12.3: a route imported from a
  file, not a record) need a core API to load one as a trace and keep it in the project; not built.
- A few drawing offsets inside the Timeline and the Map lanes (2 to 6 px gaps around tags and ticks) are still pixels;
  the window, toolbar, dialog and badge sizes follow the display scale.
- Timeline: one Snap toggle (the mockup lists frame, PSI, markers and events); a selection is one frame range × a set
  of tracks, so disjoint clips cannot be selected together; selections do not snap. An undo while key painting and
  playing undoes the paint so far, and painting goes on from the playhead.
- Not saved between runs: the Map's colouring, ticked records and layers; the Timeline's zoom, scroll, snap and key
  paint.
- Setup wizard: Browse… (the native dialogs) has not been driven; the case-insensitive game folder check, a Linux or
  macOS wizard and a read-only game folder have not been run. Settings' engine and game folder rows check their path
  every frame they are drawn (`bts_engine_resolve`, a stat and the BUILD_ID file; the folder check is cached by path).
- Not driven by a test: the native file dialogs, the import and unsaved-changes dialogs, drag and drop, Settings edits,
  the Accuracy window's typed count field and the tooltip of the Records list's QUIRKS badge (not seen in a shot),
  key rebinding, and the Map's pan, wheel zoom and right-button menu. `--input` goes through ImGui's input queue, so a real mouse (capture outside the window during a
  drag) has not been used either.
- Checked on Windows (MSVC x64) and on Linux (gcc in WSL, screenshots with `SDL_VIDEO_DRIVER=offscreen`, which has no
  CJK font there); macOS is untested.
