# Render spike: the game view's open questions (design 10.1)

Status: spike, 2026-12-07. It answers design 10.1's open questions with measurements: on the development PC (Windows
11, MSVC RelWithDebInfo, an NVIDIA desktop GPU, other projects' processes running) and in WSL2 for Linux. Section 8
gives the commands. Section 3 was rewritten the same day after the spike's verify, with the root cause and fix of
the render build's difference from the NULL build (docs/engine.md 9); 3.5 and 4.3 were corrected. The spike's
evidence (logs, gate summaries, PNGs) is under `runtime/engine/render-spike/` (not in git).

## 1. Summary

| Question | Answer |
|---|---|
| Q1 render build with x87-soft | **Yes.** A `render` flavour of `build_engine.py` builds it. It is the x64soft recipe plus one patch (the CMake option `BMMO_SIM_RENDER` turns on the bgfx rasterizer, SDL video and ImageReader, and adds two hooks in `headless_engine`) and a render module in `engine/host/render/`. It builds in about 3 minutes from scratch here. |
| Q2 determinism | **Yes, with the fix of docs/engine.md 9.** The render build, with or without a window and drawing or not, is byte-equal to the x64soft build on all 37 records (trace, events, level blob), except `camera_dir` wherever target cameras are turned (drawing, `--lookat-only`): the NULL build's value was stale. Since protocol 3 the host records the direction to the camera's target instead, and all variants are byte-equal, `camera_dir` included (docs/engine.md 3, 9.3). Before the fix the game's CK ids depended on how many display modes render driver 0 lists (18 in the NULL build, 5 in the render build without a window, 28 with one on this PC) and on when the render manager's "Default Mat" was made, and some records changed with them (3.2, 3.3). The first version's "third factor" and ExtraPoint "switch" are withdrawn (3.4). |
| Q3 read-back | `DumpToMemory` refuses inside the frame (in a post-sprite callback). After `Render()` it works, but it returns **the previous frame** and costs 6.0–6.8 / 12.0–13.5 ms (720p / 1080p). The rasterizer's `RequestScreenShot`, made from a post-sprite callback, returns **the current frame** at 2.1–2.4 / 4.0–4.3 ms. Exact playback with every frame read back runs at 304–338 fps at 720p and 177–199 fps at 1080p; if the copy is not waited for, it runs at 590–700 / 360–390 fps. `Render()` alone costs 0.3–0.6 ms, 1 060–2 060 fps with the simulation, on a shared machine. The PNGs show the level, the ball and the HUD correctly. The exceptions are menu artefacts from SimTool's level-load path (5.4; fixed later in the engine, docs/engine.md 2.4). |
| Q4 hidden rendering | **Windows: works.** A hidden SDL window (checked: not visible) renders on D3D11 (the default), D3D12, Vulkan and OpenGL. D3D12's capture is one frame late. **Linux (WSL2, gcc): works** with a hidden SDL window on X11 (WSLg). bgfx picks Vulkan, which in WSL is llvmpipe, a CPU renderer. On the first 6000 frames of SR01 the trace, events and level blob are byte-equal to the Windows D3D11 run, and the picture is within 3 levels of it. Surfaceless rendering (no display server) is not supported by the rasterizer as it stands (6.2). **macOS:** cannot be tested here; 6.3 lists what is needed. |
| Q5 posed frames | **Works** for the ball and the camera, after two fixes (the camera's target and the sky box). Posed frames differ from the exact frames by a mean of 0.06–0.43 levels per channel and in at most 0.63% of pixels. The differences are the HUD digits, animated pickups and moving bodies, which the prototype does not pose. A posed frame costs about 2 ms, read-back included. |

## 2. The render build (Q1)

### 2.1 What it is

`python engine/build/build_engine.py --flavour render --out runtime/engine/render-spike/render` builds the same
`BallanceMMOSimTool` as `x64soft`: sim-only, `BMMO_PHYSICS_X87=SOFT`, portable math, strict FP, the same common
patches (`engine/patches/common/0001`-`0005`) and the same host. On top of that it adds:

- `engine/patches/render/0001-render-build.diff`, applied after the common patches:
  - `BallanceMMOServer/CMakeLists.txt`: the option `BMMO_SIM_RENDER` (default OFF). With it, the tool links the
    Studio's render module `sim/studio_render.cpp` instead of `sim/rasterizer_stub.cpp`, and defines
    `BTS_RENDER_HOST`. The stub must go: it answers CK2_3D's static bgfx registration with an invalid revision,
    which forces the NULL rasterizer. Left in, it would still link and silently keep the NULL rasterizer.
  - `cmake/BallancedHeadless.cmake`, only under the option:
    - SDL3 with its video subsystem; audio and the other subsystems stay off;
    - `CKRE_BUILD_BGFX_RASTERIZER` on, so bgfx, bimg and bx are built from the pinned RenderEngine submodule, and
      the placeholder `bgfx` INTERFACE target is not added;
    - the ImageReader plugin (BMP, TGA, PCX); without it no texture loads;
    - `CKBgfxRasterizerStatic` linked.

    Shaders come from the checked-in generated headers: `CKRE_GENERATE_SHADERS` stays off, so no `shaderc` is
    built.
  - `headless_engine.hpp/.cpp`: `render_hooks` and `render_context()`. There are two hooks: a window callback used
    before `CKCreateContext` and `CreateRenderContext`, and an `after_tick` callback at the end of every tick (an
    `after_load` hook for the Default Mat was dropped when `0004` made it in every build). If a window is given, the
    render context must be created, or `create()` fails; there is no silent fallback to NULL. With no window, the
    context goes on the NULL rasterizer: the last driver, since CK2_3D lists bgfx's first.
  - `sim_tool.cpp`, on top of common patch 0001's `--studio-host` entry: under `BTS_RENDER_HOST`, the render
    module's options are taken out before SimTool's `parse()`, and its hooks are installed after it.
- `engine/host/render/studio_render.{h,cpp}`, copied for this flavour only. It creates the hidden SDL window, calls
  `Render()` after every tick, reads frames back, writes PNGs (with stb_image_write from the VxMath tree), poses
  frames, and provides the diagnostics used below. `studio_host.cpp` is unchanged: the host does not know that it is
  rendering.
- `build_engine.py`: the `render` flavour (x64) and a per-flavour list of CMake arguments (`-DBMMO_SIM_RENDER=ON`
  for `render` only). `x64soft` and `x86p2002` get no new argument, patch or host file, so their build ids and builds
  are unchanged.

At the first tick the render module checks that the context's driver is bgfx, and exits with code 3 if it is not.
It also logs the driver (`render: driver 'bgfx Direct3D11 Driver', 1280x720`). So a run that silently fell back to
the NULL rasterizer cannot pass for a rendering run.

### 2.2 Things the render module has to do

- **The frame-rate limit.** The game sets the time manager to `CK_FRAMERATE_LIMIT`, which makes CK2_3D add
  `CK_RENDER_WAITVBL`: every `Render()` then waits for the vertical blank (16.3 ms a frame, 60 fps). The module
  switches the frame-rate mode to FREE for the duration of `Render()` only and restores it before the next tick.
  `--render-vsync` keeps the game's setting.
- **The main menu.** SimTool `--tas` loads the level with a "Load Level" message, so the main menu is never closed.
  Its frames (`M_Main_But_1..5`, `M_BlackScreen`) stay visible over the level, and the highlighted button moves with
  the TAS's arrow keys. During `Render()` only, the module hides the `M_*` 2D entities that are visible at frame 0,
  and restores their flags afterwards. This is a stopgap (5.4, 9). Later: the engine's level load closes the main
  menu as the retail player does (patch `0008`, docs/engine.md 2.4), and the stopgap was removed.
- **The hidden window.** `SDL_CreateWindow(..., SDL_WINDOW_HIDDEN)`, and it is never shown. The bgfx rasterizer
  takes its native window handle from an SDL window (`CKBgfxFillSDLPlatformData`); with a null window, `Create`
  fails.

## 3. Determinism (Q2)

Rewritten 2026-12-07 after the spike's verify and the root-cause work (docs/engine.md 9). The spike's first version of
this section compared the render build with a NULL build of another tree and mixed several generations of the render
binary; its "third factor" (memory layout) and its two-state ExtraPoint "switch" are withdrawn (3.4). The tables below
run every variant on one binary.

### 3.1 Method

`engine/spike/render_gate.py` runs the render build in batch mode on the reference records, with given engine
arguments. It compares `trace.bin`, `events.bin`, `level.bin` and the text trace byte for byte with another run's
directory, and on a difference prints `compare_records.py`'s field report.

- **The NULL reference** is a `gate_host.py` run of the x64soft build `bts-x64soft-ba5ba279-b9d470fc` (both the host
  and `0002-tt-extra-x87.diff` as in the render builds). The fixed x64soft build `fd3222d7` gives byte-equal outputs.
- **Correction of the first version.** It said the spike's render tree was exported before
  `engine/patches/common/0002-tt-extra-x87.diff` existed, so that every render result was without it, like the NULL
  reference (`runtime/gate/x64`, build `8f7bba21`). The tree says otherwise: `Extra.cpp`, `VxMathX87Game.cpp`,
  `VxMatrix.inl` and `BallancedHeadless.cmake` in `runtime/engine/render-spike/render/src` equal the final `0002`'s
  but for one comment. So its comparisons mixed `0002`'s own change (the Points cell and the ExtraPoint events on 21
  records, engine.md 5.1) into every row. Its drawing and `--lookat-only` runs (13/32 judged records with the
  ExtraPoint events equal to retail) are not reproduced by any variant on one binary today (32/32 throughout, 3.2);
  which generation of the spike's binary made them was not reconstructed.
