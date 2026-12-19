// 11-AgentControl.md section 11.5.1 and 11.2.3, Tools/basaltctl/Source/RpcClient.h.

#include "RpcClient.h"

#include <httplib.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/types.h>
#include <unistd.h>

#include <csignal>
#endif

namespace Basaltctl
{
	namespace
	{
		bool ProcessIsAlive(const std::int32_t pid)
		{
			if (pid <= 0) return false;
#if defined(_WIN32)
			// OpenProcess with QUERY_LIMITED_INFORMATION is enough to ask, and it
			// does not need the right to open the process.
			const HANDLE handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
			if (handle == nullptr) return false;
			::CloseHandle(handle);
			return true;
#else
			// Signal 0 checks the process exists without signalling it. EPERM means
			// it is there and belongs to somebody else.
			return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
		}

		// A path as text. 14-CodeStyle.md section 14.3.2 bans the narrow conversion
		// because it is the encoding of the platform, and basaltctl cannot use
		// Basalt's FileSystem to do better, so it does the same thing itself: UTF-8
		// from `u8string()` where that is UTF-8 already, and a real conversion on
		// Windows, where it is UTF-16.
		std::string ToPathString(const std::filesystem::path& path)
		{
#if defined(_WIN32)
			const std::wstring wide = path.native();
			if (wide.empty()) return {};
			const int length = ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
			if (length <= 0) return {};
			std::string text(static_cast<std::size_t>(length), '\0');
			::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), text.data(), length, nullptr, nullptr);
			return text;
#else
			const std::u8string text = path.u8string();
			return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#endif
		}

		nlohmann::json ReadFileJson(const std::filesystem::path& path, std::string& outReason)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
			{
				outReason = "cannot open " + ToPathString(path);
				return nlohmann::json{};
			}
			nlohmann::json parsed = nlohmann::json::parse(stream, nullptr, false);
			if (parsed.is_discarded() || !parsed.is_object())
			{
				outReason = ToPathString(path) + " is not an object";
				return nlohmann::json{};
			}
			return parsed;
		}

		EndpointInfo InfoFromJson(const nlohmann::json& document)
		{
			EndpointInfo info;
			if (document.contains("Port") && document["Port"].is_number_integer()) info.Port = document["Port"].get<std::uint16_t>();
			if (document.contains("Token") && document["Token"].is_string()) info.Token = document["Token"].get<std::string>();
			if (document.contains("Pid") && document["Pid"].is_number_integer()) info.Pid = document["Pid"].get<std::int32_t>();
			if (document.contains("EngineVersion") && document["EngineVersion"].is_string())
			{
				info.EngineVersion = document["EngineVersion"].get<std::string>();
			}
			if (document.contains("ProtocolVersion") && document["ProtocolVersion"].is_number_integer())
			{
				info.ProtocolVersion = document["ProtocolVersion"].get<std::int32_t>();
			}
			if (document.contains("ProjectPath") && document["ProjectPath"].is_string())
			{
				info.ProjectPath = document["ProjectPath"].get<std::string>();
			}
			if (document.contains("StartTime") && document["StartTime"].is_string())
			{
				info.StartTime = document["StartTime"].get<std::string>();
			}
			return info;
		}

		// Section 11.2.3: every request is a POST to /rpc with the bearer token and a
		// JSON-RPC 2.0 envelope. The deadline is `TimeoutMs + 5000` because a command
		// may continue across frames and the editor extends it itself.
		CallOutcome Post(const EndpointInfo& endpoint, const std::string& body, std::int32_t timeoutMs, std::string& transport)
		{
			CallOutcome outcome;
			httplib::Client client("127.0.0.1", static_cast<int>(endpoint.Port));
			client.set_read_timeout(static_cast<int>((static_cast<std::int64_t>(timeoutMs) + 5000) / 1000));
			client.set_connection_timeout(2);

			// No Origin header: section 11.2.3 rejects a request that carries one,
			// because a browser always sends it and no legitimate client does.
			httplib::Headers headers{
				{ "Authorization", "Bearer " + endpoint.Token },
                { "Content-Type",  "application/json"         }
			};

			const auto response = client.Post("/rpc", headers, body, "application/json");
			if (!response)
			{
				outcome.NoEditor = true;
				transport = "cannot reach 127.0.0.1:" + std::to_string(endpoint.Port);
				return outcome;
			}

			outcome.Sent = true;
			if (response->status == 404 || response->status == 405)
			{
				outcome.NoEditor = true;
				outcome.Error = {
					{ "code",    -32002                },
                    { "message", "not an RPC endpoint" }
				};
				return outcome;
			}
			if (response->status == 401 || response->status == 403)
			{
				outcome.NoEditor = true;
				outcome.Error = {
					{ "code",    -32002										  },
                    { "message", "the token was rejected; the endpoint is stale" }
				};
				return outcome;
			}

			const nlohmann::json reply = nlohmann::json::parse(response->body, nullptr, false);
			if (reply.is_discarded())
			{
				outcome.TransportError = "the reply is not JSON";
				return outcome;
			}
			if (reply.contains("error") && reply["error"].is_object())
			{
				outcome.Error = reply["error"];
				outcome.Ok = false;
				return outcome;
			}
			outcome.Ok = true;
			outcome.Result = reply.contains("result") ? reply["result"] : nlohmann::json::object();
			return outcome;
		}
	} // namespace

	bool ReadEndpointFile(const std::filesystem::path& path, EndpointInfo& outInfo, std::string& outReason)
	{
		const nlohmann::json document = ReadFileJson(path, outReason);
		if (document.is_null()) return false;

		outInfo = InfoFromJson(document);
		if (outInfo.Port == 0 || outInfo.Token.empty())
		{
			outReason = ToPathString(path) + " has no port or token";
			return false;
		}
		// Section 11.5.1: a stale file is one whose process is gone. The version is
		// checked here too, so a mismatch is reported rather than answered by errors.
		if (outInfo.Pid > 0 && !ProcessIsAlive(outInfo.Pid))
		{
			outReason = ToPathString(path) + " names a process that is not running";
			return false;
		}
		if (outInfo.ProtocolVersion != 0 && outInfo.ProtocolVersion != RpcClient::ProtocolVersion)
		{
			outReason = ToPathString(path) + " speaks protocol " + std::to_string(outInfo.ProtocolVersion);
			return false;
		}
		return true;
	}

	std::optional<EndpointInfo> DiscoverEndpoint(const std::filesystem::path& projectDirectory, std::string& outReason)
	{
		outReason.clear();

		if (!projectDirectory.empty())
		{
			const std::filesystem::path path = projectDirectory / ".basalt" / "rpc.json";
			if (std::filesystem::exists(path))
			{
				EndpointInfo info;
				if (ReadEndpointFile(path, info, outReason)) return info;
				outReason = std::string("the project's endpoint is unusable: ") + outReason;
			}
			else
			{
				outReason = "no project is open at " + ToPathString(projectDirectory);
			}
			return std::nullopt;
		}

		outReason = "no editor endpoint was given";
		return std::nullopt;
	}

	RpcClient::RpcClient(const EndpointInfo& endpoint) : m_Endpoint(endpoint)
	{
	}

	CallOutcome RpcClient::Ping()
	{
		return Call("engine.ping");
	}

	CallOutcome RpcClient::Call(const std::string& method, const nlohmann::json& params)
	{
		if (m_Endpoint.Port == 0 || m_Endpoint.Token.empty())
		{
			CallOutcome outcome;
			outcome.NoEditor = true;
			outcome.TransportError = "no editor endpoint";
			return outcome;
		}

		const nlohmann::json request = {
			{ "jsonrpc", "2.0"      },
            { "id",      m_NextId++ },
            { "method",  method     },
            { "params",  params     }
		};

		std::string transport;
		return Post(m_Endpoint, request.dump(), m_TimeoutMs, transport);
	}

	CallOutcome RpcClient::WaitForReady(const double waitSeconds, const std::function<bool()>& stillAlive)
	{
		CallOutcome outcome;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long long>(waitSeconds * 1000.0));
		while (std::chrono::steady_clock::now() < deadline)
		{
			// Section 11.5.5 step 5: a child that exited is not going to become
			// ready, so the wait ends there and the caller prints the log tail.
			if (stillAlive && !stillAlive())
			{
				outcome.NoEditor = true;
				outcome.TransportError = "the editor exited before it was ready";
				return outcome;
			}

			outcome = Ping();
			if (outcome.Ok) return outcome;
			if (outcome.NoEditor && !outcome.Error.is_null()) return outcome;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}

		outcome.NoEditor = true;
		outcome.TransportError = "the editor did not become ready";
		return outcome;
	}
} // namespace Basaltctl
