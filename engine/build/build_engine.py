#!/usr/bin/env python3
"""Build a Studio engine from the pinned BallanceMMO tree (third_party/BallanceMMO), without touching that tree.

    python engine/build/build_engine.py --flavour x64soft [--plain] [--out DIR] [--jobs N]

Steps:
  1. Export the submodule and its nested submodules at their checked-out commits with `git archive`
     (core.autocrlf=false, so the sources are the repositories' own LF bytes) into OUT/src. Submodules that
     are not checked out (vcpkg, GameNetworkingSockets) are left out and listed in OUT/commits.txt.
     Unless --plain, the commits are those of inputs.txt beside this file, a copy of reCK2's sdk/inputs.txt. Each is taken
     out of the first clone that holds it: third_party/<name> (BallanceMMO-x87 for BallanceMMO), the submodule within the
     clone above it, the one within BallanceMMO-x87, the one within BallanceMMO.
     Unless --plain, export reCK2 (third_party/reCK2, a clone of the public repository) at RECK2_COMMIT into
     OUT/src/reck2: the engine compiles its block kernels and its lean code (hosts/lean).
  2. Unless --plain: apply engine/patches/common/*.diff and engine/patches/<flavour>/*.diff in name order,
     then copy engine/host/*, engine/host/<flavour>/* and proto/bts_proto.h into OUT/src/BallanceMMOServer/sim/.
  3. Configure and build BallanceMMOSimTool with the sim-only, x87 SOFT recipe in OUT/build. SDL is compiled in place
     from third_party/SDL (it is not exported), except on macOS: there SDL 3.2 cannot link without video (the dummy
     tray leaves macOS to the Cocoa tray, which is compiled only with video), so third_party/SDL is exported into
     OUT/sdl and engine/patches/sdl-macos/*.diff are applied to it.

--plain builds SimTool exactly as pinned. It is the reference that the Studio host is compared against.

Recipe (RECIPE_VERSION; docs/engine.md 1). The engine holds no path of the build machine:
  MSVC        /d1trimfile:<OUT>\\src\\ /d1trimfile:<OUT>\\build\\ /d1trimfile:<REPO>\\third_party\\ on C and C++,
              /PDBALTPATH:%_PDB% on the link (the exe names its .pdb by file name only)
  other       -ffile-prefix-map=<REPO>=. -ffile-prefix-map=<OUT>=. on C and C++, -DCMAKE_SKIP_RPATH=ON (the pinned
              recipe's RUNPATH ':$ORIGIN:lib:../lib' would search the working directory first)
  Linux       also -static-libstdc++ -static-libgcc on the link (no GLIBCXX / CXXABI need)
  macOS       the maps in the configuration's C and C++ flags too (bgfx replaces CMAKE_CXX_FLAGS on Apple), and
              CMAKE_OSX_DEPLOYMENT_TARGET 13.3 (otherwise the build machine's own version)
The flags go in through CMAKE_<LANG>_FLAGS_INIT / CMAKE_EXE_LINKER_FLAGS_INIT, so CMake's own defaults stay. They are
read only at the first configure of a build directory, so OUT/recipe.txt records the recipe OUT/build was configured
with, and a run whose recipe differs (or an OUT/build without the stamp) is refused with exit 6: delete OUT/build or
choose another --out.

Build id: bts-<flavour>[-plain]-<BallanceMMO commit, 8 hex>-<hash, 8 hex>. The hash covers RECIPE_VERSION, the commit
of third_party/SDL, those of inputs.txt, RECK2_COMMIT, the patches, the host files and proto/bts_proto.h (and on macOS the SDL patches). It does not cover
the compiler, the vcpkg packages, the environment or the platform: the same tree gives the same id on Windows and Linux.

Linux needs GCC 13 or newer (GCC 11 refuses BallanceMMO's -fexcess-precision=standard for C++) and CMake 3.24 or newer;
scripts/linux/ holds the container recipe.

Flavours:
  x64soft   Windows x64 / macOS / Linux, x87-soft source physics
  x86p2002  Windows x86, source physics plus the original 2002 physics_RT.dll host
  render    x64soft plus the bgfx rasterizer drawing into a hidden window (render spike, docs/render-spike.md)

Environment (Windows only; nothing machine-specific is kept in this file; no BTS_* variable is needed on Linux):
  BTS_VCVARSALL     vcvarsall.bat (default: the standard Visual Studio 18 Community path)
  BTS_VCPKG_ROOT    a vcpkg tree; only its scripts/buildsystems/vcpkg.cmake is read
  BTS_VCPKG_INSTALLED_X64 / BTS_VCPKG_INSTALLED_X86
                    directories holding <triplet>/ with the packages the BallanceMMO CMake finds
                    (Protobuf, GameNetworkingSockets). Read only: manifest install is off.
  BTS_GTEST_DIR, BTS_YAMLCPP_DIR
                    googletest and yaml-cpp source trees for FetchContent (read only)
  BTS_CMAKE, BTS_NINJA   default: from PATH
"""
from __future__ import annotations

