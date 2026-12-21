-- The rest of the surface: the managed coroutines of 09-Scripting.md section
-- 9.6.14, the log module of section 9.6.5, persistent storage of section
-- 9.6.19 and the `Test` module of section 9.6.20 itself.
--
-- The scripted entity carries `FeatureDriver`, which owns the coroutines: a
-- test can only start one from an instance, so the driver starts them and the
-- test watches.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,

	Tests = {
		Coroutines = function()
			local driver = Scene.FindByName("Scripted"):GetScript()
			Test.Assert(driver ~= nil, "the scripted entity carries its script instance")

			-- Every managed wait, in one coroutine, with the driver counting what
			-- each one let through.
			local spin = driver:StartSpin()
			Test.Assert(spin ~= nil, "StartCoroutine returns a handle")
			Test.Assert(spin:IsRunning() == true, "and it runs")

			Test.WaitUntil(function() return driver.Finished end, 120)
			Test.Assert(driver.Turns == 15, "the coroutine ran every wait in order")
			Test.WaitFrames(1)
			Test.Assert(spin:IsRunning() == false, "and it stopped when its body returned")

			-- Stopping a coroutine that is still running.
			local forever = driver:StartForever()
			Test.WaitFrames(2)
			Test.Assert(driver.Stopped >= 1, "the loop advances while it runs")
			driver:StopCoroutine(forever)
			local reached = driver.Stopped
			Test.WaitFrames(2)
			Test.Assert(driver.Stopped == reached, "StopCoroutine ends it")

			-- StopAllCoroutines takes the rest with it.
			driver:StartForever()
			driver:StartForever()
			driver:Stop()
			local stopped = driver.Stopped
			Test.WaitFrames(2)
			Test.Assert(driver.Stopped == stopped, "StopAllCoroutines ends every coroutine of the instance")

			-- A handle that is not one of ours, and a body that is not a function,
			-- are both script errors rather than quiet no-ops. The waits themselves
			-- do not raise here: the test body runs in a coroutine of its own, and
			-- that is a coroutine as far as section 9.6.14 is concerned.
			local ok = pcall(driver.StopCoroutine, driver, {})
			Test.Assert(ok == false, "stopping something that is not a coroutine is an error")
			ok = pcall(driver.StartCoroutine, driver, "not a function")
			Test.Assert(ok == false, "starting a non-function is an error")
			ok = pcall(function() return ({}):IsRunning() end)
			Test.Assert(ok == false, "a table is not a coroutine handle")
		end,

		Log = function()
			-- Section 9.8.2 step 5 fails a case on an Error record it did not
			-- declare, so the error line is declared before it is written.
			Test.ExpectLogError("Script", "feature test log line")
			Log.Trace("feature test log line")
			Log.Info("feature test log line")
			Log.Warn("feature test log line")
			Log.Error("feature test log line")
			print("feature test log line")
			Test.Pass()
		end,

		Storage = function()
			local key = "FeatureTest/Probe"

			Test.Assert(Storage.Has(key) == false, "a key nobody wrote is not there")
			Test.Assert(Storage.Get(key) == nil, "and reads as nil")
			Test.Assert(Storage.Get(key, "fallback") == "fallback", "or as the default")
			Test.Assert(Storage.Delete(key) == false, "deleting a key that is not there reports false")

			Storage.Set(key, 12.5)
			Test.Assert(Storage.Has(key) == true, "a written key is there")
			Test.Assert(Storage.Get(key) == 12.5, "and reads back")

			Storage.Set(key, { Name = "Basalt", Scores = { 1, 2, 3 }, Nested = { Deep = true } })
			local table = Storage.Get(key)
			Test.Assert(table.Name == "Basalt", "a table round-trips its string fields")
			Test.Assert(#table.Scores == 3 and table.Scores[3] == 3, "and its arrays")
			Test.Assert(table.Nested.Deep == true, "and values nested eight levels at most")
			table.Name = "changed"
			Test.Assert(Storage.Get(key).Name == "Basalt", "and the stored copy is the script's not to change")

			Storage.Set(key, true)
			Test.Assert(Storage.Get(key) == true, "a boolean round-trips")

			Test.Assert(Storage.Save() == true, "Save writes the store")
			Test.Assert(Storage.Delete(key) == true, "deleting a stored key reports true")
			Test.Assert(Storage.Has(key) == false, "and the key is gone")
			Test.Assert(Storage.Save() == true, "and saves again")

			-- The documented refusals.
			local ok = pcall(Storage.Set, key)
			Test.Assert(ok == false, "a key with no value is refused")
			ok = pcall(Storage.Set, 42, 1)
			Test.Assert(ok == false, "a key that is not a string is refused")
			ok = pcall(Storage.Get, 42)
			Test.Assert(ok == false, "and so is reading one")
		end,

		Module = function()
			-- The test module's own functions, which every other file uses and
			-- this one names.
			Test.Assert(Test ~= nil, "the Test module is a global")
			Test.AssertEqual(2 + 2, 4, "Addition")
			Test.AssertNear(math.pi, 3.14159, 0.001, "Pi")
			Test.Log("a line for the report")

			Test.WaitSeconds(0.01)
			Test.Assert(Time.TimeSinceStart > 0, "WaitSeconds lets simulated time pass")

			local frames = 0
			Test.WaitUntil(function()
				frames = frames + 1
				return frames >= 2
			end, 60)
			Test.Assert(frames >= 2, "WaitUntil waits for its predicate")

			Test.PressKey(Key.Space, 1)
			Test.WaitFrames(1)
			Test.Assert(Input.IsKeyDown(Key.Space) == false, "PressKey releases the key again")

			Test.PressAction("Jump", 1)
			Test.WaitFrames(1)
			Test.Assert(Input.GetActionValue("Jump") == 0, "PressAction releases the action again")

			Test.Screenshot("api-module")

			-- The refusals: a wait outside a coroutine, a bad name and a bad count.
			local ok = pcall(Test.Screenshot, "not a name!")
			Test.Assert(ok == false, "a screenshot name is letters, digits, '-' or '_'")
			ok = pcall(Test.ExpectLogError, "Script", "(")
			Test.Assert(ok == false, "an invalid pattern is refused")
			ok = pcall(Test.WaitSeconds, -1)
			Test.Assert(ok == false, "a negative wait is refused")
			-- `Test.Fail` ends the case where it stands, so the only way a passing
			-- case can name it is its refusal of a message that is not a string.
			ok = pcall(Test.Fail, 42)
			Test.Assert(ok == false, "Test.Fail refuses a message that is not a string")
			Test.Assert(Test ~= nil, "and the case is still running")

			-- An expected error that never arrives fails the case, which is the
			-- other half of the contract; a passing case cannot show it, so the
			-- C++ test does.
			Test.Pass()
		end,
	},
}