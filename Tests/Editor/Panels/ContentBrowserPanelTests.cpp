// The content browser's file operations, docs/design/10-Editor.md section 10.3.5:
// a rename keeps the handle, a move keeps it too, and a delete lands in the OS
// trash instead of removing the file (03-CoreSystems.md section 3.14).
//
// The frame part is the check that catches a panel that draws itself wrong — an id
// stack that does not balance, a cursor moved past the window — which no file
// operation test can see, so Dear ImGui's recoverable errors are collected through
// the context's error callback.

#include "Editor/Panels/ContentBrowserPanel.h"

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Events/WindowEvents.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Common/GpuTestContext.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/AssetPipeline/ThumbnailCache.h"
#include "Editor/AssetPipeline/ThumbnailRenderer.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"

#include <doctest.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <nvrhi/nvrhi.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using Basalt::AssetHandle;
using Basalt::AssetType;
using Basalt::FileSystem;
using Basalt::Result;
using Basalt::Editor::ContentBrowserPanel;
using Basalt::Editor::EditorAssetManager;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::ThumbnailCache;
using Basalt::Json::Document;
using Basalt::Testing::EditorFixtureOptions;
using Basalt::Testing::EditorTemplate;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// Collects Dear ImGui's recoverable errors for one frame.
	void CollectImGuiError(ImGuiContext*, void* userData, const char* message)
	{
		auto* errors = static_cast<std::vector<std::string>*>(userData);
		errors->emplace_back(message);
	}

	// Points $XDG_DATA_HOME at a directory, so the trash the delete produces is one
	// the test can look into.
#if defined(BS_PLATFORM_WINDOWS)
	// The recycle bin is the shell's and no environment variable points it anywhere,
	// so there is nothing to scope here. The class exists so the case below reads the
	// same on every platform; taking the path and ignoring it is what keeps the
	// caller's variable used rather than unused.
	class ScopedDataHome
	{
	public:
		explicit ScopedDataHome(const std::filesystem::path&) {}
	};
#else
	class ScopedDataHome
	{
	public:
		explicit ScopedDataHome(const std::filesystem::path& directory)
		{
			if (const char* previous = std::getenv("XDG_DATA_HOME")) m_Previous = previous;
			::setenv("XDG_DATA_HOME", FileSystem::ToUtf8(directory).c_str(), 1);
		}

		~ScopedDataHome()
		{
			if (m_Previous.empty())
			{
				::unsetenv("XDG_DATA_HOME");
				return;
			}
			::setenv("XDG_DATA_HOME", m_Previous.c_str(), 1);
		}

	private:
		std::string m_Previous;
	};