import argparse
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
BMMO = REPO / "third_party" / "BallanceMMO"
SDL = REPO / "third_party" / "SDL"
BMMO_X87 = REPO / "third_party" / "BallanceMMO-x87"
BMMO_HAS = {"0002-tt-extra-x87.diff"}   # patches of common/ whose change our BallanceMMO holds
INPUTS = {place: (name, commit) for name, _, commit, place in (line.split() for line in Path(__file__).with_name(
    "inputs.txt").read_text(encoding="utf-8").splitlines() if not line.startswith("#"))}
RECK2 = REPO / "third_party" / "reCK2"
RECK2_COMMIT = "0c183291bfadec7c0d1301e046632a4dbd7f26f6"   # its src/blocks, src/lean and hosts/lean are compiled
MACOS = sys.platform == "darwin"
FLAVOURS = {"x64soft": "x64", "x86p2002": "x86", "render": "x64"}
FLAVOUR_CMAKE = {"render": ["-DBMMO_SIM_RENDER=ON"]}   # the option engine/patches/render adds
# The build recipe beyond the patches and host files (the path trims, no RUNPATH, static libstdc++ on Linux). Raise it
# whenever the flags below change: it goes into the build id and into OUT/recipe.txt. 1 was the recipe without trims.
RECIPE_VERSION = 2


def git(repo: Path, *args: str) -> bytes:
    return subprocess.run(["git", "-c", "core.autocrlf=false", "-C", str(repo), *args],
                          check=True, capture_output=True).stdout


def holds(clone: Path, commit: str) -> bool:
    return (clone / ".git").exists() and not subprocess.run(["git", "-C", str(clone), "cat-file", "-e", commit + "^{commit}"],
                                                            stderr=subprocess.DEVNULL).returncode


def export_tree(repo: Path, commit: str, dest: Path, prefix: str, log: list[str], inputs: dict = {}) -> None:
    """git archive of repo at commit into dest/prefix, then every checked-out submodule, recursively; one at a place of
    inputs at the commit named there."""
    data = git(repo, "archive", "--format=tar", commit)
    with tarfile.open(fileobj=io.BytesIO(data)) as tar:
        members = [m for m in tar.getmembers() if not (m.issym() or m.islnk())]   # test-tree symlinks only
        # The "data" filter where tarfile has it (Python 3.12, and the security releases of 3.8-3.11); macOS's own
        # Python 3.9 has none, and the archive is git's own export of a pinned commit.
        safe = {"filter": "data"} if hasattr(tarfile, "data_filter") else {}
        tar.extractall(dest / prefix if prefix else dest, members=members, **safe)
    log.append(f"{prefix or '.'} {commit}")
    for line in git(repo, "ls-tree", "-r", commit).decode().splitlines():
        meta, path = line.split("\t", 1)
        mode, kind, sub = meta.split()
        if kind != "commit":
            continue
        child = f"{prefix}/{path}" if prefix else path
        name, sub = inputs.get(child, (child, sub))
        clones = [c for c in (REPO / "third_party" / name, repo / path, BMMO_X87 / child, BMMO / child)
                  if (c / ".git").exists()]
        if name == "HostPhysics":
            clones = [BMMO_X87 / prefix, BMMO / prefix]
        if sub_repo := next((c for c in clones if holds(c, sub)), None):
            if name == "HostPhysics":
                sub += ":physics_RT"
            export_tree(sub_repo, sub, dest, child, log, inputs)
        elif clones or child in inputs:
            sys.exit(f"{name}: no clone in third_party holds {sub}")
        else:
            log.append(f"{child} {sub} NOT-CHECKED-OUT (left out)")


