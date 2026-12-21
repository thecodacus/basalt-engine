#include "RpcError.h"

#include <cctype>

namespace Basalt
{
	const char* RpcErrorName(RpcErrorCode code)
	{
		switch (code)
		{
			case RpcErrorCode::ParseError:
				return "ParseError";
			case RpcErrorCode::InvalidRequest:
				return "InvalidRequest";
			case RpcErrorCode::MethodNotFound:
				return "MethodNotFound";
			case RpcErrorCode::InternalError:
				return "InternalError";
			case RpcErrorCode::NotFound:
				return "NotFound";
			case RpcErrorCode::InvalidState:
				return "InvalidState";
			case RpcErrorCode::ValidationFailed:
				return "ValidationFailed";
			case RpcErrorCode::Ambiguous:
				return "Ambiguous";
			case RpcErrorCode::ImportFailed:
				return "ImportFailed";
			case RpcErrorCode::ScriptError:
				return "ScriptError";
			case RpcErrorCode::Timeout:
				return "Timeout";
			case RpcErrorCode::JobFailed:
				return "JobFailed";
			case RpcErrorCode::Busy:
				return "Busy";
			case RpcErrorCode::IoError:
				return "IoError";
			case RpcErrorCode::DeviceError:
				return "DeviceError";
		}
		// A value outside the enumeration is a programming error, and the
		// fallback keeps the function total where the assert compiles away.
		BS_CORE_ASSERT(false, "RpcErrorCode is outside the enumeration");
		return "InternalError";
	}

	RpcErrorObject MakeRpcError(RpcErrorCode code, std::string message)
	{
		RpcErrorObject error;
		error.Code = code;
		error.Message = std::move(message);
		error.Data["Name"] = RpcErrorName(code);
		return error;
	}

	RpcErrorObject RpcNotFound(std::string_view what, std::string_view reference)
	{
		RpcErrorObject error = MakeRpcError(RpcErrorCode::NotFound, fmt::format("{} not found: {}", what, reference));
		// Section 11.3.5's `What` is the enumerator's own spelling, so it is
		// capitalised whatever case the caller used in the message.
		std::string kind(what);
		if (!kind.empty()) kind[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(kind[0])));
		error.Data["What"] = std::move(kind);
		error.Data["Ref"] = std::string(reference);
		return error;
	}

	RpcErrorObject RpcInvalidState(std::string_view state, std::string message)
	{
		RpcErrorObject error = MakeRpcError(RpcErrorCode::InvalidState, std::move(message));
		error.Data["State"] = std::string(state);
		return error;
	}

	RpcErrorObject RpcBusy(std::string message, std::string_view reason)
	{
		RpcErrorObject error = MakeRpcError(RpcErrorCode::Busy, std::move(message));
		error.Data["Reason"] = std::string(reason);
		return error;
	}

	RpcErrorObject RpcValidationFailed(const std::vector<std::pair<std::string, std::string>>& errors)
	{
		RpcErrorObject error = MakeRpcError(RpcErrorCode::ValidationFailed, "params failed validation");
		Json::Document list = Json::Document::array();
		for (const auto& [path, message] : errors)
		{
			Json::Document entry = Json::Document::object();
			entry["Path"] = path;
			entry["Message"] = message;
			list.push_back(entry);
		}
		error.Data["Errors"] = std::move(list);
		return error;
	}

	RpcErrorObject RpcTimeout(std::string message)
	{
		return MakeRpcError(RpcErrorCode::Timeout, std::move(message));
	}

	Json::Document ToJson(const RpcErrorObject& error)
	{
		Json::Document object = Json::Document::object();
		object["code"] = static_cast<int>(error.Code);
		object["message"] = error.Message;
		// `Name` is set on the way in as well; setting it here means a caller that
		// wrote `Data` by hand still sends it, and the field cannot be missing.
		Json::Document data = error.Data;
		data["Name"] = RpcErrorName(error.Code);
		object["data"] = std::move(data);
		return object;
	}

	RpcErrorObject FromEngineError(const Error& error)
	{
		using Rpc = RpcErrorCode;
		RpcErrorCode rpc = Rpc::InternalError;
		switch (error.Code)
		{
			case ErrorCode::InvalidArgument:
			case ErrorCode::AlreadyExists:
			case ErrorCode::ParseError:
			case ErrorCode::VersionTooNew:
			case ErrorCode::VersionUnsupported:
			case ErrorCode::ValidationFailed:
			case ErrorCode::TypeMismatch:
			case ErrorCode::OutOfRange:
				rpc = Rpc::ValidationFailed;
				break;
			case ErrorCode::NotFound:
			case ErrorCode::FileNotFound:
				rpc = Rpc::NotFound;
				break;
			case ErrorCode::IoError:
				rpc = Rpc::IoError;
				break;
			// An unsupported feature, a state the command cannot run in and a device
			// that is not there are the same answer to an agent: the request is not
			// valid for this editor right now. They are separate engine codes because
			// the log and the retry rules differ, not because the RPC answer does.
			case ErrorCode::Unsupported:
			case ErrorCode::InvalidState:
			case ErrorCode::GraphicsUnavailable:
			// A scene with no physics system answers every physics call the same way
			// a scene with no renderer answers a render call: the request is not
			// valid for this scene right now.
			case ErrorCode::PhysicsInitFailed:
			case ErrorCode::PhysicsNoBody:
			case ErrorCode::PhysicsWrongMotionType:
			// An engine that could not come up (no audio device and no backend) is
			// the same answer as a subsystem that is not there at all: the request is
			// not valid for this editor right now.
			case ErrorCode::AudioInitFailed:
				rpc = Rpc::InvalidState;
				break;
			case ErrorCode::UnsupportedFormat:
			case ErrorCode::ImportFailed:
			case ErrorCode::CorruptAsset:
				rpc = Rpc::ImportFailed;
				break;
			case ErrorCode::Busy:
				rpc = Rpc::Busy;
				break;
			case ErrorCode::DeviceError:
				rpc = Rpc::DeviceError;
				break;
			case ErrorCode::Timeout:
				rpc = Rpc::Timeout;
				break;
			case ErrorCode::Cancelled:
				rpc = Rpc::JobFailed;
				break;
			case ErrorCode::ScriptError:
				rpc = Rpc::ScriptError;
				break;
			case ErrorCode::Unknown:
			case ErrorCode::OutOfMemory:
				rpc = Rpc::InternalError;
				break;
		}

		std::string message = error.Message;
		if (error.Code == ErrorCode::GraphicsUnavailable)
		{
			// Section 11.3.5 names this message, because "--null-gpu" is the reason
			// an agent cannot guess from the code alone.
			message = "GPU unavailable (--null-gpu or device lost)";
		}

		RpcErrorObject result = MakeRpcError(rpc, std::move(message));
		result.Data["ErrorCode"] = ErrorCodeToString(error.Code);
		if (error.Code == ErrorCode::Cancelled)
		{
			// A cancelled job is a JobFailed with the engine's own name in the data,
			// which is what section 11.3.5 asks for and what distinguishes it from a
			// job that failed on its own.
			result.Data["ErrorCode"] = "Cancelled";
		}
		return result;
	}
} // namespace Basalt
