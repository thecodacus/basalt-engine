// The RPC server, docs/design/11-AgentControl.md section 11.2.
//
// The HTTP front of the command API: a cpp-httplib server on 127.0.0.1 with a
// bearer token, a Host check and the connection info file `basaltctl` discovers
// a running editor through. Owned by EditorLayer; the listener and the two
// worker threads are cpp-httplib's, and nothing but the dispatcher touches
// editor state (section 11.2.1).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "CommandRegistry.h"
#include "RpcDispatcher.h"
#include "RpcError.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Basalt::Editor
{
	class EditorContext;

	// Section 11.2.2's RpcInfo, and the places it is written to.
	struct RpcInfo
	{
		std::uint16_t Port = 0;
		std::string Token;
		std::int32_t Pid = 0;
		std::string EngineVersion;
		std::int32_t ProtocolVersion = 1;
		std::filesystem::path ProjectPath;
		// ISO 8601 UTC, "2026-12-12T10:00:00Z".
		std::string StartTime;

		[[nodiscard]] Json::Document ToJson() const;
		// Reads one back; an error when the file is not an RpcInfo of a version
		// this build speaks.
		[[nodiscard]] static Result<RpcInfo> FromJson(const Json::Document& document);
	};

	// Section 11.2.1's RpcServerSpecification.
	struct RpcServerSpecification
	{
		// Empty binds an ephemeral port ("auto").
		std::optional<std::uint16_t> Port;
		// 32 lowercase hex characters; generated when empty.
		std::string Token;
		// Both non-owning. A server with no dispatcher serves nothing but errors.
		RpcDispatcher* Dispatcher = nullptr;
		CommandRegistry* Registry = nullptr;
		// Written at start-up in addition to the two automatic copies.
		std::filesystem::path InfoFile;
		// `<UserConfigDir>/BasaltEditor/instances/<pid>.json`. Empty skips it, which
		// is what a test does.
		std::filesystem::path InstanceDirectory;
		std::string ProjectPath;
	};

	class RpcServer
	{
	public:
		RpcServer();
		~RpcServer();

		RpcServer(const RpcServer&) = delete;
		RpcServer& operator=(const RpcServer&) = delete;

		// Section 11.2.1's steps: bind, write the info file, start the listener.
		// The port the server actually bound is returned, which is not the
		// requested one when the specification asked for an ephemeral port.
		// A port that is in use fails with IoError, and the editor exits 4.
		[[nodiscard]] Result<std::uint16_t> Start(const RpcServerSpecification& specification);

		// Section 10.1.1 shutdown step 2: from now on every request gets Busy with
		// `data.Reason = "ShuttingDown"`. Idempotent.
		void BeginShutdown();

		// Stops the listener and joins the threads. Idempotent, and safe to call
		// when Start never succeeded.
		void Stop();

		// Section 11.2.2: the project copy is written when a project opens and removed
		// when it closes, and the instance file is rewritten either way. An empty path
		// drops the project copy. Safe before Start: the path is kept and written when
		// the server starts.
		void SetProjectPath(const std::filesystem::path& projectFilePath);

		[[nodiscard]] std::uint16_t GetPort() const { return m_Port.load(std::memory_order_acquire); }
		[[nodiscard]] bool IsRunning() const { return m_Running.load(std::memory_order_acquire); }
		[[nodiscard]] const std::string& GetToken() const { return m_Token; }
		// The directory the instance files live in and the project's `.basalt`
		// directory, both empty when nothing was written.
		[[nodiscard]] const std::filesystem::path& GetInfoFile() const { return m_InfoFile; }

		// Section 11.2.2: 16 bytes from the OS CSPRNG as 32 lowercase hex
		// characters, generated once per process.
		[[nodiscard]] static std::string GenerateToken();

		// Section 11.2.2: writes one copy atomically (tmp + rename, mode 0600).
		[[nodiscard]] static Result<void> WriteInfoFile(const std::filesystem::path& path, const RpcInfo& info);

		// Section 11.2.2's startup cleanup: deletes `instances/*.json` whose Pid is
		// not alive. Returns the files it removed, for the log.
		[[nodiscard]] static std::vector<std::filesystem::path> RemoveStaleInstanceFiles(const std::filesystem::path& directory);

		// True when a process with this id is running. Windows and POSIX both.
		[[nodiscard]] static bool IsProcessAlive(std::int32_t pid);

		// The project copy of section 11.2.2: `<project>/.basalt/rpc.json`.
		[[nodiscard]] static std::filesystem::path ProjectInfoPath(const std::filesystem::path& projectDirectory);

		// The HTTP layer of section 11.2.3 as a pure function, so the checks are
		// testable without a socket: `path`, `method`, `host`, `origin`,
		// `authorization`, `contentType`, `bodyLength` and the token in, the
		// status code and the error (or none) out. A zero status means "carry on".
		struct TransportCheck
		{
			int Status = 200;
			std::string Reason;
			bool Rejected = false;
		};
		[[nodiscard]] static TransportCheck CheckTransport(std::string_view path, std::string_view method, std::string_view host,
			std::string_view origin, std::string_view authorization, std::string_view contentType, std::uint64_t bodyLength,
			std::string_view token, std::uint16_t port, bool shuttingDown);

	private:
		// The POST /rpc handler: parse, check, dispatch, wait, answer.
		void HandleRpc(
			const std::string& body, const std::string& clientName, std::string& outBody, std::string& outContentType, int& outStatus);

		// One request object or one entry of a batch, already parsed. Returns the
		// response document, or nullopt for a notification.
		std::optional<Json::Document> HandleRequestObject(const Json::Document& request, const std::string& clientName);

		// Section 11.2.2: the three copies, written and rewritten.
		void WriteInfoFiles();
		void RemoveInfoFiles();

		// Non-owning, and set by Start: the handlers on the HTTP threads reach the
		// queue and the schemas through them.
		RpcDispatcher* m_Dispatcher = nullptr;
		CommandRegistry* m_Registry = nullptr;

		std::atomic<std::uint16_t> m_Port{ 0 };
		std::atomic<bool> m_Running{ false };
		std::atomic<bool> m_ShuttingDown{ false };
		std::string m_Token;
		std::string m_ProjectPath;
		std::filesystem::path m_InfoFile;
		std::filesystem::path m_InstanceDirectory;
		std::filesystem::path m_ProjectDirectory;
		std::thread m_ListenThread;
		// The server itself is a pimpl: httplib's headers are heavy and only this
		// translation unit may see them.
		struct Impl;
		// A unique_ptr, not a raw pointer: the destructor is out of line where Impl
		// is complete, and a raw one leaked the whole httplib server on every editor
		// that ever closed. LeakSanitizer caught it.
		std::unique_ptr<Impl> m_Impl;
		// The editor's version and the start time, for the info file.
		std::string m_EngineVersion;
		std::string m_StartTime;
	};
} // namespace Basalt::Editor