- **"Drawing"** below means calling `Render()` after every tick, from the first boot tick on (boot and the 34 hidden
  ticks included), at 1280x720 on D3D11, with the menu hidden and vsync off.
- **"Not drawing"** (`--render-off`) still creates the bgfx context and the window. The engine's one `Render()` at
  composition load (in `finish_load`, all builds) then runs on bgfx; it does not make the Default Mat.
- **`--lookat-only`**: no `Render()` after the ticks, only the target-camera and target-light turn `Render()` does.
- **No `--render`**: no window and no bgfx context; the render patch puts the context on the NULL rasterizer, which
  CK2_3D lists after the bgfx driver.

### 3.2 Results (37 records)

**The render binary before the fix** (`bts-render-ba5ba279-969d0c90`: the tree of that day without `0003` and `0004`),
against the x64soft run. That binary cannot be rebuilt any more, and the `--early-default-mat` option of the last
three rows was removed when `0004` made the Default Mat at load in every build. How the states are reproduced now:
the first four rows (28 rows, no `0003`, Default Mat made lazily at the first draw) by the render patch with only the
common patches `0001` and `0002`, which builds as `bts-render-ba5ba279-1827c4f9`; the `--early-default-mat` rows by a
build with `0004` but not `0003` (assumption: that is what the option did; not rebuilt for this document), run with
the same variants (drawing runs, `--render-off`, `--lookat-only`). "Rows": the `ScreenModes` rows the game lists at boot (engine.md 9.1; the x64soft build has
18). 28 is the development PC's monitor modes plus bgfx's 5 fallbacks, so another machine may give another count.

