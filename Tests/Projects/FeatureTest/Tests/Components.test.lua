-- Components.test.lua -- every reflected component, one case each.
--
-- Section 13.4.1 asks for a project that exercises every component's fields, and
-- section 13.4.3 counts a field only when a script reads and writes it. So each
-- case here walks a component's script-visible fields in both directions and
-- compares what came back. Fields without a Lua form -- asset references, UUID
-- lists and a bvec3 -- are not reachable from a script at all (section 9.5.3), so
-- they are not in these lists.
--
-- A value type has no equality operators bound, so a comparison is per component;
-- and a colour answers to r, g, b, a while every other vector answers to x, y, z.

-- The components a value type reads and writes by name.
local COMPONENTS = {
	Vec2 = { "x", "y" },
	Vec3 = { "x", "y", "z" },
	Vec4 = { "x", "y", "z", "w" },
	Color = { "r", "g", "b", "a" },
	Quat = { "x", "y", "z", "w" },
}

local function Approximately(actual, expected, epsilon)
	return math.abs(actual - expected) <= (epsilon or 0.0001)
end

local function IsScalar(typeName)
	return typeName == "Float" or typeName == "Int" or typeName == "String" or typeName == "Bool" or typeName == "Enum"
end

local function Describe(value)
	if type(value) == "table" then return tostring(value[1]) end
	return tostring(value)
end

-- Writes each field and reads it straight back. `fields` is a list of
-- { typeName, fieldName, ...components } in the notation section 9.6.2 gives, so
-- { "Vec3", "Size", 1, 2, 3 } writes a Vec3 field called Size.
local function roundTrip(entity, componentName, fields)
	local component = entity[componentName]
	Test.Assert(component ~= nil, componentName .. " is reachable from the entity")
	for _, entry in ipairs(fields) do
		local typeName, name = entry[1], entry[2]
		local value
		if IsScalar(typeName) then
			value = entry[3]
		else
			value = _G[typeName](table.unpack(entry, 3))
		end

		component[name] = value
		local read = component[name]
		Test.Assert(read ~= nil, componentName .. "." .. name .. " reads back")
		if IsScalar(typeName) then
			if typeName == "Float" then
				Test.Assert(Approximately(read, value),
					string.format("%s.%s: actual %.7g, expected %.7g", componentName, name, read, value))
			else
				Test.Assert(read == value,
					string.format("%s.%s: actual %s, expected %s", componentName, name, Describe(read), Describe(value)))
			end
		else
			for _, key in ipairs(COMPONENTS[typeName]) do
				Test.Assert(Approximately(read[key], value[key]),
					string.format("%s.%s.%s: actual %.7g, expected %.7g", componentName, name, key, read[key], value[key]))
			end
		end
	end
