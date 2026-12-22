#!/usr/bin/env python3
"""Compares the test names 13-Testing.md section 13.3 requires with the ones the
test binaries report, and fails on any difference.

The spec's table is the contract (13-Testing.md section 13.3): every row is one
doctest test case, and a row with no case behind it is a behaviour nothing checks.
A case that is not in the table is the other half -- it may be fine, but the
table has to say what it is for, or the next reader cannot tell coverage from
luck.

Both directions are reported:

    missing   a row of the table with no test case of that name
    extra     a test case the binaries report that the table does not list

Usage:
    python3 Tools/ci/check_test_list.py [--basalt <path>] [--editor <path>]
                                        [--spec <path>] [--json <path>]

The binaries are found beside this script's repository root under
`build/debug/bin`, which is where `Tools/run_all_tests.sh` puts them. A binary
that cannot be run fails the check: a table compared against nothing proves
nothing.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

REPOSITORY = Path(__file__).resolve().parents[2]

# The two sections of 13.3, and the binary each one is about.
SECTIONS = (
    ("### 13.3.2", "BasaltTests"),
    ("### 13.3.3", "BasaltEditorTests"),
)

# A row's first cell is the test name in backticks, optionally followed by the
# CTest label in brackets.
ROW = re.compile(r"^\|\s*`([^`]+)`")


def section_bounds(lines: list[str], marker: str) -> tuple[int, int]:
    """The first and last line index of the section that starts at `marker`."""
    begin = next(index for index, line in enumerate(lines) if line.startswith(marker))
    end = len(lines)
    for index in range(begin + 1, len(lines)):
        if lines[index].startswith("## ") or lines[index].startswith("### "):
            end = index
            break
    return begin, end


def required_names(spec: Path) -> dict[str, set[str]]:
    """The names 13.3 requires, per binary."""
    lines = spec.read_text(encoding="utf-8").splitlines()
    found: dict[str, set[str]] = {}
    for marker, binary in SECTIONS:
        begin, end = section_bounds(lines, marker)
        names = {match.group(1).strip() for match in (ROW.match(line) for line in lines[begin:end]) if match}
        if not names:
            raise SystemExit(f"error: no test rows found in the section {marker} of {spec}")
        found[binary] = names
    return found


def reported_names(executable: Path) -> set[str]:
    """What one test binary reports with doctest's own listing."""
    result = subprocess.run(
        [str(executable), "--list-test-cases"], capture_output=True, text=True, check=False, timeout=120
    )
    if result.returncode != 0:
        # Almost always a binary that cannot load its libraries rather than a
        # listing problem; say so rather than reporting a coverage failure.
        raise SystemExit(
            f"error: {executable} --list-test-cases exited {result.returncode}\n{result.stderr.strip()}"
        )
    # The listing is doctest's names plus its banner lines and its count; only
    # the names are compared, and a line that is not one is dropped by the
    # caller's set difference against the table.
    return {
        line.strip()
        for line in result.stdout.splitlines()
        if line.strip() and not line.startswith("[doctest]") and set(line.strip()) != {"="}
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--basalt", type=Path, default=REPOSITORY / "build/debug/bin/BasaltTests")
    parser.add_argument("--editor", type=Path, default=REPOSITORY / "build/debug/bin/BasaltEditorTests")
    parser.add_argument("--spec", type=Path, default=REPOSITORY / "Docs/design/13-Testing.md")
    parser.add_argument("--json", type=Path, default=None, help="write the report here as well")
    arguments = parser.parse_args()

    binaries = {"BasaltTests": arguments.basalt, "BasaltEditorTests": arguments.editor}
    required = required_names(arguments.spec)

    report: dict[str, dict[str, list[str]]] = {}
    failed = False
    for binary, names in required.items():
        executable = binaries[binary]
        if not executable.exists():
            print(f"error: {binary} is not built at {executable}", file=sys.stderr)
            return 2
        actual = reported_names(executable)
        missing = sorted(names - actual)
        extra = sorted(actual - names)
        report[binary] = {"missing": missing, "extra": extra}
        failed = failed or bool(missing) or bool(extra)

        print(f"{binary}: {len(names)} required, {len(actual)} reported")
        for name in missing:
            print(f"  missing   {name}")
        for name in extra:
            print(f"  extra     {name}")

    total_missing = sum(len(entry["missing"]) for entry in report.values())
    total_extra = sum(len(entry["extra"]) for entry in report.values())
    if failed:
        print(
            f"error: {total_missing} required test case(s) and {total_extra} undocumented test case(s)",
            file=sys.stderr,
        )
    else:
        print("OK: the test list matches 13-Testing.md section 13.3.")

    if arguments.json is not None:
        arguments.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())