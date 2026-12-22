// Application tests, docs/design/13-Testing.md section 13.3.2 (Core table):
// 'Core: event dispatch stops at handled', 'Core: layer stack attach and
// detach order', 'Core: a finished run answers for itself with the layers
// still attached' and 'Core: main thread queue preserves submission order'.

#include "Basalt/Core/Application.h"

#include "Basalt/Core/Events/WindowEvents.h"
#include "Basalt/Core/Input.h"

#include <doctest.h>

#include <string>
#include <thread>
#include <utility>
#include <vector>

// The application under test: exposes the protected OnEvent so tests can
// dispatch window events without a window manager.
class TestApplication final : public Basalt::Application
{
public:
	using Basalt::Application::Application;

	void DispatchEvent(Basalt::Event& event) { OnEvent(event); }
};

// A headless application specification (no window manager needed).
static Basalt::ApplicationSpecification MakeHeadlessSpecification()
{
	Basalt::ApplicationSpecification specification;
	specification.Headless = true;
	return specification;
}

TEST_SUITE("Unit")
{
	TEST_CASE("Core: event dispatch stops at handled")
	{
		// 2 overlays and 2 layers; the second overlay in dispatch order
		// (the lower overlay) marks events handled. The top overlay sees the
		// event first; neither layer receives it (13 section 13.3.2, Core
		// table).
		std::vector<std::string> received;

		struct RecordingLayer final : public Basalt::Layer
		{
			RecordingLayer(const std::string& debugName, std::vector<std::string>& outReceived, bool markHandled)
				: Basalt::Layer(debugName),
				  m_Received(outReceived),
				  m_MarkHandled(markHandled)
			{
			}

			void OnEvent(Basalt::Event& event) override
			{
				m_Received.push_back(GetName());
				if (m_MarkHandled) event.Handled = true;
			}

		private:
			std::vector<std::string>& m_Received;
			bool m_MarkHandled = false;
		};

		// A plain event that no special handler matches; it goes straight to
		// the layer stack.
		struct TestEvent final : public Basalt::Event
		{
			BS_EVENT_CLASS_TYPE(None)
			BS_EVENT_CLASS_CATEGORY(Basalt::EventCategory::Application)
		};

		TestApplication app(MakeHeadlessSpecification());
		app.PushLayer(Basalt::CreateScope<RecordingLayer>("layer1", received, false));
		app.PushLayer(Basalt::CreateScope<RecordingLayer>("layer2", received, false));
		app.PushOverlay(Basalt::CreateScope<RecordingLayer>("overlay1", received, true));
		app.PushOverlay(Basalt::CreateScope<RecordingLayer>("overlay2", received, false));

		TestEvent event;
		app.DispatchEvent(event);

		// Top (last overlay) first; the handled flag stops propagation
		// before the layers.
		CHECK(received == std::vector<std::string>{ "overlay2", "overlay1" });
		CHECK(event.Handled);

		// The instance and thread queries (03 section 3.5.1).
		CHECK(&Basalt::Application::Get() == &app);
		CHECK(Basalt::Application::IsMainThread());

		// 03 section 3.6.3: `Input` holds a bare pointer to the window for
		// `SetCursorMode`, and the application stops pointing at it before the
		// window is destroyed. A test that ran after this one and asked `Input` for
		// the cursor mode would otherwise dereference a dead window.
		CHECK_MESSAGE(Basalt::Input::GetWindow() != nullptr, "the application registered its window");
	}

	TEST_CASE("Core: input stops pointing at the window when it goes away")
	{
		{
			TestApplication app(MakeHeadlessSpecification());
			CHECK_MESSAGE(Basalt::Input::GetWindow() != nullptr, "the application registered its window");
		} // The application and its window are destroyed here.

		CHECK_MESSAGE(Basalt::Input::GetWindow() == nullptr, "the window pointer is cleared before the window dies");
	}

	TEST_CASE("Core: layer stack attach and detach order")
	{
		// 3 layers pushed in order; attach runs in push order and the
		// application shutdown detaches in reverse order (13 section 13.3.2,
		// Core table; shutdown order 01 section 1.6.2 step 1).
		std::vector<std::string> events;

		struct OrderLayer final : public Basalt::Layer
		{
			explicit OrderLayer(const std::string& debugName, std::vector<std::string>& outEvents)
				: Basalt::Layer(debugName),
				  m_Events(outEvents)
			{
			}

			void OnAttach() override { m_Events.push_back("attach:" + GetName()); }
			void OnDetach() override { m_Events.push_back("detach:" + GetName()); }

		private:
			std::vector<std::string>& m_Events;
		};

		{
			TestApplication app(MakeHeadlessSpecification());
			app.PushLayer(Basalt::CreateScope<OrderLayer>("first", events));
			app.PushLayer(Basalt::CreateScope<OrderLayer>("second", events));
			app.PushOverlay(Basalt::CreateScope<OrderLayer>("third", events));
		} // The application shuts down here.

		CHECK(events ==
			std::vector<std::string>{
				"attach:first",
				"attach:second",
				"attach:third",
				"detach:third",
				"detach:second",
				"detach:first",
			});
	}

	TEST_CASE("Core: a finished run answers for itself with the layers still attached")
	{
		// 12-Export.md section 12.6: the exporter runs BasaltRuntime for N frames and
		// reads a verdict the executable writes when the run is over, so Run() has to
		// hand over at a moment where the frame count is final, the loop is not
		// running any more and the layers -- with the game's scripts in them -- are
		// still alive.
		struct QuitLayer final : public Basalt::Layer
		{
			explicit QuitLayer(uint32_t framesAfterWhichToQuit) : m_Frames(framesAfterWhichToQuit) {}

			void OnUpdate(Basalt::Timestep) override
			{
				if (++m_Updates >= m_Frames) Basalt::Application::Get().Close();
			}

			void OnDetach() override { m_Detached = true; }

			uint32_t m_Frames = 0;
			uint32_t m_Updates = 0;
			bool m_Detached = false;
		};
		struct RunApplication final : public Basalt::Application
		{
			using Basalt::Application::Application;

			// What OnRunComplete saw. -1 means the hook never ran.
			int64_t FramesAtHandover = -1;
			bool LayersStillAttached = false;
			bool LoopStillRunning = true;

			QuitLayer* m_Layer = nullptr;

		protected:
			void OnRunComplete() override
			{
				FramesAtHandover = static_cast<int64_t>(GetFrameIndex());
				LayersStillAttached = m_Layer != nullptr && !m_Layer->m_Detached;
				// Close() during the handover must not start another frame; Run()'s
				// loop is over by then either way.
				LoopStillRunning = !IsCloseRequested();
			}
		};

		RunApplication app(MakeHeadlessSpecification());
		Basalt::Scope<QuitLayer> layer = Basalt::CreateScope<QuitLayer>(5u);
		app.m_Layer = layer.get();
		app.PushLayer(std::move(layer));

		app.Run();

		CHECK(app.FramesAtHandover == 5);
		CHECK(app.LayersStillAttached);
		CHECK_FALSE(app.LoopStillRunning);
	}

	TEST_CASE("Core: main thread queue preserves submission order")
	{
		// 4 threads each submitting 250 numbered callbacks; each thread's
		// callbacks ran in that thread's submission order (13 section 13.3.2,
		// Core table; 03 section 3.9.2).
		TestApplication app(MakeHeadlessSpecification());

		constexpr int threadCount = 4;
		constexpr int perThread = 250;

		// Written only on the main thread (the callbacks run when the queue
		// is executed), so no synchronization is needed here.
		std::vector<std::vector<std::pair<int, int>>> actual(threadCount);

		std::vector<std::thread> threads;
		threads.reserve(threadCount);
		for (int threadIndex = 0; threadIndex < threadCount; ++threadIndex)
		{
			threads.emplace_back(
				[&app, &actual, threadIndex]
				{
					for (int sequence = 0; sequence < perThread; ++sequence)
						app.SubmitToMainThread(
							[&actual, threadIndex, sequence] { actual[threadIndex].push_back({ threadIndex, sequence }); });
				});
		}
		for (std::thread& thread : threads)
			thread.join();

		CHECK(Basalt::Application::IsMainThread());
		app.ExecuteMainThreadQueue();

		for (int threadIndex = 0; threadIndex < threadCount; ++threadIndex)
		{
			REQUIRE(actual[threadIndex].size() == perThread);
			for (int sequence = 0; sequence < perThread; ++sequence)
			{
				CHECK(actual[threadIndex][sequence].first == threadIndex);
				CHECK(actual[threadIndex][sequence].second == sequence);
			}
		}
	}
}
