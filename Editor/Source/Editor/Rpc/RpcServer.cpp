#include "RpcServer.h"

#include "../EditorContext.h"
#include "../EditorVersion.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "RpcCoverage.h"
#include "RpcDispatcher.h"
#include "SchemaValidator.h"

#include <httplib.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <utility>

#ifdef _WIN32
#include <windows.h>
// BCryptGenRandom, the token source of section 11.2.3. It is a Windows.h-free
// header on purpose: the token is needed before anything else in the file.
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.2.3's body limit.
		constexpr std::uint64_t MaxBodyLength = 64ull * 1024ull * 1024ull;
		// Section 11.2.3: a JSON-RPC batch is at most 1000 entries.
		constexpr size_t MaxBatchLength = 1000;
		// Section 11.2.1: two HTTP worker threads.
		constexpr size_t WorkerThreadCount = 2;

		// Section 11.2.2: a constant-time comparison. The length is not secret --
		// the token is always 32 characters -- so only the bytes are compared
		// without an early exit.
		bool EqualInConstantTime(std::string_view left, std::string_view right)
		{
			if (left.size() != right.size()) return false;
			unsigned char difference = 0;
			for (size_t index = 0; index < left.size(); ++index)
			{
				// The whole expression is narrowed back: `difference |= int` widens and
				// the widening is what -Wconversion is about, not the OR.
				difference = static_cast<unsigned char>(
					difference | (static_cast<unsigned char>(left[index]) ^ static_cast<unsigned char>(right[index])));
			}
			return difference == 0;
		}

		char ToLowerChar(char character)
		{
			return static_cast<char>((character >= 'A' && character <= 'Z') ? character + 32 : character);
		}

		// "Bearer <token>", case-insensitively on the scheme, as RFC 7235 allows. The
		// scheme is compared in lower case on both sides: lowercasing only one of them
		// is how a correct token ends up being rejected.
		bool HasBearerToken(std::string_view header, std::string_view token)
		{
			constexpr std::string_view scheme = "bearer ";
			if (header.size() <= scheme.size()) return false;
			for (size_t index = 0; index < scheme.size(); ++index)
			{
				if (ToLowerChar(header[index]) != scheme[index]) return false;
			}
			return EqualInConstantTime(header.substr(scheme.size()), token);
		}

		std::string ToLower(std::string_view text)
		{
			std::string lower(text);
			std::transform(lower.begin(), lower.end(), lower.begin(), [](char character) { return ToLowerChar(character); });
			return lower;
		}

		std::int32_t CurrentProcessId()
		{
#ifdef _WIN32
			return static_cast<std::int32_t>(::GetCurrentProcessId());
#else
			return static_cast<std::int32_t>(::getpid());
#endif
		}
	} // namespace

	struct RpcServer::Impl
	{
		httplib::Server Server;
		// Set by Start; the handlers reach the dispatcher and the registry through
		// it because a handler is a lambda that outlives nothing but the server.
		RpcServer* Owner = nullptr;
	};

	// ---------------------------------------------------------------- RpcInfo

	Json::Document RpcInfo::ToJson() const
	{
		Json::Document document = Json::Document::object();
		document["Format"] = "RpcInfo";
		document["Version"] = 1;
		document["Port"] = Port;
		document["Token"] = Token;
		document["Pid"] = Pid;
		document["EngineVersion"] = EngineVersion;
		document["ProtocolVersion"] = ProtocolVersion;
		document["ProjectPath"] = FileSystem::ToUtf8(ProjectPath);
		document["StartTime"] = StartTime;
		return document;
	}

	Result<RpcInfo> RpcInfo::FromJson(const Json::Document& document)
	{
		if (!document.is_object()) return MakeError(ErrorCode::ValidationFailed, "rpc info is not an object");
		const auto format = document.find("Format");
		if (format == document.end() || !format->is_string() || format->get<std::string>() != "RpcInfo")
			return MakeError(ErrorCode::ValidationFailed, "not an RpcInfo");
		const auto version = document.find("Version");
		if (version == document.end() || !version->is_number_integer() || version->get<int32_t>() != 1)
			return MakeError(ErrorCode::VersionUnsupported, "rpc info version is not 1");

		RpcInfo info;
		const auto port = document.find("Port");
		if (port != document.end() && port->is_number_integer()) info.Port = static_cast<std::uint16_t>(port->get<std::uint32_t>());
		const auto token = document.find("Token");
		if (token != document.end() && token->is_string()) info.Token = token->get<std::string>();
		const auto pid = document.find("Pid");
		if (pid != document.end() && pid->is_number_integer()) info.Pid = pid->get<std::int32_t>();
		const auto engine = document.find("EngineVersion");
		if (engine != document.end() && engine->is_string()) info.EngineVersion = engine->get<std::string>();
		const auto protocol = document.find("ProtocolVersion");
		if (protocol != document.end() && protocol->is_number_integer()) info.ProtocolVersion = protocol->get<int32_t>();
		const auto project = document.find("ProjectPath");
		if (project != document.end() && project->is_string()) info.ProjectPath = FileSystem::FromUtf8(project->get<std::string>());
		const auto start = document.find("StartTime");
		if (start != document.end() && start->is_string()) info.StartTime = start->get<std::string>();
		return info;
	}

	std::string RpcServer::GenerateToken()
	{
		unsigned char bytes[16] = {};
#ifdef _WIN32
		if (::BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
		{
			BS_CORE_ERROR_TAG("Rpc", "BCryptGenRandom failed; the RPC server has no token");
			return {};
		}
#elif defined(__APPLE__)
		// Apple's own CSPRNG. `getentropy` is the Unix answer and Apple's SDK does
		// not declare it here -- the macOS build reported no such member -- while
		// arc4random_buf needs nothing beyond <stdlib.h> and cannot fail.
		::arc4random_buf(bytes, sizeof(bytes));
#elif defined(__unix__)
		if (::getentropy(bytes, sizeof(bytes)) != 0)
		{
			BS_CORE_ERROR_TAG("Rpc", "getentropy failed; the RPC server has no token");
			return {};
		}
#else
		// No CSPRNG on this platform: fall back to the standard library's, which
		// is not cryptographic but is better than a fixed token.
		std::random_device device;
		for (unsigned char& byte : bytes)
			byte = static_cast<unsigned char>(device());
#endif

		static constexpr char Hex[] = "0123456789abcdef";
		std::string token;
		token.reserve(32);
		for (const unsigned char byte : bytes)
		{
			token.push_back(Hex[byte >> 4]);
			token.push_back(Hex[byte & 0x0F]);
		}
		return token;
	}

	Result<void> RpcServer::WriteInfoFile(const std::filesystem::path& path, const RpcInfo& info)
	{
		if (path.empty()) return {};

		const std::string text = Json::Dump(info.ToJson());
		// Atomic: a client that reads the file mid-write would otherwise see half a
		// token and conclude the editor is stale.
		const std::filesystem::path temporary = path.parent_path() / (FileSystem::ToUtf8(path.filename()) + ".tmp");

		// The project's `.basalt` directory does not exist until the project has
		// written something into it, and the config directory is not this process's to
		// assume.
		std::error_code made;
		if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), made);
		{
			std::ofstream file(FileSystem::ToUtf8(temporary), std::ios::binary | std::ios::trunc);
			if (!file.is_open()) return MakeError(ErrorCode::IoError, "cannot write '{}'", FileSystem::ToUtf8(temporary));
			file.write(text.data(), static_cast<std::streamsize>(text.size()));
			file.close();
			if (!file) return MakeError(ErrorCode::IoError, "cannot write '{}'", FileSystem::ToUtf8(temporary));
		}

