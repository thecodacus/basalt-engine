#!/usr/bin/env python3
"""Enforces the engine's include rules (Docs/design/13-Testing.md section 13.7.1).

Pass 1 - include boundary: fails if any file under Basalt/ has an #include
naming a path under Editor/, or a header that only exists in Editor/Source.

Pass 2 - banned patterns: fails on the regex \\.string\\(\\) in first-party
sources, unless the line carries the marker '// check-allow: string()'
(Docs/design/14-CodeStyle.md section 14.3.2).

Prints the offending file and line for every failure. Exits 0 when clean.
"""

import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

# Pass 1: the Basalt/ -> Editor/ boundary.
EDITOR_PATH_INCLUDE = re.compile(r'#\s*include\s*[<"][^">]*\bEditor/')
# Headers that exist only under Editor/Source. Collected at runtime so a new
# editor header is covered without editing this script.
EDITOR_ONLY_HEADERS: set[str] = set()

# Pass 2: banned patterns.
BANNED = re.compile(r"\.string\(\)")
ALLOW_MARKER = "// check-allow: string()"

SUFFIXES = {".h", ".hpp", ".cpp", ".cc", ".c"}
FIRST_PARTY_DIRS = ("Basalt/", "Editor/", "Runtime/", "Tools/basaltctl/", "Tests/")


def collect_editor_only_headers() -> set[str]:
    """Every header name under Editor/Source (basenames are unique enough)."""
    headers = set()
    editor_source = REPO_ROOT / "Editor" / "Source"
    if editor_source.is_dir():
        for path in editor_source.rglob("*"):
            if path.suffix in SUFFIXES:
                headers.add(path.name)
    return headers


def first_party_files():
    for top in FIRST_PARTY_DIRS:
        root = REPO_ROOT / top
        if not root.is_dir():
            continue
        for path in sorted(root.rglob("*")):
            if path.suffix in SUFFIXES and "Tests/Data" not in path.as_posix():
                yield path


def check_include_boundary(failures: list[str]) -> None:
    editor_only = collect_editor_only_headers()
    basalt = REPO_ROOT / "Basalt"
    if not basalt.is_dir():
        return
    for path in sorted(basalt.rglob("*")):
        if path.suffix not in SUFFIXES:
            continue
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        for number, line in enumerate(lines, 1):
            if EDITOR_PATH_INCLUDE.search(line):
                failures.append(
                    f"{path.relative_to(REPO_ROOT)}:{number}: Basalt/ includes an Editor/ path: {line.strip()}"
                )
                continue
            match = re.search(r'#\s*include\s*[<"]([^">]+)[">]', line)
            if match:
                header = match.group(1)
                if not header.startswith(("Editor/", "Basalt/")) and Path(header).name in editor_only:
                    failures.append(
                        f"{path.relative_to(REPO_ROOT)}:{number}: header '{header}' only exists in Editor/Source: {line.strip()}"
                    )


def check_banned_patterns(failures: list[str]) -> None:
    for path in first_party_files():
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        for number, line in enumerate(lines, 1):
            if BANNED.search(line) and ALLOW_MARKER not in line:
                failures.append(
                    f"{path.relative_to(REPO_ROOT)}:{number}: banned .string() (see 14 section 14.3.2): {line.strip()}"
                )


def main() -> int:
    failures: list[str] = []
    check_include_boundary(failures)
    check_banned_patterns(failures)
    if failures:
        for failure in failures:
            print(failure, file=sys.stderr)
        print(f"error: {len(failures)} include-rule violation(s).", file=sys.stderr)
        return 1
    print("OK: include rules hold.")
    return 0


if __name__ == "__main__":
    sys.exit(main())