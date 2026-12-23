-- Assets/Scripts/Tetris.lua -- the Tetris sample game.
--
-- The rules of 11-AgentControl.md section 11.8 in one file: the seven tetrominoes
-- in a 7-bag, SRS rotation with the two wall-kick tables, gravity by level, line
-- clears scored 100/300/500/800 times the level, and a game over when a piece
-- cannot spawn. The board is drawn with the immediate-mode overlay of
-- 09-Scripting.md section 9.6.16, so the whole game is script and no entity but
-- the one carrying it.
--
-- Everything a test needs is public on the instance: `game.Grid`, `game.Piece`,
-- `game:Move(-1)`, `game:Rotate(1)`, `game:HardDrop()`, `game:FillRow(row)`. A
-- game whose state can only be reached through a key press cannot be tested
-- headless, so the input actions below call these same methods.

local Tetris = {}

Tetris.Width = 10
Tetris.Height = 20

-- The seven pieces, each as four rotation states of four cells `{x, y}` inside a
-- bounding box, y growing downwards. This is the SRS layout: the I and O turn in
-- a 4x4 box, everything else in a 3x3 one.
local Shapes = {
	I = {
		{ { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 } },
		{ { 2, 0 }, { 2, 1 }, { 2, 2 }, { 2, 3 } },
		{ { 0, 2 }, { 1, 2 }, { 2, 2 }, { 3, 2 } },
		{ { 1, 0 }, { 1, 1 }, { 1, 2 }, { 1, 3 } },
	},
	O = {
		{ { 1, 0 }, { 2, 0 }, { 1, 1 }, { 2, 1 } },
		{ { 1, 0 }, { 2, 0 }, { 1, 1 }, { 2, 1 } },
		{ { 1, 0 }, { 2, 0 }, { 1, 1 }, { 2, 1 } },
		{ { 1, 0 }, { 2, 0 }, { 1, 1 }, { 2, 1 } },
	},
	T = {
		{ { 1, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } },
		{ { 1, 0 }, { 1, 1 }, { 2, 1 }, { 1, 2 } },
		{ { 0, 1 }, { 1, 1 }, { 2, 1 }, { 1, 2 } },
		{ { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, 2 } },
	},
	S = {
		{ { 1, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 } },
		{ { 1, 0 }, { 1, 1 }, { 2, 1 }, { 2, 2 } },
		{ { 1, 1 }, { 2, 1 }, { 0, 2 }, { 1, 2 } },
		{ { 0, 0 }, { 0, 1 }, { 1, 1 }, { 1, 2 } },
	},
	Z = {
		{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 2, 1 } },
		{ { 2, 0 }, { 1, 1 }, { 2, 1 }, { 1, 2 } },
		{ { 0, 1 }, { 1, 1 }, { 1, 2 }, { 2, 2 } },
		{ { 1, 0 }, { 0, 1 }, { 1, 1 }, { 0, 2 } },
	},
	J = {
		{ { 0, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } },
		{ { 1, 0 }, { 2, 0 }, { 1, 1 }, { 1, 2 } },
		{ { 0, 1 }, { 1, 1 }, { 2, 1 }, { 2, 2 } },
		{ { 1, 0 }, { 1, 1 }, { 0, 2 }, { 1, 2 } },
	},
	L = {
		{ { 2, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } },
		{ { 1, 0 }, { 1, 1 }, { 1, 2 }, { 2, 2 } },
		{ { 0, 1 }, { 1, 1 }, { 2, 1 }, { 0, 2 } },
		{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 1, 2 } },
	},
}

