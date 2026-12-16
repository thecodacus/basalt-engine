-- One property of every type of 09-Scripting.md section 9.2.2, so a single
-- import exercises the whole schema of 04-AssetSystem.md section 4.4.8 step 5.
-- Used by the test "Asset: script import extracts properties".

local Spinner = {}

Spinner.PausedUpdate = false

Spinner.Properties = {
	Axis = { Type = "Vec3", Default = Vec3(0, 1, 0), Tooltip = "The axis to spin around" },
	Body = { Type = "Mesh" },
	Corners = { Type = "Vec4", Default = Vec4(1, 2, 3, 4) },
	Count = { Type = "Int", Default = 5, Min = 0, Max = 10 },
	Cue = { Type = "AudioClip" },
	Decal = { Type = "Texture" },
	Difficulty = { Type = "Enum", Default = "Hard", Values = { "Easy", "Normal", "Hard" } },
	Enabled = { Type = "Bool", Default = true },
	Face = { Type = "Font" },
	Fov = { Type = "Float", Default = 2.5, Min = 10.0, Max = 120.0 },
	Label = { Type = "String", Default = "Hello" },
	Offset = { Type = "Vec2", Default = Vec2(1, 2) },
	Prefab = { Type = "Prefab" },
	Rotation = { Type = "Quat", Default = Quat.Identity },
	Skin = { Type = "Material" },
	Sky = { Type = "EnvironmentMap" },
	Stage = { Type = "Scene" },
	Target = { Type = "Entity" },
	Tint = { Type = "Color", Default = Color(1, 0.5, 0, 1) },
}

function Spinner:OnUpdate(deltaTime)
	self.Entity.Transform.Translation = self.Entity.Transform.Translation + self.Axis * self.Count * deltaTime
end

return Spinner