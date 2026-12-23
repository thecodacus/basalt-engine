// SetProjectSettingsCommand, docs/design/10-Editor.md section 10.4.2 and the
// project.setSettings RPC of 11-AgentControl.md section 11.4.

#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Project/InputActions.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/TestEnvironment.h"
#include "Common/TestUtils.h"
#include "Editor/Commands/CommandUtils.h"
#include "Editor/Commands/ProjectCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/ProjectSettingsPanel.h"
#include "Editor/Panels/ViewportPanel.h"
#include "Editor/PlaySession.h"
#include "Editor/Project/Project.h"

#include <doctest.h>

#include <filesystem>
#include <string>
#include <vector>

using Basalt::FrameQuality;
using Basalt::SceneRenderer;
using Basalt::Window;
using Basalt::Editor::ApplySettingsChanges;
using Basalt::Editor::CommandSource;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::GetJsonPath;
using Basalt::Editor::MakeSettingsDocument;
using Basalt::Editor::Project;
using Basalt::Editor::ProjectFile;
using Basalt::Editor::PushCommand;
using Basalt::Editor::ReadRenderingSettings;
using Basalt::Editor::RenderingProjectSettings;
using Basalt::Editor::SetProjectSettingsCommand;
using Basalt::Editor::ViewportPanel;
using Basalt::Editor::WithJsonPath;
namespace Json = Basalt::Json;
using Basalt::Result;
using Basalt::Testing::HeadlessEditorFixture;
using Basalt::Testing::TestUtils::ReadTextFile;

namespace
{

	Json::Document ParseProject(const std::string& text)
	{
		return Json::Document::parse(text);
	}

	const ProjectFile& FileOf(const Project& project)
	{
		return project.GetFile();
	}
} // namespace

namespace
{
	// Section 13.4.1's FeatureTest physics settings: five layers, and `Ghosts`
	// listing only `Static` while every other layer has no entry at all.
	Json::Document GhostPhysics()
	{
		Json::Document physics = Json::Document::object();
		Json::Document layers = Json::Document::array();
		for (const char* name : { "Default", "Static", "Characters", "Ghosts", "Projectiles" })
			layers.push_back(name);
		physics["Layers"] = std::move(layers);

		Json::Document collisions = Json::Document::object();
		collisions["Ghosts"] = Json::Document::array({ "Static" });
		physics["Collisions"] = std::move(collisions);
		return physics;
	}

	const std::vector<std::string>& Layers()
	{
		static const std::vector<std::string> names{ "Default", "Static", "Characters", "Ghosts", "Projectiles" };
		return names;
	}

