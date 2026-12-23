-- Assets/Scripts/MarbleMaze.lua
--
-- A tilt maze. The board is a real rigid-body scene: a floor made of tiles, a wall
-- around every blocked cell, a marble that is a dynamic sphere and hazards that are
-- static trigger volumes under the holes. Nothing here fakes the physics. The player
-- tilts the board -- rotating the Board entity, whose static bodies follow their
-- transform -- and gravity does the rest, so the marble rolls, bounces off a wall
-- and falls through a hole for the same reason a real one would.
--
-- The maze is carved at run time (09-Scripting.md section 9.6.5's Random, seeded
-- per level, so a level is the same every time it is played), and every rule lives
-- in a public method rather than in a key handler: OnUpdate only turns input actions
-- into a tilt. That is what lets Tests/MarbleMaze.test.lua drive the game headless.
--
-- The script sits on the marble itself, which is why the marble outlives the levels
-- and the board is rebuilt around it.
--
-- Controls: the arrow keys or WASD tilt the board, the left stick does the same on a
-- gamepad, R starts again.

local MarbleMaze = {}

-- The board. A cell is one metre and the carved grid is (2 * Rooms + 1) square, so
-- four rooms per side give a 9x9 grid of one-metre corridors.
MarbleMaze.Rooms = 4
MarbleMaze.Cell = 1.0
MarbleMaze.WallHeight = 0.5
MarbleMaze.FloorThickness = 0.2

-- The marble.
MarbleMaze.MarbleRadius = 0.3
MarbleMaze.MarbleMass = 0.5

-- The tilt: degrees at full deflection, and how quickly the board follows the
-- player's hands. An instant tilt would flick the marble rather than roll it.
MarbleMaze.MaxTilt = 11.0
MarbleMaze.TiltResponse = 9.0

-- The rules.
MarbleMaze.Lives = 3
MarbleMaze.LevelSeconds = 60
MarbleMaze.HolesPerLevel = 4
MarbleMaze.LevelsToWin = 3

-- How far below the floor counts as having fallen out, in case a trigger was missed.
MarbleMaze.FallDepth = -2.0

--------------------------------------------------------------------------------
-- Carving
--------------------------------------------------------------------------------

