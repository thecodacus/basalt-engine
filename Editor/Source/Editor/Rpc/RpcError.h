// The JSON-RPC error object, docs/design/11-AgentControl.md section 11.3.5.
//
// Every failure that leaves the editor as a reply is one of these: a code from
// the table below, a message, and a `data` object whose `Name` field always
// holds the enumerator name. Handlers return `Result<json>` and a failed
// Result is converted with section 11.3.5's second table, which keeps the
// engine's enumerator in `data.ErrorCode` so nothing is lost in the mapping.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// Section 11.3.5's table. The numbers are the JSON-RPC standard's where
	// they exist and the -3200x block for the engine's own.
	enum class RpcErrorCode : int32_t
	{
		ParseError = -32700,
		InvalidRequest = -32600,
		MethodNotFound = -32601,
		InternalError = -32603,
		NotFound = -32001,
		InvalidState = -32002,
		ValidationFailed = -32003,
		Ambiguous = -32004,
		ImportFailed = -32005,
		ScriptError = -32006,
		Timeout = -32007,
		JobFailed = -32008,
		Busy = -32009,
		IoError = -32010,
		DeviceError = -32011,
	};

	// The enumerator name of a code: "ParseError", "Busy". It is also what
	// `data.Name` holds, so a client can switch on it without knowing numbers.
	const char* RpcErrorName(RpcErrorCode code);

	// The error object of section 11.3.5. `Data` always carries `Name`.
	struct RpcErrorObject
	{
		RpcErrorCode Code = RpcErrorCode::InternalError;
		std::string Message;
		Json::Document Data = Json::Document::object();
	};

	// Builds one, filling `data.Name`. The helpers below are the cases the
	// transport and the precondition checks raise over and over.
	RpcErrorObject MakeRpcError(RpcErrorCode code, std::string message);
	// `what` is the kind of thing that is missing, in whatever case reads best in the
	// message; `data.What` is always the section 11.3.5 spelling ("Entity",
	// "Component"), so the wire value does not depend on how the message was written.
	RpcErrorObject RpcNotFound(std::string_view what, std::string_view reference);
	RpcErrorObject RpcInvalidState(std::string_view state, std::string message);
	// `data.Reason` is "ShuttingDown" during shutdown and a job id otherwise.
	RpcErrorObject RpcBusy(std::string message, std::string_view reason);
	RpcErrorObject RpcValidationFailed(const std::vector<std::pair<std::string, std::string>>& errors);
	RpcErrorObject RpcTimeout(std::string message);

	// Section 11.3.5's `{"code":..,"message":..,"data":{..}}`. `data.Name` is
	// filled here too, so a caller that built `Data` by hand still gets it.
	Json::Document ToJson(const RpcErrorObject& error);

	// The second table of section 11.3.5: an engine failure as an RPC error.
	// The engine's enumerator goes into `data.ErrorCode` and the message is the
	// engine's own.
	RpcErrorObject FromEngineError(const Error& error);
} // namespace Basalt
