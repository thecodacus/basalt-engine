// EditorPanel, docs/design/10-Editor.md section 10.3: the base class of every
// panel. EditorLayer owns them in a list in creation order and draws them in that
// order; a panel never owns editor state, it reads and writes the EditorContext it
// is handed.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Events/Event.h"

namespace Basalt::Editor
{
	class EditorContext;
	class EditorLayer;

	class EditorPanel
	{
	public:
		virtual ~EditorPanel() = default;

		// The layer that owns this panel, and the operations of 10-Editor.md section
		// 10.1.2 a panel cannot reach through the context -- opening a scene, the play
		// transport. EditorLayer sets it when it creates the panel and it is never null
		// while the panel draws; the panel does not own it.
		EditorLayer* Layer = nullptr;

		// Unique; also the ImGui window name and the View menu label.
		[[nodiscard]] virtual const char* GetName() const = 0;

		// Draws the panel's window. Called once per frame in windowed mode when
		// IsOpen is set.
		virtual void OnImGuiRender(EditorContext& context) = 0;

		// Engine events (03-CoreSystems.md section 3.5), forwarded by
		// EditorLayer::OnEvent.
		virtual void OnEvent(EditorContext& context, Event& event)
		{
			(void)context;
			(void)event;
		}

		// Whether the editor opens with this panel showing. Section 10.3 keeps five
		// panels closed by default; the layer applies this once, when it creates the
		// panel, and View > Reset Layout applies it again.
		[[nodiscard]] virtual bool IsOpenByDefault() const { return true; }

		// Toggled from the View menu; persisted in EditorState.json (section 10.7.2,
		// M9.8).
		bool IsOpen = true;
	};
} // namespace Basalt::Editor
