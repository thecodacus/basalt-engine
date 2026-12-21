// HeadlessEditorFixture, docs/design/13-Testing.md section 13.2.3.

#include "Editor/Common/HeadlessEditorFixture.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Project/Project.h"

#include <doctest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <utility>

namespace Basalt::Testing
{
	namespace
	{
		// The repository's Tests/Projects directory: the fixture's templates
		// live there (13 section 13.2.3 and 13.3).
		std::filesystem::path ProjectsDirectory()
		{
			return std::filesystem::path(BS_TEST_DATA_DIR).parent_path() / "Projects";
		}

		// Copies `source` into `destination`, creating it. Used for the
		// FeatureTest and Sample templates.
		void CopyDirectory(const std::filesystem::path& source, const std::filesystem::path& destination)
		{
			const Result<void> created = FileSystem::CreateDirectories(destination);
			REQUIRE_MESSAGE(created.IsOk(), ("could not create " + FileSystem::ToUtf8(destination)));
			for (const std::filesystem::directory_entry& entry :
				std::filesystem::directory_iterator(source, std::filesystem::directory_options::skip_permission_denied))
			{
				const std::filesystem::path target = destination / entry.path().filename();
				if (entry.is_directory())
				{
					CopyDirectory(entry.path(), target);
				}
				else
				{
					const Result<void> copied = FileSystem::Copy(entry.path(), target, true);
					REQUIRE_MESSAGE(copied.IsOk(), ("could not copy " + FileSystem::ToUtf8(entry.path())));
				}
			}
		}
	} // namespace

	HeadlessEditorFixture::~HeadlessEditorFixture()
	{
		Stop();
	}

