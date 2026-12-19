#include "RpcProtocol.h"

#include <ctime>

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

	std::string FormatUtcTime(const std::chrono::system_clock::time_point time, const bool milliseconds)
	{
		const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
		std::tm parts{};
#ifdef _WIN32
		gmtime_s(&parts, &seconds);
#else
		gmtime_r(&seconds, &parts);
#endif
		if (!milliseconds)
		{
			// fmt rather than snprintf: the year and the time fields are ints of a
			// range gcc cannot bound against a fixed buffer, and a truncation warning
			// here would be a warning nobody could act on.
			return fmt::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour,
				parts.tm_min, parts.tm_sec);
		}
		const auto fraction = std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count() % 1000;
		return fmt::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
			parts.tm_hour, parts.tm_min, parts.tm_sec, static_cast<long long>(fraction));
	}
} // namespace Basalt::Editor
