#!/usr/bin/env python3
"""Fails if a test the binaries report carries no label any selection can reach.

CTest labels come from doctest suite names (`ADD_LABELS`), and every selection in
this repository -- `Tools/run_all_tests.sh`, and the CTest label steps of every
CI job in 13-Testing.md section 13.9 -- selects by label. A case declared outside
any `TEST_SUITE` therefore has no label, runs in nothing, and passes forever
without being run. That is not visible in a green run: the binaries pass in full
whether or not anything selected them.

Two ways a case ends up with no reachable label, both of which have happened:

  * the case is in no suite at all;
  * the case's suite is named for a subsystem rather than for a pass -- `Renderer`
    rather than `Gpu`. A case carries exactly one suite name in doctest, so a
    subsystem name in place of a pass name is a name nothing selects.

The exception is documented in 13-Testing.md section 13.3: the `Rpc:` cases are
selected by the coverage gate of section 13.6.3, which runs `--test-case=Rpc:*`
as a CTest test of its own, so labelling them would run them twice.

Usage:
    python3 Tools/ci/check_test_labels.py [--preset debug]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

REPOSITORY = Path(__file__).resolve().parents[2]

# The four labels Tools/run_all_tests.sh and the CI jobs select by.
PASSES = ("Unit", "Gpu", "Editor", "Slow")

# Selected by the coverage gate instead; see the module docstring.
EXEMPT = ("Rpc:",)

# The name is the first bracketed argument on the line; the rest of the line holds
# more of them, so the match has to be lazy.
ADD_TEST = re.compile(r"^add_test\( (?:(\[==\[)(.*?)\]==\]|([^\s]+))")
# LABELS is absent altogether for a test in no suite, which is the case this check
# exists to find, so the property list is matched whole and read afterwards.
TEST_PROPERTIES = re.compile(
    r"^set_tests_properties\( (?:(\[==\[)(.*?)\]==\]|([^\s]+)) PROPERTIES(?P<rest>.*)$")
LABELS = re.compile(r"\bLABELS\s*(.*?)\)\s*$")


def _argument(match: re.Match) -> str:
    """A CMake argument, bracket-quoted only when it needs to be.

    CMake quotes a name with `[==[ ... ]==]` when it contains anything CMake would
    otherwise read as a list separator or a comment; a name with no spaces in it is
    passed bare. Reading only the quoted form silently drops every bare one.
    """
    return match.group(2) if match.group(1) else match.group(3)


def discovered(preset: Path) -> list[tuple[str, list[str]]]:
    """(test name, labels) for every test CTest knows about, in registration order."""
    tests: list[tuple[str, list[str]]] = []
    for generated in sorted(preset.glob("Tests/*_tests-*.cmake")):
        labels: dict[str, list[str]] = {}
        order: list[str] = []
        for line in generated.read_text(errors="replace").splitlines():
            added = ADD_TEST.match(line)
            if added:
                order.append(_argument(added))
                continue
            properties = TEST_PROPERTIES.match(line)
            if properties:
                found = LABELS.search(properties.group("rest"))
                labels[_argument(properties)] = found.group(1).split() if found else []
        missing = [name for name in order if name not in labels]
        if missing:
            print(f"error: {generated.name} registers {len(missing)} test(s) with no "
                  f"properties line: {', '.join(missing[:5])}")
            raise SystemExit(2)
        tests.extend((name, labels[name]) for name in order)
    return tests


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--preset", default="debug")
    args = parser.parse_args()

    build = REPOSITORY / "build" / args.preset
    tests = discovered(build)
    if not tests:
        print(f"error: no discovered tests under {build / 'Tests'}; build the preset first")
        return 1

    orphans = [(name, labels) for name, labels in tests
               if not (set(labels) & set(PASSES)) and not name.startswith(EXEMPT)]
    exempt = sum(1 for name, _ in tests if name.startswith(EXEMPT))

    for label in PASSES:
        print(f"  {label:<7} {sum(1 for _, labels in tests if label in labels):>4}")
    print(f"  gate    {exempt:>4}  (selected by the Rpc coverage gate, not by label)")

    if not orphans:
        print(f"OK: every one of {len(tests)} discovered tests carries a reachable label.")
        return 0

    print(f"error: {len(orphans)} of {len(tests)} tests carry no label any selection reaches:")
    for name, labels in orphans[:40]:
        print(f"  {name}   [labels: {', '.join(labels) if labels else 'none'}]")
    if len(orphans) > 40:
        print(f"  ... and {len(orphans) - 40} more")
    print("Put each case in the suite of the pass that runs it, or rename its suite to one.")
    return 1


if __name__ == "__main__":
    sys.exit(main())