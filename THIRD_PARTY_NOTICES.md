# Third-party notices

Ballance TAS Studio's own code is licensed under the BSD 3-Clause License (`LICENSE`). It builds on the components
below. Versions are the commits pinned by `git submodule status`; each license text is the file named in the last
column, inside that component's tree, and is not copied here. This file is a summary; the license files are
authoritative.

## 1. Direct submodules (`.gitmodules`)

| Component | Upstream | Pinned version | License | License file |
|---|---|---|---|---|
| BallanceMMO | https://github.com/Swung0x48/BallanceMMO.git | `63b47785` (v3.2.9-beta12-1038) | BSD 3-Clause | `third_party/BallanceMMO/LICENSE` |
| SDL | https://github.com/libsdl-org/SDL.git | `96292a5b` (release-3.2.20) | zlib | `third_party/SDL/LICENSE.txt` |
| Dear ImGui (docking branch) | https://github.com/ocornut/imgui.git | `144727fa` (v1.93.1-docking) | MIT | `third_party/imgui/LICENSE.txt` |
| ImPlot | https://github.com/epezent/implot.git | `72de2783` (v1.1-1) | MIT | `third_party/implot/LICENSE` |
| ImGuizmo | https://github.com/CedricGuillemet/ImGuizmo.git | `5b473bc6` (master) | MIT | `third_party/ImGuizmo/LICENSE` |
| imnodes | https://github.com/Nelarius/imnodes.git | `2d0c280b` (master) | MIT | `third_party/imnodes/LICENSE.md` |
| doctest | https://github.com/doctest/doctest.git | `d44d4f6e` (v2.5.0) | MIT | `third_party/doctest/LICENSE.txt` |
| miniz | https://github.com/richgel999/miniz.git | `77d0dce8` (3.1.2) | MIT | `third_party/miniz/LICENSE` |
| yyjson | https://github.com/ibireme/yyjson.git | `64475360` (0.13.0) | MIT | `third_party/yyjson/LICENSE` |
| zstd | https://github.com/facebook/zstd.git | `f8745da6` (v1.5.7) | BSD 3-Clause (zstd is dual BSD / GPL-2.0; the BSD terms are used) | `third_party/zstd/LICENSE` |

