// The section 10.3.3 clipboard, docs/design/13-Testing.md section 13.3.3: Copy
// writes the selected entities and their subtrees, Paste creates them with fresh
// IDs as one undo step, and anything on the clipboard that is not one of these is
// ignored.
//
// The unit is `EditorClipboard`'s neighbour `EntityClipboard`, which the hierarchy's
// row menu and the Edit menu both call, so what one offers is what the other does.
// The tests drive the string rather than the system clipboard: the envelope is the
// contract, and a test that pasted through ImGui would be testing ImGui's clipboard.

#include "Editor/Commands/EntityClipboard.h"

#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/Commands/UndoStack.h"
#include "Editor/EditorContext.h"

#include <doctest.h>

#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

using Basalt::CreateRef;
using Basalt::Entity;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::UUID;
using Basalt::Editor::EditorContext;
namespace Clipboard = Basalt::Editor::EntityClipboard;
using Basalt::Editor::Selection;

namespace
{
	std::vector<UUID> IdsOf(const Scene& scene)
	{
		std::vector<UUID> ids;
		for (const Entity& entity : const_cast<Scene&>(scene).GetEntitiesInCreationOrder())
			ids.push_back(entity.GetUUID());
		return ids;
	}

	std::vector<UUID> Without(const std::vector<UUID>& all, const std::vector<UUID>& known)
	{
		const std::unordered_set<UUID> exclude(known.begin(), known.end());
		std::vector<UUID> remaining;
		for (const UUID& id : all)
		{
			if (!exclude.contains(id)) remaining.push_back(id);
		}
		return remaining;
	}

	// A scene with a root, a child of it and an entity of its own: enough for a
	// subtree, a copy of one entity and a selection of two.
	Ref<Scene> MakeScene(EditorContext& context)
	{
		Ref<Scene> scene = CreateRef<Scene>("ClipboardScene");
		const Entity root = scene->CreateEntity("Root");
		const Entity child = scene->CreateEntity("Child");
		// SetParent takes the child first (05-ECS-Scene.md section 5.3.2).
		CHECK(scene->SetParent(child, root).IsOk());
		scene->CreateEntity("Other");
		context.SetEditScene(scene);
		return scene;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: copy writes the selection and its subtree")
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;

		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };
		Ref<Scene> scene = MakeScene(Context);

		const Entity root = scene->FindEntityByName("Root");
		const Entity other = scene->FindEntityByName("Other");

		{
			Selection selection;
			selection.Select(root.GetUUID());
			const Basalt::Json::Document entities = Clipboard::ReadText(Clipboard::BuildText(*scene, selection));
			REQUIRE_MESSAGE(!entities.is_null(), "the envelope this wrote reads back");
			CHECK_MESSAGE(entities.size() == 2, "copying a root copies its child with it");

			bool childFound = false;
			for (const Basalt::Json::Document& item : entities)
			{
				if (item.contains("Name") && item["Name"].get<std::string>() == "Child")
				{
					childFound = true;
					CHECK_MESSAGE(item.contains("Parent"), "the child names the parent it came from");
					if (item.contains("Parent") && item["Parent"].is_string())
					{
						CHECK(item["Parent"].get<std::string>() == root.GetUUID().ToString());
					}
				}
			}
			CHECK_MESSAGE(childFound, "the subtree holds the child");
		}

