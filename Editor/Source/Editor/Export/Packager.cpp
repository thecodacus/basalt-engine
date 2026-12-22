#include "Editor/Export/Packager.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/Export/Icons.h"

#include <chrono>
#include <cstdlib>
#include <format>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace Basalt::Editor
{
	namespace
	{
		Result<void> CopyFile(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& what)
		{
			std::error_code ignored;
			if (!std::filesystem::exists(from, ignored))
				return Result<void>(MakeError(ErrorCode::NotFound, "{} '{}' does not exist", what, FileSystem::ToUtf8(from)));
			std::filesystem::create_directories(to.parent_path(), ignored);
			std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ignored);
			if (ignored)
				return Result<void>(MakeError(ErrorCode::IoError, "{} '{}' could not be copied to '{}': {}", what, FileSystem::ToUtf8(from),
					FileSystem::ToUtf8(to), ignored.message()));
			return {};
		}

		// The executables and the launchers are run, everything else is data.
		Result<void> CopyExecutable(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& what)
		{
			const Result<void> copied = CopyFile(from, to, what);
			if (copied.IsError()) return copied;
			std::error_code ignored;
			std::filesystem::permissions(to,
				std::filesystem::perms::owner_all | std::filesystem::perms::group_read | std::filesystem::perms::group_exec |
					std::filesystem::perms::others_read | std::filesystem::perms::others_exec,
				std::filesystem::perm_options::replace, ignored);
			return {};
		}

		Result<void> WriteBytes(const std::filesystem::path& path, const std::vector<uint8_t>& data)
		{
			const Result<void> written = FileSystem::WriteBytes(path, data);
			if (written.IsError())
				return Result<void>(MakeError(
					written.GetError().Code, "'{}' could not be written: {}", FileSystem::ToUtf8(path), written.GetError().Message));
			return {};
		}

		// `Json::WriteFile` writes into a directory that already exists.
		Result<void> WriteJson(const std::filesystem::path& path, const Json::Document& document)
		{
			std::error_code ignored;
			std::filesystem::create_directories(path.parent_path(), ignored);
			const Result<void> written = Json::WriteFile(path, document);
			if (written.IsError())
				return Result<void>(MakeError(
					written.GetError().Code, "'{}' could not be written: {}", FileSystem::ToUtf8(path), written.GetError().Message));
			return {};
		}

		Result<void> WriteText(const std::filesystem::path& path, const std::string& text)
		{
			const Result<void> written = FileSystem::WriteText(path, text);
			if (written.IsError())
				return Result<void>(MakeError(
					written.GetError().Code, "'{}' could not be written: {}", FileSystem::ToUtf8(path), written.GetError().Message));
			return {};
		}

		// The characters a plist value may not contain as is.
		std::string EscapeXml(const std::string& text)
		{
			static const std::pair<char, std::string_view> Entities[] = {
				{ '&',  "&amp;"  },
                { '<',  "&lt;"   },
                { '>',  "&gt;"   },
                { '"',  "&quot;" },
                { '\'', "&apos;" }
			};
			std::string escaped;
			escaped.reserve(text.size());
			for (const char character : text)
			{
				bool wrote = false;
				for (const auto& [entity, replacement] : Entities)
				{
					if (character != entity) continue;
					escaped += replacement;
					wrote = true;
					break;
				}
				if (!wrote) escaped += character;
			}
			return escaped;
		}

		std::string Truncate(const std::string& text, std::size_t characters)
		{
			return text.size() > characters ? text.substr(0, characters) : text;
		}

		// Section 12.3.2's `Info.plist`. The keys and their order are the section's;
		// only the values come from the project.
		std::string InfoPlist(const PackageLayout& layout)
		{
			const int year = static_cast<int>(
				std::chrono::year_month_day{ std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()) }.year());
			const std::string copyright = "Copyright (C) " + std::to_string(year) + " " + layout.Company;
			return std::format(
				R"plist(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key>             <string>en</string>
	<key>CFBundleExecutable</key>                    <string>{0}</string>
	<key>CFBundleIconFile</key>                      <string>AppIcon</string>
	<key>CFBundleIdentifier</key>                    <string>{1}</string>
	<key>CFBundleInfoDictionaryVersion</key>         <string>6.0</string>
	<key>CFBundleName</key>                          <string>{2}</string>
	<key>CFBundleDisplayName</key>                   <string>{3}</string>
	<key>CFBundlePackageType</key>                   <string>APPL</string>
	<key>CFBundleShortVersionString</key>            <string>{4}</string>
	<key>CFBundleVersion</key>                       <string>{4}</string>
	<key>LSMinimumSystemVersion</key>                <string>13.0</string>
	<key>LSApplicationCategoryType</key>             <string>public.app-category.games</string>
	<key>NSHighResolutionCapable</key>               <true/>
	<key>NSSupportsAutomaticGraphicsSwitching</key>  <true/>
	<key>NSHumanReadableCopyright</key>              <string>{5}</string>
</dict>
</plist>
)plist",
				EscapeXml(layout.Name), EscapeXml(layout.BundleIdentifier), EscapeXml(Truncate(layout.Name, 15)), EscapeXml(layout.Name),
				EscapeXml(layout.GameVersion), EscapeXml(copyright));
		}

		// The two paks and the manifest are named the same in all three layouts.
		Result<void> CopyPayload(const PackageLayout& layout, const std::filesystem::path& into)
		{
			const std::pair<std::filesystem::path, std::string> files[] = {
				{ layout.EnginePak,    "Basalt.pak"         },
                { layout.GamePak,      layout.Name + ".pak" },
                { layout.GameManifest, "game.json"          }
			};
			for (const auto& [source, name] : files)
			{
				if (const Result<void> copied = CopyFile(source, into / name, "A package"); copied.IsError()) return copied;
			}
			return {};
		}

