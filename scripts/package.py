#!/usr/bin/env python3
"""Assembles a binary package of Ballance TAS Studio (docs/packaging.md).

    python scripts/package.py --build BUILD_DIR --engines ENGINES_DIR --out OUT_DIR [--zip] [--allow-dirty]
    python scripts/package.py --build BUILD_DIR --engines ENGINES_DIR --prefix DIR [--zip] [--allow-dirty]
    python scripts/package.py --check PACKAGE_DIR        # only the checks, on an existing package folder

--out makes OUT_DIR/<name>; --prefix fills exactly DIR (what `cmake --install BUILD_DIR --prefix DIR` runs), and its
archive goes beside DIR, with <name> as the folder inside it.

BUILD_DIR/bin holds the GUI, the CLI and the core library. ENGINES_DIR holds one folder per engine flavour, either as
engine/build/build_engine.py leaves it (<flavour>/build/BallanceMMOServer/BallanceMMOSimTool[.exe] with
<flavour>/BUILD_ID) or flat (<flavour>/BallanceMMOSimTool[.exe] with <flavour>/BUILD_ID).

Only the Python standard library is used. The script never deletes anything: it builds <name>.partial and renames it
to <name> once every check has passed.
"""
import argparse
import fnmatch
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
# A package is of the host's kind: "win", "mac" or "linux". The check takes the kind of the package it checks.
KIND = {"win32": "win", "darwin": "mac"}.get(sys.platform, "linux")
WINDOWS = KIND == "win"
MACOS = KIND == "mac"
PLATFORM = {"win": "win-x64", "linux": "linux-x64",
            "mac": "mac-arm64" if platform.machine() == "arm64" else "mac-x64"}[KIND]
EXE = ".exe" if WINDOWS else ""
ENGINE_EXE = "BallanceMMOSimTool" + EXE
CORE_LIBRARY = {"win": "btstudio.dll", "mac": "libbtstudio.dylib", "linux": "libbtstudio.so"}
MACOS_FLOOR = (13, 3)   # CMAKE_OSX_DEPLOYMENT_TARGET of CMakeLists.txt and engine/build/build_engine.py


def kind_of(platform_name):
    """The kind of a package from MANIFEST.json's platform ("win-x64", "mac-arm64", "linux-x64")."""
    return {"win": "win", "mac": "mac"}.get(platform_name.split("-")[0], "linux")


def programs_of(kind):
    exe = ".exe" if kind == "win" else ""
    return [f"btstudio-gui{exe}", f"btstudio{exe}", CORE_LIBRARY[kind]]


def flavours_of(kind):
    """The engine flavours a package of this kind holds. The core finds an engine at <dir of the core
    library>/engine/<flavour>/ (docs/core.md "Engine resolution")."""
    return ["x64soft", "render"] + (["x86p2002"] if kind == "win" else [])


FLAVOURS = flavours_of(KIND)
PROGRAMS = programs_of(KIND)

# Licence texts named in THIRD_PARTY_NOTICES.md. A package has no source trees, so the texts are copied:
# licenses/<name> <- the file inside the component's tree. "engines" entries go only with a package that holds engines.
BALLANCED = "third_party/BallanceMMO/submodule/Ballanced/"
LICENSES = [
    ("SDL.txt", "third_party/SDL/LICENSE.txt"),
    ("imgui.txt", "third_party/imgui/LICENSE.txt"),
    ("implot.txt", "third_party/implot/LICENSE"),
    ("ImGuizmo.txt", "third_party/ImGuizmo/LICENSE"),
    ("imnodes.txt", "third_party/imnodes/LICENSE.md"),
    ("miniz.txt", "third_party/miniz/LICENSE"),
    ("yyjson.txt", "third_party/yyjson/LICENSE"),
    ("BallanceMMO.txt", "third_party/BallanceMMO/LICENSE"),
    ("Ballanced.txt", BALLANCED + "LICENSE"),
    ("Ballanced-CK2.txt", BALLANCED + "Source/CK2/LICENSE"),
    ("Ballanced-VxMath.txt", BALLANCED + "Source/VxMath/LICENSE"),
    ("Ballanced-RenderEngine.txt", BALLANCED + "Source/RenderEngine/LICENSE"),
    ("Ballanced-BuildingBlocks.txt", BALLANCED + "Source/BuildingBlocks/LICENSE"),
    ("Ballanced-ParameterOperations.txt", BALLANCED + "Source/Managers/ParameterOperations/LICENSE"),
    ("Ballanced-Plugins.txt", BALLANCED + "Source/Plugins/LICENSE"),
    ("libx87.txt", BALLANCED + "Source/VxMath/deps/libx87/LICENSE"),
    ("SoftFloat-3e.txt", BALLANCED + "Source/BuildingBlocks/physics_RT/ivp/third_party/softfloat/cpu/softfloat3e/COPYING.txt"),
    ("Bochs-LICENSE.txt", BALLANCED + "Source/BuildingBlocks/physics_RT/ivp/third_party/softfloat/BOCHS-LICENSE"),
    ("Bochs-COPYING-LGPL-2.1.txt", BALLANCED + "Source/BuildingBlocks/physics_RT/ivp/third_party/softfloat/BOCHS-COPYING"),
    ("Qhull.txt", BALLANCED + "Source/BuildingBlocks/3DTrans/qhull/COPYING.txt"),
    ("Ballanced-miniz.txt", BALLANCED + "Source/CK2/deps/miniz/LICENSE"),
    ("SIMDe.txt", BALLANCED + "Source/VxMath/deps/simde/COPYING"),
    ("stb.txt", BALLANCED + "Source/VxMath/deps/stb/LICENSE"),
    ("zstd.txt", "third_party/BallanceMMO/submodule/zstd/LICENSE"),
    ("bgfx-cmake.txt", BALLANCED + "Source/RenderEngine/deps/bgfx/LICENSE"),
    ("bgfx.txt", BALLANCED + "Source/RenderEngine/deps/bgfx/bgfx/LICENSE"),
    ("bx.txt", BALLANCED + "Source/RenderEngine/deps/bgfx/bx/LICENSE"),
    ("bimg.txt", BALLANCED + "Source/RenderEngine/deps/bgfx/bimg/LICENSE"),
]

