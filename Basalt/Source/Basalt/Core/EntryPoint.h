// The executable entry point, docs/design/03-CoreSystems.md section 3.5.1.
//
// The factory CreateApplication is implemented by the executable
// (RuntimeApp.cpp today); when startup must abort (usage error, fatal
// startup error) it prints to stderr, sets outExitCode and returns nullptr.
//
// NOTE: the body of main() lives here as an inline function so the
// definition stays header-only and ODR-safe; the executable's entry .cpp
// defines the one-line main() that calls it (misc-definitions-in-headers
// forbids non-inline definitions in headers, 14 section 14.4).

#pragma once

#include "Basalt/Core/Application.h"

namespace Basalt
{
	Scope<Application> CreateApplication(int argc, char** argv, int32_t& outExitCode);

	// The body of main(): 1. calls CreateApplication; if that returns
	// nullptr, returns outExitCode; 2. runs the application; 3. reads the
	// exit code; 4. destroys the application so the shutdown order of
	// 01-Architecture.md section 1.6.2 runs before main returns; 5. returns
	// the exit code (03 section 3.5.1).
	inline int RunMain(int argc, char** argv)
	{
		int32_t exitCode = 0;
		Scope<Application> application = CreateApplication(argc, argv, exitCode);
		if (application == nullptr) return exitCode;

		application->Run();

		exitCode = application->GetExitCode();
		application.reset();
		return exitCode;
	}
}
