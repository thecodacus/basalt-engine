#include "RpcProtocol.h"

namespace Basalt::Editor
{
	Json::Document MakeResultResponse(const Json::Document& id, const Json::Document& result)
	{
		Json::Document response = Json::Document::object();
		response["jsonrpc"] = JsonRpcVersion;
		response["id"] = id;
		response["result"] = result;
		return response;
	}

	Json::Document MakeErrorResponse(const Json::Document& id, const RpcErrorObject& error)
	{
		Json::Document response = Json::Document::object();
		response["jsonrpc"] = JsonRpcVersion;
		response["id"] = id;
		response["error"] = ToJson(error);
		return response;
	}

	RpcErrorObject ParseError()
	{
		return MakeRpcError(RpcErrorCode::ParseError, "invalid JSON");
	}

	RpcErrorObject InvalidRequest(std::string message)
	{
		return MakeRpcError(RpcErrorCode::InvalidRequest, std::move(message));
	}

	RpcErrorObject MethodNotFound(const std::string& method, const std::vector<std::string>& suggestions)
	{
		RpcErrorObject error = MakeRpcError(RpcErrorCode::MethodNotFound, "unknown method '" + method + "'");
		Json::Document list = Json::Document::array();
		for (const std::string& suggestion : suggestions)
			list.push_back(suggestion);
		error.Data["Suggestions"] = std::move(list);
		return error;
	}
} // namespace Basalt::Editor