# What never goes into a package: build by-products, test programs, records and every kind of game file (the user
# points the Studio at their own game copy; THIRD_PARTY_NOTICES.md section 4).
# The original game's mod (Windows): <dir of the core library>/mod/, where the core looks for it (docs/retail.md).
MOD_FILES = ["BTStudioIO.bmodp", "BTStudioIO_start.exe", "BTStudioIO_nofocus.dll", "BUILD_ID"]
# What the mod imports from the game it is loaded into: never beside it in a package.
MOD_HOST_DLLS = {"ck2.dll", "vxmath.dll", "bmlplus.dll", "vcruntime140.dll", "msvcp140.dll"}

FORBIDDEN_EXT = {".pdb", ".ilk", ".lib", ".exp", ".obj", ".o", ".a", ".dmp",
                 ".nmo", ".cmo", ".tdb", ".tas", ".bin"}
FORBIDDEN_NAMES = ["*_tests*", "bts_fake_engine*", "physics_rt.dll", "vxmath.dll", "player.exe", "ck2*.dll",
                   "resdll.dll"]

# "System" DLLs for the import check: the API-set names (api-ms-win-*, ext-ms-*: the Universal CRT and the rest of
# the API sets are part of Windows 10 and 11) and the named DLLs below. The first two lines are what the programs and
# engines import today (checked present in System32 and SysWOW64 on one Windows 11 machine); the rest are common OS
# DLLs a later import may need (assumption: every Windows 10/11 has them). A new import must be added here on purpose,
# and the VC++ runtime never counts as system: it must sit beside the binary that imports it.
WINDOWS_SYSTEM = {
    "kernel32.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "shell32.dll", "ole32.dll", "oleaut32.dll",
    "winmm.dll", "imm32.dll", "setupapi.dll", "version.dll", "dbghelp.dll", "bcrypt.dll",
    "ntdll.dll", "ws2_32.dll", "shlwapi.dll", "comdlg32.dll", "opengl32.dll", "dwmapi.dll", "uxtheme.dll", "cfgmgr32.dll",
    "hid.dll", "d3d11.dll", "dxgi.dll", "d3d12.dll", "d3dcompiler_47.dll", "userenv.dll", "crypt32.dll",
}
API_SET = re.compile(r"^(api|ext)-ms-", re.I)
VC_RUNTIME = re.compile(r"^(vcruntime|msvcp|concrt|vccorlib|vcomp|mfc)\d", re.I)

# Where the source of a published package is offered (THIRD_PARTY_NOTICES.md, section 3).
SOURCE_URL = "https://github.com/Swung0x48/BallanceTASStudio"

USER_README = """\
# Ballance TAS Studio {version}

An editor, simulator and analysis tool for *Ballance* TAS records (legacy `.tas`). It simulates a record with the
original game's logic and physics, shows every frame's state, compares records and draws route maps.

**You need your own copy of Ballance.** This package holds no game file. The Studio only reads the game folder you
point it at (the folder with `base.cmo`, `Database.tdb` and `3D Entities`).

## Start

- Start `btstudio-gui{exe}`. At the first start, and whenever something it needs is missing, the setup wizard asks
  for your game folder and checks it. You can leave it and open it again later.
- The engines come with the package (`engine/`); nothing needs to be set for them.
- Playing a record in the original game (optional, Windows) needs the mod BTStudioIO in the game folder. The mod
  comes with the package (`mod/`); the setup wizard's page "Mod installation" tells you before it installs it (one
  file, `ModLoader/Mods/BTStudioIO.bmodp`) and lists what else that folder needs (BallancePlayer, BML+).
{macos_en}- The command line is `btstudio{exe}`: `btstudio help`, and `btstudio check --probe` to test the setup.
  References: `docs/cli.md`, `docs/gui.md`. Instructions for AI agents: `skills/`.
- Settings are kept per user, not in this folder. So are the snapshots that let a record continue from where it
  was instead of being simulated from its start: the folder `snapshots` beside the settings, at most 1 GB unless
  Settings says otherwise (one compressed file per record while it is closed).

Licences: `LICENSE` (the Studio), `THIRD_PARTY_NOTICES.md` and `licenses/` (the components inside).
`MANIFEST.json` lists every file with its sha256 and the source commit.

Source: {source} at the commit `MANIFEST.json` names. That tree, with the engine source its submodule pins, is
the complete source of everything in this package; `engine/build/build_engine.py` builds the engines from it
(`THIRD_PARTY_NOTICES.md`, section 3).

# Ballance TAS Studio {version}（中文）

*Ballance* TAS 记录（legacy `.tas`）的编辑、模拟和分析工具。它用原版游戏的逻辑和物理模拟记录，显示每一帧的状态，
比较记录，画路线图。

**需要你自己的 Ballance 游戏。** 这个包里没有任何游戏文件。Studio 只读取你指定的游戏目录（含 `base.cmo`、
`Database.tdb` 和 `3D Entities` 的那个目录）。

## 开始

- 运行 `btstudio-gui{exe}`。第一次启动时，以及缺少必需的设置时，设置向导会让你选择游戏目录并检查它。
  向导可以中途关闭，之后再打开。
- 引擎随包附带（`engine/`），不需要另外设置。
- 在原版游戏中播放记录（可选，仅 Windows）需要在游戏目录里安装 BTStudioIO 模组。模组随包附带（`mod/`）；设置向导的
  “模组安装”一页会先告诉你再安装（只写入一个文件 `ModLoader/Mods/BTStudioIO.bmodp`），并列出该目录还需要什么
  （BallancePlayer、BML+）。
{macos_zh}- 命令行程序是 `btstudio{exe}`：`btstudio help`；`btstudio check --probe` 检查设置是否可用。
  参考文档：`docs/cli.md`、`docs/gui.md`。给 AI agent 的说明：`skills/`。
- 设置按用户保存，不写进这个目录。快照也是：它让记录再次打开时从上次的位置继续，而不是从头模拟，保存在设置旁边的
  `snapshots` 目录，默认最多占 1 GB，可在“设置”里修改（记录关闭时每条记录是一个压缩文件）。

许可证：`LICENSE`（Studio 本身）、`THIRD_PARTY_NOTICES.md` 和 `licenses/`（包含的第三方组件）。
`MANIFEST.json` 列出每个文件的 sha256 和源码提交。

源码：{source}，对应 `MANIFEST.json` 里的提交。这个源码树连同其子模块固定的引擎源码，就是本包全部内容的
完整源码；引擎由其中的 `engine/build/build_engine.py` 构建（见 `THIRD_PARTY_NOTICES.md` 第 3 节）。
"""