| Variant | Rows | Default Mat | Byte-equal | What differs | Events / HS equal to retail |
|---|---|---|---|---|---|
| no `--render` | 5 | none | 33/37 | the ball on SR08 (from frame 7170) and HS09 (from 7564); one contact normal on HS07 (2 records) and SR09 (1) | 32/32 / 32/32 |
| `--render-off` | 28 | none | 36/37 | HS11: `contacts.normal` on 7 trace records, from frame 34689 (28 rows alone: no Default Mat is made in this variant) | 32/32 / 32/32 |
| `--lookat-only` | 28 | none | 0/37 | `camera_dir` on all 37; HS11's `contacts.normal` (as `--render-off`) | 32/32 / 32/32 |
| drawing | 28 | made during the boot ticks, at the first draw needing it | 0/37 | `camera_dir` on all 37; the ball on HS09 (from 7564) and HS13 (from 35830); contact normals on HS11 and SR09; the level blob's name order on HS09 and SR09 | 32/32 / 32/32 |
| `--render-off --early-default-mat` | 28 | at load | 33/37 | as drawing, without `camera_dir` | 32/32 / 32/32 |
| `--lookat-only --early-default-mat` | 28 | at load | 0/37 | as drawing | 32/32 / 32/32 |
| drawing, `--early-default-mat` | 28 | at load | 0/37 | as drawing; byte-equal to drawing and to `--lookat-only --early-default-mat` on 37/37 | 32/32 / 32/32 |

**The fixed render binary** (`bts-render-ba5ba279-83a61016`, with `0003` and `0004`): 18 rows and the Default Mat made
at load in every variant.

| Variant | Byte-equal | What differs | Events / HS equal to retail |
|---|---|---|---|
| no `--render` | **37/37** | nothing | 32/32 / 32/32 |
| `--render-off` | **37/37** | nothing | 32/32 / 32/32 |
| `--lookat-only` | 0/37 | `camera_dir` only, on all 37 | 32/32 / 32/32 |
| drawing | 0/37 | `camera_dir` only, on all 37; byte-equal to `--lookat-only` on 37/37 | 32/32 / 32/32 |

A second drawing run of SR08, HS09, HS13 and HS04_6925_2_27_295_esc was byte-equal to the first.

### 3.3 What changes the game

1. **Target cameras turn to their targets** when drawing (or with `--lookat-only`).
   - Mechanism: `CKRenderedScene::PrepareCameras`, inside `Render()`, calls `LookAt(target)` on every target camera
     and every directional target light. The in-game camera `InGameCam` is a target camera, so its orientation is
     set only by rendering.
   - In the NULL build it keeps the orientation it had when the level loaded. On SR06_1_36_163_132 the NULL trace
     has 2 distinct `camera_dir` values in 13 205 frames, the drawing run 12 935, and one component differs by up to
     0.68.
   - Nothing the simulation reads depends on it (the fixed binary's drawing and `--lookat-only` rows differ from the
     NULL build in `camera_dir` only); `camera_pos` and `camera_yaw` (from `Cam_OrientRef`) are unaffected.
   - Consequence: the NULL build's `camera_dir` did not describe the game; the drawing build's did. Since protocol 3
     the host records the direction to the target, read only, so both builds record the same value (docs/engine.md 3).
2. **The number of display modes**, through the CK ids (engine.md 9.1): the game lists render driver 0's modes at
   boot and uses up one CK id per row. The x64soft build lists 18, the render build 5 without a window and 28 with
   one on this PC. Fixed by `0003`: the game always sees the NULL rasterizer's 18.
   - 18 rows is an assumed, consistent choice, not a retail value. The "GATE R 32/32" of engine.md 9.2 does not
     support it: every judged record matches retail with 5, 28 and 28 rows plus the Default Mat as well. Only the
     not-judged records tell the layouts apart: SR08 (for 18, against 5), HS09 (for 28 rows plus the Default Mat) and
     HS13 (for 18), and they disagree with one another (engine.md 9.2, 9.4). The reference machines' own
     display-mode counts are unknown.
3. **The render manager's "Default Mat"**, one CK object. The composition load's `ClearAll` deletes the one made at
   start-up, and `GetDefaultMaterial()` makes a new one at the first draw of a mesh without a material, so a drawing
   run had one object more, made during the boot ticks (the spike measured id 43759, against none without drawing).
   With 28 rows that one object moved HS09, HS13 and SR09 (drawing against `--lookat-only`: 34/37 byte-equal). It does
   not move HS11: HS11's difference comes from the 28 rows alone (3.2, `--render-off` row). When it was made (during boot or at load) did not matter (37/37). Fixed by `0004`: it is made at load in every
   build; with 18 rows it changes no output on the 37 records.