-- A randomised depth-first search over the room cells of an odd-sized grid. It
-- visits every room once and knocks down one wall between rooms as it goes, which
-- is what makes the result a maze rather than a set of corridors: between any two
-- rooms there is exactly one path.
function MarbleMaze:Carve(seed)
	local rooms = self.Rooms
	local size = 2 * rooms + 1
	local grid = {}
	for z = 0, size - 1 do
		local row = {}
		for x = 0, size - 1 do
			row[x] = '#'
		end
		grid[z] = row
	end

	-- The four neighbours two cells away: a room cell is always at an odd index.
	local steps = { { 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 } }

	Random.Seed(seed)
	local startX, startZ = 1, 1
	grid[startZ][startX] = '.'
	local stack = { { startX, startZ } }

	while #stack > 0 do
		local top = stack[#stack]
		local x, z = top[1], top[2]

		-- The unvisited rooms next door, then one of them at random.
		local options = {}
		for _, step in ipairs(steps) do
			local nx, nz = x + step[1], z + step[2]
			if nx > 0 and nz > 0 and nx < size - 1 and nz < size - 1 and grid[nz][nx] == '#' then
				options[#options + 1] = { nx, nz, x + step[1] // 2, z + step[2] // 2 }
			end
		end

		if #options == 0 then
			stack[#stack] = nil
		else
			local pick = options[math.floor(Random.Value() * #options) + 1]
			grid[pick[4]][pick[3]] = '.'
			grid[pick[2]][pick[1]] = '.'
			stack[#stack + 1] = { pick[1], pick[2] }
		end
	end

	-- Breadth-first distances from the start, which is where the goal is chosen
	-- from: the farthest room is the one a player has to work for.
	local distance = {}
	for z = 0, size - 1 do
		distance[z] = {}
		for x = 0, size - 1 do
			distance[z][x] = -1
		end
	end
	local queue = { { startX, startZ } }
	distance[startZ][startX] = 0
	local head = 1
	while head <= #queue do
		local cell = queue[head]
		head = head + 1
		local cx, cz = cell[1], cell[2]
		for _, step in ipairs(steps) do
			-- One cell at a time here: the corridor between two rooms is a cell too.
			local nx, nz = cx + step[1] // 2, cz + step[2] // 2
			if nx >= 0 and nz >= 0 and nx < size and nz < size and grid[nz][nx] == '.' and distance[nz][nx] < 0 then
				distance[nz][nx] = distance[cz][cx] + 1
				queue[#queue + 1] = { nx, nz }
			end
		end
	end

	return grid, distance, startX, startZ
end

-- The grid is zero-based, so `#grid` says nothing about its size; this counts a
-- row the honest way.
function MarbleMaze:RowLength(grid)
	local count = 0
	while grid[0][count] ~= nil do
		count = count + 1
	end
	return count
end

-- The middle of cell (x, z) in board space, with the board centred on the origin so
-- the camera does not have to know where the maze starts.
function MarbleMaze:CellToWorld(x, z)
	local offset = self.Rooms * self.Cell
	return (x - offset) * self.Cell, (z - offset) * self.Cell
end

--------------------------------------------------------------------------------
-- Building a level
--------------------------------------------------------------------------------

function MarbleMaze:BuildLevel(level)
	self:ClearBoard()

	local grid, distance, startX, startZ = self:Carve(level * 7919 + 13)
	self.Grid = grid
	-- The grid is zero-based, so a Lua `#` says nothing about its size: every loop
	-- below counts cells with this instead.
	local size = self:RowLength(grid)
	self.GridWidth = size
	self.StartCell = { startX, startZ }

	-- The goal is the room farthest from the start.
	local goalX, goalZ, farthest = startX, startZ, 0
	for z = 0, size - 1 do
		for x = 0, size - 1 do
			if grid[z][x] == '.' and distance[z][x] > farthest then
				goalX, goalZ, farthest = x, z, distance[z][x]
			end
		end
	end
	self.GoalCell = { goalX, goalZ }

	-- Hazards go where the player has to walk or nearly walk: never in the first
	-- cells, where there is no room to learn the controls, and never on the goal.
	local candidates = {}
	for z = 0, size - 1 do
		for x = 0, size - 1 do
			local notGoal = not (x == goalX and z == goalZ)
			if grid[z][x] == '.' and distance[z][x] >= 4 and notGoal then
				candidates[#candidates + 1] = { x, z }
			end
		end
	end

	self.Holes = {}
	local holes = math.min(self.HolesPerLevel + (level - 1), #candidates)
	for _ = 1, holes do
		if #candidates == 0 then
			break
		end
		local pick = math.floor(Random.Value() * #candidates) + 1
		local cell = table.remove(candidates, pick)
		grid[cell[2]][cell[1]] = 'o'
		self.Holes[#self.Holes + 1] = { cell[1], cell[2] }
	end

	-- The floor: one tile per run of open cells in a row, so a row of nine
	-- corridors is a handful of boxes rather than nine. A hole is deliberately not
	-- open here: its cell gets no tile, which is what makes the marble fall.
	for z = 0, size - 1 do
		local runStart = -1
		for x = 0, size do
			local open = x < size and grid[z][x] == '.'
			if open and runStart < 0 then
				runStart = x
			elseif not open and runStart >= 0 then
				self:AddFloor(runStart, x - 1, z)
				runStart = -1
			end
		end
	end

	-- The walls, one entity per blocked cell.
	for z = 0, size - 1 do
		for x = 0, size - 1 do
			if grid[z][x] == '#' then
				self:AddWall(x, z)
			end
		end
	end

	-- The goal: a flat marker and a trigger volume over it. The volume straddles the
	-- floor because the marble rolls across the top of it, not through it.
	local worldX, worldZ = self:CellToWorld(goalX, goalZ)
	self:AddMarker(worldX, worldZ)
	self:AddTrigger(worldX, worldZ, 'GoalTrigger', 0.0)

	-- A hole has no floor tile, so the marble really does fall through it; the
	-- trigger sits below the floor and catches it on the way down.
	for _, hole in ipairs(self.Holes) do
		local holeX, holeZ = self:CellToWorld(hole[1], hole[2])
		self:AddTrigger(holeX, holeZ, 'HoleTrigger', -0.7)
	end
end

-- A script cannot give an entity a mesh: an asset reference is not a field a Lua
-- script can write (09-Scripting.md section 9.5.3), so the shapes come from
-- prefabs the editor built and this only moves and scales them. That is also why
-- the tile is a unit cube stretched to the run's width rather than a mesh per
-- size: the collider scales with the entity, so one prefab is every box on the
-- board.
function MarbleMaze:Instantiate(prefab, name, x, y, z, scaleX, scaleY, scaleZ)
	local entity = Scene.Instantiate(prefab, Vec3(x, y, z), nil, self.Board)
	if entity == nil then
		return nil
	end
	entity.Name = name
	entity.Transform.Scale = Vec3(scaleX, scaleY, scaleZ)
	table.insert(self.BoardParts, entity)
	return entity
end

function MarbleMaze:AddFloor(fromX, toX, z)
	local centreX, centreZ = self:CellToWorld((fromX + toX) * 0.5, z)
	return self:Instantiate('Prefabs/Floor.prefab', 'Floor', centreX, -self.FloorThickness * 0.5, centreZ,
		(toX - fromX + 1) * self.Cell, self.FloorThickness, self.Cell)
end

function MarbleMaze:AddWall(x, z)
	local wallX, wallZ = self:CellToWorld(x, z)
	return self:Instantiate('Prefabs/Wall.prefab', 'Wall', wallX, self.WallHeight * 0.5, wallZ, self.Cell,
		self.WallHeight, self.Cell)
end

function MarbleMaze:AddMarker(x, z)
	return self:Instantiate('Prefabs/Marker.prefab', 'Goal', x, 0.02, z, 0.7, 0.04, 0.7)
end

-- A sensor: a static body that is a trigger. It has to be a body, because a lone
-- collider gets a static body that is never a trigger (07-Physics.md section 7.3.1).
function MarbleMaze:AddTrigger(x, z, name, height)
	return self:Instantiate('Prefabs/Trigger.prefab', name, x, height, z, self.Cell * 0.8, 0.4, self.Cell * 0.8)
end

-- Removes everything the last level built, leaving the board and the marble alone.
function MarbleMaze:ClearBoard()
	if self.BoardParts == nil then
		self.BoardParts = {}
	end
	for _, entity in ipairs(self.BoardParts) do
		if entity:IsValid() then
			entity:Destroy()
		end
	end
	self.BoardParts = {}
end

--------------------------------------------------------------------------------
-- Lifecycle
--------------------------------------------------------------------------------

function MarbleMaze:OnCreate()
	-- The script is on the marble, so the marble is what the player is.
	self.Marble = self.Entity
	self.BoardParts = {}
	self.Board = Scene.CreateEntity('Board')

	self.Level = 1
	self.Lives = MarbleMaze.Lives
	self.TimeLeft = MarbleMaze.LevelSeconds
	self.Score = 0
	self.GameOver = false
	self.Won = false
	self.Message = ''
	self.MessageTime = 0
	self.BumpCooldown = 0

	-- The tilt the player is asking for, and the tilt the board has reached.
	self.TargetTiltX = 0
	self.TargetTiltZ = 0
	self.TiltX = 0
	self.TiltZ = 0

	self:BuildLevel(self.Level)
	self:FrameCamera()
	self:PlaceMarble()
end

-- Straight down over the board, which is the only view a tilt maze reads in: the
-- player steers by what they see around the marble.
function MarbleMaze:FrameCamera()
	local camera = Scene.GetPrimaryCamera()
	if camera == nil then
		return
	end
	camera.Transform.Translation = Vec3(0, 12.0, 0.001)
	camera.Transform.EulerAngles = Vec3(-90, 0, 0)
	local cameraComponent = camera.Camera
	cameraComponent.Projection = 'Orthographic'
	cameraComponent.OrthographicSize = (self.Rooms + 1.0) * self.Cell * 2.0
	cameraComponent.NearClip = 0.1
	cameraComponent.FarClip = 60.0
end

--------------------------------------------------------------------------------
-- Playing
--------------------------------------------------------------------------------

-- The player's tilt from the input actions, in [-1, 1] on each axis.
function MarbleMaze:ReadTilt()
	local x = 0
	local z = 0
	if Input.IsActionDown('TiltLeft') then
		x = x - 1
	end
	if Input.IsActionDown('TiltRight') then
		x = x + 1
	end
	if Input.IsActionDown('TiltUp') then
		z = z - 1
	end
	if Input.IsActionDown('TiltDown') then
		z = z + 1
	end
	return x, z
end

-- Sets the tilt the board is asked for, which is what the input actions do every
-- frame. A test or a replay can hold the board still instead by calling HoldTilt,
-- because otherwise OnUpdate would put the tilt straight back to neutral.
function MarbleMaze:SetTilt(x, z)
	self.TargetTiltX = math.max(-1, math.min(1, x or 0))
	self.TargetTiltZ = math.max(-1, math.min(1, z or 0))
end

function MarbleMaze:HoldTilt(x, z)
	self.TiltHeld = true
	self:SetTilt(x, z)
end

function MarbleMaze:ReleaseTilt()
	self.TiltHeld = false
end

function MarbleMaze:OnUpdate(dt)
	if Input.IsActionPressed('Restart') then
		self:Restart()
		return
	end
	if self.GameOver or self.Won then
		return
	end

	if not self.TiltHeld then
		local x, z = self:ReadTilt()
		self:SetTilt(x, z)
	end

	if self.BumpCooldown > 0 then
		self.BumpCooldown = self.BumpCooldown - dt
	end
	if self.MessageTime > 0 then
		self.MessageTime = self.MessageTime - dt
		if self.MessageTime <= 0 then
			self.Message = ''
		end
	end

	self.TimeLeft = self.TimeLeft - dt
	if self.TimeLeft <= 0 then
		self.TimeLeft = 0
		self:EndGame(false, 'Out of time')
		return
	end

	-- Below the board means through a hole, whether or not the trigger was read.
	if self.Marble.Transform.Translation.y < self.FallDepth then
		self:LoseMarble('Fell in a hole')
	end
end

-- Tilts the board. In the fixed step: the board's static bodies are moved every
-- step, and moving them twice in one step is work with nothing to show for it.
function MarbleMaze:OnFixedUpdate(dt)
	local blend = math.min(1.0, dt * self.TiltResponse)
	self.TiltX = self.TiltX + (self.TargetTiltX - self.TiltX) * blend
	self.TiltZ = self.TiltZ + (self.TargetTiltZ - self.TiltZ) * blend

	-- Rolling about +Z by a negative angle drops the +X edge, and pitching about +X
	-- by a positive angle drops the +Z edge. Those two are the whole tilt.
	self.Board.Transform.EulerAngles = Vec3(self.TiltZ * self.MaxTilt, 0, -self.TiltX * self.MaxTilt)
end

-- Walls thud, and only hard ones: a marble resting in a corner would otherwise
-- machine-gun the speaker.
function MarbleMaze:OnCollisionEnter(other, contact)
	if self.BumpCooldown > 0 or other.Name ~= 'Wall' then
		return
	end
	if contact.Impulse < 0.4 then
		return
	end
	self.BumpCooldown = 0.12
	self:PlaySound('Audio/Bump.wav')
end

function MarbleMaze:OnTriggerEnter(other)
	if self.GameOver or self.Won then
		return
	end
	if other.Name == 'GoalTrigger' then
		self:ReachGoal()
	elseif other.Name == 'HoleTrigger' then
		self:LoseMarble('Fell in a hole')
	end
end

--------------------------------------------------------------------------------
-- Rules
--------------------------------------------------------------------------------

function MarbleMaze:LoseMarble(reason)
	self.Lives = self.Lives - 1
	if self.Lives <= 0 then
		self.Lives = 0
		self:EndGame(false, reason)
		return
	end
	self:PlaySound('Audio/Hole.wav')
	self:SetMessage(reason, 1.5)
	self:PlaceMarble()
end

function MarbleMaze:ReachGoal()
	self.Score = self.Score + 1000 + math.floor(self.TimeLeft) * 10
	self:PlaySound('Audio/Goal.wav')
	if self.Level >= self.LevelsToWin then
		self.Won = true
		self:SetMessage('Maze complete', 999)
		return
	end
	self.Level = self.Level + 1
	self.TimeLeft = self.LevelSeconds
	self:SetMessage('Level ' .. self.Level, 1.5)
	self:BuildLevel(self.Level)
	self:PlaceMarble()
end

function MarbleMaze:EndGame(won, reason)
	self.Won = won
	self.GameOver = not won
	self:SetMessage(won and 'Maze complete' or reason, 999)
end

function MarbleMaze:SetMessage(text, seconds)
	self.Message = text
	self.MessageTime = seconds
end

-- Starts again from the first level. Public because the Restart action and the
-- tests both use it.
function MarbleMaze:Restart()
	self.Level = 1
	self.Lives = MarbleMaze.Lives
	self.TimeLeft = self.LevelSeconds
	self.Score = 0
	self.GameOver = false
	self.Won = false
	self.TiltX = 0
	self.TiltZ = 0
	self.TiltHeld = false
	self:SetTilt(0, 0)
	self:BuildLevel(1)
	self:PlaceMarble()
	self:SetMessage('Level 1', 1.5)
end

function MarbleMaze:PlaySound(path)
	local clip = Assets.Get(path)
	if clip == nil then
		return
	end
	Audio.PlayOneShot(clip)
end

--------------------------------------------------------------------------------
-- What the tests read
--------------------------------------------------------------------------------

-- Where the marble starts: the start cell, resting on the floor.
function MarbleMaze:MarbleSpawn()
	local x, z = self:CellToWorld(self.StartCell[1], self.StartCell[2])
	return Vec3(x, self.MarbleRadius + 0.05, z)
end

function MarbleMaze:PlaceMarble()
	local body = self.Marble.RigidBody
	body:SetLinearVelocity(Vec3(0, 0, 0))
	body:SetAngularVelocity(Vec3(0, 0, 0))
	body:WakeUp()
	self.Marble.Transform.Translation = self:MarbleSpawn()
end

function MarbleMaze:MarblePosition()
	return self.Marble.Transform.Translation
end

-- Puts the marble somewhere, at rest. The seam a test uses to drop it on a hole or
-- carry it to the goal without waiting for it to roll there.
function MarbleMaze:TeleportMarble(x, y, z)
	local body = self.Marble.RigidBody
	body:SetLinearVelocity(Vec3(0, 0, 0))
	body:SetAngularVelocity(Vec3(0, 0, 0))
	self.Marble.Transform.Translation = Vec3(x, y, z)
end

function MarbleMaze:SetTimeLeft(seconds)
	self.TimeLeft = seconds
end

function MarbleMaze:GoalPosition()
	local x, z = self:CellToWorld(self.GoalCell[1], self.GoalCell[2])
	return Vec3(x, self.MarbleRadius, z)
end

function MarbleMaze:HolePosition(index)
	local hole = self.Holes[index or 1]
	if hole == nil then
		return Vec3(0, 0, 0)
	end
	local x, z = self:CellToWorld(hole[1], hole[2])
	return Vec3(x, self.MarbleRadius, z)
end

function MarbleMaze:WallCount()
	local count = 0
	for z = 0, self.GridWidth - 1 do
		for x = 0, self.GridWidth - 1 do
			if self.Grid[z][x] == '#' then
				count = count + 1
			end
		end
	end
	return count
end

--------------------------------------------------------------------------------
-- Drawing
--------------------------------------------------------------------------------

function MarbleMaze:OnLateUpdate()
	local width, height = UI.GetScreenSize()
	local scale = math.max(12, math.floor(height * 0.035))

	-- A translucent strip along the top so the text reads over a bright board.
	UI.DrawRect(0, 0, width, scale * 2.4, Color(0, 0, 0, 0.45))
	UI.DrawText('Level ' .. self.Level .. '/' .. self.LevelsToWin, 12, 8, scale, Color.White)
	UI.DrawText('Lives ' .. self.Lives, 12 + width * 0.3, 8, scale, Color.White)
	UI.DrawText(string.format('Time %.1f', self.TimeLeft), 12 + width * 0.52, 8, scale, Color.White)
	UI.DrawText('Score ' .. self.Score, 12 + width * 0.76, 8, scale, Color.White)

	if self.Message == '' then
		return
	end

	local size = scale * 2
	UI.DrawRect(0, height * 0.42, width, size * 2.4, Color(0, 0, 0, 0.55))
	if self.GameOver or self.Won then
		UI.DrawText(self.Message .. '\nPress R to play again', width * 0.5, height * 0.44, size, Color.White, nil, 'Center')
	else
		UI.DrawText(self.Message, width * 0.5, height * 0.45, size, Color.White, nil, 'Center')
	end
end

return MarbleMaze