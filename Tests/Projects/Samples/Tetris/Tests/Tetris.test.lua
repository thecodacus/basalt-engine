-- Tests/Tetris.test.lua -- the Tetris sample's own tests.
--
-- A sample has to be a game an agent can drive, so it ships the tests that show
-- its rules hold: pieces fall and lock, a full row clears and everything above it
-- drops, a rotation against a wall kicks instead of failing, a stack that reaches
-- the top ends the game, and the 7-bag deals every piece before it deals any twice.
--
-- The rules are driven through the game's own methods (`Move`, `Rotate`,
-- `HardDrop`, `FillRow`), which are the same calls the input actions make. A game
-- whose state can only be reached through a key press cannot be tested headless.

return {
	Scene = "Scenes/Main.scene",
	TimeoutFrames = 900,
	Deterministic = true,
	Tags = { "Tetris", "Gameplay" },

	Tests = {
		PieceFallsAndLocksOnTheFloor = function()
			local game = Scene.FindByName("Game"):GetScript()
			Test.Assert(game ~= nil, "the scene's script instance is there to read")
			game:Reset()
			Test.AssertEqual(game.Width, 10, "the board is ten columns wide")
			Test.AssertEqual(game.Height, 20, "and twenty rows tall")
			Test.Assert(game.Piece ~= nil, "and a piece is already falling")

			-- Count what is on the board, drop the piece, count again: exactly the
			-- four cells of the piece came to rest, and the next one is falling.
			local function Filled()
				local count = 0
				for row = 1, game.Height do
					for column = 1, game.Width do
						if game.Grid[row][column] ~= nil then
							count = count + 1
						end
					end
				end
				return count
			end

			local before = Filled()
			local score = game.Score
			local rows = game:HardDrop()
			Test.Assert(rows >= 0, "the drop counted the rows it fell")
			Test.AssertEqual(Filled(), before + 4, "four cells came to rest and nothing else moved")
			Test.Assert(game.Piece ~= nil, "and the next piece is already falling")
			Test.Assert(game.Score > score, "a hard drop is worth points")

			-- Gravity alone moves a piece down and never up.
			game:Reset()
			local startY = game.Piece.Y
			Test.WaitFrames(20)
			Test.Assert(game.Piece == nil or game.Piece.Y >= startY, "gravity only ever moves a piece down")
		end,

		TheSevenPiecesAllComeUp = function()
			local game = Scene.FindByName("Game"):GetScript()
			game:Reset()

			-- The piece on the board plus the next six is the whole first bag.
			local seen = {}
			local count = 0
			seen[game.Piece.Type] = true
			for index = 1, 6 do
				seen[game:TakeNext()] = true
			end
			for _ in pairs(seen) do
				count = count + 1
			end
			Test.AssertEqual(count, 7, "the 7-bag dealt every piece before it dealt any twice")
			Test.Assert(seen["I"] and seen["O"] and seen["T"] and seen["S"] and seen["Z"] and seen["J"] and seen["L"], "and the bag is the seven tetrominoes")
		end,

		AFullRowClearsAndDropsTheRowsAbove = function()
			local game = Scene.FindByName("Game"):GetScript()
			game:Reset()

			-- The bottom row is one cell short, and a vertical I piece stands over
			-- that gap. Locking it completes the row; the marker in the row above
			-- has to land in the cleared one.
			game:FillRow(game.Height, 1)
			game.Grid[game.Height - 1][5] = "T"
			game.Piece = { Type = "I", Rotation = 3, X = 0, Y = game.Height - 4 }

			local score = game.Score
			game:Lock()

			Test.AssertEqual(game.Cleared, 1, "exactly one row went")
			Test.Assert(game.Lines >= 1, "and the line count went up with it")
			Test.Assert(game.Score >= score + 100, "a single is worth at least a hundred at level 1")
			Test.AssertEqual(game.Grid[game.Height][5], "T", "the row above dropped into the cleared one")
			Test.AssertEqual(game.Grid[game.Height - 1][5], nil, "and left the row it came from")
		end,

		RotationAgainstTheWallKicks = function()
			local game = Scene.FindByName("Game"):GetScript()
			game:Reset()

			-- An I piece flat against the left wall, turned upright: it does not fit
			-- where it stands, so the kick table has to move it.
			game.Piece = { Type = "I", Rotation = 0, X = -1, Y = 5 }
			Test.Assert(game:Rotate(1), "the rotation found a kick")
			Test.AssertEqual(game.Piece.Rotation, 1, "and the piece is upright")

			local cells = game:Cells(game.Piece)
			for index = 1, #cells do
				Test.Assert(cells[index].x >= 1 and cells[index].x <= game.Width, "every cell is inside the well after the kick")
			end

			-- And a piece with room to turn turns without moving at all.
			game.Piece = { Type = "T", Rotation = 0, X = 3, Y = 5 }
			local turned = game:Rotate(1)
			Test.Assert(turned, "an unobstructed piece turns")
			Test.AssertEqual(game.Piece.X, 3, "without a kick")
			Test.AssertEqual(game.Piece.Y, 5, "and without moving down either")
		end,

		TheStackReachingTheTopEndsTheGame = function()
			local game = Scene.FindByName("Game"):GetScript()
			game:Reset()

			-- Three columns plugged up near the top: no row is full, so nothing
			-- clears, and no piece fits where a piece is born.
			for column = 4, 6 do
				game.Grid[1][column] = "J"
				game.Grid[2][column] = "J"
			end
			game.Piece = { Type = "T", Rotation = 0, X = 3, Y = -1 }
			game:Lock()

			Test.Assert(game.GameOver, "a piece that cannot spawn ends the game")
			Test.Assert(game.HighScore >= game.Score, "and the best score is at least this game's")
			Test.Assert(Storage.Get("HighScore", 0) >= game.Score, "and it was written to storage")
		end,
	}
}