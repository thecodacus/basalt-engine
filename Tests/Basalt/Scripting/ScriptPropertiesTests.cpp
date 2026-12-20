// The script property schema and its values, docs/design/09-Scripting.md sections
// 9.2.2 and 9.2.3 with 05-ECS-Scene.md section 5.2.6.

#include "Basalt/Scripting/ScriptProperties.h"

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEngine.h"

#include <doctest.h>
#include <sol/sol.hpp>

#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

namespace
{
	// One property of every type of section 9.2.2, so a single parse exercises the
	// whole grammar. `Fov` is deliberately out of its own range at its default: the
	// declared default is clamped like any other value (section 9.2.2).
	const char* EveryTypeSource = R"lua(
	local Spinner = {}
	Spinner.Properties = {
		Axis = { Type = "Vec3", Default = Vec3(0, 1, 0) },
		Body = { Type = "Mesh" },
		Corners = { Type = "Vec4", Default = Vec4(1, 2, 3, 4) },
		Count = { Type = "Int", Default = 5, Min = 0, Max = 10 },
		Cue = { Type = "AudioClip" },
		Decal = { Type = "Texture" },
		Difficulty = { Type = "Enum", Default = "Hard", Values = { "Easy", "Normal", "Hard" } },
		Enabled = { Type = "Bool", Default = true },
		Face = { Type = "Font" },
		Fov = { Type = "Float", Default = 2.5, Min = 10.0, Max = 120.0 },
		Label = { Type = "String", Default = "Hello" },
		Offset = { Type = "Vec2", Default = Vec2(1, 2) },
		Prefab = { Type = "Prefab" },
		Rotation = { Type = "Quat", Default = Quat.Identity },
		Skin = { Type = "Material" },
		Sky = { Type = "EnvironmentMap" },
		Stage = { Type = "Scene" },
		Target = { Type = "Entity" },
		Tint = { Type = "Color", Default = Color(1, 0.5, 0, 1) },
	}

	function Spinner:GetSpeed()
		return self.Count
	end

