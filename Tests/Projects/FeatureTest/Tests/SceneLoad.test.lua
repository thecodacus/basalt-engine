-- `Scene.Load` of 09-Scripting.md section 9.6.11: the request is recorded and the
-- load happens after the frame, so a marker of the new scene is the thing to look
-- for. 13-Testing.md section 13.4.3 keeps this apart from `Scene.test.lua`
-- because a loaded scene replaces the one every other case assumes.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 120,

	Tests = {
		Load = function()
			Test.Assert(Scene.FindByName("SecondaryMarker") == nil, "the marker is not in the first scene")

			-- A path the project does not have is refused where the call stands,
			-- rather than at the end of the frame.
			local ok = pcall(Scene.Load, "Scenes/Nowhere.scene")
			Test.Assert(ok == false, "loading a scene that is not there is an error")
			ok = pcall(Scene.Load, 42)
			Test.Assert(ok == false, "and so is loading something that is not a scene or a path")

			Scene.Load("Scenes/Secondary.scene")
			Test.WaitFrames(2)
			local marker = Scene.FindByName("SecondaryMarker")
			Test.Assert(marker ~= nil, "the loaded scene's marker exists after the load")
			Test.Assert(marker.Tag == "Marker", "with the tag the scene file gave it")
			Test.Assert(Scene.FindByName("Main Camera") == nil, "and the first scene is gone")

			-- The load replaced the scene, so the session ends on a scene of its
			-- own; the next case opens the project's scene again.
			Test.Pass()
		end,
	},
}