Drawing itself (the GPU, the driver, bgfx's render thread) changes nothing else: with `0003` and `0004`, drawing every
tick is byte-equal to `--lookat-only` on 37/37 records, and the x87-soft arithmetic does not depend on any FPU state
the render path could leave behind.

### 3.4 The first version's readings, rechecked on one binary

- **"Levels 9 and 13 depend on the id order"** (its 3.3) holds. With 28 rows and the Default Mat (the pre-fix render
  binary, `--render-off --early-default-mat`) HS09_6170_2_04_662 equals the retail ball trace on all 13 632 retail
  lines and HS13_8484_4_17_833 leaves it at 35831; with 18 rows (x64soft, and every build after the fix) HS09 leaves
  it at 7565 and HS13 at 42749. Both records are not judged: their retail playback environments are known to be off
  (engine.md 5).
- **"The ExtraPoint events switch between two states"** (its 3.4: 13/32 or 32/32 judged records equal to retail,
  depending on the camera turn, the Default Mat and the build). Against the NULL reference without `0002`, 13/32 is
  that build's state (engine.md 7, before the patch) and 32/32 the patch's. On one binary every variant agrees with
  retail on 32/32 judged records, events and headless HS (3.2); the spike's 13/32 render rows are not explained (3.1).
- **"The third factor: the build, not the rendering"** (its 3.5, "probably memory layout"). It is the display-mode
  count: 5 rows without a window, 28 with one here, 18 in the NULL build. Replacing the bgfx driver's list by the
  NULL rasterizer's makes the render binary byte-equal to x64soft on 37/37 records with and without a window, and
  cutting the NULL rasterizer's list to 5 makes x64soft equal to the render binary on SR08 (engine.md 9.1). The 23
  records the verify found different were 21 of `0002`'s own change plus SR08 and SR09.

### 3.5 The pictures

Corrected. The spike's evidence was one pair (the `DumpToMemory` of frame 4999 and the screenshot of frame 4998,
taken in two processes, byte-equal, 4.1). The verify then found SR06_1_36_163_132's frame 6000 from `frames/sr06/`
different from its own rerun in 72 pixels (a 14 x 47 pixel box around x 633-646, y 239-285, largest channel
difference 87); frame 2000 was equal. The fixed render binary (`bts-render-ba5ba279-83a61016`, engine.md 9) run three
times on SR06 at 1280x720 on D3D11 gives byte-equal frames 2000, 6000 and 12000 in all three processes, and its frame
6000 equals the verify's rerun. Why the spike's frame differs in those 72 pixels was not determined; it was taken by
an earlier build of the render module. The spike's SR06 `frame_12000.png` also differs from the fixed build's picture
(0.51% of the pixels differ by more than 24 levels, largest channel difference 230). The pictures of 4.3 were made
by older builds than the fixed one and were not redone. Not checked: other backends, other resolutions, other GPUs or drivers.

## 4. Read-back and speed (Q3)

### 4.1 Paths

- **`CKRenderContext::DumpToMemory` inside the frame**, in a post-sprite callback (design 10.2): it **refuses** (0)
  on every frame. It requires the rasterizer to be idle, and a frame is in progress.
- **`DumpToMemory` after `Render()` returns** works, but **returns the previous frame**.
  - Mechanism: it asks bgfx for a back-buffer screenshot and pumps empty frames until the screenshot arrives. The
    capture therefore happens in a later bgfx frame, which reads the swap chain's other buffer.
  - Measured on SR01_1_14_457_264: the dump at frame 4999 is byte-equal to the screenshot of frame 4998, and the
    dump at 5000 to the screenshot of 4999. The dump at 5000 differs from the screenshot of 5000 in 3.46% of pixels,
    and every edge has moved.
  - Its polling with `SDL_Delay(1)` also makes it slow.
- **`CKRasterizerContext::RequestScreenShot(0, callback)`, made from a post-sprite render callback**, that is after
  the 3D scene, the interface and the sprites, and before the frame is submitted:
  - How it works: bgfx captures the back buffer on its render thread right after it submits that frame, before the
    flip, and calls back with the pixels.
  - **It returns frame k** on D3D11, Vulkan and OpenGL; on D3D12 it returns frame k − 1 (6.1).
  - Rendering the same state three more times and capturing again gives the same picture except for 1 878 of
    2 764 800 bytes (a mean difference of 0.001: a render-time animation). The dump path differed in 909 357 bytes.

  This is bgfx reading its own frame buffer, the fallback design 10.1 names. Only the request goes through the
  rasterizer, so that its screenshot bookkeeping stays consistent.
- **Not reachable through CK today: a path that never stalls.** It would render into an offscreen frame buffer, blit
  each frame into a read-back texture, and collect it with `bgfx::readTexture` two frames later. Nothing in CK calls
  `ReadTexture`, and a read-back texture cannot be a render target. This is the phase-2 option if the costs below
  are too high.

### 4.2 Costs

SR01_1_14_457_264, frames 0–5999, D3D11, one process at a time. There were two sessions: one beside a WSL compile,
and one later with other processes still loading the CPU. Each cell gives the range over both sessions (`timing/`,
`backends2/`, `timing_quiet/` under `runs/`). Frames per second are the host's run loop (`done.json`). Read-back is
the mean wall time per frame after `Render()` returned. The CPU-bound figures varied by up to 2x between the sessions;
the read-back figures did not.

