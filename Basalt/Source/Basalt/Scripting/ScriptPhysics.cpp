// The `Physics` module and the physics component methods, docs/design/
// 09-Scripting.md sections 9.6.10 and 9.6.7.

#include "ScriptPhysics.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptEntity.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// The session's engine, which is how the module reaches the running scene.
		// One VM is bound at a time, the shape ScriptTime.cpp and ScriptEntity.cpp
		// already use.
		ScriptEngine* g_Engine = nullptr;
		const ScriptApiRegistry* g_Registry = nullptr;

		// --- reaching the system, section 9.6.10's first sentence ---

		// The running scene's physics system. Every entry point of the module starts
		// here, because outside a play session there is no scene and therefore
		// nothing to query. `function` names the call in the message.
		PhysicsSystem* RequirePhysics(lua_State* state, std::string_view function)
		{
			Scene* const scene = g_Engine == nullptr ? nullptr : g_Engine->GetActiveScene();
			PhysicsSystem* const physics = scene == nullptr ? nullptr : scene->GetPhysics();
			if (physics == nullptr)
			{
				ScriptRaise(state, "Physics.%.*s: physics is not running", static_cast<int>(function.size()), function.data());
			}
			return physics;
		}

		// --- reading arguments, section 9.5.4 ---

		// `method` names the call in the message, the way the value types and the
		// Transform methods do.
		void ReadVec3(lua_State* state, int index, std::string_view method, glm::vec3& out)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Vec3" || components.size() != 3)
			{
				ScriptRaise(state, "Physics.%.*s: expects a Vec3, got %s", static_cast<int>(method.size()), method.data(),
					ScriptTypeName(state, index).c_str());
			}
			out = glm::vec3{ components[0], components[1], components[2] };
		}

		glm::quat ReadQuat(lua_State* state, int index, std::string_view method)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Quat" || components.size() != 4)
			{
				ScriptRaise(state, "Physics.%.*s: expects a Quat, got %s", static_cast<int>(method.size()), method.data(),
					ScriptTypeName(state, index).c_str());
			}
			// The declaration order is x, y, z, w; `glm::quat` is w, x, y, z.
			return glm::quat{ components[3], components[0], components[1], components[2] };
		}

		float ReadNumber(lua_State* state, int index, std::string_view method)
		{
			if (!lua_isnumber(state, index))
			{
				ScriptRaise(state, "Physics.%.*s: expects a number, got %s", static_cast<int>(method.size()), method.data(),
					ScriptTypeName(state, index).c_str());
			}
			return static_cast<float>(lua_tonumber(state, index));
		}

		// `maxDistance`, `radius` and `speed`, whose range section 9.6.10's Details
		// column states. A zero or negative one would answer nothing at all, so it is
		// a wrong argument rather than an empty result.
		float ReadPositive(lua_State* state, int index, std::string_view method, std::string_view what)
		{
			const float value = ReadNumber(state, index, method);
			if (!(value > 0.0f))
			{
				ScriptRaise(state, "Physics.%.*s: %.*s must be greater than zero, got %g", static_cast<int>(method.size()), method.data(),
					static_cast<int>(what.size()), what.data(), value);
			}
			return value;
		}

		// The optional trailing mask and trigger flag. Absent means every layer and
		// no triggers, which is section 9.6.10's first sentence.
		uint32_t ReadLayerMask(lua_State* state, int index, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return PhysicsAllLayers;
			if (!lua_isinteger(state, index))
			{
				ScriptRaise(state, "Physics.%.*s: expects an integer layer mask, got %s", static_cast<int>(method.size()), method.data(),
					ScriptTypeName(state, index).c_str());
			}
			return static_cast<uint32_t>(lua_tointeger(state, index));
		}

		bool ReadTriggerFlag(lua_State* state, int index)
		{
			if (lua_isnoneornil(state, index)) return false;
			return lua_toboolean(state, index);
		}

		// --- writing results ---

		void PushVec3(lua_State* state, const glm::vec3& value)
		{
			const std::array<float, 3> components{ value.x, value.y, value.z };
			PushScriptValue(state, "Vec3", components);
		}

		// Section 9.6.10's hit: a table built fresh on every call, so two hits are
		// never the same table and a script may keep both.
		void PushHitTable(lua_State* state, Scene* scene, const RaycastHit& hit)
		{
			lua_createtable(state, 0, 4);
			const int table = lua_absindex(state, -1);

			// A body with no record of its own answers an invalid entity rather than
			// being dropped (07-Physics.md section 7.6), so the hit is still reported
			// -- with an entity that says it is gone.
			const Entity owner = hit.HitEntity;
			const bool valid = owner.IsValid();
			PushEntity(
				state, valid ? owner.GetScene() : scene, owner.GetHandle(), owner.GetUUID(), valid ? owner.GetName() : std::string_view{});
			lua_setfield(state, table, "Entity");

			const std::array<float, 3> point{ hit.Point.x, hit.Point.y, hit.Point.z };
			PushScriptValue(state, "Vec3", point);
			lua_setfield(state, table, "Point");

			const std::array<float, 3> normal{ hit.Normal.x, hit.Normal.y, hit.Normal.z };
			PushScriptValue(state, "Vec3", normal);
			lua_setfield(state, table, "Normal");

			lua_pushnumber(state, hit.Distance);
			lua_setfield(state, table, "Distance");
		}

		// An array of hits, nearest first, in the order the query produced them.
		void PushHits(lua_State* state, Scene* scene, const std::vector<RaycastHit>& hits)
		{
			lua_createtable(state, static_cast<int>(hits.size()), 0);
			const int table = lua_absindex(state, -1);
			int index = 1;
			for (const RaycastHit& hit : hits)
			{
				PushHitTable(state, scene, hit);
				lua_rawseti(state, table, index++);
			}
		}

		// An array of entities, in the order the query produced them.
		void PushEntities(lua_State* state, const std::vector<Entity>& entities)
		{
			lua_createtable(state, static_cast<int>(entities.size()), 0);
			const int table = lua_absindex(state, -1);
			int index = 1;
			for (const Entity& entity : entities)
			{
				const bool valid = entity.IsValid();
				PushEntity(state, valid ? entity.GetScene() : nullptr, entity.GetHandle(), entity.GetUUID(),
					valid ? entity.GetName() : std::string_view{});
				lua_rawseti(state, table, index++);
			}
		}

		// --- section 9.6.10's eight functions ---

		int Raycast(lua_State* state)
		{
			constexpr std::string_view method = "Raycast";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			glm::vec3 origin{ 0.0f };
			glm::vec3 direction{ 0.0f };
			ReadVec3(state, 1, method, origin);
			ReadVec3(state, 2, method, direction);
			const float maxDistance = ReadPositive(state, 3, method, "maxDistance");
			if (glm::length(direction) == 0.0f)
			{
				ScriptRaise(state, "Physics.Raycast: direction must not be zero");
			}
			const uint32_t layerMask = ReadLayerMask(state, 4, method);
			const bool includeTriggers = ReadTriggerFlag(state, 5);

			const std::optional<RaycastHit> hit = physics.Raycast(origin, direction, maxDistance, layerMask, includeTriggers);
			if (!hit.has_value())
			{
				lua_pushnil(state);
				return 1;
			}
			PushHitTable(state, g_Engine->GetActiveScene(), *hit);
			return 1;
		}

		int RaycastAll(lua_State* state)
		{
			constexpr std::string_view method = "RaycastAll";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			glm::vec3 origin{ 0.0f };
			glm::vec3 direction{ 0.0f };
			ReadVec3(state, 1, method, origin);
			ReadVec3(state, 2, method, direction);
			const float maxDistance = ReadPositive(state, 3, method, "maxDistance");
			if (glm::length(direction) == 0.0f)
			{
				ScriptRaise(state, "Physics.RaycastAll: direction must not be zero");
			}
			const uint32_t layerMask = ReadLayerMask(state, 4, method);
			const bool includeTriggers = ReadTriggerFlag(state, 5);

			PushHits(state, g_Engine->GetActiveScene(), physics.RaycastAll(origin, direction, maxDistance, layerMask, includeTriggers));
			return 1;
		}

		int SphereCast(lua_State* state)
		{
			constexpr std::string_view method = "SphereCast";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			glm::vec3 origin{ 0.0f };
			ReadVec3(state, 1, method, origin);
			const float radius = ReadPositive(state, 2, method, "radius");
			glm::vec3 direction{ 0.0f };
			ReadVec3(state, 3, method, direction);
			const float maxDistance = ReadPositive(state, 4, method, "maxDistance");
			if (glm::length(direction) == 0.0f)
			{
				ScriptRaise(state, "Physics.SphereCast: direction must not be zero");
			}
			const uint32_t layerMask = ReadLayerMask(state, 5, method);
			const bool includeTriggers = ReadTriggerFlag(state, 6);

			const std::optional<RaycastHit> hit = physics.SphereCast(origin, radius, direction, maxDistance, layerMask, includeTriggers);
			if (!hit.has_value())
			{
				lua_pushnil(state);
				return 1;
			}
			PushHitTable(state, g_Engine->GetActiveScene(), *hit);
			return 1;
		}

		int OverlapSphere(lua_State* state)
		{
			constexpr std::string_view method = "OverlapSphere";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			glm::vec3 center{ 0.0f };
			ReadVec3(state, 1, method, center);
			const float radius = ReadPositive(state, 2, method, "radius");
			const uint32_t layerMask = ReadLayerMask(state, 3, method);
			const bool includeTriggers = ReadTriggerFlag(state, 4);

			PushEntities(state, physics.OverlapSphere(center, radius, layerMask, includeTriggers));
			return 1;
		}

		int OverlapBox(lua_State* state)
		{
			constexpr std::string_view method = "OverlapBox";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			glm::vec3 center{ 0.0f };
			glm::vec3 halfExtents{ 0.0f };
			ReadVec3(state, 1, method, center);
			ReadVec3(state, 2, method, halfExtents);
			// Section 9.6.10's default: the box is axis aligned.
			const glm::quat rotation = lua_isnoneornil(state, 3) ? glm::quat{ 1.0f, 0.0f, 0.0f, 0.0f } : ReadQuat(state, 3, method);
			const uint32_t layerMask = ReadLayerMask(state, 4, method);
			const bool includeTriggers = ReadTriggerFlag(state, 5);

			PushEntities(state, physics.OverlapBox(center, halfExtents, rotation, layerMask, includeTriggers));
			return 1;
		}

		int GetGravity(lua_State* state)
		{
			constexpr std::string_view method = "GetGravity";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			PushVec3(state, physics.GetGravity());
			return 1;
		}

		int SetGravity(lua_State* state)
		{
			constexpr std::string_view method = "SetGravity";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			glm::vec3 gravity{ 0.0f };
			ReadVec3(state, 1, method, gravity);
			// Section 7.2.2's range. A write clamps with a warning rather than
			// failing, which is section 9.5.5's rule for every script write.
			if (glm::any(glm::greaterThan(glm::abs(gravity), glm::vec3(1000.0f))))
			{
				BS_CORE_WARN_TAG("Physics", "Gravity component out of range, clamped to 1000");
				gravity = glm::clamp(gravity, glm::vec3(-1000.0f), glm::vec3(1000.0f));
			}
			physics.SetGravity(gravity);
			return 0;
		}

		int LayerMask(lua_State* state)
		{
			constexpr std::string_view method = "LayerMask";
			PhysicsSystem& physics = *RequirePhysics(state, method);
			// Unlike the engine's own mask, which logs an unknown name and goes on,
			// section 9.6.10 makes it raise: a mask built from a typo would silently
			// query the wrong layers. A call with no name is the same mistake.
			if (lua_gettop(state) < 1)
			{
				ScriptRaise(state, "Physics.LayerMask: expects at least one layer name");
			}
			uint32_t mask = 0;
			for (int index = 1; index <= lua_gettop(state); ++index)
			{
				const char* const name = luaL_checkstring(state, index);
				const std::int32_t layer = physics.GetLayerIndex(name);
				if (layer < 0)
				{
					ScriptRaise(state, "Physics.LayerMask: '%s' is not a physics layer", name);
				}
				mask |= 1u << static_cast<uint32_t>(layer);
			}
			lua_pushinteger(state, static_cast<std::int64_t>(mask));
			return 1;
		}

		struct FunctionInfo
		{
			std::string_view Name;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// Section 9.6.10's table, in its order.
		const std::array<FunctionInfo, 8> Functions = {
			FunctionInfo{ "Raycast",       &Raycast,
						 "Raycast(origin: Vec3, direction: Vec3, maxDistance: number, layerMask?: integer, includeTriggers?: boolean): Hit|nil",
						 "The first body the ray meets, or `nil`. `direction` is normalised internally and must not be zero; "
				"`layerMask` defaults to every layer and `includeTriggers` to false, which leaves a sensor out. A hit is "
				"`{ Entity, Point, Normal, Distance }`.",																																											 "local hit = Physics.Raycast(Vec3(0, 1, -10), Vec3(0, 0, 1), 50)" },
			FunctionInfo{ "RaycastAll",    &RaycastAll,
						 "RaycastAll(origin: Vec3, direction: Vec3, maxDistance: number, layerMask?: integer, includeTriggers?: boolean): {Hit}",
						 "Every body the ray meets, one hit each, sorted by distance and then by creation order.",																													"for _, hit in ipairs(Physics.RaycastAll(o, d, 50)) do"           },
			FunctionInfo{ "SphereCast",    &SphereCast,
						 "SphereCast(origin: Vec3, radius: number, direction: Vec3, maxDistance: number, layerMask?: integer, includeTriggers?: boolean): Hit|nil",
						 "The first body a sphere of `radius` meets as it travels `direction`, or `nil`.",																															"local hit = Physics.SphereCast(o, 0.5, d, 50)"                   },
			FunctionInfo{ "OverlapSphere", &OverlapSphere,
						 "OverlapSphere(center: Vec3, radius: number, layerMask?: integer, includeTriggers?: boolean): {Entity}",								   "Every entity whose body the sphere touches, in creation order.",
						 "local near = Physics.OverlapSphere(e.Transform.Translation, 2.0)"																																																			 },
			FunctionInfo{ "OverlapBox",    &OverlapBox,
						 "OverlapBox(center: Vec3, halfExtents: Vec3, rotation?: Quat, layerMask?: integer, includeTriggers?: boolean): {Entity}",
						 "Every entity whose body the box touches, in creation order. `rotation` defaults to the identity, which is an "
				"axis-aligned box.",																																																  "local near = Physics.OverlapBox(c, Vec3(1, 0.5, 1))"             },
			FunctionInfo{ "GetGravity",    &GetGravity,    "GetGravity(): Vec3",																					"The gravity bodies fall under, in m/s^2.",
						 "local g = Physics.GetGravity()"																																																											   },
			FunctionInfo{ "SetGravity",    &SetGravity,    "SetGravity(gravity: Vec3): void",
						 "Sets the gravity of the running scene, each component in [-1000, 1000] m/s^2 and clamped to it.",																										   "Physics.SetGravity(Vec3(0, -1.62, 0)) -- the Moon"               },
			FunctionInfo{ "LayerMask",     &LayerMask,     "LayerMask(...names: string): integer",
						 "The OR of the named layers' bits, for the `layerMask` of a query. An unknown name raises.",																												 "local mask = Physics.LayerMask('Static', 'Default')"             }
		};

		// --- section 9.6.7's component methods ---

		// The proxy a component method was called on, and the entity behind it.
		// Section 9.5.3's two rules, in its two messages: a method belongs to one
		// component, and a proxy names the entity it was taken from rather than
		// holding it, so a destroyed one is "destroyed" rather than "no body".
		Entity RequireOwner(lua_State* state, std::string_view component, std::string_view method)
		{
			// A dot call hands the method no self at all, so there is no value to name a
			// type of: what the script did is worth more than a type that is not there.
			if (lua_isnone(state, 1))
			{
				ScriptRaise(state, "%.*s:%.*s: must be called on a %.*s, as in entity.%.*s:%.*s(...); got no self at all",
					static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()), method.data(),
					static_cast<int>(component.size()), component.data(), static_cast<int>(component.size()), component.data(),
					static_cast<int>(method.size()), method.data());
			}

			const ComponentProxy* const proxy = ScriptProxyAt(state, 1);
			if (proxy == nullptr || proxy->Descriptor == nullptr || proxy->Descriptor->Name != component)
			{
				const std::string got = ScriptTypeName(state, 1);
				ScriptRaise(state, "%.*s:%.*s: must be called on a %.*s, as in entity.%.*s:%.*s(...); got a %s",
					static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()), method.data(),
					static_cast<int>(component.size()), component.data(), static_cast<int>(component.size()), component.data(),
					static_cast<int>(method.size()), method.data(), got.c_str());
			}
			const Scene* const scene = proxy->Owner.Context;
			const Entity entity = scene == nullptr ? Entity{} : scene->FindEntityByUUID(proxy->Owner.ID);
			if (!entity.IsValid() || entity.GetHandle() != proxy->Owner.Handle)
			{
				const std::string label = proxy->Owner.Name + "#" + proxy->Owner.ID.ToString();
				ScriptRaise(state, "Entity '%s' has been destroyed", label.c_str());
			}
			return entity;
		}

		// Section 7.7's four modes; section 9.6.7's default is "Force".
		ForceMode ReadForceMode(lua_State* state, int index, std::string_view component, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return ForceMode::Force;
			const std::string_view mode = luaL_checkstring(state, index);
			if (mode == "Force") return ForceMode::Force;
			if (mode == "Impulse") return ForceMode::Impulse;
			if (mode == "VelocityChange") return ForceMode::VelocityChange;
			if (mode == "Acceleration") return ForceMode::Acceleration;
			ScriptRaise(state, "%.*s:%.*s: expects 'Force', 'Impulse', 'VelocityChange' or 'Acceleration', got '%.*s'",
				static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()), method.data(),
				static_cast<int>(mode.size()), mode.data());
		}

		// Every call ends here. The system's error is raised with the call named in
		// front of it, which is how section 9.6.7's messages read; an error the system
		// did not log has now been reported once, by the script.
		[[noreturn]] void Report(lua_State* state, std::string_view component, std::string_view method, const std::string& message)
		{
			ScriptRaise(state, "%.*s:%.*s: %.*s", static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()),
				method.data(), static_cast<int>(message.size()), message.c_str());
		}

		template<typename ResultType>
		ResultType Unwrap(lua_State* state, std::string_view component, std::string_view method, const Result<ResultType>& result)
		{
			if (result.IsError()) Report(state, component, method, result.GetError().Message);
			return result.GetValue();
		}

		void Unwrap(lua_State* state, std::string_view component, std::string_view method, const Result<void>& result)
		{
			if (result.IsError()) Report(state, component, method, result.GetError().Message);
		}

		PhysicsSystem* PhysicsOf(lua_State* state, std::string_view component, std::string_view method)
		{
			Scene* const scene = g_Engine == nullptr ? nullptr : g_Engine->GetActiveScene();
			PhysicsSystem* const physics = scene == nullptr ? nullptr : scene->GetPhysics();
			if (physics == nullptr)
			{
				Report(state, component, method, "physics is not running");
			}
			return physics;
		}

		int RigidBodyAddForceImpl(lua_State* state, std::string_view method)
		{
			constexpr std::string_view component = "RigidBody";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			const ForceMode mode = ReadForceMode(state, 3, component, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->AddForce(entity, value, mode));
			return 0;
		}

		int RigidBodyAddForceAtPositionImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "AddForceAtPosition";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			glm::vec3 position{ 0.0f };
			ReadVec3(state, 2, method, value);
			ReadVec3(state, 3, method, position);
			const ForceMode mode = ReadForceMode(state, 4, component, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->AddForceAtPosition(entity, value, position, mode));
			return 0;
		}

		int RigidBodyAddTorqueImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "AddTorque";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			const ForceMode mode = ReadForceMode(state, 3, component, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->AddTorque(entity, value, mode));
			return 0;
		}

		int RigidBodyGetLinearVelocityImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "GetLinearVelocity";
			const Entity entity = RequireOwner(state, component, method);
			const glm::vec3 velocity = Unwrap(state, component, method, PhysicsOf(state, component, method)->GetLinearVelocity(entity));
			PushVec3(state, velocity);
			return 1;
		}

		int RigidBodySetLinearVelocityImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "SetLinearVelocity";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->SetLinearVelocity(entity, value));
			return 0;
		}

		// Section 9.6.7: degrees per second, which is what the system converts to and
		// from radians internally.
		int RigidBodyGetAngularVelocityImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "GetAngularVelocity";
			const Entity entity = RequireOwner(state, component, method);
			const glm::vec3 velocity = Unwrap(state, component, method, PhysicsOf(state, component, method)->GetAngularVelocity(entity));
			PushVec3(state, velocity);
			return 1;
		}

		int RigidBodySetAngularVelocityImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "SetAngularVelocity";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->SetAngularVelocity(entity, value));
			return 0;
		}

		int RigidBodyMovePositionImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "MovePosition";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->MovePosition(entity, value));
			return 0;
		}

		int RigidBodyMoveRotationImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "MoveRotation";
			const Entity entity = RequireOwner(state, component, method);
			const glm::quat rotation = ReadQuat(state, 2, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->MoveRotation(entity, rotation));
			return 0;
		}

		int RigidBodyIsSleepingImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "IsSleeping";
			const Entity entity = RequireOwner(state, component, method);
			const bool sleeping = PhysicsOf(state, component, method)->IsSleeping(entity);
			lua_pushboolean(state, sleeping ? 1 : 0);
			return 1;
		}

		int RigidBodyWakeUpImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "WakeUp";
			const Entity entity = RequireOwner(state, component, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->WakeUp(entity));
			return 0;
		}

		int RigidBodySleepImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "Sleep";
			const Entity entity = RequireOwner(state, component, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->Sleep(entity));
			return 0;
		}

		int RigidBodyGetMassImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "GetMass";
			const Entity entity = RequireOwner(state, component, method);
			const float mass = Unwrap(state, component, method, PhysicsOf(state, component, method)->GetMass(entity));
			lua_pushnumber(state, mass);
			return 1;
		}

		int RigidBodySetMassImpl(lua_State* state)
		{
			constexpr std::string_view component = "RigidBody";
			constexpr std::string_view method = "SetMass";
			const Entity entity = RequireOwner(state, component, method);
			const float mass = ReadNumber(state, 2, method);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->SetMass(entity, mass));
			return 0;
		}

		int CharacterMoveImpl(lua_State* state)
		{
			constexpr std::string_view component = "CharacterController";
			constexpr std::string_view method = "Move";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->CharacterMove(entity, value));
			return 0;
		}

		int CharacterJumpImpl(lua_State* state)
		{
			constexpr std::string_view component = "CharacterController";
			constexpr std::string_view method = "Jump";
			const Entity entity = RequireOwner(state, component, method);
			const float speed = ReadPositive(state, 2, method, "speed");
			const bool grounded = Unwrap(state, component, method, PhysicsOf(state, component, method)->CharacterJump(entity, speed));
			lua_pushboolean(state, grounded ? 1 : 0);
			return 1;
		}

		int CharacterSetVelocityImpl(lua_State* state)
		{
			constexpr std::string_view component = "CharacterController";
			constexpr std::string_view method = "SetVelocity";
			const Entity entity = RequireOwner(state, component, method);
			glm::vec3 value{ 0.0f };
			ReadVec3(state, 2, method, value);
			Unwrap(state, component, method, PhysicsOf(state, component, method)->CharacterSetVelocity(entity, value));
			return 0;
		}

		int CharacterIsGroundedImpl(lua_State* state)
		{
			constexpr std::string_view component = "CharacterController";
			constexpr std::string_view method = "IsGrounded";
			const Entity entity = RequireOwner(state, component, method);
			const bool grounded = Unwrap(state, component, method, PhysicsOf(state, component, method)->CharacterIsGrounded(entity));
			lua_pushboolean(state, grounded ? 1 : 0);
			return 1;
		}

		int CharacterGetGroundNormalImpl(lua_State* state)
		{
			constexpr std::string_view component = "CharacterController";
			constexpr std::string_view method = "GetGroundNormal";
			const Entity entity = RequireOwner(state, component, method);
			const glm::vec3 normal =
				Unwrap(state, component, method, PhysicsOf(state, component, method)->CharacterGetGroundNormal(entity));
			PushVec3(state, normal);
			return 1;
		}

		int CharacterGetVelocityImpl(lua_State* state)
		{
			constexpr std::string_view component = "CharacterController";
			constexpr std::string_view method = "GetVelocity";
			const Entity entity = RequireOwner(state, component, method);
			const glm::vec3 velocity = Unwrap(state, component, method, PhysicsOf(state, component, method)->CharacterGetVelocity(entity));
			PushVec3(state, velocity);
			return 1;
		}
	} // namespace

	int RigidBodyAddForce(lua_State* state)
	{
		return RigidBodyAddForceImpl(state, "AddForce");
	}
	int RigidBodyAddForceAtPosition(lua_State* state)
	{
		return RigidBodyAddForceAtPositionImpl(state);
	}
	int RigidBodyAddTorque(lua_State* state)
	{
		return RigidBodyAddTorqueImpl(state);
	}
	int RigidBodyGetLinearVelocity(lua_State* state)
	{
		return RigidBodyGetLinearVelocityImpl(state);
	}
	int RigidBodySetLinearVelocity(lua_State* state)
	{
		return RigidBodySetLinearVelocityImpl(state);
	}
	int RigidBodyGetAngularVelocity(lua_State* state)
	{
		return RigidBodyGetAngularVelocityImpl(state);
	}
	int RigidBodySetAngularVelocity(lua_State* state)
	{
		return RigidBodySetAngularVelocityImpl(state);
	}
	int RigidBodyMovePosition(lua_State* state)
	{
		return RigidBodyMovePositionImpl(state);
	}
	int RigidBodyMoveRotation(lua_State* state)
	{
		return RigidBodyMoveRotationImpl(state);
	}
	int RigidBodyIsSleeping(lua_State* state)
	{
		return RigidBodyIsSleepingImpl(state);
	}
	int RigidBodyWakeUp(lua_State* state)
	{
		return RigidBodyWakeUpImpl(state);
	}
	int RigidBodySleep(lua_State* state)
	{
		return RigidBodySleepImpl(state);
	}
	int RigidBodyGetMass(lua_State* state)
	{
		return RigidBodyGetMassImpl(state);
	}
	int RigidBodySetMass(lua_State* state)
	{
		return RigidBodySetMassImpl(state);
	}
	int CharacterMove(lua_State* state)
	{
		return CharacterMoveImpl(state);
	}
	int CharacterJump(lua_State* state)
	{
		return CharacterJumpImpl(state);
	}
	int CharacterSetVelocity(lua_State* state)
	{
		return CharacterSetVelocityImpl(state);
	}
	int CharacterIsGrounded(lua_State* state)
	{
		return CharacterIsGroundedImpl(state);
	}
	int CharacterGetGroundNormal(lua_State* state)
	{
		return CharacterGetGroundNormalImpl(state);
	}
	int CharacterGetVelocity(lua_State* state)
	{
		return CharacterGetVelocityImpl(state);
	}

	void DescribeScriptPhysics(ScriptApiRegistry& registry)
	{
		for (const FunctionInfo& info : Functions)
		{
			registry.Register({ .ID = 0,
				.Module = "Physics",
				.Name = std::string(info.Name),
				.Kind = ScriptApiKind::Function,
				.Signature = std::string(info.Signature),
				.Description = std::string(info.Description),
				.Example = std::string(info.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptPhysics(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine)
	{
		g_Engine = engine;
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
			lua_setglobal(state, "Physics");
			return;
		}

		// The macro pushes the function, sets it on the table and counts the call, so
		// the module needs none of that itself.
		for (const FunctionInfo& info : Functions)
		{
			BS_SCRIPT_FUNCTION(*g_Registry, table, "Physics", info.Name, info.Function);
		}
		lua_setglobal(state, "Physics");
	}
} // namespace Basalt::Scripting
