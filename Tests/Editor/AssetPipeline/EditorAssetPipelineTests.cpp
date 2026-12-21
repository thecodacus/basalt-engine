// The editor asset pipeline tests, docs/design/13-Testing.md section 13.3's
// Asset rows marked [Editor]. M4.3 covers the `.meta` side of the scan: creating
// a `.meta` for a new source file, keeping a handle across a rename and
// reporting an orphaned `.meta`; M4.4 the derived-data cache and M4.5 the texture
// importer and its mip chain, M4.7 the material document and the in-place reload,
// M4.8 the script importer, M4.9 the font importer, M4.10 the audio clip
// importer and M6.1 the CPU half of the environment-map importer.

#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/FakeClock.h"
#include "Common/GpuTestContext.h"
#include "Editor/AssetPipeline/AssetMetaFile.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/AssetPipeline/EnvironmentMapImporter.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/Project/Project.h"

#include <doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <regex>
#include <span>
#include <string>
#include <thread>

namespace Basalt::Testing
{
	namespace
	{
		// The scan needs no GPU: an asset that is only registered and described
		// never touches the device (01-Architecture.md section 1.7).
		EditorFixtureOptions AssetTestOptions()
		{
			EditorFixtureOptions options;
			options.Template = EditorTemplate::Empty;
			options.NullGpu = true;
			return options;
		}

		std::filesystem::path TestDataFile(std::string_view relativePath)
		{
			return TestEnvironment::GetDataDirectory() / std::filesystem::path(relativePath);
		}

		// The handle a `.meta` file records, as 16 hex digits.
		std::string MetaHandle(const std::filesystem::path& metaPath)
		{
			const Result<Json::Document> document = Json::ParseFile(metaPath);
			CHECK_MESSAGE(document.IsOk(), "the meta file could not be parsed");
			if (!document.IsOk())
			{
				return {};
			}
			const Result<std::string> handle = Json::ToString(document.GetValue()["Handle"], "Handle");
			CHECK_MESSAGE(handle.IsOk(), "the meta file has no Handle");
			return handle.IsOk() ? handle.GetValue() : std::string{};
		}

		// Ticks the frame loop until `condition` holds or `budget` of real time has
		// gone by, whichever comes first. The budget keeps a test that waits for a
		// worker pool thread finite on a loaded machine.
		template<typename Condition>
		void WaitUntil(std::chrono::seconds budget, Condition condition, HeadlessEditorFixture& fixture)
		{
			const auto deadline = std::chrono::steady_clock::now() + budget;
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (condition()) return;
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				fixture.Tick(1);
			}
		}

		// How many Warn records since the test started match `messageRegex`.
		size_t CountWarns(const TestEnvironment& environment, std::string_view messageRegex)
		{
			size_t count = 0;
			for (const LogRecord& record : environment.GetLogRecords(LogLevel::Warn))
			{
				if (std::regex_search(record.Message, std::regex(messageRegex.data(), std::regex::ECMAScript))) ++count;
			}
			return count;
		}

		// The seven Khronos sample models of 13-Testing.md section 13.3.1 and
		// the reference values of Tests/Data/glTF/expected.json.
		const std::vector<std::string> GltfSampleModels = { "Box", "BoxTextured", "DamagedHelmet", "AlphaBlendModeTest",
			"NormalTangentMirrorTest", "TextureTransformTest", "MetalRoughSpheres" };

		// The glTF data of 13 section 13.3.1, copied into a project so the editor
		// scans, imports and caches it like any other asset.
		void CopyGltfSamples(const EditorAssetManager& assets)
		{
			for (const std::string& model : GltfSampleModels)
			{
				const Result<std::vector<DirectoryEntry>> listing = FileSystem::ListDirectory(TestDataFile("glTF/" + model), false);
				CHECK_MESSAGE(listing.IsOk(), "the test data folder '" << model << "' could not be listed");
				if (!listing.IsOk()) continue;
				for (const DirectoryEntry& file : listing.GetValue())
				{
					if (file.IsDirectory) continue;
					const std::filesystem::path name = file.Path.filename();
					const std::string extension = FileSystem::ToUtf8(name.extension());
					// The upstream LICENSE.md and the reference images of
					// TextureTransformTest are not assets.
					if (extension != ".glb" && extension != ".gltf" && extension != ".bin" && extension != ".png") continue;
					const std::filesystem::path target = assets.GetAssetsDirectory() / "Models" / name;
					const Result<void> copied = FileSystem::Copy(file.Path, target, false);
					CHECK_MESSAGE(copied.IsOk(), "could not copy " << FileSystem::ToUtf8(name) << " of " << model);
				}
			}
		}

		// Ticks until nothing under `directory` is waiting for its import.
		bool WaitForImports(HeadlessEditorFixture& fixture, EditorAssetManager& assets, const std::string& directory,
			std::chrono::seconds budget, std::string& stillWaiting)
		{
			stillWaiting.clear();
			const auto deadline = std::chrono::steady_clock::now() + budget;
			while (std::chrono::steady_clock::now() < deadline)
			{
				stillWaiting.clear();
				for (const auto& [handle, metadata] : assets.GetAllMetadata())
				{
					if (!metadata.Path.starts_with(directory)) continue;
					// Sub-assets load on demand, so they stay NotLoaded on
					// purpose (section 4.2); only the sources are awaited here.
					if (metadata.Path.find('#') != std::string::npos) continue;
					if (metadata.State != AssetState::NotLoaded && metadata.State != AssetState::Importing) continue;
					stillWaiting += metadata.Path + " (" + std::to_string(static_cast<int>(metadata.State)) + "), ";
				}
				if (stillWaiting.empty()) return true;
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				fixture.Tick(4);
			}
			return false;
		}

		// The sub-asset handles of one import, in the order the importer produced
		// them is not recorded, so they come back sorted by key.
		std::vector<AssetHandle> SubAssetHandles(EditorAssetManager& assets, AssetHandle parent)
		{
			std::vector<AssetHandle> handles;
			for (const auto& [handle, metadata] : assets.GetAllMetadata())
			{
				if (metadata.Parent == parent) handles.push_back(handle);
			}
			std::sort(handles.begin(), handles.end());
			return handles;
		}

		void WriteTextFile(const std::filesystem::path& path, std::string_view text)
		{
			const Result<void> written = FileSystem::WriteText(path, text);
			CHECK_MESSAGE(written.IsOk(), "could not write " << path);
		}

		// The HDRI fixtures of 13-Testing.md section 13.3.1, read the way the
		// importer reads them.
		std::vector<uint8_t> ReadHdriFixture(std::string_view relativePath)
		{
			const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(TestDataFile(relativePath));
			CHECK_MESSAGE(bytes.IsOk(), "the fixture '" << relativePath << "' could not be read");
			return bytes.IsOk() ? bytes.GetValue() : std::vector<uint8_t>{};
		}

