#!/usr/bin/env python3
"""Checks the Dist runtime linker map for editor-only symbols.

The rule is Docs/design/01-Architecture.md section 1.5: the Dist runtime
contains no editor code. The check reads the linker map written next to the
binary (bin/BasaltRuntime.map), not the binary itself, because a stripped
binary no longer contains the names (Docs/design/13-Testing.md section 13.8.3).

Usage: python3 Tools/check_dist_symbols.py <path-to-map>

Exits 1, printing each matching line, if any line matches the case-sensitive
regex below and is not an MSVC string constant. Exits 0 otherwise.
"""

import re
import sys

FORBIDDEN = re.compile(r"ImGui|Editor[A-Z]|Importer|RpcServer|httplib|ImGuizmo|nfd_")

# MSVC writes a string constant's COMDAT into the map's symbol column as
# ??_C@<length>@<hash>@<text>@, which puts the text of the string in front of the
# rule above. "Scripting.EditorTimeBudgetMs" is a manifest key (12-Export.md
# section 12.4) that the runtime parses and does not act on; the code that reads it
# is core code, and code that really did come from the editor is caught by its own
# function symbol. A string is not a link on the editor, so it is not a violation of
# the rule this script checks.
STRING_CONSTANT = re.compile(r"\s\?\?_C@")


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <path-to-map>", file=sys.stderr)
        return 2

    try:
        with open(sys.argv[1], "r", encoding="utf-8", errors="replace") as handle:
            lines = handle.readlines()
    except OSError as error:
        print(f"error: cannot read {sys.argv[1]}: {error}", file=sys.stderr)
        return 2

    matches = [line.rstrip("\n") for line in lines if FORBIDDEN.search(line) and not STRING_CONSTANT.search(line)]
    if matches:
        print(
            f"error: {len(matches)} editor-only symbol(s) in {sys.argv[1]}:",
            file=sys.stderr,
        )
        for line in matches:
            print(line, file=sys.stderr)
        return 1

    print(f"OK: no editor-only symbols in {sys.argv[1]}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())