#include "EditorContext.h"

#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Scene/Scene.h"
#include "ImGui/EditorIcons.h"
#include "ImGui/ImGuiLayer.h"
#include "ImGui/ImGuiRendererNvrhi.h"

#include <chrono>

namespace Basalt::Editor
{
	EditorContext::EditorContext(ThreadPool& pool, GraphicsDevice* device, ImGuiLayer* imguiLayer, VirtualFileSystem* fileSystem)
		: m_Pool(pool),
		  m_Device(device),
		  m_ImGuiLayer(imguiLayer),
		  m_FileSystem(fileSystem)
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

		// The chrome's glyphs are engine content on `engine://`, read once here rather
		// than per panel: a panel that loaded an icon on demand would load it again the
		// next time it was opened. Under --null-gpu there is no device, and the panels
		// draw without glyphs rather than failing.
		m_Icons = std::make_unique<EditorIcons>();
		if (device != nullptr && fileSystem != nullptr)
		{
			m_Icons->Load(device->GetDevice(), *fileSystem, m_ImGuiLayer != nullptr ? m_ImGuiLayer->GetRenderer() : nullptr);
		}
	}

	EditorContext::~EditorContext()
	{
		ClearActiveProject();
	}

	void EditorContext::SetActiveProject(Ref<Project> project, Scope<EditorAssetManager> assets)
	{
		m_Project = std::move(project);
		m_Assets = std::move(assets);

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
} // namespace Basalt::Editor
