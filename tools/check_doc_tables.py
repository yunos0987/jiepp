#!/usr/bin/env python3
"""Check that facts hand-copied into the docs still match the code.

Checks (source of truth -> document):
  [a] src/env/issue_codes.def -> SPECIFICATION.md section 16 "Error Codes"
      table: code (PPnn), name, severity and message of every row, plus
      codes missing on either side.
  [b] src/env/issue_codes.def -> every top-level *.md: a backticked NAME
      followed by "(" or a full-width paren whose first PPnn must be the
      code that the .def assigns to NAME.
  [d] src/env/param_constants.hpp -> SPECIFICATION.md section 13 "Option
      Reference" table: the default value of the option of every DEFAULT_*
      constant (DEFAULT_MAX_INCLUDE_DEPTH -> --max-include-depth), and its
      sandbox value when the sandbox build uses a different one.

Output: one line per mismatch, "file:line: [a|b|d] message".
Exit code: 0 = consistent, 1 = mismatch found, 2 = input missing or a table
is absent/empty (never a silent 0).
"""
import argparse
import re
import sys
from pathlib import Path

DEF_PATH = "src/env/issue_codes.def"
CONST_PATH = "src/env/param_constants.hpp"
SPEC_PATH = "SPECIFICATION.md"


class InputError(Exception):
    pass


def read_text(root, rel):
    p = root / rel
    if not p.is_file():
        raise InputError(f"{rel}: input file not found")
    return p.read_text(encoding="utf-8")


def parse_def(text):
    """Return {id: (name, severity, message, line)} from the .def file."""
    rx = re.compile(
        r'^\s*JIEPP_ISSUE_CODE\(\s*(\w+)\s*,\s*(\d+)\s*,\s*(\w+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*\)')
    out = {}
    for i, line in enumerate(text.splitlines(), 1):
        m = rx.match(line)  # comment lines start with // and never match
        if m:
            msg = m.group(4).replace('\\"', '"').replace("\\\\", "\\")
            out[int(m.group(2))] = (m.group(1), m.group(3), msg, i)
    return out


def split_row(line):
    """Split a Markdown table row on unescaped pipes."""
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|") and not s.endswith("\\|"):
        s = s[:-1]
    return [c.strip() for c in re.split(r"(?<!\\)\|", s)]


def unescape(s):
    return re.sub(r"\\([\\`*_{}\[\]()#+\-.!|<>~])", r"\1", s)


def find_table(lines, heading_re):
    """Return [(lineno, cells)] of data rows of the table under the heading."""
    start = None
    for i, l in enumerate(lines):
        if re.match(r"^#{1,6}\s", l) and re.search(heading_re, l):
            start = i
            break
    if start is None:
        raise InputError("table heading not found: " + heading_re)
    i = start + 1
    while i < len(lines) and not lines[i].lstrip().startswith("|"):
        if re.match(r"^#{1,6}\s", lines[i]):
            raise InputError("no table under heading: " + heading_re)
        i += 1
    rows = []
    n = 0
    while i < len(lines) and lines[i].lstrip().startswith("|"):
        n += 1
        if n > 2:  # skip header and separator rows
            rows.append((i + 1, split_row(lines[i])))
        i += 1
    if not rows:
        raise InputError("table has 0 data rows under: " + heading_re)
    return rows