	bool Lists(const Json::Document& physics, const std::string& layer, const std::string& other)
	{
		const Json::Document entry = Basalt::Editor::GetJsonPath(physics, "Collisions." + layer);
		if (!entry.is_array()) return false;
		for (const Json::Document& name : entry)
		{
			if (name.is_string() && name.get<std::string>() == other) return true;
		}
		return false;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the physics collision matrix is written on both sides")
	{
		// --- A document with no `Collisions` collides everywhere ---
		Json::Document physics = GhostPhysics();
		physics.erase("Collisions");
		const std::vector<std::string>& names = Layers();
		CHECK(Basalt::Editor::ReadLayerNames(physics).size() == 5);
		for (size_t a = 0; a < names.size(); ++a)
			for (size_t b = a + 1; b < names.size(); ++b)
				CHECK_MESSAGE(Basalt::Editor::IsCollisionEnabled(physics, names, a, b), "a layer with no entry stopped colliding");

		// --- One side listing the other is enough, which is what the loader does.
		// Section 7.9 symmetrises by union, so a layer with no entry collides with
		// everything and `Ghosts` alone cannot exclude it: section 13.4.1's
		// FeatureTest settings spell all five layers out, and so does every edit
		// this panel makes. ---
		physics = GhostPhysics();
		CHECK(Basalt::Editor::IsCollisionEnabled(physics, names, 1, 3));
		CHECK_MESSAGE(Basalt::Editor::IsCollisionEnabled(physics, names, 0, 3), "a layer with no entry stopped colliding");
		CHECK_MESSAGE(Basalt::Editor::IsCollisionEnabled(physics, names, 0, 1), "and so did the rest");

		// --- Turning a pair off writes both entries out in full ---
		Basalt::Editor::WithCollisionPair(physics, names, 3, 0, false);
		CHECK_MESSAGE(!Lists(physics, "Ghosts", "Default"), "Ghosts still lists Default");
		CHECK_MESSAGE(!Lists(physics, "Default", "Ghosts"), "Default still lists Ghosts");
		// `Ghosts` had an entry, so it keeps the one name it had; `Default` had
		// none, so materialising it writes out all four of its other layers.
		CHECK_MESSAGE(Lists(physics, "Ghosts", "Static"), "the layer's own entry lost a name it did not have");
		CHECK_MESSAGE(!Lists(physics, "Ghosts", "Characters"), "and gained one it should not have");
		CHECK_MESSAGE(Lists(physics, "Default", "Static"), "the untouched pairs are still listed");
		CHECK_MESSAGE(Lists(physics, "Default", "Projectiles"), "and so are the ones a keyless layer had to write out");
		CHECK_MESSAGE(!Lists(physics, "Default", "Characters") == false, "a keyless layer lost a layer");
		CHECK_MESSAGE(!Basalt::Editor::IsCollisionEnabled(physics, names, 0, 3), "the pair is still on");

		// --- And turning it back on restores both sides ---
		Basalt::Editor::WithCollisionPair(physics, names, 0, 3, true);
		const bool bothSides = Lists(physics, "Ghosts", "Default") && Lists(physics, "Default", "Ghosts");
		CHECK_MESSAGE(bothSides, "the pair did not come back");
		CHECK_MESSAGE(Basalt::Editor::IsCollisionEnabled(physics, names, 0, 3), "and it still does not collide");

		// --- A layer that was never keyed keeps colliding with everything else ---
		Json::Document bare = Json::Document::object();
		bare["Layers"] = Json::Document::array({ "Default", "Static" });
		const std::vector<std::string> two{ "Default", "Static" };
		Basalt::Editor::WithCollisionPair(bare, two, 0, 1, false);
		CHECK_MESSAGE(!Basalt::Editor::IsCollisionEnabled(bare, two, 0, 1), "the pair is still on");
		CHECK_MESSAGE(!Basalt::Editor::IsCollisionEnabled(bare, two, 0, 0), "a layer never collides with itself");
		const bool oneSideStillLists = Lists(bare, "Default", "Static") || Lists(bare, "Static", "Default");
		CHECK_MESSAGE(!oneSideStillLists, "one side still lists the other");

		// --- An index outside the layer list changes nothing ---
		const Json::Document before = physics;
		Basalt::Editor::WithCollisionPair(physics, names, 3, 99, false);
		CHECK_MESSAGE(physics == before, "an out-of-range index wrote the document");
		CHECK_MESSAGE(!Basalt::Editor::IsCollisionEnabled(physics, names, 99, 0), "and it reads as no collision");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: project settings are written, undone and validated")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		const std::filesystem::path projectPath = context.GetActiveProject()->GetFilePath();
		const std::string companyAtStart = FileOf(*context.GetActiveProject()).Company;

		SUBCASE("the settings document holds everything but the project's identity")
		{
			const Json::Document settings = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
			CHECK_FALSE(settings.contains("Format"));
			CHECK_FALSE(settings.contains("Version"));
			CHECK_FALSE(settings.contains("Name"));
			CHECK_FALSE(settings.contains("EngineVersion"));
			CHECK_MESSAGE(settings.contains("Company"), "the top-level fields are settings too");
			CHECK_MESSAGE(settings.contains("Settings"), "so is the Settings object");
		}

		SUBCASE("a change reaches the file and undo takes it back")
		{
			const Json::Document before = MakeSettingsDocument(FileOf(*context.GetActiveProject()));

			Json::Document settings = before["Settings"];
			Json::Document physics = Json::Document::object();
			physics["Gravity"] = -19.6;
			settings["Physics"] = std::move(physics);

			Json::Document changes = Json::Document::object();
			changes["Company"] = "Pi Games";
			changes["Settings"] = std::move(settings);

			auto command = std::make_unique<SetProjectSettingsCommand>(before, changes);
			const std::string description = command->GetDescription();
			const Result<uint64_t> executed = PushCommand(context, std::move(command), CommandSource::UI);
			// The message outlives the macro: a temporary would dangle by the time
			// doctest prints it.
			const std::string failureMessage = executed.IsOk() ? std::string() : executed.GetError().Message;
			REQUIRE_MESSAGE(executed.IsOk(), failureMessage.c_str());

			CHECK_MESSAGE(
				ParseProject(ReadTextFile(projectPath))["Settings"]["Physics"]["Gravity"] == -19.6, "the file carries the new value");
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == "Pi Games", "and so does the open project");
			CHECK_MESSAGE(description.find("Company") != std::string::npos, "the description names the field that changed");
			CHECK_MESSAGE(description.find("Physics") != std::string::npos, "and the section");

			const Result<uint64_t> undone = context.GetUndoStack().Undo(context);
			const std::string undoFailure = undone.IsOk() ? std::string() : undone.GetError().Message;
			REQUIRE_MESSAGE(undone.IsOk(), undoFailure.c_str());
			CHECK_MESSAGE(ReadTextFile(projectPath).find("Pi Games") == std::string::npos, "undo rewrites the file");
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == companyAtStart, "and the project in memory");

			const Result<uint64_t> redone = context.GetUndoStack().Redo(context);
			const std::string redoFailure = redone.IsOk() ? std::string() : redone.GetError().Message;
			REQUIRE_MESSAGE(redone.IsOk(), redoFailure.c_str());
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == "Pi Games", "redo writes it again");
		}

		SUBCASE("the merge drops the identity fields a caller cannot set")
		{
			const Json::Document before = MakeSettingsDocument(FileOf(*context.GetActiveProject()));

			Json::Document changes = Json::Document::object();
			changes["Name"] = "Hijacked";
			changes["Format"] = "Something Else";
			changes["Company"] = "Pi Games";

			const Json::Document merged = ApplySettingsChanges(before, changes);
			CHECK_FALSE(merged.contains("Name"));
			CHECK_FALSE(merged.contains("Format"));
			CHECK_MESSAGE(merged["Company"] == "Pi Games", "a plain field survives");

			// And a change that omits a key leaves it alone rather than clearing it.
			Json::Document onlyCompany = Json::Document::object();
			onlyCompany["Company"] = "Pi Games";
			CHECK_MESSAGE(ApplySettingsChanges(before, onlyCompany)["Settings"] == before["Settings"], "the Settings object is untouched");
		}

		SUBCASE("a document the project file would reject never reaches the disk")
		{
			const std::string writtenBefore = ReadTextFile(projectPath);

			Json::Document changes = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
			changes["BuildScenes"] = "not a list";

			auto command = std::make_unique<SetProjectSettingsCommand>(MakeSettingsDocument(FileOf(*context.GetActiveProject())), changes);
			const Result<uint64_t> executed = PushCommand(context, std::move(command), CommandSource::UI);
			CHECK_MESSAGE(!executed.IsOk(), "a malformed BuildScenes is refused");
			CHECK_MESSAGE(ReadTextFile(projectPath) == writtenBefore, "the file is untouched");
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == companyAtStart, "nor is the project in memory");
		}
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: an input action added through the settings reaches the running game")
	{
		Start({});

		EditorContext& context = GetEditorLayer().GetContext();
		CHECK_FALSE(Basalt::Input::HasAction("Sprint"));

		// One undoable settings change that declares the action, which is what both the
		// Project Settings panel and project.setSettings do (10-Editor.md 10.4.2).
		Json::Document binding = Json::Document::object();
		binding["Type"] = "Key";
		binding["Key"] = "LeftShift";

		Json::Document action = Json::Document::object();
		action["Name"] = "Sprint";
		action["Bindings"] = Json::Document::array({ binding });

		Json::Document input = Json::Document::object();
		input["Actions"] = Json::Document::array({ action });

		Json::Document settings = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
		Json::Document newSettings = settings["Settings"];
		newSettings["Input"] = std::move(input);

		Json::Document changes = Json::Document::object();
		changes["Settings"] = std::move(newSettings);

		auto command = std::make_unique<SetProjectSettingsCommand>(std::move(settings), std::move(changes));
		const Result<uint64_t> pushed = PushCommand(context, std::move(command), CommandSource::UI);
		const std::string failureMessage = pushed.IsOk() ? std::string() : pushed.GetError().Message;
		REQUIRE_MESSAGE(pushed.IsOk(), failureMessage.c_str());

		// 03-CoreSystems.md section 3.6.3: the game reads the actions from Input, so
		// the new one has to be there before the next play starts rather than after the
		// project is reopened.
		CHECK_MESSAGE(Basalt::Input::HasAction("Sprint"), "the action is live as soon as the settings change is");
		CHECK_MESSAGE(Basalt::Input::GetActionValue("Sprint") == 0.0f, "and it is not held");

		// Undo takes the settings back, and with them the action.
		const Result<uint64_t> undone = context.GetUndoStack().Undo(context);
		const std::string undoFailure = undone.IsOk() ? std::string() : undone.GetError().Message;
		REQUIRE_MESSAGE(undone.IsOk(), undoFailure.c_str());
		CHECK_FALSE(Basalt::Input::HasAction("Sprint"));
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the audio settings the panel writes reach the engine")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Basalt::AudioEngine& engine = *context.GetAudioEngine();
		CHECK_MESSAGE(engine.IsInitialized(), "a headless editor still has an audio engine");
		CHECK_MESSAGE(engine.GetSpecificationSampleRate() == 48000, "and starts at the section's default rate");

		// One undoable settings change, the way the Project Settings panel and
		// project.setSettings both make one (10-Editor.md 10.4.2).
		Basalt::Json::Document audio = Basalt::Json::Document::object();
		audio["MasterVolume"] = 0.5;
		audio["SFXVolume"] = 0.25;
		audio["SampleRate"] = 22050;
		audio["MaxOneShotVoices"] = 16;

		// The document as it is now, and the patch on top of it: the two are separate,
		// because the command keeps the first to restore on undo.
		Basalt::Json::Document settings = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
		Basalt::Json::Document withAudio = settings["Settings"];
		withAudio["Audio"] = std::move(audio);
		Basalt::Json::Document changes = Basalt::Json::Document::object();
		changes["Settings"] = std::move(withAudio);

		auto command = std::make_unique<Basalt::Editor::SetProjectSettingsCommand>(std::move(settings), std::move(changes));
		const Result<uint64_t> pushed = PushCommand(context, std::move(command), Basalt::Editor::CommandSource::UI);
		const std::string failureMessage = pushed.IsOk() ? std::string() : pushed.GetError().Message;
		REQUIRE_MESSAGE(pushed.IsOk(), failureMessage.c_str());

		// 08-Audio.md section 8.6's three group volumes are heard rather than read at the
		// next play, so they are in the engine now.
		CHECK_MESSAGE(engine.GetGroupVolume(Basalt::AudioGroup::Master) == doctest::Approx(0.5F).epsilon(0.0001F),
			"the master volume is in the engine");
		CHECK_MESSAGE(engine.GetGroupVolume(Basalt::AudioGroup::SFX) == doctest::Approx(0.25F).epsilon(0.0001F), "and the effects group");
		CHECK_MESSAGE(engine.GetGroupVolume(Basalt::AudioGroup::Music) == doctest::Approx(1.0F).epsilon(0.0001F),
			"while the group the project said nothing about is untouched");

		// Section 8.1.2's two fixed-at-Initialize numbers are not: the engine keeps its
		// rate until a moment that costs a re-initialisation.
		CHECK_MESSAGE(engine.GetSpecificationSampleRate() == 48000, "a drag does not re-open the sound device");

		// The start of a play session is such a moment, so what play mode runs with is
		// what the project asked for -- and what the packed game will run with, because
		// GameLayer reads the same section out of game.json.
		const Result<void> started = layer.StartPlay(Basalt::Editor::PlaySessionOptions{ .StartPaused = true });
		const std::string startFailure = started.IsOk() ? std::string() : started.GetError().Message;
		REQUIRE_MESSAGE(started.IsOk(), startFailure.c_str());
		CHECK_MESSAGE(engine.GetSpecificationSampleRate() == 22050, "the project's rate is in the engine when play starts");

		REQUIRE(layer.StopPlay().IsOk());

		// Undo takes the volumes back, because the command applies them on the way back
		// through the stack too.
		const Result<uint64_t> undone = context.GetUndoStack().Undo(context);
		const std::string undoFailure = undone.IsOk() ? std::string() : undone.GetError().Message;
		REQUIRE_MESSAGE(undone.IsOk(), undoFailure.c_str());
		CHECK_MESSAGE(engine.GetGroupVolume(Basalt::AudioGroup::SFX) == doctest::Approx(1.0F).epsilon(0.0001F),
			"undoing the change unmutes the effects group");
	}

	TEST_CASE("Editor: the rendering section reads the four keys a project may set")
	{
		// 10-Editor.md section 10.2.2's `Settings.Rendering` is exactly the four
		// `RenderSettings` keys, and `ReadRenderingSettings` is the one place the editor
		// turns them into values, so every default, clamp and refusal is asserted here
		// rather than at each of the two callers.
		ProjectFile file;
		file.Name = "MyGame";
		file.Settings = Json::Document::object();

		const RenderingProjectSettings empty = ReadRenderingSettings(file);
		CHECK_MESSAGE(empty.Quality == FrameQuality::Medium, "the section's default preset");
		CHECK_MESSAGE(empty.VSync, "and VSync on");
		CHECK_MESSAGE(empty.RenderScale == doctest::Approx(1.0F).epsilon(0.0001F), "and a render scale of one");
		CHECK_MESSAGE(empty.MaxShadowedPointLights == 4, "and the point-light cap of the table");

		file.Settings["Rendering"] = Json::Document::object();
		file.Settings["Rendering"]["Quality"] = "Ultra";
		file.Settings["Rendering"]["VSync"] = false;
		file.Settings["Rendering"]["RenderScale"] = 1.5;
		file.Settings["Rendering"]["MaxShadowedPointLights"] = 0;

		const RenderingProjectSettings written = ReadRenderingSettings(file);
		CHECK_MESSAGE(written.Quality == FrameQuality::Ultra, "the preset is the name the file carries");
		CHECK_MESSAGE(!written.VSync, "a false VSync is false and not the default");
		CHECK_MESSAGE(written.RenderScale == doctest::Approx(1.5F).epsilon(0.0001F), "and the scale is the project's");
		CHECK_MESSAGE(written.MaxShadowedPointLights == 0, "zero point lights is a value the section allows, not an absent key");

		// A value the section's ranges refuse is clamped with a Warn rather than applied.
		file.Settings["Rendering"]["RenderScale"] = 9.0;
		file.Settings["Rendering"]["MaxShadowedPointLights"] = -3;
		const RenderingProjectSettings clamped = ReadRenderingSettings(file);
		CHECK_MESSAGE(clamped.RenderScale == doctest::Approx(2.0F).epsilon(0.0001F), "a scale above 2.0 is the top of the range");
		CHECK_MESSAGE(clamped.MaxShadowedPointLights == 0, "and a negative cap is zero");

		// A preset no enumerator carries, and a key of the wrong JSON type, are the
		// default: a project that says something the engine cannot use still runs.
		file.Settings["Rendering"]["Quality"] = "Potato";
		file.Settings["Rendering"]["VSync"] = "yes";
		file.Settings["Rendering"]["RenderScale"] = 2;
		const RenderingProjectSettings refused = ReadRenderingSettings(file);
		CHECK_MESSAGE(refused.Quality == FrameQuality::Medium, "an unknown preset name is the default");
		CHECK_MESSAGE(refused.VSync, "a VSync that is not a boolean is the default");
		CHECK_MESSAGE(refused.RenderScale == doctest::Approx(2.0F).epsilon(0.0001F), "while a whole-number scale still reads");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the rendering settings reach the viewport's renderer and the window")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		ViewportPanel* panel = layer.GetViewportPanel();
		REQUIRE_MESSAGE(panel != nullptr, "the layer owns the viewport");
		// BeginFrame creates the panel's renderer, which in a headless editor nothing
		// else would.
		Tick();
		SceneRenderer* renderer = panel->GetSceneRenderer();
		REQUIRE_MESSAGE(renderer != nullptr, "the viewport has a renderer to apply the preset to");
		CHECK_MESSAGE(renderer->GetQuality() == FrameQuality::Medium, "the project asks for nothing, so the renderer is at the default");

		// Section 10.2.2's `Settings.Rendering`, written the way the Project Settings
		// panel and `project.setSettings` both write one.
		Basalt::Json::Document rendering = Basalt::Json::Document::object();
		rendering["Quality"] = "Ultra";
		rendering["VSync"] = false;
		Basalt::Json::Document settings = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
		Basalt::Json::Document withRendering = settings["Settings"];
		withRendering["Rendering"] = std::move(rendering);
		Basalt::Json::Document changes = Basalt::Json::Document::object();
		changes["Settings"] = std::move(withRendering);

		auto command = std::make_unique<SetProjectSettingsCommand>(std::move(settings), std::move(changes));
		const Result<uint64_t> pushed = PushCommand(context, std::move(command), CommandSource::UI);
		const std::string failureMessage = pushed.IsOk() ? std::string() : pushed.GetError().Message;
		REQUIRE_MESSAGE(pushed.IsOk(), failureMessage.c_str());

		// The viewport applies the section every frame, so the next one is drawn with the
		// preset the project asked for -- with it the shadow map sizes and the PCSS sample
		// counts of 06-Renderer.md section 6.10.6.
		panel->RenderView(context);
		CHECK_MESSAGE(renderer->GetQuality() == FrameQuality::Ultra, "the preset the project names is what the renderer draws with");

		// VSync is the window's state; section 6.2.6's device sees it move and rebuilds
		// the swapchain at the next BeginFrame.
		Window* window = context.GetWindow();
		REQUIRE_MESSAGE(window != nullptr, "a running editor has a window");
		CHECK_MESSAGE(!window->IsVSync(), "and the window stopped waiting for the display");

		// Undo writes the document it was given instead, so the next frame puts both back.
		const Result<uint64_t> undone = context.GetUndoStack().Undo(context);
		const std::string undoFailure = undone.IsOk() ? std::string() : undone.GetError().Message;
		REQUIRE_MESSAGE(undone.IsOk(), undoFailure.c_str());
		panel->RenderView(context);
		CHECK_MESSAGE(renderer->GetQuality() == FrameQuality::Medium, "undoing the change puts the default preset back");
		CHECK_MESSAGE(window->IsVSync(), "and VSync with it");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: an input action the decoder refuses never reaches the file")
	{
		Start({});

		EditorContext& context = GetEditorLayer().GetContext();
		Project* project = context.GetActiveProject();
		REQUIRE_MESSAGE(project != nullptr, "the fixture opens a project");
		const std::string before = Basalt::FileSystem::ReadText(project->GetFilePath()).ValueOr("");
		REQUIRE_MESSAGE(!before.empty(), "the project file is on disk");
		const std::string inputBefore = GetJsonPath(ParseProject(before), "Settings.Input").dump();

		// Section 10.2.2's Input rules: a binding whose Type is not one of the four is a
		// bad document, and 03-CoreSystems.md section 3.6.4's decoder is the one that says
		// so. It has to be refused before anything is written.
		Json::Document binding = Json::Document::object();
		binding["Type"] = "TouchEvent";
		binding["Key"] = "A";

		Json::Document action = Json::Document::object();
		action["Name"] = "RefusedAction";
		action["Bindings"] = Json::Document::array({ binding });

		Json::Document input = Json::Document::object();
		input["Actions"] = Json::Document::array({ action });

		Json::Document settings = MakeSettingsDocument(project->GetFile());
		Json::Document newSettings = settings["Settings"];
		newSettings["Input"] = std::move(input);
		Json::Document changes = Json::Document::object();
		changes["Settings"] = std::move(newSettings);

		auto command = std::make_unique<SetProjectSettingsCommand>(std::move(settings), std::move(changes));
		const Result<uint64_t> pushed = PushCommand(context, std::move(command), CommandSource::UI);
		CHECK_FALSE_MESSAGE(pushed.IsOk(), "a binding section 3.6.4 refuses is refused here too");

		// Nothing was written, in memory or on disk, and no action went live. The project
		// already carries the default actions of 10.2.3, so the check is that its Input
		// section is exactly what it was before the refused change.
		CHECK_MESSAGE(GetJsonPath(project->GetFile().Settings, "Input").dump() == inputBefore, "the input section is what it was");
		CHECK_MESSAGE(Basalt::FileSystem::ReadText(project->GetFilePath()).ValueOr("") == before, "the file on disk is untouched");
		CHECK_FALSE(Basalt::Input::HasAction("RefusedAction"));
		// A refused change pushes nothing, so there is nothing to undo either.
		const Result<uint64_t> undoNothing = context.GetUndoStack().Undo(context);
		CHECK_MESSAGE(undoNothing.IsError(), "the refused change left no undo entry behind");
	}

	TEST_CASE("Editor: the input action editor writes the bindings section 3.6.4 reads")
	{
		// A `Settings.Input` section with one action and one Key binding, which is what
		// the panel starts from when a project declares nothing yet.
		Json::Document actions = Json::Document::array();
		Basalt::Editor::AddAction(actions);
		REQUIRE_MESSAGE(Basalt::Editor::ActionCount(actions) == 1, "an added action is there");
		CHECK_MESSAGE(Basalt::Editor::ActionNameAt(actions, 0) == "Action1", "and it is named the first free number");
		CHECK_MESSAGE(Basalt::Editor::BindingCountAt(actions, 0) == 1, "with one binding");
		CHECK_MESSAGE(Basalt::Editor::BindingTypeAt(actions, 0, 0) == "Key", "which is a key binding");
		CHECK_MESSAGE(Basalt::Editor::BindingValueAt(actions, 0, 0) == "A", "on the first key");

		// A second action takes the next number, and renaming one frees its number.
		Basalt::Editor::AddAction(actions);
		CHECK_MESSAGE(Basalt::Editor::ActionNameAt(actions, 1) == "Action2", "the second action takes the next number");
		Basalt::Editor::WithActionName(actions, 1, "Sprint");
		Basalt::Editor::AddAction(actions);
		CHECK_MESSAGE(Basalt::Editor::ActionNameAt(actions, 2) == "Action2", "the first number no action holds is the next one");

		// Every type of section 3.6.4 writes its own value key and nothing else: the
		// decoder refuses a stray key, so a retype has to drop the old one.
		Basalt::Editor::WithBindingType(actions, 0, 0, "MouseButton");
		CHECK_MESSAGE(Basalt::Editor::BindingValueAt(actions, 0, 0) == "Left", "a mouse button starts on the left one");
		Json::Document mouse = actions[0]["Bindings"][0];
		CHECK_MESSAGE(mouse.contains("Button"), "the binding carries a Button");
		CHECK_FALSE_MESSAGE(mouse.contains("Key"), "and no Key beside it");

		Basalt::Editor::WithBindingType(actions, 0, 0, "GamepadButton");
		CHECK_MESSAGE(Basalt::Editor::BindingValueAt(actions, 0, 0) == "A", "a gamepad button starts on A");

		Basalt::Editor::WithBindingType(actions, 0, 0, "GamepadAxis");
		CHECK_MESSAGE(Basalt::Editor::BindingValueAt(actions, 0, 0) == "LeftY", "an axis starts on the left stick's Y");
		CHECK_MESSAGE(Basalt::Editor::BindingThresholdAt(actions, 0, 0) == doctest::Approx(0.5f), "with the section's threshold");
		Json::Document axis = actions[0]["Bindings"][0];
		CHECK_MESSAGE(axis.contains("Axis"), "the binding carries an Axis");
		CHECK_FALSE_MESSAGE(axis.contains("Button"), "and no Button beside it");
		Basalt::Editor::WithBindingThreshold(actions, 0, 0, -0.75F);
		CHECK_MESSAGE(Basalt::Editor::BindingThresholdAt(actions, 0, 0) == doctest::Approx(-0.75f), "and it is what was written");

		// Bindings are added up to the section's sixteen and removed one at a time.
		for (int index = 0; index < 20; ++index)
			Basalt::Editor::AddBinding(actions, 0);
		CHECK_MESSAGE(Basalt::Editor::BindingCountAt(actions, 0) == 16, "section 3.6.4 allows sixteen and no more");
		Basalt::Editor::RemoveBinding(actions, 0, 0);
		CHECK_MESSAGE(Basalt::Editor::BindingCountAt(actions, 0) == 15, "and one remove leaves fifteen");
		Basalt::Editor::RemoveBinding(actions, 0, 99);
		CHECK_MESSAGE(Basalt::Editor::BindingCountAt(actions, 0) == 15, "an index past the end changes nothing");

		Basalt::Editor::RemoveAction(actions, 1);
		CHECK_MESSAGE(Basalt::Editor::ActionCount(actions) == 2, "the action is gone");
		CHECK_MESSAGE(Basalt::Editor::ActionNameAt(actions, 1) == "Action2", "and the ones after it moved up");

		// A number a rename frees is the next one a new action takes.
		Basalt::Editor::WithActionName(actions, 0, "Jump");
		Basalt::Editor::AddAction(actions);
		CHECK_MESSAGE(Basalt::Editor::ActionCount(actions) == 3, "the new action is there");
		CHECK_MESSAGE(Basalt::Editor::ActionNameAt(actions, 2) == "Action1", "and it takes the number the rename freed");

		// What the array holds has to be a section the engine's own decoder reads, which
		// is the promise the panel relies on when it writes one of these back.
		Json::Document input = Json::Document::object();
		input["Actions"] = actions;
		const Result<std::vector<Basalt::InputAction>> parsed = Basalt::ParseInputActions(input, "Settings.Input");
		const std::string parseMessage = parsed.IsOk() ? std::string() : parsed.GetError().Message;
		REQUIRE_MESSAGE(parsed.IsOk(), parseMessage.c_str());
		CHECK_MESSAGE(parsed.GetValue().size() == 3, "the decoder reads all three actions");
		CHECK_MESSAGE(parsed.GetValue()[0].Name == "Jump", "under the names the panel wrote");
		CHECK_MESSAGE(parsed.GetValue()[2].Name == "Action1", "and the renamed one is gone from the list");
	}

	TEST_CASE("Editor: the dotted paths the settings panel edits read and write nested values")
	{
		Basalt::Json::Document document = Basalt::Json::Document::object();
		document["Settings"] = Basalt::Json::Document::object();
		document["Settings"]["Window"] = Basalt::Json::Document::object();
		document["Settings"]["Window"]["Title"] = "My Game";
		document["Settings"]["Physics"] = Basalt::Json::Document::object();
		Basalt::Json::Document layers = Basalt::Json::Document::array();
		layers.push_back("Default");
		layers.push_back("Static");
		document["Settings"]["Physics"]["Layers"] = std::move(layers);

		CHECK(Basalt::Json::Document("My Game") == GetJsonPath(document, "Settings.Window.Title"));
		CHECK(GetJsonPath(document, "Settings.Physics.Layers").size() == 2);
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window.Missing").is_null(), "a path that is not there reads as null");
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window.Title.Deep").is_null(), "nor does one under a value");

		// A write replaces the value and creates the objects a new path needs.
		WithJsonPath(document, "Settings.Window.Title", Basalt::Json::Document("Other"));
		CHECK(Basalt::Json::Document("Other") == GetJsonPath(document, "Settings.Window.Title"));

		WithJsonPath(document, "Settings.Rendering.Quality", Basalt::Json::Document("High"));
		CHECK(Basalt::Json::Document("High") == GetJsonPath(document, "Settings.Rendering.Quality"));

		// An empty path writes the whole document, which is how a section is replaced.
		WithJsonPath(document, "Settings.Window", Basalt::Json::Document::object());
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window").is_object(), "the section is still there");
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window.Title").is_null(), "and its values are gone");
	}

	TEST_CASE("Editor: the settings document a panel reads is keyed from the project file")
	{
		// `ProjectFile::Settings` *is* the object under the `Settings` key, so a panel
		// that reads it with a "Settings." prefix looks one level too deep and silently
		// gets nulls — every section then draws its defaults instead of the project's
		// values. `MakeSettingsDocument` is the whole file, and that is the only root a
		// read may use.
		ProjectFile file;
		file.Name = "MyGame";
		file.Settings = Json::Document::object();
		file.Settings["Window"] = Json::Document::object();
		file.Settings["Window"]["Title"] = "My Game";
		file.Settings["Physics"] = Json::Document::object();
		Json::Document gravity = Json::Document::array();
		gravity.push_back(0.0);
		gravity.push_back(-9.81);
		gravity.push_back(0.0);
		file.Settings["Physics"]["Gravity"] = std::move(gravity);

		const Json::Document document = MakeSettingsDocument(file);
		CHECK_MESSAGE(GetJsonPath(document, "Name").is_null(), "the identity fields are left out");
		CHECK_MESSAGE(GetJsonPath(document, "Settings").is_object(), "Settings is a key of it");
		CHECK_MESSAGE(Basalt::Json::Document("My Game") == GetJsonPath(document, "Settings.Window.Title"),
			"a section is read one key below the root");
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Physics.Gravity").size() == 3, "and a nested array survives the round trip");

		// The trap, stated as an assertion so the next reader sees why the prefix is
		// there: the same path under `file.Settings` finds nothing.
		CHECK_MESSAGE(GetJsonPath(file.Settings, "Settings.Window.Title").is_null(), "the sub-object does not contain its own key");
		CHECK_MESSAGE(Basalt::Json::Document("My Game") == GetJsonPath(file.Settings, "Window.Title"), "it is read without the prefix");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the Listen button captures the press a binding row is armed for")
	{
		// Section 10.3.7: a Key and a MouseButton row's Listen button captures the next
		// press instead of the user finding the name in a combo of a hundred. The click
		// that arms the row needs a cursor, so a test arms it and drives the panel with
		// the events themselves -- which is also the only way the capture can work at all:
		// outside the game view the input system reports no key as pressed (03 section
		// 3.6.3), so a poll of it would never see the press this button is for.
		Start({});
		EditorContext& context = GetEditorLayer().GetContext();
		const std::filesystem::path projectPath = context.GetActiveProject()->GetFilePath();

		// One action, a Key binding and a MouseButton binding: the two rows that can
		// capture, and the value each of them holds before anything is pressed.
		Json::Document keyBinding = Json::Document::object();
		keyBinding["Type"] = "Key";
		keyBinding["Key"] = "Space";
		Json::Document mouseBinding = Json::Document::object();
		mouseBinding["Type"] = "MouseButton";
		mouseBinding["Button"] = "Left";
		Json::Document action = Json::Document::object();
		action["Name"] = "Jump";
		Json::Document bindings = Json::Document::array();
		bindings.push_back(std::move(keyBinding));
		bindings.push_back(std::move(mouseBinding));
		action["Bindings"] = std::move(bindings);
		Json::Document actions = Json::Document::array();
		actions.push_back(std::move(action));
		Json::Document input = Json::Document::object();
		input["Actions"] = std::move(actions);
		// A changes document has the shape of the settings document itself: `Settings`
		// holds the sections, and one section replaced is one section of the project's.
		Json::Document changes = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
		Json::Document sections = changes["Settings"];
		sections["Input"] = std::move(input);
		changes["Settings"] = std::move(sections);
		auto command =
			std::make_unique<SetProjectSettingsCommand>(MakeSettingsDocument(FileOf(*context.GetActiveProject())), std::move(changes));
		const Result<uint64_t> written = PushCommand(context, std::move(command), CommandSource::UI);
		const std::string writeFailure = written.IsOk() ? std::string() : written.GetError().Message;
		REQUIRE_MESSAGE(written.IsOk(), writeFailure.c_str());

		// The project file's own answer, read the way a reader has to: `GetJsonPath`
		// walks objects, and a binding lives inside two arrays.
		auto bindingValue = [&projectPath](size_t binding, const std::string& key)
		{
			// Named apart from the documents this test builds above: the same names in
			// an outer scope are a shadow GCC refuses to build (-Wshadow, which clang
			// does not raise for a lambda inside the function that owns them).
			const Json::Document writtenInput = Basalt::Editor::GetJsonPath(ParseProject(ReadTextFile(projectPath)), "Settings.Input");
			const auto writtenActions = writtenInput.find("Actions");
			if (writtenActions == writtenInput.end() || !writtenActions->is_array() || writtenActions->empty()) return Json::Document();
			const auto writtenBindings = writtenActions->front().find("Bindings");
			if (writtenBindings == writtenActions->front().end() || !writtenBindings->is_array() || writtenBindings->size() <= binding)
				return Json::Document();
			const auto writtenValue = writtenBindings->at(binding).find(key);
			return writtenValue == writtenBindings->at(binding).end() ? Json::Document() : *writtenValue;
		};
		auto firstBinding = [&bindingValue](const std::string& key) { return bindingValue(0, key); };

		Basalt::Editor::ProjectSettingsPanel panel;

		SUBCASE("a key press becomes the armed row's value")
		{
			panel.ArmListen(0, 0);
			Basalt::KeyPressedEvent pressed(Basalt::KeyCode::Z, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, pressed);
			CHECK_MESSAGE(firstBinding("Key") == "Z", "the name the decoder reads is what the file holds");
			CHECK_MESSAGE(pressed.Handled, "the press is the capture's, so no shortcut runs on it too");

			// The capture is over: the next press belongs to the workspace again.
			Basalt::KeyPressedEvent again(Basalt::KeyCode::A, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, again);
			CHECK_MESSAGE(firstBinding("Key") == "Z", "a second press binds nothing");
			CHECK_FALSE(again.Handled);
		}

		SUBCASE("a held key is one capture and not forty")
		{
			panel.ArmListen(0, 0);
			Basalt::KeyPressedEvent repeat(Basalt::KeyCode::Q, true, Basalt::KeyModifiers::None);
			panel.OnEvent(context, repeat);
			CHECK_MESSAGE(firstBinding("Key") == "Space", "a repeat is the tail of a hold, not a press of its own");
			CHECK_FALSE(repeat.Handled);

			Basalt::KeyPressedEvent press(Basalt::KeyCode::Z, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, press);
			CHECK_MESSAGE(firstBinding("Key") == "Z", "the press that starts the hold is the capture");
		}

		SUBCASE("escape gives the capture up without binding anything")
		{
			panel.ArmListen(0, 0);
			Basalt::KeyPressedEvent escape(Basalt::KeyCode::Escape, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, escape);
			CHECK_MESSAGE(firstBinding("Key") == "Space", "the binding is untouched");
			CHECK_MESSAGE(escape.Handled, "and the escape is not left for the workspace to close a window with");

			Basalt::KeyPressedEvent after(Basalt::KeyCode::Z, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, after);
			CHECK_MESSAGE(firstBinding("Key") == "Space", "nothing is armed any more");
		}

		SUBCASE("a mouse row takes the button and leaves the key alone")
		{
			panel.ArmListen(0, 1);
			Basalt::KeyPressedEvent typed(Basalt::KeyCode::Z, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, typed);
			CHECK_MESSAGE(firstBinding("Key") == "Space", "only the mouse row was armed, so the key row keeps its value");
			CHECK_FALSE(typed.Handled);

			Basalt::MouseButtonPressedEvent clicked(Basalt::MouseButton::Right, Basalt::KeyModifiers::None);
			panel.OnEvent(context, clicked);
			CHECK_MESSAGE(Json::Document("Right") == bindingValue(1, "Button"), "the button name is the one the decoder reads");
			CHECK_MESSAGE(clicked.Handled, "the click is the capture's");
		}

		SUBCASE("a row that is gone stops the capture")
		{
			panel.ArmListen(7, 0);
			Basalt::KeyPressedEvent pressed(Basalt::KeyCode::Z, false, Basalt::KeyModifiers::None);
			panel.OnEvent(context, pressed);
			CHECK_MESSAGE(firstBinding("Key") == "Space", "no row, no write");
			CHECK_FALSE(pressed.Handled);
		}
	}
}