MACOS_NOTE_EN = """\
- macOS: the programs carry no developer signature from Apple. If macOS refuses to open them, run once in Terminal
  `xattr -dr com.apple.quarantine <this folder>` (the folder you unpacked). Playing in the original game is not
  available on macOS.
"""
MACOS_NOTE_ZH = """\
- macOS：程序没有 Apple 开发者签名。如果 macOS 拒绝打开，在“终端”里运行一次
  `xattr -dr com.apple.quarantine <本目录>`（解压出来的目录）。macOS 上不能在原版游戏中播放。
"""


class Fail(Exception):
    pass


# ---------------------------------------------------------------------------------------------------------------
# Binary formats (stdlib only)

def pe_info(path):
    """(machine, [imported DLL names]) of a PE file, normal and delay imports; None if it is not a PE file."""
    d = Path(path).read_bytes()
    if d[:2] != b"MZ" or len(d) < 0x40:
        return None
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        return None
    machine, nsec = struct.unpack_from("<HH", d, pe + 4)
    opt_size = struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", d, opt)[0]
    pe64 = magic == 0x20B
    image_base = struct.unpack_from("<Q" if pe64 else "<I", d, opt + (24 if pe64 else 28))[0]
    dirs = opt + (112 if pe64 else 96)
    sections = [struct.unpack_from("<IIII", d, opt + opt_size + 40 * i + 8) for i in range(nsec)]

    def off(rva):
        for vsize, va, rawsize, raw in sections:
            if va <= rva < va + max(vsize, rawsize):
                return raw + rva - va
        raise Fail(f"{path}: RVA {rva:#x} outside every section")

    def cstr(rva):
        o = off(rva)
        return d[o:d.index(b"\0", o)].decode("ascii", "replace")

    names = []
    imp_rva = struct.unpack_from("<I", d, dirs + 8 * 1)[0]
    if imp_rva:
        o = off(imp_rva)
        while True:
            desc = struct.unpack_from("<5I", d, o)
            if not any(desc):
                break
            names.append(cstr(desc[3]))
            o += 20
    delay_rva = struct.unpack_from("<I", d, dirs + 8 * 13)[0]
    if delay_rva:
        o = off(delay_rva)
        while True:
            attrs, name = struct.unpack_from("<II", d, o)
            if not attrs and not name:
                break
            names.append(cstr(name if attrs & 1 else name - image_base))  # bit 0 clear: an old VA-based entry
            o += 32
    return {0x14C: "x86", 0x8664: "x64", 0xAA64: "arm64"}.get(machine, hex(machine)), names