#if defined(__APPLE__)
		// Only the ad-hoc `codesign` runs a command, and only on macOS.
		std::string ShellQuote(const std::string& text)
		{
			std::string quoted = "'";
			for (const char character : text)
			{
				if (character == '\'')
					quoted += "'\\''";
				else
					quoted += character;
			}
			return quoted + "'";
		}
#endif
	} // namespace

	Result<void> WritePackageLayout(const PackageLayout& layout)
	{
#if defined(_WIN32)
		return WriteWindowsLayout(layout);
#elif defined(__APPLE__)
		return WriteMacOsLayout(layout);
#else
		return WriteLinuxLayout(layout);
#endif
	}

	Result<void> WriteWindowsLayout(const PackageLayout& layout)
	{
		// The runtime is generic; the package's executable is named after the game.
		if (const Result<void> copied =
				CopyExecutable(layout.RuntimeDirectory / "BasaltRuntime.exe", layout.PackagePath / (layout.Name + ".exe"), "The runtime");
			copied.IsError())
			return copied;
		// Section 12.3.1's DLLs; a runtime directory that has them has already been
		// collected for this platform.
		for (const char* name : { "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll" })
		{
			const std::filesystem::path source = layout.RuntimeDirectory / name;
			std::error_code ignored;
			if (!std::filesystem::exists(source, ignored)) continue;
			if (const Result<void> copied = CopyFile(source, layout.PackagePath / name, "The runtime's"); copied.IsError()) return copied;
		}
		// The executable's icon and version resource are patched in place; that part
		// is Windows-only and is not written yet, so a Windows package keeps the
		// engine's own icon for now.
		return CopyPayload(layout, layout.PackagePath);
	}

	Result<void> WriteMacOsLayout(const PackageLayout& layout)
	{
		const std::filesystem::path contents = layout.PackagePath / "Contents";
		if (const Result<void> copied =
				CopyExecutable(layout.RuntimeDirectory / "BasaltRuntime", contents / "MacOS" / layout.Name, "The runtime");
			copied.IsError())
			return copied;
		// Section 12.3.2: the loader ships inside the bundle and is loaded from there.
		for (const char* name : { "libvulkan.1.dylib", "libMoltenVK.dylib" })
		{
			if (const Result<void> copied = CopyFile(layout.RuntimeDirectory / name, contents / "Frameworks" / name, "The Vulkan loader");
				copied.IsError())
				return copied;
		}
		// The ICD manifest names the loader, so it is rewritten rather than copied.
		const Result<Json::Document> icd = Json::ParseFile(layout.RuntimeDirectory / "MoltenVK_icd.json");
		if (icd.IsError()) return Result<void>(icd.GetError());
		Json::Document icdDocument = icd.GetValue();
		icdDocument["ICD"]["library_path"] = "../../../Frameworks/libMoltenVK.dylib";
		if (const Result<void> written = WriteJson(contents / "Resources" / "vulkan" / "icd.d" / "MoltenVK_icd.json", icdDocument);
			written.IsError())
			return written;
		if (const Result<void> written = WriteText(contents / "Info.plist", InfoPlist(layout)); written.IsError()) return written;
		const Result<IconSet> icons = BuildIconSet(layout.IconSourcePng);
		if (icons.IsError()) return Result<void>(icons.GetError());
		if (const Result<void> written = WriteBytes(contents / "Resources" / "AppIcon.icns", icons.GetValue().Icns); written.IsError())
			return written;
		if (const Result<void> copied = CopyPayload(layout, contents / "Resources"); copied.IsError()) return copied;
#if defined(__APPLE__)
		// Section 12.3.2: the ad-hoc signature is what lets the bundle run at all on
		// Apple Silicon, so a failing `codesign` fails the export.
		const std::filesystem::path stderrFile = std::filesystem::temp_directory_path() /
			("basalt-codesign-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".log");
		const std::string command = "codesign --force --deep --sign - " + ShellQuote(FileSystem::ToUtf8(layout.PackagePath)) + " 2> " +
			ShellQuote(FileSystem::ToUtf8(stderrFile));
		const int exitCode = std::system(command.c_str());
		std::string detail;
		if (const Result<std::string> log = FileSystem::ReadText(stderrFile); log.IsOk()) detail = log.GetValue();
		std::error_code ignored;
		std::filesystem::remove(stderrFile, ignored);
		if (exitCode != 0) return Result<void>(MakeError(ErrorCode::IoError, "codesign failed: {}", detail));
#endif
		return {};
	}

	Result<void> WriteLinuxLayout(const PackageLayout& layout)
	{
		if (const Result<void> copied =
				CopyExecutable(layout.RuntimeDirectory / "BasaltRuntime", layout.PackagePath / layout.Name, "The runtime");
			copied.IsError())
			return copied;
		// Section 12.3.3: the launcher only runs the executable next to it, so the
		// folder can be moved and double-clicked.
		// A custom delimiter: the script's own `"$0")"` would close a plain `R"(...)"`.
		const std::string script = std::format(
			R"sh(#!/bin/sh
HERE="$(cd "$(dirname "$0")" && pwd)"
exec "$HERE/{0}" "$@"
)sh",
			layout.Name);
		if (const Result<void> written = WriteText(layout.PackagePath / (layout.Name + ".sh"), script); written.IsError()) return written;
		std::error_code ignored;
		std::filesystem::permissions(layout.PackagePath / (layout.Name + ".sh"),
			std::filesystem::perms::owner_all | std::filesystem::perms::group_read | std::filesystem::perms::group_exec |
				std::filesystem::perms::others_read | std::filesystem::perms::others_exec,
			std::filesystem::perm_options::replace, ignored);
		if (const Result<void> copied = CopyPayload(layout, layout.PackagePath); copied.IsError()) return copied;
		const Result<IconSet> icons = BuildIconSet(layout.IconSourcePng);
		if (icons.IsError()) return Result<void>(icons.GetError());
		return WriteBytes(layout.PackagePath / (layout.Name + ".png"), icons.GetValue().LinuxPng);
	}
} // namespace Basalt::Editor
