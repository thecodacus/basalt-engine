#!/usr/bin/env python3
"""Prints the errors of the build logs of a directory as CI annotations.

A build step that fails says "Process completed with exit code 1" and
nothing else unless someone reads the log line by line, and the log download
is behind an admin scope, so a red build on a platform nobody can log into
is a name and nothing else. GitHub annotations are part of the run and are
readable, so this turns the errors of every log it is pointed at into
::error lines the runner picks up and puts on the commit.

The workflow keeps the build's output in a file with `tee` and calls this
afterwards with `if: failure()`; see .github/workflows/ci.yml.

Usage: python3 Tools/ci/show_build_errors.py <directory>

Exits 0 always: it reports, it does not judge. A directory with no log, or a
log with no error line, is not an error.
"""

import pathlib
import re
import sys

# One pattern per compiler and build system that has broken a step here:
# MSVC's "error C2065:", GCC and Clang's "error:", a preprocessor or CMake
# failure, and a link that cannot resolve a symbol.
PATTERNS = (
    re.compile(r"\berror [A-Z]+[0-9]+:"),
    re.compile(r"\bfatal error\b"),
    re.compile(r"\berror:"),
    re.compile(r"\bCMake Error\b"),
    re.compile(r"\bFAILED:"),
    re.compile(r"\bundefined (symbol|reference)\b"),
    re.compile(r"\bLNK[0-9]+:"),
)

# A build log runs to hundreds of errors once one header fails to parse; the
# first ones are the cause and the rest are noise.
MAX_PER_FILE = 40


def annotation_message(line: str) -> str:
    """Escapes a log line so it survives being an annotation payload."""
    return line.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def report_file(path: pathlib.Path) -> int:
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as error:
        print(f"::warning file={path.name}::cannot read {path.name}: {error}")
        return 0

    shown = 0
    for number, line in enumerate(lines, start=1):
        if not any(pattern.search(line) for pattern in PATTERNS):
            continue
        # The compiler's own path prefix is noise inside an annotation.
        message = line.strip()
        print(f"::error file={path.name},line={number}::{annotation_message(message)}")
        shown += 1
        if shown >= MAX_PER_FILE:
            print(f"::warning file={path.name}::{MAX_PER_FILE} error lines shown, the rest are in the log")
            break
    return shown


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <directory>", file=sys.stderr)
        return 2

    directory = pathlib.Path(sys.argv[1])
    if not directory.is_dir():
        print(f"error: no such directory: {directory}", file=sys.stderr)
        return 2

    logs = sorted(path for path in directory.glob("*.log") if path.is_file())
    if not logs:
        print(f"no build log in {directory}; nothing to report.")
        return 0

    total = 0
    for path in logs:
        shown = report_file(path)
        if shown:
            total += shown
        else:
            print(f"{path.name}: no error line.")

    if total:
        print(f"{total} error line(s) annotated from {len(logs)} log file(s).")
    return 0


if __name__ == "__main__":
    sys.exit(main())