# Packaging

A package is one folder (and optionally one archive) that a user unpacks and runs: the GUI, the CLI, the core library
and the engines, with no setting needed for the engines. The user adds only their own game copy, through the setup
wizard or `btstudio settings`. `cmake --install` makes it (the install prefix is the package); `scripts/package.py`
assembles and checks it, for the install and when called by hand.

Published: v1.0 (2026-12-09), v1.1 and v1.1.1 (2026-12-10), v1.2.0 and v1.3.0 (2026-12-11) for Windows x64, and
v1.4.0 (2026-12-12), v1.4.1, v1.5.0 and v1.5.1 (2026-12-13), v1.6.0 and v1.7.0 (2026-12-14), v1.8.0 and v1.8.1 (2026-12-15), v1.9.0, v1.9.1 and v1.10.0 (2026-12-16) v1.11.0 and v1.11.1 (2026-12-17) v1.12.0 (2026-12-19), v1.12.1 (2026-12-21) and v1.12.2 (2026-12-22) for Windows x64 and
macOS on Apple silicon (the GitHub releases of the tags `v1.0`, `v1.1`, `v1.1.1`, `v1.2.0`, `v1.3.0`, `v1.4.0`,
`v1.4.1`, `v1.5.0`, `v1.5.1`, `v1.6.0`, `v1.7.0`, `v1.8.0`, `v1.8.1`, `v1.9.0`, `v1.9.1`, `v1.10.0`, `v1.11.0`, `v1.11.1`, `v1.12.0`, `v1.12.1` and `v1.12.2`). v1.1 holds the mod for the original game and the
engines of the snapshot store; v1.1.1 and v1.2.0 have the same engines and mod (v1.1.1: the setup wizard's
corrections; v1.2.0: the Compare workspace); v1.3.0 has new engines and a new mod (protocol 5: the ball's forces, the
player balls' meshes and the contacts' collision pieces); v1.4.0 has the engines of custom maps (the host's `--map`)
and the same mod; v1.4.1 has new engines (patch 0009's particle padding, which lost macOS restores in another
engine) and the same mod; v1.5.0 has new engines (the Game View's ghost balls, `proto/bts_view_ghosts.h`) and the
same mod; v1.5.1 and v1.6.0 have the same engines and mod (v1.5.1: the Compare workspace's Force analysis views
turned apart; v1.6.0: the Timeline's razor and clip splits, Reload project, opening off the UI thread); v1.7.0 has
new engines (the ghost block's version 2 and render patch 0002: the Game View's own camera) and the same mod; v1.8.0 has the same engines and mod (layout presets, auto-hidden
windows, Big picture, File → New .tas, play after the finish through the score tally); v1.8.1 has the same engines and mod (play after the finish: the clock waits for the picture); v1.9.0 has the same engines and mod (the dashboard's x, y and z tiles, the map coloured by them, a log file, File → Close project); v1.9.1 has new engines (engine patch 0011: the impact system's push limit as the 2002 physics) and the same mod; v1.10.0 has engines built from the pinned tree that now holds that fix (the same results, a new build id) and the same mod, and marks the settings file with its version (an older version's file: migrate, or clear and restart; Edit → Clear settings and restart…); v1.11.0 has a new render engine (mechanism picks, joints and the Script debugger: `proto/bts_view_probe.h` and `proto/bts_view_script.h`), the same x87-soft and 2002 engines and the same mod; v1.11.1 has a render engine that writes a script block's flags as an unsigned number on both platforms, the same other engines and the same mod; v1.12.0 has the same engines and mod (the time unit: speeds and accelerations per game second or per physics second); v1.12.1 has Windows engines whose process code page is UTF-8 (engine patch 0012: a game folder named outside the system's code page loads; the same results, new build ids), the same macOS engines and the same mod; v1.12.2 has new engines on both platforms (a level left and one entered again in one record: no crash, right contact kinds, `docs/engine.md` 3.3; the same results otherwise) and the same mod. v1.3.0 also has a macOS package for Apple silicon,
added on 2026-12-12 and built from the tag `v1.3.0-macos` (`v1.3.0` with the macOS build changes; "macOS" below).
See "Before publishing" below for what was settled and what stays open.

## Layout

The same on every platform (`.exe` / `.dll` on Windows, `libbtstudio.so` on Linux, `libbtstudio.dylib` on macOS):

```
btstudio-gui.exe  btstudio.exe  btstudio.dll          the GUI, the CLI, the core library
msvcp140.dll  msvcp140_2.dll  vcruntime140.dll  vcruntime140_1.dll    (Windows, x64)
engine/x64soft/BallanceMMOSimTool.exe  BUILD_ID       x87-soft engine        + x64 msvcp140, vcruntime140, vcruntime140_1
engine/render/BallanceMMOSimTool.exe   BUILD_ID       x87-soft with pictures (the Game View)   + the same x64 DLLs
engine/x86p2002/BallanceMMOSimTool.exe BUILD_ID       Windows only: the 2002 DLL backend      + x86 msvcp140, vcruntime140
mod/BTStudioIO.bmodp  BTStudioIO_start.exe  BTStudioIO_nofocus.dll  BUILD_ID    Windows only: the mod for playing
                                                      in the original game, and its hidden start's two files
LICENSE  THIRD_PARTY_NOTICES.md  licenses/            the Studio's license, the notices, every component's license text
README.md                                             a short user README, English and Chinese
docs/cli.md  docs/gui.md  skills/                     the references and the agent instructions
MANIFEST.json                                         version, commit, dirty flag, engine build ids, every file's size and sha256
```

The core finds the engines from the directory of the core library itself (`engine/<flavour>/` beside
`btstudio.dll` / `libbtstudio.so`), never from the working directory: docs/core.md "Engine resolution". An empty
`engine.*` setting means the bundled engine; an explicit option or a non-empty setting still wins.

The x86p2002 engine loads the user's own `BuildingBlocks/physics_RT.dll` and `Bin/VxMath.dll` from the game folder
(docs/engine.md 8.3); the package holds neither.

What is never inside: game files of any kind (`.nmo`, `.cmo`, `.tdb`, `Player.exe`, `physics_RT.dll`, `VxMath.dll`,
the CK2 DLLs), records (`.tas`), build by-products (`.pdb`, `.ilk`, `.lib`, `.exp`, object files), crash dumps, the
test programs (`btstudio_tests`, `bts_fake_engine`), anything from `runtime/`. The script copies an explicit list, not
a folder, and checks the result for these kinds.

## Building one

1. **Engines.** On Windows, `python engine/build/build_engine.py --flavour x64soft`, then `--flavour render` and
   `--flavour x86p2002` (docs/engine.md 1 for the toolchain and its environment). Each lands in
   `runtime/engine/<flavour>/` (or `--out`) with its `BUILD_ID`. The script trims every source and build path from
   the engine (recipe 2, docs/engine.md 1). Gate them before packaging (docs/engine.md 5, `scripts/gate_reference.py`).
2. **Programs.** A Release or RelWithDebInfo build of the core, the CLI and the GUI (`-DBTS_BUILD_GUI=ON`), as in the
   README. MSVC builds strip the source directory from the binaries (`/d1trimfile`, `/PDBALTPATH`); GCC and Clang
   map the source and the build directory with `-ffile-prefix-map`, and on Linux the programs get the RUNPATH
   `$ORIGIN` and link libstdc++ and libgcc statically (option `BTS_STATIC_LIBSTDCXX`, on by default). The `.pdb`
   files and the unstripped Linux binaries stay in the build tree.
3. **The mod** (Windows). `python mod/build/build_mod.py --sdk 0314` (docs/retail.md "Building": it needs the BML+
   and Virtools SDKs) leaves `runtime/mod/0314/` with the mod, the hidden start's two files and `BUILD_ID`. The
   install takes that folder as `-DBTS_MOD_DIR=` (`package.py --mod`); without it the package has no mod and the
   original game cannot be played until the user gives a mod file. The mod is loaded inside the game, so its
   imports of `CK2.dll`, `VxMath.dll`, `BMLPlus.dll` and the x86 VC++ runtime are not looked for in the package.
4. **The package.** From a clean, committed tree, the install:

   ```sh
   cmake -S . -B build/x64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBTS_BUILD_GUI=ON \
         -DBTS_ENGINE_DIR=runtime/engine -DBTS_MOD_DIR=runtime/mod/0314 -DBTS_INSTALL_ZIP=ON
   cmake --build build/x64
   cmake --install build/x64 --prefix out/BallanceTASStudio
   ```

   The install rule (top-level `CMakeLists.txt`) runs `scripts/package.py --build <build> --engines
   <BTS_ENGINE_DIR> --prefix <prefix>`, so the prefix is the package folder itself: the layout above, with
   `MANIFEST.json`, checked. `BTS_ENGINE_DIR` is the folder of step 1; `BTS_INSTALL_ZIP=ON` also writes the archive
   beside the prefix (`<name>.zip` or `.tar.gz`, with `<name>` as the folder inside it); `BTS_INSTALL_ALLOW_DIRTY=ON`
   accepts a tree with changes. The prefix must not exist or be empty. An install that fails a check stops with an
   error and leaves `<prefix>.partial` to look at. The script alone does the same:

   ```sh
   python scripts/package.py --build build/x64 --engines runtime/engine --out out/pkg --zip
   ```

   - `--engines DIR` holds one folder per flavour, either as build_engine.py leaves it
     (`<flavour>/build/BallanceMMOServer/BallanceMMOSimTool[.exe]`) or flat (`<flavour>/BallanceMMOSimTool[.exe]`),
     each with `<flavour>/BUILD_ID`.
   - `--name` defaults to `BallanceTASStudio-<version>-<win-x64|linux-x64|mac-arm64>`, the version from the top-level
     `CMakeLists.txt`. `--zip` also writes a `.zip` (Windows) or `.tar.gz` (macOS and Linux, with no user or group
     names).
   - `--msvc-redist DIR` is the folder `VC/Redist/MSVC/<version>` of a Visual Studio installation. By default it comes
     from `VCToolsRedistDir` (set by vcvarsall), else from vswhere and `Microsoft.VCRedistVersion.default.txt`.
   - A tree with changes is refused; `--allow-dirty` packages it anyway and records `"dirty": true`. Such a package is
     for local tests only.
   - The script deletes nothing: it fills `<name>.partial`, checks it and renames it to `<name>`. An existing folder of
     either name is an error.
   - `python scripts/package.py --check DIR` runs the checks alone on a package folder.

The VC++ runtime DLLs are chosen from the import tables, not from a list: every DLL an exe or DLL imports that exists in
the matching architecture's `Microsoft.VC*.CRT` folder is copied beside it, and then the same for the copied DLLs.

## The checks

The script fails, naming each file, when:

- a file of a forbidden kind is inside (the list above);
- a program, engine or required file is missing (the three programs, every engine with its `BUILD_ID`, `LICENSE`,
  `THIRD_PARTY_NOTICES.md`, `README.md`, `MANIFEST.json`);
- an import of an exe or DLL resolves neither to a file beside it nor to a Windows system DLL, or the file beside it
  is of another machine (an x64 DLL beside the x86 engine). "System" means an API-set name (`api-ms-*`, `ext-ms-*`:
  the Universal CRT and the other API sets of Windows 10 and 11) or a name in the script's `WINDOWS_SYSTEM` list of
  Windows DLLs (KERNEL32, USER32, GDI32, ADVAPI32, SHELL32, ole32, OLEAUT32, WINMM, IMM32, SETUPAPI, VERSION,
  dbghelp, bcrypt: what the binaries import today, present in System32 and SysWOW64 of Windows 10/11; plus a few
  common OS DLLs, listed on the assumption that every Windows 10/11 has them). The VC++ runtime never counts as system, even where an installed
  redistributable has put it into System32. A new import must be added to the list on purpose;
- on Linux, an ELF file's RUNPATH or RPATH has an entry that does not start with `$ORIGIN`: an absolute directory,
  or one relative to the working directory, the empty entry included (every entry is printed);
- on Linux, an ELF file is not stripped (it has a `.symtab` or `.debug_*` section). The script strips every ELF file
  it copies with `strip --strip-unneeded` and fails with a clear message when `strip` (binutils) is missing;
- on Linux, an ELF file needs a glibc symbol version newer than `GLIBC_2.35` (the glibc of Ubuntu 22.04, the build
  base of `scripts/linux/`), or any `GLIBCXX` or `CXXABI` version (libstdc++ must be linked in). The highest
  version of each family that a file needs is printed, read from its `DT_VERNEED` table;
- on Linux, checked on a Linux host, a file is writable by group or others. The script copies ELF files as
  `rwxr-xr-x` and every other file as `rw-r--r--`, because a checkout on a Windows drive mounted into Linux shows every
  file as `rwxrwxrwx`, which the `.tar.gz` would keep;
- on macOS, checked on a macOS host (`otool`, `codesign`; on another host a Mach-O file is only named), a Mach-O file
  needs a library that is neither the system's (`/usr/lib/`, `/System/Library/`) nor beside it through `@rpath`,
  `@loader_path` or `@executable_path`; has an `LC_RPATH` that is not relative to itself; needs a macOS newer than
  13.3 (`LC_BUILD_VERSION` minos); or has no valid signature. The script strips every Mach-O file it copies with
  `strip -x` and signs it again ad hoc (`codesign --force --sign -`): strip changes the file, and an Apple silicon Mac
  runs no unsigned code;
- any file holds a home-directory path, ASCII or UTF-16: `\Users\<name>`, `/home/<name>`, `/Users/<name>`;
- an exe, DLL or ELF file holds a build path: an absolute path (drive-letter, or on ELF files also `/...`) that lies
  inside this repository or the build and engine folders given to the script, or that names a source, object or
  debug file (`.c`, `.cpp`, `.cxx`, `.h`, `.pdb`, `.obj`, `.o` and similar), as a `__FILE__` or a `.pdb` path does.
  Allowed: `/usr/...` (system headers and libraries) and `/build/gcc-...` (the distribution GCC's own build path that
  static libstdc++ can carry). The VC++ runtime DLLs are not scanned for this: they are Microsoft's unmodified files
  and name Microsoft's own `.pdb` paths. Other drive-letter paths, such as the game code's literals
  `C:\Programme\Virtools Dev 2.0\` and `C:\Temp\`, are printed per file without failing;
- a file differs from `MANIFEST.json`, or is not listed in it, or an engine's `BUILD_ID` differs from the id
  `MANIFEST.json` records for it.

The flavours a package must hold, and whether the PE, the ELF or the Mach-O checks apply, follow the package's platform (the
`platform` of its `MANIFEST.json`; the host's when there is no manifest), not the host the script runs on. It prints the libraries taken from the system, the package's file count and size, and the archive's
size.

Basis of the build-path rule (2026-12-08): it reports 4, 26 and 4 paths in the final2 engines x64soft, render and
x86p2002 (their `.pdb` path and `__FILE__`s of the repository), none in the three recipe-2 engines (a Windows
package with them and the Windows programs passes every check), and none in the stripped Linux package of the scout run (built on Ubuntu 24.04). Its
Linux floor check reads `GLIBC_2.35` on that package's CLI and `GLIBC_2.38` on its other files, as the scout measured.

`MANIFEST.json` records the commit of the tree at packaging time. It does not prove that the binaries were built from
that commit: the engines' own record of what they were built from is their `BUILD_ID` (docs/engine.md 1).

## Before publishing

Open points, as THIRD_PARTY_NOTICES.md states them:

- **IVP (note 1):** settled on 2026-12-08 by the maintainer's decision: the IVP source, which carries "All rights
  reserved" and no license file of its own, is treated as the `physics_RT` source it is a part of (the license of
  Ballanced BuildingBlocks, Apache-2.0). Every engine contains IVP; this point no longer blocks a package.
- **LGPL-2.1 (note 2):** the Bochs numerics are statically linked into every engine up to v1.12.2 (since the pin
  `63b47785` the engines use libx87 instead; the offer below stays, see the note); a binary must be accompanied by
  the corresponding source and the means to relink. Settled for v1.0: a published package names where its source
  is (the package's `README.md`: the repository, at the commit `MANIFEST.json` records, which the release's tag
  points at); that tree, with the engine source its submodule pins and `engine/patches/` and `engine/host/`, is
  the complete source, and `engine/build/build_engine.py` rebuilds and relinks the engines from it. The release
  page says the same.
- **bgfx (note 3):** what bgfx and bimg bundle was not checked file by file for the render engine.
- **Visual C++ runtime (section 5):** shipped under Microsoft's Distributable Code terms, unmodified.

Also: the package must come from a clean tree (`"dirty": false`), and the script's drive-letter notes should be
read. The engines gated on 2026-12-07 (the final2 builds) contain the absolute path of the tree they were built in (a
few source file names and the `.pdb` path) and now fail the check. The recipe-2 rebuild of 2026-12-08
(`bts-x64soft-ba5ba279-d52a3ee4`, `bts-render-ba5ba279-037907d3`, `bts-x86p2002-ba5ba279-7af79aa6`) holds none of
those paths, passed the gates and computes byte for byte what the final2 engines compute (docs/engine.md 1 and 5.1).
The builds with engine patch `0008` that replaced them on 2026-12-08 (`bts-x64soft-ba5ba279-90fbb035`,
`bts-render-ba5ba279-b9773960`, `bts-x86p2002-ba5ba279-4eb67969`) hold none either (docs/engine.md 5.1), nor do the
builds that count the small score balls (`bts-x64soft-ba5ba279-bd37c8d6`, `bts-render-ba5ba279-0b70c1e8`,
`bts-x86p2002-ba5ba279-5db8de66`). The snapshot builds that replaced them on 2026-12-09
(`bts-x64soft-ba5ba279-41699a95`, `bts-render-ba5ba279-a2aef565`, `bts-x86p2002-ba5ba279-c4f70c2b`) were
searched for the repository's path and the build user's name: neither is in the three executables
(`package.py --check` was not run on them).
The builds of the snapshot store (`bts-x64soft-ba5ba279-14b8ba71`, `bts-render-ba5ba279-36263ec8`,
`bts-x86p2002-ba5ba279-479d28b9`, 2026-12-10) are the ones in the v1.1 package: the package's check passed on them and
a scan of the unpacked package found neither path nor name.
The drive-letter strings `package.py` notes in it are the game code's literals (`C:\Programme\Virtools Dev 2.0\`,
`C:\Temp\`) and binary data that the pattern matches (`F:\|F` in every engine, more in the x86 one); a Windows package with these engines
and the programs gets no note naming the repository (2026-12-08, `package.py --zip` and `--check` on an unzipped
copy). The Visual C++ runtime DLLs name Microsoft's own build folder.

## Linux

The package is built in a container from `scripts/linux/`, from a checkout mounted read-only at a neutral path:

```sh
docker build -t bts-linux-build scripts/linux
docker run --rm -v <checkout>:/src:ro -v <output folder>:/out bts-linux-build bash /src/scripts/linux/build.sh
```

- **Base.** `ubuntu:22.04`, so the binaries need glibc 2.35 or newer. GCC 13 from the `ppa:ubuntu-toolchain-r/test`
  PPA builds everything (`CC=gcc-13 CXX=g++-13`): GCC 11, the base's own, cannot build the engine
  (`-fexcess-precision=standard` for C++). CMake 3.24 or newer comes from PyPI (the base has 3.22). The package list is
  the Dockerfile's: the compilers, Ninja, git, Python, binutils, and the X11, Wayland, libdecor, EGL/GL/GLES, DRM/GBM,
  Vulkan, D-Bus and udev headers SDL needs to build its video back ends (it loads them at run time).
- **build.sh** builds the x64soft and render engines with `build_engine.py` into `OUT/engines/`, the programs with
  `-DBTS_BUILD_GUI=ON` into `OUT/build/`, runs `ctest`, and runs `package.py --zip` into `OUT/pkg/`. `JOBS`
  (default 8), `BTS_ALLOW_DIRTY=1` (a test package of a tree with changes) and `BTS_SKIP_ENGINES=1` are its options.
  Nothing is written into the checkout.
- **What makes the binaries portable:** the engines get the prefix maps, no RUNPATH and static libstdc++ / libgcc from
  `build_engine.py`; the programs get the source and build-directory prefix maps, the RUNPATH `$ORIGIN` and static
  libstdc++ / libgcc from the top-level `CMakeLists.txt`; `package.py` strips every ELF file. The result needs only
  libc, libm and the dynamic loader, plus the desktop's X11 / Wayland / GL libraries, which the GUI and the render
  engine load at run time.

Basis (2026-12-08, one end-to-end run of these two files on a tree with changes, so `--allow-dirty`): `build.sh`
took 596 s at `JOBS=8` (x64soft engine 173 s, render engine 185 s, programs about 105 s, `ctest` 2/2, packaging
about 110 s). The engines' `BUILD_ID`s equal the Windows ids of the same tree. The package is 41 files, 46.3 MB (44.1 MiB), and
its `.tar.gz` 17.3 MB (16.5 MiB); every ELF file in it needs only libc, libm and the dynamic loader (plus `libbtstudio.so` beside
the programs), its highest symbol version is `GLIBC_2.35`, it has no `GLIBCXX` or `CXXABI` need, the programs' RUNPATH
is `$ORIGIN` and the engines have none, and every file is stripped. `package.py --check` passes it, and fails copies
of it with an absolute RUNPATH, an empty RUNPATH entry, an unstripped binary holding a build path, a library needing
`GLIBC_2.38`, or an engine `BUILD_ID` that differs from the manifest. Run from the `.tar.gz`, extracted into a
read-only folder: `check --probe` (x87soft and the render probe) passes on fresh `ubuntu:22.04` and `ubuntu:24.04`
containers with no packages added and on Arch (glibc 2.44). The containers had no display and no GL, EGL or Vulkan
library, so there the render probe shows that the render engine starts and loads the game, not that it draws.
`scripts/gate_reference.py` with the packaged CLI and x64soft engine passes 37/37 on Arch, and its trace hash, finish
frame and SR equal those of the Windows gate run with the gated final2 x64soft engine on all 37 records; SR01_1_14_457_264, SR05_2_10_850_264 and HS03_4906_1_56_934 give the same values on the two containers. A
hidden GUI screenshot run under WSLg with an `--input` script whose `picture` line waits for the render engine
reported `flags EXACT` at frame 9216 of SR01_1_14_457_264 and showed the game picture; the read-only folder got no
`CKBgfxCache/` and the picture was still drawn. The containers had no display, so the GUI ran only under WSLg.

Open: the CLI's `--game-root` does not reach the render probe of `check --probe` (it needs the setting
`game_root.x87soft`); a `--screenshot` without an `--input` `picture` line does not wait for the render engine's
picture. No GUI run on a real X11 or Wayland desktop and no run on a distribution other than Ubuntu and Arch was
made.

## macOS

A macOS package is built on a Mac (Apple silicon) with the Xcode command line tools, CMake 3.24 or newer, Ninja and
Python 3.9 or newer, from a checkout with its submodules (vcpkg and GameNetworkingSockets are not needed):

```sh
python3 engine/build/build_engine.py --flavour x64soft --out <engines>/x64soft
python3 engine/build/build_engine.py --flavour render --out <engines>/render
cmake -S . -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release -DBTS_BUILD_GUI=ON
cmake --build <build> && ctest --test-dir <build>
python3 scripts/package.py --build <build> --engines <engines> --out <folder> --zip
```

- **What makes the binaries portable:** the programs and the engines are built for macOS 13.3
  (`CMAKE_OSX_DEPLOYMENT_TARGET`; otherwise the build machine's own version); the programs find `libbtstudio.dylib`
  through `@loader_path`; every library else is the system's; the engines carry no path of the build machine
  (docs/engine.md 1); `package.py` strips every Mach-O file and signs it again ad hoc.
- **What it holds:** the GUI, the CLI, the core library, the x64soft and render engines (the render engine draws with
  Metal). There is no 2002 engine and no mod: both need Windows.
- **Not notarized:** the programs carry no Apple developer signature, so a downloaded package is quarantined. The
  package's README tells the user to run `xattr -dr com.apple.quarantine <folder>` once if macOS refuses to open it.

Basis (2026-12-12, v1.3.0 with the macOS changes, the tag `v1.3.0-macos`, on an Apple M-series Mac mini, macOS 27,
Apple clang 21): `ctest` 3/3 (before the socket path fix in `core/src/os_posix.cpp`, 54 test cases failed: a socket
path under macOS's temporary folder is longer than the 104 bytes of `sun_path`); the package is 41 files, 41.0 MB,
its `.tar.gz` 15.3 MB; `package.py --check` passes it on the Mac and the personal-data scan finds nothing. Unpacked
elsewhere: `check --probe` passes for x87soft and the render engine with the bundled engines; the packaged CLI and
x64soft engine give traces of all 37 reference records byte-equal to those of the Windows v1.3.0 package; the GUI
(hidden, `--screenshot`) shows HS01 frame 3000 and SR01 frame 9216 with the Game View EXACT. Not tried: a package
downloaded through a browser (the quarantine), an Intel Mac, a macOS older than 27.
