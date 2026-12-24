#include "EditorContext.h"

#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "ImGui/EditorIcons.h"
#include "ImGui/ImGuiLayer.h"
#include "ImGui/ImGuiRendererNvrhi.h"

#include <chrono>

namespace Basalt::Editor
{
	EditorContext::EditorContext(
		ThreadPool& pool, GraphicsDevice* device, ImGuiLayer* imguiLayer, VirtualFileSystem* fileSystem, bool headless, Window* window)
		: m_Pool(pool),
		  m_Device(device),
		  m_ImGuiLayer(imguiLayer),
		  m_FileSystem(fileSystem),
		  m_Window(window)
	{
		m_Jobs = std::make_unique<Jobs>();
		m_Events = std::make_unique<EditorEvents>();

		// Section 11.4.17: every finished job is an event. The job manager already
		// offered this hook; the bus is what reads it now.
		m_Jobs->SetFinishedListener(
			[this](const JobRecord& job)
			{
				Json::Document data = Json::Document::object();
				data["JobID"] = Json::FromUUID(job.Id);
				data["Kind"] = std::string(ToString(job.Kind));
				data["State"] = std::string(ToString(job.State));
				data["Error"] = job.State == JobState::Failed ? Json::Document(job.Error.Message) : nullptr;
				m_Events->Publish("JobFinished", data);
			});
		m_Thumbnails = std::make_unique<ThumbnailCache>(device);

		// The chrome's icons are Lucide glyphs of the merged font (20-EditorUX.md section
		// 20.3), so all that has to be read here is the mapping of which character each
		// concept is -- engine content on `engine://`, read once rather than per panel,
		// because a panel that read it on demand would read it again the next time it was
		// opened. No device and no ImGui backend is needed, so a --null-gpu run and a
		// headless editor get the same mapping; a chrome whose mapping cannot be read still
		// has its words, which is why this is not fatal.
		m_Icons = std::make_unique<EditorIcons>();
		if (fileSystem != nullptr) m_Icons->Load(*fileSystem);
		// 08-Audio.md sections 8.1 and 8.9: one engine for the whole editor. Headless
		// follows the editor: a headless editor has no device to open and section 8.1.3's
		// simulated time is what it runs. Section 8.8's failed initialization is reported
		// by the engine itself and leaves every entry point a no-op.
		m_Audio = std::make_unique<AudioEngine>();
		m_AudioHeadless = headless;
		AudioEngineSpecification audioSpecification;
		audioSpecification.Headless = headless;
		// The editor's VFS is what makes `assets://` clips loadable (08 section 8.2):
		// without it no bridge is wired and every clip fails to open.
		audioSpecification.FileSystem = m_FileSystem;
		(void)m_Audio->Initialize(audioSpecification);
	}

	EditorContext::~EditorContext()
	{
		ClearActiveProject();
	}

	void EditorContext::ApplyProjectAudioVolumes(const AudioProjectSettings& settings)
	{
		if (m_Audio == nullptr || !m_Audio->IsInitialized()) return;
		// 08-Audio.md section 8.6: Master is the engine's own volume and Music/SFX are
		// sound groups; all three clamp again inside the engine.
		m_Audio->SetGroupVolume(AudioGroup::Master, settings.MasterVolume);
		m_Audio->SetGroupVolume(AudioGroup::Music, settings.MusicVolume);
		m_Audio->SetGroupVolume(AudioGroup::SFX, settings.SFXVolume);
	}

	void EditorContext::ReconfigureAudio(const AudioProjectSettings& settings)
	{
		if (m_Audio == nullptr) return;
		// The preview's voice belongs to the engine that is about to be shut down.
		StopClipPreview();
		if (m_Audio->IsInitialized()) m_Audio->Shutdown();

		AudioEngineSpecification specification;
		specification.Headless = m_AudioHeadless;
		// The editor's VFS is what makes `assets://` clips loadable (08 section 8.2).
		specification.FileSystem = m_FileSystem;
		specification.SampleRate = settings.SampleRate;
		specification.MaxOneShotVoices = settings.MaxOneShotVoices;
		specification.MasterVolume = settings.MasterVolume;
		specification.MusicVolume = settings.MusicVolume;
		specification.SFXVolume = settings.SFXVolume;
		if (const Result<void> initialized = m_Audio->Initialize(specification); initialized.IsError())
		{
			// 08-Audio.md section 8.8: a machine with no sound device still runs the
			// editor, and every entry point of the engine is a no-op until it has one.
			BS_CORE_WARN_TAG("Audio", "The audio engine could not be initialised: {}; the editor continues without sound",
				initialized.GetError().Message);
		}
	}