def check_a(codes, spec_lines, out):
    rows = find_table(spec_lines, r"エラーコード一覧 / Error Codes")
    seen = set()
    for ln, c in rows:
        if len(c) < 4:
            out.append(f"{SPEC_PATH}:{ln}: [a] row has fewer than 4 columns")
            continue
        m = re.fullmatch(r"PP(\d{2})", unescape(c[0]).strip("` "))
        if not m:
            out.append(f"{SPEC_PATH}:{ln}: [a] code cell is not PPnn: {c[0]!r}")
            continue
        n = int(m.group(1))
        seen.add(n)
        if n not in codes:
            out.append(f"{SPEC_PATH}:{ln}: [a] PP{n:02d} is in the table but not in {DEF_PATH}")
            continue
        name, sev, msg, _ = codes[n]
        t_name = unescape(c[1]).strip().strip("`")
        t_sev = unescape(c[2]).strip().strip("`")
        t_msg = unescape(c[3]).strip()
        if t_name != name:
            out.append(f"{SPEC_PATH}:{ln}: [a] PP{n:02d} name is {t_name!r}, def has {name!r}")
        if t_sev != sev:
            out.append(f"{SPEC_PATH}:{ln}: [a] PP{n:02d} severity is {t_sev!r}, def has {sev!r}")
        if t_msg != msg:
            out.append(f"{SPEC_PATH}:{ln}: [a] PP{n:02d} message is {t_msg!r}, def has {msg!r}")
    for n, (name, _, _, dl) in sorted(codes.items()):
        if n not in seen:
            if n == 0 and name == "SUCCESS":
                print("note: SUCCESS (PP00) is not in the table; excluded from [a]",
                      file=sys.stderr)
                continue
            out.append(f"{DEF_PATH}:{dl}: [a] PP{n:02d} {name} is in the def but not in the table")


def check_b(root, codes, out):
    by_num = {n: v[0] for n, v in codes.items()}
    mds = sorted(root.glob("*.md"))
    if not mds:
        raise InputError("no *.md files directly under root")
    name_rx = re.compile(r"^[A-Z][A-Za-z0-9_-]*_[A-Za-z0-9_-]*$")
    tick_rx = re.compile(r"`([^`\n]+)`[ \t]*[(（]")
    for md in mds:
        for ln, line in enumerate(md.read_text(encoding="utf-8").splitlines(), 1):
            for m in tick_rx.finditer(line):
                name = m.group(1)
                if not name_rx.match(name):
                    continue
                # Take the balanced parenthesis content on this line.
                depth, j, end = 1, m.end(), len(line)
                while j < len(line):
                    if line[j] in "(（":
                        depth += 1
                    elif line[j] in ")）":
                        depth -= 1
                        if depth == 0:
                            end = j
                            break
                    j += 1
                pm = re.search(r"PP(\d{2})", line[m.end():end])
                if not pm:
                    continue
                n = int(pm.group(1))
                actual = by_num.get(n)
                if actual != name:
                    out.append(f"{md.name}:{ln}: [b] `{name}` is paired with PP{n:02d}, "
                               f"def has {actual!r} for that code")


def eval_const(expr):
    e = expr.strip().rstrip(";")
    e = re.sub(r"(?<=\d)'(?=\d)", "", e)
    e = re.sub(r"(\d)(ull|ULL|ul|UL|u|U|l|L)\b", r"\1", e)
    if not re.fullmatch(r"[0-9xXa-fA-F<>+\-*() ]+", e) or "**" in e:
        raise InputError(f"cannot evaluate constant expression: {expr!r}")
    try:
        return int(eval(e, {"__builtins__": {}}, {}))  # charset restricted above
    except Exception as ex:  # SyntaxError, ValueError (negative shift), ...
        raise InputError(f"cannot evaluate constant expression: {expr!r} ({ex})") from ex