| Configuration | 1280x720 | 1920x1080 |
|---|---|---|
| simulation only, render build (`--render-off`) | 3 900–7 000 fps | |
| `Render()` every frame, no read-back | 1 060–2 020 fps (`Render()` 0.31–0.62 ms) | 1 860–2 060 fps (0.31–0.36 ms) |
| screenshot every frame, waited for | **304–338 fps** (read-back 2.1–2.4 ms) | **177–199 fps** (4.0–4.3 ms) |
| screenshot every frame, not waited for (`shot-async`) | 590–700 fps | 360–390 fps |
| `DumpToMemory` every frame (the previous frame) | 127–146 fps (6.0–6.8 ms) | 67–76 fps (12.0–13.5 ms) |

The waited screenshot scales with the pixel count. The waiting is bgfx's copy from the GPU (a staging texture and
its map) on its render thread. A first version converted the pixels to RGB inside the callback and cost 12 / 24 ms;
the module now copies the raw 32-bit rows and converts only when it writes a PNG.

Boot to frame 0 with rendering takes 1.1–2.2 s; without it, 1.0–1.3 s for this binary here. The 434 boot and hidden
ticks are rendered too, and they need not be (9).

The Game View shows at most the display rate, 60 pictures a second. Exact playback with read-back runs 3–5 times
faster than that at 720p and 1080p. Rendering without read-back is 2–4 times slower than the simulation alone.

### 4.3 Pictures

Made by the spike's older render builds (before `0003` and `0004`), not by the fixed one; see 3.5 for how far they differ.

All under `runtime/engine/render-spike/frames/`:

| Directory | Record, size | Content |
|---|---|---|
| `first/` | SR06_1_36_163_132, 1280x720, vsync on, menu shown | level 6 with the main menu over it |
| `sr06/` | SR06_1_36_163_132, 1280x720 | frames 200, 2000, 6000, 12000, 13204 (the finish platform) |
| `hs12_1080p/` | HS12_9670_4_24_849, 1920x1080 | frames 12000, 30000 |
| `hs01/` | HS01_4736_1_32_258, 1280x720 | frames 8500, 9000 (paused at 8406–8566) |
| `stale_dump/`, `stale_shot/`, `lag_dump/`, `lag_shot/` | SR01_1_14_457_264 | the read-back paths (4.1) |
| `backend_*/` | SR01_1_14_457_264, frame 5000 | one frame per Windows backend, with the difference from D3D11 |
| `pose_sr01/` | SR01_1_14_457_264 | exact and posed frames and their differences (section 7) |
| `../linux/runs/*/` | SR01_1_14_457_264, frame 5000 | the Linux (WSL2) runs (6.2) |

Checked by eye and correct:

- the level geometry, textures and sky;
- the active ball (wood, stone and paper on SR06);
- the points and lives HUD (the points count down, and the extra-life row is right);
- particles (the extra-point trails, the checkpoint flames).

Corrected (the verify): at 16:9 the picture is the 4:3 view stretched horizontally, not a wider field of view. In
the verify's frames of the same state at 1280x720 and 960x720 the ball is round at 960x720 and about 1.33 times as
wide as high at 1280x720. The game offers only 4:3 resolutions: `Default Level` gives its `ScreenModes` list a
`Not 4:3?` column and keeps the 32-bit 4:3 rows (of the NULL rasterizer's 18 modes: 640x480, 800x600, 1024x768,
1280x960; SimTool `--dump-array ScreenModes`), unless the player's widescreen unlock
is on (`unlockWidescreen`, off in the headless engine). So the game view should use a 4:3 size (960x720, 1024x768),
or stretch knowingly.

## 5. Known differences in the picture

### 5.1 The camera without rendering

See 3.3: before protocol 3 a NULL-build trace's `camera_dir` was not the picture's; since then it is the direction
to the camera's target, which is the picture's.

### 5.2 Animation at render time

Rendering an unchanged state again changes 0.07% of the bytes (4.1). Something animates per `Render()` call, not per
tick. It does not reach the simulation (3.3).

### 5.3 bgfx's files

- **The cache.** The rasterizer keeps a shader and pipeline cache beside its module: `CKBgfxCache/` next to the
  executable.
- **The ini.** It looks for `CKBgfxRasterizer.ini` beside the module and then in the working directory (`GAME/Bin`).
- **The game copy.** No render run wrote to it. Its file list before and after the spike differs only by two crash
  dumps, which come from another agent's x86p2002 runs (their module list names that build).

Design 3 says engines write only to the scratch directory the core gives them. So the cache must be pointed there, or
turned off (`<Cache> Enabled = 0`).

### 5.4 Menus

Hiding the main menu (2.2) is a stopgap. The main menu's script keeps running in SimTool's level-load path, so an ESC
in a record opens its "Do you want to quit the game?" Yes/No dialog (`M_YesNo_*`) over the real pause menu
(HS01_4736_1_32_258 frame 8500). Retail does not show that dialog. Hiding `M_BlackScreen` also removes the pause
menu's darkening.

Later (2026-12-08): fixed at the cause. The 2D render pass draws what the scripts show (a state dump found no hidden
entity drawn, CK2dEntity's rule in `RenderEngine/src/CK2dEntity.cpp`; the one visible entity not drawn was
`M_BlackScreen`, hidden by this stopgap); the dialog was the
main menu's own page, opened by Menu_Main's Esc path because the level was loaded without closing the main menu.
Engine patch `0008` loads the level as TASSupport does (docs/engine.md 2.4): the pause shows one page, with
`M_BlackScreen` behind it, and the stopgap and `--keep-menu` are gone.

## 6. Hidden rendering (Q4)

### 6.1 Windows

