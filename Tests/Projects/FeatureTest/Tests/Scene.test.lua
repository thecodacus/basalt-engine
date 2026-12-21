-- The every-feature project's scene coverage: Entity, Scene, Name, Tag and the
-- asset lookups (09-Scripting.md section 9.6), against the fixtures the scene
-- file carries.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Tags = { "Scene" },

	Tests = {
		Names = function()
			local ground = Scene.FindByName("Ground")
			Test.Assert(ground ~= nil, "FindByName finds an entity in the scene")
			Test.Assert(Scene.FindByName("NoSuchEntity") == nil, "FindByName answers nil for a name that is absent")
			-- The ID is the entity's UUID as 16 hex characters. It is not a value the
			-- test may hard-code: it belongs to the scene file, and a scene that
			-- grows an entity would break the test rather than the engine.
			Test.Assert(ground.ID:len() == 16, "an entity knows its ID")
			Test.Assert(ground.ID:match("^%x+$") ~= nil, "the ID is hexadecimal")
			Test.AssertEqual(Scene.FindByID(ground.ID).Name, "Ground", "FindByID finds the same entity")
			Test.Assert(Scene.FindByID("0000000000000fff") == nil, "FindByID answers nil for an unknown ID")
			Test.AssertEqual(ground.Name, "Ground", "an entity knows its name")
			Test.AssertEqual(ground.Tag, "", "an entity with no Tag has an empty one")
			Test.Assert(ground:IsValid(), "an entity from the scene is valid")

			local renamed = Scene.FindByName("Root")
			renamed.Name = "Renamed"
			Test.AssertEqual(Scene.FindByName("Renamed").ID, renamed.ID, "renaming keeps the ID")

			local duplicate = Scene.FindAllByName("Renamed")
			Test.AssertEqual(#duplicate, 1, "FindAllByName returns one entity")

			local missing = Scene.FindByName("Renamed")
			missing.Name = "Renamed2"
			Test.AssertEqual(Scene.FindByName("Renamed2").ID, missing.ID, "a name change is visible to the scene")
		end,

		Tags = function()
			local enemies = Scene.FindAllByTag("Enemy")
			Test.AssertEqual(#enemies, 3, "FindAllByTag finds every entity carrying the tag")
			local active = 0
			for _, enemy in ipairs(enemies) do
				if enemy:IsActive() then
					active = active + 1
				end
			end
			Test.AssertEqual(active, 2, "an inactive entity is not active")

			local hidden = Scene.FindByName("Hidden")
			Test.Assert(not hidden:IsActive(), "the scene file's Active: false made the entity inactive")
			Test.Assert(not hidden:IsActiveSelf(), "IsActiveSelf is false for it too")
			hidden.SetActive(hidden, true)
			Test.Assert(hidden:IsActiveSelf(), "SetActive(true) activates it")
			hidden.SetActive(hidden, false)
			Test.Assert(not hidden:IsActiveSelf(), "SetActive(false) deactivates it")

			Test.AssertEqual(#Scene.FindAllByTag("NoSuchTag"), 0, "an unknown tag has no entities")
			Test.AssertEqual(Scene.FindByName("Ground").Tag, "", "an entity with no Tag reports an empty one")
		end,

		Tree = function()
			local root = Scene.FindByName("Root")
			local childA = Scene.FindByName("ChildA")
			local childB = Scene.FindByName("ChildB")

			Test.AssertEqual(childA:GetParent().ID, root.ID, "GetParent returns the parent")
			Test.AssertEqual(#root:GetChildren(), 2, "GetChildren returns both children")

			local found = root:FindChild("ChildB")
			Test.Assert(found ~= nil and found.ID == childB.ID, "FindChild finds a child by name")
			Test.Assert(root:FindChild("NoSuchChild") == nil, "FindChild answers nil for a name that is absent")

			childB.SetParent(childB, root)
			Test.AssertEqual(childB:GetParent().ID, root.ID, "SetParent keeps the parent")
			childB.SetParent(childB, nil)
			Test.Assert(childB:GetParent() == nil, "SetParent(nil) orphans the entity")

			-- The world transform follows the hierarchy, so this is the observable
			-- half of reparenting.
			root.Transform.Translation = Vec3(10, 0, 0)
			Test.WaitFrames(1)
			Test.AssertNear(childA.Transform:GetWorldPosition().x, 10, 1e-4, "a child moves with its parent")
			Test.AssertNear(childB.Transform:GetWorldPosition().x, 0, 1e-4, "an orphan does not")
			root.Transform.Translation = Vec3(0, 0, 0)
		end,

		Queries = function()
			-- FindAllWith answers every entity that carries all of the named
			-- components (09-Scripting.md section 9.6.11).
			local boxes = Scene.FindAllWith("RigidBody", "BoxCollider")
			Test.Assert(#boxes >= 1, "the scene has dynamic boxes with colliders")
			local allHaveIt = true
			for _, entity in ipairs(boxes) do
				allHaveIt = allHaveIt and entity:HasComponent("BoxCollider")
			end
			Test.Assert(allHaveIt, "and every one of them has both components")

			local none = Scene.FindAllWith("Camera", "AudioSource")
			Test.Assert(#none == 0, "an entity carrying neither returns nothing")

			-- A component name the engine does not have is a script error rather
			-- than an empty list, so a typo is not read as "nothing matches".
			local ok = pcall(Scene.FindAllWith, "NoSuchComponent")
			Test.Assert(ok == false, "an unknown component name is refused")
		end,

		Components = function()
			local ground = Scene.FindByName("Ground")
			Test.Assert(ground:HasComponent("Mesh"), "Ground has a Mesh")
			Test.Assert(not ground:HasComponent("Camera"), "Ground has no Camera")

			local mesh = ground:GetComponent("Mesh")
			Test.Assert(mesh ~= nil, "GetComponent returns the component")
			-- The scene's own value, whatever it is: the test reads it, writes the
			-- other one and puts it back, so it never depends on which one that is.
			local cast = mesh.CastShadows
			Test.Assert(type(cast) == "boolean", "a component's fields are readable")
			mesh.CastShadows = not cast
			Test.AssertEqual(ground.Mesh.CastShadows, not cast, "the shorthand reads the same component")
			mesh.CastShadows = cast

			local bad, message = pcall(ground.GetComponent, ground, "Camera")
			Test.Assert(not bad and message ~= nil, "GetComponent raises for a component the entity lacks")

			-- Adding and removing on the play session's copy only.
			local added = ground:AddComponent("Tag", { Tag = "Temp" })
			Test.Assert(ground:HasComponent("Tag"), "AddComponent adds it")
			Test.AssertEqual(added.Tag, "Temp", "the fields table is applied")
			ground:RemoveComponent("Tag")
			Test.Assert(not ground:HasComponent("Tag"), "RemoveComponent removes it")
			Test.Assert(ground:GetScript() == nil, "GetScript is nil without a script")
		end,

		Lifecycle = function()
			local spawned = Scene.CreateEntity("Spawned")
			Test.Assert(spawned ~= nil and spawned:IsValid(), "CreateEntity makes a valid entity")
			Test.AssertEqual(Scene.FindByName("Spawned").ID, spawned.ID, "the new entity is findable")

			local child = Scene.CreateEntity("SpawnedChild", spawned)
			Test.AssertEqual(child:GetParent().ID, spawned.ID, "CreateEntity takes a parent")

			Test.Assert(Scene.Destroy(spawned), "Destroy reports success")
			Test.WaitFrames(2)
			Test.Assert(not spawned:IsValid(), "a destroyed entity is invalid")

			Test.Assert(not Scene.Destroy(spawned), "destroying twice reports failure")
			Test.AssertEqual(Scene.GetName(), "AllFeatures", "the scene knows its name")

			local camera = Scene.GetPrimaryCamera()
			Test.Assert(camera ~= nil and camera.Name == "Main Camera", "GetPrimaryCamera returns the primary camera")

			-- Pausing stops the clock but not the test.
			Scene.SetPaused(true)
			Test.Assert(Scene.IsPaused(), "the scene reports itself paused")
			Scene.SetPaused(false)
			Test.Assert(not Scene.IsPaused(), "and unpaused")
		end,

		Assets = function()
			local mesh = Assets.Get("engine://Meshes/Cube")
			Test.Assert(mesh ~= nil, "Assets.Get loads a built-in mesh")
			Test.AssertEqual(mesh.Type, "Mesh", "an asset knows its type")
			Test.AssertEqual(mesh.ID, "0000000000000001", "an asset knows its handle")
			Test.AssertEqual(mesh.Path, "engine://Meshes/Cube", "a built-in asset's path is its engine path")

			local plane = Assets.GetByID("0000000000000003")
			Test.Assert(plane ~= nil and plane.Path == "engine://Meshes/Plane", "GetByID finds an asset by handle")

			local material = Assets.Get("Materials/Ground.mat")
			Test.Assert(material ~= nil and material.Type == "Material", "a project material loads")

			Test.Assert(Assets.Get("NoSuchAsset.png") == nil, "a missing path answers nil")

			local bad, message = pcall(Assets.GetByID, "not-a-handle")
			Test.Assert(not bad and message ~= nil, "GetByID raises for something that is not a handle")
		end,
	},
}
