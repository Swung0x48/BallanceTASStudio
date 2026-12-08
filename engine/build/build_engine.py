#!/usr/bin/env python3
"""Build a Studio engine from the pinned BallanceMMO tree (third_party/BallanceMMO), without touching that tree.

    python engine/build/build_engine.py --flavour x64soft [--plain] [--out DIR] [--jobs N]

Steps:
  1. Export the submodule and its nested submodules at their checked-out commits with `git archive`
     (core.autocrlf=false, so the sources are the repositories' own LF bytes) into OUT/src. Submodules that
     are not checked out (vcpkg, GameNetworkingSockets) are left out and listed in OUT/commits.txt.
  2. Unless --plain: apply engine/patches/common/*.diff and engine/patches/<flavour>/*.diff in name order,
     then copy engine/host/*, engine/host/<flavour>/* and proto/bts_proto.h into OUT/src/BallanceMMOServer/sim/.
  3. Configure and build BallanceMMOSimTool with the sim-only, x87 SOFT recipe in OUT/build.

--plain builds SimTool exactly as pinned. It is the reference that the Studio host is compared against.

Flavours:
  x64soft   Windows x64 / macOS / Linux, x87-soft source physics
  x86p2002  Windows x86, source physics plus the original 2002 physics_RT.dll host
  render    x64soft plus the bgfx rasterizer drawing into a hidden window (render spike, docs/render-spike.md)

Environment (Windows only; nothing machine-specific is kept in this file):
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
FLAVOURS = {"x64soft": "x64", "x86p2002": "x86", "render": "x64"}
FLAVOUR_CMAKE = {"render": ["-DBMMO_SIM_RENDER=ON"]}   # the option engine/patches/render adds


def git(repo: Path, *args: str) -> bytes:
    return subprocess.run(["git", "-c", "core.autocrlf=false", "-C", str(repo), *args],
                          check=True, capture_output=True).stdout


def export_tree(repo: Path, commit: str, dest: Path, prefix: str, log: list[str]) -> None:
    """git archive of repo at commit into dest/prefix, then every checked-out submodule, recursively."""
    data = git(repo, "archive", "--format=tar", commit)
    with tarfile.open(fileobj=io.BytesIO(data)) as tar:
        members = [m for m in tar.getmembers() if not (m.issym() or m.islnk())]   # test-tree symlinks only
        tar.extractall(dest / prefix if prefix else dest, members=members, filter="data")
    log.append(f"{prefix or '.'} {commit}")
    for line in git(repo, "ls-tree", "-r", commit).decode().splitlines():
        meta, path = line.split("\t", 1)
        mode, kind, sub = meta.split()
        if kind != "commit":
            continue
        sub_repo = repo / path
        child = f"{prefix}/{path}" if prefix else path
        if (sub_repo / ".git").exists():
            export_tree(sub_repo, sub, dest, child, log)
        else:
            log.append(f"{child} {sub} NOT-CHECKED-OUT (left out)")


def patch_list(flavour: str) -> list[Path]:
    patches = sorted((REPO / "engine" / "patches" / "common").glob("*.diff"))
    patches += sorted((REPO / "engine" / "patches" / flavour).glob("*.diff"))
    return patches


def tree_hash(paths: list[Path]) -> str:
    h = hashlib.sha256()
    for p in paths:
        h.update(p.relative_to(REPO).as_posix().encode())
        h.update(p.read_bytes().replace(b"\r\n", b"\n"))
    return h.hexdigest()[:8]


def env_path(name: str, default: str | None = None) -> str:
    value = os.environ.get(name, default)
    if not value:
        sys.exit(f"{name} is not set (see the header of build_engine.py)")
    return value.replace("\\", "/")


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
    patches = [] if a.plain else patch_list(a.flavour)
    bmmo_commit = git(BMMO, "rev-parse", "HEAD").decode().strip()
    build_id = f"bts-{a.flavour}{'-plain' if a.plain else ''}-{bmmo_commit[:8]}-{tree_hash(patches + host_files)}"

    # The patches OUT/src was made with, so that --reuse-src cannot stamp an id naming patches it does not contain
    # (the host files and the proto header are copied on every build).
    patch_stamp = out / "src_patches.txt"
    patch_hash = tree_hash(patches) if patches else "none"
    if a.reuse_src and src.exists():
        made_with = patch_stamp.read_text().strip() if patch_stamp.exists() else "unknown"
        if made_with != patch_hash:
            print(f"--reuse-src refused: OUT/src was made with patches {made_with}, the tree has {patch_hash}")
            return 5
    else:
        if src.exists():
            shutil.rmtree(src)
        log: list[str] = []
        export_tree(BMMO, bmmo_commit, src, "", log)
        (out / "commits.txt").write_text("\n".join(log) + "\n")
        for p in patches:
            print(f"applying {p.relative_to(REPO).as_posix()}")
            # OUT is usually inside this repository: without the ceiling git would find it and silently skip
            # every path of the patch (they are not this repository's).
            env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(src.parent))
            subprocess.run(["git", "apply", "-p1", "--whitespace=nowarn", str(p)], cwd=src, check=True, env=env)
        patch_stamp.write_text(patch_hash + "\n")
    for f in host_files:
        shutil.copy2(f, src / "BallanceMMOServer" / "sim" / f.name)

    cmake = os.environ.get("BTS_CMAKE", "cmake")
    cfg = [cmake, "-S", str(src), "-B", str(build), "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={a.config}",
           f"-DFETCHCONTENT_SOURCE_DIR_BMMO_SDL3={SDL.as_posix()}", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
           "-DBUILD_CLIENT=OFF", "-DBUILD_SERVER=ON", "-DBMMO_BUILD_SIM=ON", "-DBMMO_BUILD_SIM_ONLY=ON",
           "-DBMMO_BUILD_PHYSICS_RT=OFF", "-DBMMO_PHYSICS_PORTABLE_MATH=ON", "-DBMMO_PHYSICS_FP_STRICT=ON",
           "-DBMMO_PHYSICS_X87=SOFT", f"-DBMMO_BUILD_ID={build_id}"]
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
        vcpkg = env_path("BTS_VCPKG_ROOT")
        installed = env_path(f"BTS_VCPKG_INSTALLED_{arch.upper()}")
        cfg += [f"-DCMAKE_TOOLCHAIN_FILE={vcpkg}/scripts/buildsystems/vcpkg.cmake",
                f"-DVCPKG_TARGET_TRIPLET={arch}-windows", f"-DVCPKG_INSTALLED_DIR={installed}",
                "-DVCPKG_MANIFEST_INSTALL=OFF"]
        vcvars = env_path("BTS_VCVARSALL", r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat")
        vc_arch = "x64" if arch == "x64" else "amd64_x86"
        q = lambda args: " ".join(f'"{x}"' if " " in x or "(" in x else x for x in args)
        bat = out / "build_steps.bat"
        bat.write_text("\r\n".join([
            "@echo off",
            f'call "{vcvars}" {vc_arch} >nul || exit /b 4',
            "set VSLANG=1033",
            f'{q(cfg)} > "{out / "configure.log"}" 2>&1 || exit /b 3',
            f'{q(bld)} > "{out / "build.log"}" 2>&1 || exit /b 2',
        ]) + "\r\n", encoding="ascii")
        rc = subprocess.run(["cmd", "/c", str(bat)]).returncode
    else:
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
