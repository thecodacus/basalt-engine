// Application implementation, docs/design/03-CoreSystems.md section 3.5.1.
// The init order is 01-Architecture.md section 1.6.1, the frame sequence is
// section 1.6.3 and the shutdown order is section 1.6.2; steps that belong
// to subsystems that do not exist yet are marked with NOTE comments.

#include "Basalt/Core/Application.h"

#include "Basalt/Core/Events/EventDispatcher.h"
#include "Basalt/Core/Events/WindowEvents.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Core/Version.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Platform/CrashHandler.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Reflection/ComponentRegistry.h"

#include <thread>

namespace Basalt
{
	Application::Application(const ApplicationSpecification& specification) : m_Specification(specification)
	{
		// 01 section 1.6.1 step 4: capture the main thread id (the crash
		// handler install below completes the step).
		s_MainThreadId = std::this_thread::get_id();
		s_Instance = this;

		// 01 section 1.6.1 step 3: resolve the log file, Log::Init. The test
		// harness has already initialised logging, so only init when nobody
		// else owns the log. NOTE (M15): the default log-file path
		// (<UserData>/<Company>/<Name>/Logs/...) needs game.json and
		// PlatformUtils::GetUserDataDirectory.
		if (!Log::IsInitialized())
		{
			LogSpecification logSpecification;
			if (!specification.LogFile.empty()) logSpecification.LogFile = specification.LogFile;
			if (specification.LoggingLevel.has_value())
			{
				logSpecification.ConsoleLevel = specification.LoggingLevel.value();
				logSpecification.FileLevel = specification.LoggingLevel.value();
			}
			Log::Init(logSpecification);
			m_OwnedLog = true;
		}

		// 01 section 1.6.1 step 4: CrashHandler::Install(<log dir>); the crash
		// directory is the directory of the log file, and with no log file
		// configured (NOTE M15: the default path needs game.json) it is
		// Logs/ next to the executable.
		{
			std::filesystem::path crashDirectory;
			if (!specification.LogFile.empty())
				crashDirectory = specification.LogFile.parent_path();
			else
				crashDirectory = PlatformUtils::GetExecutableDirectory() / "Logs";
			CrashHandler::Install(crashDirectory);
		}

		// 01 section 1.6.1 step 5: the banner, the command line and the CPU
		// thread count.
		std::string commandLineText;
		for (const std::string& argument : specification.CommandLine.GetRawArguments())
			commandLineText += (commandLineText.empty() ? "" : " ") + argument;
		BS_CORE_INFO("Basalt {} ({}, {}, commit {}); command line: '{}'; CPU threads: {}", EngineVersionString, EngineBuildConfig,
			PlatformUtils::GetPlatformName(), EngineGitCommit, commandLineText, std::thread::hardware_concurrency());

		// 01 section 1.6.1 step 6: the component registry. Everything that names a
		// component -- a scene file, the inspector, an RPC that adds one, the Lua API --
		// looks its descriptor up here, so a process that never initializes it cannot
		// read a scene at all. Initialize is idempotent, and the JSON migrations
		// register themselves the first time their format is read (03 section 3.11.2).
		ComponentRegistry::Initialize();

		// NOTE (M1.14): step 7 (ScriptEngine),
		// NOTE (M1.9): step 8 (ThreadPool) and NOTE (M1.10): step 9 (VFS
		// mounts) arrive with their milestones.

		// 01 section 1.6.1 step 10: the window. Window creation failure is a
		// fatal startup error (exit 3, 01 section 1.9.3); NOTE (M1.13): the
		// message box arrives with PlatformUtils::ShowMessageBox.
		Result<Scope<Window>> window = Window::Create(specification.Window, specification.Headless);
		if (window.IsError())
		{
			BS_CORE_ERROR_TAG("Platform", "Window creation failed: {}", window.GetError().Message);
			BS_CORE_VERIFY(false, "window creation failed: {}", window.GetError().Message);
		}
		m_Window = std::move(window).GetValue();
		m_Window->SetEventCallback([this](Event& event) { OnEvent(event); });
		// 09 section 9.6.12: a script sets the cursor mode through `Input`, which
		// forwards to the window it was given here.
		Input::SetWindow(m_Window.get());

		// 01 section 1.6.1 step 14 and 07-Physics.md section 7.2.1: Jolt's
		// allocator, type factory and assert hook are process globals, so they are
		// set up once here whatever the platform does with rendering. Physics has no
		// GPU dependency, which is why `--null-gpu` and `--headless` reach this too.
		PhysicsSystem::InitializeGlobal();

		// NOTE (M2): steps 11 and 12 (GraphicsDevice, Renderer), NOTE (M8):
		// step 13 (AudioEngine) and NOTE (M3): step 15 (BuiltinAssets) arrive with
		// their milestones.

		m_FrameRateLimit = specification.FrameRateLimit;
		if (m_FrameRateLimit <= 0.0f && specification.Headless) m_FrameRateLimit = 60.0f; // 01 section 1.6.3
		m_IsRenderingEnabled = !specification.NullGpu;
	}

