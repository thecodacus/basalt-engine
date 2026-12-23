// Scene serializer tests, docs/design/13-Testing.md section 13.3 and the load
// and save rules of 05-ECS-Scene.md section 5.5.3.
//
// The file format is only useful if a scene survives a round trip unchanged,
// if data this build does not understand is not lost, and if a malformed file
// is an error rather than a crash. The copy and duplicate tests that use the
// serializer as a mechanism live in SceneTests.cpp with the scene itself.

#include "Basalt/Scene/SceneSerializer.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonMigrations.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using Basalt::ComponentDescriptor;
using Basalt::ComponentRegistry;
using Basalt::ErrorCode;
using Basalt::JsonMigrations;
using Basalt::LogLevel;
using Basalt::LogRecord;
using Basalt::PatchResult;
using Basalt::PatchSource;
using Basalt::Ref;
using Basalt::Result;
using Basalt::SceneSerializer;
using Basalt::Testing::TestEnvironment;
namespace Json = Basalt::Json;

// The corpus replay of 13-Testing.md section 13.3.1. It builds no
// TestEnvironment on purpose: nearly every corpus file is rejected, and every
// rejection is expected, so there is nothing to declare. What this test is
// for is the absence of a crash, which an assertion or a sanitizer report
// shows on its own.
TEST_SUITE("Slow")
{
	TEST_CASE("Serialization: fuzz corpus never crashes")
	{
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		namespace fs = std::filesystem;
		const fs::path directory = TestEnvironment::GetDataDirectory() / "Fuzz" / "Scenes";
		std::vector<fs::path> files;
		for (const fs::directory_entry& entry : fs::directory_iterator(directory))
		{
			if (entry.path().extension() == ".scene")
			{
				files.push_back(entry.path());
			}
		}
		// Sorted, so a failure names the same file on every run.
		std::sort(files.begin(), files.end());

		// 13-Testing.md section 13.3.1: the corpus is 200 committed files.
		REQUIRE_MESSAGE(files.size() == 200, "the fuzz corpus has " << files.size() << " files, expected 200");

		size_t loaded = 0;
		size_t rejected = 0;
		for (const fs::path& file : files)
		{
			const Result<Json::Document> parsed = Json::ParseFile(file);
			if (!parsed)
			{
				++rejected; // a syntax error is a rejection, not a crash
				continue;
			}

			auto scene = std::make_shared<Basalt::Scene>("Fuzz");
			const Result<void> result = SceneSerializer::Deserialize(parsed.GetValue(), *scene);
			if (!result)
			{
				++rejected;
				continue;
			}
			++loaded;

			// A file that loaded has to be a scene the rest of the engine can use,
			// which means it serializes again. An empty one is allowed: a scene
			// with no entities is a valid file.
			const Json::Document again = SceneSerializer::Serialize(*scene);
			CHECK_MESSAGE(again.is_object(), file.filename() << " reserialized to nothing");
		}

		// A corpus that loads everything, or that nothing loads at all, would
		// pass without testing the loader.
		CHECK_MESSAGE(loaded > 0, "no corpus file loaded");
		CHECK_MESSAGE(rejected > 0, "no corpus file was rejected");
	}
}

