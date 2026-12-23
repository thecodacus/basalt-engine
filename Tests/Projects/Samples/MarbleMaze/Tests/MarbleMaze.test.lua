-- Tests/MarbleMaze.test.lua -- the marble maze sample's own tests.
--
-- A sample has to be a game an agent can drive, so it ships the tests that show
-- its rules hold: tilting rolls the marble, a hole costs a life, the goal moves
-- on to the next maze, the clock ends a run, and the level is a maze rather than
-- an open field with obstacles in it.
--
-- The rules are driven through the game's own methods (`SetTilt`, `TeleportMarble`,
-- `SetTimeLeft`), which are the same calls the input actions and the trigger
-- callbacks make. A game whose state can only be reached through a key press cannot
-- be tested headless.

return {
	Scene = "Scenes/Main.scene",
	TimeoutFrames = 1200,
	Deterministic = true,
	Tags = { "MarbleMaze", "Gameplay" },

	Tests = {
		TiltingRollsTheMarbleDownhill = function()
			local game = Scene.FindByName("Marble"):GetScript()
			Test.Assert(game ~= nil, "the scene's script instance is there to read")
			game:Restart()

			-- Tilt toward the start cell's open neighbour. A marble already pressed
			-- against a wall has nowhere to go in that direction, and a test that
			-- asked for that direction would be testing the wall.
			local grid = game.Grid
			local directionX, directionZ = 0, 0
			local steps = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }
			for _, step in ipairs(steps) do
				local x = game.StartCell[1] + step[1]
				local z = game.StartCell[2] + step[2]
				if grid[z] ~= nil and grid[z][x] ~= nil and grid[z][x] ~= '#' then
					directionX, directionZ = step[1], step[2]
					break
				end
			end
			Test.Assert(directionX ~= 0 or directionZ ~= 0, "the start cell has a corridor out of it")

			-- The tilt is smoothed in the fixed step, so a board asked to tilt is not
			-- a board tilted until the frames have run.
			game:HoldTilt(directionX, directionZ)
			Test.WaitFrames(40)
			local tilted = game.Board.Transform.EulerAngles
			Test.Assert(math.abs(tilted.z + directionX * game.MaxTilt) < 0.5, "tilting along X rolls the board about -Z")
			Test.Assert(math.abs(tilted.x - directionZ * game.MaxTilt) < 0.5, "and along Z it pitches about +X")

			local start = game:MarblePosition()
			Test.WaitFrames(30)
			local moved = game:MarblePosition()
			local downhill = (moved.x - start.x) * directionX + (moved.z - start.z) * directionZ
			Test.Assert(downhill > 0.15, "gravity rolled the marble down the slope rather than leaving it alone")
			Test.Assert(moved.y > 0.05, "and it stayed on the board while doing it")

			-- Letting go levels the board again, which is what lets a player stop.
			game:HoldTilt(0, 0)
			Test.WaitFrames(120)
			local level = game.Board.Transform.EulerAngles
			Test.Assert(math.abs(level.x) < 0.05 and math.abs(level.z) < 0.05, "and returning the tilt to centre levels the board")
		end,

		AFallInAHoleCostsALife = function()
			local game = Scene.FindByName("Marble"):GetScript()
			game:Restart()
			Test.AssertEqual(game.Lives, 3, "a run starts with three marbles")

			-- Drop the marble into the first hole. The trigger under it is what the
			-- player's fall would reach, so this is the real path rather than a call
			-- into LoseMarble.
			local hole = game:HolePosition(1)
			Test.Assert(hole.x ~= 0 or hole.z ~= 0, "the level has a hole to fall into")
			game:TeleportMarble(hole.x, game.MarbleRadius, hole.z)
			Test.WaitFrames(30)

			Test.AssertEqual(game.Lives, 2, "a hole costs a marble")
			local spawn = game:MarblePosition()
			Test.Assert(spawn.y > 0, "and the next one is back on the board rather than below it")
			Test.AssertEqual(game.GameOver, false, "one hole does not end the run")

			-- The last one does.
			game:LoseMarble("test")
			game:LoseMarble("test")
			Test.AssertEqual(game.Lives, 0, "no marbles are left")
			Test.Assert(game.GameOver, "losing the last one ends the game")
		end,

		ReachingTheGoalMovesOnToTheNextLevel = function()
			local game = Scene.FindByName("Marble"):GetScript()
			game:Restart()
			local firstLevel = game.Level
			local score = game.Score

			local goal = game:GoalPosition()
			game:TeleportMarble(goal.x, game.MarbleRadius + 0.05, goal.z)
			Test.WaitFrames(30)

			Test.AssertEqual(game.Level, firstLevel + 1, "the goal trigger advances the level")
			Test.Assert(game.Score > score, "and a level is worth points")
			Test.AssertEqual(game.Lives, 3, "without costing a marble")

			-- A new level is a new maze, so the walls are laid out differently even
			-- though there are just as many rooms to cut through.
			local walls = game:WallCount()
			Test.Assert(walls > 0, "and the new level has walls")
			Test.Assert(game:MarblePosition().y > 0, "with the marble back at the start")
		end,

		RunningOutOfTimeEndsTheGame = function()
			local game = Scene.FindByName("Marble"):GetScript()
			game:Restart()
			game:SetTimeLeft(0.05)

			Test.WaitFrames(30)

			Test.Assert(game.GameOver, "an empty clock ends the run")
			Test.AssertEqual(game.Won, false, "and it is a loss, not a win")
			Test.AssertEqual(game.TimeLeft, 0, "the clock does not run negative")

			-- Restarting is what the R action does, and it has to clear the loss.
			game:Restart()
			Test.AssertEqual(game.GameOver, false, "starting again clears the loss")
			Test.AssertEqual(game.Level, 1, "back to the first maze")
			Test.AssertEqual(game.Score, 0, "and the score")
			Test.AssertEqual(game.Lives, 3, "and the marbles")
		end,

		TheCarvedLevelIsAMazeRatherThanAnOpenField = function()
			local game = Scene.FindByName("Marble"):GetScript()
			game:Restart()
			local grid = game.Grid
			local size = game.GridWidth
			Test.AssertEqual(size, 2 * game.Rooms + 1, "the grid is twice the rooms plus the walls between them")
			Test.AssertEqual(size % 2, 1, "so an odd number of cells, with a wall between every pair of rooms")

			-- Flood fill from the start cell. A randomised depth-first search visits
			-- every room exactly once, so every open cell has to be reachable and
			-- there has to be exactly one route between any two of them.
			local seen = {}
			local reached = 0
			local open = 0
			local queue = { { game.StartCell[1], game.StartCell[2] } }
			seen[tostring(game.StartCell[1]) .. "," .. tostring(game.StartCell[2])] = true
			while #queue > 0 do
				local cell = table.remove(queue, 1)
				reached = reached + 1
				local neighbours = { { cell[1] + 1, cell[2] }, { cell[1] - 1, cell[2] }, { cell[1], cell[2] + 1 }, { cell[1], cell[2] - 1 } }
				for _, neighbour in ipairs(neighbours) do
					local x, z = neighbour[1], neighbour[2]
					if x >= 0 and x < size and z >= 0 and z < size and grid[z][x] ~= '#' then
						local key = tostring(x) .. "," .. tostring(z)
						if not seen[key] then
							seen[key] = true
							table.insert(queue, { x, z })
						end
					end
				end
			end
			for z = 0, size - 1 do
				for x = 0, size - 1 do
					if grid[z][x] ~= '#' then
						open = open + 1
					end
				end
			end
			Test.AssertEqual(reached, open, "every open cell is reachable from the start")
			local cells = size * size
			Test.Assert(open < cells * 0.6, "most of the grid is wall, so this is a maze and not an open field")
			for z = 1, size - 2, 2 do
				local openHere = 0
				for x = 0, size - 1 do
					if grid[z][x] ~= '#' then
						openHere = openHere + 1
					end
				end
				Test.Assert(openHere > 0, "and every room row still has somewhere to walk")
			end
			Test.Assert(seen[tostring(game.GoalCell[1]) .. "," .. tostring(game.GoalCell[2])] == true,
				"the goal is one of the reachable cells")
			Test.AssertEqual(game.StartCell[1] % 2, 1, "the start sits on a room, not on a wall")
			Test.AssertEqual(game.StartCell[2] % 2, 1, "on an odd row and column")
		end,
	}
}