#!/usr/bin/env python3
"""Fetch the sources of the engines into third_party/engine: every version is a line of reCK2's sdk/inputs.txt.

    python engine/build/fetch_sources.py [NAME ...]

A folder that already holds the commit is only checked out at it, so a clone made by hand serves as well. Named inputs
are fetched alone; without a name, all of them.
"""
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SOURCES = REPO / "third_party" / "engine"
sys.path.append(str(REPO / "third_party" / "reCK2" / "sdk"))
import inputs  # noqa: E402

# The submodules of an input that the engines are made of and the table does not name. The others are not fetched.
NESTED = {
    "BallanceMMO": ["submodule/asio", "submodule/parallel-hashmap", "submodule/picojson", "submodule/replxx",
                    "submodule/ya_getopt", "submodule/zstd"],
    "BuildingBlocks": ["3DTrans/qhull"],
    "CK2": ["deps/miniz"],
    "VxMath": ["deps/libx87", "deps/simde", "deps/stb"],
}


def git(folder, *args):
    return subprocess.run(["git", "-c", "core.autocrlf=false", "-C", str(folder), *args], check=True,
                          stdout=subprocess.PIPE, text=True).stdout


def fetch(repository, commit, folder):
    if not (folder / ".git").exists():
        folder.mkdir(parents=True, exist_ok=True)
        git(folder, "init", "-q")
        git(folder, "config", "core.autocrlf", "false")
    if subprocess.run(["git", "-C", str(folder), "cat-file", "-e", commit + "^{commit}"],
                      stderr=subprocess.DEVNULL).returncode:
        git(folder, "fetch", "-q", "--depth", "1", repository, commit)
    git(folder, "checkout", "-q", "--detach", commit)
    print(f"{folder.relative_to(SOURCES).as_posix()} {commit}")


def main():
    named = set(sys.argv[1:])
    rows = [i for i in inputs.INPUTS if i.name != "BallanceTASStudio"]
    if unknown := named - {i.name for i in rows}:
        sys.exit("no such input: " + ", ".join(sorted(unknown)))
    for i in rows:
        if named and i.name not in named:
            continue
        folder = SOURCES / i.name
        fetch(i.repository, i.commit, folder)
        for path in NESTED.get(i.name, []):
            url = git(folder, "config", "-f", ".gitmodules", f"submodule.{path}.url").strip()
            fetch(url, git(folder, "rev-parse", f"HEAD:{path}").strip(), folder / path)


if __name__ == "__main__":
    main()
