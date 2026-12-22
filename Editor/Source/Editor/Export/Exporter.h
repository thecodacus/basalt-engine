// The exporter of docs/design/12-Export.md section 12.2.
//
// An exported game is a folder (an `.app` bundle on macOS) with a runtime, two
// `.pak` archives, a manifest and platform libraries, and this class is what turns
// a project into one. Section 12.2.1's validation is the first half of the
// pipeline and the half `export.validate` runs on its own: a project that fails it
// cannot be exported, and the agent that asked for the export gets the same list of
// messages the pipeline would have stopped on.
//
// Validation runs in stages rather than in one call, because section 12.2.1's E008
// load test starts a scene and runs a frame of it and section 11.4.20 flags the RPC
// frame-spanning. `RunPhase` advances one stage on the main thread and answers
// whether there is more; `Validate` runs every stage in one call, which is what the
// pipeline's step 1 does.
//
// The messages come out in the order of section 12.2.1's table: every stage emits
// its own codes in that order, and the stages run in that order.

#pragma once

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/Export/Cooker.h"

#include <cstdint>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <vector>

namespace Basalt
{
	class Scene;

	namespace Editor
	{
		class EditorContext;
		class EditorLayer;
		class Project;
	} // namespace Editor

	// One message of section 12.2.1. `Code` is one of that section's E- and W-codes,
	// `Message` is the section's exact text, and `AssetPath`/`Line` are empty and zero
	// when the message is not about one asset or one line of one script.
	struct ExportMessage
	{
		std::string Code;
		std::string Message;
		std::string AssetPath;
		uint32_t Line = 0;

		[[nodiscard]] Json::Document ToJson() const;
	};

	// Section 12.2's `ExportConfig`: which build of the runtime a package carries.
	enum class ExportConfig : uint8_t
	{
		Dist = 0,
		Release = 1,
	};

	// Section 12.2's `ExportOptions`: what `export.build` and File > Export ask for.
	struct ExportOptions
	{
		// Where the package folder (or `.app`) is created; empty is the caller's
		// default of `<Project>/Build/<Platform>`.
		std::filesystem::path OutputDirectory;
		ExportConfig Config = ExportConfig::Dist;
		// Section 12.6; 0 skips the smoke test.
		uint32_t SmokeTestFrames = 300;
		// Empty runs section 12.1.1's search.
		std::filesystem::path RuntimeDirectory;
	};

	// Section 12.2's `SmokeTestResult`: what the packaged runtime answered.
	struct SmokeTestResult
	{
		// The smoke test was started at all.
		bool Ran = false;
		// Section 12.6's five rules held.
		bool Passed = false;
		// The runtime's exit code: 0 passed, 1 failed the rules, anything else did
		// not get that far.
		int32_t ExitCode = 0;
		// The frames the runtime reported.
		uint32_t Frames = 0;
		// The runtime's `SMOKE TEST ...` line, or the reason there was none.
		std::string Summary;
		// The last 200 lines of the run's log.
		std::vector<std::string> LogTail;

		// Section 11.4.20's `SmokeTest` object.
		[[nodiscard]] Json::Document ToJson() const;
	};

	// Section 12.2's `ExportResult`: what a finished export answers with.
	struct ExportResult
	{
		// The package folder, or the `.app` on macOS.
		std::filesystem::path PackagePath;
		// The game executable inside it.
		std::filesystem::path ExecutablePath;
		uint64_t GamePakSize = 0;
		uint64_t EnginePakSize = 0;
		// The asset entries in the game pak.
		uint32_t AssetCount = 0;
		// Every W-code the run produced.
		std::vector<ExportMessage> Warnings;
		SmokeTestResult SmokeTest;

		// Section 11.4.20's job result for `export.build`.
		[[nodiscard]] Json::Document ToJson() const;
	};

	class Exporter
	{
	public:
		// Both references are non-owning and outlive the exporter: the layer owns the
		// scenes section 12.2.1's load test reads.
		Exporter(Editor::EditorContext& context, Editor::EditorLayer& layer);

		// Waits for a signing command or smoke test that is still running. Cancelling
		// an export cannot unstart those, and letting the worker outlive the exporter
		// would leave it writing into a directory that is gone.
		~Exporter();

		// Section 12.2.1's rules, in order, in stages. False once every stage has run;
		// calling it again does nothing. Main thread only.
		bool RunPhase();

