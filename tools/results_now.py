#!/usr/bin/env python3
"""
results_now.py: one build's column of knuth_kernel/RESULTS.md "Now", from a board run.

  ./setup.sh test                     the bare build: setup.sh calls this after a PASS
  ... | tools/results_now.py kernel-elevator ELF     Kernel-Elevator (with TRACE if
                                      format_count is in the input)
  ... | tools/results_now.py --dry-run bare ELF      print, write nothing

The input, on stdin: one "name=value" line per variable, as GDB prints them with
    -ex 'echo NAME=' -ex 'output NAME' -ex 'echo \\n'
Needed: elevator_phase, elevator_cpp, kernel_stats_level_14. Used when there:
kernel_stats_level_15, format_count, format_cycles_sum, format_cycles_max, and acr
(FLASH->ACR, 0x40022000: a run with prefetch on is not "Now").

It prints the column. The table, between the <!-- now --> markers, is rewritten only
when a number or the compiler changed; the column's "since" cell then gets today's
date, the checkout's commit (+ = with code changes not committed yet) and the ELF's
compiler. The History row is a person's job: it needs the why.

Standard library only, Python 3.8 or later.
"""

from __future__ import annotations

import argparse
import datetime
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RESULTS = os.path.join(REPO, "knuth_kernel", "RESULTS.md")
START, END = "<!-- now", "<!-- /now -->"
COLUMNS = {"bare": "bare build", "kernel-elevator": "Kernel-Elevator",
           "trace": "Kernel-Elevator, `TRACE`"}
STEPS, CHECKSUM = 544, 2487227626      # the 66-user run; anything else is not "Now"
ACR_PRFTEN = 1 << 8


def parse(lines) -> dict:
    """name -> int, or name -> {field: int} for a struct. A missing symbol is left out."""
    values = {}
    for line in lines:
        name, sep, value = line.strip().partition("=")
        value = value.strip()
        if not sep or not name:
            continue
        if value.startswith("{"):
            values[name] = {k: int(v) for k, v in re.findall(r"\b(\w+) = (\d+)\b", value)}
        elif re.fullmatch(r"0x[0-9a-fA-F]+|\d+", value):
            values[name] = int(value, 0)
    return values


def n(x: int) -> str:
    return f"{x:,}"


def ratio(a: int, b: int) -> int:
    return (2 * a + b) // (2 * b)    # a / b rounded half up


def cells(v: dict) -> dict:
    """The column, row label -> cell."""
    run, l14, l15 = v["elevator_cpp"], v["kernel_stats_level_14"], v.get("kernel_stats_level_15")
    awake = ratio(run["elapsed_us"] - run["idle_us"], 10)        # hundredths of a ms
    level_15 = "—"
    if l15 is not None:
        late = f"{l15['max_late_us']} µs" if l15["steps"] else "—"
        level_15 = f"{n(l15['steps'])}, {n(l15['wakes'])}, {late}"
    fmt = "—"
    if v.get("format_count"):
        fmt = f"{n(ratio(v['format_cycles_sum'], v['format_count']))} ({n(v['format_cycles_max'])})"
    refused = l14["refused_ops"] + (l15 or {}).get("refused_ops", 0) + run.get("pool_refused", 0)
    errors = [refused, run.get("trace_dropped"), run.get("tx_timeouts")]
    return {
        "CPU wakes": n(run["wakes"]),
        "level 14: cycles per step (longest)":
            f"{n(ratio(l14['busy_cycles'], l14['steps']))} ({n(l14['max_cycles'])})",
        "level 14: lateness max / average":
            f"{l14['max_late_us']} µs / {ratio(1000 * l14['late_sum_us'], l14['steps'])} ns",
        "level 14: runs": n(l14["wakes"]),
        "level 15: steps, runs, lateness max": level_15,
        "`format_trace`, cycles a line (longest)": fmt,
        "awake, of 10.36 s": f"{awake // 100}.{awake % 100:02d} ms",
        "`stack_used`, of 896 bytes": n(run["stack_used"]),
        "refused, dropped, TX timeouts":
            "0" if not any(errors) else ", ".join("—" if e is None else n(e) for e in errors),
    }


