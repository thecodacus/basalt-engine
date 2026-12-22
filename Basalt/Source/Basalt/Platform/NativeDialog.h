// The fatal-startup dialogs of Docs/design/12-Export.md section 12.5.2
// (D10 to D13), and the message box the crash handler shows for D3.
//
// A packaged game has no console a player will ever open, so the one message
// that matters at start-up has to reach the screen some other way. In
// --headless or --smoke-test mode there is nobody to talk to and the same text
// goes to stderr instead.

#pragma once

#include <string>
#include <string_view>

namespace Basalt::Platform
{
	// The four fatal start-up failures of 12-Export.md section 12.5.2. The texts
	// live here rather than at the call sites so the game and the editor cannot
	// word the same failure differently.
	enum class FatalDialog
	{
		// D10: game.json is missing or damaged.
		GameManifest,
		// D11: a pak is missing or damaged.
		GameData,
		// D12: no compatible graphics device.
		GraphicsDevice,
		// D13: the first scene failed to load.
		StartupScene,
	};

	// The text of `dialog`: `details` is the engine's own message, `logPath` where
	// the log is (D11 to D13) and `file` the pak D11 names. The game's name is in
	// the title, which ShowStartupFailure builds.
	[[nodiscard]] std::string FatalDialogMessage(
		FatalDialog dialog, std::string_view details, std::string_view logPath = {}, std::string_view file = {});

	// Shows `message` under the title `title`. `quiet` is true with no window and
	// no console (headless, smoke test): the text is written to stderr only.
	//
	// Never throws and never blocks forever: the platforms' own dialog is modal
	// and the caller is on its way out with exit code 3 either way.
	void ShowFatalError(const std::string& title, const std::string& message, bool quiet);

	// The dialog of 12-Export.md section 12.5.2 D10 to D13: the title is
	// "<Name> cannot start" and the message ends with the details.
	void ShowStartupFailure(const std::string& productName, const std::string& message, bool quiet);
} // namespace Basalt::Platform
