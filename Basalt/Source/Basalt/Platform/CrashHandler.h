// CrashHandler, docs/design/03-CoreSystems.md section 3.3.2.
//
// Installs the process-wide crash handlers right after Log::Init; a crash
// writes crash-<yyyyMMdd-HHmmss>.txt into the crash directory (the
// directory of the log file) with the signal or exception, the fault
// address and a stack trace, then restores the default handlers and
// re-raises so the process exits with the platform's crash status.

#pragma once

#include <filesystem>

namespace Basalt
{
	// All static, main thread only (03 section 3.3.2).
	class CrashHandler
	{
	public:
		// Installs the handlers; calling it twice asserts.
		static void Install(const std::filesystem::path& crashDirectory);

		// Restores the previous handlers (shutdown step in 01 section
		// 1.6.2); idempotent.
		static void Uninstall();
	};
}
