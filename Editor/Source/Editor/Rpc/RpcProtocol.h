// The JSON-RPC 2.0 envelope, docs/design/11-AgentControl.md sections 11.2.3 and
// 11.3.
//
// Both ends of the wire need it: the dispatcher builds the object it fulfils a
// request's promise with, and the server puts it in an HTTP body. Keeping it in
// one header is what makes the two agree on the field names.

#pragma once

#include "Basalt/Serialization/JsonUtils.h"
#include "RpcError.h"

#include <string>

namespace Basalt::Editor
{
	// Section 11.3.6: the envelope is always this, in both directions.
	inline constexpr const char* JsonRpcVersion = "2.0";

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