	Application::~Application()
	{
		// The window member destructs after this body, and `Input` keeps a bare
		// pointer to it for `SetCursorMode`, so it stops pointing at it here rather
		// than at a window that is about to be destroyed.
		Input::SetWindow(nullptr);

		// 01 section 1.6.2 step 1: detach layers, top to bottom. PopLayer
		// misses the overlays and PopOverlay misses the normal layers, so
		// trying both pops whatever is on top.
		while (m_LayerStack.begin() != m_LayerStack.end())
		{
			Layer* top = m_LayerStack.rbegin()->get();
			Scope<Layer> popped = m_LayerStack.PopLayer(top);
			if (!popped) popped = m_LayerStack.PopOverlay(top);
			BS_CORE_ASSERT(popped != nullptr, "layer stack corruption");
			popped->OnDetach();
		}

		// 01 section 1.6.2 step 6 and 07-Physics.md section 7.2.1: after every layer
		// has been detached, so no `PhysicsSystem` instance can still exist -- the
		// call asserts on exactly that.
		PhysicsSystem::ShutdownGlobal();

		// NOTE: the rest of the shutdown order (steps 2-12: thread pool,
		// graphics, asset manager, audio, renderer, window, VFS, scripting)
		// arrives with its subsystem. The window member destructs with the
		// Application, which runs glfwTerminate for the last GlfwWindow.
		// Step 13 runs here: "Shutdown complete", then
		// CrashHandler::Uninstall(), then Log::Shutdown().
		if (m_OwnedLog) BS_CORE_INFO("Shutdown complete (exit code {})", m_ExitCode.load());
		CrashHandler::Uninstall();
		if (m_OwnedLog)
		{
			Log::Shutdown();
			m_OwnedLog = false;
		}

		s_Instance = nullptr;
	}

	void Application::Run()
	{
		// 01 section 1.6.3. The frame body itself is StepFrame; only the pacing
		// stays here.
		Timer frameTimer;
		bool firstFrame = true;

		while (!m_ShouldClose.load())
		{
			// Step 1: realDelta since the previous iteration's step 1; the
			// first frame uses 1/60 s.
			const float realDelta = firstFrame ? (1.0f / 60.0f) : frameTimer.Elapsed();
			frameTimer.Reset();
			firstFrame = false;
			StepFrame(realDelta);

			// Step 12: the pacing.
			float frameLimit = m_FrameRateLimit;
			if (frameLimit <= 0.0f && !m_IsRenderingEnabled && m_Window->IsMinimized())
				frameLimit = 30.0f; // a minimized game must not spin a core
			if (frameLimit > 0.0f)
			{
				const double targetSeconds = 1.0 / static_cast<double>(frameLimit);
				while (true)
				{
					const double elapsed = frameTimer.ElapsedMillis() / 1000.0;
					if (elapsed >= targetSeconds) break;
					const double remainingMilliseconds = (targetSeconds - elapsed) * 1000.0;
					// Sleep to 1 ms before the deadline, then spin.
					if (remainingMilliseconds > 1.0) PlatformUtils::SleepMilliseconds(static_cast<uint32_t>(remainingMilliseconds - 1.0));
				}
			}
		}

		// 12-Export.md section 12.6: the run is over, the layers are still here.
		OnRunComplete();
	}

