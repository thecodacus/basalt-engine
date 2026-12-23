#include "ImGuiErrorRouting.h"

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"

#include <imgui.h>
#include <imgui_internal.h>

namespace Basalt::Editor
{
	void ForwardImGuiError(ImGuiContext*, void*, const char* message)
	{
		BS_CORE_ERROR_TAG("ImGui", "{}", message);
	}

	void InstallImGuiErrorRouting()
	{
		ImGuiContext* context = ImGui::GetCurrentContext();
		if (context == nullptr) return;

		context->ErrorCallback = &ForwardImGuiError;
		context->ErrorCallbackUserData = nullptr;

#if BS_DEBUG
		// Section 20.13.3's second half: a recoverable error is a bug in the frame that
		// produced it, and a debug build says so where the bug is rather than in a log
		// nobody has open. Release keeps recovering quietly -- a shipped editor draws a
		// slightly wrong panel instead of closing.
		ImGui::GetIO().ConfigErrorRecoveryEnableAssert = true;
#endif
	}
} // namespace Basalt::Editor