`CKBGFX_RENDERER_BACKEND=<d3d11|d3d12|vulkan|opengl>` selects bgfx's backend; the rasterizer reads it before its
ini. All four backends ran SR01_1_14_457_264 frames 0–5999 and exited 0. A window listing taken during a run shows
the process's only top-level window, of class `SDL_app`, as not visible.

| Backend | Driver | Rendering only | Screenshot every frame | Frame 5000 against D3D11 |
|---|---|---|---|---|
| D3D11 (`auto` picks it) | `bgfx Direct3D11 Driver` | 2 017 fps | 338 fps (2.1 ms) | — |
| D3D12 | `bgfx Direct3D12 Driver` | 623 fps (`Render()` 1.3 ms) | 212 fps (3.8 ms) | D3D11's frame **4999**, within 1 level: one frame late |
| Vulkan | `bgfx Vulkan Driver` | 1 545 fps | 369 fps (1.8 ms) | equal within 1 level |
| OpenGL | `bgfx OpenGL Driver` | 1 088 fps | 281 fps (2.7 ms) | equal within 1 level |

### 6.2 Linux (WSL2)

**Build.** The machine has WSL2 Arch (gcc 16, CMake 4, Ninja) and WSLg, which serves X11 (`DISPLAY=:0`) and
Wayland. No GPU is exposed to Mesa there: OpenGL and Vulkan both run on **llvmpipe**, a CPU renderer.

- The render flavour's patched tree (the Windows export, copied) was configured with `build_engine.py`'s CMake
  arguments and `-DBMMO_SIM_RENDER=ON`, and built natively with gcc. It built with no source change.
- Running `build_engine.py` itself in WSL works in principle; git's `safe.directory` was passed through
  `GIT_CONFIG_*` environment variables, so no configuration file was written. It was stopped, though: extracting the
  tree onto the Windows drive, through WSL's mount of it, took over an hour.
- Configuring and building on the Windows drive from WSL took about 45 minutes. A Linux build must live in WSL's own
  file system (for example `build_engine.py --out ~/...` run inside WSL).

**Runs** (SR01_1_14_457_264 frames 0–5999, 1280x720):

| SDL video / backend | Result |
|---|---|
| X11, `auto` (bgfx picks Vulkan) | works. 104 fps rendering only (`Render()` 6.5 ms: it waits for the previous frame, rasterized on the CPU); 140 fps with a screenshot every frame (read-back 5.4 ms) |
| X11, OpenGL | works, 167 fps with a screenshot every frame (read-back 4.7 ms) |
| X11, not drawing | 553 fps (the simulation reading the game from the Windows drive) |
| Wayland, Vulkan | **hangs** after the first frame (stopped after 12 minutes; it needed SIGKILL). An unmapped Wayland surface gets no frame callbacks, so the present presumably never returns. OpenGL on Wayland not tried. |
| SDL `offscreen` driver | **fails at once**: "failed to extract SDL native window data"; the engine exits 1 ("the render context could not be created on the render window") |

**Determinism across platforms.** With rendering on, the Linux runs' `trace.bin`, `events.bin` and `level.bin` are
byte-equal to the Windows D3D11 render run's, over these 6000 frames, `camera_dir` included: gcc on Linux against
MSVC on Windows. Frame 5000 is within 1 level of D3D11's on OpenGL and within 3 levels on Vulkan.

**Hidden.** The window is created with `SDL_WINDOW_HIDDEN`, which SDL's X11 driver does not map. This was not
confirmed with a tool: `xwininfo` is not installed, and the spike installed nothing.

**Surfaceless rendering (no display server, no X11 or Wayland)** does not work with the rasterizer as it stands.
`CKBgfxFillSDLPlatformData` needs an X11 or Wayland window. A Linux server without a display would need one of:

- a virtual X server such as Xvfb, which needs a package;
- a rasterizer change: initialise bgfx with no native window (bgfx can then render only into frame buffers) and read
  back from an offscreen frame buffer. That is the same path as 4.1's stall-free read-back.

On WSL, use X11 (`SDL_VIDEO_DRIVER=x11`), not Wayland.

### 6.3 macOS

This cannot be tested here.

- What would happen: the rasterizer takes the `NSWindow` of an SDL window (`SDL_PROP_WINDOW_COCOA_WINDOW_POINTER`),
  and bgfx would use Metal. A hidden `NSWindow` normally renders with Metal, because a `CAMetalLayer` does not need
  to be on screen. The generated Metal shader headers are checked in.
- To test it: build the `render` flavour on a Mac (`build_engine.py` already handles macOS for x64soft) and run
  section 8's commands with `CKBGFX_RENDERER_BACKEND=metal`. Check that frames read back and that no window appears.
- What may need a setting: SDL may still give a GUI process a Dock icon, which an `LSUIElement` / activation-policy
  setting would remove.

## 7. Posed frames (Q5)

`--pose-trace TRACE --pose-at I --pose-frames LIST` works like this:

