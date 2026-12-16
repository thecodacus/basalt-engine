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

namespace Basalt
{
	class GraphicsDevice;
	class ThreadPool;
} // namespace Basalt

namespace Basalt::Editor
{
	class EditorLayer;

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

	private:
		// Non-owning: the layer stack owns the layer, and ~Application pops it.
		// This pointer exists so the destructor can pop the layer before the
		// device and the pool it borrowed go away.
		EditorLayer* m_EditorLayer = nullptr;
		Scope<GraphicsDevice> m_Device;
		std::unique_ptr<ThreadPool> m_Pool;
	};
} // namespace Basalt::Editor
