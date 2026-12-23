# Basalt agent guide

For an agent that builds a game with Basalt. It assumes you can run a shell command and read a
JSON reply; everything here is done through `basaltctl` (or the same commands over MCP). The
generated references sit beside this file:

- [`AgentCommands.md`](AgentCommands.md) — every RPC command, its params schema, its result schema
  and an example. This is the authority on payloads; this guide is the authority on *order*.
- [`ScriptingAPI.md`](ScriptingAPI.md) — every Lua function, with its signature and an example.
- `basaltctl commands --schemas` — the same schemas, machine-readable, from the editor that is
  running right now.

Skills in `.claude/skills/` turn this guide into procedures: `drive-editor` for the running editor,
`make-game` for building a game end to end, `export-game` for shipping one.

---

## 1. Quick start

Start an editor, make a project, and look at it:

```bash
basaltctl new ~/Games/MyGame --name MyGame --headless     # → {"Project":{"Name":"MyGame","Path":"…"}}
basaltctl screenshot --out /tmp/first.png                 # → /tmp/first.png
basaltctl logs --level warn                               # → {"Records":[]}
basaltctl stop --force
```

`basaltctl new` creates the project, starts a headless editor on it and waits for it. The editor
stays running until you stop it, and every later `basaltctl` finds it through the connection-info
file it wrote (override with `--endpoint` or `--project`). A new project's scene has three
entities: `Main Camera`, `Directional Light` and `Sky Light`, and it renders.

Add something and look again:

```bash
basaltctl entity create --Name Player --Components '{"Transform":{"Translation":[0,1,0]},"Mesh":{"Mesh":"engine://Meshes/Cube"}}'
basaltctl screenshot --out /tmp/cube.png
```

`entity create` prints the new entity's `ID`. Every command that takes an entity accepts that ID,
a `Name`, a `Path` (`Player/Child`) or a `Tag`; an ambiguous reference is an error, not a guess.

When you are done: `basaltctl stop --force`. An editor you leave running keeps a window and a
project lock; `basaltctl status` tells you what is running.

---

## 2. Conventions

These are the engine's rules, not this guide's preferences. Getting them wrong is the usual reason
a scene looks wrong.

| Thing | Rule |
|---|---|
| Handedness | Right-handed, **+Y up**, **−Z forward** |
| Units | **Metres**. A cube mesh is 1 m on a side, so `Scale [1,1,1]` is a 1 m cube |
| Angles on the wire | **Degrees**. Quaternions are `[x, y, z, w]` |
| Colours | Linear RGB(A) in `[0,1]`. A texture marked sRGB is converted on load; do not pre-convert |
| Asset references | A project-relative path (`Materials/I.mat`), an `AssetHandle` (a UUID), or `engine://…` for built-ins. Never an absolute path |
| Built-in meshes | `engine://Meshes/Cube`, `Sphere`, `Plane`, `Capsule`, `Cylinder`, `Cone`, `Quad` |
| Assets on disk | `Assets/<Type>/…`. The importer writes a `.meta` sidecar holding the handle; the pair moves together |
| Scenes | `Assets/Scenes/*.scene`; a project opens one at a time |
| Scripts | `Assets/Scripts/*.lua`, **one script class per entity**. A script file returns its class table |
| Editor mutations | Every change goes through an undoable command, so `editor.undo` always works — including for agent-made changes |

Entities are referenced by UUID across frames; a name is only good while nothing is renamed. A
component reference (in C++ or in a script) is invalidated by *any* component added anywhere —
re-fetch it, never hold it.

---

## 3. The observation loop

Build a little, then look. Never assume a change worked.

```bash
basaltctl call play.start '{"Deterministic":true,"StartPaused":true}'   # → {"State":"Paused"}
basaltctl call play.runFrames '{"Frames":120}'                          # → {"Frame":120,"Errors":[]}
basaltctl screenshot --camera Game --size 1280x720 --out /tmp/f120.png  # then LOOK at it
basaltctl call log.poll '{"After":0,"MinLevel":"Warn"}'                 # → {"Records":[],"Next":57}
basaltctl call lua.eval '{"Code":"return Scene.FindByName(\"Player\").Transform.Translation.y","Context":"Play"}'
basaltctl call play.stop                                                # → {"State":"Edit","ScriptErrors":0}
```

