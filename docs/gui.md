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
| `--engine-arg ARG` | one more argument on every simulation engine's command line (repeat it for more); for tests, e.g. the fake engine's `--refuse-restore 1` |

The user settings (engine per backend, the render engine `engine.render`, Ballance game folder per backend, pool
size, language, key bindings, the Game View picture size `view.size`) are set in the setup wizard, the Settings window
and the Game View and stored by the core (`bts_settings_*`). An empty engine setting means the engine bundled beside
the core library (docs/core.md, "Engines and setup"). The Game View display rate is the project setting `view.display_rate`. The dock
layout, the open windows, the chosen layout preset and the recent files are kept in `gui-layout.ini` beside the core's
settings file. With no such file (the first start) the welcome guide opens, after the setup wizard if that opens.
Each start (a `--screenshot` run's too, in its `--config-dir`) writes its whole log, the debug lines too, to
`logs/gui-<date>-<time>.log` in the same folder, written through line by line and headed by the version and the
program folder's commit; the 10 newest files are kept. While playing, a debug line each second gives the UI frames,
the longest swap, the playhead, the mouse and keyboard focus and the Game View's state (`win::game_view_report`).

### Screenshot mode (the smoke check)

```
btstudio-gui [FILE] --screenshot OUT.png [--frames N] [--size WxH] [--scale S] [--layout PRESET|FILE.ini]
             [--save-layout FILE] [--focus ID[,ID...]] [--frame K] [--timeout S] [--config-dir DIR]
             [--engine EXE --game-root DIR] [--input SCRIPT]
```

The window stays hidden, cannot take the foreground (`SDL_WINDOW_NOT_FOCUSABLE`, Windows' `WS_EX_NOACTIVATE`), and the
GUI draws into an off-screen framebuffer. It waits until no run is running or due (at most `--timeout`, default
300 s), moves the playhead to `--frame`, renders `--frames` more frames after the seek (default 3; at least two after
an `--input` script, whose last click lands a frame later), writes the PNG, prints the log to stderr and exits (0 on
success). With the original game as the Game View's source the capture also waits for the game (see "Game View: the
original game", "Screenshots"). It never reads or writes the user's layout file, and never opens the welcome guide by itself; `--layout PRESET`
lays the windows out with a preset (`standard`, the default, `picture`, `compact` or `analysis`; "Layout presets"
below) and `--layout FILE.ini` loads a saved layout, and `--save-layout FILE` writes the layout at the capture. `--focus` opens
windows by id and brings their tabs to the front, one per frame, before the capture. The capture is at display scale
1 unless `--scale S` (0.5 to 4) is given; the size stays `--size` pixels.

Besides the log, stderr gets one line on the UI frames drawn after the runs ended: their count and the mean, median
and largest time each took (CPU and GL submission). Each of those frames over 30 ms is also logged (debug, "screenshot:
slow UI frame N ms (App::poll M ms)"), so it can be matched with the log lines around it and split between `App::poll`
(the session's notices, the games) and the windows' drawing. With a large `--frames` it measures a window's cost. On Windows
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
| `idle` | wait until no run is running or due (after an edit, for a re-simulated trace), at most `--timeout` (then stderr gets "idle: still busy after --timeout: <the run status>" and the script goes on) |
| `picture` | wait until the Game View shows the playhead's exact picture, compared with the session's trace (or failed, or, past the run's end, the run's last frame); with the original game: until it has settled (see "Game View: the original game"); at once when the Game View is not drawn (closed or a hidden tab); at most `--timeout` (or the script's `timeout`). Prints a `picture:` line with the source's state, frame and flags to stderr (`not drawn ...` when the Game View was not drawn, `not settled within --timeout: ...` when it gave up) |
| `source original\|headless` | the Game View's source, as the Original game menu does |
| `edit F N KEY on\|off` | set or release KEY (`up`, `down`, `left`, `right`, `shift`, `space`) on frames F to F + N - 1 of the current record, one edit as a window makes it (an edit ahead of or behind the original game) |
| `timeout S` | from here, a `picture` line and the capture wait at most S seconds (0: take the state as it is, e.g. while the game is still starting) |
| `seek K` | move the playhead to frame K (in the Compare workspace: to where the current record shows frame K) |
| `drop PATH\|PATH...` | files dropped on the window together (`.tas` files are imported, a project opens) |
| `workspace edit\|compare` | show a workspace, as the toolbar's Edit and Compare |
| `sleep MS` | keep drawing frames for MS milliseconds of wall time (`wait N` counts frames, which in a screenshot run are not a time) |
| `probe` | wait until no game folder check (the wizard's, Settings') and no engine probe of the wizard is running |
| `wizard` | open the setup wizard (as Help → Setup wizard…; `--focus wizard` does the same at start) |
| `guide` | open the welcome guide (as Help → Welcome and layouts…; `--focus guide` does the same at start) |
| `layout PRESET` | lay both workspaces out with a preset, as View → Layout does |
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
| `gui/setup.hpp`, `setup.cpp` | the setup wizard, the game folder check off the UI thread (`setup::FolderCheck`) and the engine probe (`setup::Probe`) it shares with Settings, and the original game's game copy (`setup::GameCopy`: the copy check, the mod's install and removal; `setup::game_copy_view`, drawn by the wizard's page and Settings → Original game) |
| `gui/shell.hpp`, `shell.cpp` | menu bar, toolbar, shortcuts, the import / unsaved / about dialogs, the window list |
| `gui/layouts.cpp` | the layout presets: both workspaces' dock spaces, the windows they open and hide |
| `gui/sidebars.cpp` | auto-hidden windows: the edges' tabs, sliding out, the windows' right-click menu |
| `gui/guide.cpp` | the welcome guide and the tour of the windows |
| `gui/ui.hpp`, `ui.cpp` | the mockups' colours, fonts, `tr()`, the names of balls, contacts and events, number formats, badges, vector icons, toggle buttons, the transport buttons |
| `gui/reading.hpp`, `reading.cpp` | the playhead's frame as the Dashboard and the Frame Inspector read it (`App::reading()`), and the GUI's PSI phase rule |
| `gui/verify.hpp` | how the GUI reads the verify of the original game's trace (the verdict, the frame of a difference, the known late point, the stale rule), without ImGui, so `tests/test_game_trace.cpp` checks it |
| `gui/gl.hpp`, `gl.cpp` | RGBA textures for pictures (`gl::Texture`), the off-screen target |
| `gui/windows/windows.hpp` | the window functions |
| `gui/windows/<name>.cpp` | one window each: `timeline`, `frame_inspector`, `game_view`, `map`, `dashboard`, `compare`, `records`, `settings`, `accuracy`, `log`, `engines` |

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
- The interface scale: the base font is 16 px at scale 1 (`ui::set_scale`), and the user's scale (Settings → User,
  "Interface scale", 75 % to 200 % in steps of 5 %, the user setting `ui.scale`, default 100 %) multiplies the
  display's. The shell applies the product between frames (`applied` in `gui/main.cpp`), so the slider takes effect
  when it is let go, with no restart; while it is held the layout does not move under the mouse. In a screenshot run
  the product is `--scale` times the setting. A value typed into the slider is clamped to its range; a `ui.scale`
  written by hand as a percent (75 to 200) is read as one, and any other value outside 0.75 to 2 is not used and
  the Log says so. At large scales the windows give way instead of cutting things off: the toolbar wraps, the
  Map's buttons go on a second row and its legend is left out where it would cover more than 40 % of the map, the
  Timeline's ruler spaces its labels by their width, and the Game View's "no picture" text and buttons stay inside
  the picture box.

### The Game View's picture source

`gui/windows/game_view.cpp` drives the core's game view (docs/core.md "Game view"). The view is opened when the
window is first drawn with the headless source chosen (the render engine: `--render-engine`, else the user setting
`engine.render`, set in Settings → User, else the bundled one; the game folder: `--game-root`, else `game_root.x87soft`), and closed when
the window is closed (the shell calls `win::game_view_close`) or the GUI exits. A change of the engine, the game folder
or the picture size reopens it (an open view takes a changed game folder, process count or snapshot setting only
once the engines restart, while a session is open: Settings → User). Each UI frame the window sets the target to the playhead (`BTS_VIEW_FOLLOW` while
playing) and polls; neither call waits, and the main loop does not sleep while the view still waits for a picture
(`win::game_view_waiting`). The log says each run the view starts and why (`bts_view_status.event`: a new or spare
render engine, or a restore from a snapshot, toward a frame, after a seek, an edit, a failure or a restore that
differed from the trace; at the debug level unless playing), the engine's failure, and while playing the picture
falling behind the playhead (with `win::game_view_report`, at most once in 2 s) and catching up again. While playing,
a second with fewer than 20 UI frames is said in the log with its longest swap.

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
- With snapshots on (Settings → User), a seek back in the Game View puts the render engine back to its nearest
  snapshot before the target and plays only from there; the status line shows the frame and the time its picture
  took as for any seek. A change of Snapshots, the interval, the memory, the idle engines or the engine processes in
  Settings reopens the Game View when the user restarts the engines (at once when no session is open), so its render
  engine keeps states (or not) as the session's engines do. A snapshot that
  cannot serve the seek is skipped silently and the record is played from its start, as without snapshots; a
  restored run that differs from the trace is never shown (the view replays from the load and restores nothing more
  for that record).
- The check against the session's trace starts again whenever the session changes (`bts_view_poll` is given the
  session in use every frame; a backend switch or a restart opens a new one), so a verdict of one backend never stays
  on the other's. A script's `picture` line waits for that check only while the record has a trace that can reach the
  frame: with no session (the project's backend is not set up) or after a failed run it takes the picture as it is,
  flagged UNCHECKED.
- **Camera** (`gui/windows/view_camera.cpp`, `bts_view_set_camera`; docs/engine.md 11.6): a combo in the header (the
  Compare workspace: a line above its picture) chooses where the picture is seen from. Only the picture changes: the
  game's camera, the keys' meaning, the run, the trace and the results stay as they are, and the picture stays EXACT
  (the engine draws the frame again from the new place; while it waits at the frame, at once).
  - **Game camera**: the game's own.
  - **90° turns**: the game's camera turned about the ball in quarter turns, as the game turns it: the ⟲ / ⟳ buttons,
    or a sideways drag of 4 em on the picture.
  - **Orbit**: a drag turns the camera about the ball (0.4° a pixel; across about the world's up, up and down about
    the camera's right, cut short of 80° down or up), the wheel moves it nearer or farther (0.2 to 8 times the game
    camera's distance). A drag or the wheel in Game camera mode starts it.
  - **Free camera**: starts where the game's camera is (the trace's `camera_pos` and `camera_dir`); a drag looks
    around (0.25° a pixel), a right or middle drag (or Shift and a drag) moves it sideways and up (the scale: its
    distance to the ball over the picture's width), the wheel moves it forward and back (12 % of that distance a
    notch). **Follow** (on at first) keeps its place relative to the ball as the ball moves; off, it stays where it is.
  A double-click on the picture goes back to the game camera; the picture's corner says how the camera is set
  ("Orbit · +52° -16° · 1.37x", "90° turns · 90°", "Free camera · following"). The headless source only (the original
  game draws with its own camera); the Compare workspace's picture has its own. The camera is not saved.
- While the x87-soft setup has no Ballance game folder that passes the check (`App::setup()`), the view is not
  opened at all: a bundled render engine would start and fail for want of a game folder. The picture area says
  "Not set up" with the same two buttons (Settings on the game folder row).

### Play after the finish

The frames after LevelFinish are not played: the game takes no input after the finish. Playback that reaches the
finish frame of a record whose run finished (the session's trace of this version ended at LevelFinish: its last record)
stops the playhead there and goes on in the Game View: the spaceship takes the ball and the score board counts the
level bonus, the time points and the extra lives into the score, as the game does after the finish. The status line
says how far past the finish the picture is ("After the finish: +14.39 s of game time, the score tally"). Only the
headless source in the Edit workspace, at a playback speed other than unlimited; Play on the finish after the tally
starts from frame 0 again.

- `gui/windows/game_view.cpp` `Tail`: a copy of the record up to its finish frame in a project of its own, with 40 s
  of frames without keys after it (the finish frame's delta; at most 16 000 frames, the engine's input headroom), its
  level, ball order, custom map and quirks as the record's; a second render view opened with `past_finish` on it (no
  spare engine, no previews), with the Game View's camera. It restores the Game View's snapshots before the finish
  where they fit, so it starts near the end. Its picture replaces the Game View's once it has one at or after the
  finish frame.
- The tally's end, from the copy's render records (`bts_view_records`): the board counts the points and then the lives
  down to 0 into the score; one second after the points and the lives are both 0 and last changed, the playback
  stops, the final board on screen (small score balls still in flight at the finish change the points before the
  board, so a pause alone is not the end). It stops at the copy's end anyway.
- The clock past the finish (`App::tail_ms`) waits for the picture: it starts when the copy's view shows the finish
  frame and runs at most `kTailLeadS` (0.25 s of game time) ahead of the picture shown (`App::tail_shown_ms`), so a
  render engine that is starting or falls behind holds the playback instead of leaving the picture standing while
  the time runs on (it then jumped to the board). With the Game View not shown (another tab in front, hidden at an
  edge) the playback ends on the finish frame.
- What the picture shows is the game's own: after the finish the game's camera stays where it was, the spaceship
  rises slowly with the ball and the sky fades to dusk; the game waits 10 s of game time (levels 1-11) before the
  board, unless Esc, Enter or Space is pressed (the copy presses nothing).
- Any seek, step, edit, another record, or Play again ends it; its render engine closes then.
- SR01_1_14_457_264 at 1x: stopped on the finish frame 20 586, the board from about +12 s, stopped at +16.1 s on
  "Score: 1552". HS01_4736_1_32_258: stopped on 23 429, stopped at +19.1 s on "Score: 4736" (its HS, 4496 + 240 in
  flight at the finish).

### Game View: the original game

The source combo's "Original game", the menu Original game → Play in the original game and the toolbar's Original
game button make the Game View show the original game's own pictures: `Player.exe` of the user's game copy (the
setting `retail.copy`) with the mod BTStudioIO (`retail.mod`, else the one bundled beside the core), started hidden and
muted by the core and played paced after the playhead (docs/core.md "Retail", "Paced playback"). Show the headless
render (menu) or the combo switches back. The source is not saved between runs. One source runs at a time: while the
original game is the source the headless render engine is closed, and the other way round.

**Who holds the game.** The `bts_retail` handle belongs to `App` (`App::update_retail`, called from `App::poll()`, so a
Game View behind another tab keeps its game going). It exists only while the source is the original game, a record is
current and the Game View window is open (`App::game_view_open`, set by the shell). It is closed, and with it the game,
by a source switch, another record, a new or opened project, closing the Game View and exit (main closes it after
hiding the window, `~App` again before the project). `bts_retail_close` waits for the game's exit (the game is asked
to exit and ended by its handle after 3 s; a real game took 1.1-1.3 s at a source switch), so the App runs it on a
thread of its own and the UI does not wait: the next handle opens only once that thread has finished (one
`Player.exe` per copy; until then the window says "Waiting for the previous game to close…"), and `~App` waits for it
before the project closes. Each UI frame the App sets the target to the playhead (`BTS_RETAIL_FOLLOW` while playing)
and polls; neither waits. The copy check before the first game (which also decides "Install the mod…"), the install
plan and the install read and hash the copy's files and run off the UI thread too. The picture is 4:3 at the Game View's size
(`view.size`, default 960 x 720: the game draws at its `Player.ini` size and the mod scales it, letterboxed when that
is not 4:3), drawn like the render engine's. The trace and score overlay of the headless picture is not drawn over it:
the game's own score box is in the picture, and it shows the points of frame f - 1 on frame f, as the game draws it.

**What the window says** (English and Chinese; the core's own messages, which are English, follow a heading in the
user's language):
- the first start: "Starting the game…", then "Loading level N…", then "Catching up to frame F: at frame G (P%)";
- at the playhead: EXACT and "Frame F · the game's own picture · 960x720"; while playing, "Playing · the game's
  picture of frame G" (the core counts a picture up to 64 frames behind the playhead as current);
- a picture of another frame is never shown as current: it carries OTHER FRAME, "frame G · earlier picture" on the picture and
  "The picture is an earlier one, of frame G, until the game reaches frame F" in the status (F: the frame the game
  will draw, the run's last frame for a target past the run's end). A step back to a frame among the core's 16 kept
  pictures (frames the game drew as targets, not every frame it played) shows the kept one at once with no new game; a
  step back to any other frame, even a few frames back, shows the old picture so marked while one new game starts ("Starting a new game: frame F is behind the game and not among its kept pictures.
  It takes about 4 s, then the game catches up to it", then "This is a new game: …" while it catches up);
- an edit ahead of the game: no new game, and the core's note ("The game took the edit without a new game: edit applied
  ahead of the game at frame k"); an edit behind it: "Starting a new game: an edit changed frames the game had already
  played" (the core drops the pictures from the edit on, so the area says so until the new one arrives). The reason is
  named from what started the new game in that UI frame (a step back, else an edit the game did not take ahead of
  it); a game already due for a step back keeps that reason through a later edit; a new game for neither (the run's
  last frame, drawn once more for a target past the run's end) says so ("Starting a new game to draw the run's last
  frame, G, which the game played but did not draw", then "This is a new game: it draws the run's last frame, …").
  The reason is spent once that game reaches its target, ends or fails: a later catch-up in the same game (a seek
  forward, playback) names none;
- when a new game did not repeat the earlier one (`prefix_difference`): the DID NOT REPEAT badge and "The game did not
  repeat itself: the new game differs from the earlier run from frame n, so the picture may not match the trace";
- the run's end: past it, "Frame F is after the run's end: showing its last frame, G" (the last frame's picture, drawn
  by one more game, marked older); at it, "The run ended at frame G"; a record whose input runs out before LevelFinish
  or GameOver: "The run ended: the input ran out at frame G; the game waits there";
- the result, kept on `App::retail()` (`have_result`, `result`, `result_error`) for later windows, with the game's
  trace (`App::retail_trace()`): "Result: level finished at frame G · SR · HS · points, lives, life bonus, level bonus,
  small balls in flight", or "game over at frame G · SR · no HS (the level was not finished) · …". The HS is the
  core's, -1 unless the level was finished (a finished level whose HS the game did not give reads "no HS (the game did
  not give it)"); the parts are shown either way. A failed game has no result; an edit drops the result, and the core
  gives none (`BTS_E_NOT_READY`) from an edit of frames the run played until the new game for it has ended, so the
  result is always the current version's;
- a failure: "The game stopped: <the core's reason>" (a hang reads "the game made no progress for 60 s (at frame f)
  and was ended") and "Click or drag on the scrub bar or the Timeline to start a new game";
- the copy check before the first game: once the handle is open, the App runs `bts_retail_copy_check` for the copy and
  the mod of the settings off the UI thread (about 20 MB read and hashed) and gives no target until it is in. A copy
  that `btstudio retail play` refuses starts no game (`gui/copy_gate.hpp`, the CLI's rule: a required item missing or
  not usable as it is, such as `Overclock` on, another BML+ release than the mod's, the mod missing or another build, a
  mod that also drives the game, full screen, a game file missing; a required file with another hash is not refused,
  as the CLI only warns). The game's own start looks only at the player, the mod, the conflicting mods and
  `FullScreen`, so without this check a copy with `Overclock` on played and gave a wrong run. The view then says
  "The game copy cannot play yet: <path: the core's detail>; … . Settings → Original game lists the copy item by item
  and what to do." The check runs once per handle: a copy changed while its game runs is checked again only when the
  handle opens again (another copy, mod or picture size, Check again, Install, or the source or record switched).
  "Play to the end in the original game" runs the same check before its game opens, and a refused copy is that run's
  error ("the game copy cannot play: …", in Records);
- a refusal: a heading by the core's status, then its text: BTS_E_UNSUPPORTED "Not supported on this system"
  (elsewhere than Windows: "playback in the original game is supported on Windows only"), BTS_E_NOT_FOUND "The original
  game is not set up" (no game copy set, the copy is not a folder, no mod file), BTS_E_NOT_READY "The game copy cannot
  play yet" (the copy check above; from the core's start: the mod not installed or another build, a mod that also
  drives the input, full screen, the focus guard's files missing beside the mod), BTS_E_BUSY "Another program runs this
  game copy", BTS_E_RANGE / BTS_E_ARG "This record cannot be played in the original game". Under it: "Choose the game
  copy…" (a folder dialog that sets `retail.copy`) and a second button: "Install the mod…" when the copy check says
  the mod is missing or another build and the install would be taken (the copy has the BML+ release the mod is made
  for and no mod that also drives the game; `gui/copy_gate.hpp`); else "Choose the mod file…" (sets `retail.mod`)
  when no mod file is found (`bts_engine_resolve` of kind 3; a package does not hold the mod; its tooltip says that
  `BTStudioIO_start.exe` and `BTStudioIO_nofocus.dll` must be in the mod's folder); else "Try again" for a copy in
  use, or "Check again" for a copy the copy check refused. The install dialog shows `bts_retail_install_plan`'s text
  word for word ("Checking the game copy…" until it is there) with Install and Cancel; Install runs
  `bts_retail_install` ("Installing the mod BTStudioIO…") and then opens the handle again, which checks the copy
  again; an install that failed is said under the refusal ("The mod was not installed: <the core's reason>") until
  the next install or another copy. The plan and the install take the same copy and mod: `retail.copy` and the mod as
  `bts_engine_resolve` finds it, both read once when the dialog opens, so a setting changed while it is open does not
  send the mod elsewhere than the plan said. A refusal of the open (no copy, no mod) or of the copy check stays until a
  setting changes, the record changes or Check again; one from the core's start (in use, the mod, a conflict) is
  tried again by a seek, as the core does it: while that game is on its way the refusal is not shown ("Starting the
  game…"), and refused again it comes back with its buttons. Each is logged once per text.

The log gets one line per refusal or failure, one when a game reaches its target ("at frame F · game N · main menu
after s · caught up at n frames/s"; the speed is left out when the core has no measure of it, -1, which it gives for
some first games), one per result and one per close (debug, with its time).

**Screenshots.** A paced game never ends by itself, so a `--screenshot` run with the original game as the source waits
before its capture (after the script, and for a `picture` line) until the game has settled (`App::retail_settled`): its
picture of the playhead's frame is there and uploaded (not OLD), or the run ended (state ENDED, which the core reports
only once no new game is due), or it failed, or it was refused; not while the previous game still exits, the copy
check before the first game or an install runs, or the install dialog waits for its plan. Playback is not waited
for. The wait lasts at most
`--timeout` seconds (the script's `timeout S` changes it); then the capture is taken as it is, with the status line
showing where the game was, and the log says "the original game did not settle within --timeout". stderr gets a
`game view:` line with the state, target, frame played, picture frame and flags, games started, `prefix_difference`,
the named reason of the new game on its way (`cause edit|back|none`; `none` once it is there), `closing` while the
previous game exits, and the result. The handle is closed before the GUI exits on every path, and the core puts each game in a job object
that ends it with the GUI's process.

**Not run:** a GUI that is itself in front (a visible window) when it starts the game: the focus guard is built for
that case (docs/retail.md "The focus guard"), but every run here was a hidden screenshot run. The Chinese words for the
game copy (原版游戏目录) and a new game (新的一局) are this step's choice.

### The original game's trace beside the headless one

Once a record has run to its end in the original game, it has a second trace beside its headless one: the game's
(`App::game_run`). It comes from two places:

- **"Play to the end in the original game"** (Records, the record's context menu): the whole record at once
  (`bts_retail_set_target(..., BTS_RETAIL_TO_END)`), hidden, no pictures, no sound, on the game copy and mod of the
  settings `retail.copy` and `retail.mod`, as `btstudio retail play` does. The App holds this handle itself
  (`App::play_to_end`, driven from `App::poll`) and closes it once the run ended or failed. One game at a time: a game
  of the Game View is closed first, and while the run plays the Game View says "Waiting: the original game plays …
  to the end" and starts its own game again afterwards. A second request replaces the first; "Stop playing in the
  original game" in the same menu, the record's removal, another project and exit stop it. The toolbar's run status
  says "Original game: playing <record> to the end · n%", and `App::busy()` counts the run, so a screenshot run's
  wait and a script's `idle` line wait for it. Outside Windows the menu item is greyed out with "Playing in the
  original game needs Windows".
- **The Game View's game**, once its run ended at LevelFinish or GameOver (`bts_retail_get_result` gives the result).
  A paced run whose input runs out has no result (the game waits at the last frame), so its trace is not taken: "Play
  to the end" gives that case its end.

The App keeps a copy of the game's trace (`bts_trace_copy`, which keeps the run's end: LevelFinish, SR, TraceHash),
the run's result and the record version the game played. The copy outlives the game, the Game View and the session:
a backend switch or a restart of the engines keeps it, and the verify runs again against the new headless trace.
Another project, the record's removal and exit drop it. It is **not saved** in the project: docs/retail-design.md
does not ask for it, and a saved game trace would need a file format the core does not have. Once the record's
version moves (an edit, undo, redo, a level or quirk change), the game's trace is **stale**, as a headless trace is:
it still shows (Records, Compare mark it), but it is not verified until the record is played to the end again.

**Records** gets two columns, shown only once a record of the project has a game trace (or a run to the end is on its
way or failed); a record that never ran in the game shows "-" there:

- **Original game:** "playing n%" while it runs; the run's end: "SR 1:14.446 · HS 1552" after LevelFinish (no HS
  when the game gave none), "game over", "input ran out"; "stale · " before it when the record changed after the run;
  "did not end" (red) when the game refused or failed, with the core's text in the tooltip. The tooltip has the end,
  the frames, the SR at LevelFinish, the HS's parts (points, lives, life bonus, level bonus, small score balls in
  flight) and the mod's build.
- **Game vs headless:** the verify. "equal to headless" (green), "ball differs from frame F" (red), "the game ended
  first, at frame F" or "headless ended first, at frame F" (red: the ball equal until one run ended, at LevelFinish,
  GameOver or the end of its input, and the other played on), "LevelFinish differs", "SR differs", "stale: play it
  again" (amber) or "after the headless run" (grey, until the record's headless run of this version has ended). The tooltip says it in full; a click on a difference selects the record
  and moves the playhead to frame F.

**The verify** is the core's `bts_retail_verify_traces` on the game's trace and the record's headless trace, only when
the headless trace is complete and of the record's current version (a running or stale one holds fewer frames, which
the verify would count as a difference) and the game's trace is not stale. "Equal" is what `btstudio retail play
--verify` calls equal: the ball (the BALL flag and its matrix, bit for bit, on every frame both played), the
LevelFinish frame and the SR; a different TraceHash is said too. Frames are the GUI's frame numbers (the core's n
minus 1). When one run ended earlier than the other (the core counts the frames only one played as a ball difference),
the tooltip says so instead of "differs". The first difference of the other fields is named; when it is `points`, it
is said as the known difference it is ("the game takes a 500 ms point off one frame later than the headless engine;
not a fault"), and the tooltip says that later differences of the other fields are not looked for (the core reports
only the first). Every verify tooltip ends with what is known to differ without a fault and is not compared
(docs/retail.md, "Full trace fields and HS"): the camera by a few thousandths of a unit, frame 0's physics clock, the
fields the game does not fill (the ball's object name, the contacts' normal, point and partner), and the points on
single frames. Each new verify is logged once.

**Compare** takes either trace as either side (`TraceRef`: a record and whether it is the game's). The choice
(the Compare workspace's toolbar button Compared records…) lists
each record's headless trace and, for a record with one, "<record> · original game" (" (stale)" when stale); its
tooltip says what it is and lists the known differences. The usual check is two clicks: the record's context menu in
Records → "Compare: headless against the original game" (reference: the headless trace; compared: the game's;
Compare comes to the front). With a record's two traces as the pair, a "Verify:" line above the tiles shows the same
verify, and a click on a difference moves the playhead there. The game sides are not kept in the project's
`compare.*` settings (the game traces are not saved); further compared game traces are `App::compare_games`. The Map
and the Dashboard keep showing the headless pair (`App::comparison()`). A game trace's HS row in the split table is
its records counted as the headless HS is; its tooltip says that the game's own HS is in Records and that its points
are one higher on single frames. Compare opens with one record when that record has a game trace.

**Timeline**: when the verify found a ball difference, the event lane has a red "game ≠ headless" tag at its frame and
a dashed red line across the lanes; its tooltip names the frame. A click there moves the playhead, as anywhere in a
lane.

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
- The Dashboard's heading is drawn as large as the speed, at the right of its line (on a line of its own when the
  window is too narrow, the room for the Compare delta kept while the record has a reference). The acceleration
  circle shows the horizontal acceleration as the map is turned (x to the right, z up). Under them a tile each, drawn as the tiles below, for the velocity (the raw `velocity`, read
  with the raw part, "–" before the ball has physics) and the acceleration (`accel.x`, `accel.y`, `accel.z`, the
  mean over 0.1 s of game time), each with its world components x, y (up) and z.

- The Dashboard's keys are the keys the trace executed (the record's where the trace has no frame). The Frame
  Inspector's delta, rate and keys are the record's own and editable. The delta and rate fields commit when they lose
  focus after an edit, to the frame they were opened on: `bts_edit_set_frames` for the delta, `bts_edit_set_rate`
  (keep frames) for the rate, one undo step each. Each key cap is one `bts_edit_set_keys` on that frame.
- The Frame Inspector lists every channel of `bts_channel_at`, with vector components folded into one row, in groups.
  Forces holds the `acc.*` split (docs/core.md, "Forces") and the record's terms it is made from. Contacts past
  `contact_count` are hidden. Its context menu and its Copy all button copy at full precision
  (`%.17g`), tab-separated.
- Three readings rest on **assumptions** (the first two are now core channels, `psi_phase` and `camera_quarter`, with
  the same rules; the Dashboard still computes the camera reading itself, with the offset in degrees):
  - **PSI phase** (`psi_phase()` in reading.hpp, also the Map's colouring): n is the core's `psi_phase` channel
    (docs/core.md); above 132 fps it shows `n / k` with k = fps / 132, at 132 fps and below the PSIs the frame ran.
  - **Camera**: `camera_yaw`'s nearest quarter turn Q0..Q3 and the offset from it in degrees.
  - **Pressure bar**: full scale is the 99th percentile of the record's positive `pressure` values (SR01: about 54,
    while single spikes reach 190).
- **Spin rad/s** and **Spin axis** tiles: the core's `spin`, and `spin_heading` with `spin_tilt` (the axis's
  horizontal direction as the Heading, then its angle above the horizontal; the tilt alone when the axis is
  vertical). Rolling straight ahead the axis points to the right of the travel (the Heading + 90°), and a wood or
  stone ball rolling without slipping turns at its speed / 2: HS01_4741 at frame 9 000 reads 17.1 u/s, Heading 89°,
  Spin 8.6 rad/s, axis 179° -9°.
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
  (the score as the game counts it at the level end); the Records tooltip gives the parts. In Compare the tile and the
  total are named "HS (headless)", or "HS (headless count)" when either side is the original game's trace (its records
  counted as the headless HS is, not the headless run's HS; the game's own HS is in Records). The log line of a finished
  run ends with "HS total (collected + pending in flight)", or "HS total" when nothing is in flight.

### Compare workspace (2026-12-10)

Edit and Compare are workspaces (the toolbar's Edit and Compare; `App::workspace`). The program always starts in
Edit. Each has its own windows in its own dock space, so each keeps its layout while the other is shown; the
View menu lists the shown workspace's windows, and View → Layout → Reset layout lays both out again. Original game is the Edit workspace
with the Game View on the original game. The Compare workspace's windows: Game View (`cmp_views`), Map (`cmp_map`),
Curves (`compare`, the window below), Force analysis (`cmp_force`), Dashboard (`cmp_dashboard`), Timeline
(`cmp_timeline`), and its own Records and Log tabs. The Edit workspace's Game View keeps its render engine while hidden.

**The shared axis** (`gui/align.*`, `App::compare_axis`). The reference and the compared records (`compare_list`,
the original game's traces included) share one playhead, `App::compare_t`, a point of the axis. The axis is game
time (ms): each frame of a record lasts its own delta on it, so every record runs at the same speed whatever its
frame rate (SR01 at 240 and at 264 fps side by side). With the Timeline's *Fold pauses* checked (project setting
`compare.fold_pauses`, off by default) the frames while the game is paused (from a pause event to the resume,
`align::pauses_of`) take no time on it in either mode: a pause is cut out and is never compared; unchecked, a pause
runs on the axis like any other time. Two ways to put the records on it, the toolbar's Align switch
(project setting `compare.align`):

- Same time: every record at the same game time since its start; a record that has ended stays at its last frame.
  With equal frame deltas this is the same frame number (it was "Same frame", counting frames, until 2026-12-10).
- Same place: anchors are moments every record has, matched against the reference: the SR start, a checkpoint lit (by
  its sector), a ball change (the same new ball within 4 units of the reference's place, in order), a score ball taken
  (within 4 units, in order), the level finish, and pairs of frames the user marked. Between two anchors each record
  plays at its own pace; the one that reaches the next anchor sooner waits there until the slowest has reached it, and
  from the anchor all go on together. Its wait is the game time it was ahead. Nothing is stretched or interpolated:
  wherever a record does not wait, the axis runs at its game time. An anchor that would send a record back (out of
  order) is not used. The kinds used (`compare.anchors.kinds`, default: SR start, checkpoints, ball changes, finish),
  the anchors removed (`compare.anchors.off`) and the pairs marked (`compare.anchors.manual`) are kept in the project
  (docs/core.md).

The toolbar's Anchors… lists every anchor found in all records with its frames, a switch each, and the kinds; anchors
marked by hand can be removed there. In the Timeline, right click an anchor's tag in the ruler to remove it, and right
click a frame of each record ("Mark frame … for an anchor") to make the frames a new anchor once every record has one.
Playback moves the axis at the playback speed; Step moves the current record (else the reference) by a frame, Home and
End and every seek move the axis (a seek to a frame of the current record goes to the point where it shows that
frame). The current record's playhead follows the axis.

- **Game View** (`gui/windows/compare_views.cpp`): one picture, the reference's run drawn by a render view at the
  frame it shows, with every compared record's ball in it as a ghost (at most 8): the player ball of the type the
  record has there, translucent, lit in the record's colour with the ball's own texture faintly over it, at the pose the
  record's trace has at the frame it shows (no interpolation; docs/engine.md 11.5). A record of another level or map
  has no ghost. A line per record in its colour, the reference first, gives its name, frame and SR, how long it
  waits while it waits (in seconds), and for a compared record without a ghost why. When only the ghosts move (the
  reference waits at an anchor or is past its end) the render engine draws the same frame again with them, without
  a seek. The view closes (its render engines go) when the window is not drawn.
- **Map**: one map with the route of every record of the axis on the level, each in its colour (the reference
  grey), and each ball at its frame; a waiting ball is a ring. No colouring by channel and no route list here. The
  hover finds the nearest frame of any record's route (its name in the tooltip); a click makes that record the
  current one and moves the axis to where it shows that frame.
- **Dashboard**: a column per record, the reference first, each the whole Edit dashboard of the frame the record shows
  (speed, the acceleration circle with its trail and axes, the tiles, the keys, the contact and its pressure bar)
  under a head with the record's colour, name and frame and, while it waits at an anchor, how long; a compared
  record's speed row also has its Δt against the reference at the same place (the Curves' Δt) and at the last split.
  The columns fill the window when it is wide enough, else each keeps a dashboard's width and the table scrolls.
- **Force analysis** (`gui/windows/force_analysis.cpp`): a view per record side by side (the reference first), each
  at the frame the record shows, drawn as the Edit window's (the ball's wire frame, the collision meshes, the contacts,
  the arrows), titled with the record's name in its colour, with one legend that switches the terms and the spin and
  one arrow scale; each lists its terms' sizes and its spin rate under it, a row for every switched-on term whether
  the frame has it or not ("–", faint: support and friction without a single contact, the contact term with one,
  damping and contacts on a frame of two PSIs), so the rows and the views keep their place from frame to frame. Its
  aim button makes a mechanism the object of every view (Force analysis, "In the Compare workspace"). **Turn together** (on at first): the
  views share one turn and zoom (a drag on any of them, the wheel, the view cube in the last one's corner;
  following, they look as the first record's game camera). Off: each view keeps its own turn and zoom, starting
  from the shared one (a drag or the wheel on a view changes that view; the view cube and the Zoom slider act on the
  view clicked last, and the cube sits in its corner; a view that follows looks as its own record's game camera);
  on again, every view takes the direction and zoom of the view clicked last. Back to the game's view sets every
  view back. A right click on a view: Back to the game's view (that view), Turn the other views to this one, and
  Turn to the view of (a submenu of the other records); turned to another view's direction, a view stays fixed in
  the world (the other records' cameras differ) and keeps its zoom. With Turn together on, the last two are
  disabled.
- **Timeline**: the Fold pauses check box above it, the shared ruler (seconds of game time; the mode at its left, the
  anchors' tags; a press scrubs the axis), then a block per record: its name in its colour, events and key lanes, each
  frame as wide as its delta. Where a record waits, its lanes are hatched with how long. The anchors are lines across
  the blocks, the playhead too. The
  current record's block is edited as in the Edit workspace (clips, edges, painting, selection, the menu, the keys); a
  press in another block makes its record the current one. Rows share the window's height down to 0.9 em; below that
  the blocks scroll (the wheel over the names) under the ruler, which stays at the top. `timeline.cpp` keeps one state
  per workspace and a geometry (`Geo`) that maps a record's frames onto the axis.
- **Several files at once**: a drop of several files, or several chosen in File → Import, are imported together
  (`App::request_imports`): one dialog lists every file whose level the name does not tell (or all of them when the
  options ask, as they always do outside a screenshot run), each with Original level or Custom map: an original
  level's number, or a custom map, from a list of the maps the project's records already run (picking one also takes
  the level place they use) and the other rows' maps, or a file chosen there (`.nmo`; the first one chosen goes to
  the other custom rows still without one), and the level whose place it takes, level 1 unless chosen (the note says to choose the one the record was
  played in: BML+'s `CustomMap.LevelNumber`, random among 2 to 11 when that is 0). Import waits until every custom
  row has its file. In the Compare workspace the imported records join the comparison (the first
  is the reference when there is none); the last one is the current record. A project dropped with them opens and
  they go into it.

Checked with the hidden GUI on three, then five, records of level 1 (SR01 at 264 and 240 fps, HS01): the same-place
axis waits at the SR start, checkpoints 2 to 4 and the ball change, with the waits hatched; the same time; the two
pictures; the map with five routes and balls; a drop of two files added both to the comparison; the blocks scroll
under the ruler; a key paint in the reference's block re-simulated it from a snapshot and the axis followed (the
edited run died before checkpoint 2, so only the anchors before it remain). Since the same-place axis is game time
(2026-12-10), and so is the same-time mode's: SR01 at 264 fps beside two at 240 fps on a ruler in seconds, the same
time at frames 9 000 and 8 181; three steps of the reference (frames 9 000 to 9 003, 11.4 ms) move a 240 fps record by
the frames that take that long (8 344 to 8 347).

### Compare

The Compare window (design 12.3, the Compare mockup; in the Compare workspace, titled Curves) compares one or more
records with a reference. The first compared record is `compare_other`, the pair the Map and the Dashboard show;
further ones follow it in the project setting `compare.others` (comma-separated names, which the App keeps when
`compare_other` changes). The comparisons are the App's (`app.comparison(id)`); the window copies the curves and
splits out of each when its serial moves.

- The records are chosen with the toolbar's Compared records… (Compare workspace): a row per trace with the
  reference (a radio button) and compared (a check box; records of another level than the reference's are disabled),
  or with the Records list's context menu (set as reference, add to / remove from the compared). The Curves window
  shows the choice read only: the reference, and the compared records (click one to make it the first, the one the
  tiles show). Lines have colours by role: the reference grey, the first compared record blue, the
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

### Custom maps

A record may run a custom map (`bts_record_info.map_path`): the engines load the `.nmo` into its level's place, which
still decides the start ball, the sky, the music and the level bonus. The toolbar's record list and the log name it
("custom map NAME (level 3's slot)", `App::level_text`); Records shows the level as "3*", with the map's path in the
tooltip, red when the file is missing or changed since it was chosen (an offline file: the record does not run until
its file is chosen again). Records' context menu: Custom map file… (choose the file: a missing one found again, or
another map) and Use the original level; both are undoable and simulate again. The Map, the Force analysis window and the
contact names read the record's own level data (`bts_level_get_for_record`). Compare offers only records of the
reference's level and map. Playing a custom map in the original game is refused.

### Force analysis

The Force analysis window (`gui/windows/force_analysis.cpp`, window id `force`, a tab beside the Map) shows the current record's ball at the playhead in one
view, 7 units from the centre to the nearest edge at the first zoom, without perspective. At first, and again after
**Back to the game's view**, the view looks as the Game View does (title "As the Game View"): along `camera_dir`, the
game camera's direction of view, which looks down on the ball (the camera's horizontal right to the right, the
screen's up up; level along `camera_yaw` when a frame has no camera direction), so world up and gravity are shortened
as in the game's picture. The user turns it (title "Turned by you"), and it then stays fixed in the world while the
playhead moves and the game camera turns:

- a drag on the view turns it as a turntable about the view's centre: across about the world's up, up and down about
  the screen's right, never past looking straight down or up; a right or middle drag (or Shift and a drag) moves the
  view (the point under the mouse stays under it; the centre is then a world point off the ball's centre, and the
  collision meshes reach that much farther); Back to the game's view centres it on the ball again; a right click
  without a drag opens the view's menu; the wheel over the view, or the Zoom slider above it, zooms (0.2 to 8 times; at
  1 the nearest edge is 7 units from the centre); Back to the game's view also sets the zoom back to 1;
- ImGuizmo's view cube in the top right corner (`third_party/ImGuizmo`, MIT; x red, y green, z blue): a click on a
  face, an edge or a corner turns the view to look from there, easing over some frames; a drag on the cube turns the
  view as well;
- the world's axes, small, in the bottom left corner, in the cube's colours, show which way the view looks.

**What it analyses.** The player ball, or a mechanism. The line above the legend starts with an aim button (a ring
with a cross) and says what the window analyses ("Analysing the player ball", or the body's name with a Player ball
button back to the ball). A click on the aim button stops playback, brings the Game View to the front and puts it in
pick mode: a cross follows the mouse over the picture, a banner over the picture says "Click a mechanism to analyse it
in Force analysis · Esc cancels", and the camera's drags stand back. A click on the exact picture asks the render
engine which physics body lies under that pixel (`bts_view_pick`, docs/core.md "Game view"): a mechanism (any body
that moves: a mechanism's part, a box, a stone ball) becomes the window's object and pick mode ends; the player ball
makes the ball the object again; a floor, a rail or nothing leaves a note in the banner and in the window's line ("…
does not move: click a mechanism", "Nothing with physics there") and pick mode on, as does a click before the
frame's exact picture has come. Esc, the aim button again, closing the window or switching the Game View to the
original game ends it. The button is greyed, with the reason in its tooltip, while the Game View shows the original
game (its picture cannot be clicked) or is closed. Each Edit window has its own object, and so has the Compare
workspace's window (below).

A body comes from the Game View's render engine (x87-soft physics, whatever the project's backend), reported with
each exact picture it draws (`bts_view_set_watch`, `bts_view_body_get`): the view centres on its centre of mass and
draws its collision shape (the engine's convex pieces; a sphere as three circles), the zoom fitted to the shape when
the shape first comes; its contacts as points and planes in their kind's colour; and the terms Total, Push (its
force blocks), Gravity, Damping and Contacts and joints (the rest of the total: the contacts and what holds the
mechanism), with its spin. Keys, Support and Friction are not shown for a body. The status line says when the values
are of another frame than the playhead (the Game View's picture is behind, as while playing), when the body is at
rest (the physics put it to sleep: no gravity) or never moves, when its speed at the PSI before is not known yet (right
after a restore: the total and the rest come at the next PSI) and when the frame ran more than one PSI. While no new report comes (the Game View's picture still on its way, a preview) the last one stays, its frame named in
the status line. Without any report (the Game View closed) or without the body in the engine's world or
its physics at this frame (its sector not active yet) the view says so instead of drawing.

**Joints.** A body's report lists what holds it (`bts_view_joint`): the constraints of the physics' local solver,
named by the axes they hold (a hinge: the point held and one rotation free or limited; a ball joint: the point held,
every rotation free; a slider: every rotation held and one direction free or limited; fixed: everything held), and its
springs. While a body is analysed the controls have a **Joints (N)** node under the Forces node: beside it **Draw in
the views**, and in it a node per joint, numbered, with the kind, the other body ("the world" for none), a hinge's
limits in degrees, a slider's in units and a spring's length now and without force; opened, a joint shows its place,
a hinge's axis or a slider's direction, a spring's other end, constant and damping, and a constraint's point on the
other body when that lies apart from its point on this one. The **Forces** node (the legend, the direction and the
arrows' length, in every Force analysis window, for the ball too) and the Joints node fold, open at first; a joint's
own node starts folded. The controls sit in a region of their own above the views, as tall as they are while that
leaves the views 8 em, else that much shorter and scrolling (the wheel over it); folding the nodes gives the views more
room, and a window too small for any view says so. The view
draws the joints with their numbers in orange: a hinge as a bar along its axis through its
point, a slider as a double arrow along its direction, a ball joint as a dot, a fixed joint as a square, a spring as a
zigzag between its ends, and a thin line to the constraint's point on the other body where that lies apart (a
slider's travel). In the Compare workspace the Joints node lists the first drawn view's joints and every view draws its own.
What they pull with stays in Contacts and joints. A constraint of another solver (none was seen in the 13 levels)
would be listed as a constraint without axes.

**In the Compare workspace** the Force analysis window has the same line: its aim button picks in the Compare
workspace's Game View (the reference's picture; greyed while that window is closed), and then every view shows that
body in its own record at the frame the record shows. The reference's report comes with that picture
(`gui/windows/compare_views.cpp`); each compared record of the reference's level and map gets a render view of its own,
opened while a body is analysed and closed with the picture, which replays that record (x87-soft, also where the
compared trace is the original game's or the 2002 physics') to the frame the record shows and draws a 128 x 96 picture
there for the reports only (no spare engine, no previews). It watches the same object id: every render engine loads
the level the same way, so the ids agree, and a report whose name is not the body's counts as not found. A record of
another level or map, and every compared record past the first 4 (each view is a render engine, about 360 MB), says
so in its view instead. Each view's title adds "at rest" when the physics has put the body to sleep and "values of
frame N" while its report is of another frame; the rows under the views list the body's terms; the status line is the
first drawn view's. A screenshot script's `picture` line waits for these views as well.

**Another Force analysis window** opens one more, docked beside it, with a view, terms and arrow scale of its own:
Force analysis 2, 3 and 4 (window ids `force2` to `force4`, also in the View menu; closed at the start and after Reset
layout). A right click on a view gives Back to the game's view and Turn to the view of, a submenu of the other open
Force analysis windows: the view takes that window's direction (its zoom stays), and follows the game camera when
that window does. The view draws:

- the ball's mesh from the level blob (`BALL` class, by the ball's name) as a wire frame turned by `ball_matrix`
  (row vectors: world = local x M); the paper ball collides as the hull of that mesh, the wood and stone balls as a
  sphere of radius 2, drawn as a circle;
- the collision meshes the view reaches, behind the ball: every level mesh of a floor, a rail or a stopper (the static
  objects of the physics groups, and the finish platform; from the level blob) with a triangle that comes within
  the view's reach, faint, those of the objects a contact touches a little brighter, so the surroundings stay
  drawn while the ball is in the air (a mechanism's parts move and have no level mesh);
- the stored contacts: over the meshes the collision piece each contact touches (the engine's convex block of the
  partner, `bts_piece_get`, placed by the contact's matrix; a floor's or a rail's is the one triangle touched, a
  module's its whole block), its faces filled and outlined, the touched face or edge brighter in its kind's colour;
  with neither a piece nor a level mesh (the 2002 engine and a piece whose message has not come yet, or a
  mechanism) a 6-unit square of the plane through the contact point across its normal (a line when seen edge on);
  and on top of everything the point, as a ring with a dot in the colour of what the ball touches (floor yellow,
  rail cyan, stopper pink, wood tan, mechanism lime, ball light blue, unknown grey), the same for every point of one
  kind; the kinds touched are named once each under the view's title, so points close together do not hide each
  other's names;
- the terms of the last PSI's acceleration (`acc.*`) as arrows from the centre: total, keys, other push, gravity,
  damping, and support and friction where the core splits the contact term (one contact), else the contact term
  whole. The contact term is drawn when it is at least 0.2 u/s², so a bounce that ended inside the PSI shows. The
  arrows are drawn in the view's units: a slider sets how many units 1 u/s² is long (0.01 to 0.8, default 0.2, so
  gravity's 20 u/s² is 4 u, two ball radii);
- the rotation, in pink (the core's `spin.x/y/z`, docs/core.md): the axis as a faint line through the ball, over it
  a bar along the axis with no arrowhead (it is not a force), 0.5 u each side of the centre per rad/s (a ball rolling
  at 15 u/s turns at 7.5 rad/s: 3.75 u each side), and a ring around the axis 2.5 u from the centre whose arrowhead points the way the ball's surface moves there
  (the velocity ω × p of its points, so the sense reads right in the game's left-handed world). Nothing is drawn
  below 0.05 rad/s.

The legend above the view is a row of chips that wraps to the window's width: per term a swatch (filled while its
arrow shows), the name and, in the Edit window, its size in u/s² (physics seconds, as the speed) in a fixed-width
slot, and Spin with its rate in rad/s; a click shows or hides the arrow (Spin: the axis, the bar and the ring). The
chips' widths come from the names and the fixed slot alone, so the layout does not move as the values change. The
arrow-length slider follows the direction choice on its line when there is room.

**Direction** (All, x, y (up), z, Custom) chooses what the terms show. All: each term whole, its arrow and its size.
An axis: each term's component along it, the size times the cosine of the angle between them (the dot product with
the axis's unit vector), signed, + along the axis and - against it, in the legend and the Compare lists; the arrows
lie on the axis, drawn through the ball as a faint line with "+" at its positive end, the terms a few pixels apart
across it so arrows on one line stay apart. Custom: two sliders, heading (0° = +z, 90° = +x, as the dashboard's
Heading) and tilt (above the horizontal, ±90° straight up or down). The spin is not affected. Each window has its
own direction. Notes say when the
engine has no forces (the 2002 engine: the total only) or the frame ran two or more PSIs (no damping or contact).

### Script debugger

The Script debugger (`gui/windows/scripts.cpp`, window id `scripts`, in the View menu; closed at first, docked with the
Timeline) shows the level's Virtools scripts as their behavior graphs, with the activity of the frame the Game View's
picture shows. Everything comes from the Game View's render engine (x87-soft, whatever the project's backend; docs/core.md
"Game view", docs/engine.md 11.8), which only reads: no building block or parameter operation runs for it.

- **Which scripts.** At first every script of the level. The aim button (as Force analysis's) stops playback and picks
  in the Game View's picture: a click on any physics body (a mechanism, the ball, a floor) lists that object's own
  scripts and every script with a building block that acts on it (its target), marked with the object's name ("P_Modul_25_Bridge's", "acts on P_Modul_25_Bridge");
  **Whole level** lists every script again. The filter keeps the scripts whose name or owner holds its text. The
  pick only hits physics bodies; an object without one is reached through the whole level's list. The list is asked
  again at each frame the playhead stands on (a level's own scripts, its modules', exist only once it has loaded).
- **The tree.** A node per script: its name, its owner and its number of behaviors, orange when it ran this frame,
  dim when inactive. Open, it shows the script's graph as one row the window's width, and under the row a node per
  nested behavior graph that has building blocks of its own, with its own row (and so on down). Rows are 22 em high
  and can be made higher or lower by dragging their bottom edge. Up to 16 scripts can be open at once; their activity
  is reported with every exact picture.
- **A row** (imnodes, `third_party/imnodes`, MIT) draws the graph: its own inputs and input parameters on a node at
  its left ("In"), its outputs and output parameters on one at its right ("Out"), and between them its building
  blocks and nested graphs (their parameter inputs, then their behavior inputs, outputs and parameter outputs, each a
  pin), its parameter operations and its local parameters (one line each). Behavior links are grey, parameter links
  blue. The layout is computed once per graph: columns along the links from the inputs (a loop's link back is left
  out), each parameter source just left of what reads it, the nodes of a column in the order their sources sit. A
  drag on the background (middle button, or Alt and the left button) pans the row; the wheel over it zooms (10 % to
  300 %, about the mouse; the list then does not scroll under it: the wheel over the tree's lines or the scroll bar
  scrolls it); nodes can be dragged; the mini map at the bottom right shows the whole graph. A row's toolbar: **Whole
  graph** zooms and moves the view so the whole graph fits; **Go to the selected block** (a block clicked first) zooms
  in on it and centres it, as a double click on a block does; **100%**; **Follow**; and the zoom. imnodes has no zoom
  of its own: a row draws at its font size, item spacing and imnodes' sizes times the zoom, and its nodes at their
  places times it.
- **Follow** (a row's, ticked: a new row starts as the last one ticked or unticked) keeps the blocks running in view:
  the blocks of the row that ran in the last 0.6 s (UI time; one frame's set changes from frame to frame, that union
  much less) are framed, or only those of the latest frame any ran when the union would need a zoom below 60 % (a
  chain that went from one end of the graph back to the other), and the view glides there (the zoom and the centre
  eased exponentially, time constant 0.18 s). Following never zooms out below 60 % (blocks of one frame far apart:
  centred, some out of the view, the text readable). It moves only when one of them is out of the view (and the view
  is not centred on them already) or the view is zoomed out below 45 % of the zoom that would fit them, then goes on
  until there; the zoom changes only when they do not fit (or are that small), so along a
  chain of blocks the view pans at one zoom. While no block of the row runs (paused, or none ran) it stays still.
  Zooming, panning (a drag, the mini map) or a toolbar button turns it off; the main loop keeps drawing while it moves.
- **Activity** (of the picture shown; the line under the object says its frame): a building block that ran this frame
  has an orange title, one that stays active a green one; a set behavior input or output is a filled yellow pin; a
  link that carried an activation this frame is orange, one waiting out its delay violet (none was seen waiting at the
  end of a frame in the checks). It is the state at the end of the frame's processing: a block's inputs are usually
  consumed by then, so the pins show what waits for the next frame and the titles what ran. A force block
  (SetPhysicsForce) runs only when switched on or off: its force stays on the body between. Previews and the
  original game have none.
- **Values.** Each exact picture carries the open scripts' parameter values with their activity, while playing too;
  each is shown in a fixed slot at the end of its parameter's line (cut to 14 characters; the whole value, up to 255
  bytes, in the pin's tooltip). An operation's output is shown as last computed (the engine never computes it again).
- **Tooltips**: over a building block its prototype, target and what it did this frame; over a parameter pin its
  type and whole value; over a behavior link its delay and whether it fired or waits.

The ids are the render engine's world's: another record or level lists the scripts again. The Compare workspace has no
Script debugger.

### Map

The Map (`gui/windows/map.cpp`, design 12.2, 13) draws from above with x to the right and z upward, as the core's
`bts_map_render` does, but as vectors with the draw list, so it stays sharp at any zoom (level 13: about 2 ms a frame).

- The level comes from the session's level data, so it appears after the first run of the level loads it. Floor, wood
  and rail triangles are drawn lowest first and shaded by height; walls seen edge-on are left out. When zoomed out,
  the rail tubes' long edges are drawn as lines, so thin rails stay visible. Death zones are faint red boxes. Objects
  use the mockup's symbols, and hovering one names it with its sector.
- Routes: the current record, the records ticked under Routes (same level), and in Δt mode the Compare pair. The
  current record is coloured by the chosen channel (the speed, the velocity's and the acceleration's world
  components x, y (up) and z, the height, ...). The project's colour rule for the channel gives the palette and
  range; without one the palette is viridis and the range runs from the 2nd to the 98th percentile (for a velocity or
  acceleration component, a range about 0). Contact and ball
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

- **Lanes.** A key track draws each run of held frames as a clip, with its length in frames when it fits; a run split
  by the razor is two clips, a pixel apart each side of the split. The Rate lane
  shows runs of equal delta, labelled as in the toolbar ("264 fps · 2x · 2 frames/PSI", or "264" when short), and
  marks the first 6 frames after a rate change, where the 2002 delta smoothing settles (design 7.2). A run whose PSI
  ratio is not whole is labelled in orange, and runs narrower than 3 px join into one hatched span. Events come from
  the trace, and stale ones are dimmed. An event's label stops before the next event's line: it is cut with "…", or
  left out when less than 3 em is left (the tooltip names the event); events on one pixel share the first one's
  label. Zoomed in to 6 px a frame or more, small ticks mark the frames that run a PSI.
  Frames the last edit made stale (`[valid_frames, …)`) are hatched in amber behind a dashed line.
- **Snapshot bar.** With snapshots in use for the record (the session keeps them, the engine can, no fault turned
  them off for the record) a thin bar runs above the ruler and scrolls and zooms with the frames. Green: an edit at
  this frame continues from a snapshot, the newest one at or before it (from the first state to the end of the
  trace's valid frames). Red: frames before the first state, where an edit replays the record from its start, and,
  while a run is due or playing, the frames it has not reached since the last edit, so the bar fills in green from
  left to right as the run plays and takes states. Past the end of a run that stopped early (game over, LevelFinish,
  cancelled) the bar is empty. Each state's own frame is a brighter mark when the states in view are at least 0.3 em
  apart (after the memory budget thins the states the marks are further apart). The tooltip names the frame and, on
  green, the snapshot an edit there continues from ("Snapshot at frame 2 641: an edit here continues from it."), on
  red before the first state "No snapshot before this frame: an edit here replays the record from its start.", on
  the red tail "The simulation has not reached this frame yet.", past a run's end "The last run ended before this
  frame.". A press on the bar scrubs, as on the ruler. With snapshots off for the session, with the 2002 backend or
  an engine that keeps none, and for a record whose snapshots a fault turned off there is no bar, and the Timeline
  is laid out exactly as before. The colours are its own: a muted green (`#3d8f5a`) and red (`#9a3b42`), darker than
  the Space clips' green and the red "game ≠ headless" line, with the marks in the theme's ok green (`#8fe0a8`). The
  list comes from `bts_session_snapshot_frames`, fetched again only when the session, the record, its version or
  the states held (`bts_session_snapshots`: count, first, last) change; the bar is at most four rectangles (its
  background and three runs of one colour) plus the marks in view.
- **Speed.** Only the frames in view are drawn. Below one pixel a frame, clips closer than a pixel join into one span
  (a split's two clips too),
  and the walk skips the clips that span covers (a binary search), so the cost follows the pixels, not the clips. On a
  66 000-frame record the window takes 0.05–0.6 ms a frame at every zoom (2.6 ms the worst single frame), measured with
  `--input`.
- **Mouse.**
  - The wheel zooms at the cursor (from the whole record to 48 px a frame). Shift+wheel, a horizontal wheel, the
    middle button or the scroll bar under the lanes scroll the view.
  - Ruler: press or drag to scrub. This only moves the playhead over the cached trace and never waits for an engine.
    In the Compare workspace the scrub steps from frame to frame of the current record (the reference when it is not
    on the axis): the playhead goes to the start of the frame under the mouse, except where the record waits.
    Shift+drag on the ruler selects frames on every track.
  - Key tracks: drag a clip to move it (`bts_edit_move_run`), or one of its ends to trim (`bts_edit_move_edge`), in the
    header's drag mode (overwrite or ripple). Drag empty cells to select frames × tracks; a selection that includes
    the Markers or Events lane covers every track. A plain click moves the playhead and clears the selection. Shift
    extends the selection, Ctrl+drag paints one key on or off, and a double-click toggles the key at that frame.
  - Clips narrower than 4 px are not grabbed; zoom in to drag them.
  - **Razor** (the header button, or C; V or Esc goes back): the frame boundary nearest the mouse is marked on the key
    track under it (bright where a split is possible: both frames hold the key and there is no split yet), and a
    click splits the clip there (`bts_edit_split`, one undo step); with Shift the mark runs across every key track
    and a click splits every key's clip held across that boundary (one undo step). The two clips then move and trim
    apart: a drag of one moves it alone (overwrite: it stays a clip of its own where it lands, split from a clip it
    touches; ripple: as any clip), and a drag of the split itself rolls it inside the run (overwrite) or grows and
    shrinks the clip before it (ripple). The keys stay held across a split, so a split changes no run. A clip's
    context menu has Split here (at the boundary nearest the right click) and Join with the clip before / after.
    The splits are saved in the project ("cuts") and follow every edit; one goes when the key is no longer held on
    both sides, or when the frames around it are removed or their rate changes.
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
  (delete the frames), Ctrl+A, M (add or remove a marker at the playhead), F (zoom to the selection or the record), C
  (the razor on or off), V (the razor off), and Esc (the razor off, else the selection cleared). A paste whose rate differs from the target asks whether to keep frames or game time (`BTS_RATE_ASK`).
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

- **Turn score balls toward the camera** is on by default for the source engine and its Game View.
  The original game does this while drawing. A small shift can change when a ball is collected.
  Turning it off makes simulation faster, but recordings may play differently in the original game.
  The 2002 backend and the original game ignore the switch. A change invalidates this record’s
  previous trace and snapshot matches. It does not restart the session or the engine pool.
- The header names the record it applies to, a DEFAULTS or QUIRKS badge, Reset to defaults, and the last run's SR and
  TraceHash (the engine's, which covers only the ball: a quirk that changes something else leaves it equal).
- Switches: one checkbox each, with the description below; the tooltip gives the description and the basis. The score-ball switch also shows the warning inline.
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
when a project opens, when the project's backend changes (toolbar, Settings, undo), by every `restart_session()`, by a
change in Settings that leaves what the running session read as it was (a row of the other backend), and when the
wizard closes, never per frame. A change of a setting the running session read does not refresh `run_setup()` (the
answer keeps describing what the session started with); the waiting line in Settings says when the engines would not
start with the settings as they are now. For the 2002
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

1. Welcome (called "Language" until 2026-12-10): the language, English or Chinese, applied at once, and the
   interface scale, the slider Settings has (75 % to 200 % in steps of 5, `setup::scale_slider`): the scale is applied
   when the slider is let go and Finish writes `ui.scale` when the slider moved it, and the time unit, Game time or
   Physics time as in Settings (applied at once; Finish writes `time_unit` when one was chosen). When the settings have no
   `language` and no `--lang` is given, the default follows the system's UI language: Chinese when the first entry of
   `SDL_GetPreferredLocales` is `zh` (Windows: `GetUserPreferredUILanguages`; elsewhere `LANG`, then `LANGUAGE`). Only
   an opening of the wizard at start applies this default, so every other run keeps English unless set.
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
5. Original game (optional): on Windows the game copy and the mod for playing in the original game, the copy check
   and Install / Remove (see "Setting up the original game"); elsewhere one line saying that it needs Windows. Next
   is always enabled but while an install or removal runs.
6. Check: starts a probe (`bts_probe_start`) for x87-soft, for the render engine when it resolves, and for the 2002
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
when the user chose an engine on the Engines page, and on Windows `retail.copy` when the original game's page has a
copy and `retail.mod` when a mod file was chosen there. It never writes a bundled engine's path: an empty engine setting
means the bundled one. The command-line options the written values replace (`--game-root`, and `--engine` /
`--render-engine` for a chosen engine) stop overriding them for the rest of the run, the engines start when no
session is open (with one open the changed values wait for the user's restart of the engines, as after a change in
Settings), and the command-line file opens.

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
- *Time unit*, above it: **Game time** or **Physics time** (the default), the user setting `time_unit` (`game` /
  `physics`), applied at once; the setup wizard's Welcome page has the same choice. The level runs the physics at a time factor of 2 (a physics second is half a game
  second), so a speed per game second, as the game's own speedometer (TT SpeedOMeter: the position change over the
  frame's game time) and community speedometer mods measure, is twice the speed per physics second that IVP and the
  trace keep, and an acceleration four times (gravity 80 u/s² instead of 20). Every value stays per physics second in
  the core and the GUI and is converted where it is shown (`ui::per_s`, `ui::per_s2`, `ui::in_time_unit` by the
  channel's name): the Dashboard's speed, velocity, acceleration (its circle's rings with it) and spin, the Map's
  colourings by speed, velocity and acceleration with their legend, the Compare workspace's speed chart, Force
  analysis (the terms' values, the spin, the arrows' length label) and the Frame Inspector's speed, velocity, spin,
  push, gravity and acceleration fields (Copy too). A colour rule's range is kept per physics second and shown and
  typed in the time unit. Unchanged: positions, times, the channels' own descriptions and the joints' constants.
- *Interface scale*, the last row: a slider from 75 % to 200 % for the size of the text and the controls, applied
  when it is let go; 100 % removes the setting.
- **When a change takes effect: the engines restart only on the user's word.** The session reads the engine
  (x87-soft, 2002), the game folder, the process count, the scratch folder and the snapshot settings only when it
  opens, and a restart throws away its traces and snapshots and simulates every record again. So a change of one
  of them is saved at once and restarts nothing. While what a session would read now differs from what the running
  one read (`App::engine_settings_wait`), a line in the warning colour at the top of the page says "Changed
  settings take effect when the engines restart; every record is then simulated again." with a **Restart engines**
  button (Simulate → Restart engines does the same), and the Log gets one line. When the backend could not run
  with the settings as they are now, a red line under it says "With these settings the engines will not start:"
  and why (the top line and the banner keep describing what the session started with). The line goes away when
  the engines restart, or when the settings are put back to what the session read (the snapshot switch off and
  on again, the slider back). The note under the table says that the engines never restart by themselves. The
  process slider is saved when it is let go. The values are compared as the engines read them (`App::engine_settings`,
  `App::view_settings`), so another way of writing the same value does not wait: snapshots unset, `on` and `2`, a
  budget of 1024 and none, a process count of 0 and none. A row a command-line option overrides in this run does
  not wait: the option stays in force after a restart too; nor does a row of the backend that is not running. The
  setup wizard's Finish follows the same rule. While no session is open (the backend not set up yet, or nothing
  simulated) nothing simulates: the setup is checked again and the records that waited for it are simulated. What
  still restarts the engines by itself: a change of the project's backend (toolbar, Settings → Project, undo), which
  no session can outlive, and opening another project. The Game View's render engine follows the same rule on
  its own account: the render engine row and the picture size reopen it at once, but for the x87-soft game folder,
  the process count and the snapshot settings an open view keeps what it opened with until the engines restart
  (`App::engine_generation`), and while they differ from the settings the waiting line shows (`win::engines_wait`),
  also on a 2002 project and with no session open. A restart reaches the view while its tab is hidden too
  (`win::game_view_hidden`): with other settings its engine ends then, and the view opens again when it is drawn.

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
text <game folder>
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
probe
wait 2
key Enter
wait 3
idle
seek 15000
wait 2
picture
```

(The third Enter leaves the 2002 page, which shows only on Windows with the x86 engine; the fourth leaves the
original game's page, skipped; the fifth is Finish.)

## Setting up the original game

`gui/setup.cpp` (`setup::GameCopy`, `setup::game_copy_view`), `gui/windows/settings.cpp` (the Original game tab). The
original game (docs/retail.md) plays in a **game copy**: a Ballance folder of its own, with BallancePlayer, BML+ and
the 2002 `physics_RT.dll`, made from the user's game for the Studio. The GUI does not make copies; it says what one
is and how to make one (the steps the copy check looks for, in the user's terms: a package ships no other
instructions), and checks, fills and empties the one chosen. Everything it decides comes from the core: `bts_retail_copy_check`, `bts_engine_resolve` of
`BTS_ENGINE_KIND_RETAIL` (the mod), `bts_retail_install_plan`, `bts_retail_install` and `bts_retail_uninstall`. It
starts no game: the only way to a game from here is the Play button, which hands the Game View the original game
("Game View: the original game"). There is no test start: `btstudio check --probe` is the start to the main menu.

**Where.** The setup wizard's page "Mod installation" (named "Original game" until 2026-12-10; optional, after the
2002 page, before Check; it can be skipped with Next) and the tab Settings → Original game (the third tab, after
Project and User). Outside Windows both show one line instead: playing in the original game needs Windows, its player
being a Windows program; the Studio then simulates with its own engines only.

**What they show** (English and Chinese; the core's own texts, which are English, are shown as they are):
- two sentences on what a game copy is (a separate folder copied from the user's game, used only by the Studio) and
  that the user's own game folder is never changed (the Studio writes only its mod, only into the copy chosen, only
  after a confirmation); then how to make one: copy the whole Ballance folder, install BallancePlayer and the BML+
  release the mod is made for, put the 2002 `physics_RT.dll` into `BuildingBlocks`, set `FullScreen=0`, a 4:3 size and
  `SkipOpening=1` in `Bin/Player.ini`, choose the folder, and Install puts the mod in;
- the game copy (a path field with Browse…; in Settings the setting `retail.copy`, in the wizard a field saved at
  Finish) and the mod file (`retail.mod`; empty means the setting's, else the one bundled beside the core: the line
  under it says which file is used and its build id, or that none is found; a package brings the mod in `mod/`
  beside the core library);
- the copy check, run on a worker thread whenever the copy or the mod changes (`setup::GameCopy::get`; it reads and
  hashes about 20 MB): a headline from the core's `ok` ("This game copy is ready to play", or how many items need
  attention), the versions (BallancePlayer, BML+, the mod installed with its build, another build, or none),
  `Bin/Player.ini` as read ("the Studio never edits it": size, `FullScreen`, `SkipOpening`), the other mods (they
  stay), a running game of the copy with its process id, then one line per item of the original game: the player,
  `Player.ini`, windowed (`FullScreen=0`), the 4:3 shape and the skipped intro (warnings, amber), `VxMath.dll` and
  the 2002 `physics_RT.dll` (their sha256), BML+ (the release the mod build is made for), BML+'s settings
  (`Overclock` off), the mod, and the three mods that also drive the game (BallrainIO, TASSupport, BallanceTAS), each
  with a tick or a cross, the file and the core's detail (what is wrong and, for most, what to do); for the items
  whose detail does not say what to do, a line of the GUI's own (choose another folder; copy the original file of the
  2002 game; install BML+, or that release of it, or choose the mod made for this one; install the mod with the button
  below); in Chinese also for the items whose English detail says it (full screen, the shape, the intro, `Overclock`,
  a conflicting mod), so the action is in Chinese too. A conflicting mod's label names what was found ("Another mod
  drives the game") rather than "No other mod …" under a cross. Then one line for the game files the x87-soft check
  wants and one for the level files that are the retail ones.
  Since 2026-12-10 the view shows less at once: the headline, the versions, a running game of the copy, and only
  the items that need attention (in Chinese, an item whose instruction is in Chinese names its file without the
  core's English sentence). Everything else is under "Details (N checks passed)", closed until it is clicked:
  the items that passed, the game files, the mod that comes with the Studio, the level files, `Bin/Player.ini` as
  read and the other mods. A mod file that is not the Studio's own, or is missing, keeps a line of its own above
  the headline. `GameCopy` takes every path as its absolute form, whatever spelling a caller gives it: the wizard's
  page asked with the typed text and the view with the absolute path, which on Windows differ for any path typed
  with backslashes, so each answer replaced the other and the page switched between "Checking the game copy…" and
  the result for as long as it was open (v1.1 and before);
- Install the mod…, Remove the mod… and Check again. Install is greyed out, with a line saying why, while the copy has
  no BML+ or not the release the mod is made for, or has a mod that also drives the game (the core's plan would refuse
  it; the plan stays the authority; with no copy chosen it is greyed out with no such line). The dialog's Install is
  also held back when the plan itself names a refusal (a line beginning "Refused", e.g. a copy without its
  ModLoader/Mods folder; the Game View's dialog does the same). Install and Remove are greyed out, with a line, while a game of the Studio plays,
  is on its way or is closing (`App::game_running`: the Game View's game unless refused or failed, a run to the end;
  whichever copy that game uses, one game at a time being the rule);
  the dialog's Install / Remove is held back the same way if such a game started while it was open. The other way
  round, no game handle opens and the Game View's game gets no new target while an install or removal runs, the
  Game View's own, Settings' or the wizard's (`App::copy_job`). The core refuses only once the copy's `Player.exe`
  runs, not while a game is between its checks and its start; this closes that gap for the Studio's own games. Each
  action shows its plan first in a dialog and does nothing
  until it is confirmed: Install shows `bts_retail_install_plan`'s text word for word (the file copied, its target,
  "Nothing else in the copy changes", and the core's "Refused: …" line when the install would be refused); Remove
  shows the one file it deletes, worded by the GUI from the copy check (the core has no plan call for a removal; the
  CLI words it the same way), "nothing to remove" when the mod is not there, and "Refused now" while the copy's game
  runs. The plan and the action run off the UI thread. The outcome stays under the buttons ("The mod BTStudioIO is
  installed in the copy", or the core's refusal after "The game copy is in use: " or "The mod was not installed: " /
  "The mod was not removed: "), goes to the log, and the copy is checked again. After an action that succeeded, a Game
  View that shows a refusal tries the copy again (`App::retry_retail`), so the refusal goes away by itself; a game
  that plays is left alone (a refused action changed nothing). The check also runs again whenever the Game View's
  game opens or closes (`App::Retail::generation`), so "runs now" and the Game View's own install show up;
- Settings only: Play in the original game (the Game View's source := the original game, the Game View to the front;
  disabled with a tooltip while no record is open) and which source the Game View shows, then what playback in the
  original game does (hidden and muted, up to the playhead, edits ahead of the game apply as it plays, an edit of
  frames it played or a step back past its kept pictures starts a new game that catches up without drawing).

**The wizard installs the mod at Finish, and says so first.** When `retail.copy` is not set, the page's folder starts
as the Ballance folder chosen on the first page: a player's game folder that has BallancePlayer and BML+ is the
folder the original game plays in, and a separate copy is only for those who want their game left as it is. While
the folder can take the mod and has not got this build of it (or is still being checked), the page shows a switch,
on by default: "Install the mod BTStudioIO into this folder when I press Finish", with what that writes (one file,
`ModLoader/Mods/BTStudioIO.bmodp`, nothing else) and that the mod does nothing while the user plays the game
themselves. Finish then asks the core for the install plan and installs unless the plan refuses (no BML+ or another
release of it, a mod that also drives the game, a game of that folder running); the outcome is a Log line, and the
last page's summary names the folder and the install. With the switch off, or where it was never shown, Finish
installs nothing.
Since 2026-12-10 the page is shorter. It has one sentence on what the page is for and three on what a game copy is;
the switch's note is one line; the mod file's field shows only when no mod comes with the Studio or one was chosen;
the view below has no Install and Remove buttons (the switch is the install; Settings keeps the buttons), only
Check again; and while the switch is on and the mod can go in, the missing mod is not listed as a fault: a folder
that lacks nothing else reads "This game copy lacks only the mod, which Finish installs" with a tick.
Checked with the hidden GUI on a scratch copy, a path typed with backslashes and a trailing one: the page's picture
is the same at eight moments (the released program alternates between two), a folder with wrong `Player.ini`
values lists them in both languages, Details opens, and Finish installs the mod.

**The wizard and Finish.** The page opens with the setting `retail.copy` in its field (the field takes the keyboard,
so a script types the path), checks it as it is typed, and offers Install and Remove into that copy at once (an
install changes the copy, not the settings). Finish writes `retail.copy` (absolute) when the field is not empty,
whatever the check said (the Game View then says what the copy lacks), and `retail.mod` only when a mod file was
chosen on the page. Next is held only while an install or a removal or its dialog is open; Enter in the copy field
is Next.

**A wizard path is checked when the typing ends (since 2026-12-10).** The wizard's path fields (the game folder, the
engine files, the 2002 folder, the game copy, the mod file) used to hand every keystroke to the wizard, and each check
asks "is the result I hold the one of this text", so a check ran for one half-typed path after another. Now a field
keeps what is being typed to itself (`path_field` in `gui/setup.cpp`) and the wizard's value changes only when the
user has finished with the field, by Enter or by leaving it, and the text is another one than before, or when Browse
chose. While a changed text is not yet the value, a line under the field says that Enter checks it and that what is
shown below is for the path before. Enter in the game folder's or the game copy's field is still Next: when the
folder just typed has to be checked first, the step is taken as soon as its check has ended and passed
(`Wizard::enter_pressed`); a folder that does not pass stays on the page with its findings. A text that was being
typed when its page or the wizard closed is dropped. Checked with the hidden GUI: a path typed and left unfinished
starts no check, the path and Enter go on to the next page by themselves, a field left by a click elsewhere is
checked and the page stays, a changed text over a checked folder keeps the earlier result with the line, and the
whole wizard by Enter installs the mod.

**State.** The wizard owns its `setup::GameCopy`, and `App::game_copy` is the Settings tab's: the two may look at
different copies (the wizard is drawn over Settings), and one check at a time runs per object. `App::setup_busy`
(the screenshot script's `probe` line) also waits for them, the check, a plan and an action. A job still running at
exit is waited for by its future, so an install is never left half done.

**Not run:** Browse… in these rows (a native dialog on the desktop), an install or removal refused because the real
game runs (the refusal was shown with the fake player running), the Linux page in a screenshot (the Linux build and
its tests ran), the 1280 × 800 size. Checks: "Checks of the original game's set-up" below.

## Layout presets and toolbar

View → Layout offers four presets; each lays out both workspaces and says which windows are open (`gui/layouts.cpp`,
one table entry per preset and workspace). The chosen one is kept in the layout file (`Preset=`), and View → Layout →
Reset layout goes back to it (both workspaces, each when it is next shown). Settings, Accuracy and Engines are closed
until they are asked for and then open as tabs in the node the preset gives them.

| Preset | Edit workspace | Compare workspace |
|---|---|---|
| Standard (`standard`, the Main mockup) | Game View (Settings, Accuracy as tabs), Map (Force analysis as a tab) and Dashboard on top; Timeline (Records, Log, Engines as tabs) and Frame Inspector below | the picture, the map (Curves and Force analysis as tabs) and the dashboard on top, the timelines below (Records and Log as tabs) |
| Big picture (`picture`, for watching) | the picture at 4:3 between Map over Force analysis (left, half each) and Dashboard (right), each column as wide as the room the picture leaves; Frame Inspector (right edge), Timeline, Records and Log (bottom) auto-hidden | the same with Map over Force analysis and Dashboard; the timelines, Curves, Records and Log (bottom) auto-hidden |
| Compact (`compact`) | two columns: the Game View with the Timeline under it; Dashboard (Map, Force analysis as tabs) over Frame Inspector beside them | the picture with the timelines under it; Dashboard, Map, Curves and Force analysis as tabs beside them |
| Analysis (`analysis`) | the Game View over the Dashboard in a column; Map and Force analysis large beside them; Timeline and Frame Inspector below | Map and Force analysis large with the Dashboard beside them; the timelines and Curves below |

- Floating windows (a preset's, or any window dragged out of its dock node) are at least 12 × 7 font sizes. When the
  main window changes size they keep their places and sizes in parts of it (the layout file keeps the main window's
  size, `View=`, so a layout saved in a large window opens in a small one the same way); they stay inside it, and
  shrink only when they no longer fit.
- Big picture: the picture's window has no padding; it draws only the
  picture, 4:3 at the node's height (or width), centred on a dark ground; its header (the badge, the source, the size,
  the camera) and status lines lie in a box over the picture's top left while the mouse is over it (in the Compare
  workspace the camera's controls, top right).
- Auto-hidden windows (`gui/sidebars.cpp`), as Visual Studio's tool windows, in every layout. Three ways to hide one:
  the upright pin on its tab (or a floating window's title bar), left of its close button, hides it on the nearest
  edge (the bottom for a window in the lower part, else its side); dragging it (its tab pulled out, or a floating
  window by its title) onto a band along the left, right or bottom edge of the main window, which the drag lights
  ("Auto hide here") and over which ImGui's own dock targets are off, hides it on that edge; a right click on its tab
  or title gives Auto hide and Auto hide on (left, right, bottom). Docked tabs are padded after the name for the pin. The window leaves a tab on a strip along that edge
  of the main window (turned a quarter on the sides); a click on the tab slides it out over the layout along the edge
  (a third of the room, or as wide or tall as its inner edge was last dragged) and stays in front of the layout but
  under an open dialog or menu (the unsaved-changes question's buttons stay reachable), a click elsewhere or Hide slides it
  back, its lying pin docks it back in the dock node it left (or in the dock space when that node is gone). The strips take
  their room from the dock space only while an edge has a hidden window. The hidden windows and their sizes are kept
  in the layout file (`Hidden=`); a preset says which windows it hides.
- A preset brings its main tabs to the front by selecting them in their tab bars for the first frames (a focus picks
  a tab only while its window keeps the focus); a `--focus` or a click in that node ends that. When the "Opening the
  project" note, the setup wizard or the welcome guide closes, the focus goes back to the window that had it only when
  that window's tab is in front (at the start ImGui would give it to the last window to appear, the Log, and bring its
  tab forward); a reload keeps the Timeline's focus. The welcome guide waits while another modal is up.

### Window sizes

Every window fits its content to the room it has; the rules depend on the window's size and on template widths
(the record's last frame, the widest badge, a combo's longest choice), never on a value of this frame, so nothing
jumps as the playhead or a run moves. `ui::same_line_if_fits` is the wrapping row.

| Window | When it is narrow or low |
|---|---|
| Game View | the state badge has a slot as wide as its widest label; the header's controls wrap to more lines; each combo is as wide as its longest choice; the display rate is left out where it does not fit |
| Timeline | the header's controls wrap; the range and zoom show only where they fit at their widest; the label column is as wide as its longest name (at least 6 em); the rows share the height down to 1 em (the tags' text shrinks with them, to 0.7 em at least), below that the window scrolls (the wheel over the names) |
| Frame Inspector | Copy all goes to its own line; the label column is as wide as its labels; the number fields give way to their units; Shift, Space, Q, Esc and Enter go under the arrows; the field names' column is at most 45 % of the width |
| Dashboard | the frame and time go to their own line, then lose the time (a tile has it); tiles three, two or one to a row |
| Compare Dashboard | side by side while each column has 14 em, else one under the other |
| Map | the fit keeps the level clear of the legend at the bottom (measured at its largest for this colouring and these layers) |
| Force analysis | the controls scroll in their own region when they would leave the views less than 8 em, and the Forces and Joints nodes fold; the Compare views leave out their term list below 8 em |
| Curves | tiles six, three, two or one to a row (at least 9 em each) |
| Records, Log | the buttons wrap; the Log's filter gives way first |
| Settings | the label column is at most 40 % of the width (at least 6 em); labels wrap |

The UI font is drawn at Segoe UI's em size for its line height: Helvetica (macOS) fills its whole line with its em,
so at one font size its letters were a third larger than on Windows and overflowed the widths made for Segoe UI. Each
UI font (and the symbol and CJK fonts merged into it) is scaled to that proportion from its own 'head' and 'hhea'
tables; one within 3 % of it (Segoe UI, Microsoft YaHei) is left as it is.

### Settings from an older version

The settings file carries the version of the TAS Studio that made it (docs/core.md, "User settings"; files of 1.9.1
and earlier carry none). At start, when the file is an older version's (`bts_settings_version` says older), a question
opens before the setup wizard, the file named on the command line and the welcome guide: Migrate (迁移设置) keeps
every setting as it is and marks the file with this version (`bts_settings_migrate`), then the start goes on; Clear and
restart (清除并重启) clears the settings and restarts as below. Each new version asks once. A file of a newer version
is read as it is, with a line in the log. A `--screenshot` run does not ask and leaves the file as it is unless it
passes `--ask-settings 1`.

If the snapshot folder contains store files, the dialog shows **Also delete the old snapshot files** with their
total size, measured once when it opens. The box starts checked and applies to both buttons. Uncheck it to keep the
files. Deleting them leaves projects and logs intact. The next time you open a record, it plays from the start
once to rebuild its snapshots.

**Clear settings and restart** (Edit → Clear settings and restart…, and the button under the settings file's path in
Settings → User) asks first, then asks about unsaved project changes as Quit does, and quits. Once the engines have
closed, `main()` deletes the settings file (`bts_settings_clear`, also when the file does not parse) and the layout
file `gui-layout.ini` (which is then not written at exit), and starts the program again with the same command-line
options, an `--input` script left out. The new run is a first start: the setup wizard, then the welcome guide.
Projects, snapshots and logs stay. A log started again in the same second gets a `-2` name instead of writing over the
last one.

### Welcome guide

`gui/guide.cpp`. On the first start (no layout file) it opens once the setup wizard, if any, has closed; Help →
Welcome and layouts… opens it again. It says what the main windows are for and shows the presets as pictures (four,
two or one to a row, as the width allows); a click lays the windows out with that one at once. Show me around starts a
tour: a shade over everything but one window (the toolbar, Game View, Timeline, Frame Inspector, Dashboard, Map, the
menu bar), each brought to the front, with a note beside it (Back, Next, Skip; the arrow keys and Esc work too). In a
window too low for the page its text and pictures scroll above the buttons.

- The toolbar's Edit and Compare show those workspaces ("Compare workspace" above); in the Compare workspace the
  toolbar has the Align switch and Anchors…. Original game makes the original game the Game View's source and shows
  the Edit workspace with the Game View in front; it is lit while the Game View is in view with that source.
- The toolbar wraps: a group (the workspaces, Record, Backend, New frames, the transport, Speed, the frame readout)
  that does not fit the window's width starts a new row, and the bar grows by a row (a large interface scale, a
  narrow window). At 100 % and 1600 px it is one row, in English and in Chinese.
- The frame and game time sit in a slot as wide as the record's last frame needs, so nothing moves with the playhead.
  The run status ("Simulating · 44% · 9 216 / 20 590 · 0.12 s", with the record's name only when it is not the
  current one) is right-aligned after it, as in the mockup, when the toolbar has room for a whole line (about 24 em);
  otherwise the menu bar shows it, left of the project name (at 1600 px and below). The place depends only on the
  width and the record, so it does not move during a run. A line that still does not fit is cut with "…" and shown
  whole in a tooltip.
- Changing the current record moves the playhead to frame 0 (the same frame number is another place in a record at
  another rate).
- File → New .tas… (Ctrl+N, or Records → New…) makes an empty record (`App::create_record`, `bts_record_create`): an
  original level from 13 buttons, or a custom map in a level's place (as the import dialog chooses it); a name that
  follows the level (`level05`, or the map's name) until one is typed; the frame rate (the project's rate for new
  frames to start with); the length in seconds, shown in frames. The record becomes the current one, is simulated and
  the Timeline comes to the front. It has no .tas file until the project is saved (then beside the project) or it is
  exported.
- The Records window's level and colour and Settings' ball-ball contact order are record properties, which the core
  does not undo (`bts_record_set`); the level menu and the contact-order note say so. A colour is set once, when the
  colour picker's drag ends.

## Engines

The Engines window (`gui/windows/engines.cpp`; View → Engines, Simulate → Engines…, `--focus engines`) shows what is
running, and changes nothing but through its one button.

- **What the session runs with** (`bts_session_get_info`): the backend, the engine, the game folder and the scratch
  folder as the session resolved them when it opened, how many simulations run at a time and whether one engine is
  kept loaded ahead, and the snapshots (the interval, the memory for all records, one engine's share, the idle
  engines kept; "off", or that the 2002 DLL backend keeps none). These are the values in force: a setting changed
  since then is not in them, and the waiting line of Settings → User shows here too while one waits.
- **A line of totals**: the engine processes, their memory together, the snapshots they hold and their size; and
  the **Restart engines** button (the same as Simulate → Restart engines; its tooltip says that every record is
  simulated again).
- **One row per engine process** (`bts_session_engines`, and `bts_view_engines` for the Game View's render
  engines): what it is for (a simulation, an idle engine that keeps a record's snapshots, the spare, the check
  from frame 0, one that is ending, the Game View's exact, spare and preview engines), the record and the level,
  what it is doing (starting, loading the level, playing with the percentage and the frames it has played, going
  back to a snapshot, waiting, ended; a Game View engine: the frame it is at), the snapshots it holds and their
  size, its memory (private bytes on Windows, the
  resident set on Linux; "–" where the system does not tell), its process id and its build.
- With no session: "No simulation engine is running: no record has been simulated yet.", or that the backend is
  not set up. The Game View's engines are listed whether a session is open or not.
- The window reads the core about three times a second, not every frame: each read asks the operating system for
  every process's memory. The original game (Player.exe) is not an engine of the session and is not listed.

## Snapshots

With snapshots on, an edit behind the playhead continues the record from a stored moment of the game near the edit
instead of replaying it from frame 0 (docs/snapshots.md 10). The core does the work; the GUI sets it up, says what
happened and warns when a check found a difference. With snapshots off (they are on by default; the switch is in
Settings) the GUI shows nothing of it, and every line and status is as before.

- **Settings → User**, after "Engine processes": *Snapshots* (a switch, on by default, the user setting `snapshots`:
  seconds of game time, or `off`; unset is on at 2 s), *Snapshot interval* (seconds of game time, 0.5 to 600, default
  2; greyed while off; the value the switch writes when it goes on), *Snapshot folder size* (MB of disk for the
  snapshots of all records together, 64 MB and up, default 1024, the setting `snapshot_budget_mb`; greyed while off;
  the snapshots are files kept between sessions, docs/snapshots.md "The store"). Each has a tooltip
  on its label and its control saying what it does and what it costs; the switch's adds that the 2002 DLL backend keeps
  no snapshots. The session reads these settings when it opens, so a change (the switch at once, a number when its
  field is left) takes effect when the user restarts the engines, like the engine rows ("When a change takes
  effect" above); until then the run status and the Timeline's bar keep showing what the running session does.
  `snapshot_homes` and `snapshot_dir` (the folder) have no row. The setup wizard does not ask about snapshots.
- **The run status** (toolbar or menu bar, `App::status`). While a run that continued from a snapshot plays:
  "Simulating · 44% · … · continued from frame 5 809"; a run that replays after an edit: "… · replayed from frame 0:
  <why>". When idle it no longer goes blank while snapshots are on: it shows the current record's last run after
  an edit and the states the session holds over all followed records, "Continued from frame 5 809 · states 21 ·
  30 MB" or "Replayed from frame 0: no snapshot before the edit · states 38 · 54 MB" (Chinese "从第 5 809 帧继续 ·
  快照 21 个 · 30 MB"). An idle line has a grey dot (a run: the accent colour; not set up or no engine: red).
  Its tooltip says what the current record holds (count, size, first and last frame), how many runs after an edit
  continued and how many replayed, the result of the check from frame 0 (passed, or waiting for a free engine) and
  the last run's restore time; after a fault it says that snapshots are off for the record until the engines
  restart.
- **Why a run replayed from frame 0**, one short phrase for the status and one sentence for the tooltip and the log.
  From the core's refusal (`BTS_NOTICE_RESTORE_REFUSED`): by its kind first (the restore failed in the engine; the
  engine did not answer or ended), then by the engine's reason: the engine keeps no snapshots; no snapshot at or
  before the edit; an earlier restore of the engine failed; its last run failed; no level loaded; an object made or
  removed after the snapshot; an object of the snapshot the game has not made yet; script data a snapshot cannot
  carry; a collision shape changed; a physics link (spring, joint, force) that cannot be made again; another change a
  restore cannot undo; the snapshot could not be read back; a request the engine did not understand; and one
  sentence for any other reason ("The engine could not go back to its snapshot."). The core also replays without a
  refusal when no state fits or the engine that held them is gone; the GUI then tells the reason from what the
  session held at the poll before the edit (`bts_session_snapshots`): the record's snapshots are off after a fault
  ("Snapshots are off for this record after a continued run differed from its replay.", or "... after a snapshot
  could not be put back exactly."); the engine keeps none (the 2002 backend, or an engine without them); no snapshot
  was held yet, or the edit is before the first one ("The edit is before the first snapshot, at frame 529."); else
  the engine that held them had ended, was needed for another record, or the record outgrew it. A record's first run
  says nothing. The engine's own reason text is a debug line of the log. `scripts/check_restore_reasons.py [TREE]`
  (the ctest `restore_reasons` when CMake finds Python 3) reads every reason the engine's host files can give for a
  refused restore (`engine/host/studio_host.cpp`, `studio_snapshot.cpp`, `studio_ck_state.cpp`) and fails when one
  has no entry in the table (`restore_why` in `gui/app.cpp`); a lost restore's reasons are left out (the GUI words a
  lost restore by its code).
- **A snapshot fault** (`BTS_NOTICE_DETERMINISM` with code 1: a run that continued from a snapshot differed from
  the cache, from its TraceHash or from the check from frame 0, or the engine could not put the state back): a
  warning bar under the toolbar (under the setup banner when both show) that stays until **Dismiss**: "SR01: a run
  that continued from a snapshot did not equal its replay from frame 0 (first difference at frame 1 057). The
  replay's result is the one shown. Snapshots are off for this record until the engines restart (Restart engines, a
  change of the backend, opening a project, or the next start of the program)." (a lost restore: "a snapshot could
  not be put back exactly (frame 1 500)"; Chinese "…在引擎重启之前（重启引擎、更改后端、打开工程，或下次启动程序），
  这个记录不再使用快照。"). No change in Settings → User restarts the engines by itself. The text wraps to more lines instead of being cut. **Show frame** (only
  while that record is current) moves the playhead there. Several faults stack: the newest shows with "(and N
  earlier)", Dismiss takes it away and the next shows. Nothing blocks or asks; the core has already replayed the
  record.
- **The log** gets the same events: "continued from the snapshot of frame 5 809 (put back in 15.1 ms)" (info),
  "replayed from frame 0: <sentence>" (info), the fault as a warning with the core's text as a debug line, the
  engine's refusal text as a debug line, and the run's "simulated … frames" line ends with "· continued from frame
  5 809" for a continued run.
- **The Timeline** shows where an edit continues from a snapshot (its snapshot bar, "Timeline").
- **The Game View** follows the same settings ("The Game View's picture source").

## Reload project

File → **Reload project** (Ctrl+R; `App::reload`) opens the project again from its file, so changes another program
made to it (the CLI, an agent driving the CLI) show without a restart. It keeps the workspace, the current record
(found again by name; the first record when it is gone) and the playhead, and the Compare playhead in the Compare
workspace; the undo history starts again, and the records are simulated as after an open (continuing from their
snapshots). It is disabled for a project that has never been saved.

File → **Close project** (`App::can_close`) asks first to save unsaved changes, then leaves the empty, unsaved project
a start without a file shows (as File → New project does). It is disabled when the project already is that: never
saved, no records and no changes.

Opening a project (Open, Reload, New, Close, a `.tas` opened as a new project) does not hold the UI: the old session is
closed (its engines stop and each record's snapshots are packed) and the new session is opened and every record's run
started on a thread (`App::start_opening`; the new session waits for the old one, as both use the snapshot store).
Meanwhile the project shows without a session and a small note, "Opening the project…", holds input back so nothing
edits the project while the thread reads it; a run asked for meanwhile starts when the session is there. On three
HS01 records a reload held the UI for about 1.3 s before (0.6 s closing the session, 0.6 s unpacking snapshots in the
first runs); now the longest frame during a reload is about 0.1 s.

- About once a second the GUI compares the file's size and modification time with those it opened or saved
  (`SDL_GetPathInfo`). When they differ the log says once "the project file changed on disk" and the menu item reads
  "Reload project (changed on disk)" until the next open, save or reload.
- With unsaved changes a question comes first, "Which one do you keep?" (with a warning line when the file changed
  on disk as well): **Use the file on disk** reloads and drops the unsaved changes; **Save the workspace to disk**
  saves the project as it is here over the file (what the other program wrote is lost) and reloads nothing; Cancel.
- Checked with the hidden GUI on a project the CLI changed while it ran: the change noticed within a second, Ctrl+R
  showing the new record with the current record and frame 5 000 kept; with an unsaved key edit the question,
  then Use the file on disk (the edit gone, the CLI's record there) and Save the workspace to disk (the file holding
  the workspace's records, the CLI's added record gone).

## Shortcuts

Defaults, each changeable in Settings → User by clicking the key and pressing the new one, with its modifiers held (Esc
cancels; while a row waits for its key no shortcut is carried out; a key bound to two actions is marked on both rows;
stored as the user setting `key.<action>`): Open Ctrl+O, New .tas Ctrl+N, Save Ctrl+S, Reload project Ctrl+R,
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
  is not modified and there is nothing to undo;
- the original game (results below).

### Checks of the original game (2026-12-08)

Offline, against the fake player (`bts_fake_player` as `Bin/Player.exe` of a synthetic copy, its new knobs `digits 1`,
which writes the frame number on each picture, and `gameover_at N`), SR01_1_14_457_264 (a copy of the reference
record), the fake engine as the headless engine, a fresh `--config-dir` per run with `retail.copy` and `retail.mod`
set by `btstudio settings`, every screenshot looked at and the frame read from a picture pixel (the fake's colour is
(f & 255, f >> 8)). The `game view:` line is quoted as "state, games started":
- the playhead at 3 000: PLAYING, 1 game, the picture of 3 000, EXACT; the toolbar button and the menu item do the
  same as the `source` line;
- a seek forward to 8 000: 1 game, picture 8 000; an edit ahead (Shift on 6 000-6 199): 1 game and the core's note;
  then a seek to 8 000: 1 game;
- an edit behind (Shift on 500-599 at 3 000): 2 games, picture 3 000; caught at 150 ms (the fake slowed to 250
  frames/s): "Starting a new game: an edit changed …", no picture; at 2.5 s: catching up at frame 490 with "This is a
  new game: …";
- a step back within the kept pictures (1 000 → 5 000 → 1 000): 1 game, picture 1 000 at once; past them (5 000 →
  4 000): 2 games, picture 4 000; caught at 150 ms and 2.5 s (3 000 → 2 000): the picture of 3 000 marked older, the
  new game's status;
- a new game that differs (the fake's `jitter_from 200`, 5 000 → 4 000): DID NOT REPEAT and "from frame 200";
- the ends: LevelFinish (the fake at 2 726, playhead 3 000): ENDED, 2 games, the last frame's picture marked older,
  "Result: level finished at frame 2726 · SR 0:10.329 · HS 4321"; GameOver after 1 500: "game over at frame 1500 · …
  no HS"; the input's end (playhead 20 589): "the input ran out at frame 20589"; a hang (the fake stops before 2 000,
  playhead 3 000): FAILED after 60 s, "the game made no progress for 60 s (at frame 1999) and was ended";
- the refusals: no copy, no mod file ("Choose the mod file…"), the mod not installed, another build, a conflicting
  mod (`TASSupport.bmodp`, no Install button), the focus guard's files missing (a folder holding only the real
  `.bmodp`, with the step's real copy: refused before any start), the copy in use (the fake started hidden by hand,
  inert, then stopped by its PID), each with its buttons; the install dialog, and Install clicked: the mod installed,
  the game started, picture 3 000;
- closing: a new project (File → New project → Don't save) and closing the Game View's tab each closed the game
  (0.01 and 0.02 s); playback (`key K`, 1.5 s): "Playing · the game's picture of frame 3393", the pixel 3 393, and one
  log line for the game (not one per frame);
- Chinese (`--lang zh`): every case above but the clicks (the new game's start and catch-up, the older picture, the
  hang's "game stopped", every refusal);
- the whole set (52 screenshots) was run again on the final binary (`runtime/<step>/off/batch.sh`, not tracked), every
  shot looked at, with the same states, game counts and picture frames as listed;
- Linux (the build image, `SDL_VIDEO_DRIVER=offscreen`): "Not supported on this system: playback in the original game
  is supported on Windows only".

After every run neither `btstudio-gui.exe` nor a `Player.exe` under the step's folder was left (a process list read
by path), except the fake started by hand for the in-use case, which was then stopped by its PID.

Live, hidden, in a development copy of the step's own (`scripts/retail_copy.py` from the game folder with BML+ 0.3.14,
mod `btsio-0314-c42b5261` installed with `btstudio retail install --yes`; `retail check` ok), x64soft final5 as the
headless engine, the read-only window sampler of retail-fix-b0 during every run. 7 runs, 11 game starts:

| Run | Playhead | Shown | Games | Sampler: samples (with the game) | Game in front | Foreground empty | Visible game |
|---|---|---|---|---|---|---|---|
| SR01 | 3 | EXACT: black (the level's fade-in) and the BML+ banner | 1 (main menu after 6.31 s) | 1 248 (659) | 0 | 0 | 0 |
| SR01 | 400 | EXACT: the start platform, its four flames, HUD 1000 | 1 (3.09 s) | 993 (432) | 0 | 0 | 0 |
| SR01, Chinese | 15 000 | EXACT: the ball on the wooden bridge, HUD 894 | 1 | 1 138 (577) | 0 | 0 | 0 |
| SR01 | 20 586 | EXACT: the finish cage, HUD 852; ENDED, "Result: level finished at frame 20586 · SR 1:14.446 · HS 1552 · points 852, lives 3, life bonus 200, level bonus 100, small balls in flight 0" (the reference's `meta.json`: LevelFinish n 20 587, SR 74 446.97 ms, HS 1552) | 1 (3.34 s, 5 858 frames/s) | 1 244 (668) | 0 | 0 | 0 |
| SR01, a later build (after the window change below) | 400 | EXACT, as the second row | 1 | 928 (373) | 0 | 0 | 0 |
| SR01, playback, the final build | 15 000, then `key K` and 3 s of playback at 1x | "Playing · the game's picture of frame 15787" with the playhead at 15 792 (792 frames in 3 s), EXACT, the ball on the wooden bridge, HUD 888 | 1 | 1 309 (725) | 0 | 0 | 0 |
| SR01, edits | 15 000, Shift on 16 000-16 099 (ahead), 17 000, Shift on 5 000-5 049 (behind), source switched away and back | the edit ahead: no new game; the edit behind: a new game, which ran into GameOver at frame 9 852 (n 9 853, SR 0:21.666): "game over at frame 9852 · no HS", the last frame drawn by one more game, the ball falling, HUD 957 | 5 (3.62-3.86 s, 5 514-6 524 frames/s); the close at the switch 1.29 s | 3 564 (2 885) | 0 | **1** | 0 |

After each run no `Player.exe` of the copy ran (`retail check`: `running_pid` none) and no `btstudio-gui.exe` was
left. **One empty foreground sample** (the edits run, so the sampler's "empty foreground" count is 1 there, 0 in the
other six). The sampler's sequence, times from the start of that run's fifth game (the one after the source switch):
the focus guard's DLL was mapped at +1.47 s; the foreground had gone from another program to the desktop app that ran
this step at +1.25 s with no user input, then to no window at +1.58 s with the user's input since the last sample, to
the taskbar at +1.59 s, and to a `btstudio-gui.exe` window at +1.67 s. That GUI is not this step's: its process (by
its id in the sample) is a Studio the user runs from another folder of the working tree, still running after the
step's runs. So the user switched to their own Studio through the taskbar, and the empty foreground is the moment of
that switch. No game window was in front or visible. Assumption: the switch is the whole cause; a focus fault of the
game's start at the same moment is not ruled out by the samples, but the sequence needs none. Independently of it,
the screenshot run's window is now created with `SDL_WINDOW_NOT_FOCUSABLE` (WS_EX_NOACTIVATE: Windows does not pick a
hidden screenshot window when the window in front closes or is minimized); the offline scripts' clicks still work with
it, and the two live runs after it (one start each) had no foreground change at all.

### Checks after the review of the original game (2026-12-08)

The review found three faults, each fixed and checked with the fake player (`runtime/<step>/off/batch.sh`, not
tracked; 54 runs, English and Chinese, every screenshot looked at):
- **The reason of a new game.** An edit taken ahead of the game, then a seek past the run's end (the run ends at 2 726;
  the playhead 1 000, Left on 1 500-1 509, then 5 000): the new game that draws the run's last frame is named as that
  ("This is a new game: it draws the run's last frame, which the earlier game did not draw"), `cause none`, 2 games,
  the same as the control without the edit. Before, it read "an edit changed frames the game had already played".
  Still named: an edit behind (`cause edit`, 2 games), a step back past the kept pictures (`cause back`, 2 games),
  each also caught mid-game. The reason is spent once the game is there: after the edit behind's game reached 3 000,
  a seek to 3 500 and playback catch up with no "new game" line (`cause none`); a step back to 1 000, then 100 ms
  later an edit at 6 000 (taken ahead) or at 2 500 (not taken): the game on its way still reads `cause back`.
- **A false DID NOT REPEAT** (found in this round): an edit behind the game right after its picture of the target
  made the new game report a difference at the edit's frame (3 of 4 such runs), because records the old game sent
  after the edit were taken for the new version. Fixed in the core (docs/core.md, "The trace"; test "records the game
  sends after an edit behind it are not taken for the new version", which failed 3 of 3 tries before).
- **The result after an edit.** The run finished at 2 726 (playhead 5 000), then Down on 100-499: 3 games, the new
  game plays to 5 000 and the Result line is gone (`result none`); without the edit the result stays (`result
  finish`). The core now answers `BTS_E_NOT_READY` there (docs/core.md "Result"; test "an edit of frames an ended run
  played takes its result away").
- **Closing the game.** With the fake set to take 2.5 s to exit (`exit_ms 2500`), a source switch away and back: the
  close took 2.52 s on its thread, the slowest UI frame 34 ms (27 ms in Chinese), the new game started after the old one
  had exited (1 game on the new handle, no "in use" refusal). The S7 build on the same script: 2 529 ms. Closing the
  tab and a new project: 31 and 27 ms.
- The review's smaller points: a finished level without an HS reads "no HS (the game did not give it)"; the older
  picture names the frame the game will draw (2 726 above, not 5 000); the Chinese for "behind the game" says
  在游戏已玩到的帧之前; a copy in use (the fake started hidden by hand), then a seek: "Starting the game…" while the new
  start is on its way (150 ms in), then the refusal and Try again again when it is refused; the install dialog shows
  "Checking the game copy…" until the plan is there, and Install, clicked, installs the mod and starts the game
  (picture 3 000).

Live, hidden, in the step's own copy (`btsio-0314-c42b5261`), SR01, with the sampler: (1) 4 000, an edit ahead at
6 000, 6 000, the source switched away and back: one game for the edit, the close 1.29 s on its thread, the slowest
UI frame 43 ms, the second game started 0.11 s after the first exited, EXACT at 6 000 (HUD 962); (2) Chinese, 20 586,
then Shift on 1 000-1 049: the new game ran into GameOver at 6 048 (SR 0:07.257), its last frame drawn by one more game
and its result shown, no HS; the slowest UI frame 146 ms (the sampler had a 337 ms gap at the same time: the machine,
not the GUI, by assumption). 5 game starts; the game in front 0, an empty foreground 0, a visible game window 0, and
no foreground change after any start.

### Checks of the original game's set-up (2026-12-08)

Offline, every screenshot looked at, English and `--lang zh`, a fresh `--config-dir` per run, the fake engine as the
headless engine and a copy of SR01_1_14_457_264: synthetic game copies (the fake player as `Bin/Player.exe` and as
`BuildingBlocks/BMLPlus.dll`, version `0.3.14+fake`; made-up game files; the real 2002 `physics_RT.dll` and
`VxMath.dll` copied in, so a copy with nothing wrong reads all green) and fake mod files with build ids:
- Settings → Original game in eight states, both languages: ready (every item ticked, "This game copy is ready to
  play"); the mod missing; another build of the mod ("not the Studio's file … install it again" and the GUI's "Install
  the mod with the button below"); no BML+ (BML+ and BML.cfg missing, "Install BML+ into the copy"); a mod made for
  BML+ 0.3.12 in a 0.3.14 copy (BML+ crossed, "the mod is built for BML+ 0.3.12", "Install that BML+ release … or choose
  the mod file made for this one"); BallrainIO in `ModLoader/Mods` (crossed, the core's "remove it from
  ModLoader/Mods", CameraUtilities listed as another mod that stays); Overclock on; `FullScreen=1` at 1600 x 900 with
  the intro on (full screen crossed in red, the shape and the intro in amber);
- the install plan in its dialog (the core's text, word for word), Install, then "The mod BTStudioIO is installed in
  the copy", a log line, the copy checked again and all green, the copy's mod file byte-equal to the mod file; the
  removal plan (the one file, in both languages), Remove, "… is removed from the copy"; with the copy's (fake) game
  running, "The copy's game runs now (process n)", the removal plan's "Refused now" line, and Remove giving the core's
  refusal under the heading "The game copy is in use"; the same with the game started by Play and Settings brought
  back to the front: the refusal, and the game left playing (one game, no close); Install into a copy without BML+:
  the plan's "Refused:" line, then "The mod was not installed: the game copy has no BuildingBlocks/BMLPlus.dll …";
- the Play button: the Game View in front with the original game, the (fake) game's picture of the playhead, EXACT,
  one game;
- the wizard's page in both languages (typed copy, the mod line, the check), the install from the page (its dialog over
  the wizard), and Finish writing `retail.copy`.

Live, hidden, in a fresh development copy made for this check with `scripts/retail_copy.py` (BML+ 0.3.14, no mod) and
the mod build `btsio-0314-c42b5261`, with the read-only window sampler running: the Settings tab read the copy all
green but the mod; Install wrote `ModLoader/Mods/BTStudioIO.bmodp` and nothing else (a sha256 listing of the 434 files
before and after differs in that file only), byte-equal to the mod file, and `btstudio retail check` then read `ok`
with the same versions, Player.ini values and items as the tab; `btstudio check --probe` reached the main menu in
3.43 s (4.79 s in all); Play in the original game on SR01 at frame 4 000 showed the game's own picture of 4 000 (HUD
977), EXACT, one game, caught up at 7 459 frames/s; Remove deleted the file again and `retail check` read the mod
missing, as the tab did. Two game starts, the game never in front and no game window visible in 1 475 samples, no
process left. The game's own start rewrote `ModLoader/Configs/BML.cfg` and wrote its logs and `ImGui.ini` in the copy
(docs/retail.md, "Game copies"); the Studio wrote only the mod file.

### Checks of the original game's trace (2026-12-09)

Offline, screenshot mode, English and Chinese: the fake player (`bts_fake_player`) as the game in synthetic copies, the
fake engine as the headless engine, a copy of SR01 as the record. The fake player gained three knobs: `headless_height
1` gives its ball the height the fake engine gives a record with the default quirks, so its records equal the headless
run's; `nudge_at N` moves frame N's ball x one float step (one frame differs); `point_late_at N` makes frame N's points
one higher (the game's late 500 ms point). The last batch on the final binary: 37 runs, all ending with code 0 (`off/batch.sh` in the step's
folder; in the batch before it one run ended with exit code 127 and no output and passed when run again), no
process left after any. The shots were looked at except en_points, en_paced, en_raw, en_remove and the Chinese equal,
compare, stale and game-reference shots, whose statements below rest on their log lines. Unit tests: `tests/test_game_trace.cpp` (the reading of
the verify, the stale rule, `bts_trace_copy` with the source's caches warm and the source changed and freed; with the
copy's cache reset taken out of `bts_trace_copy` it fails on the events) and the retail test of `bts_trace_copy`.

- Play to the end from Records' context menu: the run's end in Records ("SR 0:10.329 · HS 1234"), "equal to
  headless" with its tooltip; with `nudge_at 1000`: "ball differs from frame 1 000" (largest distance 2.38e-07 units,
  TraceHash differs); a click on it moved the playhead to 1 000 and the Timeline showed the "game ≠ headless" tag
  there.
- Compare by the two clicks (headless reference, game compared): the "Verify:" line, tiles, charts and splits; the
  game's trace as the reference through the pickers, with the headless one added as compared (its tooltip lists the
  known differences). The Map and the Dashboard kept the headless pair.
- An edit after the run (keys on frames 100 to 109): "stale · SR …" and "stale: play it again".
- The Game View on the original game, then Play to the end with a slow fake (1 ms a frame): the Game View said
  "Waiting: the original game plays … to the end", Records "playing 4%", the toolbar "Original game: playing … to the
  end · 4%"; once the run ended the Game View started its own game again and showed frame 0.
- The Game View's own game sought to the record's last frame: its run ended at LevelFinish and its trace was kept and
  verified ("equal to headless").
- A backend switch to the 2002 DLL (not set up there): the game's trace stayed, the verify said "after the headless
  run"; back to x87-soft: verified again, equal.
- No mod installed: "did not end" with the core's refusal in the tooltip and the log; a GameOver at frame 2 000 ("the
  game ended first, at frame 2 000"); a fake that never finishes ("input ran out"; "headless ended first, at frame
  2 726"); a fake whose ball height differs everywhere ("ball differs from frame 0").
- `point_late_at 1500`: "equal to headless"; the tooltip names the points at frame 1 500 as the known late point, in
  English and Chinese; the log line "· the known late point at frame 1 500 · TraceHash equal".
- Two records with no game trace (SR01 and a new empty record): Compare as before, `compare.others` written. Then SR01
  played to the end and its game trace added through "Add…" as the second compared line, clicked to the first place
  (the "Verify:" line appeared), removed with × (back to the two records); a click on the "Verify:" line selected SR01
  and moved the playhead to 1 000.
- While a slow run to the end played: "Stop playing in the original game", the record's removal, and a second
  request for another record each stopped it ("the run of … to the end was stopped"); the second record then played
  and verified equal.
- Records' "Compare: set as reference / set as compared" set the record's headless trace, also when the pair was a
  game trace before (two records, both played to the end: "headless against the original game" on the first, then
  "set as compared" on the second compares the second's headless trace).
- The Game View's game ended at LevelFinish, its trace kept; an edit behind it made Records "stale" while the new game
  started; once that game had ended (LevelFinish at 2 704) Records read "equal to headless" again.

Live, hidden, in the step's own copy (BML+ 0.3.14, `btsio-0314-c42b5261`), the engines final5 x64soft (x87-soft) and
x86p2002 (2002 DLL), with the read-only window sampler: four game starts, game never in front, no game window visible
(1 434, 978, 1 033 and 1 889 samples), no game process left (docs/retail.md, "The game's trace beside the headless one
in the GUI (S8b)"). Runs 1 to 3 used a build before the last changes of the verify's words and log line; run 4 is run
1 again on the final binary:

| Run | What | Result |
|---|---|---|
| 1 | SR01 played to the end from Records (7.5 s), verified on x87-soft, then the backend switched to the 2002 DLL | LevelFinish at 20 586, SR 1:14.446, HS 1552; equal to headless on both engines: the ball on all 20 587 frames, LevelFinish, SR, TraceHash and the other fields |
| 2 | the same, then Compare by the two clicks, in Chinese | Δt +0.000 at every split, SR and HS equal |
| 3 | the Game View's own game sought to frame 20 586 | the run ended at LevelFinish, its trace was kept: equal to headless |
| 4 | run 1 on the final binary | equal on both engines; the log: "equal to headless · other fields equal · TraceHash equal" for x87-soft and for the 2002 DLL |

### Checks after check 0 of the original game's GUI (2026-12-09)

Offline, screenshot mode, English and Chinese, on the final binary, every shot looked at: the Settings tab and the
wizard's page in the eight copy states of the set-up checks (32 runs, all code 0), the wizard's page from its top, and
the Game View, Compare and Settings shots below (fake player, synthetic copies).

- The page and the tab say how to make a game copy in the user's terms and name no document.
- A copy without BML+ (and one with BML+ 0.3.14 but a mod made for 0.3.12): Install greyed out with "The mod can be
  installed once the copy has the BML+ release it is made for"; the mod's own line no longer says to use the button. A
  copy with BallrainIO: Install greyed out with the conflict line, the item reads "Another mod drives the game" (有其他
  控制游戏的模组) and, in Chinese, what to do. Full screen, 16:9 and the intro: a Chinese line under each.
- Settings → Original game while the Game View's fake game played at 3 000: Install and Remove greyed out under the
  core's "The copy's game runs now" line (the GUI's own line is then left out). The wizard's page with another copy
  typed while that game played: both buttons greyed out with the GUI's line, English and Chinese. A game on its way
  whose Player.exe does not run yet (the gap itself) was not captured.
- Remove confirmed in Settings, then the Game View brought to the front (Settings hidden) and its source set to the
  original game: the mod was gone and the Game View showed the "not installed" refusal at once (a finished removal
  does not hold the Game View back while Settings is out of sight; its log line comes when Settings is drawn again).
- The Game View's install, English and Chinese: the plan named the copy and the mod file read when the dialog opened;
  Install, then the game played to 3 000 (EXACT).
- Compare with SR01's game trace as the compared side: the tile and the total read "HS (headless count)" (HS（按无头算法）).
- The edit-ahead line in Chinese: "游戏已接受编辑，无需开始新的一局：…".
- The log's "at frame" line leaves the speed out when the core gives -1 (some first games, offline and live); a game
  with a measure keeps it (offline 826 198 frames/s, live 5 466 and 6 145).
- The retail test of the hidden start: the fake player now compares the event it got by value with the test's named
  event (`CompareObjectHandles`), and checks that the comparison says "same" for the event against itself; in 100
  runs of that case (60, then 40 with the self-check) three read the bare value as a signaled object of the game
  while the comparison read 0, which is consistent with check 0's single failure being such a value (the game's spawn
  passes no handles), and all 100 passed; ctest passed three times in a row after it.

Headless only (no game), SR11 with final5 x64soft: while the trace re-simulates after an edit, every fourth of a second
one UI frame takes 35 to 45 ms in the drawing (App::poll under 1 ms); after a run single frames of 55 to 120 ms; a backend
switch 511 ms in App::poll (the engines restart). One run of three had an 18.9 s frame in App::poll with nothing
running (not seen again, cause not found).

Live, hidden, in the step's own copy (made with `retail_copy.py`, BML+ 0.3.14, no mod), with the read-only sampler,
three game starts: the Game View's refusal and the install plan (no start); Install from the Game View (the copy's
listing changed only by the mod file, byte-equal to `btsio-0314-c42b5261`, besides the game's own logs, `ImGui.ini`
and `BML.cfg` from its start), then SR11 at 3 027: EXACT, HUD 962; SR11 at 9 026, then Space on 2 000 to 2 049 (behind
the game): a second game, EXACT, HUD 1194, the log "caught up at 6145 frames/s" for it and no speed for the first.
Game in front 0, empty foreground 0, game window visible 0 (879, 1 619 and 2 059 samples); every peak of the game's
audio session at session volume 0 (no audible sound); no process left. The slow frames of the edit run (18 frames,
36 to 56 ms) all had App::poll at most 0.6 ms and came every quarter second while the headless trace re-simulated, as
in the headless-only run: the windows' drawing, not the game. Once a frame spent 43 ms in App::poll as the handle
opened after the install and the game started (assumption: the core's launch on the polling thread, which creates
the shared memory). Two single frames, 1.1 s in the drawing as the install dialog first appeared (before any game) and
0.64 s as the first game picture appeared, are not explained; the sampler's own largest gap during that game was
1.26 s, which points to load on the machine (assumption).

### Checks after check 1 of the original game's GUI (2026-12-09)

Check 1 found a Game View game playing a copy with `Overclock` on: the game's start does not look at it, the run went
to GameOver and its ball differed from frame 122. Offline, screenshot mode, English and Chinese, fake player and
synthetic copies (with the real 2002 DLLs, so `btstudio retail check` reads `ok` true for the clean copy); the
refusals, Check again, the buttons, the install dialog, the wizard and the live picture were looked at, the rest is
read from the runs' `game view:` lines and logs:

- Refused before any game (the fake player's `fake_player_seen.txt` never written): `Overclock` on ("The game copy
  cannot play yet: ModLoader/Configs/BML.cfg: Overclock 1, … set it off in BML+'s settings. Settings → Original game
  lists the copy item by item and what to do.", Check again); `Overclock` on with the mod missing (both lines,
  Install the mod…); a mod made for BML+ 0.3.12 (the BML+ line and the mod's, no Install); no BML+ (Check again, no
  Install); `base.cmo` missing; the mod missing or another build (Install the mod…); a conflicting mod (Check
  again). A copy whose two 2002 DLLs have another hash plays (EXACT at 3 000 and 6 000, 1 game), as the CLI only
  warns there.
- Check again: `Overclock` set back to 0 three seconds into the run (as BML+'s settings would), then Check again:
  the game started and showed EXACT 3 000 (English and Chinese).
- No copy and no mod file: "Choose the game copy…" and "Choose the mod file…" side by side; the mod file's tooltip
  names the two files of the focus guard that must be beside it.
- Install: a copy without `ModLoader/Mods`: the plan ends "Refused: the game copy has no ModLoader/Mods folder" and
  Install is greyed out; clicked on an earlier build (Install not greyed out), the failure showed under the refusal
  ("The mod was not installed: …", English and Chinese). Install on a copy without the mod: the game played to 3 000.
- Play to the end on a copy with `Overclock` on: no game, Records "did not end", the log "was not played to the end:
  the game copy cannot play: …".
- The record removed (Records → Remove… → Remove) and a new project (File → New project → Don't save) while a game
  with a 2.5 s exit played: the game closed in 2.53 and 2.52 s on its own thread, the slowest UI frame 24.8 and
  24.4 ms.
- The Game View's paths behind the check, on the final binary: edit ahead and behind (also caught mid-start and while
  catching up), step back past and within the kept pictures, past the end, at the end, GameOver, the input's end, an
  edit after the end, a source switch and closing the tab gave the same `game view:` lines (state, games, cause,
  result) as check 1's runs; a copy in use (the fake started hidden by hand, stopped by its PID) still reads "Another
  program runs this game copy" with Try again. The new wording: "The game did not finish the level; headless finished
  it at frame 2 726." (Records' verify tooltip), and in Chinese 现在显示的是之前画出的第 6000 帧的画面；游戏到达第 1000 帧后会换成新画面
  and 新的一局与之前的运行不一致：从第 2000 帧起不同…. A script `idle` with `timeout 0` printed "idle: still busy after
  --timeout: Starting engines…" and went on.
- The wizard's page with no copy typed: Install, Remove and Check again greyed out, no BML+ line (English and
  Chinese). (The Chinese wizard scripts' typing does not reach the copy field, whose place differs; that is why check
  1 saw the empty copy there.)

Live, hidden, in the step's own copy (`retail_copy.py`, BML+ 0.3.14, `btsio-0314-c42b5261` installed with `btstudio
retail install`), SR11, with the read-only sampler: with `Overclock 1` the Game View and Play to the end were both
refused and no game started; with `Overclock 0` again (`retail check` ok) the Game View at 3 027: EXACT, HUD 962
(main menu after 5.83 s); Play to the end: LevelFinish, SR 2:00.371, HS 2979, "equal to headless · other fields equal
· TraceHash equal" against final5 x64soft. Two game starts; game in front 0, empty foreground 0, game window visible 0
(6 519 samples); all 68 audio peaks at session volume 0; no process left.

### Checks of snapshots in the GUI (2026-12-09)

Screenshot mode, hidden, a fresh `--config-dir` per configuration (settings written with `btstudio settings`:
`language`, `pool_size 2`, and where on `snapshots 2`, `snapshot_homes 1`), a copy of SR01_1_14_457_264's record. The
real engine is x64soft `bts-x64soft-ba5ba279-41699a95` (and render `bts-render-ba5ba279-a2aef565` for the Game View),
one GUI run at a time; the fake engine is `bts_fake_engine` of the same build, its knobs given with `--engine-arg`.

On the GUI's own tree (34 pictures, every one looked at whole):

- Settings → User with snapshots off and on, English and Chinese: the three rows under "Engine processes", the
  interval and memory greyed while off, the restart note naming the snapshots; the tooltips of the switch (English,
  Chinese) and of the memory (Chinese), wrapped, nothing cut. A click on the switch in a config without the setting
  wrote `"snapshots": "2"` (snapshots were off by default then; now that click writes `"off"`); typing 5 into the
  interval and 512 into the memory (Enter) wrote `"snapshots": "5"` and `"snapshot_budget_mb": "512"`.
- Real engine, no edit: SR01 simulated (20 587 frames, LevelFinish, TraceHash 9457cc005e379549), the idle status
  "States 38 · 54 MB" (Chinese "快照 38 个 · 54 MB").
- Real engine, Shift on 6 000-6 049 with the playhead at 9 000: "continued from the snapshot of frame 5 809", the run
  to game over at 11 597 (TraceHash 526e492a35d674e9), the status "Continued from frame 5 809 · states 21 · 30 MB"
  (English and Chinese, at 1600 × 1000 in the menu bar and at 1920 × 1080 in the toolbar). Its tooltip: "21
  snapshots, 30 MB, from frame 529 to 11 089", "1 continued from a snapshot, 0 replayed after a restore was not
  possible", "A replay from frame 0 gave the same result as the continued run" (the session's own check), English and
  Chinese. The same edit with snapshots off: no snapshot line, no status when idle, the same TraceHash
  526e492a35d674e9.
- Real engine, Shift on 100-119 (before the first state, 529): the status "Replayed from frame 0: no snapshot before
  the edit · states 38 · 54 MB", the log "The edit is before the first snapshot, at frame 529." (English, Chinese,
  Chinese at 1920 wide).
- Fake engine, edit at 1 500 with the playhead at 2 000: continued from 1 057; caught mid-run (`--frame-sleep-us
  1000`, 600 ms after the edit) "Simulating · 7% · 1 632 / 20 590 · 0.61 s · continued from frame 1 057" (English,
  Chinese); `--refuse-restore 1`: "Replayed from frame 0: the engine could not use its snapshot" (the sentence for an
  unlisted reason); `--die-idle-ms 200` and the edit 0.8 s after the run: "its snapshots were no longer held";
  `--no-snapshots`: "this engine keeps no snapshots"; snapshots off: no snapshot message reached the engine (no
  CONFIG or RESTORE line in its log) and no status; `--lose-restore 1`: the warning bar "a snapshot could not be put
  back exactly (frame 1 500)" and the status "the snapshot could not be put back"; `--wrong-after-restore -1`: the
  warning bar "… did not equal its replay from frame 0 (first difference at frame 1 057)" and the status "Replayed
  from frame 0: a continued run differed from its replay" with no states; Show frame moved the playhead to 1 057 and
  Dismiss removed the bar.

On the merged tree (the integrator, 30 shots, 22 with the real engines and 8 with the fake engine, every run exited 0,
14 looked at): Settings with the status "States 38 · 54 MB"; an edit at 6 000 continued from 5 809 with the TraceHash of
the same edit with snapshots off; an edit at 100 replayed with "no snapshot before the edit"; snapshots off with no
snapshot text; the Timeline's bar (below); the Game View with snapshots on at frames 9 000, 4 000, 2 000 and 7 000,
each EXACT with no mismatch; the fault bar at display scale 1.5 on two lines in English and Chinese with the sentence as
it was then ("until the engines restart (Restart engines, a change of the settings or the backend, opening a project, or
the next start of the program)"); a real lost restore (the engine's test switch `--ss-test lose`): the bar "快照无法准确恢复（第
6 000 帧）", the status "replayed from frame 0: the snapshot could not be put back", the replay equal to the same edit
with snapshots off. On the tree the product gate checked (12 shots, all looked at): Settings ("On" / 开启, 2 s, 1024 MB),
the status tooltip "38 snapshots, 54 MB, from frame 529 to 20 065." / "38 个快照，54 MB，从第 529 帧到第 20 065 帧。", a
continued run ("Continued from frame 5 809 · states 21 · 30 MB"), the Timeline's bar after the edit, and the Game View
after seeks 9 000 → 7 000 → 4 000 → 2 000, frame 2 000 EXACT; "snapshot" / "快照" throughout.

Not run: the 2002 DLL backend's real engine in the GUI (the no-capability path ran with the fake engine's
`--no-snapshots`); two faults stacked ("and N earlier"); the warning bar together with the setup banner; a fault
found only by the check from frame 0 (the core's tests cover it); a refusal by the real engine (none of these edits
produced one); the Game View together with a session fault; Linux.

### Checks of the Timeline's snapshot bar (2026-12-09)

Screenshot mode, hidden, 1600 × 1000 unless named, a fresh `--config-dir` per configuration (`language`, `pool_size
2`, and where on `snapshots 2`, `snapshot_homes 1`), a copy of SR01_1_14_457_264's record, 39 pictures, every one
looked at. The real engine is x64soft `bts-x64soft-ba5ba279-41699a95`, one GUI run at a time; the fake engine is
`bts_fake_engine` of the same build with `--finish-z 1e9`, so it plays the whole record.

- After a straight run, English and Chinese: red from 0 to the first state (529), green to the end with a mark per
  state (38 states; real engine: 20 587 frames, LevelFinish, TraceHash 9457cc005e379549). Zoomed in (1.24 frames per
  pixel) the marks at 1 057, 1 585 and 2 113 stand alone; zoomed far in (44.8 px a frame) the state's frame 1 057 is
  one brighter cell; at the fit-the-record zoom (18 frames per pixel) the marks are 29 px apart. At `--scale 1.5` and
  `--scale 2` the bar and the marks follow the scale.
- Tooltips, English and Chinese: frame 3 139 "Snapshot at frame 2 641: an edit here continues from it." (第 2 641 帧的
  快照：在这里编辑会从它继续。); frame 252 "No snapshot before this frame: an edit here replays the record from its
  start." (这一帧之前没有快照：在这里编辑会从头重新模拟这个记录。).
- Mid-run after an edit: fake engine, Shift on 1 500-1 549, 1 ms a frame, 600 ms later: green to about 1 640, red
  after it, the tooltip there "The simulation has not reached this frame yet." (模拟还没有到达这一帧。); real engine,
  Shift on 6 000-6 049 with the playhead at 9 000, 300 ms later: green to about 9 000 (English) and 9 150 (Chinese),
  red after.
- After the edited run ended: fake, green over the whole record again; real, continued from the snapshot of frame
  5 809, game over at 11 597 (TraceHash 526e492a35d674e9): green to 11 597 and the bar empty after it, its tooltip
  "The last run ended before this frame." The fake engine's own LevelFinish (2 727 frames, without `--finish-z`)
  shows the same.
- Snapshots off (fake and real, after the same edit): no bar, the ruler and lanes where they were before.
- An engine that keeps no snapshots (the fake's `--no-snapshots`) and a record whose snapshots a fault turned off
  (the fake's `--wrong-after-restore -1`): no bar.
- The UI frames after the runs: median 0.44-1.36 ms over the 39 runs; two frames over 30 ms (32.6 ms in a run with the
  bar, 31.5 ms in one without it, both with `App::poll` at 0.0 ms).

Not run: the Chinese pictures of snapshots off with the real engine, of the run's end tooltip, of an engine without
snapshots and of a fault (English only); a thinned state list (the memory budget at its default kept every state of
SR01); the 2002 DLL backend's real engine; Linux and GCC; a record of several levels or HS12-sized records; a drag that
starts on the bar.

## Not done yet

- With snapshots off, a seek back replays the record from the load: about 1-2 s in SR01, 6 s near
  the end of HS04 (47 818 frames) with the render engine (with snapshots on, 0.1-0.2 s median, docs/core.md "Game
  view"); with the original game one new game, about 4 s plus the frames at about
  5 500-6 500 frames/s. The playback picture is the newest, a few frames behind the playhead.
- The original game: the copy check runs before a handle's first game, not before each later game of the same handle
  (a copy changed while its game runs is checked again when the handle opens again); no comparison with the headless trace in the view itself (`headless_difference` is not filled by the core;
  the verify is in Records, Compare and the Timeline once the record ran to its end); the Settings tab has no "Last
  verify" table and no Verify button; the GUI makes no game copy (it says how to make one); sound stays
  muted, with no option. The game's traces are not saved in the project, and the verify names only the first
  difference of the other fields (the core reports one).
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
