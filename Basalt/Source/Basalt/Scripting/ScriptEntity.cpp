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
#include "Basalt/Scene/Scene.h"
#include "ScriptApiBinding.h"
#include "ScriptClass.h"
#include "ScriptEngine.h"
#include "ScriptValueTypes.h"

#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <cstdarg>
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

		// luaL_error does not return -- it longjmps to the last lua_pcall -- but it
		// is declared to return int, so every binding that returns something other
		// than a count has to say what would come back. Every message of section
		// 9.5.3 goes through this instead.
		// Raises one of section 9.5.3's errors. Deliberately NOT marked
		// [[noreturn]], and deliberately nothing after the luaL_error: MSVC's
		// headers tell it luaL_error never returns, so a statement after that call
		// is unreachable code and /W4 /WX turns C4702 into a build failure, while
		// clang's do not, so a [[noreturn]] helper with no terminating statement is
		// -Winvalid-noreturn there. Neither compiler is wrong about the other's
		// headers, so the helper raises and returns, and every caller supplies the
		// value control would have reached with.
		void Raise(lua_State* state, const char* format, ...)
		{
			char buffer[1024];
			va_list arguments;
			va_start(arguments, format);
			std::vsnprintf(buffer, sizeof(buffer), format, arguments);
			va_end(arguments);
			luaL_error(state, "%s", buffer);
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
		int EntityIndex(lua_State* state);
		int EntityNewIndex(lua_State* state);
		int ProxyToString(lua_State* state);
		int ProxyEquals(lua_State* state);
		int ProxyEntity(lua_State* state);
		int ProxyIndex(lua_State* state);
		int ProxyNewIndex(lua_State* state);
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
				Raise(state, "Entity '%s' has been destroyed", (entity != nullptr ? LabelOf(*entity) : std::string("<none>")).c_str());
				// Raise does not come back, but it is not declared to, so the path
				// it would take returns an entity that is not there rather than
				// carrying on with a null cache.
				return Entity{};
			}

			// The UUID is the identity. A recycled EnTT handle names a different
			// entity and a script holding the old one must never see the new one's
			// data; Entity::IsValid is what also says "not pending destroy".
			const Entity live = entity->Context->FindEntityByUUID(entity->ID);
			if (!live.IsValid() || live.GetHandle() != entity->Handle)
			{
				Raise(state, "Entity '%s' has been destroyed", LabelOf(*entity).c_str());
				return Entity{};
			}
			return live;
		}

		Entity SelfEntity(lua_State* state)
		{
			return ResolveEntity(state, 1);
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
				Raise(state, "Entity '%s' has been destroyed", label.c_str());
				return Entity{};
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
				Raise(state, "%.*s was removed from entity '%s'", static_cast<int>(name.size()), name.data(), label.c_str());
				return nullptr;
			}
			void* const storage = proxy.Descriptor->TryGet(entity);
			if (storage == nullptr)
			{
				Raise(state, "%.*s was removed from entity '%s'", static_cast<int>(name.size()), name.data(), label.c_str());
				return nullptr;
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
				Raise(state, "%.*s: unknown component '%.*s'", static_cast<int>(what.size()), what.data(), static_cast<int>(name.size()),
					name.data());
				return nullptr;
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
					// reports the opaque alpha the type table gives it.
					const glm::vec3 held = std::get<glm::vec3>(value);
					std::vector<float> components{ held.x, held.y, held.z, 1.0f };
					if (field.Type == FieldType::Color4)
					{
						const glm::vec4 wide = std::get<glm::vec4>(value);
						components = { wide.x, wide.y, wide.z, wide.w };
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
				Raise(state, "%s", problem.c_str());
				return false;
			}

			// One field, one patch: ApplyPatch is what validates, clamps and runs
			// the setters, so a script gets the editor's rules without repeating
			// them (09 section 9.5.5).
			nlohmann::ordered_json patch = nlohmann::ordered_json::object();
			patch[field.Name] = jsonValue;
			const Result<PatchResult> applied = ComponentRegistry::ApplyPatch(*proxy.Descriptor, storage, patch, PatchSource::Script);
			if (!applied)
			{
				Raise(state, "%.*s.%.*s: %s", static_cast<int>(component.size()), component.data(), static_cast<int>(field.Name.size()),
					field.Name.c_str(), applied.GetError().Message.c_str());
				return false;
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
				Raise(state, "GetComponent: entity '%s' has no %.*s", entity.GetName().c_str(), static_cast<int>(descriptor->Name.size()),
					descriptor->Name.c_str());
				return 0;
			}
			return 1;
		}

		int AddComponentEntity(lua_State* state)
		{
			const Entity entity = SelfEntity(state);
			const ComponentDescriptor* const descriptor = RequireDescriptor(state, "AddComponent");
			if (descriptor->Add == nullptr)
			{
				Raise(state, "AddComponent: %.*s cannot be added by name", static_cast<int>(descriptor->Name.size()),
					descriptor->Name.c_str());
				return 0;
			}
			if (descriptor->Has != nullptr && descriptor->Has(entity))
			{
				// Adding a second time would reset the fields of the component a
				// script may already hold a proxy to, so it is a programming error
				// rather than a no-op (05 section 5.1.1).
				Raise(state, "AddComponent: entity '%s' already has %.*s", entity.GetName().c_str(),
					static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
				return 0;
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
					if (field == nullptr)
					{
						lua_pop(state, 1);
						Raise(state, "AddComponent: %.*s has no field '%.*s'", static_cast<int>(descriptor->Name.size()),
							descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
						return 0;
					}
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
				Raise(
					state, "RemoveComponent: %.*s cannot be removed", static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
				return 0;
			}
			if (descriptor->Has != nullptr && !descriptor->Has(entity))
			{
				Raise(state, "RemoveComponent: entity '%s' has no %.*s", entity.GetName().c_str(),
					static_cast<int>(descriptor->Name.size()), descriptor->Name.c_str());
				return 0;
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
				Raise(state, "SetParent: expected an Entity or nil, got %s", lua_typename(state, lua_type(state, 2)));
				return 0;
			}

			// A nil argument is a legal detach, so the parent may be invalid;
			// SetParent is what says whether an entity is a valid parent at all.
			const Entity parent = argument == nullptr ? Entity{} : argument->Context->FindEntityByUUID(argument->ID);
			const Result<void> result = entity.GetScene()->SetParent(entity, parent);
			if (result.IsError()) Raise(state, "SetParent: %s", result.GetError().Message.c_str());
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

		// ---- metamethods ----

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
				lua_pushstring(state, (key == "Name" ? entity.GetName() : entity.GetTag()).c_str());
				return 1;
			}
			if (const EntityMember* const member = FindEntityMember(key); member != nullptr)
			{
				lua_pushcfunction(state, member->Function);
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
			Raise(state, "Entity.%.*s is read-only", static_cast<int>(key.size()), key.data());
			// Raise never comes back, but the compiler is entitled to assume it
			// might, so the path it would take says so.
			return 0;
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
			Raise(state, "%.*s has no field or method '%.*s'", static_cast<int>(proxy->Descriptor->Name.size()),
				proxy->Descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
			return 0;
		}

		int ProxyNewIndex(lua_State* state)
		{
			const ComponentProxy* const proxy = ProxyAt(state, 1);
			if (proxy == nullptr || proxy->Descriptor == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);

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
				Raise(state, "%.*s has no field or method '%.*s'", static_cast<int>(proxy->Descriptor->Name.size()),
					proxy->Descriptor->Name.c_str(), static_cast<int>(key.size()), key.data());
				return 0;
			}
			if ((found->Flags & FieldFlags::ReadOnly) != FieldFlags::None ||
				(found->Flags & FieldFlags::ScriptWritable) == FieldFlags::None)
			{
				Raise(state, "%.*s.%.*s is read-only", static_cast<int>(proxy->Descriptor->Name.size()), proxy->Descriptor->Name.c_str(),
					static_cast<int>(found->Name.size()), found->Name.c_str());
				return 0;
			}
			if (!WriteField(state, *proxy, *found, 3)) return 0;
			HitFieldAccess(*proxy->Descriptor, *found, ScriptApiKind::PropertyWrite);
			return 0;
		}

		// ---- the tables ----

	} // namespace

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

	// ---- binding ----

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

	void DescribeScriptEntity(ScriptApiRegistry& registry)
	{
		// The Entity API, which no reflection table describes.
		DescribeComponentFields(registry);
		for (const EntityProperty& property : EntityProperties)
		{
			ScriptApiEntry entry;
			entry.Module = "Entity";
			entry.Name = std::string(property.Name);
			entry.Kind = property.Writable ? ScriptApiKind::PropertyWrite : ScriptApiKind::PropertyRead;
			entry.Signature = std::string(property.Signature);
			entry.Description = std::string(property.Description);
			entry.Example = std::string(property.Example);
			registry.Register(std::move(entry));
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
