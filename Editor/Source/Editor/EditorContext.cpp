#include "EditorContext.h"

#include "Basalt/Renderer/GraphicsDevice.h"

#include <chrono>

namespace Basalt::Editor
{
	EditorContext::EditorContext(ThreadPool& pool, GraphicsDevice* device) : m_Pool(pool), m_Device(device)
	{
	}

	EditorContext::~EditorContext()
	{
		ClearActiveProject();
	}

	void EditorContext::SetActiveProject(Ref<Project> project, Scope<EditorAssetManager> assets)
	{
		m_Project = std::move(project);
		m_Assets = std::move(assets);
	}

	void EditorContext::ClearActiveProject()
	{
		StopFileWatcher();
		m_Assets.reset();
		m_Project.reset();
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