		// A Radiance file the tests write themselves: the plain (non RLE) form stb
		// reads for any width, one texel per pixel. The texel of a grey 0.5 is
		// { 0, 0, 0, 136 }, because stb decodes a texel as
		// (mantissa + 0.5) * 2^(exponent - 136).
		void WriteGreyRadiance(const std::filesystem::path& path, uint32_t width, uint32_t height)
		{
			std::string file = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " + std::to_string(height) + " +X " + std::to_string(width) + "\n";
			std::vector<uint8_t> bytes(file.begin(), file.end());
			bytes.reserve(bytes.size() + static_cast<size_t>(width) * height * 4);
			for (uint32_t index = 0; index < width * height; ++index)
			{
				bytes.insert(bytes.end(), { 0, 0, 0, 136 });
			}
			const Result<void> written = FileSystem::WriteBytes(path, bytes);
			CHECK_MESSAGE(written.IsOk(), "could not write " << path);
		}
	} // namespace

	// Section 4.4's two main-thread halves. The editor layer calls them from
	// its update; a test that drives the sequence frame by frame calls them
	// itself.
	class DrivenAssetManager final : public EditorAssetManager
	{
	public:
		using EditorAssetManager::PumpImports;
		using EditorAssetManager::UpdateImports;
	};

	TEST_SUITE("Editor")
	{
		TEST_CASE("Asset: meta file created for new source")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			// The skeleton's Main.scene already has a .meta from project.new;
			// a new source file must get one from the scan.
			const std::filesystem::path source = fixture.GetAssets().GetAssetsDirectory() / "Textures" / "Checker_256.png";
			const Result<void> copied = FileSystem::Copy(TestDataFile("Textures/Checker_256.png"), source, true);
			REQUIRE_MESSAGE(copied.IsOk(), "the test texture could not be copied into Assets");
			CHECK_FALSE_MESSAGE(FileSystem::Exists(MetaPathFor(source)), "the meta must not exist before the refresh");

			const AssetRefreshResult result = assets.Refresh();

			const std::filesystem::path metaPath = MetaPathFor(source);
			CHECK_MESSAGE(FileSystem::Exists(metaPath), "Checker_256.png.meta was not created");
			const std::string handle = MetaHandle(metaPath);
			CHECK_MESSAGE(handle.size() == 16, "the meta's Handle is not 16 hex digits: " << handle);

			// A new handle, not a reserved built-in one, and the scan reported
			// the asset it added.
			const Result<UUID> parsed = UUID::FromString(handle);
			REQUIRE_MESSAGE(parsed.IsOk(), "the meta's Handle is not a UUID");
			CHECK_MESSAGE(parsed.GetValue().GetValue() >= BuiltinHandleLimit, "the new handle must not be in the built-in range");
			CHECK_MESSAGE(std::find(result.Added.begin(), result.Added.end(), parsed.GetValue()) != result.Added.end(),
				"the refresh did not report the new asset as added");

			// The registry answers for it by path and by handle.
			const AssetHandle found = assets.FindAssetByPath("Textures/Checker_256.png");
			CHECK_MESSAGE(found == parsed.GetValue(), "FindAssetByPath does not find the new texture");
			CHECK_MESSAGE(assets.IsAssetHandleValid(found), "the new handle is not registered");
			CHECK_MESSAGE(assets.GetAssetType(found) == AssetType::Texture2D, "the new texture has the wrong asset type");
			const AssetMetadata* metadata = assets.GetMetadata(found);
			REQUIRE_MESSAGE(metadata != nullptr, "the new texture has no metadata");
			CHECK_MESSAGE(metadata->SourceHash != 0, "the source hash was not recorded");

			fixture.Stop();
		}

		TEST_CASE("Asset: handle survives rename")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			const std::filesystem::path assetsDirectory = assets.GetAssetsDirectory();
			const std::filesystem::path source = assetsDirectory / "Textures" / "Checker_256.png";
			const Result<void> copied = FileSystem::Copy(TestDataFile("Textures/Checker_256.png"), source, true);
			REQUIRE_MESSAGE(copied.IsOk(), "the test texture could not be copied into Assets");
			assets.Refresh();

			const AssetHandle handle = assets.FindAssetByPath("Textures/Checker_256.png");
			CHECK_MESSAGE(handle.IsValid(), "the texture was not registered");
			if (!handle.IsValid())
			{
				fixture.Stop();
				return;
			}

			// A scene that references the texture by handle, the only form a
			// scene stores a reference in (05-ECS-Scene.md section 5.4).
			const std::filesystem::path scenePath = assetsDirectory / "Scenes" / "Referring.scene";
			Json::Document skyLight = Json::Document::object();
			skyLight["Environment"] = AssetHandleToString(handle);
			Json::Document skyComponents = Json::Document::object();
			skyComponents["SkyLight"] = std::move(skyLight);
			Json::Document entity = Json::Document::object();
			entity["ID"] = UUID().ToString();
			entity["Name"] = "Sky Light";
			entity["Parent"] = nullptr;
			entity["Components"] = std::move(skyComponents);
			Json::Document entities = Json::Document::array();
			entities.push_back(entity);
			Json::Document scene = Json::Document::object();
			scene["Format"] = "Scene";
			scene["Version"] = 1;
			scene["Name"] = "Referring";
			scene["Settings"] = Json::Document::object();
			scene["Entities"] = std::move(entities);
			const Result<void> sceneWritten = Json::WriteFile(scenePath, scene);
			REQUIRE_MESSAGE(sceneWritten.IsOk(), "the referring scene could not be written");

			// The file and its .meta are renamed together, exactly as a move in
			// the file manager or `MoveAsset` does (04-AssetSystem.md section
			// 4.1: the handle is stable across renames and moves).
			const std::filesystem::path renamedSource = assetsDirectory / "Textures" / "CheckerMoved.png";
			const std::filesystem::path renamedMeta = MetaPathFor(renamedSource);
			const Result<void> movedSource = FileSystem::Move(source, renamedSource);
			REQUIRE_MESSAGE(movedSource.IsOk(), "the texture could not be renamed");
			const Result<void> movedMeta = FileSystem::Move(MetaPathFor(source), renamedMeta);
			REQUIRE_MESSAGE(movedMeta.IsOk(), "the meta could not be renamed");

			assets.Refresh();

			// The handle is unchanged and now answers for the new path.
			CHECK_MESSAGE(
				assets.FindAssetByPath("Textures/CheckerMoved.png") == handle, "the renamed texture is not registered under its new path");
			CHECK_MESSAGE(assets.FindAssetByPath("Textures/Checker_256.png") == AssetHandle(0), "the old path still resolves");
			CHECK_MESSAGE(assets.IsAssetHandleValid(handle), "the handle is no longer registered");
			const AssetMetadata* metadata = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(metadata != nullptr, "the renamed asset has no metadata");
			CHECK_MESSAGE(metadata->Path == "Textures/CheckerMoved.png", "the metadata still points at the old path");
			// The .meta travelled with the file, so it still records the same
			// handle.
			CHECK_MESSAGE(MetaHandle(renamedMeta) == AssetHandleToString(handle), "the renamed meta does not record the original handle");

			// The scene's reference still resolves: it stores the handle, and
			// the handle still finds the asset.
			const Result<Json::Document> sceneDocument = Json::ParseFile(scenePath);
			REQUIRE_MESSAGE(sceneDocument.IsOk(), "the referring scene could not be read back");
			const Result<std::string> stored =
				Json::ToString(sceneDocument.GetValue()["Entities"][0]["Components"]["SkyLight"]["Environment"], "Environment");
			REQUIRE_MESSAGE(stored.IsOk(), "the scene no longer stores the reference");
			CHECK_MESSAGE(stored.GetValue() == AssetHandleToString(handle), "the scene's reference is not the texture's handle");
			CHECK_MESSAGE(assets.FindAssetByPath("Textures/CheckerMoved.png") == handle, "the handle the scene stores no longer resolves");

			fixture.Stop();
		}

		// Section 4.4 step 3 reads the source path, and 4.1 lets a move change the
		// registry's path while that read is on a worker. The error the read then
		// returns is about a path the asset never had, so it must not fail the
		// asset: the entry goes back to the queue and is imported from where it is
		// now. `Rpc: asset.move succeeds` walks into this window by luck; here the
		// window is held shut from the outside.
		TEST_CASE("Asset: a move during an import imports the new path")
		{
			GpuTestContext gpu;
			REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

			const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
			Basalt::VirtualFileSystem fileSystem;
			const Basalt::Result<void> mounted = fileSystem.MountDirectory("engine", executableDirectory, false);
			if (mounted.IsError()) FAIL(mounted.GetError().Message);
			Basalt::ShaderLibrary shaders(gpu.GetGraphicsDevice().GetDevice(), &fileSystem);

			const Basalt::Result<Basalt::Ref<Basalt::Editor::Project>> project =
				Basalt::Editor::Project::New(gpu.GetTempDirectory() / "MovedWhileImporting", "MovedWhileImporting");
			if (project.IsError()) FAIL(project.GetError().Message);
			REQUIRE(project.IsOk());

			// One worker, and a task that waits on the gate below takes it, so the
			// import queued behind it is still in flight when the asset moves.
			// Destroyed last, after the manager has shut the pool down.
			Basalt::ThreadPool pool(1);
			DrivenAssetManager assets;
			const Basalt::Result<void> initialised = assets.Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice(), &shaders);
			if (initialised.IsError()) FAIL(initialised.GetError().Message);
			REQUIRE(initialised.IsOk());

			Json::Document material = Json::Document::object();
			material["Format"] = "Material";
			material["Version"] = 1;
			const std::filesystem::path source = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("I.mat");
			const Result<void> wrote = Json::WriteFile(source, material);
			REQUIRE_MESSAGE(wrote.IsOk(), "the material could not be written");
			assets.Refresh();
			const AssetHandle handle = assets.FindAssetByPath("Materials/I.mat");
			REQUIRE_MESSAGE(handle.IsValid(), "the scan did not register the material");

			std::promise<void> gate;
			std::future<void> blocker = pool.Submit([&gate] { gate.get_future().wait(); });

			// Starts the import. It queues behind the gate, so nothing of it runs
			// until the gate opens, and the entry sits in Importing.
			assets.UpdateImports();

			// The move: file and .meta together, then a scan that puts the registry
			// back in step (4.1).
			const std::filesystem::path movedTo = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("J.mat");
			const Result<void> moveResult = assets.MoveSource(source, movedTo);
			if (moveResult.IsError()) FAIL(moveResult.GetError().Message);
			REQUIRE(moveResult.IsOk());

			// The gate opens: the queued import runs against the path it started
			// with, which no longer exists, and fails.
			gate.set_value();
			blocker.wait();
			// One worker and a queue, so a task submitted behind the import is a
			// barrier: by the time it runs, the import has.
			pool.Submit([] {}).wait();

			// The pump is where a failed import is reported. It must not report
			// this one: TestEnvironment fails the case on an Error log it did not
			// declare, which is what the step-6 branch writes.
			assets.UpdateImports();

			const AssetMetadata* metadata = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(metadata != nullptr, "the moved asset is no longer registered");
			CHECK_MESSAGE(metadata->State != AssetState::Failed, "an import of a path the asset left behind failed it");

			// The next update finds the entry waiting and imports it where it is
			// now, so the move costs a frame rather than the asset. That import is
			// a job on the pool like any other, so pump until it lands.
			AssetState state = AssetState::Importing;
			for (int attempt = 0; attempt < 200; ++attempt)
			{
				assets.UpdateImports();
				const AssetMetadata* entry = assets.GetMetadata(handle);
				state = entry == nullptr ? AssetState::Missing : entry->State;
				if (state != AssetState::Importing) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			CHECK_MESSAGE(state == AssetState::Loaded, "the asset was not imported from its new path");
			metadata = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(metadata != nullptr, "the moved asset is no longer registered");
			CHECK_MESSAGE(metadata->Path == "Materials/J.mat", "the registry did not follow the move");
			CHECK_MESSAGE(assets.GetAsset<Material>(handle) != nullptr, "the imported material is null");
		}

		// Section 4.4 step 7 reports a failed import, and a delete that lands while
		// the import is on a worker makes that import fail with "file not found".
		// The entry already says Missing by then, which is the truth about it, so
		// there is no failure to report -- the same reasoning that keeps
		// ImportAsyncInternal from starting an import of a Missing entry at all.
		// `Rpc: asset.delete succeeds` walks into this window by luck; here the
		// window is held shut from the outside.
		TEST_CASE("Asset: a delete during an import is not an import failure")
		{
			GpuTestContext gpu;
			REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

			const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
			Basalt::VirtualFileSystem fileSystem;
			const Basalt::Result<void> mounted = fileSystem.MountDirectory("engine", executableDirectory, false);
			if (mounted.IsError()) FAIL(mounted.GetError().Message);
			Basalt::ShaderLibrary shaders(gpu.GetGraphicsDevice().GetDevice(), &fileSystem);

			const Basalt::Result<Basalt::Ref<Basalt::Editor::Project>> project =
				Basalt::Editor::Project::New(gpu.GetTempDirectory() / "DeletedWhileImporting", "DeletedWhileImporting");
			if (project.IsError()) FAIL(project.GetError().Message);
			REQUIRE(project.IsOk());

			// One worker and a task that waits on the gate below, exactly as in the
			// move case above: the import queued behind the gate is still in flight
			// when the asset is deleted. Destroyed last, after the pool shut down.
			Basalt::ThreadPool pool(1);
			DrivenAssetManager assets;
			const Basalt::Result<void> initialised = assets.Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice(), &shaders);
			if (initialised.IsError()) FAIL(initialised.GetError().Message);
			REQUIRE(initialised.IsOk());

			Json::Document material = Json::Document::object();
			material["Format"] = "Material";
			material["Version"] = 1;
			const std::filesystem::path source = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("I.mat");
			const Result<void> wrote = Json::WriteFile(source, material);
			REQUIRE_MESSAGE(wrote.IsOk(), "the material could not be written");
			assets.Refresh();
			const AssetHandle handle = assets.FindAssetByPath("Materials/I.mat");
			REQUIRE_MESSAGE(handle.IsValid(), "the scan did not register the material");

			std::promise<void> gate;
			std::future<void> blocker = pool.Submit([&gate] { gate.get_future().wait(); });

			// Starts the import. It queues behind the gate, so nothing of it runs
			// until the gate opens, and the entry sits in Importing.
			assets.UpdateImports();

			// The delete: the source and its .meta leave together, which is what
			// TrashSource does, and the scan that follows marks the entry Missing.
			const Result<void> removedSource = FileSystem::Remove(source);
			REQUIRE_MESSAGE(removedSource.IsOk(), "the source could not be deleted");
			const Result<void> removedMeta = FileSystem::Remove(MetaPathFor(source));
			REQUIRE_MESSAGE(removedMeta.IsOk(), "the meta could not be deleted");
			assets.Refresh();

			const AssetMetadata* beforePump = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(beforePump != nullptr, "the deleted asset is no longer registered");
			CHECK_MESSAGE(beforePump->State == AssetState::Missing, "the scan did not mark the deleted asset Missing");

			// The gate opens: the queued import runs against a path that is gone and
			// fails. A barrier on the single worker means the import has run by the
			// time the next pump looks at it.
			gate.set_value();
			blocker.wait();
			pool.Submit([] {}).wait();

			// The pump is where a failed import is reported. It must not report this
			// one: TestEnvironment fails the case on an Error log it did not declare,
			// which is what the step-6 branch writes.
			assets.UpdateImports();

			const AssetMetadata* metadata = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(metadata != nullptr, "the deleted asset is no longer registered");
			CHECK_MESSAGE(metadata->State == AssetState::Missing, "a failed import of a deleted source overwrote Missing");
		}

		TEST_CASE("Asset: orphaned meta is reported")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			const std::filesystem::path source = assets.GetAssetsDirectory() / "Materials" / "Brass.mat";
			WriteTextFile(source, "{}");
			assets.Refresh();

			const AssetHandle handle = assets.FindAssetByPath("Materials/Brass.mat");
			CHECK_MESSAGE(handle.IsValid(), "the material was not registered");
			if (!handle.IsValid())
			{
				fixture.Stop();
				return;
			}

			// The source is deleted; the .meta stays on disk (04-AssetSystem.md
			// section 4.7 step 8: the user may be mid-move).
			const Result<void> removed = FileSystem::Remove(source);
			REQUIRE_MESSAGE(removed.IsOk(), "the source could not be deleted");

			const AssetRefreshResult result = assets.Refresh();

			CHECK_MESSAGE(std::find(result.Removed.begin(), result.Removed.end(), handle) != result.Removed.end(),
				"the orphaned meta was not reported under Removed");
			CHECK_MESSAGE(FileSystem::Exists(MetaPathFor(source)), "the orphaned meta was deleted");
			const AssetMetadata* missing = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(missing != nullptr, "the missing asset lost its metadata");
			CHECK_MESSAGE(missing->State == AssetState::Missing, "the missing asset is not marked Missing");

			fixture.Stop();
		}

		TEST_CASE("Asset: derived data cache hit miss and corruption")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());

			EditorAssetManager& assets = fixture.GetAssets();
			const std::filesystem::path source = assets.GetAssetsDirectory() / "Textures" / FileSystem::FromUtf8("Checker_256.png");
			const Result<void> copied = FileSystem::Copy(TestDataFile("Textures/Checker_256.png"), source, false);
			REQUIRE_MESSAGE(copied.IsOk(), "the test texture could not be copied into Assets");

			const AssetRefreshResult refresh = assets.Refresh();
			REQUIRE_MESSAGE(refresh.Added.size() == 1, "the scan did not register the texture");
			const AssetHandle handle = refresh.Added.front();

			// Section 4.5: the entry lives in the project's own Cache folder.
			DerivedDataCache& cache = assets.GetDerivedDataCache();
			CHECK_MESSAGE(cache.GetDirectory() ==
					assets.GetProject().GetDirectory() / FileSystem::FromUtf8("Cache") / FileSystem::FromUtf8("DerivedData"),
				"the cache is not rooted in the project's Cache folder");

			// An importer stand-in: it runs only when the cache misses, which is
			// what the row asserts. M4.5 replaces it with the real importers.
			uint32_t importerRuns = 0;
			const auto import = [&](uint64_t key)
			{
				std::vector<DerivedDataBlob> blobs;
				const DerivedDataReadResult state = cache.Read(key, blobs);
				if (state == DerivedDataReadResult::Hit)
				{
					CHECK_MESSAGE(blobs.size() == 1, "a cache hit returned the wrong number of blobs");
					return state;
				}
				++importerRuns;
				std::vector<DerivedDataBlob> generated;
				DerivedDataBlob blob;
				blob.Handle = handle;
				blob.Type = AssetType::Texture2D;
				blob.Data = std::vector<uint8_t>(64, 0x5a);
				generated.push_back(blob);
				const Result<void> written = cache.Write(key, generated);
				CHECK_MESSAGE(written.IsOk(), "the entry could not be written");
				return state;
			};

			// The key of one importer version for this source, with the settings
			// of a freshly created `.meta`.
			const Result<uint64_t> sourceHashResult = FileSystem::HashFile(source);
			const uint64_t sourceHash = sourceHashResult.IsOk() ? sourceHashResult.GetValue() : 0;
			REQUIRE_MESSAGE(sourceHash != 0, "the source has no hash");
			DerivedDataKeyInputs inputs;
			inputs.Type = AssetType::Texture2D;
			inputs.ImporterVersion = 1;
			inputs.SourceHash = sourceHash;
			inputs.SettingsJson = "{}";
			const uint64_t key = ComputeDerivedDataKey(inputs);

			// First import: a miss, then the importer runs and stores the blob.
			CHECK(import(key) == DerivedDataReadResult::Miss);
			CHECK_MESSAGE(importerRuns == 1, "the first import did not run the importer");

			const std::filesystem::path entryPath = DerivedDataPathFor(cache.GetDirectory(), key);
			REQUIRE_MESSAGE(FileSystem::Exists(entryPath), "the entry was not written");
			// The folder is the first two hex digits of the key and the file name
			// the whole key.
			const std::string expectedName = fmt::format("{:016x}.bin", key);
			CHECK_MESSAGE(FileSystem::ToUtf8(entryPath.filename()) == expectedName, "the entry file is not named after its key");
			CHECK_MESSAGE(FileSystem::ToUtf8(entryPath.parent_path().filename()) == expectedName.substr(0, 2),
				"the entry is not in its two-digit folder");
			// An atomic write leaves no temporary file next to the entry.
			CHECK_MESSAGE(!FileSystem::Exists(FileSystem::FromUtf8(FileSystem::ToUtf8(entryPath) + ".tmp")),
				"the atomic write left a temporary file behind");

			// Second import of an unchanged asset: a hit, and the importer does
			// not run.
			CHECK(import(key) == DerivedDataReadResult::Hit);
			CHECK_MESSAGE(importerRuns == 1, "the second import ran the importer despite the cache hit");

			// Every field of the key changes it (section 4.5's table).
			{
				DerivedDataKeyInputs changedSettings = inputs;
				changedSettings.SettingsJson = "{\"FlipY\":true}";
				CHECK_MESSAGE(ComputeDerivedDataKey(changedSettings) != key, "the settings are not part of the key");

				DerivedDataKeyInputs changedSource = inputs;
				changedSource.SourceHash = sourceHash + 1;
				CHECK_MESSAGE(ComputeDerivedDataKey(changedSource) != key, "the source hash is not part of the key");

				DerivedDataKeyInputs changedImporter = inputs;
				changedImporter.ImporterVersion = 2;
				CHECK_MESSAGE(ComputeDerivedDataKey(changedImporter) != key, "the importer version is not part of the key");

				DerivedDataKeyInputs changedType = inputs;
				changedType.Type = AssetType::Material;
				CHECK_MESSAGE(ComputeDerivedDataKey(changedType) != key, "the asset type is not part of the key");

				DerivedDataKeyInputs changedSubAssets = inputs;
				changedSubAssets.SubAssetMapJson = "{}";
				CHECK_MESSAGE(ComputeDerivedDataKey(changedSubAssets) != key, "the sub-asset map is not part of the key");

				// The same key every time: the cache has to be stable across runs.
				CHECK_MESSAGE(ComputeDerivedDataKey(inputs) == key, "the key is not deterministic");
			}

			// A changed setting misses.
			DerivedDataKeyInputs nextSettings = inputs;
			const std::string nextSettingsJson = "{\"FlipY\":true}";
			nextSettings.SettingsJson = nextSettingsJson;
			CHECK(import(ComputeDerivedDataKey(nextSettings)) == DerivedDataReadResult::Miss);
			CHECK_MESSAGE(importerRuns == 2, "the changed setting reused the cached entry");

			// Corrupt the entry of the unchanged asset: the read reports it, the
			// file is deleted, one Warn is logged, and the import runs again.
			Result<std::vector<uint8_t>> entryBytes = FileSystem::ReadBytes(entryPath);
			REQUIRE_MESSAGE(entryBytes.IsOk(), "the entry could not be read");
			std::vector<uint8_t> corrupted = entryBytes.GetValue();
			REQUIRE_MESSAGE(corrupted.size() > 24, "the entry is too short to corrupt");
			// Flip a byte inside the last blob rather than in the header, so the
			// magic, version and key checks still pass and only the blob hash can
			// catch it.
			corrupted.back() = static_cast<uint8_t>(corrupted.back() ^ 0xff);
			const Result<void> rewritten = FileSystem::WriteBytes(entryPath, corrupted);
			REQUIRE_MESSAGE(rewritten.IsOk(), "the entry could not be corrupted");

			const size_t warningsBefore = CountWarns(fixture, "Derived-data entry .* is corrupt; regenerating");
			std::vector<DerivedDataBlob> blobs;
			CHECK(cache.Read(key, blobs) == DerivedDataReadResult::Corrupt);
			CHECK_MESSAGE(!FileSystem::Exists(entryPath), "the corrupt entry was not deleted");
			CHECK_MESSAGE(CountWarns(fixture, "Derived-data entry .* is corrupt; regenerating") == warningsBefore + 1,
				"the corruption was not reported with exactly one Warn");

			// The import runs again and the regenerated entry reads back.
			CHECK(import(key) == DerivedDataReadResult::Miss);
			CHECK_MESSAGE(importerRuns == 3, "the corrupt entry did not cause a re-import");
			CHECK(import(key) == DerivedDataReadResult::Hit);
			CHECK_MESSAGE(importerRuns == 3, "the regenerated entry did not hit");

			// The other checks of section 4.5 catch a wrong magic and a
			// truncated header, and delete the entry the same way.
			{
				std::vector<uint8_t> badMagic = entryBytes.GetValue();
				badMagic[0] = static_cast<uint8_t>('X');
				const Result<void> writtenBadMagic = FileSystem::WriteBytes(entryPath, badMagic);
				REQUIRE_MESSAGE(writtenBadMagic.IsOk(), "the entry could not be rewritten");
				std::vector<DerivedDataBlob> ignored;
				CHECK(cache.Read(key, ignored) == DerivedDataReadResult::Corrupt);
				CHECK_MESSAGE(!FileSystem::Exists(entryPath), "the entry with the wrong magic was not deleted");

				std::vector<uint8_t> truncated = entryBytes.GetValue();
				truncated.resize(10);
				const Result<void> writtenTruncated = FileSystem::WriteBytes(entryPath, truncated);
				REQUIRE_MESSAGE(writtenTruncated.IsOk(), "the entry could not be truncated");
				CHECK(cache.Read(key, ignored) == DerivedDataReadResult::Corrupt);
				CHECK_MESSAGE(!FileSystem::Exists(entryPath), "the truncated entry was not deleted");
			}

			// Clear deletes every entry file, and deleting the folder is always
			// safe (section 4.5).
			const Result<std::vector<DirectoryEntry>> before = FileSystem::ListDirectory(cache.GetDirectory(), true);
			REQUIRE_MESSAGE(before.IsOk(), "the cache folder could not be listed");
			size_t entryFileCount = 0;
			for (const DirectoryEntry& entry : before.GetValue())
			{
				if (!entry.IsDirectory) ++entryFileCount;
			}
			REQUIRE_MESSAGE(entryFileCount > 0, "the cache holds no entry");

			const Result<uint32_t> cleared = cache.Clear();
			REQUIRE_MESSAGE(cleared.IsOk(), "the cache could not be cleared");
			CHECK_MESSAGE(cleared.GetValue() == entryFileCount, "Clear did not remove every entry file");
			// Clearing an already empty folder is not an error (section 4.5).
			const Result<uint32_t> clearedAgain = cache.Clear();
			CHECK_MESSAGE(clearedAgain.IsOk(), "clearing an empty cache failed");
			CHECK_MESSAGE(clearedAgain.GetValue() == 0, "clearing an empty cache removed something");
			std::vector<DerivedDataBlob> afterClear;
			CHECK(cache.Read(key, afterClear) == DerivedDataReadResult::Miss);

			fixture.Stop();
		}

		TEST_CASE("Asset: texture mips are correct")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			const std::filesystem::path source = assets.GetAssetsDirectory() / "Textures" / FileSystem::FromUtf8("Checker_256.png");
			const Result<void> copied = FileSystem::Copy(TestDataFile("Textures/Checker_256.png"), source, false);
			REQUIRE_MESSAGE(copied.IsOk(), "the test texture could not be copied into Assets");

			const AssetRefreshResult refresh = assets.Refresh();
			REQUIRE_MESSAGE(refresh.Added.size() == 1, "the scan did not register the texture");
			const AssetHandle handle = refresh.Added.front();

			// Section 4.3.1: the frame loop runs the CPU part of the import on
			// the worker pool and finishes it on the main thread, so the test
			// ticks until the imported object is in the cache. The deadline keeps
			// a hung import from stalling the suite forever. Sleeping first and
			// stepping a few frames per pass keeps the wait short and the frame
			// count low; the decode itself takes a handful of milliseconds.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (!assets.IsAssetLoaded(handle) && std::chrono::steady_clock::now() < deadline)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				fixture.Tick(4);
			}
			CHECK_MESSAGE(assets.IsAssetLoaded(handle), "the imported texture is not in the object cache");
			CHECK_MESSAGE(assets.IsIdle(), "an import is still running after the texture is cached");
			Ref<Texture2D> texture = assets.GetAsset<Texture2D>(handle);
			REQUIRE_MESSAGE(texture != nullptr, "the imported texture has no object");

			CHECK_MESSAGE(texture->GetWidth() == 256, "the texture is not 256 wide");
			CHECK_MESSAGE(texture->GetHeight() == 256, "the texture is not 256 high");
			CHECK_MESSAGE(texture->GetFormat() == TextureFormat::Rgba8Srgb, "a colour texture imported as the wrong format");

			// Section 4.4.2 step 5: a 256x256 texture has nine levels, each half
			// the previous one in both dimensions.
			const std::vector<std::vector<uint8_t>>& mips = texture->GetMips();
			CHECK_MESSAGE(mips.size() == 9, "the mip chain has " << mips.size() << " levels, expected 9");
			for (uint32_t level = 0; level < 9; ++level)
			{
				const uint32_t expectedSize = 256u >> level;
				const std::pair<uint32_t, uint32_t> size = texture->GetMipSize(level);
				CHECK_MESSAGE(size.first == expectedSize, "level " << level << " is not " << expectedSize << " wide");
				CHECK_MESSAGE(size.second == expectedSize, "level " << level << " is not " << expectedSize << " high");
				if (level >= mips.size()) continue;
				const std::vector<uint8_t>& mip = mips[level];
				CHECK_MESSAGE(mip.size() == static_cast<size_t>(expectedSize) * expectedSize * 4u,
					"level " << level << " holds " << mip.size() << " bytes");
			}
			if (mips.size() != 9)
			{
				fixture.Stop();
				return;
			}

			// The base level is the decoded source, so its bytes are the sRGB
			// samples of the file.
			CHECK_MESSAGE(mips.front().size() == 256u * 256u * 4u, "the base level is not 256x256 RGBA");

			// Section 4.4.2: the chain is built in linear space, so the 1x1 level
			// is the linear average of every texel encoded back to sRGB.
			const std::vector<uint8_t>& top = mips.back();
			REQUIRE_MESSAGE(top.size() == 4, "the top level is not one RGBA texel");
			double redSum = 0.0;
			double greenSum = 0.0;
			double blueSum = 0.0;
			size_t texels = 0;
			for (size_t index = 0; index + 3 < mips.front().size(); index += 4)
			{
				for (uint32_t channel = 0; channel < 3; ++channel)
				{
					const double stored = static_cast<double>(mips.front()[index + channel]) / 255.0;
					// The standard sRGB transfer function.
					const double linear = stored <= 0.04045 ? stored / 12.92 : std::pow((stored + 0.055) / 1.055, 2.4);
					switch (channel)
					{
						case 0:
							redSum += linear;
							break;
						case 1:
							greenSum += linear;
							break;
						default:
							blueSum += linear;
							break;
					}
				}
				++texels;
			}
			REQUIRE_MESSAGE(texels == 256u * 256u, "the base level does not hold 65536 texels");

			const auto encodeSrgb = [](double linearValue)
			{
				const double clamped = std::clamp(linearValue, 0.0, 1.0);
				return clamped <= 0.0031308 ? clamped * 12.92 : 1.055 * std::pow(clamped, 1.0 / 2.4) - 0.055;
			};
			const double sums[3] = { redSum, greenSum, blueSum };
			for (uint32_t channel = 0; channel < 3; ++channel)
			{
				const double expected = encodeSrgb(sums[channel] / static_cast<double>(texels));
				const double actual = static_cast<double>(top[channel]) / 255.0;
				// One 8-bit step of slack: the importer averages in linear space
				// and rounds once on the way out.
				CHECK_MESSAGE(std::fabs(expected - actual) <= 1.0 / 255.0 + 1e-9,
					"channel " << channel << ": the 1x1 mip is " << actual << ", expected " << expected);
			}

			fixture.Stop();
		}

		// Section 4.4.5 and 4.2.2: a `.mat` file is read into the parameters, the
		// fields it leaves out keep their defaults and a value outside its range is
		// clamped with one Warn per field. A key the format does not have is a typo
		// in a file an agent wrote, so it warns and is ignored.
		TEST_CASE("Asset: material document defaults and validation")
		{
			// The watcher runs on a clock the test never advances: this test is
			// about the importer, and a scan arriving on its own would make the
			// warning counts below depend on the machine.
			FakeClock clock;
			HeadlessEditorFixture fixture;
			EditorFixtureOptions options = AssetTestOptions();
			options.FileClock = &clock;
			fixture.Start(options);
			EditorAssetManager& assets = fixture.GetAssets();

			Json::Document written = Json::Document::object();
			written["Format"] = "Material";
			written["Version"] = 1;
			written["BaseColor"] = Json::Document::array({ 2.0, -1.0, 0.5, 4.0 });
			written["Roughness"] = 2.0;
			written["Roughniss"] = 0.3; // a typo: the importer warns and ignores it
			const std::filesystem::path source = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("Probe.mat");
			const Result<void> wrote = Json::WriteFile(source, written);
			REQUIRE_MESSAGE(wrote.IsOk(), "the material file could not be written");

			// The file is written behind the editor's back so the importer, and not
			// the writer, is what validates it; the scan then picks it up.
			assets.Refresh();

			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Materials", std::chrono::seconds(1), stillWaiting);
			REQUIRE_MESSAGE(imported, "the material was not imported: " << stillWaiting);
			const AssetHandle handle = assets.FindAssetByPath("Materials/Probe.mat");
			REQUIRE_MESSAGE(handle.IsValid(), "the scan did not register the material");

			const Ref<Material> material = assets.GetAsset<Material>(handle);
			REQUIRE_MESSAGE(material != nullptr, "the imported material is null");
			const MaterialParameters& parameters = material->GetParameters();

			// Clamped, not rejected: the renderer must never see 2 or -1.
			CHECK_MESSAGE(std::fabs(parameters.BaseColor.r - 1.0f) < 1e-6f, "the red channel is " << parameters.BaseColor.r);
			CHECK_MESSAGE(std::fabs(parameters.BaseColor.g - 0.0f) < 1e-6f, "the green channel is " << parameters.BaseColor.g);
			CHECK_MESSAGE(std::fabs(parameters.BaseColor.b - 0.5f) < 1e-6f, "the blue channel is " << parameters.BaseColor.b);
			CHECK_MESSAGE(std::fabs(parameters.BaseColor.a - 1.0f) < 1e-6f, "the alpha channel is " << parameters.BaseColor.a);
			CHECK_MESSAGE(std::fabs(parameters.Roughness - 1.0f) < 1e-6f, "the roughness is " << parameters.Roughness);

			const size_t clamped = CountWarns(fixture, "clamped from");
			CHECK_MESSAGE(clamped == 4, "the clamped channels and values logged " << clamped << " Warns, expected 4");
			const size_t unknown = CountWarns(fixture, "unknown key 'Roughniss'");
			CHECK_MESSAGE(unknown == 1, "the typo was reported " << unknown << " times, expected 1");

			// Everything the file leaves out keeps the default of section 4.2.2.
			CHECK_MESSAGE(parameters.Shading == ShadingModel::Lit, "the shading model is not the default");
			CHECK_MESSAGE(parameters.Alpha == AlphaMode::Opaque, "the alpha mode is not the default");
			CHECK_MESSAGE(std::fabs(parameters.Metallic - 0.0f) < 1e-6f, "the metallic is not the default");
			CHECK_MESSAGE(std::fabs(parameters.NormalScale - 1.0f) < 1e-6f, "the normal scale is not the default");
			CHECK_MESSAGE(std::fabs(parameters.AlphaCutoff - 0.5f) < 1e-6f, "the alpha cutoff is not the default");
			CHECK_MESSAGE(parameters.DoubleSided == false, "double sided is not the default");
			CHECK_MESSAGE(glm::all(glm::equal(parameters.UVScale, glm::vec2(1.0f), 1e-6f)), "the UV scale is not the default");
			CHECK_MESSAGE(parameters.BaseColorMap == AssetHandle(0), "an absent map got a handle");

			// A document of the wrong format is refused rather than read as a
			// material: the error names the file and the format it found.
			fixture.ExpectLogError("Asset", "Import failed for", 1);
			Json::Document prefab = Json::Document::object();
			prefab["Format"] = "Prefab";
			prefab["Version"] = 1;
			const std::filesystem::path wrongSource = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("Wrong.mat");
			const Result<void> wroteWrong = Json::WriteFile(wrongSource, prefab);
			REQUIRE_MESSAGE(wroteWrong.IsOk(), "the second material file could not be written");
			assets.Refresh();

			AssetHandle wrong = AssetHandle(0);
			WaitUntil(
				std::chrono::seconds(30),
				[&]
				{
					wrong = assets.FindAssetByPath("Materials/Wrong.mat");
					const AssetMetadata* pending = wrong.IsValid() ? assets.GetMetadata(wrong) : nullptr;
					return pending != nullptr && pending->State == AssetState::Failed;
				},
				fixture);
			const AssetMetadata* metadata = wrong.IsValid() ? assets.GetMetadata(wrong) : nullptr;
			const bool failed = metadata != nullptr && metadata->State == AssetState::Failed;
			CHECK_MESSAGE(failed, "a document of the wrong format was imported as a material");
			if (metadata != nullptr)
			{
				CHECK_MESSAGE(metadata->LastError.find("Format") != std::string::npos,
					"the failure does not name the format: " << metadata->LastError);
			}

			fixture.Stop();
		}

		// 04-AssetSystem.md section 4.4.5: a scene is a JSON document the importer
		// validates and carries whole, and SceneSerializer turns it into a Scene on
		// load. Without this importer a `.scene` has no asset at all, which is why
		// `Scene.Load` could not resolve a scene in the editor.
		TEST_CASE("Asset: a scene imports as a scene asset")
		{
			FakeClock clock;
			HeadlessEditorFixture fixture;
			EditorFixtureOptions options = AssetTestOptions();
			options.FileClock = &clock;
			// Both refusals below log an Error, which a case fails on unless it
			// asked for it (13-Testing.md section 9.8.2).
			fixture.ExpectLogError("Asset", "a scene file's Format is not", 1);
			fixture.ExpectLogError("Asset", "is newer than this build reads", 1);
			fixture.Start(options);
			EditorAssetManager& assets = fixture.GetAssets();

			const auto writeScene = [&assets](const char* name, Json::Document document)
			{
				const std::filesystem::path source = assets.GetAssetsDirectory() / "Scenes" / FileSystem::FromUtf8(name);
				return Json::WriteFile(source, document);
			};

			Json::Document good = Json::Document::object();
			good["Format"] = "Scene";
			good["Version"] = 1;
			good["Name"] = "Probe";
			good["Settings"] = Json::Document::object();
			good["Entities"] = Json::Document::array();
			REQUIRE_MESSAGE(writeScene("Probe.scene", good).IsOk(), "the scene file could not be written");

			// Not a scene document: the importer refuses it rather than importing
			// something SceneSerializer could not read.
			Json::Document foreign = Json::Document::object();
			foreign["Format"] = "Material";
			foreign["Version"] = 1;
			REQUIRE_MESSAGE(writeScene("Foreign.scene", foreign).IsOk(), "the foreign file could not be written");

			// A version this build does not write is refused, not half-read.
			Json::Document future = good;
			future["Version"] = SceneSerializer::CurrentVersion + 1;
			REQUIRE_MESSAGE(writeScene("Future.scene", future).IsOk(), "the future file could not be written");

			assets.Refresh();
			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Scenes", std::chrono::seconds(2), stillWaiting);
			REQUIRE_MESSAGE(imported, "the scenes were not imported: " << stillWaiting);

			const AssetHandle handle = assets.FindAssetByPath("Scenes/Probe.scene");
			REQUIRE_MESSAGE(handle.IsValid(), "the scan did not register the scene");
			const Ref<SceneAsset> scene = assets.GetAsset<SceneAsset>(handle);
			REQUIRE_MESSAGE(scene != nullptr, "the imported scene asset is null");
			CHECK_MESSAGE(scene->GetDocument().contains("Name"), "the imported document lost its keys");
			CHECK_MESSAGE(scene->GetDocument()["Name"] == "Probe", "the imported document is not the file");
			CHECK_MESSAGE(scene->GetAssetType() == AssetType::Scene, "the asset is not a scene");

			for (const char* name : { "Scenes/Foreign.scene", "Scenes/Future.scene" })
			{
				const AssetHandle bad = assets.FindAssetByPath(name);
				REQUIRE_MESSAGE(bad.IsValid(), "the scan did not register " << name);
				const AssetMetadata* metadata = assets.GetMetadata(bad);
				REQUIRE_MESSAGE(metadata != nullptr, "no metadata for " << name);
				CHECK_MESSAGE(metadata->State == AssetState::Failed, name << " was not refused");
			}

			fixture.Stop();
		}

		// Section 4.4.8: a script is checked in a scratch Lua state, its
		// `Properties` table becomes the schema, and a script with errors still
		// imports because the editor has to be able to show them.
		TEST_CASE("Asset: script import extracts properties")
		{
			FakeClock clock;
			HeadlessEditorFixture fixture;
			EditorFixtureOptions options = AssetTestOptions();
			options.FileClock = &clock;
			fixture.Start(options);
			EditorAssetManager& assets = fixture.GetAssets();

			// The broken script reports its syntax error as one Error (section
			// 9.2.2), and the import itself succeeds.
			fixture.ExpectLogError("Asset", "Scripts/Broken.lua:", 1);

			const std::filesystem::path scripts = assets.GetAssetsDirectory() / "Scripts";
			for (const std::string_view file : { std::string_view("AllProperties.lua"), std::string_view("Broken.lua") })
			{
				const std::filesystem::path target = scripts / FileSystem::FromUtf8(file);
				const Result<void> copied = FileSystem::Copy(TestDataFile("Lua/" + std::string(file)), target, true);
				REQUIRE_MESSAGE(copied.IsOk(), "the test script '" << file << "' could not be copied into Assets");
			}
			// An unknown descriptor key warns and is ignored (section 4.4.8 step 5).
			WriteTextFile(scripts / FileSystem::FromUtf8("Typo.lua"),
				"local Typo = {}\nTypo.Properties = { Speed = { Type = \"Float\", Rang = 1 } }\nreturn Typo\n");

			assets.Refresh();

			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Scripts", std::chrono::seconds(10), stillWaiting);
			REQUIRE_MESSAGE(imported, "the scripts were not imported: " << stillWaiting);

			const auto findProperty = [](const std::vector<ScriptPropertyDesc>& properties, std::string_view name)
			{
				const auto found = std::find_if(
					properties.begin(), properties.end(), [name](const ScriptPropertyDesc& property) { return property.Name == name; });
				return found == properties.end() ? nullptr : &*found;
			};

			const AssetHandle handle = assets.FindAssetByPath("Scripts/AllProperties.lua");
			REQUIRE_MESSAGE(handle.IsValid(), "the scan did not register the script");
			const Ref<ScriptAsset> script = assets.GetAsset<ScriptAsset>(handle);
			REQUIRE_MESSAGE(script != nullptr, "the imported script is null");

			CHECK_MESSAGE(script->IsValid(), "a valid script was recorded as errored");
			CHECK_MESSAGE(script->GetChunkName() == "@Scripts/AllProperties.lua", "the chunk name is '" << script->GetChunkName() << "'");
			CHECK_FALSE_MESSAGE(script->GetSource().empty(), "the source did not reach the asset");

			const std::vector<ScriptPropertyDesc>& properties = script->GetProperties();
			// One property per type of 09-Scripting.md section 9.2.2.
			CHECK_MESSAGE(properties.size() == 19, "the schema has " << properties.size() << " properties, expected 19");
			CHECK_MESSAGE(std::is_sorted(properties.begin(), properties.end(),
							  [](const ScriptPropertyDesc& left, const ScriptPropertyDesc& right) { return left.Name < right.Name; }),
				"the schema is not sorted by name");

			const ScriptPropertyDesc* axis = findProperty(properties, "Axis");
			REQUIRE_MESSAGE(axis != nullptr, "the Vec3 property is missing");
			CHECK(axis->Type == ScriptPropertyType::Vec3);
			CHECK(axis->Tooltip == "The axis to spin around");
			REQUIRE(axis->Default.is_array());
			CHECK(axis->Default.size() == 3);
			CHECK(axis->Default.at(1) == 1.0);

			const ScriptPropertyDesc* count = findProperty(properties, "Count");
			REQUIRE_MESSAGE(count != nullptr, "the Int property is missing");
			CHECK(count->Type == ScriptPropertyType::Int);
			CHECK(count->Default == 5);
			REQUIRE(count->Min.has_value());
			REQUIRE(count->Max.has_value());
			CHECK(*count->Min == 0.0);
			CHECK(*count->Max == 10.0);

			const ScriptPropertyDesc* difficulty = findProperty(properties, "Difficulty");
			REQUIRE_MESSAGE(difficulty != nullptr, "the Enum property is missing");
			CHECK(difficulty->Type == ScriptPropertyType::Enum);
			CHECK(difficulty->EnumValues.size() == 3);
			CHECK(difficulty->Default == "Hard");

			const ScriptPropertyDesc* enabled = findProperty(properties, "Enabled");
			REQUIRE_MESSAGE(enabled != nullptr, "the Bool property is missing");
			CHECK(enabled->Type == ScriptPropertyType::Bool);
			CHECK(enabled->Default == true);

			const ScriptPropertyDesc* fov = findProperty(properties, "Fov");
			REQUIRE_MESSAGE(fov != nullptr, "the Float property is missing");
			CHECK(fov->Type == ScriptPropertyType::Float);
			CHECK(fov->Default == 2.5);
			REQUIRE(fov->Min.has_value());
			CHECK(*fov->Min == 10.0);

			const ScriptPropertyDesc* label = findProperty(properties, "Label");
			REQUIRE_MESSAGE(label != nullptr, "the String property is missing");
			CHECK(label->Default == "Hello");

			const ScriptPropertyDesc* offset = findProperty(properties, "Offset");
			REQUIRE_MESSAGE(offset != nullptr, "the Vec2 property is missing");
			CHECK(offset->Default.size() == 2);

			const ScriptPropertyDesc* corners = findProperty(properties, "Corners");
			REQUIRE_MESSAGE(corners != nullptr, "the Vec4 property is missing");
			CHECK(corners->Default.size() == 4);

			const ScriptPropertyDesc* tint = findProperty(properties, "Tint");
			REQUIRE_MESSAGE(tint != nullptr, "the Color property is missing");
			CHECK(tint->Type == ScriptPropertyType::Color);
			CHECK(tint->Default.size() == 4);
			CHECK(tint->Default.at(1) == 0.5);

			const ScriptPropertyDesc* rotation = findProperty(properties, "Rotation");
			REQUIRE_MESSAGE(rotation != nullptr, "the Quat property is missing");
			CHECK(rotation->Type == ScriptPropertyType::Quat);
			REQUIRE(rotation->Default.is_array());
			CHECK(rotation->Default.at(3) == 1.0);

			// Entity and the asset types take no default (section 9.2.2).
			for (const auto& expected : {
					 std::pair<std::string_view, ScriptPropertyType>{ "Target", ScriptPropertyType::Entity         },
					 std::pair<std::string_view, ScriptPropertyType>{ "Prefab", ScriptPropertyType::Prefab         },
					 std::pair<std::string_view, ScriptPropertyType>{ "Stage",  ScriptPropertyType::Scene          },
					 std::pair<std::string_view, ScriptPropertyType>{ "Skin",   ScriptPropertyType::Material       },
					 std::pair<std::string_view, ScriptPropertyType>{ "Body",   ScriptPropertyType::Mesh           },
					 std::pair<std::string_view, ScriptPropertyType>{ "Decal",  ScriptPropertyType::Texture        },
					 std::pair<std::string_view, ScriptPropertyType>{ "Cue",    ScriptPropertyType::AudioClip      },
					 std::pair<std::string_view, ScriptPropertyType>{ "Face",   ScriptPropertyType::Font           },
					 std::pair<std::string_view, ScriptPropertyType>{ "Sky",    ScriptPropertyType::EnvironmentMap }
            })
			{
				const ScriptPropertyDesc* property = findProperty(properties, expected.first);
				REQUIRE_MESSAGE(property != nullptr, "the property is missing: " << expected.first);
				CHECK_MESSAGE(property->Type == expected.second, "the wrong type for " << expected.first);
				CHECK_MESSAGE(property->Default.is_null(), "a default for " << expected.first);
				const bool unbounded = !property->Min.has_value() && !property->Max.has_value();
				CHECK_MESSAGE(unbounded, "a range for " << expected.first);
			}

			// Section 4.4.8 step 6: the broken script imports too, with its error.
			const AssetHandle brokenHandle = assets.FindAssetByPath("Scripts/Broken.lua");
			CHECK_MESSAGE(brokenHandle.IsValid(), "the scan did not register the broken script");
			const Ref<ScriptAsset> broken = assets.GetAsset<ScriptAsset>(brokenHandle);
			REQUIRE_MESSAGE(broken != nullptr, "the broken script is null");
			CHECK_FALSE_MESSAGE(broken->IsValid(), "a script with a syntax error is valid");
			const std::vector<ScriptError>& errors = broken->GetErrors();
			REQUIRE_MESSAGE(errors.size() == 1, "the broken script has " << errors.size() << " errors, expected 1");
			CHECK_MESSAGE(errors.front().Line > 0, "the error has no line number");
			CHECK_FALSE_MESSAGE(errors.front().Message.empty(), "the error has no message");
			CHECK_FALSE_MESSAGE(broken->GetSource().empty(), "the source of a broken script was dropped");

			const size_t unknown = CountWarns(fixture, "unknown key 'Rang'");
			CHECK_MESSAGE(unknown == 1, "the unknown key was reported " << unknown << " times, expected 1");

			fixture.Stop();
		}

		// Section 4.4.7 and the row of section 13.3.1 that names it: the font
		// becomes a signed-distance atlas with metrics, glyph table and kerning,
		// and a file that is not a font fails the import.
		TEST_CASE("Asset: font import builds sdf atlas")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			const std::filesystem::path source = assets.GetAssetsDirectory() / "Fonts" / FileSystem::FromUtf8("TestFont.ttf");
			const Result<void> copied = FileSystem::Copy(TestDataFile("Fonts/TestFont.ttf"), source, false);
			REQUIRE_MESSAGE(copied.IsOk(), "the test font could not be copied into Assets");

			const AssetRefreshResult refresh = assets.Refresh();
			REQUIRE_MESSAGE(refresh.Added.size() == 1, "the scan did not register the font");

			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Fonts", std::chrono::seconds(60), stillWaiting);
			REQUIRE_MESSAGE(imported, "the font was not imported: " << stillWaiting);

			const AssetHandle handle = assets.FindAssetByPath("Fonts/TestFont.ttf");
			REQUIRE_MESSAGE(handle.IsValid(), "the scan did not register the font");
			const Ref<Font> font = assets.GetAsset<Font>(handle);
			REQUIRE_MESSAGE(font != nullptr, "the imported font is null");

			// Section 4.4.1's Font row: no settings in the .meta means the
			// defaults, and a blob round trip keeps them (section 4.6.2).
			CHECK_MESSAGE(font->GetGlyphPixelSize() == 48.0f, "the glyph size is " << font->GetGlyphPixelSize());
			CHECK_MESSAGE(font->GetSdfSpread() == 8.0f, "the SDF spread is " << font->GetSdfSpread());

			// Step 2's metrics. Inter is scaled to a 48-pixel em, so its line
			// height is 48 pixels whatever the units-per-em is.
			const float lineHeight = font->GetLineHeight();
			CHECK_MESSAGE(std::fabs(lineHeight - 48.0f) < 0.01f, "the line height is " << lineHeight);
			const float ascent = font->GetAscent();
			const float descent = font->GetDescent();
			CHECK_MESSAGE(ascent > 0.0f, "the ascent is " << ascent);
			CHECK_MESSAGE(descent < 0.0f, "the descent is " << descent);

			// Step 4: a power-of-two atlas of at most 2048 on a side, and the
			// pixel buffer matches its declared size.
			const uint32_t width = font->GetAtlasWidth();
			const uint32_t height = font->GetAtlasHeight();
			const bool withinBudget = width <= 2048 && height <= 2048;
			CHECK_MESSAGE(withinBudget, "the atlas is " << width << "x" << height);
			const bool startsAtLeast = width >= 256 && height >= 256;
			CHECK_MESSAGE(startsAtLeast, "the atlas is " << width << "x" << height << ", below the 256 start");
			const std::span<const uint8_t> atlas = font->GetAtlasPixels();
			const size_t expectedBytes = static_cast<size_t>(width) * height;
			CHECK_MESSAGE(atlas.size() == expectedBytes, "the atlas holds " << atlas.size() << " bytes for " << width << "x" << height);
			if (atlas.size() != expectedBytes)
			{
				fixture.Stop();
				return;
			}

			// Section 13.3.1: every code point of the Latin-1 charset the font
			// maps, with a positive advance. Inter has no soft hyphen (U+00AD);
			// a font may omit any code point it does not draw and the importer
			// skips those (section 4.4.7 step 3).
			size_t present = 0;
			for (uint32_t codepoint = 0x20; codepoint <= 0xFF; ++codepoint)
			{
				if (codepoint > 0x7E && codepoint < 0xA0) continue; // C1 controls
				if (codepoint == 0xAD) continue;                    // soft hyphen
				const Glyph* glyph = font->GetGlyph(codepoint);
				const std::string where = std::format("U+{:04X}", codepoint);
				if (glyph == nullptr)
				{
					CHECK_MESSAGE(false, "the charset has no glyph for " << where);
					continue;
				}
				++present;
				CHECK_MESSAGE(glyph->Codepoint == codepoint, "the glyph of " << where << " is keyed as " << glyph->Codepoint);
				CHECK_MESSAGE(glyph->Advance > 0.0f, "the advance of " << where << " is " << glyph->Advance);
				const bool unitQuad =
					glyph->AtlasUV.x >= 0.0f && glyph->AtlasUV.y >= 0.0f && glyph->AtlasUV.z <= 1.0f && glyph->AtlasUV.w <= 1.0f;
				CHECK_MESSAGE(unitQuad, "the atlas rectangle of " << where << " is outside the atlas");
			}
			CHECK_MESSAGE(present == 190, "the font mapped " << present << " code points, expected 190");
			CHECK_MESSAGE(font->GetGlyphs().size() == 190, "the glyph table holds " << font->GetGlyphs().size() << " entries");

			// A space is drawn by no font and still has to be there: its metrics
			// are what make a text run advance.
			const Glyph* space = font->GetGlyph(0x20);
			REQUIRE_MESSAGE(space != nullptr, "the font has no space");
			CHECK_MESSAGE(space->Advance > 0.0f, "the space does not advance");
			const bool spaceHasNoInk = space->Size.x == 0.0f && space->Size.y == 0.0f;
			CHECK_MESSAGE(spaceHasNoInk, "the space claims a " << space->Size.x << "x" << space->Size.y << " quad");

			// Step 3's requirement: text falls back to '?', so it has to be real.
			const Glyph* question = font->GetGlyph(0x3F);
			REQUIRE_MESSAGE(question != nullptr, "the font has no '?'");
			const bool questionHasInk = question->Size.x > 0.0f && question->Size.y > 0.0f;
			CHECK_MESSAGE(questionHasInk, "'?' has a " << question->Size.x << "x" << question->Size.y << " quad");
			CHECK_MESSAGE(font->GetGlyph(0x1FF) == nullptr, "a code point outside the charset was imported");

			// Step 4's packer must not put two glyphs on top of each other. The
			// empty ones share (0,0,0,0), so they are not compared.
			size_t overlaps = 0;
			for (const auto& [leftKey, left] : font->GetGlyphs())
			{
				if (left.Size.x <= 0.0f) continue;
				for (const auto& [rightKey, right] : font->GetGlyphs())
				{
					if (rightKey <= leftKey || right.Size.x <= 0.0f) continue;
					const bool apart = left.AtlasUV.z <= right.AtlasUV.x || right.AtlasUV.z <= left.AtlasUV.x ||
						left.AtlasUV.w <= right.AtlasUV.y || right.AtlasUV.w <= left.AtlasUV.y;
					if (!apart) ++overlaps;
				}
			}
			CHECK_MESSAGE(overlaps == 0, "glyph rectangles overlap in " << overlaps << " pairs");

			// Step 3 stores a distance field: inside a glyph the value is above
			// the on-edge 128 and outside it is below.
			bool aboveEdge = false;
			bool belowEdge = false;
			const uint32_t left = static_cast<uint32_t>(question->AtlasUV.x * static_cast<float>(width));
			const uint32_t top = static_cast<uint32_t>(question->AtlasUV.y * static_cast<float>(height));
			const uint32_t glyphWidth = static_cast<uint32_t>(question->Size.x);
			const uint32_t glyphHeight = static_cast<uint32_t>(question->Size.y);
			for (uint32_t row = 0; row < glyphHeight; ++row)
			{
				for (uint32_t column = 0; column < glyphWidth; ++column)
				{
					const size_t index = static_cast<size_t>(top + row) * width + static_cast<size_t>(left + column);
					const uint8_t value = atlas[index];
					if (value > 128) aboveEdge = true;
					if (value < 128) belowEdge = true;
				}
			}
			CHECK_MESSAGE(aboveEdge, "'?' has no texel above the on-edge value");
			CHECK_MESSAGE(belowEdge, "'?' has no texel below the on-edge value");

			// Step 5: the pairs the font kerns, in pixels, keyed as section 4.2.2
			// says. 'To' is one of Inter's pairs; 'mm' is not one.
			const float toKerning = font->GetKerning('T', 'o');
			CHECK_MESSAGE(toKerning != 0.0f, "'To' carries no kerning");
			CHECK_MESSAGE(font->GetKerning('m', 'm') == 0.0f, "'mm' carries kerning");
			const auto kerning = font->GetKerning().find((static_cast<uint64_t>('T') << 32) | static_cast<uint64_t>('o'));
			CHECK_MESSAGE(kerning != font->GetKerning().end(), "the 'To' pair did not survive the blob");
			if (kerning != font->GetKerning().end())
			{
				CHECK_MESSAGE(std::fabs(kerning->second - toKerning) < 1e-6f, "the 'To' kerning changed on the round trip");
			}

			// A file that is not a font: step 1 fails, the entry is Failed and one
			// Error names the file. The valid font above is untouched by it.
			fixture.ExpectLogError("Asset", "Import failed for 'Fonts/NotAFont.ttf'", 1);
			const std::filesystem::path notAFont = assets.GetAssetsDirectory() / "Fonts" / FileSystem::FromUtf8("NotAFont.ttf");
			const std::vector<uint8_t> junk(64, 0x42);
			const Result<void> wroteJunk = FileSystem::WriteBytes(notAFont, junk);
			REQUIRE_MESSAGE(wroteJunk.IsOk(), "the junk font could not be written");
			assets.Refresh();

			AssetHandle failedFont = AssetHandle(0);
			WaitUntil(
				std::chrono::seconds(30),
				[&]
				{
					failedFont = assets.FindAssetByPath("Fonts/NotAFont.ttf");
					const AssetMetadata* pending = failedFont.IsValid() ? assets.GetMetadata(failedFont) : nullptr;
					return pending != nullptr && pending->State == AssetState::Failed;
				},
				fixture);
			const AssetMetadata* failedMetadata = failedFont.IsValid() ? assets.GetMetadata(failedFont) : nullptr;
			const bool failed = failedMetadata != nullptr && failedMetadata->State == AssetState::Failed;
			CHECK_MESSAGE(failed, "a file that is not a font imported as one");
			if (failedMetadata != nullptr)
			{
				const bool named = failedMetadata->LastError.find("font") != std::string::npos;
				CHECK_MESSAGE(named, "the failure does not name the font: " << failedMetadata->LastError);
			}
			const Ref<Font> stillGood = assets.GetAsset<Font>(handle);
			CHECK_MESSAGE(stillGood != nullptr, "the failed import took the good font with it");

			fixture.Stop();
		}

		// Section 4.4.6 and the row of section 13.3.1 that names it: an encoded
		// file becomes metadata, the samples stay in the file, and a file that is
		// not audio fails the import.
		TEST_CASE("Asset: audio import records metadata")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			// The four containers of one signal, the ten-second noise clip and a
			// file that is not audio at all.
			static const std::vector<std::string> Clips = { "Sine440_1s.wav", "Sine440_1s.ogg", "Sine440_1s.mp3", "Sine440_1s.flac",
				"Noise_10s.ogg" };
			size_t copied = 0;
			for (const std::string& name : Clips)
			{
				const std::filesystem::path source = TestDataFile("Audio/" + name);
				const std::filesystem::path target = assets.GetAssetsDirectory() / "Audio" / FileSystem::FromUtf8(name);
				const Result<void> result = FileSystem::Copy(source, target, false);
				REQUIRE_MESSAGE(result.IsOk(),
					"the test clip " << name << " could not be copied from " << FileSystem::ToUtf8(source) << " to "
									 << FileSystem::ToUtf8(target) << ": " << result.GetError().Message);
				++copied;
			}
			// A file with an audio extension and no audio in it.
			const std::filesystem::path broken = assets.GetAssetsDirectory() / "Audio" / FileSystem::FromUtf8("Broken.wav");
			const std::vector<uint8_t> junk(4096, 0x00);
			const Result<void> wroteJunk = FileSystem::WriteBytes(broken, junk);
			REQUIRE_MESSAGE(wroteJunk.IsOk(), "the broken clip could not be written");

			// The broken clip is scanned with the rest, so its Error is expected
			// before the first Refresh rather than before a second one.
			fixture.ExpectLogError("Asset", "Import failed for 'Audio/Broken.wav'", 1);
			const AssetRefreshResult refresh = assets.Refresh();
			CHECK_MESSAGE(refresh.Added.size() == copied + 1, "the scan registered " << refresh.Added.size() << " files, expected 6");

			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Audio", std::chrono::seconds(30), stillWaiting);
			CHECK_MESSAGE(imported, "the clips were not imported: " << stillWaiting);

			// Section 13.3.1's row: 1.0 s within a millisecond, mono, 48 kHz, in
			// every container. miniaudio trims the encoder delay, so the measured
			// length is the logical one and not the padded one.
			for (const std::string& name : Clips)
			{
				if (name == "Noise_10s.ogg") continue;
				const std::string path = "Audio/" + name;
				const AssetHandle handle = assets.FindAssetByPath(path);
				if (!handle.IsValid())
				{
					CHECK_MESSAGE(false, "the scan did not register " << path);
					continue;
				}
				const Ref<AudioClip> clip = assets.GetAsset<AudioClip>(handle);
				if (clip == nullptr)
				{
					CHECK_MESSAGE(false, path << " imported to nothing");
					continue;
				}
				CHECK_MESSAGE(std::fabs(clip->GetDuration() - 1.0f) < 0.001f, path << " is " << clip->GetDuration() << " seconds");
				CHECK_MESSAGE(clip->GetChannels() == 1, path << " has " << clip->GetChannels() << " channels");
				CHECK_MESSAGE(clip->GetSampleRate() == 48000, path << " runs at " << clip->GetSampleRate() << " Hz");
				// Section 4.4.1's AudioClip row: the clip points at its own file
				// through the VFS, and a second-long clip is decompressed.
				const std::string expectedVfs = "assets://" + path;
				CHECK_MESSAGE(clip->GetVfsPath() == expectedVfs, "the clip points at " << clip->GetVfsPath());
				const bool decompressed = clip->GetMode() == AudioClip::LoadMode::Decompress;
				CHECK_MESSAGE(decompressed, path << " streams although it is a second long");
			}

			// The same clip past the ten-second threshold, so Auto resolves to a
			// stream (section 4.4.6 step 4).
			const AssetHandle noise = assets.FindAssetByPath("Audio/Noise_10s.ogg");
			CHECK_MESSAGE(noise.IsValid(), "the scan did not register the noise clip");
			const Ref<AudioClip> longClip = assets.GetAsset<AudioClip>(noise);
			REQUIRE_MESSAGE(longClip != nullptr, "the noise clip imported to nothing");
			CHECK_MESSAGE(
				std::fabs(longClip->GetDuration() - 10.0f) < 0.005f, "the noise clip is " << longClip->GetDuration() << " seconds");
			const bool streaming = longClip->GetMode() == AudioClip::LoadMode::Stream;
			CHECK_MESSAGE(streaming, "a 10 s clip does not stream");

			// Section 4.4.6's last line: the blob is a few numbers, so the import
			// writes no derived-data entry.
			const std::filesystem::path cache = fixture.GetProjectDirectory() / "Cache" / "DerivedData";
			size_t entries = 0;
			if (std::filesystem::exists(cache))
			{
				for (const auto& entry : std::filesystem::recursive_directory_iterator(cache))
				{
					if (entry.is_regular_file()) ++entries;
				}
			}
			CHECK_MESSAGE(entries == 0, "an audio import wrote " << entries << " derived-data entries");

			// A file with an audio extension and no audio in it: step 1's failure,
			// the one Error that names the file, and the entry Failed.
			AssetHandle failedClip = AssetHandle(0);
			WaitUntil(
				std::chrono::seconds(30),
				[&]
				{
					failedClip = assets.FindAssetByPath("Audio/Broken.wav");
					const AssetMetadata* pending = failedClip.IsValid() ? assets.GetMetadata(failedClip) : nullptr;
					return pending != nullptr && pending->State == AssetState::Failed;
				},
				fixture);
			const AssetMetadata* failedMetadata = failedClip.IsValid() ? assets.GetMetadata(failedClip) : nullptr;
			const bool failed = failedMetadata != nullptr && failedMetadata->State == AssetState::Failed;
			CHECK_MESSAGE(failed, "a file with no audio in it imported as a clip");
			if (failedMetadata != nullptr)
			{
				const bool named = failedMetadata->LastError.find("Cannot decode audio file") != std::string::npos;
				CHECK_MESSAGE(named, "the failure does not say the file cannot be decoded: " << failedMetadata->LastError);
			}

			fixture.Stop();
		}

		TEST_CASE("Asset: hot reload swaps contents in place")
		{
			// Section 4.7 step 1: the watcher's poll and debounce run on this
			// clock. It is declared before the fixture because the watcher keeps a
			// reference to it for as long as the project is open.
			FakeClock clock;
			HeadlessEditorFixture fixture;
			EditorFixtureOptions options = AssetTestOptions();
			options.FileClock = &clock;
			fixture.Start(options);
			EditorAssetManager& assets = fixture.GetAssets();

			// The watcher's first scan is its baseline, so the test thread gives it
			// a moment in real time; the write below then reads as a change rather
			// than as the baseline itself.
			std::this_thread::sleep_for(std::chrono::milliseconds(50));

			// Section 4.3.1's CreateAsset writes the file and its `.meta` and
			// registers the asset, which the frame loop imports.
			Json::Document created = Json::Document::object();
			created["BaseColor"] = Json::Document::array({ 1.0, 0.0, 0.0, 1.0 });
			const Result<AssetHandle> material = assets.CreateAsset(AssetType::Material, "Materials/Brass.mat", created);
			REQUIRE_MESSAGE(material.IsOk(), "the material could not be created");
			const AssetHandle handle = material.GetValue();
			const std::filesystem::path source = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("Brass.mat");
			CHECK_MESSAGE(FileSystem::Exists(source), "CreateAsset did not write the .mat file");
			CHECK_MESSAGE(FileSystem::Exists(MetaPathFor(source)), "CreateAsset did not write the .meta file");

			// Section 4.7 step 3 compares the registry's importer version with the
			// one in the `.meta` and re-imports when they differ, so the two have to
			// agree from the moment the asset is created. Left at the registry's
			// default they never would, and every `.meta` event this write caused
			// would re-import the asset a second time.
			const AssetMetadata* createdMetadata = assets.GetMetadata(handle);
			REQUIRE_MESSAGE(createdMetadata != nullptr, "the created material has no metadata");
			const Result<Basalt::Editor::AssetMetaFile> createdMeta = Basalt::Editor::AssetMetaFile::ReadFile(MetaPathFor(source));
			REQUIRE_MESSAGE(createdMeta.IsOk(), "the created .meta could not be read");
			CHECK_MESSAGE(createdMetadata->ImporterVersion == createdMeta.GetValue().ImporterVersion,
				"the registry and the .meta disagree about the importer version (" << createdMetadata->ImporterVersion << " vs "
																				   << createdMeta.GetValue().ImporterVersion << ")");

			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Materials", std::chrono::seconds(1), stillWaiting);
			REQUIRE_MESSAGE(imported, "the material was not imported: " << stillWaiting);

			const Ref<Material> held = assets.GetAsset<Material>(handle);
			REQUIRE_MESSAGE(held != nullptr, "the imported material is null");

			// The watcher is driven by the fake clock, so a test that only ticks
			// frames freezes the very thing it waits for. This advances the clock
			// while it waits, which is what a frame of a running editor does: the
			// watcher polls, debounces and hands a batch over inside a second or so
			// of the clock's own time, and the import a batch starts runs on the
			// pool. The budget keeps a test that waits for something that never
			// arrives finite on a loaded machine.
			const auto pumpUntil = [&clock, &fixture](std::chrono::seconds budget, const auto& condition)
			{
				const auto deadline = std::chrono::steady_clock::now() + budget;
				while (std::chrono::steady_clock::now() < deadline)
				{
					if (condition()) return;
					clock.Advance(1.0 / 60.0);
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
					fixture.Tick(1);
				}
			};

			// Section 4.3.1's reload listeners: the subsystems of 4.7 step 6.3 hear
			// about a swap through these.
			size_t reloads = 0;
			const Editor::CallbackID listener = assets.AddReloadListener([&reloads](AssetHandle) { ++reloads; });
			CHECK_MESSAGE(held->GetParameters().BaseColor.r == 1.0f, "the created material is not red");

			// The file is rewritten behind the editor's back, the way an agent, an
			// external editor or a git checkout would.
			Json::Document rewritten = Json::Document::object();
			rewritten["Format"] = "Material";
			rewritten["Version"] = 1;
			rewritten["BaseColor"] = Json::Document::array({ 0.0, 0.9, 0.9, 1.0 });
			rewritten["Roughness"] = 0.35;
			const Result<void> wrote = Json::WriteFile(source, rewritten);
			REQUIRE_MESSAGE(wrote.IsOk(), "the material file could not be rewritten");

			// Section 4.7 reports a change only once it has been stable for the
			// debounce window, so the batch lands part-way through the wait and the
			// import it starts runs on the pool.
			pumpUntil(std::chrono::seconds(30), [&] { return held->GetParameters().BaseColor.r == 0.0f; });

			CHECK_MESSAGE(assets.GetAsset<Material>(handle) == held, "the handle no longer resolves to the loaded object");
			CHECK_MESSAGE(reloads == 1, "the swap was announced " << reloads << " times, expected 1");
			CHECK_MESSAGE(std::fabs(held->GetParameters().BaseColor.r - 0.0f) < 1e-6f,
				"the reloaded base colour is " << held->GetParameters().BaseColor.r << ", expected 0");
			CHECK_MESSAGE(std::fabs(held->GetParameters().BaseColor.g - 0.9f) < 1e-6f,
				"the reloaded base colour is " << held->GetParameters().BaseColor.g << ", expected 0.9");
			CHECK_MESSAGE(std::fabs(held->GetParameters().Roughness - 0.35f) < 1e-6f,
				"the reloaded roughness is " << held->GetParameters().Roughness << ", expected 0.35");

			// Section 4.3.1's SetAssetData rewrites the file and reloads it in
			// place, which is what the editor's own edits and asset.setData do.
			Json::Document edited = Json::Document::object();
			edited["BaseColor"] = Json::Document::array({ 0.0, 1.0, 0.0, 1.0 });
			const Result<void> saved = assets.SetAssetData(handle, edited);
			CHECK_MESSAGE(saved.IsOk(), "SetAssetData failed");
			pumpUntil(std::chrono::seconds(30), [&] { return held->GetParameters().BaseColor.g == 1.0f; });
			CHECK_MESSAGE(std::fabs(held->GetParameters().BaseColor.g - 1.0f) < 1e-6f,
				"the saved base colour is " << held->GetParameters().BaseColor.g << ", expected 1");
			CHECK_MESSAGE(assets.GetAsset<Material>(handle) == held, "SetAssetData replaced the object");

			assets.RemoveReloadListener(listener);
			CHECK_MESSAGE(reloads == 2, "the save was announced " << reloads << " times, expected 2");

			// Section 4.3.1 step 4 and 4.4.9: a second material that maps a built-in
			// texture gives the graph something to say. The importer reports the map
			// when it imports, and the scan reports it for a file it never imports.
			const AssetHandle white = assets.FindAssetByPath("engine://Textures/White");
			const AssetHandle flatNormal = assets.FindAssetByPath("engine://Textures/FlatNormal");
			const bool builtinsRegistered = white.IsValid() && flatNormal.IsValid();
			REQUIRE_MESSAGE(builtinsRegistered, "the built-in textures are not registered");

			Json::Document mapped = Json::Document::object();
			mapped["BaseColor"] = Json::Document::array({ 1.0, 1.0, 1.0, 1.0 });
			mapped["BaseColorMap"] = Json::FromUUID(white);
			const Result<AssetHandle> second = assets.CreateAsset(AssetType::Material, "Materials/Mapped.mat", mapped);
			REQUIRE_MESSAGE(second.IsOk(), "the second material could not be created");
			const std::filesystem::path secondSource = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("Mapped.mat");

			std::string secondWaiting;
			const bool secondImported = WaitForImports(fixture, assets, "Materials", std::chrono::seconds(1), secondWaiting);
			REQUIRE_MESSAGE(secondImported, "the second material was not imported: " << secondWaiting);

			const std::vector<AssetHandle> expected = { white };
			const AssetHandle mappedHandle = second.GetValue();
			const std::vector<AssetHandle> whiteDependents = assets.GetDependents(white);
			CHECK_MESSAGE(assets.GetDependencies(mappedHandle) == expected, "the material does not report its map as a dependency");
			CHECK_MESSAGE(std::find(whiteDependents.begin(), whiteDependents.end(), mappedHandle) != whiteDependents.end(),
				"the texture does not list the material that maps it");
			CHECK_MESSAGE(assets.GetDependencies(handle).empty(), "the unmapped material reports dependencies");

			// The graph follows a reload, so a stale edge cannot outlive the file it
			// came from.
			Json::Document remapped = Json::Document::object();
			remapped["Format"] = "Material";
			remapped["Version"] = 1;
			remapped["BaseColor"] = Json::Document::array({ 1.0, 1.0, 1.0, 1.0 });
			remapped["BaseColorMap"] = Json::FromUUID(flatNormal);
			const Result<void> remappedWrite = Json::WriteFile(secondSource, remapped);
			REQUIRE_MESSAGE(remappedWrite.IsOk(), "the second material file could not be rewritten");
			pumpUntil(std::chrono::seconds(30), [&assets, mappedHandle, flatNormal]
				{ return assets.GetDependencies(mappedHandle) == std::vector<AssetHandle>{ flatNormal }; });
			const std::vector<AssetHandle> remappedExpectation = { flatNormal };
			const std::vector<AssetHandle> whiteDependentsAfter = assets.GetDependents(white);
			CHECK_MESSAGE(assets.GetDependencies(mappedHandle) == remappedExpectation,
				"the reloaded material still reports the texture it no longer maps");
			CHECK_MESSAGE(std::find(whiteDependentsAfter.begin(), whiteDependentsAfter.end(), mappedHandle) == whiteDependentsAfter.end(),
				"the texture still lists the material that stopped mapping it");

			// What was written is what a material document looks like: the fields
			// of 04-AssetSystem.md section 4.2.2 with their defaults.
			const Result<Json::Document> stored = Json::ParseFile(source);
			REQUIRE_MESSAGE(stored.IsOk(), "the rewritten material file could not be read back");
			const Result<std::string> shading = Json::ToString(stored.GetValue()["Shading"], "Shading");
			const bool shadingIsLit = shading.IsOk() && shading.GetValue() == "Lit";
			CHECK_MESSAGE(shadingIsLit, "the file does not name its shading model");
			const Result<std::string> alphaMode = Json::ToString(stored.GetValue()["AlphaMode"], "AlphaMode");
			const bool alphaIsOpaque = alphaMode.IsOk() && alphaMode.GetValue() == "Opaque";
			CHECK_MESSAGE(alphaIsOpaque, "the file does not name its alpha mode");

			// Section 4.7 step 2: the source and its `.meta` leave under one name and
			// arrive under another. The watcher reports that as one Removed and one
			// Added, and the manager has to read it as a move: the same handle, the
			// same object, and no re-import.
			const std::filesystem::path movedSource = assets.GetAssetsDirectory() / "Materials" / FileSystem::FromUtf8("Bronze.mat");
			const std::filesystem::path movedMeta = MetaPathFor(movedSource);
			const uint32_t versionBeforeMove = held->GetVersion();
			const size_t reloadsBeforeMove = reloads;
			const Result<void> moved = FileSystem::Move(source, movedSource);
			REQUIRE_MESSAGE(moved.IsOk(), "the material file could not be moved");
			const Result<void> movedSidecar = FileSystem::Move(MetaPathFor(source), movedMeta);
			REQUIRE_MESSAGE(movedSidecar.IsOk(), "the meta file could not be moved");

			pumpUntil(std::chrono::seconds(30), [&assets, handle] { return assets.FindAssetByPath("Materials/Bronze.mat") == handle; });

			CHECK_MESSAGE(assets.FindAssetByPath("Materials/Bronze.mat") == handle, "the moved file did not keep its handle");
			CHECK_MESSAGE(!assets.FindAssetByPath("Materials/Brass.mat").IsValid(), "the old path still resolves");
			CHECK_MESSAGE(assets.GetAsset<Material>(handle) == held, "the move replaced the loaded object");
			CHECK_MESSAGE(held->GetVersion() == versionBeforeMove,
				"the move re-imported the asset (version " << held->GetVersion() << ", expected " << versionBeforeMove << ")");
			CHECK_MESSAGE(reloads == reloadsBeforeMove, "the move announced a reload");

			// Section 4.7 step 3: a `.meta` edited behind the editor's back. The
			// material importer knows no settings, so a new key in the sidecar makes
			// the manager re-read it and re-import the asset.
			const Result<Json::Document> sidecar = Json::ParseFile(movedMeta);
			REQUIRE_MESSAGE(sidecar.IsOk(), "the meta file could not be read");
			Json::Document editedMeta = sidecar.GetValue();
			editedMeta["Settings"]["AtlasSize"] = 64;
			const Result<void> wroteMeta = Json::WriteFile(movedMeta, editedMeta);
			REQUIRE_MESSAGE(wroteMeta.IsOk(), "the meta file could not be rewritten");

			// The re-import is the observable: section 4.7 step 3 asks for one when
			// the settings changed, and a reload bumps the object's version.
			pumpUntil(std::chrono::seconds(30), [&held, versionBeforeMove] { return held->GetVersion() > versionBeforeMove; });

			CHECK_MESSAGE(assets.GetAsset<Material>(handle) == held, "the meta edit replaced the loaded object");
			CHECK_MESSAGE(held->GetVersion() > versionBeforeMove, "the meta edit did not reload the asset");

			fixture.Stop();
		}

		TEST_CASE("Asset: gltf generates missing tangents")
		{
			// Section 4.4.4: GenerateTangents = IfMissing runs MikkTSpace over the
			// positions, normals and UVs of a primitive that carries no TANGENT.
			// NormalTangentMirrorTest is Khronos' MikkTSpace model, so the tangents
			// it ships are the reference, and Tests/Data/glTF records them.
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			const std::filesystem::path source = TestDataFile("glTF/NormalTangentMirrorTest/NormalTangentMirrorTest.NoTangents.glb");
			REQUIRE_MESSAGE(FileSystem::Exists(source), "the tangent reference model is missing");
			const Result<void> copied = FileSystem::Copy(source, assets.GetAssetsDirectory() / "Models" / "Tangents.glb", false);
			REQUIRE_MESSAGE(copied.IsOk(), "the tangent reference model could not be copied");

			(void)assets.Refresh();
			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Models", std::chrono::minutes(5), stillWaiting);
			REQUIRE_MESSAGE(imported, "still waiting for " << stillWaiting);

			const Result<Json::Document> referenceFile = Json::ParseFile(TestDataFile("glTF/NormalTangentMirrorTest/Tangents.json"));
			REQUIRE_MESSAGE(referenceFile.IsOk(), "Tangents.json could not be parsed");
			const Json::Document& reference = referenceFile.GetValue();
			const uint32_t vertexCount = reference.at("VertexCount").get<uint32_t>();

			const AssetHandle handle = assets.FindAssetByPath("Models/Tangents.glb");
			REQUIRE_MESSAGE(handle.IsValid(), "the model was not registered");
			const Ref<Mesh> mesh = assets.GetAsset<Mesh>(assets.FindAssetByPath("Models/Tangents.glb#Mesh:NormalTangentTest_low"));
			if (mesh == nullptr)
			{
				CHECK_MESSAGE(false, "the model has no mesh sub-asset");
				fixture.Stop();
				return;
			}

			// The meshoptimizer pass reorders the vertices, so they are matched by
			// the position and UV they were generated from, which are unique.
			const std::vector<glm::vec3>& positions = mesh->GetPositions();
			const std::vector<VertexAttributes>& attributes = mesh->GetAttributes();
			std::map<std::array<float, 5>, glm::vec4> generated;
			for (size_t index = 0; index < positions.size() && index < attributes.size(); ++index)
			{
				std::array<float, 5> key{ positions[index].x, positions[index].y, positions[index].z, attributes[index].UV0.x,
					attributes[index].UV0.y };
				generated.emplace(key, attributes[index].Tangent);
			}
			CHECK_MESSAGE(generated.size() == vertexCount, generated.size() << " distinct vertices, expected " << vertexCount);

			const Json::Document& referencePositions = reference.at("Positions");
			const Json::Document& referenceNormals = reference.at("Normals");
			const Json::Document& referenceUv = reference.at("Uv");
			const Json::Document& referenceTangents = reference.at("Tangents");
			const bool rowsMatch = referencePositions.size() == vertexCount && referenceNormals.size() == vertexCount;
			const bool uvRowsMatch = referenceUv.size() == vertexCount && referenceTangents.size() == vertexCount;
			const bool everyRow = rowsMatch && uvRowsMatch;
			REQUIRE_MESSAGE(everyRow, "Tangents.json does not hold " << vertexCount << " rows");

			uint32_t missing = 0;
			uint32_t worstXyz = 0;
			uint32_t signFlips = 0;
			uint32_t degenerate = 0;
			for (uint32_t index = 0; index < vertexCount; ++index)
			{
				const Json::Document& position = referencePositions[index];
				const Json::Document& uv = referenceUv[index];
				const std::array<float, 5> key{ position[0].get<float>(), position[1].get<float>(), position[2].get<float>(),
					uv[0].get<float>(), uv[1].get<float>() };
				const auto found = generated.find(key);
				if (found == generated.end())
				{
					++missing;
					continue;
				}
				const Json::Document& tangent = referenceTangents[index];
				const glm::vec3 expected{ tangent[0].get<float>(), tangent[1].get<float>(), tangent[2].get<float>() };
				const glm::vec3 actual = glm::vec3(found->second);
				// 13 section 13.3: within 1e-3.
				const float error =
					std::max({ std::fabs(actual.x - expected.x), std::fabs(actual.y - expected.y), std::fabs(actual.z - expected.z) });
				worstXyz = std::max(worstXyz, static_cast<uint32_t>(error * 1.0e6f));
				// w is the bitangent sign: it may differ only where the generated
				// tangent is degenerate, which a mirrored UV set produces.
				const bool sameSign = (found->second.w >= 0.0f) == (tangent[3].get<float>() >= 0.0f);
				if (!sameSign) ++signFlips;
				const glm::vec3 normal{ referenceNormals[index][0].get<float>(), referenceNormals[index][1].get<float>(),
					referenceNormals[index][2].get<float>() };
				if (std::fabs(glm::dot(actual, normal)) > 1e-3f || std::abs(glm::length(actual) - 1.0f) > 1e-3f) ++degenerate;
			}

			CHECK_MESSAGE(missing == 0, missing << " of the " << vertexCount << " reference vertices are missing");
			const float worstError = static_cast<float>(worstXyz) / 1.0e6f;
			CHECK_MESSAGE(worstXyz <= 1000, "the worst tangent error is " << worstError);
			CHECK_MESSAGE(signFlips == 0, signFlips << " tangents have the wrong bitangent sign");
			CHECK_MESSAGE(degenerate == 0, degenerate << " generated tangents are not orthonormal to their normal");

			fixture.Stop();
		}

		TEST_CASE("Asset: gltf import of sample models")
		{
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			EditorAssetManager& assets = fixture.GetAssets();

			CopyGltfSamples(assets);
			const AssetRefreshResult refresh = assets.Refresh();
			CHECK_MESSAGE(refresh.Added.size() >= GltfSampleModels.size(), "the scan did not register the sample models");
			// Section 4.3.1: the imports run on the worker pool; the frame loop
			// finishes them. MetalRoughSpheres is the heaviest at 1.5 M indices.
			std::string stillWaiting;
			const bool imported = WaitForImports(fixture, assets, "Models", std::chrono::minutes(5), stillWaiting);
			REQUIRE_MESSAGE(imported, "still waiting for " << stillWaiting);

			const Result<Json::Document> expectedFile = Json::ParseFile(TestDataFile("glTF/expected.json"));
			REQUIRE_MESSAGE(expectedFile.IsOk(), "expected.json could not be parsed");
			const Json::Document& expected = expectedFile.GetValue();
			const Json::Document* models = Json::FindMember(expected, "Models");
			REQUIRE_MESSAGE(models != nullptr, "expected.json has no Models");

			for (const std::string& model : GltfSampleModels)
			{
				const Json::Document* reference = Json::FindMember(*models, model);
				REQUIRE_MESSAGE(reference != nullptr, "expected.json has no entry for " << model);

				const std::string path = "Models/" + reference->at("File").get<std::string>();
				const AssetHandle handle = assets.FindAssetByPath(path);
				CHECK_MESSAGE(handle.IsValid(), model << " was not registered at " << path);
				if (!handle.IsValid()) continue;

				const AssetMetadata* metadata = assets.GetMetadata(handle);
				REQUIRE_MESSAGE(metadata != nullptr, model << " has no metadata");
				CHECK_MESSAGE(metadata->Type == AssetType::Model, model << " was not imported as a Model");
				CHECK_MESSAGE(metadata->State == AssetState::Loaded, model << " is " << static_cast<int>(metadata->State));

				// Section 4.2.1: a Model is a container, so GetAsset on its handle
				// serves its Prefab sub-asset.
				const Ref<Prefab> prefab = assets.GetAsset<Prefab>(handle);
				CHECK_MESSAGE(prefab != nullptr, model << " has no prefab sub-asset");

				std::map<AssetType, std::vector<AssetHandle>> byType;
				for (const AssetHandle subAsset : SubAssetHandles(assets, handle))
				{
					const AssetMetadata* sub = assets.GetMetadata(subAsset);
					CHECK_MESSAGE(sub != nullptr, model << " lost the metadata of a sub-asset");
					if (sub == nullptr) continue;
					byType[sub->Type].push_back(subAsset);
					// Section 4.1.1: a sub-asset's path is its parent's plus its key.
					CHECK_MESSAGE(sub->Path == path + "#" + sub->SubAssetKey, sub->Path << " is not the parent's path plus the key");
					// Section 4.3.1 step 2 registers the sub-assets of a `.meta`
					// again on the next start-up, reading their type out of the key.
					// A key whose tag does not name its type is dropped there, and a
					// model then reopens with its textures missing.
					const std::string::size_type separator = sub->SubAssetKey.find(':');
					CHECK_MESSAGE(separator != std::string::npos, model << " has a sub-asset key with no tag: " << sub->SubAssetKey);
					if (separator == std::string::npos) continue;
					CHECK_MESSAGE(Editor::AssetTypeFromSubAssetKeyTag(sub->SubAssetKey.substr(0, separator)) == sub->Type,
						model << " has a sub-asset key whose tag does not name its type: " << sub->SubAssetKey);
				}

				const auto expectedCount = [&](std::string_view key)
				{
					const Json::Document* value = Json::FindMember(*reference, key.data());
					return value != nullptr ? value->get<uint32_t>() : 0u;
				};
				const std::string prefix = model + ": ";
				CHECK_MESSAGE(byType[AssetType::Mesh].size() == expectedCount("MeshCount"),
					prefix << byType[AssetType::Mesh].size() << " meshes, expected " << expectedCount("MeshCount"));
				CHECK_MESSAGE(byType[AssetType::Material].size() == expectedCount("MaterialCount"),
					prefix << byType[AssetType::Material].size() << " materials, expected " << expectedCount("MaterialCount"));
				CHECK_MESSAGE(byType[AssetType::Texture2D].size() == expectedCount("TextureCount"),
					prefix << byType[AssetType::Texture2D].size() << " textures, expected " << expectedCount("TextureCount"));

				// Section 4.4.4's sampler mapping: an image carries a chain when its own
				// sampler's min filter asks for one, and a file that omits the key takes the
				// glTF default of NEAREST_MIPMAP_LINEAR. The reference counts both halves:
				// `MipMappedTextureCount` of the model's textures have the chain their size
				// implies and the rest have the single level a NEAREST/LINEAR min filter
				// asks for. Reading cgltf's zero for an omitted key as "no mips" emptied the
				// first half for every model whose sampler says nothing.
				uint32_t chained = 0;
				uint32_t single = 0;
				for (const AssetHandle textureHandle : byType[AssetType::Texture2D])
				{
					const Ref<Texture2D> texture = assets.GetAsset<Texture2D>(textureHandle);
					const AssetMetadata* textureMetadata = assets.GetMetadata(textureHandle);
					if (texture == nullptr || textureMetadata == nullptr) continue;
					uint32_t levels = 1;
					uint32_t width = texture->GetWidth();
					uint32_t height = texture->GetHeight();
					while (width > 1 || height > 1)
					{
						width = width > 1 ? width / 2 : 1;
						height = height > 1 ? height / 2 : 1;
						++levels;
					}
					if (texture->GetMipCount() == levels)
					{
						++chained;
						continue;
					}
					CHECK_MESSAGE(texture->GetMipCount() == 1,
						textureMetadata->Path << " has " << texture->GetMipCount() << " mip levels, which is neither one nor the " << levels
											  << " its size asks for");
					++single;
				}
				const uint32_t expectedChained = expectedCount("MipMappedTextureCount");
				CHECK_MESSAGE(chained == expectedChained, prefix << chained << " textures carry a mip chain, expected " << expectedChained);
				CHECK_MESSAGE(single == byType[AssetType::Texture2D].size() - expectedChained,
					prefix << single << " textures carry one mip level, expected "
						   << byType[AssetType::Texture2D].size() - expectedChained);

				uint32_t vertices = 0;
				uint32_t indices = 0;
				uint32_t submeshes = 0;
				for (const AssetHandle meshHandle : byType[AssetType::Mesh])
				{
					const Ref<Mesh> mesh = assets.GetAsset<Mesh>(meshHandle);
					if (mesh == nullptr) continue;
					vertices += static_cast<uint32_t>(mesh->GetPositions().size());
					indices += static_cast<uint32_t>(mesh->GetIndices().size());
					submeshes += static_cast<uint32_t>(mesh->GetSubmeshes().size());
				}
				CHECK_MESSAGE(submeshes == expectedCount("SubmeshCount"), prefix << submeshes << " submeshes");
				CHECK_MESSAGE(vertices == expectedCount("VertexCount"), prefix << vertices << " vertices");
				CHECK_MESSAGE(indices == expectedCount("IndexCount"), prefix << indices << " indices");

				// Every mesh's bounds against the reference, one entry per glTF
				// mesh in index order.
				const Json::Document* meshReferences = Json::FindMember(*reference, "Meshes");
				if (meshReferences == nullptr || meshReferences->size() != byType[AssetType::Mesh].size()) continue;
				for (const Json::Document& item : *meshReferences)
				{
					const std::string name = item.at("Name").get<std::string>();
					std::string meshPath = path;
					meshPath += "#Mesh:";
					meshPath += name;
					const AssetHandle meshHandle = assets.FindAssetByPath(meshPath);
					std::string meshPrefix = prefix;
					meshPrefix += name;
					meshPrefix += " ";
					if (!meshHandle.IsValid())
					{
						CHECK_MESSAGE(false, meshPrefix << "was not imported");
						continue;
					}
					const Ref<Mesh> mesh = assets.GetAsset<Mesh>(meshHandle);
					if (mesh == nullptr) continue;

					// Per-mesh counts: the reference is per glTF mesh, and a mesh
					// whose primitives were welded differently shows up here.
					CHECK_MESSAGE(static_cast<uint32_t>(mesh->GetPositions().size()) == item.at("VertexCount").get<uint32_t>(),
						meshPrefix << mesh->GetPositions().size() << " vertices, expected " << item.at("VertexCount").get<uint32_t>());
					CHECK_MESSAGE(static_cast<uint32_t>(mesh->GetIndices().size()) == item.at("IndexCount").get<uint32_t>(),
						meshPrefix << mesh->GetIndices().size() << " indices, expected " << item.at("IndexCount").get<uint32_t>());

					const AABB bounds = mesh->GetBounds();
					const glm::vec3 expectedMin = Json::ToVec3(item.at("BoundsMin"), "BoundsMin").ValueOr(glm::vec3{});
					const glm::vec3 expectedMax = Json::ToVec3(item.at("BoundsMax"), "BoundsMax").ValueOr(glm::vec3{});
					const float minError = std::fabs(bounds.Min.x - expectedMin.x) + std::fabs(bounds.Min.y - expectedMin.y) +
						std::fabs(bounds.Min.z - expectedMin.z);
					const float maxError = std::fabs(bounds.Max.x - expectedMax.x) + std::fabs(bounds.Max.y - expectedMax.y) +
						std::fabs(bounds.Max.z - expectedMax.z);
					// 13 section 13.3: the reference holds 1e-4.
					CHECK_MESSAGE(minError <= 1e-4f,
						meshPrefix << "its bounds start at " << bounds.Min.x << ", " << bounds.Min.y << ", " << bounds.Min.z);
					CHECK_MESSAGE(maxError <= 1e-4f,
						meshPrefix << "its bounds end at " << bounds.Max.x << ", " << bounds.Max.y << ", " << bounds.Max.z);
				}

				// The materials, by key.
				const Json::Document* materialReferences = Json::FindMember(*reference, "Materials");
				if (materialReferences == nullptr) continue;
				for (const Json::Document& item : *materialReferences)
				{
					const std::string key = item.at("Key").get<std::string>();
					std::string materialPath = path;
					materialPath += "#";
					materialPath += key;
					const AssetHandle materialHandle = assets.FindAssetByPath(materialPath);
					CHECK_MESSAGE(materialHandle.IsValid(), prefix << key << " was not imported");
					if (!materialHandle.IsValid()) continue;

					const Ref<Material> material = assets.GetAsset<Material>(materialHandle);
					if (material == nullptr) continue;
					const MaterialParameters& parameters = material->GetParameters();
					std::string materialPrefix = prefix;
					materialPrefix += key;
					materialPrefix += " ";
					const glm::vec4 expectedColor = Json::ToVec4(item.at("BaseColor"), "BaseColor").ValueOr(glm::vec4{});
					const glm::vec3 expectedEmissive = Json::ToVec3(item.at("Emissive"), "Emissive").ValueOr(glm::vec3{});
					const glm::vec4 colorError = glm::abs(parameters.BaseColor - expectedColor);
					const bool colorMatches =
						colorError.x <= 1e-4f && colorError.y <= 1e-4f && colorError.z <= 1e-4f && colorError.w <= 1e-4f;
					CHECK_MESSAGE(colorMatches, materialPrefix << "its base colour is wrong");
					CHECK_MESSAGE(std::fabs(parameters.Metallic - item.at("Metallic").get<float>()) <= 1e-4f,
						materialPrefix << "its metallic factor is wrong");
					CHECK_MESSAGE(std::fabs(parameters.Roughness - item.at("Roughness").get<float>()) <= 1e-4f,
						materialPrefix << "its roughness factor is wrong");
					CHECK_MESSAGE(std::fabs(parameters.EmissiveStrength - item.at("EmissiveStrength").get<float>()) <= 1e-4f,
						materialPrefix << "its emissive strength is wrong");
					const bool emissiveMatches = parameters.Emissive == expectedEmissive;
					CHECK_MESSAGE(emissiveMatches, materialPrefix << "its emissive factor is wrong");

					const std::string alphaMode = item.at("AlphaMode").get<std::string>();
					const AlphaMode expectedAlpha = alphaMode == "Mask" ? AlphaMode::Mask
						: alphaMode == "Blend"                          ? AlphaMode::Blend
																		: AlphaMode::Opaque;
					CHECK_MESSAGE(parameters.Alpha == expectedAlpha, materialPrefix << "its alpha mode is wrong");
					CHECK_MESSAGE(std::fabs(parameters.AlphaCutoff - item.at("AlphaCutoff").get<float>()) <= 1e-4f,
						materialPrefix << "its alpha cutoff is wrong");
					CHECK_MESSAGE(
						parameters.DoubleSided == item.at("DoubleSided").get<bool>(), materialPrefix << "its double-sided flag is wrong");
					const std::string shading = item.at("Shading").get<std::string>();
					const ShadingModel expectedShading = shading == "Unlit" ? ShadingModel::Unlit : ShadingModel::Lit;
					const bool shadingMatches = parameters.Shading == expectedShading;
					CHECK_MESSAGE(shadingMatches, materialPrefix << "its shading model is wrong");

					// Which slots hold a texture, and their scales.
					const auto slotIsSet = [&](std::string_view field, const AssetHandle& slot)
					{
						const bool expectSet = !item.at(field.data()).is_null();
						const bool isSet = slot.IsValid();
						CHECK_MESSAGE(isSet == expectSet, materialPrefix << "its " << field << " slot is wrong");
					};
					slotIsSet("BaseColorMap", parameters.BaseColorMap);
					slotIsSet("MetallicRoughnessMap", parameters.MetallicRoughnessMap);
					slotIsSet("NormalMap", parameters.NormalMap);
					slotIsSet("OcclusionMap", parameters.OcclusionMap);
					slotIsSet("EmissiveMap", parameters.EmissiveMap);
					CHECK_MESSAGE(std::fabs(parameters.NormalScale - item.at("NormalScale").get<float>()) <= 1e-4f,
						materialPrefix << "its normal scale is " << parameters.NormalScale << ", expected "
									   << item.at("NormalScale").get<float>());
					CHECK_MESSAGE(std::fabs(parameters.OcclusionStrength - item.at("OcclusionStrength").get<float>()) <= 1e-4f,
						materialPrefix << "its occlusion strength is " << parameters.OcclusionStrength << ", expected "
									   << item.at("OcclusionStrength").get<float>());

					// KHR_texture_transform is carried only for the base colour.
					const Json::Document* transform = Json::FindMember(item, "UVOffset");
					if (transform == nullptr) continue;
					const glm::vec2 offset = Json::ToVec2(item.at("UVOffset"), "UVOffset").ValueOr(glm::vec2{});
					const glm::vec2 scale = Json::ToVec2(item.at("UVScale"), "UVScale").ValueOr(glm::vec2{});
					const glm::vec2 offsetError = glm::abs(parameters.UVOffset - offset);
					const bool offsetMatches = offsetError.x <= 1e-4f && offsetError.y <= 1e-4f;
					CHECK_MESSAGE(offsetMatches, materialPrefix << "its UV offset is wrong");
					const glm::vec2 scaleError = glm::abs(parameters.UVScale - scale);
					const bool scaleMatches = scaleError.x <= 1e-4f && scaleError.y <= 1e-4f;
					CHECK_MESSAGE(scaleMatches, materialPrefix << "its UV scale is wrong");
					CHECK_MESSAGE(std::fabs(parameters.UVRotation - item.at("UVRotation").get<float>()) <= 1e-3f,
						materialPrefix << "its UV rotation is wrong");
				}
			}

			fixture.Stop();
		}

		TEST_CASE("Asset: hdr and exr import as environment maps")
		{
			// 13-Testing.md section 13.3.1's two downloaded HDRIs, one per decoder
			// of 04-AssetSystem.md section 4.4.3.
			struct HdriFixture
			{
				std::string_view Path;
				std::string_view Extension;
			};
			const std::vector<HdriFixture> fixtures = {
				{ "HDRI/TestStudio_1k.hdr",  ".hdr" },
				{ "HDRI/TestOutdoor_1k.exr", ".exr" },
			};

			for (const HdriFixture& fixture : fixtures)
			{
				const std::string prefix = std::string(fixture.Path) + ": ";
				const std::vector<uint8_t> source = ReadHdriFixture(fixture.Path);
				if (source.empty()) continue;

				Editor::EnvironmentMapImporter importer;
				CHECK_MESSAGE(importer.GetAssetType() == AssetType::EnvironmentMap, prefix << "the importer is not an environment-map one");
				const auto extension = importer.GetExtensions();
				const bool claimed = std::find(extension.begin(), extension.end(), fixture.Extension) != extension.end();
				CHECK_MESSAGE(claimed, prefix << "the importer does not claim " << fixture.Extension);

				Editor::SanitiseReport report;
				const Result<Editor::DecodedRadiance> decoded =
					Editor::EnvironmentMapImporter::DecodeRadiance(source, fixture.Extension, 64.0f, report);
				CHECK_MESSAGE(decoded.IsOk(), prefix << "the import failed: " << (decoded.IsOk() ? "" : decoded.GetError().Message));
				if (!decoded.IsOk()) continue;

				CHECK_MESSAGE(decoded.GetValue().Width == 1024, prefix << "width is " << decoded.GetValue().Width);
				CHECK_MESSAGE(decoded.GetValue().Height == 512, prefix << "height is " << decoded.GetValue().Height);
				CHECK_MESSAGE(decoded.GetValue().Rgb.size() == 1024ull * 512ull * 3ull,
					prefix << "the decoded image holds " << decoded.GetValue().Rgb.size() << " floats");
				CHECK_MESSAGE(report.NonFinite == 0, prefix << report.NonFinite << " texels were non-finite");

				// Every texel is finite and none is above the clamp any more.
				bool allFinite = true;
				bool aboveClamp = false;
				for (size_t index = 0; index + 2 < decoded.GetValue().Rgb.size(); index += 3)
				{
					const float red = decoded.GetValue().Rgb[index];
					const float green = decoded.GetValue().Rgb[index + 1];
					const float blue = decoded.GetValue().Rgb[index + 2];
					if (!std::isfinite(red) || !std::isfinite(green) || !std::isfinite(blue)) allFinite = false;
					const float luminance = red * 0.2126f + green * 0.7152f + blue * 0.0722f;
					if (luminance > 64.0f + 1e-3f) aboveClamp = true;
				}
				CHECK_MESSAGE(allFinite, prefix << "a texel is still non-finite");
				CHECK_MESSAGE(!aboveClamp, prefix << "a texel is above the firefly clamp");

				// The whole import runs, not just the decode: the context is the
				// one the manager builds, minus the handles.
				Editor::ImportContext context;
				context.SourcePath = TestDataFile(fixture.Path);
				context.AssetsRelativePath = std::string(fixture.Path);
				context.Type = AssetType::EnvironmentMap;
				context.Settings = importer.GetDefaultSettings();
				const Result<Editor::ImportResult> result = importer.Import(context);
				CHECK_MESSAGE(result.IsOk(), prefix << "Import failed: " << (result.IsOk() ? "" : result.GetError().Message));
			}

			// The generated fixture of section 13.3.1: every texel exactly 0.5,
			// which the Radiance encoding of Tools/generate_test_data.py can hold.
			const std::vector<uint8_t> grey = ReadHdriFixture("HDRI/Constant_Grey_64.hdr");
			if (!grey.empty())
			{
				Editor::SanitiseReport report;
				const Result<Editor::DecodedRadiance> decoded = Editor::EnvironmentMapImporter::DecodeRadiance(grey, ".hdr", 64.0f, report);
				CHECK_MESSAGE(decoded.IsOk(), "Constant_Grey_64.hdr did not decode");
				if (decoded.IsOk())
				{
					CHECK_MESSAGE(decoded.GetValue().Width == 128, "Constant_Grey_64.hdr is not 128 wide");
					CHECK_MESSAGE(decoded.GetValue().Height == 64, "Constant_Grey_64.hdr is not 64 tall");
					bool allHalf = true;
					for (const float value : decoded.GetValue().Rgb)
					{
						if (std::fabs(value - 0.5f) > 1e-6f) allHalf = false;
					}
					CHECK_MESSAGE(allHalf, "Constant_Grey_64.hdr is not a uniform 0.5");
					CHECK_MESSAGE(report.Clamped == 0, "0.5 was clamped");
				}
			}

			// Section 4.4.1's EnvironmentMap row.
			Editor::EnvironmentMapImporter importer;
			const Json::Document defaults = importer.GetDefaultSettings();
			CHECK_MESSAGE(defaults.at("RadianceSize") == 1024, "the default RadianceSize is not 1024");
			CHECK_MESSAGE(defaults.at("PrefilteredSize") == 256, "the default PrefilteredSize is not 256");
			CHECK_MESSAGE(defaults.at("FireflyClamp") == 64.0, "the default FireflyClamp is not 64");
			CHECK_MESSAGE(importer.ValidateSettings(defaults).IsOk(), "the defaults do not validate");

			// An unknown key warns and is ignored; nothing here fails a validation.
			Json::Document withUnknown = defaults;
			withUnknown["Nonsense"] = 1;
			CHECK_MESSAGE(importer.ValidateSettings(withUnknown).IsOk(), "an unknown setting failed validation");

			// A size outside the allowed set takes the default, and a clamp outside
			// its range is clamped into it (section 4.4).
			Json::Document badSizes = defaults;
			badSizes["RadianceSize"] = 777;
			badSizes["PrefilteredSize"] = 0;
			badSizes["FireflyClamp"] = 1.0e9;
			CHECK_MESSAGE(importer.ValidateSettings(badSizes).IsOk(), "out-of-range settings failed validation");
		}

		TEST_CASE("Asset: environment map rejects a non-equirect source")
		{
			// Section 4.4.3: an environment map is equirectangular within one
			// pixel, and 3x3 is not.
			HeadlessEditorFixture fixture;
			fixture.Start(AssetTestOptions());
			const std::filesystem::path source = fixture.GetAssets().GetAssetsDirectory() / "HDRIs" / "Square_3.hdr";
			WriteGreyRadiance(source, 3, 3);

			Editor::EnvironmentMapImporter importer;
			Editor::ImportContext context;
			context.SourcePath = source;
			context.AssetsRelativePath = "HDRIs/Square_3.hdr";
			context.Type = AssetType::EnvironmentMap;
			context.Settings = importer.GetDefaultSettings();

			const Result<Editor::ImportResult> result = importer.Import(context);
			CHECK_MESSAGE(result.IsError(), "a 3x3 source imported as an environment map");
			if (result.IsError())
			{
				CHECK_MESSAGE(result.GetError().Code == ErrorCode::ImportFailed, "the error code is not ImportFailed");
				CHECK(std::string(result.GetError().Message) == "Environment map must be equirectangular (2:1), got 3x3");
			}

			// One pixel off 2:1 is allowed, which is what a 2049x1024 file needs.
			const std::filesystem::path wide = fixture.GetAssets().GetAssetsDirectory() / "HDRIs" / "Wide_5.hdr";
			WriteGreyRadiance(wide, 5, 2);
			context.SourcePath = wide;
			context.AssetsRelativePath = "HDRIs/Wide_5.hdr";
			CHECK_MESSAGE(importer.Import(context).IsOk(), "a 5x2 source was rejected");

			fixture.Stop();
		}

		TEST_CASE("Asset: environment map clamps fireflies and sanitises non-finite radiance")
		{
			// Section 4.4.3: NaN and Inf become 0, and a texel above the clamp is
			// scaled down to exactly that luminance so it keeps its hue.
			std::vector<float> rgb = {
				1.0e6f, 0.0f, 0.0f, // a firefly, scaled down to the clamp
				std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 0.0f, std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 0.0f,
				-std::numeric_limits<float>::infinity(), 0.25f, 0.25f, 0.25f, // under the clamp, untouched
			};
			const Editor::SanitiseReport report = Editor::EnvironmentMapImporter::SanitiseRadiance(rgb, 64.0f);
			CHECK_MESSAGE(report.NonFinite == 3, "three texels are non-finite: " << report.NonFinite);
			CHECK_MESSAGE(report.Clamped == 1, "one texel is above the clamp: " << report.Clamped);
			for (uint32_t index : { 3u, 6u, 9u })
			{
				const bool cleared = rgb[index] == 0.0f && rgb[index + 1] == 0.0f && rgb[index + 2] == 0.0f;
				CHECK_MESSAGE(cleared, "a non-finite texel was not set to 0");
			}
			const float luma = rgb[0] * 0.2126f + rgb[1] * 0.7152f + rgb[2] * 0.0722f;
			CHECK_MESSAGE(std::fabs(luma - 64.0f) <= 1e-3f, "the firefly is at luminance " << luma);
			CHECK_MESSAGE(rgb[12] == 0.25f, "a texel under the clamp was touched");

			// A clamp of 1 leaves every texel of this buffer alone except the firefly.
			std::vector<float> mild = { 2.0f, 2.0f, 2.0f, 0.1f, 0.1f, 0.1f };
			const Editor::SanitiseReport mildReport = Editor::EnvironmentMapImporter::SanitiseRadiance(mild, 1.0f);
			CHECK_MESSAGE(mildReport.Clamped == 1, "the clamp of 1 clamped " << mildReport.Clamped << " texels");
			const float mildLuma = mild[0] * 0.2126f + mild[1] * 0.7152f + mild[2] * 0.0722f;
			CHECK_MESSAGE(std::fabs(mildLuma - 1.0f) <= 1e-4f, "the clamped texel is at luminance " << mildLuma);
		}

		// 04-AssetSystem.md section 4.9's file-backed built-in. The engine ships the
		// HDRI (Basalt/Resources/HDRIs/DefaultSky.hdr) and the editor cooks it into the
		// built-in EnvironmentMap through the IBL passes of 06-Renderer.md section 6.7,
		// so a new project's sky light has a sky instead of the camera's clear colour.
		// The cook needs the shader library the editor is handed, which is why this case
		// builds its own over the directory the engine resources are staged in rather
		// than running the renderer's (06-Renderer.md section 6.3).
		TEST_CASE("Asset: the built-in default sky is cooked from the engine HDRI")
		{
			GpuTestContext gpu;
			REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

			const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
			Basalt::VirtualFileSystem fileSystem;
			const Basalt::Result<void> mounted = fileSystem.MountDirectory("engine", executableDirectory, false);
			if (mounted.IsError()) FAIL(mounted.GetError().Message);
			REQUIRE(mounted.IsOk());
			Basalt::ShaderLibrary shaders(gpu.GetGraphicsDevice().GetDevice(), &fileSystem);

			const Basalt::Result<Basalt::Ref<Basalt::Editor::Project>> project =
				Basalt::Editor::Project::New(gpu.GetTempDirectory() / "BuiltInSky", "BuiltInSky");
			if (project.IsError()) FAIL(project.GetError().Message);
			REQUIRE(project.IsOk());

			Basalt::ThreadPool pool(2);
			auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
			const Basalt::Result<void> initialised = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice(), &shaders);
			if (initialised.IsError()) FAIL(initialised.GetError().Message);
			REQUIRE(initialised.IsOk());

			// Section 4.9's row names the file, and the resource copy step is a stamp-guarded
			// directory copy, so a stale bin directory would cook nothing and say nothing.
			CHECK_MESSAGE(std::filesystem::exists(executableDirectory / "Resources" / "HDRIs" / "DefaultSky.hdr"),
				"the engine ships no Basalt/Resources/HDRIs/DefaultSky.hdr beside the executable");

			const Basalt::Ref<Basalt::EnvironmentMap> sky =
				assets->GetAsset<Basalt::EnvironmentMap>(Basalt::AssetHandle(Basalt::BuiltinAssets::EnvironmentDefaultSky));
			REQUIRE_MESSAGE(sky != nullptr, "the built-in environment map is registered");
			CHECK_MESSAGE(sky->HasCubeData(), "the built-in sky has neither cube: the engine HDRI was not cooked");
			CHECK_MESSAGE(sky->GetRadianceCube() != nullptr, "the radiance cube is missing");
			CHECK_MESSAGE(sky->GetPrefilteredCube() != nullptr, "the prefiltered cube is missing");
			CHECK_MESSAGE(sky->GetRadianceSize() == 1024, "the radiance size is " << sky->GetRadianceSize());
			CHECK_MESSAGE(sky->GetPrefilteredSize() == 256, "the prefiltered size is " << sky->GetPrefilteredSize());
			// Section 4.6.4: an engine resource's derived data is cached beside the
			// binary, so the second start-up of an editor does not cook it again.
			CHECK_MESSAGE(std::filesystem::exists(executableDirectory / "EngineCache"), "no EngineCache directory beside the executable");
		}
	}
} // namespace Basalt::Testing
