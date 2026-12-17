#!/usr/bin/env python3
"""Prints the JUnit report of every test that did not pass.

CTest's --output-on-failure has nothing to show for a failing test here:
doctest_discover_tests runs each test with --reporters=junit and
--out=<xml>, so the report goes to that file and never to the console
(13-Testing.md section 13.8). A red test in the CI log is therefore a name
and nothing else. This reads the reports back and prints the failing ones,
which is where the assertion and its captured message are.

Usage: python3 Tools/ci/show_test_failures.py <test-results directory>

Exits 0 always: it reports, it does not judge. A directory with no reports,
or none that failed, is not an error.
"""

import pathlib
import sys

# doctest's JUnit reporter marks an assertion failure with <failure> and an
# exception that escaped a test case with <error>.
MARKERS = ("<failure", "<error")


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <test-results directory>", file=sys.stderr)
        return 2

    directory = pathlib.Path(sys.argv[1])
    if not directory.is_dir():
        print(f"error: no such directory: {directory}", file=sys.stderr)
        return 2

    reports = sorted(directory.glob("*.xml"))
    failing = 0
    for report in reports:
        try:
            text = report.read_text(encoding="utf-8", errors="replace")
        except OSError as error:
            print(f"error: cannot read {report}: {error}", file=sys.stderr)
            return 2
        if not any(marker in text for marker in MARKERS):
            continue
        failing += 1
        print(f"::: {report.name}")
        print(text.rstrip("\n"))
        print()

    if failing == 0:
        print(f"no failing test report among {len(reports)} in {directory}.")
    else:
        print(f"{failing} failing test report(s) in {directory}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
