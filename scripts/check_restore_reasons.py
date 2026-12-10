#!/usr/bin/env python3
"""Checks that every reason the engine can give for a refused restore has an entry in the GUI's reason table.

The GUI (gui/app.cpp, restore_why) turns the engine's English reason text into a short phrase and a sentence in the
user's language by matching fixed parts of the text. This script reads the reason texts the engine's host files can
produce (the string literals of every assignment to a reason, of every refusing RESTORED answer, of the reader of a
snapshot file and of the mesh and material checks; each alternative of a conditional on its own) and fails when one of
them contains no text the table matches. A detail appended to a reason (it starts with "; ") is no reason of its own. A text the table does not know still gets the table's general sentence in the GUI, so a failure here is a
missing translation, not a wrong result.

Reasons of a lost restore are left out: the GUI words a lost restore by its failure code alone.

Usage: check_restore_reasons.py [TREE]   (default: the tree this script is in). Exit 0: every reason has an entry.
"""
import pathlib
import re
import sys

ENGINE_FILES = ["engine/host/studio_host.cpp", "engine/host/studio_snapshot.cpp", "engine/host/studio_ck_state.cpp"]
GUI_FILE = "gui/app.cpp"
# Functions whose texts are no restore reasons (the batch options' parse errors).
NOT_REASONS = ["test_spec_ok"]
# Functions that refuse by `return error = "..."`: file, function.
ERROR_RETURNS = [("engine/host/studio_snapshot.cpp", "engine_states::read_state_file")]

LITERAL = re.compile(r'"((?:[^"\\]|\\.)*)"')
ASSIGN = re.compile(r"(?<![\w.>])(?:\w+(?:\.|->))?(reason|why|unrestorable|lost_reason)\s*\+?=(?!=)")


def skip_literal(text, i):
    """The index after the string or character literal at i, or None when none starts there."""
    if text[i] == '"':
        m = LITERAL.match(text, i)
        return m.end() if m else i + 1
    if text[i] == "'":
        j = i + 1
        while j < len(text) and text[j] != "'":
            j += 2 if text[j] == "\\" else 1
        return j + 1
    return None


def strip_comments(text):
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            out.append("\n" * text.count("\n", i, n if j < 0 else j))
            i = n if j < 0 else j + 2
        else:
            j = skip_literal(text, i)
            if j is None:
                out.append(text[i])
                i += 1
            else:
                out.append(text[i:j])
                i = j
    return "".join(out)


def top_level(text, seps):
    """Splits text at the characters of seps that stand outside brackets and literals ('::' is not a ':')."""
    parts, depth, i, last = [], 0, 0, 0
    while i < len(text):
        j = skip_literal(text, i)
        if j is not None:
            i = j
            continue
        c = text[i]
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif depth == 0 and c in seps and not (c == ":" and ":" in (text[i + 1:i + 2], text[i - 1:i])):
            parts.append(text[last:i])
            last = i + 1
        i += 1
    parts.append(text[last:])
    return parts


def statement(text, start):
    """The text from start to the ';' (or the closing bracket) that ends the statement."""
    depth, i = 0, start
    while i < len(text):
        j = skip_literal(text, i)
        if j is not None:
            i = j
            continue
        c = text[i]
        if c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                return text[start:i]
            depth -= 1
        elif c == ";" and depth == 0:
            return text[start:i]
        i += 1
    return text[start:]


def function_body(text, name):
    m = re.search(r"\b" + re.escape(name) + r"\s*\([^;{]*\)\s*(?:const\s*)?\{", text)
    if not m:
        return ""
    depth, i = 1, m.end()
    while i < len(text) and depth:
        j = skip_literal(text, i)
        if j is not None:
            i = j
            continue
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
    return text[m.end():i]


def alternatives(expr):
    """The literal pieces of each alternative of a reason expression (a conditional at its top level gives several)."""
    return [p for p in (LITERAL.findall(alt) for alt in top_level(expr, "?:")) if p]


def appended_detail(pieces):
    """A text added to a reason already given (`why += "; ..."`): the reason it follows has the entry."""
    return pieces[0].startswith("; ")


def reasons(tree):
    found = []  # (file, line, literal pieces of one text)
    for rel in ENGINE_FILES:
        text = strip_comments((tree / rel).read_text(encoding="utf-8"))
        for name in NOT_REASONS:
            body = function_body(text, name)
            if body:
                text = text.replace(body, "\n" * body.count("\n"))
        line_of = lambda pos: text.count("\n", 0, pos) + 1
        for m in ASSIGN.finditer(text):
            if m.group(1) == "lost_reason":
                continue  # sent as LOST
            for pieces in alternatives(statement(text, m.end())):
                if not appended_detail(pieces):
                    found.append((rel, line_of(m.start()), pieces))
        for name in (f for r, f in ERROR_RETURNS if r == rel):
            body = function_body(text, name)
            for m in re.finditer(r"\breturn\s+error\s*=", body):
                for pieces in alternatives(statement(body, m.end())):
                    found.append((rel, 0, pieces))
        for m in re.finditer(r"\bsend_restored\s*\(", text):
            body = statement(text, m.end())
            if body.lstrip().startswith("uint32_t") or "BTS_RESTORE_REFUSED" not in body:
                continue  # the definition, or an answer that never refuses
            for pieces in alternatives(top_level(body, ",")[-1]):
                found.append((rel, line_of(m.start()), pieces))
        if rel.endswith("studio_ck_state.cpp"):
            body = function_body(text, "BtsCkAccess::picture_fits")
            for m in re.finditer(r"\breturn\b", body):
                pieces = [p for p in LITERAL.findall(statement(body, m.end())) if len(p.strip().split()) > 1]
                if pieces:
                    found.append((rel, 0, pieces))
    return found


def table(tree):
    body = function_body((tree / GUI_FILE).read_text(encoding="utf-8"), "restore_why")
    if not body:
        sys.exit(f"no restore_why in {GUI_FILE}")
    keys = re.findall(r'\bhas\("((?:[^"\\]|\\.)*)"\)', body)
    if not keys:
        sys.exit(f"no has(\"...\") entries in restore_why of {GUI_FILE}")
    return keys


def main():
    tree = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parent.parent
    keys = table(tree)
    found = reasons(tree)
    if not found:
        sys.exit("no engine reason texts found: the script no longer reads the engine's files right")
    missing = 0
    for rel, line, pieces in found:
        text = " ... ".join(pieces)
        hit = next((k for k in keys if any(k in p for p in pieces)), None)
        where = f"{rel}:{line}" if line else rel
        if hit is None:
            missing += 1
            print(f"MISSING  {where}: {text}")
        else:
            print(f"ok       {where}: {text}   [{hit}]")
    print(f"{len(found)} reason texts, {len(keys)} table entries, {missing} without an entry")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