The order matters:

1. **Screenshot, then look at it.** A screenshot is a PNG you can read; do not describe it from
   memory of what you asked for. `--camera Game` renders through the scene's camera (what the
   player sees); the default is the editor camera.
2. **Poll the log.** `MinLevel` `Warn` is the right filter for a play session: a warning is a
   thing the engine noticed and worked around, and it is where asset problems show up.
   `log.poll`'s `Next` is the cursor for the next call, so a loop over it never re-reads.
3. **Read state with `lua.eval`** in `Context: "Play"`. It is read-only in Edit, and in Play it
   runs in the game's own sandbox.
4. **Fix, then repeat.** `script.write` hot-reloads, so you can fix a script mid-session.

A deterministic session advances by a fixed delta, so `play.runFrames` means the same thing on
every machine — which is what makes a screenshot comparable and a test repeatable.

---

## 4. A whole game, in order

The `make-game` skill has the checklist. The shape every game follows:

1. **Plan and write it down**: core loop, entities, prefabs, input actions, scenes, the UI text,
   sounds, and 3–5 behaviours you will test.
2. **Project and settings**: `basaltctl new`, then `project.setSettings` for the window and the
   input actions. Use *actions*, never raw keys, so tests can inject them.
3. **Assets**: built-in meshes where you can; `asset.create` for materials; `asset.import` for
   anything you downloaded.
4. **Prefabs** for anything you spawn more than once: `entity.create` → `prefab.create` → delete
   the original.
5. **Scene layout**: `entity.createMany` (or `batch` when it must be atomic) for the static parts.
6. **Scripts**: `script.write`, one file per controller, and fix every error it reports.
7. **Play loop** (section 3) until the game plays.
8. **Tests**: `test.write` per behaviour, then `basaltctl test` until all pass.
9. **Ship**: `project.save`, `export.validate`, `basaltctl export`.

### 4.1 Input actions

The `Actions` array is replaced whole, so send all of them at once:

```bash
basaltctl call project.setSettings '{"Patch":{"Settings":{
  "Window":{"Title":"My Game","Width":1280,"Height":720},
  "Input":{"Actions":[
    {"Name":"MoveLeft","Bindings":[{"Type":"Key","Key":"Left"},{"Type":"Key","Key":"A"}]},
    {"Name":"MoveRight","Bindings":[{"Type":"Key","Key":"Right"},{"Type":"Key","Key":"D"}]},
    {"Name":"Fire","Bindings":[{"Type":"Key","Key":"Space"},{"Type":"Mouse","Button":"Left"}]}]}}}}'
```

An action you have not sent yet does nothing until the project is reopened, so send them all in
one call at the start.

### 4.2 A script, and how it is wired up

```lua
-- Assets/Scripts/Player.lua
local Player = {}

-- Declared properties show up in the inspector and can be set per entity by the
-- scene, which is how one script drives several entities differently.
Player.Properties = {
	Speed = { Type = "Float", Default = 5.0 }, -- metres per second
	Health = { Type = "Int", Default = 100 },
}

function Player:OnUpdate(dt)
	local move = Vec3.Zero
	if Input.IsActionDown("MoveLeft") then move.x = move.x - 1 end
	if Input.IsActionDown("MoveRight") then move.x = move.x + 1 end

	-- A vector field is a copy: change the copy, then assign the whole thing back.
	local position = self.Entity.Transform.Translation
	position.x = position.x + move.x * self.Speed * dt
	position.z = position.z + move.z * self.Speed * dt
	self.Entity.Transform.Translation = position
end

return Player
```

```bash
basaltctl call script.write '{"Path":"Scripts/Player.lua","Source":"<the file>"}'   # → {"Ok":true,…}
basaltctl component add --Entity Player --Component Script \
  --Fields '{"Script":"Assets/Scripts/Player.lua"}'
```

`script.write` answers `Ok` plus, when the file does not parse or a declared property is wrong,
the line and column of every problem. Fix those and write again; do not move on with `Ok: false`.

The script is addressed by its **project-relative** path in the `Script` component (`Assets/…`),
and by the same path in `script.write`'s `Path` without the `Assets/` prefix — `script.write`'s
`Path` is relative to the project's `Assets` directory.

---

## 5. Recipes

