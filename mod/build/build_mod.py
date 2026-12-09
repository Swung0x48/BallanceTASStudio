#!/usr/bin/env python3
"""Builds BTStudioIO.bmodp, the Studio's BML+ mod for retail playback (docs/retail.md, docs/retail-design.md 3.2), and
the hidden start's focus guard beside it (BTStudioIO_start.exe, BTStudioIO_nofocus.dll; docs/retail-design.md 6).

    python mod/build/build_mod.py --sdk 0314|0312 [--out DIR] [--jobs N]

Steps:
  1. Configure mod/ (32-bit MSVC, Ninja, Release only) in OUT/build under the x86 Visual Studio environment.
  2. Build; copy BTStudioIO.bmodp, BTStudioIO_start.exe and BTStudioIO_nofocus.dll to OUT and write OUT/BUILD_ID and
     OUT/RECIPE.
  3. Check the binaries: dumpbin /exports of the mod shows BMLEntry and BMLExit, dumpbin /dependents lists only
     allowed DLLs (the focus guard: system DLLs only), and no machine path is in their bytes (ASCII and UTF-16). Any
     failure fails the build.

Environment (no machine path is written into a tracked file; runtime/notes/ holds this machine's values):
  BTS_BML_SDK_0314, BTS_BML_SDK_0312   the BML+ SDK roots (the folders holding include/BML and lib/cmake/BML)
  VIRTOOLS_SDK_PATH                    the Virtools SDK 2.1 root (Include, Lib, CMake); both SDKs' BMLConfig need it
  BTS_VCVARS                           optional: vcvarsamd64_x86.bat; default: the newest Visual Studio's, found by
                                       vswhere in its standard place under %ProgramFiles(x86)%
  BTS_NINJA                            optional: ninja.exe; default: the one Visual Studio puts on PATH

Recipe (RECIPE_VERSION): Release only (RelWithDebInfo would write the .pdb path into the binary); /d1trimfile: for
mod/, OUT/build, proto/, engine/host/x86p2002/ and both SDK roots on C and C++; /PDBALTPATH:%_PDB% on the DLL link.
A build directory configured with another recipe is refused: delete OUT/build.

Build id: btsio-<sdk>-<8 hex>, the hex a sha256 over the recipe version and the files the mod is built from (mod/src,
mod/nofocus, mod/CMakeLists.txt, this script, proto/bts_proto.h, proto/bts_retail.h, engine/host/x86p2002/ivp2002.h), CRLF made
LF as in engine/build/build_engine.py. This script never writes outside OUT and never runs the engine build.
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
MOD = REPO / "mod"
# Raise whenever a flag below changes: it goes into the build id and into OUT/RECIPE.
RECIPE_VERSION = 1

# Imports the mod may have: the game's own DLLs (CK2, VxMath), the loader, the x86 VC++ runtime the BML+ release
# requires, the API sets and the system DLLs of scripts/package.py's list that the mod uses.
ALLOWED_IMPORTS = {"ck2.dll", "vxmath.dll", "bmlplus.dll", "vcruntime140.dll", "msvcp140.dll", "kernel32.dll",
                   "user32.dll", "bcrypt.dll", "advapi32.dll"}
# The focus guard links the C runtime statically: the game's loader must find nothing else when it loads the DLL.
GUARD_IMPORTS = {"kernel32.dll", "user32.dll"}
GUARD_FILES = ("BTStudioIO_start.exe", "BTStudioIO_nofocus.dll")
API_SET = re.compile(r"^(api|ext)-ms-", re.I)

# The path scan, as scripts/package.py's: printable runs of 6+ characters, ASCII and UTF-16.
ASCII_RUN = re.compile(rb"[\x20-\x7e]{6,}")
WIDE_RUN = re.compile(rb"(?:[\x20-\x7e]\x00){6,}")
DRIVE_PATH = re.compile(r"(?<![A-Za-z])[A-Za-z]:[\\/][ -~]{2,}")
USER_PATH = re.compile(r"[\\/](?:Users|home)[\\/]+([A-Za-z0-9._$-]{2,})", re.I)


def tree_hash(paths, prefix=b""):
    """engine/build/build_engine.py tree_hash, verbatim."""
    h = hashlib.sha256(prefix)
    for p in paths:
        h.update(p.relative_to(REPO).as_posix().encode())
        h.update(p.read_bytes().replace(b"\r\n", b"\n"))
    return h.hexdigest()[:8]


def hashed_files():
    files = sorted(p for p in (MOD / "src").rglob("*") if p.is_file())
    files += sorted(p for p in (MOD / "nofocus").rglob("*") if p.is_file())
    files += [MOD / "CMakeLists.txt", MOD / "build" / "build_mod.py", REPO / "proto" / "bts_proto.h",
              REPO / "proto" / "bts_retail.h", REPO / "engine" / "host" / "x86p2002" / "ivp2002.h"]
    return files


def env_dir(name):
    value = os.environ.get(name)
    if not value:
        sys.exit(f"{name} is not set (see the header of mod/build/build_mod.py)")
    p = Path(value)
    if not p.is_dir():
        sys.exit(f"{name} is not a folder")
    return p


def vcvars():
    if os.environ.get("BTS_VCVARS"):
        return Path(os.environ["BTS_VCVARS"])
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.is_file():
        sys.exit("no vswhere.exe: set BTS_VCVARS to vcvarsamd64_x86.bat")
    vs = subprocess.run([str(vswhere), "-latest", "-products", "*", "-requires",
                         "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                        capture_output=True, text=True).stdout.strip()
    bat = Path(vs) / "VC" / "Auxiliary" / "Build" / "vcvarsamd64_x86.bat"
    if not bat.is_file():
        sys.exit("vswhere found no Visual Studio with the x86 tools: set BTS_VCVARS")
    return bat


def msvc_env(bat, tmp):
    """The environment vcvars makes, read once; TMP and TEMP point into OUT."""
    out = subprocess.run(f'cmd /d /s /c ""{bat}" >nul && set"', capture_output=True, text=True)
    if out.returncode:
        sys.exit("vcvars failed")
    env = dict(line.split("=", 1) for line in out.stdout.splitlines() if "=" in line and not line.startswith("="))
    env["TMP"] = env["TEMP"] = str(tmp)
    return env


def tool(name, env):
    """A program on the vcvars PATH (CreateProcess searches the caller's PATH, not the child's)."""
    path = next((v for k, v in env.items() if k.upper() == "PATH"), None)
    found = shutil.which(name, path=path)
    if not found:
        sys.exit(f"{name} is not on the Visual Studio environment's PATH")
    return found


def run(cmd, env, cwd=None):
    print("+ " + " ".join(cmd), flush=True)
    r = subprocess.run([tool(cmd[0], env)] + cmd[1:], env=env, cwd=cwd)
    if r.returncode:
        sys.exit(f"failed ({r.returncode}): {cmd[0]}")


def strings_of(data):
    for m in ASCII_RUN.finditer(data):
        yield m.group(0).decode("latin1")
    for m in WIDE_RUN.finditer(data):
        yield m.group(0).decode("utf-16le")


def without_relocations(data):
    """The image with its .reloc section's bytes zeroed: base relocations are 16-bit offsets, which can read as text by
    chance ("T:\\:t:" once) and never hold a path. Anything that is not a PE image is returned as it is."""
    try:
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            return data
        sections, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
        out = bytearray(data)
        for k in range(sections):
            at = pe + 24 + optional + 40 * k
            if data[at:at + 8].rstrip(b"\0") == b".reloc":
                size, raw = struct.unpack_from("<II", data, at + 16)
                out[raw:raw + size] = bytes(len(out[raw:raw + size]))
        return bytes(out)
    except struct.error:
        return data


def scan_paths(binary, roots):
    """Machine paths in the binary: a drive path, a user-profile path, or one of roots (lower case, '/')."""
    hits = set()
    for s in strings_of(without_relocations(binary.read_bytes())):
        low = s.replace("\\", "/").lower()
        hits.update(m.group(0) for m in DRIVE_PATH.finditer(s))
        hits.update(m.group(0) for m in USER_PATH.finditer(s))
        hits.update(s for r in roots if r in low)
    return sorted(hits)


def check_binary(binary, env, roots, allowed=ALLOWED_IMPORTS, exports_wanted=("BMLEntry", "BMLExit")):
    problems = []
    print(binary.name + ":")
    if exports_wanted:
        exports = subprocess.run([tool("dumpbin", env), "/nologo", "/exports", str(binary)], env=env,
                                 capture_output=True, text=True).stdout
        names = set(re.findall(r"^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(\S+)", exports, re.M))
        print("exports:    " + " ".join(sorted(names)))
        for want in exports_wanted:
            if want not in names:
                problems.append("export missing: " + want)
    deps = subprocess.run([tool("dumpbin", env), "/nologo", "/dependents", str(binary)], env=env, capture_output=True,
                          text=True).stdout
    dlls = [d.strip() for d in re.findall(r"^\s+(\S+\.dll)\s*$", deps, re.M | re.I)]
    print("dependents: " + " ".join(dlls))
    for d in dlls:
        if d.lower() not in allowed and not API_SET.match(d):
            problems.append(binary.name + ": import not allowed: " + d)
    hits = scan_paths(binary, roots)
    print("path scan:  " + ("clean" if not hits else "%d hit(s)" % len(hits)))
    problems += [binary.name + ": machine path in the binary: " + h for h in hits]
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sdk", required=True, choices=["0314", "0312"])
    ap.add_argument("--out", help="output folder (default runtime/mod/<sdk>)")
    ap.add_argument("--jobs", type=int, default=8)
    a = ap.parse_args()

    out = Path(a.out).resolve() if a.out else REPO / "runtime" / "mod" / a.sdk
    sdk = env_dir("BTS_BML_SDK_" + a.sdk)
    virtools = env_dir("VIRTOOLS_SDK_PATH")
    bml_dir = sdk / "lib" / "cmake" / "BML"
    if not (bml_dir / "BMLConfig.cmake").is_file():
        sys.exit("BTS_BML_SDK_%s has no lib/cmake/BML/BMLConfig.cmake" % a.sdk)
    build = out / "build"
    tmp = out / "tmp"
    tmp.mkdir(parents=True, exist_ok=True)

    trims = [MOD, build, REPO / "proto", REPO / "engine" / "host" / "x86p2002", sdk, virtools]
    trim_flags = " ".join("/d1trimfile:%s\\" % str(p).replace("/", "\\").rstrip("\\") for p in trims)
    flags = {
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_C_FLAGS_INIT": trim_flags,
        "CMAKE_CXX_FLAGS_INIT": trim_flags,
        "CMAKE_SHARED_LINKER_FLAGS_INIT": "/PDBALTPATH:%_PDB%",
        "CMAKE_MODULE_LINKER_FLAGS_INIT": "/PDBALTPATH:%_PDB%",
    }
    # The stamp names the flags without the machine's folders, so OUT/RECIPE holds no path.
    recipe = (f"recipe {RECIPE_VERSION}\nconfig Release\n/d1trimfile: mod, build, proto, engine/host/x86p2002, "
              f"BML+ SDK, Virtools SDK (C and C++)\n/PDBALTPATH:%_PDB% (shared and module links)\n")
    stamp = build / "recipe.txt"
    if build.exists() and (not stamp.is_file() or stamp.read_text() != recipe):
        sys.exit(f"refused: {build} was configured with another recipe; delete it or choose another --out")

    build_id = "btsio-%s-%s" % (a.sdk, tree_hash(hashed_files(), f"recipe {RECIPE_VERSION}\n".encode()))
    env = msvc_env(vcvars(), tmp)
    cmake = ["cmake", "-S", str(MOD), "-B", str(build), "-G", "Ninja", f"-DBML_DIR={bml_dir.as_posix()}",
             f"-DVirtoolsSDK_DIR={(virtools / 'CMake').as_posix()}", f"-DVIRTOOLS_SDK_PATH={virtools.as_posix()}",
             f"-DBTS_MOD_BUILD_ID={build_id}"]
    cmake += [f"-D{k}={v}" for k, v in flags.items()]
    if os.environ.get("BTS_NINJA"):
        cmake.append("-DCMAKE_MAKE_PROGRAM=" + Path(os.environ["BTS_NINJA"]).as_posix())
    build.mkdir(parents=True, exist_ok=True)
    stamp.write_text(recipe)
    run(cmake, env)
    run(["cmake", "--build", str(build), "--config", "Release", "-j", str(a.jobs)], env)

    binary = build / "BTStudioIO.bmodp"
    shutil.copy2(binary, out / "BTStudioIO.bmodp")
    for name in GUARD_FILES:
        shutil.copy2(build / name, out / name)
    (out / "BUILD_ID").write_text(build_id + "\n")
    (out / "RECIPE").write_text(recipe)
    roots = sorted({str(p).replace("\\", "/").lower() for p in
                    (REPO, build, sdk, virtools, Path.home())})
    problems = check_binary(out / "BTStudioIO.bmodp", env, roots)
    for name in GUARD_FILES:
        problems += check_binary(out / name, env, roots, GUARD_IMPORTS, ())
    print("build id:   " + build_id)
    print("output:     " + str(out / "BTStudioIO.bmodp"))
    if problems:
        for p in problems:
            print("FAIL " + p)
        return 1
    print("MOD-BUILD-OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
