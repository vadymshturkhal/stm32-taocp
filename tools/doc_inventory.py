#!/usr/bin/env python3
"""
doc_inventory.py: the facts the docs repeat, and where they are.

Three reports:
  numbers   a value found in more than one file: a number with a unit (5 µs, 473 wakes),
            or a bare number of 100 or more (2487227626, 1,257 = 1 257 = 1257; a bare
            number joins its unit's entry when it has just one). Not in code blocks.
  passages  the same run of words in two files: a copied sentence, paragraph, table or
            code block
  names     a name defined in a table row ("| `name` | what it does |") in more than one
            file. Not in code blocks.

"h" after a line number marks history: a paragraph with a date (2026-12-02, December 2026), a
section under a heading with a date, or a line with a before → after. History doesn't go stale. The rest is current text: each
current fact should live in one file, and the others link to it. Sorted by the number
of files with current text.

  tools/doc_inventory.py                    every tracked .md in this repo
  tools/doc_inventory.py --also ../Pi-Board-Elevator/experimental/ROADMAP.md
  tools/doc_inventory.py --report numbers --min-files 3 --current
  tools/doc_inventory.py --report numbers --units µs,ms,cycles,wakes   measured values only
  tools/doc_inventory.py --report numbers --context      each line's text, not only its number
  tools/doc_inventory.py PATH...            these files or folders instead
  tools/doc_inventory.py --check-now        fail if a number of RESULTS.md's "Now" table is in
                                            another doc's current text (CI runs this)

--check-now matches a value with its unit (4 µs, not a bare 4); a value the table gives with
no unit (1,476, a count of 100 or more) matches with any unit or none. History (h), code blocks, PAPER.md (a frozen paper) and elevator/measurements/RESULTS.md
(finished studies) don't count.

Standard library only, Python 3.8 or later. It only reads; it changes nothing.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from collections import defaultdict
from dataclasses import dataclass, field

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOW = os.path.join(REPO, "knuth_kernel", "RESULTS.md")   # the current numbers: tools/results_now.py
EXEMPT = {"PAPER.md", os.path.join("elevator", "measurements", "RESULTS.md")}
# --check-now skips them: a frozen paper, and the finished studies (C vs C++ vs ASM)
SKIP_DIRS = {".git", "third_party", "node_modules", "__pycache__", ".venv"}

MONTHS = "January|February|March|April|May|June|July|August|September|October|November|December"
DATE = re.compile(r"\b(?:(?:19|20)\d\d-\d\d-\d\d|(?:%s) (?:19|20)\d\d)\b" % MONTHS)   # 2026-12-02, December 2026
BEFORE_AFTER = re.compile(r"\d[^\d|\n]{0,15}?(?:→|->)\s*[*~]*\d")   # 229 → 153, 0.28 µs → **3 µs
LINK_TARGET = re.compile(r"\]\([^)]*\)")
URL = re.compile(r"https?://\S+")
FENCE = re.compile(r"^\s*(```|~~~)")
HEADING = re.compile(r"^(#{1,6})\s")

# 1,257 / 1 257 (a space, a no-break or a thin space) / 0.28 / 2487227626. Not inside a
# name (CCR1, G431), a version (14.3.1), a section (§2.2.5), a power (2^31) or a path.
NUMBER = re.compile(
    r"(?<![\w.,§#^/\\])"
    r"(\d{1,3}(?:[,    ]\d{3})+(?!\d)|\d+(?:\.\d+)?)"
)
UNIT_NAMES = {
    "µs": "µs", "μs": "µs", "us": "µs", "ns": "ns", "ms": "ms", "min": "min",
    "seconds": "s", "second": "s", "s": "s",
    "cycles": "cycles", "cycle": "cycles",
    "wake-ups": "wakes", "wake-up": "wakes", "wakeups": "wakes", "wakes": "wakes", "wake": "wakes",
    "steps": "steps", "step": "steps", "runs": "runs", "run": "runs",
    "bytes": "bytes", "byte": "bytes", "B": "bytes", "KiB": "KB", "KB": "KB", "kB": "KB", "MB": "MB",
    "lines": "lines", "line": "lines", "instructions": "instructions", "instruction": "instructions",
    "users": "users", "user": "users", "MHz": "MHz", "kHz": "kHz", "Hz": "Hz", "baud": "baud",
    "%": "%", "timeouts": "timeouts", "timeout": "timeouts", "stalls": "stalls", "drops": "drops",
    "calls": "calls", "nodes": "nodes", "words": "words", "entries": "entries",
}
# longest first, so "steps" wins over "s"
UNIT = re.compile(
    r"[    -]?("
    + "|".join(re.escape(u) for u in sorted(UNIT_NAMES, key=len, reverse=True))
    + r")(?![\w])"
)
YEAR = re.compile(r"(?:19|20)\d\d")

WORD = re.compile(r"[0-9a-zµμ_]+(?:[.,'’][0-9a-zµμ_]+)*")
SHINGLE = 8   # words; a passage is found through its runs of 8 shared words


@dataclass
class Doc:
    path: str
    name: str = ""
    lines: list = field(default_factory=list)
    history: list = field(default_factory=list)    # per line: history, not current text
    code: list = field(default_factory=list)       # per line: inside a fenced code block
    words: list = field(default_factory=list)
    word_line: list = field(default_factory=list)  # per word: its line number (1-based)


# ---------------------------------------------------------------- reading

def tracked_markdown() -> list:
    """Every tracked .md in the repo; every .md under it if git isn't there."""
    try:
        out = subprocess.run(["git", "-C", REPO, "ls-files", "-z", "*.md"],
                             capture_output=True, text=True, check=True).stdout
        return [os.path.join(REPO, p) for p in out.split("\0") if p]
    except (OSError, subprocess.CalledProcessError):
        return markdown_under(REPO)


