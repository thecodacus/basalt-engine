-- Debug.test.lua -- the `Debug` module of 09-Scripting.md section 9.6.17.
--
-- The four draw calls, each exercised with and without a duration (13-Testing.md
-- section 13.4.3). The module draws into the frame's debug renderer, which is a
-- no-op when no scene renderer is registered, so what a headless test session can
-- assert is that every call is accepted, that the optional colour and duration
-- arguments are read without raising, and that a wrong argument raises the message
-- the binding names. Whether the line is visible on the GPU is the renderer's test
-- (Renderer: debug geometry draws on the frame), not this file's.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Tags = { "Debug" },

	Tests = {
		Debug = function()
			-- Every draw function is accepted with no colour and no duration.
			Debug.DrawLine(Vec3(0, 0, 0), Vec3(1, 1, 1))
			Debug.DrawRay(Vec3(0, 1, 0), Vec3(0, 0, -1))
			Debug.DrawBox(Vec3(0, 1, 0), Vec3(0.5, 0.5, 0.5))
			Debug.DrawSphere(Vec3(0, 1, 0), 0.5)

			-- And with an explicit colour and a duration, the two optional arguments.
			Debug.DrawLine(Vec3(0, 0, 0), Vec3(1, 1, 1), Color(1, 0, 0, 1), 2.0)
			Debug.DrawRay(Vec3(0, 1, 0), Vec3(0, 0, -1), Color(0, 1, 0, 1), 1.0)
			Debug.DrawBox(Vec3(0, 1, 0), Vec3(0.5, 0.5, 0.5), Quat(0, 0, 0, 1), Color(0, 0, 1, 1), 3.0)
			Debug.DrawSphere(Vec3(0, 1, 0), 0.5, Color(1, 1, 0, 1), 1.5)

			-- A duration of 0 is the explicit "this frame only" form, the same as leaving
			-- it out.
			Debug.DrawLine(Vec3(0, 0, 0), Vec3(1, 1, 1), Color.White, 0)

			-- A wrong argument raises: a number where a Vec3 belongs.
			local okLine, lineErr = pcall(Debug.DrawLine, 1, Vec3(0, 0, 0))
			Test.Assert(not okLine and lineErr:find("Vec3") ~= nil, "DrawLine raises for a non-Vec3")

			local okSphere, sphereErr = pcall(Debug.DrawSphere, Vec3(0, 0, 0), "big")
			Test.Assert(not okSphere and sphereErr:find("number") ~= nil, "DrawSphere raises for a non-number radius")

			local okBox, boxErr = pcall(Debug.DrawBox, Vec3(0, 0, 0), Vec3(1, 1, 1), "spin")
			Test.Assert(not okBox and boxErr:find("Quat") ~= nil, "DrawBox raises for a non-Quat rotation")

			-- The draw calls run across frames without faulting the instance: a timed
			-- primitive ages out and a zero-duration one is gone after a frame.
			Debug.DrawLine(Vec3(0, 0, 0), Vec3(1, 1, 1), Color(1, 1, 1, 1), 0.0)
			Test.WaitFrames(2)
			Debug.DrawSphere(Vec3(0, 1, 0), 0.5, Color(1, 1, 1, 1), 0.0)
			Test.WaitFrames(2)
			Test.Pass()
		end,
	},
}