def parse_constants(text):
    """Return {name: [non_sandbox_value, sandbox_value]}.

    Only `#ifdef JIEPP_SANDBOX` / `#else` / `#endif` is understood. A
    DEFAULT_* constant defined twice outside it (for example under an
    unrecognized `#if defined(...)`), or a definition this parser cannot read
    (brace initialization, a line break after `=`), is an InputError rather
    than a silently wrong value; so is a DEFAULT_* definition without
    constexpr or a #define of one. `//` comments are ignored.
    """
    rx = re.compile(r"constexpr\s+[\w:\s]+?\s+(DEFAULT_\w+)\s*=\s*([^;]+);")
    # Anything that may define a DEFAULT_* name: a constexpr line naming one
    # before any "=" (a use on the right of "=" is not a definition),
    # "DEFAULT_X =" / "DEFAULT_X{" (also a definition without constexpr, or one
    # whose type is on the previous line), or a #define.
    looks_like_def = re.compile(
        r"\bconstexpr\b[^=]*\bDEFAULT_\w+|\bDEFAULT_\w+\s*[={]|#\s*define\s+DEFAULT_\w+")
    vals = {}
    slots = {}  # name -> set of filled slots (0 = non-sandbox, 1 = sandbox)
    in_sb = in_else = cond = False
    for lineno, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if re.match(r"#\s*ifdef\s+JIEPP_SANDBOX", s):
            cond, in_sb, in_else = True, True, False
            continue
        if cond and re.match(r"#\s*else", s):
            in_sb, in_else = False, True
            continue
        if cond and re.match(r"#\s*endif", s):
            cond = in_sb = in_else = False
            continue
        # A commented-out definition is not a definition.
        code = re.sub(r"//.*", "", line)
        m = rx.search(code)
        if not m:
            if looks_like_def.search(code):
                raise InputError(f"{CONST_PATH}:{lineno}: cannot parse DEFAULT_* "
                                 f"definition: {s!r}")
            continue
        name = m.group(1)
        v = eval_const(m.group(2))
        if cond and in_sb:
            new_slots = {1}
        elif cond and in_else:
            new_slots = {0}
        else:
            new_slots = {0, 1}
        if slots.get(name, set()) & new_slots:
            raise InputError(f"{CONST_PATH}:{lineno}: {name} is defined more than once "
                             f"(only the two branches of a recognized "
                             f"#ifdef JIEPP_SANDBOX/#else/#endif may each define it)")
        slots.setdefault(name, set()).update(new_slots)
        cur = vals.get(name, [None, None])
        for i in new_slots:
            cur[i] = v
        vals[name] = cur
    return vals


def option_of(cname):
    """DEFAULT_MAX_INCLUDE_DEPTH -> --max-include-depth."""
    return "--" + cname[len("DEFAULT_"):].lower().replace("_", "-")


def check_d(consts, spec_lines, out):
    # The options to check come from the constants themselves, so a new
    # DEFAULT_* constant is checked without editing this script.
    options = {option_of(c): c for c in consts}
    if not options:
        raise InputError(f"{CONST_PATH}: no DEFAULT_* constants")
    rows = find_table(spec_lines, r"オプション一覧 / Option Reference")
    found = set()
    for ln, c in rows:
        if len(c) < 2:
            continue
        for opt, cname in options.items():
            if not re.search(re.escape(opt) + r"(?![\w-])", c[0]):
                continue
            found.add(opt)
            normal, sandbox = consts[cname]
            cell = unescape(c[-1])
            m = re.search(r"\d+", cell.replace(",", ""))
            if not m:
                out.append(f"{SPEC_PATH}:{ln}: [d] {opt} default cell has no integer: {c[-1]!r}")
                continue
            if int(m.group(0)) != normal:
                out.append(f"{SPEC_PATH}:{ln}: [d] {opt} default is {m.group(0)}, "
                           f"{cname} is {normal}")
            if sandbox != normal:
                sm = re.search(r"サンドボックス\D*?(\d+)", cell)
                if not sm:
                    out.append(f"{SPEC_PATH}:{ln}: [d] {opt} has no sandbox value after "
                               f"the sandbox marker; {cname} sandbox is {sandbox}")
                elif int(sm.group(1)) != sandbox:
                    out.append(f"{SPEC_PATH}:{ln}: [d] {opt} sandbox default is "
                               f"{sm.group(1)}, {cname} sandbox is {sandbox}")
    for opt in options:
        if opt not in found:
            out.append(f"{SPEC_PATH}: [d] option {opt} has no row in the option table")


def main():
    # A console that is not UTF-8 (cp932) must not turn a mismatch report
    # into a UnicodeEncodeError.
    sys.stdout.reconfigure(errors="backslashreplace")
    sys.stderr.reconfigure(errors="backslashreplace")
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(Path(__file__).resolve().parent.parent))
    root = Path(ap.parse_args().root)
    out = []
    try:
        codes = parse_def(read_text(root, DEF_PATH))
        if not codes:
            raise InputError(f"{DEF_PATH}: no JIEPP_ISSUE_CODE entries")
        spec_lines = read_text(root, SPEC_PATH).splitlines()
        consts = parse_constants(read_text(root, CONST_PATH))
        check_a(codes, spec_lines, out)
        check_b(root, codes, out)
        check_d(consts, spec_lines, out)
    except InputError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    for l in out:
        print(l)
    return 1 if out else 0


if __name__ == "__main__":
    sys.exit(main())
