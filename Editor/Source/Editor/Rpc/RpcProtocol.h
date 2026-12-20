// The JSON-RPC 2.0 envelope, docs/design/11-AgentControl.md sections 11.2.3 and
// 11.3.
//
// Both ends of the wire need it: the dispatcher builds the object it fulfils a
// request's promise with, and the server puts it in an HTTP body. Keeping it in
// one header is what makes the two agree on the field names.

#pragma once

#include "Basalt/Serialization/JsonUtils.h"
#include "RpcError.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// Section 11.3.6: the envelope is always this, in both directions.
	inline constexpr const char* JsonRpcVersion = "2.0";

	// Section 11.3.1: the protocol this build speaks. It lives next to the envelope
	// because a server that cannot answer for its own version cannot be trusted to
	// answer for a constant held somewhere else.
	inline constexpr std::int32_t RpcProtocolVersion = 1;

	// Section 11.3.2's timestamp: ISO 8601 in UTC. `milliseconds` is engine.ping's
	// and editor.history's third-resolution spelling; RpcInfo's StartTime and every
	// other Time on the wire are second resolution, which is all an agent can
	// compare against a file timestamp.
	[[nodiscard]] std::string FormatUtcTime(std::chrono::system_clock::time_point time, bool milliseconds = false);

	// `{"jsonrpc":"2.0","id":<id>,"result":{...}}`.
	[[nodiscard]] Json::Document MakeResultResponse(const Json::Document& id, const Json::Document& result);

	// `{"jsonrpc":"2.0","id":<id>,"error":{...}}`. `id` is null for a request that
	// could not be read at all (section 11.2.3's Parse error).
	[[nodiscard]] Json::Document MakeErrorResponse(const Json::Document& id, const RpcErrorObject& error);

	// Section 11.2.3's three replies the transport raises before a method is ever
	// looked up.
	[[nodiscard]] RpcErrorObject ParseError();
	[[nodiscard]] RpcErrorObject InvalidRequest(std::string message);
	[[nodiscard]] RpcErrorObject MethodNotFound(const std::string& method, const std::vector<std::string>& suggestions);
} // namespace Basalt::Editor
