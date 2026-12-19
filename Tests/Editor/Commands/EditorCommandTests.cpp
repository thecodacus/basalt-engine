// The concrete commands of docs/design/10-Editor.md section 10.4.2, tested with
// the named cases of docs/design/13-Testing.md section 13.3.3.
//
// Every case compares the whole edit scene through SceneSerializer, which is the
// only way to see a name, an ID, a hierarchy position, a component and a value
// at once (05-ECS-Scene.md section 5.5.1).

#include "Basalt/Core/Base.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/TestEnvironment.h"
#include "Editor/Commands/ComponentCommands.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/Commands/UndoStack.h"
#include "Editor/EditorContext.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using Basalt::CreateRef;
using Basalt::CreateScope;
using Basalt::Entity;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::SceneSerializer;
using Basalt::UUID;
using Basalt::Editor::AddComponentCommand;
using Basalt::Editor::CommandSource;
using Basalt::Editor::CreateEntityCommand;
using Basalt::Editor::DestroyEntityCommand;
using Basalt::Editor::DuplicateEntityCommand;
using Basalt::Editor::EditorCommand;
using Basalt::Editor::EditorContext;
using Basalt::Editor::RemoveComponentCommand;
using Basalt::Editor::RenameEntityCommand;
using Basalt::Editor::SetActiveCommand;
using Basalt::Editor::SetComponentFieldsCommand;
using Basalt::Editor::SetParentCommand;
using Basalt::Editor::SetTagCommand;
using Basalt::Editor::UndoStack;
using Basalt::Json::Document;
using Basalt::Json::FindMember;

