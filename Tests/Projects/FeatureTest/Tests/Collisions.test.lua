-- Collisions.test.lua -- the four contact callbacks of 09-Scripting.md section
-- 9.3.4, whose dispatch is 07-Physics.md section 7.4.4 and whose contact table is
-- section 9.3.4's `{ Point, Normal, Impulse }`.
--
-- These events reach a script and nothing else, so the only way to see them is the
-- `Contact Probe` fixture: an entity that falls, records what it lands on, and is
-- then pushed off what it landed on so the contact ends. A script instance is
-- reached with `entity:GetScript()`, which is also how a game reads its own state.
--
-- The probe starts above the `Contact Target` and falls onto it. The `Sensor` is a
-- trigger body, so passing through it reports a trigger and not a collision.

return {
	Scene = "Scenes/Physics.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Physics", "Collisions" },

	Tests = {
		Collision = function()
			local probe = Scene.FindByName("Contact Probe")
			local log = probe:GetScript()
			Test.Assert(log ~= nil, "the entity's script instance is there to read")
			Test.AssertEqual(#log.Entered, 0, "nothing has landed yet")

			-- Five metres of fall is a little over a second at 9.81 m/s^2.
			Test.WaitFrames(120)
			Test.AssertEqual(#log.Entered, 1, "landing reports exactly one contact")
			Test.AssertEqual(log.Entered[1], "Contact Target", "and it is with the body it landed on")
			Test.AssertEqual(#log.Exited, 0, "and it is still there")

			-- Section 9.3.4's contact table.
			Test.AssertNear(log.LastNormal.y, 1, 0.01, "the normal points up, out of the surface it hit")
			Test.AssertNear(log.LastNormal.x, 0, 0.01, "with no sideways component")
			Test.Assert(log.LastImpulse > 0, "the impulse is the one the landing took")
			Test.Assert(log.LastPoint ~= nil, "and the point of contact is reported")
			Test.Assert(log.LastPoint.y > 0, "which is above the ground, on the surface")

			-- The body came to rest on the target rather than through it.
			Test.AssertNear(probe.Transform.Translation.y, 4, 0.05, "the probe rests on the target's top face")
		end,

		CollisionExit = function()
			local probe = Scene.FindByName("Contact Probe")
			local log = probe:GetScript()
			Test.WaitFrames(60)
			Test.AssertEqual(#log.Entered, 1, "the probe has landed")

			-- Pushed sideways at 5 m/s the probe slides off the target's 3 m half-width
			-- in about 0.8 s, and the contact ends while the body is awake and moving --
			-- which is what a separation is. A body that has come to rest is put out of
			-- the simulation by Jolt and its contacts are dropped with it; that is not
			-- the pair separating, so it reports no exit (see `Collision`).
			for _ = 1, 80 do
				probe.RigidBody:SetLinearVelocity(Vec3(5, 0, 0))
				Test.WaitFrames(1)
			end

			Test.AssertEqual(#log.Exited, 1, "leaving the surface reports one exit")
			Test.AssertEqual(log.Exited[1], "Contact Target", "and it names the body the probe left")

			-- One exit, not one per step of the slide.
			Test.WaitFrames(30)
			Test.AssertEqual(#log.Exited, 1, "and it is reported once")
		end,

		Trigger = function()
			local probe = Scene.FindByName("Contact Probe")
			local log = probe:GetScript()

			-- Straight above the sensor, so the probe falls through it.
			probe.Transform.Translation = Vec3(0, 16, 0)
			Test.WaitFrames(100)
			Test.AssertEqual(#log.Triggered, 1, "passing through a trigger reports an entry")
			Test.AssertEqual(log.Triggered[1], "Sensor", "and it names the sensor")
			Test.AssertEqual(#log.LeftTrigger, 1, "and leaving it reports an exit")
			Test.AssertEqual(log.LeftTrigger[1], "Sensor", "which is the body it left")

			-- A trigger is not a surface, so falling through one reports nothing else
			-- about the way: the exit of a trigger is not a collision either.
		end,

		FixedUpdate = function()
			-- The probe is also the fixture that shows a script's fixed step runs
			-- alongside the simulation, once per step, while the session is stepped.
			local probe = Scene.FindByName("Contact Probe")
			local log = probe:GetScript()
			Test.WaitFrames(5)
			Test.AssertEqual(log.Steps, 5, "OnFixedUpdate runs once per step")
		end,
	},
}