	return Spinner
	)lua";

	// A JSON array of numbers, which is how section 9.2.2 writes a value type.
	Basalt::Json::Document Numbers(std::initializer_list<double> components)
	{
		Basalt::Json::Document array = Basalt::Json::Document::array();
		for (const double component : components)
			array.push_back(component);
		return array;
	}

	// RegisterAsset is protected (04-AssetSystem.md section 4.3): a test that needs
	// an asset in the manager hands one in the way every loader does.
	class TestAssets final : public Basalt::RuntimeAssetManager
	{
	public:
		using Basalt::RuntimeAssetManager::RuntimeAssetManager;

		void Add(const Basalt::Ref<Basalt::ScriptAsset>& script, Basalt::AssetMetadata metadata)
		{
			RegisterAsset(script, std::move(metadata));
		}
	};

	Basalt::ScriptPropertySchema Parse(const char* source)
	{
		const Basalt::ScriptSchemaResult result = Basalt::ParseScriptSchema(source, "@spinner.lua");
		return Basalt::ScriptPropertySchema{ result.Properties };
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label, so it is selected
// by nothing.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: property schema")
	{
		const Basalt::ScriptSchemaResult parsed = Basalt::ParseScriptSchema(EveryTypeSource, "@spinner.lua");
		CHECK_MESSAGE(parsed.Errors.empty(), "a valid script produced " << parsed.Errors.size() << " errors");
		CHECK(parsed.Warnings.empty());

		// Section 9.2.2 lists properties sorted by name everywhere they are shown.
		std::vector<std::string> names;
		for (const Basalt::ScriptPropertyDesc& property : parsed.Properties)
			names.push_back(property.Name);
		CHECK(names.size() == 19);
		CHECK(std::is_sorted(names.begin(), names.end()));
		CHECK(names.front() == "Axis");
		CHECK(names.back() == "Tint");

		// Every type is the one declared, and a reference type takes no default.
		const Basalt::ScriptPropertySchema schema = Basalt::ScriptPropertySchema{ parsed.Properties };
		CHECK(Basalt::IsReferencePropertyType(Basalt::ScriptPropertyType::Mesh));
		CHECK(Basalt::IsPropertyDefaultValue(*schema.Find("Body"), Basalt::Json::Document{}));
		CHECK(Basalt::ToName(Basalt::ScriptPropertyType::EnvironmentMap) == "EnvironmentMap");

		// The declared defaults, in the JSON form of section 9.2.2.
		CHECK(schema.Find("Enabled")->Default.get<bool>() == true);
		CHECK(schema.Find("Enabled")->Default.get<int>() == 1);
		CHECK(schema.Find("Count")->Default.get<int>() == 5);
		CHECK(schema.Find("Label")->Default.get<std::string>() == "Hello");
		CHECK(schema.Find("Offset")->Default.size() == 2);
		CHECK(schema.Find("Tint")->Default.at(1).get<double>() == doctest::Approx(0.5));
		CHECK(schema.Find("Difficulty")->Default.get<std::string>() == "Hard");
		CHECK(schema.Find("Target")->Default.is_null());

		// A declared default is clamped like any other value: 2.5 is below `Fov`'s
		// Min of 10.
		const Basalt::Json::Document clamped = Basalt::NormalizePropertyValue(*schema.Find("Fov"), schema.Find("Fov")->Default);
		CHECK(clamped.get<double>() == doctest::Approx(10.0));

		// Overrides: a value of the declared type wins, one of the wrong type falls
		// back to the default with the message of section 9.2.2, and a name the script
		// does not declare is not the schema's to answer for (section 5.2.6 keeps it
		// until the scene is saved).
		std::map<std::string, Basalt::Json::Document> overrides;
		CHECK(Basalt::AssignScriptProperty(overrides, schema, "Count", 8).IsOk());
		CHECK(Basalt::AssignScriptProperty(overrides, schema, "Label", "Goodbye").IsOk());
		CHECK(Basalt::AssignScriptProperty(overrides, schema, "Difficulty", "Easy").IsOk());
		CHECK(Basalt::AssignScriptProperty(overrides, schema, "Nope", 1.0).IsError());
		// A whole number above an Int's Max, and one below a Float's Min.
		CHECK(Basalt::AssignScriptProperty(overrides, schema, "Count", 99.0).IsOk());
		CHECK(Basalt::AssignScriptProperty(overrides, schema, "Fov", -4.0).IsOk());

		std::vector<std::string> reported;
		const std::map<std::string, Basalt::Json::Document> resolved =
			Basalt::ResolveScriptProperties(schema, overrides, [&reported](const std::string& message) { reported.push_back(message); });

		CHECK(reported.empty());
		CHECK(resolved.size() == 19);
		CHECK(resolved.at("Count").get<double>() == doctest::Approx(10.0)); // clamped to Max
		CHECK(resolved.at("Fov").get<double>() == doctest::Approx(10.0));   // clamped to Min
		CHECK(resolved.at("Label").get<std::string>() == "Goodbye");
		CHECK(resolved.at("Difficulty").get<std::string>() == "Easy");
		CHECK(resolved.at("Enabled").get<bool>() == true); // untouched, still the default
		CHECK(!resolved.contains("Nope"));

		// An override of the wrong type is worked around, not refused: the scene file
		// is already on disk (section 9.2.2).
		std::map<std::string, Basalt::Json::Document> wrong;
		wrong["Count"] = "eight";
		wrong["Label"] = 7;
		reported.clear();
		const std::map<std::string, Basalt::Json::Document> healed =
			Basalt::ResolveScriptProperties(schema, wrong, [&reported](const std::string& message) { reported.push_back(message); });
		CHECK(reported.size() == 2);
		CHECK(reported.front() == "script property 'Count' has invalid value; using default");
		CHECK(healed.at("Count").get<int>() == 5);
		CHECK(healed.at("Label").get<std::string>() == "Hello");

		// A Quat is normalised on load, and a zero one falls back to the identity.
		CHECK(Basalt::NormalizePropertyValue(*schema.Find("Rotation"), Numbers({ 0.0, 0.0, 2.0, 0.0 })).at(2).get<double>() ==
			doctest::Approx(1.0));
		CHECK(Basalt::NormalizePropertyValue(*schema.Find("Rotation"), Numbers({ 0.0, 0.0, 0.0, 0.0 })).at(3).get<double>() ==
			doctest::Approx(1.0));

		// Schema errors make the asset errored (section 9.2.2).
		CHECK(Basalt::ParseScriptSchema("local class = {}\nreturn 5\n", "@bad.lua").Errors.size() == 1);
		CHECK(Basalt::ParseScriptSchema("local class = = {}\nreturn class\n", "@syntax.lua").Errors.size() == 1);

		const Basalt::ScriptSchemaResult badDefault =
			Basalt::ParseScriptSchema("return { Properties = { Speed = { Type = \"Float\", Default = \"fast\" } } }\n", "@bad.lua");
		CHECK(badDefault.Errors.size() == 1);
		CHECK(badDefault.Properties.empty());

		const Basalt::ScriptSchemaResult badEnum =
			Basalt::ParseScriptSchema("return { Properties = { Mode = { Type = \"Enum\" } } }\n", "@bad.lua");
		CHECK(badEnum.Errors.size() == 1);

		const Basalt::ScriptSchemaResult unknownKey =
			Basalt::ParseScriptSchema("return { Properties = { Speed = { Type = \"Float\", Unit = \"m/s\" } } }\n", "@warn.lua");
		CHECK(unknownKey.Errors.empty());
		CHECK(unknownKey.Warnings.size() == 1);

		// "Imported and instantiated", which is what this row's When column says:
		// the scene creates an instance and its `self` holds the converted values of
		// section 9.2.3, the override where there is a valid one and the default
		// where there is not.
		SUBCASE("a scene creates an instance")
		{
			const Basalt::AssetHandle handle(0x5);
			auto script = Basalt::CreateRef<Basalt::ScriptAsset>();
			script->SetData(EveryTypeSource, "@spinner.lua", parsed.Properties, {});

			Basalt::AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = Basalt::AssetType::Script;
			metadata.Path = "Scripts/Spinner.lua";
			TestAssets assets;
			assets.Add(script, metadata);

			Basalt::Scene scene("Scripting");
			Basalt::Entity first = scene.CreateEntity("First");
			Basalt::ScriptComponent& component = first.AddComponent<Basalt::ScriptComponent>();
			component.Script = handle;
			component.Properties["Count"] = 8;  // a valid override
			component.Properties["Label"] = 7;  // the wrong type: the default wins
			component.Properties["Fov"] = 45.0; // clamped is inside, so it stands

			Basalt::Scripting::ScriptEngine engine;
			REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");

			Basalt::RuntimeContext context;
			context.Assets = &assets;
			context.Scripts = &engine;
			REQUIRE_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

			const Basalt::Scripting::ScriptInstance* instance = engine.GetInstance(first);
			REQUIRE_MESSAGE(instance != nullptr, "the entity got an instance");
			CHECK(instance->GetEntityID() == first.GetUUID());
			CHECK(instance->GetScript() == handle);

			// A table index hands back a proxy, and a proxy hands its value back
			// with get<>.
			const sol::table& self = instance->GetSelf();
			CHECK(self["Count"].get<int>() == 8);
			CHECK(self["Label"].get<std::string>() == "Hello");
			CHECK(self["Fov"].get<double>() == doctest::Approx(45.0));
			CHECK(self["Enabled"].get<bool>() == true);
			CHECK(self["Difficulty"].get<std::string>() == "Hard");
			// A vector, a colour and a quaternion are the userdata of their type,
			// built by the script API's own constructor (section 9.2.3).
			CHECK(self["Axis"].get_type() == sol::type::userdata);
			// The instance's __index is the class table (section 9.3.5 step 2), so a
			// method the class defines is reachable through `self`.
			CHECK(self["GetSpeed"].get_type() == sol::type::function);
			CHECK_FALSE(self["Target"].valid());

			// A second entity with no override gets the defaults, and an entity
			// whose script is missing gets no instance and one error.
			Basalt::Entity second = scene.CreateEntity("Second");
			second.AddComponent<Basalt::ScriptComponent>();
			const std::vector<Basalt::Entity> created{ second };
			engine.CreateInstances(created);
			CHECK(engine.GetInstance(second) == nullptr);

			engine.EndSession();
			scene.OnRuntimeStop();
			CHECK(engine.GetInstance(first) == nullptr);
		}
	}

	TEST_CASE("Scripting: property values are typed")
	{
		const Basalt::ScriptPropertySchema schema = Parse("return { Properties = { Fov = { Type = \"Float\", Default = 60.0 } } }\n");
		CHECK(schema.Find("Fov") != nullptr);

		Basalt::ScriptComponent component;
		const Basalt::Result<void> assigned = Basalt::AssignScriptProperty(component.Properties, schema, "Fov", "wide angle");

		// 13-Testing.md: the assignment fails with ValidationFailed.
		CHECK(assigned.IsError());
		CHECK(assigned.GetError().Code == Basalt::ErrorCode::ValidationFailed);
		// And nothing was stored: an override is a value of the declared type or it
		// is not there.
		CHECK(component.Properties.empty());

		CHECK(Basalt::AssignScriptProperty(component.Properties, schema, "Fov", 90.0).IsOk());
		CHECK(component.Properties.at("Fov").get<double>() == doctest::Approx(90.0));

		// 11-AgentControl.md section 11.4: a null removes an override.
		CHECK(Basalt::AssignScriptProperty(component.Properties, schema, "Fov", Basalt::Json::Document{}).IsOk());
		CHECK(component.Properties.empty());

		// An undeclared name is refused as well: `Properties` holds only overrides
		// the schema accepts.
		CHECK(
			Basalt::AssignScriptProperty(component.Properties, schema, "Zoom", 2.0).GetError().Code == Basalt::ErrorCode::ValidationFailed);
	}
}
