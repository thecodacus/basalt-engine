// The error convention of docs/design/09-Scripting.md section 9.5.4, one case
// sampling every bullet of both lists.
//
// The convention is the reason a script's failure is legible: a mistake the
// programmer can fix raises with "<Module>.<Function>: <reason>", and a lookup
// that misses returns nil because missing is a normal outcome. Neither half is
// visible from the C++ side, so both are exercised from Lua and the recorded
// answer is compared against the sentence the specification gives.
//
// A bullet that needs a context this fixture does not have -- an Edit-context
// physics call, a `Wait*` outside a coroutine, `Test.*` outside a test run --
// is recorded in the case's own comment with the file that covers it, rather
// than silently skipped.

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// Every method records one line per bullet, either the message it raised or the
	// value it returned, so one case can assert the whole table. `Try` strips the
	// chunk position Lua prepends to an error, which is a line number in the test's
	// own copy of the source and nothing a caller should match on.
	const char* ConventionScript = R"LUA(
local Class = {}
Class.Log = {}

-- Held from the first callback so a later case can meet an entity that is
-- already destroyed, and so a case does not have to look one up by name: a
-- lookup of a destroyed entity answers nil, and indexing nil is a different
-- error from the one section 9.5.4 asks for.
local Target = nil
local Victim = nil

-- Both entities carry this class, so the first callback to run claims the two
-- references: whichever entity that is, the other one is found by name.
function Class:OnCreate()
	if Target == nil then
		Target = self.Entity
		Victim = Scene.FindByName('Victim')
	end
end

