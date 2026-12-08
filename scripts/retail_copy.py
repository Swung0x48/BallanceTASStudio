#!/usr/bin/env python3
"""Makes a development copy of the game for retail playback (docs/retail-design.md 3.3, docs/retail.md).

    python scripts/retail_copy.py --from GAME --out DIR [--bml-runtime DIR] [--mod FILE] [--dry-run]
    python scripts/retail_copy.py --install COPY --mod FILE [--dry-run]

GAME is read only. Everything is copied to DIR except the logs and state of earlier runs (EXCLUDED below), which
would look like new ones in the copy. Then only the copy changes:
  1. BallrainIO.bmodp is left out: it would also drive the input, under another environment contract.
  2. --bml-runtime DIR (an extracted BML+ release, checked against its SHA256SUMS.txt by the caller): its
     BuildingBlocks/BMLPlus.dll, BuildingBlocks/AngelScript.dll and ModLoader/Fonts/* replace the source's. The
     release's optional mods and Bin/Updater.exe are not installed. Without it the copy keeps the source's loader.
  3. --mod FILE: installed as ModLoader/Mods/BTStudioIO.bmodp (its BUILD_ID file, if beside it, is recorded).
  4. DIR.copy.json, beside the copy and not inside it, describes the copy: source, loader version and hash, mod
     build id, what was left out. It holds no machine path (the source is named relative to the repository).

Refused: an --out inside --from or inside the repository's runtime/game, an --out that exists and is not empty, and a
--from whose Bin/Player.exe is running (matched by its full path; nothing is stopped). --dry-run prints the plan and
writes nothing. The copy is written to DIR.partial and renamed to DIR at the end, so a broken run never leaves
something that looks like a copy. Those are the only paths written: DIR.partial (then DIR) and DIR.copy.json, both
beside DIR in its parent folder. Links (symbolic links, junctions) in GAME are not followed: they are listed as left
out, so no file from outside GAME reaches the copy.

--install COPY puts a new mod build into a copy this script made (COPY.copy.json beside it): it writes only
ModLoader/Mods/BTStudioIO.bmodp and the sidecar's "mod" entry, the one change the Studio itself makes to a copy
(docs/retail-design.md 2, "Copy changes"). Refused: a COPY inside runtime/game, one without its sidecar, and one whose
Player.exe is running.
"""
import argparse
import ctypes
import fnmatch
import hashlib
import json
import os
import shutil
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PROTECTED = REPO / "runtime" / "game"   # the headless engines' game files: never a copy, never written

# Logs and state of earlier runs (design 3.3). Patterns are relative to the game root, '/' separated; a pattern
# ending in '/' is a whole folder.
EXCLUDED = [
    "Bin/crash-*.dmp", "Bin/Player.log", "Bin/AngelScript.log", "Bin/probe/",
    "ModLoader/ModLoader.log", "ModLoader/CommandBar.history", "ModLoader/ImGui.ini", "ModLoader/Trails/",
    "Bin/splash.bmp.off",
]
LEFT_OUT_MODS = ["ModLoader/Mods/BallrainIO.bmodp"]
RUNTIME_FILES = ["BuildingBlocks/BMLPlus.dll", "BuildingBlocks/AngelScript.dll"]
RUNTIME_DIRS = ["ModLoader/Fonts"]
MOD_DEST = "ModLoader/Mods/BTStudioIO.bmodp"


def norm(p):
    return os.path.normcase(os.path.realpath(p))


def inside(child, parent):
    """True when child is parent or lies below it (after resolving links and case)."""
    c, p = norm(child), norm(parent)
    try:
        return os.path.commonpath([c, p]) == p
    except ValueError:   # different drives
        return False


def excluded(rel):
    low = rel.lower()   # Windows names: case does not matter
    for pat in EXCLUDED:
        if low.startswith(pat.lower()) if pat.endswith("/") else fnmatch.fnmatchcase(low, pat.lower()):
            return pat
    return None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def file_version(path):
    """The FileVersion string of a Windows binary (e.g. '0.3.14+a630008'), None elsewhere or when it has none."""
    if os.name != "nt" or not Path(path).is_file():
        return None
    ver = ctypes.windll.version
    size = ver.GetFileVersionInfoSizeW(str(path), None)
    if not size:
        return None
    buf = ctypes.create_string_buffer(size)
    if not ver.GetFileVersionInfoW(str(path), 0, size, buf):
        return None
    ptr, n = ctypes.c_void_p(), ctypes.c_uint()
    if not ver.VerQueryValueW(buf, "\\VarFileInfo\\Translation", ctypes.byref(ptr), ctypes.byref(n)) or n.value < 4:
        return None
    lang, cp = ctypes.cast(ptr, ctypes.POINTER(ctypes.c_ushort * 2)).contents
    key = "\\StringFileInfo\\%04x%04x\\FileVersion" % (lang, cp)
    if not ver.VerQueryValueW(buf, key, ctypes.byref(ptr), ctypes.byref(n)) or not n.value:
        return None
    return ctypes.wstring_at(ptr, n.value).rstrip("\0").strip()


