// The fatal-startup dialogs of docs/design/12-Export.md section 12.5.2, the
// platform halves of 14-CodeStyle.md section 14.5.

#include "Basalt/Platform/NativeDialog.h"

#include "Basalt/Core/Log.h"

#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <string_view>
#endif

#if defined(__APPLE__)
namespace Basalt::PlatformMac
{
	// The Objective-C++ implementation, Platform/MacDialogs.mm.
	void ShowAlert(const std::string& title, const std::string& message);
} // namespace Basalt::PlatformMac
#endif

namespace Basalt::Platform
{
	namespace
	{
#if defined(_WIN32)
		// UTF-8 to UTF-16 without the CRT's lossy conversion: a player's error
		// text may carry the accent in the game's name.
		std::wstring ToWide(const std::string& text)
		{
			if (text.empty()) return {};
			const int needed = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
			if (needed <= 0) return std::wstring(text.begin(), text.end());
			std::wstring wide(static_cast<size_t>(needed), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), needed);
			return wide;
		}
#endif

// The two shell helpers below exist only for the Linux branch of ShowFatalError,
// and an unused static function is an error under -Werror on the operating
// systems that do not take that branch.
#if !defined(_WIN32) && !defined(__APPLE__)
		// One shell-escaped argument: the message is engine text, but a path in it
		// can carry a quote and `std::system` runs through a shell.
		std::string QuotePosix(std::string_view argument)
		{
			std::string quoted = "'";
			for (const char character : argument)
			{
				if (character == '\'')
					quoted += "'\\''";
				else
					quoted.push_back(character);
			}
			quoted += "'";
			return quoted;
		}

		// True when `program` is on PATH.
		bool IsOnPath(std::string_view program)
		{
			const char* pathVariable = std::getenv("PATH");
			if (pathVariable == nullptr) return false;
			std::string_view directories{ pathVariable };
			while (!directories.empty())
			{
				const size_t separator = directories.find(':');
				const std::string_view directory = directories.substr(0, separator);
				directories = separator == std::string_view::npos ? std::string_view{} : directories.substr(separator + 1);
				if (directory.empty()) continue;
				const std::string candidate = std::string(directory) + "/" + std::string(program);
				if (std::system((std::string("test -x ") + QuotePosix(candidate)).c_str()) == 0) return true;
			}
			return false;
		}
#endif

		void WriteToStderr(const std::string& title, const std::string& message)
		{
			std::fprintf(stderr, "%s\n%s\n", title.c_str(), message.c_str());
			std::fflush(stderr);
		}
	} // namespace

	void ShowFatalError(const std::string& title, const std::string& message, bool quiet)
	{
		if (quiet)
		{
			WriteToStderr(title, message);
			return;
		}

#if defined(_WIN32)
		const std::wstring wideTitle = ToWide(title);
		const std::wstring wideMessage = ToWide(message);
		MessageBoxW(nullptr, wideMessage.c_str(), wideTitle.c_str(), MB_OK | MB_ICONERROR);
#elif defined(__APPLE__)
		PlatformMac::ShowAlert(title, message);
#else
		// 12-Export.md section 12.5.2: zenity first, then kdialog, then stderr.
		const std::string zenity = "zenity --error --title=" + QuotePosix(title) + " --text=" + QuotePosix(message) + " >/dev/null 2>&1";
		if (IsOnPath("zenity") && std::system(zenity.c_str()) == 0) return;

		const std::string kdialog = "kdialog --error " + QuotePosix(message) + " --title " + QuotePosix(title) + " >/dev/null 2>&1";
		if (IsOnPath("kdialog") && std::system(kdialog.c_str()) == 0) return;

		WriteToStderr(title, message);
#endif
	}

	std::string FatalDialogMessage(FatalDialog dialog, std::string_view details, std::string_view logPath, std::string_view file)
	{
		switch (dialog)
		{
			case FatalDialog::GameManifest:
				return std::format(
					"The game's configuration file (game.json) is missing or damaged.\n\nPlease reinstall the game.\n\nDetails: {}",
					details);
			case FatalDialog::GameData:
				return std::format("The game data file '{}' is missing or damaged.\n\nPlease reinstall the game.\n\nDetails: {}\nLog: {}",
					file, details, logPath);
			case FatalDialog::GraphicsDevice:
				return std::format(
					"No compatible graphics device was found.\n\nThis game needs a GPU that supports Vulkan 1.3 and an up-to-date "
					"graphics driver.\n\nDetails: {}\nLog: {}",
					details, logPath);
			case FatalDialog::StartupScene:
				return std::format("The game failed to load its first scene.\n\nDetails: {}\nLog: {}", details, logPath);
			default:
				return std::format("The game failed to start.\n\nDetails: {}", details);
		}
	}

	void ShowStartupFailure(const std::string& productName, const std::string& message, bool quiet)
	{
		ShowFatalError(productName + " cannot start", message, quiet);
	}
} // namespace Basalt::Platform
