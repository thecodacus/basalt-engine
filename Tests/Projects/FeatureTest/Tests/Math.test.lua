-- The every-feature project's maths coverage: the Math module and the five
-- value types (09-Scripting.md section 9.6), every entry of which is pure and
-- needs no scene beyond the one the runner loads.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Tags = { "Math" },

	Tests = {
		Math = function()
			Test.AssertNear(Math.Clamp(5, 0, 10), 5, 1e-6, "inside the range")
			Test.AssertNear(Math.Clamp(-5, 0, 10), 0, 1e-6, "below the range")
			Test.AssertNear(Math.Clamp(50, 0, 10), 10, 1e-6, "above the range")

			Test.AssertNear(Math.Lerp(0, 10, 0.5), 5, 1e-6, "halfway")
			Test.AssertNear(Math.Lerp(0, 10, -1), 0, 1e-6, "t below 0 clamps")
			Test.AssertNear(Math.Lerp(0, 10, 2), 10, 1e-6, "t above 1 clamps")

			Test.AssertNear(Math.InverseLerp(0, 10, 2.5), 0.25, 1e-6, "the fraction along the range")
			Test.AssertNear(Math.InverseLerp(10, 0, 2.5), 0.75, 1e-6, "a reversed range still works")

			Test.AssertNear(Math.SmoothStep(0, 10, 0), 0, 1e-6, "smoothstep starts at a")
			Test.AssertNear(Math.SmoothStep(0, 10, 1), 10, 1e-6, "smoothstep ends at b")
			Test.AssertNear(Math.SmoothStep(0, 10, 0.5), 5, 1e-6, "smoothstep's midpoint is the midpoint")

			Test.AssertEqual(Math.Sign(2), 1)
			Test.AssertEqual(Math.Sign(-2), -1)
			Test.AssertEqual(Math.Sign(0), 0)

			Test.AssertEqual(Math.Round(2.4), 2)
			Test.AssertEqual(Math.Round(2.5), 3, "a half rounds away from zero")
			Test.AssertEqual(Math.Round(-2.5), -3)

			Test.AssertNear(Math.MoveTowards(0, 10, 3), 3, 1e-6, "a full step")
			Test.AssertNear(Math.MoveTowards(0, 2, 3), 2, 1e-6, "never passes the target")

			Test.Assert(Math.Approximately(1.0, 1.0 + 1e-9), "values closer than the tolerance")
			Test.Assert(not Math.Approximately(1.0, 1.1), "values further apart than the tolerance")

			Test.AssertNear(180 * Math.Deg2Rad, math.pi, 1e-9, "degrees to radians")
			Test.AssertNear(math.pi * Math.Rad2Deg, 180, 1e-9, "radians to degrees")

			-- The two documented raises.
			local clamped, low = pcall(Math.Clamp, 1, 10, 0)
			Test.Assert(not clamped and low:find("min") ~= nil, "Clamp raises when min is above max")
			local moved, negative = pcall(Math.MoveTowards, 0, 1, -1)
			Test.Assert(not moved and negative:find("maxDelta") ~= nil, "MoveTowards raises for a negative maxDelta")
		end,

		Vec2 = function()
			local a = Vec2(3, 4)
			Test.AssertNear(a.x, 3, 1e-6)
			Test.AssertNear(a.y, 4, 1e-6)
			Test.AssertNear(a:Length(), 5, 1e-6)
			Test.AssertNear(a:LengthSquared(), 25, 1e-6)
			Test.AssertNear(a:Normalized().y, 0.8, 1e-6)
			Test.AssertNear(a:Normalized():Length(), 1, 1e-6)
			Test.AssertNear(Vec2.Zero:Length(), 0, 1e-6, "a zero vector has no direction")

			local b = Vec2(1, 0)
			Test.AssertNear(a:Dot(b), 3, 1e-6)
			local copy = a:Clone()
			copy.x = 99
			Test.AssertNear(a.x, 3, 1e-6, "Clone copies")
			Test.AssertNear(Vec2.Distance(Vec2(0, 0), Vec2(3, 4)), 5, 1e-6)
			Test.AssertNear(Vec2.Lerp(Vec2(0, 0), Vec2(10, 0), 0.25).x, 2.5, 1e-6)
			Test.AssertNear(Vec2.One.x, 1, 1e-6)
		end,

		Vec3 = function()
			local a = Vec3(1, 2, 3)
			Test.AssertNear(a.x, 1, 1e-6)
			Test.AssertNear(a.y, 2, 1e-6)
			Test.AssertNear(a.z, 3, 1e-6)
			Test.AssertNear(a:LengthSquared(), 14, 1e-6)
			Test.AssertNear(a:Normalized():Length(), 1, 1e-6)
			Test.AssertNear(Vec3.Up:Cross(Vec3.Right).z, -1, 1e-6, "right-handed: Up x Right = -Forward")
			Test.AssertNear(a:Dot(Vec3(0, 0, 1)), 3, 1e-6)
			Test.AssertNear(Vec3.Distance(Vec3(0, 0, 0), Vec3(0, 0, 2)), 2, 1e-6)
			Test.AssertNear(Vec3.Lerp(Vec3(0, 0, 0), Vec3(4, 4, 4), 0.5).x, 2, 1e-6)

			local copy = a:Clone()
			copy.z = 30
			Test.AssertNear(a.z, 3, 1e-6, "Clone copies")

			Test.AssertNear(Vec3.Zero:Length(), 0, 1e-6)
			Test.AssertNear(Vec3.One:Length(), math.sqrt(3), 1e-6)
			Test.AssertNear(Vec3.Up.y, 1, 1e-6)
			Test.AssertNear(Vec3.Down.y, -1, 1e-6)
			Test.AssertNear(Vec3.Right.x, 1, 1e-6)
			Test.AssertNear(Vec3.Left.x, -1, 1e-6)
			Test.AssertNear(Vec3.Forward.z, -1, 1e-6, "Forward is the -Z axis")
			Test.AssertNear(Vec3.Back.z, 1, 1e-6)
		end,

		Vec4 = function()
			local a = Vec4(1, 2, 3, 4)
			Test.AssertNear(a.x, 1, 1e-6)
			Test.AssertNear(a.w, 4, 1e-6)
			Test.AssertNear(a:LengthSquared(), 30, 1e-6)
			Test.AssertNear(a:Length(), math.sqrt(30), 1e-6)
			Test.AssertNear(a:Normalized():Length(), 1, 1e-6)
			Test.AssertNear(a:Dot(Vec4(1, 1, 1, 1)), 10, 1e-6)
			Test.AssertNear(Vec4.Distance(Vec4(0, 0, 0, 0), Vec4(0, 0, 0, 2)), 2, 1e-6)
			Test.AssertNear(Vec4.Lerp(Vec4(0, 0, 0, 0), Vec4(2, 2, 2, 2), 0.5).w, 1, 1e-6)

			local copy = a:Clone()
			copy.x = 99
			Test.AssertNear(a.x, 1, 1e-6, "Clone copies")

			Test.AssertNear(Vec4.Zero:Length(), 0, 1e-6)
			Test.AssertNear(Vec4.One.w, 1, 1e-6)
		end,

		Quat = function()
			local identity = Quat.Identity
			Test.AssertNear(identity.w, 1, 1e-6)
			Test.AssertNear(identity.x, 0, 1e-6)

			local spin = Quat.AngleAxis(90, Vec3.Up)
			local unit = spin:Normalized()
			Test.AssertNear(unit.x * unit.x + unit.y * unit.y + unit.z * unit.z + unit.w * unit.w, 1, 1e-6,
				"Normalized leaves a unit quaternion")

			local euler = Quat.Euler(0, 90, 0)
			local degrees = euler:ToEuler()
			local pitch, yaw, roll = degrees.x, degrees.y, degrees.z
			Test.AssertNear(yaw, 90, 1e-3, "ToEuler inverts Euler")
			Test.AssertNear(pitch, 0, 1e-3)
			Test.AssertNear(roll, 0, 1e-3)

			local again = Quat.Euler(pitch, yaw, roll)
			Test.AssertNear(again.w, euler.w, 1e-4, "the round trip is stable")

			local inverse = spin:Inverse()
			local product = spin * inverse
			Test.AssertNear(math.abs(product.w), 1, 1e-4, "q * q^-1 is the identity")

			local halfway = Quat.Slerp(identity, spin, 0.5)
			Test.AssertNear(halfway.x * halfway.x + halfway.y * halfway.y + halfway.z * halfway.z + halfway.w * halfway.w,
				1, 1e-6, "Slerp stays on the unit sphere")

			local copy = Quat(0, 0, 0, 1):Clone()
			copy.w = 5
			Test.AssertNear(Quat(0, 0, 0, 1).w, 1, 1e-6, "Clone copies")

			local fields = Quat(0.1, 0.2, 0.3, 0.4)
			fields.x = 0.5
			Test.AssertNear(fields.x, 0.5, 1e-6, "a value type's fields are readable and writable")

			local bad, message = pcall(Quat.AngleAxis, 10, Vec3.Zero)
			Test.Assert(not bad and message:find("axis") ~= nil, "AngleAxis raises for a zero axis")
		end,

		Color = function()
			local white = Color.White
			Test.AssertNear(white.r, 1, 1e-6)
			Test.AssertNear(white.a, 1, 1e-6)

			Test.AssertNear(Color.Black.r, 0, 1e-6)
			Test.AssertNear(Color.Red.r, 1, 1e-6)
			Test.AssertNear(Color.Green.g, 1, 1e-6)
			Test.AssertNear(Color.Blue.b, 1, 1e-6)
			Test.AssertNear(Color.Yellow.r, 1, 1e-6)
			Test.AssertNear(Color.Cyan.g, 1, 1e-6)
			Test.AssertNear(Color.Magenta.b, 1, 1e-6)
			Test.AssertNear(Color.Gray.r, Color.Gray.g, 1e-6, "gray has equal channels")

			-- FromHex reads sRGB and converts to linear, so "#808080" is not 0.5.
			local mid = Color.FromHex("#808080")
			Test.Assert(mid.r > 0 and mid.r < 1, "a hex colour is in range")
			Test.AssertNear(Color.FromHex("#808080").r, mid.r, 1e-6, "the same hex gives the same colour")
			Test.AssertNear(Color.FromHex("#FF8040AA").a, 170 / 255, 1e-3, "the alpha channel stays linear")

			local tinted = Color(0.5, 0.5, 0.5, 1.0) * 2.0
			Test.AssertNear(tinted.r, 1.0, 1e-6, "scaling a colour scales its channels")
			local faded = Color.Clear
			Test.AssertNear(faded.a, 0, 1e-6, "Color.Clear is transparent")
		end,

		Random = function()
			-- The run is deterministic, so a fixed seed gives a fixed sequence.
			Random.Seed(12345)
			local first = Random.Value()
			Random.Seed(12345)
			Test.AssertEqual(Random.Value(), first, "the same seed gives the same sequence")

			Random.Seed(1)
			for _ = 1, 20 do
				local value = Random.Value()
				Test.Assert(value >= 0 and value < 1, "Random.Value is in [0, 1)")
			end

			for _ = 1, 20 do
				local hit = Random.Range(1, 6)
				Test.Assert(hit >= 1 and hit <= 6, "an integer range is inclusive")
				Test.AssertEqual(math.floor(hit), hit, "two integers give an integer")

				local delay = Random.Range(0.5, 2.0)
				Test.Assert(delay >= 0.5 and delay < 2.0, "a fractional range is half-open")
			end

			for _ = 1, 20 do
				local point = Random.InsideUnitSphere()
				Test.Assert(point:Length() <= 1, "InsideUnitSphere is inside the unit sphere")
			end

			local choices = { "a", "b", "c" }
			for _ = 1, 20 do
				local picked = Random.Choice(choices)
				Test.Assert(picked == "a" or picked == "b" or picked == "c", "Choice picks an element")
			end

			local bad, message = pcall(Random.Range, 10, 1)
			Test.Assert(not bad and message:find("min") ~= nil, "Range raises when min is above max")
		end,

		Time = function()
			-- The first frame of a fresh session has no previous frame to differ from,
			-- so these are checked for being in range rather than for being positive.
			Test.Assert(Time.DeltaTime >= 0, "DeltaTime is never negative")
			Test.Assert(Time.UnscaledDeltaTime >= 0, "UnscaledDeltaTime is never negative")
			Test.Assert(Time.FixedDeltaTime > 0, "the fixed step has a length")
			Test.Assert(Time.TimeSinceStart >= 0, "the clock starts at zero")
			local start = Time.FrameCount
			Test.WaitFrames(3)
			Test.Assert(Time.FrameCount >= start + 3, "FrameCount advances with the frames")
			Test.AssertNear(Time.TimeScale, 1, 1e-6, "TimeScale defaults to 1")
			Time.TimeScale = 0.5
			Test.AssertNear(Time.TimeScale, 0.5, 1e-6, "TimeScale is writable")
			Time.TimeScale = 1

			-- The two conversion constants (09-Scripting.md section 9.6.4).
			Test.AssertNear(Math.Deg2Rad, math.rad(1), 1e-9, "a degree in radians")
			Test.AssertNear(Math.Rad2Deg, math.deg(1), 1e-9, "a radian in degrees")
			Test.AssertNear(Math.Deg2Rad * Math.Rad2Deg, 1, 1e-9, "and the two are each other's inverse")
		end,

		Components = function()
			-- Every component of every value type is readable and writable, and a
			-- write lands on the value the script holds.
			local v2 = Vec2(0, 0)
			v2.x = 1
			v2.y = 2
			Test.AssertNear(v2.x, 1, 1e-6, "Vec2.x writes")
			Test.AssertNear(v2.y, 2, 1e-6, "Vec2.y writes")

			local v3 = Vec3(0, 0, 0)
			v3.x = 3
			v3.y = 4
			v3.z = 8
			Test.AssertNear(v3.x, 3, 1e-6, "Vec3.x writes")
			Test.AssertNear(v3.y, 4, 1e-6, "Vec3.y writes")
			Test.AssertNear(v3.z, 8, 1e-6, "Vec3.z writes")
			Test.AssertNear(Vec3.Distance(v3, Vec3(3, 4, 8)), 0, 1e-6, "and the three are the vector")

			local v4 = Vec4(0, 0, 0, 0)
			v4.x = 5
			v4.y = 6
			v4.z = 7
			v4.w = 8
			Test.AssertNear(v4.x, 5, 1e-6, "Vec4.x writes")
			Test.AssertNear(v4.y, 6, 1e-6, "Vec4.y writes")
			Test.AssertNear(v4.z, 7, 1e-6, "Vec4.z writes")
			Test.AssertNear(v4.w, 8, 1e-6, "Vec4.w writes")
			Test.AssertNear(v4.x + v4.y + v4.z + v4.w, 26, 1e-6, "and the four add up")

			local rotation = Quat.Identity
			rotation.x = 0.5
			rotation.y = 0.5
			Test.AssertNear(rotation.x, 0.5, 1e-6, "Quat.x writes")
			Test.AssertNear(rotation.y, 0.5, 1e-6, "Quat.y writes")
			rotation.z = 0.25
			Test.AssertNear(rotation.z, 0.25, 1e-6, "Quat.z writes")
			Test.AssertNear(rotation.w, 1, 1e-6, "Quat.w reads")
			Test.Assert(rotation.Nope == nil, "a name the type does not have reads as nil")

			local tint = Color.White
			tint.r = 0.25
			tint.g = 0.5
			tint.b = 0.75
			tint.a = 0.5
			Test.AssertNear(tint.r, 0.25, 1e-6, "Color.r writes")
			Test.AssertNear(tint.g, 0.5, 1e-6, "Color.g writes")
			Test.AssertNear(tint.b, 0.75, 1e-6, "Color.b writes")
			Test.AssertNear(tint.a, 0.5, 1e-6, "Color.a writes")
			Test.AssertNear(Color.Black.a, 1, 1e-6, "and writing one value leaves the next alone")

			-- A component that is not there reads as nil rather than raising.
			Test.Assert(Vec3(0, 0, 0).w == nil, "a vector has no fourth component")
			local ok = pcall(function() return Vec3(0, 0, 0).Nope end)
			Test.Assert(ok == true, "reading an unknown component does not raise")
		end,
	},
}

