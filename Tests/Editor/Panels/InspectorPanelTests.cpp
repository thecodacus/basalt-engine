// The inspector's edit path, docs/design/10-Editor.md section 10.3.4: a widget
// edit goes through SetComponentFieldsCommand on the undo stack, so it is
// undoable like an RPC one, and an edit with several entities selected is one
// composite command.
//
// The frame part is the only check that catches a panel that draws itself wrong —
// an id stack that does not balance, a cursor moved past the window — which no
// command test can see. Dear ImGui reports those through its recoverable-error
// path, so the test collects them through the context's error callback.

#include "Editor/Panels/InspectorPanel.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Common/TestEnvironment.h"
#include "Editor/Commands/CommandUtils.h"
#include "Editor/Commands/PrefabCommands.h"
#include "Editor/Commands/UndoStack.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/HierarchyPanel.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

using Basalt::CreateRef;
using Basalt::Entity;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::UUID;
using Basalt::Editor::CommandSource;
using Basalt::Editor::EditorContext;
using Basalt::Editor::HierarchyPanel;
using Basalt::Editor::InspectorPanel;
using Basalt::Editor::UndoStack;
using Basalt::Json::Document;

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

	// Collects Dear ImGui's recoverable errors for one frame.
	void CollectImGuiError(ImGuiContext*, void* userData, const char* message)
	{
		auto* errors = static_cast<std::vector<std::string>*>(userData);
		errors->emplace_back(message);
	}

	// The schema of 09-Scripting.md section 9.2.2's example: one property of every
	// kind the inspector draws a widget for.
	Basalt::ScriptPropertySchema SpinnerSchema()
	{
		return Basalt::ScriptPropertySchema{
			std::vector<Basalt::ScriptPropertyDesc>{
													Basalt::ScriptPropertyDesc{ .Name = "Count",
					.Type = Basalt::ScriptPropertyType::Int,
					.Default = 3,
					.Min = std::nullopt,
					.Max = std::nullopt,
					.EnumValues = {},
					.Tooltip = {} },
													Basalt::ScriptPropertyDesc{ .Name = "Speed",
					.Type = Basalt::ScriptPropertyType::Float,
					.Default = 1.0,
					.Min = 0.0,
					.Max = 10.0,
					.EnumValues = {},
					.Tooltip = {} },
													Basalt::ScriptPropertyDesc{ .Name = "Difficulty",
					.Type = Basalt::ScriptPropertyType::Enum,
					.Default = "Normal",
					.Min = std::nullopt,
					.Max = std::nullopt,
					.EnumValues = { "Easy", "Normal", "Hard" },
					.Tooltip = {} },
													}
		};
	}

	struct InspectorFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };

		InspectorFixture()
		{
			InitializeRegistry();
			Ref<Scene> scene = CreateRef<Scene>("InspectorScene");
			Entity cube = scene->CreateEntity("Cube");
			cube.GetOrAddComponent<Basalt::TagComponent>().Tag = "Prop";
			Entity other = scene->CreateEntity("Other");
			other.GetOrAddComponent<Basalt::TagComponent>().Tag = "Other";
			const Result<void> parented = scene->SetParent(other, cube);
			CHECK(parented.IsOk());
			Context.SetEditScene(scene);
		}

		Scene& GetScene() { return *Context.GetEditScene(); }
		UndoStack& GetUndo() { return Context.GetUndoStack(); }
	};

	// Runs one Dear ImGui frame with both panels drawing, and returns the errors
	// Dear ImGui reported while they did.
	std::vector<std::string> DrawOneFrame(EditorContext& context)
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.0f, 600.0f);
		// The errors are collected, not asserted on: a failing frame still has to
		// finish so the test can report every problem at once.
		io.ConfigErrorRecoveryEnableAssert = false;
		// The engine's backend declares that it uploads the atlas itself
		// (ImGuiRendererNvrhi.cpp); without the flag Dear ImGui expects the legacy
		// GetTexData path, which this build does not have, and reports a missing font
		// texture every frame.
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		io.Fonts->AddFontDefault();

		std::vector<std::string> errors;
		ImGuiContext* ui = ImGui::GetCurrentContext();
		ui->ErrorCallback = &CollectImGuiError;
		ui->ErrorCallbackUserData = &errors;

		ImGui::NewFrame();
		HierarchyPanel hierarchy;
		InspectorPanel inspector;
		hierarchy.OnImGuiRender(context);
		inspector.OnImGuiRender(context);
		ImGui::EndFrame();
		ImGui::DestroyContext();
		return errors;
	}

	const Basalt::ComponentDescriptor* FindDescriptor(const char* name)
	{
		const Basalt::ComponentDescriptor* found = Basalt::ComponentRegistry::FindByName(name);
		return found;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(InspectorFixture, "Editor: inspector script properties are schema-checked and undoable")
	{
		SUBCASE("an override is written, undone and reset")
		{
			Basalt::Entity cube = GetScene().FindEntityByName("Cube");
			Basalt::ScriptComponent& script = cube.GetOrAddComponent<Basalt::ScriptComponent>();
			const Basalt::ComponentDescriptor* descriptor = FindDescriptor("Script");
			REQUIRE_MESSAGE(descriptor != nullptr, "Script is registered");
			const Basalt::ScriptPropertySchema schema = SpinnerSchema();

			InspectorPanel inspector;
			inspector.WriteScriptProperty(
				Context, GetScene(), cube, { cube }, *descriptor, script, schema, "Count", Basalt::Json::Document(7));

			const auto stored = script.Properties.find("Count");
			REQUIRE_MESSAGE(stored != script.Properties.end(), "the override was written");
			CHECK(stored->second == 7);
			CHECK(GetUndo().CanUndo());

			const Result<uint64_t> undone = GetUndo().Undo(Context);
			REQUIRE(undone.IsOk());
			CHECK(script.Properties.find("Count") == script.Properties.end());

			const Result<uint64_t> redone = GetUndo().Redo(Context);
			REQUIRE(redone.IsOk());
			CHECK(script.Properties.at("Count") == 7);

			// Section 10.3.4's reset: a null removes the override.
			inspector.WriteScriptProperty(
				Context, GetScene(), cube, { cube }, *descriptor, script, schema, "Count", Basalt::Json::Document());
			CHECK(script.Properties.find("Count") == script.Properties.end());
		}

		SUBCASE("a value the schema refuses is not written")
		{
			Basalt::Entity cube = GetScene().FindEntityByName("Cube");
			Basalt::ScriptComponent& script = cube.GetOrAddComponent<Basalt::ScriptComponent>();
			const Basalt::ComponentDescriptor* descriptor = FindDescriptor("Script");
			REQUIRE_MESSAGE(descriptor != nullptr, "Script is registered");
			const Basalt::ScriptPropertySchema schema = SpinnerSchema();

			InspectorPanel inspector;
			inspector.WriteScriptProperty(
				Context, GetScene(), cube, { cube }, *descriptor, script, schema, "Speed", Basalt::Json::Document("fast"));
			inspector.WriteScriptProperty(
				Context, GetScene(), cube, { cube }, *descriptor, script, schema, "Difficulty", Basalt::Json::Document("Impossible"));
			inspector.WriteScriptProperty(
				Context, GetScene(), cube, { cube }, *descriptor, script, schema, "Nope", Basalt::Json::Document(1));

			CHECK_MESSAGE(script.Properties.empty(), "nothing the schema refuses may be stored");
			CHECK_FALSE(GetUndo().CanUndo());
		}
	}

	TEST_CASE_FIXTURE(InspectorFixture, "Editor: inspector draws and edits are undoable")
	{
		SUBCASE("both panels draw a frame without an ImGui error")
		{
			Entity cube = GetScene().FindEntityByName("Cube");
			// A Script component with a property override, so the section 5.2.6
			// property path is drawn too. With no project open there is no schema to
			// draw, which is the fallback that must not blank the panel.
			cube.GetOrAddComponent<Basalt::ScriptComponent>().Properties["Speed"] = 2.5;
			Context.GetSelection().Select(cube.GetUUID());
			const std::vector<std::string> errors = DrawOneFrame(Context);
			const std::string first = errors.empty() ? std::string{} : errors.front();
			CHECK_MESSAGE(errors.empty(), "the panels reported an ImGui error: " << first);
		}

		SUBCASE("one entity edits one field and undoes")
		{
			Entity cube = GetScene().FindEntityByName("Cube");
			const Basalt::ComponentDescriptor* transform = FindDescriptor("Transform");
			REQUIRE_MESSAGE(transform != nullptr, "Transform is registered");

			Document patch = Document::array();
			patch.push_back(1.5f);
			patch.push_back(2.5f);
			patch.push_back(3.5f);

			InspectorPanel inspector;
			inspector.EditField(Context, GetScene(), cube, { cube }, *transform, "Translation", patch, false);

			const glm::vec3 moved = cube.GetComponent<Basalt::TransformComponent>().Translation;
			CHECK(moved == glm::vec3(1.5f, 2.5f, 3.5f));
			REQUIRE(GetUndo().CanUndo());

			const Result<uint64_t> undone = GetUndo().Undo(Context);
			REQUIRE(undone.IsOk());
			CHECK(cube.GetComponent<Basalt::TransformComponent>().Translation == glm::vec3(0.0f));

			const Result<uint64_t> redone = GetUndo().Redo(Context);
			REQUIRE(redone.IsOk());
			CHECK(cube.GetComponent<Basalt::TransformComponent>().Translation == glm::vec3(1.5f, 2.5f, 3.5f));
		}

		SUBCASE("several selected entities edit in one composite command")
		{
			Entity cube = GetScene().FindEntityByName("Cube");
			Entity other = GetScene().FindEntityByName("Other");
			const Basalt::ComponentDescriptor* tag = FindDescriptor("Tag");
			REQUIRE_MESSAGE(tag != nullptr, "Tag is registered");

			Context.GetSelection().Select(cube.GetUUID());
			Context.GetSelection().Select(other.GetUUID(), Basalt::Editor::SelectionMode::Add);

			InspectorPanel inspector;
			inspector.EditField(Context, GetScene(), cube, { cube, other }, *tag, "Tag", Document("Shared"), false);

			CHECK(cube.GetComponent<Basalt::TagComponent>().Tag == "Shared");
			CHECK(other.GetComponent<Basalt::TagComponent>().Tag == "Shared");

			// Section 10.3.4: both writes are one undo step, not two.
			CHECK(GetUndo().GetEntries().size() == 1);

			const Result<uint64_t> undone = GetUndo().Undo(Context);
			REQUIRE(undone.IsOk());
			CHECK(cube.GetComponent<Basalt::TagComponent>().Tag != "Shared");
			CHECK(other.GetComponent<Basalt::TagComponent>().Tag != "Shared");
		}
	}
	TEST_CASE_FIXTURE(InspectorFixture, "Editor: the physics collider warnings follow 07-Physics 7.8")
	{
		SUBCASE("a RigidBody without a collider is flagged")
		{
			Entity body = GetScene().CreateEntity("LoneBody");
			body.GetOrAddComponent<Basalt::RigidBodyComponent>();

			const std::vector<std::string> warnings = InspectorPanel::CollectPhysicsWarnings(GetScene(), body);
			REQUIRE_MESSAGE(warnings.size() == 1, "exactly one warning: " << warnings.size());
			CHECK(warnings.front().find("no collider") != std::string::npos);
		}

		SUBCASE("a RigidBody with a collider is not flagged for the missing collider")
		{
			Entity body = GetScene().CreateEntity("BoxedBody");
			body.GetOrAddComponent<Basalt::RigidBodyComponent>();
			body.GetOrAddComponent<Basalt::BoxColliderComponent>();

			const std::vector<std::string> warnings = InspectorPanel::CollectPhysicsWarnings(GetScene(), body);
			for (const std::string& warning : warnings)
			{
				CHECK(warning.find("no collider") == std::string::npos);
			}
		}

		SUBCASE("a Dynamic body under a parent is flagged for the parenting rule")
		{
			// A fresh parent (the fixture already parents Other under Cube, so
			// reusing it would close a cycle). SetParent(child, parent).
			Entity cube = GetScene().FindEntityByName("Cube");
			Entity parent = GetScene().CreateEntity("RigidBodyParent");
			REQUIRE_MESSAGE(GetScene().SetParent(cube, parent).IsOk(), "Cube is parented under a new entity");
			cube.GetOrAddComponent<Basalt::RigidBodyComponent>();
			cube.GetOrAddComponent<Basalt::BoxColliderComponent>();

			const std::vector<std::string> warnings = InspectorPanel::CollectPhysicsWarnings(GetScene(), cube);
			bool foundParenting = false;
			for (const std::string& warning : warnings)
			{
				if (warning.find("parent transform") != std::string::npos) foundParenting = true;
			}
			CHECK_MESSAGE(foundParenting, "the Dynamic-under-parent warning is shown");
		}

		SUBCASE("a Static body under a parent is not flagged")
		{
			Entity cube = GetScene().FindEntityByName("Cube");
			Entity parent = GetScene().CreateEntity("StaticBodyParent");
			REQUIRE_MESSAGE(GetScene().SetParent(cube, parent).IsOk(), "Cube is parented under a new entity");
			Basalt::RigidBodyComponent& body = cube.GetOrAddComponent<Basalt::RigidBodyComponent>();
			body.Type = Basalt::BodyType::Static;
			cube.GetOrAddComponent<Basalt::BoxColliderComponent>();

			const std::vector<std::string> warnings = InspectorPanel::CollectPhysicsWarnings(GetScene(), cube);
			for (const std::string& warning : warnings)
			{
				CHECK(warning.find("parent transform") == std::string::npos);
			}
		}

		SUBCASE("a non-convex MeshCollider on a Dynamic body is flagged")
		{
			Entity body = GetScene().CreateEntity("MeshBody");
			body.GetOrAddComponent<Basalt::RigidBodyComponent>();
			Basalt::MeshColliderComponent& mesh = body.GetOrAddComponent<Basalt::MeshColliderComponent>();
			mesh.Convex = false;

			const std::vector<std::string> warnings = InspectorPanel::CollectPhysicsWarnings(GetScene(), body);
			bool foundMesh = false;
			for (const std::string& warning : warnings)
			{
				if (warning.find("non-convex") != std::string::npos) foundMesh = true;
			}
			CHECK_MESSAGE(foundMesh, "the non-convex-mesh warning is shown");
		}

		SUBCASE("an entity without a RigidBody is never flagged")
		{
			Entity plain = GetScene().CreateEntity("Plain");
			CHECK(InspectorPanel::CollectPhysicsWarnings(GetScene(), plain).empty());
		}
	}
	// Section 10.3.4's prefab bar. The bar's three buttons push the same commands the
	// hierarchy's row menu pushes and those are covered where they run; what is here is
	// the bar's own answer -- which prefab this entity belongs to, and the request its
	// "Select Asset" leaves for the Content Browser.
	TEST_CASE_FIXTURE(Basalt::Testing::HeadlessEditorFixture, "Editor: the inspector's prefab bar names the instance's prefab")
	{
		Start({});
		Basalt::Editor::EditorLayer& layer = GetEditorLayer();
		Basalt::Editor::EditorContext& context = layer.GetContext();
		Basalt::Scene* scene = context.GetEditScene();
		REQUIRE_MESSAGE(scene != nullptr, "the fixture has a scene open");

		InspectorPanel inspector;
		Basalt::Entity plain = scene->CreateEntity("Plain");
		Basalt::Entity nothing = plain;
		CHECK_MESSAGE(inspector.PrefabPathOf(context, nothing).empty(), "an ordinary entity has no prefab");
		const bool nothingToSelect = !inspector.SelectInstancePrefab(context, plain);
		CHECK_MESSAGE(nothingToSelect, "and there is no asset to select for it");
		const bool noRequest = !context.TakeRequestedAssetSelection().has_value();
		CHECK_MESSAGE(noRequest, "so no request was left behind");

		// A prefab of this project, and an instance of it made the way a drag makes one.
		Basalt::Entity source = scene->CreateEntity("Source");
		auto create =
			Basalt::CreateScope<Basalt::Editor::CreatePrefabCommand>(source.GetUUID(), std::string("Prefabs/Crate.prefab"), false);
		const Basalt::Editor::CreatePrefabCommand* pushed = create.get();
		const Basalt::Result<uint64_t> index = Basalt::Editor::PushCommand(context, std::move(create), Basalt::Editor::CommandSource::UI);
		REQUIRE_MESSAGE(index.IsOk(), "the prefab was written");
		const Basalt::AssetHandle prefab = pushed->GetPrefab();

		const std::filesystem::path assetsDirectory = GetProjectDirectory() / "Assets";
		const std::string droppedPath = Basalt::FileSystem::ToUtf8(assetsDirectory / "Prefabs" / "Crate.prefab");
		Basalt::Editor::HierarchyPanel hierarchy;
		bool dropped = false;
		for (int attempt = 0; attempt < 40 && !dropped; ++attempt)
		{
			dropped = hierarchy.DropPrefabAsset(context, *scene, Basalt::UUID::Invalid(), droppedPath);
			if (!dropped) Tick(4);
		}
		REQUIRE_MESSAGE(dropped, "the drop made an instance");

		// The instance is the root the drop added; the entity the prefab was made from
		// carries no prefab component.
		Basalt::Entity instance;
		for (const Basalt::UUID id : scene->GetRootEntities())
		{
			Basalt::Entity candidate = scene->FindEntityByUUID(id);
			if (candidate.IsValid() && candidate.HasComponent<Basalt::PrefabComponent>())
			{
				instance = candidate;
				break;
			}
		}
		REQUIRE_MESSAGE(instance.IsValid(), "the instance is a root of the scene");

		Basalt::Entity selected = instance;
		const std::string name = inspector.PrefabPathOf(context, selected);
		CHECK_MESSAGE(name.find("Crate.prefab") != std::string::npos, "the bar names the prefab");
		CHECK_MESSAGE(name.find("Prefabs") != std::string::npos, "by the path the browser shows");
		Basalt::Entity ask = instance;
		CHECK_MESSAGE(inspector.SelectInstancePrefab(context, ask), "the button asks for it");
		const std::optional<std::string> requested = context.TakeRequestedAssetSelection();
		REQUIRE_MESSAGE(requested.has_value(), "and the browser is asked");
		CHECK_MESSAGE(*requested == name, "for the very asset the bar names");
		const bool cleared = !context.TakeRequestedAssetSelection().has_value();
		CHECK_MESSAGE(cleared, "one request is taken once");
		(void)prefab;
	}

} // namespace TEST_SUITE("Editor")
