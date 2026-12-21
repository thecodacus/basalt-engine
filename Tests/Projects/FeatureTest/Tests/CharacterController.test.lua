-- CharacterController.test.lua -- the six `CharacterController` methods of
-- 09-Scripting.md section 9.6.7, whose semantics are 07-Physics.md section 7.5.
--
-- A character controller is the one body a script drives by asking for velocities
-- rather than by pushing it, so what these tests assert is the pose and the
-- velocity the character ended up with: it walks, it jumps and it comes back down.
-- The `Character` fixture stands half a metre above the floor's top face, so the
-- first frames let it fall and settle before anything is measured.

return {
	Scene = "Scenes/Physics.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Physics", "CharacterController" },

	Tests = {
		Grounded = function()
			local character = Scene.FindByName("Character")
			Test.WaitFrames(10)
			Test.Assert(character.CharacterController:IsGrounded(), "the character settles on the floor")
			Test.AssertNear(character.CharacterController:GetGroundNormal().y, 1, 0.01, "and stands on the floor's top face")
			-- The shape is centred on the entity's origin (section 7.5.1 step 2), so a
			-- 2 m character standing on the floor's top face sits one metre above it.
			Test.AssertNear(character.Transform.Translation.y, 1.5, 0.05, "which is where a 2 m character stands on it")
		end,

		Walk = function()
			local character = Scene.FindByName("Character")
			Test.WaitFrames(10)
			character.CharacterController:Move(Vec3(0, 0, 5))
			Test.WaitFrames(30)
			Test.Assert(character.Transform.Translation.z > 1, "the character walks the way it was asked to")
			Test.AssertNear(character.Transform.Translation.x, 20, 0.001, "and does not drift sideways")
			Test.Assert(character.CharacterController:IsGrounded(), "while it stays on the floor")

			-- A half-step is one frame's worth of the walk: 5 m/s over a sixtieth of a
			-- second.
			local before = character.Transform.Translation.z
			character.CharacterController:Move(Vec3(0, 0, 5))
			Test.WaitFrames(1)
			Test.AssertNear(character.Transform.Translation.z - before, 5.0 / 60.0, 0.02, "one step covers a sixtieth of a second")
		end,

		Jump = function()
			local character = Scene.FindByName("Character")
			Test.WaitFrames(10)

			-- Section 9.6.7: the answer is whether the character was grounded when it
			-- was asked, not whether it jumped.
			Test.Assert(character.CharacterController:Jump(6) == true, "the jump answers that it was grounded")
			Test.WaitFrames(2)
			Test.Assert(character.CharacterController:GetVelocity().y > 0, "and the jump lifted it")

			Test.WaitFrames(90)
			Test.Assert(character.CharacterController:IsGrounded(), "and gravity brings it back down")

			-- An airborne character cannot jump: the answer is false there.
			character.CharacterController:Jump(6)
			Test.WaitFrames(2)
			Test.Assert(character.CharacterController:Jump(6) == false, "a character in the air is not grounded")
		end,

		Velocity = function()
			local character = Scene.FindByName("Character")
			Test.WaitFrames(10)

			-- `SetVelocity` is section 7.5.2 step 2's override: it is the *next step's*
			-- velocity, exactly, and it is gone afterwards. That is what a knockback
			-- needs, and it is not a walk speed.
			character.CharacterController:SetVelocity(Vec3(0, 0, 4))
			Test.WaitFrames(1)
			Test.AssertNear(character.CharacterController:GetVelocity().z, 4, 0.2, "the step's velocity is exactly the one it was given")
			Test.AssertNear(character.Transform.Translation.z, 4.0 / 60.0, 0.02, "and the character travels a step's worth of it")

			Test.WaitFrames(30)
			Test.AssertNear(character.CharacterController:GetVelocity().z, 0, 0.5, "the step after it is the character's own again")

			-- The vertical component of a move is the character's own business: gravity
			-- is, so a move that asks to fly does not fly.
			character.CharacterController:Move(Vec3(0, 100, 0))
			Test.WaitFrames(10)
			Test.Assert(character.CharacterController:GetVelocity().y < 1, "the vertical part of a move is ignored")
			Test.AssertNear(character.CharacterController:GetGroundNormal().y, 1, 0.01, "so it is still standing on the floor")
		end,

		NoCharacter = function()
			-- A `RigidBody` is not a character, and a character is not a body a script
			-- can push: the two components are separate, and each raises on the other.
			local character = Scene.FindByName("Character")
			Test.Assert(character.RigidBody == nil, "a character carries no RigidBody")
			Test.Assert(pcall(character.GetComponent, character, "RigidBody") == false, "and asking for one raises")

			local box = Scene.FindByName("Dynamic Box")
			Test.Assert(box.CharacterController == nil, "a dynamic body carries no CharacterController")
			Test.Assert(pcall(box.GetComponent, box, "CharacterController") == false, "and asking for one raises")

			-- An entity that has neither has no proxy to call a method on.
			local bodyless = Scene.FindByName("Bodyless")
			Test.Assert(bodyless.CharacterController == nil, "and an entity with neither has none of these")
		end,
	},
}