#ifndef _WIN32
		// Section 11.2.2: mode 0600, before the rename so the file is never readable
		// by anybody else, not even for an instant.
		::chmod(FileSystem::ToUtf8(temporary).c_str(), 0600);
#endif

		std::error_code error;
		std::filesystem::rename(temporary, path, error);
		if (error)
		{
			std::filesystem::remove(temporary);
			return MakeError(ErrorCode::IoError, "cannot move '{}' into place: {}", FileSystem::ToUtf8(path), error.message());
		}
		return {};
	}

	bool RpcServer::IsProcessAlive(std::int32_t pid)
	{
		if (pid <= 0) return false;
#ifdef _WIN32
		const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
		if (process == nullptr) return false;
		DWORD code = 0;
		const bool alive = ::GetExitCodeProcess(process, &code) != FALSE && code == STILL_ACTIVE;
		::CloseHandle(process);
		return alive;
#else
		// Signal 0 performs the permission and existence checks without delivering
		// anything. EPERM means the process exists and belongs to somebody else,
		// which is alive as far as stale detection cares.
		const int result = ::kill(static_cast<pid_t>(pid), 0);
		if (result == 0) return true;
		return errno == EPERM;
#endif
	}

	std::vector<std::filesystem::path> RpcServer::RemoveStaleInstanceFiles(const std::filesystem::path& directory)
	{
		std::vector<std::filesystem::path> removed;
		std::error_code error;
		if (!std::filesystem::is_directory(directory, error)) return removed;

		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory, error))
		{
			if (!entry.is_directory() && entry.path().extension() == ".json")
			{
				const Result<Json::Document> parsed = Json::ParseFile(entry.path());
				std::int32_t pid = 0;
				if (parsed.IsOk() && parsed.GetValue().is_object())
				{
					const auto found = parsed.GetValue().find("Pid");
					if (found != parsed.GetValue().end() && found->is_number_integer()) pid = found->get<std::int32_t>();
				}
				// A file that cannot be read has no owner to protect, and a file whose
				// owner is gone is exactly what section 11.2.2 asks to delete.
				if (pid == 0 || !IsProcessAlive(pid))
				{
					std::filesystem::remove(entry.path());
					removed.push_back(entry.path());
				}
			}
		}
		return removed;
	}

	std::filesystem::path RpcServer::ProjectInfoPath(const std::filesystem::path& projectDirectory)
	{
		return projectDirectory / ".basalt" / "rpc.json";
	}

	// ------------------------------------------------------------- transport

	RpcServer::TransportCheck RpcServer::CheckTransport(std::string_view path, std::string_view method, std::string_view host,
		std::string_view origin, std::string_view authorization, std::string_view contentType, std::uint64_t bodyLength,
		std::string_view token, std::uint16_t port, bool shuttingDown)
	{
		TransportCheck check;

		// Section 11.2.3: POST /rpc only.
		if (path != "/rpc")
		{
			check.Status = 404;
			check.Reason = "not found";
			check.Rejected = true;
			return check;
		}
		if (method != "POST")
		{
			check.Status = 405;
			check.Reason = "method not allowed";
			check.Rejected = true;
			return check;
		}

		// The Host check is what defeats DNS rebinding: a page on some other domain
		// cannot make a browser send a Host this server accepts.
		const std::string expectedHost = "127.0.0.1:" + std::to_string(port);
		const std::string expectedLocal = "localhost:" + std::to_string(port);
		if (host != expectedHost && host != expectedLocal)
		{
			check.Status = 403;
			check.Reason = "host not allowed";
			check.Rejected = true;
			return check;
		}

		// Browsers always send an Origin and no legitimate client does.
		if (!origin.empty())
		{
			check.Status = 403;
			check.Reason = "origin not allowed";
			check.Rejected = true;
			return check;
		}

		if (!HasBearerToken(authorization, token))
		{
			check.Status = 401;
			check.Reason = "unauthorized";
			check.Rejected = true;
			return check;
		}

		if (bodyLength > MaxBodyLength)
		{
			check.Status = 413;
			check.Reason = "payload too large";
			check.Rejected = true;
			return check;
		}

		const std::string lowerType = ToLower(contentType);
		if (lowerType.rfind("application/json", 0) != 0)
		{
			check.Status = 415;
			check.Reason = "unsupported media type";
			check.Rejected = true;
			return check;
		}

		// Last, and not a rejection: a shutting-down editor answers 200 with the
		// Busy error rather than an HTTP status (section 11.2.3).
		if (shuttingDown)
		{
			check.Status = 200;
			check.Reason = "ShuttingDown";
			check.Rejected = true;
		}
		return check;
	}

	// ---------------------------------------------------------------- server

	RpcServer::RpcServer() : m_Impl(new Impl{})
	{
	}

	RpcServer::~RpcServer()
	{
		Stop();
	}

	Result<std::uint16_t> RpcServer::Start(const RpcServerSpecification& specification)
	{
		if (m_Running.load(std::memory_order_acquire)) return MakeError(ErrorCode::InvalidState, "the rpc server is already running");
		if (specification.Dispatcher == nullptr) return MakeError(ErrorCode::InvalidArgument, "no dispatcher");

		m_Token = specification.Token.empty() ? GenerateToken() : specification.Token;
		if (m_Token.size() != 32) return MakeError(ErrorCode::InvalidArgument, "the token is not 32 hex characters");

		m_Dispatcher = specification.Dispatcher;
		m_Registry = specification.Registry;
		m_InstanceDirectory = specification.InstanceDirectory;
		m_InfoFile = specification.InfoFile;
		m_ProjectPath = specification.ProjectPath;
		m_ProjectDirectory =
			specification.ProjectPath.empty() ? std::filesystem::path{} : std::filesystem::path(specification.ProjectPath).parent_path();
		m_EngineVersion = EngineVersionString;
		m_StartTime = FormatUtcTime(std::chrono::system_clock::now());

		httplib::Server& server = m_Impl->Server;
		m_Impl->Owner = this;

		server.new_task_queue = [] { return new httplib::ThreadPool(WorkerThreadCount); };
		server.set_payload_max_length(MaxBodyLength);

		// httplib's default socket options are SO_REUSEPORT on Linux, which lets a
		// second editor bind a port the first one already owns and share it between
		// the two. Section 11.2.2 wants the second one to fail with "RPC port <n> is
		// in use", so the options are set here: SO_REUSEADDR only. That still lets a
		// port left in TIME_WAIT by the previous editor be reused, and it makes a port
		// another process is listening on a bind failure.
		server.set_socket_options(
			[](socket_t sock)
			{
				httplib::set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1);
#if !defined(_WIN32)
				httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_NODELAY, 1);
#endif
			});

		RpcServer* self = this;
		server.set_pre_routing_handler(
			[self](const httplib::Request& request, httplib::Response& response)
			{
				// Copies: get_header_value returns a string, and a view into it would
				// dangle before the check runs.
				const std::string host = request.get_header_value("Host");
				const std::string origin = request.get_header_value("Origin");
				const std::string authorization = request.get_header_value("Authorization");
				const std::string contentType = request.get_header_value("Content-Type");

				const TransportCheck check =
					CheckTransport(request.path, request.method, host, origin, authorization, contentType, request.body.size(),
						self->m_Token, self->m_Port.load(std::memory_order_acquire), self->m_ShuttingDown.load(std::memory_order_acquire));
				if (!check.Rejected) return httplib::Server::HandlerResponse::Unhandled;

				if (check.Reason == "ShuttingDown")
				{
					// Section 11.2.3: 200 with the JSON-RPC Busy error, not an HTTP status.
					response.status = 200;
					response.set_header("Content-Type", "application/json");
					response.body =
						Json::DumpCompact(MakeErrorResponse(Json::Document(nullptr), RpcBusy("editor shutting down", "ShuttingDown")));
					return httplib::Server::HandlerResponse::Handled;
				}

				response.status = check.Status;
				response.set_header("Content-Type", "text/plain");
				response.body = check.Reason;
				return httplib::Server::HandlerResponse::Handled;
			});

		server.Post("/rpc",
			[self](const httplib::Request& request, httplib::Response& response)
			{
				std::string body;
				std::string contentType;
				int status = 200;
				// Section 11.2.3: the User-Agent is recommended and the Agent Activity
				// panel shows it, so it travels with the request.
				self->HandleRpc(request.body, request.get_header_value("User-Agent"), body, contentType, status);
				response.status = status;
				if (contentType.empty())
				{
					// A notification: 204 and no body (section 11.2.3).
					response.status = 204;
					return;
				}
				response.set_header("Content-Type", contentType);
				response.body = std::move(body);
			});

		// Section 11.2.1 steps 5 and 6.
		std::int32_t boundPort = -1;
		if (specification.Port.has_value())
		{
			if (!server.bind_to_port("127.0.0.1", static_cast<int>(*specification.Port)))
			{
				// Section 11.2.2: an explicit port in use is the editor's exit code 4,
				// and the message names the port.
				return MakeError(ErrorCode::Busy, "RPC port {} is in use", *specification.Port);
			}
			boundPort = static_cast<std::int32_t>(*specification.Port);
		}
		else
		{
			boundPort = server.bind_to_any_port("127.0.0.1");
			if (boundPort < 0) return MakeError(ErrorCode::IoError, "cannot bind 127.0.0.1 to any port");
		}

		m_Port.store(static_cast<std::uint16_t>(boundPort), std::memory_order_release);
		m_ShuttingDown.store(false, std::memory_order_release);

		// The server is a member, so the thread borrows it; Stop joins the thread
		// before the members go.
		m_ListenThread = std::thread([self]() { self->m_Impl->Server.listen_after_bind(); });
		server.wait_until_ready();

		m_Running.store(true, std::memory_order_release);
		WriteInfoFiles();

		BS_CORE_INFO_TAG("Rpc", "listening on 127.0.0.1:{}", boundPort);
		return static_cast<std::uint16_t>(boundPort);
	}

	void RpcServer::WriteInfoFiles()
	{
		RpcInfo info;
		info.Port = m_Port.load(std::memory_order_acquire);
		info.Token = m_Token;
		info.Pid = CurrentProcessId();
		info.EngineVersion = m_EngineVersion;
		info.ProtocolVersion = RpcProtocolVersion;
		info.ProjectPath = m_ProjectPath.empty() ? std::filesystem::path{} : std::filesystem::path(m_ProjectPath);
		info.StartTime = m_StartTime;

		if (!m_InstanceDirectory.empty())
		{
			std::error_code error;
			std::filesystem::create_directories(m_InstanceDirectory, error);
			const std::filesystem::path path = m_InstanceDirectory / (std::to_string(info.Pid) + ".json");
			if (const Result<void> written = WriteInfoFile(path, info); written.IsError())
			{
				BS_CORE_WARN_TAG("Rpc", "cannot write '{}': {}", FileSystem::ToUtf8(path), written.GetError().Message);
			}
		}

		if (!m_ProjectDirectory.empty())
		{
			const std::filesystem::path path = ProjectInfoPath(m_ProjectDirectory);
			if (const Result<void> written = WriteInfoFile(path, info); written.IsError())
			{
				BS_CORE_WARN_TAG("Rpc", "cannot write '{}': {}", FileSystem::ToUtf8(path), written.GetError().Message);
			}
		}

		if (!m_InfoFile.empty())
		{
			if (const Result<void> written = WriteInfoFile(m_InfoFile, info); written.IsError())
			{
				BS_CORE_WARN_TAG("Rpc", "cannot write '{}': {}", FileSystem::ToUtf8(m_InfoFile), written.GetError().Message);
			}
		}
	}

	void RpcServer::RemoveInfoFiles()
	{
		const std::int32_t pid = CurrentProcessId();
		if (!m_InstanceDirectory.empty()) std::filesystem::remove(m_InstanceDirectory / (std::to_string(pid) + ".json"));
		if (!m_ProjectDirectory.empty()) std::filesystem::remove(ProjectInfoPath(m_ProjectDirectory));
		if (!m_InfoFile.empty()) std::filesystem::remove(m_InfoFile);
	}

	void RpcServer::SetProjectPath(const std::filesystem::path& projectFilePath)
	{
		const std::filesystem::path previousDirectory = m_ProjectDirectory;
		m_ProjectPath = projectFilePath.empty() ? std::string{} : FileSystem::ToUtf8(projectFilePath);
		m_ProjectDirectory = projectFilePath.empty() ? std::filesystem::path{} : projectFilePath.parent_path();

		if (m_ProjectDirectory.empty())
		{
			// Section 10.1.1 shutdown step 6 and the project-close case: the copy goes
			// with the project it described.
			if (!previousDirectory.empty()) std::filesystem::remove(ProjectInfoPath(previousDirectory));
			return;
		}

		// Written immediately when the server is already listening, so the file is never
		// stale about which project is open.
		if (m_Running.load(std::memory_order_acquire)) WriteInfoFiles();
	}

	void RpcServer::BeginShutdown()
	{
		m_ShuttingDown.store(true, std::memory_order_release);
	}

	void RpcServer::Stop()
	{
		if (!m_Running.exchange(false, std::memory_order_acq_rel) && !m_ListenThread.joinable())
		{
			// Never started, or already stopped. Idempotent (section 11.2.1).
			if (m_ListenThread.joinable()) m_ListenThread.join();
			return;
		}

		BeginShutdown();
		if (m_Impl != nullptr) m_Impl->Server.stop();
		if (m_ListenThread.joinable()) m_ListenThread.join();
		RemoveInfoFiles();
	}

	std::optional<Json::Document> RpcServer::HandleRequestObject(const Json::Document& request, const std::string& clientName)
	{
		// The clock the Agent Activity rows are stamped with. A request that is
		// refused here never reaches the dispatcher, so the row is opened and closed
		// on this thread.
		const auto now = std::chrono::steady_clock::now();
		const auto wall = std::chrono::system_clock::now();

		// Section 11.2.3: "not a valid request object".
		if (!request.is_object()) return MakeErrorResponse(Json::Document(nullptr), InvalidRequest("a request is an object"));
		const auto jsonRpc = request.find("jsonrpc");
		if (jsonRpc == request.end() || !jsonRpc->is_string() || jsonRpc->get<std::string>() != JsonRpcVersion)
			return MakeErrorResponse(Json::Document(nullptr), InvalidRequest("jsonrpc must be \"2.0\""));

		const auto methodField = request.find("method");
		if (methodField == request.end() || !methodField->is_string())
			return MakeErrorResponse(Json::Document(nullptr), InvalidRequest("a request has a string method"));

		const std::string method = methodField->get<std::string>();
		Json::Document id = Json::Document(nullptr);
		const bool isNotification = request.find("id") == request.end();
		if (!isNotification)
		{
			const auto idField = request.find("id");
			if (!idField->is_number() && !idField->is_string() && !idField->is_null())
				return MakeErrorResponse(Json::Document(nullptr), InvalidRequest("id is a number, a string or null"));
			id = *idField;
		}

		const RpcCommandInfo* info = m_Registry->Find(method);
		if (info == nullptr)
		{
			const RpcErrorObject error = MethodNotFound(method, m_Registry->Suggest(method));
			// A request the editor cannot even name is on the Agent Activity table
			// (10-Editor.md section 10.3.9): it is the first place an agent looks when
			// its call "did nothing".
			AgentActivityLog& activity = m_Dispatcher->GetActivity();
			const auto refused = activity.Begin(method, clientName, Json::Document::object(), now, wall);
			activity.Fail(refused, error);
			return isNotification ? std::nullopt : std::optional<Json::Document>{ MakeErrorResponse(id, error) };
		}

		Json::Document params = request.contains("params") && request["params"].is_object() ? request["params"] : Json::Document::object();

		// Section 11.2.4: `_timeoutMs` is reserved, stripped before validation, and
		// clamped to its documented range.
		int32_t timeoutMs = RpcDispatcher::DefaultTimeoutMs;
		if (const auto timeout = params.find("_timeoutMs"); timeout != params.end())
		{
			if (timeout->is_number_integer())
			{
				const int64_t requested = timeout->get<int64_t>();
				timeoutMs = static_cast<int32_t>(std::clamp<int64_t>(requested, RpcDispatcher::MinTimeoutMs, RpcDispatcher::MaxTimeoutMs));
			}
			params.erase("_timeoutMs");
		}

		// Section 11.2.4 step 6: params are checked here, on the HTTP thread, against
		// the immutable schema the registry holds. A request that fails never reaches
		// the main thread, and the agent gets every problem at once rather than one
		// per round trip.
		const std::vector<RpcValidationError> problems = ValidateParams(params, info->ParamsSchema);
		if (!problems.empty())
		{
			std::vector<std::pair<std::string, std::string>> details;
			details.reserve(problems.size());
			for (const RpcValidationError& problem : problems)
				details.emplace_back(problem.Path, problem.Message);
			const RpcErrorObject error = RpcValidationFailed(details);
			AgentActivityLog& activity = m_Dispatcher->GetActivity();
			const auto refused = activity.Begin(method, clientName, params, now, wall);
			activity.Fail(refused, error);
			// Section 13.6.3's error path: params that fail the schema are how a test
			// exercises a command's rejection, and the request never reaches the
			// dispatcher that would otherwise count it.
			RecordRpcCall(method, false);
			return isNotification ? std::nullopt : std::optional<Json::Document>{ MakeErrorResponse(id, error) };
		}

		PendingRequest pending;
		const std::shared_ptr<std::atomic<bool>> cancelled = pending.Cancelled;
		pending.Id = id;
		pending.Method = method;
		pending.Params = std::move(params);
		pending.ClientName = clientName;
		pending.Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

		std::future<Json::Document> future = m_Dispatcher->Enqueue(std::move(pending));

		// A notification is executed and nothing waits for it.

		if (isNotification) return std::nullopt;

		// The HTTP thread waits, which is the whole point of the future: the main
		// thread decides when the answer exists and this thread only gives up.
		if (future.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::timeout)
		{
			// Section 11.2.4: the request may still complete; the client is told so.
			// Section 11.2.4: the flag is what makes the main thread drop a request
			// that has not started yet.
			cancelled->store(true, std::memory_order_release);
			const RpcErrorObject error = RpcTimeout("request timed out after " + std::to_string(timeoutMs) + " ms; it may still complete");
			return MakeErrorResponse(id, error);
		}
		return future.get();
	}

	void RpcServer::HandleRpc(
		const std::string& body, const std::string& clientName, std::string& outBody, std::string& outContentType, int& outStatus)
	{
		outBody.clear();
		outContentType.clear();
		outStatus = 200;

		const Result<Json::Document> parsed = Json::Parse(body, "request");
		if (parsed.IsError())
		{
			// Section 11.2.3: a parse error has a null id.
			outContentType = "application/json";
			outBody = Json::DumpCompact(MakeErrorResponse(Json::Document(nullptr), ParseError()));
			return;
		}

		const Json::Document& document = parsed.GetValue();

		if (document.is_array())
		{
			if (document.size() > MaxBatchLength)
			{
				outContentType = "application/json";
				outBody = Json::DumpCompact(MakeErrorResponse(Json::Document(nullptr), InvalidRequest("a batch has at most 1000 entries")));
				return;
			}

			// Section 11.2.3: a batch is not atomic; each entry runs in order and
			// notifications are left out of the answer.
			Json::Document responses = Json::Document::array();
			for (const Json::Document& entry : document)
			{
				if (std::optional<Json::Document> response = HandleRequestObject(entry, clientName)) responses.push_back(*response);
			}
			outContentType = "application/json";
			outBody = Json::DumpCompact(responses);
			return;
		}

		std::optional<Json::Document> response = HandleRequestObject(document, clientName);
		if (!response.has_value())
		{
			// A notification: executed, answered 204 with no body.
			outStatus = 204;
			return;
		}
		outContentType = "application/json";
		outBody = Json::DumpCompact(*response);
	}
} // namespace Basalt::Editor
