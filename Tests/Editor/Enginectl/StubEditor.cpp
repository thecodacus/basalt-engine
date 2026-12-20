// A stand-in for BasaltEditor in the tests of 13-Testing.md section 13.6's
// "Enginectl: endpoint discovery and start".
//
// Section 11.5.5 is an algorithm about a *child process*: spawn it, wait for the
// info file it writes, ping it, and say what it wrote when it dies first. Testing
// that against the real editor would test the editor's start-up instead, and a
// test that takes fifteen seconds to say "the child died" says it too late to be
// useful. So this is the smallest program that speaks enough of section 11.2.3 to
// be an editor from `basaltctl`'s point of view: an HTTP endpoint that answers
// `engine.ping`, `engine.info` and `editor.quit`, and an info file that says where
// it is.
//
// What it does *not* do is matter: no project, no scene, no renderer.
//
// Its options are BasaltEditor's own names, so `basaltctl start --editor` can
// spawn it with the command line it would give the real thing.
//
// Like basaltctl it links nothing but nlohmann/json and cpp-httplib.

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace
{
	[[nodiscard]] std::string Argument(const int argc, char** argv, const std::string& name, const std::string& fallback = {})
	{
		for (int index = 1; index + 1 < argc; ++index)
		{
			if (name == argv[index]) return argv[index + 1];
		}
		return fallback;
	}

	[[nodiscard]] bool Has(const int argc, char** argv, const std::string& name)
	{
		for (int index = 1; index < argc; ++index)
		{
			if (name == argv[index]) return true;
		}
		return false;
	}

	[[nodiscard]] int Number(const int argc, char** argv, const std::string& name, const int fallback)
	{
		const std::string text = Argument(argc, argv, name);
		return text.empty() ? fallback : std::atoi(text.c_str());
	}

	[[nodiscard]] std::int32_t CurrentProcessId()
	{
#if defined(_WIN32)
		return static_cast<std::int32_t>(::_getpid());
#else
		return static_cast<std::int32_t>(::getpid());
#endif
	}

	// What the stub does, for a test that cannot pass the stub an option because it
	// passes the stub to `basaltctl start` rather than to a shell: `ready` (the
	// default), `never-ready`, `exit:<code>` and `ignore-quit`.
	[[nodiscard]] std::string StubMode()
	{
#if defined(_WIN32)
		// _dupenv_s allocates the buffer it fills; it does not take one.
		char* value = nullptr;
		const std::string mode =
			::_dupenv_s(&value, nullptr, "BS_STUB_EDITOR_MODE") == 0 && value != nullptr ? std::string(value) : std::string{};
		std::free(value);
		return mode;
#else
		const char* mode = ::getenv("BS_STUB_EDITOR_MODE");
		return mode == nullptr ? std::string{} : std::string(mode);
#endif
	}

	// Section 11.2.2's info file, as the stub writes it. `Token` is what a client
	// sends back, and the stub does not check it: discovering a port and a token is
	// what the test is about.
	void WriteInfoFile(const std::string& path, const int port, const std::int32_t pid, const int protocolVersion)
	{
		const nlohmann::json document{
			{ "Port",            port            },
            { "Token",           "stub-token"    },
            { "Pid",             pid             },
            { "EngineVersion",   "0.0.0-stub"    },
			{ "ProtocolVersion", protocolVersion }
		};
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		stream << document.dump() << "\n";
	}

	void PrintUsage()
	{
		std::fputs("usage: BasaltStubEditor [--rpc-port <p>] [--rpc-info-file <file>] [--ready-delay-ms <n>]\n"
				   "                        [--protocol-version <n>] [--never-ready] [--exit-now <code>] [--ignore-quit]\n"
				   "--exit-now leaves at once, which is what a child that dies before it is ready looks like.\n"
				   "--never-ready serves but never writes the info file.\n"
				   "--ignore-quit answers editor.quit and stays up, which is what a hung editor looks like.\n",
			stdout);
	}
} // namespace

