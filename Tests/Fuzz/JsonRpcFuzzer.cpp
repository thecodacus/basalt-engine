// JsonRpcFuzzer, docs/design/02-RepoAndBuild.md section 2.2.8's fuzz-target table:
// the bytes libFuzzer hands over are sent to the editor's RPC server as the body of
// a real HTTP POST, exactly as an agent's request would be. The target passes when
// none of them crashes the server, the parser, the schema validator or a handler,
// and trips no sanitizer.
//
// It is a whole editor's worth of machinery for that: a context with no GPU, the
// real command registry, the real dispatcher and the real HTTP server, because a
// fuzzer that called the parser directly would miss everything between the socket
// and the handler -- and that is where a request from outside arrives.
//
// Built only with BS_BUILD_FUZZERS and run only by the nightly `fuzz` job
// (13-Testing.md section 13.8.4); it is not registered with CTest. The committed
// corpus in Tests/Data/Fuzz/Rpc/ seeds it.

#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Editor/EditorContext.h"
#include "Editor/Rpc/CommandRegistry.h"
#include "Editor/Rpc/Handlers/ComponentCommands.h"
#include "Editor/Rpc/Handlers/EngineCommands.h"
#include "Editor/Rpc/Handlers/JobCommands.h"
#include "Editor/Rpc/Handlers/LuaCommands.h"
#include "Editor/Rpc/Handlers/ScriptCommands.h"
#include "Editor/Rpc/Handlers/SelectionCommands.h"
#include "Editor/Rpc/RpcDispatcher.h"
#include "Editor/Rpc/RpcServer.h"

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace
{
	// The editor the fuzzed requests are sent to: one for the whole run, because
	// binding a port per input would fuzz the operating system rather than the server.
	// What varies is the request.
	struct Harness
	{
		static constexpr std::uint32_t WorkerThreads = 2;

		Basalt::ThreadPool Pool{ WorkerThreads };
		// No GPU: 01-Architecture.md section 1.7's null device, which the editor
		// supports for exactly this kind of headless run.
		std::unique_ptr<Basalt::Editor::EditorContext> Context;
		Basalt::Editor::CommandRegistry Registry;
		std::unique_ptr<Basalt::Editor::RpcDispatcher> Dispatcher;
		Basalt::Editor::RpcServer Server;
		std::thread Pump;
		std::atomic_bool Running{ true };
		std::uint16_t Port = 0;
		std::string Token;
	};

	// Section 10.1.1 step 1: the queue runs on the frame, and in the editor the frame
	// runs on the main thread while the HTTP thread waits for its answer. The fuzzer
	// fuzzes on one thread, so the queue is pumped here and the fuzz thread does what
	// the HTTP thread does.
	void PumpQueue(Basalt::Editor::RpcDispatcher& dispatcher, const std::atomic_bool& running)
	{
		while (running.load(std::memory_order_relaxed))
		{
			dispatcher.ProcessQueue();
			std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		}
	}

	std::unique_ptr<Harness> g_Harness;

	void StartHarness()
	{
		std::unique_ptr<Harness> harness = std::make_unique<Harness>();
		harness->Context = std::make_unique<Basalt::Editor::EditorContext>(harness->Pool, nullptr);

		// The commands that need no layer, which is most of what an agent can call
		// against a context with no open project: the handlers then exercise their
		// own refusal paths, and the ones that need a layer answer MethodNotFound
		// through the registry either way.
		Basalt::Editor::RegisterEngineCommands(harness->Registry);
		Basalt::Editor::RegisterComponentCommands(harness->Registry);
		Basalt::Editor::RegisterJobCommands(harness->Registry);
		Basalt::Editor::RegisterLuaCommands(harness->Registry);
		Basalt::Editor::RegisterScriptCommands(harness->Registry);
		Basalt::Editor::RegisterSelectionCommands(harness->Registry);

		harness->Dispatcher = std::make_unique<Basalt::Editor::RpcDispatcher>(*harness->Context, harness->Registry);

		Basalt::Editor::RpcServerSpecification specification;
		// An ephemeral port and a generated token, and no info or instance files:
		// the fuzzer is not an editor another process joins.
		specification.Dispatcher = harness->Dispatcher.get();
		specification.Registry = &harness->Registry;
		const Basalt::Result<std::uint16_t> started = harness->Server.Start(specification);
		if (!started.IsOk())
		{
			// Without a server there is nothing to fuzz, and saying so once is better
			// than a target that quietly does nothing all night.
			BS_CORE_ERROR("JsonRpcFuzzer: the RPC server did not start: {}", started.GetError().Message);
			return;
		}

		harness->Port = started.GetValue();
		harness->Token = harness->Server.GetToken();
		harness->Pump = std::thread{ [dispatcher = harness->Dispatcher.get(), running = std::ref(harness->Running)]
			{ PumpQueue(*dispatcher, running); } };
		g_Harness = std::move(harness);
	}

	void StopHarness()
	{
		std::unique_ptr<Harness> harness = std::move(g_Harness);
		if (harness == nullptr) return;
		harness->Running.store(false, std::memory_order_relaxed);
		if (harness->Pump.joinable()) harness->Pump.join();
		harness->Dispatcher->CancelAll(Basalt::RpcErrorCode::InternalError, "the fuzzer is done");
		harness->Server.Stop();
		harness->Dispatcher.reset();
		harness->Context.reset();
	}

	// libFuzzer runs the target until it is killed or its time is up, so the shutdown
	// hangs off a static object defined after the harness: statics are destroyed in
	// the reverse of their order of definition, so the server's threads are stopped
	// before the harness they belong to goes away.
	struct ShutdownOnExit
	{
		~ShutdownOnExit() { StopHarness(); }
	};

	ShutdownOnExit g_ShutdownOnExit;
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size)
{
	if (g_Harness == nullptr)
	{
		StartHarness();
		if (g_Harness == nullptr) return 0;
	}

	// A request is JSON text and a fuzz input is bytes: it may hold NULs, a cut UTF-8
	// sequence or a hundred megabytes of nesting. It travels as the body of the POST
	// the transport accepts, so the server sees exactly what it would see from an
	// agent.
	const std::string body(reinterpret_cast<const char*>(data), size);

	httplib::Client client{ "127.0.0.1", static_cast<int>(g_Harness->Port) };
	client.set_connection_timeout(5, 0);
	client.set_read_timeout(30, 0);
	client.set_write_timeout(10, 0);

	const httplib::Headers headers{
		{ "Authorization", "Bearer " + g_Harness->Token },
        { "Content-Type",  "application/json"           }
	};
	const httplib::Result response = client.Post("/rpc", headers, body, "application/json");
	// The reply is not judged here: a crash, a hang or a sanitizer report is what this
	// target is looking for, and every answer the server can give is a valid one.
	(void)response;

	return 0;
}
