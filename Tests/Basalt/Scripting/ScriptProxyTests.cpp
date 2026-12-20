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
#include <sol/sol.hpp>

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
		function(self, std::forward<Arguments>(arguments)...);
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
} // namespace
