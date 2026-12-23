// The three things every case that runs a whole export needs, shared by the
// export pipeline's own cases and by the agent-workflow case that ends in one.
//
// 12-Export.md section 12.1.1's search looks for a `BasaltRuntime` beside the
// editor, which is why these link the executable the test binaries were built
// beside into a runtime directory rather than depending on a preset somebody
// built by hand.

#pragma once

#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Exporter.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>

namespace Basalt::Testing
{
	// A runtime directory holding the `BasaltRuntime` this build produced. A hard
	// link where the file system allows one, so a 70 MB Debug binary is not copied
	// for every run.
	inline bool StageRuntime(const std::filesystem::path& runtimeDirectory)
	{
#ifdef _WIN32
		const std::filesystem::path source = PlatformUtils::GetExecutableDirectory() / FileSystem::FromUtf8("BasaltRuntime.exe");
#else
		const std::filesystem::path source = PlatformUtils::GetExecutableDirectory() / FileSystem::FromUtf8("BasaltRuntime");
#endif

		std::filesystem::create_directories(runtimeDirectory);
		const std::filesystem::path target = runtimeDirectory / source.filename();
		std::error_code error;
		std::filesystem::create_hard_link(source, target, error);
		if (!error) return true;
		error.clear();
		std::filesystem::create_symlink(source, target, error);
		if (!error) return true;
		error.clear();
		std::filesystem::copy_file(source, target, std::filesystem::copy_options::skip_existing, error);
		return !error;
	}

	// Section 12.1.1's `runtime.json`: the version check reads this, and only the
	// engine version out of it.
	inline void WriteRuntimeManifest(const std::filesystem::path& runtimeDirectory)
	{
		std::ofstream manifest(runtimeDirectory / "runtime.json");
		manifest << std::format("{{ \"EngineVersion\": \"{}\", \"Platform\": \"{}\", \"Config\": \"Release\" }}\n", EngineVersionString,
			PlatformUtils::GetPlatformName());
	}

	// Runs one whole export and waits for it, which is what an editor's job does one
	// step per frame. The cook and the run of the packaged game take seconds, so
	// this polls rather than spins. The result is copied out: the Exporter dies when
	// this returns. Returns false with `failure` set when the pipeline refused to run.
	inline bool RunExport(Editor::EditorLayer& layer, const ExportOptions& options, ExportResult& result, std::string& failure)
	{
		Exporter exporter{ layer.GetContext(), layer };
		if (!exporter.StartBuild(options))
		{
			failure = exporter.GetBuildFailure()->Message;
			return false;
		}

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes{ 5 };
		while (exporter.IsBuilding() && std::chrono::steady_clock::now() < deadline)
		{
			exporter.TickBuild();
			std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
		}
		if (exporter.IsBuilding())
		{
			failure = "the export never finished";
			return false;
		}

		if (const Error* buildFailure = exporter.GetBuildFailure())
		{
			failure = buildFailure->Message;
			return false;
		}
		result = exporter.GetBuildResult();
		return true;
	}
} // namespace Basalt::Testing