		// Every stage at once: section 12.2's `Validate`, which step 1 of the pipeline
		// and 11-AgentControl.md section 11.4.20's `export.validate` both answer from.
		[[nodiscard]] std::vector<ExportMessage> Validate();

		// True once `RunPhase` has answered false.
		[[nodiscard]] bool IsFinished() const { return m_Phase >= Phase::Count; }

		// Every message collected so far, errors first because the codes are ordered
		// that way anyway.
		[[nodiscard]] std::vector<ExportMessage> Messages() const { return m_Messages; }

		// Section 12.2.1's errors only, which is what stops an export.
		[[nodiscard]] bool HasErrors() const;

		// Section 12.1.1's search order, resolved for a default `ExportOptions`:
		// the `RuntimeDirectory` option when set, the installed-editor layout beside
		// the executable, then `BS_RUNTIMES_DIR`. E010's message names what was
		// searched, so the answer and the message cannot disagree.
		struct RuntimeSearch
		{
			std::vector<std::filesystem::path> Searched;
			std::filesystem::path Directory; // empty when none of them holds a runtime
			std::string BinaryName;
		};
		[[nodiscard]] RuntimeSearch FindRuntimeDirectory() const;

		// E010's and E011's texts, in one place: the validation phase collects them as
		// messages and `LayoutPackage` fails with them, and the two must not drift.
		[[nodiscard]] std::string RuntimeNotFoundMessage(const RuntimeSearch& search) const;
		[[nodiscard]] std::string RuntimeVersionMismatchMessage(const std::filesystem::path& runtimeDirectory) const;

		// Section 12.2's steps 2 to 5: the packing set of 04-AssetSystem.md section
		// 4.6.1, one runtime blob per entry, and the two paks. This is the half of
		// the pipeline that does not need a package layout yet, so it writes both
		// paks straight into `outputDirectory` as `<Name>.pak` and `Basalt.pak`;
		// M15.3 moves the writing into the staging directory of section 12.2 and
		// M15.5 turns the whole run into the `export.build` job.
		struct CookedPaks
		{
			std::filesystem::path GamePakPath;
			std::filesystem::path EnginePakPath;
			uint32_t AssetCount = 0;
			uint64_t GamePakSize = 0;
			uint64_t EnginePakSize = 0;
			std::vector<PackedAsset> Set;
		};
		[[nodiscard]] Result<CookedPaks> CookPaks(const std::filesystem::path& outputDirectory);

		// Step 6 of 12-Export.md section 12.2: `game.json`, the only file the
		// runtime reads for its configuration (12-Export.md section 12.4).
		[[nodiscard]] Result<std::filesystem::path> WriteGameManifest(const std::filesystem::path& outputDirectory);

		// Steps 7 and 8 of 12-Export.md section 12.2: the icons of section 12.3.4 and
		// the platform layout of section 12.3. `CookPaks` has to have written the two
		// paks and `game.json` into `outputDirectory` first; they are what gets copied
		// into the package. An empty `runtimeDirectory` runs section 12.1.1's search.
		[[nodiscard]] Result<std::filesystem::path> LayoutPackage(
			const std::filesystem::path& outputDirectory, const std::filesystem::path& runtimeDirectory = {});

		// Section 12.2's pipeline as the job `export.build` drives, in three calls
		// rather than one, because two of its steps can take minutes:
		//
		//   StartBuild  steps 1 to 8, main thread, and then the worker starts
		//   TickBuild   polls the worker and runs step 11 when it is done
		//   IsBuilding  false once the job is over, however it ended
		//
		// Steps 1 to 8 stay on the main thread because the cook reads the asset
		// manager and the scenes the editor owns; steps 9 and 10 -- the signing command
		// and the smoke test -- are the only ones with no bound on how long they take,
		// so those are what the worker carries. Section 12.2 puts the cook on a worker
		// too; until the asset manager can be imported from one, that is recorded as a
		// divergence rather than pretended.
		//
		// `StartBuild` returns false when an export is already running or the project
		// cannot be exported at all, in which case `GetBuildFailure` says why.
		bool StartBuild(const ExportOptions& options);
		// Main thread only, once per frame.
		void TickBuild();
		[[nodiscard]] bool IsBuilding() const { return m_Build.Active; }
		// What the pipeline is doing right now, which section 11.4.21's `Phase` shows
		// and an agent reads while `job.wait` is still waiting.
		[[nodiscard]] const std::string& GetBuildPhase() const { return m_Build.Phase; }