def markdown_under(folder: str) -> list:
    found = []
    for root, dirs, files in os.walk(folder):
        dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS and not d.startswith("build"))
        found += [os.path.join(root, f) for f in sorted(files) if f.endswith(".md")]
    return found


def mark_history(lines: list) -> list:
    """A paragraph (or a fenced block) with a date is history; so is a section under a
    dated heading, and a before → after line."""
    history = [False] * len(lines)
    start, in_fence = 0, False
    for i in range(len(lines) + 1):
        end_of_block = i == len(lines)
        if not end_of_block:
            if FENCE.match(lines[i]):
                in_fence = not in_fence
            end_of_block = not in_fence and not lines[i].strip()
        if end_of_block:
            dated = any(DATE.search(l) for l in lines[start:i])
            for j in range(start, i):
                history[j] = dated or bool(BEFORE_AFTER.search(lines[j]))
            start = i + 1
    dated_level, in_fence = None, False    # a dated heading's level, while in its section
    for i, line in enumerate(lines):
        if FENCE.match(line):
            in_fence = not in_fence
        heading = None if in_fence else HEADING.match(line)
        if heading:
            level = len(heading.group(1))
            if dated_level is not None and level <= dated_level:
                dated_level = None
            if dated_level is None and DATE.search(line):
                dated_level = level
        history[i] = history[i] or dated_level is not None
    return history


def mark_code(lines: list) -> list:
    code, in_fence = [], False
    for line in lines:
        fence = bool(FENCE.match(line))
        code.append(in_fence or fence)
        if fence:
            in_fence = not in_fence
    return code


def read_doc(path: str, index: int, current_only: bool) -> Doc:
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    doc = Doc(path=path, lines=lines, history=mark_history(lines), code=mark_code(lines))
    for n, line in enumerate(lines, 1):
        if current_only and doc.history[n - 1]:
            # a token no other file has, so no passage spans the skipped line
            doc.words.append(f"\0{index}:{n}")
            doc.word_line.append(n)
            continue
        text = URL.sub(" ", LINK_TARGET.sub("]", line)).lower()
        for w in WORD.findall(text):
            doc.words.append(w)
            doc.word_line.append(n)
    return doc


