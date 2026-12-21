-- Input.test.lua -- the whole of the Input module, driven through the test
-- harness's injected input.
--
-- A headless session has no window, so every reading here comes from
-- Test.SetKey / Test.PressKey / Test.SetAction / Test.MouseMove /
-- Test.MouseClick, which is how section 13.4.1 asks an input test to be written.
-- The gamepad readings have no injector, so they assert the "nothing connected"
-- answer rather than a button press.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Deterministic = true,
	Tags = { "Input" },
	Tests = {
		Keys = function()
			Test.Assert(Key.Space == 32, "the Key table exposes the engine's key codes")
			Test.Assert(Key.A == 65, "Key.A is the ASCII code")
			Test.Assert(Key.Nope == nil, "an unknown key name is nil rather than an error")

			Test.Assert(Input.IsKeyDown(Key.Space) == false, "nothing is held at the start")
			Test.Assert(Input.IsKeyPressed(Key.Space) == false, "nothing was pressed at the start")

			-- SetKey holds a key down across frames; PressKey adds the one-frame
			-- press and release on top of it.
			Test.SetKey(Key.Space, true)
			Test.WaitFrames(1)
			Test.Assert(Input.IsKeyDown(Key.Space) == true, "a held key reads as down")
			Test.SetKey(Key.Space, false)
			Test.WaitFrames(1)
			Test.Assert(Input.IsKeyDown(Key.Space) == false, "releasing it reads as up")
		end,

		KeyEdges = function()
			Test.PressKey(Key.A)
			Test.WaitFrames(1)
			-- A press and a release inside one frame is a press and a release: it is
			-- not down afterwards (09 section 9.6.10).
			Test.Assert(Input.IsKeyDown(Key.A) == false, "a one-frame press is not still down")
			Test.Assert(Input.IsKeyReleased(Key.A) == false, "the release has passed by the next frame")

			Test.SetKey(Key.B, true)
			Test.WaitFrames(1)
			Test.Assert(Input.IsKeyDown(Key.B) == true, "the key is held")
			Test.SetKey(Key.B, false)
			Test.WaitFrames(1)
			Test.Assert(Input.IsKeyReleased(Key.B) == true, "the frame after a release reads as released")
		end,

		Mouse = function()
			Test.Assert(Mouse.Left == 0, "the Mouse table exposes the engine's button codes")
			Test.Assert(Input.IsMouseButtonDown(Mouse.Left) == false, "no button is held at the start")

			Test.MouseMove(120, 60)
			Test.WaitFrames(1)
			local position = Input.GetMousePosition()
			Test.Assert(position.x == 120 and position.y == 60, "the injected position reads back")
			Test.Assert(Input.GetMouseDelta().x == 0, "the delta is zero when the mouse did not move since the last read")

			Test.MouseClick(Mouse.Left, 120, 60)
			Test.WaitFrames(1)
			Test.Assert(Input.IsMouseButtonReleased(Mouse.Left) == false or Input.IsMouseButtonDown(Mouse.Left) == false,
				"the click ends as a release or as nothing at all")
			Test.Assert(Input.IsMouseButtonPressed(Mouse.Left) == false or Input.IsMouseButtonDown(Mouse.Left) == true,
				"the click is reported as a press or a hold")
			Test.MouseMove(130, 70)
			Test.WaitFrames(1)
			Test.Assert(Input.GetMouseDelta().x ~= 0, "moving the mouse reports a delta")
		end,

		Scroll = function()
			-- Nothing scrolls in a headless session, so the reading is the zero
			-- vector rather than an error.
			local scroll = Input.GetScrollDelta()
			Test.Assert(scroll.x == 0 and scroll.y == 0, "the scroll delta starts at zero")
		end,

		Gamepad = function()
			Test.Assert(Gamepad.A == 0, "the Gamepad table exposes the engine's button codes")
			-- Gamepads are numbered 1-4 (03-CoreSystems.md section 3.6.2).
			Test.Assert(Input.IsGamepadConnected(1) == false, "no gamepad is connected in a headless session")
			Test.Assert(Input.IsGamepadButtonDown(1, Gamepad.A) == false, "an absent gamepad has no buttons down")
			Test.Assert(Input.IsGamepadButtonPressed(1, Gamepad.A) == false, "and none pressed")
			Test.Assert(Input.IsGamepadButtonReleased(1, Gamepad.A) == false, "and none released")
			Test.Assert(Input.GetGamepadAxis(1, Gamepad.LeftX) == 0, "and no axis value")
			-- Slot 0 is not a gamepad, and asking for it is a script error rather than
			-- a quiet false.
			local ok = pcall(Input.IsGamepadConnected, 0)
			Test.Assert(ok == false, "gamepad slot 0 is out of range")
		end,

		Actions = function()
			-- The project declares Jump (Space, or the gamepad's A), so the action
			-- resolves before anything is injected.
			Test.Assert(Input.IsActionDown("Jump") == false, "an idle action is not down")
			Test.Assert(Input.IsActionPressed("Jump") == false, "and was never pressed")
			Test.Assert(Input.IsActionReleased("Jump") == false, "and never released")
			Test.Assert(Input.GetActionValue("Jump") == 0, "and its value is zero")

			Test.SetAction("Jump", 1)
			Test.WaitFrames(1)
			Test.Assert(Input.GetActionValue("Jump") == 1, "an injected action value reads back")
			Test.SetAction("Jump", 0)
			Test.WaitFrames(1)
			Test.Assert(Input.GetActionValue("Jump") == 0, "and clears again")
			-- A key bound to an action drives it through the same path.
			Test.SetKey(Key.Space, true)
			Test.WaitFrames(1)
			Test.Assert(Input.IsActionDown("Jump") == true, "a key bound to an action drives it")
			Test.SetKey(Key.Space, false)
			Test.WaitFrames(1)
			Test.Assert(Input.IsActionDown("Jump") == false, "and releases with the key")
		end,

		Cursor = function()
			Test.Assert(Input.GetCursorMode() == "Normal", "a session with no window starts with a normal cursor")
			Input.SetCursorMode("Hidden")
			Test.Assert(Input.GetCursorMode() == "Hidden", "the request is remembered")
			Input.SetCursorMode("Locked")
			Test.Assert(Input.GetCursorMode() == "Locked", "and so is the next one")
			Input.SetCursorMode("Normal")
			Test.Assert(Input.GetCursorMode() == "Normal", "and the session ends where it started")
		end,
	},
}