local function Record(text)
	Class.Log[#Class.Log + 1] = text
end

-- Raises are recorded as their message, returns as what they gave. The two are
-- told apart by a prefix, because a nil return and an empty string are both
-- falsy and the log is read as text.
local function Try(label, body)
	local ok, err = pcall(body)
	if ok then
		Record(label .. ' -> returned')
	else
		Record(label .. ' -> raised ' .. tostring(err):gsub('^.*:%d+: ', ''))
	end
end

local function Nil(label, value)
	Record(label .. ' -> ' .. tostring(value))
end

-- --- Raises: a programmer mistake. ---

-- Wrong argument type.
function Class:WrongArgumentType()
	Try('wrong type', function()
		return Target.Transform:Translate(5)
	end)
end

-- An unknown component name.
function Class:UnknownComponent()
	Try('unknown component', function()
		return Target:GetComponent('NoSuchComponent')
	end)
end

-- A field the component does not have raises rather than reading as nil: a
-- lookup that misses is a documented nil, and an unknown field is not a lookup.
function Class:UnknownField()
	Try('unknown field', function()
		return Target.BoxCollider.Nonsense
	end)
end

-- An asset reference, through both ways of writing one. Section 9.5.4 names both
-- on purpose: they used to disagree, and the fields table's silence left an
-- entity that drew nothing.
function Class:AssetReference()
	Try('asset reference through AddComponent', function()
		Target:AddComponent('Mesh', { Mesh = 'engine://Meshes/Cube' })
	end)
	Try('asset reference through the proxy', function()
		Target.Mesh.Mesh = 'engine://Meshes/Cube'
	end)
end

-- An operation that does not apply: a force on a Static body.
function Class:ForceOnStatic()
	local body = Scene.FindByName('Static'):GetComponent('RigidBody')
	Try('AddForce on a Static body', function()
		return body:AddForce(Vec3(0, 10, 0))
	end)
end

-- A destroyed entity.
-- A method on a destroyed entity raises. Reading a *field* of one does not: the
-- field shorthand answers nil, which section 9.5.2 documents, and so indexing
-- into it is a Lua error about nil rather than the engine's message.
function Class:UseAfterDestroy()
	Try('a destroyed entity', function()
		return Victim:GetParent()
	end)
end

-- An invalid asset reference passed to an *action*.
function Class:MissingPrefab()
	Try('an action with a missing asset', function()
		return Scene.Instantiate('Prefabs/NoSuchPrefab.prefab')
	end)
end

-- --- Returns nil: a lookup whose miss is a normal outcome. ---

function Class:FindByNameMiss()
	Nil('Scene.FindByName', Scene.FindByName('NoSuchEntity'))
end

function Class:GetComponentMiss()
	Nil('field shorthand for a component the entity lacks', Target.RigidBody)
end

function Class:SceneDestroyTwice()
	Nil('Scene.Destroy on a destroyed entity', Scene.Destroy(Victim))
end

function Class:GetParentMiss()
	Nil('GetParent', Target:GetParent())
end

function Class:StorageMiss()
	Nil('Storage.Get', Storage.Get('NoSuchKey'))
end

function Class:RaycastMiss()
	-- Nowhere near the scene, but well formed: a miss and a bad argument are
	-- different answers.
	Nil('Physics.Raycast', Physics.Raycast(Vec3(0, -1000, 0), Vec3(0, -1, 0), 0.001))
end

-- `Assets.Get` warns once per missing path rather than raising, which is the one
-- bullet of the nil list that also has to say something.
function Class:AssetMiss()
	Nil('Assets.Get', Assets.Get('Textures/NoSuchTexture.png'))
end

-- The one nil-list entry that answers `false` rather than nil.
function Class:DestroyTwice()
	Nil('Destroy on a destroyed entity', Victim:Destroy())
end

return Class
)LUA";

	class ConventionAssets final : public Basalt::RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		void Add(const Basalt::Ref<Basalt::ScriptAsset>& script, Basalt::AssetMetadata metadata)
		{
			RegisterAsset(script, std::move(metadata));
		}
	};

	Basalt::AssetHandle AddConventionScript(ConventionAssets& assets, Basalt::AssetHandle handle)
	{
		const Basalt::ScriptSchemaResult parsed = Basalt::ParseScriptSchema(ConventionScript, "@Convention.lua");
		auto asset = Basalt::CreateRef<Basalt::ScriptAsset>();
		asset->SetData(ConventionScript, "@Convention.lua", parsed.Properties, parsed.Errors);

		Basalt::AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = Basalt::AssetType::Script;
		metadata.Path = "Convention.lua";
		assets.Add(asset, std::move(metadata));
		return handle;
	}

	// Calls one method and prints what escaped it. Every method here records its
	// own failures, so a raise that reaches this point is a bug in the case rather
	// than an answer to compare, and a discarded result would hide it.
	void CallAndReport(const sol::function& function, const sol::table& self, const std::string& method)
	{
		const sol::protected_function_result result = function(self);
		if (!result.valid())
		{
			const sol::error raised = result;
			std::fprintf(stderr, "%s raised: %s\n", method.c_str(), raised.what());
		}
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
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: error convention")
	{
		Basalt::Testing::TestEnvironment env;
		ConventionAssets assets;
		Basalt::Scripting::ScriptEngine engine;
		Basalt::RuntimeContext context;
		context.Assets = &assets;
		context.Scripts = &engine;
		context.Deterministic = true;

		const Basalt::AssetHandle script = AddConventionScript(assets, Basalt::AssetHandle(0x61));

		Basalt::Scene scene("Convention");
		Basalt::Entity target = scene.CreateEntity("Target");
		Basalt::ScriptComponent& targetScript = target.AddComponent<Basalt::ScriptComponent>();
		targetScript.Script = script;

		// The collider the proxy writes are aimed at, and a Static body to push a
		// force at. Both exist before the session starts so the script sees them
		// from its first callback.
		target.AddComponent<Basalt::BoxColliderComponent>();
		// Added empty, because a script cannot name a mesh: the proxy the asset
		// reference is written through only exists once the component does.
		target.AddComponent<Basalt::MeshComponent>();
		Basalt::Entity staticEntity = scene.CreateEntity("Static");
		Basalt::RigidBodyComponent& staticBody = staticEntity.AddComponent<Basalt::RigidBodyComponent>();
		staticBody.Type = Basalt::BodyType::Static;
		staticEntity.AddComponent<Basalt::BoxColliderComponent>();

		Basalt::Entity victim = scene.CreateEntity("Victim");
		Basalt::ScriptComponent& victimScript = victim.AddComponent<Basalt::ScriptComponent>();
		victimScript.Script = script;

		// `Storage` is bound only when the session is given a place to keep it
		// (section 9.3.2), and one bullet of the convention is about a Storage miss.
		Basalt::Scripting::ScriptSessionSettings settings;
		settings.StoragePath = env.GetTempDirectory() / "Storage.json";
		CHECK_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
		CHECK_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

		// The destroyed entity is destroyed from C++ between frames, so the script
		// meets it already dead: section 5.7.2 defers the destroy to the end of the
		// frame, and the runtime session is not running here to flush it.
		scene.DestroyEntity(victim);
		scene.FlushDestroyQueue();
		CHECK_MESSAGE(!victim.IsValid(), "the victim is gone before the script looks at it");

		Basalt::Scripting::ScriptInstance* const instance = engine.GetInstance(target);
		REQUIRE_MESSAGE(instance != nullptr, "the scripted entity got no instance");
		const sol::table self = instance->GetSelf();
		const sol::table log = self.get<sol::table>("Log");
		REQUIRE_MESSAGE(log.valid(), "the scripted entity has no class table to record into");

		// Every method is reached through the class rather than the instance, so a
		// method that faults one instance does not take the rest of the table with
		// it. Each records its own line, so the order below is the order of the
		// specification's two lists.
		const std::vector<std::string> raiseCalls{ "WrongArgumentType", "UnknownComponent", "UnknownField", "AssetReference",
			"ForceOnStatic", "UseAfterDestroy", "MissingPrefab" };
		const std::vector<std::string> nilCalls{ "FindByNameMiss", "GetComponentMiss", "GetParentMiss", "StorageMiss", "RaycastMiss",
			"AssetMiss", "SceneDestroyTwice" };

		// Reached through the class table so a raise in one method is a recorded
		// line rather than an abort of the case.
		for (const std::string& method : raiseCalls)
		{
			CAPTURE(method);
			const sol::function call = self.get<sol::function>(method);
			CallAndReport(call, self, method);
		}
		for (const std::string& method : nilCalls)
		{
			CAPTURE(method);
			const sol::function call = self.get<sol::function>(method);
			CallAndReport(call, self, method);
		}

		const std::vector<std::string> recorded = ReadLog(log);
		for (const std::string& entry : recorded)
			CAPTURE(entry);

		// --- The raise half. Each line is the message section 9.5.4's format gives:
		// "<Module>.<Function>: <reason>", so the module and the function are in it
		// and the reason names what was wrong. ---
		int raised = 0;
		for (const std::string& entry : recorded)
			if (entry.find(" -> raised ") != std::string::npos) ++raised;
		CHECK_MESSAGE(raised == 8, "not every bullet of the raise list raised");

		auto Contains = [&recorded](std::string_view needle)
		{
			for (const std::string& entry : recorded)
				if (entry.find(needle) != std::string::npos) return true;
			return false;
		};

		CHECK_MESSAGE(Contains("wrong type -> raised Transform:Translate: "), "a wrong argument type did not raise the documented message");
		CHECK_MESSAGE(Contains("unknown component -> raised GetComponent: "), "an unknown component did not raise the documented message");
		CHECK_MESSAGE(Contains("unknown field -> raised "), "an unknown field did not raise");
		CHECK_MESSAGE(Contains("asset reference through AddComponent -> raised AddComponent: "),
			"an asset reference through the fields table did not raise the documented message");
		CHECK_MESSAGE(Contains("asset reference through the proxy -> raised "), "an asset reference through the proxy did not raise");
		CHECK_MESSAGE(Contains("AddForce on a Static body -> raised "), "a force on a Static body did not raise");
		CHECK_MESSAGE(Contains("a destroyed entity -> raised Entity 'Victim"), "a destroyed entity did not raise");
		CHECK_MESSAGE(Contains("an action with a missing asset -> raised "), "an action with a missing asset did not raise");

		// --- The nil half. `tostring` of a nil is "nil", which is what the
		// specification's list says these return. ---
		CHECK_MESSAGE(Contains("Scene.FindByName -> nil"), "a missed FindByName did not return nil");
		CHECK_MESSAGE(Contains("field shorthand for a component the entity lacks -> nil"),
			"the field shorthand for a component the entity lacks did not return nil");
		CHECK_MESSAGE(Contains("GetParent -> nil"), "a root entity's GetParent did not return nil");
		CHECK_MESSAGE(Contains("Storage.Get -> nil"), "a Storage miss without a default did not return nil");
		CHECK_MESSAGE(Contains("Physics.Raycast -> nil"), "a raycast miss did not return nil");
		CHECK_MESSAGE(Contains("Assets.Get -> nil"), "a missed Assets.Get did not return nil");
		CHECK_MESSAGE(Contains("Scene.Destroy on a destroyed entity -> false"), "Scene.Destroy on a destroyed entity did not return false");

		// The lookup that misses on an asset says so once, rather than raising: the
		// agent that asked for a path it got wrong needs to hear about it.
		int assetWarnings = 0;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Warn))
			if (record.Message.find("no asset at 'Textures/NoSuchTexture.png'") != std::string::npos) ++assetWarnings;
		CHECK_MESSAGE(assetWarnings == 1, "a missed Assets.Get did not warn exactly once");
	}
} // namespace