def elf_info(path):
    """Of a 64-bit little-endian ELF file (None if it is not one): {"needed": [NEEDED], "runpath": [every RUNPATH /
    RPATH entry, empty ones included: an empty entry means the working directory], "versions": {library: [version
    names it needs, e.g. GLIBC_2.34]}, "unstripped": [.symtab / .debug_* sections]}."""
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"\x7fELF" or d[4] != 2 or d[5] != 1:
        return None
    info = {"needed": [], "runpath": [], "versions": {}, "unstripped": []}
    phoff, = struct.unpack_from("<Q", d, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", d, 0x36)
    loads, dyn = [], None
    for i in range(phnum):
        p_type, _, p_off, p_vaddr, _, p_filesz, _, _ = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_off, p_filesz))
        elif p_type == 2:
            dyn = (p_off, p_filesz)

    # Section headers: a symbol table or debug sections mean the file was not stripped.
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x3A)
    if shoff and shnum and shstrndx < shnum:
        secs = [struct.unpack_from("<IIQQQQ", d, shoff + i * shentsize) for i in range(shnum)]
        names_off = secs[shstrndx][4]
        for name, sh_type, _, _, _, _ in secs:
            sname = d[names_off + name:d.index(b"\0", names_off + name)].decode("ascii", "replace")
            if sh_type == 2 or sname.startswith((".debug_", ".zdebug_")):
                info["unstripped"].append(sname)

    if dyn is None:
        return info
    entries = [struct.unpack_from("<qQ", d, dyn[0] + 16 * i) for i in range(dyn[1] // 16)]

    def file_off(va):
        return next(o + va - lva for lva, o, n in loads if lva <= va < lva + n)

    stroff = file_off(next(v for t, v in entries if t == 5))

    def s(v):
        return d[stroff + v:d.index(b"\0", stroff + v)].decode("utf-8", "replace")

    info["needed"] = [s(v) for t, v in entries if t == 1]
    info["runpath"] = [p for t, v in entries if t in (15, 29) for p in s(v).split(":")]
    # DT_VERNEED / DT_VERNEEDNUM: the symbol versions needed from each library (Elf64_Verneed, Elf64_Vernaux).
    verneed = next((v for t, v in entries if t == 0x6FFFFFFE), None)
    count = next((v for t, v in entries if t == 0x6FFFFFFF), 0)
    if verneed is not None:
        o = file_off(verneed)
        for _ in range(count):
            _, cnt, vn_file, vn_aux, vn_next = struct.unpack_from("<HHIII", d, o)
            names, a = [], o + vn_aux
            for _ in range(cnt):
                _, _, _, vna_name, vna_next = struct.unpack_from("<IHHII", d, a)
                names.append(s(vna_name))
                a += vna_next
            info["versions"][s(vn_file)] = names
            if not vn_next:
                break
            o += vn_next
    return info


# The newest symbol versions a Linux binary may need: the glibc of Ubuntu 22.04, the build base of scripts/linux/
# (docs/packaging.md). libstdc++ and libgcc are linked in, so no GLIBCXX or CXXABI version may be needed at all.
MACHO_MAGIC = {b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe"}   # 64-bit Mach-O, universal (fat) binary


def macho_errors(path, rel):
    """The errors of one Mach-O file of a macOS package (none for another file). Needs the host's otool and
    codesign: on another host a Mach-O file is only named. Every library is the system's (/usr/lib, /System) or
    found beside the file through @rpath / @loader_path; every LC_RPATH is relative to the file; the file runs on
    MACOS_FLOOR and has a valid signature (an arm64 Mac runs no unsigned code)."""
    with open(path, "rb") as f:
        if f.read(4) not in MACHO_MAGIC:
            return []
    if not MACOS:
        print(f"note: {rel}: a Mach-O file, checked only on macOS")
        return []

    def tool(*cmd):
        r = subprocess.run(list(cmd) + [str(path)], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr

    errors = []
    _, own = tool("otool", "-D")
    own_id = own.splitlines()[1].strip() if len(own.splitlines()) > 1 else None
    _, deps = tool("otool", "-L")
    for line in deps.splitlines()[1:]:
        lib = line.strip().split(" (compatibility")[0]
        if not lib or lib == own_id:
            continue
        if lib.startswith(("/usr/lib/", "/System/Library/")):
            continue
        if lib.startswith(("@rpath/", "@loader_path/", "@executable_path/")):
            if not (path.parent / lib.split("/", 1)[1]).is_file():
                errors.append(f"{rel} needs {lib}, which is not beside it")
        else:
            errors.append(f"{rel} needs {lib}, neither the system's nor beside it")
    _, loads = tool("otool", "-l")
    lines = loads.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == "cmd LC_RPATH":
            entry = next((l.strip().split()[1] for l in lines[i + 1:i + 4] if l.strip().startswith("path ")), "")
            if not entry.startswith(("@loader_path", "@executable_path")):
                errors.append(f"{rel}: LC_RPATH '{entry}' is not relative to the file")
        if line.strip() == "cmd LC_BUILD_VERSION":
            minos = next((l.split()[1] for l in lines[i + 1:i + 5] if l.strip().startswith("minos ")), "")
            if tuple(int(x) for x in minos.split(".") if x.isdigit()) > MACOS_FLOOR:
                errors.append(f"{rel} needs macOS {minos}, newer than {'.'.join(map(str, MACOS_FLOOR))}")
    rc, text = tool("codesign", "--verify", "--strict")
    if rc:
        errors.append(f"{rel}: no valid signature ({text.strip()[:120]})")
    return errors


GLIBC_FLOOR = (2, 35)
FORBIDDEN_VERSIONS = ("GLIBCXX", "CXXABI")


def version_key(name):
    """('GLIBC', (2, 35)) of 'GLIBC_2.35'; non-numeric parts are left out of the tuple."""
    family, _, number = name.partition("_")
    return family, tuple(int(x) for x in number.split(".") if x.isdigit())


def highest_versions(versions):
    """{family: highest version name} over every library's needed versions."""
    top = {}
    for names in versions.values():
        for n in names:
            fam, key = version_key(n)
            if fam not in top or key > version_key(top[fam])[1]:
                top[fam] = n
    return top


# ---------------------------------------------------------------------------------------------------------------
# Checks, shared by the build and by --check

USER_PATH = re.compile(r"[\\/](?:Users|home)[\\/]+([A-Za-z0-9._$-]{2,})", re.I)
GENERIC_USERS = {"public", "default", "default user", "all users", "shared"}
DRIVE_PATH = re.compile(r"(?<![A-Za-z])[A-Za-z]:[\\/][ -~]{2,}")
ASCII_RUN = re.compile(rb"[\x20-\x7e]{6,}")
WIDE_RUN = re.compile(rb"(?:[\x20-\x7e]\x00){6,}")


def strings_of(data):
    for m in ASCII_RUN.finditer(data):
        yield m.group(0).decode("latin1")
    for m in WIDE_RUN.finditer(data):
        yield m.group(0).decode("utf-16le")


def scan_paths(path):
    """(user-path hits, {drive-path prefix: count}) of one file, ASCII and UTF-16 strings."""
    users, drives = set(), {}
    for s in strings_of(Path(path).read_bytes()):
        for m in USER_PATH.finditer(s):
            if m.group(1).lower() not in GENERIC_USERS:
                users.add(m.group(0))
        for m in DRIVE_PATH.finditer(s):
            key = "\\".join(m.group(0).replace("/", "\\").split("\\")[:3])
            drives[key] = drives.get(key, 0) + 1
    return users, drives


# Build paths in a binary: an absolute path that holds this repository's root (or another root the caller names), or
# that names a source, object or debug file (__FILE__ of a build without a prefix map, a .pdb path). Allowed: the
# system's own headers and libraries (/usr/...) and the build path of the distribution's GCC that static libstdc++
# carries (/build/gcc-...). The game code's drive-letter literals ("C:\Programme\Virtools Dev 2.0\", "C:\Temp\") name
# no such file and stay notes.
POSIX_PATH = re.compile(r"(?<![A-Za-z0-9_.~+-])/[A-Za-z0-9_.+-]+(?:/[A-Za-z0-9_.+@-]+)+")
SOURCE_FILE = re.compile(r"\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx|inl|ipp|tcc|asm|s|obj|o|pdb|lib|a)(?![A-Za-z0-9_])", re.I)
POSIX_ALLOWED = ("/usr/", "/build/gcc-")


def is_binary(path):
    with open(path, "rb") as f:
        return f.read(4) in (b"\x7fELF",) or Path(path).suffix.lower() in (".exe", ".dll", ".bmodp")


def build_paths(path, roots):
    """Build paths (see above) in one binary file, ASCII and UTF-16 strings. roots: lower-case, '/'-separated
    absolute directories whose appearance always fails (this repository)."""
    hits = set()
    elf = Path(path).read_bytes()[:4] == b"\x7fELF"
    for s in strings_of(Path(path).read_bytes()):
        found = [m.group(0) for m in DRIVE_PATH.finditer(s)]
        if elf:
            found += [m.group(0) for m in POSIX_PATH.finditer(s) if not m.group(0).startswith(POSIX_ALLOWED)]
        for p in found:
            low = p.replace("\\", "/").lower()
            if any(low == r or low.startswith(r + "/") for r in roots) or SOURCE_FILE.search(p):
                hits.add(p.strip())
    return hits


def forbidden(rel):
    name = rel.rsplit("/", 1)[-1].lower()
    return Path(name).suffix in FORBIDDEN_EXT or any(fnmatch.fnmatch(name, p) for p in FORBIDDEN_NAMES)


def files_of(root):
    return sorted(p.relative_to(root).as_posix() for p in Path(root).rglob("*") if p.is_file())


def check_package(root, kind=KIND, roots=()):
    """Every check on a finished package folder. Returns the list of errors (empty when it passes). roots: absolute
    directories (besides this repository) whose appearance in a binary fails the check, e.g. the build directory."""
    root = Path(root)
    errors = []
    rels = files_of(root)
    windows = kind == "win"
    exe = ".exe" if windows else ""
    flavours = flavours_of(kind)
    for rel in rels:
        if forbidden(rel):
            errors.append(f"{rel}: a file of a forbidden kind (build by-product, test program or game file)")
        # Modes mean something only when both the package and the host are POSIX.
        if not windows and not WINDOWS and (root / rel).stat().st_mode & 0o022:
            errors.append(f"{rel}: writable by group or others (mode {(root / rel).stat().st_mode & 0o777:o})")
    needed = programs_of(kind)
    needed += [f"engine/{f}/BallanceMMOSimTool{exe}" for f in flavours] + [f"engine/{f}/BUILD_ID" for f in flavours]
    needed += ["LICENSE", "THIRD_PARTY_NOTICES.md", "README.md", "MANIFEST.json"]
    for rel in needed:
        if rel not in rels:
            errors.append(f"{rel}: missing")

    # Every import of every exe and DLL resolves beside it or to a Windows system DLL; an import found beside it must
    # be of the importer's machine (an x64 vcruntime140.dll beside the x86 engine would not load).
    system_seen = set()
    for rel in rels:
        p = root / rel
        if windows and p.suffix.lower() in (".exe", ".dll", ".bmodp"):
            info = pe_info(p)
            if info is None:
                errors.append(f"{rel}: not a PE file")
                continue
            machine, imports = info
            here = {q.name.lower(): q for q in p.parent.iterdir() if q.is_file()}
            for dll in imports:
                low = dll.lower()
                if low in here:
                    other = pe_info(here[low])
                    if other is None or other[0] != machine:
                        errors.append(f"{rel} ({machine}) imports {dll}, but the one beside it is "
                                      f"{other[0] if other else 'not a PE file'}")
                elif API_SET.match(low) or (low in WINDOWS_SYSTEM and not VC_RUNTIME.match(low)):
                    system_seen.add(low)
                elif p.suffix.lower() == ".bmodp" and low in MOD_HOST_DLLS:
                    pass  # the game's own DLLs and the runtime BML+ brings: the mod is loaded inside the game
                elif VC_RUNTIME.match(low):
                    errors.append(f"{rel} imports {dll}, a VC++ runtime DLL that is not beside it")
                else:
                    errors.append(f"{rel} imports {dll}, which is neither beside it nor a known Windows system DLL")
        elif kind == "mac":
            errors += macho_errors(p, rel)
        elif not windows:
            info = elf_info(p)
            if info is None:
                continue
            libs = info["needed"]
            if info["runpath"]:
                print(f"runpath: {rel}: " + ", ".join(f"'{r}'" for r in info["runpath"]))
            for r in info["runpath"]:
                if r.startswith("/"):
                    errors.append(f"{rel}: RUNPATH entry '{r}' is absolute; the program would look for its "
                                  f"libraries there and not beside itself (build with an $ORIGIN RUNPATH)")
                elif not r.startswith("$ORIGIN"):
                    errors.append(f"{rel}: RUNPATH entry '{r}'{' (empty)' if not r else ''} is relative to the "
                                  f"working directory: the loader would search the directory the user starts it in")
            if info["unstripped"]:
                errors.append(f"{rel}: not stripped ({', '.join(info['unstripped'][:4])})")
            top = highest_versions(info["versions"])
            if top:
                print(f"floor: {rel}: " + ", ".join(top[k] for k in sorted(top)))
            for fam, name in top.items():
                if fam in FORBIDDEN_VERSIONS:
                    errors.append(f"{rel} needs {name}: link libstdc++ and libgcc statically")
                elif fam == "GLIBC" and version_key(name)[1] > GLIBC_FLOOR:
                    errors.append(f"{rel} needs {name}, newer than the floor GLIBC_"
                                  f"{'.'.join(map(str, GLIBC_FLOOR))}: build on an older base (scripts/linux/)")
            if "libbtstudio.so" in libs and not (p.parent / "libbtstudio.so").is_file():
                errors.append(f"{rel} needs libbtstudio.so beside it")
            system_seen.update(l for l in libs if not (p.parent / l).is_file())
    if system_seen:
        print("from the system:", ", ".join(sorted(system_seen)))

    # No home directory or user name in any file, and no build path in a binary; other drive-letter paths are shown,
    # not failed.
    path_roots = [REPO.as_posix().lower().rstrip("/")] + [Path(r).as_posix().lower().rstrip("/") for r in roots]
    for rel in rels:
        users, drives = scan_paths(root / rel)
        for u in sorted(users):
            errors.append(f"{rel}: holds a home-directory path '{u}'")
        # The VC++ runtime DLLs are Microsoft's unmodified files; they name Microsoft's own .pdb build paths.
        if is_binary(root / rel) and not VC_RUNTIME.match(rel.rsplit("/", 1)[-1]):
            for b in sorted(build_paths(root / rel, path_roots)):
                errors.append(f"{rel}: holds a build path '{b[:160]}'")
        if drives:
            shown = ", ".join(f"{k} x{v}" for k, v in sorted(drives.items(), key=lambda kv: -kv[1])[:6])
            print(f"note: {rel}: drive-letter paths: {shown}")

    # The manifest names exactly the files there are, with their sizes and hashes.
    mpath = root / "MANIFEST.json"
    if mpath.is_file():
        listed = {f["path"]: f for f in json.loads(mpath.read_text(encoding="utf-8"))["files"]}
        for rel in rels:
            if rel == "MANIFEST.json":
                continue
            f = listed.pop(rel, None)
            if f is None:
                errors.append(f"{rel}: not in MANIFEST.json")
            elif f["size"] != (root / rel).stat().st_size or f["sha256"] != sha256(root / rel):
                errors.append(f"{rel}: differs from MANIFEST.json")
        for rel in listed:
            errors.append(f"{rel}: in MANIFEST.json but missing")
        # The engines' own build ids against what the manifest says the package holds.
        engines = json.loads(mpath.read_text(encoding="utf-8")).get("engines", {})
        for f in flavours:
            bid = root / "engine" / f / "BUILD_ID"
            have = (bid.read_text(encoding="utf-8").splitlines() or [""])[0].strip() if bid.is_file() else None
            if have is not None and engines.get(f) != have:
                errors.append(f"engine/{f}/BUILD_ID is '{have}', MANIFEST.json's engines say '{engines.get(f)}'")
        for f in sorted(set(engines) - set(flavours)):
            errors.append(f"MANIFEST.json's engines name '{f}', which this platform's package does not hold")
    return errors


# ---------------------------------------------------------------------------------------------------------------
# Assembly

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def project_version():
    m = re.search(r"project\(BallanceTASStudio\s+VERSION\s+([0-9.]+)", (REPO / "CMakeLists.txt").read_text())
    if not m:
        raise Fail("no VERSION in the top-level CMakeLists.txt project()")
    return m.group(1)


def git_state():
    def git(*args):
        r = subprocess.run(["git", "--no-optional-locks", "-C", str(REPO), *args], capture_output=True, text=True)
        if r.returncode:
            raise Fail(f"cannot read the git state (git {' '.join(args)}): {r.stderr.strip()}\n"
                       "If git reports 'dubious ownership', mark the repository safe with git config safe.directory.")
        return r.stdout
    return git("rev-parse", "HEAD").strip(), bool(git("status", "--porcelain").strip())


def find_engine(engines, flavour):
    base = Path(engines) / flavour
    for exe in (base / "build" / "BallanceMMOServer" / ENGINE_EXE, base / ENGINE_EXE):
        if exe.is_file():
            build_id = base / "BUILD_ID"
            if not build_id.is_file():
                raise Fail(f"engine {flavour}: {exe} has no BUILD_ID file in {base}")
            return exe, build_id
    raise Fail(f"engine {flavour}: no {ENGINE_EXE} in {base} or {base / 'build' / 'BallanceMMOServer'}")


def find_msvc_redist(arg):
    """The MSVC redist folder of one toolset version (it holds x64/ and x86/ with Microsoft.VC*.CRT)."""
    if arg:
        return Path(arg)
    if os.environ.get("VCToolsRedistDir"):  # set by vcvarsall
        return Path(os.environ["VCToolsRedistDir"])
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.is_file():
        raise Fail("cannot find the MSVC runtime: run from a VS developer prompt, or pass --msvc-redist DIR")
    r = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                       capture_output=True, text=True)
    vs = Path(r.stdout.strip().splitlines()[0]) if r.stdout.strip() else None
    version_file = vs and vs / "VC" / "Auxiliary" / "Build" / "Microsoft.VCRedistVersion.default.txt"
    if not version_file or not version_file.is_file():
        raise Fail("vswhere found no Visual Studio with the C++ tools; pass --msvc-redist DIR")
    return vs / "VC" / "Redist" / "MSVC" / version_file.read_text().strip()


def crt_dir(redist, machine):
    # <redist>/<arch>/Microsoft.VC<nnn>.CRT; never debug_nonredist or onecore, which may not be redistributed.
    found = sorted((Path(redist) / machine).glob("Microsoft.VC*.CRT"))
    if not found:
        raise Fail(f"no {machine} Microsoft.VC*.CRT folder in {redist}")
    return found[-1]


def add_runtime(folder, redist):
    """Copies into `folder` every VC++ runtime DLL its exes and DLLs import, from the import tables, recursively."""
    todo = [p for p in folder.iterdir() if p.suffix.lower() in (".exe", ".dll")]
    while todo:
        machine, imports = pe_info(todo.pop())
        crt = {p.name.lower(): p for p in crt_dir(redist, machine).iterdir()}
        for dll in imports:
            src = crt.get(dll.lower())
            if (folder / dll).exists() or src is None:
                continue  # already there, or not part of the VC++ runtime
            shutil.copy2(src, folder / src.name)
            todo.append(folder / src.name)


def copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    if not WINDOWS:
        # A checkout on a Windows drive mounted into Linux shows every file as rwxrwxrwx; the package's own modes are
        # rwxr-xr-x for ELF and Mach-O files and rw-r--r-- for the rest, whatever the source tree's.
        with open(dst, "rb") as f:
            magic = f.read(4)
        os.chmod(dst, 0o755 if magic == b"\x7fELF" or magic in MACHO_MAGIC else 0o644)


def strip_elf(path):
    """strip --strip-unneeded on one ELF file (Linux packages hold no symbol table or debug info; the unstripped
    binaries stay in the build tree for symbolizing a crash)."""
    tool = shutil.which("strip")
    if not tool:
        raise Fail("'strip' is not on PATH; install binutils (a Linux package holds only stripped ELF files)")
    r = subprocess.run([tool, "--strip-unneeded", str(path)], capture_output=True, text=True)
    if r.returncode:
        raise Fail(f"strip {path} failed: {r.stderr.strip()}")


def strip_macho(path):
    """strip -x (no local symbols; a dylib keeps the exports it needs), then an ad hoc signature again: strip changes
    the file, and an arm64 Mac runs no unsigned code. The unstripped binaries stay in the build tree."""
    for cmd in (["strip", "-x", str(path)], ["codesign", "--force", "--sign", "-", str(path)]):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            raise Fail(f"{' '.join(cmd)} failed: {r.stderr.strip()}")


def strip_binary(path):
    if MACOS:
        strip_macho(path)
    elif not WINDOWS and elf_info(path) is not None:
        strip_elf(path)


def assemble(args):
    version = project_version()
    commit, dirty = git_state()
    if dirty and not args.allow_dirty:
        raise Fail("the working tree has changes; commit them, or pass --allow-dirty for a package that is not "
                   "to be published")
    name = args.name or f"BallanceTASStudio-{version}-{PLATFORM}"
    if args.prefix:
        final = Path(args.prefix).resolve()
        stage = final.with_name(final.name + ".partial")
        if final.is_dir() and not any(final.iterdir()):
            final.rmdir()  # an empty install prefix: the finished folder takes its place
    else:
        out = Path(args.out)
        final, stage = out / name, out / (name + ".partial")
    for p in (final, stage):
        if p.exists():
            raise Fail(f"{p} exists already; choose another --out, --name or --prefix (this script deletes nothing)")
    stage.mkdir(parents=True)

    bindir = Path(args.build) / "bin"
    for prog in PROGRAMS:
        if not (bindir / prog).is_file():
            raise Fail(f"{bindir / prog} is missing; build the core, the CLI and the GUI first")
        copy(bindir / prog, stage / prog)
        strip_binary(stage / prog)
    build_ids = {}
    for flavour in FLAVOURS:
        exe, build_id = find_engine(args.engines, flavour)
        copy(exe, stage / "engine" / flavour / ENGINE_EXE)
        strip_binary(stage / "engine" / flavour / ENGINE_EXE)
        copy(build_id, stage / "engine" / flavour / "BUILD_ID")
        build_ids[flavour] = build_id.read_text().splitlines()[0].strip()
    if WINDOWS:
        redist = find_msvc_redist(args.msvc_redist)
        for folder in [stage] + [stage / "engine" / f for f in FLAVOURS]:
            add_runtime(folder, redist)

    mod_id = None
    if args.mod:
        if not WINDOWS:
            raise Fail("--mod: the original game's mod is for Windows packages")
        for part in MOD_FILES:
            if not (Path(args.mod) / part).is_file():
                raise Fail(f"--mod: {Path(args.mod) / part} is missing (mod/build/build_mod.py makes the folder)")
            copy(Path(args.mod) / part, stage / "mod" / part)
        mod_id = (Path(args.mod) / "BUILD_ID").read_text().splitlines()[0].strip()

    for rel in ("LICENSE", "THIRD_PARTY_NOTICES.md", "docs/cli.md", "docs/gui.md"):
        copy(REPO / rel, stage / rel)
    for p in sorted((REPO / "skills").rglob("*")):
        if p.is_file():
            copy(p, stage / p.relative_to(REPO))
    for dest, src in LICENSES:
        if not (REPO / src).is_file():
            raise Fail(f"licence text {src} is missing; check out the submodules (git submodule update --init "
                       f"--recursive third_party/BallanceMMO, except vcpkg and GameNetworkingSockets)")
        copy(REPO / src, stage / "licenses" / dest)
    (stage / "README.md").write_text(USER_README.format(version=version, exe=EXE, source=SOURCE_URL,
                                                        macos_en=MACOS_NOTE_EN if MACOS else "",
                                                        macos_zh=MACOS_NOTE_ZH if MACOS else ""), encoding="utf-8")

    files = [{"path": rel, "size": (stage / rel).stat().st_size, "sha256": sha256(stage / rel)}
             for rel in files_of(stage)]
    manifest = {"name": name, "version": version, "platform": PLATFORM,
                "commit": commit, "dirty": dirty, "engines": build_ids, "mod": mod_id, "files": files}
    (stage / "MANIFEST.json").write_text(json.dumps(manifest, indent=1) + "\n", encoding="utf-8")

    errors = check_package(stage, roots=[Path(args.build).resolve()] + ([Path(args.mod).resolve()] if args.mod else []) +
                           [find_engine(args.engines, f)[1].parent.resolve() for f in FLAVOURS])
    if errors:
        raise Fail("the package fails its checks (left in " + str(stage) + ", do not ship it):\n  " +
                   "\n  ".join(errors))
    stage.rename(final)
    total = sum(f["size"] for f in files)
    print(f"package {final}: {len(files) + 1} files, {total / 1048576:.1f} MB; commit {commit[:12]}"
          f"{' (dirty)' if dirty else ''}; engines {', '.join(build_ids.values())}"
          f"{'; mod ' + mod_id if mod_id else '; no mod'}")
    if args.zip:
        archive = make_archive(final, name)
        print(f"archive {archive}: {archive.stat().st_size / 1048576:.1f} MB")


def make_archive(folder, name):
    rels = files_of(folder)
    for ext in (".zip", ".tar.gz"):
        if (folder.parent / (name + ext)).exists():
            raise Fail(f"{folder.parent / (name + ext)} exists already (this script deletes nothing)")
    if WINDOWS:
        path = folder.parent / (name + ".zip")
        with zipfile.ZipFile(path, "x", zipfile.ZIP_DEFLATED) as z:
            for rel in rels:
                z.write(folder / rel, f"{name}/{rel}")
        return path
    path = folder.parent / (name + ".tar.gz")

    def anonymous(t):  # tar stores the builder's user and group names otherwise
        t.uid = t.gid = 0
        t.uname = t.gname = ""
        return t
    with tarfile.open(path, "x:gz") as t:
        for rel in rels:
            t.add(folder / rel, f"{name}/{rel}", filter=anonymous)
    return path


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", help="build directory (its bin/ holds the GUI, the CLI and the core library)")
    ap.add_argument("--engines", help="directory with one folder per engine flavour")
    ap.add_argument("--out", help="directory the package folder (and archive) goes into")
    ap.add_argument("--prefix", help="the package folder itself, in place of --out (an install prefix); it must not "
                                     "exist or be empty, and the archive goes beside it")
    ap.add_argument("--mod", help="Windows: the folder of the original game's mod as mod/build/build_mod.py leaves it "
                                  "(BTStudioIO.bmodp, BTStudioIO_start.exe, BTStudioIO_nofocus.dll, BUILD_ID)")
    ap.add_argument("--name", help="package name (default BallanceTASStudio-<version>-<platform>)")
    ap.add_argument("--zip", action="store_true", help="also write a .zip (Windows) or .tar.gz (macOS, Linux)")
    ap.add_argument("--msvc-redist", help="MSVC redist folder VC/Redist/MSVC/<version> (default: from vcvarsall's "
                                          "environment, else vswhere)")
    ap.add_argument("--allow-dirty", action="store_true", help="package a working tree with changes")
    ap.add_argument("--check", metavar="DIR", help="only run the checks on an existing package folder")
    args = ap.parse_args()
    try:
        if args.check:
            # The package's own platform (MANIFEST.json), not the host's: a Linux package checked on Windows too.
            mpath = Path(args.check) / "MANIFEST.json"
            name = json.loads(mpath.read_text(encoding="utf-8")).get("platform") if mpath.is_file() else None
            errors = check_package(args.check, kind=KIND if name is None else kind_of(name))
            if errors:
                raise Fail("the package fails its checks:\n  " + "\n  ".join(errors))
            print(f"{args.check}: every check passes")
        else:
            if not (args.build and args.engines and (args.out or args.prefix)) or (args.out and args.prefix):
                ap.error("--build, --engines and one of --out and --prefix are needed (or --check DIR)")
            assemble(args)
    except Fail as e:
        print("error:", e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
