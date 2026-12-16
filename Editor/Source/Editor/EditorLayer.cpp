#include "EditorLayer.h"

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "EditorContext.h"
#include "Project/Project.h"

namespace Basalt::Editor
{
	EditorLayer::EditorLayer(ThreadPool& pool, GraphicsDevice* device) : Layer("Editor"), m_Pool(pool), m_Device(device)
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

		// NOTE (M9): open and import the startup scene.
		Scope<EditorAssetManager> assets = CreateScope<EditorAssetManager>();
		BS_RETURN_IF_ERROR(assets->Initialize(*opened.GetValue(), m_Pool, m_Device));
		m_Context->SetActiveProject(std::move(opened).GetValue(), std::move(assets));

		// A first scan imports whatever is already on disk.
		m_Context->GetAssetManager()->Refresh();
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
		// NOTE (M9): refuses to close while playing, and asks about unsaved
		// scenes when `force` is not set.
		if (m_Context != nullptr) m_Context->ClearActiveProject();
		return {};
	}

	void EditorLayer::RequestQuit(bool /*force*/)
	{
		// Section 10.1.1 step 8: the exit happens at the end of the frame, and
		// the shutdown order runs from this layer's destruction.
		Application::Get().Close();
	}

	EditorContext& EditorLayer::GetContext()
	{
		BS_CORE_ASSERT(m_Context != nullptr, "The editor context does not exist yet");
		return *m_Context;
	}

	void EditorLayer::OnAttach()
	{
		// Section 10.1.1 steps 1-2.
		BS_CORE_ASSERT(m_Context == nullptr, "The editor context was created twice");
		m_Context = std::make_unique<EditorContext>(m_Pool, m_Device);
		// NOTE (M10): parse the command line (section 10.4), start the RPC
		// server and the jobs.
	}

	void EditorLayer::OnDetach()
	{
		// The shutdown order of section 10.1.1.
		// NOTE (M9): steps 1-2, stop play, write the editor state and delete the
		// session files.
		// NOTE (M10): stop and join the RPC thread (step 4).
		// NOTE (M4.4): step 3, wait for the importer jobs.
		if (m_Context != nullptr) m_Context->ClearActiveProject();
		m_Context.reset();
	}

	void EditorLayer::OnUpdate(Timestep /*ts*/)
	{
		// Section 4.3.1: the asset imports advance once per frame, on the main
		// thread, between the update and the render of section 10.1.1. The rest
		// of that frame order lives here once the play session, the RPC commands
		// and the panels exist.
		if (m_Context->GetAssetManager() != nullptr)
		{
			m_Context->GetAssetManager()->UpdateImports();
		}
	}

	void EditorLayer::OnImGuiRender()
	{
	}

	void EditorLayer::OnEvent(Event& /*event*/)
	{
		// NOTE (M9): input actions and the scene view's key bindings.
	}
} // namespace Basalt::Editor
