# M17.1 — Tetris, built by an agent

This directory is the M17.1 acceptance artefact of
[16-ImplementationPlan.md](../../design/16-ImplementationPlan.md): a Tetris game
built through the editor's agent interface alone, with the game's own tests
passing.

| File | What it is |
|---|---|
| `Transcript.md` | Every command the agent ran, in order, with what it answered |
| `Tests.txt` | `BasaltEditor --headless --project Tests/Projects/Samples/Tetris/Tetris.bsproj --run-tests`, verbatim |
| `play.png` | The running game in a 1264×784 editor window: a stack of nine pieces, the ghost piece, and the score |
| `first-piece.png` | The same window four seconds into the first session, one piece falling |

The game itself lives in [`Tests/Projects/Samples/Tetris/`](../../../Tests/Projects/Samples/Tetris/),
which is where `Tools/run_all_tests.sh` picks sample projects up, so its tests run
with everything else.

## What was built

The whole game is one Lua script, `Assets/Scripts/Tetris.lua`, on one entity. The
board, the pieces and the score are drawn with the immediate-mode overlay of
[09-Scripting.md §9.6.16](../../design/09-Scripting.md), so the game needs no mesh
assets and no scene editing beyond the entity that carries it.

- **The seven tetrominoes** in a 7-bag (`Random`, seeded from `Settings.Test.Seed`
  under `Deterministic`), each in its four SRS rotation states.
- **Rotation with wall kicks**: the JLSTZ and I kick tables of
  [11-AgentControl.md §11.8](../../design/11-AgentControl.md), tried in order, the
  first that fits winning. The O piece has no kicks and simply turns.
- **Gravity** at 0.8 s a row on level 1, 7 ms faster per level, never under 0.1 s;
  soft drop twenty times that.
- **Line clears** scored 100/300/500/800 × the level, the level rising every ten
  lines; a soft drop is 1 point a row and a hard drop 2.
- **Game over** when a piece cannot spawn, which also writes the high score.
- **High score** through `Storage`, so it survives the session.
- **Sound**: five generated WAVs under `Assets/Audio/` (move, rotate, lock, line
  clear, game over) played with `Audio.PlayOneShot`. A headless session has no
  audio device and `PlayOneShot` answers nil there, which the game treats as
  "sound is a nicety, never a rule".
- **Input** is the project's action map, not raw keys: `MoveLeft`, `MoveRight`,
  `SoftDrop`, `RotateCW`, `RotateCCW`, `HardDrop`, `Restart`, `Pause`, each
  bound to keys and to gamepad buttons and axes. `input.action` therefore drives
  the game with no window at all.

## The tests

Five cases in `Tests/Tetris.test.lua`, all passing (`tests.txt`). They drive the
rules through the game's own methods — the same calls the input actions make —
because a game whose state can only be reached through a key press cannot be
tested headless:

| Case | What it holds |
|---|---|
| `PieceFallsAndLocksOnTheFloor` | a drop puts exactly four cells on the board, the next piece spawns, the drop scores, and gravity only ever moves a piece down |
| `AFullRowClearsAndDropsTheRowsAbove` | a completed row clears, scores at least 100, and the row above drops into it |
| `RotationAgainstTheWallKicks` | an I piece against the left wall turns by kicking; an unobstructed piece turns without moving |
| `TheSevenPiecesAllComeUp` | the 7-bag deals all seven pieces before any comes up twice |
| `TheStackReachingTheTopEndsTheGame` | a piece that cannot spawn ends the game and writes the high score to storage |

## Reproducing it

```sh
cmake --preset debug && cmake --build --preset debug
build/debug/bin/basaltctl new Tests/Projects/Samples/Tetris --name Tetris --headless
build/debug/bin/basaltctl --project Tests/Projects/Samples/Tetris/Tetris.bsproj test
```

To see it, start the editor with a window on a display and play:

```sh
build/debug/bin/BasaltEditor --project Tests/Projects/Samples/Tetris/Tetris.bsproj --size 1264x784
```

Arrows or A/D move, Up or X turns right, Z turns left, Space drops, R restarts,
Escape pauses.

## What the run shows about the agent interface

Three things cost time and are worth recording for the next agent:

1. **A headless editor cannot show a game's UI.** `UI.GetScreenSize()` answers
   1×1 because no ImGui layer has measured a viewport, and
   `viewport.screenshot` captures the game view with its overlays off. The game
   is real and its tests are real; only the picture needs a windowed editor.
2. **`play.runFrames` pauses the session when it finishes** (§10.5.1's step: it
   pauses first so the queued frames are the only ones that advance). To watch a
   game run, start it and let real time pass, or drive `input.action`, which does
   not pause.
3. **`project.setSettings` takes `{"Patch": {"Settings": {...}}}`**, not the
   settings object itself, and its patch replaces an array rather than merging
   into it — so the template project's `Jump`, `Fire` and `MoveUp`/`MoveDown`
   actions are gone once the patch lands.