	void HeadlessEditorFixture::Start(const EditorFixtureOptions& options)
	{
		REQUIRE_MESSAGE(m_Application == nullptr, "the fixture is already running");

		// Step 1: the template project, copied to <temp dir>/Project.
		m_ProjectDirectory = GetTempDirectory() / "Project";
		switch (options.Template)
		{
			case EditorTemplate::Empty:
			{
				// The project.new skeleton (10-Editor.md section 10.2.3).
				const Result<Ref<Editor::Project>> project = Editor::Project::New(m_ProjectDirectory, "TestProject");
				if (!project.IsOk())
				{
					FAIL(("the Empty template could not be created: " + project.GetError().Message));
				}
				break;
			}
			case EditorTemplate::FeatureTest:
			case EditorTemplate::Sample:
			{
				std::filesystem::path source = ProjectsDirectory() / "FeatureTest";
				if (options.Template == EditorTemplate::Sample)
				{
					REQUIRE_MESSAGE(!options.SampleName.empty(), "the Sample template needs a SampleName");
					source = ProjectsDirectory() / "Samples" / options.SampleName;
				}
				// NOTE (M14): Tests/Projects/FeatureTest and the sample games are
				// filled in by the milestones that need them, so a template that
				// does not exist yet fails here rather than silently testing
				// nothing.
				const std::filesystem::path projectFile = source / FileSystem::FromUtf8(FileSystem::ToUtf8(source.filename()) + ".bsproj");
				const bool exists = std::filesystem::exists(projectFile);
				if (!exists)
				{
					const std::string message = "the template project '" + FileSystem::ToUtf8(source) + "' does not exist yet";
					FAIL(message);
				}
				CopyDirectory(source, m_ProjectDirectory);
				break;
			}
		}

		// Step 2: the editor, headless, without entering its run loop.
		ApplicationSpecification specification;
		specification.Name = "BasaltEditorTests";
		specification.Company = "Basalt";
		specification.Headless = true;
		specification.NullGpu = options.NullGpu;
		specification.Window.Width = options.ViewportWidth;
		specification.Window.Height = options.ViewportHeight;
		specification.FrameRateLimit = 0.0f;

		m_Application = CreateScope<Editor::EditorApplication>(specification);
		m_Application->GetEditorLayer().SetFileWatcherClock(options.FileClock);
		m_Application->GetEditorLayer().SetAutosaveClock(options.AutosaveClock);

		// The project opens after the application exists (10-Editor.md section
		// 10.1.1 step 5); Project::Open takes the folder or the .bsproj.
		const Result<void> opened = m_Application->GetEditorLayer().OpenProject(m_ProjectDirectory);
		if (!opened.IsOk())
		{
			FAIL(("the project could not be opened: " + opened.GetError().Message));
		}
		REQUIRE_MESSAGE(m_Application->IsProjectOpen(), "the editor has no open project");

		// Step 3: tick until the asset manager is idle.
		//
		// Two limits, because the imports run on the job system's worker threads and
		// a loop that only ticks starves them: on a four-core runner with four
		// editors in parallel the imports of a project nobody blinked at did not
		// finish inside the old 600-frame cap, and a frame count alone says nothing
		// about how long the machine was given. So a frame that finds work still
		// pending hands the CPU over, and the wait ends on whichever of the two
		// limits arrives first -- 60 seconds, or 5000 frames for a loop that could
		// step frames without any wall time passing.
		constexpr uint32_t maxFrames = 5000;
		constexpr auto importTimeout = std::chrono::seconds(60);
		const auto started = std::chrono::steady_clock::now();

		for (uint32_t frame = 0; frame < maxFrames; ++frame)
		{
			Tick(1);
			EditorAssetManager* assets = GetEditorLayer().GetContext().GetAssetManager();
			if (assets != nullptr && assets->IsIdle())
			{
				return;
			}
			if (std::chrono::steady_clock::now() - started >= importTimeout)
			{
				const std::string message = "Project import did not finish in " + std::to_string(importTimeout.count()) + " seconds";
				FAIL(message);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		const std::string timedOut = "Project import did not finish in " + std::to_string(maxFrames) + " frames";
		FAIL(timedOut);
	}

	void HeadlessEditorFixture::Stop()
	{
		if (m_Application == nullptr)
		{
			return;
		}
		// The editor.quit path with Force: true (10-Editor.md section 10.1.1).
		// The shutdown order runs from the layer's OnDetach as the application
		// is destroyed.
		static_cast<void>(m_Application->GetEditorLayer().RequestQuit(true));
		m_Application.reset();
		m_ProjectDirectory.clear();
	}

	Editor::EditorLayer& HeadlessEditorFixture::GetEditorLayer()
	{
		REQUIRE_MESSAGE(m_Application != nullptr, "the fixture is not running");
		return m_Application->GetEditorLayer();
	}

	RpcConnection HeadlessEditorFixture::GetRpc()
	{
		Editor::RpcServer* server = GetEditorLayer().GetRpcServer();
		REQUIRE_MESSAGE(server != nullptr, "the running editor has no rpc server");
		REQUIRE_MESSAGE(server->GetPort() != 0, "the editor's rpc server is not listening");
		RpcEndpoint endpoint;
		endpoint.Port = server->GetPort();
		endpoint.Token = server->GetToken();
		return RpcConnection(endpoint);
	}

	RpcConnection::Reply HeadlessEditorFixture::Call(
		const std::string_view method, const Basalt::Json::Document* params, const int expectedStatus, const std::int64_t id)
	{
		RpcConnection connection = GetRpc();

		RpcConnection::Request outgoing;
		Json::Document request = Json::Document::object();
		request["jsonrpc"] = Editor::JsonRpcVersion;
		request["id"] = static_cast<std::int64_t>(id);
		request["method"] = std::string(method);
		if (params != nullptr) request["params"] = *params;
		outgoing.Body = Json::DumpCompact(request);
		outgoing.Headers["Authorization"] = "Bearer " + connection.GetToken();

		// A long read timeout and a wall-clock deadline: under load one frame of this
		// editor takes a second rather than a millisecond, and a slow machine is not a
		// failure of the command under test.
		RpcConnection::Reply reply;
		std::atomic<bool> answered{ false };
		std::thread sender(
			[&]
			{
				reply = connection.Send(outgoing, 180);
				answered.store(true);
			});
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
		while (!answered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
		{
			Tick();
		}
		sender.join();

		REQUIRE_MESSAGE(reply.Status == expectedStatus, "rpc call '" << method << "' answered " << reply.Status);
		return reply;
	}

	EditorAssetManager& HeadlessEditorFixture::GetAssets()
	{
		EditorAssetManager* assets = GetEditorLayer().GetContext().GetAssetManager();
		REQUIRE_MESSAGE(assets != nullptr, "the running editor has no asset manager");
		return *assets;
	}

	void HeadlessEditorFixture::Tick(uint32_t frames)
	{
		REQUIRE_MESSAGE(m_Application != nullptr, "the fixture is not running");
		for (uint32_t frame = 0; frame < frames; ++frame)
		{
			m_Application->StepFrame(1.0f / 60.0f);
		}
	}
} // namespace Basalt::Testing
