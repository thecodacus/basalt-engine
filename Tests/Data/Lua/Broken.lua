-- A syntax error inside a table: 04-AssetSystem.md section 4.4.8 step 6 says the
-- script still imports, with the error recorded on the asset. Used by the test
-- "Asset: script import extracts properties".

local Broken = {}

Broken.Properties = {
	Speed = { Type = "Float", Default = 1.5 },

function Broken:OnUpdate()
end

return Broken