def patch_list(flavour: str) -> list[Path]:
    patches = sorted(p for p in (REPO / "engine" / "patches" / "common").glob("*.diff") if p.name not in BMMO_HAS)
    patches += sorted((REPO / "engine" / "patches" / flavour).glob("*.diff"))
    return patches


def tree_hash(paths: list[Path], prefix: bytes = b"") -> str:
    h = hashlib.sha256(prefix)
    for p in paths:
        h.update(p.relative_to(REPO).as_posix().encode())
        h.update(p.read_bytes().replace(b"\r\n", b"\n"))
    return h.hexdigest()[:8]


def env_path(name: str, default: str | None = None) -> str:
    value = os.environ.get(name, default)
    if not value:
        sys.exit(f"{name} is not set (see the header of build_engine.py)")
    return value.replace("\\", "/")


def recipe_flags(out: Path, config: str) -> dict[str, str]:
    """The *_FLAGS_INIT values and extra cache options of the recipe, for this platform, output directory and
    configuration."""
    if os.name == "nt":
        trims = " ".join(f"/d1trimfile:{d}\\" for d in (out / "src", out / "build", REPO / "third_party"))
        return {"CMAKE_C_FLAGS_INIT": trims, "CMAKE_CXX_FLAGS_INIT": trims,
                "CMAKE_EXE_LINKER_FLAGS_INIT": "/PDBALTPATH:%_PDB%"}
    # GCC and Clang: the last matching map wins, so OUT (often inside the repository) comes after the repository.
    maps = f"-ffile-prefix-map={REPO.as_posix()}=. -ffile-prefix-map={out.as_posix()}=."
    flags = {"CMAKE_C_FLAGS_INIT": maps, "CMAKE_CXX_FLAGS_INIT": maps, "CMAKE_SKIP_RPATH": "ON"}
    if sys.platform.startswith("linux"):
        flags["CMAKE_EXE_LINKER_FLAGS_INIT"] = "-static-libstdc++ -static-libgcc"
    if MACOS:
        # bgfx's CMake replaces CMAKE_CXX_FLAGS with "-ObjC++" on Apple (the render flavour), so the maps go into the
        # configuration's flags too, which it keeps.
        flags[f"CMAKE_C_FLAGS_{config.upper()}_INIT"] = flags[f"CMAKE_CXX_FLAGS_{config.upper()}_INIT"] = maps
        flags["CMAKE_OSX_DEPLOYMENT_TARGET"] = "13.3"   # the Studio's own oldest macOS (CMakeLists.txt)
    return flags


