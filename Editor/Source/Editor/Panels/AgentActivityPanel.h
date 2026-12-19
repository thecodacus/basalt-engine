// The Agent Activity panel, docs/design/10-Editor.md section 10.3.9: what the
// dispatcher has been asked to do, by whom, and how it answered.
//
// It reads `AgentActivityLog`, which the dispatcher fills; the panel owns no
// state of its own beyond which row is selected and whether the table was
// scrolled to the end. The Pause toggle is the dispatcher's own flag
// (11-AgentControl.md section 11.2.4): while it is set the queue keeps filling
// and no request starts, so the client waits against its own deadline.

#pragma once

#include "../Rpc/AgentActivityLog.h"
#include "EditorPanel.h"

#include <string>

namespace Basalt::Editor
{
	class EditorLayer;

	// Section 10.3: the panel starts closed, like the console's siblings.
	class AgentActivityPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Agent Activity"; }
		[[nodiscard]] bool IsOpenByDefault() const override { return false; }

		void OnImGuiRender(EditorContext& context) override;

	private:
		// Section 10.3.9's header: the endpoint, the clients seen in the last ten
		// seconds, the pause toggle and Clear.
		void DrawHeader(EditorLayer* layer);

		// Section 10.3.9's detail pane for the selected row.
		void DrawDetail(const AgentActivityEntry& row) const;

		// The selected row, by the log's sequence so a cleared table simply deselects,
		// and the text the pane shows, which is rebuilt every frame from the row.
		uint64_t m_SelectedSequence = 0;
		std::string m_DetailText;
	};
} // namespace Basalt::Editor
