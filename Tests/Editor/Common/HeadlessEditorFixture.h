// HeadlessEditorFixture, docs/design/13-Testing.md section 13.2.3: a
// TestEnvironment that runs a complete editor in-process, headless, against a
// temporary copy of a project, with the test thread acting as the main thread.
//
// M4.3 delivers the start/stop/tick operations and the project copy. M10.2 adds
// GetRpc(), the HTTP client for the server the fixture's editor started itself;
// the four operations of section 13.2.4 arrive with the command handlers.

#pragma once

#include "Basalt/Core/Clock.h"
#include "Common/TestEnvironment.h"
#include "Editor/AssetPipeline/DerivedDataCache.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/EditorApplication.h"
#include "RpcTestClient.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace Basalt::Testing
{
	// The editor's asset API is part of what these tests assert on, so the
	// fixture re-exports the names it needs.
	using Basalt::Editor::AssetRefreshResult;
	using Basalt::Editor::ComputeDerivedDataKey;
	using Basalt::Editor::DerivedDataBlob;
	using Basalt::Editor::DerivedDataCache;
	using Basalt::Editor::DerivedDataKeyInputs;
	using Basalt::Editor::DerivedDataPathFor;
	using Basalt::Editor::DerivedDataReadResult;
	using Basalt::Editor::EditorAssetManager;
	using Basalt::Editor::MetaPathFor;

	enum class EditorTemplate
	{
		Empty,       // The project.new skeleton of 10-Editor.md section 10.2.3.
		FeatureTest, // Tests/Projects/FeatureTest.
		Sample,      // Tests/Projects/Samples/<SampleName>.
	};

	struct EditorFixtureOptions
	{
		EditorTemplate Template = EditorTemplate::Empty;
		std::string SampleName;
		// Runs with no graphics device (01-Architecture.md section 1.7).
		bool NullGpu = false;
		// The clock the editor's file watcher runs on (04-AssetSystem.md section
		// 4.7 step 1); null is the process steady clock. A test that drives the
		// debounce passes a FakeClock (13-Testing.md section 13.2.5) and declares
		// it before the fixture, because the watcher keeps a reference to it.
		const IClock* FileClock = nullptr;
		// The clock the editor's autosave timer runs on (10-Editor.md section
		// 10.6.1); null is the process steady clock. Declared before the fixture,
		// like FileClock, because the service keeps a reference to it.
		const IClock* AutosaveClock = nullptr;
		uint32_t ViewportWidth = 640;
		uint32_t ViewportHeight = 360;
	};

	class HeadlessEditorFixture : public TestEnvironment
	{
	public:
		// Does not start the editor (13 section 13.2.3).
		HeadlessEditorFixture() = default;
		~HeadlessEditorFixture();

		HeadlessEditorFixture(const HeadlessEditorFixture&) = delete;
		HeadlessEditorFixture& operator=(const HeadlessEditorFixture&) = delete;

		// Copies the template project to <temp dir>/Project, creates the editor
		// headless without entering its run loop, opens the project and ticks
		// frames until the asset manager reports idle. Fails the test when the
		// import has not finished after 600 frames.
		void Start(const EditorFixtureOptions& options = {});

		// Shuts the editor down by the same path as `editor.quit` with
		// Force: true, then destroys the application. Called by the destructor.
		void Stop();

		// Runs that many complete editor frames on the calling thread.
		void Tick(uint32_t frames = 1);

		// The running editor's layer, which owns the context (10-Editor.md
		// section 10.1.2).
		Editor::EditorLayer& GetEditorLayer();

		// The running editor's asset manager.
		EditorAssetManager& GetAssets();

		// A client for the editor's own RPC server (11-AgentControl.md section
		// 11.2.2): the editor owns the server, so the port and the token are the ones
		// it picked at start-up. Fails the test when the editor was started with
		// --no-rpc or its server could not bind.
		RpcConnection GetRpc();

		// Calls `method` on the running editor and returns the reply. The handler
		// runs on the main thread, which in a fixture is the test thread, so the
		// request is sent from a helper thread while this one ticks the editor:
		// sending it here and ticking afterwards would wait for a queue that only
		// this thread runs (11-AgentControl.md section 11.2.4).
		//
		// `params` is sent as the params object; a null document sends none.
		// `expectedStatus` is 200 unless the test expects a transport-level failure.
		[[nodiscard]] RpcConnection::Reply Call(
			std::string_view method, const Basalt::Json::Document* params = nullptr, int expectedStatus = 200, std::int64_t id = 1);

		const std::filesystem::path& GetProjectDirectory() const { return m_ProjectDirectory; }

		// True between Start and Stop.
		bool IsRunning() const { return m_Application != nullptr; }

	private:
		std::filesystem::path m_ProjectDirectory;
		Basalt::Scope<Editor::EditorApplication> m_Application;
	};
} // namespace Basalt::Testing
