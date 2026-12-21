-- Assets/Scripts/FeatureDriver.lua
-- The every-feature project's scripted entity: it exists so the tests can reach
-- a script instance (Entity:GetScript), a property schema and the managed
-- coroutines of 09-Scripting.md section 9.3.6, none of which a test can create
-- on its own.

local FeatureDriver = {
	Properties = {
		Speed = { Type = "Float", Default = 2.0, Min = 0, Max = 100, Tooltip = "Metres per second" },
		Label = { Type = "String", Default = "driver", Tooltip = "Shown in the console" },
		Spins = { Type = "Int", Default = 0, Min = 0, Max = 1000 },
		Tint = { Type = "Color", Default = Color.FromHex("#FF8040") },
		Heading = { Type = "Quat", Default = Quat.Euler(0, 90, 0) },
		Mood = { Type = "Enum", Values = { "Idle", "Moving", "Done" }, Default = "Idle" },
	},
}

function FeatureDriver:OnCreate()
	self.Turns = 0
	self.Stopped = 0
	self.Finished = false
end

-- Starts a coroutine that yields through every managed wait, so a test can watch
-- it run, stop it and see that stopping worked.
function FeatureDriver:StartSpin()
	self.Turns = 0
	return self:StartCoroutine(function()
		WaitFrames(1)
		self.Turns = self.Turns + 1
		WaitForFixedUpdate()
		self.Turns = self.Turns + 2
		WaitUntil(function() return self.Turns >= 2 end)
		self.Turns = self.Turns + 4
		Wait(0.0)
		self.Turns = self.Turns + 8
		self.Finished = true
	end)
end

-- A coroutine that never finishes on its own, for the stop paths.
function FeatureDriver:StartForever()
	self.Stopped = 0
	return self:StartCoroutine(function()
		while true do
			WaitFrames(1)
			self.Stopped = self.Stopped + 1
		end
	end)
end

function FeatureDriver:Stop()
	self:StopAllCoroutines()
end

return FeatureDriver
