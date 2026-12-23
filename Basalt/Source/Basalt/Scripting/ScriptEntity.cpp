// The entity and component proxies, docs/design/09-Scripting.md section 9.5.3.
//
// Two rules shape everything here. A component is looked up on every access,
// because EnTT moves a component's storage whenever any component is added
// anywhere; and an entity is named by UUID, because an EnTT handle outlives the
// entity it named and would otherwise hand a script someone else's component.
//
// A field write goes through ComponentRegistry::DecodeField and ApplyPatch, the
// same pair the inspector and the JSON-RPC layer use, so the clamping, the
// validation and the OnChanged hook are one implementation rather than three.

#include "ScriptEntity.h"

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/Scene.h"
#include "ScriptApiBinding.h"
#include "ScriptAudio.h"
#include "ScriptClass.h"
#include "ScriptEngine.h"
#include "ScriptPhysics.h"
#include "ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		constexpr const char* EntityMetatable = "Basalt.Entity";
		constexpr const char* ProxyMetatable = "Basalt.Component";

		// Set by BindScriptEntity. Null means the state is not counting: the
		// scratch state that parses a class table has no session, and section 9.5.6
		// counts a session's coverage, not a parse.
		// Set by BindScriptEntity and read by every binding call below. Not counted
		// here: an Entity method is reached through __index, not through a described
		// entry, so section 9.5.6 counts the value types and the modules instead.
		const ScriptApiRegistry* g_Registry = nullptr;

		// The engine the state runs in, for the one Entity method that needs it.
		// Non-owning, and null outside a session.
		ScriptEngine* g_Engine = nullptr;

		// One installed callable, and what the generated reference needs to know
		// about it. Section 9.5.1: nothing reaches a script that the reference does
		// not describe.
		struct EntityMember
		{
			std::string_view Name;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// The three properties of an `Entity`, which __index and __newindex handle
		// as fields rather than as methods.
		struct EntityProperty
		{
			std::string_view Name;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
			bool Writable;
		};

		// A member of a component that reflection does not describe: a hand-written
		// method of section 9.6.7's tables, or a script-only property such as
		// Transform.EulerAngles. Section 9.5.3 step 1 looks here before the reflected
		// fields, so a method and a field of the same name cannot both answer.
		enum class ComponentMemberKind
		{
			Method,
			PropertyRead,
			PropertyWrite
		};

		// One installed callable on one component's proxy, and what the generated
		// reference needs to know about it. A property has one entry per direction;
		// `Function` is the getter for a read and the setter for a write.
		struct ComponentMember
		{
			std::string_view Component;
			std::string_view Name;
			ComponentMemberKind Kind;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// The frame of reference `Translate` and `Rotate` take (section 9.6.7).
		enum class TransformSpace
		{
			Local,
			World
		};

		// The registry kind a member is counted and described as. One place, because
		// the two tables that read a member must not disagree about what it is.
		[[nodiscard]] ScriptApiKind ScriptApiKindOf(ComponentMemberKind kind)
		{
			switch (kind)
			{
				case ComponentMemberKind::Method:
					return ScriptApiKind::Method;
				case ComponentMemberKind::PropertyRead:
					return ScriptApiKind::PropertyRead;
				case ComponentMemberKind::PropertyWrite:
					return ScriptApiKind::PropertyWrite;
			}
			return ScriptApiKind::Method;
		}

		// ---- forward declarations ----
		//
		// The file reads top to bottom the way section 9.5.3 does -- proxies, then
		// resolving, then the Entity API, then the binding -- and the table of
		// members at the end names every callable, which is why they are all
		// declared here rather than interleaved.
		int IsValidEntity(lua_State* state);
		int IsActiveEntity(lua_State* state);
		int IsActiveSelfEntity(lua_State* state);
		int SetActiveEntity(lua_State* state);
		int HasComponentEntity(lua_State* state);
		int GetComponentEntity(lua_State* state);
		int AddComponentEntity(lua_State* state);
		int RemoveComponentEntity(lua_State* state);
		int GetParentEntity(lua_State* state);
		int SetParentEntity(lua_State* state);
		int GetChildrenEntity(lua_State* state);
		int FindChildEntity(lua_State* state);
		int DestroyEntityMethod(lua_State* state);
		int GetScriptEntity(lua_State* state);
		int EntityToString(lua_State* state);
		int EntityEquals(lua_State* state);
		int EntityHash(lua_State* state);
		int EntityGarbage(lua_State* state);
		int ProxyGarbage(lua_State* state);
		int EntityIndex(lua_State* state);
		int EntityNewIndex(lua_State* state);
		int ProxyToString(lua_State* state);
		int ProxyEquals(lua_State* state);
		int ProxyEntity(lua_State* state);
		int ProxyIndex(lua_State* state);
		int ProxyNewIndex(lua_State* state);
		int TransformEulerAnglesRead(lua_State* state);
		int TransformEulerAnglesWrite(lua_State* state);
		int GetWorldPosition(lua_State* state);
		int GetWorldRotation(lua_State* state);
		int GetWorldScale(lua_State* state);
		int SetWorldPosition(lua_State* state);
		int SetWorldRotation(lua_State* state);
		int GetForward(lua_State* state);
		int GetRight(lua_State* state);
		int GetUp(lua_State* state);
		int LookAt(lua_State* state);
		int Translate(lua_State* state);
		int Rotate(lua_State* state);
		int TransformPoint(lua_State* state);
		int InverseTransformPoint(lua_State* state);
		int TransformDirection(lua_State* state);
		int InverseTransformDirection(lua_State* state);
		const EntityMember* FindEntityMember(std::string_view name);
		ScriptEntity* EntityAt(lua_State* state, int index);
		ComponentProxy* ProxyAt(lua_State* state, int index);
		std::string LabelOf(const ScriptEntity& entity);
		Entity SelfEntity(lua_State* state);
		bool PushProxyIfExists(lua_State* state, const Entity& entity, const ComponentDescriptor& descriptor);
		bool WriteField(lua_State* state, const ComponentProxy& proxy, const FieldDescriptor& field, int valueIndex);
		void PushField(lua_State* state, const FieldDescriptor& field, const void* component);
		void PushLive(lua_State* state, const Entity& entity);
		void PushScriptTable(lua_State* state, const sol::table& self);

		const EntityMember EntityApi[] = {
			{ "IsValid",         IsValidEntity,         "IsValid(): boolean",                                    "False once the entity has been destroyed. Never raises.",
             "if not e:IsValid() then return end"																																																					   },
			{ "IsActive",        IsActiveEntity,        "IsActive(): boolean",                                   "False when this entity or any ancestor is inactive",
             "if e:IsActive() then e:SetActive(false) end"																																																			  },
			{ "IsActiveSelf",    IsActiveSelfEntity,    "IsActiveSelf(): boolean",                               "False when only this entity is inactive",
             "if e:IsActiveSelf() then ... end"																																																						 },
			{ "SetActive",       SetActiveEntity,       "SetActive(active: boolean)",                            "Activates or deactivates this entity only",
             "e:SetActive(false)"																																																									   },
			{ "HasComponent",    HasComponentEntity,    "HasComponent(name: string): boolean",                   "Whether the entity carries that component",
             "if e:HasComponent('RigidBody') then ... end"																																																			  },
			{ "GetComponent",    GetComponentEntity,    "GetComponent(name: string): Component",
             "Raises when the entity does not have it; the shorthand "
				"`e.<Component>` gives nil",																																				 "local body = e:GetComponent('RigidBody')"                                 },
			{ "AddComponent",    AddComponentEntity,    "AddComponent(name: string, fields?: table): Component",
             "Adds it. `fields` is applied after the "
				"component's own defaults, one field at "
				"a time",																																									"local collider = e:AddComponent('BoxCollider', { Size = Vec3(1, 1, 1) })" },
			{ "RemoveComponent", RemoveComponentEntity, "RemoveComponent(name: string)",                         "Raises when the entity does not have it",
             "e:RemoveComponent('Mesh')"																																																								},
			{ "GetParent",       GetParentEntity,       "GetParent(): Entity | nil",                             "The parent, or nil at the root of the hierarchy",
             "local parent = e:GetParent()"																																																							 },
			{ "SetParent",       SetParentEntity,       "SetParent(parent: Entity?): void",                      "Nil detaches. The world transform is kept.",
             "e:SetParent(root)"																																																										},
			{ "GetChildren",     GetChildrenEntity,     "GetChildren(): {Entity}",                               "Direct children, in hierarchy order",
             "for _, child in ipairs(e:GetChildren()) do ... end"																																																	   },
			{ "FindChild",       FindChildEntity,       "FindChild(name: string): Entity | nil",                 "Depth-first search of the whole subtree, first match",
             "local gun = e:FindChild('Gun')"																																																						   },
			{ "Destroy",         DestroyEntityMethod,   "Destroy(): void",                                       "Marks the entity and its descendants for removal at the end of the frame",
             "e:Destroy()"																																																											  },
			{ "GetScript",       GetScriptEntity,       "GetScript(): table | nil",                              "The entity's script instance, or nil when it carries none",
             "local me = e:GetScript()"																																																								 },
		};

		const EntityProperty EntityProperties[] = {
			{ "ID",   "ID: string",   "The entity's 16-hex-digit UUID. It never changes, and it stays readable after the entity is destroyed.",
             "local id = e.ID",																																	  false },
			{ "Name", "Name: string", "The entity's name. Reading a destroyed entity gives nil.",                                               "e.Name = 'Player'", true  },
			{ "Tag",  "Tag: string",  "The entity's tag, for a script to group entities by. Empty unless set.",
             "if e.Tag == 'Enemy' then ... end",																													 true  },
		};

		// Section 9.6.7's component methods. Transform is here because its every
		// operation already has an implementation to call: the world matrix
		// (Scene::GetWorldTransform) and the Euler convention (5.3.1). RigidBody and
		// CharacterController are here too, and their callables live in
		// ScriptPhysics.cpp -- the only file that includes the physics system -- so
		// that this table says which proxy a method belongs to without the two
		// subsystems having to know about each other. What still waits is the rest:
		// the material runtime for Mesh, the audio listener for Audio.
		const ComponentMember ComponentMembers[] = {
			{ "Transform",           "EulerAngles",               ComponentMemberKind::PropertyRead,  TransformEulerAnglesRead,       "EulerAngles: Vec3",
             "Local rotation in degrees, pitch about +X, yaw about +Y, roll about +Z",																																																  "local angle = e.Transform.EulerAngles"                   },
			{ "Transform",           "EulerAngles",               ComponentMemberKind::PropertyWrite, TransformEulerAnglesWrite,      "EulerAngles: Vec3",
             "Local rotation in degrees, pitch about +X, yaw about +Y, roll about +Z",																																																  "e.Transform.EulerAngles = Vec3(0, 90, 0)"                },
			{ "Transform",           "GetWorldPosition",          ComponentMemberKind::Method,        GetWorldPosition,               "GetWorldPosition(): Vec3",
             "The position the entity appears at, including every parent",																																																			  "local where = e.Transform:GetWorldPosition()"            },
			{ "Transform",           "GetWorldRotation",          ComponentMemberKind::Method,        GetWorldRotation,               "GetWorldRotation(): Quat",
             "The rotation the entity appears with, including every parent",																																																			"local facing = e.Transform:GetWorldRotation()"           },
			{ "Transform",           "GetWorldScale",             ComponentMemberKind::Method,        GetWorldScale,                  "GetWorldScale(): Vec3",
             "The scale the entity appears with. Lossy once a parent's non-uniform scale shears the basis.",																																											"local size = e.Transform:GetWorldScale()"                },
			{ "Transform",           "SetWorldPosition",          ComponentMemberKind::Method,        SetWorldPosition,               "SetWorldPosition(p: Vec3): void",
             "Writes the local Translation so the world position is `p`",																																																			   "e.Transform:SetWorldPosition(Vec3(0, 2, 0))"             },
			{ "Transform",           "SetWorldRotation",          ComponentMemberKind::Method,        SetWorldRotation,               "SetWorldRotation(q: Quat): void",
             "Writes the local Rotation so the world rotation is `q`",																																																				  "e.Transform:SetWorldRotation(Quat.Identity)"             },
			{ "Transform",           "GetForward",                ComponentMemberKind::Method,        GetForward,                     "GetForward(): Vec3",                               "The world -Z axis, unit length",
             "local ahead = e.Transform:GetForward()"																																																																							 },
			{ "Transform",           "GetRight",                  ComponentMemberKind::Method,        GetRight,                       "GetRight(): Vec3",                                 "The world +X axis, unit length",
             "local right = e.Transform:GetRight()"																																																																							   },
			{ "Transform",           "GetUp",                     ComponentMemberKind::Method,        GetUp,                          "GetUp(): Vec3",                                    "The world +Y axis, unit length",
             "local up = e.Transform:GetUp()"																																																																									 },
			{ "Transform",           "LookAt",                    ComponentMemberKind::Method,        LookAt,                         "LookAt(target: Vec3 | Entity, up?: Vec3): void",
             "Turns the entity so its -Z faces `target`, which is a world point or another entity. "
				"Does nothing when the target is at the same position.",																																																				"e.Transform:LookAt(player.Transform:GetWorldPosition())" },
			{ "Transform",           "Translate",                 ComponentMemberKind::Method,        Translate,                      "Translate(delta: Vec3, space?: string): void",
             "`space` is 'Local' (the default), along the entity's own axes, or 'World'",																																															   "e.Transform:Translate(Vec3(0, 0, 1))"                    },
			{ "Transform",           "Rotate",                    ComponentMemberKind::Method,        Rotate,                         "Rotate(eulerDegrees: Vec3, space?: string): void",
             "Degrees. `space` is 'Local' (the default) or 'World'",																																																					"e.Transform:Rotate(Vec3(0, 90, 0))"                      },
			{ "Transform",           "TransformPoint",            ComponentMemberKind::Method,        TransformPoint,                 "TransformPoint(p: Vec3): Vec3",
             "A local point in world space, including scale",																																																						   "local world = e.Transform:TransformPoint(Vec3(1, 0, 0))" },
			{ "Transform",           "InverseTransformPoint",     ComponentMemberKind::Method,        InverseTransformPoint,
             "InverseTransformPoint(p: Vec3): Vec3",																																	  "A world point in the entity's local space",
             "local here = e.Transform:InverseTransformPoint(target)"																																																																			 },
			{ "Transform",           "TransformDirection",        ComponentMemberKind::Method,        TransformDirection,             "TransformDirection(d: Vec3): Vec3",
             "A local direction in world space, in the entity's own frame of scale",																																																	"e.Transform:TransformDirection(Vec3(0, 0, 1))"           },
			{ "Transform",           "InverseTransformDirection", ComponentMemberKind::Method,        InverseTransformDirection,
             "InverseTransformDirection(d: Vec3): Vec3",																																  "A world direction in the entity's local space",
             "e.Transform:InverseTransformDirection(velocity)"																																																																					},

			// Section 9.6.7's RigidBody. None of these moves the transform directly:
			// a body that is asked to move moves, and the transform follows it when
			// the step pulls it back.
			{ "RigidBody",           "AddForce",                  ComponentMemberKind::Method,        RigidBodyAddForce,              "AddForce(force: Vec3, mode?: string): void",
             "A force in newtons. `mode` is 'Force' (the default), 'Impulse', 'VelocityChange' or "
				"'Acceleration'",																																																													   "e.RigidBody:AddForce(Vec3(0, 50, 0), 'Impulse')"         },
			{ "RigidBody",           "AddForceAtPosition",        ComponentMemberKind::Method,        RigidBodyAddForceAtPosition,
             "AddForceAtPosition(force: Vec3, worldPosition: Vec3, mode?: string): void",																								 "A force at a world point, so the body gains torque as well",
             "e.RigidBody:AddForceAtPosition(Vec3(0, 50, 0), Vec3(1, 2, 3))"																																																																	  },
			{ "RigidBody",           "AddTorque",                 ComponentMemberKind::Method,        RigidBodyAddTorque,             "AddTorque(torque: Vec3, mode?: string): void",
             "A torque. Only 'Force' and 'Impulse' are meaningful here; either of the other two raises",																																												"e.RigidBody:AddTorque(Vec3(0, 10, 0))"                   },
			{ "RigidBody",           "GetLinearVelocity",         ComponentMemberKind::Method,        RigidBodyGetLinearVelocity,     "GetLinearVelocity(): Vec3",
             "The body's velocity in m/s, taken from the simulation",																																																				   "local v = e.RigidBody:GetLinearVelocity()"               },
			{ "RigidBody",           "SetLinearVelocity",         ComponentMemberKind::Method,        RigidBodySetLinearVelocity,
             "SetLinearVelocity(velocity: Vec3): void",																																   "Sets the velocity outright, keeping the body dynamic. Raises on a body that is not dynamic",
             "e.RigidBody:SetLinearVelocity(Vec3(0, 0, 5))"																																																																					   },
			{ "RigidBody",           "GetAngularVelocity",        ComponentMemberKind::Method,        RigidBodyGetAngularVelocity,    "GetAngularVelocity(): Vec3",
             "The body's spin in degrees per second",																																																								   "local spin = e.RigidBody:GetAngularVelocity()"           },
			{ "RigidBody",           "SetAngularVelocity",        ComponentMemberKind::Method,        RigidBodySetAngularVelocity,
             "SetAngularVelocity(velocity: Vec3): void",																																  "Sets the spin in degrees per second, keeping the body dynamic",
             "e.RigidBody:SetAngularVelocity(Vec3(0, 90, 0))"																																																																					 },
			{ "RigidBody",           "MovePosition",              ComponentMemberKind::Method,        RigidBodyMovePosition,          "MovePosition(position: Vec3): void",
             "Asks for a position for the next step. The body travels there under physics rather than being "
				"teleported, which is what keeps contacts correct",																																																					 "e.RigidBody:MovePosition(Vec3(0, 1, 0))"                 },
			{ "RigidBody",           "MoveRotation",              ComponentMemberKind::Method,        RigidBodyMoveRotation,          "MoveRotation(rotation: Quat): void",
             "Asks for a rotation for the next step, the way MovePosition does for a position",																																														 "e.RigidBody:MoveRotation(Quat(0, 0, 0, 1))"              },
			{ "RigidBody",           "IsSleeping",                ComponentMemberKind::Method,        RigidBodyIsSleeping,            "IsSleeping(): boolean",
             "Whether the body has come to rest and stopped being simulated",																																																		   "if e.RigidBody:IsSleeping() then"                        },
			{ "RigidBody",           "WakeUp",                    ComponentMemberKind::Method,        RigidBodyWakeUp,                "WakeUp(): void",
             "Takes a sleeping body out of sleep so it simulates again",																																																				"e.RigidBody:WakeUp()"                                    },
			{ "RigidBody",           "Sleep",                     ComponentMemberKind::Method,        RigidBodySleep,                 "Sleep(): void",
             "Puts the body to rest now, whatever its velocity",																																																						"e.RigidBody:Sleep()"                                     },
			{ "RigidBody",           "GetMass",                   ComponentMemberKind::Method,        RigidBodyGetMass,               "GetMass(): number",                                "The body's mass in kilograms",
             "local kg = e.RigidBody:GetMass()"																																																																								   },
			{ "RigidBody",           "SetMass",                   ComponentMemberKind::Method,        RigidBodySetMass,               "SetMass(mass: number): void",
             "Sets the mass in kilograms, in [0.001, 1000000]. A mass outside it raises",																																															   "e.RigidBody:SetMass(2.5)"                                },

			// Section 9.6.7's CharacterController.
			{ "CharacterController", "Move",                      ComponentMemberKind::Method,        CharacterMove,                  "Move(velocity: Vec3): void",
             "Asks for a movement for the next fixed step. The vertical component is ignored: gravity is the "
				"character's own",																																																													  "e.CharacterController:Move(Vec3(0, 0, 5))"               },
			{ "CharacterController", "Jump",                      ComponentMemberKind::Method,        CharacterJump,                  "Jump(speed: number): boolean",
             "Asks to jump at `speed` m/s. The answer is whether the character was grounded when it was asked, "
				"not whether it jumped",																																																												"if e.CharacterController:Jump(6.0) then"                 },
			{ "CharacterController", "SetVelocity",               ComponentMemberKind::Method,        CharacterSetVelocity,           "SetVelocity(velocity: Vec3): void",
             "Sets the velocity the character moves under from the next step on, in m/s",																																															   "e.CharacterController:SetVelocity(Vec3(0, 0, 4))"        },
			{ "CharacterController", "IsGrounded",                ComponentMemberKind::Method,        CharacterIsGrounded,            "IsGrounded(): boolean",
             "Whether the character is standing on something",																																																						  "if e.CharacterController:IsGrounded() then"              },
			{ "CharacterController", "GetGroundNormal",           ComponentMemberKind::Method,        CharacterGetGroundNormal,       "GetGroundNormal(): Vec3",
             "The normal of what it stands on, or a zero vector "
				"when it is not grounded",																																																											  "local n = e.CharacterController:GetGroundNormal()"       },
			{ "CharacterController", "GetVelocity",               ComponentMemberKind::Method,        CharacterGetVelocity,           "GetVelocity(): Vec3",
             "The character's current velocity in m/s, gravity included",																																																			   "local v = e.CharacterController:GetVelocity()"           },

			// Section 9.6.7's AudioSource.
			{ "AudioSource",         "Play",                      ComponentMemberKind::Method,        AudioSourcePlay,                "Play(): void",                                     "Starts the clip from the beginning",
             "e.AudioSource:Play()"																																																																											   },
			{ "AudioSource",         "Stop",                      ComponentMemberKind::Method,        AudioSourceStop,                "Stop(): void",                                     "Stops the clip and resets its position",
             "e.AudioSource:Stop()"																																																																											   },
			{ "AudioSource",         "Pause",                     ComponentMemberKind::Method,        AudioSourcePause,               "Pause(): void",                                    "Pauses playback where it is",
             "e.AudioSource:Pause()"																																																																											  },
			{ "AudioSource",         "Resume",                    ComponentMemberKind::Method,        AudioSourceResume,              "Resume(): void",                                   "Continues a paused clip",
             "e.AudioSource:Resume()"																																																																											 },
			{ "AudioSource",         "IsPlaying",                 ComponentMemberKind::Method,        AudioSourceIsPlaying,           "IsPlaying(): boolean",
             "Whether the clip is playing right now",																																																								   "if e.AudioSource:IsPlaying() then"                       },
			{ "AudioSource",         "IsPaused",                  ComponentMemberKind::Method,        AudioSourceIsPaused,            "IsPaused(): boolean",
             "Whether playback is paused",																																																											  "if e.AudioSource:IsPaused() then"                        },
			{ "AudioSource",         "Seek",                      ComponentMemberKind::Method,        AudioSourceSeek,                "Seek(seconds: number): void",
             "Moves playback to `seconds`, clamped to the clip's length",																																																			   "e.AudioSource:Seek(0.5)"                                 },
			{ "AudioSource",         "GetPlaybackPosition",       ComponentMemberKind::Method,        AudioSourceGetPlaybackPosition,
             "GetPlaybackPosition(): number",																																			 "How far into the clip playback is, in seconds",
             "local t = e.AudioSource:GetPlaybackPosition()"																																																																					  },
			{ "AudioSource",         "GetLength",                 ComponentMemberKind::Method,        AudioSourceGetLength,           "GetLength(): number",
             "The clip's length in seconds",																																																											"local len = e.AudioSource:GetLength()"                   },
		};

		// ---- the proxies ----

		// Whether a field's type has a Lua form at all. ToFieldValue and PushField
		// below are the two halves of the conversion, and this is exactly the set of
		// types they cover: an asset reference, an entity reference, a list of
		// UUIDs, a bvec3 and anything a game registers as Custom have no Lua
		// spelling yet (09 section 9.5.5), so no flag can make one visible. The three
		// places that decide -- describe, read, write -- ask this one function, so
		// the rule cannot drift between them.
		[[nodiscard]] bool HasScriptForm(FieldType type)
		{
			switch (type)
			{
				case FieldType::Bool:
				case FieldType::Int32:
				case FieldType::UInt32:
				case FieldType::Float:
				case FieldType::Vec2:
				case FieldType::Vec3:
				case FieldType::Vec4:
				case FieldType::Quat:
				case FieldType::Color3:
				case FieldType::Color4:
				case FieldType::String:
				case FieldType::Enum:
					return true;
				default:
					return false;
			}
		}

		// Section 9.5.3 step 5: every field access is a coverage hit on the
		// (Component, Field, PropertyRead|PropertyWrite) entry DescribeComponentFields
		// described. A session bound without a registry -- the schema scratch state --
		// counts nothing, which is the same rule 9.5.1 gives every other binding.
		void HitFieldAccess(const ComponentDescriptor& component, const FieldDescriptor& field, ScriptApiKind kind)
		{
			if (g_Registry == nullptr) return;
			g_Registry->Hit(g_Registry->FindID(component.Name, field.Name, kind));
		}

		// Section 9.5.3 step 1: the component's own members are looked up before its
		// reflected fields, so a method and a field of the same name cannot both
		// answer. A linear walk of a table of a dozen entries is cheaper than the map
		// a lookup table would need maintaining.
		[[nodiscard]] const ComponentMember* FindComponentMember(
			std::string_view component, std::string_view name, ComponentMemberKind kind)
		{
			for (const ComponentMember& member : ComponentMembers)
			{
				if (member.Component == component && member.Name == name && member.Kind == kind) return &member;
			}
			return nullptr;
		}

		// What __index answers with: a method, or a script-only property.
		[[nodiscard]] const ComponentMember* FindReadableComponentMember(std::string_view component, std::string_view name)
		{
			const ComponentMember* const method = FindComponentMember(component, name, ComponentMemberKind::Method);
			return method != nullptr ? method : FindComponentMember(component, name, ComponentMemberKind::PropertyRead);
		}

		[[nodiscard]] std::uint32_t ComponentMemberID(const ComponentMember& member)
		{
			return g_Registry->FindID(member.Component, member.Name, ScriptApiKindOf(member.Kind));
		}

		// Section 9.5.6 counts a call against the entry the reference describes, which
		// for a component member is the (Component, Name, Method|Property) entry
		// DescribeComponentMembers writes from the same table.
		void HitComponentMember(const ComponentMember& member)
		{
			if (g_Registry == nullptr) return;
			g_Registry->Hit(ComponentMemberID(member));
		}

		// A method as a callable a script can call. Section 9.6.7 writes them
		// `t:GetWorldPosition()`, so __index answers with something callable and the
		// call hands the proxy back as the first argument. The callable is the
		// instrumented one, so the hit is the call's and not the lookup's.
		void PushComponentMember(lua_State* state, const ComponentMember& member)
		{
			if (g_Registry == nullptr)
			{
				// The scratch state that parses a schema has no session to count
				// against, and 9.5.1 binds the same callables uncounted there.
				lua_pushcfunction(state, member.Function);
				return;
			}
			ScriptPushFunction(state, member.Function, ComponentMemberID(member), *g_Registry);
		}

		// The type of the value at `index`, or null. Both proxies answer to it.
		void* ProxyTypeOf(lua_State* state, int index, const char* metatableName)
		{
			if (lua_getmetatable(state, index) == 0) return nullptr;
			lua_getfield(state, -1, "__name");
			const bool match = lua_isstring(state, -1) != 0 && std::string_view{ lua_tostring(state, -1) } == metatableName;
			lua_pop(state, 2);
			return match ? lua_touserdata(state, index) : nullptr;
		}

		ScriptEntity* EntityAt(lua_State* state, int index)
		{
			return static_cast<ScriptEntity*>(ProxyTypeOf(state, index, EntityMetatable));
		}

		ComponentProxy* ProxyAt(lua_State* state, int index)
		{
			return static_cast<ComponentProxy*>(ProxyTypeOf(state, index, ProxyMetatable));
		}

		// "Player#9f3c0a1b22e4d5f6", the form every message of section 9.5.3 uses.
		std::string LabelOf(const ScriptEntity& entity)
		{
			return entity.Name + "#" + entity.ID.ToString();
		}

		void PushLive(lua_State* state, const Entity& entity)
		{
			PushEntity(state, entity.GetScene(), entity.GetHandle(), entity.GetUUID(), entity.GetName());
		}

		// The proxy of an entity's component, or nil when it does not carry one.
		// Section 9.6.6's `e.<Component>` is exactly this.
		bool PushProxyIfExists(lua_State* state, const Entity& entity, const ComponentDescriptor& descriptor)
		{
			if (!entity.IsValid() || descriptor.Has == nullptr || !descriptor.Has(entity))
			{
				lua_pushnil(state);
				return false;
			}
			PushComponentProxy(state,
				ComponentProxy{
					.Owner =
						ScriptEntity{
									 .Context = entity.GetScene(), .Handle = entity.GetHandle(), .ID = entity.GetUUID(), .Name = entity.GetName() },
					.Descriptor = &descriptor
            });
			return true;
		}

		// ---- resolving, section 9.5.3 ----

		Entity ResolveEntity(lua_State* state, int index)
		{
			ScriptEntity* const entity = EntityAt(state, index);
			if (entity == nullptr || entity->Context == nullptr)
			{
				// Section 9.5.3's message, word for word: the name comes from the
				// cache in the userdata, because a destroyed entity has no component
				// left to ask. The cache is the only thing that still names an entity
				// the scene has let go of.
				ScriptRaise(
					state, "Entity '%s' has been destroyed", (entity != nullptr ? LabelOf(*entity) : std::string("<none>")).c_str());
			}

			// The UUID is the identity. A recycled EnTT handle names a different
			// entity and a script holding the old one must never see the new one's
			// data; Entity::IsValid is what also says "not pending destroy".
			const Entity live = entity->Context->FindEntityByUUID(entity->ID);
			if (!live.IsValid() || live.GetHandle() != entity->Handle)
			{
				ScriptRaise(state, "Entity '%s' has been destroyed", LabelOf(*entity).c_str());
			}
			return live;
		}

		Entity SelfEntity(lua_State* state)
		{
			return ResolveEntity(state, 1);
		}

		// The proxy of a component method's receiver. A method belongs to one
		// component and is reachable only through that component's proxy, so a call
		// on anything else -- `transform.Translate(delta)` where the method wants
		// `transform:Translate(delta)` -- is a script error and says so, rather than
		// dereferencing nothing.
		const ComponentProxy& RequireProxy(lua_State* state, std::string_view method)
		{
			const ComponentProxy* const proxy = ProxyAt(state, 1);
			if (proxy == nullptr || proxy->Descriptor == nullptr)
			{
				ScriptRaise(state, "%.*s: must be called on a component, as in entity.Transform:%.*s(...); got a %s",
					static_cast<int>(method.size()), method.data(), static_cast<int>(method.size()), method.data(),
					luaL_typename(state, 1));
			}
			return *proxy;
		}

		// The component behind the proxy, or the raise of section 9.5.3 step 2.
		// A proxy resolves its owner itself: the value at `index` is the proxy
		// userdata, whose metatable is not the entity's.
		Entity ResolveOwner(lua_State* state, const ComponentProxy& proxy)
		{
			const std::string label = LabelOf(proxy.Owner);
			const Entity live = proxy.Owner.Context != nullptr ? proxy.Owner.Context->FindEntityByUUID(proxy.Owner.ID) : Entity{};
			if (!live.IsValid() || live.GetHandle() != proxy.Owner.Handle)
			{
				ScriptRaise(state, "Entity '%s' has been destroyed", label.c_str());
			}
			return live;
		}

		void* RequireComponent(lua_State* state, const ComponentProxy& proxy)
		{
			const Entity entity = ResolveOwner(state, proxy);
			const std::string_view name =
				proxy.Descriptor != nullptr ? std::string_view{ proxy.Descriptor->Name } : std::string_view{ "Component" };
			const std::string label = LabelOf(proxy.Owner);
			if (proxy.Descriptor == nullptr || proxy.Descriptor->TryGet == nullptr)
			{
				ScriptRaise(state, "%.*s was removed from entity '%s'", static_cast<int>(name.size()), name.data(), label.c_str());
			}
			void* const storage = proxy.Descriptor->TryGet(entity);
			if (storage == nullptr)
			{
				ScriptRaise(state, "%.*s was removed from entity '%s'", static_cast<int>(name.size()), name.data(), label.c_str());
			}
			return storage;
		}

		// The component the string argument names, or a raise naming it.
		const ComponentDescriptor* RequireDescriptor(lua_State* state, std::string_view what)
		{
			const std::string_view name = luaL_checkstring(state, 2);
			const ComponentDescriptor* const descriptor = ComponentRegistry::FindByName(name);
			if (descriptor == nullptr)
			{
				ScriptRaise(state, "%.*s: unknown component '%.*s'", static_cast<int>(what.size()), what.data(),
					static_cast<int>(name.size()), name.data());
			}
			return descriptor;
		}

		// ---- field conversion, section 9.5.5 ----

		// The Lua value at `index` as the JSON a FieldDescriptor decodes. This is a
		// spelling change and not a second conversion: the number, the enum name and
		// the vector components go out unchanged, so everything ComponentRegistry
		// rejects is rejected for the same reason it would be in the inspector.
		nlohmann::ordered_json ToFieldValue(lua_State* state, int index, const FieldDescriptor& field)
		{
			switch (field.Type)
			{
				case FieldType::Bool:
					return lua_toboolean(state, index) != 0;
				case FieldType::Int32:
					return static_cast<int32_t>(lua_tointeger(state, index));
				case FieldType::UInt32:
					return static_cast<uint32_t>(lua_tointeger(state, index));
				case FieldType::Float:
					return static_cast<float>(lua_tonumber(state, index));
				case FieldType::Enum:
				case FieldType::String:
					return std::string(luaL_checkstring(state, index));
				default:
					break;
			}

			// A vector, colour or rotation: the value types of section 9.6.2 are the
			// only way a script spells one. The array is built from a vector of
			// doubles rather than a braced list of floats, because
			// `ordered_json{ { a, b, c } }` reads as a one-element array of arrays
			// and DecodeField then says the value is not an array.
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components)) return nlohmann::ordered_json{};
			const std::size_t count = components.size() < 3 ? components.size() : 3;
			const std::vector<double> array(components.begin(), components.begin() + static_cast<std::ptrdiff_t>(count));
			// Vec4, Color4 and Quat take all four, and for a quaternion the order is
			// [x, y, z, w] because that is 03 section 3.11.3's.
			if (field.Type == FieldType::Vec4 || field.Type == FieldType::Color4 || field.Type == FieldType::Quat)
			{
				return nlohmann::ordered_json(std::vector<double>{ components.begin(), components.end() });
			}
			return nlohmann::ordered_json(array);
		}

		// Pushes a reflected value the way section 9.5.5's read column spells it.
		void PushField(lua_State* state, const FieldDescriptor& field, const void* component)
		{
			const FieldValue value = field.Get(component);
			switch (field.Type)
			{
				case FieldType::Vec2:
				{
					const glm::vec2 held = std::get<glm::vec2>(value);
					const std::vector<float> components{ held.x, held.y };
					PushScriptValue(state, "Vec2", components);
					return;
				}
				case FieldType::Vec3:
				{
					const glm::vec3 held = std::get<glm::vec3>(value);
					const std::vector<float> components{ held.x, held.y, held.z };
					PushScriptValue(state, "Vec3", components);
					return;
				}
				case FieldType::Vec4:
				{
					const glm::vec4 held = std::get<glm::vec4>(value);
					const std::vector<float> components{ held.x, held.y, held.z, held.w };
					PushScriptValue(state, "Vec4", components);
					return;
				}
				case FieldType::Color3:
				case FieldType::Color4:
				{
					// A colour always reads as four components, so a Color3 field
					// reports the opaque alpha the type table gives it. The field's
					// type picks the alternative first: a Color4 field holds a
					// glm::vec4, and asking the variant for a glm::vec3 it does not
					// carry throws rather than returning anything.
					std::vector<float> components;
					if (field.Type == FieldType::Color4)
					{
						const glm::vec4 wide = std::get<glm::vec4>(value);
						components = { wide.x, wide.y, wide.z, wide.w };
					}
					else
					{
						const glm::vec3 held = std::get<glm::vec3>(value);
						components = { held.x, held.y, held.z, 1.0f };
					}
					PushScriptValue(state, "Color", components);
					return;
				}
				case FieldType::Quat:
				{
					const glm::quat held = std::get<glm::quat>(value);
					// QuatValue is (x, y, z, w) and glm::quat is (w, x, y, z). This is
					// the one difference that costs a reader a day.
					const std::vector<float> components{ held.x, held.y, held.z, held.w };
					PushScriptValue(state, "Quat", components);
					return;
				}
				case FieldType::Bool:
					lua_pushboolean(state, std::get<bool>(value) ? 1 : 0);
					return;
				case FieldType::Int32:
					lua_pushinteger(state, std::get<int32_t>(value));
					return;
				case FieldType::UInt32:
					lua_pushinteger(state, static_cast<std::int64_t>(std::get<uint32_t>(value)));
					return;
				case FieldType::Float:
					lua_pushnumber(state, static_cast<double>(std::get<float>(value)));
					return;
				case FieldType::String:
					lua_pushstring(state, std::get<std::string>(value).c_str());
					return;
				case FieldType::Enum:
				{
					// A field of an enum type carries its names in Meta. An index
					// outside them is a corrupted component, and the number is more use
					// to whoever reads the log than a raise here.
					const int32_t raw = std::get<int32_t>(value);
					const std::span<const std::string_view> names = field.Meta.EnumNames;
					if (raw >= 0 && static_cast<std::size_t>(raw) < names.size())
					{
						lua_pushstring(state, names[static_cast<std::size_t>(raw)].data());
					}
					else
					{
						lua_pushinteger(state, raw);
					}
					return;
				}
				default:
					// An asset handle and a list of entity references have no Lua form
					// until the Assets module of 09 section 9.6.9 exists; the field is
					// not installed for those, so this is unreachable rather than a
					// silent nil.
					BS_CORE_ASSERT(false, "FieldType {} has no Lua form", static_cast<int>(field.Type));
					lua_pushnil(state);
					return;
			}
		}

		// ---- the field write ----

		bool WriteField(lua_State* state, const ComponentProxy& proxy, const FieldDescriptor& field, int valueIndex)
		{
			const std::string_view component =
				proxy.Descriptor != nullptr ? std::string_view{ proxy.Descriptor->Name } : std::string_view{ "Component" };
			void* const storage = RequireComponent(state, proxy);

			const nlohmann::ordered_json jsonValue = ToFieldValue(state, valueIndex, field);
			std::string problem;
			// The problem string DecodeField builds already names the field, which
			// is what 09 section 9.5.5's error column gives.
			if (const Result<FieldValue> decoded = ComponentRegistry::DecodeField(field, jsonValue, problem); !decoded)
			{
				ScriptRaise(state, "%s", problem.c_str());
			}

			// One field, one patch: ApplyPatch is what validates, clamps and runs
			// the setters, so a script gets the editor's rules without repeating
			// them (09 section 9.5.5).
			nlohmann::ordered_json patch = nlohmann::ordered_json::object();
			patch[field.Name] = jsonValue;
			const Result<PatchResult> applied = ComponentRegistry::ApplyPatch(*proxy.Descriptor, storage, patch, PatchSource::Script);
			if (!applied)
			{
				ScriptRaise(state, "%.*s.%.*s: %s", static_cast<int>(component.size()), component.data(),
					static_cast<int>(field.Name.size()), field.Name.c_str(), applied.GetError().Message.c_str());
			}

			if (proxy.Descriptor->OnChanged != nullptr && !applied.GetValue().ChangedFields.empty())
			{
				const Entity owner = ResolveOwner(state, proxy);
				proxy.Descriptor->OnChanged(*owner.GetScene(), owner, applied.GetValue().ChangedFields);
			}
			return true;
		}

		// The entity the proxy sits on, rebuilt for a call that has to add a
		// component to it.
		ComponentProxy ProxyOf(const Entity& entity, const ComponentDescriptor& descriptor)
		{
			return ComponentProxy{
				.Owner =
					ScriptEntity{
								 .Context = entity.GetScene(), .Handle = entity.GetHandle(), .ID = entity.GetUUID(), .Name = entity.GetName() },
				.Descriptor = &descriptor
			};
		}

		// Puts a script instance table on the stack. The instance holds the
		// reference, so the push copies the table into the state rather than keeping
		// a reference of its own (09 section 9.3.1).
		void PushScriptTable(lua_State* state, const sol::table& self)
		{
			const sol::object object(state, self);
			object.push(state);
		}

		// ---- the Entity API, section 9.6.6 ----

		int IsValidEntity(lua_State* state)
		{
			const ScriptEntity* const entity = EntityAt(state, 1);
			// Deliberately does not raise: a destroyed entity is the one value a
			// script has to be able to ask about.
			const bool valid = entity != nullptr && entity->Context != nullptr && entity->Context->FindEntityByUUID(entity->ID).IsValid();
			lua_pushboolean(state, valid ? 1 : 0);
			return 1;
		}

		int IsActiveEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			lua_pushboolean(state, entity.IsActive() ? 1 : 0);
			return 1;
		}

		int IsActiveSelfEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			lua_pushboolean(state, entity.IsActiveSelf() ? 1 : 0);
			return 1;
		}

		int SetActiveEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			entity.SetActive(lua_toboolean(state, 2) != 0);
			return 0;
		}

		int HasComponentEntity(lua_State* state)
		{
			const Entity entity = SelfEntity(state);
			const ComponentDescriptor* const descriptor = RequireDescriptor(state, "HasComponent");
			const bool present = descriptor->Has != nullptr && descriptor->Has(entity);
			lua_pushboolean(state, present ? 1 : 0);
			return 1;
		}

		int GetComponentEntity(lua_State* state)
		{
			const Entity entity = SelfEntity(state);
			const ComponentDescriptor* const descriptor = RequireDescriptor(state, "GetComponent");
			if (!PushProxyIfExists(state, entity, *descriptor))
			{
				ScriptRaise(state, "GetComponent: entity '%s' has no %.*s", entity.GetName().c_str(),
					static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
			}
			return 1;
		}

		int AddComponentEntity(lua_State* state)
		{
			const Entity entity = SelfEntity(state);
			const ComponentDescriptor* const descriptor = RequireDescriptor(state, "AddComponent");
			if (descriptor->Add == nullptr)
			{
				ScriptRaise(state, "AddComponent: %.*s cannot be added by name", static_cast<int>(descriptor->Name.size()),
					descriptor->Name.c_str());
			}
			if (descriptor->Has != nullptr && descriptor->Has(entity))
			{
				// Adding a second time would reset the fields of the component a
				// script may already hold a proxy to, so it is a programming error
				// rather than a no-op (05 section 5.1.1).
				ScriptRaise(state, "AddComponent: entity '%s' already has %.*s", entity.GetName().c_str(),
					static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
				return 0;
			}
			if (lua_istable(state, 3))
			{
				// Every key is checked before anything is written, so a table the
				// script got wrong leaves no half-configured component behind: the
				// call either configures the component or raises as if it had not
				// been called at all.
				lua_pushnil(state);
				while (lua_next(state, 3) != 0)
				{
					const std::string_view key = luaL_checkstring(state, -2);
					const FieldDescriptor* const field = descriptor->FindField(key);
					if (field == nullptr)
					{
						lua_pop(state, 1);
						ScriptRaise(state, "AddComponent: %.*s has no field '%.*s'", static_cast<int>(descriptor->Name.size()),
							descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
					}
					// A field a script cannot see is not a field of the component, so
					// the fields table refuses it exactly as the proxy does (section
					// 9.5.3 step 1). Writing an asset reference through here used to
					// reach the field as null, which decoded as an invalid handle: the
					// entity was created, nothing raised, and it simply drew nothing.
					// An asset belongs to the prefab the script instantiates.
					if (!HasScriptForm(field->Type))
					{
						lua_pop(state, 1);
						ScriptRaise(state, "%.*s has no field or method '%.*s'", static_cast<int>(descriptor->Name.size()),
							descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
					}
					lua_pop(state, 1);
				}
			}
			descriptor->Add(entity);

			if (lua_istable(state, 3))
			{
				// The fields table is applied field by field through WriteField, so
				// a value a component clamps is clamped here exactly as it is when
				// the script writes it later. -2 is the value: lua_next leaves the
				// key at -2 and the value at -1.
				lua_pushnil(state);
				while (lua_next(state, 3) != 0)
				{
					const std::string_view key = luaL_checkstring(state, -2);
					const FieldDescriptor* const field = descriptor->FindField(key);
					const ComponentProxy fresh = ProxyOf(entity, *descriptor);
					if (!WriteField(state, fresh, *field, -1))
					{
						lua_pop(state, 1);
						return 0;
					}
					lua_pop(state, 1);
				}
			}
			PushProxyIfExists(state, entity, *descriptor);
			return 1;
		}

		int RemoveComponentEntity(lua_State* state)
		{
			const Entity entity = SelfEntity(state);
			const ComponentDescriptor* const descriptor = RequireDescriptor(state, "RemoveComponent");
			if (descriptor->Remove == nullptr)
			{
				ScriptRaise(
					state, "RemoveComponent: %.*s cannot be removed", static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
			}
			if (descriptor->Has != nullptr && !descriptor->Has(entity))
			{
				ScriptRaise(state, "RemoveComponent: entity '%s' has no %.*s", entity.GetName().c_str(),
					static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
			}
			descriptor->Remove(entity);
			return 0;
		}

		int GetParentEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			const Entity parent = entity.GetParent();
			if (!parent.IsValid())
			{
				lua_pushnil(state);
				return 1;
			}
			PushLive(state, parent);
			return 1;
		}

		int SetParentEntity(lua_State* state)
		{
			const Entity entity = SelfEntity(state);
			const ScriptEntity* const argument = EntityAt(state, 2);
			if (argument == nullptr && !lua_isnil(state, 2))
			{
				ScriptRaise(state, "SetParent: expected an Entity or nil, got %s", lua_typename(state, lua_type(state, 2)));
			}

			// A nil argument is a legal detach, so the parent may be invalid;
			// SetParent is what says whether an entity is a valid parent at all.
			const Entity parent = argument == nullptr ? Entity{} : argument->Context->FindEntityByUUID(argument->ID);
			const Result<void> result = entity.GetScene()->SetParent(entity, parent);
			if (result.IsError()) ScriptRaise(state, "SetParent: %s", result.GetError().Message.c_str());
			return 0;
		}

		int GetChildrenEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			const std::vector<Entity> children = entity.GetChildren();
			lua_createtable(state, static_cast<int>(children.size()), 0);
			for (std::size_t index = 0; index < children.size(); ++index)
			{
				PushLive(state, children[index]);
				lua_rawseti(state, -2, static_cast<int>(index + 1));
			}
			return 1;
		}

		int FindChildEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			const std::string_view name = luaL_checkstring(state, 2);

			// Depth first, first match wins: 05 section 5.2.4 makes a pre-order walk
			// the observable order, and a script looking for a child by name expects
			// the same order the hierarchy shows.
			std::vector<Entity> pending = entity.GetChildren();
			for (std::size_t index = 0; index < pending.size();)
			{
				Entity child = pending[index++];
				if (child.GetName() == name)
				{
					PushLive(state, child);
					return 1;
				}
				const std::vector<Entity> grandchildren = child.GetChildren();
				pending.insert(pending.end(), grandchildren.begin(), grandchildren.end());
			}
			lua_pushnil(state);
			return 1;
		}

		int DestroyEntityMethod(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			// Marks and defers: the entity is gone at the end of the frame, which is
			// the only point at which a script still holding it can be told.
			entity.GetScene()->DestroyEntity(entity);
			return 0;
		}

		int GetScriptEntity(lua_State* state)
		{
			Entity entity = SelfEntity(state);
			ScriptInstance* const instance = g_Engine != nullptr ? g_Engine->GetInstance(entity) : nullptr;
			if (instance == nullptr || instance->IsDestroyed())
			{
				lua_pushnil(state);
				return 1;
			}
			PushScriptTable(state, instance->GetSelf());
			return 1;
		}

		// ---- component methods, section 9.6.7 ----

		// Two thresholds, both about "is there a direction at all": a target closer
		// than this is the position the entity is already at, and an up axis whose
		// cross with that direction is this short has no right-hand side.
		constexpr float DirectionEpsilon = 1.0e-6f;

		void PushVec3(lua_State* state, const glm::vec3& value)
		{
			const std::array<float, 3> components{
				{ value.x, value.y, value.z }
			};
			PushScriptValue(state, "Vec3", components);
		}

		void PushQuat(lua_State* state, const glm::quat& value)
		{
			// Section 9.2.2 writes a quaternion (x, y, z, w); glm's constructor and
			// its members are (w, x, y, z).
			const std::array<float, 4> components{
				{ value.x, value.y, value.z, value.w }
			};
			PushScriptValue(state, "Quat", components);
		}

		// The Transform a method of section 9.6.7 acts on: the component the proxy
		// names, on the entity the proxy is on. Null after a raise -- the method is
		// only reachable through a Transform proxy, and both the entity and the
		// component are checked before anything is read.
		TransformComponent* RequireTransform(lua_State* state, const ComponentProxy& proxy)
		{
			const Entity owner = ResolveOwner(state, proxy);
			if (!owner.IsValid()) return nullptr;
			void* const storage = RequireComponent(state, proxy);
			return storage != nullptr ? static_cast<TransformComponent*>(storage) : nullptr;
		}

		// The world matrix of the entity's parent chain, which is what turns a world
		// value into a local one. Scene::GetWorldTransform multiplies the chain
		// itself rather than reading a cache, so a read between two updates is
		// current (5.3.4) -- which is what a script calling this after setting a
		// parent needs.
		[[nodiscard]] glm::mat4 ParentWorldMatrix(Entity entity)
		{
			const Entity parent = entity.GetParent();
			return parent.IsValid() ? entity.GetScene()->GetWorldTransform(parent) : glm::mat4{ 1.0f };
		}

		// A world matrix split into the three things section 9.6.7 asks for. The
		// basis columns are the axes with the scale folded in, so their lengths are
		// the scales; a mirrored basis is put back to a rotation by moving the sign
		// into the scale, because casting a mirror to a quaternion answers with
		// something unrelated to any rotation.
		struct WorldDecomposition
		{
			glm::vec3 Translation{ 0.0f, 0.0f, 0.0f };
			glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 Scale{ 1.0f, 1.0f, 1.0f };
		};

		[[nodiscard]] WorldDecomposition DecomposeWorld(const glm::mat4& world)
		{
			WorldDecomposition result;
			result.Translation = glm::vec3{ world[3] };

			const glm::vec3 xAxis{ world[0] };
			const glm::vec3 yAxis{ world[1] };
			const glm::vec3 zAxis{ world[2] };
			glm::vec3 scale{ glm::length(xAxis), glm::length(yAxis), glm::length(zAxis) };
			result.Scale = scale;
			// A negative scale component mirrors the entity along that axis (5.2.2).
			// The mirror belongs to the scale, not to the rotation, so it goes back
			// into the scale before the basis is read.
			if (glm::determinant(glm::mat3{ xAxis, yAxis, zAxis }) < 0.0f) scale.x = -scale.x;

			// An axis of no length has no direction to read. A TransformComponent's
			// own scale cannot be one (5.2.2 clamps it) but a chain of parents can
			// make one, and the identity is the honest answer rather than a NaN from
			// dividing by nothing.
			if (glm::length(xAxis) == 0.0f || glm::length(yAxis) == 0.0f || glm::length(zAxis) == 0.0f) return result;

			const glm::vec3 safe{ scale.x != 0.0f ? scale.x : 1.0f, scale.y != 0.0f ? scale.y : 1.0f, scale.z != 0.0f ? scale.z : 1.0f };
			const glm::mat3 basis{ xAxis / safe.x, yAxis / safe.y, zAxis / safe.z };
			result.Rotation = glm::normalize(glm::quat_cast(basis));
			return result;
		}

		// --- reading arguments, section 9.5.4 ---

		// Every message names the method first, the way the value types name theirs
		// (`Vec3:Dot: expects a Vec3`), so a script sees which call was wrong.
		[[nodiscard]] bool ReadVec3(lua_State* state, int index, std::string_view method, glm::vec3& out)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Vec3" || components.size() != 3)
			{
				ScriptRaise(state, "Transform:%.*s: expects a Vec3, got %s", static_cast<int>(method.size()), method.data(),
					lua_typename(state, lua_type(state, index)));
			}
			out = glm::vec3{ components[0], components[1], components[2] };
			return true;
		}

		[[nodiscard]] bool ReadQuat(lua_State* state, int index, std::string_view method, glm::quat& out)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Quat" || components.size() != 4)
			{
				ScriptRaise(state, "Transform:%.*s: expects a Quat, got %s", static_cast<int>(method.size()), method.data(),
					lua_typename(state, lua_type(state, index)));
			}
			out = glm::quat{ components[3], components[0], components[1], components[2] };
			return true;
		}

		// The optional trailing "Local" or "World". Absent means Local, which is what
		// section 9.6.7 gives both methods; anything else is a wrong argument.
		[[nodiscard]] TransformSpace ReadSpace(lua_State* state, int index, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return TransformSpace::Local;
			const std::string_view space = luaL_checkstring(state, index);
			if (space == "Local") return TransformSpace::Local;
			if (space == "World") return TransformSpace::World;
			ScriptRaise(state, "Transform:%.*s: expects 'Local' or 'World', got '%.*s'", static_cast<int>(method.size()), method.data(),
				static_cast<int>(space.size()), space.data());
		}

		// The target of LookAt: a world point, or another entity's position.
		[[nodiscard]] bool ReadLookAtTarget(lua_State* state, int index, glm::vec3& out)
		{
			if (EntityAt(state, index) != nullptr)
			{
				const Entity live = ResolveEntity(state, index);
				if (!live.IsValid()) return false;
				// The target's own position, not its parent's: the chain is what
				// Scene::GetWorldTransform multiplies, and the entity at the end of
				// it is the point the script meant.
				out = glm::vec3{ live.GetScene()->GetWorldTransform(live)[3] };
				return true;
			}
			return ReadVec3(state, index, "LookAt", out);
		}

		// Every write goes through here so the scene hears about it: 5.3.5 asks every
		// path outside physics to call NotifyTransformChanged, and a script moving an
		// entity is exactly such a path.
		void CommitTransform(Entity owner)
		{
			owner.GetScene()->NotifyTransformChanged(owner);
		}

		int TransformEulerAnglesRead(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "EulerAngles"));
			if (transform == nullptr) return 0;
			PushVec3(state, EulerDegreesFromQuat(transform->Rotation));
			return 1;
		}

		int TransformEulerAnglesWrite(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "EulerAngles"));
			if (transform == nullptr) return 0;
			glm::vec3 degrees;
			if (!ReadVec3(state, 3, "EulerAngles", degrees)) return 0;
			transform->Rotation = QuatFromEulerDegrees(degrees);
			CommitTransform(ResolveOwner(state, RequireProxy(state, "EulerAngles")));
			return 0;
		}

		int GetWorldPosition(lua_State* state)
		{
			const Entity owner = ResolveOwner(state, RequireProxy(state, "world transform"));
			if (!owner.IsValid()) return 0;
			PushVec3(state, glm::vec3{ owner.GetScene()->GetWorldTransform(owner)[3] });
			return 1;
		}

		int GetWorldRotation(lua_State* state)
		{
			const Entity owner = ResolveOwner(state, RequireProxy(state, "world transform"));
			if (!owner.IsValid()) return 0;
			PushQuat(state, DecomposeWorld(owner.GetScene()->GetWorldTransform(owner)).Rotation);
			return 1;
		}

		int GetWorldScale(lua_State* state)
		{
			const Entity owner = ResolveOwner(state, RequireProxy(state, "world transform"));
			if (!owner.IsValid()) return 0;
			PushVec3(state, DecomposeWorld(owner.GetScene()->GetWorldTransform(owner)).Scale);
			return 1;
		}

		int SetWorldPosition(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "SetWorldPosition"));
			if (transform == nullptr) return 0;
			glm::vec3 target;
			if (!ReadVec3(state, 2, "SetWorldPosition", target)) return 0;
			const Entity owner = ResolveOwner(state, RequireProxy(state, "SetWorldPosition"));
			// The parent's inverse takes a world point into the parent's frame, which
			// is the frame Translation is written in (5.3.1).
			transform->Translation = glm::vec3{
				glm::inverse(ParentWorldMatrix(owner)) * glm::vec4{ target, 1.0f }
			};
			CommitTransform(owner);
			return 0;
		}

		int SetWorldRotation(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "SetWorldRotation"));
			if (transform == nullptr) return 0;
			glm::quat target;
			if (!ReadQuat(state, 2, "SetWorldRotation", target)) return 0;
			const Entity owner = ResolveOwner(state, RequireProxy(state, "SetWorldRotation"));
			const glm::quat parentRotation = DecomposeWorld(ParentWorldMatrix(owner)).Rotation;
			transform->Rotation = glm::normalize(glm::inverse(parentRotation) * target);
			CommitTransform(owner);
			return 0;
		}

		// GetForward, GetRight and GetUp are one rotation applied to one axis, so
		// they share all of it: read the world rotation and turn the axis. The world
		// rotation rather than the basis columns, so a scale never reaches the
		// answer -- section 9.6.7 promises unit length.
		void PushWorldAxis(lua_State* state, const glm::vec3& axis)
		{
			const Entity owner = ResolveOwner(state, RequireProxy(state, "world transform"));
			if (!owner.IsValid())
			{
				lua_pushnil(state);
				return;
			}
			const glm::quat rotation = DecomposeWorld(owner.GetScene()->GetWorldTransform(owner)).Rotation;
			PushVec3(state, rotation * axis);
		}

		int GetForward(lua_State* state)
		{
			// -Z, which is the way an entity faces (5.3.1).
			PushWorldAxis(state, glm::vec3{ 0.0f, 0.0f, -1.0f });
			return 1;
		}

		int GetRight(lua_State* state)
		{
			PushWorldAxis(state, glm::vec3{ 1.0f, 0.0f, 0.0f });
			return 1;
		}

		int GetUp(lua_State* state)
		{
			PushWorldAxis(state, glm::vec3{ 0.0f, 1.0f, 0.0f });
			return 1;
		}

		int LookAt(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "LookAt"));
			if (transform == nullptr) return 0;
			glm::vec3 target;
			if (!ReadLookAtTarget(state, 2, target)) return 0;
			glm::vec3 up{ 0.0f, 1.0f, 0.0f };
			if (!lua_isnoneornil(state, 3) && !ReadVec3(state, 3, "LookAt", up)) return 0;

			const Entity owner = ResolveOwner(state, RequireProxy(state, "LookAt"));
			const glm::vec3 eye{ owner.GetScene()->GetWorldTransform(owner)[3] };
			const glm::vec3 direction = target - eye;
			// Section 9.6.7: nothing to do when the target is where the entity
			// already is. There is no direction to face, and inventing one would
			// spin the entity for nothing.
			if (glm::length(direction) <= DirectionEpsilon) return 0;

			// The basis whose -Z faces the target: +Z away from it, +X to the right
			// of it. An up axis parallel to the direction has no right, so the caller
			// asked for a rotation that does not exist (9.5.4: a programmer mistake).
			const glm::vec3 zAxis = glm::normalize(-direction);
			const glm::vec3 cross = glm::cross(up, zAxis);
			if (glm::length(cross) <= DirectionEpsilon)
			{
				ScriptRaise(state, "Transform:LookAt: the up axis is parallel to the direction to the target");
			}
			const glm::vec3 xAxis = glm::normalize(cross);
			const glm::mat3 basis{ xAxis, glm::cross(zAxis, xAxis), zAxis };
			const glm::quat parentRotation = DecomposeWorld(ParentWorldMatrix(owner)).Rotation;
			transform->Rotation = glm::normalize(glm::inverse(parentRotation) * glm::quat_cast(basis));
			CommitTransform(owner);
			return 0;
		}

		int Translate(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "Translate"));
			if (transform == nullptr) return 0;
			glm::vec3 delta;
			if (!ReadVec3(state, 2, "Translate", delta)) return 0;
			const TransformSpace space = ReadSpace(state, 3, "Translate");
			if (space == TransformSpace::World)
			{
				transform->Translation += delta;
			}
			else
			{
				// Along the entity's own axes: the local rotation turns the delta into
				// the parent's frame, which is the frame Translation is written in.
				transform->Translation += transform->Rotation * delta;
			}
			CommitTransform(ResolveOwner(state, RequireProxy(state, "Translate")));
			return 0;
		}

		int Rotate(lua_State* state)
		{
			TransformComponent* const transform = RequireTransform(state, RequireProxy(state, "Rotate"));
			if (transform == nullptr) return 0;
			glm::vec3 degrees;
			if (!ReadVec3(state, 2, "Rotate", degrees)) return 0;
			const TransformSpace space = ReadSpace(state, 3, "Rotate");
			const glm::quat step = QuatFromEulerDegrees(degrees);
			if (space == TransformSpace::World)
			{
				// Section 9.6.7: worldRot = step * worldRot. The local rotation is
				// the world one with the parent's taken off, so the parent's rotation
				// moves between the two: local' = parent^-1 * step * parent * local.
				const Entity owner = ResolveOwner(state, RequireProxy(state, "Rotate"));
				const glm::quat parentRotation = DecomposeWorld(ParentWorldMatrix(owner)).Rotation;
				transform->Rotation = glm::normalize(glm::inverse(parentRotation) * step * parentRotation * transform->Rotation);
			}
			else
			{
				transform->Rotation = glm::normalize(transform->Rotation * step);
			}
			CommitTransform(ResolveOwner(state, RequireProxy(state, "Rotate")));
			return 0;
		}

		// The four conversions are one matrix and one vector, differing in whether
		// the matrix is inverted and whether the value carries a position. They
		// share the resolving and the reading, and nothing else.
		[[nodiscard]] bool Convert(lua_State* state, std::string_view method, bool inverse, bool point)
		{
			if (RequireTransform(state, RequireProxy(state, method)) == nullptr) return false;
			glm::vec3 value;
			if (!ReadVec3(state, 2, method, value)) return false;
			const Entity owner = ResolveOwner(state, RequireProxy(state, method));
			const glm::mat4 world = owner.GetScene()->GetWorldTransform(owner);
			if (point)
			{
				const glm::vec4 result = (inverse ? glm::inverse(world) : world) * glm::vec4{ value, 1.0f };
				PushVec3(state, glm::vec3{ result });
				return true;
			}
			// A direction has no position, so the translation column drops out and
			// only the basis is left. Its columns still carry the scale, which is why
			// this is not the same as TransformDirection on a unit vector: 9.6.7 asks
			// for the rotation only, so the basis is read as axes, not as scaled ones.
			const glm::vec3 xAxis{ world[0] };
			const glm::vec3 yAxis{ world[1] };
			const glm::vec3 zAxis{ world[2] };
			const glm::vec3 scale{ glm::length(xAxis), glm::length(yAxis), glm::length(zAxis) };
			const glm::vec3 safe{ scale.x != 0.0f ? scale.x : 1.0f, scale.y != 0.0f ? scale.y : 1.0f, scale.z != 0.0f ? scale.z : 1.0f };
			const glm::mat3 basis{ xAxis / safe.x, yAxis / safe.y, zAxis / safe.z };
			PushVec3(state, (inverse ? glm::transpose(basis) : basis) * value);
			return true;
		}

		int TransformPoint(lua_State* state)
		{
			return Convert(state, "TransformPoint", false, true) ? 1 : 0;
		}

		int InverseTransformPoint(lua_State* state)
		{
			return Convert(state, "InverseTransformPoint", true, true) ? 1 : 0;
		}

		int TransformDirection(lua_State* state)
		{
			return Convert(state, "TransformDirection", false, false) ? 1 : 0;
		}

		int InverseTransformDirection(lua_State* state)
		{
			return Convert(state, "InverseTransformDirection", true, false) ? 1 : 0;
		}

		// ---- metamethods ----

		// The `Entity` and the component proxy are userdata that hold a
		// `std::string` and a `ScriptEntity`, both placed with a placement new.
		// Lua frees the block but does not run a destructor, so without `__gc`
		// every name long enough to leave the small-string buffer leaks with it.
		int EntityGarbage(lua_State* state)
		{
			if (ScriptEntity* const entity = static_cast<ScriptEntity*>(lua_touserdata(state, 1)))
			{
				entity->~ScriptEntity();
			}
			return 0;
		}

		int ProxyGarbage(lua_State* state)
		{
			if (ComponentProxy* const proxy = static_cast<ComponentProxy*>(lua_touserdata(state, 1)))
			{
				proxy->~ComponentProxy();
			}
			return 0;
		}

		int EntityToString(lua_State* state)
		{
			const ScriptEntity* const entity = EntityAt(state, 1);
			const std::string label = entity != nullptr ? LabelOf(*entity) : std::string{ "Entity<?>" };
			lua_pushstring(state, label.c_str());
			return 1;
		}

		int EntityEquals(lua_State* state)
		{
			const ScriptEntity* const left = EntityAt(state, 1);
			const ScriptEntity* const right = EntityAt(state, 2);
			// Two proxies name the same entity when their UUIDs do, and only then:
			// an EnTT handle says nothing about identity.
			const bool same = left != nullptr && right != nullptr && left->ID.IsValid() && left->ID == right->ID;
			lua_pushboolean(state, same ? 1 : 0);
			return 1;
		}

		int EntityHash(lua_State* state)
		{
			const ScriptEntity* const entity = EntityAt(state, 1);
			if (entity == nullptr)
			{
				lua_pushliteral(state, "Entity");
				return 1;
			}
			// The same UUID has to hash the same, or an Entity used as a table key
			// would put one entity in twice under two proxies.
			lua_pushinteger(state, static_cast<std::int64_t>(entity->ID.GetValue()));
			return 1;
		}

		const EntityMember* FindEntityMember(std::string_view name)
		{
			for (const EntityMember& member : EntityApi)
			{
				if (member.Name == name) return &member;
			}
			return nullptr;
		}

		// Section 9.5.3 step 5 counts a hit against the (Entity, Name, Function)
		// entry DescribeScriptEntity writes from the same table, so the callable is
		// the instrumented one and the hit is the call's rather than the lookup's.
		void PushEntityMember(lua_State* state, const EntityMember& member)
		{
			if (g_Registry == nullptr)
			{
				lua_pushcfunction(state, member.Function);
				return;
			}
			ScriptPushFunction(state, member.Function, g_Registry->FindID("Entity", member.Name, ScriptApiKind::Function), *g_Registry);
		}

		// The entity's three own properties are not reflected fields, so they are
		// counted here rather than by HitFieldAccess.
		void HitEntityProperty(std::string_view name, ScriptApiKind kind)
		{
			if (g_Registry == nullptr) return;
			g_Registry->Hit(g_Registry->FindID("Entity", name, kind));
		}

		int EntityIndex(lua_State* state)
		{
			ScriptEntity* const self = EntityAt(state, 1);
			if (self == nullptr || self->Context == nullptr)
			{
				lua_pushnil(state);
				return 1;
			}
			const Entity entity = self->Context->FindEntityByUUID(self->ID);
			const std::string_view key = luaL_checkstring(state, 2);

			if (key == "ID")
			{
				// The cached UUID, not the entity's: it is the one thing that stays
				// true of a destroyed entity.
				HitEntityProperty("ID", ScriptApiKind::PropertyRead);
				lua_pushstring(state, self->ID.ToString().c_str());
				return 1;
			}
			if (key == "Name" || key == "Tag")
			{
				if (!entity.IsValid())
				{
					lua_pushnil(state);
					return 1;
				}
				HitEntityProperty(key, ScriptApiKind::PropertyRead);
				lua_pushstring(state, (key == "Name" ? entity.GetName() : entity.GetTag()).c_str());
				return 1;
			}
			if (const EntityMember* const member = FindEntityMember(key); member != nullptr)
			{
				PushEntityMember(state, *member);
				return 1;
			}
			// Section 9.5.3: `e.<Component>` is the proxy, and nil is "not on it".
			const ComponentDescriptor* const descriptor = ComponentRegistry::FindByName(key);
			if (descriptor != nullptr && entity.IsValid() && PushProxyIfExists(state, entity, *descriptor)) return 1;

			lua_pushnil(state);
			return 1;
		}

		int EntityNewIndex(lua_State* state)
		{
			ScriptEntity* const self = EntityAt(state, 1);
			if (self == nullptr || self->Context == nullptr) return 0;
			Entity entity = self->Context->FindEntityByUUID(self->ID);
			const std::string_view key = luaL_checkstring(state, 2);

			if (key == "Name" || key == "Tag")
			{
				const std::string_view value = luaL_checkstring(state, 3);
				HitEntityProperty(key, ScriptApiKind::PropertyWrite);
				if (key == "Name")
				{
					entity.SetName(value);
				}
				else
				{
					// Entity has no SetTag: the tag is a field of TagComponent and
					// the typed accessor is the way in. GetOrAdd because a script may
					// tag an entity that was never tagged.
					entity.GetOrAddComponent<TagComponent>().Tag = std::string(value);
				}
				return 0;
			}
			// A component is never assignable through the entity: `e.Transform = 5`
			// would replace a component, and 05 section 5.1.1 has no such operation.
			ScriptRaise(state, "Entity.%.*s is read-only", static_cast<int>(key.size()), key.data());
		}

		int ProxyToString(lua_State* state)
		{
			const ComponentProxy* const proxy = ProxyAt(state, 1);
			const std::string name =
				proxy != nullptr && proxy->Descriptor != nullptr ? proxy->Descriptor->Name : std::string{ "Component" };
			const std::string text = name + "(" + LabelOf(proxy != nullptr ? proxy->Owner : ScriptEntity{}) + ")";
			lua_pushstring(state, text.c_str());
			return 1;
		}

		int ProxyEquals(lua_State* state)
		{
			const ComponentProxy* const left = ProxyAt(state, 1);
			const ComponentProxy* const right = ProxyAt(state, 2);
			const bool same =
				left != nullptr && right != nullptr && left->Descriptor == right->Descriptor && left->Owner.ID == right->Owner.ID;
			lua_pushboolean(state, same ? 1 : 0);
			return 1;
		}

		int ProxyEntity(lua_State* state)
		{
			const ComponentProxy* const proxy = ProxyAt(state, 1);
			if (proxy == nullptr)
			{
				lua_pushnil(state);
				return 1;
			}
			PushEntity(state, proxy->Owner.Context, proxy->Owner.Handle, proxy->Owner.ID, proxy->Owner.Name);
			return 1;
		}

		int ProxyIndex(lua_State* state)
		{
			const ComponentProxy* const proxy = ProxyAt(state, 1);
			if (proxy == nullptr || proxy->Descriptor == nullptr)
			{
				lua_pushnil(state);
				return 1;
			}
			const std::string_view key = luaL_checkstring(state, 2);

			if (const ComponentMember* const member = FindReadableComponentMember(proxy->Descriptor->Name, key))
			{
				if (member->Kind == ComponentMemberKind::Method)
				{
					PushComponentMember(state, *member);
					return 1;
				}
				// A script-only property is read by reading the key, so the answer is
				// the value and the hit is this read.
				HitComponentMember(*member);
				return member->Function(state);
			}

			for (const FieldDescriptor& field : proxy->Descriptor->Fields)
			{
				if (field.Name != key) continue;
				if (!HasScriptForm(field.Type) || (field.Flags & FieldFlags::ScriptReadable) == FieldFlags::None) break;
				// Every field access re-resolves the component: the storage moved
				// the last time any component was added anywhere (section 9.5.3).
				void* const storage = RequireComponent(state, *proxy);
				HitFieldAccess(*proxy->Descriptor, field, ScriptApiKind::PropertyRead);
				PushField(state, field, storage);
				return 1;
			}
			// Section 9.5.3 step 3: an unknown key raises, naming the component. A
			// typo in a field name reading as nil is a bug that surfaces three
			// frames later somewhere else.
			ScriptRaise(state, "%.*s has no field or method '%.*s'", static_cast<int>(proxy->Descriptor->Name.size()),
				proxy->Descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
			return 0;
		}

		int ProxyNewIndex(lua_State* state)
		{
			const ComponentProxy* const proxy = ProxyAt(state, 1);
			if (proxy == nullptr || proxy->Descriptor == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);

			// A script-only property (section 9.6.7's `t.EulerAngles`) is not a
			// reflected field, so it is written by the table rather than by a patch.
			if (const ComponentMember* const member = FindComponentMember(proxy->Descriptor->Name, key, ComponentMemberKind::PropertyWrite))
			{
				HitComponentMember(*member);
				member->Function(state);
				return 0;
			}

			const FieldDescriptor* found = nullptr;
			for (const FieldDescriptor& field : proxy->Descriptor->Fields)
			{
				if (field.Name != key) continue;
				// Section 9.5.3 step 1: a field a script cannot see is not a field
				// of the proxy, so an unknown key and an invisible one raise the
				// same thing rather than one of them saying "read-only".
				if (!HasScriptForm(field.Type)) break;
				if ((field.Flags & (FieldFlags::ScriptReadable | FieldFlags::ScriptWritable)) == FieldFlags::None) break;
				found = &field;
				break;
			}
			if (found == nullptr)
			{
				ScriptRaise(state, "%.*s has no field or method '%.*s'", static_cast<int>(proxy->Descriptor->Name.size()),
					proxy->Descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
			}
			if ((found->Flags & FieldFlags::ReadOnly) != FieldFlags::None ||
				(found->Flags & FieldFlags::ScriptWritable) == FieldFlags::None)
			{
				ScriptRaise(state, "%.*s.%.*s is read-only", static_cast<int>(proxy->Descriptor->Name.size()),
					proxy->Descriptor->Name.c_str(), static_cast<int>(found->Name.size()), found->Name.c_str());
			}
			if (!WriteField(state, *proxy, *found, 3)) return 0;
			HitFieldAccess(*proxy->Descriptor, *found, ScriptApiKind::PropertyWrite);
			return 0;
		}

		// ---- the tables ----

	} // namespace

	bool DescribeScriptProxy(lua_State* state, const int index, std::string& kind, UUID& id, std::string& name, std::string& component)
	{
		if (ScriptEntity* const entity = EntityAt(state, index))
		{
			kind = "Entity";
			id = entity->ID;
			name = entity->Name;
			return true;
		}
		if (ComponentProxy* const proxy = ProxyAt(state, index))
		{
			kind = "Component";
			id = proxy->Owner.ID;
			name = proxy->Owner.Name;
			if (proxy->Descriptor != nullptr) component = proxy->Descriptor->Name;
			return true;
		}
		return false;
	}

	void PushEntity(lua_State* state, Scene* context, entt::entity handle, const UUID id, std::string_view name)
	{
		ScriptEntity* const data = static_cast<ScriptEntity*>(lua_newuserdata(state, sizeof(ScriptEntity)));
		new (data) ScriptEntity{ .Context = context, .Handle = handle, .ID = id, .Name = std::string(name) };
		luaL_setmetatable(state, EntityMetatable);
	}

	void PushComponentProxy(lua_State* state, const ComponentProxy& proxy)
	{
		ComponentProxy* const data = static_cast<ComponentProxy*>(lua_newuserdata(state, sizeof(ComponentProxy)));
		new (data) ComponentProxy{ .Owner = proxy.Owner, .Descriptor = proxy.Descriptor };
		luaL_setmetatable(state, ProxyMetatable);
	}

	Entity ReadEntity(lua_State* state, const int index, const std::string_view name)
	{
		ScriptEntity* const self = EntityAt(state, index);
		if (self == nullptr)
		{
			ScriptRaise(state, "%.*s: expected an Entity", static_cast<int>(name.size()), name.data());
		}
		// Section 9.5.3: an `Entity` names the entity by UUID, so the live one is the
		// scene's answer and never the handle the value carries.
		return self->Context != nullptr ? self->Context->FindEntityByUUID(self->ID) : Entity{};
	}

	// ---- binding ----

	const ComponentProxy* ScriptProxyAt(lua_State* state, int index)
	{
		return ProxyAt(state, index);
	}

	void BindScriptEntity(lua_State* state, ScriptEngine* engine, const ScriptApiRegistry* registry)
	{
		g_Registry = registry;
		g_Engine = engine;

		// The `Entity` userdata. Section 9.5.3 gives it metamethods rather than a
		// prototype table, because __index has to try three things in order: a
		// property, a method, then a component.
		if (luaL_newmetatable(state, EntityMetatable) == 1)
		{
			lua_pushstring(state, EntityMetatable);
			lua_setfield(state, -2, "__name");
			lua_pushcfunction(state, EntityToString);
			lua_setfield(state, -2, "__tostring");
			lua_pushcfunction(state, EntityEquals);
			lua_setfield(state, -2, "__eq");
			lua_pushcfunction(state, EntityIndex);
			lua_setfield(state, -2, "__index");
			lua_pushcfunction(state, EntityNewIndex);
			lua_setfield(state, -2, "__newindex");
			lua_pushcfunction(state, EntityHash);
			lua_setfield(state, -2, "__hash");
			lua_pushcfunction(state, EntityGarbage);
			lua_setfield(state, -2, "__gc");
		}
		lua_pop(state, 1);

		// The component proxy. Its own metatable, because section 9.5.3 gives it
		// different rules: a key it does not have raises instead of reading nil.
		if (luaL_newmetatable(state, ProxyMetatable) == 1)
		{
			lua_pushstring(state, ProxyMetatable);
			lua_setfield(state, -2, "__name");
			lua_pushcfunction(state, ProxyToString);
			lua_setfield(state, -2, "__tostring");
			lua_pushcfunction(state, ProxyEquals);
			lua_setfield(state, -2, "__eq");
			lua_pushcfunction(state, ProxyIndex);
			lua_setfield(state, -2, "__index");
			lua_pushcfunction(state, ProxyNewIndex);
			lua_setfield(state, -2, "__newindex");
			// A component can always reach back to the entity it is on, which is
			// what lets a class method take a proxy and still act on the entity.
			lua_pushcfunction(state, ProxyEntity);
			lua_setfield(state, -2, "Entity");
			lua_pushcfunction(state, ProxyGarbage);
			lua_setfield(state, -2, "__gc");
		}
		lua_pop(state, 1);
	}

	// ---- the reference ----

	// "<Component>.<Field>: <Type>", appended rather than chained so a signature is
	// one allocation.
	[[nodiscard]] std::string SignatureOf(std::string_view path, std::string_view type)
	{
		std::string signature;
		signature.reserve(path.size() + 2 + type.size());
		signature.append(path).append(": ").append(type);
		return signature;
	}

	// The literal an example writes, in the notation section 9.6.2 gives each type.
	[[nodiscard]] const char* ExampleValueOf(FieldType type)
	{
		switch (type)
		{
			case FieldType::Bool:
				return "true";
			case FieldType::Int32:
			case FieldType::UInt32:
				return "1";
			case FieldType::Float:
				return "1.0";
			case FieldType::Vec2:
				return "Vec2(1, 1)";
			case FieldType::Vec3:
			case FieldType::Color3:
				return "Vec3(1, 1, 1)";
			case FieldType::Vec4:
			case FieldType::Color4:
				return "Vec4(1, 1, 1, 1)";
			case FieldType::Quat:
				return "Quat.Identity";
			case FieldType::String:
				return "'text'";
			case FieldType::Enum:
				return "'First'";
			default:
				// HasScriptForm excluded every type this does not name, so this branch
				// is unreachable and says so rather than inventing an example.
				BS_CORE_ASSERT(false, "FieldType {} has no example", static_cast<int>(type));
				return "nil";
		}
	}

	// One entry per script-visible component field, in each direction the flags
	// allow. Section 9.5.3 step 5 wants a coverage hit per (Component, Field,
	// PropertyRead|PropertyWrite), and 9.5.1 wants every described thing to carry
	// a signature, a description and an example, so both are derived here from the
	// reflection table rather than written out: the tooltip is the description, and
	// the example is the access the section documents. A field a script cannot see
	// has no entry, so the two lists cannot drift apart.
	void DescribeComponentFields(ScriptApiRegistry& registry)
	{
		for (const ComponentDescriptor& component : ComponentRegistry::GetAll())
		{
			for (const FieldDescriptor& field : component.Fields)
			{
				const bool readable = (field.Flags & FieldFlags::ScriptReadable) != FieldFlags::None;
				const bool writable = (field.Flags & FieldFlags::ScriptWritable) != FieldFlags::None;
				if (!HasScriptForm(field.Type) || (!readable && !writable)) continue;

				const std::string type{ FieldTypeName(field.Type) };
				const std::string path = std::string(component.Name) + "." + field.Name;
				// Every field of section 5.2.2 carries a tooltip; a component
				// registered by a game and not by the engine may not, and a missing
				// description would trip Register's assert rather than degrade.
				std::string described;
				if (!field.Meta.Tooltip.empty())
				{
					described = field.Meta.Tooltip;
				}
				else
				{
					// Appended rather than chained, so one description is one
					// allocation and not four.
					described = path;
					described.append(" is a ").append(type).append(" field of ").append(component.Name).append(".");
				}

				if (readable)
				{
					ScriptApiEntry entry;
					entry.Module = std::string(component.Name);
					entry.Name = field.Name;
					entry.Kind = ScriptApiKind::PropertyRead;
					entry.Signature = SignatureOf(path, type);
					entry.Description = described;
					entry.Example = "local value = e." + path;
					registry.Register(std::move(entry));
				}
				if (writable)
				{
					ScriptApiEntry entry;
					entry.Module = std::string(component.Name);
					entry.Name = field.Name;
					entry.Kind = ScriptApiKind::PropertyWrite;
					entry.Signature = SignatureOf(path, type);
					entry.Description = described;
					entry.Example = "e." + path + " = " + ExampleValueOf(field.Type);
					registry.Register(std::move(entry));
				}
			}
		}
	}

	// One entry per hand-written component member, from the same table __index and
	// __newindex read, so the described list and the installed list are one list.
	// Section 9.6.7's methods are documented from that table rather than derived
	// from reflection: a method has no reflected field to take a tooltip from.
	void DescribeComponentMembers(ScriptApiRegistry& registry)
	{
		for (const ComponentMember& member : ComponentMembers)
		{
			ScriptApiEntry entry;
			entry.Module = std::string(member.Component);
			entry.Name = std::string(member.Name);
			entry.Kind = ScriptApiKindOf(member.Kind);
			entry.Signature = std::string(member.Signature);
			entry.Description = std::string(member.Description);
			entry.Example = std::string(member.Example);
			registry.Register(std::move(entry));
		}
	}

	void DescribeScriptEntity(ScriptApiRegistry& registry)
	{
		// The Entity API, which no reflection table describes.
		DescribeComponentFields(registry);
		DescribeComponentMembers(registry);
		// A writable property is described in both directions, the way a reflected
		// field is: reading `e.Name` is as much an access as writing one, and the
		// coverage of section 9.5.3 step 5 counts each separately.
		for (const EntityProperty& property : EntityProperties)
		{
			for (ScriptApiKind kind : { ScriptApiKind::PropertyRead, ScriptApiKind::PropertyWrite })
			{
				if (kind == ScriptApiKind::PropertyWrite && !property.Writable) continue;
				ScriptApiEntry entry;
				entry.Module = "Entity";
				entry.Name = std::string(property.Name);
				entry.Kind = kind;
				entry.Signature = std::string(property.Signature);
				entry.Description = std::string(property.Description);
				entry.Example = std::string(property.Example);
				registry.Register(std::move(entry));
			}
		}

		for (const EntityMember& member : EntityApi)
		{
			ScriptApiEntry entry;
			entry.Module = "Entity";
			entry.Name = std::string(member.Name);
			entry.Kind = ScriptApiKind::Function;
			entry.Signature = std::string(member.Signature);
			entry.Description = std::string(member.Description);
			entry.Example = std::string(member.Example);
			registry.Register(std::move(entry));
		}
	}
} // namespace Basalt::Scripting