	void Application::StepFrame(float realDelta)
	{
		// 01 section 1.6.3. Steps 2 (profiler), 4 (input), 6, 8 and 9
		// (graphics and ImGui) are skipped until their milestones arrive.
		m_InFrame = true;

		// Step 3: poll OS events; GLFW callbacks build events that reach
		// OnEvent, which dispatches them top-down through the layers.
		m_Window->PollEvents();

		// Step 4: input snapshot (01 section 1.6.3). Step 4's default is the whole
		// framebuffer with focus following the window, which is the runtime's rule;
		// the editor overrides ConfigureInputViewport (03 section 3.6.3).
		// Both start filled in, as the override's contract promises: an override that
		// decides there is no viewport to report leaves them alone, and a glm vector
		// that is default-initialised holds whatever the last stack frame left there.
		glm::vec2 viewportOrigin(0.0f);
		glm::vec2 viewportSize(static_cast<float>(m_Window->GetFramebufferWidth()), static_cast<float>(m_Window->GetFramebufferHeight()));
		bool gameHasFocus = m_Window->IsFocused();
		ConfigureInputViewport(viewportOrigin, viewportSize, gameHasFocus);
		Input::SetViewport(viewportOrigin, viewportSize, gameHasFocus);
		Input::BeginFrame();

		// Step 5: drain cross-thread work in submission order.
		ExecuteMainThreadQueue();

		// Steps 6 and 9: GraphicsDevice BeginFrame/EndFrame/Present.
		// NOTE (M2).

		// Step 7: every layer, bottom to top.
		for (auto& layer : m_LayerStack)
			layer->OnUpdate(Timestep(realDelta));

		// Step 8: the ImGui frame. NOTE: editor only.

		// Step 10: show the window after the first frame (avoids a white
		// flash, 01 section 1.6.1 step 17). HeadlessWindow::Show is a no-op.
		if (!m_WindowShown)
		{
			m_Window->Show();
			m_WindowShown = true;
		}

		// Step 11: apply deferred layer-stack changes in request order.
		for (PendingLayerOperation& operation : m_PendingLayerOperations)
			ApplyPendingLayerOperation(operation);
		m_PendingLayerOperations.clear();

		m_InFrame = false;

		// Step 12: the frame counter.
		++m_FrameIndex;
	}

	void Application::Close()
	{
		m_ShouldClose.store(true);
	}

	void Application::SetExitCode(int32_t exitCode)
	{
		m_ExitCode.store(exitCode);
	}

	int32_t Application::GetExitCode() const
	{
		return m_ExitCode.load();
	}

	void Application::PushLayer(Scope<Layer> layer)
	{
		if (m_InFrame)
		{
			m_PendingLayerOperations.push_back(PendingLayerOperation{
				.Type = PendingLayerOperation::Kind::Push,
				.OwnedLayer = std::move(layer),
				.LayerPointer = nullptr,
			});
			return;
		}
		Layer* raw = layer.get();
		m_LayerStack.PushLayer(std::move(layer));
		raw->OnAttach();
	}

	void Application::PushOverlay(Scope<Layer> overlay)
	{
		if (m_InFrame)
		{
			m_PendingLayerOperations.push_back(PendingLayerOperation{
				.Type = PendingLayerOperation::Kind::PushOverlay,
				.OwnedLayer = std::move(overlay),
				.LayerPointer = nullptr,
			});
			return;
		}
		Layer* raw = overlay.get();
		m_LayerStack.PushOverlay(std::move(overlay));
		raw->OnAttach();
	}

	Scope<Layer> Application::PopLayer(Layer* layer)
	{
		if (m_InFrame)
		{
			m_PendingLayerOperations.push_back(PendingLayerOperation{
				.Type = PendingLayerOperation::Kind::Pop,
				.OwnedLayer = nullptr,
				.LayerPointer = layer,
			});
			return nullptr;
		}
		Scope<Layer> popped = m_LayerStack.PopLayer(layer);
		if (!popped) popped = m_LayerStack.PopOverlay(layer);
		if (popped) popped->OnDetach();
		return popped;
	}

