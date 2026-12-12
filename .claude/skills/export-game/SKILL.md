---
name: export-game
description: Use when packaging a game project into a distributable build or when an export or smoke test fails.
status: planned
---

# Export a game

1. `basaltctl call project.save`.
2. `basaltctl call export.validate`. Fix every error; review the warnings:
   - missing assets → re-import, or fix the reference;
   - script syntax errors → `script.write` the fix;
   - a startup scene missing from `BuildScenes` → `project.setSettings`.
3. `basaltctl export [--out <dir>]` runs the job, including the 300-frame smoke test. Output:
   - Windows: `Build/Windows/<Game>/<Game>.exe`;
   - macOS: `Build/macOS/<Game>.app`;
   - Linux: `Build/Linux/<Game>/<Game>.sh`.
4. If the smoke test fails, read the log tail in the job result:
   - `Error` logs from scripts → fix the script; the game must run 300 frames without errors;
   - "asset not in pak" → the asset is only referenced dynamically by a non-literal path. Add it to
     `ProjectSettings.AlwaysInclude`, or use a literal path in `Assets.Get`;
   - Vulkan validation errors → an engine bug: report it with the log.
5. Export targets the host platform only. Mention that to the user if they asked for another OS.
