// The client of the RPC protocol: endpoint discovery (11-AgentControl.md section
// 11.5.1), one JSON-RPC call over HTTP (section 11.2.3) and the `start`
// algorithm's readiness poll (section 11.5.5).
//
// Like the rest of basaltctl it links nothing but nlohmann/json and
// cpp-httplib. It never includes Basalt: the wire format is the contract, not
// the engine's JSON helpers.

#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace Basaltctl
{
	// Section 11.2.2's RpcInfo, as a client reads it: what is in `<project>/
	// .basalt/rpc.json` and in the instance files.
	struct EndpointInfo
	{
		std::uint16_t Port = 0;
		std::string Token;
		std::int32_t Pid = 0;
		std::string EngineVersion;
		std::int32_t ProtocolVersion = 0;
		std::filesystem::path ProjectPath;
		std::string StartTime;
	};

	// Section 11.5.1's discovery order: the explicit endpoint, the project's
	// `.basalt/rpc.json`, then the user configuration directory's instance files.
	// A file whose `Pid` is not alive is stale and skipped, which is what makes a
	// crashed editor not look reachable.
	[[nodiscard]] std::optional<EndpointInfo> DiscoverEndpoint(const std::filesystem::path& projectDirectory, std::string& outReason);

	[[nodiscard]] bool ReadEndpointFile(const std::filesystem::path& path, EndpointInfo& outInfo, std::string& outReason);

	// A path as text. 14-CodeStyle.md section 14.3.2 bans the narrow conversion
	// because it is the encoding of the platform, and basaltctl cannot use Basalt's
	// FileSystem to do better, so it does the same thing itself: UTF-8 from
	// `u8string()` where that is UTF-8 already, and a real conversion on Windows,
	// where it is UTF-16.
	[[nodiscard]] std::string ToPathString(const std::filesystem::path& path);

	// What one call produced. Section 11.5.4's exit codes are decided from this, so
	// the three failure kinds are separate rather than one error string.
	struct CallOutcome
	{
		bool Sent = false;
		bool Ok = false;
		nlohmann::json Result;
		// The JSON-RPC error object: `{ "code": …, "message": …, "data": … }`.
		nlohmann::json Error;
		// Section 11.5.4: 3 for nothing reachable, 4 for the deadline.
		bool NoEditor = false;
		bool TimedOut = false;
		std::string TransportError;
	};

	class RpcClient
	{
	public:
		RpcClient() = default;
		RpcClient(const EndpointInfo& endpoint);

		void SetEndpoint(const EndpointInfo& endpoint) { m_Endpoint = endpoint; }
		[[nodiscard]] const EndpointInfo& GetEndpoint() const { return m_Endpoint; }
		// Section 11.2.4: the client's own deadline, extended by 5000 ms for a
		// request the editor may continue across frames.
		void SetTimeoutMs(std::int32_t milliseconds) { m_TimeoutMs = milliseconds; }

		// `engine.ping`. Cheap, and it is what discovery and `start` poll with.
		[[nodiscard]] CallOutcome Ping();

		// One call. `params` is `{}` when the command takes nothing.
		[[nodiscard]] CallOutcome Call(const std::string& method, const nlohmann::json& params = nlohmann::json::object());

		// Section 11.5.5 step 5: polls `engine.ping` every 100 ms until it answers
		// or `waitSeconds` pass. `stillAlive` says whether the child we spawned is
		// still running, which turns "not ready" into "it died" instead of a timeout.
		[[nodiscard]] CallOutcome WaitForReady(double waitSeconds, const std::function<bool()>& stillAlive = nullptr);

		// Section 11.2.2's protocol version, which this build speaks.
		static constexpr std::int32_t ProtocolVersion = 1;

	private:
		EndpointInfo m_Endpoint;
		std::int32_t m_TimeoutMs = 120000;
		std::int64_t m_NextId = 1;
	};
} // namespace Basaltctl