def line_ref(doc: Doc, n: int) -> str:
    return f"{n}h" if doc.history[n - 1] else str(n)


# ---------------------------------------------------------------- numbers

def numbers_in(line: str):
    """(key, unit) for each value in the line worth tracking."""
    text = URL.sub(" ", LINK_TARGET.sub("]", DATE.sub(" ", line)))
    for m in NUMBER.finditer(text):
        raw = m.group(1)
        rest = text[m.end():]
        um = UNIT.match(rest)
        unit = UNIT_NAMES[um.group(1)] if um else None
        if unit is None and (rest[:1].isalnum() or rest[:1] == "_" or re.match(r"\.\d", rest)):
            continue    # 3f08d3c, 0x20, 64bit, 14.3.1
        value = re.sub(r"[,    ]", "", raw)
        if "." in value:
            value = value.rstrip("0").rstrip(".") or "0"
        if unit:
            yield value, unit
        elif float(value) >= 100 and not (raw == value and YEAR.fullmatch(value)):
            yield value, None   # a bare number; not a year


def report_numbers(docs: list, min_files: int, current_only: bool, keep_units, context: bool) -> None:
    # (value, unit or None) -> doc index -> [(line, is history)]
    where = defaultdict(lambda: defaultdict(list))
    for d, doc in enumerate(docs):
        for n, line in enumerate(doc.lines, 1):
            if doc.code[n - 1] or (current_only and doc.history[n - 1]):
                continue
            for value_unit in numbers_in(line):
                where[value_unit][d].append((n, doc.history[n - 1]))

    # a bare number (a table cell, its unit in the header) joins its value's one unit
    units_of = defaultdict(list)
    for value, unit in where:
        if unit:
            units_of[value].append(unit)
    for value, unit in list(where):
        if unit is None and len(units_of[value]) == 1:
            into = where[(value, units_of[value][0])]
            for d, refs in where.pop((value, None)).items():
                into[d] = sorted(into[d] + refs)

    rows = []
    for (value, unit), per_doc in where.items():
        if keep_units is not None and unit not in keep_units:
            continue
        current = sum(1 for refs in per_doc.values() if not all(h for _, h in refs))
        if len(per_doc) >= min_files:
            rows.append((value, unit, per_doc, current))
    rows.sort(key=lambda r: (-r[3], -len(r[2]), -sum(map(len, r[2].values())), r[0]))

    print(f"== numbers: {len(rows)} values in {min_files} or more files ==\n")
    for value, unit, per_doc, current in rows:
        count = sum(map(len, per_doc.values()))
        name = f"{value} {unit}" if unit else value
        print(f"{name}: {count}× in {len(per_doc)} files, {current} with current text")
        for d in sorted(per_doc, key=lambda d: docs[d].name):
            if context:
                for n, h in per_doc[d]:
                    text = " ".join(docs[d].lines[n - 1].split())
                    if len(text) > 140:
                        text = text[:137] + "..."
                    print(f"    {docs[d].name}:{n}{'h' if h else ''}  {text}")
                continue
            refs = ", ".join(f"{n}h" if h else str(n) for n, h in per_doc[d])
            print(f"    {docs[d].name}: {refs}")
    print()


# ---------------------------------------------------------------- passages

