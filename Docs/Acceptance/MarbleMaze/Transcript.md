# The commands, in order

`basaltctl` talking to a headless editor opened on
`Tests/Projects/Samples/MarbleMaze/MarbleMaze.bsproj`. Every payload below is what
was actually sent; the answers are abridged to the fields that mattered.

## 1. The project

```
basaltctl new Tests/Projects/Samples/MarbleMaze --name MarbleMaze --headless
```

```json
{"StartupScene":"Scenes/Main.scene","Scenes":["Scenes/Main.scene"]}
```

Three root entities come with the startup scene — `Main Camera` `4c5a401177503267`,
`Directional Light` `0c983f3d5ed3d73f`, `Sky Light` `33290feb230cb201` — and the
scene handle is `5202032d10a60565`.

## 2. The input map

`project.setSettings` takes a patch that **replaces** arrays, so the whole
`Settings.Input.Actions` list is sent at once. Four discrete tilt actions rather
than one axis action: `Input::GetActionValue` returns `abs(axis)` and a binding is
sign-blind, so a single axis action cannot express a direction.

```
basaltctl call project.setSettings '{"Patch":{"Settings":{"Input":{"Actions":[
  {"Name":"TiltLeft","Bindings":[{"Kind":"Key","Value":"Left"},{"Kind":"Key","Value":"A"},
      {"Kind":"GamepadAxis","Value":"LeftX","Threshold":-0.5},{"Kind":"GamepadButton","Value":"DpadLeft"}]},
  ... TiltRight, TiltUp, TiltDown ...
  {"Name":"Restart","Bindings":[{"Kind":"Key","Value":"R"},{"Kind":"GamepadButton","Value":"Back"}]},
  {"Name":"Pause","Bindings":[{"Kind":"Key","Value":"Escape"},{"Kind":"GamepadButton","Value":"Start"}]}]}}}}'
```

```json
{"Applied":["Settings.Input"],"UndoIndex":0}
```

## 3. The script

`Assets/Scripts/MarbleMaze.lua` was written straight into the project; the editor's
file watcher imported it and wrote the `.meta` sidecar, giving handle
`0bdf629069dd87dc`. The three WAVs were written the same way.

## 4. The marble

```
basaltctl call entity.create '{"Name":"Marble","Components":{
  "Transform":{"Translation":[-3,0.35,-3],"Scale":[0.6,0.6,0.6]},
  "Mesh":{"Mesh":"engine://Meshes/Sphere"},
  "SphereCollider":{"Radius":0.5,"Friction":0.6,"Restitution":0.15},
  "RigidBody":{"Type":"Dynamic","Mass":0.5,"LinearDamping":0.6,"AngularDamping":0.6,
               "ContinuousDetection":true},
  "Script":{"Script":"0bdf629069dd87dc"}}}'
```

```json
{"ID":"1d0368fe1c50d442","Path":"Marble","UndoIndex":1}
```

```
basaltctl call scene.save '{"Overwrite":true}'
```

## 5. The first play session

```
basaltctl call play.start '{"Deterministic":true}'   -> {"State":"Playing"}
basaltctl screenshot --out /tmp/mm1.png
```

The HUD and the marble were there. **The maze was not.** Nothing the script built
at run time drew, and the marble fell through the floor.

`lua.eval` showed the board was in the scene, with its children, their world
positions, their `RigidBody.Type` and their `BoxCollider.HalfExtents` all correct —
and `Marble`'s own `y` settling at 0.30, i.e. **resting on a floor that existed**.
So the physics was fine and only the rendering was not, which put the fault in the
`Mesh` component rather than in the scene.

A probe entity created through `lua.eval` did not draw either. That is the
observation that turned into pitfall 13: a mesh reference written from Lua never
reached the field, and the engine raised nothing.

## 6. The prefabs

With the mesh reference understood as prefab-only, four prefabs were built in the
editor — `Prefabs/Wall.prefab`, `Prefabs/Floor.prefab`, `Prefabs/Marker.prefab`,
`Prefabs/Trigger.prefab` — each a source entity, a `prefab.create`, and an
`entity.destroy` of the source:

```
basaltctl call entity.create '{"Name":"WallSource","Components":{
  "Transform":{"Scale":[1,0.5,1]},
  "Mesh":{"Mesh":"engine://Meshes/Cube","Materials":["Materials/Wall.mat"],
          "CastShadows":true,"ReceiveShadows":true},
  "BoxCollider":{"HalfExtents":[0.5,0.5,0.5],"Friction":0.4,"Restitution":0.1},
  "RigidBody":{"Type":"Static","Layer":"Static"}}}'
basaltctl call prefab.create '{"Entity":{"ID":"3ce56a3a82c1f16d"},"Path":"Prefabs/Wall.prefab"}'
basaltctl call entity.destroy '{"Entity":{"ID":"3ce56a3a82c1f16d"}}'
```

Four materials came from `asset.create` with a `Data` block:

```
basaltctl call asset.create '{"Type":"Material","Path":"Materials/Wall.mat","Overwrite":true,
  "Data":{"BaseColor":[0.92,0.80,0.55,1.0],"Roughness":0.7,"Metallic":0.0}}'
```

`BaseColor` wants four numbers; `[0.35,0.55,0.85]` is refused with
`/BaseColor: expected array of 4 numbers`.

The script's builders became `Scene.Instantiate('Prefabs/Wall.prefab', …)` plus a
`Transform.Scale`, and the marble's material came through
`component.set … {"Fields":{"Materials":["Materials/Marble.mat"]}}`.

The next screenshot showed the whole maze.

## 7. Two more the screenshots found

- The holes were not holes: the floor loop tested `~= '#'`, and a hole cell holds
  `'o'`, so every hole got a floor tile. Now only `'.'` cells are floored.
- The goal trigger was a box at `y = -0.3` with a 0.4 height, so its top was
  0.1 below the floor and a marble resting on that floor never touched it. It is
  now centred on the floor, which is where a marble rolling across it is.

Both were found by a test that asserted the game's rules rather than by looking,
and both are the kind of thing a screenshot cannot show.

## 8. The tests

```
basaltctl test 'MarbleMaze/*'
```

The filter matches the *test* names (`MarbleMaze/TiltingRollsTheMarbleDownhill`),
not the file name, so `basaltctl test MarbleMaze` answers
`no test matched 'MarbleMaze'`. The first run:

```
FAIL MarbleMaze/AFallInAHoleCostsALife: a hole costs a marble: actual 3, expected 2 (31 frames)
FAIL MarbleMaze/ReachingTheGoalMovesOnToTheNextLevel: the goal trigger advances the level: actual 1, expected 2 (31 frames)
FAIL MarbleMaze/TheCarvedLevelIsAMazeRatherThanAnOpenField: the grid is an odd number of cells: actual 0, expected 1 (1 frames)
FAIL MarbleMaze/TiltingRollsTheMarbleDownhill: tilting right drops the +X edge (41 frames)
PASS MarbleMaze/RunningOutOfTimeEndsTheGame (31 frames, 0.520 s)
1 of 5 test(s) passed
```

Three of those four were the game (pitfalls 13–15 and the two above); one was the
test, which asked `game.WallCount()` with a dot and so called the method with no
`self`. `basaltctl test` is worth the round trip: every failure named the rule
that was wrong rather than the line that crashed.

## 9. The export

`Samples/` is globbed by the export smoke test, so MarbleMaze had to package. The
first attempt passed the export and failed the packaged game:

```
MarbleMaze: Smoke test failed: frames=120 errors=1 faulted=1
  first="Script: Scripts/MarbleMaze.lua:241: Scene.Instantiate: 'Prefabs/Floor.prefab' is not a prefab asset"
```

04-AssetSystem.md §4.6.1 rule 3 packs the string literals a script passes to
`Assets.Get`, `Scene.Instantiate` and `Scene.Load` — and this game passes its
prefab paths through a one-line helper, so `Scene.Instantiate` receives a variable
and the scanner never sees the path. The four prefabs went into the project's
`AlwaysInclude`, which is the field §4.6.1 rule 2 provides for exactly this:

```
basaltctl call project.setSettings '{"Patch":{"AlwaysInclude":["381e456f7354e5f2","62a3ffbc1a02d19d","6148e2ced1e51e45","43fdfb6a3513e238"]}}'
```

```json
{"UndoIndex":1}
```

`Export: sample games smoke test passes` then covers all three samples.