def compiler(elf: str) -> str:
    with open(elf, "rb") as f:
        m = re.search(rb"GCC: \([^)]*\) (\d+\.\d+\.\d+)", f.read())
    return "gcc " + m.group(1).decode() if m else "gcc ?"


def commit() -> str:
    def git(*args):
        return subprocess.run(["git", "-C", REPO, *args], capture_output=True, text=True)
    head = git("rev-parse", "--short", "HEAD")
    if head.returncode:
        return "?"
    code_changed = git("diff", "--quiet", "HEAD", "--", ".", ":(exclude)*.md").returncode
    return head.stdout.strip() + ("+" if code_changed else "")


def split_row(line: str) -> list:
    return [c.strip() for c in line.strip().strip("|").split("|")]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0].strip(),
                                 epilog=__doc__.split("\n\n", 1)[1],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("build", choices=["bare", "kernel-elevator"])
    ap.add_argument("elf", help="the ELF that ran: its compiler goes in the since cell")
    ap.add_argument("--dry-run", action="store_true", help="print the column, write nothing")
    ap.add_argument("--results", default=RESULTS, help=argparse.SUPPRESS)
    args = ap.parse_args(argv)

    v = parse(sys.stdin)
    missing = [k for k in ("elevator_phase", "elevator_cpp", "kernel_stats_level_14") if k not in v]
    if missing:
        print(f"Now: not written, no {', '.join(missing)} in the input")
        return 1
    run, l14 = v["elevator_cpp"], v["kernel_stats_level_14"]
    if v["elevator_phase"] != 1 or l14.get("steps") != STEPS or run.get("checksum") != CHECKSUM:
        print(f"Now: not written, not a finished 66-user run (phase {v['elevator_phase']},"
              f" steps {l14.get('steps')}, checksum {run.get('checksum')})")
        return 1
    if v.get("acr", 0) & ACR_PRFTEN:
        args.dry_run = True
        print("Now: prefetch on (FLASH->ACR PRFTEN): printed, not written")

    column = COLUMNS["trace" if args.build == "kernel-elevator" and "format_count" in v else args.build]
    new, gcc = cells(v), compiler(args.elf)
    print(f"Now, {column} ({gcc}):")
    for label, cell in new.items():
        print(f"  {label}: {cell}")

    with open(args.results, encoding="utf-8") as f:
        lines = f.read().split("\n")
    try:
        first = next(i for i, l in enumerate(lines) if l.startswith(START) and not l.startswith(END))
        last = next(i for i in range(first, len(lines)) if lines[i].startswith(END))
        header = next(i for i in range(first, last) if lines[i].lstrip().startswith("|"))
        col = split_row(lines[header]).index(column)
    except (StopIteration, ValueError):
        print(f"Now: no '{column}' column between {START} --> and {END} in {args.results}")
        return 1

    rows = {split_row(lines[i])[0]: i for i in range(header + 2, last) if lines[i].lstrip().startswith("|")}
    absent = [label for label in list(new) + ["since"] if label not in rows]
    if absent:
        print(f"Now: no row {', '.join(repr(a) for a in absent)} in {args.results}")
        return 1
    old = {label: split_row(lines[rows[label]])[col] for label in new}
    since = split_row(lines[rows["since"]])[col]
    changed = {label: (old[label], new[label]) for label in new if old[label] != new[label]}
    if not changed and since.endswith(gcc):
        print(f"Now: unchanged since {since}")
        return 0
    for label, (was, now) in changed.items():
        print(f"  changed: {label}: {was} → {now}")
    if not since.endswith(gcc):
        print(f"  changed: the compiler: {since} → {gcc}")
    if args.dry_run:
        return 0

    new["since"] = f"{datetime.date.today().isoformat()}, {commit()}, {gcc}"
    for label, cell in new.items():
        row = split_row(lines[rows[label]])
        row[col] = cell
        lines[rows[label]] = "| " + " | ".join(row) + " |"
    with open(args.results, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"Now: written to {os.path.relpath(args.results)}, since {new['since']}."
          " A History row (or Drift) says why.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