int main(int argc, char** argv)
{
	if (Has(argc, argv, "--help"))
	{
		PrintUsage();
		return 0;
	}

	int exitNow = Number(argc, argv, "--exit-now", -1);
	const std::string mode = StubMode();
	if (mode.rfind("exit:", 0) == 0) exitNow = std::atoi(mode.c_str() + 5);
	if (exitNow >= 0)
	{
		// Something a person could read in `basaltctl start`'s log tail.
		std::printf("the stub editor is leaving with %d\n", exitNow);
		std::fflush(stdout);
		return exitNow;
	}
	const bool neverReady = Has(argc, argv, "--never-ready") || mode == "never-ready";

	// The option names are BasaltEditor's, because a client that spawns a stand-in
	// for the editor spawns it with the editor's command line and nothing else.
	int port = Number(argc, argv, "--rpc-port", 0);
	const std::string infoFile = Argument(argc, argv, "--rpc-info-file");
	if (infoFile.empty())
	{
		PrintUsage();
		return 2;
	}

	const std::int32_t pid = CurrentProcessId();
	httplib::Server server;
	std::atomic<bool> stopping{ false };

	const bool ignoreQuit = Has(argc, argv, "--ignore-quit") || mode == "ignore-quit";
	server.Post("/rpc",
		[ignoreQuit, &server, &stopping](const httplib::Request& request, httplib::Response& response)
		{
			const nlohmann::json body = nlohmann::json::parse(request.body, nullptr, false);
			std::string name;
			nlohmann::json id{ 1 };
			if (body.is_object())
			{
				if (body.contains("method") && body["method"].is_string()) name = body["method"].get<std::string>();
				if (body.contains("id")) id = body["id"];
			}

			if (name == "engine.ping")
			{
				response.set_content(
					nlohmann::json{
						{ "jsonrpc", "2.0"                    },
                        { "id",      id                       },
                        { "result",  nlohmann::json::object() }
                }
						.dump(),
					"application/json");
				return;
			}
			if (name == "engine.info")
			{
				const nlohmann::json result{
					{ "Stub",  true },
                    { "Frame", 1    }
				};
				response.set_content(
					nlohmann::json{
						{ "jsonrpc", "2.0"  },
                        { "id",      id     },
                        { "result",  result }
                }
						.dump(),
					"application/json");
				return;
			}
			if (name == "engine.listCommands")
			{
				// Enough of a registry for a client to have something to list: section
				// 11.5.6 turns whatever an editor answers into its tools.
				const nlohmann::json commands = nlohmann::json::array({
					{ { "Method", "engine.ping" }, { "Description", "The stub's only command." },
                     { "ParamsSchema", { { "type", "object" } } } }
                });
				const nlohmann::json result{
					{ "Commands", commands }
				};
				response.set_content(
					nlohmann::json{
						{ "jsonrpc", "2.0"  },
                        { "id",      id     },
                        { "result",  result }
                }
						.dump(),
					"application/json");
				return;
			}
			if (name == "editor.quit")
			{
				response.set_content(
					nlohmann::json{
						{ "jsonrpc", "2.0"                    },
                        { "id",      id                       },
                        { "result",  { { "Quitting", true } } }
                }
						.dump(),
					"application/json");
				if (!ignoreQuit)
				{
					// The editor is expected to be gone when `stop` stops waiting, and the
					// wait is measured against the process, not against a second answer.
					std::thread(
						[&server, &stopping]
						{
							std::this_thread::sleep_for(std::chrono::milliseconds(50));
							stopping.store(true);
							server.stop();
						})
						.detach();
				}
				return;
			}

			response.set_content(
				nlohmann::json{
					{ "jsonrpc", "2.0"															},
                    { "id",      id															   },
                    { "error",   { { "code", -32601 }, { "message", "no such method: " + name } } }
            }
					.dump(),
				"application/json");
		});

	// `basaltctl start` passes no port at all -- it asks for one -- so the stub picks
	// its own and writes it into the info file. A `--port` is only for a test that
	// wants to reach the stub without starting it through `basaltctl`.
	if (port > 0)
	{
		if (!server.bind_to_port("127.0.0.1", port))
		{
			std::fprintf(stderr, "the stub editor cannot bind 127.0.0.1:%d\n", port);
			return 3;
		}
	}
	else
	{
		const int bound = server.bind_to_any_port("127.0.0.1");
		if (bound <= 0)
		{
			std::fprintf(stderr, "the stub editor cannot bind a port\n");
			return 3;
		}
		port = bound;
	}

	// The info file is written only once the stub is really listening, which is what
	// makes a client's readiness ping answer instead of refuse.
	if (!neverReady)
	{
		const int delay = Number(argc, argv, "--ready-delay-ms", 0);
		if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
		WriteInfoFile(infoFile, port, pid, Number(argc, argv, "--protocol-version", 1));
		std::fflush(stdout);
	}
	// A bind that worked and a listen that was cut short by `editor.quit` are both
	// the stub finishing its job, so neither is an error here.
	(void)server.listen_after_bind();
	return 0;
}
