-- Physics.test.lua -- the `Physics` module of 09-Scripting.md section 9.6.10.
--
-- Everything is queried against the fixtures of `Scenes/Physics.scene` rather
-- than the every-feature scene: a query answers whatever happens to be under it,
-- and a scene built for this makes every number in this file a number the test
-- chose.
--
-- The session is deterministic and the scene is stepped by `Test.WaitFrames`, so
-- a body stays exactly where the scene file put it until something asks it to
-- move. Nothing in this file steps the scene, which is what makes the distances
-- below exact.

return {
	Scene = "Scenes/Physics.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Physics" },

	Tests = {
		Gravity = function()
			Test.AssertNear(Physics.GetGravity().y, -9.81, 0.001, "the scene's gravity is the engine's default")
			Test.AssertNear(Physics.GetGravity().x, 0, 0.001, "and it has no sideways component")

			Physics.SetGravity(Vec3(0, -1.62, 0))
			Test.AssertNear(Physics.GetGravity().y, -1.62, 0.001, "SetGravity is visible to the next read")

			-- Section 7.2.2's range, which a script write clamps rather than refuses
			-- (section 9.5.5).
			Physics.SetGravity(Vec3(0, -5000, 0))
			Test.AssertNear(Physics.GetGravity().y, -1000, 0.001, "a component below the range is clamped")
			Physics.SetGravity(Vec3(0, -9.81, 0))
			Test.AssertNear(Physics.GetGravity().y, -9.81, 0.001, "and the scene is back to its own gravity")

			local ok = pcall(Physics.SetGravity, 5)
			Test.Assert(ok == false, "gravity takes a Vec3")
		end,

		LayerMask = function()
			-- The two layers the engine's physics settings name, in that order.
			local default = Physics.LayerMask("Default")
			local static = Physics.LayerMask("Static")
			Test.Assert(default ~= 0, "Default is a layer")
			Test.Assert(static ~= default, "and Static is a different one")
			Test.Assert(Physics.LayerMask("Default", "Static") == default + static, "several names are ORed together")
			Test.Assert(Physics.LayerMask("Default") == default, "one name is its own bit")

			local ok = pcall(Physics.LayerMask, "NoSuchLayer")
			Test.Assert(ok == false, "an unknown layer name raises rather than being skipped")
			ok = pcall(Physics.LayerMask)
			Test.Assert(ok == false, "and a call with no name raises")
		end,

		Raycast = function()
			-- Straight down the middle of the scene: the sensor at y = 12 is a trigger
			-- and therefore out, and the floor's top surface is at y = 0.5.
			local hit = Physics.Raycast(Vec3(0, 20, 0), Vec3(0, -1, 0), 50)
			Test.Assert(hit ~= nil, "a ray at the floor hits something")
			Test.AssertEqual(hit.Entity.Name, "Floor", "the nearest thing under it is the floor")
			Test.AssertNear(hit.Point.y, 0.5, 0.001, "the hit is on the floor's top surface")
			Test.AssertNear(hit.Normal.y, 1, 0.001, "and its normal points up")
			Test.AssertNear(hit.Distance, 19.5, 0.001, "the distance is the one the query asked for")

			-- The same ray with sensors included: the sensor is nearer than the floor.
			local triggered = Physics.Raycast(Vec3(0, 20, 0), Vec3(0, -1, 0), 50, Physics.LayerMask("Default"), true)
			Test.Assert(triggered ~= nil, "with triggers included the ray still hits something")
			Test.AssertEqual(triggered.Entity.Name, "Sensor", "and the sensor is the first thing it meets")

			-- A mask that leaves out the floor's layer, and a ray too short to reach.
			Test.Assert(Physics.Raycast(Vec3(0, 20, 0), Vec3(0, -1, 0), 50, Physics.LayerMask("Static")) == nil,
				"a mask the floor is not on finds nothing")
			Test.Assert(Physics.Raycast(Vec3(0, 20, 0), Vec3(0, -1, 0), 5) == nil, "a ray that stops short hits nothing")
			Test.Assert(Physics.Raycast(Vec3(200, 20, 200), Vec3(0, -1, 0), 500) == nil,
				"a ray over nothing at all hits nothing")

			-- The direction is normalised, so the distance is the one asked for.
			local scaled = Physics.Raycast(Vec3(0, 20, 0), Vec3(0, -2, 0), 50)
			Test.Assert(scaled ~= nil, "a direction of any length still hits")
			Test.AssertNear(scaled.Distance, 19.5, 0.001, "and travels the same distance")

			local ok = pcall(Physics.Raycast, Vec3(0, 20, 0), Vec3(0, 0, 0), 50)
			Test.Assert(ok == false, "a zero direction raises")
			ok = pcall(Physics.Raycast, Vec3(0, 20, 0), Vec3(0, -1, 0), 0)
			Test.Assert(ok == false, "a distance of zero raises")
			ok = pcall(Physics.Raycast, 5, Vec3(0, -1, 0), 50)
			Test.Assert(ok == false, "an origin that is not a Vec3 raises")
		end,

		RaycastAll = function()
			-- Down the slab's column: the slab at y = 2 and then the floor.
			local hits = Physics.RaycastAll(Vec3(10, 20, 0), Vec3(0, -1, 0), 50)
			Test.AssertEqual(#hits, 2, "the ray meets two bodies")
			Test.AssertEqual(hits[1].Entity.Name, "Static Slab", "the nearer one comes first")
			Test.AssertEqual(hits[2].Entity.Name, "Floor", "and the farther one second")
			Test.Assert(hits[1].Distance < hits[2].Distance, "and the distances increase")

			-- The same query, restricted to the slab's layer.
			local masked = Physics.RaycastAll(Vec3(10, 20, 0), Vec3(0, -1, 0), 50, Physics.LayerMask("Static"))
			Test.AssertEqual(#masked, 1, "a mask leaves out the floor")
			Test.AssertEqual(masked[1].Entity.Name, "Static Slab", "and what is left is the slab")

			-- The middle column with sensors included, which adds the sensor and no
			-- more: nothing solid stands over it.
			local withSensor = Physics.RaycastAll(Vec3(0, 20, 0), Vec3(0, -1, 0), 50, Physics.LayerMask("Default"), true)
			Test.AssertEqual(#withSensor, 2, "the sensor is one of them")
			Test.AssertEqual(withSensor[1].Entity.Name, "Sensor", "and it is the nearest")

			Test.AssertEqual(#Physics.RaycastAll(Vec3(200, 20, 200), Vec3(0, -1, 0), 500), 0,
				"a ray that misses every body answers an empty table")

			local ok = pcall(Physics.RaycastAll, Vec3(0, 20, 0), Vec3(0, -1, 0))
			Test.Assert(ok == false, "a call with no distance raises")
		end,

		SphereCast = function()
			local hit = Physics.SphereCast(Vec3(0, 20, 0), 0.5, Vec3(0, -1, 0), 50)
			Test.Assert(hit ~= nil, "a sphere cast at the floor hits something")
			Test.AssertEqual(hit.Entity.Name, "Floor", "and the floor is what it meets")
			-- The sphere's surface touches the floor half a metre short of its centre,
			-- so the hit is a radius nearer than the ray's.
			Test.AssertNear(hit.Distance, 19.0, 0.001, "the distance stops at the sphere's surface")

			Test.Assert(Physics.SphereCast(Vec3(200, 20, 200), 0.5, Vec3(0, -1, 0), 500) == nil,
				"a sphere cast that misses answers nil")
			Test.Assert(Physics.SphereCast(Vec3(0, 20, 0), 0.5, Vec3(0, -1, 0), 5) == nil,
				"and one that stops short answers nil too")

			local ok = pcall(Physics.SphereCast, Vec3(0, 20, 0), 0, Vec3(0, -1, 0), 50)
			Test.Assert(ok == false, "a radius of zero raises")
			ok = pcall(Physics.SphereCast, Vec3(0, 20, 0), 0.5, Vec3(0, -1, 0), 50, "Default")
			Test.Assert(ok == false, "a layer mask that is not an integer raises")
		end,

		Overlap = function()
			-- A sphere inside the floor and nothing else.
			local near = Physics.OverlapSphere(Vec3(0, 0, 0), 1.0)
			Test.AssertEqual(#near, 1, "one body is inside the sphere")
			Test.AssertEqual(near[1].Name, "Floor", "and it is the floor")

			Test.AssertEqual(#Physics.OverlapSphere(Vec3(200, 0, 200), 1.0), 0, "a sphere over nothing is empty")

			-- A box of the same size, which reaches the same one body, and still does
			-- when it is turned a quarter turn -- the floor is wide.
			local box = Physics.OverlapBox(Vec3(0, 0, 0), Vec3(1.0, 1.0, 1.0))
			Test.AssertEqual(#box, 1, "the box reaches one body")
			Test.AssertEqual(box[1].Name, "Floor", "which is the floor")
			local turned = Physics.OverlapBox(Vec3(0, 0, 0), Vec3(1.0, 1.0, 1.0), Quat.Euler(0, 45, 0))
			Test.AssertEqual(#turned, 1, "a rotated box reaches the same body")

			local ok = pcall(Physics.OverlapBox, Vec3(0, 0, 0), Vec3(1, 1, 1), 5)
			Test.Assert(ok == false, "a rotation that is not a Quat raises")

			-- A wide sphere reaches the slab and the floor; the mask leaves one out.
			Test.AssertEqual(#Physics.OverlapSphere(Vec3(5, 2, 0), 6.0), 2, "a wide sphere reaches two bodies")
			local masked = Physics.OverlapSphere(Vec3(5, 2, 0), 6.0, Physics.LayerMask("Static"))
			Test.AssertEqual(#masked, 1, "a mask leaves the floor out")
			Test.AssertEqual(masked[1].Name, "Static Slab", "and what is left is the slab")

			-- Creation order, which is the order the section promises: the dynamic box
			-- was created after the floor and both are within reach.
			local ordered = Physics.OverlapSphere(Vec3(-5, 3, -5), 4.0)
			Test.AssertEqual(#ordered, 2, "the sphere reaches two bodies")
			Test.AssertEqual(ordered[1].Name, "Floor", "the earlier one comes first")
			Test.AssertEqual(ordered[2].Name, "Dynamic Box", "and the later one second")

			-- A sensor is a body, and section 7.6 leaves it out of an overlap unless
			-- the caller asked for it -- which is the same rule a ray follows.
			Test.AssertEqual(#Physics.OverlapSphere(Vec3(0, 12, 0), 1.0), 0, "an overlap leaves a sensor out")
			local sensor = Physics.OverlapSphere(Vec3(0, 12, 0), 1.0, Physics.LayerMask("Default"), true)
			Test.AssertEqual(#sensor, 1, "and finds it when asked for")
			Test.AssertEqual(sensor[1].Name, "Sensor", "which is what is there")
		end,
	},
}