1. The run plays to frame I (the level loaded and the ball in play).
2. Then, with no further tick, for each listed record k of TRACE (a render build's `trace.bin`) it:
   - sets the ball entity of the record's ball type to `ball_matrix`;
   - sets `InGameCam`'s world matrix from `camera_pos` and `camera_dir`, with right and up rebuilt assuming no roll;
   - renders, reads the frame back and saves `posed_<k>.png`.
3. Then it exits.

Two fixes were needed beyond design 10.3:

- **The camera's target.** `InGameCam` is a target camera, so `Render()` turns it to its target (3.3) and undoes the
  orientation the pose set. The prototype moves the target onto the recorded forward axis
  (`camera_pos + 10 x camera_dir`). Without that, the posed views looked back towards the spawn.
- **The sky box.** The level's sky (`TT_Sky_Entity`, from TT Sky) is moved to the camera by its behaviour every
  tick. Its pre-render callback moves it again only if the box is drawn, and once the camera is far from the box it
  is culled, so the sky was black. The prototype moves the box to the camera.

The pose frame has to come after the ball has spawned. At frame 300 of SR01 the ball is still the spawn effect, and
the posed pictures then show that effect instead of the ball.

SR01_1_14_457_264, posed at frame 1500, compared with the exact frames at the same index
(`engine/spike/compare_png.py`; "over 24" counts the pixels whose largest channel difference is over 24):

| Frame | Mean difference | Pixels over 24 |
|---|---|---|
| 2000 | 0.086 | 0.04% |
| 5000 | 0.083 | 0.07% |
| 10000 | 0.426 | 0.63% |
| 15000 | 0.076 | 0.07% |
| 20000 | 0.063 | 0.07% |

What differs (see `diff_*.png`):

- the HUD digits, which show frame 1500's points;
- the spinning extra-point pickups and other objects that scripts animate;
- moving bodies (a box at frame 10000), which the prototype does not pose.

**Cost:** pose, `Render()` and read-back take 1.6–2.5 ms per frame, with occasional peaks of 4–6 ms. That holds for
consecutive frames and for jumps across the level (47 frames measured). Writing the PNG costs much more (about 130 ms)
and is not part of a frame.

**Posing breaks the run.** A pose changes the game's state: the ball, the camera, the camera's target and the sky. So
a process that has posed cannot go on simulating exactly. The prototype exits after posing.

## 8. Commands

```sh
source runtime/notes/build_env.sh
python engine/build/build_engine.py --flavour render --out runtime/engine/render-spike/render   # --reuse-src after host edits
ENGINE=runtime/engine/render-spike/render/build/BallanceMMOServer/BallanceMMOSimTool.exe

# one record, rendering every tick, a few frames saved (saved frames use the screenshot path)
python engine/tools/tas_raw.py "$BTS_REFERENCE_DIR/SR06_1_36_163_132/record.tas" sr06.raw
$ENGINE --studio-host --batch --tas sr06.raw --level 6 --root "$BTS_GAME_ROOT" --out OUT --trace-text OUT/trace.txt \
    --render 1280x720 --save-frames 2000,6000 --frames-dir FRAMES

# Q2: the 37 records against a gate_host.py run of the x64soft build of the same tree (X64), one variant at a time
GATE="python engine/spike/render_gate.py --exe $ENGINE --root $BTS_GAME_ROOT --reference $BTS_REFERENCE_DIR"
$GATE --same-as X64 --out OUT/null -j 4 -- --render-stats 0              # no window: the NULL rasterizer
$GATE --same-as X64 --out OUT/off -j 4 -- --render 1280x720 --render-off
$GATE --same-as X64 --out OUT/lookat -j 4 -- --render 1280x720 --lookat-only
$GATE --same-as X64 --out OUT/draw -j 4 -- --render 1280x720
$GATE --same-as OUT/lookat --out OUT/draw2 -j 4 -- --render 1280x720   # drawing against the camera turn alone
python engine/spike/events_vs_retail.py --reference "$BTS_REFERENCE_DIR" X64 OUT/null OUT/off OUT/lookat OUT/draw

# Q3: the read-back paths (none | dump | shot | shot-async | dump-in-callback) and their costs
$ENGINE ... --render 1280x720 --readback shot --stale-check 5000 --frames-dir FRAMES
$ENGINE ... --render 1920x1080 --readback shot --render-stats 6000

# Q4: backends (Windows)
CKBGFX_RENDERER_BACKEND=vulkan $ENGINE ... --render 1280x720 --readback shot --save-frames 5000

# Q4: Linux (in WSL; SRC = a render flavour's patched src tree, BUILD = a Linux build directory, REPO = this repository)
cmake -S SRC -B BUILD -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DFETCHCONTENT_SOURCE_DIR_BMMO_SDL3=REPO/third_party/SDL -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
  -DBUILD_CLIENT=OFF -DBUILD_SERVER=ON -DBMMO_BUILD_SIM=ON -DBMMO_BUILD_SIM_ONLY=ON -DBMMO_BUILD_PHYSICS_RT=OFF \
  -DBMMO_PHYSICS_PORTABLE_MATH=ON -DBMMO_PHYSICS_FP_STRICT=ON -DBMMO_PHYSICS_X87=SOFT -DBMMO_SIM_RENDER=ON
cmake --build BUILD --target BallanceMMOSimTool
SDL_VIDEO_DRIVER=x11 CKBGFX_RENDERER_BACKEND=opengl BUILD/BallanceMMOServer/BallanceMMOSimTool --studio-host --batch ... \
    --render 1280x720 --readback shot --save-frames 5000 --frames-dir FRAMES

# Q5: posed frames against exact ones
$ENGINE ... --render 1280x720 --save-frames 2000,10000 --frames-dir FRAMES
$ENGINE ... --render 1280x720 --pose-trace RENDER_RUN/trace.bin --pose-at 1500 --pose-frames 2000,10000 \
    --save-frames 2000,10000 --frames-dir FRAMES
python engine/spike/compare_png.py FRAMES/frame_10000.png FRAMES/posed_10000.png --diff FRAMES/diff_10000.png
```

`--reuse-src` keeps an existing `OUT/src` and does not re-export or re-patch it. The build id is computed from the
patch and host files as they are now, so after the patches changed it can name patches that were not applied to the
kept tree. Use it for local iteration on host edits only, never for a build that is gated or whose id is quoted.

`engine/host/render/studio_render.h` lists the render module's options. The diagnostics are `--list-2d I` (the 2D
entities at frame I), `--count-objects LIST` (CK object counts per class) and `--render-vsync` (`--keep-menu` was
removed with the menu stopgap, 5.4).