def running_pids(exe):
    """PIDs of processes whose image is exactly `exe` (Toolhelp snapshot, read only). Windows only."""
    if os.name != "nt":
        return []
    from ctypes import wintypes
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class Entry(ctypes.Structure):
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                    ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD),
                    ("cntThreads", wintypes.DWORD), ("th32ParentProcessID", wintypes.DWORD),
                    ("pcPriClassBase", ctypes.c_long), ("dwFlags", wintypes.DWORD),
                    ("szExeFile", ctypes.c_wchar * 260)]

    k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    k32.OpenProcess.restype = wintypes.HANDLE
    snap = k32.CreateToolhelp32Snapshot(0x2, 0)   # TH32CS_SNAPPROCESS
    if snap in (None, wintypes.HANDLE(-1).value):
        raise OSError("cannot list the running processes")
    want, pids = norm(exe), []
    try:
        e = Entry()
        e.dwSize = ctypes.sizeof(Entry)
        ok = k32.Process32FirstW(snap, ctypes.byref(e))
        while ok:
            if e.szExeFile.lower() == Path(exe).name.lower():
                h = k32.OpenProcess(0x1000, False, e.th32ProcessID)   # PROCESS_QUERY_LIMITED_INFORMATION
                if h:
                    buf, n = ctypes.create_unicode_buffer(32768), wintypes.DWORD(32768)
                    if k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)) and norm(buf.value) == want:
                        pids.append(e.th32ProcessID)
                    k32.CloseHandle(h)
            ok = k32.Process32NextW(snap, ctypes.byref(e))
    finally:
        k32.CloseHandle(snap)
    return pids


def named(path):
    """How copy.json names a folder: relative to the repository when inside it, else its last component only."""
    try:
        return Path(os.path.relpath(norm(path), norm(REPO))).as_posix() if inside(path, REPO) else Path(path).name
    except ValueError:
        return Path(path).name


def is_link(path):
    """A symbolic link or a junction. os.walk descends into junctions and copying a link copies its target, so a
    link would bring files from outside the source into the copy."""
    return os.path.islink(path) or getattr(os.path, "isjunction", lambda _: False)(path)


def plan_copy(src):
    """(folders to make, files to copy as (rel, size), files left out as (rel, reason)). Empty folders are kept;
    links are left out (a game folder has none)."""
    folders, copy, left = [], [], []
    for root, dirs, files in os.walk(src):
        for name in sorted(d for d in dirs if is_link(Path(root) / d)):
            dirs.remove(name)
            left.append(((Path(root) / name).relative_to(src).as_posix() + "/", "link, not followed"))
        dirs.sort()
        rel_dir = Path(root).relative_to(src).as_posix()
        if rel_dir != "." and not excluded(rel_dir + "/"):
            folders.append(rel_dir)
        for name in sorted(files):
            full = Path(root) / name
            rel = full.relative_to(src).as_posix()
            pat = excluded(rel)
            if is_link(full):
                left.append((rel, "link, not followed"))
            elif pat:
                left.append((rel, "excluded " + pat))
            elif rel.lower() in (m.lower() for m in LEFT_OUT_MODS):
                left.append((rel, "conflicting mod"))
            else:
                copy.append((rel, full.stat().st_size))
    return folders, copy, left


def fail(msg):
    print("retail_copy: " + msg, file=sys.stderr)
    return 2


def mod_build_of(mod):
    """The build id in the BUILD_ID file beside a mod build, None without one."""
    f = mod.parent / "BUILD_ID"
    return f.read_text(encoding="utf-8").strip() if f.is_file() else None


