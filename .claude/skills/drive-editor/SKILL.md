---
name: drive-editor
description: Use for any task that needs a running editor: inspecting or editing scenes, assets and scripts, playing, taking screenshots, reading logs, running project tests, or exporting via basaltctl or MCP.
status: planned
---

# Drive the editor

## Start and stop
- `basaltctl start --project <path/Game.bsproj> --headless` waits until the editor is ready.
  Omit `--headless` if a human wants to watch.
- New project: `basaltctl new <dir> --name <Name>`.
- Stop: `basaltctl stop` (add `--force` to discard unsaved changes; prefer `project.save` first).
- Endpoint discovery is automatic from the project folder (`.basalt/rpc.json`).

## Calling commands
- List commands: `basaltctl commands [namespace]` (includes JSON Schemas).
- Raw call: `basaltctl call <method> '<json params>'`, or `@file.json`.
- Generated form: `basaltctl entity create --Name Player --Components '{"Mesh":{"Mesh":"engine://Meshes/Cube"}}'`.
- Many related edits: use `batch` with `"Atomic": true` and `$ref` (e.g. `{"$ref": "0.ID"}`) to
  wire results together. It is one undo step.
- Long jobs (`asset.import`, `test.run`, `export.build`): `basaltctl` waits by default.
  While a `test.run` is going, mutating commands, `play.*` and `input.*` come back `Busy`;
  `test.list`, `job.status` and `editor.getState` still work, so a run can be watched.

## Project tests
- `basaltctl test [<filter>]` runs them and exits 0 only when every test passed. Add
  `--stop-on-failure`, `--test-report <path>` or `--coverage` as needed; a coverage gate that
  fails comes back as a failed job naming the uncovered entries.
- Authoring: `test.list`, then `test.create {Name}` for a template or `test.write {Name, Source}`
  for real source -- `test.write` always writes and then validates, so its `Errors` say what to
  fix. `test.read` reads a file back. A name matches `^[A-Za-z][A-Za-z0-9_]{0,63}$`.
- A test's `Scene` defaults to the project's startup scene and may be any scene by AssetRef.

## References
- Entities: a UUID hex string, `{"Path": "Parent/Child"}`, or `{"Name": "Unique"}`.
- Assets: an assets-relative path (`"Prefabs/Block.prefab"`), a handle, or `engine://...` for built-ins.
- Field names are PascalCase; angles are degrees; distances metres; colours linear RGBA.

## Observation loop (use it after every meaningful change)
1. `basaltctl logs --level warn` and fix every warning and error you caused.
2. `basaltctl screenshot --camera Game --out shot.png`, then look at the image.
3. `basaltctl call scene.tree '{"Components": true}'` to confirm structure.
4. In play mode: `basaltctl call play.runFrames '{"Frames": 120}'`, then screenshot and logs again.
5. Read game state: `basaltctl call lua.eval '{"Code": "return Scene.FindByName(\"Board\"):GetScript().Score"}'`.

## Scripts
- Write with `basaltctl call script.write '{"Path": "Scripts/X.lua", "Source": "..."}'`. The result
  lists syntax errors with line numbers; fix them before playing.
- API reference: `basaltctl call script.apiReference '{"Module": "Physics"}'`.
- Remember: vector fields are copies; destroy is deferred; one script per entity.

## Undo
Every mutating result has `UndoIndex`. Use `editor.undoTo` to roll back.

## Done when
`log.poll` shows no errors you introduced, screenshots look right, and project tests pass.
