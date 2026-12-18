#include "EditorLayer.h"

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Platform/FileWatcher.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "EditorContext.h"
#include "ImGui/ImGuiLayer.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/HierarchyPanel.h"
#include "Panels/InspectorPanel.h"
#include "Panels/ViewportPanel.h"
#include "Project/Project.h"

#include <imgui.h>

namespace Basalt::Editor
{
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

		// NOTE (M9): open and import the startup scene.
		Scope<EditorAssetManager> assets = CreateScope<EditorAssetManager>();
		BS_RETURN_IF_ERROR(assets->Initialize(*opened.GetValue(), m_Pool, m_Device));
		m_Context->SetActiveProject(std::move(opened).GetValue(), std::move(assets));

		// A first scan imports whatever is already on disk.
		m_Context->GetAssetManager()->Refresh();

		// Section 4.7 step 1: from here on, the file watcher feeds the manager's
		// hot reload. It starts after the first scan so the scan, not the watcher,
		// registers what is already on disk.
		m_Context->StartFileWatcher(m_FileClock);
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
		m_Context = std::make_unique<EditorContext>(m_Pool, m_Device, m_ImGuiLayer, m_FileSystem);

		// Section 10.3's panels, in creation order. The Scene Hierarchy is the first
		// one; the Inspector, the Content Browser, the Console and the rest follow
		// with the milestones that own them.
		m_Panels.push_back(std::make_unique<HierarchyPanel>());
		m_Panels.push_back(std::make_unique<InspectorPanel>());
		m_Panels.push_back(std::make_unique<ContentBrowserPanel>());
		m_Panels.push_back(std::make_unique<ViewportPanel>());

		// Section 10.1.1 step 7: the views render inside the GPU frame the ImGui layer
		// owns. The layer opens it, so a panel cannot: BeginFrame acquires a swapchain
		// image and two per frame would acquire two.
		if (m_ImGuiLayer != nullptr)
		{
			ViewportPanel* viewport = static_cast<ViewportPanel*>(m_Panels.back().get());
			m_ImGuiLayer->SetFrameRenderCallback([this, viewport] { viewport->RenderView(*m_Context); });
		}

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
		UpdateAssetImports();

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
		// Section 10.3: every open panel draws in creation order, inside the frame the
		// ImGui layer opened. The panels read the context and own no state of their
		// own.
		for (const std::unique_ptr<EditorPanel>& panel : m_Panels)
		{
			if (panel != nullptr && panel->IsOpen) panel->OnImGuiRender(*m_Context);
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
		if (event.GetEventType() == EventType::KeyPressed)
		{
			// Section 10.4.1's undo and redo. The text a field is being typed into owns
			// Ctrl+Z while it has focus, so the shortcut is skipped while a text field
			// is active.
			const auto& pressed = static_cast<const KeyPressedEvent&>(event);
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
			}
		}
		// NOTE (M9): input actions and the scene view's key bindings.
	}
} // namespace Basalt::Editor
