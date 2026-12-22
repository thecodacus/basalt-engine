// Application, docs/design/03-CoreSystems.md section 3.5.1.
//
// One instance per process. The constructor runs the initialisation order of
// 01-Architecture.md section 1.6.1 and the destructor the shutdown order of
// section 1.6.2; Run() is the main loop of section 1.6.3. Steps that belong
// to subsystems that do not exist yet are marked with NOTE comments.

#pragma once

#include "Basalt/Core/CommandLine.h"
#include "Basalt/Core/Layer.h"
#include "Basalt/Core/LayerStack.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Window.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace Basalt
{
	// The application parameters (03 section 3.5.1).
	struct ApplicationSpecification
	{
		// Default window title; user-data folder name.
		std::string Name = "Basalt";
		// User-data folder is <UserData>/<Company>/<Name>.
		std::string Company = "Basalt";
		// 03 section 3.13.
		ParsedCommandLine CommandLine;
		// 03 section 3.6.1.
		WindowSpecification Window;
		// --headless.
		bool Headless = false;
		// --null-gpu (requires Headless).
		bool NullGpu = false;
		// true in Debug; Release/Dist only with --vk-validation.
		bool EnableVulkanValidation = false;
		// --renderdoc (not in Dist).
		bool EnableRenderDoc = false;
		// --gpu; -1 = automatic choice.
		int32_t GpuIndex = -1;
		// Hz; 0 = unlimited (VSync paces). Headless default 60.
		float FrameRateLimit = 0.0f;
		// Resolved before Log::Init.
		std::filesystem::path LogFile;
		// --log-level. Named `LoggingLevel`, not `LogLevel`: in GCC 13 a member
		// with the same name as a type in scope is a -Wchanges-meaning error.
		std::optional<LogLevel> LoggingLevel;
		// 12-Export.md section 12.6's `--smoke-test N`; 0 runs a normal game.
		// Who stops the loop and who answers for the result is up to the
		// executable -- BasaltRuntime is -- but the number is part of the
		// process specification like every other option of 01 section 1.9.2.
		uint32_t SmokeTestFrames = 0;
	};

	// The engine application (03 section 3.5.1).
	class Application
	{
	public:
		explicit Application(const ApplicationSpecification& specification);
		virtual ~Application();

		Application(const Application&) = delete;
		void operator=(const Application&) = delete;

		// The main loop (01 section 1.6.3) until Close(); returns normally.
		void Run();

		// One complete frame body (01 section 1.6.3) on the calling thread,
		// without the pacing. Run() calls it every iteration; the headless
		// editor fixture uses it to drive an editor from a test thread
		// (13-Testing.md section 13.2.3 "tick").
		void StepFrame(float realDelta);

		// The loop exits after the current frame. Thread-safe.
		void Close();

		// True once Close() was called. The editor's quit path checks this so a
		// refused quit can tell the caller the application is still running.
		// Thread-safe.
		[[nodiscard]] bool IsCloseRequested() const { return m_ShouldClose.load(); }

		// The value main returns. Thread-safe.
		void SetExitCode(int32_t exitCode);
		int32_t GetExitCode() const;

		// 03 section 3.5.2; deferred to frame step 11 if called during a
		// frame. Main thread only.
		void PushLayer(Scope<Layer> layer);
		void PushOverlay(Scope<Layer> overlay);
		// Immediate outside a frame (returns ownership); during a frame it
		// is deferred and returns nullptr.
		Scope<Layer> PopLayer(Layer* layer);

		// Queued; runs at the next frame step 5 (03 section 3.9.2). Thread-safe.
		void SubmitToMainThread(std::function<void()> function);

		// Runs every queued cross-thread function in submission order (frame
		// step 5). Public so tests can execute the queue directly.
		void ExecuteMainThreadQueue();

		Window& GetWindow() { return *m_Window; }

		// NOTE (M2): false until GraphicsDevice exists; --null-gpu keeps it
		// false for the life of the process.
		bool HasGraphicsDevice() const { return false; }
		// NOTE (M2): GetGraphicsDevice arrives with GraphicsDevice.

		const ApplicationSpecification& GetSpecification() const { return m_Specification; }

		// Starts at 0; increments once per completed frame.
		uint64_t GetFrameIndex() const { return m_FrameIndex; }

		// false while minimized or with --null-gpu.
		bool IsRenderingEnabled() const { return m_IsRenderingEnabled; }

		// 0 = unlimited.
		void SetFrameRateLimit(float hz) { m_FrameRateLimit = hz; }

		// Asserts that an instance exists.
		static Application& Get();

		// Compares with the thread id captured in the constructor.
		static bool IsMainThread();

	protected:
		// Handles WindowClose, WindowResize and WindowMinimize (03 section
		// 3.5.3), then the layer stack top-down.
		virtual void OnEvent(Event& event);

		// Called once by Run() after the loop ends and before the layers are
		// popped, so an executable can answer for a run it drove: BasaltRuntime's
		// `--smoke-test` writes its verdict here (12-Export.md section 12.6),
		// which is the one moment where "the process exited normally" is a fact
		// rather than a hope. The layers, the scene and the scripts are all still
		// alive.
		virtual void OnRunComplete() {}

		// Step 4's input viewport (03-CoreSystems.md section 3.6.3): the rectangle in
		// framebuffer pixels a game's mouse coordinates are measured from, and whether
		// the game has input focus at all. The arguments arrive with the whole window
		// filled in -- the runtime's rule, and what an override that changes nothing
		// leaves alone; the editor overrides it to hand the game the game view's image
		// rect and the focus rule of 10-Editor.md section 10.3.2, so a key typed into a
		// panel does not drive the game.
		virtual void ConfigureInputViewport(glm::vec2& origin, glm::vec2& size, bool& gameHasFocus);

	private:
		// A layer-stack change requested during a frame (03 section 3.5.1).
		struct PendingLayerOperation
		{
			enum class Kind
			{
				Push,
				PushOverlay,
				Pop,
			};
			Kind Type = Kind::Push;
			// The layer for Push and PushOverlay; the raw pointer for Pop.
			// OwnedLayer, not Layer: a member named Layer changes the meaning
			// of the type name inside the struct (-Wchanges-meaning).
			Scope<Layer> OwnedLayer;
			Layer* LayerPointer = nullptr;
		};

		// Applies one pending layer-stack change (frame step 11) without
		// re-queueing; the Scope moves out of the operation.
		void ApplyPendingLayerOperation(PendingLayerOperation& operation);

		ApplicationSpecification m_Specification;

		Scope<Window> m_Window;
		LayerStack m_LayerStack;

		// True while the Run() loop body executes; layer-stack changes made
		// then are queued instead of applied.
		bool m_InFrame = false;
		std::vector<PendingLayerOperation> m_PendingLayerOperations;

		// Guarded by m_MainThreadQueueMutex (03 section 3.9.2).
		mutable std::mutex m_MainThreadQueueMutex;
		std::vector<std::function<void()>> m_MainThreadQueue;

		std::atomic<bool> m_ShouldClose{ false };
		std::atomic<int32_t> m_ExitCode{ 0 };

		uint64_t m_FrameIndex = 0;
		// True once the first frame has shown the window (frame step 10).
		bool m_WindowShown = false;
		float m_FrameRateLimit = 0.0f;
		bool m_IsRenderingEnabled = true;
		// True when the Application constructor called Log::Init itself; the
		// shutdown order only shuts the log down then (the test harness owns
		// the log otherwise).
		bool m_OwnedLog = false;

		// One instance per process (03 section 3.5.1).
		static inline Application* s_Instance = nullptr;
		static inline std::thread::id s_MainThreadId;
	};
}
