// 12-Export.md sections 12.3.2 and 12.3.3, checked on any host.
//
// The layouts are file trees, so they can be built and inspected wherever the
// engine builds -- a runtime directory stands in for the real one, with the
// files the section lists. Only the two things that need the platform itself are
// left to it: the resource patch of 12.3.1 and `codesign` of 12.3.2.
//
// What is checked is what a user or the system sees: the executable is runnable,
// the launcher says what it runs, the paks and the manifest are the cooked bytes,
// and the bundle's metadata parses and carries the project's own values.

#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Exporter.h"
#include "Editor/Export/Icons.h"
#include "Editor/Export/Packager.h"

#include <doctest.h>

#include <cstdint>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace Basalt;
using namespace Basalt::Editor;

namespace
{
	struct LayoutFixture
	{
		std::filesystem::path Root;
		std::filesystem::path RuntimeDirectory;
		PackageLayout Layout;

		explicit LayoutFixture(const std::filesystem::path& temp)
		{
			Root = temp / "package";
			RuntimeDirectory = Root / "runtime";
			std::filesystem::create_directories(RuntimeDirectory);

			// A stand-in runtime: bytes the test can compare against.
			Write(RuntimeDirectory / "BasaltRuntime", "the runtime binary");
			Write(RuntimeDirectory / "BasaltRuntime.exe", "the runtime binary");
			Write(RuntimeDirectory / "libvulkan.1.dylib", "the loader");
			Write(RuntimeDirectory / "libMoltenVK.dylib", "MoltenVK");
			std::ofstream icd(RuntimeDirectory / "MoltenVK_icd.json");
			icd << R"({ "file_format_version": "1.0.0", "ICD": { "library_path": "/some/where/libMoltenVK.dylib",
			      "api_version": "1.3.0" } })";

			Layout.RuntimeDirectory = RuntimeDirectory;
			Layout.EnginePak = Root / "Basalt.pak";
			Layout.GamePak = Root / "Tetris.pak";
			Layout.GameManifest = Root / "game.json";
			Layout.IconSourcePng = PlatformUtils::GetExecutableDirectory() / "Resources" / "Branding" / "DefaultIcon.png";
			Layout.Name = "Tetris";
			Layout.Company = "DefaultCompany";
			Layout.GameVersion = "1.0.0";
			Layout.BundleIdentifier = "com.defaultcompany.tetris";

			Write(Layout.EnginePak, "engine pak");
			Write(Layout.GamePak, "game pak");
			Write(Layout.GameManifest, "{ \"Name\": \"Tetris\" }");
		}

		static void Write(const std::filesystem::path& path, std::string_view text)
		{
			std::ofstream file(path, std::ios::binary);
			file.write(text.data(), static_cast<std::streamsize>(text.size()));
		}

		// Mode 0755: runnable by whoever runs the package.
		static bool IsExecutable(const std::filesystem::path& path)
		{
			std::error_code ignored;
			if (!std::filesystem::exists(path, ignored)) return false;
			const auto bits = std::filesystem::status(path, ignored).permissions();
			return (bits & std::filesystem::perms::owner_exec) == std::filesystem::perms::owner_exec &&
				(bits & std::filesystem::perms::others_exec) == std::filesystem::perms::others_exec;
		}
	};

	std::string ReadText(const std::filesystem::path& path)
	{
		const Result<std::string> text = FileSystem::ReadText(path);
		return text.IsOk() ? text.GetValue() : std::string{};
	}

	std::vector<uint8_t> ReadBytes(const std::filesystem::path& path)
	{
		const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
		return bytes.IsOk() ? bytes.GetValue() : std::vector<uint8_t>{};
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Export: the Linux layout launches the game from its own folder")
	{
		Basalt::Testing::TestEnvironment environment;
		LayoutFixture fixture{ environment.GetTempDirectory() };
		fixture.Layout.PackagePath = environment.GetTempDirectory() / "Build" / "Linux" / "Tetris";

		const Result<void> written = WriteLinuxLayout(fixture.Layout);
		const std::string failure = written.IsError() ? written.GetError().Message : std::string{};
		REQUIRE_MESSAGE(written.IsOk(), failure);

		const std::filesystem::path out = fixture.Layout.PackagePath;
		CHECK_MESSAGE(std::filesystem::exists(out / "Tetris"), "the executable is not next to the paks");
		CHECK_MESSAGE(std::filesystem::exists(out / "Tetris.sh"), "the launcher is missing");
		CHECK_MESSAGE(ReadText(out / "Tetris") == "the runtime binary", "the executable is not the runtime");
		CHECK_MESSAGE(
			ReadText(out / "Tetris.sh") == "#!/bin/sh\nHERE=\"$(cd \"$(dirname \"$0\")\" && pwd)\"\nexec \"$HERE/Tetris\" \"$@\"\n",
			"the launcher does not run the executable beside it");
		CHECK_MESSAGE(ReadText(out / "Basalt.pak") == "engine pak", "the engine pak is not the cooked one");
		CHECK_MESSAGE(ReadText(out / "Tetris.pak") == "game pak", "the game pak is not the cooked one");
		CHECK_MESSAGE(ReadText(out / "game.json") == "{ \"Name\": \"Tetris\" }", "the manifest is not the cooked one");
		uint32_t width = 0;
		uint32_t height = 0;
		const std::vector<uint8_t> icon = ReadBytes(out / "Tetris.png");
		CHECK_MESSAGE(!icon.empty(), "<Name>.png is missing");
		CHECK(ReadPngSize(icon, width, height));
		CHECK(width == 256);
		CHECK(height == 256);
		CHECK_MESSAGE(LayoutFixture::IsExecutable(out / "Tetris"), "the executable is not 0755");
		CHECK_MESSAGE(LayoutFixture::IsExecutable(out / "Tetris.sh"), "the launcher is not 0755");
	}

	TEST_CASE("Export: the macOS layout builds the bundle of section 12.3.2")
	{
		Basalt::Testing::TestEnvironment environment;
		LayoutFixture fixture{ environment.GetTempDirectory() };
		fixture.Layout.PackagePath = environment.GetTempDirectory() / "Build" / "macOS" / "Tetris.app";

		const Result<void> written = WriteMacOsLayout(fixture.Layout);
		const std::string failure = written.IsError() ? written.GetError().Message : std::string{};
		REQUIRE_MESSAGE(written.IsOk(), failure);

		const std::filesystem::path contents = fixture.Layout.PackagePath / "Contents";
		CHECK_MESSAGE(std::filesystem::exists(contents / "MacOS" / "Tetris"), "Contents/MacOS/<Name> is missing");
		CHECK_MESSAGE(std::filesystem::exists(contents / "Frameworks" / "libvulkan.1.dylib"), "the loader is not in the bundle");
		CHECK_MESSAGE(std::filesystem::exists(contents / "Frameworks" / "libMoltenVK.dylib"), "MoltenVK is not in the bundle");
		CHECK_MESSAGE(ReadText(contents / "Frameworks" / "libMoltenVK.dylib") == "MoltenVK", "MoltenVK is not the runtime's");

		// The ICD manifest keeps everything but the path it uses to name the loader.
		const Result<Json::Document> icd = Json::ParseFile(contents / "Resources" / "vulkan" / "icd.d" / "MoltenVK_icd.json");
		const std::string icdFailure = icd.IsError() ? icd.GetError().Message : std::string{};
		REQUIRE_MESSAGE(icd.IsOk(), icdFailure);
		const std::string libraryPath = icd.GetValue()["ICD"]["library_path"].get<std::string>();
		CHECK(libraryPath == "../../../Frameworks/libMoltenVK.dylib");
		CHECK(icd.GetValue()["ICD"]["api_version"].get<std::string>() == "1.3.0");

		const std::string plist = ReadText(contents / "Info.plist");
		CHECK_MESSAGE(!plist.empty(), "Info.plist is missing");
		CHECK(plist.find("<key>CFBundleIdentifier</key>") != std::string::npos);
		CHECK(plist.find("<string>com.defaultcompany.tetris</string>") != std::string::npos);
		CHECK(plist.find("<string>APPL</string>") != std::string::npos);
		CHECK(plist.find("<string>13.0</string>") != std::string::npos);
		CHECK(plist.find("<key>NSHighResolutionCapable</key>") != std::string::npos);
		CHECK(plist.find("<string>Copyright (C) ") != std::string::npos);

		// The icon is the `.icns` of 12.3.4, whole.
		const std::vector<uint8_t> icns = ReadBytes(contents / "Resources" / "AppIcon.icns");
		CHECK_MESSAGE(icns.size() >= 8, "AppIcon.icns is missing");
		if (icns.size() >= 8)
		{
			const std::string magic(icns.begin(), icns.begin() + 4);
			CHECK(magic == "icns");
			const uint32_t declared = (static_cast<uint32_t>(icns[4]) << 24) | (static_cast<uint32_t>(icns[5]) << 16) |
				(static_cast<uint32_t>(icns[6]) << 8) | static_cast<uint32_t>(icns[7]);
			CHECK(declared == static_cast<uint32_t>(icns.size()));
		}
		CHECK_MESSAGE(LayoutFixture::IsExecutable(contents / "MacOS" / "Tetris"), "the bundle's executable is not 0755");

		CHECK_MESSAGE(ReadText(contents / "Resources" / "Basalt.pak") == "engine pak", "the engine pak is not the cooked one");
		CHECK_MESSAGE(ReadText(contents / "Resources" / "game.json") == "{ \"Name\": \"Tetris\" }", "the manifest is not the cooked one");
	}

	TEST_CASE("Export: the exporter lays out the folder the game runs from")
	{
		Basalt::Testing::HeadlessEditorFixture fixture;
		Testing::EditorFixtureOptions options;
		options.Template = Testing::EditorTemplate::FeatureTest;
		fixture.Start(options);
		REQUIRE(fixture.IsRunning());
		Basalt::Testing::TestEnvironment environment;

		const std::filesystem::path output = fixture.GetProjectDirectory() / "LaidOut";
		std::filesystem::create_directories(output);
		// The cooked inputs are what `CookPaks` writes into this directory; the
		// layout copies bytes and makes none, so the test does not need a cook.
		LayoutFixture::Write(output / "FeatureTest.pak", "game pak");
		LayoutFixture::Write(output / "Basalt.pak", "engine pak");
		LayoutFixture::Write(output / "game.json", "{ \"Name\": \"FeatureTest\" }");

		const std::filesystem::path runtime = environment.GetTempDirectory() / "runtime";
		std::filesystem::create_directories(runtime);
		LayoutFixture::Write(runtime / "BasaltRuntime", "the runtime binary");
		LayoutFixture::Write(runtime / "runtime.json",
			std::format("{{ \"EngineVersion\": \"{}\", \"Platform\": \"Linux\", \"Config\": \"Release\" }}", EngineVersionString));

		Exporter exporter{ fixture.GetEditorLayer().GetContext(), fixture.GetEditorLayer() };
		const Result<std::filesystem::path> laid = exporter.LayoutPackage(output, runtime);
		const std::string failure = laid.IsOk() ? std::string{} : laid.GetError().Message;
		REQUIRE_MESSAGE(laid.IsOk(), failure);

		const std::filesystem::path package = output / "FeatureTest";
		CHECK(laid.GetValue() == package);
		CHECK_MESSAGE(std::filesystem::exists(package / "FeatureTest"), "the executable is not in the package");
		CHECK_MESSAGE(ReadText(package / "game.json") == "{ \"Name\": \"FeatureTest\" }", "the manifest is not the cooked one");
		uint32_t width = 0;
		uint32_t height = 0;
		CHECK_MESSAGE(ReadPngSize(ReadBytes(package / "FeatureTest.png"), width, height), "the default icon was not written");
		CHECK(width == 256);

		// A runtime of another version would run a pak this editor cannot write.
		LayoutFixture::Write(runtime / "runtime.json", "{ \"EngineVersion\": \"99.0.0\" }");
		Exporter again{ fixture.GetEditorLayer().GetContext(), fixture.GetEditorLayer() };
		const Result<std::filesystem::path> mismatched = again.LayoutPackage(output, runtime);
		CHECK(mismatched.IsError());
		CHECK(mismatched.GetError().Code == ErrorCode::VersionUnsupported);
	}

	TEST_CASE("Export: a bundle name Apple and XML both complain about is written correctly")
	{
		Basalt::Testing::TestEnvironment environment;
		LayoutFixture fixture{ environment.GetTempDirectory() };
		fixture.Layout.Name = "Roll & Roll Deluxe Edition";
		fixture.Layout.GameVersion = "2.14.0";
		fixture.Layout.PackagePath = environment.GetTempDirectory() / "Build" / "macOS" / "Roll & Roll Deluxe Edition.app";

		const Result<void> written = WriteMacOsLayout(fixture.Layout);
		const std::string failure = written.IsError() ? written.GetError().Message : std::string{};
		REQUIRE_MESSAGE(written.IsOk(), failure);

		const std::filesystem::path contents = fixture.Layout.PackagePath / "Contents";
		const std::string plist = ReadText(contents / "Info.plist");
		// `CFBundleName` is cut to 15 characters as Apple recommends; the display
		// name keeps all of it, and neither may contain a raw `&`.
		CHECK(plist.find("<string>Roll &amp; Roll Del</string>") != std::string::npos);
		CHECK(plist.find("<string>Roll &amp; Roll Deluxe Edition</string>") != std::string::npos);
		CHECK(plist.find("<string>2.14.0</string>") != std::string::npos);
		CHECK(plist.find("<string>Roll & Roll Deluxe Edition</string>") == std::string::npos);
		// The executable keeps the whole name: it is a filename, not a label.
		CHECK_MESSAGE(std::filesystem::exists(contents / "MacOS" / "Roll & Roll Deluxe Edition"), "the executable is misnamed");
	}
}