end

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Components" },
	Tests = {
		-- The three components every entity carries, plus the entity's own name and
		-- tag shorthands.
		Identity = function()
			local entity = Scene.CreateEntity("Probe")
			Test.Assert(entity.ID ~= nil and #entity.ID == 16, "an entity has a 16-hex-digit ID")
			Test.Assert(entity.Name == "Probe", "the entity name is readable")
			entity.Name = "Renamed"
			Test.Assert(entity.Name == "Renamed", "the entity name is writable")

			Test.Assert(entity.Tag == "", "an entity starts untagged")
			entity.Tag = "Probe"
			Test.Assert(entity.Tag == "Probe", "the entity tag round-trips")

			-- The components themselves are reachable both as reflected components and
			-- as shorthands on the entity.
			local name = entity:GetComponent("Name")
			Test.Assert(name.Name == "Renamed", "the Name component carries the name")
			name.Name = "Twice Renamed"
			Test.Assert(name.Name == "Twice Renamed", "and its field is writable")
			Test.Assert(entity.Name == "Twice Renamed", "the entity shorthand follows the component")

			local tag = entity:GetComponent("Tag")
			Test.Assert(tag.Tag == "Probe", "the Tag component carries the tag")
			tag.Tag = "Retagged"
			Test.Assert(tag.Tag == "Retagged", "and its field is writable")
			Test.Assert(entity.Tag == "Retagged", "the entity shorthand follows that component too")

			-- Destroy takes the entity out of the scene at once for a script holding
			-- it; the removal itself is still the frame's job.
			local doomed = Scene.CreateEntity("Doomed")
			doomed:Destroy()
			Test.Assert(doomed:IsValid() == false, "a destroyed entity is no longer valid")
			Test.WaitFrames(1)
			Test.Assert(Scene.FindByName("Doomed") == nil, "and it is gone from the scene by the next frame")
		end,

		Transform = function()
			local entity = Scene.CreateEntity("Probe")
			local transform = entity.Transform
			Test.Assert(transform ~= nil, "every entity carries a Transform")

			roundTrip(entity, "Transform", {
				{ "Vec3", "Translation", 1.5, -2.25, 3 },
				{ "Quat", "Rotation", 0, 0.7071067811865476, 0, 0.7071067811865476 },
				{ "Vec3", "Scale", 2, 2, 2 },
			})

			-- Translate and Rotate take a space; Local is the default.
			transform.Translation = Vec3(0, 0, 0)
			transform.Rotation = Quat.Identity
			transform:Translate(Vec3(0, 0, -1))
			Test.Assert(Approximately(transform.Translation.z, -1), "Translate moves along local -Z by default")

			transform.Translation = Vec3(0, 0, 0)
			transform:Translate(Vec3(0, 0, -1), "World")
			Test.Assert(Approximately(transform.Translation.z, -1), "Translate honours an explicit World space")

			-- Rotate takes degrees (section 9.6.8). The rotation is reset first so the
			-- assertion is about this call and not about a previous one.
			transform.Rotation = Quat.Identity
			transform:Rotate(Vec3(0, 90, 0))
			Test.Assert(Approximately(transform.Rotation.w, math.cos(math.rad(45))),
				"Rotate takes degrees, so 90 degrees about Y is a 45-degree half-turn")
			Test.Assert(Approximately(transform.Rotation.y, math.sin(math.rad(45))),
				"the half-turn lands on the Y axis")

			-- LookAt orients the entity at a point, and takes an optional up axis.
			transform.Rotation = Quat.Identity
			transform.Translation = Vec3(0, 0, 0)
			transform:LookAt(Vec3(0, 0, -10))
			local euler = transform.Rotation:ToEuler()
			Test.Assert(Approximately(euler.y, 0, 0.01), "LookAt along -Z leaves the yaw at zero")

			transform:LookAt(Vec3(10, 0, 0), Vec3.Up)
			local turned = transform.Rotation:ToEuler()
			Test.Assert(Approximately(turned.y, -90, 0.01), "LookAt at +X turns the yaw to -90 degrees")

			-- Reparenting keeps the world transform (section 9.6.6), so the local
			-- translation is what changes; moving the parent afterwards moves the
			-- child with it.
			local parent = Scene.CreateEntity("Parent")
			local child = Scene.CreateEntity("Child")
			parent.Transform.Translation = Vec3(10, 0, 0)
			child.Transform.Translation = Vec3(0, 5, 0)
			local before = child.Transform:GetWorldPosition()
			Test.Assert(Approximately(before.x, 0, 0.001), "a root child sits where its local transform puts it")
			child:SetParent(parent)
			Test.Assert(Approximately(child.Transform:GetWorldPosition().x, before.x, 0.001),
				"reparenting keeps the world transform")
			Test.Assert(Approximately(child.Transform.Translation.x, -10, 0.001),
				"and moves the local transform to compensate")

			parent.Transform.Translation = Vec3(12, 0, 0)
			Test.Assert(Approximately(child.Transform:GetWorldPosition().x, before.x + 2, 0.001),
				"the child follows its parent")
			child:SetParent(nil)
			Test.Assert(Approximately(child.Transform:GetWorldPosition().x, before.x + 2, 0.001),
				"detaching keeps the world transform too")

			-- The world transform can also be written directly, which is the one
			-- transform write that goes through the parent chain.
			local world = Scene.CreateEntity("World")
			world.Transform:SetWorldPosition(Vec3(1, 2, 3))
			Test.Assert(Approximately(world.Transform.Translation.x, 1, 0.001), "SetWorldPosition lands the entity")
			world.Transform:SetWorldRotation(Quat.LookRotation(Vec3(0, 0, -1)))
			Test.Assert(Approximately(world.Transform:GetWorldRotation().w, 1, 0.001),
				"SetWorldRotation and GetWorldRotation round-trip")
			world.Transform:SetWorldRotation(Quat.Identity)
			world.Transform.Scale = Vec3(2, 3, 4)
			local scale = world.Transform:GetWorldScale()
			Test.Assert(Approximately(scale.y, 3, 0.001), "GetWorldScale reads the local scale of a root entity")

			-- The axes follow the rotation, and the two point conversions are each
			-- other's inverse.
			world.Transform.Rotation = Quat.Identity
			Test.Assert(Approximately(world.Transform:GetForward().z, -1, 0.001), "GetForward is local -Z")
			Test.Assert(Approximately(world.Transform:GetRight().x, 1, 0.001), "GetRight is local +X")
			Test.Assert(Approximately(world.Transform:GetUp().y, 1, 0.001), "GetUp is local +Y")

			world.Transform.Rotation = Quat.LookRotation(Vec3(0, 0, -1))
			world.Transform.Rotation = Quat.LookRotation(Vec3(1, 0, 0))
			Test.Assert(Approximately(world.Transform:GetForward().x, 1, 0.001),
				"GetForward follows the rotation")

			local point = Vec3(1, 2, 3)
			local transformed = world.Transform:TransformPoint(point)
			local back = world.Transform:InverseTransformPoint(transformed)
			Test.Assert(Approximately(back.x, point.x, 0.001) and Approximately(back.z, point.z, 0.001),
				"InverseTransformPoint undoes TransformPoint")
			local direction = world.Transform:TransformDirection(Vec3(0, 0, -1))
			local untransformed = world.Transform:InverseTransformDirection(direction)
			Test.Assert(Approximately(untransformed.z, -1, 0.001),
				"InverseTransformDirection undoes TransformDirection")

			-- EulerAngles is the rotation seen in degrees, and writes back.
			world.Transform.Rotation = Quat.Identity
			local angles = world.Transform.EulerAngles
			Test.Assert(Approximately(angles.y, 0, 0.01), "an identity rotation has no euler angles")
			world.Transform.EulerAngles = Vec3(0, 90, 0)
			local backToEuler = world.Transform.EulerAngles
			Test.Assert(Approximately(backToEuler.y, 90, 0.01), "writing EulerAngles sets the rotation")
			Test.Assert(Approximately(world.Transform:GetForward().x, -1, 0.01),
				"and a 90-degree yaw points along -X")
		end,

		-- Camera and PostProcess are on the main camera and on a second entity.
		Camera = function()
			local cameraEntity = Scene.FindByName("Main Camera")
			Test.Assert(cameraEntity.Camera ~= nil, "the camera carries a Camera component")
			local camera = cameraEntity.Camera
			Test.Assert(camera.Projection == "Perspective", "the projection reads as an enum name")

			roundTrip(cameraEntity, "Camera", {
				{ "Enum", "Projection", "Orthographic" },
				{ "Float", "FieldOfView", 73.5 },
				{ "Float", "OrthographicSize", 12.5 },
				{ "Float", "NearClip", 0.5 },
				{ "Float", "FarClip", 2500 },
				{ "Bool", "Primary", true },
				{ "Color", "ClearColor", 0.2, 0.4, 0.6, 1 },
			})
			camera.Projection = "Perspective"
			camera.Primary = true

			local effects = Scene.FindByName("PostProcess Target")
			Test.Assert(effects ~= nil, "the scene has a post-process target")
			roundTrip(effects, "PostProcess", {
				{ "Enum", "Exposure", "Manual" },
				{ "Float", "ExposureCompensation", 0.75 },
				{ "Float", "ManualExposure", 2.5 },
				{ "Float", "AdaptationSpeed", 1.5 },
				{ "Bool", "Bloom", true },
				{ "Float", "BloomIntensity", 0.4 },
				{ "Bool", "AmbientOcclusion", true },
				{ "Float", "AORadius", 0.75 },
				{ "Float", "AOIntensity", 1.25 },
				{ "Enum", "Tonemapper", "AgX" },
				{ "Enum", "AntiAliasing", "None" },
				{ "Float", "Vignette", 0.35 },
			})
			local post = effects.PostProcess
			post.Exposure = "Auto"
			post.Tonemapper = "ACES"
			post.AntiAliasing = "FXAA"
			post.Bloom = true
			post.AmbientOcclusion = true
		end,

		Mesh = function()
			local ground = Scene.FindByName("Ground")
			Test.Assert(ground.Mesh ~= nil, "the ground carries a Mesh component")
			roundTrip(ground, "Mesh", { { "Bool", "CastShadows", true }, { "Bool", "ReceiveShadows", false } })
			ground.Mesh.CastShadows = true
			ground.Mesh.ReceiveShadows = true
		end,

		Lights = function()
			local sun = Scene.FindByName("Sun").DirectionalLight
			Test.Assert(sun ~= nil, "the sun carries a DirectionalLight component")
			roundTrip(Scene.FindByName("Sun"), "DirectionalLight", {
				{ "Color", "Color", 0.5, 1, 0.25 },
				{ "Float", "Intensity", 3.5 },
				{ "Bool", "CastShadows", true },
				{ "Float", "ShadowDistance", 60 },
				{ "Int", "CascadeCount", 2 },
				{ "Float", "LightSize", 1.5 },
				{ "Float", "ShadowBias", 0.002 },
				{ "Float", "NormalBias", 0.04 },
			})

			local point = Scene.FindByName("PointLight")
			roundTrip(point, "PointLight", {
				{ "Color", "Color", 1, 0.5, 0 },
				{ "Float", "Intensity", 8 },
				{ "Float", "Range", 20 },
				{ "Float", "SourceRadius", 0.25 },
				{ "Bool", "CastShadows", true },
			})

			local spot = Scene.FindByName("SpotLight")
			roundTrip(spot, "SpotLight", {
				{ "Color", "Color", 0, 0.5, 1 },
				{ "Float", "Intensity", 12 },
				{ "Float", "Range", 30 },
				{ "Float", "InnerAngle", 15 },
				{ "Float", "OuterAngle", 35 },
				{ "Float", "SourceRadius", 0.5 },
				{ "Bool", "CastShadows", true },
			})

			local sky = Scene.FindByName("Sky").SkyLight
			Test.Assert(sky ~= nil, "the sky carries a SkyLight component")
			roundTrip(Scene.FindByName("Sky"), "SkyLight", {
				{ "Float", "Intensity", 1.25 },
				{ "Float", "Rotation", 90 },
				{ "Bool", "ShowSkybox", true },
				{ "Float", "SkyboxBlur", 0.1 },
			})
			Scene.FindByName("Sky").SkyLight.ShowSkybox = true
			Scene.FindByName("Sky").SkyLight.Intensity = 1
		end,

		RigidBody = function()
			local cube = Scene.FindByName("Cube_Dynamic")
			roundTrip(cube, "RigidBody", {
				{ "Enum", "Type", "Dynamic" },
				{ "Float", "Mass", 2 },
				{ "Float", "LinearDamping", 0.25 },
				{ "Float", "AngularDamping", 0.75 },
				{ "Float", "GravityFactor", 1.5 },
				{ "Bool", "IsTrigger", false },
				{ "Bool", "ContinuousDetection", true },
				{ "String", "Layer", "Player" },
				{ "Vec3", "InitialLinearVelocity", 0, 5, 0 },
				{ "Vec3", "InitialAngularVelocity", 0, 1, 0 },
			})
			local body = cube.RigidBody
			body.Type = "Dynamic"
			body.Layer = "Default"
			body.IsTrigger = false
			body.ContinuousDetection = true

			-- The scripted body moves under gravity, so a second case checks the
			-- simulation rather than the fields.
			Test.Assert(Scene.FindByName("Cube_Static").RigidBody.Type == "Static", "a static body reads back Static")
			Test.Assert(Scene.FindByName("Capsule_Kinematic").RigidBody.Type == "Kinematic",
				"a kinematic body reads back Kinematic")
		end,

		Colliders = function()
			local ground = Scene.FindByName("Ground")
			roundTrip(ground, "BoxCollider", {
				{ "Vec3", "HalfExtents", 4, 0.25, 4 },
				{ "Vec3", "Offset", 0, 0, 0 },
				{ "Float", "Friction", 0.75 },
				{ "Float", "Restitution", 0.1 },
				{ "Float", "Density", 1.5 },
			})
			ground.BoxCollider.HalfExtents = Vec3(4, 0.25, 4)

			roundTrip(Scene.FindByName("Sphere_Dynamic"), "SphereCollider", {
				{ "Float", "Radius", 1.25 },
				{ "Vec3", "Offset", 0, 0.5, 0 },
				{ "Float", "Friction", 0.4 },
				{ "Float", "Restitution", 0.9 },
				{ "Float", "Density", 2.5 },
			})
			roundTrip(Scene.FindByName("Capsule_Kinematic"), "CapsuleCollider", {
				{ "Float", "Radius", 0.4 },
				{ "Float", "HalfHeight", 0.6 },
				{ "Vec3", "Offset", 0, 0, 0 },
				{ "Float", "Friction", 0.3 },
				{ "Float", "Restitution", 0.2 },
				{ "Float", "Density", 1 },
			})
			roundTrip(Scene.FindByName("Convex_Mesh"), "MeshCollider", {
				{ "Bool", "Convex", true },
				{ "Float", "Friction", 0.6 },
				{ "Float", "Restitution", 0.05 },
				{ "Float", "Density", 3 },
			})
			roundTrip(Scene.FindByName("Character"), "CharacterController", {
				{ "Float", "Height", 2 },
				{ "Float", "Radius", 0.4 },
				{ "Float", "MaxSlopeAngle", 45 },
				{ "Float", "StepHeight", 0.35 },
				{ "String", "Layer", "Player" },
				{ "Float", "GravityFactor", 1.25 },
			})
			Scene.FindByName("Character").CharacterController.Layer = "Default"
		end,

		Audio = function()
			local music = Scene.FindByName("Music").AudioSource
			Test.Assert(music ~= nil, "the music emitter carries an AudioSource component")
			roundTrip(Scene.FindByName("Music"), "AudioSource", {
				{ "Float", "Volume", 0.5 },
				{ "Float", "Pitch", 1.25 },
				{ "Bool", "Loop", true },
				{ "Bool", "PlayOnStart", false },
				{ "Bool", "Spatial", true },
				{ "Float", "MinDistance", 1 },
				{ "Float", "MaxDistance", 100 },
				{ "Float", "Rolloff", 1.5 },
				{ "Enum", "Group", "Music" },
			})
			Scene.FindByName("Music").AudioSource.Group = "Master"
			Test.Assert(Scene.FindByName("Main Camera").AudioListener.Active == true,
				"the listener is active by default")
			Scene.FindByName("Main Camera").AudioListener.Active = true
		end,

		Text = function()
			local title = Scene.FindByName("ScreenTitle")
			roundTrip(title, "Text", {
				{ "String", "Text", "Feature test" },
				{ "Float", "Size", 48 },
				{ "Float", "WorldSize", 2 },
				{ "Color", "Color", 1, 0, 0, 1 },
				{ "Vec2", "Offset", 4, -4 },
				{ "Bool", "Billboard", true },
				{ "Enum", "Space", "Screen" },
				{ "Enum", "Anchor", "TopLeft" },
				{ "Enum", "Alignment", "Left" },
			})
			title.Text.Text = "Feature test"
			title.Text.Space = "World"
			title.Text.Anchor = "Center"
			title.Text.Alignment = "Center"
			Scene.FindByName("WorldLabel").Text.Billboard = true
		end,

		Script = function()
			-- The Script component's two fields are a script reference and a property
			-- table, neither of which has a Lua form, so what a script sees is the
			-- instance itself rather than the fields.
			local scripted = Scene.FindByName("Scripted")
			Test.Assert(scripted:HasComponent("Script"), "the scripted entity carries a Script component")
			local instance = scripted:GetScript()
			Test.Assert(instance ~= nil, "the scripted entity has a script instance")
			-- The scene overrides three of the six declared properties; the rest keep
			-- their defaults.
			Test.Assert(instance.Speed == 5.0, "the scene's property override reaches the instance")
			Test.Assert(instance.Label == "fixture", "a string property reads back")
			Test.Assert(instance.Mood == "Idle", "an enum property reads back as its name")
			instance.Label = "renamed"
			Test.Assert(instance.Label == "renamed", "a script property is writable")
			instance.Mood = "Moving"
			Test.Assert(instance.Mood == "Moving", "an enum property is writable by name")
		end,

		Prefab = function()
			-- A prefab instance is a component the editor fills in; from a script only
			-- its presence is visible, because a prefab reference has no Lua form.
			local entity = Scene.FindByName("Cube_Static")
			Test.Assert(entity:HasComponent("Mesh"), "an entity with a prefab source carries its Mesh")
		end,
	},
}