### 5.1 Top-down controls (actions + `CharacterController`)

```bash
basaltctl component add --Entity Player --Component CharacterController \
  --Fields '{"Height":1.8,"Radius":0.4,"MaxSlopeAngle":45,"StepHeight":0.3,"Layer":"Default"}'
```

```lua
local MoveSpeed = 5.0 -- metres per second

function Player:OnUpdate(dt)
	local direction = Vec3.Zero
	if Input.IsActionDown("MoveLeft") then direction.x = direction.x - 1 end
	if Input.IsActionDown("MoveRight") then direction.x = direction.x + 1 end
	if Input.IsActionDown("MoveForward") then direction.z = direction.z + 1 end
	if Input.IsActionDown("MoveBack") then direction.z = direction.z - 1 end

	-- Move takes a VELOCITY for the next fixed step, not a displacement, and ignores the
	-- vertical component: gravity is the character's own.
	self.Entity.CharacterController:Move(direction * MoveSpeed)
	if Input.IsActionPressed("Jump") and self.Entity.CharacterController.IsGrounded then
		self.Entity.CharacterController:Jump(6.0)
	end

	-- Face where you are going, without changing what the collider is doing.
	if direction:LengthSquared() > 0 then
		self.Entity.Transform.Rotation = Quat.LookRotation(direction)
	end
end
```

`Move` asks for the movement and the controller resolves it against the world, so the character
slides along walls instead of tunneling into them. Read `IsGrounded` and `GetVelocity()` rather
than guessing from position; `GravityFactor` scales the world's gravity for this character only.

### 5.2 A physics puzzle (rigid bodies and triggers)

```bash
basaltctl component add --Entity Crate --Component RigidBody --Fields '{"Mass":2.0,"LinearDamping":0.05}'
basaltctl component add --Entity Crate --Component BoxCollider --Fields '{"Size":[1,1,1]}'
basaltctl component add --Entity Goal --Component BoxCollider --Fields '{"Size":[2,0.2,2],"IsTrigger":true}'
```

```lua
function Crate:OnTriggerEnter(other)
	if other.Name == "Goal" then
		Log.Info("crate reached the goal")
		self.Entity.RigidBody:SetLinearVelocity(Vec3.Zero)
	end
end
```

The `other` of a collision or trigger callback **is the entity**, not a wrapper: `other.Name`,
`other.Transform`, `other:GetComponent(...)`. Physics runs inside the engine's fixed step and
contacts are delivered after it, so a callback never runs in the middle of a simulation step. To
move a dynamic body, set its velocity or add a force; writing its transform teleports it.

`AddForce`, `AddForceAtPosition`, `AddTorque`, `SetLinearVelocity`, `SetAngularVelocity`, `WakeUp`
and `Sleep` are all on `RigidBody`; `IsSleeping` and `GetLinearVelocity()` are the reads.

### 5.3 Score and menu UI (`UI.DrawRect` + a hit test)

```lua
function Hud:OnLateUpdate()
	local width, height = UI.GetScreenSize()
	UI.DrawRect(0, height - 48, width, 48, Color(0, 0, 0, 0.5))
	UI.DrawText("Score " .. self.Score, 24, height - 40, 28, Color.White)

	if self.MenuOpen then
		UI.DrawRect(width * 0.5 - 160, height * 0.5 - 60, 320, 120, Color(0.1, 0.1, 0.12, 0.95))
		local text = "Resume"
		local textWidth, textHeight = UI.MeasureText(text, 32)
		-- Centre the label, then hit-test the same rectangle the label was measured for.
		UI.DrawText(text, width * 0.5, height * 0.5 - textHeight * 0.5, 32, Color.White, nil, "Center")
		if Input.IsMouseButtonPressed(Mouse.Left) then
			local x, y = Input.GetMousePosition()
			local left, top = width * 0.5 - 80, height * 0.5 - textHeight
			if x >= left and x <= left + textWidth and y >= top and y <= top + textHeight then
				self.MenuOpen = false
			end
		end
	end
end
```

UI is drawn in **logical pixels** with the origin at the top-left, and `OnLateUpdate` is the last
chance before the frame is presented. A `Text` *component* is the cheaper choice for something
that never moves and needs no per-frame work; `UI.DrawText` is for anything dynamic.

