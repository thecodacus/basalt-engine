// The `Debug` module, docs/design/09-Scripting.md section 9.6.17.

#include "ScriptDebug.h"

#include "Basalt/Renderer/DebugRenderer.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		const ScriptApiRegistry* g_Registry = nullptr;

		struct FunctionInfo
		{
			std::string_view Name;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// Section 9.6.17's default colour: white.
		const glm::vec4 DefaultColour = glm::vec4(1.0F, 1.0F, 1.0F, 1.0F);

		// Raises "Debug.<method>: <reason>". ScriptRaise is [[noreturn]], so a
		// function that raises must not return a value the caller can use.
		[[noreturn]] void Raise(lua_State* state, std::string_view method, const std::string& reason)
		{
			ScriptRaise(state, "Debug.%.*s: %s", static_cast<int>(method.size()), method.data(), reason.c_str());
		}

		std::string TypeName(lua_State* state, int index)
		{
			return ScriptTypeName(state, index);
		}

		glm::vec3 ReadVec3(lua_State* state, int index, std::string_view method)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Vec3" || components.size() != 3)
				Raise(state, method, "expects a Vec3, got " + TypeName(state, index));
			return glm::vec3{ components[0], components[1], components[2] };
		}

		glm::quat ReadQuat(lua_State* state, int index, std::string_view method)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Quat" || components.size() != 4)
				Raise(state, method, "expects a Quat, got " + TypeName(state, index));
			// Declaration order is x, y, z, w; glm::quat is w, x, y, z.
			return glm::quat{ components[3], components[0], components[1], components[2] };
		}

		glm::vec4 ReadColour(lua_State* state, int index, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return DefaultColour;
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || (name != "Color" && name != "Vec4") || components.size() != 4)
				Raise(state, method, "expects a Color, got " + TypeName(state, index));
			return glm::vec4{ components[0], components[1], components[2], components[3] };
		}

		float ReadNumber(lua_State* state, int index, std::string_view method)
		{
			if (!lua_isnumber(state, index)) Raise(state, method, "expects a number, got " + TypeName(state, index));
			return static_cast<float>(lua_tonumber(state, index));
		}

		// The optional trailing duration: 0 when absent, which is section 9.6.17's
		// "0 = this frame only".
		float ReadDuration(lua_State* state, int index)
		{
			if (lua_isnoneornil(state, index)) return 0.0F;
			return ReadNumber(state, index, "duration");
		}

		// The registered debug renderer, or null when none is registered (a headless
		// session, a Dist build). Every call is a no-op then.
		DebugRenderer* Debug()
		{
			return Renderer::GetDebugRenderer();
		}

		int DrawLine(lua_State* state)
		{
			const glm::vec3 from = ReadVec3(state, 1, "DrawLine");
			const glm::vec3 to = ReadVec3(state, 2, "DrawLine");
			const glm::vec4 colour = ReadColour(state, 3, "DrawLine");
			const float duration = ReadDuration(state, 4);
			if (DebugRenderer* debug = Debug()) debug->DrawLine(from, to, colour, duration, false);
			return 0;
		}

		int DrawRay(lua_State* state)
		{
			const glm::vec3 origin = ReadVec3(state, 1, "DrawRay");
			const glm::vec3 direction = ReadVec3(state, 2, "DrawRay");
			const glm::vec4 colour = ReadColour(state, 3, "DrawRay");
			const float duration = ReadDuration(state, 4);
			if (DebugRenderer* debug = Debug()) debug->DrawRay(origin, direction, colour, duration, false);
			return 0;
		}

		int DrawBox(lua_State* state)
		{
			const glm::vec3 centre = ReadVec3(state, 1, "DrawBox");
			const glm::vec3 halfExtents = ReadVec3(state, 2, "DrawBox");
			const glm::quat rotation = lua_isnoneornil(state, 3) ? glm::quat(1.0F, 0.0F, 0.0F, 0.0F) : ReadQuat(state, 3, "DrawBox");
			const glm::vec4 colour = ReadColour(state, 4, "DrawBox");
			const float duration = ReadDuration(state, 5);
			if (DebugRenderer* debug = Debug()) debug->DrawBox(centre, halfExtents, rotation, colour, duration, false);
			return 0;
		}

		int DrawSphere(lua_State* state)
		{
			const glm::vec3 centre = ReadVec3(state, 1, "DrawSphere");
			const float radius = ReadNumber(state, 2, "DrawSphere");
			const glm::vec4 colour = ReadColour(state, 3, "DrawSphere");
			const float duration = ReadDuration(state, 4);
			if (DebugRenderer* debug = Debug()) debug->DrawSphere(centre, radius, colour, duration, false);
			return 0;
		}

		// Section 9.6.17's table, in its order.
		const std::array<FunctionInfo, 4> Functions = {
			FunctionInfo{ "DrawLine",   &DrawLine,   "DrawLine(from: Vec3, to: Vec3, color?: Color, duration?: number)",
						 "A line between two world points. `color` defaults to white, `duration` to 0 (this frame only).",																					  "Debug.DrawLine(Vec3(0, 0, 0), Vec3(1, 1, 1))" },
			FunctionInfo{ "DrawRay",    &DrawRay,    "DrawRay(origin: Vec3, direction: Vec3, color?: Color, duration?: number)",
						 "A line from `origin` to `origin + direction`; the length is the length of `direction`.",																							  "Debug.DrawRay(Vec3(0, 1, 0), Vec3(0, 0, -1))" },
			FunctionInfo{ "DrawBox",    &DrawBox,
						 "DrawBox(center: Vec3, halfExtents: Vec3, rotation?: Quat, color?: Color, duration?: number)",            "A wireframe oriented box. `rotation` defaults to the identity quaternion.",
						 "Debug.DrawBox(Vec3(0, 1, 0), Vec3(0.5, 0.5, 0.5))"																																												   },
			FunctionInfo{ "DrawSphere", &DrawSphere, "DrawSphere(center: Vec3, radius: number, color?: Color, duration?: number)",
						 "A wireframe sphere of the given radius.",																																			 "Debug.DrawSphere(Vec3(0, 1, 0), 0.5)"         },
		};
	} // namespace

	void DescribeScriptDebug(ScriptApiRegistry& registry)
	{
		for (const FunctionInfo& info : Functions)
		{
			registry.Register({ .ID = 0,
				.Module = "Debug",
				.Name = std::string(info.Name),
				.Kind = ScriptApiKind::Function,
				.Signature = std::string(info.Signature),
				.Description = std::string(info.Description),
				.Example = std::string(info.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptDebug(lua_State* state, const ScriptApiRegistry* registry)
	{
		g_Registry = registry;

		lua_createtable(state, 0, static_cast<int>(Functions.size()));
		// The table's absolute index: installing a function pushes it first, which
		// moves the table down one.
		const int table = lua_absindex(state, -1);

		if (registry == nullptr)
		{
			// The scratch state that parses a schema counts nothing (section 9.5.1).
			for (const FunctionInfo& info : Functions)
			{
				lua_pushcfunction(state, info.Function);
				lua_setfield(state, table, std::string(info.Name).c_str());
			}
			lua_setglobal(state, "Debug");
			return;
		}

		// The macro pushes the function, sets it on the table and counts the call, so
		// the module needs none of that itself.
		for (const FunctionInfo& info : Functions)
		{
			BS_SCRIPT_FUNCTION(*g_Registry, table, "Debug", info.Name, info.Function);
		}
		lua_setglobal(state, "Debug");
	}
} // namespace Basalt::Scripting
