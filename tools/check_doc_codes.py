#!/usr/bin/env python3
"""Check how the top-level *.md files refer to the issue codes.

The documents point at diagnostics by their code (PPnn) only; the list of
codes, their messages and descriptions live in src/env/issue_codes.def.

Checks:
  [c] Every PPnn written in a top-level *.md is a code of the .def, or a
      retired number (a "// NN: retired ..." comment in the .def). Only "PP"
      (either case) followed by exactly two digits is read as a code, so
      placeholders such as PPnn / PPxx are not. Every .def entry has a
      non-empty description (the 5th field).
  [n] No top-level *.md writes an issue-code name of the .def bare in
      backticks (`FILE_NOT_FOUND`); write the PPnn instead. Fenced code
      blocks are not checked, and a qualified name (`Issue::Code::NAME`,
      the public API spelling) is not bare.
CHANGELOG.md is read up to its first release heading: the sections of past
versions are history and are not checked.

Output: one line per finding, "file:line: [c|n] message".
Exit code: 0 = consistent, 1 = finding, 2 = input missing or unreadable
(no .def, no entries in it, an entry this script cannot parse, or no *.md
files); never a silent 0.
"""
import argparse
import re
import sys
from pathlib import Path

DEF_PATH = "src/env/issue_codes.def"

# Numbers that a document uses on purpose as an example of an unassigned code
# (SPECIFICATION.md section 13: "-Wno-PP99"). If one becomes assigned, the
# example is wrong, so that is reported too.
UNASSIGNED_EXAMPLES = {99}

STR = r'"((?:[^"\\]|\\.)*)"'
ENTRY_RX = re.compile(r"^\s*JIEPP_ISSUE_CODE\(\s*(\w+)\s*,\s*(\d+)\s*,\s*(\w+)\s*,\s*"
                      + STR + r"\s*,\s*" + STR + r"\s*\)\s*$")
RETIRED_RX = re.compile(r"^\s*//\s*(\d{2}):\s*retired\b")
CODE_RX = re.compile(r"(?<![A-Za-z0-9_])[Pp][Pp](\d{2})(?![0-9A-Za-z_])")
FENCE_RX = re.compile(r"^\s*(```|~~~)")


class InputError(Exception):
    pass


def parse_def(root):
    """Return ({id: (name, description, line)}, {retired id})."""
    p = root / DEF_PATH
    if not p.is_file():
        raise InputError(f"{DEF_PATH}: input file not found")
    codes, retired = {}, set()
    for ln, line in enumerate(p.read_text(encoding="utf-8").splitlines(), 1):
        m = RETIRED_RX.match(line)
        if m:
            retired.add(int(m.group(1)))
            continue
        if line.lstrip().startswith("//") or "JIEPP_ISSUE_CODE(" not in line:
            continue
        m = ENTRY_RX.match(line)
        if not m:
            raise InputError(f"{DEF_PATH}:{ln}: cannot parse entry (expected one line "
                             f"JIEPP_ISSUE_CODE(enum_name, id, severity, message_str, "
                             f"description)): {line.strip()[:80]!r}")
        codes[int(m.group(2))] = (m.group(1), m.group(5), ln)
    if not codes:
        raise InputError(f"{DEF_PATH}: no JIEPP_ISSUE_CODE entries")
    return codes, retired


def doc_lines(md):
    """Yield (lineno, line, in_fence) of the part of md that is checked."""
    in_fence = False
    for ln, line in enumerate(md.read_text(encoding="utf-8").splitlines(), 1):
        if md.name == "CHANGELOG.md" and line.startswith("## ") and "Unreleased" not in line:
            return
        if FENCE_RX.match(line):
            in_fence = not in_fence
            yield ln, line, True
            continue
        yield ln, line, in_fence


def check(root, codes, retired, out):
    for n, (name, desc, ln) in sorted(codes.items()):
        if not desc.strip():
            out.append(f"{DEF_PATH}:{ln}: [c] PP{n:02d} {name} has an empty description")
    for n in sorted(UNASSIGNED_EXAMPLES & set(codes)):
        out.append(f"{DEF_PATH}:{codes[n][2]}: [c] PP{n:02d} is assigned, but the documents "
                   f"use it as an example of an unassigned code (UNASSIGNED_EXAMPLES)")
    known = set(codes) | retired | UNASSIGNED_EXAMPLES
    by_name = {v[0]: n for n, v in codes.items()}
    bare_rx = re.compile(r"`(" + "|".join(sorted(by_name, key=len, reverse=True)) + r")`")
    mds = sorted(root.glob("*.md"))
    if not mds:
        raise InputError("no *.md files directly under root")
    for md in mds:
        for ln, line, in_fence in doc_lines(md):
            for m in CODE_RX.finditer(line):
                if int(m.group(1)) not in known:
                    out.append(f"{md.name}:{ln}: [c] {m.group(0)} is not a code in {DEF_PATH}")
            if in_fence:
                continue
            for m in bare_rx.finditer(line):
                out.append(f"{md.name}:{ln}: [n] `{m.group(1)}` is an internal name; "
                           f"write PP{by_name[m.group(1)]:02d} instead")


def main():
    # A console that is not UTF-8 (cp932) must not turn a report into a
    # UnicodeEncodeError.
    sys.stdout.reconfigure(errors="backslashreplace")
    sys.stderr.reconfigure(errors="backslashreplace")
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(Path(__file__).resolve().parent.parent))
    root = Path(ap.parse_args().root)
    out = []
    try:
        codes, retired = parse_def(root)
        check(root, codes, retired, out)
    except InputError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    for line in out:
        print(line)
    return 1 if out else 0


if __name__ == "__main__":
    sys.exit(main())