### 5.4 Scene switching (`Scene.Load` + a `Game` table)

```lua
-- Assets/Scripts/Game.lua: the one script that survives, on the entity that owns the session.
function Game:OnUpdate(dt)
	if Input.IsActionPressed("Quit") then Scene.Load("Scenes/Title.scene") end
end
```

`Scene.Load` is a request: it happens after the frame, and a second call in the same frame replaces
the first. Everything in the outgoing scene is destroyed, so keep persistent state in `Storage` or
on a `DontDestroyOnLoad` entity, and pass a level index through `Storage.Set` rather than trying to
carry objects across.

### 5.5 High scores (`Storage`)

```lua
function Game:OnCreate()
	self.HighScore = Storage.Get("HighScore", 0)
end

function Game:EndGame(score)
	if score > self.HighScore then
		Storage.Set("HighScore", score)
		Storage.Save() -- otherwise it is lost when the game closes
	end
end
```

`Storage` is the sandbox's only persistent store: it is a key-value table in the user's config
directory, it survives between runs, and `Get` hands back a copy. `Storage.Save` is explicit, so a
game that forgets it loses the score.

---

## 6. Testing a game

One file per behaviour, written with `test.write` (which says whether the file is a valid test
before you run it). `Name` is the file's name; `Tests` is a table of named cases, each of which runs
in its own frame loop:

```lua
-- Tests/Score.test.lua
return {
	Scene = "Scenes/Main.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Board" },

	Tests = {
		AClearScores = function()
			local board = Scene.FindByName("Board"):GetScript()
			Test.Assert(board ~= nil, "the scene's script instance is there to read")

			board:DebugFillRow(0, 4) -- row 0 full except column 4
			Test.PressAction("HardDrop")
			Test.WaitUntil(function() return board.LinesCleared > 0 end, 120)

			Test.AssertEqual(board.LinesCleared, 1)
			Test.AssertEqual(board.Score, 100)
			Test.Screenshot("after_clear")
		end,
	},
}
```

```bash
basaltctl test                        # every test in the project
basaltctl call test.run '{"Name":"Score"}'   # one file
```

Write the tests against **actions and script state**, never against pixels: `Test.PressAction`,
`Test.WaitUntil` and `Test.Assert*` are what make a test survive a refactor. `Test.Screenshot` is
for the record, not for the assertion. Expose a small debug hook on the script (`DebugFillRow`
above) rather than driving the game through private state.

A test that fails names the assertion and the frame it failed on. Run it again with the editor's
log at `Warn` before changing anything: the reason is usually there.

---

## 7. Shipping

```bash
basaltctl call project.save
basaltctl call export.validate     # → {"Ok":true,"Errors":[],"Warnings":[]}
basaltctl export                   # validate → cook → pak → layout → smoke test
```

`export.validate` is cheap and it is the one that tells you an asset is missing or a script
references a path that does not exist. Fix everything it reports before exporting. The last line
of `basaltctl export` names the package; the smoke test runs the packaged game for a few seconds
and fails the export if it does not start.

An exported game reads its assets from a `.pak`, so anything it needs must be *reachable from the
scene or from a literal path in a script*. An asset only referenced through a computed path is not
packed — say so with `AlwaysInclude` rather than hoping.

---

## 8. Pitfalls

Every one of these has cost someone an afternoon.

1. **Lua vectors are copies.** `local t = e.Transform.Translation; t.x = 1` changes nothing.
   Assign the whole vector back: `e.Transform.Translation = t`.
2. **Destroy is deferred.** `e:Destroy()` removes the entity at the end of the frame; it is still
   valid — and still in the scene — until then. Do not reuse a destroyed entity's identity, and do
   not assume a child is gone because its parent was destroyed in the same frame.
3. **One script class per entity.** Two scripts on one entity is not a thing; put the second
   behaviour in the same class or in a child entity.
4. **Component references go stale.** Adding a component anywhere invalidates every reference.
   Re-fetch after `AddComponent`, and never cache one across frames.
5. **Tests must be deterministic.** Start the session with `Deterministic: true` and advance it
   with `play.runFrames`; anything that depends on wall-clock time will pass on your machine and
   fail in CI.
6. **A computed asset path is not packed.** The exporter's scan follows literal paths. Use
   `AlwaysInclude` for anything reached dynamically.
