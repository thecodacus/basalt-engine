# M17.1 transcript — building Tetris through the agent interface

The brief was "build me a Tetris game" with `AGENTS.md` and the skills as the only
other reading. Everything below is a command the agent ran against a running
editor, in order, with the answer it got. Nothing was written by hand into the
engine or the build; the only files edited outside the editor's own commands are
the ones `script.write` and `test.write` wrote.

Shell shorthand: `ctl` is

```sh
build/debug/bin/basaltctl --endpoint Tests/Projects/Samples/Tetris/.basalt/rpc.json
```

and every `call` passes its parameters as a JSON file because the payloads are
large.

## 1. Read the specification first

```
$ sed -n '/### M17/,/^## 16.4/p' Docs/design/16-ImplementationPlan.md
```

M17.1 asks for movement, rotation with SRS wall kicks, line clears, scoring,
levels, game over, high score and sound, built with `basaltctl`/MCP only, with
the transcript archived here and at least three passing game tests.

Then `Docs/AgentGuide.md`, `Docs/design/09-Scripting.md` §9.6.12 (input actions),
§9.6.15 (Storage), §9.6.16 (the UI overlay) and `Docs/ScriptingAPI.md` for the
exact signatures. The Breakout sample
(`Tests/Projects/Samples/Breakout/`) is the shape a sample project has: a
`.bsproj`, a scene, one script, and `Tests/*.test.lua`.

## 2. The sound files

Five short tones, generated once, because the game needs a clip per event and the
repository ships no licensed audio:

```
$ python3 - <<'EOF'   # 44.1 kHz mono 16-bit, an exponential decay per tone
wave 'Move.wav'       880 Hz, 50 ms
wave 'Rotate.wav'     1320 Hz, 70 ms
wave 'Lock.wav'       220 + 330 Hz, 90 ms
wave 'LineClear.wav'  660 + 880 + 1320 Hz, 250 ms
wave 'GameOver.wav'   110 + 165 Hz, 600 ms
EOF
```

They go into `Tests/Projects/Samples/Tetris/Assets/Audio/` and the editor imports
them when it opens the project (`Audio/Move.wav.meta` and siblings appear on
their own).

## 3. The project

```
$ basaltctl new Tests/Projects/Samples/Tetris --name Tetris --headless --wait 90
{"BuildConfig":"Debug", ... "Project":{"Name":"Tetris","Path":".../Tetris.bsproj"}, "PlayState":"Edit"}
```

The skeleton arrives with a `Main.scene` (camera, sun, sky), a `.gitignore`, a
`.luarc.json`, and a template input map of `MoveLeft`/`MoveRight`/`MoveUp`/
`MoveDown`/`Jump`/`Fire`/`Pause`.

## 4. The input map

A Tetris needs its own actions, and an agent that drives the game needs them by
name rather than by key:

```
$ ctl call project.setSettings '{"Patch":{"Settings":{"Input":{"Actions":[ ... ]}}}}'
{"UndoIndex":1}
```

| Action | Keys | Gamepad |
|---|---|---|
| `MoveLeft` | Left, A | DpadLeft, axis LeftX ≤ −0.5 |
| `MoveRight` | Right, D | DpadRight, axis LeftX ≥ 0.5 |
| `SoftDrop` | Down, S | DpadDown, axis LeftY ≤ −0.5 |
| `RotateCW` | Up, X | B |
| `RotateCCW` | Z | Y |
| `HardDrop` | Space | A |
| `Restart` | R | Back |
| `Pause` | Escape | Start |

Two refusals on the way, both worth knowing: the patch is `{"Patch": {...}}`, and
inside it a settings section goes under `"Settings"`.

```
$ ctl call project.setSettings '{"Input":{...}}'
{"code":-32003,"message":"'Input' is not a project setting; a settings section goes under 'Settings'"}
```

## 5. The game

```
$ ctl call script.write '{"Path":"Scripts/Tetris.lua","Source":"..."}'
{"Errors":[],"Handle":"768b061ad1a414fc","Ok":true,"Path":"Scripts/Tetris.lua"}
```

The script is `Assets/Scripts/Tetris.lua` and holds the whole game: the seven
shapes in four rotation states each, the two SRS kick tables, the 7-bag, gravity,
the clear and score tables, the ghost piece, and the overlay drawing. Every rule
is a method on the instance — `Move`, `Rotate`, `StepDown`, `HardDrop`, `Lock`,
`ClearLines`, `FillRow`, `Reset` — because that is what makes the game testable
headless, and `OnUpdate` is nothing but the input actions calling them.

## 6. The entity

```
$ ctl call entity.create '{"Name":"Game","Components":{"Script":{"Script":"768b061ad1a414fc"}}}'
{"Clamped":[],"ID":"4c30b5d63bd6c78d","Path":"Game","UndoIndex":2}

$ ctl call scene.save '{"Overwrite":true}'
{"Handle":"75bd8f25b8935e4f","Path":"Scenes/Main.scene"}
```

## 7. The tests

