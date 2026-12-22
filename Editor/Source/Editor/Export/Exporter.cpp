// Section 12.2.1's validation rules, one function per stage.
//
// Every message's text is the section's, verbatim: an agent that reads the export
// back through `export.validate`, a player-facing dialog and the export log are all
// reading the same sentence, and the section fixes it so the three cannot drift.

#include "Editor/Export/Exporter.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakWriter.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Basalt/Scripting/ScriptSessionSettings.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Cooker.h"
#include "Editor/Export/GameManifest.h"
#include "Editor/Export/Icons.h"
#include "Editor/Export/PackageProcess.h"
#include "Editor/Export/Packager.h"
#include "Editor/Export/ScriptLiterals.h"
#include "Editor/Project/Project.h"

#include <cctype>
#include <chrono>
#include <fstream>
#include <future>

namespace Basalt
{
	using namespace std::string_view_literals;

	Json::Document SmokeTestResult::ToJson() const
	{
		Json::Document document = Json::Document::object();
		document["Ran"] = Ran;
		document["Passed"] = Passed;
		document["ExitCode"] = ExitCode;
		document["Frames"] = Frames;
		document["Summary"] = Summary;
		Json::Document tail = Json::Document::array();
		for (const std::string& line : LogTail)
			tail.push_back(Json::Document(line));
		document["LogTail"] = std::move(tail);
		return document;
	}

	Json::Document ExportResult::ToJson() const
	{
		Json::Document document = Json::Document::object();
		document["PackagePath"] = FileSystem::ToUtf8(PackagePath);
		document["ExecutablePath"] = FileSystem::ToUtf8(ExecutablePath);
		document["GamePakSize"] = GamePakSize;
		document["EnginePakSize"] = EnginePakSize;
		document["AssetCount"] = AssetCount;
		Json::Document warnings = Json::Document::array();
		for (const ExportMessage& message : Warnings)
			warnings.push_back(message.ToJson());
		document["Warnings"] = std::move(warnings);
		document["SmokeTest"] = SmokeTest.ToJson();
		return document;
	}

	Json::Document ExportMessage::ToJson() const
	{
		Json::Document document = Json::Document::object();
		document["Code"] = Code;
		document["Message"] = Message;
		document["AssetPath"] = AssetPath;
		document["Line"] = Line;
		return document;
	}

	namespace
	{
		// Section 12.2.1's E009: `^[A-Za-z0-9][A-Za-z0-9 _-]{0,63}$`.
		bool IsValidPackageName(std::string_view name)
		{
			if (name.empty() || name.size() > 64) return false;
			const auto alnum = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
			if (!alnum(name.front())) return false;
			for (const char c : name.substr(1))
				if (!alnum(c) && c != ' ' && c != '_' && c != '-') return false;
			return true;
		}

		// Section 12.2.1's E014: `^\d{1,5}\.\d{1,5}\.\d{1,5}$`.
		bool IsGameVersion(std::string_view version)
		{
			std::size_t parts = 0;
			std::size_t index = 0;
			while (parts < 3)
			{
				const std::size_t start = index;
				while (index < version.size() && version[index] >= '0' && version[index] <= '9')
					++index;
				const std::size_t length = index - start;
				if (length == 0 || length > 5) return false;
				++parts;
				if (index == version.size()) return parts == 3;
				if (version[index] != '.') return false;
				++index;
			}
			return index == version.size();
		}

		// A script's source, read the way the importer read it when it made the asset:
		// the loaded object when the manager holds one and the file when it does not.
		std::string ReadScriptSource(const Editor::Project& project, std::string_view path)
		{
			const Result<std::string> text = FileSystem::ReadText(project.GetAssetsDirectory() / std::string(path));
			return text.IsOk() ? text.GetValue() : std::string{};
		}

	} // namespace

	Exporter::Exporter(Editor::EditorContext& context, Editor::EditorLayer& layer) : m_Context(context), m_Layer(layer)
	{
	}

	namespace
	{
		// `AssetMetadata::Path` carries the scheme; a filesystem path and an
		// `AssetPath` in a message both want the part after it.
		std::string AssetsRelativePath(std::string_view path)
		{
			constexpr std::string_view prefix = "assets://";
			return path.starts_with(prefix) ? std::string(path.substr(prefix.size())) : std::string(path);
		}

		// Section 12.2's staging directory: `.staging-` and 8 random hex characters.
		std::string StagingDirectoryName()
		{
			return ".staging-" + UUID().ToString().substr(0, 8);
		}

		// Section 12.1.1's `<Config>` is Dist or Release, and a source build has
		// neither of them until the dist and release presets fill `Runtimes/` as
		// 02-RepoAndBuild.md says they do: a Debug editor looks for the Release
		// runtime, because that is the packaged build the same tree can produce.
		std::string PackageConfigName()
		{
			const std::string config = EngineBuildConfig;
			if (config == "Debug" || config == "RelWithDebInfo" || config.empty()) return "Release";
			return config;
		}
	} // namespace

	bool Exporter::HasErrors() const
	{
		for (const ExportMessage& message : m_Messages)
			if (!message.Code.empty() && message.Code[0] == 'E') return true;
		return false;
	}