def bat_line(args: list[str]) -> str:
    """One command line for cmd: quoted by the C runtime's rules (a trailing backslash before a closing quote is
    doubled), and % doubled so cmd passes %_PDB% through to link.exe unexpanded."""
    return subprocess.list2cmdline(args).replace("%", "%%")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--flavour", choices=sorted(FLAVOURS), required=True)
    ap.add_argument("--plain", action="store_true", help="build SimTool as pinned: no patches, no host")
    ap.add_argument("--out", type=Path, help="default: runtime/engine/<flavour>[-plain]")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    ap.add_argument("--config", default="RelWithDebInfo")
    ap.add_argument("--reuse-src", action="store_true",
                    help="keep OUT/src if it exists (incremental rebuild of host edits); refused when the patches changed")
    a = ap.parse_args()

    arch = FLAVOURS[a.flavour]
    out = (a.out or REPO / "runtime" / "engine" / (a.flavour + ("-plain" if a.plain else ""))).resolve()
    src, build = out / "src", out / "build"
    out.mkdir(parents=True, exist_ok=True)

    # engine/host/* is every flavour's; engine/host/<flavour>/* only that flavour's (its patches compile it)
    host_files = [] if a.plain else sorted(p for d in ("", a.flavour) for p in (REPO / "engine" / "host" / d).glob("*")
                                           if p.is_file())
    if not a.plain:
        host_files.append(REPO / "proto" / "bts_proto.h")   # the host speaks the frozen contract
        host_files.append(REPO / "proto" / "bts_snapshot.h")   # and its snapshot messages
        host_files.append(REPO / "proto" / "bts_view_ghosts.h")   # and the Game View's ghost balls
        if a.flavour == "render":   # the render engine alone picks and watches bodies (the others' ids stay)
            host_files.append(REPO / "proto" / "bts_view_probe.h")
            host_files.append(REPO / "proto" / "bts_view_script.h")   # and looks into the scripts
    patches = [] if a.plain else patch_list(a.flavour)
    sdl_patches = sorted((REPO / "engine" / "patches" / "sdl-macos").glob("*.diff")) if MACOS else []
    ours = "".join(f"{name} {commit}\n" for name, commit in INPUTS.values())
    bmmo, bmmo_commit = (BMMO, git(BMMO, "rev-parse", "HEAD").decode().strip()) if a.plain else (BMMO_X87, INPUTS["."][1])
    try:
        sdl_commit = git(SDL, "rev-parse", "HEAD").decode().strip()
    except subprocess.CalledProcessError:
        sys.exit(f"cannot read the commit of {SDL} (git submodule update --init third_party/SDL)")
    # The recipe and SDL go into the last field: core/src/view.cpp commit_of() reads the field before it.
    id_prefix = f"recipe {RECIPE_VERSION}\nsdl {sdl_commit}\n".encode()
    if not a.plain:
        id_prefix += f"{ours}reck2 {RECK2_COMMIT}\n".encode()
    build_id = (f"bts-{a.flavour}{'-plain' if a.plain else ''}-{bmmo_commit[:8]}-"
                f"{tree_hash(patches + host_files + sdl_patches, id_prefix)}")

    # Flags given as *_FLAGS_INIT apply only at the first configure of OUT/build: a build directory made by another
    # recipe (or by one before the stamp existed) would silently keep its old flags, so it is refused.
    flags = recipe_flags(out, a.config)
    recipe = f"recipe {RECIPE_VERSION}\n" + "".join(f"{k}={v}\n" for k, v in sorted(flags.items()))
    recipe_stamp = out / "recipe.txt"
    if (build / "CMakeCache.txt").exists():
        made_with = recipe_stamp.read_text() if recipe_stamp.exists() else "(no recipe.txt)\n"
        if made_with != recipe:
            print(f"refused: {build} was configured with another recipe.\n--- OUT/recipe.txt\n{made_with}"
                  f"--- this run\n{recipe}Delete {build} or choose another --out.")
            print("RECIPE-CHANGED")
            return 6

    # The patches OUT/src was made with, so that --reuse-src cannot stamp an id naming patches it does not contain
    # (the host files and the proto header are copied on every build).
    patch_stamp = out / "src_patches.txt"
    patch_hash = tree_hash(patches, ours.encode()) if patches else "none"
    if a.reuse_src and src.exists():
        made_with = patch_stamp.read_text().strip() if patch_stamp.exists() else "unknown"
        if made_with != patch_hash:
            print(f"--reuse-src refused: OUT/src was made with patches {made_with}, the tree has {patch_hash}")
            return 5
    else:
        if src.exists():
            shutil.rmtree(src)
        log: list[str] = []
        export_tree(bmmo, bmmo_commit, src, "", log, {} if a.plain else INPUTS)
        (out / "commits.txt").write_text("\n".join(log) + "\n")
        for p in patches:
            print(f"applying {p.relative_to(REPO).as_posix()}")
            # OUT is usually inside this repository: without the ceiling git would find it and silently skip
            # every path of the patch (they are not this repository's).
            env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(src.parent))
            subprocess.run(["git", "apply", "-p1", "--whitespace=nowarn", str(p)], cwd=src, check=True, env=env)
        patch_stamp.write_text(patch_hash + "\n")
    if not a.plain:   # on every build, as the host files
        if (src / "reck2").exists():
            shutil.rmtree(src / "reck2")
        export_tree(RECK2, RECK2_COMMIT, src, "reck2", [])
    for f in host_files:
        shutil.copy2(f, src / "BallanceMMOServer" / "sim" / f.name)
    sdl_dir = SDL
    if sdl_patches:
        sdl_dir = out / "sdl"
        if sdl_dir.exists():
            shutil.rmtree(sdl_dir)
        export_tree(SDL, sdl_commit, sdl_dir, "", [])
        for p in sdl_patches:
            print(f"applying {p.relative_to(REPO).as_posix()}")
            env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(sdl_dir.parent))
            subprocess.run(["git", "apply", "-p1", "--whitespace=nowarn", str(p)], cwd=sdl_dir, check=True, env=env)

    cmake = os.environ.get("BTS_CMAKE", "cmake")
    cfg = [cmake, "-S", str(src), "-B", str(build), "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={a.config}",
           f"-DFETCHCONTENT_SOURCE_DIR_BMMO_SDL3={sdl_dir.as_posix()}", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
           "-DBUILD_CLIENT=OFF", "-DBUILD_SERVER=ON", "-DBMMO_BUILD_SIM=ON", "-DBMMO_BUILD_SIM_ONLY=ON",
           "-DBMMO_BUILD_PHYSICS_RT=OFF", "-DBMMO_PHYSICS_PORTABLE_MATH=ON", "-DBMMO_PHYSICS_FP_STRICT=ON",
           "-DBMMO_PHYSICS_X87=SOFT", f"-DBMMO_BUILD_ID={build_id}"]
    cfg += [f"-D{k}={v}" for k, v in sorted(flags.items())]
    if not a.plain:
        cfg += FLAVOUR_CMAKE.get(a.flavour, [])
    if "BTS_NINJA" in os.environ:
        cfg.append(f"-DCMAKE_MAKE_PROGRAM={env_path('BTS_NINJA')}")
    if os.environ.get("BTS_GTEST_DIR"):
        cfg.append(f"-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST={env_path('BTS_GTEST_DIR')}")
    if os.environ.get("BTS_YAMLCPP_DIR"):
        cfg.append(f"-DFETCHCONTENT_SOURCE_DIR_YAML-CPP={env_path('BTS_YAMLCPP_DIR')}")
    bld = [cmake, "--build", str(build), "--target", "BallanceMMOSimTool", "--", "-j", str(a.jobs)]

    if os.name == "nt":
        # CMake's own is /INCREMENTAL, whose jump table slows the scripts by a tenth; a full link takes half a second more.
        # Given at every configure, not once as the recipe, so a build directory made before goes on being used.
        cfg.append("-DCMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO=/debug /INCREMENTAL:NO")
        vcpkg = env_path("BTS_VCPKG_ROOT")
        installed = env_path(f"BTS_VCPKG_INSTALLED_{arch.upper()}")
        cfg += [f"-DCMAKE_TOOLCHAIN_FILE={vcpkg}/scripts/buildsystems/vcpkg.cmake",
                f"-DVCPKG_TARGET_TRIPLET={arch}-windows", f"-DVCPKG_INSTALLED_DIR={installed}",
                "-DVCPKG_MANIFEST_INSTALL=OFF"]
        vcvars = env_path("BTS_VCVARSALL", r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat")
        vc_arch = "x64" if arch == "x64" else "amd64_x86"
        bat = out / "build_steps.bat"
        bat.write_text("\r\n".join([
            "@echo off",
            f'call "{vcvars}" {vc_arch} >nul || exit /b 4',
            "set VSLANG=1033",
            f'{bat_line(cfg)} > "{out / "configure.log"}" 2>&1 || exit /b 3',
            f'{bat_line(bld)} > "{out / "build.log"}" 2>&1 || exit /b 2',
        ]) + "\r\n", encoding="ascii")
        recipe_stamp.write_text(recipe)
        rc = subprocess.run(["cmd", "/c", str(bat)]).returncode
    else:
        recipe_stamp.write_text(recipe)
        with open(out / "configure.log", "w") as log_file:
            rc = subprocess.run(cfg, stdout=log_file, stderr=subprocess.STDOUT).returncode and 3
        if rc == 0:
            with open(out / "build.log", "w") as log_file:
                rc = subprocess.run(bld, stdout=log_file, stderr=subprocess.STDOUT).returncode and 2

    if rc == 4:
        print(f"vcvarsall failed: {vcvars} {vc_arch} (set BTS_VCVARSALL)")
        print("VCVARS-FAILED")
        return 4
    if rc == 3:
        print((out / "configure.log").read_text(errors="replace")[-4000:])
        print("CONFIGURE-FAILED")
        return 3
    if rc != 0:
        log_path = out / "build.log"
        text = log_path.read_text(errors="replace").splitlines() if log_path.exists() else [f"no {log_path}"]
        print("\n".join(l for l in text if "error" in l.lower() or "FAILED" in l)[:6000])
        print(f"BUILD-FAILED ({rc})")
        return rc
    exe = build / "BallanceMMOServer" / ("BallanceMMOSimTool.exe" if os.name == "nt" else "BallanceMMOSimTool")
    (out / "BUILD_ID").write_text(build_id + "\n")
    print(f"BUILD-OK {build_id} {exe}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