def report_passages(docs: list, min_words: int, brief: bool) -> None:
    index = defaultdict(set)   # shingle -> {(doc, position)}
    for d, doc in enumerate(docs):
        w = doc.words
        for i in range(len(w) - SHINGLE + 1):
            index[tuple(w[i:i + SHINGLE])].add((d, i))

    found = defaultdict(list)  # (a, b) -> [(a's first word, b's first word, length)]
    for a, doc in enumerate(docs):
        w = doc.words
        last = len(w) - SHINGLE
        runs = {}              # b -> [start in a, start in b, b's position now]
        for i in range(last + 2):
            here = index[tuple(w[i:i + SHINGLE])] if i <= last else set()
            for b in list(runs):
                start, b_start, b_pos = runs[b]
                if (b, b_pos + 1) in here:
                    runs[b][2] = b_pos + 1
                    continue
                del runs[b]
                length = (i - 1) - start + SHINGLE
                if length >= min_words:
                    found[(a, b)].append((start, b_start, length))
            for (b, p) in sorted(here):
                if b > a and b not in runs:
                    runs[b] = [i, p, p]

    pairs = sorted(found.items(), key=lambda kv: -sum(r[2] for r in kv[1]))
    total = sum(len(r) for _, r in pairs)
    print(f"== passages: {total} runs of {min_words}+ words shared, in {len(pairs)} pairs of files ==\n")
    for (a, b), runs in pairs:
        da, db = docs[a], docs[b]
        print(f"{da.name}  ↔  {db.name}: {len(runs)} passages, {sum(r[2] for r in runs)} words")
        if brief:
            continue
        for start, b_start, length in runs:
            la, lb = da.word_line[start], db.word_line[b_start]
            excerpt = " ".join(da.words[start:start + length])
            if len(excerpt) > 100:
                excerpt = excerpt[:97] + "..."
            print(f"    {line_ref(da, la)} ↔ {line_ref(db, lb)}, {length} words: {excerpt}")
    print()


# ---------------------------------------------------------------- names

def report_names(docs: list, min_files: int, current_only: bool) -> None:
    defined = defaultdict(list)   # name -> [(doc, line, description)]
    for d, doc in enumerate(docs):
        for n, line in enumerate(doc.lines, 1):
            if doc.code[n - 1] or (current_only and doc.history[n - 1]):
                continue
            cells = [c.strip() for c in line.strip().split("|")]
            if not line.lstrip().startswith("|") or len(cells) < 4 or "`" not in cells[1]:
                continue
            if len(re.findall(r"[A-Za-z]{2,}", cells[2])) < 4:
                continue    # a value (a measurement table), not a definition
            name = " ".join(cells[1].split())
            defined[name].append((d, n, " ".join(cells[2].split())))

    shared = [(k, v) for k, v in defined.items() if len({d for d, _, _ in v}) >= min_files]
    shared.sort(key=lambda kv: (-len({d for d, _, _ in kv[1]}), kv[0]))
    print(f"== names: {len(shared)} defined in a table row in {min_files} or more files ==\n")
    for name, rows in shared:
        texts = {t for _, _, t in rows}
        same = "the same text" if len(texts) == 1 else f"{len(texts)} different texts"
        print(f"{name}: {len({d for d, _, _ in rows})} files, {same}")
        for d, n, text in sorted(rows, key=lambda r: (docs[r[0]].name, r[1])):
            if len(text) > 90:
                text = text[:87] + "..."
            print(f"    {docs[d].name}:{line_ref(docs[d], n)}  {text}")
    print()


# ---------------------------------------------------------------- check-now

def now_values(path: str) -> set:
    """(value, unit) of each number in the table between <!-- now --> and <!-- /now -->."""
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    found, inside = set(), False
    for line in lines:
        if line.startswith("<!-- /now"):
            break
        if line.startswith("<!-- now"):
            inside = True
        elif inside and line.lstrip().startswith("|"):
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            if cells[0] in ("", "since") or not cells[0].strip("-: "):
                continue    # the header, the separator, the dates and commits
            for cell in cells[1:]:
                found.update(numbers_in(cell))
    return found