	std::vector<ExportMessage> Exporter::Validate()
	{
		while (RunPhase())
		{
		}
		return m_Messages;
	}

	bool Exporter::RunPhase()
	{
		switch (m_Phase)
		{
			case Phase::Project:
				RunProjectPhase();
				break;
			case Phase::Assets:
				RunAssetPhase();
				break;
			case Phase::LoadTest:
				RunLoadTestPhase();
				break;
			case Phase::Package:
				RunPackagePhase();
				break;
			case Phase::Literals:
				RunLiteralPhase();
				break;
			case Phase::Count:
				return false;
		}
		return m_Phase < Phase::Count;
	}

	void Exporter::CollectBuildScenes(const Editor::Project& project)
	{
		const Editor::ProjectFile& file = project.GetFile();
		Editor::EditorAssetManager& assets = *m_Context.GetAssetManager();

		if (!file.StartupScene.IsValid())
		{
			m_Messages.push_back(ExportMessage{ "E001", "Project has no startup scene. Set StartupScene in Project Settings.", {}, 0 });
			return;
		}

		bool inBuildScenes = false;
		for (const AssetHandle handle : file.BuildScenes)
			if (handle == file.StartupScene) inBuildScenes = true;
		if (!inBuildScenes)
		{
			const AssetMetadata* startup = assets.GetMetadata(file.StartupScene);
			m_Messages.push_back(ExportMessage{ "E002",
				"Startup scene '" + (startup != nullptr ? startup->Path : AssetHandleToString(file.StartupScene)) +
					"' is not in BuildScenes.",
				startup != nullptr ? startup->Path : std::string{}, 0 });
		}

		for (const AssetHandle handle : file.BuildScenes)
		{
			const AssetMetadata* metadata = assets.GetMetadata(handle);
			const bool missing = metadata == nullptr || metadata->State == AssetState::Missing;
			const std::string path = metadata != nullptr ? metadata->Path : AssetHandleToString(handle);
			if (missing)
			{
				m_Messages.push_back(ExportMessage{ "E003", "Build scene '" + path + "' does not exist.", path, 0 });
				continue;
			}
			if (!std::filesystem::exists(project.GetAssetsDirectory() / path))
			{
				m_Messages.push_back(ExportMessage{ "E003", "Build scene '" + path + "' does not exist.", path, 0 });
				continue;
			}

			// Section 4.4.5's load, the same call the editor opens a scene with.
			const Result<Ref<Scene>> loaded = m_Layer.LoadScene(handle);
			if (loaded.IsError())
			{
				m_Messages.push_back(ExportMessage{ "E004", "Scene '" + path + "' failed to load: " + loaded.GetError().Message, path, 0 });
				continue;
			}
			m_Scenes.push_back(LoadedScene{ handle, path, loaded.GetValue() });
			m_PendingLoadTest.push_back(handle);
		}
	}

	void Exporter::CollectDependencies(std::vector<AssetHandle>& out, const AssetHandle& root) const
	{
		const Editor::EditorAssetManager& assets = *m_Context.GetAssetManager();
		// Breadth first, so the order is the order the scenes were authored rather than
		// the depth of one chain, and so an asset two scenes reach is reported once.
		std::vector<AssetHandle> queue{ root };
		while (!queue.empty())
		{
			const AssetHandle handle = queue.back();
			queue.pop_back();
			for (const AssetHandle dependency : assets.GetDependencies(handle))
			{
				bool seen = false;
				for (const AssetHandle known : out)
					if (known == dependency) seen = true;
				for (const AssetHandle known : queue)
					if (known == dependency) seen = true;
				if (dependency == root || seen) continue;
				out.push_back(dependency);
				queue.push_back(dependency);
			}
		}
	}