TEST_SUITE("Unit")
{
	TEST_CASE("Serialization: every component round-trips")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		auto source = std::make_shared<Basalt::Scene>("RoundTrip");
		Basalt::Entity root = source->CreateEntity("Root");
		Basalt::Entity child = source->CreateEntity("Child", root);
		Basalt::Entity grandchild = source->CreateEntity("Grandchild", child);
		root.SetActive(false);

		// Every registered component the file does not carry as an entity header
		// key, with the registry's own test values (03-CoreSystems.md section
		// 3.10.3), so no field is left at the default the round trip would hide.
		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			if (SceneSerializer::IsEntityLevelComponent(descriptor.Name))
			{
				continue;
			}
			for (const Basalt::Entity& entity : { root, child, grandchild })
			{
				// Add asserts when the component is already there, and Transform
				// is one of the components every entity carries (section 5.2.1).
				void* component = nullptr;
				if (descriptor.Has(entity))
				{
					component = descriptor.TryGet(entity);
				}
				else
				{
					component = descriptor.Add(entity);
				}
				if (component == nullptr)
				{
					continue; // a tag component carries no fields
				}
				const Result<PatchResult> patched = ComponentRegistry::ApplyPatch(
					descriptor, component, ComponentRegistry::GetTestValues(descriptor), PatchSource::Internal);
				REQUIRE_MESSAGE(patched.IsOk(), "the test values of '" << descriptor.Name << "' were rejected");
			}
		}

		const std::string first = Json::Dump(SceneSerializer::Serialize(*source));

		auto loaded = std::make_shared<Basalt::Scene>("Placeholder");
		const Result<void> result = SceneSerializer::Deserialize(SceneSerializer::Serialize(*source), *loaded);
		REQUIRE_MESSAGE(result.IsOk(), "the first load failed: " << result.GetError().Message);

		CHECK(loaded->GetName() == "RoundTrip");
		CHECK(loaded->GetEntityCount() == source->GetEntityCount());
		CHECK(loaded->GetRootEntities() == source->GetRootEntities());

		// The two texts are identical: pre-order, registry order, reflection
		// order and the omitted defaults all agree (section 5.5.3).
		CHECK(Json::Dump(SceneSerializer::Serialize(*loaded)) == first);

		// The grandchild really is under the child, which is what the entity
		// order above depends on.
		Basalt::Entity loadedChild = loaded->FindEntityByName("Child");
		CHECK(loadedChild.IsValid());
		CHECK(loadedChild.GetChildren().size() == 1);
		// The root's inactive state, which the file carries as the `Active` key
		// rather than as a component (section 5.5.1).
		CHECK_FALSE(loaded->FindEntityByName("Root").IsActiveSelf());
		CHECK(loadedChild.IsActiveSelf());
	}

	TEST_CASE("Serialization: default fields are omitted")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		auto scene = std::make_shared<Basalt::Scene>("Defaults");
		Basalt::Entity entity = scene->CreateEntity("Camera");
		entity.AddComponent<Basalt::CameraComponent>();

		const Json::Document document = SceneSerializer::Serialize(*scene);
		const Json::Document* entities = Json::FindMember(document, "Entities");
		REQUIRE_MESSAGE(entities != nullptr, "the scene has an Entities array");
		REQUIRE_MESSAGE(entities->is_array(), "Entities is an array");
		REQUIRE_MESSAGE(entities->size() == 1, "one entity was written");

		const Json::Document* components = Json::FindMember((*entities)[0], "Components");
		REQUIRE_MESSAGE(components != nullptr, "the entity has a Components object");
		REQUIRE_MESSAGE(components->is_object(), "Components is an object");

		const Json::Document* camera = Json::FindMember(*components, "Camera");
		REQUIRE_MESSAGE(camera != nullptr, "the Camera component was written");
		// A component whose fields are all default is an empty object, not a
		// repeat of every default (section 5.5.3).
		CHECK(camera->is_object());
		CHECK(camera->empty());

		// A value the entity changed is written.
		entity.GetComponent<Basalt::CameraComponent>().FieldOfView = 90.0f;
		const Json::Document changedDocument = SceneSerializer::Serialize(*scene);
		const Json::Document* changed = Json::FindMember(changedDocument["Entities"][0]["Components"], "Camera");
		REQUIRE_MESSAGE(changed != nullptr, "the Camera component was written again");
		CHECK(changed->contains("FieldOfView"));
		CHECK_FALSE(changed->contains("NearClip"));
	}

	TEST_CASE("Serialization: scene settings round-trip")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		auto scene = std::make_shared<Basalt::Scene>("Settings");
		scene->CreateEntity("Box");

		// Section 5.5.1: omitted keys are defaults, so a scene at the defaults
		// writes an empty Settings object.
		const Json::Document defaults = SceneSerializer::Serialize(*scene);
		const Json::Document* defaultsSettings = Json::FindMember(defaults, "Settings");
		REQUIRE_MESSAGE(defaultsSettings != nullptr, "the scene has a Settings object");
		CHECK(defaultsSettings->is_object());
		CHECK(defaultsSettings->empty());

		// Only the overridden keys are written, and they come back.
		Basalt::SceneSettings settings;
		settings.Gravity = glm::vec3(0.0f, -20.0f, 0.0f);
		settings.FixedDeltaTime = 1.0f / 60.0f;
		scene->SetSettings(settings);
		const Json::Document written = SceneSerializer::Serialize(*scene);
		const Json::Document* writtenSettings = Json::FindMember(written, "Settings");
		REQUIRE_MESSAGE(writtenSettings != nullptr, "the scene has a Settings object");
		CHECK(writtenSettings->contains("Gravity"));
		CHECK(writtenSettings->contains("FixedDeltaTime"));
		// Not overridden, so not written (section 5.5.1).
		CHECK_FALSE(writtenSettings->contains("AmbientColor"));

		auto reload = std::make_shared<Basalt::Scene>("Settings");
		const Result<void> loaded = SceneSerializer::Deserialize(written, *reload);
		// This test loads a document it wrote itself, so a failure here would log an
		// unexpected error (13-Testing.md section 13.2.1).
		REQUIRE_MESSAGE(loaded, loaded.GetError().Message);
		CHECK(glm::all(glm::equal(*scene->GetSettings().Gravity, *reload->GetSettings().Gravity)));
		CHECK(reload->GetSettings().FixedDeltaTime.has_value());
		CHECK(reload->GetSettings().FixedDeltaTime.value_or(0.0f) == doctest::Approx(1.0f / 60.0f));
		// Section 5.4.1 step 1: a copy carries the settings, or the running scene
		// would simulate under different values than the edit scene it came from.
		CHECK(glm::all(glm::equal(*scene->GetSettings().Gravity, *Basalt::Scene::Copy(reload)->GetSettings().Gravity)));

		// A null FixedDeltaTime is the project's rate, the same as absent.
		Json::Document explicitNull = written;
		explicitNull["Settings"]["FixedDeltaTime"] = nullptr;
		auto nullScene = std::make_shared<Basalt::Scene>("Settings");
		REQUIRE_MESSAGE(SceneSerializer::Deserialize(explicitNull, *nullScene), "a null FixedDeltaTime loads");
		CHECK_FALSE(nullScene->GetSettings().FixedDeltaTime.has_value());
	}

	TEST_CASE("Serialization: malformed scene settings are refused")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		auto scene = std::make_shared<Basalt::Scene>("BadSettings");
		// Every case here is an expected failure, so each one is declared as such
		// rather than left to look like a bug (13-Testing.md section 13.2.1).
		struct Case
		{
			std::string_view Name;
			std::string_view Json;
			// A fragment of the message this file's error carries. The expectation
			// table counts a record against the first entry that matches, so each
			// case has to be distinguishable from the others.
			std::string_view Fragment;
		};
		const std::vector<Case> cases{
			{ "gravity is not an array",    R"({"Format":"Scene","Version":1,"Settings":{"Gravity":[0,-20]},"Entities":[]})",
             "expected array of 3 numbers"																											  },
			{ "gravity is out of range",    R"({"Format":"Scene","Version":1,"Settings":{"Gravity":[0,-5000,0]},"Entities":[]})",   "1000"              },
			{ "ambient is negative",        R"({"Format":"Scene","Version":1,"Settings":{"AmbientColor":[-1,0,0]},"Entities":[]})",
             "AmbientColor"																															 },
			{ "fixed dt is out of range",   R"({"Format":"Scene","Version":1,"Settings":{"FixedDeltaTime":5},"Entities":[]})",      "240"               },
			{ "settings are not an object", R"({"Format":"Scene","Version":1,"Settings":7,"Entities":[]})",                         "must be an object" },
		};
		for (const Case& testCase : cases)
		{
			// A malformed Settings is an expected failure, so the error it logs is
			// declared before it is written rather than left to look like a bug.
			env.ExpectLogError("Scene", testCase.Fragment, 1);

			const Result<Json::Document> parsed = Json::Parse(testCase.Json, "test.scene");
			REQUIRE_MESSAGE(parsed.IsOk(), "the fixture parses");
			const Result<void> loaded = SceneSerializer::Deserialize(parsed.GetValue(), *scene);
			CHECK_FALSE(loaded.IsOk());
			CHECK(loaded.GetError().Code == ErrorCode::ValidationFailed);
		}
	}

	TEST_CASE("Serialization: unknown fields are preserved")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		// A file from a build that knows more than this one: a field the current
		// Transform does not have, and a component it does not know at all.
		const std::string text = R"({
			"Format": "Scene",
			"Version": 1,
			"Name": "FromTheFuture",
			"Entities": [
				{
					"ID": "0000000000000001",
					"Name": "Root",
					"Components": {
						"Transform": { "Translation": [1, 2, 3], "Foo": 1 },
						"FutureThing": { "Bar": [true, "baz"], "Baz": { "Nested": 2 } }
					}
				}
			]
		})";
		const Result<Json::Document> parsed = Json::Parse(text, "FromTheFuture.scene");
		REQUIRE_MESSAGE(parsed.IsOk(), "the fixture parses");

		auto scene = std::make_shared<Basalt::Scene>("Placeholder");
		const Result<void> result = SceneSerializer::Deserialize(parsed.GetValue(), *scene);
		REQUIRE_MESSAGE(result.IsOk(), "the load failed: " << result.GetError().Message);

		// The known field still loaded, and the entity keeps its known data.
		Basalt::Entity root = scene->FindEntityByName("Root");
		CHECK(root.IsValid());
		CHECK(root.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(1.0f));

		const Json::Document saved = SceneSerializer::Serialize(*scene);
		const Json::Document* unknown = Json::FindMember(saved["Entities"][0], "_unknown");
		REQUIRE_MESSAGE(unknown != nullptr, "the unknown items were written back");
		REQUIRE_MESSAGE(unknown->is_object(), "_unknown is an object");
		CHECK((*unknown)["Transform.Foo"] == 1);
		CHECK((*unknown)["FutureThing"]["Bar"] == Json::Document::array({ true, "baz" }));
		CHECK((*unknown)["FutureThing"]["Baz"]["Nested"] == 2);

		// One Warn for the whole file lists them all (section 5.5.3 rule 4.1).
		std::vector<LogRecord> warnings = env.GetLogRecords(LogLevel::Warn);
		int sceneWarnings = 0;
		for (const LogRecord& record : warnings)
		{
			if (record.Tag == "Scene")
			{
				++sceneWarnings;
			}
		}
		CHECK_MESSAGE(sceneWarnings == 1, "exactly one Warn was logged, found " << sceneWarnings);
	}

	TEST_CASE("Serialization: migrations run in order")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		// The chain appends a distinct marker per step, so the order the markers
		// end up in proves the order the steps ran in (section 5.5.4).
		JsonMigrations::SetCurrentVersion("Scene", 3);
		JsonMigrations::Register("Scene", 1,
			[](Json::Document& document) -> Result<void>
			{
				document["Name"] = document["Name"].get<std::string>() + "-s1";
				return {};
			});
		JsonMigrations::Register("Scene", 2,
			[](Json::Document& document) -> Result<void>
			{
				document["Name"] = document["Name"].get<std::string>() + "-s2";
				return {};
			});

		auto scene = std::make_shared<Basalt::Scene>("Placeholder");
		const Result<Json::Document> v1 = Json::ParseFile(TestEnvironment::GetDataDirectory() / "Scenes/Migrations/V1/Basic.scene");
		REQUIRE_MESSAGE(v1.IsOk(), "the V1 fixture parses");
		const Result<void> migrated = SceneSerializer::Deserialize(v1.GetValue(), *scene);
		CHECK_MESSAGE(migrated.IsOk(), "the V1 file loaded: " << migrated.GetError().Message);
		CHECK(scene->GetName() == "Basic-s1-s2");
		CHECK(scene->FindEntityByName("Root").IsValid());

		// A file from the future is refused rather than half-read; the refusal is
		// an expected error, so the test declares it.
		env.ExpectLogError("Scene", "newer than", 1);
		auto futureScene = std::make_shared<Basalt::Scene>("Placeholder");
		const Result<void> tooNew = SceneSerializer::Deserialize(
			Json::Document{
				{ "Format",   "Scene"                 },
                { "Version",  99                      },
                { "Name",     "Future"                },
                { "Entities", Json::Document::array() }
        },
			*futureScene);
		CHECK_FALSE_MESSAGE(tooNew.IsOk(), "a version 99 file must be rejected");
		CHECK(tooNew.GetError().Code == ErrorCode::VersionTooNew);

		// The registry is process wide, so the chain comes back down: every other
		// test in this binary loads version 1 files.
		JsonMigrations::SetCurrentVersion("Scene", SceneSerializer::CurrentVersion);
	}

	TEST_CASE("Serialization: malformed json returns error")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		// A truncated file fails to parse, which is a load failure like any
		// other, so it logs the one Scene error a rejected document logs.
		auto loadText = [](std::string_view text, Basalt::Scene& scene) -> Result<void>
		{
			const Result<Json::Document> parsed = Json::Parse(text, "malformed.scene");
			if (!parsed)
			{
				BS_CORE_ERROR_TAG("Scene", "{}", parsed.GetError().Message);
				return parsed.GetError();
			}
			return SceneSerializer::Deserialize(parsed.GetValue(), scene);
		};

		struct Case
		{
			std::string_view Name;
			std::string_view Text;
			std::string_view ExpectedError;
		};
		const std::vector<Case> cases = {
			{ "truncated",                  R"({"Format":"Scene","Version":1,"Name":"T","Entities":[{"ID":"000000000000000","Name")",                                                                                      "parse"   },
			{ "wrong value types",          R"({"Format":"Scene","Version":"one","Name":"T","Entities":[]})",																											  "Version" },
			{ "no Format",                  R"({"Version":1,"Name":"T","Entities":[]})",																																   "Format"  },
			// A number too large for the parser's own range. nlohmann throws
			// out_of_range for it while reading, not a parse_error, so it used to
			// leave Parse as an exception and take the process with it -- a hostile
			// .scene file crashing the editor instead of being refused. The scene
			// fuzzer found this on its first long run.
			{ "a number too large to read",
             R"({"Format":"Scene","Version":1,"Name":"T","Entities":[{"ID":"0a00000000000001","Components":{"Transform":55555555555555000000000000000000000000000000000000000000E00000008198552921648689606.5555555}}]})",
             "malformed.scene"																																																	   },
		};

		for (const Case& testCase : cases)
		{
			env.ExpectLogError("Scene", testCase.ExpectedError, 1);
			auto scene = std::make_shared<Basalt::Scene>("Placeholder");
			const Result<void> result = loadText(testCase.Text, *scene);
			CHECK_MESSAGE(result.IsError(), testCase.Name << " must be rejected");
			// Nothing was created and the scene is still usable.
			CHECK(scene->GetEntityCount() == 0);
		}
	}
}
