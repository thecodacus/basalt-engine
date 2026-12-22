-- Assets/Scripts/Breakout.lua
-- The Breakout sample: the level is the scene and the rules are this script, which
-- is the shape 05-ECS-Scene.md's split gives anyway -- what is drawn and what
-- changes live are different things. The entities are declared in
-- `Scenes/Breakout.scene` (a floor, three walls, a paddle, a ball, twenty-eight
-- bricks); the script finds them by tag and moves them.
--
-- The simulation is kinematic on purpose. A ball that bounces off a wall and a
-- brick is easier to keep exact when nothing else is integrated, and it stays
-- deterministic under `Settings.Test.Seed`, which both the sample's tests and its
-- smoke test rely on. There are no rigid bodies, so the physics never sees the
-- field.
--
-- The field lies in the XZ plane with y up: the paddle slides along x at z = 8,
-- the bricks stand at the far end, and the ball is lost past z = 9.5. The camera
-- looks down at it from above, which is why every y here is a height and nothing
-- else.

local Breakout = {}

-- The playable rectangle, in metres.
local Field = { HalfWidth = 6.0, Top = -9.0, Bottom = 9.5 }
-- The paddle.
local Paddle = { HalfWidth = 1.5, HalfDepth = 0.4, Z = 8.0, Speed = 14.0 }
-- The ball.
local Ball = { Radius = 0.35, Speed = 9.0, Height = 0.5 }
-- A brick's half extents. The wall's shape is the scene's; these are only what a
-- contact is tested against.
local Bricks = { HalfWidth = 0.85, HalfDepth = 0.5 }

-- Keeps the ball's direction a direction: a length of Speed, never drifting as
-- the bounces add and lose floating-point error.
function Breakout:SetDirection(dx, dz)
	local length = math.sqrt(dx * dx + dz * dz)
	if length < 1e-6 then
		dx, dz = 0.0, -1.0
		length = 1.0
	end
	self.VelocityX = dx / length * Ball.Speed
	self.VelocityZ = dz / length * Ball.Speed
end

function Breakout:OnCreate()
	self.Score = 0
	self.Lives = 3
	self.TargetX = 0.0

	self.PaddleEntity = Scene.FindByName("Paddle")
	self.BallEntity = Scene.FindByName("Ball")
	self:FindBricks()
	self:ResetBall(0.6, -0.8)
end

-- Reads the wall out of the scene. The bricks are the entities tagged `Brick`,
-- in the order the scene declares them, so the level editor decides where the
-- wall is and this only remembers it.
function Breakout:FindBricks()
	self.Bricks = {}
	self.BrickCount = 0
	for _, entity in ipairs(Scene.FindAllByTag("Brick")) do
		local position = entity.Transform.Translation
		table.insert(self.Bricks, { Entity = entity, X = position.x, Z = position.z, Alive = true })
		self.BrickCount = self.BrickCount + 1
	end
end

-- Puts the ball back on the paddle, heading (`dx`, `dz`) into the wall.
function Breakout:ResetBall(dx, dz)
	self.BallX = self.TargetX
	self.BallZ = Paddle.Z - Paddle.HalfDepth - Ball.Radius
	self:SetDirection(dx or 0.6, dz or -0.8)
	self:MoveBallEntity()
end

function Breakout:MoveBallEntity()
	local position = self.BallEntity.Transform.Translation
	position.x = self.BallX
	position.y = Ball.Height
	position.z = self.BallZ
	self.BallEntity.Transform.Translation = position
end

-- How far the paddle is allowed to go, which is what keeps it on the field.
function Breakout:PaddleLimit()
	return Field.HalfWidth - Paddle.HalfWidth
end

-- Sets where the paddle is heading. The game calls this from the input actions;
-- a test calls it directly, which is the only way to aim the paddle without a
-- keyboard.
function Breakout:SetPaddleTarget(x)
	self.TargetX = math.max(-self:PaddleLimit(), math.min(self:PaddleLimit(), x))
end

-- Sends the ball somewhere, for the tests and for the serve after a life is lost.
function Breakout:LaunchBall(dx, dz)
	self:SetDirection(dx, dz)
end

-- Moves the paddle towards its target without passing it, then steps the ball and
-- resolves one frame of contacts.
function Breakout:OnUpdate(deltaTime)
	if deltaTime <= 0.0 then
		return
	end

	local limit = self:PaddleLimit()
	local position = self.PaddleEntity.Transform.Translation
	local moved = math.max(-Paddle.Speed * deltaTime, math.min(Paddle.Speed * deltaTime, self.TargetX - position.x))
	position.x = math.max(-limit, math.min(limit, position.x + moved))
	self.PaddleEntity.Transform.Translation = position

	if self.Lives <= 0 then
		return
	end

	self.BallX = self.BallX + self.VelocityX * deltaTime
	self.BallZ = self.BallZ + self.VelocityZ * deltaTime
	self:ResolveWalls()
	self:ResolvePaddle()
	self:ResolveBricks()
	self:MoveBallEntity()
end

-- The three walls, and the one gap at the bottom.
function Breakout:ResolveWalls()
	local limit = Field.HalfWidth - Ball.Radius
	if self.BallX < -limit then
		self.BallX = -limit
		self.VelocityX = math.abs(self.VelocityX)
	elseif self.BallX > limit then
		self.BallX = limit
		self.VelocityX = -math.abs(self.VelocityX)
	end

	if self.BallZ < Field.Top + Ball.Radius then
		self.BallZ = Field.Top + Ball.Radius
		self.VelocityZ = math.abs(self.VelocityZ)
	end

	if self.BallZ > Field.Bottom then
		self.Lives = self.Lives - 1
		self:ResetBall(0.6, -0.8)
	end
end

-- The paddle is a box the ball can bounce off, and where it lands on the paddle
-- decides the angle: dead centre sends it straight back.
function Breakout:ResolvePaddle()
	if self.VelocityZ <= 0.0 then
		return
	end
	local position = self.PaddleEntity.Transform.Translation
	local withinX = math.abs(self.BallX - position.x) <= Paddle.HalfWidth + Ball.Radius
	local withinZ = math.abs(self.BallZ - Paddle.Z) <= Paddle.HalfDepth + Ball.Radius
	if not (withinX and withinZ) then
		return
	end

	self.BallZ = Paddle.Z - Paddle.HalfDepth - Ball.Radius
	local offset = (self.BallX - position.x) / Paddle.HalfWidth
	self:SetDirection(offset * 0.9, -1.0)
end

-- Bricks are boxes too. The first one this frame overlaps goes, and the ball
-- reverses on the axis it came in on.
function Breakout:ResolveBricks()
	for _, brick in ipairs(self.Bricks) do
		if brick.Alive and math.abs(self.BallX - brick.X) <= Bricks.HalfWidth + Ball.Radius
			and math.abs(self.BallZ - brick.Z) <= Bricks.HalfDepth + Ball.Radius then
			brick.Alive = false
			self.BrickCount = self.BrickCount - 1
			self.Score = self.Score + 10
			Scene.Destroy(brick.Entity)
			-- Reverse on whichever axis reached the brick first.
			if math.abs(self.BallX - brick.X) / Bricks.HalfWidth > math.abs(self.BallZ - brick.Z) / Bricks.HalfDepth then
				self.VelocityX = -self.VelocityX
			else
				self.VelocityZ = -self.VelocityZ
			end
			return
		end
	end
end
return Breakout
