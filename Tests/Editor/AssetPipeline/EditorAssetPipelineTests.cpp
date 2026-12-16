// The editor asset pipeline tests, docs/design/13-Testing.md section 13.3's
// Asset rows marked [Editor]. M4.3 covers the `.meta` side of the scan: creating
// a `.meta` for a new source file, keeping a handle across a rename and
// reporting an orphaned `.meta`; M4.4 the derived-data cache and M4.5 the texture
// importer and its mip chain. The remaining importer rows (glTF, tangents,
// hot reload, scripts, fonts, audio) arrive with their importers.

#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/Common/HeadlessEditorFixture.h"

#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <regex>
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

		void WriteTextFile(const std::filesystem::path& path, std::string_view text)
		{
			const Result<void> written = FileSystem::WriteText(path, text);
			CHECK_MESSAGE(written.IsOk(), "could not write " << path);
		}
	} // namespace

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
	}
} // namespace Basalt::Testing
