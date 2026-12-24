#include "EditorLayer.h"

#include "AssetPipeline/EditorAssetManager.h"
#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Physics/PhysicsSettingsJson.h"
#include "Basalt/Platform/FileWatcher.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/FrustumCuller.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Benchmark.h"
#include "Commands/CommandUtils.h"
#include "Commands/CompositeCommand.h"
#include "Commands/EntityClipboard.h"
#include "Commands/HierarchyCommands.h"
#include "EditorCamera.h"
#include "EditorContext.h"
#include "ImGui/EditorLayoutFile.h"
#include "ImGui/EditorTokens.h"
#include "ImGui/ImGuiLayer.h"
#include "Panels/AgentActivityPanel.h"
#include "Panels/ConsolePanel.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/EditorPreferencesPanel.h"
#include "Panels/HierarchyPanel.h"
#include "Panels/InspectorPanel.h"
#include "Panels/ProjectSettingsPanel.h"
#include "Panels/RenderStatsPanel.h"
#include "Panels/ViewportPanel.h"
#include "Project/EditorState.h"
#include "Project/Project.h"
#include "Project/RecentProjects.h"
#include "ResultWarnings.h"
#include "Rpc/AgentCommandsDoc.h"
#include "Rpc/Handlers/AssetReadCommands.h"
#include "Rpc/Handlers/AssetWriteCommands.h"
#include "Rpc/Handlers/BatchCommands.h"
#include "Rpc/Handlers/ComponentCommands.h"
#include "Rpc/Handlers/EditorCommands.h"
#include "Rpc/Handlers/EngineCommands.h"
#include "Rpc/Handlers/EntityCommands.h"
#include "Rpc/Handlers/ExportCommands.h"
#include "Rpc/Handlers/InputCommands.h"
#include "Rpc/Handlers/JobCommands.h"
#include "Rpc/Handlers/LuaCommands.h"
#include "Rpc/Handlers/ObservationCommands.h"
#include "Rpc/Handlers/PlayCommands.h"
#include "Rpc/Handlers/PrefabCommands.h"
#include "Rpc/Handlers/ProjectCommands.h"
#include "Rpc/Handlers/SceneCommands.h"
#include "Rpc/Handlers/ScriptCommands.h"
#include "Rpc/Handlers/SelectionCommands.h"
#include "Rpc/Handlers/TestCommands.h"
#include "Rpc/Handlers/ViewportCommands.h"
#include "Rpc/ScriptingApiDoc.h"

