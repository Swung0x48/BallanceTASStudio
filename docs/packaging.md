# Packaging

A package is one folder (and optionally one archive) that a user unpacks and runs: the GUI, the CLI, the core library
and the engines, with no setting needed for the engines. The user adds only their own game copy, through the setup
wizard or `btstudio settings`. `scripts/package.py` assembles and checks it.

**No package may be published yet.** Every engine contains the IVP physics code, whose terms are open
(THIRD_PARTY_NOTICES.md note 1). See "Before publishing" below.

## Layout

The same on every platform (`.exe` / `.dll` on Windows, `libbtstudio.so` on Linux):

```
btstudio-gui.exe  btstudio.exe  btstudio.dll          the GUI, the CLI, the core library
msvcp140.dll  msvcp140_2.dll  vcruntime140.dll  vcruntime140_1.dll    (Windows, x64)
engine/x64soft/BallanceMMOSimTool.exe  BUILD_ID       x87-soft engine        + x64 msvcp140, vcruntime140, vcruntime140_1
engine/render/BallanceMMOSimTool.exe   BUILD_ID       x87-soft with pictures (the Game View)   + the same x64 DLLs
engine/x86p2002/BallanceMMOSimTool.exe BUILD_ID       Windows only: the 2002 DLL backend      + x86 msvcp140, vcruntime140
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
   `runtime/engine/<flavour>/` with its `BUILD_ID`. Gate them before packaging (docs/engine.md 5, `scripts/gate_reference.py`).
2. **Programs.** A Release or RelWithDebInfo build of the core, the CLI and the GUI (`-DBTS_BUILD_GUI=ON`), as in the
   README. MSVC builds strip the source directory from the binaries (`/d1trimfile`, `/PDBALTPATH`), GCC and Clang
   with `-ffile-prefix-map`; the `.pdb` files stay in the build tree.
3. **The package.** From a clean, committed tree:

   ```sh
   python scripts/package.py --build build/x64 --engines runtime/engine --out out/pkg --zip
   ```

   - `--engines DIR` holds one folder per flavour, either as build_engine.py leaves it
     (`<flavour>/build/BallanceMMOServer/BallanceMMOSimTool[.exe]`) or flat (`<flavour>/BallanceMMOSimTool[.exe]`),
     each with `<flavour>/BUILD_ID`.
   - `--name` defaults to `BallanceTASStudio-<version>-<win-x64|linux-x64>`, the version from the top-level
     `CMakeLists.txt`. `--zip` also writes a `.zip` (Windows) or `.tar.gz` (Linux, with no user or group names).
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
- on Linux, a program's RUNPATH holds an absolute directory (a RUNPATH relative to the working directory is shown);
- any file holds a home-directory path, ASCII or UTF-16: `\Users\<name>`, `/home/<name>`, `/Users/<name>`. Other
  drive-letter paths are printed per file without failing, so the builder sees them;
- a file differs from `MANIFEST.json`, or is not listed in it.

It prints the libraries taken from the system, the package's file count and size, and the archive's size.

`MANIFEST.json` records the commit of the tree at packaging time. It does not prove that the binaries were built from
that commit: the engines' own record of what they were built from is their `BUILD_ID` (docs/engine.md 1).

## Before publishing

Open points, as THIRD_PARTY_NOTICES.md states them:

- **IVP (note 1):** the IVP source carries "All rights reserved" and no license file; its redistribution terms could
  not be determined from the tree. This must be settled by the maintainers before a binary release; until then no
  IVP-containing binary is distributed. Every engine contains IVP.
- **LGPL-2.1 (note 2):** the Bochs numerics are statically linked into every engine; a binary must be accompanied by
  the corresponding source and the means to relink. How that source is offered with a package is not settled.
- **bgfx (note 3):** what bgfx and bimg bundle was not checked file by file for the render engine.
- **Visual C++ runtime (section 5):** shipped under Microsoft's Distributable Code terms, unmodified.

Also: the package must come from a clean tree (`"dirty": false`), and the script's drive-letter notes should be
read. The engines gated on 2026-12-07 still contain the absolute path of the tree they were built in (a few source
file names and the `.pdb` path; the engine build has no prefix map), which the notes show and which is not a home
directory: build the engines from a neutral directory, or add a prefix map to the engine build, before publishing.

## Linux

Not packageable yet. The script runs there (ELF reader, `.tar.gz`), and a try on a WSL Arch build (2026-12-08) found:

- the GUI and CLI carry an absolute RUNPATH to their build directory; a package needs `$ORIGIN` (a build option);
- every binary holds `/home/<name>` paths (debug info, unstripped, no prefix map in that build);
- that build predates bundled-engine resolution and `btstudio check`; of the Linux engines found there, the x64soft
  and one render build speak protocol 1 (the core speaks 3), and one render build (`bts-render-ba5ba279-bb22fa45-linux`,
  no `BUILD_ID` file beside it) speaks 3 and gave SR01_1_14_457_264's Windows trace hash; no current Linux x64soft
  engine was found;
- the binaries need glibc 2.43/2.44 and GLIBCXX_3.4.31: a package must be built on an older base and link or ship
  libstdc++ (THIRD_PARTY_NOTICES.md section 5);
- the render engine needs the X11 / Wayland / GL libraries of a desktop session (its NEEDED entries and SDL's and
  bgfx's dlopen names) and writes its shader cache `CKBgfxCache/` beside itself on Vulkan and OpenGL
  (`Source/RenderEngine/src/CKRasterizer/CKBgfxRasterizer/CKBgfxCallback.cpp:121-136` in the Ballanced tree); in a
  folder it cannot write, the cache is skipped (by code reading, not tested).
