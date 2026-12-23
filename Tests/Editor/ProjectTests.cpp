// Opening and closing a project, docs/design/10-Editor.md sections 10.1.1,
// 10.1.2 and 10.6.3: the editor opens a project and the project's startup scene
// with it, and a scene with unsaved changes is not thrown away by a quit that
// nobody was asked about.
//
// The quit refusal is the user-facing half of the undo stack's dirty flag: an
// agent, the command line and the file-exit path all pass Force, and the window
// close path is the only one that must be refused, because the alternative is
// losing work with no way back.

#include "Editor/Project/Project.h"

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/AssetPipeline/AssetMetaFile.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/Commands/EditorCommand.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/EditorSettings.h"
#include "Editor/EntityFactory.h"
#include "Editor/SceneTemplate.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <filesystem>
#include <memory>
#include <string>

using Basalt::AssetHandle;
using Basalt::AssetMetadata;
using Basalt::AssetType;
using Basalt::AudioSourceComponent;
using Basalt::BuiltinEntity;
using Basalt::CameraComponent;
using Basalt::DirectionalLightComponent;
using Basalt::EditorSettings;
using Basalt::Entity;
using Basalt::ErrorCode;
using Basalt::FileSystem;
using Basalt::GizmoMode;
using Basalt::LoadEditorSettings;
using Basalt::MakeBuiltinEntityDocument;
using Basalt::MakeBuiltinEntityName;
using Basalt::MeshComponent;
using Basalt::PointLightComponent;
using Basalt::PostProcessComponent;
using Basalt::Ref;
using Basalt::Result;
using Basalt::SaveEditorSettings;
using Basalt::Scene;
using Basalt::SceneTemplate;
using Basalt::Scope;
using Basalt::SkyLightComponent;
using Basalt::SpotLightComponent;
using Basalt::TextComponent;
using Basalt::TransformComponent;
using Basalt::UUID;
using Basalt::Editor::AssetMetaFile;
using Basalt::Editor::CommandSource;
using Basalt::Editor::CreateEntityCommand;
using Basalt::Editor::EditorAssetManager;
using Basalt::Editor::EditorCommand;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::Project;
using Basalt::Json::Document;
using Basalt::Testing::EditorFixtureOptions;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// One mutation through the undo stack, which is what makes a scene dirty: the
	// scene holds the entity after the command and the stack knows how to take it
	// back out.
	Result<void> MakeOneEdit(EditorLayer& layer, Scene& scene, size_t entitiesBefore)
	{
		Document entityData = Document::object();
		entityData["ID"] = UUID{}.ToString();
		entityData["Name"] = "Edited by the test";
		entityData["Parent"] = nullptr;
		entityData["Components"] = Document::object();

		// UUID{} is a fresh random id, not the null one: the parent must be Invalid.
		Scope<EditorCommand> command = std::make_unique<CreateEntityCommand>(entityData, UUID::Invalid(), 0);
		const Result<uint64_t> executed =
			layer.GetContext().GetUndoStack().Execute(std::move(command), CommandSource::UI, layer.GetContext());
		if (!executed.IsOk()) return MakeError(executed.GetError().Code, "the command failed: {}", executed.GetError().Message);
		if (scene.GetEntityCount() != entitiesBefore + 1)
		{
			return MakeError(ErrorCode::ValidationFailed, "the entity did not reach the scene");
		}
		return {};
	}
	bool Holds(std::string_view text, std::string_view needle)
	{
		return text.find(needle) != std::string_view::npos;
	}

} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: unsaved quit is refused without force")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");
		CHECK_FALSE(context.GetUndoStack().IsDirty());

		CHECK_FALSE(Basalt::Application::Get().IsCloseRequested());

		// --- One undoable edit makes the scene dirty ---
		const size_t entitiesBefore = editScene->GetEntityCount();
		const Result<void> edited = MakeOneEdit(layer, *editScene, entitiesBefore);
		// The message outlives the macro: a temporary would dangle by the time doctest
		// prints it.
		const std::string editedMessage = edited.IsOk() ? std::string("the command executed") : edited.GetError().Message;
		REQUIRE_MESSAGE(edited.IsOk(), editedMessage.c_str());
		REQUIRE_MESSAGE(context.GetUndoStack().IsDirty(), "the stack reports unsaved changes");

		// --- Section 10.6.3: the refusal ---
		const Result<void> refused = layer.RequestQuit(false);
		CHECK_FALSE_MESSAGE(refused.IsOk(), "a quit that would lose work is refused");
		CHECK_MESSAGE(refused.GetError().Code == ErrorCode::InvalidState, "the refusal is InvalidState");

		// The editor is still running: a refused quit closes nothing.
		CHECK_MESSAGE(IsRunning(), "a refused quit leaves the editor running");
		CHECK_FALSE(Basalt::Application::Get().IsCloseRequested());
		Tick(1);
		CHECK_MESSAGE(context.GetUndoStack().IsDirty(), "the scene is still dirty");

		// --- Section 10.6.3: Force discards the changes and quits ---
		CHECK_MESSAGE(layer.RequestQuit(true).IsOk(), "Force discards the changes");
		CHECK_MESSAGE(Basalt::Application::Get().IsCloseRequested(), "the application was asked to close");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the unsaved-changes prompt runs the action it was raised for")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Basalt::Editor::EditorChrome& chrome = layer.GetChrome();

		// A headless editor never asks. Section 10.6.3 asks a windowed editor only, so an
		// agent, the command line and the tests reach the layer's own refusal instead.
		CHECK_FALSE_MESSAGE(
			chrome.AskBeforeDiscarding(layer, Basalt::Editor::UnsavedAction::OpenScene, "Main.scene"), "a headless editor asks nothing");

		// A second scene to open. The fixture's project holds the startup scene only, and
		// a default UUID is a random valid one, so the handle starts out invalid.
		const Result<AssetHandle> created = layer.NewScene("Scenes/Other.scene", SceneTemplate::Empty, false, false);
		const std::string createdMessage = created.IsOk() ? std::string("the scene was created") : created.GetError().Message;
		REQUIRE_MESSAGE(created.IsOk(), createdMessage.c_str());
		const AssetHandle other = created.GetValue();
		REQUIRE_MESSAGE(context.GetEditSceneHandle() != other, "a different scene is open");

		// --- One undoable edit makes the scene dirty, and the open it would lose is refused ---
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");
		const size_t entitiesBefore = editScene->GetEntityCount();
		const Result<void> edited = MakeOneEdit(layer, *editScene, entitiesBefore);
		const std::string editedMessage = edited.IsOk() ? std::string("the command executed") : edited.GetError().Message;
		REQUIRE_MESSAGE(edited.IsOk(), editedMessage.c_str());
		REQUIRE_MESSAGE(context.GetUndoStack().IsDirty(), "the stack reports unsaved changes");

		const Result<void> refused = layer.OpenScene(other);
		CHECK_FALSE_MESSAGE(refused.IsOk(), "opening another scene is refused while the open one is dirty");
		CHECK_MESSAGE(refused.GetError().Code == ErrorCode::InvalidState, "the refusal is InvalidState");
		CHECK_MESSAGE(context.GetEditSceneHandle() != other, "the refused open left the scene alone");

		// --- The windowed prompt asks, and the answer runs the action it names ---
		CHECK_MESSAGE(chrome.AskBeforeDiscarding(layer, Basalt::Editor::UnsavedAction::OpenScene, "Main.scene") == false,
			"a headless editor still asks nothing when the scene is dirty");

		chrome.SetPendingOpenScene(other);
		chrome.RunPendingAction(layer, Basalt::Editor::UnsavedAction::OpenScene);
		CHECK_MESSAGE(context.GetEditSceneHandle() == other, "the scene the prompt named is the one that opened");
		CHECK_FALSE_MESSAGE(context.GetUndoStack().IsDirty(), "the changes the user agreed to lose are gone");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: a new scene is created, saved and reloaded")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		EditorAssetManager& assets = GetAssets();
		const std::filesystem::path scenesDirectory = GetProjectDirectory() / "Assets" / "Scenes";
		const auto sceneFile = [&](const std::string& relative) { return scenesDirectory / FileSystem::FromUtf8(relative); };

		// --- Section 10.1.2: NewScene writes the Default3D template and opens it ---
		const Result<AssetHandle> created = layer.NewScene("Scenes/Level.scene");
		const std::string createdMessage = created.IsOk() ? std::string("NewScene") : created.GetError().Message;
		REQUIRE_MESSAGE(created.IsOk(), createdMessage.c_str());
		const AssetHandle level = created.GetValue();
		CHECK_MESSAGE(level.IsValid(), "the new scene has a handle");
		CHECK_MESSAGE(FileSystem::Exists(sceneFile("Level.scene")), "the scene file was written");
		CHECK_MESSAGE(FileSystem::Exists(sceneFile("Level.scene.meta")), "and its .meta with it");
		CHECK_MESSAGE(context.GetEditSceneHandle() == level, "the editor followed the scene it made");
		CHECK_MESSAGE(context.GetEditScenePath() == std::filesystem::path("Scenes/Level.scene"), "and knows where it lives");
		CHECK_MESSAGE(context.GetEditScene()->FindEntityByName("Main Camera").IsValid(), "Default3D brings a camera");
		CHECK_MESSAGE(context.GetEditScene()->FindEntityByName("Sky Light").IsValid(), "Default3D brings a sky light");

		// The `.meta` carries the same handle the registry gave out: section 4.7 step 3
		// re-imports an asset whose two disagree.
		const AssetMetadata* metadata = assets.GetMetadata(level);
		REQUIRE_MESSAGE(metadata != nullptr, "the new scene is registered");
		CHECK_MESSAGE(metadata->Type == AssetType::Scene, "it is registered as a scene");
		const AssetHandle metaHandle = Basalt::Editor::AssetMetaFile::ReadFile(sceneFile("Level.scene.meta")).GetValue().Handle;
		CHECK_MESSAGE(metaHandle == level, "the .meta names the same handle");

		// --- The refusals ---
		// A path outside the scenes folder is still fine; a path that is not a scene is not.
		const Result<AssetHandle> notAScene = layer.NewScene("Scenes/Level.txt");
		CHECK_FALSE(notAScene.IsOk());
		CHECK_MESSAGE(notAScene.GetError().Code == ErrorCode::ValidationFailed, "only .scene files are scenes");
		const Result<AssetHandle> escapes = layer.NewScene("../Outside.scene");
		CHECK_FALSE(escapes.IsOk());
		CHECK_MESSAGE(escapes.GetError().Code == ErrorCode::ValidationFailed, "a path cannot leave Assets/");
		// An existing file is work: it is only replaced when Overwrite says so.
		const Result<AssetHandle> taken = layer.NewScene("Scenes/Level.scene");
		CHECK_FALSE(taken.IsOk());
		CHECK_MESSAGE(taken.GetError().Code == ErrorCode::AlreadyExists, "an existing scene is not replaced silently");

		// --- An Empty scene has no entities of its own, and Open: false leaves the ---
		// --- scene that was open alone ---
		const Result<AssetHandle> blank = layer.NewScene("Scenes/Blank.scene", SceneTemplate::Empty, false);
		CHECK_MESSAGE(blank.IsOk(), "an empty scene is created");
		CHECK_MESSAGE(FileSystem::Exists(sceneFile("Blank.scene")), "the file is there to open later");
		CHECK_MESSAGE(context.GetEditSceneHandle() == level, "Open: false left the scene that was open alone");
		const Result<void> openedBlank = layer.OpenScene(blank.GetValue(), true);
		CHECK_MESSAGE(openedBlank.IsOk(), "the empty scene opens");
		CHECK_MESSAGE(context.GetEditScene()->GetEntityCount() == 0, "Empty has no entities");
		CHECK_MESSAGE(layer.OpenScene(level, true).IsOk(), "and the level opens again");

		// --- Section 10.1.2: SaveScene writes what the editor holds ---
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "the level is open");
		Entity box = editScene->CreateEntity("Box");
		CHECK(box.IsValid());
		CHECK_MESSAGE(layer.SaveScene().IsOk(), "the open scene saves to its own path");
		CHECK_FALSE(context.GetUndoStack().IsDirty());

		const Document written = Basalt::Json::ParseFile(sceneFile("Level.scene")).GetValue();
		const Document* nameValue = Basalt::Json::FindMember(written, "Name");
		REQUIRE_MESSAGE(nameValue != nullptr, "the saved file says what it is called");
		const std::string sceneName = Basalt::Json::ToString(*nameValue, "/Name").GetValue();
		CHECK_MESSAGE(sceneName == "Level", "the file is named after the scene");

		const Document* entitiesValue = Basalt::Json::FindMember(written, "Entities");
		const bool entitiesFound = entitiesValue != nullptr;
		REQUIRE_MESSAGE(entitiesFound, "the saved file holds the entities");
		REQUIRE_MESSAGE(entitiesValue->is_array(), "Entities is a list");
		bool foundBox = false;
		for (const Document& entity : *entitiesValue)
		{
			const Document* entityName = Basalt::Json::FindMember(entity, "Name");
			if (entityName != nullptr && Basalt::Json::ToString(*entityName, "/Name").GetValue() == "Box") foundBox = true;
		}
		CHECK_MESSAGE(foundBox, "the entity the editor added is in the file");

		// --- And OpenScene reads it back ---
		const Result<void> reloaded = layer.OpenScene(level, true);
		CHECK_MESSAGE(reloaded.IsOk(), "the saved scene reopens");
		CHECK_MESSAGE(context.GetEditScene()->FindEntityByName("Box").IsValid(), "what was saved comes back");

		// --- Section 10.1.2: a save to another path is a new asset ---
		{
			const Result<AssetHandle> saved = layer.NewScene("Scenes/Draft.scene", SceneTemplate::Empty, true);
			REQUIRE_MESSAGE(saved.IsOk(), "a second scene is open");
			const Result<void> edited = MakeOneEdit(layer, *context.GetEditScene(), context.GetEditScene()->GetEntityCount());
			CHECK_MESSAGE(edited.IsOk(), "the test edited the draft");

			const Result<AssetHandle> renamed = layer.SaveScene("Scenes/Draft2.scene");
			CHECK_MESSAGE(renamed.IsOk(), "the scene saves under a new name");
			const AssetHandle renamedHandle = renamed.IsOk() ? renamed.GetValue() : AssetHandle(0);
			CHECK_MESSAGE(renamedHandle != saved.GetValue(), "a save-as is a new asset");
			CHECK_MESSAGE(context.GetEditSceneHandle() == renamedHandle, "the editor follows the new asset");
			CHECK_MESSAGE(FileSystem::Exists(sceneFile("Draft2.scene")), "the new file is there");
			CHECK_MESSAGE(FileSystem::Exists(sceneFile("Draft.scene")), "the file it was made from is not deleted");
			CHECK_FALSE(context.GetUndoStack().IsDirty());
		}

		// --- Section 10.1.2: project.save writes the scene when it is dirty ---
		{
			const Result<void> edited = MakeOneEdit(layer, *context.GetEditScene(), context.GetEditScene()->GetEntityCount());
			CHECK_MESSAGE(edited.IsOk(), "the test edited the draft again");
			REQUIRE_MESSAGE(context.GetUndoStack().IsDirty(), "the scene is dirty");

			const Result<EditorLayer::SaveProjectResult> saved = layer.SaveProject();
			CHECK_MESSAGE(saved.IsOk(), "project.save writes a dirty scene that has a path");
			if (saved.IsOk())
			{
				CHECK_MESSAGE(saved.GetValue().SavedScenePath == "Scenes/Draft2.scene", "and says which scene it wrote");
				// Nothing changed the project file in memory: it is not rewritten.
				CHECK_FALSE(saved.GetValue().ProjectWritten);
			}
			CHECK_FALSE(context.GetUndoStack().IsDirty());
		}
	}

	// 03-CoreSystems.md section 3.6.4: the project declares the actions the game
	// reads, the editor hands them to the input system when it opens the project,
	// and a declaration the engine cannot read is refused at load rather than
	// opened with input that silently does nothing.
	TEST_CASE("Editor: project input actions are read and the ones 3.6.4 refuses are refused")
	{
		const auto projectWith = [](Basalt::Json::Document actions)
		{
			Basalt::Json::Document document = Basalt::Json::Document::object();
			document["Format"] = "Project";
			document["Version"] = 1;
			document["Name"] = "Actions";
			document["EngineVersion"] = "0.1.0";
			document["Settings"] = Basalt::Json::Document::object({
				{ "Input", Basalt::Json::Document::object({ { "Actions", actions } }) }
            });
			return Basalt::Editor::ProjectFile::FromJson(document);
		};
		const auto action = [](const char* name, Basalt::Json::Document bindings)
		{
			Basalt::Json::Document entry = Basalt::Json::Document::object();
			entry["Name"] = name;
			entry["Bindings"] = std::move(bindings);
			return entry;
		};
		const auto bindings = [](std::initializer_list<Basalt::Json::Document> entries)
		{
			Basalt::Json::Document list = Basalt::Json::Document::array();
			for (const Basalt::Json::Document& entry : entries)
				list.push_back(entry);
			return list;
		};

		// --- The four binding types, read into the engine's own table ---
		{
			const Basalt::Result<Basalt::Editor::ProjectFile> parsed = projectWith(bindings({
				action("Jump",
					bindings({
							  Basalt::Json::Document::object({ { "Type", "Key" }, { "Key", "Space" } }),
							  Basalt::Json::Document::object({ { "Type", "GamepadButton" }, { "Button", "A" } }),
							  }
                    )),
				action("Fire", bindings({ Basalt::Json::Document::object({ { "Type", "MouseButton" }, { "Button", "Left" } })                                                                                    }
                    )),
				action("MoveRight",
					bindings(
						{ Basalt::Json::Document::object({ { "Type", "GamepadAxis" }, { "Axis", "LeftX" }, { "Threshold", -0.5 } }) }
                    )),
			}));
			REQUIRE_MESSAGE(parsed.IsOk(), "a project with three well-formed actions was refused: " << parsed.GetError().Message);

			const Basalt::Result<std::vector<Basalt::InputAction>> read = Basalt::Editor::ReadInputActions(parsed.GetValue());
			REQUIRE_MESSAGE(read.IsOk(), "the actions were refused: " << read.GetError().Message);
			CHECK_MESSAGE(read.GetValue().size() == 3, "every declared action was read");

			const auto find = [&read](const char* name) -> const Basalt::InputAction*
			{
				for (const Basalt::InputAction& entry : read.GetValue())
				{
					if (entry.Name == name) return &entry;
				}
				return nullptr;
			};

			const Basalt::InputAction* jump = find("Jump");
			REQUIRE_MESSAGE(jump != nullptr, "Jump is missing");
			REQUIRE_MESSAGE(jump->Bindings.size() == 2, "Jump lost a binding");
			CHECK_MESSAGE(jump->Bindings[0].Type == Basalt::InputBindingType::Key, "the first binding is a key");
			CHECK_MESSAGE(jump->Bindings[0].Key == Basalt::KeyCode::Space, "Space did not survive");
			CHECK_MESSAGE(jump->Bindings[1].Type == Basalt::InputBindingType::GamepadButton, "the second is a button");
			CHECK_MESSAGE(jump->Bindings[1].Button == Basalt::GamepadButton::A, "A did not survive");

			const Basalt::InputAction* fire = find("Fire");
			REQUIRE_MESSAGE(fire != nullptr, "Fire is missing");
			REQUIRE_MESSAGE(fire->Bindings.size() == 1, "Fire lost its binding");
			CHECK_MESSAGE(fire->Bindings[0].Type == Basalt::InputBindingType::MouseButton, "the binding is a mouse button");
			CHECK_MESSAGE(fire->Bindings[0].Mouse == Basalt::MouseButton::Left, "the left button did not survive");

			const Basalt::InputAction* move = find("MoveRight");
			REQUIRE_MESSAGE(move != nullptr, "MoveRight is missing");
			REQUIRE_MESSAGE(move->Bindings.size() == 1, "MoveRight lost its binding");
			CHECK_MESSAGE(move->Bindings[0].Type == Basalt::InputBindingType::GamepadAxis, "the binding is an axis");
			CHECK_MESSAGE(move->Bindings[0].Axis == Basalt::GamepadAxis::LeftX, "the axis did not survive");
			CHECK_MESSAGE(std::fabs(move->Bindings[0].Threshold + 0.5f) < 1e-6f, "the threshold did not survive");
		}

		// --- Section 3.6.4's refusals, each with the JSON path of what is wrong ---
		struct Refusal
		{
			const char* What;
			Basalt::Json::Document Actions;
			const char* Path;
		};
		const std::vector<Refusal> refusals = {
			{ "an action with no name",                          bindings({ Basalt::Json::Document::object({ { "Bindings", bindings({}) } }) }),                     "Actions[0]"             },
			{ "an action name that is not an identifier",        bindings({ action("Jump Now", bindings({})) }),                                                     "Actions[0].Name"        },
			{ "an action declared twice",                        bindings({ action("Jump", bindings({})), action("Jump", bindings({})) }),                           "Actions[1].Name"        },
			{ "a binding that is not an object",                 bindings({ action("Jump", bindings({ 7 })) }),                                                      "Actions[0].Bindings[0]" },
			{ "a binding with no type",                          bindings({ action("Jump", bindings({ Basalt::Json::Document::object({ { "Key", "Space" } }) })) }),
             "Actions[0].Bindings[0]"																																						 },
			{ "a binding type the engine does not have",
             bindings({ action("Jump", bindings({ Basalt::Json::Document::object({ { "Type", "Telepathy" } }) })) }),
             "Actions[0].Bindings[0].Type"																																					},
			{ "a key name that is not a key",
             bindings({ action("Jump", bindings({ Basalt::Json::Document::object({ { "Type", "Key" }, { "Key", "NotAKey" } }) })) }),
             "Actions[0].Bindings[0].Key"																																					 },
			{ "a Key binding with a key the type does not have",
             bindings({ action("Jump", bindings({ Basalt::Json::Document::object({ { "Type", "Key" }, { "Axis", "LeftX" } }) })) }),
             "Actions[0].Bindings[0].Axis"																																					},
			{ "a mouse button name that is not one",
             bindings(
					{ action("Jump", bindings({ Basalt::Json::Document::object({ { "Type", "MouseButton" }, { "Button", "Thumb" } }) })) }),
             "Actions[0].Bindings[0].Button"																																				  },
			{ "an axis name that is not an axis",
             bindings({ action("Jump", bindings({ Basalt::Json::Document::object({ { "Type", "GamepadAxis" }, { "Axis", "Up" } }) })) }),
             "Actions[0].Bindings[0].Axis"																																					},
			{ "a threshold outside [0.05, 1]",
             bindings({ action("Jump",
					bindings(
						{ Basalt::Json::Document::object({ { "Type", "GamepadAxis" }, { "Axis", "LeftX" }, { "Threshold", 0.01 } }) })) }),
             "Actions[0].Bindings[0].Threshold"																																			   },
			{ "seventeen bindings",
             bindings({ action("Jump",
					[&]
					{
						Basalt::Json::Document many = Basalt::Json::Document::array();
						for (int i = 0; i < 17; ++i)
							many.push_back(Basalt::Json::Document::object({
								{ "Type", "Key" }, { "Key", "Space" } }));
						return many;
					}()) }),
             "Actions[0]"																																															 },
		};

		for (const Refusal& refusal : refusals)
		{
			CAPTURE(std::string{ refusal.What });
			const Basalt::Result<Basalt::Editor::ProjectFile> parsed = projectWith(refusal.Actions);
			CHECK_MESSAGE(parsed.IsError(), "the project was accepted");
			if (parsed.IsError())
			{
				CHECK_MESSAGE(parsed.GetError().Message.find(refusal.Path) != std::string::npos,
					"the message does not name " << refusal.Path << ": " << parsed.GetError().Message);
			}
		}
	}

	TEST_CASE("Editor: editor settings load, clamp and reset")
	{
		// A TestEnvironment owns a private temp directory and removes it on destruction,
		// which is where the settings files of this test are written.
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path directory = environment.GetTempDirectory();
		const std::filesystem::path settingsFile = directory / ".basalt" / "EditorSettings.json";

		// Section 10.7.1's table is the default of every field.
		{
			const EditorSettings defaults;
			CHECK_MESSAGE(defaults.FontSize == 15, "the font size defaults to 15");
			CHECK_MESSAGE(defaults.AutosaveIntervalSeconds == 120, "autosave defaults to 120 s");
			CHECK_MESSAGE(defaults.ClearConsoleOnPlay, "the console clears on play");
			CHECK_MESSAGE(defaults.ExternalScriptEditor.empty(), "no external editor is assumed");
			CHECK_MESSAGE(defaults.ShowGrid, "the grid is shown");
			CHECK_MESSAGE(defaults.ShowIcons, "and so are the icons");
			CHECK_FALSE_MESSAGE(defaults.ShowColliders, "a fresh project shows no collider wireframes");
			CHECK_FALSE_MESSAGE(defaults.ShowEditorOverlaysInPlay,
				"section 10.3.1: a running session hides the editor's visualisation until someone asks for it back");
			CHECK(defaults.Gizmo.Mode == GizmoMode::Translate);
			CHECK_MESSAGE(defaults.Gizmo.TranslateSnap == 0.5f, "the translate snap defaults to half a metre");

			// A project with no file uses the defaults, and writing nothing is not an error.
			const Result<EditorSettings> loaded = LoadEditorSettings(directory);
			CHECK_MESSAGE(loaded.IsOk(), "a project with no settings file opens with the defaults");
			CHECK_FALSE(FileSystem::Exists(settingsFile));
		}

		// A written file reads back, and a value outside a range is clamped rather than
		// rejected: an editor that will not start over a typo is worse than one that does.
		{
			EditorSettings written;
			written.FontSize = 99;
			written.AutosaveIntervalSeconds = 5;
			written.ShowGrid = false;
			written.ShowColliders = true;
			written.ShowEditorOverlaysInPlay = true;
			written.ExternalScriptEditor = "code -g {file}:{line}";
			written.Gizmo.Mode = GizmoMode::Rotate;
			written.Gizmo.TranslateSnap = 2.0f;
			written.Camera.FieldOfView = 75.0f;

			CHECK_MESSAGE(SaveEditorSettings(directory, written).IsOk(), "the file is written");
			CHECK_MESSAGE(FileSystem::Exists(settingsFile), "and it is where section 10.7.1 says");

			const Result<EditorSettings> read = LoadEditorSettings(directory);
			CHECK_MESSAGE(read.IsOk(), "the file reads back");
			if (read.IsOk())
			{
				CHECK_MESSAGE(read.GetValue().FontSize == 24, "a font size over the range is clamped to it");
				CHECK_MESSAGE(read.GetValue().AutosaveIntervalSeconds == 30, "an autosave under the range is clamped to it");
				CHECK_FALSE(read.GetValue().ShowGrid);
				// The View menu and the preferences panel write this one, and it is what
				// turns 07-Physics 6.12.4's wireframes on for every collider.
				CHECK_MESSAGE(read.GetValue().ShowColliders, "the collider toggle comes back on");
				CHECK_MESSAGE(read.GetValue().ShowEditorOverlaysInPlay, "so does the play-mode overlay toggle");
				CHECK(read.GetValue().Gizmo.Mode == GizmoMode::Rotate);
				CHECK_MESSAGE(read.GetValue().Gizmo.TranslateSnap == 2.0f, "a value inside its range is kept");
				CHECK_MESSAGE(read.GetValue().Camera.FieldOfView == 75.0f, "the camera subset comes back");
				CHECK_MESSAGE(read.GetValue().ExternalScriptEditor == "code -g {file}:{line}", "the command line comes back");
			}

			// 0 disables the autosave rather than being clamped up to the minimum.
			EditorSettings disabled;
			disabled.AutosaveIntervalSeconds = 0;
			CHECK_MESSAGE(SaveEditorSettings(directory, disabled).IsOk(), "the disabled setting is written");
			const Result<EditorSettings> disabledRead = LoadEditorSettings(directory);
			const int disabledInterval = disabledRead.IsOk() ? disabledRead.GetValue().AutosaveIntervalSeconds : -1;
			CHECK_MESSAGE(disabledInterval == 0, "0 keeps meaning disabled");
		}

		// Section 10.7.1: a file that is not editor settings is set aside and the defaults
		// are used. A file this machine cannot parse is the same story.
		{
			const std::string foreignDocument = "{ \"Format\": \"Project\", \"Name\": \"Tetris\" }";
			CHECK_MESSAGE(FileSystem::WriteText(settingsFile, foreignDocument).IsOk(), "a foreign document is written over the settings");
			const Result<EditorSettings> foreign = LoadEditorSettings(directory);
			CHECK_MESSAGE(foreign.IsOk(), "the editor still starts");
			const int foreignFontSize = foreign.IsOk() ? foreign.GetValue().FontSize : 0;
			CHECK_MESSAGE(foreignFontSize == 15, "and it starts with the defaults");
			CHECK_MESSAGE(FileSystem::Exists(directory / ".basalt" / "EditorSettings.json.bad"),
				"the file is kept as EditorSettings.json.bad rather than deleted");

			CHECK_MESSAGE(FileSystem::WriteText(settingsFile, "{ not json").IsOk(), "an unparseable file is written");
			const Result<EditorSettings> broken = LoadEditorSettings(directory);
			CHECK_MESSAGE(broken.IsOk(), "an unparseable file does not stop the editor either");
			const bool brokenShowsIcons = broken.IsOk() ? broken.GetValue().ShowIcons : false;
			CHECK_MESSAGE(brokenShowsIcons, "and the defaults are used");
		}
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the entity menu creates the entities it names")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* scene = context.GetEditScene();
		REQUIRE_MESSAGE(scene != nullptr, "the fixture has a scene open");

		// Section 10.3's Entity menu, one item at a time, each through the same
		// CreateEntityCommand the hierarchy's create menu pushes: an entity made from the
		// menu is an undoable scene edit, not a scene mutation of its own.
		const Result<Entity> camera = scene->FindEntityByName("Main Camera");
		REQUIRE_MESSAGE(camera.IsOk(), "the startup scene holds a camera");

		auto Create = [&context, scene](BuiltinEntity kind, const UUID& parent) -> Entity
		{
			const std::string name = MakeBuiltinEntityName(*scene, kind);
			const Result<uint64_t> pushed = PushCommand(
				context, CreateScope<CreateEntityCommand>(MakeBuiltinEntityDocument(*scene, kind, parent), parent, -1), CommandSource::UI);
			CHECK_MESSAGE(pushed.IsOk(), "the create command ran");
			if (!pushed.IsOk()) return Entity{};
			const Result<Entity> created = scene->FindEntityByName(name);
			CHECK_MESSAGE(created.IsOk(), (std::string("the created entity is named '") + name + "'").c_str());
			return created.IsOk() ? created.GetValue() : Entity{};
		};

		const Entity cube = Create(BuiltinEntity::Cube, UUID::Invalid());
		CHECK_MESSAGE(cube.IsValid(), "Create Cube made an entity");
		if (cube.IsValid())
		{
			const MeshComponent& mesh = cube.GetComponent<MeshComponent>();
			CHECK_MESSAGE(mesh.Mesh == UUID(Basalt::BuiltinAssets::MeshCube), "the cube carries the built-in cube mesh");
			CHECK_MESSAGE(mesh.Materials.size() == 1, "and exactly one material");
			if (!mesh.Materials.empty())
			{
				CHECK_MESSAGE(mesh.Materials[0] == UUID(Basalt::BuiltinAssets::MaterialDefaultLit), "which is the built-in lit one");
			}
			CHECK_MESSAGE(cube.GetComponent<TransformComponent>().Translation == glm::vec3(0.0F, 0.0F, 0.0F),
				"a created entity appears at its parent's origin");
		}

		// Every kind carries the components its name promises.
		struct Expectation
		{
			BuiltinEntity Kind;
			std::string_view Name;
			void (*Check)(const Entity&);
		};

		const Entity sphere = Create(BuiltinEntity::Sphere, UUID::Invalid());
		CHECK(sphere.IsValid());
		if (sphere.IsValid())
			CHECK_MESSAGE(sphere.GetComponent<MeshComponent>().Mesh == UUID(Basalt::BuiltinAssets::MeshSphere),
				"the sphere carries the built-in sphere mesh");

		const Entity skyLight = Create(BuiltinEntity::SkyLight, UUID::Invalid());
		CHECK(skyLight.IsValid());
		if (skyLight.IsValid())
		{
			CHECK_MESSAGE(skyLight.GetComponent<SkyLightComponent>().Environment == UUID(Basalt::BuiltinAssets::EnvironmentDefaultSky),
				"a sky light carries the built-in sky");
		}

		const Entity cameraEntity = Create(BuiltinEntity::Camera, UUID::Invalid());
		CHECK(cameraEntity.IsValid());
		if (cameraEntity.IsValid())
		{
			CHECK_MESSAGE(cameraEntity.HasComponent<CameraComponent>(), "Create Camera made a camera");
			CHECK_MESSAGE(cameraEntity.HasComponent<PostProcessComponent>(), "and the post process a camera needs to render");
		}

		const Entity pointLight = Create(BuiltinEntity::PointLight, UUID::Invalid());
		CHECK(pointLight.IsValid());
		CHECK_MESSAGE(pointLight.HasComponent<PointLightComponent>(), "Create Point Light made a point light");
		const Entity spotLight = Create(BuiltinEntity::SpotLight, UUID::Invalid());
		CHECK(spotLight.IsValid());
		CHECK_MESSAGE(spotLight.HasComponent<SpotLightComponent>(), "Create Spot Light made a spot light");
		const Entity directional = Create(BuiltinEntity::DirectionalLight, UUID::Invalid());
		CHECK(directional.IsValid());
		CHECK_MESSAGE(directional.HasComponent<DirectionalLightComponent>(), "Create Directional Light made a directional light");

		const Entity audio = Create(BuiltinEntity::AudioSource, UUID::Invalid());
		CHECK(audio.IsValid());
		if (audio.IsValid())
		{
			CHECK_MESSAGE(audio.GetComponent<AudioSourceComponent>().Clip == UUID(Basalt::BuiltinAssets::AudioSilent),
				"an audio source carries the silent clip until the user replaces it");
		}
		const Entity text = Create(BuiltinEntity::Text, UUID::Invalid());
		CHECK(text.IsValid());
		if (text.IsValid())
		{
			CHECK_MESSAGE(
				text.GetComponent<TextComponent>().Font == UUID(Basalt::BuiltinAssets::FontDefault), "text carries the default font");
		}
		const Entity empty = Create(BuiltinEntity::Empty, UUID::Invalid());
		CHECK(empty.IsValid());
		CHECK_MESSAGE(!empty.HasComponent<MeshComponent>(), "Create Empty made a bare entity");

		// The five remaining primitives.
		for (const BuiltinEntity kind : { BuiltinEntity::Plane, BuiltinEntity::Capsule, BuiltinEntity::Cylinder, BuiltinEntity::Cone })
		{
			const Entity primitive = Create(kind, UUID::Invalid());
			CHECK(primitive.IsValid());
			CHECK_MESSAGE(
				primitive.HasComponent<MeshComponent>(), (std::string(GetBuiltinEntityMenuName(kind)) + " made a mesh entity").c_str());
		}

		// A second Cube is named "Cube 1" rather than taking the first one's name.
		const Entity secondCube = Create(BuiltinEntity::Cube, UUID::Invalid());
		CHECK(secondCube.IsValid());
		if (secondCube.IsValid()) CHECK_MESSAGE(secondCube.GetName() == "Cube 1", "a second cube is named Cube 1");
		CHECK_MESSAGE(MakeBuiltinEntityName(*scene, BuiltinEntity::Cube) == "Cube 2", "and the next one is Cube 2");

		// Created under the selection: the parent is the entity the menu was opened on.
		Entity child = Create(BuiltinEntity::Cube, camera.GetValue().GetUUID());
		CHECK_MESSAGE(child.IsValid(), "a child cube was created");
		if (child.IsValid())
		{
			const Result<Entity> parent = child.GetParent();
			CHECK(parent.IsOk());
			if (parent.IsOk())
				CHECK_MESSAGE(parent.GetValue().GetUUID() == camera.GetValue().GetUUID(), "the cube is a child of the camera");
		}

		// Section 10.4: everything the menu made is undoable, one entry each.
		const size_t made = scene->GetEntityCount();
		CHECK(made > 15);
		for (int step = 0; step < 3; ++step)
			CHECK_MESSAGE(context.GetUndoStack().Undo(context).IsOk(), "an undo ran");
		CHECK_MESSAGE(scene->GetEntityCount() == made - 3, "three of the entities the menu made are gone again");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: opening a project opens its startup scene")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");

		// Section 10.2.3: Project::New writes Assets/Scenes/Main.scene and points
		// StartupScene at it, so opening the project opens that scene (10.1.1 step 6).
		const Project* project = context.GetActiveProject();
		REQUIRE_MESSAGE(project != nullptr, "the fixture has a project open");
		CHECK_MESSAGE(project->GetFile().StartupScene.IsValid(), "the skeleton names a startup scene");
		CHECK_MESSAGE(context.GetEditSceneHandle() == project->GetFile().StartupScene, "the edit scene is the startup scene");
		// The path is relative to the project's Assets directory, which is what the
		// metadata holds (04-AssetSystem.md section 4.2).
		CHECK_MESSAGE(context.GetEditScenePath() == std::filesystem::path("Scenes/Main.scene"),
			("the edit scene's path is the scene file's, got '" + Basalt::FileSystem::ToUtf8(context.GetEditScenePath()) + "'"));

		// Section 10.7.1: a project that has no settings file of its own opens with the
		// defaults, which is also what the View menu and the gizmo toolbar start from.
		CHECK_MESSAGE(context.GetSettings().ShowGrid, "the grid starts on");
		CHECK_MESSAGE(context.GetGizmo().Mode == GizmoMode::Translate, "the gizmo starts on Translate");

		Scene& scene = *context.GetEditScene();
		CHECK_MESSAGE(scene.GetEntityCount() >= 3, "the startup scene holds the starter entities");
		CHECK_MESSAGE(scene.FindEntityByName("Main Camera").IsValid(), "the starter camera is there");
		CHECK_MESSAGE(scene.FindEntityByName("Directional Light").IsValid(), "the starter light is there");

		// --- Section 10.1.2: OpenScene replaces the edit scene ---
		const size_t before = scene.GetEntityCount();
		Entity extra = scene.CreateEntity("Not saved");
		CHECK(extra.IsValid());
		CHECK(scene.GetEntityCount() == before + 1);

		const UUID selected = extra.GetUUID();
		context.GetSelection().Select(selected);
		CHECK(context.GetSelection().GetCount() == 1);

		// One command makes the scene dirty, and section 10.6.3 then refuses to throw it
		// away without being told to.
		const Result<void> edited = MakeOneEdit(layer, scene, scene.GetEntityCount());
		const std::string editedMessage = edited.IsOk() ? std::string("the command executed") : edited.GetError().Message;
		REQUIRE_MESSAGE(edited.IsOk(), editedMessage.c_str());
		const Result<void> refused = layer.OpenScene(project->GetFile().StartupScene);
		CHECK_FALSE_MESSAGE(refused.IsOk(), "a dirty scene is not replaced without Force");
		CHECK_MESSAGE(refused.GetError().Code == ErrorCode::InvalidState, "the refusal is InvalidState");

		// Opening the startup scene again throws the unsaved entity away and clears the
		// selection, which named an entity of the scene that is going away.
		const Result<void> reopened = layer.OpenScene(project->GetFile().StartupScene, true);
		const std::string reopenedMessage = reopened.IsOk() ? std::string("OpenScene") : reopened.GetError().Message;
		CHECK_MESSAGE(reopened.IsOk(), reopenedMessage.c_str());
		CHECK_MESSAGE(context.GetSelection().GetCount() == 0, "opening a scene clears the selection");
		CHECK_MESSAGE(context.GetEditSceneHandle() == project->GetFile().StartupScene, "the identity follows the scene");
		CHECK_MESSAGE(context.GetEditScene() != editScene, "the edit scene is a new scene");
		CHECK_FALSE(context.GetEditScene()->FindEntityByUUID(selected).IsValid());

		// --- The refusals of section 10.1.2 ---
		// A handle that is not in the project is NotFound.
		const Result<void> missing = layer.OpenScene(UUID{}, true);
		CHECK_FALSE(missing.IsOk());
		CHECK(missing.GetError().Code == ErrorCode::NotFound);

		CHECK_MESSAGE(layer.StartPlay().IsOk(), "the session starts");
		const Result<void> playing = layer.OpenScene(project->GetFile().StartupScene, true);
		CHECK_FALSE(playing.IsOk());
		CHECK_MESSAGE(playing.GetError().Code == ErrorCode::InvalidState, "opening a scene while playing is refused");
		static_cast<void>(layer.StopPlay());

		// The entity the test created never went through a command, so the scene is
		// still clean and a quit needs no Force (section 10.6.3).
		CHECK_FALSE(context.GetUndoStack().IsDirty());
		CHECK_MESSAGE(layer.RequestQuit(false).IsOk(), "a clean scene quits without Force");
		CHECK(Basalt::Application::Get().IsCloseRequested());
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: opening a project writes the LuaLS stubs")
	{
		Start({});

		// 09-Scripting.md section 9.5.6: the stubs land in the project, so an editor
		// that reads LuaLS annotations sees the engine's API the moment the project is
		// open, with nothing generated by hand.
		const std::filesystem::path stubs =
			GetProjectDirectory() / FileSystem::FromUtf8(".basalt/types") / FileSystem::FromUtf8("engine.d.lua");
		const std::string text = FileSystem::ReadText(stubs).ValueOr("");
		CHECK_MESSAGE(Holds(text, "---@meta"), "the stubs are a LuaLS definition file");
		CHECK_MESSAGE(Holds(text, "---Signature: Input.IsKeyDown"), "every entry repeats its signature in a comment");
		CHECK_MESSAGE(Holds(text, "---@field"), "a property is a field, so it is assignable from the editor");
		CHECK_MESSAGE(text.size() > 4096, "the whole registry is in the stubs, not a sample of it");
	}

	TEST_CASE("Editor: the project's scripting settings are read and clamped to section 9.9")
	{
		// 09-Scripting.md section 9.9. The editor's play session is configured from
		// these, so a project that asks for the impossible gets the section's own
		// answer rather than a session that behaves differently from the exported game.
		const auto WithScripting = [](Basalt::Json::Document scripting)
		{
			Basalt::Editor::ProjectFile file;
			file.Name = "Limits";
			file.Settings = Basalt::Json::Document::object();
			file.Settings["Scripting"] = std::move(scripting);
			return file;
		};

		Basalt::Editor::ProjectFile empty;
		empty.Name = "Empty";
		empty.Settings = Basalt::Json::Document::object();
		const Basalt::Editor::ScriptingProjectSettings defaults = Basalt::Editor::ReadScriptingSettings(empty);
		CHECK_MESSAGE(defaults.SoftMemoryLimitMB == 512, "a project that says nothing gets section 9.9's defaults");
		CHECK_MESSAGE(defaults.HardMemoryLimitMB == 1024, "for the hard limit");
		CHECK_MESSAGE(defaults.TimeBudgetMs == 2000, "and for the budget");

		Basalt::Json::Document scripting = Basalt::Json::Document::object();
		scripting["SoftMemoryLimitMB"] = 256;
		scripting["HardMemoryLimitMB"] = 512;
		scripting["EditorTimeBudgetMs"] = 7500;
		const Basalt::Editor::ScriptingProjectSettings inRange = Basalt::Editor::ReadScriptingSettings(WithScripting(scripting));
		CHECK_MESSAGE(inRange.SoftMemoryLimitMB == 256, "the project's own numbers are used");
		CHECK_MESSAGE(inRange.HardMemoryLimitMB == 512, "for the hard limit");
		CHECK_MESSAGE(inRange.TimeBudgetMs == 7500, "and for the budget");

		// Below the soft floor and above the hard ceiling: clamped to the range.
		scripting = Basalt::Json::Document::object();
		scripting["SoftMemoryLimitMB"] = 1;
		scripting["HardMemoryLimitMB"] = 100000;
		scripting["EditorTimeBudgetMs"] = 5;
		const Basalt::Editor::ScriptingProjectSettings clamped = Basalt::Editor::ReadScriptingSettings(WithScripting(scripting));
		CHECK_MESSAGE(clamped.SoftMemoryLimitMB == 64, "the soft limit's floor is 64 MiB");
		CHECK_MESSAGE(clamped.HardMemoryLimitMB == 16384, "the hard limit's ceiling is 16384 MiB");
		CHECK_MESSAGE(clamped.TimeBudgetMs == 100, "the budget's floor is 100 ms");

		// Section 9.9's one correction: a hard limit that cannot be reached above the
		// soft one is raised to soft + 128 rather than left to make the soft limit
		// unreachable.
		scripting = Basalt::Json::Document::object();
		scripting["SoftMemoryLimitMB"] = 512;
		scripting["HardMemoryLimitMB"] = 512;
		const Basalt::Editor::ScriptingProjectSettings equal = Basalt::Editor::ReadScriptingSettings(WithScripting(scripting));
		CHECK_MESSAGE(equal.HardMemoryLimitMB == 640, "a hard limit equal to the soft one becomes soft + 128");

		// A key that is not a number is the section's default, not zero: a session with
		// a zero soft limit would report every allocation as over it.
		scripting = Basalt::Json::Document::object();
		scripting["SoftMemoryLimitMB"] = "lots";
		scripting["EditorTimeBudgetMs"] = true;
		const Basalt::Editor::ScriptingProjectSettings typed = Basalt::Editor::ReadScriptingSettings(WithScripting(scripting));
		CHECK_MESSAGE(typed.SoftMemoryLimitMB == 512, "a field of the wrong type reads as unset");
		CHECK_MESSAGE(typed.TimeBudgetMs == 2000, "and so does another");
		CHECK_MESSAGE(typed.HardMemoryLimitMB == 1024, "and an untouched sibling keeps its default");
	}

	// 08-Audio.md sections 8.6 and 8.7. The editor's audio engine is configured from
	// these, so the same clamping the engine's own Initialize applies has to happen
	// before the numbers reach it.
	TEST_CASE("Editor: the project's audio settings are read and clamped to section 8.1.2")
	{
		const auto WithAudio = [](Basalt::Json::Document audio)
		{
			Basalt::Editor::ProjectFile file;
			file.Name = "Sound";
			file.Settings = Basalt::Json::Document::object();
			file.Settings["Audio"] = std::move(audio);
			return file;
		};

		Basalt::Editor::ProjectFile empty;
		empty.Name = "Silent";
		empty.Settings = Basalt::Json::Document::object();
		const Basalt::Editor::AudioProjectSettings defaults = Basalt::Editor::ReadAudioSettings(empty);
		CHECK_MESSAGE(defaults.MasterVolume == doctest::Approx(1.0F), "a project that says nothing gets the section's defaults");
		CHECK_MESSAGE(defaults.MusicVolume == doctest::Approx(1.0F), "for music");
		CHECK_MESSAGE(defaults.SFXVolume == doctest::Approx(1.0F), "and for effects");
		CHECK_MESSAGE(defaults.SampleRate == 48000, "at 48 kHz");
		CHECK_MESSAGE(defaults.MaxOneShotVoices == 64, "with 64 one-shot voices");
		CHECK_MESSAGE(defaults.MuteWhenUnfocused, "and a game that mutes when unfocused");

		Basalt::Json::Document audio = Basalt::Json::Document::object();
		audio["MasterVolume"] = 0.75;
		audio["MusicVolume"] = 0.25;
		audio["SFXVolume"] = 0.5;
		audio["SampleRate"] = 22050;
		audio["MaxOneShotVoices"] = 8;
		audio["MuteWhenUnfocused"] = false;
		const Basalt::Editor::AudioProjectSettings inRange = Basalt::Editor::ReadAudioSettings(WithAudio(audio));
		CHECK_MESSAGE(inRange.MasterVolume == doctest::Approx(0.75F), "the project's own volumes are used");
		CHECK_MESSAGE(inRange.MusicVolume == doctest::Approx(0.25F), "for music");
		CHECK_MESSAGE(inRange.SFXVolume == doctest::Approx(0.5F), "and for effects");
		CHECK_MESSAGE(inRange.SampleRate == 22050, "the project's rate");
		CHECK_MESSAGE(inRange.MaxOneShotVoices == 8, "and the project's voice count");
		CHECK_FALSE(inRange.MuteWhenUnfocused);

		// Section 8.1.2's ranges, clamped rather than refused: the engine clamps too, and
		// a project written by hand should not stop the editor opening.
		audio = Basalt::Json::Document::object();
		audio["MasterVolume"] = 4.0;
		audio["SFXVolume"] = -2.0;
		audio["SampleRate"] = 8000;
		audio["MaxOneShotVoices"] = 100000;
		const Basalt::Editor::AudioProjectSettings clamped = Basalt::Editor::ReadAudioSettings(WithAudio(audio));
		CHECK_MESSAGE(clamped.MasterVolume == doctest::Approx(1.0F), "a volume above 1 is the ceiling");
		CHECK_MESSAGE(clamped.SFXVolume == doctest::Approx(0.0F), "one below 0 is silence");
		CHECK_MESSAGE(clamped.SampleRate == 22050, "the rate's floor is 22050 Hz");
		CHECK_MESSAGE(clamped.MaxOneShotVoices == 256, "the voice count's ceiling is 256");
		CHECK_MESSAGE(clamped.MusicVolume == doctest::Approx(1.0F), "and a key that says nothing keeps its default");

		// A value of the wrong type is unset, not zero: a project that says
		// `"MasterVolume": "loud"` should not be muted, and one with a string rate should
		// not be asked for a device no sound card has.
		audio = Basalt::Json::Document::object();
		audio["MasterVolume"] = "loud";
		audio["SampleRate"] = "high";
		audio["MaxOneShotVoices"] = 1.5;
		audio["MuteWhenUnfocused"] = "yes";
		const Basalt::Editor::AudioProjectSettings typed = Basalt::Editor::ReadAudioSettings(WithAudio(audio));
		CHECK_MESSAGE(typed.MasterVolume == doctest::Approx(1.0F), "a volume of the wrong type reads as unset");
		CHECK_MESSAGE(typed.SampleRate == 48000, "so does a rate");
		CHECK_MESSAGE(typed.MaxOneShotVoices == 64, "and a voice count");
		CHECK_MESSAGE(typed.MuteWhenUnfocused, "and a flag, which stays true");

		// A count is read as an integer, the way every other whole number in a project
		// is: a fractional one is not the project asking for half a voice but for a
		// number the section does not allow, so it reads as unset. A volume is a float,
		// and a whole number is one.
		audio = Basalt::Json::Document::object();
		audio["MaxOneShotVoices"] = 32.9;
		audio["MasterVolume"] = 1;
		const Basalt::Editor::AudioProjectSettings mixed = Basalt::Editor::ReadAudioSettings(WithAudio(audio));
		CHECK_MESSAGE(mixed.MaxOneShotVoices == 64, "a fractional voice count reads as unset");
		CHECK_MESSAGE(mixed.MasterVolume == doctest::Approx(1.0F), "while a whole number reads as a volume");
	}
	TEST_CASE("Editor: the bundle identifier and the signing command are checked against section 10.2.2")
	{
		const auto WithProject = [](Basalt::Json::Document document)
		{
			document["Format"] = "Project";
			document["Version"] = 1;
			document["Name"] = "Constrained";
			return Basalt::Editor::ProjectFile::FromJson(document);
		};
		const auto WithIdentifier = [WithProject](const std::string& identifier)
		{
			Basalt::Json::Document document = Basalt::Json::Document::object();
			document["BundleIdentifier"] = identifier;
			return WithProject(std::move(document));
		};

		// Section 10.2.2: empty means "derive it at export", so a project that leaves
		// the field out and one that clears it are both fine.
		CHECK(WithProject(Basalt::Json::Document::object()).IsOk());
		const Result<Basalt::Editor::ProjectFile> cleared = WithIdentifier("");
		CHECK_MESSAGE(cleared.IsOk(), "an empty identifier is not refused");
		const bool stayedEmpty = cleared.IsOk() && cleared.GetValue().BundleIdentifier.empty();
		CHECK_MESSAGE(stayedEmpty, "and the field stays empty");

		for (const char* valid : { "com.example.game", "com.example-my.game2", "org.basalt.engine.tetris" })
			CHECK_MESSAGE(WithIdentifier(valid).IsOk(), valid);

		// The pattern is ^[a-z][a-z0-9-]*(\.[a-z0-9-]+)+$: two labels at least, the
		// first starting with a lowercase letter, nothing else in a label.
		for (const char* invalid :
			{ "example", "Example.game", "com..game", "com.example.", "com.example_game", "com.example.game ", ".example.game" })
		{
			const Result<Basalt::Editor::ProjectFile> refused = WithIdentifier(invalid);
			CHECK_MESSAGE(refused.IsError(), invalid);
			if (refused.IsError())
			{
				CHECK(refused.GetError().Code == ErrorCode::ValidationFailed);
				CHECK_MESSAGE(std::string{ refused.GetError().Message }.find("reverse-DNS") != std::string::npos,
					"the reason names the shape: {}", invalid);
			}
		}

		// A number is not an identifier, and it is refused the way every other key of
		// the wrong type is: with the JSON path in the message.
		Basalt::Json::Document wrongType = Basalt::Json::Document::object();
		wrongType["BundleIdentifier"] = 7;
		const Result<Basalt::Editor::ProjectFile> number = WithProject(std::move(wrongType));
		CHECK_MESSAGE(number.IsError(), "a number is not an identifier");
		if (number.IsError())
			CHECK_MESSAGE(
				std::string{ number.GetError().Message }.find("BundleIdentifier") != std::string::npos, "{}", number.GetError().Message);

		// The signing command is the Export section's only field: any shape is legal,
		// and the only rule is the length the exporter is willing to hand to a shell.
		const auto WithSigning = [WithProject](Basalt::Json::Document command)
		{
			Basalt::Json::Document document = Basalt::Json::Document::object();
			document["Settings"] = Basalt::Json::Document::object({
				{ "Export", Basalt::Json::Document::object({ { "SigningCommand", std::move(command) } }) }
            });
			return WithProject(std::move(document));
		};

		CHECK_MESSAGE(WithSigning(Basalt::Json::Document("codesign --verify")).IsOk(), "a command of any shape is legal");
		CHECK_MESSAGE(WithSigning(Basalt::Json::Document(std::string(Basalt::Editor::MaxSigningCommandBytes, 'x'))).IsOk(),
			"4096 bytes is the limit");

		const Result<Basalt::Editor::ProjectFile> tooLong =
			WithSigning(Basalt::Json::Document(std::string(Basalt::Editor::MaxSigningCommandBytes + 1, 'x')));
		CHECK_MESSAGE(tooLong.IsError(), "one byte more is not");
		if (tooLong.IsError())
		{
			CHECK(tooLong.GetError().Code == ErrorCode::ValidationFailed);
			CHECK_MESSAGE(std::string{ tooLong.GetError().Message }.find("Settings.Export.SigningCommand") != std::string::npos,
				"the message names the path, not just the field");
		}
		CHECK_MESSAGE(WithSigning(Basalt::Json::Document(42)).IsError(), "a number is not a command line");

		// A section the project does not have is not an error, and neither is one that
		// holds something else.
		Basalt::Json::Document notAnObject = Basalt::Json::Document::object();
		notAnObject["Settings"] = Basalt::Json::Document::object({
			{ "Export", Basalt::Json::Document("nope") }
        });
		CHECK_MESSAGE(WithProject(std::move(notAnObject)).IsOk(), "an Export section that is not an object is left to its reader");
	}
}