	void EditorContext::StartClipPreview(std::string_view path)
	{
		// Section 8.9: one preview at a time, and a second one stops the first.
		StopClipPreview();
		if (m_Audio == nullptr || !m_Audio->IsInitialized() || m_Assets == nullptr) return;

		const AssetHandle handle = m_Assets->FindAssetByPath(path);
		const Ref<Asset> resolved = m_Assets->GetAsset(handle);
		if (resolved == nullptr) return;
		const auto clip = std::dynamic_pointer_cast<AudioClip>(resolved);
		if (clip == nullptr) return;

		// The preview is 2D -- no position, so no attenuation -- and sits in the
		// Master group so a quiet SFX group does not silence it (section 8.9).
		OneShotParams params;
		params.Group = AudioGroup::Master;
		m_PreviewVoice = m_Audio->PlayOneShot(clip, params);
		if (m_PreviewVoice.IsValid()) m_PreviewPath = std::string(path);
	}

	void EditorContext::StopClipPreview()
	{
		if (m_Audio != nullptr) m_Audio->StopOneShot(m_PreviewVoice);
		m_PreviewVoice = VoiceHandle{};
		m_PreviewPath.clear();
	}

	void EditorContext::SetActiveProject(Ref<Project> project, Scope<EditorAssetManager> assets)
	{
		m_Project = std::move(project);
		m_Assets = std::move(assets);

		// 08 section 8.2: the audio engine reads clips through the VFS, and the
		// asset metadata's VfsPath is `assets://<relative path>`, so the project's
		// Assets folder is mounted under that scheme for as long as the project is
		// open. A switch remounts; a close unmounts.
		if (m_Project != nullptr && m_FileSystem != nullptr)
		{
			if (m_FileSystem->IsMounted("assets"))
			{
				m_FileSystem->Unmount("assets");
			}
			const Result<void> mounted = m_FileSystem->MountDirectory("assets", m_Project->GetAssetsDirectory(), true);
			if (mounted.IsError())
			{
				BS_CORE_WARN_TAG("Editor", "Could not mount the project's Assets folder under assets://: {}", mounted.GetError().Message);
			}
		}

		// 08-Audio.md section 8.7: a project's audio settings describe the sound this
		// editor plays for it, so the engine is configured from them when the project
		// arrives rather than at the engine's own construction, which happens before any
		// project is open.
		ReconfigureAudio(m_Project != nullptr ? ReadAudioSettings(m_Project->GetFile()) : AudioProjectSettings{});

		// Section 10.3.5 caches thumbnails next to the derived data, so the cache
		// directory is a sibling of it.
		if (m_Assets != nullptr)
		{
			const std::filesystem::path derivedData = m_Assets->GetDerivedDataCache().GetDirectory();
			m_Thumbnails->SetDirectory(derivedData.empty() ? std::filesystem::path{} : derivedData.parent_path() / "Thumbnails");
		}
	}

	void EditorContext::ClearActiveProject()
	{
		// Section 11.6: a job that outlives its project would write into a registry that
		// is gone, so every job goes with it.
		m_Jobs->CancelAll();
		StopFileWatcher();
		// The thumbnails belong to the project that is closing.
		m_Thumbnails->SetDirectory({});
		m_Assets.reset();
		if (m_FileSystem != nullptr && m_FileSystem->IsMounted("assets"))
		{
			m_FileSystem->Unmount("assets");
		}
		// Section 10.1.1 step 5 closes the scenes with the project, and the undo
		// stack of section 10.4.1 rule 6 is cleared with them: its entries name
		// entities that no longer exist.
		m_Undo.Clear();
		m_Selection.Clear();
		m_EditScene.reset();
		SetEditSceneIdentity(AssetHandle(0), {});
		m_Project.reset();
	}

