#!/usr/bin/env python3
"""Keeps the shader permutation table and the shader configs in sync.

Docs/design/06-Renderer.md section 6.3.3 lists every permutation axis
(`-D NAME={...}`) the shaders may use, and forbids adding one without updating
the table. This script checks that table against both shader configs:

- every define used by an entry in Basalt/Shaders/Shaders.cfg or
  Editor/Shaders/Shaders.cfg must be listed in the table;
- every define listed in the table must be used by at least one entry.

Exits 0 when the two agree, 1 on a mismatch, and 2 when a required file or the
table section is missing. Comment lines (``//``) in the configs are ignored, so
the syntax example in the engine config header is not mistaken for an axis.
"""

import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

ENGINE_CONFIG = Path("Basalt/Shaders/Shaders.cfg")
EDITOR_CONFIG = Path("Editor/Shaders/Shaders.cfg")
RENDERER_DESIGN = Path("Docs/design/06-Renderer.md")

# A permutation axis in a config entry: -D NAME={...} (or -D NAME=value).
CONFIG_DEFINE = re.compile(r"-D\s+([A-Za-z_][A-Za-z0-9_]*)\s*=")
# The 6.3.3 heading, and the first (backtick-quoted) cell of a table row.
SECTION_HEADING = re.compile(r"^#{1,6}\s*6\.3\.3\b")
ANY_HEADING = re.compile(r"^#{1,6}\s")
TABLE_ROW = re.compile(r"^\|\s*`([A-Za-z_][A-Za-z0-9_]*)`\s*\|")


def defines_from_config(path: Path) -> set[str]:
    """Every -D NAME axis used by a non-comment line of a ShaderMake config."""
    defines: set[str] = set()
    for line in path.read_text(encoding="utf-8").splitlines():
        code = line.split("//", 1)[0]
        for match in CONFIG_DEFINE.finditer(code):
            defines.add(match.group(1))
    return defines


def defines_from_table(path: Path) -> set[str]:
    """Every axis listed in the first column of the 6.3.3 permutation table."""
    lines = path.read_text(encoding="utf-8").splitlines()
    start = None
    for index, line in enumerate(lines):
        if SECTION_HEADING.match(line):
            start = index
            break
    if start is None:
        raise ValueError("section 6.3.3 not found in 06-Renderer.md")
    defines: set[str] = set()
    for line in lines[start + 1 :]:
        if ANY_HEADING.match(line):
            break
        match = TABLE_ROW.match(line)
        if match:
            defines.add(match.group(1))
    if not defines:
        raise ValueError("section 6.3.3 of 06-Renderer.md lists no permutation axes")
    return defines


def main() -> int:
    required = (ENGINE_CONFIG, EDITOR_CONFIG, RENDERER_DESIGN)
    for relative in required:
        if not (REPO_ROOT / relative).is_file():
            print(f"error: missing required file: {relative.as_posix()}", file=sys.stderr)
            return 2

    try:
        config_defines = defines_from_config(REPO_ROOT / ENGINE_CONFIG)
        config_defines |= defines_from_config(REPO_ROOT / EDITOR_CONFIG)
        table_defines = defines_from_table(REPO_ROOT / RENDERER_DESIGN)
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2

    missing = sorted(config_defines - table_defines)
    unused = sorted(table_defines - config_defines)
    if missing or unused:
        for name in missing:
            print(
                f"error: define '{name}' is used by a Shaders.cfg entry but is missing "
                "from 06-Renderer.md section 6.3.3.",
                file=sys.stderr,
            )
        for name in unused:
            print(
                f"error: define '{name}' is listed in 06-Renderer.md section 6.3.3 but no "
                "Shaders.cfg entry uses it.",
                file=sys.stderr,
            )
        return 1

    count = len(table_defines)
    print(f"OK: {count} permutation axes agree between Shaders.cfg and 06-Renderer.md section 6.3.3.")
    return 0


if __name__ == "__main__":
    sys.exit(main())