def check_now(docs: list, now_path: str) -> int:
    now = now_values(now_path)
    if not now:
        print(f"check-now: no table between <!-- now --> and <!-- /now --> in {now_path}")
        return 1
    units = defaultdict(set)
    for value, unit in now:
        units[value].add(unit)
    hits = []
    for doc in docs:
        rel = os.path.relpath(doc.path, REPO)
        if doc.path == now_path or rel in EXEMPT or os.path.basename(rel) in EXEMPT:
            continue
        for n, line in enumerate(doc.lines, 1):
            if doc.code[n - 1] or doc.history[n - 1]:
                continue
            for value, unit in numbers_in(line):
                if value in units and (unit in units[value] or None in units[value]):
                    hits.append((doc, n, f"{value} {unit}" if unit else value))
    for doc, n, value in hits:
        text = " ".join(doc.lines[n - 1].split())
        print(f"{doc.name}:{n}: {value}: {text[:120]}")
    name = os.path.relpath(now_path, REPO)
    if hits:
        print(f"\ncheck-now: {len(hits)} current values outside {name}. Link to it instead,"
              " or date the paragraph if it is history.")
        return 1
    print(f"check-now: ok, {len(now)} values of {name} \"Now\" in no other doc's current text"
          f" ({len(docs)} files)")
    return 0


# ---------------------------------------------------------------- main

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0].strip(),
                                 epilog=__doc__.split("\n\n", 1)[1],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="*", help="files or folders (default: every tracked .md in the repo)")
    ap.add_argument("--also", action="append", default=[], metavar="PATH",
                    help="add a file or folder to the default set (repeatable)")
    ap.add_argument("--report", choices=["numbers", "passages", "names", "all"], default="all")
    ap.add_argument("--min-files", type=int, default=2, help="numbers and names: in at least this many files (2)")
    ap.add_argument("--min-words", type=int, default=12, help="passages: at least this many words (12)")
    ap.add_argument("--current", action="store_true", help="skip history: only current text")
    ap.add_argument("--brief", action="store_true", help="passages: one line per pair of files")
    ap.add_argument("--context", action="store_true", help="numbers: print each line's text")
    ap.add_argument("--check-now", action="store_true",
                    help="only the check: exit 1 if a \"Now\" value is in another doc's current text")
    ap.add_argument("--units", metavar="LIST",
                    help="numbers: only these units, comma-separated (µs,ms,cycles,wakes); drops bare numbers")
    args = ap.parse_args(argv)
    if args.min_words < SHINGLE:
        ap.error(f"--min-words must be at least {SHINGLE}")

    paths = []
    for p in (args.paths or []) + args.also:
        if os.path.isdir(p):
            paths += markdown_under(p)
        elif os.path.isfile(p):
            paths.append(p)
        else:
            ap.error(f"no such file or folder: {p}")
    if not args.paths:
        paths = tracked_markdown() + paths
    paths = sorted({os.path.abspath(p) for p in paths})
    if not paths:
        ap.error("no .md files")

    docs = [read_doc(p, i, args.current) for i, p in enumerate(paths)]
    root = REPO if all(p.startswith(REPO + os.sep) for p in paths) else os.path.commonpath(paths)
    if os.path.isfile(root):
        root = os.path.dirname(root)
    for doc in docs:
        doc.name = os.path.relpath(doc.path, root)

    if args.check_now:
        return check_now(docs, NOW)

    scope = "current text only" if args.current else "history marked h"
    print(f"{len(docs)} files under {root}; {scope}\n")
    if args.report in ("numbers", "all"):
        keep = None
        if args.units:
            keep = {UNIT_NAMES.get(u.strip(), u.strip()) for u in args.units.split(",") if u.strip()}
        report_numbers(docs, args.min_files, args.current, keep, args.context)
    if args.report in ("passages", "all"):
        report_passages(docs, args.min_words, args.brief)
    if args.report in ("names", "all"):
        report_names(docs, args.min_files, args.current)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BrokenPipeError:      # piped into head or less: stop quietly
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        sys.exit(0)