Use in Studio: SDL, ImGui, ImPlot, ImGuizmo (only `src/ImGuizmo.cpp`: the Ball window's view cube) and imnodes (only
`imnodes.cpp`: the Script debugger's graphs) are linked into the GUI; miniz (legacy `.tas` streams, PNG output), yyjson
(project files, JSON output) and zstd (`lib/`'s C files: the pack a record's snapshots become while it is closed) into
the core library; doctest only into the tests. SDL is also built from this
submodule inside the engine build (below).

## 2. Inside the pinned BallanceMMO tree (built into the engine host)

`engine/build/build_engine.py` exports `third_party/BallanceMMO` and its checked-out nested submodules with
`git archive`, patches them with `engine/patches/`, and builds only `BallanceMMOSimTool` with
`BUILD_CLIENT=OFF`, `BMMO_BUILD_SIM_ONLY=ON`, `BMMO_BUILD_PHYSICS_RT=OFF`, source physics with the x87 SOFT model. The
`render` flavour adds `BMMO_SIM_RENDER=ON` (bgfx rasterizer, SDL video, image reader). The `x86p2002` flavour builds the
same host for Windows x86 and can load the user's own 2002 `physics_RT.dll` (section 4).

The BallanceMMO submodule's recipe (`cmake/BallancedHeadless.cmake`, `BallanceMMOServer/CMakeLists.txt`) compiles the
parts below. Paths are relative to `third_party/BallanceMMO/submodule/Ballanced/` unless noted.

| Component | Pinned version | License | License file |
|---|---|---|---|
| Ballanced (open reimplementation of the Virtools engine; top-level repository) | `52f56ece` | MIT | `LICENSE` |
| Ballanced CK2 (`Source/CK2`) | `a8211358` | Apache-2.0 | `Source/CK2/LICENSE` |
| Ballanced VxMath (`Source/VxMath`) | `5cfd380c` | Apache-2.0 | `Source/VxMath/LICENSE` |
| Ballanced RenderEngine (`Source/RenderEngine`; null rasterizer in sim-only, bgfx rasterizer in the render flavour) | `cd6f55a8` | Apache-2.0 | `Source/RenderEngine/LICENSE` |
| Ballanced BuildingBlocks (`Source/BuildingBlocks`, including `physics_RT` source) | `b7c20abe` | Apache-2.0 | `Source/BuildingBlocks/LICENSE` |
| Ballanced ParameterOperations (`Source/Managers/ParameterOperations`) | `85767ad` | Apache-2.0 | `Source/Managers/ParameterOperations/LICENSE` |
| Ballanced Plugins (`Source/Plugins`: Virtools loader, WAV reader, and in the render flavour the image reader) | `78ba36e` | Apache-2.0 | `Source/Plugins/LICENSE` |
| IVP physics source (`Source/BuildingBlocks/physics_RT/ivp`, nested submodule, with the x87 model) | `6aaf7d72` | treated as physics_RT's (Apache-2.0) by the maintainer's decision, see note 1 | none of its own; `Source/BuildingBlocks/LICENSE` |
| libx87 (`Source/VxMath/deps/libx87`, the x87 arithmetic of the physics and of VxMath; the same commit is `.../ivp/third_party/libx87`) | `47cf8dc6` | MIT, see note 2 | `Source/VxMath/deps/libx87/LICENSE` |
| Berkeley SoftFloat 3e and Bochs x87 numerics (`.../ivp/third_party/softfloat`) | imported at Bochs `0e850b79` | SoftFloat: BSD 3-Clause style; Bochs parts: LGPL-2.1, see note 2 | `.../softfloat/cpu/softfloat3e/COPYING.txt`, `.../softfloat/BOCHS-LICENSE`, `.../softfloat/BOCHS-COPYING` |
| Qhull 8.1-alpha6 (`Source/BuildingBlocks/3DTrans/qhull`, reentrant library) | `d1c2fc0c` | Qhull license (BSD-style) | `Source/BuildingBlocks/3DTrans/qhull/COPYING.txt` |
| miniz 3.1.1 (`Source/CK2/deps/miniz`) | `d10b03cc` | MIT | `Source/CK2/deps/miniz/LICENSE` |
| SIMDe (`Source/VxMath/deps/simde`) | `f3e82621` (v0.8.4-rc3) | MIT | `Source/VxMath/deps/simde/COPYING` |
| stb (`Source/VxMath/deps/stb`) | `31c1ad37` | MIT or public domain (dual) | `Source/VxMath/deps/stb/LICENSE` |
| zstd 1.5.7 (`third_party/BallanceMMO/submodule/zstd`; `lib/` compiled into the sim library) | `f8745da6` | BSD 3-Clause (zstd is dual BSD / GPL-2.0; the BSD terms are used) | `third_party/BallanceMMO/submodule/zstd/LICENSE` |
| bgfx (CMake wrapper, `Source/RenderEngine/deps/bgfx`; render flavour only) | `bc2f286a` | CC0-1.0 | `Source/RenderEngine/deps/bgfx/LICENSE` |
| bgfx (`.../deps/bgfx/bgfx`; render flavour only) | `c7684e20` | BSD 2-Clause | `Source/RenderEngine/deps/bgfx/bgfx/LICENSE` |
| bx (`.../deps/bgfx/bx`; render flavour only) | `0b001f5f` | BSD 2-Clause | `Source/RenderEngine/deps/bgfx/bx/LICENSE` |
| bimg (`.../deps/bgfx/bimg`; render flavour only) | `3b4baab0` | BSD 2-Clause | `Source/RenderEngine/deps/bgfx/bimg/LICENSE` |

Not compiled for the sim-only recipe, though present in the BallanceMMO tree: GameNetworkingSockets and vcpkg (not
checked out here), asio, replxx, ya_getopt, parallel-hashmap, picojson. The sim tool links no transport
(`BallanceMMOServer/CMakeLists.txt`). If a Studio build ever links the network or console code, add them here.

Notes.

1. IVP: the source files carry "Copyright (C) Ipion Software GmbH 1999-2000. All rights reserved." and the tree has no
   license file for it, so its terms cannot be read from the tree. The maintainer decided on 2026-12-08 that this
   project treats the IVP source as it treats the `physics_RT` source it is a part of: under the license of Ballanced
   BuildingBlocks (Apache-2.0, `Source/BuildingBlocks/LICENSE`). That is a decision of this project, not a statement
   found in the IVP files and not a grant by the copyright holder named in them; the notices in the files are kept as
   they are.
2. SoftFloat 3e's license (COPYING.txt) is a three-clause BSD style license: keep the notice in source, reproduce it in
   binary documentation. The imported Bochs files (x87 transcendental functions) are released under the GNU LGPL 2.1
   as a whole (`BOCHS-LICENSE`), with per-file notices that must be kept. A statically linked engine binary that
   contains them has to be accompanied by the corresponding source and the means to relink (LGPL-2.1 section 6);
   the pinned submodule plus `engine/patches/` and `engine/host/` are that source. Since the pin `63b47785` the engines
   no longer compile these files (only IVP's own tests do): the x87 arithmetic comes from libx87, which is under the MIT
   license and whose README says that the steps and coefficients of its transcendental functions are taken from the
   Bochs sources, no code. Until its author has answered what that means for the license, this project keeps the
   Bochs notices, license texts and source offer with every package.
3. The pinned versions of nested submodules above come from `git submodule status --recursive` inside the BallanceMMO
   submodule at the pinned commit. Components that bgfx's own build tree bundles (shader tools, third-party
   dependencies of bgfx examples) are not compiled by Studio's recipe; this was not checked file by file (assumption).

## 3. What a redistribution owes

- BSD 3-Clause, BSD 2-Clause, MIT, zlib, Qhull, SoftFloat: reproduce the copyright notice and license text with a
  binary distribution (zlib: only in source form; the others in the documentation or other materials). Ship this file
  and the license texts named above next to any binary that contains these components. For the BSD 3-Clause and 2-Clause
  licenses the names of the authors may not be used to endorse derived products.
- Apache-2.0 (Ballanced's CK2, VxMath, RenderEngine, BuildingBlocks, ParameterOperations, Plugins): include a copy of
  the license, keep copyright and attribution notices, and mark changed files; our patches in `engine/patches/` change
  these sources, so the patch files serve as that mark. If a component ships a `NOTICE` file, a readable copy must go
  with a binary. None of the Apache-2.0 components pinned here contains a `NOTICE` file (checked by listing their top
  directories).
- LGPL-2.1 (the Bochs numerics in section 2, note 2): see note 2.
- CC0-1.0 (the bgfx CMake wrapper): no obligation.
- zstd and stb: the terms chosen above are BSD 3-Clause and MIT/public domain; the BSD notice applies as above.

## 4. Fonts, game files and the 2002 backend

- Fonts are not bundled. The GUI loads fonts from the operating system at run time (`gui/ui.cpp`: Segoe UI / Arial,
  Segoe UI Symbol, Consolas on Windows; the system Helvetica, SF and Menlo files on macOS; Noto Sans or DejaVu on Linux),
  and falls back to Dear ImGui's built-in font. The system's own font licenses apply; Studio redistributes none as
  font files. The built-in fallback fonts are compiled into the GUI as part of Dear ImGui: ProggyClean ("MIT License /
  Copyright (c) 2004, 2005 Tristan Grimmer", `third_party/imgui/imgui_draw.cpp:7917`) and ProggyForever ("MIT license /
  Copyright (c) 2026 Disco Hello, Copyright (c) 2019,2023 Tristan Grimmer", `imgui_draw.cpp:8107`); they are covered by
  MIT terms like ImGui's own text, under their own copyright notices.
- No retail *Ballance* game file is distributed (no `Player.exe`, level files, textures, sounds or the original DLLs). The
  user supplies their own game copy; records, levels and the engine read it from where the user points them.
- The `x86p2002` backend (Windows x86) loads the user's own original `physics_RT.dll` (its sha256 is checked) and
  resolves one function (`VxQuaternion::FromMatrix`) from the user's retail `Bin/VxMath.dll` at run time
  (`docs/engine.md` 8.3). The Studio contains no copy of either DLL.

## 5. Binary packages

- **The mod BTStudioIO** (`mod/` in a Windows package; source in `mod/`). It is the Studio's own code, built against
  the headers and import libraries of BML+ (BallanceModLoaderPlus, MIT; https://github.com/doyaGu/BallanceModLoaderPlus)
  and of the Virtools SDK 2.1, and it is loaded by BML+ inside the user's game. It links `BMLPlus.dll`, `CK2.dll`
  and `VxMath.dll` dynamically and a package holds none of them. What code of those headers ends up inside the
  binary (inline functions, templates) was not listed (assumption: declarations and trivial inline code only).

`scripts/package.py` (docs/packaging.md) builds a package that holds the programs, the engines and the files below.

- **License texts.** A package has no source trees, so the script copies every license file named in sections 1 and 2
  (except doctest's, which is only in the tests) into `licenses/` of the package, next to `LICENSE` and this file.
- **Microsoft Visual C++ runtime (Windows).** The MSVC-built programs and engines import the Visual C++ runtime DLLs;
  the package carries them beside each program that imports them (decided from the import tables): x64
  `msvcp140.dll`, `msvcp140_2.dll`, `vcruntime140.dll`, `vcruntime140_1.dll` beside the GUI, the CLI and the core
  library; x64 `msvcp140.dll`, `vcruntime140.dll`, `vcruntime140_1.dll` in `engine/x64soft/` and `engine/render/`; x86
  `msvcp140.dll`, `vcruntime140.dll` in `engine/x86p2002/`. They are Microsoft's files, copied unmodified from the
  Visual Studio installation's `VC\Redist\MSVC\<version>\<x64|x86>\Microsoft.VC<nnn>.CRT\` folder. Terms: the "Visual
  C++ Runtime Files" section of the Distributable Code list for Visual Studio 2026 (the REDIST.TXT the Visual Studio
  license terms refer to; the installation's `Licenses\2052\Redist.txt` only points to
  https://aka.ms/vs/18/redistribution) allows copying and distributing the files of `VC\redist` with a program,
  unmodified, except the `debug_nonredist` folders; Microsoft's license terms for Visual Studio apply to them. The
  Universal CRT (`api-ms-win-crt-*`, `ucrtbase.dll`) is part of Windows 10 and 11 and is not shipped.
- **IVP (note 1).** Every engine in a package (`x64soft`, `render`, `x86p2002`) contains the IVP physics source's
  code, shipped on the terms note 1 names (the license of Ballanced BuildingBlocks, whose text is in `licenses/`).
- **LGPL-2.1 (note 2).** Every engine in a package contains the Bochs numerics. A published package must come with the
  corresponding source and the means to relink, as note 2 says. A published package offers them as the Studio's
  public repository at the commit its `MANIFEST.json` records (the package's `README.md` names the repository, and
  the release's tag points at that commit): that tree, with the engine source its BallanceMMO submodule pins and
  `engine/patches/` and `engine/host/`, is the complete source of the engines, and
  `engine/build/build_engine.py` builds and links them from it.
- **Linux.** The Linux programs and engines link libstdc++ and libgcc statically (the top-level `CMakeLists.txt`
  and `engine/build/build_engine.py`; docs/packaging.md "Linux"), compiled by an unmodified GCC 13, so no
  `libstdc++.so.6` or `libgcc_s.so.1` is shipped. Under the GCC Runtime Library Exception (GPL-3.0 with that
  exception) linking them this way carries no notice duty (assumption, from reading the exception; not checked by a
  lawyer). Were they ever shipped as shared libraries beside the binaries, the exception's text would have to go
  with them.
