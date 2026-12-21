-- RigidBody.test.lua -- the `RigidBody` methods of 09-Scripting.md section 9.6.7,
-- whose semantics are 07-Physics.md section 7.7.
--
-- Three rules shape this file. A method is called with a colon, because a dot
-- call hands the method no self at all. Nothing here moves a transform directly:
-- what a test can assert is what the *simulation* did to a body. And every error
-- is checked against section 7.7's table of which motion type each operation
-- belongs to.
--
-- Every test function runs in a session of its own, so the fixtures of
-- `Scenes/Physics.scene` are where the scene file put them at the start of each
-- one.

return {
	Scene = "Scenes/Physics.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Physics", "RigidBody" },

	Tests = {
		Mass = function()
			local box = Scene.FindByName("Dynamic Box")
			Test.AssertNear(box.RigidBody:GetMass(), 2.0, 0.001, "the body carries the mass the scene file gave it")

			box.RigidBody:SetMass(5)
			Test.AssertNear(box.RigidBody:GetMass(), 5.0, 0.001, "SetMass is visible to the next read")
			Test.AssertNear(box.RigidBody.Mass, 5.0, 0.001, "and the component agrees with the body afterwards")

			-- Section 9.6.7's range. The engine refuses a mass outside it rather than
			-- clamping, because a body with no mass is a body that cannot be
			-- simulated and a clamped one is not the mass the game asked for.
			Test.Assert(pcall(box.RigidBody.SetMass, box.RigidBody, 0) == false, "a mass below the range raises")
			Test.Assert(pcall(box.RigidBody.SetMass, box.RigidBody, 2000000) == false, "and one above it raises too")
			Test.Assert(pcall(box.RigidBody.SetMass, box.RigidBody, "heavy") == false, "and a mass that is not a number raises")

			-- A static body has no motion, so it has neither mass to set nor one to
			-- read: section 7.7 gives it the Dynamic-only operations' error.
			local slab = Scene.FindByName("Static Slab").RigidBody
			Test.Assert(pcall(slab.SetMass, slab, 3) == false, "a static body has no mass to set")
			Test.Assert(pcall(slab.GetMass, slab) == false, "and none to read either")
		end,

		NoBody = function()
			-- A `RigidBody` with no collider has no body at all, which is section
			-- 9.6.7's first message.
			local bodyless = Scene.FindByName("Bodyless").RigidBody
			local ok, message = pcall(bodyless.GetMass, bodyless)
			Test.Assert(ok == false, "an entity with no body has no mass")
			Test.Assert(message:find("has no physics body") ~= nil, "and the script is told it has no physics body")

			-- An entity with no `RigidBody` component is a different mistake: there is
			-- no proxy to call the method on, so the shorthand answers nil and asking
			-- for the component raises.
			local character = Scene.FindByName("Character")
			Test.Assert(character.RigidBody == nil, "the shorthand for a component the entity does not carry is nil")
			Test.Assert(pcall(character.GetComponent, character, "RigidBody") == false, "and asking for it raises")
		end,

		MotionType = function()
			-- Section 7.7's table, read as the errors it is. A static body has a
			-- velocity -- it is zero -- and nothing else.
			local slab = Scene.FindByName("Static Slab").RigidBody
			Test.AssertNear(slab:GetLinearVelocity().y, 0, 0.001, "a static body's velocity reads as zero")

			Test.Assert(pcall(slab.SetLinearVelocity, slab, Vec3(0, 1, 0)) == false, "a static body's velocity cannot be set")
			Test.Assert(pcall(slab.AddForce, slab, Vec3(0, 100, 0)) == false, "and it cannot be pushed")
			Test.Assert(pcall(slab.WakeUp, slab) == false, "nor woken")
			Test.Assert(pcall(slab.Sleep, slab) == false, "nor put to sleep")

			-- A kinematic body is driven by script, so it is never simulated and never
			-- pushed either.
			local kinematic = Scene.FindByName("Kinematic").RigidBody
			Test.Assert(pcall(kinematic.SetLinearVelocity, kinematic, Vec3(0, 0, 1)) == false,
				"a kinematic body's velocity cannot be set either")
			Test.Assert(pcall(kinematic.AddForce, kinematic, Vec3(0, 100, 0)) == false, "nor can it be pushed")
			Test.Assert(pcall(kinematic.MovePosition, kinematic, Vec3(0, 2, 0)) == true, "but it is moved by script")

			-- The dynamic box is the other way round: physics moves it, so a script
			-- cannot place it.
			local box = Scene.FindByName("Dynamic Box").RigidBody
			Test.Assert(pcall(box.MovePosition, box, Vec3(0, 1, 0)) == false, "a dynamic body is moved by physics, not by script")
			Test.Assert(pcall(box.MoveRotation, box, Quat.Identity) == false, "nor turned by script")
		end,

		LinearVelocity = function()
			local box = Scene.FindByName("Dynamic Box")
			Test.AssertNear(box.RigidBody:GetLinearVelocity().y, 0, 0.001, "the body starts at rest")

			box.RigidBody:SetLinearVelocity(Vec3(0, 0, 5))
			Test.WaitFrames(1)
			local velocity = box.RigidBody:GetLinearVelocity()
			Test.AssertNear(velocity.z, 5, 0.001, "the velocity the script set is the velocity the body has")
			Test.AssertNear(velocity.x, 0, 0.001, "and it has no component the script did not give it")

			-- Angular velocity is degrees per second at the boundary, which is the one
			-- unit conversion section 9.6.7 leaves to the engine.
			box.RigidBody:SetAngularVelocity(Vec3(0, 90, 0))
			Test.WaitFrames(1)
			local spin = box.RigidBody:GetAngularVelocity()
			Test.AssertNear(spin.y, 90, 1, "the spin is degrees per second, not radians")
			Test.AssertNear(spin.x, 0, 0.001, "and it is the vector the script wrote")

			-- A force in the air changes the velocity by its impulse over one step:
			-- 60 N on 2 kg for a sixtieth of a second is half a metre per second, less
			-- the gravity that step takes away.
			box.RigidBody:SetLinearVelocity(Vec3(0, 0, 0))
			box.RigidBody:AddForce(Vec3(0, 120, 0))
			Test.WaitFrames(1)
			Test.AssertNear(box.RigidBody:GetLinearVelocity().y, 0.84, 0.05, "a bare AddForce is a force, not a momentum")
		end,

		ForceModes = function()
			local box = Scene.FindByName("Dynamic Box")

			-- The turning operations first, while the body is in the air and nothing
			-- resists them.
			box.RigidBody:AddForceAtPosition(Vec3(0, 0, 60), Vec3(-5.5, 6, -5))
			box.RigidBody:AddTorque(Vec3(0, 30, 0), "Impulse")
			Test.WaitFrames(1)
			Test.Assert(box.RigidBody:GetAngularVelocity().y > 0, "a force off-centre, and a torque, turn the body")

			-- Section 7.7's four modes. Each is measured as the velocity it added rather
			-- than the velocity the body ended up with; the one step of gravity the
			-- measurement drags along is the 0.01635 m/s the tolerances allow.
			local before = box.RigidBody:GetLinearVelocity().y
			box.RigidBody:AddForce(Vec3(0, 10, 0), "VelocityChange")
			Test.WaitFrames(1)
			Test.AssertNear(box.RigidBody:GetLinearVelocity().y - before, 10, 0.2, "a VelocityChange force adds the velocity outright")

			-- An impulse is a momentum: 10 N-s on the 2 kg body is 5 m/s.
			before = box.RigidBody:GetLinearVelocity().y
			box.RigidBody:AddForce(Vec3(0, 10, 0), "Impulse")
			Test.WaitFrames(1)
			Test.AssertNear(box.RigidBody:GetLinearVelocity().y - before, 5, 0.2, "an impulse divides by the mass")

			-- An acceleration is an acceleration: 600 m/s^2 over a sixtieth of a second
			-- is 10 m/s.
			before = box.RigidBody:GetLinearVelocity().y
			box.RigidBody:AddForce(Vec3(0, 600, 0), "Acceleration")
			Test.WaitFrames(1)
			Test.AssertNear(box.RigidBody:GetLinearVelocity().y - before, 10, 0.2, "an acceleration adds over the step")

			-- The two operations that refuse a mode.
			Test.Assert(pcall(box.RigidBody.AddTorque, box.RigidBody, Vec3(0, 1, 0), "Acceleration") == false,
				"a torque accepts 'Force' or 'Impulse' only")
			Test.Assert(pcall(box.RigidBody.AddForce, box.RigidBody, Vec3(0, 1, 0), "Push") == false, "an unknown mode raises")
		end,

		KinematicMove = function()
			-- Section 7.4.2 step 3: the script asks for a target and the body is moved
			-- towards it during the step, at a velocity Jolt derives from the
			-- displacement. What that shows is what the body pushes, not the body's own
			-- transform: the pull writes back the bodies physics owns, which are the
			-- dynamic ones (section 7.4.2 step 6).
			local platform = Scene.FindByName("Kinematic")
			local cargo = Scene.FindByName("Kinematic Cargo")
			local before = cargo.Transform.Translation.x

			for step = 1, 6 do
				platform.RigidBody:MovePosition(Vec3(-10 + step * 0.2, 1, 0))
				Test.WaitFrames(1)
			end
			Test.Assert(cargo.Transform.Translation.x > before + 0.5, "a kinematic platform pushes what is against it")

			-- A rotation is the same request about an axis, and the same one a dynamic
			-- body refuses.
			platform.RigidBody:MoveRotation(Quat.Euler(0, 15, 0))
			Test.WaitFrames(1)
			Test.AssertNear(cargo.Transform.Translation.x, before + 1.1, 0.4, "the platform is still where it pushed the cargo to")
			Test.Assert(pcall(Scene.FindByName("Dynamic Box").RigidBody.MoveRotation, Scene.FindByName("Dynamic Box").RigidBody,
				Quat.Identity) == false, "and only a kinematic body can be turned by script")
		end,

		Sleep = function()
			local box = Scene.FindByName("Dynamic Box")
			Test.Assert(box.RigidBody:IsSleeping() == false, "a fresh body is awake")

			box.RigidBody:Sleep()
			Test.Assert(box.RigidBody:IsSleeping() == true, "Sleep puts it to rest")

			box.RigidBody:WakeUp()
			Test.Assert(box.RigidBody:IsSleeping() == false, "and WakeUp wakes it again")

			-- A sleeping body is not simulated, which is the whole point of it: it does
			-- not fall, and it does not travel with the velocity it had.
			box.RigidBody:SetLinearVelocity(Vec3(0, 0, 5))
			box.RigidBody:Sleep()
			Test.WaitFrames(2)
			Test.AssertNear(box.Transform.Translation.z, -5, 0.001, "a sleeping body stays where it was put")
			Test.AssertNear(box.Transform.Translation.y, 6, 0.001, "and does not fall")
		end,
	},
}