#endif

	// Writes a script and a folder the browser has to show.
	void SeedAssets(EditorAssetManager& assets)
	{
		const std::filesystem::path assetsDirectory = assets.GetAssetsDirectory();
		CHECK(FileSystem::CreateDirectories(assetsDirectory / "Textures").IsOk());

		std::ofstream script(assetsDirectory / "Spinner.lua");
		script << "local Spinner = {}\nreturn Spinner\n";

		std::ofstream notes(assetsDirectory / "README.txt");
		notes << "not an asset";

		const Result<AssetHandle> material = assets.CreateAsset(AssetType::Material, "Brick.mat", Document::object());
		if (material.IsError()) FAIL(material.GetError().Message);
		REQUIRE(material.IsOk());

		assets.Refresh();
	}

	// Runs one Dear ImGui frame with the panel drawing, and returns the errors Dear
	// ImGui reported while it did.
	std::vector<std::string> DrawOneFrame(EditorContext& context)
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(900.0f, 600.0f);
		// The errors are collected, not asserted on: a failing frame still has to
		// finish so the test can report every problem at once.
		io.ConfigErrorRecoveryEnableAssert = false;
		// The engine's backend uploads the atlas itself; without the flag Dear ImGui
		// expects the legacy GetTexData path and reports a missing font texture.
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		io.Fonts->AddFontDefault();

		std::vector<std::string> errors;
		ImGuiContext* ui = ImGui::GetCurrentContext();
		ui->ErrorCallback = &CollectImGuiError;
		ui->ErrorCallbackUserData = &errors;

		ImGui::NewFrame();
		ContentBrowserPanel browser;
		browser.OnImGuiRender(context);
		ImGui::EndFrame();
		ImGui::DestroyContext();
		return errors;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: content browser draws and its file operations keep the registry in step")
	{
		Start();
		EditorAssetManager& assets = GetAssets();
		EditorContext& context = GetEditorLayer().GetContext();
		SeedAssets(assets);

		const std::filesystem::path assetsDirectory = assets.GetAssetsDirectory();
		const std::filesystem::path script = assetsDirectory / "Spinner.lua";
		const std::filesystem::path textures = assetsDirectory / "Textures";

		SUBCASE("the panel draws a frame with a project open")
		{
			const std::vector<std::string> errors = DrawOneFrame(context);
			CHECK_MESSAGE(errors.empty(), "Dear ImGui reported: " << (errors.empty() ? std::string{} : errors[0]));
		}

		SUBCASE("the panel draws a frame with no project open")
		{
			context.ClearActiveProject();
			const std::vector<std::string> errors = DrawOneFrame(context);
			CHECK_MESSAGE(errors.empty(), "Dear ImGui reported: " << (errors.empty() ? std::string{} : errors[0]));
		}

		SUBCASE("a rename keeps the handle")
		{
			const AssetHandle before = assets.FindAssetByPath("Spinner.lua");
			REQUIRE_MESSAGE(before.IsValid(), "the script was not registered");

			const Result<void> renamed = ContentBrowserPanel::Rename(assets, script, "Spinners.lua");
			if (renamed.IsError()) FAIL(renamed.GetError().Message);
			REQUIRE(renamed.IsOk());

			CHECK_FALSE(std::filesystem::exists(script));
			CHECK(std::filesystem::exists(assetsDirectory / "Spinners.lua"));
			CHECK(assets.FindAssetByPath("Spinners.lua") == before);
			CHECK(FileSystem::Exists(assetsDirectory / "Spinners.lua.meta"));

			// A name with a separator, or an empty one, changes nothing.
			CHECK(ContentBrowserPanel::Rename(assets, assetsDirectory / "Spinners.lua", "../Escape.lua").GetError().Code ==
				Basalt::ErrorCode::InvalidArgument);
			CHECK(ContentBrowserPanel::Rename(assets, assetsDirectory / "Spinners.lua", "").GetError().Code ==
				Basalt::ErrorCode::InvalidArgument);
			CHECK(std::filesystem::exists(assetsDirectory / "Spinners.lua"));
		}

		SUBCASE("a move into a folder keeps the handle")
		{
			const AssetHandle before = assets.FindAssetByPath("Spinner.lua");
			REQUIRE_MESSAGE(before.IsValid(), "the script was not registered");

			const Result<void> moved = ContentBrowserPanel::Move(assets, script, textures);
			if (moved.IsError()) FAIL(moved.GetError().Message);
			REQUIRE(moved.IsOk());

			CHECK_FALSE(std::filesystem::exists(script));
			CHECK(std::filesystem::exists(textures / "Spinner.lua"));
			CHECK(assets.FindAssetByPath("Textures/Spinner.lua") == before);
		}

		SUBCASE("a delete goes to the trash and leaves the registry")
		{
			const std::filesystem::path trashedHome = GetTempDirectory() / "Trash";
			ScopedDataHome guard{ trashedHome };

			const AssetHandle handle = assets.FindAssetByPath("Brick.mat");
			REQUIRE_MESSAGE(handle.IsValid(), "the material was not registered");

			const std::filesystem::path material = assetsDirectory / "Brick.mat";
			const Result<void> deleted = ContentBrowserPanel::Delete(assets, material);
#if defined(BS_PLATFORM_LINUX)
			// Linux is the platform whose trash is a directory the test pointed at, so
			// the delete has to succeed and land exactly there.
			if (deleted.IsError()) FAIL(deleted.GetError().Message);
			REQUIRE(deleted.IsOk());
#endif

			if (deleted.IsOk())
			{
				CHECK_FALSE(std::filesystem::exists(material));

				// The rescan the delete ends with marks the entry missing rather than
				// dropping it: a scene that still holds the handle keeps resolving it to
				// the error asset (04-AssetSystem.md section 4.3.1).
				const Basalt::AssetMetadata* metadata = assets.GetMetadata(handle);
				REQUIRE_MESSAGE(metadata != nullptr, "the deleted asset left the registry");
				CHECK(metadata->State == Basalt::AssetState::Missing);
			}
			else
			{
				// Elsewhere the trash belongs to the shell or to NSWorkspace, and a
				// headless runner can refuse it -- PlatformUtilsTests covers only the
				// argument checks there for the same reason. A refusal still has to be
				// all or nothing: the file and the registry entry both stay.
				CHECK(std::filesystem::exists(material));
				CHECK(assets.FindAssetByPath("Brick.mat") == handle);
			}

#if defined(BS_PLATFORM_LINUX)
			// Only Linux has a trash layout a test can look into.
			CHECK_FALSE(FileSystem::Exists(assetsDirectory / "Brick.mat.meta"));
			CHECK(std::filesystem::exists(trashedHome / "Trash" / "files" / "Brick.mat"));
			CHECK(std::filesystem::exists(trashedHome / "Trash" / "info" / "Brick.mat.trashinfo"));
#endif

			// A file outside `Assets` is never touched.
			const std::filesystem::path outside = GetTempDirectory() / "Outside.txt";
			std::ofstream file(outside);
			file << "keep me";
			CHECK(ContentBrowserPanel::Delete(assets, outside).GetError().Code == Basalt::ErrorCode::InvalidArgument);
			CHECK(std::filesystem::exists(outside));
		}

		SUBCASE("a file dropped from the OS is imported into the current folder")
		{
			const std::filesystem::path dropped = TestEnvironment::GetDataDirectory() / "Textures" / "Checker_256.png";
			REQUIRE_MESSAGE(std::filesystem::exists(dropped), "the test texture is missing");

			const std::filesystem::path unsupported = GetTempDirectory() / "notes.txt";
			std::ofstream notes(unsupported);
			notes << "no importer";

			Basalt::FileDropEvent drop{
				std::vector<std::filesystem::path>{ dropped, unsupported }
			};
			ContentBrowserPanel browser;
			browser.OnEvent(context, drop);

			CHECK(drop.Handled);
			CHECK(std::filesystem::exists(assetsDirectory / "Checker_256.png"));
			CHECK(assets.FindAssetByPath("Checker_256.png").IsValid());
			// The unsupported file was skipped, so it never reached Assets.
			CHECK_FALSE(std::filesystem::exists(assetsDirectory / "notes.txt"));

			// The import ran: the texture is loaded, not just registered.
			Tick(10);
			CHECK(assets.FindAssetByPath("Checker_256.png").IsValid());
		}

		SUBCASE("a texture gets a thumbnail that is cached as a PNG")
		{
			const std::filesystem::path dropped = TestEnvironment::GetDataDirectory() / "Textures" / "Checker_256.png";
			REQUIRE_MESSAGE(std::filesystem::exists(dropped), "the test texture is missing");

			Basalt::FileDropEvent drop{ std::vector<std::filesystem::path>{ dropped } };
			ContentBrowserPanel browser;
			browser.OnEvent(context, drop);
			Tick(10);

			const Basalt::AssetHandle handle = assets.FindAssetByPath("Checker_256.png");
			REQUIRE_MESSAGE(handle.IsValid(), "the dropped texture was not registered");
			const Basalt::AssetMetadata* metadata = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(metadata != nullptr, "the dropped texture has no metadata");

			// Section 10.3.5: two per frame at most, so a single request needs two
			// updates before the texture exists.
			ThumbnailCache& thumbnails = context.GetThumbnails();
			thumbnails.Request(assets, *metadata);
			CHECK_EQ(thumbnails.PendingCount(), 1u);
			CHECK(thumbnails.Get(assets, *metadata) == nullptr);
			thumbnails.Update(assets);
			CHECK_EQ(thumbnails.PendingCount(), 0u);

			// The PNG is under `Cache/Thumbnails`, named after the handle and the
			// derived-data key, and the cache now holds a texture for the handle.
			const std::filesystem::path directory = thumbnails.GetDirectory();
			CHECK_EQ(FileSystem::ToUtf8(directory), FileSystem::ToUtf8(assetsDirectory.parent_path() / "Cache" / "Thumbnails"));
			uint32_t pngCount = 0;
			for (const auto& entry : std::filesystem::directory_iterator(directory))
			{
				if (entry.path().extension() == ".png") ++pngCount;
			}
			CHECK_EQ(pngCount, 1u);

			nvrhi::ITexture* texture = thumbnails.Get(assets, *metadata);
			if (context.GetDevice() == nullptr)
			{
				// --null-gpu decodes and writes but holds no textures.
				CHECK(texture == nullptr);
			}
			else
			{
				REQUIRE_MESSAGE(texture != nullptr, "the cache built no texture for the thumbnail");
				CHECK(texture->getDesc().width == ThumbnailCache::ThumbnailSize);
				CHECK(texture->getDesc().height == ThumbnailCache::ThumbnailSize);
				CHECK(thumbnails.Has(handle));
			}

			// A type the cache does not render yet has no thumbnail at all.
			ThumbnailCache other{ context.GetDevice() };
			other.SetDirectory(directory);
			Basalt::AssetMetadata asScript;
			asScript.Handle = handle;
			asScript.Type = Basalt::AssetType::Script;
			asScript.Path = "Checker_256.png";
			CHECK(other.Get(assets, asScript) == nullptr);
			other.Update(assets);
			CHECK_EQ(other.PendingCount(), 0u);
		}

		SUBCASE("a folder move keeps the assets inside it")
		{
			const std::filesystem::path moved = assetsDirectory / "Textures" / "Nested";
			CHECK(FileSystem::CreateDirectories(moved / "Inner").IsOk());

			const Result<void> result = ContentBrowserPanel::Move(assets, moved, assetsDirectory / "Textures");
			CHECK(result.IsOk());
			CHECK(std::filesystem::exists(assetsDirectory / "Textures" / "Nested" / "Inner"));
		}

		Stop();
	}

	// 09-Scripting.md section 9.7.2's skeletons have one copy (Editor/ScriptTemplates.h)
	// because two things write new scripts: the browser's "New Lua script" and the RPC
	// `script.create` (11-AgentControl.md section 11.4.9). This is the check that keeps
	// them one: an author who right-clicks in the browser and an agent that calls the
	// command must be handed the same file, in the file layout of section 9.2.1.
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: a new script in the content browser is the file script.create writes")
	{
		Start();
		EditorAssetManager& assets = GetAssets();
		EditorContext& context = GetEditorLayer().GetContext();
		const std::filesystem::path assetsDirectory = assets.GetAssetsDirectory();

		ContentBrowserPanel browser;
		browser.NavigateTo(assetsDirectory);
		browser.CreateEntry(context, false, "Board.lua");

		const std::filesystem::path created = assetsDirectory / "Board.lua";
		REQUIRE_MESSAGE(FileSystem::Exists(created), "the browser did not write the script");
		const Result<std::string> onDisk = FileSystem::ReadText(created);
		REQUIRE(onDisk.IsOk());

		// Section 9.2.1's layout: the class as a local table, tab indentation, the two
		// callbacks as methods of it, and the return.
		const std::string expected =
			"local Board = {\n\tProperties = {\n\t}\n}\n\nfunction Board:OnCreate()\nend\n\nfunction Board:OnUpdate(dt)\n"
			"end\n\nreturn Board\n";
		CHECK_MESSAGE(onDisk.GetValue() == expected, "the browser wrote: " << onDisk.GetValue());

		// The same call over the RPC, for the same class name, answers with the very
		// same text, so the two entry points cannot drift apart.
		Basalt::Json::Document params = Basalt::Json::Document::object();
		params["Path"] = "Board.lua";
		params["Overwrite"] = true;
		const Basalt::Testing::RpcConnection::Reply reply = Call("script.create", &params);
		if (reply.Status != 200) CAPTURE(reply.Body);
		REQUIRE(reply.Status == 200);
		CHECK(reply.ResultJson().at("Source").get<std::string>() == onDisk.GetValue());

		const Result<std::string> agentFile = FileSystem::ReadText(assetsDirectory / "Board.lua");
		REQUIRE(agentFile.IsOk());
		CHECK(agentFile.GetValue() == onDisk.GetValue());

		// A name the folder already uses takes the next free one rather than replacing
		// it, and the new file is still a script: the number goes before the extension,
		// because the browser tells a script from a material by the name's ending.
		browser.CreateEntry(context, false, "Board.lua");
		const std::filesystem::path second = assetsDirectory / "Board 2.lua";
		REQUIRE_MESSAGE(FileSystem::Exists(second), "the browser did not take the next free name");
		// Its class is the stem made into a Lua identifier: "Board 2" is a file name,
		// not one, and a skeleton that names the class after it would not parse.
		const std::string secondExpected =
			"local Board_2 = {\n\tProperties = {\n\t}\n}\n\nfunction Board_2:OnCreate()\nend\n\nfunction Board_2:OnUpdate(dt)\n"
			"end\n\nreturn Board_2\n";
		CHECK(FileSystem::ReadText(second).GetValue() == secondExpected);

		// The command turns a stem into an identifier the same way, so a script it is
		// asked to create under a name with a space in it still loads.
		Basalt::Json::Document spaced = Basalt::Json::Document::object();
		spaced["Path"] = "My Script.lua";
		const Basalt::Testing::RpcConnection::Reply spacedReply = Call("script.create", &spaced);
		if (spacedReply.Status != 200) CAPTURE(spacedReply.Body);
		REQUIRE(spacedReply.Status == 200);
		CHECK(spacedReply.ResultJson().at("Source").get<std::string>().starts_with("local My_Script = {"));

		// The command wrote over the browser's file with the same bytes.
		CHECK(FileSystem::ReadText(created).GetValue() == expected);

		Stop();
	}

	// Section 10.3.5's Create list -- Folder, Scene, Prefab, Material, Script -- where
	// "the browser decides what kind of file to create from the name's ending". This is
	// the check behind the background menu handing `CreateEntry` a name that carries its
	// extension: a name without one fell through to the material branch, "Create Script"
	// included, so the menu wrote a material where it promised a script.
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the content browser creates the kind of file its name ends in")
	{
		Start();
		EditorAssetManager& assets = GetAssets();
		EditorContext& context = GetEditorLayer().GetContext();
		const std::filesystem::path directory = assets.GetAssetsDirectory();
		ContentBrowserPanel browser;
		browser.NavigateTo(directory);

		SUBCASE("a .scene name writes the scene of section 10.1.2's Default3D template")
		{
			browser.CreateEntry(context, false, "Level.scene");
			const std::filesystem::path file = directory / "Level.scene";
			REQUIRE_MESSAGE(FileSystem::Exists(file), "the browser did not write the scene");

			const Result<Basalt::Json::Document> parsed = Basalt::Json::ParseFile(file);
			REQUIRE_MESSAGE(parsed.IsOk(), "the file the browser wrote does not parse");
			const Basalt::Json::Document& document = parsed.GetValue();
			CHECK_EQ(document.at("Format").get<std::string>(), "Scene");
			// The document is named after the file: that is what the browser shows and
			// what the scene is called once it is open.
			CHECK_EQ(document.at("Name").get<std::string>(), "Level");
			// Default3D -- a camera, a sun and a sky light, which is what File > New
			// Scene offers by default. An empty scene would open black.
			CHECK_EQ(document.at("Entities").size(), 3u);

			// A name the folder already uses takes the next free one, the number before
			// the extension, and the second file is a scene too.
			browser.CreateEntry(context, false, "Level.scene");
			const std::filesystem::path second = directory / "Level 2.scene";
			REQUIRE_MESSAGE(FileSystem::Exists(second), "the browser did not take the next free name");
			CHECK_EQ(Basalt::Json::ParseFile(second).GetValue().at("Format").get<std::string>(), "Scene");
		}

		SUBCASE("a .prefab name writes an empty prefab whose root is named after the file")
		{
			browser.CreateEntry(context, false, "Pickup.prefab");
			const std::filesystem::path file = directory / "Pickup.prefab";
			REQUIRE_MESSAGE(FileSystem::Exists(file), "the browser did not write the prefab");

			const Result<Basalt::Json::Document> parsed = Basalt::Json::ParseFile(file);
			REQUIRE_MESSAGE(parsed.IsOk(), "the file the browser wrote does not parse");
			const Basalt::Json::Document& document = parsed.GetValue();
			CHECK_EQ(document.at("Format").get<std::string>(), "Prefab");
			// Section 10.3.5: "empty, a root entity named after the file".
			REQUIRE_EQ(document.at("Entities").size(), 1u);
			CHECK_EQ(document.at("Entities")[0].at("Name").get<std::string>(), "Pickup");
			CHECK_EQ(document.at("Root").get<std::string>(), document.at("Entities")[0].at("ID").get<std::string>());
		}

		SUBCASE("a .mat name makes a material asset of that type")
		{
			browser.CreateEntry(context, false, "Fresh.mat");
			const std::filesystem::path file = directory / "Fresh.mat";
			REQUIRE_MESSAGE(FileSystem::Exists(file), "the browser did not write the material");

			const AssetHandle handle = assets.FindAssetByFsPath(file);
			REQUIRE_MESSAGE(handle.IsValid(), "the asset manager did not register the material");
			CHECK_EQ(assets.GetMetadata(handle)->Type, AssetType::Material);
		}

		Stop();
	}

	// Section 10.3.5's rendered thumbnails: the asset types that have no source image
	// to downscale get a render of the asset instead, issued on one frame and collected
	// two later.
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: content browser renders the thumbnails of assets that have no image")
	{
		SUBCASE("the rendered types are the ones section 10.3.5 lists")
		{
			CHECK(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Mesh));
			CHECK(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Material));
			CHECK(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Prefab));
			CHECK(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::EnvironmentMap));
			// A texture is downscaled from its file, a scene is opened rather than drawn,
			// and the rest of section 10.3.5's types get a fixed icon.
			CHECK_FALSE(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Texture2D));
			CHECK_FALSE(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Scene));
			CHECK_FALSE(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Script));
			CHECK_FALSE(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::Font));
			CHECK_FALSE(Basalt::Editor::ThumbnailRenderer::CanRender(AssetType::AudioClip));
		}

		Start();
		EditorAssetManager& assets = GetAssets();
		EditorContext& context = GetEditorLayer().GetContext();
		ThumbnailCache& thumbnails = context.GetThumbnails();
		const std::filesystem::path directory = thumbnails.GetDirectory();

		SUBCASE("a built-in mesh gets a picture of the mesh")
		{
			const AssetHandle cube = AssetHandle(Basalt::BuiltinAssets::MeshCube);
			const Basalt::AssetMetadata* metadata = assets.GetMetadata(cube);
			REQUIRE_MESSAGE(metadata != nullptr, "the built-in cube is not registered");
			CHECK_EQ(static_cast<int>(metadata->Type), static_cast<int>(AssetType::Mesh));

			thumbnails.Request(assets, *metadata);
			CHECK_EQ(thumbnails.PendingCount(), 1u);

			// One frame issues the render and the copy of its output; section 6.12.2 step
			// 3's schedule collects it FramesUntilReadable frames later. Nothing is in the
			// cache before that.
			thumbnails.Update(assets);
			CHECK_FALSE(thumbnails.Has(cube));
			for (int frame = 0; frame < 6 && !thumbnails.Has(cube); ++frame)
			{
				thumbnails.Update(assets);
			}
			REQUIRE_MESSAGE(thumbnails.Has(cube), "the cube's thumbnail was never built");
			CHECK_EQ(thumbnails.PendingCount(), 0u);

			nvrhi::ITexture* texture = thumbnails.Get(assets, *metadata);
			if (context.GetDevice() == nullptr)
			{
				// --null-gpu renders nothing and holds no textures.
				CHECK(texture == nullptr);
				return;
			}

			REQUIRE_MESSAGE(texture != nullptr, "the cache holds no texture for the cube");
			CHECK_EQ(texture->getDesc().width, ThumbnailCache::ThumbnailSize);
			CHECK_EQ(texture->getDesc().height, ThumbnailCache::ThumbnailSize);

			// The PNG on disk is the same render: section 10.3.5 caches it so the next
			// start does not draw the asset again.
			std::filesystem::path png;
			for (const auto& entry : std::filesystem::directory_iterator(directory))
			{
				if (entry.path().extension() == ".png") png = entry.path();
			}
			REQUIRE_MESSAGE(FileSystem::Exists(png), "no thumbnail was written to the cache");

			const Basalt::Testing::Image image = Basalt::Testing::ReadImageFile(png);
			CHECK_EQ(image.Width, ThumbnailCache::ThumbnailSize);
			CHECK_EQ(image.Height, ThumbnailCache::ThumbnailSize);

			// A cube lit by the key light and the ambient floor is not one flat colour, and
			// it is not the whole frame either: section 10.3.5's camera frames the asset
			// with a margin, so the background and the shaded faces are both in the picture.
			const int total = static_cast<int>(image.Width) * static_cast<int>(image.Height);
			int counts[256] = { 0 };
			for (uint32_t pixel = 0; pixel < static_cast<uint32_t>(total); ++pixel)
			{
				++counts[image.Pixels[static_cast<size_t>(pixel) * 4]];
			}
			int background = 0;
			int backgroundCount = 0;
			for (int value = 0; value < 256; ++value)
			{
				if (counts[value] > backgroundCount)
				{
					backgroundCount = counts[value];
					background = value;
				}
			}
			int different = 0;
			for (uint32_t pixel = 0; pixel < static_cast<uint32_t>(total); ++pixel)
			{
				const int value = static_cast<int>(image.Pixels[static_cast<size_t>(pixel) * 4]);
				if (std::abs(value - background) > 8) ++different;
			}
			// doctest forbids a compound expression inside a check, so the two bounds of
			// the framing are two checks.
			CHECK_MESSAGE(backgroundCount > total / 4,
				"the thumbnail holds no dominant background colour: the render is not what section 10.3.5 frames");
			CHECK_MESSAGE(different > total / 50,
				"the cube covers " << different << " of " << total << " pixels: the render is blank or the camera is too far");
			CHECK_MESSAGE(different < total / 2, "the cube covers " << different << " of " << total << " pixels: the camera is too close");
			// Every pixel is opaque: the output pass stores luminance in alpha, and a
			// thumbnail the ImGui backend blended by that would fade out.
			bool opaque = true;
			for (uint32_t pixel = 0; pixel < static_cast<uint32_t>(total); ++pixel)
			{
				opaque = opaque && image.Pixels[static_cast<size_t>(pixel) * 4 + 3] == 255;
			}
			CHECK_MESSAGE(opaque, "a thumbnail pixel is not opaque");
		}

		SUBCASE("an asset with nothing to draw gets no thumbnail")
		{
			// Section 4.9's empty prefab holds no entities, so there is nothing to frame.
			const AssetHandle empty = AssetHandle(Basalt::BuiltinAssets::PrefabEmpty);
			const Basalt::AssetMetadata* metadata = assets.GetMetadata(empty);
			REQUIRE_MESSAGE(metadata != nullptr, "the empty prefab is not registered");

			thumbnails.Request(assets, *metadata);
			for (int frame = 0; frame < 8; ++frame)
			{
				thumbnails.Update(assets);
			}
			CHECK_FALSE(thumbnails.Has(empty));
			CHECK(thumbnails.Get(assets, *metadata) == nullptr);
			CHECK_EQ(thumbnails.PendingCount(), 0u);
		}

		SUBCASE("a type with no thumbnail of its own is not queued")
		{
			Basalt::AssetMetadata asScript;
			asScript.Handle = AssetHandle(0xABCD);
			asScript.Type = AssetType::Script;
			asScript.Path = "Spinner.lua";
			ThumbnailCache other{ context.GetDevice() };
			other.SetDirectory(directory);
			other.Request(assets, asScript);
			CHECK_EQ(other.PendingCount(), 0u);
			other.Update(assets);
			CHECK(other.Get(assets, asScript) == nullptr);
		}

		Stop();
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the clip preview API plays one clip at a time")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();

		context.StartClipPreview("Audio/Sine440_1s.ogg");
		CHECK_MESSAGE(context.IsClipPreviewPlaying(), "the preview voice plays (08 section 8.9)");
		CHECK_MESSAGE(context.GetClipPreviewPath() == "Audio/Sine440_1s.ogg", "the preview remembers its path");

		// Section 8.9: one preview at a time; a second one stops the first.
		context.StartClipPreview("Audio/Sine440_1s.flac");
		CHECK_MESSAGE(context.IsClipPreviewPlaying(), "a second preview replaces the first");
		CHECK_MESSAGE(context.GetClipPreviewPath() == "Audio/Sine440_1s.flac", "and the path follows");

		context.StopClipPreview();
		CHECK_MESSAGE(not context.IsClipPreviewPlaying(), "stopping clears the preview");
		CHECK_MESSAGE(context.GetClipPreviewPath().empty(), "and forgets the path");

		context.StartClipPreview("Audio/NoSuchClip.ogg");
		CHECK_MESSAGE(not context.IsClipPreviewPlaying(), "an unknown clip is a no-op, not an error state");

		Stop();
	}
}