	void Exporter::RunProjectPhase()
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr)
		{
			m_Phase = Phase::Count;
			return;
		}
		CollectBuildScenes(*project);
		m_Phase = Phase::Assets;
	}

	void Exporter::RunAssetPhase()
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr || m_Context.GetAssetManager() == nullptr)
		{
			m_Phase = Phase::LoadTest;
			return;
		}
		Editor::EditorAssetManager& assets = *m_Context.GetAssetManager();

		for (const LoadedScene& scene : m_Scenes)
		{
			std::vector<AssetHandle> dependencies;
			CollectDependencies(dependencies, scene.Handle);
			for (const AssetHandle handle : dependencies)
			{
				bool known = false;
				for (const CollectedAsset& entry : m_Collected)
					if (entry.Handle == handle) known = true;
				if (known) continue;
				const AssetMetadata* metadata = assets.GetMetadata(handle);
				m_Collected.push_back(
					CollectedAsset{ handle, metadata != nullptr ? metadata->Path : AssetHandleToString(handle), scene.Path });

				if (metadata == nullptr || metadata->State == AssetState::Missing)
				{
					m_Messages.push_back(ExportMessage{ "E005",
						"Asset '" + (metadata != nullptr ? metadata->Path : AssetHandleToString(handle)) + " (" +
							AssetHandleToString(handle) + ") referenced by '" + scene.Path + "' is missing.",
						metadata != nullptr ? metadata->Path : std::string{}, 0 });
					continue;
				}
				if (metadata->State == AssetState::Failed)
				{
					m_Messages.push_back(ExportMessage{ "E006",
						"Asset '" + metadata->Path +
							"' failed to import: " + (metadata->LastError.empty() ? "the last import failed" : metadata->LastError),
						metadata->Path, 0 });
				}
			}
		}

		// Section 4.4.8 step 5's parse, the same one `script.write` and the importer
		// run: a script that does not compile cannot be cooked.
		for (const CollectedAsset& entry : m_Collected)
		{
			const AssetMetadata* metadata = assets.GetMetadata(entry.Handle);
			if (metadata == nullptr || metadata->Type != AssetType::Script) continue;
			const Ref<ScriptAsset> asset = assets.GetAsset<ScriptAsset>(entry.Handle);
			const std::string source = asset != nullptr ? asset->GetSource() : ReadScriptSource(*project, entry.Path);
			if (source.empty()) continue;
			const ScriptSchemaResult schema = ParseScriptSchema(source, "@" + entry.Path);
			if (schema.Errors.empty()) continue;
			m_Messages.push_back(ExportMessage{ "E007",
				"Script '" + entry.Path + "' has " + std::to_string(schema.Errors.size()) + " error(s); first: line " +
					std::to_string(schema.Errors.front().Line) + ": " + schema.Errors.front().Message,
				entry.Path, schema.Errors.front().Line });
		}

		m_Phase = Phase::LoadTest;
	}

	Exporter::LoadTestResult Exporter::LoadTestScene(const AssetHandle& sceneHandle) const
	{
		LoadTestResult result;

		Ref<Scene> scene;
		for (const LoadedScene& loaded : m_Scenes)
			if (loaded.Handle == sceneHandle) scene = loaded.Loaded;
		if (scene == nullptr) return result;

		// Section 12.2.1's load test: a fresh session in deterministic mode with audio in
		// its null mode, one fixed step, and every Error and Critical the run wrote.
		RuntimeSessionOptions options;
		options.Assets = m_Context.GetAssetManager();
		options.Audio = m_Context.GetAudioEngine();
		options.Scripts.TestMode = true;
		options.Scripts.Deterministic = true;
		options.Scripts.Seed = 1;
		if (Editor::Project* project = m_Context.GetActiveProject(); project != nullptr)
		{
			options.Scripts.Seed = Editor::ReadSettingsInteger(project->GetFile(), { "Test", "Seed" });
			options.Scripts.StoragePath = project->GetDirectory() / ".basalt" / "Storage.json";
			options.Scripts.Vfs = m_Context.GetFileSystem();
		}

		const uint64_t before = Log::GetLatestSequence();
		RuntimeSession session(options);
		const Result<void> started = session.Start(scene);
		if (started.IsOk()) session.Update(1.0f / 60.0f);
		session.Stop();

		const LogQueryResult records = Log::Query(before, LogLevel::Error, 1000);
		result.ErrorCount = static_cast<uint32_t>(records.Records.size());
		if (!records.Records.empty()) result.FirstMessage = records.Records.front().Message;
		return result;
	}

	void Exporter::RunLoadTestPhase()
	{
		if (m_PendingLoadTest.empty())
		{
			m_Phase = Phase::Package;
			return;
		}
		const AssetHandle handle = m_PendingLoadTest.front();
		m_PendingLoadTest.erase(m_PendingLoadTest.begin());

		std::string path;
		for (const LoadedScene& scene : m_Scenes)
			if (scene.Handle == handle) path = scene.Path;

		const LoadTestResult result = LoadTestScene(handle);
		if (result.ErrorCount > 0)
		{
			m_Messages.push_back(ExportMessage{ "E008",
				"Load test of scene '" + path + "' logged " + std::to_string(result.ErrorCount) +
					" error(s); first: " + result.FirstMessage,
				path, 0 });
		}
	}

	void Exporter::RunPackagePhase()
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr)
		{
			m_Phase = Phase::Count;
			return;
		}
		const Editor::ProjectFile& file = project->GetFile();
		const std::string config = PackageConfigName();

		// E009
		if (!IsValidPackageName(file.Name))
			m_Messages.push_back(ExportMessage{ "E009",
				"Project name '" + file.Name +
					"' is not valid for export (letters, digits, space, '-' and '_'; 1-64 characters; must start with a "
					"letter or digit).",
				{}, 0 });

		// E010, E011. Section 12.1.1's first search entry is `ExportOptions.
		// RuntimeDirectory`, so a build that named one checks that one and never looks
		// at the two locations below it.
		const std::filesystem::path requestedRuntime = m_Build.Active ? m_Build.Options.RuntimeDirectory : std::filesystem::path{};
		if (!requestedRuntime.empty())
		{
#ifdef _WIN32
			const std::string runtimeBinary = "BasaltRuntime.exe";
#else
			const std::string runtimeBinary = "BasaltRuntime";
#endif
			if (!std::filesystem::exists(requestedRuntime / FileSystem::FromUtf8(runtimeBinary)))
			{
				m_Messages.push_back(ExportMessage{
					"E010", "Runtime directory '" + FileSystem::ToUtf8(requestedRuntime) + "' has no " + runtimeBinary + ".", {}, 0 });
			}
			else if (const std::string mismatch = RuntimeVersionMismatchMessage(requestedRuntime); !mismatch.empty())
			{
				m_Messages.push_back(ExportMessage{ "E011", mismatch, {}, 0 });
			}
		}
		else
		{
			const RuntimeSearch runtime = FindRuntimeDirectory();
			if (runtime.Directory.empty())
				m_Messages.push_back(ExportMessage{ "E010", RuntimeNotFoundMessage(runtime), {}, 0 });
			else if (const std::string mismatch = RuntimeVersionMismatchMessage(runtime.Directory); !mismatch.empty())
				m_Messages.push_back(ExportMessage{ "E011", mismatch, {}, 0 });
		}

		// E012 and W004
		if (file.Icon.IsValid())
		{
			const AssetMetadata* icon = m_Context.GetAssetManager()->GetMetadata(file.Icon);
			const std::string path = icon != nullptr ? AssetsRelativePath(icon->Path) : AssetHandleToString(file.Icon);
			uint32_t width = 0;
			uint32_t height = 0;
			std::vector<uint8_t> bytes;
			const std::filesystem::path source = project->GetAssetsDirectory() / FileSystem::FromUtf8(path);
			if (const Result<std::vector<uint8_t>> read = Editor::ReadIconFile(source); read.IsOk()) bytes = read.GetValue();
			if (!Editor::ReadPngSize(bytes, width, height))
			{
				m_Messages.push_back(
					ExportMessage{ "E012", "Icon '" + path + "' must be a square PNG of at least 256x256 pixels (got 0x0).", path, 0 });
			}
			else if (width != height || width < 256)
			{
				m_Messages.push_back(ExportMessage{ "E012",
					"Icon '" + path + "' must be a square PNG of at least 256x256 pixels (got " + std::to_string(width) + "x" +
						std::to_string(height) + ").",
					path, 0 });
			}
		}
		else
		{
			m_Messages.push_back(ExportMessage{ "W004", "No icon set; using the default engine icon.", {}, 0 });
		}

		// E013. The build's own output directory, when it named one, is what has to be
		// writable -- not the default one it would have used.
		const std::filesystem::path output = m_Build.Active && !m_Build.Options.OutputDirectory.empty()
			? m_Build.Options.OutputDirectory
			: std::filesystem::path(project->GetDirectory()) / "Build" / PlatformUtils::GetPlatformName();
		std::error_code error;
		std::filesystem::create_directories(output, error);
		if (!error)
		{
			const std::filesystem::path probe = output / ".basalt-export-probe";
			{
				std::ofstream handle(probe);
				if (!handle.is_open()) error = std::make_error_code(std::errc::permission_denied);
			}
			if (!error)
			{
				std::filesystem::remove(probe, error);
			}
		}
		if (error)
			m_Messages.push_back(ExportMessage{
				"E013", "Output directory '" + FileSystem::ToUtf8(output) + "' is not writable: " + error.message(), {}, 0 });

		// E014
		if (!IsGameVersion(file.GameVersion))
			m_Messages.push_back(
				ExportMessage{ "E014", "GameVersion '" + file.GameVersion + "' must be MAJOR.MINOR.PATCH (numbers only).", {}, 0 });

		m_Phase = Phase::Literals;
	}

	void Exporter::RunLiteralPhase()
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr || m_Context.GetAssetManager() == nullptr)
		{
			m_Phase = Phase::Count;
			return;
		}
		Editor::EditorAssetManager& assets = *m_Context.GetAssetManager();

		// Every script the project holds, not only the ones the build scenes reach: a
		// script a scene loads through `require` is still shipped, and W001 is about an
		// action name that will not resolve at run time.
		struct ScriptSource
		{
			std::string Path;
			std::string Source;
		};
		std::vector<ScriptSource> scripts;
		for (const auto& [handle, metadata] : assets.GetAllMetadata())
		{
			if (metadata.Type != AssetType::Script) continue;
			const Ref<ScriptAsset> asset = assets.GetAsset<ScriptAsset>(handle);
			const std::string source = asset != nullptr ? asset->GetSource() : ReadScriptSource(*project, metadata.Path);
			if (!source.empty()) scripts.push_back(ScriptSource{ metadata.Path, source });
		}

		// W001: an action name the project does not define.
		std::vector<std::string> actions;
		const Result<std::vector<InputAction>> defined = Editor::ReadInputActions(project->GetFile());
		if (!defined.IsError())
			for (const InputAction& action : defined.GetValue())
				actions.push_back(action.Name);

		static constexpr std::string_view actionCalls[] = { "IsActionDown", "IsActionPressed", "IsActionReleased", "GetActionValue",
			"PressAction", "SetAction" };
		for (const ScriptSource& script : scripts)
		{
			std::vector<LiteralHit> hits;
			FindLuaCallLiterals(script.Source, actionCalls, hits);
			for (const LiteralHit& hit : hits)
			{
				bool known = false;
				for (const std::string& action : actions)
					if (action == hit.Value) known = true;
				if (known) continue;
				m_Messages.push_back(ExportMessage{ "W001",
					"Input action '" + hit.Value + "' used in '" + script.Path + ":" + std::to_string(hit.Line) +
						"' is not defined in Project Settings.",
					script.Path, static_cast<uint32_t>(hit.Line) });
			}
		}

		// W003 first, because a `Scene.Load` literal that resolves is also what W002
		// looks for.
		static constexpr std::string_view pathCalls[] = { "Assets.Get", "Scene.Instantiate", "Scene.Load" };
		std::vector<std::pair<LiteralHit, std::string>> pathHits; // the hit and the path it named
		for (const ScriptSource& script : scripts)
		{
			std::vector<LiteralHit> hits;
			FindLuaCallLiterals(script.Source, pathCalls, hits);
			for (LiteralHit& hit : hits)
			{
				if (hit.Value.starts_with("engine://")) continue; // a built-in always resolves
				if (assets.FindAssetByPath(hit.Value).IsValid()) continue;
				pathHits.emplace_back(hit, script.Path);
			}
		}
		for (const auto& [hit, path] : pathHits)
		{
			m_Messages.push_back(ExportMessage{ "W003",
				"Asset path '" + hit.Value + "' used in '" + path + ":" + std::to_string(hit.Line) + "' does not resolve.", path,
				static_cast<uint32_t>(hit.Line) });
		}

		// W002: a build scene no script ever names with a literal.
		static constexpr std::string_view loadCall[] = { "Scene.Load" };
		for (const LoadedScene& scene : m_Scenes)
		{
			const AssetMetadata* startupMetadata = assets.GetMetadata(project->GetFile().StartupScene);
			if (startupMetadata != nullptr && startupMetadata->Path == scene.Path) continue;
			bool loaded = false;
			for (const ScriptSource& script : scripts)
			{
				std::vector<LiteralHit> hits;
				FindLuaCallLiterals(script.Source, loadCall, hits);
				for (const LiteralHit& hit : hits)
					if (hit.Value == scene.Path) loaded = true;
				if (loaded) break;
			}
			if (loaded) continue;
			m_Messages.push_back(ExportMessage{
				"W002", "Build scene '" + scene.Path + "' is never loaded by a Scene.Load call with a literal path.", scene.Path, 0 });
		}

		// W005: a build scene with no camera renders black.
		for (const LoadedScene& scene : m_Scenes)
		{
			bool hasCamera = false;
			if (scene.Loaded != nullptr)
			{
				for (Entity entity : scene.Loaded->GetEntitiesInCreationOrder())
				{
					if (!entity.IsValid() || !entity.IsActive()) continue;
					if (entity.TryGetComponent<CameraComponent>() == nullptr) continue;
					hasCamera = true;
					break;
				}
			}
			if (!hasCamera)
				m_Messages.push_back(
					ExportMessage{ "W005", "Scene '" + scene.Path + "' has no active camera; it will render black.", scene.Path, 0 });
		}

		// W006
		if (project->GetFile().Company == "DefaultCompany")
			m_Messages.push_back(
				ExportMessage{ "W006", "Company is 'DefaultCompany'; set Company in Project Settings before distributing.", {}, 0 });

		m_Phase = Phase::Count;
	}

	Result<Exporter::CookedPaks> Exporter::CookPaks(const std::filesystem::path& outputDirectory)
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");
		if (project->GetFile().BuildScenes.empty()) return MakeError(ErrorCode::InvalidState, "the project has no build scene to pack");

		const Cooker cooker(m_Context);

		// Step 2: the packing set.
		const Result<std::vector<PackedAsset>> set = cooker.CollectAssets(*project);
		if (set.IsError()) return Result<CookedPaks>(set.GetError());

		// Steps 3 and 4: `<Name>.pak`, the name the package folder will carry
		// (12-Export.md section 12.3.1).
		const Result<CookedPakInputs> gameInputs = cooker.CookGameAssets(*project, set.GetValue());
		if (gameInputs.IsError()) return Result<CookedPaks>(gameInputs.GetError());

		const std::filesystem::path directory = outputDirectory.empty() ? project->GetDirectory() : outputDirectory;
		// The staging directory of 12-Export.md section 12.2 does not exist yet on the
		// first export, and a pak writer writes a sibling temp file rather than
		// creating what it writes into.
		if (const Result<void> created = FileSystem::CreateDirectories(directory); created.IsError())
			return Result<CookedPaks>(created.GetError());

		const std::filesystem::path gamePak = directory / FileSystem::FromUtf8(project->GetName() + ".pak");
		if (const Result<void> written = PakWriter::Write(gamePak, gameInputs.GetValue().Inputs); written.IsError())
			return Result<CookedPaks>(written.GetError());

		// Step 5: `Basalt.pak`.
		const Result<CookedPakInputs> engineInputs = cooker.CookEngineAssets();
		if (engineInputs.IsError()) return Result<CookedPaks>(engineInputs.GetError());

		const std::filesystem::path enginePak = directory / FileSystem::FromUtf8("Basalt.pak");
		if (const Result<void> written = PakWriter::Write(enginePak, engineInputs.GetValue().Inputs); written.IsError())
			return Result<CookedPaks>(written.GetError());

		if (const Result<std::filesystem::path> written = WriteGameManifest(directory); written.IsError())
			return Result<CookedPaks>(written.GetError());

		CookedPaks cooked;
		cooked.GamePakPath = gamePak;
		cooked.EnginePakPath = enginePak;
		cooked.AssetCount = static_cast<uint32_t>(set.GetValue().size());
		cooked.Set = set.GetValue();
		cooked.GamePakSize = std::filesystem::exists(gamePak) ? std::filesystem::file_size(gamePak) : 0;
		cooked.EnginePakSize = std::filesystem::exists(enginePak) ? std::filesystem::file_size(enginePak) : 0;
		return cooked;
	}

	Result<std::filesystem::path> Exporter::WriteGameManifest(const std::filesystem::path& outputDirectory)
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");

		const Editor::ProjectFile file = project->GetFile();
		const auto scenePath = [this](AssetHandle handle) -> std::string
		{
			const AssetMetadata* metadata = m_Context.GetAssetManager()->GetMetadata(handle);
			// A scene the project names but the project does not carry is E003's
			// business; the manifest still has to name it, so the handle stands in
			// for the path rather than failing the whole export silently.
			if (metadata == nullptr)
				return FileSystem::ToUtf8(
					FileSystem::FromUtf8(std::string("Missing/") + Json::FromUUID(handle).get<std::string>() + ".scene"));
			return AssetsRelativePath(metadata->Path);
		};

		const Result<Json::Document> document = Basalt::BuildGameManifest(file, scenePath, EngineVersionString);
		if (document.IsError()) return Result<std::filesystem::path>(document.GetError());

		const std::filesystem::path directory = outputDirectory.empty() ? project->GetDirectory() : outputDirectory;
		if (const Result<void> created = FileSystem::CreateDirectories(directory); created.IsError())
			return Result<std::filesystem::path>(created.GetError());

		const std::filesystem::path manifest = directory / FileSystem::FromUtf8("game.json");
		if (const Result<void> written = Json::WriteFile(manifest, document.GetValue()); written.IsError())
			return Result<std::filesystem::path>(written.GetError());
		return manifest;
	}

	std::string Exporter::RuntimeNotFoundMessage(const RuntimeSearch& search) const
	{
		std::string searched;
		for (const std::filesystem::path& path : search.Searched)
		{
			if (!searched.empty()) searched += ", ";
			searched += FileSystem::ToUtf8(path);
		}
		// Section 12.1.1's directory names the configuration the way CMake does
		// (`Dist`, `Release`); the preset is spelled the way the presets are
		// spelled (`dist`, `release`). Both belong in the message.
		const std::string config = PackageConfigName();
		std::string preset = config;
		for (char& character : preset)
			character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
		return "Runtime binary for " + PlatformUtils::GetPlatformName() + "-" + config + " not found (searched: " + searched +
			"). Build the '" + preset + "' preset (cmake --build --preset " + preset + ") or set RuntimeDirectory.";
	}

	std::string Exporter::RuntimeVersionMismatchMessage(const std::filesystem::path& runtimeDirectory) const
	{
		Json::Document document = Json::Document::object();
		const Result<Json::Document> parsed = Json::ParseFile(runtimeDirectory / "runtime.json");
		if (!parsed.IsError()) document = parsed.GetValue();
		const std::string version = document.contains("EngineVersion") && document["EngineVersion"].is_string()
			? document["EngineVersion"].get<std::string>()
			: std::string{};
		if (!version.empty() && version == EngineVersionString) return {};
		return "Runtime version " + (version.empty() ? "<unknown>" : version) + " does not match editor version " + EngineVersionString;
	}

	Result<std::filesystem::path> Exporter::LayoutPackage(
		const std::filesystem::path& outputDirectory, const std::filesystem::path& runtimeDirectory)
	{
		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");
		const Editor::ProjectFile file = project->GetFile();

		const std::filesystem::path directory = outputDirectory.empty() ? project->GetDirectory() : outputDirectory;
		// `CookPaks` names them; the layout copies whatever it finds there.
		const std::filesystem::path gamePak = directory / FileSystem::FromUtf8(file.Name + ".pak");
		const std::filesystem::path enginePak = directory / FileSystem::FromUtf8("Basalt.pak");
		const std::filesystem::path manifest = directory / FileSystem::FromUtf8("game.json");

		// Step 7's source: the project's icon, or the engine's default one, which is
		// what W004 says an export without one uses.
		std::filesystem::path iconSource;
		if (file.Icon.IsValid())
		{
			if (const AssetMetadata* metadata = m_Context.GetAssetManager()->GetMetadata(file.Icon); metadata != nullptr)
				iconSource = project->GetAssetsDirectory() / FileSystem::FromUtf8(AssetsRelativePath(metadata->Path));
		}
		if (!std::filesystem::exists(iconSource))
			iconSource = PlatformUtils::GetExecutableDirectory() / "Resources" / "Branding" / "DefaultIcon.png";

		// Section 12.1.1's runtime: the caller may name one, otherwise the search runs.
		const RuntimeSearch search = FindRuntimeDirectory();
		std::filesystem::path runtime = runtimeDirectory.empty() ? search.Directory : runtimeDirectory;
		if (runtime.empty()) return MakeError(ErrorCode::NotFound, "{}", RuntimeNotFoundMessage(search));
		if (const std::string mismatch = RuntimeVersionMismatchMessage(runtime); !mismatch.empty())
			return MakeError(ErrorCode::VersionUnsupported, "{}", mismatch);

		Editor::PackageLayout layout;
		layout.RuntimeDirectory = runtime;
		layout.GamePak = gamePak;
		layout.EnginePak = enginePak;
		layout.GameManifest = manifest;
		layout.IconSourcePng = iconSource;
		layout.Name = file.Name;
		layout.Company = file.Company;
		layout.GameVersion = file.GameVersion;
		layout.BundleIdentifier = file.BundleIdentifier.empty() ? DefaultBundleIdentifier(file.Company, file.Name) : file.BundleIdentifier;
		const std::string suffix = PlatformUtils::GetPlatformName() == "macOS" ? ".app" : "";
		layout.PackagePath = directory / FileSystem::FromUtf8(file.Name + suffix);

		if (const Result<void> written = WritePackageLayout(layout); written.IsError())
			return Result<std::filesystem::path>(written.GetError());
		return layout.PackagePath;
	}

	Exporter::~Exporter()
	{
		if (m_Build.Worker.valid()) m_Build.Worker.wait();
	}

	std::filesystem::path Exporter::PackageExecutablePath(const std::filesystem::path& packagePath)
	{
		if (packagePath.empty()) return {};
		if (packagePath.extension() == ".app")
		{
			// Section 12.3.2: the bundle keeps the project's name in its executable,
			// and the bundle's own `.app` is not part of it.
			const std::string name = FileSystem::ToUtf8(packagePath.stem());
			return packagePath / "Contents" / "MacOS" / FileSystem::FromUtf8(name);
		}
		const std::string name = FileSystem::ToUtf8(packagePath.filename());
		// Section 12.3.1 and 12.3.3: the game is the runtime, renamed, next to the
		// launcher.
#ifdef _WIN32
		return packagePath / FileSystem::FromUtf8(name + ".exe");
#else
		return packagePath / FileSystem::FromUtf8(name);
#endif
	}

	bool Exporter::StartBuild(const ExportOptions& options)
	{
		if (m_Build.Active) return false;

		m_Build = Build{};
		m_Build.Active = true;
		m_Build.Options = options;
		m_Build.Phase = "Validate";

		Editor::Project* project = m_Context.GetActiveProject();
		if (project == nullptr)
		{
			m_Build.Failure = MakeError(ErrorCode::InvalidState, "no project is open");
			m_Build.Active = false;
			return false;
		}

		// Step 1: section 12.2.1. Any E-code stops the export before anything is
		// written, and the W-codes are what `ExportResult::Warnings` carries.
		m_Phase = Phase::Project;
		m_Messages.clear();
		while (RunPhase())
		{
		}
		for (const ExportMessage& message : m_Messages)
			if (!message.Code.empty() && message.Code[0] == 'W') m_Build.Result.Warnings.push_back(message);
		if (HasErrors())
		{
			std::string first;
			for (const ExportMessage& message : m_Messages)
			{
				if (message.Code.empty() || message.Code[0] != 'E') continue;
				if (!first.empty()) first += "; ";
				first += message.Code + ": " + message.Message;
			}
			m_Build.Failure = MakeError(ErrorCode::ValidationFailed, "{}", first);
			m_Build.Active = false;
			return false;
		}

		// Section 12.2's staging: everything is written here and only `Finalize`
		// moves it into place, so a failed export leaves the previous package alone.
		const std::filesystem::path outputDirectory = options.OutputDirectory.empty()
			? project->GetDirectory() / "Build" / FileSystem::FromUtf8(PlatformUtils::GetPlatformName())
			: options.OutputDirectory;
		m_Build.Output = outputDirectory;
		m_Build.Staging = outputDirectory / FileSystem::FromUtf8(StagingDirectoryName());
		if (const Result<void> created = FileSystem::CreateDirectories(m_Build.Staging); created.IsError())
		{
			m_Build.Failure = created.GetError();
			m_Build.Active = false;
			return false;
		}

		if (const Result<void> cooked = RunCookPhase(m_Build); cooked.IsError())
		{
			m_Build.Failure = cooked.GetError();
			m_Build.Active = false;
			std::error_code ignored;
			std::filesystem::remove_all(m_Build.Staging, ignored);
			m_Build.Staging.clear();
			return false;
		}
		return true;
	}

	Result<void> Exporter::RunCookPhase(Build& build)
	{
		// Steps 2 to 6.
		build.Phase = "Cook";
		const Result<CookedPaks> cooked = CookPaks(build.Staging);
		if (cooked.IsError()) return Result<void>(cooked.GetError());

		build.Result.GamePakSize = cooked.GetValue().GamePakSize;
		build.Result.EnginePakSize = cooked.GetValue().EnginePakSize;
		build.Result.AssetCount = cooked.GetValue().AssetCount;

		// Steps 7 and 8.
		build.Phase = "Package";
		const Result<std::filesystem::path> package = LayoutPackage(build.Staging, build.Options.RuntimeDirectory);
		if (package.IsError()) return Result<void>(package.GetError());
		build.Result.PackagePath = package.GetValue();
		build.Result.ExecutablePath = PackageExecutablePath(build.Result.PackagePath);

		// Steps 9 and 10 on a worker: the two steps with no bound on how long they
		// take. Everything they need is on disk by now, so the worker never touches
		// the editor's state.
		Editor::Project* project = m_Context.GetActiveProject();
		const std::filesystem::path workingDirectory = project == nullptr ? std::filesystem::path{} : project->GetDirectory();
		const std::string signing = ReadSettingsString(project->GetFile(), { "Export", "SigningCommand" });
		const ExportOptions options = build.Options;
		const std::filesystem::path staging = build.Staging;
		const std::filesystem::path executable = build.Result.ExecutablePath;
		// Shared rather than a pointer into the exporter: the worker outlives a job
		// that was cancelled, and a dangling `ExportResult*` there would be a use of
		// freed memory rather than a stale answer.
		// What the job's `Phase` reads while the worker runs: signing is instant and
		// the smoke test is the slow half of the two, and a caller watching a job is
		// interested in the slow half.
		m_Build.Phase = options.SmokeTestFrames == 0 ? "Finalize" : "Smoke test";
		const auto result = std::make_shared<ExportResult>();
		*result = build.Result;
		m_Build.SharedResult = result;
		build.Worker = std::async(std::launch::async,
			[signing, executable, staging, options, result, workingDirectory]() -> Result<void>
			{
				// Step 9.
				if (const Result<void> signedPackage = Editor::RunSigningCommand(signing, executable.parent_path(), workingDirectory);
					signedPackage.IsError())
					return signedPackage;

				// Step 10; skipped when the caller asked for no smoke test.
				if (options.SmokeTestFrames == 0) return {};

				const Result<SmokeTestResult> smoke = Editor::RunSmokeTest(executable, staging / "smoke.log", options.SmokeTestFrames);
				if (smoke.IsError()) return Result<void>(smoke.GetError());
				result->SmokeTest = smoke.GetValue();
				return {};
			});
		return {};
	}

	void Exporter::Finalize(Build& build) const
	{
		// `smoke.log` is deleted from the package before finalising (section 12.6).
		build.Phase = "Finalize";
		std::error_code ignored;
		std::filesystem::remove(build.Staging / "smoke.log", ignored);

		// The package is `<Output>/<Name>` once it is done, wherever it was built.
		const std::filesystem::path previous = build.Output / build.Result.PackagePath.filename();
		std::filesystem::remove_all(previous, ignored);
		if (const Result<void> created = FileSystem::CreateDirectories(build.Output); created.IsError()) return;
		std::filesystem::rename(build.Staging / build.Result.PackagePath.filename(), previous, ignored);
		std::filesystem::remove_all(build.Staging, ignored);

		// The answers name the package, and the smoke test ran the copy that is now
		// the final one.
		build.Result.PackagePath = previous;
		build.Result.ExecutablePath = PackageExecutablePath(previous);
	}

	void Exporter::TickBuild()
	{
		if (!m_Build.Active) return;
		if (!m_Build.Worker.valid())
		{
			// Nothing to wait for: the run ended in `StartBuild` or the smoke test
			// was skipped.
			Finalize(m_Build);
			m_Build.Active = false;
			return;
		}
		if (m_Build.Worker.wait_for(std::chrono::seconds{ 0 }) != std::future_status::ready) return;

		const Result<void> worker = m_Build.Worker.get();
		m_Build.Result = *m_Build.SharedResult;
		if (worker.IsError())
		{
			m_Build.Failure = worker.GetError();
			m_Build.Active = false;
			m_Build.SharedResult.reset();
			std::error_code ignored;
			std::filesystem::remove_all(m_Build.Staging, ignored);
			m_Build.Staging.clear();
			return;
		}

		// Section 12.2's Outcome: a failed smoke test still finalises the package so
		// it can be inspected, and the job still fails.
		Finalize(m_Build);
		m_Build.Active = false;
		if (m_Build.Result.SmokeTest.Ran && !m_Build.Result.SmokeTest.Passed)
			m_Build.Failure = MakeError(ErrorCode::ValidationFailed, "Smoke test failed: {}", m_Build.Result.SmokeTest.Summary);
	}

	Exporter::RuntimeSearch Exporter::FindRuntimeDirectory() const
	{
		RuntimeSearch search;
		const std::string platform = PlatformUtils::GetPlatformName();
		const std::string config = PackageConfigName();
		search.BinaryName = std::string("BasaltRuntime") + (platform == "Windows" ? ".exe" : "");

		std::filesystem::path installed = PlatformUtils::GetExecutableDirectory() / "Runtimes" / (platform + "-" + config);
		search.Searched.push_back(installed);
#ifdef BS_RUNTIMES_DIR
		std::filesystem::path builtIn = BS_RUNTIMES_DIR;
		search.Searched.push_back(builtIn / (platform + "-" + config));
		if (search.Searched.back() == search.Searched.front()) search.Searched.pop_back();
#endif

		for (const std::filesystem::path& candidate : search.Searched)
		{
			if (!std::filesystem::exists(candidate / search.BinaryName)) continue;
			search.Directory = candidate;
			break;
		}
		return search;
	}
} // namespace Basalt