		// An entity outside the selection is not dragged in with it.
		Selection two;
		two.Select(root.GetUUID());
		two.Select(other.GetUUID(), Basalt::Editor::SelectionMode::Add);
		const Basalt::Json::Document pair = Clipboard::ReadText(Clipboard::BuildText(*scene, two));
		CHECK_MESSAGE(!pair.is_null(), "two selected entities copy as two");
		CHECK_MESSAGE(pair.size() == 3, "the root brings its child, and the other entity comes alone");
	}

	TEST_CASE("Editor: paste creates fresh entities in one undo step")
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;

		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };
		Ref<Scene> scene = MakeScene(Context);

		const Entity root = scene->FindEntityByName("Root");
		Selection selection;
		selection.Select(root.GetUUID());
		const Basalt::Json::Document entities = Clipboard::ReadText(Clipboard::BuildText(*scene, selection));
		REQUIRE_MESSAGE(!entities.is_null(), "there is something to paste");

		const std::vector<UUID> before = IdsOf(*scene);
		const size_t cursor = Context.GetUndoStack().GetCursor();

		const Result<uint64_t> pushed = Clipboard::Paste(Context, entities, UUID::Invalid());
		CHECK_MESSAGE(pushed.IsOk(), "the paste goes through the undo stack");
		CHECK(scene->GetEntitiesInCreationOrder().size() == before.size() + 2);
		// One composite command, so one Undo takes the whole paste back (section 10.3.3).
		CHECK_MESSAGE(Context.GetUndoStack().GetCursor() == cursor + 1, "a paste of two entities is one undo entry");

		const std::vector<UUID> added = Without(IdsOf(*scene), before);
		CHECK_MESSAGE(added.size() == 2, "the pasted entities have IDs of their own");
		CHECK_MESSAGE(scene->FindEntityByUUID(added[0]).IsValid(), "and they are in the scene");

		// Pasting the same clipboard again must not collide with what the first paste
		// created: the fresh IDs are drawn per paste, not read back off the envelope.
		const Result<uint64_t> again = Clipboard::Paste(Context, entities, UUID::Invalid());
		CHECK_MESSAGE(again.IsOk(), "the same clipboard pastes twice without colliding");
		CHECK(scene->GetEntitiesInCreationOrder().size() == before.size() + 4);

		// And undoing the two pastes one entry at a time leaves the scene as it was.
		while (Context.GetUndoStack().CanUndo())
		{
			CHECK(Context.GetUndoStack().Undo(Context).IsOk());
		}
		CHECK_MESSAGE(scene->GetEntitiesInCreationOrder().size() == before.size(), "undoing the pastes leaves the scene alone");
	}

	TEST_CASE("Editor: paste as a child puts the copy under the parent")
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;

		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };
		Ref<Scene> scene = MakeScene(Context);

		const Entity root = scene->FindEntityByName("Root");
		const Entity other = scene->FindEntityByName("Other");
		Selection selection;
		selection.Select(root.GetUUID());
		const Basalt::Json::Document entities = Clipboard::ReadText(Clipboard::BuildText(*scene, selection));
		REQUIRE_MESSAGE(!entities.is_null(), "there is something to paste");

		const std::vector<UUID> before = IdsOf(*scene);
		CHECK(Clipboard::Paste(Context, entities, other.GetUUID()).IsOk());

		const std::vector<UUID> added = Without(IdsOf(*scene), before);
		REQUIRE_MESSAGE(added.size() == 2, "both entities came");

		// The root lands under the entity the paste was asked for; the child keeps the
		// parent it was copied with, which is now the pasted root and not the old one.
		Entity pastedRoot = scene->FindEntityByUUID(added[0]);
		Entity pastedChild = scene->FindEntityByUUID(added[1]);
		CHECK_MESSAGE(pastedRoot.GetParent().GetUUID() == other.GetUUID(), "the root landed under the entity that was active");
		CHECK_MESSAGE(pastedChild.GetParent().GetUUID() == added[0], "the child came with it, under its own root");
	}

	TEST_CASE("Editor: a clipboard that is not one is ignored")
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;

		// An empty clipboard, a UUID copied out of the inspector, another format, a
		// version this build does not know and an envelope with nothing in it. None of
		// them is scene data, and none of them may reach a scene.
		CHECK_MESSAGE(Clipboard::ReadText("").is_null(), "an empty clipboard pastes nothing");
		CHECK_MESSAGE(Clipboard::ReadText("not json at all").is_null(), "plain text is not a clipboard");
		CHECK_MESSAGE(Clipboard::ReadText("{\"Format\":\"Other\",\"Version\":1,\"Entities\":[]}").is_null(),
			"another program's clipboard is not one");
		CHECK_MESSAGE(Clipboard::ReadText("{\"Format\":\"EntityClipboard\",\"Version\":99,\"Entities\":[{}]}").is_null(),
			"a clipboard from a newer editor is refused rather than half-read");
		CHECK_MESSAGE(Clipboard::ReadText("{\"Format\":\"EntityClipboard\",\"Version\":1,\"Entities\":[]}").is_null(),
			"a clipboard with no entities is no paste");
	}
} // namespace
