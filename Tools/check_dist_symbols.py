#!/usr/bin/env python3
"""Checks the Dist runtime linker map for editor-only symbols.

The rule is Docs/design/01-Architecture.md section 1.5: the Dist runtime
contains no editor code. The check reads the linker map written next to the
binary (bin/BasaltRuntime.map), not the binary itself, because a stripped
binary no longer contains the names (Docs/design/13-Testing.md section 13.8.3).

Usage: python3 Tools/check_dist_symbols.py <path-to-map>

Exits 1, printing each matching line, if any line matches the case-sensitive
regex below. Exits 0 otherwise.
"""

import re
import sys

# `(?<![A-Za-z])ImGui` keeps the engine's own Basalt::Layer::OnImGuiRender hook
# out of the match: it is a no-op virtual in the core library, not an ImGui
# symbol. An ImGui library name is always preceded by a digit, `@` or the start
# of the identifier (`_ZN5ImGui...`, `?render@ImGui@@`, `ImGui::`).
FORBIDDEN = re.compile(r"(?<![A-Za-z])ImGui|Editor[A-Z]|Importer|RpcServer|httplib|ImGuizmo|nfd_")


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

    matches = [line.rstrip("\n") for line in lines if FORBIDDEN.search(line)]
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