		// Valid once `IsBuilding` is false: the failure of the step that ended the
		// job, empty when it succeeded.
		[[nodiscard]] const Error* GetBuildFailure() const { return m_Build.Failure.has_value() ? &*m_Build.Failure : nullptr; }
		// What the run produced. Meaningful once `IsBuilding` is false and there is
		// no failure -- or when the smoke test failed, which still finalises the
		// package so it can be inspected (section 12.2's Outcome).
		[[nodiscard]] const ExportResult& GetBuildResult() const { return m_Build.Result; }

		// The executable of a package: `<Name>` on Windows and Linux, and the bundle's
		// `Contents/MacOS/<Name>` on macOS. Empty for a path that is not a package.
		[[nodiscard]] static std::filesystem::path PackageExecutablePath(const std::filesystem::path& packagePath);

	private:
		enum class Phase
		{
			// E001 to E004: the startup scene, the build scenes and whether they load.
			Project,
			// E005 to E007: everything the build scenes reach, and the scripts among them.
			Assets,
			// E008: one build scene per phase, started and stepped headless.
			LoadTest,
			// E009 to E014: the package name, the runtime, the icon, the output
			// directory and the game version.
			Package,
			// W001 to W006: the string literals in the scripts and the project settings.
			Literals,
			Count
		};

		void RunProjectPhase();
		void RunAssetPhase();
		void RunLoadTestPhase();
		void RunPackagePhase();
		void RunLiteralPhase();

		// E001 to E003: which scenes are in play at all. Fills `m_BuildScenes` with the
		// assets-relative path of every build scene that exists.
		void CollectBuildScenes(const Editor::Project& project);

		// Section 4.3.1's dependency graph walked transitively, in the order the scenes
		// were loaded and each scene's dependencies were registered. Returns the handles
		// in visit order; a scene that did not load contributes nothing.
		void CollectDependencies(std::vector<AssetHandle>& out, const AssetHandle& root) const;

		// E008: starts `scene` in a fresh session, runs one fixed step and stops it,
		// counting the Error and Critical records the run wrote.
		struct LoadTestResult
		{
			uint32_t ErrorCount = 0;
			std::string FirstMessage;
		};
		[[nodiscard]] LoadTestResult LoadTestScene(const AssetHandle& scene) const;

		// One run of section 12.2's pipeline. `Worker` carries steps 9 and 10 while
		// the main thread goes back to the editor.
		struct Build
		{
			bool Active = false;
			ExportOptions Options;
			// Where the package ends up, and `Staging` where it is built.
			std::filesystem::path Output;
			std::filesystem::path Staging;
			std::string Phase;
			ExportResult Result;
			// Steps 9 and 10, off the main thread. Started before the worker runs, so
			// a failure is still reported through `Failure`.
			// Qualified: the member `Result` below hides the template name here.
			std::shared_future<Basalt::Result<void>> Worker;
			// The result the worker writes into, so it never holds a pointer into this
			// exporter.
			std::shared_ptr<ExportResult> SharedResult;
			std::optional<Error> Failure;
		};
		Build m_Build;

		// Steps 2 to 8 into the staging directory, and the worker's work as a lambda
		// over what they produced.
		Result<void> RunCookPhase(Build& build);
		// Step 11: the staging directory replaces the previous package.
		void Finalize(Build& build) const;

		Editor::EditorContext& m_Context;
		Editor::EditorLayer& m_Layer;

		Phase m_Phase = Phase::Project;
		std::vector<ExportMessage> m_Messages;

		// The build scenes that loaded, in project order, with their paths. E005 to
		// E008 and W002/W005 all read from here.
		struct LoadedScene
		{
			AssetHandle Handle;
			std::string Path;
			// Not `Scene`: a member of that name would change the meaning of the type
			// inside its own declaration, which GCC refuses.
			Ref<Scene> Loaded;
		};
		std::vector<LoadedScene> m_Scenes;
		// The build scenes E008 has not run yet, walked one per phase.
		std::vector<AssetHandle> m_PendingLoadTest;
		// Everything the build scenes reach, in visit order, with the asset that
		// reached it first -- E005's message names the referrer.
		struct CollectedAsset
		{
			AssetHandle Handle;
			std::string Path;
			std::string Referrer;
		};
		std::vector<CollectedAsset> m_Collected;
	};
} // namespace Basalt
