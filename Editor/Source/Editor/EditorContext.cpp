#include "EditorContext.h"

#include "Basalt/Renderer/GraphicsDevice.h"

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
		m_Assets.reset();
		m_Project.reset();
	}
} // namespace Basalt::Editor