namespace
{
	// The registry is initialized once per process (ComponentRegistry.h).
	void InitializeRegistry()
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;
	}

	// The whole edit scene as text: every name, ID, parent, component and value.
	std::string SerializeScene(Scene& scene)
	{
		return SceneSerializer::Serialize(scene).dump();
	}

	// A patch that moves an entity (03-CoreSystems.md section 3.10.3: a vector
	// field is an array of its components).
	Document TranslationPatch(float x, float y, float z)
	{
		Document document = Document::object();
		Document translation = Document::array();
		translation.push_back(x);
		translation.push_back(y);
		translation.push_back(z);
		document["Translation"] = std::move(translation);
		return document;
	}

	// The entity data of section 5.5.1 for one entity with a fixed ID.
	Document EntityData(const UUID& id, const std::string& name)
	{
		Document document = Document::object();
		document["ID"] = id.ToString();
		document["Name"] = name;
		document["Components"] = Document::object();
		return document;
	}

	// A small hierarchy: the root "Target" with a TagComponent, its child "Child"
	// and a second root "Other". Every command in these tests acts on one of them.
	struct CommandFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };

		CommandFixture()
		{
			InitializeRegistry();
			Ref<Scene> scene = CreateRef<Scene>("CommandScene");
			Entity target = scene->CreateEntity("Target");
			target.GetOrAddComponent<Basalt::TagComponent>().Tag = "Player";
			Entity child = scene->CreateEntity("Child");
			const Result<void> parented = scene->SetParent(child, target);
			CHECK(parented.IsOk());
			scene->CreateEntity("Other");
			Context.SetEditScene(scene);
		}

		Scene& GetScene() { return *Context.GetEditScene(); }
		UndoStack& GetUndo() { return Context.GetUndoStack(); }

		UUID ID(const std::string& name) { return GetScene().FindEntityByName(name).GetUUID(); }
	};

	// Runs a command through the stack, failing the test when it did not run.
	void Push(UndoStack& undo, EditorContext& context, Basalt::Scope<EditorCommand> command)
	{
		const Result<uint64_t> pushed = undo.Execute(std::move(command), CommandSource::UI, context);
		CHECK_MESSAGE(pushed.IsOk(), "the command did not run: " << (pushed.IsError() ? pushed.GetError().Message : std::string{}));
	}

	void UndoAll(UndoStack& undo, EditorContext& context)
	{
		size_t guard = 0;
		while (undo.CanUndo())
		{
			const Result<uint64_t> undone = undo.Undo(context);
			REQUIRE_MESSAGE(undone.IsOk(), "undo failed");
			// A command that fails on undo leaves the cursor where it was, so the
			// guard keeps a bug from spinning here forever.
			REQUIRE(guard++ < 10000);
		}
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: creating an entity under a parent puts it there")
	{
		// Section 10.4.2: the hierarchy creates an entity under the current selection,
		// and the command's parent parameter is what that selection is.
		CommandFixture fixture;
		const UUID createdID(0x1a0b0c0d0e0f1011ULL);
		Push(fixture.GetUndo(), fixture.Context,
			Basalt::Scope<EditorCommand>{ new CreateEntityCommand(EntityData(createdID, "Child"), fixture.ID("Other"), -1) });

		Entity child = fixture.GetScene().FindEntityByUUID(createdID);
		REQUIRE(child.IsValid());
		CHECK(child.GetParent().GetUUID() == fixture.ID("Other"));
		// Its own local transform, not the parent's world pose folded into it.
		CHECK(child.GetComponent<Basalt::TransformComponent>().Translation == glm::vec3(0.0f));

		// Undo takes the entity away, and the parent is untouched.
		REQUIRE(fixture.GetUndo().Undo(fixture.Context).IsOk());
		CHECK_FALSE(fixture.GetScene().FindEntityByUUID(createdID).IsValid());
	}

	TEST_CASE("Editor: every command undoes and redoes exactly")
	{
		// One entry per command type of section 10.4.2, each building its command
		// from a freshly built scene.
		struct Case
		{
			const char* Name;
			std::function<Basalt::Scope<EditorCommand>(CommandFixture&)> Make;
		};

		const UUID createdID(0x0a0b0c0d0e0f1011ULL);
		std::vector<Case> cases;
		cases.push_back({ "CreateEntityCommand", [&createdID](CommandFixture& fixture)
			{ return Basalt::Scope<EditorCommand>{ new CreateEntityCommand(EntityData(createdID, "Created"), UUID::Invalid(), -1) }; } });
		cases.push_back({ "DestroyEntityCommand",
			[](CommandFixture& fixture) { return Basalt::Scope<EditorCommand>{ new DestroyEntityCommand(fixture.ID("Child")) }; } });
		cases.push_back(
			{ "DuplicateEntityCommand", [](CommandFixture& fixture) {
				 return Basalt::Scope<EditorCommand>{ new DuplicateEntityCommand(fixture.ID("Target"), 2, glm::vec3{ 2.0f, 0.0f, 0.0f }) };
			 } });
		cases.push_back({ "SetParentCommand", [](CommandFixture& fixture)
			{ return Basalt::Scope<EditorCommand>{ new SetParentCommand(fixture.ID("Child"), fixture.ID("Other"), true) }; } });
		cases.push_back({ "RenameEntityCommand", [](CommandFixture& fixture)
			{ return Basalt::Scope<EditorCommand>{ new RenameEntityCommand(fixture.ID("Target"), "Renamed") }; } });
		cases.push_back({ "SetActiveCommand",
			[](CommandFixture& fixture) { return Basalt::Scope<EditorCommand>{ new SetActiveCommand(fixture.ID("Child"), false) }; } });
		cases.push_back({ "AddComponentCommand", [](CommandFixture& fixture)
			{ return Basalt::Scope<EditorCommand>{ new AddComponentCommand(fixture.ID("Other"), "Mesh", Document::object()) }; } });
		cases.push_back({ "RemoveComponentCommand", [](CommandFixture& fixture)
			{ return Basalt::Scope<EditorCommand>{ new RemoveComponentCommand(fixture.ID("Target"), "Tag") }; } });
		cases.push_back({ "SetComponentFieldsCommand", [](CommandFixture& fixture)
			{
				return Basalt::Scope<EditorCommand>{ new SetComponentFieldsCommand(
					fixture.ID("Target"), "Transform", TranslationPatch(1.5f, 2.5f, 0.0f), false) };
			} });
		cases.push_back({ "SetTagCommand",
			[](CommandFixture& fixture) { return Basalt::Scope<EditorCommand>{ new SetTagCommand(fixture.ID("Target"), "Enemy") }; } });

		for (const Case& testCase : cases)
		{
			CAPTURE(testCase.Name);
			CommandFixture fixture;
			const std::string before = SerializeScene(fixture.GetScene());

			Push(fixture.GetUndo(), fixture.Context, testCase.Make(fixture));
			const std::string after = SerializeScene(fixture.GetScene());
			CHECK_MESSAGE(after != before, "the command changed nothing");

			const Result<uint64_t> undone = fixture.GetUndo().Undo(fixture.Context);
			REQUIRE_MESSAGE(undone.IsOk(), "the undo ran");
			CHECK_MESSAGE(SerializeScene(fixture.GetScene()) == before, "undo did not restore the scene");

			const Result<uint64_t> redone = fixture.GetUndo().Redo(fixture.Context);
			REQUIRE_MESSAGE(redone.IsOk(), "the redo ran");
			CHECK_MESSAGE(SerializeScene(fixture.GetScene()) == after, "redo did not restore the command");
		}
	}

	TEST_CASE("Editor: random command sequences undo to start")
	{
		// One factory per command type, chosen at random over the entities that
		// exist. A command whose entity is gone fails and is not pushed, which is
		// what a real editor does with a stale selection.
		using Maker = std::function<Basalt::Scope<EditorCommand>(CommandFixture&, const std::vector<UUID>&, std::mt19937&)>;
		const std::vector<Maker> makers = {
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937&)
			{ return Basalt::Scope<EditorCommand>{ new RenameEntityCommand(ids[0], "Random") }; },
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937&)
			{ return Basalt::Scope<EditorCommand>{ new SetActiveCommand(ids[0], false) }; },
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937& rng)
			{
				const float x = static_cast<float>(rng() % 1000) / 8.0f;
				return Basalt::Scope<EditorCommand>{ new SetComponentFieldsCommand(
					ids[0], "Transform", TranslationPatch(x, 0.0f, 0.0f), false) };
			},
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937& rng)
			{
				const std::string tag = "T" + std::to_string(rng() % 1000);
				return Basalt::Scope<EditorCommand>{ new SetTagCommand(ids[0], tag) };
			},
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937&)
			{ return Basalt::Scope<EditorCommand>{ new RemoveComponentCommand(ids[0], "Tag") }; },
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937&)
			{ return Basalt::Scope<EditorCommand>{ new AddComponentCommand(ids[0], "Tag", Document::object()) }; },
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937& rng)
			{
				if (ids.size() < 2)
				{
					return Basalt::Scope<EditorCommand>{ new RenameEntityCommand(ids[0], "Parented") };
				}
				return Basalt::Scope<EditorCommand>{ new SetParentCommand(ids[0], ids[1], true) };
			},
			[](CommandFixture&, const std::vector<UUID>& ids, std::mt19937&)
			{ return Basalt::Scope<EditorCommand>{ new DuplicateEntityCommand(ids[0], 1, glm::vec3{ 0.0f, 0.0f, 1.0f }) }; },
		};

		for (int seed = 0; seed < 50; ++seed)
		{
			CAPTURE(seed);
			CommandFixture fixture;
			const std::string before = SerializeScene(fixture.GetScene());
			std::mt19937 rng(static_cast<uint32_t>(seed));
			std::uniform_int_distribution<size_t> pickEntity(0, 2);
			std::uniform_int_distribution<size_t> pickCommand(0, makers.size() - 1);

			size_t ran = 0;
			for (int step = 0; step < 30; ++step)
			{
				const std::vector<UUID>& roots = fixture.GetScene().GetRootEntities();
				std::vector<UUID> ids(roots.begin(), roots.end());
				if (ids.empty())
				{
					break;
				}
				const size_t entityPick = pickEntity(rng) % ids.size();
				std::vector<UUID> picked{ ids[entityPick] };
				if (ids.size() > 1)
				{
					picked.push_back(ids[(entityPick + 1) % ids.size()]);
				}
				const Result<uint64_t> pushed =
					fixture.GetUndo().Execute(makers[pickCommand(rng)](fixture, picked, rng), CommandSource::UI, fixture.Context);
				if (pushed.IsOk())
				{
					++ran;
				}
			}
			CHECK_MESSAGE(ran > 0, "the sequence ran no command at all");

			UndoAll(fixture.GetUndo(), fixture.Context);
			CHECK_MESSAGE(SerializeScene(fixture.GetScene()) == before, "undoing the sequence did not restore the scene");
		}
	}

	TEST_CASE("Editor: continuous gizmo drag merges into one undo step")
	{
		CommandFixture fixture;
		const std::string before = SerializeScene(fixture.GetScene());
		const UUID target = fixture.ID("Target");
		CHECK_EQ(fixture.GetUndo().GetCursor(), 0u);

		// One drag: 60 frames of the X field of the transform, all continuous.
		for (int frame = 1; frame <= 60; ++frame)
		{
			const float x = static_cast<float>(frame) / 10.0f;
			Push(fixture.GetUndo(), fixture.Context,
				CreateScope<SetComponentFieldsCommand>(target, "Transform", TranslationPatch(x, 0.0f, 0.0f), true));
		}

		// Section 10.4.2: the whole drag is one undo step.
		CHECK_EQ(fixture.GetUndo().GetCursor(), 1u);
		CHECK_EQ(fixture.GetUndo().GetEntries().size(), 1u);
		Entity entity = fixture.GetScene().FindEntityByUUID(target);
		CHECK(glm::epsilonEqual(entity.GetComponent<Basalt::TransformComponent>().Translation.x, 6.0f, 0.0001f));

		// One undo takes the whole drag back.
		REQUIRE(fixture.GetUndo().Undo(fixture.Context).IsOk());
		CHECK_EQ(fixture.GetUndo().GetCursor(), 0u);
		CHECK(SerializeScene(fixture.GetScene()) == before);

		// Two commands that are not continuous start an entry of their own each.
		Push(fixture.GetUndo(), fixture.Context,
			CreateScope<SetComponentFieldsCommand>(target, "Transform", TranslationPatch(9.0f, 0.0f, 0.0f), false));
		Push(fixture.GetUndo(), fixture.Context,
			CreateScope<SetComponentFieldsCommand>(target, "Transform", TranslationPatch(10.0f, 0.0f, 0.0f), false));
		CHECK_EQ(fixture.GetUndo().GetCursor(), 2u);
	}
} // namespace Basalt::Editor
