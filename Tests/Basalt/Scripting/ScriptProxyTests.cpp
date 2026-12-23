// Tests for the entity and component proxies, docs/design/09-Scripting.md
// section 9.5.3, and for the vector copy semantics section 9.6.6 gives a script.

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// A class whose only job is to hold proxies across the mutations the C++ side
	// performs, and to record what happened when they are used again. Every method
	// that is expected to raise wraps its body in a pcall and records the message,
	// because a raise escaping into the test would abort the case instead of being
	// compared to the text section 9.5.3 gives it.
	const char* ProxyScript = R"LUA(
local Class = {}
Class.Log = {}

local function Record(self, text)
	local log = Class.Log
	log[#log + 1] = text
end

-- Proxies held from the first callback onwards, so every case below holds one
-- across something. The BoxCollider does not exist until here: a script adding a
-- component in OnCreate is the ordinary way a component appears.
function Class:OnCreate()
	self.Transform = self.Entity.Transform
	self.Collider = self.Entity:AddComponent('BoxCollider')
	Record(self, "held")
end

-- A write to a value read out of the proxy. Translation is a copy, so this lands
-- on the copy and nowhere else.
function Class:WriteComponent(value)
	self.Transform.Translation.x = value
end

-- A whole-vector write, which is the one that reaches the scene.
function Class:WriteVector(x, y, z)
	self.Transform.Translation = Vec3(x, y, z)
end

function Class:ReadComponentX()
	Record(self, tostring(self.Transform.Translation.x))
end

-- Records what `body` raised, minus the chunk position Lua prepends, so the
-- expectation is the message section 9.5.3 gives rather than a line number.
function Class:Try(body)
	local ok, err = pcall(body)
	if ok then
		Record(self, "no error")
	else
		Record(self, tostring(err):gsub("^.*:%d+: ", ""))
	end
end

function Class:WriteAfterRemoval()
	Class:Try(function()
		self.Collider.HalfExtents = Vec3(1, 1, 1)
	end)
end

function Class:UseAfterDestroy()
	Class:Try(function()
		return self.Transform.Translation
	end)
end

-- Section 9.6.7's Transform methods, reached through the proxy the class holds.
-- Each returns what it produced as an array, so a case compares numbers in C++
-- rather than a formatted string: a NaN or a -0 is spelled by the platform.
function Class:SetLocal(x, y, z)
	self.Transform.Translation = Vec3(x, y, z)
end

function Class:WorldPosition()
	local v = self.Transform:GetWorldPosition()
	return { v.x, v.y, v.z }
end

function Class:WorldScale()
	local v = self.Transform:GetWorldScale()
	return { v.x, v.y, v.z }
end

function Class:WorldRotation()
	local q = self.Transform:GetWorldRotation()
	return { q.x, q.y, q.z, q.w }
end

function Class:SetWorldPosition(x, y, z)
	self.Transform:SetWorldPosition(Vec3(x, y, z))
end

function Class:SetWorldRotation(x, y, z, w)
	self.Transform:SetWorldRotation(Quat(x, y, z, w))
end

function Class:Forward()
	local v = self.Transform:GetForward()
	return { v.x, v.y, v.z }
end

function Class:Right()
	local v = self.Transform:GetRight()
	return { v.x, v.y, v.z }
end

function Class:Up()
	local v = self.Transform:GetUp()
	return { v.x, v.y, v.z }
end

function Class:Translate(x, y, z, space)
	self.Transform:Translate(Vec3(x, y, z), space)
end

function Class:Rotate(x, y, z, space)
	self.Transform:Rotate(Vec3(x, y, z), space)
end

function Class:ReadEulerAngles()
	local v = self.Transform.EulerAngles
	return { v.x, v.y, v.z }
end

function Class:WriteEulerAngles(x, y, z)
	self.Transform.EulerAngles = Vec3(x, y, z)
end

function Class:LookAt(x, y, z)
	self.Transform:LookAt(Vec3(x, y, z))
end

function Class:LookAtChild(name)
	local other = self.Entity:FindChild(name)
	if other == nil then
		Record(self, "no child " .. name)
		return
	end
	self.Transform:LookAt(other)
end

function Class:PointRoundTrip(x, y, z)
	local world = self.Transform:TransformPoint(Vec3(x, y, z))
	local back = self.Transform:InverseTransformPoint(world)
	return { back.x, back.y, back.z }
end

-- An asset reference is not a field a script can write (section 9.5.3 step 1), so
-- neither AddComponent's fields table nor the proxy accepts one. Recording both
-- through Try keeps the two answers side by side: they used to disagree, and the
-- fields table's silence left an entity that drew nothing.
function Class:ReferenceFieldIsRefusedTheSameWayTwice()
	Class:Try(function()
		self.Entity:AddComponent('Mesh', { Mesh = 'engine://Meshes/Cube' })
	end)
	-- The refusal above added nothing, so the honest way to hold a Mesh is to add it
	-- empty; only then is there a proxy to write the same reference through.
	self.Entity:AddComponent('Mesh')
	Class:Try(function()
		self.Entity.Mesh.Mesh = 'engine://Meshes/Cube'
	end)
end

function Class:DirectionRoundTrip(x, y, z)
	local world = self.Transform:TransformDirection(Vec3(x, y, z))
	local back = self.Transform:InverseTransformDirection(world)
	return { back.x, back.y, back.z }
end

-- A wrong argument type raises section 9.5.4's message.
function Class:WrongArgument()
	Class:Try(function()
		self.Transform:Translate(5)
	end)
end

-- A method the component does not have raises the same message a field does.
function Class:UnknownMethod()
	Class:Try(function()
		return self.Transform:Nonsense()
	end)
end

-- The one Entity method that does not raise on a destroyed entity.
function Class:CheckValid()
	Record(self, self.Entity:IsValid() and "valid" or "invalid")
end

-- A field the component does not have raises rather than reading as nil.
function Class:UnknownField()
	Class:Try(function()
		return self.Collider.Nonsense
	end)
end

return Class
)LUA";

	// `RegisterAsset` is protected, so a test that needs a registered asset does
	// what every real loader does and subclasses the manager.
	class ProxyScriptAssets final : public Basalt::RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		void Add(const Basalt::Ref<Basalt::ScriptAsset>& script, Basalt::AssetMetadata metadata)
		{
			RegisterAsset(script, std::move(metadata));
		}
	};

	Basalt::AssetHandle AddProxyScript(ProxyScriptAssets& assets, Basalt::AssetHandle handle)
	{
		const Basalt::ScriptSchemaResult parsed = Basalt::ParseScriptSchema(ProxyScript, "@Proxy.lua");
		auto asset = Basalt::CreateRef<Basalt::ScriptAsset>();
		asset->SetData(ProxyScript, "@Proxy.lua", parsed.Properties, parsed.Errors);

		Basalt::AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = Basalt::AssetType::Script;
		metadata.Path = "Proxy.lua";
		assets.Add(asset, std::move(metadata));
		return handle;
	}

	std::vector<std::string> ReadLog(const sol::table& log)
	{
		std::vector<std::string> entries;
		if (!log.valid()) return entries;

		lua_State* const state = log.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, log);
		const lua_Integer count = lua_rawlen(state, -1);
		for (lua_Integer index = 1; index <= count; ++index)
		{
			lua_rawgeti(state, -1, index);
			const char* const text = lua_tostring(state, -1);
			entries.emplace_back(text != nullptr ? text : "");
			lua_pop(state, 1);
		}
		lua_settop(state, base);
		BS_CORE_ASSERT(lua_gettop(state) == base, "reading a recording left the stack behind");
		return entries;
	}

	// Everything a case needs: the engine, the scene, one scripted entity carrying a
	// Transform, and the class table the recording lives in. Declared in this order
	// so the engine outlives the scene, which outlives the instance (09 section
	// 9.3.2: the VM belongs to the session, not to the scene). Move-only, because
	// the test environment is, so a case fills one in place.
	struct ProxyFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		ProxyScriptAssets Assets;
		Basalt::Scripting::ScriptEngine Engine;
		Basalt::RuntimeContext Context;
		Basalt::Scene Scene{ "Proxies" };
		Basalt::Entity Target;
		sol::table Class;
		sol::table Self;

		[[nodiscard]] std::vector<std::string> Log() const { return ReadLog(Class); }
	};

	void SetUp(ProxyFixture& fixture)
	{
		fixture.Context.Assets = &fixture.Assets;
		fixture.Context.Scripts = &fixture.Engine;
		// Section 5.8.2: a deterministic run pins the delta, so nothing below
		// depends on how long the machine took.
		fixture.Context.Deterministic = true;

		const Basalt::AssetHandle script = AddProxyScript(fixture.Assets, Basalt::AssetHandle(0x51));
		// CreateEntity gives every entity a Transform (05 section 5.2.2), so the
		// proxy the script holds is there from the first callback.
		fixture.Target = fixture.Scene.CreateEntity("Target");
		auto& component = fixture.Target.AddComponent<Basalt::ScriptComponent>();
		component.Script = script;

		const Basalt::Scripting::ScriptSessionSettings settings{};
		REQUIRE_MESSAGE(fixture.Engine.BeginSession(settings).IsOk(), "the session starts");
		REQUIRE_MESSAGE(fixture.Scene.OnRuntimeStart(fixture.Context).IsOk(), "the scene starts");

		Basalt::Scripting::ScriptInstance* const instance = fixture.Engine.GetInstance(fixture.Target);
		REQUIRE_MESSAGE(instance != nullptr, "the entity got an instance");
		fixture.Self = instance->GetSelf();
		fixture.Class = fixture.Self.get<sol::table>("Log");
	}

	// Calls one method of the instance. The class methods are plain functions on
	// `self`, so none of this depends on a lifecycle callback.
	template<typename... Arguments>
	void Call(const sol::table& self, const char* method, Arguments&&... arguments)
	{
		// Read through get<T> rather than assigned from an index: a proxy assigned
		// to a sol::function is an ambiguous conversion under GCC's -Werror.
		const sol::function function = self.get<sol::function>(method);
		const sol::protected_function_result result = function(self, std::forward<Arguments>(arguments)...);
		// A raise escaping a call the case expects to succeed is the case's bug, and
		// a discarded result would hide it: the failure would surface later as a
		// value that never changed, which sends the reader to the wrong function.
		if (!result.valid())
		{
			const sol::error raised = result;
			std::fprintf(stderr, "%s raised: %s\n", method, raised.what());
		}
		CHECK(result.valid());
	}

	// Calls a method and reads the array of numbers it returns. Returning an array
	// keeps the comparison in C++, where the expectation is a number and not a
	// formatted string.
	template<typename... Arguments>
	std::vector<float> CallArray(const sol::table& self, const char* method, Arguments&&... arguments)
	{
		const sol::function function = self.get<sol::function>(method);
		const sol::table result = function(self, std::forward<Arguments>(arguments)...);
		std::vector<float> values;
		if (!result.valid()) return values;

		lua_State* const state = result.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, result);
		const lua_Integer count = lua_rawlen(state, -1);
		for (lua_Integer index = 1; index <= count; ++index)
		{
			lua_rawgeti(state, -1, index);
			values.push_back(static_cast<float>(lua_tonumber(state, -1)));
			lua_pop(state, 1);
		}
		lua_settop(state, base);
		BS_CORE_ASSERT(lua_gettop(state) == base, "reading a returned array left the stack behind");
		return values;
	}

	// Calls a method that takes an entity and returns nothing.
	template<typename Argument>
	void CallWith(const sol::table& self, const char* method, Argument&& argument)
	{
		const sol::function function = self.get<sol::function>(method);
		function(self, std::forward<Argument>(argument));
	}

	// A glm::vec3 as the numbers Difference compares.
	std::vector<float> Numbers(const glm::vec3& value)
	{
		return { value.x, value.y, value.z };
	}

	// A tolerance on every component: a quaternion product and a matrix product
	// both accumulate a single-precision error, which is what section 9.6.7's own
	// note about GetWorldScale being lossy amounts to.
	bool Close(const std::vector<float>& value, const std::initializer_list<float> expected)
	{
		if (value.size() != expected.size()) return false;
		std::size_t index = 0;
		for (const float number : expected)
		{
			if (std::abs(value[index++] - number) > 1.0e-3f) return false;
		}
		return true;
	}

	// Empty when the two agree, and otherwise what was seen. A CHECK on a bool
	// would hide the numbers, which are the whole point of the assertion.
	std::string Difference(const std::vector<float>& value, const std::initializer_list<float> expected)
	{
		if (Close(value, expected)) return {};
		std::string seen = "got {";
		for (const float number : value)
			seen.append(std::to_string(number)).append(", ");
		seen.append("} expected {");
		for (const float number : expected)
			seen.append(std::to_string(number)).append(", ");
		seen.append("}");
		return seen;
	}

	std::string EntityLabel(const Basalt::Entity& entity)
	{
		return entity.GetName() + "#" + entity.GetUUID().ToString();
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label, so it is selected
// by nothing.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: proxies")
	{
		ProxyFixture fixture;
		SetUp(fixture);
		const std::vector<std::string> created{ "held" };
		CHECK_MESSAGE(fixture.Log() == created, "the instance holds a proxy from OnCreate");

		// Section 9.5.3: a proxy looks the component up on every access, because
		// EnTT relocates a storage whenever any component is added anywhere. A
		// thousand new entities each carrying a component is a thousand chances for
		// the Transform pool to have moved under the proxy.
		for (int index = 0; index < 1000; ++index)
		{
			Basalt::Entity other = fixture.Scene.CreateEntity("Other" + std::to_string(index));
			other.AddComponent<Basalt::BoxColliderComponent>();
		}
		fixture.Target.GetComponent<Basalt::TransformComponent>().Translation.x = 5.0f;

		Call(fixture.Self, "ReadComponentX");
		const std::vector<std::string> relocated{ "held", "5.0" };
		CHECK_MESSAGE(fixture.Log() == relocated, "the proxy still finds the component after a relocation");

		// Section 9.5.3 step 3: a key the component does not have raises, naming the
		// component, rather than reading as nil.
		Call(fixture.Self, "UnknownField");
		const std::vector<std::string> unknown{ "held", "5.0", "BoxCollider has no field or method 'Nonsense'" };
		CHECK_MESSAGE(fixture.Log() == unknown, "an unknown field raises");

		// Section 9.5.3: removing the component and then writing through the proxy
		// raises, and the message names the component and the entity.
		fixture.Target.RemoveComponent<Basalt::BoxColliderComponent>();
		Call(fixture.Self, "WriteAfterRemoval");
		const std::string label = EntityLabel(fixture.Target);
		const std::vector<std::string> removed{ "held", "5.0", "BoxCollider has no field or method 'Nonsense'",
			"BoxCollider was removed from entity '" + label + "'" };
		CHECK_MESSAGE(fixture.Log() == removed, "a write after removal raises the documented message");

		// Section 9.5.3 and 9.5.4: a destroyed entity raises the documented message
		// from anything that resolves it, and IsValid is the one that does not.
		fixture.Scene.DestroyEntity(fixture.Target);
		fixture.Scene.FlushDestroyQueue();
		Call(fixture.Self, "UseAfterDestroy");
		Call(fixture.Self, "CheckValid");
		const std::vector<std::string> destroyed{ "held", "5.0", "BoxCollider has no field or method 'Nonsense'",
			"BoxCollider was removed from entity '" + label + "'", "Entity '" + label + "' has been destroyed", "invalid" };
		CHECK_MESSAGE(fixture.Log() == destroyed, "a destroyed entity raises, and IsValid says so");
	}

	// Section 9.5.3 step 1: a field with no script form -- an asset reference -- is
	// not a field of the component, and both ways of writing one refuse it with the
	// same message. This case exists because they used to answer differently: the
	// proxy raised, while AddComponent's fields table wrote a null through the
	// decoder, which is a valid handle. Nothing raised, the entity existed, and it
	// drew nothing -- which reads as a renderer bug for as long as nobody looks at
	// the script that built it.
	TEST_CASE("Scripting: an asset reference is refused by both ways of writing it")
	{
		ProxyFixture fixture;
		SetUp(fixture);

		Call(fixture.Self, "ReferenceFieldIsRefusedTheSameWayTwice");
		const std::vector<std::string> expected{ "held", "Mesh has no field or method 'Mesh'", "Mesh has no field or method 'Mesh'" };
		CHECK_MESSAGE(fixture.Log() == expected, "AddComponent and the proxy both refuse the reference, in the same words");
		CHECK_MESSAGE(fixture.Target.GetComponent<Basalt::MeshComponent>().Mesh.IsValid() == false,
			"and the reference the script asked for was never written");
	}

	// Section 9.5.3's `Entity` and component proxies are userdata that hold a
	// `std::string` between them, placed with a placement new. Lua frees the block
	// and runs no destructor, so a missing `__gc` leaks every name long enough to
	// leave the small-string buffer -- which is what AddressSanitizer reports in
	// the FeatureTest step, not this case. What a case can hold onto is the
	// contract itself: both metatables carry `__gc`, and collecting with live
	// proxies leaves the engine answering.
	TEST_CASE("Scripting: proxies release what they hold")
	{
		ProxyFixture fixture;
		SetUp(fixture);

		// A name that cannot live in the small-string buffer, so the proxy holds a
		// heap allocation of its own.
		fixture.Scene.CreateEntity("An entity name long enough to allocate on the heap");

		lua_State* const state = fixture.Engine.GetState();
		REQUIRE_MESSAGE(state != nullptr, "the session has a Lua state");

		for (const std::string metatable : { "Basalt.Entity", "Basalt.Component" })
		{
			lua_getfield(state, LUA_REGISTRYINDEX, metatable.c_str());
			const bool exists = !lua_isnil(state, -1);
			const std::string missing = std::string("the registry has no metatable for ") + metatable;
			const std::string leaks = metatable + " has no __gc, so its std::string leaks";
			REQUIRE_MESSAGE(exists, missing);
			lua_getfield(state, -1, "__gc");
			const bool collected = lua_iscfunction(state, -1);
			CHECK_MESSAGE(collected, leaks);
			lua_pop(state, 2);
		}

		// Collecting with proxies alive must not disturb the engine: the entity a
		// script holds keeps working afterwards, which is what proves `__gc` did
		// not free something Lua still points at.
		lua_gc(state, LUA_GCCOLLECT, 0);
		Call(fixture.Self, "ReadComponentX");
		const std::vector<std::string> collected{ "held", "0.0" };
		CHECK_MESSAGE(fixture.Log() == collected, "the engine stopped answering after a collection");
	}

	TEST_CASE("Scripting: vector semantics")
	{
		ProxyFixture fixture;
		SetUp(fixture);
		// Counted for the whole case, because the accesses below are the ones that
		// are checked. Restored at the end: the registry is process-wide.
		Basalt::Scripting::ScriptApiRegistry& api = fixture.Engine.GetApiRegistry();
		const bool coverageWasOn = api.IsCoverageEnabled();
		api.SetCoverageEnabled(true);

		const float before = fixture.Target.GetComponent<Basalt::TransformComponent>().Translation.x;
		Call(fixture.Self, "WriteComponent", 5.0);
		CHECK_MESSAGE(fixture.Target.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(before).epsilon(0.0001),
			"a write to a component read out of the proxy changes nothing");

		Call(fixture.Self, "WriteVector", 7.0, 0.0, 0.0);
		CHECK_MESSAGE(fixture.Target.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(7.0).epsilon(0.0001),
			"assigning the whole vector does");

		// And the other direction: what the proxy reads back is the scene, not a
		// copy of a copy.
		Call(fixture.Self, "ReadComponentX");
		const std::vector<std::string> read{ "held", "7.0" };
		CHECK_MESSAGE(fixture.Log() == read, "the proxy reads the scene");

		// Section 9.5.3 step 5: both accesses above are coverage hits on the entry
		// the field is described under, and the entry exists because the field was
		// described from reflection.
		const std::uint32_t readId = api.FindID("Transform", "Translation", Basalt::Scripting::ScriptApiKind::PropertyRead);
		const std::uint32_t writeId = api.FindID("Transform", "Translation", Basalt::Scripting::ScriptApiKind::PropertyWrite);
		CHECK_MESSAGE(api.GetEntries()[readId].CallCount > 0, "a field read counts");
		CHECK_MESSAGE(api.GetEntries()[writeId].CallCount > 0, "a field write counts");

		// A field with no Lua form is not installed even where the flags say it is
		// readable, so reading it raises rather than reading as nil.
		Call(fixture.Self, "UnknownField");
		const std::vector<std::string> after{ "held", "7.0", "BoxCollider has no field or method 'Nonsense'" };
		CHECK_MESSAGE(fixture.Log() == after, "an unwritable field raises");
		api.SetCoverageEnabled(coverageWasOn);
	}

	TEST_CASE("Scripting: transform methods")
	{
		ProxyFixture fixture;
		SetUp(fixture);

		// Counted for the whole case, because the calls below are the ones that are
		// checked. Restored at the end: the registry is process-wide.
		Basalt::Scripting::ScriptApiRegistry& api = fixture.Engine.GetApiRegistry();
		const bool coverageWasOn = api.IsCoverageEnabled();
		api.SetCoverageEnabled(true);

		// A parent, so every world reading below has a chain to go through. The
		// local translation is set afterwards: SetParent keeps the world transform,
		// so the local one it leaves behind says nothing about the chain.
		Basalt::Entity parent = fixture.Scene.CreateEntity("Parent");
		parent.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
		const Basalt::Result<void> parented = fixture.Scene.SetParent(fixture.Target, parent);
		REQUIRE_MESSAGE(parented.IsOk(), "the target can take a parent");

		// A child of the target, so a method can be handed an Entity and still have
		// a world position of its own. FindChild is how a script reaches it.
		Basalt::Entity marker = fixture.Scene.CreateEntity("Marker");
		const Basalt::Result<void> placed = fixture.Scene.SetParent(marker, fixture.Target);
		REQUIRE_MESSAGE(placed.IsOk(), "the marker can be a child");
		// SetParent keeps the world transform, so the local translation has to be
		// written afterwards or the marker lands on its parent.
		marker.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);

		const auto translation = [&fixture]() { return Numbers(fixture.Target.GetComponent<Basalt::TransformComponent>().Translation); };

		// Section 9.6.7: GetWorldPosition is the local translation with the parent
		// chain applied.
		Call(fixture.Self, "SetLocal", 0.0, 2.0, 0.0);
		const std::vector<float> position = CallArray(fixture.Self, "WorldPosition");
		CHECK_MESSAGE(Difference(position, { 10.0f, 2.0f, 0.0f }) == std::string{}, "GetWorldPosition includes the parent");

		// Rotate turns the entity by degrees, and GetForward reads the axis it now
		// faces: -Z, which a 90-degree yaw about +Y has turned to -X.
		Call(fixture.Self, "Rotate", 0.0, 90.0, 0.0);
		const std::vector<float> forward = CallArray(fixture.Self, "Forward");
		CHECK_MESSAGE(Difference(forward, { -1.0f, 0.0f, 0.0f }) == std::string{}, "GetForward is the world -Z axis");

		// Translate defaults to the entity's own axes, so local +Z -- which the yaw
		// above turned to world +X -- is what the translation gains.
		Call(fixture.Self, "Translate", 0.0, 0.0, 1.0);
		CHECK_MESSAGE(Difference(translation(), { 1.0f, 2.0f, 0.0f }) == std::string{}, "Translate is local by default");

		// 'World' takes the delta as it is.
		Call(fixture.Self, "Translate", 1.0f, 0.0f, 0.0f, "World");
		CHECK_MESSAGE(Difference(translation(), { 2.0f, 2.0f, 0.0f }) == std::string{}, "Translate 'World' is a world delta");

		// SetWorldPosition writes the local translation a world position needs. The
		// entity is at (20, 5, 0) in the world and its parent sits at (10, 0, 0).
		Call(fixture.Self, "SetWorldPosition", 20.0, 5.0, 0.0);
		CHECK_MESSAGE(Difference(translation(), { 10.0f, 5.0f, 0.0f }) == std::string{},
			"SetWorldPosition writes the local translation for a world position");

		// EulerAngles is section 9.6.7's script-only property: degrees, and the same
		// rotation the Rotation field holds. A 90-degree yaw is the one above.
		Call(fixture.Self, "WriteEulerAngles", 0.0, 90.0, 0.0);
		const std::vector<float> angles = CallArray(fixture.Self, "ReadEulerAngles");
		CHECK_MESSAGE(Difference(angles, { 0.0f, 90.0f, 0.0f }) == std::string{}, "EulerAngles reads back in degrees");
		const std::vector<float> turned = CallArray(fixture.Self, "Forward");
		CHECK_MESSAGE(Difference(turned, { -1.0f, 0.0f, 0.0f }) == std::string{}, "writing EulerAngles writes the rotation");

		// LookAt turns the entity so -Z faces the point. From (20, 5, 0) the point
		// (10, 5, -10) lies 45 degrees to the left of -Z.
		Call(fixture.Self, "LookAt", 10.0, 5.0, -10.0);
		const std::vector<float> facing = CallArray(fixture.Self, "ReadEulerAngles");
		CHECK_MESSAGE(Difference(facing, { 0.0f, 45.0f, 0.0f }) == std::string{}, "LookAt faces the point");

		// LookAt also takes an entity, and resolves it through its world position.
		// The marker sits 10 metres along the target's own +X, so facing it is a
		// 90-degree yaw to the right of wherever the entity is.
		Call(fixture.Self, "WriteEulerAngles", 0.0, 0.0, 0.0);
		Call(fixture.Self, "LookAtChild", "Marker");
		const std::vector<float> atMarker = CallArray(fixture.Self, "ReadEulerAngles");
		CHECK_MESSAGE(Difference(atMarker, { 0.0f, -90.0f, 0.0f }) == std::string{}, "LookAt takes an entity");

		// The two conversions undo each other, in both directions.
		Call(fixture.Self, "WriteEulerAngles", 0.0, 0.0, 0.0);
		const std::vector<float> round = CallArray(fixture.Self, "PointRoundTrip", 1.0, 2.0, 3.0);
		CHECK_MESSAGE(Difference(round, { 1.0f, 2.0f, 3.0f }) == std::string{}, "TransformPoint and its inverse undo each other");
		const std::vector<float> direction = CallArray(fixture.Self, "DirectionRoundTrip", 0.0, 0.0, 1.0);
		CHECK_MESSAGE(Difference(direction, { 0.0f, 0.0f, 1.0f }) == std::string{}, "TransformDirection and its inverse undo each other");

		// GetWorldScale and GetWorldRotation read the same world matrix, and the
		// scale is the parent's -- which is what "including every parent" means. The
		// axes are unit length whatever the scale, so GetRight and GetUp do not move.
		parent.GetComponent<Basalt::TransformComponent>().Scale = glm::vec3(2.0f, 2.0f, 2.0f);
		const std::vector<float> scale = CallArray(fixture.Self, "WorldScale");
		CHECK_MESSAGE(Difference(scale, { 2.0f, 2.0f, 2.0f }) == std::string{}, "GetWorldScale carries the parent's scale");
		const std::vector<float> worldRotation = CallArray(fixture.Self, "WorldRotation");
		CHECK_MESSAGE(Difference(worldRotation, { 0.0f, 0.0f, 0.0f, 1.0f }) == std::string{},
			"GetWorldRotation is the identity for an unturned chain");
		const std::vector<float> right = CallArray(fixture.Self, "Right");
		CHECK_MESSAGE(Difference(right, { 1.0f, 0.0f, 0.0f }) == std::string{}, "GetRight is the world +X axis");
		const std::vector<float> up = CallArray(fixture.Self, "Up");
		CHECK_MESSAGE(Difference(up, { 0.0f, 1.0f, 0.0f }) == std::string{}, "GetUp is the world +Y axis");

		// A wrong argument raises section 9.5.4's message, and a method the
		// component does not have raises the message section 9.5.3 step 3 gives an
		// unknown field -- a method and a field are one lookup.
		Call(fixture.Self, "WrongArgument");
		Call(fixture.Self, "UnknownMethod");
		const std::vector<std::string> raised{ "held", "Transform:Translate: expects a Vec3, got number",
			"Transform has no field or method 'Nonsense'" };
		CHECK_MESSAGE(fixture.Log() == raised, "a wrong argument and an unknown method raise");

		// Section 9.5.6: every call above counted against the entry the reference
		// describes, which DescribeComponentMembers wrote from the same table.
		const auto counted = [&api](const char* name, Basalt::Scripting::ScriptApiKind kind)
		{ return api.GetEntries()[api.FindID("Transform", name, kind)].CallCount > 0; };
		CHECK_MESSAGE(counted("GetWorldPosition", Basalt::Scripting::ScriptApiKind::Method), "a method counts");
		CHECK_MESSAGE(counted("EulerAngles", Basalt::Scripting::ScriptApiKind::PropertyRead), "a property read counts");
		CHECK_MESSAGE(counted("EulerAngles", Basalt::Scripting::ScriptApiKind::PropertyWrite), "a property write counts");
		api.SetCoverageEnabled(coverageWasOn);
	}
} // namespace
