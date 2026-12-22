// EditorApplication, docs/design/10-Editor.md sections 10.1.1 and 10.1.2: the
// `Application` the editor runs on. It owns the window (through Application),
// the graphics device and the asset pipeline's worker pool, and pushes the
// EditorLayer that owns the editor state.
//
// The tests drive it through HeadlessEditorFixture
// (13-Testing.md section 13.2.3).

#pragma once

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

#include <memory>

namespace Basalt
{
	class GraphicsDevice;
	class ThreadPool;
	class VirtualFileSystem;
} // namespace Basalt

namespace Basalt::Editor
{
	class EditorLayer;
	class ImGuiLayer;

	/// The editor's Application: the layers, the graphics device and the
	/// worker pool the editor uses.
	class EditorApplication : public Application
	{
	public:
		explicit EditorApplication(const ApplicationSpecification& specification);
		~EditorApplication() override;

		/// The editor layer, which owns the editor state and its operations.
		[[nodiscard]] EditorLayer& GetEditorLayer();

		bool IsProjectOpen();

	protected:
		// The game view is the game's input viewport while it plays
		// (10-Editor.md section 10.3.2): the image rectangle of section 10.3.1 in
		// framebuffer pixels, and focus only while the pointer is over that window.
		// Everything else -- a script field, the console, a panel -- belongs to the
		// editor, and a key typed there must not move the player.
		void ConfigureInputViewport(glm::vec2& origin, glm::vec2& size, bool& gameHasFocus) override;

	private:
		// Non-owning: the layer stack owns the layer, and ~Application pops it.
		// This pointer exists so the destructor can pop the layer before the
		// device and the pool it borrowed go away.
		EditorLayer* m_EditorLayer = nullptr;
		// Non-owning, and null in headless mode. Popped in the destructor like the
		// editor layer, so its OnDetach runs while the device still lives.
		ImGuiLayer* m_ImGuiLayer = nullptr;
		// Declared before the device: the shaders and the fonts are read through it,
		// and it has to outlive both the layers and the device that loads them.
		VirtualFileSystem m_FileSystem;
		Scope<GraphicsDevice> m_Device;
		std::unique_ptr<ThreadPool> m_Pool;
	};
} // namespace Basalt::Editor