7. **Downloaded files are imported, not copied.** `asset.import` runs the importer and writes the
   `.meta`; copying a file into `Assets/` without `asset.refresh` leaves the project not knowing it
   exists.
8. **Actions, not keys.** A game that reads `Input.IsKeyDown(Key.Space)` cannot be tested, because
   a test injects actions.
9. **A missing asset is a warning, not a crash.** That is why a pink box or an empty scene is
   usually an asset problem: read `log.poll` before you read the renderer.
10. **Do not fight the editor.** If a command is refused, the reply says why (`InvalidState`,
    `ValidationFailed`, …). Read it; it is more specific than anything you can infer from a
    screenshot.
11. **The overlay's screen size is the renderer's output size, and that is only as fresh as the last
    viewport measurement.** `UI.GetScreenSize()` answers whatever `SceneRenderer::BeginOverlayFrame`
    was given, which is the swap chain's size — so a HUD drawn immediately after `play.start` or a
    resize can be laid out for a 1×1 screen and drawn as a smear in the corner, then be correct a few
    seconds later with no change to the game. Take the screenshot again before believing the game
    cannot draw. A headless capture also renders with `overlays=false` for the *editor's* view; a play
    session's overlay is part of the game and does appear.
12. **`play.runFrames` leaves the session paused.** §10.5.1's step pauses first, so the queued frames
    are the only ones that advance — and a paused scene runs no `OnUpdate`, `OnLateUpdate` or
    `OnFixedUpdate`, so a HUD stops drawing and a screenshot after a step shows nothing. `input.action`
    does not pause; a session left to real time does not either.
13. **A script cannot give an entity a mesh.** An asset reference is not a field a script can write, so
    `AddComponent('Mesh', { Mesh = … })` raises and `e.Mesh.Mesh = …` raises; a mesh or material comes
    from a prefab (`entity.create` in the editor, `prefab.create`, then `Scene.Instantiate` at run
    time). Before this was checked, the fields table wrote a null through the decoder, which is a valid
    handle, so the entity was created, nothing raised, and it simply drew nothing — a renderer bug
    until you looked at the script that built it.
14. **A zero-based Lua table has no length.** A grid built as `grid[z][x]` for `z = 0 …` reports `#`
    of 0 or something implementation-defined, so the loops that build a level silently do nothing. Keep
    the size in a field and iterate `for z = 0, size - 1`.
15. **A seam the game's own update loop overwrites is not a seam.** A test hook that sets state which
    `OnUpdate` then recomputes from input passes no test and fails the next one for a reason that
    points somewhere else. Give the test its own entry point (`HoldTilt` beside `SetTilt`) and make the
    input path yield to it.
16. **An asset named inside a helper is invisible to the exporter.** The cooker packs what the scene
    graph references, what the project lists in `AlwaysInclude`, and every string literal a script
    passes to `Assets.Get`, `Scene.Instantiate` or `Scene.Load` — a *literal*, at the call. Wrap that
    call in `self:Instantiate('Prefabs/Floor.prefab', …)` and the literal is one frame further away
    than the scanner looks, so the export succeeds and the packaged game fails at run time with
    `'Prefabs/Floor.prefab' is not a prefab asset`. Either call the API directly or put the asset in
    the project's `AlwaysInclude`.

---

## 9. Where to go next

- `.claude/skills/make-game/SKILL.md` — the end-to-end procedure, including what to report.
- `.claude/skills/drive-editor/SKILL.md` — the running editor: play mode, gizmos, preferences,
  screenshots, logs, and the conventions for driving it.
- `.claude/skills/export-game/SKILL.md` — packaging, the smoke test, and what to do when it fails.
- [`Docs/design/11-AgentControl.md`](design/11-AgentControl.md) §11.8 — a complete Tetris build,
  step by step, with every payload. It is the acceptance scenario for the agent interface, and the
  closest thing to a worked example of everything above.
- [`Tests/Projects/Samples/Tetris/`](../Tests/Projects/Samples/Tetris/) — that build, finished: one
  Lua script on one entity, the project's own five tests, and its sound clips.
  [`Docs/Acceptance/Tetris/Transcript.md`](Acceptance/Tetris/Transcript.md) is the command-by-command
  record of building it, including the four test failures it hit and why each one was the test that
  was wrong.