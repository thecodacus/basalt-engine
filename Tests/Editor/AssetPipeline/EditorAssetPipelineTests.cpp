// The editor asset pipeline tests, docs/design/13-Testing.md section 13.3's
// Asset rows marked [Editor]. M4.3 covers the `.meta` side of the scan: creating
// a `.meta` for a new source file, keeping a handle across a rename and
// reporting an orphaned `.meta`. The importer rows (glTF, mips, tangents,
// derived data, hot reload, scripts, fonts, audio) arrive with the importers.

#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/Common/HeadlessEditorFixture.h"

#include <doctest.h>

#include <algorithm>
#include <string>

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
	}
} // namespace Basalt::Testing
