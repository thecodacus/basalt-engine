// The FeatureTest project's own tests, docs/design/13-Testing.md section 13.6.2
// (component coverage) and section 13.3.3's `FeatureTest:` rows: the project is
// the gate's subject, so these cases read it the way every consumer does -- as an
// open editor with the startup scene loaded -- rather than as data on disk.
//
// `FeatureTest: every component present with non-default fields` is what makes the
// project a coverage instrument: a component that no entity carries, or a field
// that is default in every entity, is a part of the API nothing exercises. The
// round-trip is the inverse guarantee: what the project commits is exactly what
// the engine writes, so a scene the engine cannot reproduce byte for byte is
// never the scene under test.

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"

#include <doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

using Basalt::ComponentDescriptor;
using Basalt::ComponentRegistry;
using Basalt::Entity;
using Basalt::FieldFlags;
using Basalt::Result;
using Basalt::Scene;
using Basalt::SceneSerializer;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::PlayState;
using Basalt::Testing::EditorFixtureOptions;
using Basalt::Testing::EditorTemplate;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// Whether `descriptor` is one every entity carries whatever the project says
	// (13-Testing.md section 13.6.2 step 1).
	bool IsAlwaysPresent(const ComponentDescriptor& descriptor)
	{
		return descriptor.Name == "ID" || descriptor.Name == "Name" || descriptor.Name == "Relationship" ||
			descriptor.Name == "WorldTransform";
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "FeatureTest: every component present with non-default fields")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* scene = context.GetEditScene();
		REQUIRE_MESSAGE(scene != nullptr, "the project opens with its startup scene");
		CHECK_MESSAGE(scene->GetEntityCount() > 0, "the startup scene is not empty");

		const std::vector<Entity> entities = scene->GetEntitiesInCreationOrder();
		REQUIRE_MESSAGE(entities.size() == scene->GetEntityCount(), "the iteration covers every entity");

		// One failure per missing item, so a run reports the whole gap and not the
		// first entry of it (section 13.6.2's last line).
		int missing = 0;

		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			std::vector<Entity> carriers;
			for (Entity entity : entities)
			{
				if (descriptor.Has != nullptr && descriptor.Has(entity))
				{
					carriers.push_back(entity);
				}
			}

			if (carriers.empty())
			{
				// `Inactive` is a tag component: the registry stores no payload for
				// one and its descriptor carries no hooks (ReflectMacros.h), so its
				// presence is read the way the engine reads it -- the entity's Active
				// flag, which is what Entity::SetActive writes.
				if (descriptor.Name == "Inactive")
				{
					const bool anyInactive =
						std::any_of(entities.begin(), entities.end(), [](Entity entity) { return !entity.IsActive(); });
					if (!anyInactive)
					{
						const std::string message = "Component coverage: Inactive is on no entity";
						FAIL_CHECK(message);
						missing++;
					}
					continue;
				}
				if (IsAlwaysPresent(descriptor) == false)
				{
					const std::string message = "Component coverage: " + descriptor.Name + " is on no entity";
					FAIL_CHECK(message);
					missing++;
				}
				continue;
			}

			// Step 1: the four the engine adds itself are on every entity.
			if (IsAlwaysPresent(descriptor))
			{
				if (carriers.size() != entities.size())
				{
					const std::string message = "Component coverage: " + descriptor.Name + " is missing from some entities";
					FAIL_CHECK(message);
					missing++;
				}
				continue;
			}

			// Step 2: every serialized field is non-default on at least one entity.
			// `ID` is the random one section 13.6.2 excludes.
			for (const auto& field : descriptor.Fields)
			{
				if ((field.Flags & FieldFlags::Serialize) == FieldFlags::None)
				{
					continue;
				}
				if (descriptor.Name == "ID" && field.Name == "ID")
				{
					continue;
				}
				bool nonDefault = false;
				for (Entity entity : carriers)
				{
					void* component = descriptor.TryGet(entity);
					if (component == nullptr)
					{
						continue;
					}
					if (!field.IsDefault(component))
					{
						nonDefault = true;
						break;
					}
				}

				if (!nonDefault)
				{
					const std::string message = "Component coverage: " + descriptor.Name + "." + field.Name + " is default in every entity";
					FAIL_CHECK(message);
					missing++;
				}
			}
		}

		CHECK_MESSAGE(missing == 0, "the project leaves a part of the component API unexercised");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "FeatureTest: scene round-trips")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		Scene* scene = layer.GetContext().GetEditScene();
		REQUIRE_MESSAGE(scene != nullptr, "the project opens with its startup scene");

		// What the project commits, read the way the engine reads it.
		const std::filesystem::path committed = GetProjectDirectory() / "Assets" / "Scenes" / "AllFeatures.scene";
		REQUIRE_MESSAGE(std::filesystem::exists(committed), "the committed scene file exists");
		std::ifstream file(committed, std::ios::binary);
		const std::string committedText((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		file.close();

		// Serialize, write, read back, serialize again: nothing may move. The file
		// is written the way every engine file is (03 section 3.11.1).
		const std::string once = Basalt::Json::Dump(SceneSerializer::Serialize(*scene));
		const std::filesystem::path roundTrip = GetTempDirectory() / "AllFeatures.roundtrip.scene";
		{
			std::ofstream out(roundTrip, std::ios::binary | std::ios::trunc);
			REQUIRE_MESSAGE(out.is_open(), "the round-trip file can be written");
			out << once;
		}

		std::ifstream back(roundTrip, std::ios::binary);
		const std::string backText((std::istreambuf_iterator<char>(back)), std::istreambuf_iterator<char>());
		back.close();

		const Result<Basalt::Json::Document> parsed = Basalt::Json::Parse(backText, "AllFeatures.roundtrip.scene");
		if (!parsed.IsOk())
		{
			FAIL(("the written scene does not parse: " + parsed.GetError().Message).c_str());
		}
		const Basalt::Json::Document written = parsed.GetValue();
		const Basalt::Ref<Scene> reloaded = Basalt::CreateRef<Scene>("RoundTrip");
		const Result<void> loaded = SceneSerializer::Deserialize(written, *reloaded);
		if (!loaded.IsOk())
		{
			FAIL(("the written scene does not read back: " + loaded.GetError().Message).c_str());
		}
		const std::string twice = Basalt::Json::Dump(SceneSerializer::Serialize(*reloaded));

		CHECK_MESSAGE(once == twice, "a scene that was written and read back serializes differently");
		CHECK_MESSAGE(committedText == once, "the committed scene file is not what the engine writes for it");
	}

	// The scripted half of the play-isolation guarantee (13-Testing.md section
	// 13.3.3): the FeatureTest project's entities carry scripts that move things
	// every frame, so a session that runs 120 of them is a session that changes the
	// runtime scene on purpose -- and still may not touch the edit scene.
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: play stop leaves edit scene unchanged")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "the project opens with its startup scene");

		const std::string before = Basalt::Json::Dump(SceneSerializer::Serialize(*editScene));
		const uint32_t entitiesBefore = editScene->GetEntityCount();

		const Result<void> started = layer.StartPlay();
		REQUIRE_MESSAGE(started.IsOk(), (started.IsOk() ? std::string("StartPlay") : started.GetError().Message).c_str());
		Scene* runtime = context.GetRuntimeScene().get();
		REQUIRE_MESSAGE(runtime != nullptr, "a session has a runtime scene");
		CHECK_MESSAGE(runtime != editScene, "the runtime scene is a copy");

		Tick(120);

		REQUIRE(layer.StopPlay().IsOk());
		CHECK(context.GetPlayState() == Basalt::Editor::PlayState::Edit);
		CHECK_MESSAGE(Basalt::Json::Dump(SceneSerializer::Serialize(*editScene)) == before, "120 scripted frames changed the edit scene");
		CHECK(editScene->GetEntityCount() == entitiesBefore);
	}
}
