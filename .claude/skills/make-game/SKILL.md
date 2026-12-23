---
name: make-game
description: Use when asked to build a game (e.g. "make me a Tetris/platformer/shooter") with the engine, end to end, without human help.
status: active
---

# Build a game end to end

Read `Docs/AgentGuide.md` once (it has full payload examples) and keep the `drive-editor` skill at hand.

1. **Plan (write it down in your reply first).** Core loop, entities, prefabs, input actions,
   scenes, the UI text needed, sounds, and 3–5 testable behaviours.
2. **Project.** `basaltctl new <dir> --name <Name>` → headless editor with a default scene
   (camera, sun, sky).
3. **Settings.** `project.setSettings {Patch: {Settings: {...}}}` — the section goes under
   `Settings`, and the patch replaces an array rather than merging into it (the skeleton's template
   actions are gone once your patch lands). Window title and size, input actions (use actions, not
   raw keys, so tests can inject them), physics layers if needed.
4. **Assets.** Use built-in meshes (`engine://Meshes/Cube|Sphere|Plane|Capsule|Cylinder|Cone|Quad`)
   where possible. Create materials with `asset.create {Type: "Material"}`. To import external
   files (HDRIs from polyhaven.com, sounds you generated as WAV), download them yourself, then call
   `asset.import`.
5. **Prefabs.** Build one entity per reusable object with `entity.create` (with components), then
   `prefab.create`, then delete the original if it isn't needed in the scene.
   **This is the only way a script gets an entity a mesh.** An asset reference is not a field a Lua
   script can write, so `AddComponent('Mesh', { Mesh = … })` raises; anything the game spawns at run
   time is a `Scene.Instantiate('Prefabs/Thing.prefab', pos)` plus a `Transform.Scale`. A unit-cube
   prefab scaled per instance is the usual shape, because a collider scales with its entity.
   An asset named only inside a helper is invisible to the exporter's literal scan, so an export can
   succeed and the packaged game still fail with `'Prefabs/Thing.prefab' is not a prefab asset`. Call
   `Scene.Instantiate` directly, or list the prefab in the project's `AlwaysInclude`.
6. **Scene.** Use `entity.createMany` or `batch` to lay out the static scene. Set the camera
   (orthographic for 2D-style games), lights and `PostProcess`.
7. **Scripts.**
   - Load the API reference (`script.apiReference`) for the modules you need.
   - Write one script per controller entity (e.g. `Board.lua`, `Player.lua`) with `script.write`.
   - Fix all reported errors.
   - Patterns: a state machine in `self.state`; coroutines (`self:StartCoroutine` + `Wait`) for
     timers; `Scene.Instantiate` for spawning; `e:Destroy()` for removal; a `Text` component for
     score, updated from scripts; `Storage` for high scores.
8. **Play loop.** `play.start {Deterministic: true}` → `play.runFrames` → screenshot → logs → fix
   → `play.stop`. Repeat until it plays correctly. Use `input.action` to simulate the player.
   Two things about screenshots: `play.runFrames` leaves the session **paused**, which stops
   `OnUpdate`/`OnLateUpdate` and so a HUD drawn with `UI.DrawRect` with it — resume, or let real time
   run, before you look; and the overlay's screen size is the swap chain's, which is only as fresh as
   the last viewport measurement, so a HUD captured right after `play.start` can be laid out for a
   1×1 screen and drawn as a smear in the corner. Take the shot again before believing the game
   cannot draw.
9. **Tests.**
   - Write `Tests/<Behaviour>.test.lua` files using `Test.PressAction`, `Test.WaitUntil` and
     assertions on script state.
   - Expose test hooks on your scripts (e.g. `Board:DebugFillRow`) — and make sure the game's own
     `OnUpdate` does not overwrite them the next frame. A hook that polls input into the same field
     needs a separate hold (`HoldTilt` beside `SetTilt`) that the input path yields to.
   - Call a method with a colon. `game.WallCount()` passes no `self`, and fails somewhere else.
   - A zero-based table has no `#`; keep its size in a field.
   - Run `basaltctl test '<Name>/*'`; all must pass. The filter matches the test names
     (`MarbleMaze/TiltingRollsTheMarbleDownhill`), not the file name.
   - When a case fails, decide whether the game or the test is wrong before changing anything. A
     tetromino does not land flat, a long piece cannot drop into a one-cell gap, and a bag's worth of
     pieces is the piece on the board plus the next six — all three have produced confident, wrong
     assertions.
10. **Save and export.**
    - `project.save`;
    - `export.validate`, and fix everything it reports;
    - `basaltctl export`; the smoke test must pass.
11. **Report** to the user: what was built, how to play (controls), the test results, and the
    exported executable path.

## Rules
- Never leave errors in `log.poll`.
- Never claim a feature works without a screenshot or a passing test showing it.
- Keep the game's scripts readable: PascalCase classes, camelCase locals, comments on non-obvious rules.
