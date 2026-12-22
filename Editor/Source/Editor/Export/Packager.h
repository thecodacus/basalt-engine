#pragma once

// The package layouts of 12-Export.md section 12.3: step 8 of section 12.2's
// pipeline. The cooked inputs arrive as they are; this copies and names them.

#include "Basalt/Core/Result.h"

#include <filesystem>
#include <string>

namespace Basalt::Editor
{
	struct PackageLayout
	{
		// The §12.1.1 directory a prebuilt runtime was found in. Its executable is
		// the package's, and the loader libraries next to it come along.
		std::filesystem::path RuntimeDirectory;
		// The cooked outputs, written next to the executable.
		std::filesystem::path GamePak;
		std::filesystem::path EnginePak;
		std::filesystem::path GameManifest;
		// The square PNG section 12.3.4 resamples: the project's icon, or the
		// engine's default one.
		std::filesystem::path IconSourcePng;
		// Where the package folder itself is created, already named: the parent of
		// this directory must exist.
		std::filesystem::path PackagePath;

		std::string Name;
		std::string Company;
		std::string GameVersion;
		// `com.<Company>.<Name>`; only macOS names the bundle with it.
		std::string BundleIdentifier;
	};

	// Writes the layout of the host being exported on (§12.3.1 Windows, §12.3.2
	// macOS, §12.3.3 Linux). Fails without writing anything when a needed input is
	// missing, so a half-written package is never handed to the smoke test.
	[[nodiscard]] Result<void> WritePackageLayout(const PackageLayout& layout);

	// The three layouts on their own. `WritePackageLayout` picks one; a test on
	// another host calls the one it wants to check, with a runtime directory that
	// stands in for the real one.
	[[nodiscard]] Result<void> WriteWindowsLayout(const PackageLayout& layout);
	[[nodiscard]] Result<void> WriteMacOsLayout(const PackageLayout& layout);
	[[nodiscard]] Result<void> WriteLinuxLayout(const PackageLayout& layout);
} // namespace Basalt::Editor
