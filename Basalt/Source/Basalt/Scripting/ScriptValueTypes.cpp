// The Lua bindings of the value types, docs/design/09-Scripting.md section 9.2.2
// for their storage and section 9.6.2 for their API.
//
// The bindings use the plain Lua C API rather than sol2 on purpose: a value has
// to exist while the script importer runs (04-AssetSystem.md section 4.4.8
// step 2), long before the session VM of section 9.3.2 exists, and all the
// importer needs is to read a value's components back.
//
// The arithmetic is written out here rather than delegated to glm for the same
// reason ScriptProperties.cpp writes its quaternion normalisation by hand:
// `QuatValue` is stored (x, y, z, w), the order of section 9.2.2 and of the Lua
// type, and glm's constructor takes (w, x, y, z) -- an ordering mismatch that
// compiles and silently rotates everything.

#include "ScriptValueTypes.h"

#include "Basalt/Core/Assert.h"
#include "ScriptApiBinding.h"

#include <lauxlib.h>
#include <lua.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// Section 9.6.3 documents the same two as Math.Deg2Rad and Math.Rad2Deg.
		constexpr double Pi = 3.14159265358979323846;
		constexpr double Deg2Rad = Pi / 180.0;
		constexpr double Rad2Deg = 180.0 / Pi;

		// The registry the bindings of one VM count against, 09 section 9.5.1. A
		// VM is bound once, against one registry, and every callable it installs
		// counts through it; a null means the scratch state, which parses rather
		// than runs and so counts nothing.
		const ScriptApiRegistry* g_BoundRegistry = nullptr;

		// The component names of each type, in the order the JSON of 09 section
		// 9.2.2 stores them.
		constexpr std::array<std::string_view, 2> Vec2ComponentNames = { "x", "y" };
		constexpr std::array<std::string_view, 3> Vec3ComponentNames = { "x", "y", "z" };
		constexpr std::array<std::string_view, 4> Vec4ComponentNames = { "x", "y", "z", "w" };
		constexpr std::array<std::string_view, 4> ColorComponentNames = { "r", "g", "b", "a" };
		constexpr std::array<std::string_view, 4> QuatComponentNames = { "x", "y", "z", "w" };

		// The implicit defaults of 09 section 9.2.2: a `Color()` a script leaves
		// empty is white and a `Quat()` is the identity.
		constexpr Vec2Value DefaultVec2{};
		constexpr Vec3Value DefaultVec3{};
		constexpr Vec4Value DefaultVec4{};
		constexpr ColorValue DefaultColor{};
		constexpr QuatValue DefaultQuat{};

		// One installed callable. The entry ID is looked up when the type is bound
		// rather than stored here, because Register hands out the IDs at runtime.
		struct Member
		{
			std::string_view Name;
			ScriptFunction Function;
			// The three fields ScriptApiRegistry::Register insists on (09 section
			// 9.5.1). They live next to the function rather than in a parallel
			// table so that a binding and its description cannot drift apart.
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// One constant of a type. A constant is a fresh value on every access
		// (09 section 9.6.2), so the table holds components and not a value.
		struct Constant
		{
			std::string_view Name;
			std::array<float, 4> Components;
			std::string_view Description;
			std::string_view Example;
		};

		struct Metamethod
		{
			std::string_view Name;
			ScriptFunction Function;
		};

		int ToTextMethod(lua_State* state);

		// The methods and statics below are declared after the tables that name
		// them; a constexpr initialiser needs the name already.
		int LengthMethod(lua_State* state);
		int LengthSquaredMethod(lua_State* state);
		int NormalizedMethod(lua_State* state);
		int DotMethod(lua_State* state);
		int CrossMethod(lua_State* state);
		int CloneMethod(lua_State* state);
		int DistanceStatic(lua_State* state);
		int LerpStatic(lua_State* state);
		int AddMethod(lua_State* state);
		int SubtractMethod(lua_State* state);
		int MultiplyMethod(lua_State* state);
		int DivideMethod(lua_State* state);
		int UnaryMinusMethod(lua_State* state);
		int EqualMethod(lua_State* state);
		int FromHexStatic(lua_State* state);
		int QuatEulerStatic(lua_State* state);
		int QuatAngleAxisStatic(lua_State* state);
		int QuatLookRotationStatic(lua_State* state);
		int QuatSlerpStatic(lua_State* state);
		int ToEulerMethod(lua_State* state);
		int InverseMethod(lua_State* state);
		int QuatMultiplyMethod(lua_State* state);
		int QuatEqualMethod(lua_State* state);

		// The shared vector methods. Every one of them copies: a method never
		// writes through the value it was called on, which is what makes
		// `v:Normalized()` safe to call on something a script read out of a field.
		// The methods of a vector with no cross product: the two-, three- and
		// four-dimensional types share these, and only the wording differs.
		constexpr std::array<Member, 5> PlainVectorMethods = {
			Member{ "Length",        &LengthMethod,        "self:Length() -> number",           "The Euclidean length of the vector.",              "local d = v:Length()"                    },
			Member{ "LengthSquared", &LengthSquaredMethod, "self:LengthSquared() -> number",
				   "The squared length, which is what to compare against when the square root would be wasted work.",							   "if v:LengthSquared() > 1.0 then ... end" },
			Member{ "Normalized",    &NormalizedMethod,    "self:Normalized() -> same type",
				   "A unit vector in the same direction. A zero vector has no direction, so it returns a zero vector rather than "
				"raising.",																														 "local facing = v:Normalized()"           },
			Member{ "Dot",           &DotMethod,           "self:Dot(other: <type>) -> number", "The dot product of two vectors of the same type.",
				   "local alignment = a:Dot(b)"																																			   },
			Member{ "Clone",         &CloneMethod,         "self:Clone() -> same type",
				   "A copy. Reading a component field already copies, so this is only needed to copy a whole value a script is "
				"about to hand on.",																												"local copy = v:Clone()"                  }
		};
		constexpr std::array<Member, 6> Vec3Methods = {
			Member{ "Length",        &LengthMethod,        "self:Length() -> number",         "The Euclidean length of the vector.", "local d = v:Length()"                    },
			Member{ "LengthSquared", &LengthSquaredMethod, "self:LengthSquared() -> number",
				   "The squared length, which is what to compare against when the square root "
				"would be wasted work.",																							 "if v:LengthSquared() > 1.0 then ... end" },
			Member{ "Normalized",    &NormalizedMethod,    "self:Normalized() -> Vec3",
				   "A unit vector in the same direction. A zero vector has no direction, so it "
				"returns a zero vector rather than raising.",																		"local facing = v:Normalized()"           },
			Member{ "Dot",           &DotMethod,           "self:Dot(other: Vec3) -> number", "The dot product of two vectors.",     "local alignment = a:Dot(b)"              },
			Member{ "Cross",         &CrossMethod,         "self:Cross(other: Vec3) -> Vec3",
				   "The right-handed cross product: perpendicular to both, with the sense "
				"given by the right-hand rule.",																					 "local side = forward:Cross(Vec3.Up)"     },
			Member{ "Clone",         &CloneMethod,         "self:Clone() -> Vec3",            "A copy of the vector.",               "local copy = v:Clone()"                  }
		};

		constexpr std::array<Member, 4> QuaternionMethods = {
			Member{ "Normalized", &NormalizedMethod, "self:Normalized() -> Quat",
				   "The same rotation without its scale. A zero quaternion has no rotation and normalises to the identity.", "local unit = q:Normalized()" },
			Member{ "Clone",      &CloneMethod,      "self:Clone() -> Quat",      "A copy of the quaternion.",               "local copy = q:Clone()"      },
			Member{ "ToEuler",    &ToEulerMethod,    "self:ToEuler() -> Vec3",
				   "(pitch, yaw, roll) in degrees, the inverse of `Quat.Euler` and the convention of 05 section 5.3.1. Pitch lies in "
				"[-90, 90] and yaw and roll in (-180, 180].",																"local degrees = q:ToEuler()" },
			Member{ "Inverse",    &InverseMethod,    "self:Inverse() -> Quat",
				   "The rotation that undoes this one: `q * q:Inverse()` is the identity. Raises for a zero quaternion, which has no "
				"rotation to undo.",																						 "local back = q:Inverse()"    }
		};

		constexpr std::array<Member, 2> VectorStatics = {
			Member{ "Distance", &DistanceStatic, "<type>.Distance(a: <type>, b: <type>) -> number",
				   "The distance between two points or vectors.", "local gap = Vec3.Distance(a, b)"  },
			Member{ "Lerp",     &LerpStatic,     "<type>.Lerp(a: <type>, b: <type>, t: number) -> <type>",
				   "A blend from `a` to `b`. `t` is clamped to [0, 1], so an extrapolated blend is the endpoint rather than a point "
				"beyond it.",									 "local mid = Vec3.Lerp(a, b, 0.5)" }
		};
		constexpr std::array<Member, 1> ColorStatics = {
			Member{ "FromHex", &FromHexStatic, "Color.FromHex(hex: string) -> Color",
				   "`\"#RRGGBB\"` or `\"#RRGGBBAA\"`, read as sRGB and converted to linear; the alpha channel is not a colour and stays "
				"linear. Raises on anything else.", "local tint = Color.FromHex(\"#FF8040\")" }
		};
		constexpr std::array<Member, 4> QuaternionStatics = {
			Member{ "Euler",        &QuatEulerStatic,        "Quat.Euler(pitch: number, yaw: number, roll: number) -> Quat",
				   "Degrees, about X then Z then Y in the sense that yaw is applied last: `q = AngleAxis(yaw, +Y) * "
				"AngleAxis(pitch, +X) * AngleAxis(roll, +Z)`, the convention of 05 section 5.3.1 and the inverse of "
				"`Quat:ToEuler`.",																								"local spin = Quat.Euler(0, 90, 0)"                                },
			Member{ "AngleAxis",    &QuatAngleAxisStatic,    "Quat.AngleAxis(degrees: number, axis: Vec3) -> Quat",
				   "A rotation of `degrees` about `axis`, which is normalised. Raises for a zero axis, which names no rotation.", "local turn = Quat.AngleAxis(45, Vec3.Up)"                         },
			Member{ "LookRotation", &QuatLookRotationStatic, "Quat.LookRotation(forward: Vec3, [up: Vec3 = Vec3.Up]) -> Quat",
				   "The rotation whose -Z points along `forward`, an entity's forward direction. A zero forward raises; a forward "
				"parallel to `up` has no right vector and falls back to `Vec3.Back`.",											"e.Rotation = Quat.LookRotation(target - e.Transform.Translation)" },
			Member{ "Slerp",        &QuatSlerpStatic,        "Quat.Slerp(a: Quat, b: Quat, t: number) -> Quat",
				   "A rotation interpolated at a constant angular speed, the shortest way round. `t` is clamped to [0, 1].",      "e.Rotation = Quat.Slerp(from, to, t)"                             }
		};

		constexpr std::array<Metamethod, 7> VectorMetamethods = {
			Metamethod{ "__add",      &AddMethod        },
            Metamethod{ "__sub",      &SubtractMethod   },
            Metamethod{ "__mul",      &MultiplyMethod   },
			Metamethod{ "__div",      &DivideMethod     },
            Metamethod{ "__unm",      &UnaryMinusMethod },
            Metamethod{ "__eq",       &EqualMethod      },
			Metamethod{ "__tostring", &ToTextMethod     }
		};
		constexpr std::array<Metamethod, 3> QuaternionMetamethods = {
			Metamethod{ "__mul",      &QuatMultiplyMethod },
            Metamethod{ "__eq",       &QuatEqualMethod    },
            Metamethod{ "__tostring", &ToTextMethod       }
		};

		constexpr std::array<Constant, 2> Vec2Constants = {
			Constant{
					 "Zero", { { 0.0f, 0.0f, 0.0f, 0.0f } }, "The zero vector, as a fresh value on every access.",                     "local origin = Vec2.Zero" },
			Constant{ "One", { { 1.0f, 1.0f, 0.0f, 0.0f } }, "One in every component the type has, as a fresh value on every access.",
					 "local full = Vec2.One"																													  }
		};
		constexpr std::array<Constant, 8> Vec3Constants = {
			Constant{
					 "Zero",     { { 0.0f, 0.0f, 0.0f, 0.0f } },  "The zero vector, as a fresh value on every access.",        "local origin = Vec3.Zero" },
			Constant{ "One",     { { 1.0f, 1.0f, 1.0f, 0.0f } },  "One in every component, as a fresh value on every access.",
					 "local full = Vec3.One"																											  },
			Constant{ "Up",      { { 0.0f, 1.0f, 0.0f, 0.0f } },
					 "The +Y axis. The up direction of the engine, and the default of every "
				"`LookRotation` and `LookAt`.",																				"local up = Vec3.Up"       },
			Constant{ "Down",    { { 0.0f, -1.0f, 0.0f, 0.0f } }, "The -Y axis.",                                              "local down = Vec3.Down"   },
			Constant{ "Right",   { { 1.0f, 0.0f, 0.0f, 0.0f } },  "The +X axis.",                                              "local right = Vec3.Right" },
			Constant{ "Left",    { { -1.0f, 0.0f, 0.0f, 0.0f } }, "The -X axis.",                                              "local left = Vec3.Left"   },
			Constant{ "Forward", { { 0.0f, 0.0f, -1.0f, 0.0f } }, "The -Z axis: where an entity with no rotation looks.",
					 "local forward = Vec3.Forward"																									   },
			Constant{ "Back",    { { 0.0f, 0.0f, 1.0f, 0.0f } },  "The +Z axis.",                                              "local back = Vec3.Back"   }
		};
		constexpr std::array<Constant, 2> Vec4Constants = {
			Constant{
					 "Zero", { { 0.0f, 0.0f, 0.0f, 0.0f } }, "The zero vector, as a fresh value on every access.",        "local origin = Vec4.Zero" },
			Constant{ "One", { { 1.0f, 1.0f, 1.0f, 1.0f } }, "One in every component, as a fresh value on every access.",
					 "local full = Vec4.One"																										 }
		};
		// Linear values, not sRGB: a colour written by hand is what it is, and only
		// Color.FromHex reads the sRGB a texture stores.
		constexpr std::array<Constant, 10> ColorConstants = {
			Constant{ "White",   { { 1.0f, 1.0f, 1.0f, 1.0f } }, "Linear white, and the default of a `Color()` with no arguments.",
					 "local t = Color.White"																												  },
			Constant{ "Black",   { { 0.0f, 0.0f, 0.0f, 1.0f } }, "Linear black, opaque.",                                           "local t = Color.Black"   },
			Constant{ "Red",     { { 1.0f, 0.0f, 0.0f, 1.0f } }, "Linear red, opaque.",                                             "local t = Color.Red"     },
			Constant{ "Green",   { { 0.0f, 1.0f, 0.0f, 1.0f } }, "Linear green, opaque.",                                           "local t = Color.Green"   },
			Constant{ "Blue",    { { 0.0f, 0.0f, 1.0f, 1.0f } }, "Linear blue, opaque.",                                            "local t = Color.Blue"    },
			Constant{ "Yellow",  { { 1.0f, 1.0f, 0.0f, 1.0f } }, "Linear yellow, opaque.",                                          "local t = Color.Yellow"  },
			Constant{ "Cyan",    { { 0.0f, 1.0f, 1.0f, 1.0f } }, "Linear cyan, opaque.",                                            "local t = Color.Cyan"    },
			Constant{ "Magenta", { { 1.0f, 0.0f, 1.0f, 1.0f } }, "Linear magenta, opaque.",                                         "local t = Color.Magenta" },
			Constant{ "Gray",    { { 0.5f, 0.5f, 0.5f, 1.0f } }, "Linear mid grey.",                                                "local t = Color.Gray"    },
			Constant{ "Clear",   { { 0.0f, 0.0f, 0.0f, 0.0f } }, "Fully transparent: what a camera clears to when nothing is set.",
					 "local t = Color.Clear"																												  }
		};
		constexpr std::array<Constant, 1> QuaternionConstants = {
			Constant{ "Identity", { { 0.0f, 0.0f, 0.0f, 1.0f } }, "No rotation, and the default of a `Quat()` and of a `Rotation` field.",
					 "local none = Quat.Identity" }
		};

		// A value type as the generic metamethods see it: the offsets let one
		// __index and one __newindex serve all five. The order is 09 section
		// 9.2.2's type table, which ReadScriptValue walks.
		struct ValueTypeInfo
		{
			std::string_view Name;                        // "Vec3"
			const char* MetatableName;                    // "Basalt.Vec3"
			std::span<const std::string_view> Components; // x, y, z
			std::size_t Size;
			const void* Default;
			std::array<std::size_t, 4> Offsets;
			std::span<const Member> Methods; // on an instance, through __index
			std::span<const Member> Statics; // on the type table
			std::span<const Constant> Constants;
			std::span<const Metamethod> Metamethods;
		};

		constexpr std::array<ValueTypeInfo, 5> ValueTypes = {
			ValueTypeInfo{ .Name = "Vec2",
						  .MetatableName = "Basalt.Vec2",
						  .Components = Vec2ComponentNames,
						  .Size = sizeof(Vec2Value),
						  .Default = &DefaultVec2,
						  .Offsets{ offsetof(Vec2Value, X), offsetof(Vec2Value, Y), 0, 0 },
						  .Methods = PlainVectorMethods,
						  .Statics = VectorStatics,
						  .Constants = Vec2Constants,
						  .Metamethods = VectorMetamethods     },
			ValueTypeInfo{ .Name = "Vec3",
						  .MetatableName = "Basalt.Vec3",
						  .Components = Vec3ComponentNames,
						  .Size = sizeof(Vec3Value),
						  .Default = &DefaultVec3,
						  .Offsets{ offsetof(Vec3Value, X), offsetof(Vec3Value, Y), offsetof(Vec3Value, Z), 0 },
						  .Methods = Vec3Methods,
						  .Statics = VectorStatics,
						  .Constants = Vec3Constants,
						  .Metamethods = VectorMetamethods     },
			ValueTypeInfo{ .Name = "Vec4",
						  .MetatableName = "Basalt.Vec4",
						  .Components = Vec4ComponentNames,
						  .Size = sizeof(Vec4Value),
						  .Default = &DefaultVec4,
						  .Offsets{ offsetof(Vec4Value, X), offsetof(Vec4Value, Y), offsetof(Vec4Value, Z), offsetof(Vec4Value, W) },
						  .Methods = PlainVectorMethods,
						  .Statics = VectorStatics,
						  .Constants = Vec4Constants,
						  .Metamethods = VectorMetamethods     },
			// Color is a Vec4 whose components are named r, g, b, a (09 section
			// 9.2.2), so it takes the same operators under different names.
			ValueTypeInfo{ .Name = "Color",
						  .MetatableName = "Basalt.Color",
						  .Components = ColorComponentNames,
						  .Size = sizeof(ColorValue),
						  .Default = &DefaultColor,
						  .Offsets{ offsetof(ColorValue, R), offsetof(ColorValue, G), offsetof(ColorValue, B), offsetof(ColorValue, A) },
						  .Methods = {},
						  .Statics = ColorStatics,
						  .Constants = ColorConstants,
						  .Metamethods = VectorMetamethods     },
			ValueTypeInfo{ .Name = "Quat",
						  .MetatableName = "Basalt.Quat",
						  .Components = QuatComponentNames,
						  .Size = sizeof(QuatValue),
						  .Default = &DefaultQuat,
						  .Offsets{ offsetof(QuatValue, X), offsetof(QuatValue, Y), offsetof(QuatValue, Z), offsetof(QuatValue, W) },
						  .Methods = QuaternionMethods,
						  .Statics = QuaternionStatics,
						  .Constants = QuaternionConstants,
						  .Metamethods = QuaternionMetamethods }
		};

		constexpr std::size_t Vec2Index = 0;
		constexpr std::size_t Vec3Index = 1;
		constexpr std::size_t Vec4Index = 2;
		constexpr std::size_t ColorIndex = 3;
		constexpr std::size_t QuaternionIndex = 4;

		const ValueTypeInfo* FindType(std::string_view name)
		{
			for (const ValueTypeInfo& info : ValueTypes)
			{
				if (info.Name == name) return &info;
			}
			return nullptr;
		}

		const ValueTypeInfo& TypeAt(std::size_t index)
		{
			return ValueTypes[index];
		}

		// The type of the userdata at `index`, or null. The name comes from the
		// metatable, so no per-type registry has to exist.
		const ValueTypeInfo* TypeOf(lua_State* state, int index)
		{
			if (lua_getmetatable(state, index) == 0) return nullptr;
			lua_getfield(state, -1, "__name");
			// Copied: the name leaves the stack with the two pops below.
			const std::string name = lua_isstring(state, -1) ? lua_tostring(state, -1) : std::string{};
			lua_pop(state, 2);
			return FindType(name);
		}

		// The components of the value at `index`, in declaration order. A value of
		// another type reads as false -- which is how every binary operator tells a
		// vector from a number and one vector from another.
		//
		// `out` only has to be wide enough. Callers hand it a four-slot buffer
		// whatever the type, because the buffer is a local and the width is a
		// property of the value being read; comparing it to the width would make
		// every call site spell out a size it already knows from the type it passed.
		bool ReadComponents(lua_State* state, int index, const ValueTypeInfo& wanted, std::span<float> out)
		{
			const ValueTypeInfo* info = TypeOf(state, index);
			if (info == nullptr || info->Name != wanted.Name) return false;
			if (out.size() < info->Components.size()) return false;
			const char* data = static_cast<const char*>(lua_touserdata(state, index));
			if (data == nullptr) return false;
			for (std::size_t component = 0; component < out.size(); ++component)
			{
				out[component] = *reinterpret_cast<const float*>(data + info->Offsets[component]);
			}
			return true;
		}

		// Pushes a new value of `info` holding `components`, which may be shorter
		// than the type when the caller only filled the leading ones.
		void PushComponents(lua_State* state, const ValueTypeInfo& info, std::span<const float> components)
		{
			char* data = static_cast<char*>(lua_newuserdata(state, info.Size));
			std::memcpy(data, info.Default, info.Size);
			luaL_setmetatable(state, info.MetatableName);
			for (std::size_t component = 0; component < components.size() && component < info.Components.size(); ++component)
			{
				*reinterpret_cast<float*>(data + info.Offsets[component]) = components[component];
			}
		}

		// Installs `function` under `name`, counted against its entry when a
		// registry was bound and plainly when there is none to count against.
		void PushCallable(lua_State* state, std::string_view module, std::string_view name, ScriptFunction function, ScriptApiKind kind)
		{
			if (g_BoundRegistry == nullptr)
			{
				lua_pushcfunction(state, function);
				return;
			}
			// FindID asserts that Describe ran, which is the rule of section 9.5.1:
			// nothing is installed that was not described.
			const std::uint32_t id = g_BoundRegistry->FindID(module, name, kind);
			ScriptPushFunction(state, function, id, *g_BoundRegistry);
		}

		// Section 9.5.3 step 5 counts a hit against the entry DescribeType writes
		// from the same table, so a component read, a constant and a construction are
		// all counted the way a method call is. A session bound without a registry --
		// the schema scratch state -- counts nothing.
		void HitAccess(std::string_view module, std::string_view name, ScriptApiKind kind)
		{
			if (g_BoundRegistry == nullptr) return;
			g_BoundRegistry->Hit(g_BoundRegistry->FindID(module, name, kind));
		}

		// __index and __newindex for every type: the self is a userdata of that
		// type and the key one of its component names or one of its methods.
		int IndexField(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);
			const char* data = static_cast<const char*>(lua_touserdata(state, 1));
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				if (info->Components[component] != key) continue;
				HitAccess(info->Name, key, ScriptApiKind::PropertyRead);
				lua_pushnumber(state, static_cast<double>(*reinterpret_cast<const float*>(data + info->Offsets[component])));
				return 1;
			}
			for (const Member& method : info->Methods)
			{
				if (method.Name != key) continue;
				PushCallable(state, info->Name, method.Name, method.Function, ScriptApiKind::Method);
				return 1;
			}
			lua_pushnil(state);
			return 1;
		}

		int NewIndexField(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);
			char* data = static_cast<char*>(lua_touserdata(state, 1));
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				if (info->Components[component] != key) continue;
				HitAccess(info->Name, key, ScriptApiKind::PropertyWrite);
				*reinterpret_cast<float*>(data + info->Offsets[component]) = static_cast<float>(luaL_checknumber(state, 3));
				return 0;
			}
			const std::string unknown{ key };
			return luaL_error(state, "%s has no field '%s'", info->Name.data(), unknown.c_str());
		}

		int ToTextMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			const char* data = static_cast<const char*>(lua_touserdata(state, 1));
			// Section 9.6.2: `Vec3(x, y, z)` with each component in {:.4g}.
			std::string text = std::string(info->Name) + "(";
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				if (component > 0) text += ", ";
				char buffer[32];
				// -0 and 0 are the same number, and printing "-0" out of a rotation
				// a script just built reads as though the sign of an axis were
				// meaningful. Adding zero normalises it without touching anything
				// else.
				const float raw = *reinterpret_cast<const float*>(data + info->Offsets[component]);
				const double value = static_cast<double>(raw) + 0.0;
				const int written = std::snprintf(buffer, sizeof(buffer), "%.4g", value);
				text.append(buffer, static_cast<std::size_t>(written > 0 ? written : 0));
			}
			text += ")";
			lua_pushstring(state, text.c_str());
			return 1;
		}

		// The __index of a type table: a constant, a fresh value every time. The
		// type is the closure's upvalue, so one function serves all five.
		int IndexConstant(lua_State* state)
		{
			const auto typeIndex = static_cast<std::size_t>(static_cast<std::uint64_t>(lua_tointeger(state, lua_upvalueindex(1))));
			if (typeIndex >= ValueTypes.size()) return 0;
			const ValueTypeInfo& info = TypeAt(typeIndex);
			const std::string_view key = luaL_checkstring(state, 2);
			for (const Constant& constant : info.Constants)
			{
				if (constant.Name != key) continue;
				HitAccess(info.Name, key, ScriptApiKind::Constant);
				PushComponents(state, info, std::span<const float>{ constant.Components.data(), info.Components.size() });
				return 1;
			}
			lua_pushnil(state);
			return 1;
		}

		// The constructor of one type. Argument 1 is the type's own table, because
		// a table is called through its __call metamethod with itself as the first
		// argument. A single argument of the same type is the copy constructor of
		// section 9.6.2, and no argument is the zero vector.
		int ConstructValue(lua_State* state, std::size_t typeIndex)
		{
			HitAccess(TypeAt(typeIndex).Name, TypeAt(typeIndex).Name, ScriptApiKind::Function);
			const ValueTypeInfo& info = TypeAt(typeIndex);
			if (lua_gettop(state) == 2 && TypeOf(state, 2) != nullptr && TypeOf(state, 2)->Name == info.Name)
			{
				std::array<float, 4> components{};
				ReadComponents(state, 2, info, std::span<float>{ components.data(), 4 });
				PushComponents(state, info, std::span<const float>{ components.data(), info.Components.size() });
				return 1;
			}
			// The argument count is taken before the result is pushed: the new
			// userdata lands on top, and an absolute index past it would read the
			// value being constructed as one of its own arguments.
			const int given = lua_gettop(state);
			PushComponents(state, info, std::span<const float>{});
			char* data = static_cast<char*>(lua_touserdata(state, -1));
			for (std::size_t component = 0; component < info.Components.size(); ++component)
			{
				const int argument = static_cast<int>(component) + 2;
				if (argument > given) break;
				*reinterpret_cast<float*>(data + info.Offsets[component]) = static_cast<float>(luaL_checknumber(state, argument));
			}
			return 1;
		}

		int NewVec2(lua_State* state)
		{
			return ConstructValue(state, Vec2Index);
		}
		int NewVec3(lua_State* state)
		{
			return ConstructValue(state, Vec3Index);
		}
		int NewVec4(lua_State* state)
		{
			return ConstructValue(state, Vec4Index);
		}
		int NewColor(lua_State* state)
		{
			return ConstructValue(state, ColorIndex);
		}
		int NewQuat(lua_State* state)
		{
			return ConstructValue(state, QuaternionIndex);
		}

		// ---- the operators every vector type shares ----

		// `+`, `-`, `*` and `/` are component-wise, and `*` and `/` also take a
		// scalar. The type is taken from the left operand, so a mixed expression is
		// an error rather than a silent coercion.
		enum class ComponentOp : std::uint8_t
		{
			Add,
			Subtract,
			Multiply,
			Divide,
		};

		int Componentwise(lua_State* state, ComponentOp op)
		{
			// `2 * Vec3(1, 2, 3)` is as legal as `Vec3(1, 2, 3) * 2`, so a number on
			// the left swaps the operands rather than failing.
			const bool scalarOnLeft = lua_isnumber(state, 1);
			const ValueTypeInfo* left = TypeOf(state, scalarOnLeft ? 2 : 1);
			if (left == nullptr) return 0;
			const int vectorIndex = scalarOnLeft ? 2 : 1;
			const int scalarIndex = scalarOnLeft ? 1 : 2;
			std::array<float, 4> a{};
			std::array<float, 4> b{};
			if (!ReadComponents(state, vectorIndex, *left, std::span<float>{ a.data(), 4 })) return 0;
			const std::size_t count = left->Components.size();

			// A scalar operand scales; anything that is neither this type nor a
			// number is an error, because `Vec3 + 1` reads as a bug and not as a
			// convention.
			const bool scalar = lua_isnumber(state, scalarIndex);
			if (!scalar && !ReadComponents(state, scalarIndex, *left, std::span<float>{ b.data(), 4 }))
			{
				return luaL_error(state, "%s: expects a %s or a number, got %s", left->Name.data(), left->Name.data(),
					lua_typename(state, lua_type(state, scalarIndex)));
			}
			const double factor = lua_tonumber(state, scalarIndex);

			std::array<float, 4> result = a;
			for (std::size_t component = 0; component < count; ++component)
			{
				const double leftValue = static_cast<double>(a[component]);
				const double rightValue = scalar ? factor : static_cast<double>(b[component]);
				switch (op)
				{
					case ComponentOp::Add:
						result[component] = static_cast<float>(leftValue + rightValue);
						break;
					case ComponentOp::Subtract:
						result[component] = static_cast<float>(leftValue - rightValue);
						break;
					case ComponentOp::Multiply:
						result[component] = static_cast<float>(leftValue * rightValue);
						break;
					case ComponentOp::Divide:
						// Division by zero yields +/-Inf rather than raising (9.6.2).
						result[component] = static_cast<float>(leftValue / rightValue);
						break;
				}
			}
			PushComponents(state, *left, std::span<const float>{ result.data(), count });
			return 1;
		}

		int AddMethod(lua_State* state)
		{
			return Componentwise(state, ComponentOp::Add);
		}
		int SubtractMethod(lua_State* state)
		{
			return Componentwise(state, ComponentOp::Subtract);
		}
		int MultiplyMethod(lua_State* state)
		{
			return Componentwise(state, ComponentOp::Multiply);
		}
		int DivideMethod(lua_State* state)
		{
			return Componentwise(state, ComponentOp::Divide);
		}

		int UnaryMinusMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> components{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ components.data(), 4 })) return 0;
			for (float& component : components)
				component = -component;
			PushComponents(state, *info, std::span<const float>{ components.data(), info->Components.size() });
			return 1;
		}

		// `==` is exact component equality (9.6.2), and two different types are
		// never equal -- a Quat and the Vec4 that would hold the same numbers are
		// different things.
		int EqualMethod(lua_State* state)
		{
			const ValueTypeInfo* left = TypeOf(state, 1);
			const ValueTypeInfo* right = TypeOf(state, 2);
			if (left == nullptr || right == nullptr || left->Name != right->Name)
			{
				lua_pushboolean(state, 0);
				return 1;
			}
			std::array<float, 4> a{};
			std::array<float, 4> b{};
			const bool equal = ReadComponents(state, 1, *left, std::span<float>{ a.data(), 4 }) &&
				ReadComponents(state, 2, *left, std::span<float>{ b.data(), 4 });
			if (!equal)
			{
				lua_pushboolean(state, 0);
				return 1;
			}
			bool same = true;
			for (std::size_t component = 0; component < left->Components.size(); ++component)
			{
				same = same && a[component] == b[component];
			}
			lua_pushboolean(state, same ? 1 : 0);
			return 1;
		}

		// ---- the methods every vector type shares ----

		double SquaredLength(std::span<const float> components)
		{
			double squared = 0.0;
			for (const float component : components)
				squared += static_cast<double>(component) * static_cast<double>(component);
			return squared;
		}

		int LengthMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> components{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ components.data(), 4 })) return 0;
			lua_pushnumber(state, std::sqrt(SquaredLength(std::span<const float>{ components.data(), info->Components.size() })));
			return 1;
		}

		int LengthSquaredMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> components{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ components.data(), 4 })) return 0;
			lua_pushnumber(state, SquaredLength(std::span<const float>{ components.data(), info->Components.size() }));
			return 1;
		}

		int NormalizedMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> components{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ components.data(), 4 })) return 0;
			const double length = std::sqrt(SquaredLength(std::span<const float>{ components.data(), info->Components.size() }));
			// A zero vector has no direction. Section 9.6.2 returns a zero vector
			// rather than raising, because normalising a scale a script never meant
			// to zero is a normal thing to write.
			if (length > 0.0)
			{
				for (float& component : components)
					component = static_cast<float>(static_cast<double>(component) / length);
			}
			PushComponents(state, *info, std::span<const float>{ components.data(), info->Components.size() });
			return 1;
		}

		int DotMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> a{};
			std::array<float, 4> b{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ a.data(), 4 })) return 0;
			if (!ReadComponents(state, 2, *info, std::span<float>{ b.data(), 4 }))
			{
				return luaL_error(
					state, "%s:Dot: expects a %s, got %s", info->Name.data(), info->Name.data(), lua_typename(state, lua_type(state, 2)));
			}
			double sum = 0.0;
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				sum += static_cast<double>(a[component]) * static_cast<double>(b[component]);
			}
			lua_pushnumber(state, sum);
			return 1;
		}

		int CrossMethod(lua_State* state)
		{
			const ValueTypeInfo& info = TypeAt(Vec3Index);
			std::array<float, 4> a{};
			std::array<float, 4> b{};
			if (!ReadComponents(state, 1, info, std::span<float>{ a.data(), 3 }) ||
				!ReadComponents(state, 2, info, std::span<float>{ b.data(), 3 }))
			{
				return luaL_error(state, "Vec3:Cross: expects two Vec3, got %s and %s", lua_typename(state, lua_type(state, 1)),
					lua_typename(state, lua_type(state, 2)));
			}
			// Right-handed (9.6.2).
			const std::array<float, 4> result = {
				{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 0.0f }
			};
			PushComponents(state, info, std::span<const float>{ result.data(), 3 });
			return 1;
		}

		int CloneMethod(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> components{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ components.data(), 4 })) return 0;
			PushComponents(state, *info, std::span<const float>{ components.data(), info->Components.size() });
			return 1;
		}

		int DistanceStatic(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> a{};
			std::array<float, 4> b{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ a.data(), 4 }) ||
				!ReadComponents(state, 2, *info, std::span<float>{ b.data(), 4 }))
			{
				return luaL_error(state, "%s.Distance: expects two %s", info->Name.data(), info->Name.data());
			}
			double squared = 0.0;
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				const double difference = static_cast<double>(b[component]) - static_cast<double>(a[component]);
				squared += difference * difference;
			}
			lua_pushnumber(state, std::sqrt(squared));
			return 1;
		}

		int LerpStatic(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			std::array<float, 4> a{};
			std::array<float, 4> b{};
			if (!ReadComponents(state, 1, *info, std::span<float>{ a.data(), 4 }) ||
				!ReadComponents(state, 2, *info, std::span<float>{ b.data(), 4 }))
			{
				return luaL_error(state, "%s.Lerp: expects two %s and a number", info->Name.data(), info->Name.data());
			}
			// t is clamped to [0, 1] (9.6.2).
			const double t = std::clamp(lua_tonumber(state, 3), 0.0, 1.0);
			std::array<float, 4> result{};
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				const double from = static_cast<double>(a[component]);
				const double to = static_cast<double>(b[component]);
				result[component] = static_cast<float>(from + (to - from) * t);
			}
			PushComponents(state, *info, std::span<const float>{ result.data(), info->Components.size() });
			return 1;
		}

		// sRGB to linear, the standard curve. Color.FromHex is the one place a
		// script writes a colour the way a texture stores it (9.6.2).
		float SrgbToLinear(float value)
		{
			if (value <= 0.04045f) return value / 12.92f;
			return static_cast<float>(std::pow((static_cast<double>(value) + 0.055) / 1.055, 2.4));
		}

		int FromHexStatic(lua_State* state)
		{
			const ValueTypeInfo& info = TypeAt(ColorIndex);
			const std::string_view hex = luaL_checkstring(state, 1);
			auto malformed = [state, &hex] {
				return luaL_error(state, "Color.FromHex: '%.*s' is not '#RRGGBB' or '#RRGGBBAA'", static_cast<int>(hex.size()), hex.data());
			};
			if (hex.size() != 7 && hex.size() != 9) return malformed();
			if (hex.front() != '#') return malformed();

			std::array<float, 4> components{};
			for (std::size_t channel = 0; channel < 3; ++channel)
			{
				const char text[3] = { hex[1 + channel * 2], hex[2 + channel * 2], '\0' };
				char* end = nullptr;
				const long value = std::strtol(text, &end, 16);
				if (end != text + 2) return malformed();
				// The first three channels are sRGB and become linear.
				components[channel] = SrgbToLinear(static_cast<float>(value) / 255.0f);
			}
			if (hex.size() == 9)
			{
				const char text[3] = { hex[7], hex[8], '\0' };
				char* end = nullptr;
				const long value = std::strtol(text, &end, 16);
				if (end != text + 2) return malformed();
				// Alpha is not a colour and stays linear as it is.
				components[3] = static_cast<float>(value) / 255.0f;
			}
			// Only the channels the hex named are written. "#RRGGBB" carries no
			// alpha, and a colour with no alpha is opaque rather than invisible.
			const std::size_t channels = hex.size() == 9 ? 4 : 3;
			PushComponents(state, info, std::span<const float>{ components.data(), channels });
			return 1;
		}

		// ---- Quat ----
		//
		// Every rotation here is (x, y, z, w), right-handed, rotating a vector as
		// q * v. ScriptProperties.cpp makes the same point about the ordering.

		struct QuatValue4
		{
			float X = 0.0f;
			float Y = 0.0f;
			float Z = 0.0f;
			float W = 1.0f;
		};

		bool ReadQuat(lua_State* state, int index, QuatValue4& out)
		{
			const ValueTypeInfo& info = TypeAt(QuaternionIndex);
			std::array<float, 4> components{};
			if (!ReadComponents(state, index, info, std::span<float>{ components.data(), 4 })) return false;
			out.X = components[0];
			out.Y = components[1];
			out.Z = components[2];
			out.W = components[3];
			return true;
		}

		void PushQuat(lua_State* state, const QuatValue4& value)
		{
			const ValueTypeInfo& info = TypeAt(QuaternionIndex);
			const std::array<float, 4> components{
				{ value.X, value.Y, value.Z, value.W }
			};
			PushComponents(state, info, std::span<const float>{ components.data(), 4 });
		}

		QuatValue4 QuatProduct(const QuatValue4& left, const QuatValue4& right)
		{
			const double lx = left.X;
			const double ly = left.Y;
			const double lz = left.Z;
			const double lw = left.W;
			const double rx = right.X;
			const double ry = right.Y;
			const double rz = right.Z;
			const double rw = right.W;
			return QuatValue4{ .X = static_cast<float>(lw * rx + lx * rw + ly * rz - lz * ry),
				.Y = static_cast<float>(lw * ry - lx * rz + ly * rw + lz * rx),
				.Z = static_cast<float>(lw * rz + lx * ry - ly * rx + lz * rw),
				.W = static_cast<float>(lw * rw - lx * rx - ly * ry - lz * rz) };
		}

		// The axis is normalised here, so AngleAxis and Euler share it.
		QuatValue4 QuatFromAngleAxis(float degrees, float x, float y, float z)
		{
			const double length = std::sqrt(static_cast<double>(x) * x + static_cast<double>(y) * y + static_cast<double>(z) * z);
			const double halfAngle = static_cast<double>(degrees) * Deg2Rad * 0.5;
			const double scale = std::sin(halfAngle) / length;
			return QuatValue4{ .X = static_cast<float>(x * scale),
				.Y = static_cast<float>(y * scale),
				.Z = static_cast<float>(z * scale),
				.W = static_cast<float>(std::cos(halfAngle)) };
		}

		int QuatMultiplyMethod(lua_State* state)
		{
			QuatValue4 left{};
			if (!ReadQuat(state, 1, left)) return 0;

			// q * r composes the two rotations; q * v rotates a vector (9.6.2).
			QuatValue4 right{};
			if (ReadQuat(state, 2, right))
			{
				PushQuat(state, QuatProduct(left, right));
				return 1;
			}

			const ValueTypeInfo& vector = TypeAt(Vec3Index);
			std::array<float, 4> components{};
			if (!ReadComponents(state, 2, vector, std::span<float>{ components.data(), 3 }))
			{
				return luaL_error(state, "Quat: expects a Quat or a Vec3, got %s", lua_typename(state, lua_type(state, 2)));
			}
			// v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v), written out.
			const double vx = components[0];
			const double vy = components[1];
			const double vz = components[2];
			const double ax = left.X;
			const double ay = left.Y;
			const double az = left.Z;
			const double aw = left.W;
			const double tx = ay * vz - az * vy + aw * vx;
			const double ty = az * vx - ax * vz + aw * vy;
			const double tz = ax * vy - ay * vx + aw * vz;
			const std::array<float, 4> result = {
				{ static_cast<float>(vx + 2.0 * (ay * tz - az * ty)), static_cast<float>(vy + 2.0 * (az * tx - ax * tz)),
                 static_cast<float>(vz + 2.0 * (ax * ty - ay * tx)), 0.0f }
			};
			PushComponents(state, vector, std::span<const float>{ result.data(), 3 });
			return 1;
		}

		int QuatEqualMethod(lua_State* state)
		{
			QuatValue4 left{};
			QuatValue4 right{};
			if (!ReadQuat(state, 1, left) || !ReadQuat(state, 2, right))
			{
				lua_pushboolean(state, 0);
				return 1;
			}
			const bool equal = left.X == right.X && left.Y == right.Y && left.Z == right.Z && left.W == right.W;
			lua_pushboolean(state, equal ? 1 : 0);
			return 1;
		}

		int InverseMethod(lua_State* state)
		{
			QuatValue4 value{};
			if (!ReadQuat(state, 1, value)) return 0;
			const double squared = SquaredLength(std::span<const float>{ &value.X, 4 });
			if (squared <= 0.0)
			{
				return luaL_error(state, "Quat:Inverse: the quaternion has no inverse");
			}
			const double scale = 1.0 / squared;
			PushQuat(state,
				QuatValue4{ .X = static_cast<float>(-static_cast<double>(value.X) * scale),
					.Y = static_cast<float>(-static_cast<double>(value.Y) * scale),
					.Z = static_cast<float>(-static_cast<double>(value.Z) * scale),
					.W = static_cast<float>(static_cast<double>(value.W) * scale) });
			return 1;
		}

		int ToEulerMethod(lua_State* state)
		{
			QuatValue4 value{};
			if (!ReadQuat(state, 1, value)) return 0;
			const ValueTypeInfo& vector = TypeAt(Vec3Index);

			// Reads back the matrix of Euler(yaw, Y) * Euler(pitch, X) *
			// Euler(roll, Z), the convention of 05 section 5.3.1.
			const double x = value.X;
			const double y = value.Y;
			const double z = value.Z;
			const double w = value.W;
			const double m10 = 2.0 * (x * y + z * w);
			const double m11 = 1.0 - 2.0 * (x * x + z * z);
			const double m12 = 2.0 * (y * z - x * w);
			const double m02 = 2.0 * (x * z + y * w);
			const double m22 = 1.0 - 2.0 * (x * x + y * y);

			// asin keeps the pitch inside [-90, 90]; atan2 keeps yaw and roll
			// inside (-180, 180], which is what 9.6.2 asks for.
			const double pitch = std::asin(std::clamp(-m12, -1.0, 1.0));
			const double yaw = std::atan2(m02, m22);
			const double roll = std::atan2(m10, m11);
			const std::array<float, 4> result = {
				{ static_cast<float>(pitch * Rad2Deg), static_cast<float>(yaw * Rad2Deg), static_cast<float>(roll * Rad2Deg), 0.0f }
			};
			PushComponents(state, vector, std::span<const float>{ result.data(), 3 });
			return 1;
		}

		int QuatEulerStatic(lua_State* state)
		{
			const double pitch = lua_tonumber(state, 1);
			const double yaw = lua_tonumber(state, 2);
			const double roll = lua_tonumber(state, 3);
			// q = AngleAxis(yaw, +Y) * AngleAxis(pitch, +X) * AngleAxis(roll, +Z):
			// roll applies first and yaw last (9.6.2), which is the order a
			// quaternion product builds in. The three numbers are degrees, and
			// QuatFromAngleAxis converts.
			const QuatValue4 result = QuatProduct(QuatProduct(QuatFromAngleAxis(static_cast<float>(yaw), 0.0f, 1.0f, 0.0f),
													  QuatFromAngleAxis(static_cast<float>(pitch), 1.0f, 0.0f, 0.0f)),
				QuatFromAngleAxis(static_cast<float>(roll), 0.0f, 0.0f, 1.0f));
			PushQuat(state, result);
			return 1;
		}

		int QuatAngleAxisStatic(lua_State* state)
		{
			const double degrees = luaL_checknumber(state, 1);
			const ValueTypeInfo& vector = TypeAt(Vec3Index);
			std::array<float, 4> axis{};
			if (!ReadComponents(state, 2, vector, std::span<float>{ axis.data(), 3 }))
			{
				return luaL_error(state, "Quat.AngleAxis: expects a number and a Vec3");
			}
			const double length = std::sqrt(
				static_cast<double>(axis[0]) * axis[0] + static_cast<double>(axis[1]) * axis[1] + static_cast<double>(axis[2]) * axis[2]);
			if (length <= 0.0)
			{
				return luaL_error(state, "Quat.AngleAxis: the axis is zero");
			}
			PushQuat(state,
				QuatFromAngleAxis(static_cast<float>(degrees), static_cast<float>(axis[0] / length), static_cast<float>(axis[1] / length),
					static_cast<float>(axis[2] / length)));
			return 1;
		}

		int QuatLookRotationStatic(lua_State* state)
		{
			const ValueTypeInfo& vector = TypeAt(Vec3Index);
			std::array<float, 4> forward{};
			if (!ReadComponents(state, 1, vector, std::span<float>{ forward.data(), 3 }))
			{
				return luaL_error(state, "Quat.LookRotation: expects a Vec3");
			}
			const double forwardLength = std::sqrt(static_cast<double>(forward[0]) * forward[0] +
				static_cast<double>(forward[1]) * forward[1] + static_cast<double>(forward[2]) * forward[2]);
			if (forwardLength <= 0.0)
			{
				return luaL_error(state, "Quat.LookRotation: the forward direction is zero");
			}

			std::array<float, 3> up{
				{ 0.0f, 1.0f, 0.0f }
			};
			if (lua_gettop(state) >= 2)
			{
				std::array<float, 4> given{};
				if (!ReadComponents(state, 2, vector, std::span<float>{ given.data(), 3 }))
				{
					return luaL_error(state, "Quat.LookRotation: expects a Vec3 and a Vec3");
				}
				up = {
					{ given[0], given[1], given[2] }
				};
			}

			// An entity's forward is its -Z, so the basis's Z axis is -forward.
			const std::array<float, 3> zAxis{
				{ static_cast<float>(-static_cast<double>(forward[0]) / forwardLength),
                 static_cast<float>(-static_cast<double>(forward[1]) / forwardLength),
                 static_cast<float>(-static_cast<double>(forward[2]) / forwardLength) }
			};
			// A forward parallel to up has no right vector; section 9.6.2 falls
			// back to Vec3.Back.
			const double parallel = zAxis[0] * up[0] + zAxis[1] * up[1] + zAxis[2] * up[2];
			if (std::fabs(parallel) > 1.0 - 1e-6)
			{
				up = {
					{ 0.0f, 0.0f, 1.0f }
				};
			}
			// xAxis = normalize(cross(up, zAxis)); yAxis = cross(zAxis, xAxis).
			std::array<float, 3> xAxis{
				{ up[1] * zAxis[2] - up[2] * zAxis[1], up[2] * zAxis[0] - up[0] * zAxis[2], up[0] * zAxis[1] - up[1] * zAxis[0] }
			};
			const double xLength = std::sqrt(static_cast<double>(xAxis[0]) * xAxis[0] + static_cast<double>(xAxis[1]) * xAxis[1] +
				static_cast<double>(xAxis[2]) * xAxis[2]);
			if (xLength <= 0.0)
			{
				return luaL_error(state, "Quat.LookRotation: the forward direction is parallel to up");
			}
			xAxis[0] = static_cast<float>(xAxis[0] / xLength);
			xAxis[1] = static_cast<float>(xAxis[1] / xLength);
			xAxis[2] = static_cast<float>(xAxis[2] / xLength);
			const std::array<float, 3> yAxis{
				{ zAxis[1] * xAxis[2] - zAxis[2] * xAxis[1], zAxis[2] * xAxis[0] - zAxis[0] * xAxis[2],
                 zAxis[0] * xAxis[1] - zAxis[1] * xAxis[0] }
			};

			// The matrix whose columns are the three axes, then the usual
			// trace-based conversion back to a quaternion.
			const double m00 = xAxis[0];
			const double m01 = yAxis[0];
			const double m02 = zAxis[0];
			const double m10 = xAxis[1];
			const double m11 = yAxis[1];
			const double m12 = zAxis[1];
			const double m20 = xAxis[2];
			const double m21 = yAxis[2];
			const double m22 = zAxis[2];
			const double trace = m00 + m11 + m22;
			QuatValue4 result{};
			if (trace > 0.0)
			{
				const double s = std::sqrt(trace + 1.0) * 2.0;
				result.W = static_cast<float>(0.25 * s);
				result.X = static_cast<float>((m21 - m12) / s);
				result.Y = static_cast<float>((m02 - m20) / s);
				result.Z = static_cast<float>((m10 - m01) / s);
			}
			else if (m00 > m11 && m00 > m22)
			{
				const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
				result.W = static_cast<float>((m21 - m12) / s);
				result.X = static_cast<float>(0.25 * s);
				result.Y = static_cast<float>((m01 + m10) / s);
				result.Z = static_cast<float>((m02 + m20) / s);
			}
			else if (m11 > m22)
			{
				const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
				result.W = static_cast<float>((m02 - m20) / s);
				result.X = static_cast<float>((m01 + m10) / s);
				result.Y = static_cast<float>(0.25 * s);
				result.Z = static_cast<float>((m12 + m21) / s);
			}
			else
			{
				const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
				result.W = static_cast<float>((m10 - m01) / s);
				result.X = static_cast<float>((m02 + m20) / s);
				result.Y = static_cast<float>((m12 + m21) / s);
				result.Z = static_cast<float>(0.25 * s);
			}
			PushQuat(state, result);
			return 1;
		}

		int QuatSlerpStatic(lua_State* state)
		{
			QuatValue4 left{};
			QuatValue4 right{};
			if (!ReadQuat(state, 1, left) || !ReadQuat(state, 2, right))
			{
				return luaL_error(state, "Quat.Slerp: expects two Quat and a number");
			}
			const double t = std::clamp(lua_tonumber(state, 3), 0.0, 1.0);

			double ax = left.X;
			double ay = left.Y;
			double az = left.Z;
			double aw = left.W;
			double bx = right.X;
			double by = right.Y;
			double bz = right.Z;
			double bw = right.W;
			// The shortest path. A quaternion and its negation are the same
			// rotation, and turning the long way round is visible in game.
			double dot = ax * bx + ay * by + az * bz + aw * bw;
			if (dot < 0.0)
			{
				bx = -bx;
				by = -by;
				bz = -bz;
				bw = -bw;
				dot = -dot;
			}

			QuatValue4 result{};
			if (dot > 0.9995)
			{
				// Nearly parallel, where the slerp formula is 0/0: blend instead,
				// which is what the limit is.
				result.X = static_cast<float>(ax + (bx - ax) * t);
				result.Y = static_cast<float>(ay + (by - ay) * t);
				result.Z = static_cast<float>(az + (bz - az) * t);
				result.W = static_cast<float>(aw + (bw - aw) * t);
			}
			else
			{
				const double theta = std::acos(std::clamp(dot, -1.0, 1.0));
				const double sinTheta = std::sin(theta);
				const double scaleA = std::sin((1.0 - t) * theta) / sinTheta;
				const double scaleB = std::sin(t * theta) / sinTheta;
				result.X = static_cast<float>(ax * scaleA + bx * scaleB);
				result.Y = static_cast<float>(ay * scaleA + by * scaleB);
				result.Z = static_cast<float>(az * scaleA + bz * scaleB);
				result.W = static_cast<float>(aw * scaleA + bw * scaleB);
			}
			// The blend of two unit quaternions is not quite unit; normalising keeps
			// a rotation a rotation.
			const std::array<float, 4> components{
				{ result.X, result.Y, result.Z, result.W }
			};
			const double length = std::sqrt(SquaredLength(std::span<const float>{ components.data(), 4 }));
			if (length <= 0.0)
			{
				PushQuat(state, QuatValue4{});
				return 1;
			}
			PushQuat(state,
				QuatValue4{ .X = static_cast<float>(result.X / length),
					.Y = static_cast<float>(result.Y / length),
					.Z = static_cast<float>(result.Z / length),
					.W = static_cast<float>(result.W / length) });
			return 1;
		}

		// One global per type: callable like the constructor (`Vec3(0, 1, 0)`),
		// holding the type's statics (`Vec3.Lerp`) and its constants
		// (`Quat.Identity`). A table rather than a function, because a table can be
		// both -- __call makes it callable and __index serves the constants.
		void RegisterType(lua_State* state, std::size_t typeIndex, lua_CFunction constructor)
		{
			const ValueTypeInfo& info = TypeAt(typeIndex);
			lua_createtable(state, 0, 2);

			// The statics are plain fields, so they take precedence over the
			// __index below, which only ever sees a name the table does not have.
			for (const Member& member : info.Statics)
			{
				PushCallable(state, info.Name, member.Name, member.Function, ScriptApiKind::Function);
				const std::string name{ member.Name };
				lua_setfield(state, -2, name.c_str());
			}

			// The type table's own metatable: __call makes `Vec3(0, 1, 0)` work and
			// __index hands out a fresh constant for every access.
			lua_newtable(state);
			lua_pushcfunction(state, constructor);
			lua_setfield(state, -2, "__call");
			// The type index is the closure's upvalue, so one IndexConstant serves
			// all five types.
			lua_pushinteger(state, static_cast<std::int64_t>(typeIndex));
			lua_pushcclosure(state, &IndexConstant, 1);
			lua_setfield(state, -2, "__index");
			lua_setmetatable(state, -2);

			lua_setglobal(state, info.Name.data());
		}

		// Creates one metatable per type, shared by every value of it.
		void RegisterMetatables(lua_State* state)
		{
			for (const ValueTypeInfo& info : ValueTypes)
			{
				if (luaL_newmetatable(state, info.MetatableName) == 0) continue; // bound already
				lua_pushstring(state, info.Name.data());
				lua_setfield(state, -2, "__name");
				lua_pushcfunction(state, &IndexField);
				lua_setfield(state, -2, "__index");
				lua_pushcfunction(state, &NewIndexField);
				lua_setfield(state, -2, "__newindex");
				for (const Metamethod& metamethod : info.Metamethods)
				{
					const std::string name{ metamethod.Name };
					lua_pushcfunction(state, metamethod.Function);
					lua_setfield(state, -2, name.c_str());
				}
				lua_pop(state, 1);
			}
		}

		// Joins pieces into one string. `a + "." + b` builds a temporary for every
		// `+`, which is what a reference generator run over a hundred entries would
		// do; one pass to size and one to fill is the whole of the difference.
		std::string Joined(std::initializer_list<std::string_view> parts)
		{
			std::size_t size = 0;
			for (const std::string_view part : parts)
				size += part.size();
			std::string text;
			text.reserve(size);
			for (const std::string_view part : parts)
				text.append(part);
			return text;
		}

		// Describes one type's constructor, fields, methods, statics and constants.
		// Every callable a Bind installs has an entry here first, which is the rule
		// of section 9.5.1: nothing reaches a script that the reference does not
		// know about. The operators are the exception, and the note at section 9.5.1
		// says why: `ScriptApiKind` has no kind for `+`.
		void DescribeType(ScriptApiRegistry& registry, std::size_t typeIndex)
		{
			const ValueTypeInfo& info = TypeAt(typeIndex);
			const std::string type{ info.Name };

			auto describe = [&registry, &type](std::string_view name, ScriptApiKind kind, std::string_view signature,
								std::string_view description, std::string_view example)
			{
				ScriptApiEntry entry;
				entry.Module = type;
				entry.Name = std::string(name);
				entry.Kind = kind;
				entry.Signature = std::string(signature);
				entry.Description = std::string(description);
				entry.Example = std::string(example);
				registry.Register(std::move(entry));
			};

			const std::string numbers(info.Components.size(), 'n');
			describe(info.Name, ScriptApiKind::Function,
				Joined({ type, "(", numbers, "), ", type, "(", type, "), ", type, "() -> ", type }),
				Joined({ "Constructs a ", type, ". With no argument every component takes its default",
					type == "Color" ? " -- white" : " -- zero", "; with one argument of the same type it copies that value.",
					" Crossing the C++ boundary copies, so the result never aliases its operand." }),
				Joined({ "local a = ", type, "(1, 2, 3)\nlocal b = ", type, "(a)" }));

			for (const std::string_view component : info.Components)
			{
				const std::string name{ component };
				describe(name, ScriptApiKind::PropertyRead, Joined({ type, ".", name, " -> number" }),
					Joined({ "One component of the ", type, ", printed in {:.4g} form.",
						" Reading it copies the value out, so writing to the result changes nothing in the scene." }),
					Joined({ "local x = v.", name }));
				describe(name, ScriptApiKind::PropertyWrite, Joined({ type, ".", name, " = number" }),
					"Writes one component of a value a script holds. It cannot write through a field: "
					"`e.Transform.Translation.x = 5` modifies the copy the read returned, and the transform is unchanged.",
					Joined({ "v.", name, " = 1" }));
			}

			for (const Member& method : info.Methods)
			{
				describe(method.Name, ScriptApiKind::Method, method.Signature, method.Description, method.Example);
			}
			for (const Member& member : info.Statics)
			{
				describe(member.Name, ScriptApiKind::Function, member.Signature, member.Description, member.Example);
			}
			for (const Constant& constant : info.Constants)
			{
				describe(constant.Name, ScriptApiKind::Constant, Joined({ type, ".", constant.Name, " -> ", type }), constant.Description,
					constant.Example);
			}
		}

	} // namespace

	// The public entry point of PushComponents: a caller that has a name and
	// some floats rather than a type description.
	void PushScriptValue(lua_State* state, std::string_view name, std::span<const float> components)
	{
		const ValueTypeInfo* const info = FindType(name);
		BS_CORE_ASSERT(info != nullptr, "PushScriptValue: no value type named '{}'", name);
		PushComponents(state, *info, components);
	}

	void DescribeScriptValueTypes(ScriptApiRegistry& registry)
	{
		for (std::size_t index = 0; index < ValueTypes.size(); ++index)
		{
			DescribeType(registry, index);
		}
	}

	void BindScriptValueTypes(lua_State* state, const ScriptApiRegistry* registry)
	{
		g_BoundRegistry = registry;
		RegisterMetatables(state);
		RegisterType(state, Vec2Index, &NewVec2);
		RegisterType(state, Vec3Index, &NewVec3);
		RegisterType(state, Vec4Index, &NewVec4);
		RegisterType(state, ColorIndex, &NewColor);
		RegisterType(state, QuaternionIndex, &NewQuat);
	}

	bool ReadScriptValue(lua_State* state, int index, std::string& name, std::vector<float>& components)
	{
		const ValueTypeInfo* info = TypeOf(state, index);
		if (info == nullptr) return false;
		const char* data = static_cast<const char*>(lua_touserdata(state, index));
		if (data == nullptr) return false;

		name = info->Name;
		components.clear();
		components.reserve(info->Components.size());
		for (std::size_t component = 0; component < info->Components.size(); ++component)
		{
			components.push_back(*reinterpret_cast<const float*>(data + info->Offsets[component]));
		}
		return true;
	}
} // namespace Basalt::Scripting