#include <imgui.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.17's `PlayStateChanged`. The frame is the session's own, which
		// is 0 once the runtime scene is gone.
		void PublishPlayStateChanged(EditorContext& context, std::string_view from)
		{
			Json::Document data = Json::Document::object();
			data["From"] = from;
			data["To"] = PlayStateToString(context.GetPlayState());
			const Scene* scene = context.GetRuntimeScene().get();
			data["Frame"] = static_cast<int64_t>(scene != nullptr ? scene->GetTime().FrameCount : 0);
			context.GetEvents().Publish("PlayStateChanged", data);
		}
	} // namespace

	namespace
	{
		// The step a session with no scene yet would run at: TimeState's default of
		// 1/60 seconds, which is also Settings.Physics.FixedRate's default.
		constexpr float DefaultFixedDeltaTime = 1.0f / 60.0f;

		// The delta a stepped or deterministic frame advances by. It is the running
		// scene's own fixed step, which section 7.9 derives from the project's
		// Settings.Physics.FixedRate and a scene's own Settings.FixedDeltaTime then
		// overrides -- so a project running at 30 Hz steps at 30 Hz and a hardcoded
		// 1/60 would hand the scene half a step per Step. Hardcoding it is only right
		// for a session that has no scene, which cannot be updated anyway.
		Timestep FixedStepOf(RuntimeSession* session)
		{
			const Scene* scene = session != nullptr ? session->GetScene() : nullptr;
			return Timestep(scene != nullptr ? scene->GetTime().FixedDeltaTime : DefaultFixedDeltaTime);
		}
	} // namespace

	EditorLayer::EditorLayer(ThreadPool& pool, GraphicsDevice* device, ImGuiLayer* imguiLayer, VirtualFileSystem* fileSystem)
		: Layer("Editor"),
		  m_Pool(pool),
		  m_Device(device),
		  m_ImGuiLayer(imguiLayer),
		  m_FileSystem(fileSystem)
	{
	}

	EditorLayer::~EditorLayer() = default;

	Result<void> EditorLayer::OpenProject(const std::filesystem::path& path, bool /*force*/)
	{
		// Section 10.1.2: closes the current project first, then opens the new
		// one. When the open fails no project is open and the failed project
		// changed nothing.
		if (m_Context != nullptr) m_Context->ClearActiveProject();

		Result<Ref<Project>> opened = Project::Open(path);
		BS_RETURN_IF_ERROR(opened);

		// Section 10.6.2: one project is open in one editor at a time. The lock is
		// taken before anything is built on the project, so a second editor says so
		// instead of fighting the first over the same files; a lock this process or a
		// dead one left behind is taken over.
		BS_RETURN_IF_ERROR(m_SessionLock.Acquire(opened.GetValue()->GetDirectory()));

		Scope<EditorAssetManager> assets = CreateScope<EditorAssetManager>();
		// The shader library of 06-Renderer.md section 6.3, which EditorApplication
		// built in Renderer::Initialize: the environment map's GPU stage runs the IBL
		// passes of section 6.7 through it.
		VirtualFileSystem* fileSystem = m_Context != nullptr ? m_Context->GetFileSystem() : nullptr;
		BS_RETURN_IF_ERROR(assets->Initialize(*opened.GetValue(), m_Pool, m_Device, Renderer::GetShaderLibrary(), fileSystem));

		// Taken before the move: a moved-from Result holds nothing, and the settings
		// of section 10.7.1 are read from the project's directory below.
		const std::filesystem::path projectDirectory = opened.GetValue()->GetDirectory();
		const std::filesystem::path projectFilePath = opened.GetValue()->GetFilePath();

		m_Context->SetActiveProject(std::move(opened).GetValue(), std::move(assets));

		// 03-CoreSystems.md section 3.6.3: the project's input actions are the ones a
		// running game reads, so they are handed to the engine when the project opens
		// rather than when a session starts. A project with no actions clears the
		// table, which is what makes an unknown action name an error rather than a
		// leftover from the last project.
		const Result<std::vector<InputAction>> actions = ReadInputActions(m_Context->GetActiveProject()->GetFile());
		if (actions.IsError()) return actions.GetError();
		Input::SetActions(actions.GetValue());

		// Section 10.1.2: `EditScene` is non-null whenever a project is open. It starts
		// as the project's `StartupScene` (section 10.2.2), or as an empty scene when
		// that handle is 0 or the file is gone -- a panel then has a scene to draw and a
		// play session something to copy.
		// Section 10.7.2: the session state of the last time this project was open.
		// A project that has never been closed has no file, and one whose file is
		// unreadable is ignored -- either way the project's startup scene decides.
		m_EditorState = LoadEditorStateOrDefaults(projectDirectory);

		// Section 10.1: the window layout belongs to the project, so opening one points
		// Dear ImGui at its file and loads what it holds. Before this the editor forgot
		// where every panel was every time it was closed.
		UseLayoutFile(projectDirectory / ".basalt" / "layout.ini");

		m_Context->SetEditScene(CreateRef<Scene>("Untitled"));
		OpenStartupScene();
		RestoreOpenPanels();

		// Section 10.6.1: the autosave service borrows the context's thread pool, so it
		// lives exactly as long as the project. Section 10.6.2's recovery check runs
		// here: the session lock of 10.6.2 does not exist yet (NOTE below), so the check
		// runs for every open and simply finds nothing when the last session was clean.
		m_Autosave = std::make_unique<AutosaveService>(
			m_Context->GetThreadPool(), m_AutosaveClock != nullptr ? *m_AutosaveClock : IClock::GetSteadyClock());
		CheckRecoverableAutosaves(projectDirectory);

		// 09-Scripting.md section 9.5.6: the LuaLS stubs are written when a project
		// opens, so a script opened in an editor that reads the annotations sees the
		// engine's API without anyone generating anything by hand. A project directory
		// that cannot be written is worth a warning and nothing more: the project is
		// open, and the stubs are a convenience for whoever edits scripts in it.
		const Result<void> stubs = WriteLuaLsStubs(projectDirectory);
		if (stubs.IsError())
		{
			BS_CORE_WARN_TAG("Scripting", "could not write the LuaLS stubs to {}: {}",
				FileSystem::ToUtf8(projectDirectory / FileSystem::FromUtf8(LuaLsTypesDirectory) / FileSystem::FromUtf8(LuaLsStubFileName)),
				stubs.GetError().Message);
		}

		// Section 10.7.1: the editor's own preferences live in the project, so they
		// are read when it opens and written when it closes.
		m_Context->GetSettings() = LoadEditorSettingsOrDefaults(projectDirectory);
		// Section 10.7.1's FontSize drives the theme, and the project's file is the
		// one that decides it.
		if (ImGuiLayer* imguiLayer = GetImGuiLayer()) imguiLayer->SetFontSize(m_Context->GetSettings().FontSize);

		// A first scan imports whatever is already on disk.
		m_Context->GetAssetManager()->Refresh();

		// Section 4.7 step 1: from here on, the file watcher feeds the manager's
		// hot reload. It starts after the first scan so the scan, not the watcher,
		// registers what is already on disk.
		m_Context->StartFileWatcher(m_FileClock);

		// Section 10.7.3: opening a project moves it to the front of the per-user
		// recent list, which the launcher of section 10.3.11 shows. A list this
		// machine cannot write does not stop the project from opening.
		const Result<bool> remembered = RememberProject(projectFilePath);
		if (remembered.IsError()) BS_CORE_WARN_TAG("Editor", "RecentProjects.json was not updated: {}", remembered.GetError().Message);

		// Section 11.2.2: opening a project writes the project's copy of the connection
		// info, so a client that knows the project directory can find the editor without
		// reading the per-user config.
		if (m_RpcServer != nullptr) m_RpcServer->SetProjectPath(projectFilePath);
		return {};
	}

	Result<void> EditorLayer::NewProject(const std::filesystem::path& directory, std::string_view name, bool open, bool force)
	{
		Result<Ref<Project>> created = Project::New(directory, name);
		BS_RETURN_IF_ERROR(created);

		if (!open) return {};

		// NOTE (M9): the Force flag also covers the "project already open"
		// check the RPC layer adds in section 10.4.
		(void)force;
		return OpenProject(created.GetValue()->GetFilePath(), true);
	}

	Result<void> EditorLayer::CloseProject(bool /*force*/)
	{
		// A test run holds a selection over the project's own scene files; the project
		// going away ends it, and with it the Busy rule that would otherwise answer for a
		// run this editor is no longer doing.
		m_ActiveTestRun.reset();
		// Section 10.5.1 refuses this while playing: the runtime scene is a copy of the
		// edit scene, and closing the project would destroy the assets it was built
		// from out from under the session that is running.
		if (m_Context != nullptr && m_Context->IsPlaying())
		{
			return MakeError(ErrorCode::InvalidState, "stop play mode first");
		}
		// Section 10.7.1: the preferences the session changed are written before the
		// project goes away, so the next open of it starts from what the user chose.
		if (m_Context != nullptr)
		{
			if (const Project* project = m_Context->GetActiveProject(); project != nullptr)
			{
				const Result<void> saved = SaveEditorSettings(project->GetDirectory(), m_Context->GetSettings());
				if (saved.IsError())
				{
					BS_CORE_WARN_TAG("Editor", "EditorSettings.json could not be written: {}", saved.GetError().Message);
				}

				// Section 10.7.2: the session state goes with it, captured before the
				// context drops the edit scene.
				const EditorState state = CaptureEditorState();
				const Result<void> stateSaved = SaveEditorState(project->GetDirectory(), state);
				if (stateSaved.IsError())
				{
					BS_CORE_WARN_TAG("Editor", "EditorState.json could not be written: {}", stateSaved.GetError().Message);
				}

				// Section 10.6.1's cleanup: a clean shutdown leaves no autosave of this
				// session behind. A write in flight is waited for first, so the task
				// cannot recreate the files the cleanup below deletes.
				WaitForAutosaveWrite();
				m_Autosave.reset();
				AutosaveService::DeleteThisSession(
					AutosaveService::AutosaveDirectory(project->GetDirectory()), PlatformUtils::GetProcessId());
				// Section 10.6.2: a clean shutdown leaves no lock behind, so the next
				// editor opens the project instead of being told about this one.
				m_SessionLock.Release();
			}
			m_Context->ClearActiveProject();
		}

		// Section 11.2.2: the project's copy of the connection info goes with the
		// project, so a client that reads it never finds an editor that has moved on.
		if (m_RpcServer != nullptr) m_RpcServer->SetProjectPath({});
		return {};
	}

	EditorSettings EditorLayer::LoadEditorSettingsOrDefaults(const std::filesystem::path& projectDirectory) const
	{
		// Section 10.7.1: LoadEditorSettings already answers with the defaults for a
		// project that has no file and for one whose file is invalid, and the camera
		// subset it read is applied here because the camera lives in the context.
		const Result<EditorSettings> settings = LoadEditorSettings(projectDirectory);
		if (settings.IsError()) return EditorSettings{};

		EditorCameraSettings camera = m_Context != nullptr ? m_Context->GetCamera().GetSettings() : EditorCameraSettings{};
		camera.FlySpeed = settings.GetValue().Camera.FlySpeed;
		camera.BoostMultiplier = settings.GetValue().Camera.BoostMultiplier;
		camera.LookSensitivity = settings.GetValue().Camera.LookSensitivity;
		camera.OrbitSensitivity = settings.GetValue().Camera.OrbitSensitivity;
		camera.FieldOfView = settings.GetValue().Camera.FieldOfView;
		camera.Clamp();
		if (m_Context != nullptr) m_Context->GetCamera().SetSettings(camera);
		return settings.GetValue();
	}

	EditorState EditorLayer::LoadEditorStateOrDefaults(const std::filesystem::path& projectDirectory) const
	{
		// Section 10.7.2: an invalid file is ignored with a warning, and a project
		// that has never been closed simply has no state.
		Result<EditorState> state = LoadEditorState(projectDirectory);
		if (state.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "EditorState.json was ignored: {}", state.GetError().Message);
			return EditorState{};
		}
		return std::move(state).GetValue();
	}

	bool EditorLayer::SceneExists(AssetHandle handle) const
	{
		if (!handle.IsValid() || m_Context == nullptr) return false;
		const EditorAssetManager* assets = m_Context->GetAssetManager();
		if (assets == nullptr) return false;
		const AssetMetadata* metadata = assets->GetMetadata(handle);
		// A scene the manager could not import is not a scene the editor can open.
		return metadata != nullptr && metadata->Type == AssetType::Scene && metadata->State != AssetState::Missing &&
			metadata->State != AssetState::Failed;
	}

	void EditorLayer::RestoreOpenPanels()
	{
		// Section 10.7.2's `OpenPanels`. A panel this build does not have is ignored,
		// and a name the file does not mention keeps the default of section 10.3.
		for (auto& panel : m_Panels)
		{
			if (panel == nullptr) continue;
			const auto found = m_EditorState.OpenPanels.find(panel->GetName());
			if (found != m_EditorState.OpenPanels.end()) panel->IsOpen = found->second;
		}
	}

	EditorState EditorLayer::CaptureEditorState() const
	{
		EditorState state;
		if (m_Context == nullptr) return state;

		state.AgentActivityClosedByUser = m_EditorState.AgentActivityClosedByUser;
		state.ContentBrowserFolder = m_EditorState.ContentBrowserFolder;
		state.LastScene = m_Context->GetEditSceneHandle();

		// The camera of the scene that is open now, so reopening it puts the view
		// back where it was rather than at the default.
		if (state.LastScene.IsValid())
		{
			const EditorCamera& camera = m_Context->GetCamera();
			EditorCameraSnapshot snapshot;
			snapshot.Position = camera.GetPosition();
			snapshot.Pitch = camera.GetPitch();
			snapshot.Yaw = camera.GetYaw();
			snapshot.FocalDistance = camera.GetFocalDistance();
			state.Cameras[state.LastScene] = snapshot;
		}

		for (const auto& panel : m_Panels)
		{
			if (panel == nullptr) continue;
			state.OpenPanels[panel->GetName()] = panel->IsOpen;
		}
		return state;
	}

	void EditorLayer::AskBeforeClosing()
	{
		// Section 10.6.3: only a windowed editor asks. A headless editor, an RPC
		// caller and the tests never see a close button, and `RequestQuit` already
		// refuses an unsaved scene without Force.
		if (GetImGuiLayer() == nullptr || m_Context == nullptr) return;
		if (!m_Context->GetUndoStack().IsDirty()) return;

		std::string sceneName = m_Context->GetEditScene() != nullptr ? m_Context->GetEditScene()->GetName() : std::string("the scene");
		if (!m_Context->GetEditScenePath().empty())
		{
			sceneName = FileSystem::ToUtf8(m_Context->GetEditScenePath().filename());
		}
		m_Chrome.RequestQuitWithUnsavedChanges(std::move(sceneName));
	}

	void EditorLayer::OpenStartupScene()
	{
		const Project* project = m_Context->GetActiveProject();
		if (project == nullptr) return;

		// Section 10.7.2: the scene that was open last time wins, as long as its file
		// is still there; the project's startup scene is the fallback.
		AssetHandle scene = m_EditorState.LastScene;
		const bool fromState = scene.IsValid();
		if (!SceneExists(scene))
		{
			scene = project->GetFile().StartupScene;
		}
		if (!scene.IsValid()) return;

		// A scene that cannot be opened leaves the empty scene open: a project with a
		// bad reference is still a project the editor can open and fix.
		const Result<void> opened = OpenScene(scene, true);
		if (!opened.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "{} scene {} could not be opened: {}", fromState ? "Last" : "Startup", AssetHandleToString(scene),
				opened.GetError().Message);
			return;
		}

		// Section 10.7.2's `Cameras`: where the view was when the project closed. A
		// scene the state has never seen keeps the camera's default pose.
		const auto saved = m_EditorState.Cameras.find(scene);
		if (saved != m_EditorState.Cameras.end())
		{
			const EditorCameraSnapshot& snapshot = saved->second;
			m_Context->GetCamera().SetPose(snapshot.Position, snapshot.Pitch, snapshot.Yaw, snapshot.FocalDistance);
		}
	}

	Result<Ref<Scene>> EditorLayer::LoadScene(const AssetHandle handle)
	{
		EditorContext& context = *m_Context;
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");

		const AssetMetadata* metadata = assets->GetMetadata(handle);
		if (metadata == nullptr)
		{
			return MakeError(ErrorCode::NotFound, "asset {} is not in this project", handle.ToString());
		}
		if (metadata->Type != AssetType::Scene)
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a scene", metadata->Path);
		}

		const std::filesystem::path source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(metadata->Path);
		const Result<Json::Document> document = Json::ParseFile(source);
		if (document.IsError())
		{
			return MakeError(ErrorCode::ParseError, "could not read '{}': {}", FileSystem::ToUtf8(source), document.GetError().Message);
		}

		Ref<Scene> scene = CreateRef<Scene>(FileSystem::ToUtf8(std::filesystem::path(metadata->Path).stem()));
		const Result<void> loaded = SceneSerializer::Deserialize(document.GetValue(), *scene);
		if (loaded.IsError())
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a scene: {}", FileSystem::ToUtf8(source), loaded.GetError().Message);
		}
		return scene;
	}

	Result<void> EditorLayer::OpenScene(AssetHandle handle, bool force)
	{
		EditorContext& context = *m_Context;
		// Section 10.5.1 refuses this while playing: the runtime scene is a copy of the
		// edit scene, and swapping the edit scene under it would leave the session
		// looking at a scene nothing edits any more.
		if (context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "stop play mode first");

		// Section 10.6.3: opening a scene is one of the actions that discard the open
		// one, so a dirty scene refuses unless the caller forced it. The windowed modal
		// asks; RPC and the startup scene pass Force.
		if (!force && context.GetUndoStack().IsDirty())
		{
			return MakeError(ErrorCode::InvalidState, "unsaved changes; call scene.save or pass Force: true");
		}

		const EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		const AssetMetadata* metadata = assets->GetMetadata(handle);
		if (metadata == nullptr) return MakeError(ErrorCode::NotFound, "asset {} is not in this project", handle.ToString());

		Ref<Scene> scene;
		if (const Result<Ref<Scene>> loaded = LoadScene(handle); loaded.IsOk())
		{
			scene = std::move(loaded.GetValue());
		}
		else
		{
			return loaded.GetError();
		}

		// Counted here because the move below leaves the Ref empty.
		const size_t entityCount = scene->GetRootEntities().size();

		// Section 10.1.2: opening a scene clears the selection and the undo stack, which
		// SetEditScene does -- the selection names entities of the scene that was open and
		// the stack would undo into it.
		context.SetEditScene(std::move(scene));
		context.SetEditSceneIdentity(handle, FileSystem::FromUtf8(metadata->Path));

		BS_CORE_INFO_TAG("Editor", "Opened '{}' with {} root entities", metadata->Path, entityCount);
		return {};
	}

	Result<std::string> EditorLayer::ValidateScenePath(std::string_view path) const
	{
		// Section 11.4.4: a scene path is assets-relative, ends in `.scene` and
		// names nothing outside `Assets/`.
		const std::string text(path);
		if (text.empty()) return MakeError(ErrorCode::InvalidArgument, "a scene path cannot be empty");
		if (std::filesystem::path(text).extension() != ".scene")
			return MakeError(ErrorCode::ValidationFailed, "'{}' does not end in .scene", text);

		const std::filesystem::path relative = FileSystem::FromUtf8(text);
		for (const std::filesystem::path& part : relative)
		{
			if (part == "..") return MakeError(ErrorCode::ValidationFailed, "'{}' leaves the assets directory", text);
		}
		if (relative.is_absolute()) return MakeError(ErrorCode::ValidationFailed, "'{}' is not assets-relative", text);

		return std::string(text);
	}

	const AssetMetadata* EditorLayer::FindSceneAsset(std::string_view assetsRelativePath) const
	{
		EditorAssetManager* assets = m_Context != nullptr ? m_Context->GetAssetManager() : nullptr;
		if (assets == nullptr) return nullptr;

		// The registry is keyed by handle, and a save-as names a path: the scan is
		// over the assets of one project, which is a few dozen entries.
		for (const auto& [handle, metadata] : assets->GetAllMetadata())
		{
			if (metadata.Path == assetsRelativePath) return &metadata;
		}
		return nullptr;
	}

	Result<AssetHandle> EditorLayer::NewScene(std::string_view path, SceneTemplate sceneTemplate, bool open, bool overwrite, bool force)
	{
		if (m_Context == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		EditorContext& context = *m_Context;
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");

		// A session runs a copy of the edit scene, and a new scene file is not a scene
		// the session can be pointed at (section 10.5.1).
		if (context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "stop play mode first");

		const Result<std::string> checked = ValidateScenePath(path);
		if (checked.IsError()) return MakeError(checked.GetError().Code, "{}", checked.GetError().Message);
		const std::string& assetsRelativePath = checked.GetValue();

		// An existing file is the user's work: it is only replaced when asked for.
		const AssetMetadata* existing = FindSceneAsset(assetsRelativePath);
		const bool exists = existing != nullptr;
		if (exists && !overwrite)
		{
			return MakeError(ErrorCode::AlreadyExists, "'{}' already exists; pass Overwrite to replace it", assetsRelativePath);
		}

		const std::filesystem::path source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(assetsRelativePath);
		if (FileSystem::Exists(source) && existing == nullptr)
		{
			// The file is on disk but the registry has not caught up with it yet.
			return MakeError(ErrorCode::AlreadyExists, "'{}' already exists; pass Overwrite to replace it", assetsRelativePath);
		}

		const std::string sceneName = FileSystem::ToUtf8(std::filesystem::path(assetsRelativePath).stem());
		const Json::Document document = MakeSceneDocument(sceneTemplate, sceneName);

		AssetHandle handle = AssetHandle(0);
		if (exists)
		{
			// Overwriting keeps the handle: the `.meta` of a scene names it, and the
			// project's StartupScene and BuildScenes point at it.
			handle = existing->Handle;
			const Result<void> written = assets->SetAssetData(handle, document);
			if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		}
		else
		{
			const Result<AssetHandle> created = assets->CreateAsset(AssetType::Scene, assetsRelativePath, document);
			if (created.IsError()) return MakeError(created.GetError().Code, "{}", created.GetError().Message);
			handle = created.GetValue();
		}

		BS_CORE_INFO_TAG("Editor", "Created '{}' from the {} template", assetsRelativePath,
			sceneTemplate == SceneTemplate::Default3D ? "Default3D" : "Empty");

		if (!open) return handle;

		const Result<void> opened = OpenScene(handle, force);
		if (opened.IsError()) return MakeError(opened.GetError().Code, "{}", opened.GetError().Message);
		return handle;
	}

	Result<AssetHandle> EditorLayer::SaveScene(std::string_view saveAsPath, bool overwrite)
	{
		if (m_Context == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		EditorContext& context = *m_Context;
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		if (context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "stop play mode first");

		const AssetHandle current = context.GetEditSceneHandle();
		std::string target;
		if (saveAsPath.empty())
		{
			if (!current.IsValid())
			{
				// Section 11.4.4's message, which names the command that can fix it.
				return MakeError(ErrorCode::InvalidState, "scene has never been saved; use scene.save with Path");
			}
			target = FileSystem::ToUtf8(context.GetEditScenePath());
		}
		else
		{
			const Result<std::string> checked = ValidateScenePath(saveAsPath);
			if (checked.IsError()) return MakeError(checked.GetError().Code, "{}", checked.GetError().Message);
			target = checked.GetValue();

			const AssetMetadata* existing = FindSceneAsset(target);
			const bool isCurrent = existing != nullptr && existing->Handle == current;
			if (existing != nullptr && !isCurrent && !overwrite)
			{
				return MakeError(ErrorCode::AlreadyExists, "'{}' already exists; pass Overwrite to replace it", target);
			}
			const std::filesystem::path source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(target);
			if (FileSystem::Exists(source) && !isCurrent && !overwrite)
			{
				return MakeError(ErrorCode::AlreadyExists, "'{}' already exists; pass Overwrite to replace it", target);
			}
		}

		Scene* scene = context.GetEditScene();
		if (scene == nullptr) return MakeError(ErrorCode::InvalidState, "no scene is open");

		Json::Document document = SceneSerializer::Serialize(*scene);
		document["Name"] = FileSystem::ToUtf8(std::filesystem::path(target).stem());

		AssetHandle handle = current;
		const bool sameAsset = current.IsValid() && FileSystem::ToUtf8(context.GetEditScenePath()) == target;
		if (sameAsset)
		{
			const Result<void> written = assets->SetAssetData(current, document);
			if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		}
		else
		{
			// A save-as is a new asset: a new handle in a new `.meta`, and the editor
			// follows it (section 11.4.4).
			const Result<AssetHandle> created = assets->CreateAsset(AssetType::Scene, target, document);
			if (created.IsError()) return MakeError(created.GetError().Code, "{}", created.GetError().Message);
			handle = created.GetValue();
			context.SetEditSceneIdentity(handle, FileSystem::FromUtf8(target));
		}

		// The undo stack is what "dirty" means here (section 10.6.3), and the file
		// now holds everything on it.
		context.GetUndoStack().MarkSaved();

		// Section 10.6.1's cleanup: a saved scene needs no autosave. A save-as leaves an
		// autosave behind under the handle it had before, so both keys go.
		if (m_Autosave != nullptr)
		{
			const std::filesystem::path directory = AutosaveService::AutosaveDirectory(context.GetActiveProject()->GetDirectory());
			AutosaveService::DeleteForKey(directory, AutosaveService::KeyFor(handle));
			if (current.IsValid() && current != handle)
			{
				AutosaveService::DeleteForKey(directory, AutosaveService::KeyFor(current));
			}
		}

		BS_CORE_INFO_TAG("Editor", "Saved '{}' ({})", target, handle.ToString());
		return handle;
	}

	Result<EditorLayer::SaveProjectResult> EditorLayer::SaveProject()
	{
		SaveProjectResult result;
		if (m_Context == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		EditorContext& context = *m_Context;

		Project* project = context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");

		// A dirty scene that was never saved cannot be written anywhere; saying so is
		// better than saving the project and losing the work.
		if (context.GetUndoStack().IsDirty() && !context.GetEditSceneHandle().IsValid())
		{
			return MakeError(ErrorCode::InvalidState, "scene has never been saved; use scene.save with Path");
		}

		if (context.GetUndoStack().IsDirty())
		{
			const Result<AssetHandle> saved = SaveScene();
			if (saved.IsError()) return MakeError(saved.GetError().Code, "{}", saved.GetError().Message);
			result.SavedScenePath = FileSystem::ToUtf8(context.GetEditScenePath());
		}

		const Result<bool> written = project->Save();
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		result.ProjectWritten = written.GetValue();
		return result;
	}

	Result<void> EditorLayer::RequestQuit(bool force)
	{
		// Section 10.6.3: unsaved changes are the user's to lose, so a quit that would
		// lose them is refused unless the caller forced it. RPC and command-line callers
		// pass Force; a windowed quit asks through a modal (section 10.3, M9.8).
		if (m_Context != nullptr && !force && m_Context->GetUndoStack().IsDirty())
		{
			return MakeError(ErrorCode::InvalidState, "unsaved changes; call scene.save or pass Force: true");
		}

		// Section 10.1.1 step 8: the exit happens at the end of the frame, and
		// the shutdown order runs from this layer's destruction.
		Application::Get().Close();
		return {};
	}

	EditorContext& EditorLayer::GetContext()
	{
		BS_CORE_ASSERT(m_Context != nullptr, "The editor context does not exist yet");
		return *m_Context;
	}

	std::vector<EditorPanel*> EditorLayer::GetPanels() const
	{
		std::vector<EditorPanel*> panels;
		panels.reserve(m_Panels.size());
		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr) panels.push_back(panel.get());
		}
		return panels;
	}

	void EditorLayer::OnAttach()
	{
		// Section 10.1.1 steps 1-2.
		BS_CORE_ASSERT(m_Context == nullptr, "The editor context was created twice");
		m_Context = std::make_unique<EditorContext>(
			m_Pool, m_Device, m_ImGuiLayer, m_FileSystem, Application::Get().GetSpecification().Headless, &Application::Get().GetWindow());

		// Section 10.3's panels, in creation order. The Scene Hierarchy is the first
		// one; the Inspector, the Content Browser, the Console and the rest follow
		// with the milestones that own them.
		m_Panels.push_back(std::make_unique<HierarchyPanel>());
		m_Panels.push_back(std::make_unique<InspectorPanel>());
		m_Panels.push_back(std::make_unique<ContentBrowserPanel>());
		m_Panels.push_back(std::make_unique<ConsolePanel>());
		m_Panels.push_back(std::make_unique<RenderStatsPanel>());
		m_Panels.push_back(std::make_unique<ProjectSettingsPanel>());
		m_Panels.push_back(std::make_unique<EditorPreferencesPanel>());
		// Section 10.3.9's panel reads the dispatcher this function creates further
		// down; before that it says the server is not listening.
		m_Panels.push_back(std::make_unique<AgentActivityPanel>());
		// The pointer is kept, not taken from the list later: the list is the order the
		// panels draw in, and a panel added after the viewport must not change which one
		// renders.
		auto viewportPanel = std::make_unique<ViewportPanel>();
		ViewportPanel* viewport = viewportPanel.get();
		m_ViewportPanel = viewport;
		m_Panels.push_back(std::move(viewportPanel));
		// Section 10.3: five panels start closed, and the panel says which it is.
		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr) panel->IsOpen = panel->IsOpenByDefault();
		}

		// Section 10.1.2 puts some operations on this layer rather than on the context
		// -- the play transport, opening a scene -- and a panel that offers one needs
		// the pointer (EditorPanel::Layer).
		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr) panel->Layer = this;
		}

		// Section 10.1.1 step 7: the views render inside the GPU frame the ImGui layer
		// owns. The layer opens it, so a panel cannot: BeginFrame acquires a swapchain
		// image and two per frame would acquire two.
		if (m_ImGuiLayer != nullptr)
		{
			m_ImGuiLayer->SetFrameRenderCallback([this, viewport] { viewport->RenderView(*m_Context); });
		}

		// Section 11.2.1's server and its queue. The registry holds the commands the
		// milestones so far have written; the queue runs whether or not anything is
		// listening, because a frame that only processes an empty queue costs nothing
		// and a test can drive it directly.
		m_Commands = std::make_unique<CommandRegistry>();
		m_Context->SetCommandRegistry(m_Commands.get());
		RegisterEngineCommands(*m_Commands);
		RegisterEditorCommands(*m_Commands, *this);
		RegisterProjectCommands(*m_Commands, *this);
		RegisterComponentCommands(*m_Commands);
		RegisterEntityCommands(*m_Commands, *this);
		RegisterSceneCommands(*m_Commands, *this);
		RegisterPrefabCommands(*m_Commands, *this);
		RegisterSelectionCommands(*m_Commands);
		RegisterJobCommands(*m_Commands);
		RegisterAssetReadCommands(*m_Commands);
		RegisterAssetWriteCommands(*m_Commands);
		RegisterBatchCommands(*m_Commands, *this);
		RegisterViewportCommands(*m_Commands, *this);
		RegisterObservationCommands(*m_Commands, *this);
		RegisterInputCommands(*m_Commands, *this);
		RegisterPlayCommands(*m_Commands, *this);
		RegisterTestCommands(*m_Commands, *this);
		RegisterExportCommands(*m_Commands, *this);
		RegisterLuaCommands(*m_Commands);
		RegisterScriptCommands(*m_Commands);
		m_RpcDispatcher = std::make_unique<RpcDispatcher>(*m_Context, *m_Commands);
		// Section 11.2.4's first Busy rule. The batch of `test.run` opens its own scene
		// and drives its own session, so a mutation, a play command or injected input that
		// arrived in the middle of one would land in a session the run is stepping -- and
		// the run would report the result of a game nobody asked for.
		m_RpcDispatcher->SetBusyCheck(
			[this](const std::string& method, RpcCommandFlags flags) -> RpcErrorObject
			{
				if (m_ActiveTestRun == nullptr) return {};
				const bool playOrInput = method.starts_with("play.") || method.starts_with("input.");
				if (!playOrInput && !HasFlag(flags, RpcCommandFlag::Mutating)) return {};
				RpcErrorObject busy = RpcBusy("a test run is in progress", m_ActiveTestRunJob.ToString());
				busy.Data["JobID"] = m_ActiveTestRunJob.ToString();
				return busy;
			});
		m_RpcServer = std::make_unique<RpcServer>();

		// 01-Architecture.md section 1.9.1 step 16: a batch mode runs once the editor
		// is up. `--run-batch` is the only one so far, and it closes the editor when
		// its last request is answered.
		StartBatch();

		if (!m_RpcOptions.Enabled)
		{
			// --no-rpc: the queue and the registry still exist, nothing listens.
			return;
		}

		// Section 11.2.2's startup cleanup: an instance file whose process is gone
		// belongs to an editor that crashed, and `basaltctl` would otherwise find it
		// and conclude a stale editor is running.
		if (!m_RpcOptions.InstanceDirectory.empty())
		{
			const std::vector<std::filesystem::path> stale = RpcServer::RemoveStaleInstanceFiles(m_RpcOptions.InstanceDirectory);
			if (!stale.empty()) BS_CORE_INFO_TAG("Rpc", "removed {} stale instance file(s)", stale.size());
		}

		RpcServerSpecification specification;
		specification.Port = m_RpcOptions.Port;
		specification.Dispatcher = m_RpcDispatcher.get();
		specification.Registry = m_Commands.get();
		specification.InfoFile = m_RpcOptions.InfoFile;
		specification.InstanceDirectory = m_RpcOptions.InstanceDirectory;
		if (const Result<std::uint16_t> started = m_RpcServer->Start(specification); started.IsError())
		{
			// Section 10.1.4: exit 3 when the server cannot start and exit 4 when the
			// port is taken. The application reads GetRpcStartError and turns the code
			// into an exit status; the layer cannot exit itself.
			m_RpcStartError = started.GetError();
			m_RpcServer.reset();
			BS_CORE_ERROR_TAG("Rpc", "the RPC server did not start: {}", m_RpcStartError.Message);
		}
	}

	void EditorLayer::OnDetach()
	{
		// The shutdown order of section 10.1.1.
		// NOTE (M9): steps 4 and 6, the editor state and the session files.
		//
		// Step 2: the server stops first, so no request can arrive while the project
		// and the context it would touch are going away. BeginShutdown makes every
		// request that is already in flight answer Busy, CancelAll empties the queue,
		// and Stop joins the threads.
		if (m_RpcServer != nullptr) m_RpcServer->BeginShutdown();
		if (m_RpcDispatcher != nullptr) m_RpcDispatcher->CancelAll(RpcErrorCode::Busy, "editor shutting down");
		// NOTE (M4.4): step 3, wait for the importer jobs.
		// Step 1: a session that is still playing is stopped, so the runtime scene
		// is torn down against an asset manager and a project that still exist.
		(void)StopPlay();
		if (m_Context != nullptr) m_Context->ClearActiveProject();
		// The queue and the registry borrow the context, so they go before it.
		m_RpcDispatcher.reset();
		m_Commands.reset();
		m_RpcServer.reset();
		m_Context.reset();
	}

	bool EditorLayer::IsAutosaveSettled()
	{
		return m_Autosave == nullptr || m_Autosave->IsWriteSettled();
	}

	void EditorLayer::WaitForAutosaveWrite()
	{
		if (m_Autosave == nullptr) return;
		// Ten milliseconds at a time and two seconds at most: an autosave write is two
		// small files, and a shutdown that hangs on one is worse than one that leaves a
		// stray autosave the next open can still recover.
		for (int attempt = 0; attempt < 200 && !m_Autosave->IsWriteSettled(); ++attempt)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		if (!m_Autosave->IsWriteSettled())
		{
			BS_CORE_WARN_TAG("Editor", "An autosave write was still running when the project closed");
		}
	}

	void EditorLayer::UpdateAutosave()
	{
		// Section 10.6.1's rules all live in the service; the layer only decides that
		// there is something to ask it about.
		if (m_Autosave == nullptr || m_Context == nullptr) return;
		m_Autosave->Update(*m_Context);
	}

	void EditorLayer::CheckRecoverableAutosaves(const std::filesystem::path& projectDirectory) const
	{
		const std::vector<AutosaveRecord> recoverable =
			AutosaveService::FindRecoverable(AutosaveService::AutosaveDirectory(projectDirectory));
		for (const AutosaveRecord& record : recoverable)
		{
			// Section 10.6.2: headless has no modal, so the warning is the offer. The
			// windowed modal arrives with the recovery dialog work.
			BS_CORE_WARN_TAG("Editor", "Recoverable autosave for {} from {}; use scene.recoverAutosave",
				record.ScenePath.empty() ? std::string{ "untitled" } : record.ScenePath, record.Time);
		}
	}

	std::vector<AutosaveRecord> EditorLayer::RecoverableAutosaves() const
	{
		if (m_Context == nullptr) return {};
		const Project* project = m_Context->GetActiveProject();
		if (project == nullptr) return {};
		return AutosaveService::FindRecoverable(AutosaveService::AutosaveDirectory(project->GetDirectory()));
	}

	Result<void> EditorLayer::RecoverAutosave(std::string_view scenePath)
	{
		if (m_Context == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		EditorContext& context = *m_Context;
		const Project* project = context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project open");
		if (context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "stop play mode first");

		const std::string key(scenePath.empty() ? "untitled" : scenePath);
		const std::filesystem::path directory = AutosaveService::AutosaveDirectory(project->GetDirectory());

		// Find the record the caller meant: by assets-relative path, or the untitled one.
		const AutosaveRecord* found = nullptr;
		AutosaveRecord record;
		for (const AutosaveRecord& candidate : AutosaveService::FindRecoverable(directory))
		{
			if (candidate.ScenePath == (scenePath.empty() ? std::string{} : std::string{ scenePath }))
			{
				record = candidate;
				found = &record;
				break;
			}
		}
		if (found == nullptr) return MakeError(ErrorCode::NotFound, "no recoverable autosave for '{}'", key);

		const Result<std::string> text = AutosaveService::ReadSceneText(record);
		if (text.IsError()) return MakeError(text.GetError().Code, "{}", text.GetError().Message);
		const Result<Json::Document> document = Json::Parse(text.GetValue(), "autosave");
		if (document.IsError())
		{
			return MakeError(ErrorCode::ParseError, "the autosave of '{}' could not be read: {}", key, document.GetError().Message);
		}

		// Steps 1 and 2: the scene the autosave describes is open, and its content is the
		// autosave's. A never-saved scene keeps the untitled one.
		if (record.Scene.has_value() && SceneExists(record.Scene.value()))
		{
			const Result<void> opened = OpenScene(record.Scene.value(), true);
			if (opened.IsError()) return MakeError(opened.GetError().Code, "{}", opened.GetError().Message);
		}
		Ref<Scene> scene = CreateRef<Scene>("Recovered");
		const Result<void> loaded = SceneSerializer::Deserialize(document.GetValue(), *scene);
		if (loaded.IsError())
		{
			return MakeError(ErrorCode::ValidationFailed, "the autosave of '{}' is not a scene: {}", key, loaded.GetError().Message);
		}

		const AssetHandle handle = record.Scene.value_or(AssetHandle::Invalid());
		context.SetEditScene(std::move(scene));
		if (handle.IsValid())
		{
			context.SetEditSceneIdentity(
				handle, record.ScenePath.empty() ? std::filesystem::path{} : FileSystem::FromUtf8(record.ScenePath));
		}

		// Steps 3 and 4: SetEditScene cleared the selection and the undo stack, and the
		// save point the scene came from is unreachable, so the work is dirty again.
		context.GetUndoStack().MarkDirty();

		// Step 5.
		AutosaveService::DeleteForKey(directory, AutosaveService::KeyOf(record));

		BS_CORE_INFO_TAG("Editor", "Recovered '{}' from the {} autosave",
			record.ScenePath.empty() ? std::string{ "untitled scene" } : record.ScenePath, record.Time);
		return {};
	}

	void EditorLayer::DiscardAutosave(std::string_view scenePath)
	{
		if (m_Context == nullptr) return;
		const Project* project = m_Context->GetActiveProject();
		if (project == nullptr) return;

		const std::filesystem::path directory = AutosaveService::AutosaveDirectory(project->GetDirectory());
		// The autosave is named by its key, which is the scene's handle; the caller names
		// it by path. Section 10.6.2's Discard removes work the user does not want, so
		// this looks at every record, not only the recoverable ones.
		const std::string wanted(scenePath);
		for (const AutosaveRecord& record : AutosaveService::ReadAll(directory))
		{
			if (record.ScenePath != wanted) continue;
			AutosaveService::DeleteForKey(directory, AutosaveService::KeyOf(record));
			return;
		}
		// A never-saved scene has an empty path and the key `untitled`.
		if (wanted.empty()) AutosaveService::DeleteForKey(directory, "untitled");
	}

	namespace
	{
		// The `JobID` of a job command's answer, or empty when the command did not
		// start one. Section 11.4.21: a job command answers `{ "JobID": "<uuid>" }`.
		std::string JobIdOf(const Json::Document& answer)
		{
			const auto result = answer.find("result");
			if (result == answer.end() || !result->is_object()) return {};
			const auto job = result->find("JobID");
			if (job == result->end() || !job->is_string()) return {};
			return job->get<std::string>();
		}
	} // namespace

	void EditorLayer::SetBatchOptions(const BatchOptions& options)
	{
		m_BatchOptions = options;

		// Before the layer is pushed -- the normal path, because the command line is
		// read before PushLayer -- OnAttach starts the run. A caller that sets the
		// options on an attached layer, which is what a test does, starts it here.
		if (options.Requested && m_RpcDispatcher != nullptr) StartBatch();
	}

	void EditorLayer::StartBatch()
	{
		if (!m_BatchOptions.Requested || m_RpcDispatcher == nullptr) return;

		m_BatchRunning = true;
		m_BatchIndex = 0;
		m_BatchResults.clear();
		BS_CORE_INFO_TAG("Batch", "running {} request(s) from {}", m_BatchOptions.Specification.Requests.size(),
			FileSystem::ToUtf8(m_BatchOptions.SourcePath));
	}

	// One step of the run, one frame at a time. A request is enqueued like any other
	// and answered through the dispatcher's queue, so a batch request sees exactly
	// what an HTTP client's would -- the validation, the preconditions, the undo
	// stack and the frame-spanning continuations included.
	void EditorLayer::UpdateBatch()
	{
		if (!m_BatchRunning) return;

		if (m_BatchStep.has_value())
		{
			if (m_BatchStep->Answer.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;

			const size_t index = m_BatchStep->Index;
			const bool forJob = m_BatchStep->ForJob;
			Json::Document answer = m_BatchStep->Answer.get();
			m_BatchStep.reset();

			// Section 10.1.4.2: a job command's run finishes when its job does, so
			// the wait replaces the answer to the request that started it.
			if (!forJob)
			{
				const std::string job = JobIdOf(answer);
				if (!job.empty())
				{
					EnqueueBatchStep(index, "job.wait",
						{
							{ "JobID",     job											   },
                            { "TimeoutMs", static_cast<int64_t>(RpcDispatcher::MaxTimeoutMs) }
                    },
						true);
					return;
				}
			}

			FinishBatchRequest(index, answer);
			if (!m_BatchRunning) return;
		}

		if (m_BatchIndex >= m_BatchOptions.Specification.Requests.size())
		{
			CompleteBatch();
			return;
		}

		const BatchFileRequest& request = m_BatchOptions.Specification.Requests[m_BatchIndex];

		// Section 10.1.4.2: `$ref` uses the grammar of section 11.4.22, and refers to
		// an earlier request in this file. The substitution happens before the request
		// is sent, exactly as the `batch` command does it, so a reference that names a
		// request that has not run is a failure of this request rather than a crash.
		RefResolution problem;
		problem.Ok = true;
		const Json::Document params = SubstituteRefs(request.Params, m_BatchAnswers, problem);
		if (!problem.Ok)
		{
			RpcErrorObject raised = MakeRpcError(RpcErrorCode::ValidationFailed, problem.Message);
			FailBatchRequest(m_BatchIndex, request.Method, ToJson(raised));
			return;
		}

		// Section 11.2.4 step 6 checks params on the HTTP thread, so a request that
		// does not arrive over HTTP has to check them itself -- the `batch` command
		// does the same for the requests inside it. Without this a missing required
		// property reaches the handler and comes back as an internal error.
		const RpcCommandInfo* info = m_Commands != nullptr ? m_Commands->Find(request.Method) : nullptr;
		if (info == nullptr)
		{
			FailBatchRequest(m_BatchIndex, request.Method, ToJson(MethodNotFound(request.Method, {})));
			return;
		}

		const std::vector<RpcValidationError> problems = ValidateParams(params, info->ParamsSchema);
		if (!problems.empty())
		{
			std::vector<std::pair<std::string, std::string>> details;
			details.reserve(problems.size());
			for (const RpcValidationError& issue : problems)
				details.emplace_back(issue.Path, issue.Message);
			FailBatchRequest(m_BatchIndex, request.Method, ToJson(RpcValidationFailed(details)));
			return;
		}

		EnqueueBatchStep(m_BatchIndex, request.Method, params, false);
	}

	void EditorLayer::EnqueueBatchStep(size_t index, const std::string& method, const Json::Document& params, bool forJob)
	{
		PendingRequest pending;
		pending.Id = static_cast<int64_t>(m_BatchResults.size() + 1);
		pending.Method = method;
		pending.Params = params;
		// A batch has no client to time out on its behalf: the run is the deadline,
		// and the dispatcher's own bound is the longest one it allows.
		pending.Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(RpcDispatcher::MaxTimeoutMs);
		pending.ClientName = "basalt-batch";

		BatchStep step;
		step.Index = index;
		step.ForJob = forJob;
		step.Answer = m_RpcDispatcher->Enqueue(std::move(pending));
		m_BatchStep = std::move(step);
	}

	void EditorLayer::FinishBatchRequest(size_t index, const Json::Document& answer)
	{
		const auto error = answer.find("error");
		if (error != answer.end() && error->is_object())
		{
			const auto message = (*error).find("message");
			BS_CORE_WARN_TAG("Batch", "request {} ({}) failed: {}", index, m_BatchOptions.Specification.Requests[index].Method,
				message != (*error).end() ? message->get<std::string>() : std::string("no message"));
			FailBatchRequest(index, m_BatchOptions.Specification.Requests[index].Method, *error);
			return;
		}

		Json::Document result = Json::Document::object();
		const auto member = answer.find("result");
		if (member != answer.end() && member->is_object()) result = *member;

		BatchResultEntry entry;
		entry.Index = index;
		entry.Method = m_BatchOptions.Specification.Requests[index].Method;
		entry.Ok = true;
		entry.Result = result;

		// Later requests may refer to this one, so the result is kept whether or not
		// the entry above still describes it.
		if (m_BatchAnswers.size() <= index) m_BatchAnswers.resize(index + 1);
		m_BatchAnswers[index] = std::move(result);

		m_BatchResults.push_back(std::move(entry));
		++m_BatchIndex;
	}

	void EditorLayer::FailBatchRequest(size_t index, std::string_view method, Json::Document error)
	{
		BatchResultEntry entry;
		entry.Index = index;
		entry.Method = method;
		entry.Ok = false;
		entry.Error = std::move(error);

		if (m_BatchAnswers.size() <= index) m_BatchAnswers.resize(index + 1);
		m_BatchAnswers[index] = Json::Document(nullptr);

		m_BatchResults.push_back(std::move(entry));
		++m_BatchIndex;

		if (m_BatchOptions.Specification.StopOnError)
		{
			BS_CORE_WARN_TAG("Batch", "stopping after request {} because StopOnError is set", index);
			m_BatchRunning = false;
			CompleteBatch();
		}
	}

	void EditorLayer::CompleteBatch()
	{
		if (m_BatchFinished) return;
		m_BatchFinished = true;
		m_BatchRunning = false;

		bool ok = true;
		for (const BatchResultEntry& entry : m_BatchResults)
			ok = ok && entry.Ok;

		const Json::Document document = BuildBatchResult(m_BatchResults, ok);
		m_BatchResult = document;

		// Section 10.1.4.2: there is no implicit save, so unsaved changes are lost and
		// that is worth a line in the log rather than a modal nobody is looking at.
		if (m_Context != nullptr && m_Context->GetUndoStack().IsDirty())
		{
			BS_CORE_WARN_TAG("Batch", "the run left unsaved changes; they are discarded at exit");
		}

		if (!m_BatchOptions.OutputPath.empty())
		{
			const Result<void> written = Json::WriteFile(m_BatchOptions.OutputPath, document);
			if (written.IsError())
			{
				BS_CORE_ERROR_TAG(
					"Batch", "could not write {}: {}", FileSystem::ToUtf8(m_BatchOptions.OutputPath), written.GetError().Message);
			}
			BS_CORE_INFO_TAG("Batch", "wrote the batch result to {}", FileSystem::ToUtf8(m_BatchOptions.OutputPath));
		}
		else
		{
			std::fputs(Json::Dump(document).c_str(), stdout);
			std::fflush(stdout);
		}

		// Section 10.1.4's exit codes: 0 only when every executed request succeeded.
		Application::Get().SetExitCode(ok ? 0 : 1);
		Application::Get().Close();
	}

	void EditorLayer::SetDocsOptions(const DocsOptions& options)
	{
		m_DocsOptions = options;
	}

	void EditorLayer::SetTestRunOptions(const TestRunOptions& options)
	{
		m_TestRunOptions = options;
	}

	void EditorLayer::SetBenchmarkOptions(const BenchmarkOptions& options)
	{
		m_BenchmarkOptions = options;
	}

	void EditorLayer::UpdateBenchmark()
	{
		if (!m_BenchmarkOptions.Requested || m_BenchmarkComplete) return;
		if (m_Benchmark == nullptr)
		{
			m_Benchmark = std::make_unique<BenchmarkRun>(*this);
			// Begin only records what was asked for; the project is not open yet on the
			// frame the layer is attached, and the run waits for it.
			if (const Result<void> begun = m_Benchmark->Begin(m_BenchmarkOptions); begun.IsError())
				BS_CORE_ERROR_TAG("Perf", "{}", begun.GetError().Message);
		}
		m_Benchmark->Update();
		m_BenchmarkComplete = m_Benchmark->IsFinished();
	}

	void EditorLayer::StartTestRun(std::shared_ptr<ScriptTestRun> run, UUID job)
	{
		m_ActiveTestRun = std::move(run);
		m_ActiveTestRunJob = job;
	}

	void EditorLayer::EndTestRun()
	{
		m_ActiveTestRun.reset();
		m_ActiveTestRunJob = UUID::Invalid();
	}

	void EditorLayer::UpdateTestRun()
	{
		if (!m_TestRunOptions.Requested || m_TestRunComplete) return;
		// EditorApplication opens the project after the layer is pushed, so the first
		// frame or two of a windowed run have nothing to test yet.
		if (!m_Context->IsProjectOpen()) return;
		// Section 4.3.3: until an asset's import finishes, `GetAsset` serves the type's
		// placeholder. The imports of the layer's own update have not run yet on the
		// frame a project opens, so a run that started here would fail on a script or a
		// material it could not load rather than on anything the test got wrong.
		if (EditorAssetManager* assets = m_Context->GetAssetManager(); assets != nullptr && assets->HasPendingImports()) return;

		if (m_TestRun == nullptr)
		{
			TestBatchOptions options = m_TestRunOptions.Batch;
			// Section 9.8.2 step 6: the report goes to the project's own directory unless
			// --test-report said otherwise. A run writes no file when the path is empty;
			// only this command line default fills that in, because a caller that asked
			// for no report should get none.
			if (options.ReportPath.empty())
			{
				if (const Project* project = m_Context->GetActiveProject())
					options.ReportPath = project->GetDirectory() / ".basalt" / "test-results" / "junit.xml";
			}
			m_TestRun = std::make_unique<ScriptTestRun>(*this);
			const Result<void> begun = m_TestRun->Begin(options);
			if (begun.IsError())
			{
				BS_CORE_ERROR_TAG("Tests", "{}", begun.GetError().Message);
				std::fprintf(stderr, "error: %s\n", begun.GetError().Message.c_str());
				Application::Get().SetExitCode(1);
				Application::Get().Close();
				return;
			}
		}

		// One frame of the selection per editor frame, so the window keeps drawing and a
		// run of a hundred tests is a hundred frames the user can watch rather than a
		// freeze. The layer's own update does not step the session: the run starts every
		// session Paused and steps it itself.
		m_TestRun->Step();
		if (!m_TestRun->IsFinished()) return;
		m_TestRunComplete = true;

		const TestBatchSummary& summary = m_TestRun->GetSummary();
		// Section 9.8.2 step 6's report is written before the exit code is decided: a run
		// whose numbers could not be written has not passed.
		const Result<void> finished = m_TestRun->Finish();
		if (finished.IsError())
		{
			BS_CORE_ERROR_TAG("Tests", "{}", finished.GetError().Message);
			std::fprintf(stderr, "error: %s\n", finished.GetError().Message.c_str());
			Application::Get().SetExitCode(1);
			Application::Get().Close();
			return;
		}

		// 13-Testing.md section 13.4.4's four lines, on stdout: this is the machine-facing
		// half of the run, and a CI job reads these.
		for (const Scripting::ScriptTestResult& result : summary.Results)
			std::printf("%s\n", FormatTestLine(result).c_str());
		std::fflush(stdout);
		std::printf("%u of %u test(s) passed\n", summary.Passed(), summary.Total());
		std::fflush(stdout);

		// Section 13.6.1's report is written whatever the run decided, so a gate that
		// fails still leaves the numbers behind.
		if (!m_TestRunOptions.CoverageReportPath.empty())
		{
			const CoverageReport coverage = CollectCoverageReport();
			if (const Result<void> written = WriteCoverageReport(m_TestRunOptions.CoverageReportPath, coverage); written.IsError())
				BS_CORE_ERROR_TAG(
					"Tests", "could not write {}: {}", FileSystem::ToUtf8(m_TestRunOptions.CoverageReportPath), written.GetError().Message);
		}
		bool allPassed = summary.AllPassed();
		if (m_TestRunOptions.Batch.Coverage)
		{
			const std::string gate = FormatCoverageGate(CollectCoverageReport());
			if (!gate.empty())
			{
				allPassed = false;
				std::printf("%s\n", gate.c_str());
				std::fflush(stdout);
			}
		}

		Application::Get().SetExitCode(allPassed ? 0 : 1);
		Application::Get().Close();
	}

	void EditorLayer::UpdateDocs()
	{
		if (!m_DocsOptions.Requested || m_DocsComplete || m_Commands == nullptr) return;
		m_DocsComplete = true;

		// Section 10.1.4: `--generate-docs` needs no project, and the registry it
		// renders exists whether or not one is open. Section 9.5.6's
		// `--generate-script-docs` is the same shape for the scripting reference.
		if (m_DocsOptions.AgentRequested)
		{
			const Result<void> written = WriteAgentCommandsDoc(*m_Commands, Basalt::EngineVersionString, m_DocsOptions.OutputDirectory);
			if (written.IsError())
			{
				BS_CORE_ERROR_TAG("Docs", "could not write {}: {}",
					FileSystem::ToUtf8(m_DocsOptions.OutputDirectory / FileSystem::FromUtf8(AgentCommandsFileName)),
					written.GetError().Message);
				Application::Get().SetExitCode(1);
				Application::Get().Close();
				return;
			}

			BS_CORE_INFO_TAG(
				"Docs", "wrote {} command reference(s) to {}", m_Commands->GetCount(), FileSystem::ToUtf8(m_DocsOptions.OutputDirectory));
		}

		if (m_DocsOptions.ScriptRequested)
		{
			const Result<void> written = WriteScriptingApiDoc(m_DocsOptions.OutputDirectory);
			if (written.IsError())
			{
				BS_CORE_ERROR_TAG("Docs", "could not write {}: {}",
					FileSystem::ToUtf8(m_DocsOptions.OutputDirectory / FileSystem::FromUtf8(ScriptingApiFileName)),
					written.GetError().Message);
				Application::Get().SetExitCode(1);
				Application::Get().Close();
				return;
			}

			BS_CORE_INFO_TAG("Docs", "wrote the scripting reference to {}", FileSystem::ToUtf8(m_DocsOptions.OutputDirectory));
		}

		Application::Get().SetExitCode(0);
		Application::Get().Close();
	}

	void EditorLayer::SetAgentActivityClosedByUser(bool closed)
	{
		m_EditorState.AgentActivityClosedByUser = closed;
	}

	void EditorLayer::UpdateAgentActivityPanel()
	{
		if (m_RpcDispatcher == nullptr) return;

		const uint64_t recorded = m_RpcDispatcher->GetActivity().TotalRecorded();
		if (recorded == m_AgentRequestsSeen) return;
		const bool firstOfSession = m_AgentRequestsSeen == 0;
		m_AgentRequestsSeen = recorded;

		// Section 10.3: the first request of a session opens the panel, so an agent
		// that starts talking to the editor gets its activity on screen without anyone
		// finding it in the View menu.
		if (!firstOfSession || m_EditorState.AgentActivityClosedByUser) return;

		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr && std::string(panel->GetName()) == "Agent Activity") panel->IsOpen = true;
		}
	}

	void EditorLayer::OnUpdate(Timestep ts)
	{
		// Section 10.1.1 step 1: the queued RPC requests, inside the frame budget of
		// section 11.2.4. First, so a handler sees the state the last frame left.
		if (m_RpcDispatcher != nullptr) m_RpcDispatcher->ProcessQueue();

		// Section 10.1.4.2: a `--run-batch` request is answered by the queue above and
		// picked up here, before anything else that could change the state it saw.
		UpdateBatch();
		UpdateDocs();
		UpdateTestRun();
		UpdateBenchmark();
		UpdateAgentActivityPanel();

		UpdateAssetImports();
		// Section 11.6's slots and steps, after the imports so a job that watches an
		// import sees this frame's progress.
		if (m_Context != nullptr) m_Context->GetJobs().Tick();

		// Section 6.13.3's BeginFrame, before the scripts UpdateScene is about to run:
		// a game's UI draws into the overlay renderer from its script callbacks, so the
		// list has to be cleared here and not when the panel records the frame. Without
		// it every render finds a list nobody began, Prepare clears it, and the game's
		// HUD reaches neither the viewport nor a capture -- while `UI.GetScreenSize`
		// answers 0x0. The runtime's GameLayer does the same before its session.
		if (m_ViewportPanel != nullptr && m_Context != nullptr)
		{
			m_ViewportPanel->BeginOverlayFrame(*m_Context, m_Context->GetContentScale());
		}
		UpdateScene(ts);

		// 08-Audio.md section 8.4: the engine pulls its own frames once per frame,
		// playing or not; a headless editor runs the same call in simulated time.
		if (m_Context != nullptr && m_Context->GetAudioEngine() != nullptr)
		{
			m_Context->GetAudioEngine()->Update(static_cast<float>(ts.GetSeconds()));
		}

		// Step 6: the frame-spanning requests advance after the scene they were
		// waiting for, so `play.runFrames` counts frames the game has actually run.
		if (m_RpcDispatcher != nullptr) m_RpcDispatcher->UpdateContinuations();
		m_LastDeltaTime = static_cast<float>(ts.GetSeconds());
		RecordFrameTime();

		// Section 10.1.1 step 8: the autosave timer.
		UpdateAutosave();

		// Section 10.1.1 step 9: the panels draw into the ImGui frame, which the
		// ImGui layer opens and closes. Headless has no ImGui layer at all (10
		// section 10.1), and neither does --null-gpu.
		if (m_ImGuiLayer != nullptr)
		{
			m_ImGuiLayer->Begin();
			OnImGuiRender();
			m_ImGuiLayer->End();
		}
	}

	size_t EditorLayer::GetRunningJobCount() const
	{
		return m_Context != nullptr && m_Context->GetAssetManager() != nullptr ? m_Context->GetAssetManager()->GetJobCount() : 0;
	}

	Result<void> EditorLayer::StartPlay(const PlaySessionOptions& options)
	{
		EditorContext& context = *m_Context;

		// Section 10.5.1's table.
		if (context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "already playing");
		if (!context.IsProjectOpen() || context.GetEditScene() == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "no project open");
		}

		// Section 10.5.2 step 2: the edit scene's assets are all loaded before the
		// copy, so a runtime load never waits on an import mid-frame.
		// NOTE (M9.8): the modal "Waiting for imports" and the 30 s bound need the
		// import jobs' query, which arrives with the progress popup of section 10.6.4.

		return StartPlayOnScene(options, Scene::Copy(context.GetEditSceneRef()));
	}

	Result<void> EditorLayer::StartPlayOnScene(const PlaySessionOptions& options, Ref<Scene> scene)
	{
		EditorContext& context = *m_Context;

		// Section 10.5.1's table again: the state the session may not be started from.
		// The edit scene is required only when the session starts on a copy of it, which
		// is what StartPlay does; a script test brings a scene of its own.
		if (context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "already playing");
		if (!context.IsProjectOpen()) return MakeError(ErrorCode::InvalidState, "no project open");
		if (scene == nullptr) return MakeError(ErrorCode::InvalidState, "there is no scene to play");

		context.SetPlayOptions(options);

		// Steps 4 to 6, and 09-Scripting.md section 9.3.1's ownership: the session
		// owns the running scene and the one VM that owns its scripts. StartPlay hands
		// over a copy of the edit scene, so the edit scene is untouched no matter what
		// the game does, and UUIDs are preserved, which is what lets the selection
		// survive the copy (section 10.1.2).
		RuntimeSessionOptions sessionOptions;
		sessionOptions.Assets = context.GetAssetManager();
		sessionOptions.Audio = context.GetAudioEngine();
		sessionOptions.Scripts.EditorSession = true;
		sessionOptions.Scripts.Deterministic = options.Deterministic;
		sessionOptions.Scripts.TestMode = options.TestMode;
		// Section 5.8.2 rule 3: the PRNG of a deterministic session is seeded from the
		// project, not from the clock. NOTE (M11.9): the typed `Settings` of section
		// 9.9 arrive with their own milestone, so the one value the session needs is
		// read straight out of the project file.
		sessionOptions.Scripts.Seed =
			context.GetActiveProject() != nullptr ? ReadSettingsInteger(context.GetActiveProject()->GetFile(), { "Test", "Seed" }) : 1;
		// Section 9.3.1: an editor session stores its scripts' `Storage` in the
		// project's `.basalt`, next to the editor state.
		if (const Project* project = context.GetActiveProject(); project != nullptr)
		{
			sessionOptions.Scripts.StoragePath = project->GetDirectory() / ".basalt" / "Storage.json";
			sessionOptions.Scripts.Vfs = context.GetFileSystem();
			// Section 9.9: the project's memory limits and the watchdog budget belong to
			// the session too, so a game that spins or runs out of memory behaves here the
			// way it will in the exported build -- GameLayer reads the same three numbers
			// out of `game.json` (12-Export.md section 12.4).
			// 08-Audio.md section 8.7: the sample rate and the one-shot voice count are
			// fixed when the engine initialises, so the moment a user asks for something
			// -- here, the start of a play session -- is when a change to either takes
			// effect. A project that changed nothing since it opened is re-initialised to
			// the same specification, which costs the device a reopen and no sound.
			context.ReconfigureAudio(ReadAudioSettings(project->GetFile()));
			const ScriptingProjectSettings scripting = ReadScriptingSettings(project->GetFile());
			sessionOptions.Scripts.SoftMemoryLimitBytes = static_cast<std::size_t>(scripting.SoftMemoryLimitMB) * 1024 * 1024;
			sessionOptions.Scripts.HardMemoryLimitBytes = static_cast<std::size_t>(scripting.HardMemoryLimitMB) * 1024 * 1024;
			sessionOptions.Scripts.TimeBudgetMs = scripting.TimeBudgetMs;
			// Section 7.9: the project's `Settings.Physics` reaches the running
			// simulation through the session's context. A project with no physics
			// section keeps the engine defaults, which is what a hand-built
			// PhysicsSettings already is.
			if (const auto physics = project->GetFile().Settings.find("Physics"); physics != project->GetFile().Settings.end())
			{
				(void)ReadPhysicsSettings(*physics, sessionOptions.Physics);
			}
		}

		auto session = std::make_unique<RuntimeSession>(std::move(sessionOptions));
		if (Result<void> started = session->Start(std::move(scene)); !started.IsOk())
		{
			// Step 7: the scene's start reported a failure of its own. Play starts
			// either way, because a game that faults one body is still a game worth
			// looking at; the session keeps the scene that did start.
			BS_CORE_WARN_TAG("Editor", "play started with errors: {}", started.GetError().Message);
		}
		context.SetPlaySession(std::move(session));

		// Steps 8 and 9: the state, and a selection that needs no work because it
		// holds UUIDs the copy preserved.
		const std::string_view from = PlayStateToString(context.GetPlayState());
		context.SetPlayState(options.StartPaused ? PlayState::Paused : PlayState::Playing);
		context.SetPendingStepFrames(0);
		PublishPlayStateChanged(context, from);
		return {};
	}

	Result<void> EditorLayer::StopPlay()
	{
		EditorContext& context = *m_Context;
		if (!context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "not playing");

		if (RuntimeSession* session = context.GetSession(); session != nullptr)
		{
			// Step 2: OnDestroy for everything the session created, then the physics,
			// audio and script teardown. The session stops the scene and ends its VM
			// together; 08-Audio.md section 8.9 adds the engine's own StopAll, which
			// silences the one-shots the scene did not own.
			session->Stop();
			if (AudioEngine* audio = context.GetAudioEngine(); audio != nullptr)
			{
				audio->StopAll();
			}

			// Step 3: the copy goes. A second reference would mean something outside the
			// editor is holding a play scene past the session that made it.
			BS_CORE_ASSERT(session->GetSceneRef() == nullptr, "StopPlay: the runtime scene survived the session");
		}
		context.SetPlaySession(nullptr);

		// Steps 4 to 6.
		// NOTE (M10): the pending frame-spanning play requests and the input cursor
		// mode.
		const std::string_view from = PlayStateToString(context.GetPlayState());
		context.SetPlayState(PlayState::Edit);
		context.SetPendingStepFrames(0);
		// Section 11.4.11: an injected press the session never got to release has
		// nothing left to be released in.
		context.GetPendingInput().clear();
		context.GetSelection().Validate(*context.GetEditScene());
		PublishPlayStateChanged(context, from);
		return {};
	}

	Result<void> EditorLayer::PausePlay()
	{
		EditorContext& context = *m_Context;
		if (context.GetPlayState() == PlayState::Paused) return {};
		if (!context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "not playing");

		// Section 10.5.2 and 08-Audio.md section 8.9: audio pauses with the
		// simulation, every source and voice included.
		if (AudioEngine* audio = context.GetAudioEngine(); audio != nullptr)
		{
			audio->PauseAll(true);
		}
		const std::string_view from = PlayStateToString(context.GetPlayState());
		context.SetPlayState(PlayState::Paused);
		PublishPlayStateChanged(context, from);
		return {};
	}

	Result<void> EditorLayer::ResumePlay()
	{
		EditorContext& context = *m_Context;
		if (context.GetPlayState() == PlayState::Playing) return {};
		if (!context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "not playing");

		if (AudioEngine* audio = context.GetAudioEngine(); audio != nullptr)
		{
			audio->PauseAll(false);
		}
		const std::string_view from = PlayStateToString(context.GetPlayState());
		context.SetPlayState(PlayState::Playing);
		context.SetPendingStepFrames(0);
		PublishPlayStateChanged(context, from);
		return {};
	}

	Result<void> EditorLayer::StepPlay(uint32_t frames)
	{
		EditorContext& context = *m_Context;
		// Section 10.5.1's table: stepping from Edit is not a thing, and a step of no
		// frames or of an absurd number is a caller's mistake rather than a state.
		if (!context.IsPlaying()) return MakeError(ErrorCode::InvalidState, "not playing");
		if (frames == 0 || frames > 100000)
		{
			return MakeError(ErrorCode::ValidationFailed, "step count {} is outside 1..100000", frames);
		}
		if (context.GetPlayState() == PlayState::Playing)
		{
			// Step from a running session pauses it first, so the frames queued are
			// the only ones that advance.
			if (Result<void> paused = PausePlay(); !paused.IsOk()) return paused;
		}
		context.SetPendingStepFrames(context.GetPendingStepFrames() + frames);
		return {};
	}

	void EditorLayer::UpdateScene(Timestep ts)
	{
		// Section 10.1.1 step 5, by state. The runtime scene keeps its own accumulator
		// (03-CoreSystems.md section 3.7), so the layer hands it the frame's time and
		// lets the scene decide how many fixed steps are due.
		EditorContext& context = *m_Context;
		switch (context.GetPlayState())
		{
			case PlayState::Edit:
			{
				Scene* editScene = context.GetEditScene();
				if (editScene != nullptr) editScene->OnUpdateEditor(ts);
				break;
			}
			case PlayState::Playing:
			{
				RuntimeSession* session = context.GetSession();
				if (session == nullptr || !session->IsRunning()) break;
				// A deterministic session advances by the fixed delta, so N frames
				// always simulate N fixed steps; otherwise by the frame's own time and
				// the scene's accumulator decides.
				session->Update(context.GetPlayOptions().Deterministic ? FixedStepOf(session) : ts);
				break;
			}
			case PlayState::Paused:
			{
				// One queued frame per editor frame, always at the fixed delta:
				// stepping is how a deterministic run is inspected.
				if (context.GetPendingStepFrames() == 0) break;
				RuntimeSession* session = context.GetSession();
				if (session != nullptr && session->IsRunning()) session->Update(FixedStepOf(session));
				context.SetPendingStepFrames(context.GetPendingStepFrames() - 1);
				break;
			}
		}
		ReleaseDueInput();
	}

	void EditorLayer::ReleaseDueInput()
	{
		// Section 11.4.11: `input.key` and its relatives inject the press and answer at
		// once, so their release is scheduled on the context and injected once the frame
		// it was asked for has been simulated. Injecting here means the collector picks
		// it up at the next BeginFrame, which is the frame after the one that released.
		EditorContext& context = *m_Context;
		if (context.GetPendingInput().empty()) return;

		const Scene* scene = context.GetRuntimeScene().get();
		const uint64_t frame = scene != nullptr ? scene->GetTime().FrameCount : 0;
		std::vector<InjectedEvent> due;
		auto& pending = context.GetPendingInput();
		for (auto it = pending.begin(); it != pending.end();)
		{
			if (it->Frame != 0 && frame < it->Frame)
			{
				++it;
				continue;
			}
			due.push_back(it->Event);
			it = pending.erase(it);
		}
		for (const InjectedEvent& event : due)
			Input::Inject(event);
	}

	double EditorLayer::GetMeanFrameTimeMs() const
	{
		if (m_FrameTimesMs.empty()) return 0.0;
		double total = 0.0;
		for (const double sample : m_FrameTimesMs)
			total += sample;
		return total / static_cast<double>(m_FrameTimesMs.size());
	}

	void EditorLayer::RecordFrameTime()
	{
		// Section 11.4.18's window: the last 60 frames, which is also what the stats
		// panel plots. `ts` is the time the frame was given, so this is the CPU frame
		// time the application measured rather than one the layer guesses.
		++m_FrameCount;
		m_FrameTimesMs.push_back(m_LastDeltaTime * 1000.0);
		while (m_FrameTimesMs.size() > StatsWindowFrames)
			m_FrameTimesMs.pop_front();
	}

	void EditorLayer::UpdateAssetImports()
	{
		EditorAssetManager* assets = m_Context->GetAssetManager();
		if (assets == nullptr) return;

		// Section 4.7 step 1: the changes the watcher reported since the last frame
		// are grouped into one batch and handed over before the imports advance, so
		// a file that changed is reloaded in the frame that noticed it.
		if (FileWatcher* watcher = m_Context->GetFileWatcher(); watcher != nullptr)
		{
			const std::vector<FileChange> changes = watcher->ConsumeChanges();
			if (!changes.empty())
			{
				FileChangeBatch batch;
				for (const FileChange& change : changes)
				{
					// Section 4.7 wants assets-relative paths; a change the watcher
					// cannot place under Assets/ is not an asset.
					std::error_code ec;
					const std::filesystem::path relative = std::filesystem::relative(change.Path, assets->GetAssetsDirectory(), ec);
					if (ec || relative.empty()) continue;
					switch (change.Type)
					{
						case FileChange::Kind::Added:
							batch.Added.push_back(relative);
							break;
						case FileChange::Kind::Modified:
							batch.Modified.push_back(relative);
							break;
						case FileChange::Kind::Removed:
							batch.Removed.push_back(relative);
							break;
					}
				}
				if (!batch.Added.empty() || !batch.Modified.empty() || !batch.Removed.empty())
				{
					assets->OnFilesChanged(batch);
				}
			}
		}

		// Section 4.3.1: the asset imports advance once per frame, on the main
		// thread, between the update and the render of section 10.1.1. The rest
		// of that frame order lives here once the play session, the RPC commands
		// and the panels exist.
		assets->UpdateImports();
	}

	void EditorLayer::OnImGuiRender()
	{
		// Section 10.3: the menu bar is the first thing in the frame, the status bar's
		// strip is taken out of the viewport before the panels are laid out in it, and
		// the dialogs sit on top of everything.
		m_Chrome.DrawMenu(*this);

		// Section 20.4.1's main toolbar, under the menu bar and before the launcher: it is
		// the frame of the editor, so nothing docks into its strip and the launcher floats
		// below it.
		m_Chrome.DrawMainToolbar(*this);

		// Section 10.3.11: with no project open the launcher stands in for the
		// workspace. It is submitted before the dockspace so it floats over the editor
		// instead of docking into it, and it draws nothing once a project is open.
		m_Chrome.DrawLauncher(*this);
		// Section 10.6.3's prompt floats over everything, including the launcher.
		m_Chrome.DrawUnsavedChanges(*this);

		m_Chrome.ReserveStatusBarSpace();

		// The dockspace the panels dock into (10 section 10.3), submitted before them:
		// a window submitted while the layout exists is docked into it, and one
		// submitted after would float over the whole viewport instead.
		if (m_ImGuiLayer != nullptr) m_ImGuiLayer->BeginDockFrame();

		// Section 10.3: every open panel draws in creation order, inside the frame the
		// ImGui layer opened. The panels read the context and own no state of their
		// own.
		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr && panel->IsOpen) panel->OnImGuiRender(*m_Context);
		}

		m_Chrome.DrawStatusBar(*this, static_cast<float>(m_LastDeltaTime));

		// Section 20.7.1's toasts are the last thing in the frame: they sit in the
		// bottom-right corner above the status bar, so they are drawn over everything
		// else the editor put there, and they age with the same delta the bar uses.
		if (m_Context != nullptr)
		{
			const float deltaTime = static_cast<float>(m_LastDeltaTime);
			ToastStack& toasts = m_Context->GetToasts();
			toasts.Update(deltaTime);
			toasts.Draw(Ui::StatusBarSize(ImGui::GetStyle().FontSizeBase), &m_Context->GetIcons());
		}
	}

	Basalt::AABB EditorLayer::GetSelectionBounds() const
	{
		Scene* scene = m_Context != nullptr ? m_Context->GetEditScene() : nullptr;
		if (scene == nullptr) return Basalt::AABB{};

		bool hasBox = false;
		Basalt::AABB unionBox{};
		for (const UUID& id : m_Context->GetSelection().GetAll())
		{
			const Entity entity = scene->FindEntityByUUID(id);
			if (!entity.IsValid()) continue;

			const Basalt::AABB box = GetEntityBounds(entity);
			if (!hasBox)
			{
				unionBox = box;
				hasBox = true;
				continue;
			}
			unionBox.Min = glm::min(unionBox.Min, box.Min);
			unionBox.Max = glm::max(unionBox.Max, box.Max);
		}
		return unionBox;
	}

	void EditorLayer::FrameEntity(const Basalt::Entity& entity)
	{
		if (m_Context == nullptr || !entity.IsValid()) return;
		m_Context->GetCamera().FocusAt(GetEntityBounds(entity));
	}

	Basalt::AABB EditorLayer::GetEntityBounds(const Basalt::Entity& entity) const
	{
		Scene* scene = m_Context != nullptr ? m_Context->GetEditScene() : nullptr;
		if (scene == nullptr || !entity.IsValid()) return Basalt::AABB{};

		const glm::mat4 world = scene->GetWorldTransform(entity);
		EditorAssetManager* assets = m_Context != nullptr ? m_Context->GetAssetManager() : nullptr;
		MeshComponent* meshComponent = entity.TryGetComponent<MeshComponent>();
		const Ref<Mesh> mesh = meshComponent != nullptr && assets != nullptr ? assets->GetAsset<Mesh>(meshComponent->Mesh) : nullptr;
		if (mesh == nullptr)
		{
			// An entity with no mesh focuses as a point: the camera turns an empty
			// box into a metre around its centre (10-Editor.md section 10.3.13).
			const glm::vec3 position = glm::vec3(world[3]);
			return Basalt::AABB{ position, position };
		}

		// The culler's box is a centre and a half-extent, the mesh's is a pair of
		// corners; the conversion is the only reason both spellings exist.
		const Basalt::AABB localBounds = mesh->GetBounds();
		const Basalt::FrustumCulling::AABB local{ (localBounds.Min + localBounds.Max) * 0.5f, (localBounds.Max - localBounds.Min) * 0.5f };
		const Basalt::FrustumCulling::AABB worldBounds = Basalt::FrustumCulling::TransformAABB(local, world);
		return Basalt::AABB{ worldBounds.Center - worldBounds.HalfExtent, worldBounds.Center + worldBounds.HalfExtent };
	}

	void EditorLayer::CopySelection()
	{
		Scene* scene = m_Context != nullptr ? m_Context->GetEditScene() : nullptr;
		if (scene == nullptr) return;
		// The clipboard is Dear ImGui's: a headless frame has none, and there the copy
		// simply has nowhere to go.
		if (ImGui::GetCurrentContext() == nullptr) return;
		const std::string text = EntityClipboard::BuildText(*scene, m_Context->GetSelection());
		ImGui::SetClipboardText(text.c_str());
	}

	void EditorLayer::PasteSelection(bool asChild)
	{
		if (m_Context == nullptr || !m_Context->IsProjectOpen()) return;
		if (ImGui::GetCurrentContext() == nullptr) return;
		const char* text = ImGui::GetClipboardText();
		if (text == nullptr || text[0] == '\0') return;
		// Text that is not the clipboard's envelope is ignored without a word: the
		// clipboard holds whatever the last program left there.
		const Json::Document entities = EntityClipboard::ReadText(text);
		if (entities.is_null()) return;

		// `UUID::Invalid()` and not a default-constructed one: `Paste` reads the parent
		// as "no parent" only when it is not valid, and a default-constructed UUID is a
		// fresh random one, which would name an entity that is not there.
		UUID parent = UUID::Invalid();
		if (asChild)
		{
			const std::vector<UUID> selected = m_Context->GetSelection().GetAll();
			if (selected.empty()) return;
			parent = selected.front();
		}
		const Result<uint64_t> pasted = EntityClipboard::Paste(*m_Context, entities, parent);
		if (pasted.IsError()) BS_CORE_WARN_TAG("Editor", "Pasting failed: {}", pasted.GetError().Message);
	}

	void EditorLayer::DuplicateSelection()
	{
		Scene* scene = m_Context != nullptr ? m_Context->GetEditScene() : nullptr;
		if (scene == nullptr) return;
		const std::vector<UUID> selected = m_Context->GetSelection().GetAll();
		if (selected.empty()) return;

		// Section 10.3.3 asks of a duplicate that the whole selection is one undo
		// entry, so several entities travel in one composite command.
		auto composite = CreateScope<CompositeCommand>(selected.size() == 1 ? "Duplicate Entity" : "Duplicate Entities");
		for (const UUID& id : selected)
			composite->Add(CreateScope<DuplicateEntityCommand>(id, 1, glm::vec3{ 0.0f, 0.0f, 0.0f }));
		const Result<uint64_t> done = PushCommand(*m_Context, std::move(composite), CommandSource::UI);
		if (done.IsError()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
	}

	void EditorLayer::DeleteSelection()
	{
		const std::vector<UUID> selected = m_Context != nullptr ? m_Context->GetSelection().GetAll() : std::vector<UUID>{};
		if (selected.empty()) return;

		auto composite = CreateScope<CompositeCommand>(selected.size() == 1 ? "Delete Entity" : "Delete Entities");
		for (const UUID& id : selected)
			composite->Add(CreateScope<DestroyEntityCommand>(id));
		const Result<uint64_t> deleted = PushCommand(*m_Context, std::move(composite), CommandSource::UI);
		if (deleted.IsError()) BS_CORE_WARN_TAG("Editor", "{}", deleted.GetError().Message);
		m_Context->GetSelection().Clear();
	}

	void EditorLayer::HandleEditorShortcuts(const KeyPressedEvent& pressed)
	{
		const bool control = (pressed.GetModifiers() & KeyModifiers::Control) != KeyModifiers::None;
		const bool shift = (pressed.GetModifiers() & KeyModifiers::Shift) != KeyModifiers::None;

		// Section 10.3.12: Ctrl+Y is redo's second binding, next to Ctrl+Shift+Z, which
		// OnEvent already handles.
		if (control && !shift && pressed.GetKey() == KeyCode::Y)
		{
			const Result<uint64_t> done = m_Context->GetUndoStack().Redo(*m_Context);
			if (!done.IsOk()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
			return;
		}

		// The rest needs a project.
		if (m_Context == nullptr || !m_Context->IsProjectOpen()) return;

		switch (pressed.GetKey())
		{
			case KeyCode::S:
			{
				// Section 10.3.12's Ctrl+S: save the scene, and Save As when it was never
				// saved. The dialog is ImGui's, which cannot be opened from an event, so a
				// scene without a path says so instead of failing silently.
				if (!control) break;
				const Result<AssetHandle> saved = SaveScene();
				if (saved.IsError())
				{
					// Section 20.7.1's rule: an error the user caused is never only a log
					// line. WarnFailed takes the context precisely so that the same report
					// reaches the user in the corner and the log.
					WarnFailedValue(*m_Context, "Save scene", saved);
				}
				else
				{
					EditorChrome::AnnounceSaved(*this, EditorChrome::SceneLabel(*m_Context));
				}
				break;
			}
			case KeyCode::A:
			{
				if (!control) break;
				Scene* scene = m_Context->GetEditScene();
				if (scene == nullptr) break;
				std::vector<UUID> every;
				every.reserve(scene->GetEntityCount());
				for (const Entity& entity : scene->GetEntitiesInCreationOrder())
					every.push_back(entity.GetUUID());
				m_Context->GetSelection().Set(every);
				break;
			}
			case KeyCode::C:
				// Section 10.3.12: copy the selection, subtree and all.
				if (control) CopySelection();
				break;
			case KeyCode::V:
				// Paste, or paste under the selection when it is shifted (the table's
				// "paste as child").
				if (control) PasteSelection(shift);
				break;
			case KeyCode::D:
				if (control) DuplicateSelection();
				break;
			case KeyCode::O:
			{
				// Section 10.3.12's Ctrl+O opens the scene list and the File menu's
				// Ctrl+Shift+O the project field. Both are dialogs, and a dialog cannot be
				// raised from an event, so the key asks the chrome for one.
				if (!control) break;
				if (shift)
					m_Chrome.RequestOpenProjectDialog();
				else
					m_Chrome.RequestOpenSceneDialog();
				break;
			}
			case KeyCode::Delete:
				// Section 10.3.12 deletes the selection, and one undo takes all of it back.
				DeleteSelection();
				break;
			case KeyCode::F:
			{
				// Section 10.3.12: F frames the selection at the three-quarter view, and
				// with nothing selected it puts the view back where a new scene starts --
				// a key that does nothing when the selection happens to be empty is a key
				// a user has to hunt for the other way round. Either way the camera's own
				// 0.2 s transition does the moving.
				if (control) break;
				EditorCamera& camera = m_Context->GetCamera();
				if (m_Context->GetSelection().GetAll().empty())
				{
					camera.ResetView();
					break;
				}
				camera.FocusAt(GetSelectionBounds());
				break;
			}
			default:
				break;
		}
	}

	void EditorLayer::OnEvent(Event& event)
	{
		// Section 10.3: a panel sees the events the layer sees, so the hierarchy can
		// react to F2 and the viewport to the mouse.
		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr) panel->OnEvent(*m_Context, event);
		}
		// A press a panel took belongs to the control that asked for it: section 10.3.7's
		// input action editor captures the next key or button press into the binding whose
		// Listen button is armed. The shortcuts below are the workspace's, so running them
		// too would let one press both bind a key and duplicate the selection.
		if (event.Handled && (event.GetEventType() == EventType::KeyPressed || event.GetEventType() == EventType::MouseButtonPressed))
			return;
		if (event.GetEventType() == EventType::WindowClose)
		{
			AskBeforeClosing();
			// Handled only when the prompt took the close: without unsaved changes the
			// application closes the editor, which is what a clean exit does.
			event.Handled = m_Chrome.IsUnsavedPromptShowing();
			return;
		}
		if (event.GetEventType() == EventType::KeyPressed)
		{
			// Section 10.6.3: Escape while the prompt is up cancels it, which is what
			// the window's own close button means here.
			if (m_Chrome.IsUnsavedPromptShowing() && static_cast<const KeyPressedEvent&>(event).GetKey() == KeyCode::Escape)
			{
				m_Chrome.DismissUnsavedPrompt();
				event.Handled = true;
				return;
			}
			// Section 10.4.1's undo and redo. The text a field is being typed into owns
			// Ctrl+Z while it has focus, so the shortcut is skipped while a text field
			// is active.
			const auto& pressed = static_cast<const KeyPressedEvent&>(event);
			// Section 10.3.12: the shortcuts that need no panel, which the layer runs
			// before the ones below so a key is handled once. Ctrl+Z, Ctrl+Y and the
			// play transport are among them and handled below; Ctrl+S, Ctrl+A, Ctrl+C,
			// Ctrl+V, Ctrl+D and Delete are in HandleEditorShortcuts.
			const ImGuiContext* uiForShortcuts = ImGui::GetCurrentContext();
			const bool typingForShortcuts = uiForShortcuts != nullptr && ImGui::GetIO().WantTextInput;
			if (!typingForShortcuts) HandleEditorShortcuts(pressed);

			const bool control = (pressed.GetModifiers() & KeyModifiers::Control) != KeyModifiers::None;
			const bool shift = (pressed.GetModifiers() & KeyModifiers::Shift) != KeyModifiers::None;
			const ImGuiContext* ui = ImGui::GetCurrentContext();
			const bool typing = ui != nullptr && ImGui::GetIO().WantTextInput;
			if (control && !typing)
			{
				if (pressed.GetKey() == KeyCode::Z)
				{
					const Result<uint64_t> done =
						shift ? m_Context->GetUndoStack().Redo(*m_Context) : m_Context->GetUndoStack().Undo(*m_Context);
					if (!done.IsOk()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
					event.Handled = true;
				}
				else if (pressed.GetKey() == KeyCode::Y && shift)
				{
					const Result<uint64_t> done = m_Context->GetUndoStack().Redo(*m_Context);
					if (!done.IsOk()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
					event.Handled = true;
				}
				// Section 10.9: Ctrl+P and Ctrl+Shift+P are the play transport, and they
				// work whatever has focus, a text field excepted like the undo pair above.
				// The shift test comes first: a branch on the key alone would take
				// Ctrl+Shift+P as well, and the pause below would never run.
				else if (pressed.GetKey() == KeyCode::P && !shift)
				{
					const Result<void> done = m_Context->IsPlaying() ? StopPlay() : StartPlay();
					if (!done.IsOk()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
					event.Handled = true;
				}
				else if (pressed.GetKey() == KeyCode::P && shift)
				{
					const Result<void> done = m_Context->GetPlayState() == PlayState::Paused ? ResumePlay() : PausePlay();
					if (!done.IsOk()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
					event.Handled = true;
				}
			}
			// Section 10.9: F6 steps one frame, and only while the session is paused --
			// from a running session the step would pause it and step at the same time.
			else if (pressed.GetKey() == KeyCode::F6 && m_Context->GetPlayState() == PlayState::Paused)
			{
				const Result<void> done = StepPlay(1);
				if (!done.IsOk()) BS_CORE_WARN_TAG("Editor", "{}", done.GetError().Message);
				event.Handled = true;
			}
		}
		// NOTE (M9): input actions and the scene view's key bindings.
	}
} // namespace Basalt::Editor