def install(copy, mod, dry_run):
    """--install: the mod into an existing copy, and its sidecar's mod entry. Nothing else is written."""
    sidecar = copy.with_name(copy.name + ".copy.json")
    if inside(copy, PROTECTED):
        return fail("--install lies inside runtime/game, which stays read only")
    if not (copy / "Bin" / "Player.exe").is_file() or not sidecar.is_file():
        return fail("--install is not a copy made by this script (no Bin/Player.exe or no %s)" % sidecar.name)
    if not mod or not mod.is_file():
        return fail("--install needs --mod FILE")
    pids = running_pids(copy / "Bin" / "Player.exe")
    if pids:
        return fail("Player.exe of the copy is running (PID %s); it is left alone" % ", ".join(map(str, pids)))
    build = mod_build_of(mod)
    print("install %s <- %s (%s)" % (copy / MOD_DEST, mod, build or "no BUILD_ID"))
    print("info:   " + str(sidecar))
    if dry_run:
        print("dry run: nothing written")
        return 0
    dst = copy / MOD_DEST
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(mod, dst)
    info = json.loads(sidecar.read_text(encoding="utf-8"))
    info["mod"] = {"file": MOD_DEST, "build_id": build, "sha256": sha256(dst),
                   "installed_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
    sidecar.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print("installed")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--from", dest="src", help="the game folder (read only)")
    ap.add_argument("--out", help="the new copy (must not exist or be empty)")
    ap.add_argument("--install", help="an existing copy: install --mod into it, change nothing else")
    ap.add_argument("--bml-runtime", help="an extracted BML+ release whose loader replaces the source's")
    ap.add_argument("--mod", help="BTStudioIO.bmodp to install")
    ap.add_argument("--dry-run", action="store_true", help="print the plan, write nothing")
    a = ap.parse_args()
    if a.install:
        return install(Path(a.install), Path(a.mod) if a.mod else None, a.dry_run)
    if not a.src or not a.out:
        return fail("give --from GAME --out DIR, or --install COPY --mod FILE")

    src, out = Path(a.src), Path(a.out)
    if not (src / "Bin" / "Player.exe").is_file():
        return fail("--from has no Bin/Player.exe: " + str(src))
    if inside(out, src):
        return fail("--out lies inside --from; a copy is never written into its source")
    if inside(out, PROTECTED):
        return fail("--out lies inside runtime/game, which stays read only")
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        return fail("--out exists and is not empty: " + str(out))
    partial = out.with_name(out.name + ".partial")
    sidecar = out.with_name(out.name + ".copy.json")
    if partial.exists():
        return fail("a broken earlier run left " + str(partial) + "; remove it first")
    pids = running_pids(src / "Bin" / "Player.exe")
    if pids:
        return fail("Player.exe of --from is running (PID %s); it is left alone" % ", ".join(map(str, pids)))

    runtime = Path(a.bml_runtime) if a.bml_runtime else None
    runtime_files = []
    if runtime:
        for rel in RUNTIME_FILES:
            if not (runtime / rel).is_file():
                return fail("--bml-runtime has no " + rel)
            runtime_files.append(rel)
        for d in RUNTIME_DIRS:
            if not (runtime / d).is_dir():
                return fail("--bml-runtime has no " + d)
            runtime_files += sorted(p.relative_to(runtime).as_posix() for p in (runtime / d).rglob("*") if p.is_file())
    mod = Path(a.mod) if a.mod else None
    if mod and not mod.is_file():
        return fail("--mod is not a file: " + str(mod))
    mod_build = mod_build_of(mod) if mod else None

    folders, files, left = plan_copy(src)
    total = sum(s for _, s in files)
    print("copy  %s -> %s" % (src, out))
    print("      %d files, %.1f MB" % (len(files), total / 1e6))
    print("leave out (%d):" % len(left))
    for rel, why in left:
        print("      %s  (%s)" % (rel, why))
    print("loader:")
    if runtime:
        for rel in runtime_files:
            print("      %s  <- %s" % (rel, runtime))
        print("      not installed: the release's optional mods and Bin/Updater.exe")
    else:
        print("      the source's (%s)" % (file_version(src / RUNTIME_FILES[0]) or "version unknown"))
    print("mod:  " + ("%s <- %s (%s)" % (MOD_DEST, mod, mod_build or "no BUILD_ID") if mod else "none"))
    print("info: " + str(sidecar))
    if a.dry_run:
        print("dry run: nothing written")
        return 0

    t0 = time.time()
    partial.mkdir(parents=True)
    for rel in folders:
        (partial / rel).mkdir(parents=True, exist_ok=True)
    for rel, _ in files:
        dst = partial / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src / rel, dst)
    for rel in runtime_files:
        dst = partial / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(runtime / rel, dst)
    if mod:
        dst = partial / MOD_DEST
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(mod, dst)
    partial.rename(out)

    loader = out / RUNTIME_FILES[0]
    info = {
        "format": 1,
        "made_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "source": named(src),
        "source_loader_version": file_version(src / RUNTIME_FILES[0]),
        "loader": {"from": "bml-runtime" if runtime else "source", "version": file_version(loader),
                   "sha256": sha256(loader) if loader.is_file() else None,
                   "angelscript_version": file_version(out / RUNTIME_FILES[1])},
        "bml_runtime": named(runtime) if runtime else None,
        "runtime_files": runtime_files,
        "mod": {"file": MOD_DEST, "build_id": mod_build, "sha256": sha256(out / MOD_DEST)} if mod else None,
        "player_version": file_version(out / "Bin" / "Player.exe"),
        "physics_rt_sha256": sha256(out / "BuildingBlocks" / "physics_RT.dll")
        if (out / "BuildingBlocks" / "physics_RT.dll").is_file() else None,
        "excluded_patterns": EXCLUDED,
        "left_out": [{"file": rel, "why": why} for rel, why in left],
        "files": len(files),
        "bytes": total,
    }
    sidecar.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print("done in %.1f s: %s" % (time.time() - t0, out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
