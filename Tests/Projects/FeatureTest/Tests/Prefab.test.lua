-- Prefab instantiation from a game script: `Scene.Instantiate`
-- (09-Scripting.md section 9.6.8) over the project's own Prefabs/Projectile.prefab,
-- and the instance semantics that come with it (05-ECS-Scene.md section 5.6.3).

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Tags = { "Prefab" },

	Tests = {
		Instantiate = function()
			-- The prefab is named by path, the way a script that does not hold the asset
			-- yet has to name it.
			local shot = Scene.Instantiate("Prefabs/Projectile.prefab", Vec3(1, 2, 3))
			Test.Assert(shot ~= nil, "Instantiate clones the prefab")
			Test.Assert(shot:IsValid(), "the clone is a valid entity")
			Test.AssertEqual(shot.Name, "Projectile", "the clone carries the prefab root's name")
			Test.AssertEqual(shot.Transform.Translation.x, 1.0, "the world position lands on the clone")
			Test.AssertEqual(shot.Transform.Translation.y, 2.0, "the world position lands on the clone")
			Test.AssertEqual(shot.Transform.Translation.z, 3.0, "the world position lands on the clone")

			-- A clone is an instance, not a copy: it names the prefab it came from.
			Test.Assert(shot:GetComponent("Prefab") ~= nil, "the clone knows it is a prefab instance")
			Test.AssertEqual(#Scene.FindAllByName("Projectile"), 1, "the prefab root is the only one in the scene")

			local second = Scene.Instantiate("Prefabs/Projectile.prefab")
			Test.Assert(second ~= nil and second.ID ~= shot.ID, "a second clone gets its own ID")
			Test.AssertEqual(second.Transform.Translation.x, 0.0, "without a position the prefab's own transform is kept")

			Scene.Destroy(shot)
			Scene.Destroy(second)
		end,

		NestedUnderParent = function()
			local anchor = Scene.FindByName("Root")
			Test.Assert(anchor ~= nil, "the scene carries a Root to parent under")

			-- `position` is world space, so under a parent that is not at the origin the
			-- clone's local transform has to make up the difference.
			anchor.Transform.Translation = Vec3(5, 0, 0)
			local shot = Scene.Instantiate("Prefabs/Projectile.prefab", Vec3(5, 2, 0), nil, anchor)
			Test.Assert(shot ~= nil, "Instantiate parents the clone")
			Test.AssertEqual(shot:GetParent().ID, anchor.ID, "the clone is under the named parent")
			Test.AssertEqual(shot.Transform.Translation.x, 0.0, "the world position became a local one")
			Test.AssertEqual(shot.Transform.Translation.y, 2.0, "the world position became a local one")

			anchor.Transform.Translation = Vec3(0, 0, 0)
			Scene.Destroy(shot)
		end,

		BadAsset = function()
			-- Section 9.6.8: an asset reference that is not a prefab raises. It does not
			-- fault the instance, so the script keeps running after the call.
			local ok = pcall(Scene.Instantiate, "Scenes/AllFeatures.scene")
			Test.Assert(not ok, "a scene asset is refused by Instantiate")

			-- So does a reference that names nothing at all (9.6.2's error list).
			local missing = pcall(Scene.Instantiate, "Prefabs/NoSuchPrefab.prefab")
			Test.Assert(not missing, "a path that is not in the project raises")
		end,
	},
}
