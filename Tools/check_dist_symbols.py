#!/usr/bin/env python3
"""Checks the Dist runtime linker map for editor-only symbols.

The rule is Docs/design/01-Architecture.md section 1.5: the Dist runtime
contains no editor code. The check reads the linker map written next to the
binary (bin/BasaltRuntime.map), not the binary itself, because a stripped
binary no longer contains the names (Docs/design/13-Testing.md section 13.8.3).

Usage: python3 Tools/check_dist_symbols.py <path-to-map>

Exits 1, printing each matching line, if any line matches the case-sensitive
regex below and is not a string constant. Exits 0 otherwise.
"""

import re
import sys

FORBIDDEN = re.compile(r"ImGui|Editor[A-Z]|Importer|RpcServer|httplib|ImGuizmo|nfd_")

# A string constant is data, and the text of a string is not a link to the code that
# holds it, so a string that only reads like an editor symbol is not a violation of
# the rule this script checks; code that really did come from the editor is caught by
# its own function symbol. Every platform writes a string's name into the symbol
# column in its own way:
#   MSVC    ??_C@<length>@<hash>@<text>@  a COMDAT whose name is the text itself
#   Mach-O  literal string: <text>        what `nm` reports for a literal pool entry
# "Scripting.EditorTimeBudgetMs" is a manifest key (12-Export.md section 12.4) that the
# runtime parses and does not act on; the code that reads it is core code.
STRING_CONSTANT = re.compile(r"\s\?\?_C@|literal string: ")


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