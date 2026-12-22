-- UI.test.lua -- the `UI` module of 09-Scripting.md section 9.6.16.
--
-- The five immediate-mode screen calls (13-Testing.md section 13.4.3). Whether
-- a quad lands on the screen is the renderer's test (`Renderer: overlay draws
-- over the finished frame`); what a script session can assert is that every
-- call is accepted, that the optional arguments are read without raising, that
-- the measurements behave as 06-Renderer.md section 6.13.2 says they do, and
-- that a wrong argument raises the message the binding names.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Tags = { "UI" },

	Tests = {
		UI = function()
			-- Every draw call with only its required arguments.
			UI.DrawText("Hello", 16, 16)
			UI.DrawRect(0, 0, 64, 32, Color(0, 0, 0, 0.5))
			UI.DrawImage(Assets.Get("Textures/TestQuad.png"), 8, 8, 32, 32)

			-- And with every optional argument: the size, the colour, an explicit
			-- font and an alignment.
			UI.DrawText("Score: 0", 64, 64, 24, Color(1, 1, 0, 1), Assets.Get("Fonts/TestFont.ttf"), "Center")
			UI.DrawText("Right", 128, 96, 16, Color.White, nil, "Right")
			UI.DrawText("Wrapped\ntext", 16, 128, 20, Color.White, nil, "Left")
			UI.DrawImage(Assets.Get("Textures/TestQuad.png"), 96, 96, 16, 16, Color(1, 0, 0, 1))

			-- Section 6.13.2 step 7: a wider text measures wider, and a larger size
			-- measures larger. The two lines of a wrap are twice as tall as one.
			local shortWidth = UI.MeasureText("Hi")
			local longWidth = UI.MeasureText("Hello there")
			Test.Assert(shortWidth > 0 and longWidth > shortWidth, "MeasureText grows with the text")

			local small = UI.MeasureText("Hello", 16)
			local large = UI.MeasureText("Hello", 48)
			Test.Assert(large > small, "MeasureText grows with the size")

			local oneLine = UI.MeasureText("Hello")
			local twoLines = UI.MeasureText("Hello\nWorld")
			Test.Assert(twoLines > oneLine, "a wrapped line is taller than one line")

			-- The logical size of the game view. A headless session has no window, so
			-- the honest assertion is that the pair is there and is a size, not that
			-- it is any particular number.
			local width, height = UI.GetScreenSize()
			Test.Assert(type(width) == "number" and type(height) == "number", "GetScreenSize returns two numbers")
			Test.Assert(width >= 0 and height >= 0, "GetScreenSize is not negative")

			-- The calls run across frames without faulting the instance.
			Test.WaitFrames(2)
			UI.DrawText("After a frame", 16, 16)
			Test.WaitFrames(2)

			-- A wrong argument raises, and the message names the function and the
			-- argument that was wrong.
			local okText, textErr = pcall(UI.DrawText, 42, 0, 0)
			Test.Assert(not okText and textErr:find("UI.DrawText") ~= nil and textErr:find("string") ~= nil, "DrawText raises for a non-string")

			local okSize, sizeErr = pcall(UI.DrawText, "Hi", 0, 0, 2)
			Test.Assert(not okSize and sizeErr:find("size") ~= nil, "DrawText raises for a size below the range")

			local okAlign, alignErr = pcall(UI.DrawText, "Hi", 0, 0, 32, Color.White, nil, "Middle")
			Test.Assert(not okAlign and alignErr:find("align") ~= nil, "DrawText raises for an unknown alignment")

			local okRect, rectErr = pcall(UI.DrawRect, 0, 0, -1, 10, Color.White)
			Test.Assert(not okRect and rectErr:find("negative") ~= nil, "DrawRect raises for a negative width")

			local okImage, imageErr = pcall(UI.DrawImage, 7, 0, 0, 8, 8)
			Test.Assert(not okImage and imageErr:find("texture") ~= nil, "DrawImage raises for a non-asset")

			local okMissing, missingErr = pcall(Assets.Get, "Textures/Nope.png")
			Test.Assert(okMissing, "Assets.Get hands back nil for a missing path rather than raising")
			local okFont, fontErr = pcall(UI.DrawText, "Hi", 0, 0, 32, Color.White, "Fonts/Nope.ttf")
			Test.Assert(not okFont and fontErr:find("font") ~= nil, "DrawText raises for a path with no font")

			Test.Pass()
		end,
	},
}
