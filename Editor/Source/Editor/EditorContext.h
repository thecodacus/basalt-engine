// EditorContext, docs/design/10-Editor.md section 10.1.2: the single editor
// state object, owned by EditorLayer. Panels, commands and RPC handlers take an
// `EditorContext&` and never own editor state.
//
// M4.3 delivers the two fields the asset work needs, `ActiveProject` and
// `AssetManager`, plus `IsProjectOpen`. The scenes, the selection, the undo
// stack, the play state and the command registry arrive with the editor
// milestones; see the NOTE comments.

#pragma once

#include "AssetPipeline/EditorAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Clock.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Platform/FileWatcher.h"

#include <filesystem>
#include <memory>

namespace Basalt
{
	class GraphicsDevice;
	class ThreadPool;
} // namespace Basalt

namespace Basalt::Editor
{
	class EditorContext
	{
	public:
		// The context does not own the pool or the device; the application that
		// created them outlives it. `device` may be null under --null-gpu
		// (01-Architecture.md section 1.7).
		EditorContext(ThreadPool& pool, GraphicsDevice* device);
		~EditorContext();

		EditorContext(const EditorContext&) = delete;
		EditorContext& operator=(const EditorContext&) = delete;

		// Section 10.1.2's `ActiveProject` and `AssetManager`. EditorLayer's
		// project operations are the only writers.
		void SetActiveProject(Ref<Project> project, Scope<EditorAssetManager> assets);

		// Drops both: the asset manager first, then the project it reads from.
		void ClearActiveProject();

		// Section 4.7 step 1: starts the project's file watcher over its
		// `Assets/` directory with the section 3.8.5 poll and debounce. `clock`
		// drives both, and null means the process steady clock; a test drives the
		// debounce with the FakeClock of 13-Testing.md section 13.2.5. Calling
		// this twice without StopFileWatcher in between restarts the watcher.
		void StartFileWatcher(const IClock* clock = nullptr);
		void StopFileWatcher();

		// Null when no project is open or the watcher is not running.
		FileWatcher* GetFileWatcher() const { return m_FileWatcher.get(); }

		bool IsProjectOpen() const { return m_Project != nullptr; }

		// Null when no project is open.
		const Project* GetActiveProject() const { return m_Project.get(); }

		// Null when no project is open.
		EditorAssetManager* GetAssetManager() const { return m_Assets.get(); }

		GraphicsDevice* GetDevice() const { return m_Device; }
		ThreadPool& GetThreadPool() { return m_Pool; }

	private:
		ThreadPool& m_Pool;
		GraphicsDevice* m_Device;
		// NOTE (M9): EditScene, EditSceneHandle, EditScenePath, RuntimeScene,
		// State, PlayOptions, PendingStepFrames, EditorSelection, Undo, Camera,
		// Gizmo, Settings, Commands, Jobs and Dispatcher.
		Ref<Project> m_Project;
		Scope<EditorAssetManager> m_Assets;
		// Section 4.7: the watcher of the open project, owned here because its
		// life is the project's. StopFileWatcher joins its thread.
		Scope<FileWatcher> m_FileWatcher;
	};
} // namespace Basalt::Editor