	void EditorContext::SetEditScene(Ref<Scene> scene)
	{
		m_EditScene = std::move(scene);
		// Section 5.6.3 step 1: a scene that never runs still resolves prefabs and
		// scripts through an asset manager, and the edit scene is such a scene. It is
		// set here rather than where a scene is opened because there are three of
		// those -- the empty scene of 10.1.2, a scene opened from the browser and the
		// startup scene of 10.2.2 -- and a prefab edit in any of them has to work.
		if (m_EditScene != nullptr)
		{
			RuntimeContext editContext;
			editContext.Assets = m_Assets.get();
			m_EditScene->SetRuntimeContext(editContext);
		}
		// A new scene has no history: the entries of the old one undo into a scene
		// that is gone, and its selection names entities the new scene does not hold
		// (section 10.1.2: opening a scene clears both).
		m_Undo.Clear();
		m_Selection.Clear();
	}

	Scene* EditorContext::GetEditScene()
	{
		return m_EditScene.get();
	}

	const Scene* EditorContext::GetEditScene() const
	{
		return m_EditScene.get();
	}

	Scene* EditorContext::GetActiveScene()
	{
		return IsPlaying() ? GetRuntimeScene().get() : m_EditScene.get();
	}

	const Scene* EditorContext::GetActiveScene() const
	{
		return IsPlaying() ? GetRuntimeScene().get() : m_EditScene.get();
	}

	Scene* EditorContext::GetScene(SceneContext context)
	{
		BS_CORE_ASSERT(context == SceneContext::Play || context == SceneContext::Edit, "EditorContext::GetScene needs a scene context");
		if (context == SceneContext::Play)
		{
			const Ref<Scene> runtime = GetRuntimeScene();
			BS_CORE_ASSERT(runtime != nullptr, "EditorContext::GetScene(Play) outside play mode");
			return runtime.get();
		}
		return m_EditScene.get();
	}

	const Scene* EditorContext::GetScene(SceneContext context) const
	{
		BS_CORE_ASSERT(context == SceneContext::Play || context == SceneContext::Edit, "EditorContext::GetScene needs a scene context");
		if (context == SceneContext::Play)
		{
			const Ref<Scene> runtime = GetRuntimeScene();
			BS_CORE_ASSERT(runtime != nullptr, "EditorContext::GetScene(Play) outside play mode");
			return runtime.get();
		}
		return m_EditScene.get();
	}

	void EditorContext::SetEditSceneIdentity(AssetHandle handle, std::filesystem::path path)
	{
		m_EditSceneHandle = handle;
		m_EditScenePath = std::move(path);
	}

	void EditorContext::StartFileWatcher(const IClock* clock)
	{
		StopFileWatcher();
		if (m_Project == nullptr || m_Assets == nullptr) return;

		// The watcher stores a reference to its clock for as long as it runs, so
		// a clock the caller owns has to outlive the project. A test that drives
		// the debounce with a FakeClock declares it before the fixture, which is
		// what makes that hold (13-Testing.md section 13.2.3).
		const IClock& source = clock != nullptr ? *clock : IClock::GetSteadyClock();
		m_FileWatcher = CreateScope<FileWatcher>(std::chrono::milliseconds(500), std::chrono::milliseconds(300), source);
		m_FileWatcher->AddDirectory(m_Assets->GetAssetsDirectory());
		m_FileWatcher->SetIgnorePredicate([](const std::filesystem::path& path) { return IsEditorIgnoredFile(path); });
		m_FileWatcher->Start();
	}

	void EditorContext::StopFileWatcher()
	{
		if (m_FileWatcher != nullptr)
		{
			m_FileWatcher->Stop();
			m_FileWatcher.reset();
		}
	}
	std::optional<std::string> EditorContext::TakeRequestedAssetSelection()
	{
		std::optional<std::string> request = std::move(m_AssetSelectionRequest);
		m_AssetSelectionRequest.reset();
		return request;
	}

	ImWchar EditorContext::UiIconGlyph(const UiIcon icon) const
	{
		return m_Icons != nullptr ? m_Icons->Glyph(icon) : static_cast<ImWchar>(0);
	}

} // namespace Basalt::Editor