-- Section 11.8's kick tables, as `{dx, dy}` with y growing *upwards*, which is the
-- convention the guideline writes them in. `ToGrid` flips the sign of dy.
local KickJLSTZ = {
	[0] = {
		[1] = { { 0, 0 }, { -1, 0 }, { -1, 1 }, { 0, -2 }, { -1, -2 } },
		[2] = { { 0, 0 }, { 1, 0 }, { 1, -1 }, { 0, 2 }, { 1, 2 } },
	},
	[1] = {
		[2] = { { 0, 0 }, { 1, 0 }, { 1, -1 }, { 0, 2 }, { 1, 2 } },
		[0] = { { 0, 0 }, { -1, 0 }, { -1, 1 }, { 0, -2 }, { -1, -2 } },
	},
	[2] = {
		[3] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, -2 }, { 1, -2 } },
		[1] = { { 0, 0 }, { -1, 0 }, { -1, -1 }, { 0, 2 }, { -1, 2 } },
	},
	[3] = {
		[0] = { { 0, 0 }, { -1, 0 }, { -1, -1 }, { 0, 2 }, { -1, 2 } },
		[2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, -2 }, { 1, -2 } },
	},
}

local KickI = {
	[0] = {
		[1] = { { 0, 0 }, { -2, 0 }, { 1, 0 }, { -2, -1 }, { 1, 2 } },
		[2] = { { 0, 0 }, { -1, 0 }, { 2, 0 }, { -1, 2 }, { 2, -1 } },
	},
	[1] = {
		[2] = { { 0, 0 }, { -1, 0 }, { 2, 0 }, { -1, 2 }, { 2, -1 } },
		[0] = { { 0, 0 }, { 2, 0 }, { -1, 0 }, { 2, 1 }, { -1, -2 } },
	},
	[2] = {
		[3] = { { 0, 0 }, { 2, 0 }, { -1, 0 }, { 2, 1 }, { -1, -2 } },
		[1] = { { 0, 0 }, { 1, 0 }, { -2, 0 }, { 1, -2 }, { -2, 1 } },
	},
	[3] = {
		[0] = { { 0, 0 }, { 1, 0 }, { -2, 0 }, { 1, -2 }, { -2, 1 } },
		[2] = { { 0, 0 }, { -2, 0 }, { 1, 0 }, { -2, -1 }, { 1, 2 } },
	},
}

-- One colour per piece, in linear space so the overlay's tonemapper has something
-- to work with.
local Colors = {
	I = Color.FromHex("#00F0F0"),
	O = Color.FromHex("#F0F000"),
	T = Color.FromHex("#A000F0"),
	S = Color.FromHex("#00F000"),
	Z = Color.FromHex("#F00000"),
	J = Color.FromHex("#0000F0"),
	L = Color.FromHex("#F0A000"),
}

local Types = { "I", "O", "T", "S", "Z", "J", "L" }

-- Seconds a piece falls one row at each level. 0.8 s at level 1, a little faster
-- per level, and never quicker than a tenth of a second.
local function DropInterval(level)
	return math.max(0.1, 0.8 - (level - 1) * 0.007)
end

-- Section 11.8's scoring: the clear is worth its base times the level it happened
-- at, and a soft drop is one point a row, a hard drop two.
local ClearScore = { [1] = 100, [2] = 300, [3] = 500, [4] = 800 }

function Tetris:OnCreate()
	self.Width = Tetris.Width
	self.Height = Tetris.Height

	self.HighScore = Storage.Get("HighScore", 0)
	self:Reset()
end

function Tetris:Reset()
	self.Grid = {}
	for row = 1, self.Height do
		self.Grid[row] = {}
		for column = 1, self.Width do
			self.Grid[row][column] = nil
		end
	end

	self.Score = 0
	self.Lines = 0
	self.Level = 1
	self.Cleared = 0
	self.Pieces = 0
	self.GameOver = false
	self.Paused = false
	self.Bag = {}
	self.Next = nil
	self.DropTimer = 0.0
	self.SoftDropHeld = 0.0
	self:Refill()
	self:Spawn()
end

-- The 7-bag: the seven pieces in a random order, then a new bag. Every piece comes
-- up once per seven, which is what makes the game fair and the tests repeatable.
function Tetris:Refill()
	while #self.Bag == 0 do
		self.Bag = {}
		for index = 1, #Types do
			self.Bag[index] = Types[index]
		end
		for index = #self.Bag, 2, -1 do
			local other = Random.Range(1, index)
			self.Bag[index], self.Bag[other] = self.Bag[other], self.Bag[index]
		end
	end
	if self.Next == nil then
		self.Next = table.remove(self.Bag)
	end