	void Application::ApplyPendingLayerOperation(PendingLayerOperation& operation)
	{
		switch (operation.Type)
		{
			case PendingLayerOperation::Kind::Push:
			{
				Layer* raw = operation.OwnedLayer.get();
				m_LayerStack.PushLayer(std::move(operation.OwnedLayer));
				raw->OnAttach();
				break;
			}
			case PendingLayerOperation::Kind::PushOverlay:
			{
				Layer* raw = operation.OwnedLayer.get();
				m_LayerStack.PushOverlay(std::move(operation.OwnedLayer));
				raw->OnAttach();
				break;
			}
			case PendingLayerOperation::Kind::Pop:
			{
				// The deferred PopLayer returned nullptr; detach and drop the
				// layer here (03 section 3.5.1).
				Scope<Layer> popped = m_LayerStack.PopLayer(operation.LayerPointer);
				if (!popped) popped = m_LayerStack.PopOverlay(operation.LayerPointer);
				if (popped) popped->OnDetach();
				break;
			}
		}
	}

	void Application::SubmitToMainThread(std::function<void()> function)
	{
		std::lock_guard lock(m_MainThreadQueueMutex);
		m_MainThreadQueue.push_back(std::move(function));
	}

	void Application::ExecuteMainThreadQueue()
	{
		// Swap the queue out under the lock; functions submitted while it
		// drains run in the next frame (03 section 3.9.2).
		std::vector<std::function<void()>> queue;
		{
			std::lock_guard lock(m_MainThreadQueueMutex);
			queue.swap(m_MainThreadQueue);
		}
		for (std::function<void()>& function : queue)
			function();
	}

	void Application::ConfigureInputViewport(glm::vec2& origin, glm::vec2& size, bool& gameHasFocus)
	{
		origin = glm::vec2(0.0f);
		gameHasFocus = m_Window != nullptr && m_Window->IsFocused();
	}

	void Application::OnEvent(Event& event)
	{
		// Window events feed the input collector (03 section 3.6.3).
		Input::OnEvent(event);

		// 03-CoreSystems.md section 3.5.3: the layers see an event before the
		// application does, so the editor can mark WindowClose Handled to show its
		// unsaved-changes prompt (10-Editor.md section 10.6.3) instead of closing.
		// Input::OnEvent above still collects every event, handled or not.
		auto layer = m_LayerStack.rbegin();
		while (layer != m_LayerStack.rend())
		{
			(*layer)->OnEvent(event);
			if (event.Handled) return;
			++layer;
		}

		EventDispatcher dispatcher(event);

		dispatcher.Dispatch<WindowCloseEvent>(
			[this](WindowCloseEvent&)
			{
				Close();
				return true;
			});

		dispatcher.Dispatch<WindowResizeEvent>(
			[this](WindowResizeEvent& resizeEvent)
			{
				// A 0x0 framebuffer means minimized. NOTE (M2): tell
				// GraphicsDevice to recreate the swapchain.
				const bool minimized = resizeEvent.GetWidth() == 0 && resizeEvent.GetHeight() == 0;
				m_IsRenderingEnabled = !m_Specification.NullGpu && !minimized;
				return true;
			});

		dispatcher.Dispatch<WindowMinimizeEvent>(
			[this](WindowMinimizeEvent& minimizeEvent)
			{
				// NOTE (M2): tell GraphicsDevice to recreate the swapchain.
				m_IsRenderingEnabled = !m_Specification.NullGpu && !minimizeEvent.GetMinimized();
				return true;
			});
	}

	Application& Application::Get()
	{
		BS_CORE_ASSERT(s_Instance != nullptr, "Application::Get() called before an Application exists");
		return *s_Instance;
	}

	bool Application::IsMainThread()
	{
		// Before the first Application exists nothing has claimed the main thread,
		// and a process that has not started one is on it: a test harness that
		// drives an engine library directly is the main thread by definition.
		if (s_MainThreadId == std::thread::id{}) return true;
		return std::this_thread::get_id() == s_MainThreadId;
	}
}