## 9. Recommended design changes

**Done (docs/engine.md 9):** the render build's dependence on the link set and the window was the display-mode
count, fixed by `engine/patches/common/0003-null-display-modes.diff`; the Default Mat is made at load in every build
by `0004-default-mat-at-load.diff` (the first version's recommendation 1). The choice of 18 rows is an assumption (3.3). The x64soft and x86p2002 outputs did not
change, so no reference run had to be redone.

**For every engine build (phase 1, before the render build exists):**

1. (Done, see above.)
2. **Turn target cameras and directional target lights to their targets after every tick**, as `Render()` does
   (`look_at_targets` in `studio_render.cpp`, about 15 lines).
   - Why: `camera_dir` in the trace was stale, and any field read from `InGameCam`'s orientation is wrong. (The trace
     no longer needs it: since protocol 3 `camera_dir` is computed from the target, docs/engine.md 3.)
   - Cost: small. Over the 37 records, `--lookat-only` ran at 3 394 fps aggregate and `--render-off` at 3 609 fps
     (spike build, Default Mat made at load in both). Both ran 6 in parallel beside a compile, so the 6% is within
     that setting's noise; a quiet single-process measurement is still owed.

   With 1 and 2, the render binary that draws every tick equals the x64soft build byte for byte (37/37, 3.2, once the
   turn is in both), so design 8.6's render gate can be "byte-equal to the NULL build", and design 10.3's posed frames
   can use the compute engine's trace.
3. Keep the CK ids in mind: they depend on every object any code creates, and the behaviour manager's order of
   equal-priority scripts and the CK-id ball-pair key follow them (engine.md 9.1), so any new object creation in a
   build (the host included) must be checked with the gate.

**For the render engine (phase 2):**

4. **Read back with the rasterizer's screenshot from a post-sprite callback** (2–4 ms a frame), not
   `DumpToMemory`, which refuses inside the frame and returns the previous frame after it. On D3D12 the screenshot
   is one frame late, so use D3D11 (bgfx's default) on Windows, or tag frames with the index bgfx reports. Rendering
   into an offscreen frame buffer with an asynchronous `bgfx::readTexture` would remove the stall, but needs new
   code in the rasterizer or the host.
5. **Turn off the frame-rate limit around `Render()`**, or `Render()` waits for the vertical blank.
6. **Do not render the boot and hidden ticks.** With 1 and 2 the picture before frame 0 is not needed, and this
   should save about 0.5 s of start-up. Untested: whether skipping them keeps the game equal (it should: with the
   fix, drawing changes only `camera_dir`, 3.2).
7. **The main menu.** SimTool's level-load path leaves the main menu open, and only the picture shows it (its
   buttons, its Yes/No dialog on ESC). Options:
   - hide it in the render engine (the stopgap used here; it also hides `M_BlackScreen`, which the pause menu
     shares);
   - load the level through the menus as retail does, which changes the frame scheme and needs the full gate;
   - hide by owner: the 2D frames whose script is the main menu's.

   Done (2026-12-08) as none of these: the engine does the rest of TASSupport's level load, which closes the main
   menu without going through the menus (patch `0008`, docs/engine.md 2.4). The frame scheme is unchanged and the
   full gate passed.
8. **bgfx's cache and ini.** Point the shader cache (`CKBgfxCache/`) at the engine's scratch or cache directory, or
   turn it off. Do not depend on `CKBgfxRasterizer.ini` in `GAME/Bin`.
9. **Video ring:** a 1080p BGRA frame is 8.3 MB; copying the raw rows, as the module does now, fits the 4 ms budget
   measured.

**For posed frames (design 10.3, 9.1):**

10. Posing must also:
    - move the in-game camera's **target** onto the recorded forward axis;
    - move script-placed camera followers (the sky box `TT_Sky_Entity`) to the camera;
    - hide the ball types that are not current.

    With those, a posed frame is within 0.1–0.4 mean levels of the exact one and costs about 2 ms.
11. The trace needs, for posing:
    - the sparse moving bodies (9.1);
    - the HUD values (points and lives are there already; the HUD itself is script-drawn and would need its sprites
      set);
    - optionally the camera target position. `camera_pos` and `camera_dir` suffice for a target camera with no
      roll, which Ballance's is.

    Pickups and effects animated by scripts stay approximate, as design 10.3 says.
12. **A process that has posed cannot go on simulating**, because posing writes the ball, the camera and its target,
    and the sky. The render engine needs either two processes (one posing, one playing exactly) or savestates to
    return to (phase 2).

**Not done in this spike:**

- the 37-record gate on other backends than D3D11, or at another resolution than 1280x720;
- the render build on x86 with the 2002 DLL (design 18's FPU control-word risk);
- macOS;
- the offscreen frame buffer path;
- the menu fix (done later: docs/engine.md 2.4);
- a gate of recommendation 2 inside the x64soft build itself (recommendation 1 is now in every build).
