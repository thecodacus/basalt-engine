# M17.3 — MarbleMaze, a physics game built by an agent

This directory is the M17.3 acceptance artefact of
[16-ImplementationPlan.md](../../design/16-ImplementationPlan.md): a second sample
game, this one driven by physics rather than by a grid, built through the editor's
agent interface alone, with the game's own tests passing.

| File | What it is |
|---|---|
| `Transcript.md` | Every command the agent ran, in order, with what it answered |
| `tests.txt` | `basaltctl test 'MarbleMaze/*'`, verbatim |
| `play.png` | The running game: the carved maze, four holes, the marble and the goal |
| `play-first-level.png` | The same session before the hole cells lost their floor tiles |

The game itself lives in
[`Tests/Projects/Samples/MarbleMaze/`](../../../Tests/Projects/Samples/MarbleMaze/),
which is where `Tools/run_all_tests.sh` picks sample projects up, so its tests run
with everything else.

## What was built

Tetris (M17.1) is a game about a grid, and its physics never runs. MarbleMaze is
the opposite: a tilt maze where **the physics is the game**. Nothing here fakes a
simulation — the board is a set of real rigid bodies, the marble is a dynamic
sphere, and the player tilts the board and lets gravity do the rest.

- **The maze is carved at run time** by a randomised depth-first search over the
  room cells of a `(2 × Rooms + 1)`² grid (`Random`, seeded per level, so a level
  is the same every time it is played). The result is a *perfect* maze: exactly
  one route between any two rooms, which the tests check by flood fill.
- **The goal is the room farthest from the start**, chosen by a breadth-first
  search over the carved grid, so a level is something to work for rather than
  somewhere the marble happens to roll.
- **The board is tilted, not the gravity vector.** `Board.Transform.EulerAngles`
  is written every fixed step and the static bodies follow their transform
  (07-Physics.md §7.3.1), so the marble rolls under genuine gravity and friction
  and bounces off a wall for a real reason.
- **A hole is a cell with no floor tile.** The marble falls through it, and a
  static trigger body below catches it — because a lone collider gets a static
  body that is never a trigger, so a sensor has to be a body.
- **Four input actions** tilt the board (each bound to two keys, a gamepad axis
  and a D-pad button), plus Restart and Pause.
- **Three levels**, three lives, a clock per level, and a score that rewards a
  fast finish.
- **Sound**: three generated WAVs (a wall bump, a fall, the goal) played with
  `Audio.PlayOneShot`. A headless session has no audio device and `PlayOneShot`
  answers nil there, which the game treats as "sound is a nicety, never a rule".
- **The HUD** is drawn entirely with `UI.DrawRect` and `UI.DrawText`.

## What the agent interface could not do, and what that cost

Four things cost real time, and none of them the game could work around cleanly.
Three are now engine or document fixes.

1. **A script cannot give an entity a mesh, and the engine said so only after
   the entity was already broken.** `AddComponent('Mesh', { Mesh = 'engine://…' })`
   looked like it worked: no error, the entity existed, and it drew nothing.
   `ToFieldValue` sent the string down the vector path, `ReadScriptValue` failed
   on a string, the null it produced decoded as a *valid* invalid handle, and the
   mesh was simply unset. Meanwhile `e.Mesh.Mesh = …` raised
   `Mesh has no field or method 'Mesh'`, so the two ways of writing the same field
   disagreed. The fields table now refuses a field with no script form, with the
   proxy's own message, and validates every key before it adds anything so a
   refused call leaves nothing behind.
   *The fix for the game is the design anyway: a runtime entity gets its mesh from
   a prefab, which is why `Prefabs/{Wall,Floor,Marker,Trigger}.prefab` exist.*
   Covered by *"Scripting: an asset reference is refused by both ways of writing
   it"*, which fails on the old code with the message `no error` where it expects
   a refusal.

2. **A zero-based Lua table has no length.** The grid is `grid[z][x]` for
   `z = 0 …`, so `#grid` is 0 and every loop that built a level ran zero times —
   except the ones that happened to work, because `#` of a table with keys `0…8`
   is implementation-defined rather than 0. Half the board built and half did not,
   which reads as a physics bug. The size is now a field (`GridWidth`).

3. **A seam the game's own update loop overwrites is not a seam.** The first test
   hook was `SetTilt`, which `OnUpdate` called again from the input actions on the
   very next frame, putting the tilt straight back to neutral. The test asserted
   the board was tilted and failed. `HoldTilt`/`ReleaseTilt` now exist for a test
   or a replay to drive the board, and the input path yields to them.

A fourth came from the export rather than the editor: the cooker packs every string literal a script
passes to `Scene.Instantiate`, and the game passes its prefab paths through a one-line helper, so the
literal was one frame further from the scanner than it looks. The packaged game failed at run time
with `'Prefabs/Floor.prefab' is not a prefab asset` while the export itself was clean. The prefabs are
now in the project's `AlwaysInclude`, which is what that field is for.

All four are recorded as pitfalls 13–16 in [`Docs/AgentGuide.md`](../../AgentGuide.md).

## What is verified

`tests.txt` is the whole suite: five cases, driven through the game's own public
methods (`HoldTilt`, `TeleportMarble`, `SetTimeLeft`, `Restart`) rather than
through key presses, so a headless run can reach every state a player can.

- tilting rolls the marble down the slope, in the direction the tilt asks for,
  and returning the tilt to centre levels the board;
- a hole costs a marble and puts the next one back on the board, and the last one
  ends the run;
- the goal trigger advances the level, pays the score, and rebuilds the maze;
- an empty clock ends the run, and restarting clears it;
- the carved grid is a maze: every open cell is reachable from the start, the
  goal is one of them, and most of the grid is wall.