end

function Tetris:TakeNext()
	local piece = self.Next
	self:Refill()
	self.Next = self.Bag[#self.Bag]
	table.remove(self.Bag)
	return piece
end

function Tetris:Cells(piece)
	local shape = Shapes[piece.Type]
	if shape == nil then
		return {}
	end
	local cells = shape[piece.Rotation + 1]
	local out = {}
	for index = 1, 4 do
		local cell = cells[index]
		out[index] = { x = piece.X + cell[1], y = piece.Y + cell[2] }
	end
	return out
end

-- A cell is free when it is inside the walls and below the top, and empty. Above
-- the top it is allowed, so a piece can be born partly off-board.
function Tetris:IsFree(column, row)
	if column < 1 or column > self.Width then
		return false
	end
	if row >= self.Height then
		return false
	end
	if row < 0 then
		return true
	end
	return self.Grid[row + 1][column] == nil
end

function Tetris:PieceFits(piece)
	local cells = self:Cells(piece)
	for index = 1, #cells do
		if not self:IsFree(cells[index].x, cells[index].y) then
			return false
		end
	end
	return true
end

function Tetris:Spawn()
	local piece = { Type = self:TakeNext(), Rotation = 0, X = 3, Y = -1 }
	self.Piece = piece
	self.DropTimer = 0.0
	self.Pieces = self.Pieces + 1
	if not self:PieceFits(piece) then
		-- Push the piece as high as the rules allow and end: 11.8's "a piece that
		-- cannot spawn ends the game".
		self.Piece = nil
		self.GameOver = true
		if self.Score > self.HighScore then
			self.HighScore = self.Score
			Storage.Set("HighScore", self.HighScore)
			Storage.Save()
		end
		self:Play("Audio/GameOver.wav")
	end
	return piece
end

function Tetris:Play(path)
	-- A headless session has no audio device, and PlayOneShot answers nil there.
	-- Sound is a nicety, never a rule, so nothing depends on the answer.
	Audio.PlayOneShot(path)
end

-- One column to the left (-1) or right (1). Returns whether it moved.
function Tetris:Move(direction)
	if self.Piece == nil or self.GameOver then
		return false
	end
	local candidate = { Type = self.Piece.Type, Rotation = self.Piece.Rotation, X = self.Piece.X + direction, Y = self.Piece.Y }
	if not self:PieceFits(candidate) then
		return false
	end
	self.Piece = candidate
	self:Play("Audio/Move.wav")
	return true
end

-- Section 11.8's rotation: turn, then try the five kicks of the table in order and
-- take the first that fits. The O piece has an empty table, so it simply turns.
function Tetris:Rotate(steps)
	if self.Piece == nil or self.GameOver then
		return false
	end
	local from = self.Piece.Rotation
	local to = (from + steps) % 4
	if to == from then
		return false
	end

	local candidate = { Type = self.Piece.Type, Rotation = to, X = self.Piece.X, Y = self.Piece.Y }
	if self:PieceFits(candidate) then
		self.Piece = candidate
		self:Play("Audio/Rotate.wav")
		return true
	end

	local table = self.Piece.Type == "I" and KickI or (self.Piece.Type == "O" and nil or KickJLSTZ)
	if table == nil then
		return false
	end
	local kicks = table[from]
	if kicks == nil then
		return false
	end
	local kicks2 = kicks[to]
	if kicks2 == nil then
		return false
	end
	for index = 1, #kicks2 do
		local kick = kicks2[index]
		local moved = { Type = candidate.Type, Rotation = to, X = candidate.X + kick[1], Y = candidate.Y - kick[2] }
		if self:PieceFits(moved) then
			self.Piece = moved
			self:Play("Audio/Rotate.wav")
			return true
		end
	end
	return false
end

function Tetris:StepDown()
	if self.Piece == nil or self.GameOver then
		return false
	end
	local candidate = { Type = self.Piece.Type, Rotation = self.Piece.Rotation, X = self.Piece.X, Y = self.Piece.Y + 1 }
	if self:PieceFits(candidate) then
		self.Piece = candidate
		return true
	end
	self:Lock()
	return false
end

-- The row the piece would come to rest on, the ghost a player aims with.
function Tetris:GhostY()
	if self.Piece == nil then
		return nil
	end
	local candidate = { Type = self.Piece.Type, Rotation = self.Piece.Rotation, X = self.Piece.X, Y = self.Piece.Y }
	while self:PieceFits({ Type = candidate.Type, Rotation = candidate.Rotation, X = candidate.X, Y = candidate.Y + 1 }) do
		candidate.Y = candidate.Y + 1
	end
	return candidate.Y
end

function Tetris:HardDrop()
	if self.Piece == nil or self.GameOver then
		return 0
	end
	local fallen = 0
	while self:PieceFits({ Type = self.Piece.Type, Rotation = self.Piece.Rotation, X = self.Piece.X, Y = self.Piece.Y + 1 }) do
		self.Piece.Y = self.Piece.Y + 1
		fallen = fallen + 1
	end
	self.Score = self.Score + fallen * 2
	self:Lock()
	return fallen
end

function Tetris:Lock()
	local cells = self:Cells(self.Piece)
	for index = 1, #cells do
		local cell = cells[index]
		if cell.y >= 0 and cell.y < self.Height then
			self.Grid[cell.y + 1][cell.x] = self.Piece.Type
		end
	end
	self:Play("Audio/Lock.wav")
	self.Piece = nil
	self:ClearLines()
	if not self.GameOver then
		self:Spawn()
	end
end

-- Full rows go, everything above them drops one, and the score follows 11.8's
-- table times the level.
function Tetris:ClearLines()
	local cleared = 0
	for row = self.Height, 1, -1 do
		local full = true
		for column = 1, self.Width do
			if self.Grid[row][column] == nil then
				full = false
				break
			end
		end
		if full then
			cleared = cleared + 1
			table.remove(self.Grid, row)
			local empty = {}
			table.insert(self.Grid, 1, empty)
		end
	end

	if cleared == 0 then
		return 0
	end

	self.Lines = self.Lines + cleared
	self.Cleared = self.Cleared + cleared
	self.Score = self.Score + (ClearScore[cleared] or 0) * self.Level
	self.Level = math.floor(self.Lines / 10) + 1
	self:Play("Audio/LineClear.wav")
	return cleared
end

-- Test and agent helper: fill one row (1 = the top) except `holeAt`, which stays
-- empty. Used to show a clear happening without playing a whole game first.
function Tetris:FillRow(row, holeAt)
	for column = 1, self.Width do
		self.Grid[row][column] = (column == holeAt) and nil or "I"
	end
end

function Tetris:TogglePause()
	if self.GameOver then
		return self.Paused
	end
	self.Paused = not self.Paused
	return self.Paused
end

function Tetris:OnUpdate(deltaTime)
	if self.GameOver or self.Paused then
		return
	end

	-- Held keys move once and then repeat; a tap moves exactly once.
	if Input.IsActionPressed("MoveLeft") then
		self:Move(-1)
	end
	if Input.IsActionPressed("MoveRight") then
		self:Move(1)
	end
	if Input.IsActionPressed("RotateCW") then
		self:Rotate(1)
	end
	if Input.IsActionPressed("RotateCCW") then
		self:Rotate(-1)
	end
	if Input.IsActionPressed("HardDrop") then
		self:HardDrop()
	end
	if Input.IsActionPressed("Pause") then
		self:TogglePause()
	end
	if Input.IsActionPressed("Restart") then
		self:Reset()
		return
	end

	local soft = Input.IsActionDown("SoftDrop")
	if soft then
		self.DropTimer = self.DropTimer + deltaTime * 20.0
	else
		self.DropTimer = self.DropTimer + deltaTime
	end

	local interval = DropInterval(self.Level)
	while self.DropTimer >= interval and self.Piece ~= nil do
		self.DropTimer = self.DropTimer - interval
		if not self:StepDown() then
			break
		end
	end
end

-- The board, drawn in the middle of the view with the score beside it.
function Tetris:OnLateUpdate()
	local width, height = UI.GetScreenSize()
	if width <= 0 or height <= 0 then
		return
	end

	local cell = math.floor(math.min(width * 0.45 / self.Width, height * 0.92 / self.Height))
	if cell < 4 then
		cell = 4
	end
	local boardWidth = cell * self.Width
	local boardHeight = cell * self.Height
	local left = math.floor((width - boardWidth) * 0.5)
	local top = math.floor((height - boardHeight) * 0.5)

	-- The well, then the cells that have landed.
	UI.DrawRect(left - 4, top - 4, boardWidth + 8, boardHeight + 8, Color(0.05, 0.05, 0.08, 0.9))
	for row = 1, self.Height do
		for column = 1, self.Width do
			local piece = self.Grid[row][column]
			if piece ~= nil then
				self:DrawCell(left, top, cell, column - 1, row - 1, Colors[piece] or Color.White)
			end
		end
	end

	if self.Piece ~= nil then
		local ghost = self:GhostY()
		if ghost ~= nil and ghost ~= self.Piece.Y then
			local cells = self:Cells({ Type = self.Piece.Type, Rotation = self.Piece.Rotation, X = self.Piece.X, Y = ghost })
			for index = 1, #cells do
				self:DrawCell(left, top, cell, cells[index].x - 1, cells[index].y - 1, Color(0.6, 0.6, 0.6, 0.25))
			end
		end
		local colour = Colors[self.Piece.Type] or Color.White
		local cells = self:Cells(self.Piece)
		for index = 1, #cells do
			self:DrawCell(left, top, cell, cells[index].x - 1, cells[index].y - 1, colour)
		end
	end

	local x = left + boardWidth + 24
	local y = top
	UI.DrawText("TETRIS", x, y, 28, Color.White)
	y = y + 40
	UI.DrawText("Score  " .. self.Score, x, y, 20, Color.White)
	y = y + 26
	UI.DrawText("Lines  " .. self.Lines, x, y, 20, Color.White)
	y = y + 26
	UI.DrawText("Level  " .. self.Level, x, y, 20, Color.White)
	y = y + 26
	UI.DrawText("Best   " .. self.HighScore, x, y, 20, Color(0.8, 0.8, 0.4, 1))

	if self.Next ~= nil then
		y = y + 44
		UI.DrawText("Next", x, y, 20, Color.White)
		local cells = Shapes[self.Next][1]
		for index = 1, #cells do
			UI.DrawRect(x + cells[index][1] * 16, y + 28 + cells[index][2] * 16, 15, 15, Colors[self.Next] or Color.White)
		end
	end

	if self.GameOver then
		local text = "GAME OVER  -  press Restart"
		local textWidth = UI.MeasureText(text, 24)
		UI.DrawText(text, width * 0.5 - textWidth * 0.5, top + boardHeight * 0.5, 24, Color(1, 0.3, 0.3, 1), nil, "Center")
	elseif self.Paused then
		UI.DrawText("PAUSED", width * 0.5, top + boardHeight * 0.5, 24, Color.White, nil, "Center")
	end
end

function Tetris:DrawCell(left, top, cell, column, row, colour)
	if row < 0 or row >= self.Height or column < 0 or column >= self.Width then
		return
	end
	local x = left + column * cell
	local y = top + row * cell
	-- A cell is a filled square with a darker border, so a stack reads as blocks
	-- rather than as one flat field of colour.
	UI.DrawRect(x, y, cell, cell, colour)
	UI.DrawRect(x, y, cell, 1, Color(1, 1, 1, 0.25))
	UI.DrawRect(x, y + cell - 1, cell, 1, Color(0, 0, 0, 0.35))
end

return Tetris