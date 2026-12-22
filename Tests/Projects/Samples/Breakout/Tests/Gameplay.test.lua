-- Tests/Gameplay.test.lua -- the Breakout sample's own tests. A sample has to
-- be a game an agent can drive, so it ships the tests that show its state is
-- reachable: `Scene.FindByName` finds the entity, `GetScript` reads the game's
-- own table, and the game's rules hold when the frames run.
--
-- The paddle is aimed through `SetPaddleTarget` rather than through the keyboard,
-- which is the same call the input actions make and does not need a window. The
-- ball is aimed with `LaunchBall`. Both are public on purpose: a game whose state
-- can only be reached through a key press cannot be tested headless.

return {
	Scene = "Scenes/Breakout.scene",
	TimeoutFrames = 900,
	Deterministic = true,
	Tags = { "Breakout", "Gameplay" },

	Tests = {
		PaddleStaysOnTheField = function()
			local game = Scene.FindByName("Game"):GetScript()
			Test.Assert(game ~= nil, "the scene's script instance is there to read")
			Test.Assert(game.PaddleEntity ~= nil, "and it built the paddle")

			local paddle = game.PaddleEntity
			Test.AssertNear(paddle.Transform.Translation.x, 0.0, 1e-4, "the paddle starts in the middle")

			-- Aimed past the right-hand wall, and held there for long enough to
			-- arrive. The clamp is in SetPaddleTarget and again in the movement.
			game:SetPaddleTarget(99.0)
			Test.WaitFrames(60)
			Test.AssertNear(paddle.Transform.Translation.x, game:PaddleLimit(), 0.05, "the paddle stops at the wall")
			Test.Assert(paddle.Transform.Translation.x + 1.5 <= 6.0 + 1e-3, "and never left the field")

			game:SetPaddleTarget(-99.0)
			Test.WaitFrames(60)
			Test.AssertNear(paddle.Transform.Translation.x, -game:PaddleLimit(), 0.05, "and comes back the same way")
		end,

		BallStaysInsideTheArena = function()
			local game = Scene.FindByName("Game"):GetScript()
			Test.Assert(game ~= nil, "the game is running")

			-- Three seconds of play at 9 m/s is 27 metres of travel, several times
			-- across the field, so every wall gets hit inside it.
			for step = 1, 180 do
				Test.WaitFrames(1)
				Test.Assert(math.abs(game.BallX) <= 6.0 + 1e-3, "the ball is inside the side walls")
				Test.Assert(game.BallZ <= 9.5 + 1e-3, "the ball has not gone past the open end")
				Test.Assert(game.BallZ >= -9.0 - 1e-3, "and not through the far wall")
			end

			local speed = math.sqrt(game.VelocityX * game.VelocityX + game.VelocityZ * game.VelocityZ)
			Test.AssertNear(speed, 9.0, 1e-3, "and its speed is the speed the game set, however often it bounced")
		end,

		HittingABrickScoresAndClearsIt = function()
			local game = Scene.FindByName("Game"):GetScript()
			local before = game.BrickCount
			local score = game.Score

			-- Straight up the middle: the ball meets a brick, scores, and reverses.
			game:SetPaddleTarget(0.0)
			game:ResetBall(0.0, -1.0)
			game:LaunchBall(0.0, -1.0)

			Test.WaitFrames(120)
			Test.AssertEqual(game.BrickCount, before - 1, "exactly one brick went")
			Test.AssertEqual(game.Score, score + 10, "for ten points")
			Test.Assert(game.VelocityZ > 0.0, "and the ball is heading back down the field")
			Test.Assert(#Scene.FindAllByTag("Brick") < before, "the brick's entity went with it")
		end
	}
}