```
$ ctl call test.write '{"Name":"Tetris","Source":"..."}'
{"Errors":[],"Name":"Tetris","Ok":true,"Path":"Tests/Tetris.test.lua"}

$ ctl test
FAIL Tetris/AFullRowClearsAndScores: the cells above the cleared row dropped into it: actual 0, expected 4 (1 frames)
FAIL Tetris/PieceFallsAndLocksOnTheFloor: four cells came to rest on the bottom row: actual 2, expected 4 (31 frames)
PASS Tetris/RotationAgainstTheWallKicks (1 frames, 0.000 s)
FAIL Tetris/TheSevenPiecesAllComeUp: the 7-bag dealt every piece before it dealt any twice: actual 6, expected 7 (1 frames)
FAIL Tetris/TheStackReachingTheTopEndsTheGame: Scripts/Tetris.lua:191: attempt to index a nil value (local 'piece') (1 frames)
1 of 5 test(s) passed
```

Four failures, and every one of them was the test being wrong rather than the
game:

- **"four cells came to rest on the bottom row: actual 2"**. A J, L, S, T or Z
  piece does not land flat: only part of it touches the bottom row. The honest
  assertion is that the board gained exactly four cells, which is what the
  rewritten test counts.
- **"the cells above the cleared row dropped into it: actual 0"**. A four-long
  piece cannot be dropped into a one-cell gap from above; it rests on the row.
  The rewritten test stands a vertical I over the gap and locks it, and puts a
  marker in the row above so the shift is visible.
- **"the 7-bag dealt every piece … actual 6"**. The test read `Next` seven times
  while the bag had already dealt one piece to the board, so the seventh read came
  from the *second* bag. The rewritten test counts the piece on the board plus the
  next six.
- **"attempt to index a nil value (local 'piece')"**. The test set `Piece = nil`
  and then called `Lock`, which reads the piece. The rewritten test fills three
  columns near the top instead, which blocks every spawn position without making
  any row full — so nothing clears and the game really does end.

```
$ ctl test
PASS Tetris/AFullRowClearsAndDropsTheRowsAbove (1 frames, 0.001 s)
PASS Tetris/PieceFallsAndLocksOnTheFloor (21 frames, 0.330 s)
PASS Tetris/RotationAgainstTheWallKicks (1 frames, 0.000 s)
PASS Tetris/TheSevenPiecesAllComeUp (1 frames, 0.000 s)
PASS Tetris/TheStackReachingTheTopEndsTheGame (1 frames, 0.002 s)
5 of 5 test(s) passed
```

## 8. Playing it

```
$ ctl call play.start '{"Deterministic":true}'
{"State":"Playing"}

$ ctl call play.runFrames '{"Frames":90}'
{"Errors":[],"Frame":94,"FramesRun":90}
```

The first headless screenshot was sky and nothing else. Two facts explain it, and
neither is a bug in the game:

- `UI.GetScreenSize()` answers 1×1 in a headless editor, because no ImGui layer
  has measured a viewport for the overlay's `BeginFrame` to record.
- `viewport.screenshot` builds the game view with its overlays off.

So the game was run in a windowed editor on a display instead:

```
$ BasaltEditor --project Tests/Projects/Samples/Tetris/Tetris.bsproj --size 1264x784 &
$ ctl call play.start '{"Deterministic":true}'      # on the windowed editor
$ ctl call lua.eval '{"Code":"local w,h = UI.GetScreenSize() return {w,h}"}'
{"Result":[736,419]}
```

`first-piece.png` is the window four seconds in: the well, a red Z piece falling,
a grey ghost where it will land, and the score column.

Eight hard drops through the action map — no window, no keys — and the stack:

```
$ for i in 1 2 3 4 5 6 7 8; do ctl call input.action '{"Action":"HardDrop","Frames":2}'; sleep 1; done
$ ctl call lua.eval '{"Code":"local g=Scene.FindByName(\"Game\"):GetScript() return {Score=g.Score, Lines=g.Lines, Pieces=g.Pieces}"}'
{"Result":{"Lines":0,"Pieces":9,"Score":186}}
```

`play.png` is that frame: nine pieces down, the score at 186.

One trap on the way: `play.runFrames` **pauses** the session when it returns
(§10.5.1's step pauses first, so the queued frames are the only ones that
advance), and a paused scene does not run `OnLateUpdate` — so a screenshot taken
right after a step shows no HUD at all. `input.action` does not pause, and a
session left to real time does not either.

## 9. Checking it the way CI will

```
$ BasaltEditor --headless --project Tests/Projects/Samples/Tetris/Tetris.bsproj --run-tests
PASS Tetris/AFullRowClearsAndDropsTheRowsAbove (1 frames, 0.001 s)
PASS Tetris/PieceFallsAndLocksOnTheFloor (21 frames, 0.330 s)
PASS Tetris/RotationAgainstTheWallKicks (1 frames, 0.000 s)
PASS Tetris/TheSevenPiecesAllComeUp (1 frames, 0.000 s)
PASS Tetris/TheStackReachingTheTopEndsTheGame (1 frames, 0.002 s)
5 of 5 test(s) passed
```

`Tools/run_all_tests.sh` globs `Tests/Projects/Samples/*/*.bsproj`, so this is
the command its "Sample: …Tetris.bsproj" step runs, and `.github/workflows/ci.yml`
exports every project under `Samples/` the same way.