#include "BatchFile.h"

#include "Basalt/FileSystem/FileSystem.h"

#include <string_view>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		constexpr int32_t BatchVersion = 1;

		// Section 10.1.4.2: a request is `{ "Method", "Params" }`. Params is optional
		// and defaults to empty, because a third of the commands take nothing.
		Result<BatchFileRequest> ParseRequest(const Json::Document& entry, std::string_view context)
		{
			if (!entry.is_object()) return MakeError(ErrorCode::ParseError, "{}: a request is an object", context);

			const auto method = entry.find("Method");
			if (method == entry.end() || !method->is_string())
			{
				return MakeError(ErrorCode::ParseError, "{}: 'Method' is missing or not a string", context);
			}

			BatchFileRequest request;
			request.Method = method->get<std::string>();
			if (request.Method.empty()) return MakeError(ErrorCode::ParseError, "{}: 'Method' is empty", context);

			const auto params = entry.find("Params");
			if (params != entry.end())
			{
				if (!params->is_object()) return MakeError(ErrorCode::ParseError, "{}: 'Params' is not an object", context);
				request.Params = *params;
			}
			return request;
		}
	} // namespace

	Result<BatchSpecification> ParseBatchDocument(const Json::Document& document, std::string_view sourceName)
	{
		if (!document.is_object()) return MakeError(ErrorCode::ParseError, "{}: a batch is an object", sourceName);

		const auto format = document.find("Format");
		if (format == document.end() || !format->is_string())
		{
			return MakeError(ErrorCode::ParseError, "{}: 'Format' is missing", sourceName);
		}
		if (format->get<std::string>() != "Batch")
		{
			return MakeError(ErrorCode::ParseError, "{}: 'Format' is '{}' and not 'Batch'", sourceName, format->get<std::string>());
		}

		// Section 3.11's version rule: an unknown version is refused rather than
		// guessed at, because the fields of a later version may mean something else.
		const auto version = document.find("Version");
		if (version == document.end() || !version->is_number_integer())
		{
			return MakeError(ErrorCode::ParseError, "{}: 'Version' is missing", sourceName);
		}
		if (version->get<int64_t>() != BatchVersion)
		{
			return MakeError(ErrorCode::VersionUnsupported, "{}: batch version {} is not supported", sourceName, version->get<int64_t>());
		}

		const auto requests = document.find("Requests");
		if (requests == document.end() || !requests->is_array())
		{
			return MakeError(ErrorCode::ParseError, "{}: 'Requests' is missing or not an array", sourceName);
		}

		BatchSpecification specification;
		const auto stop = document.find("StopOnError");
		if (stop != document.end())
		{
			if (!stop->is_boolean()) return MakeError(ErrorCode::ParseError, "{}: 'StopOnError' is not a boolean", sourceName);
			specification.StopOnError = stop->get<bool>();
		}

		specification.Requests.reserve(requests->size());
		for (size_t index = 0; index < requests->size(); ++index)
		{
			const std::string context = std::string(sourceName) + ": Requests[" + std::to_string(index) + "]";
			const Result<BatchFileRequest> request = ParseRequest(requests->at(index), context);
			if (request.IsError()) return MakeError(request.GetError().Code, "{}", request.GetError().Message);
			specification.Requests.push_back(std::move(request).GetValue());
		}
		return specification;
	}

	Result<BatchSpecification> LoadBatchFile(const std::filesystem::path& path)
	{
		const Result<Json::Document> document = Json::ParseFile(path);
		if (document.IsError())
		{
			return MakeError(document.GetError().Code, "{}", document.GetError().Message);
		}
		return ParseBatchDocument(document.GetValue(), FileSystem::ToUtf8(path));
	}

	// The `$ref` grammar of section 11.4.22: a 0-based index into the earlier
	// requests, then object keys and array indices. A segment that is all digits
	// indexes an array; otherwise it is a key.
	bool IsArrayIndex(const std::string& segment)
	{
		return !segment.empty() && segment.find_first_not_of("0123456789") == std::string::npos;
	}

	const Json::Document* FindRef(const Json::Document& value)
	{
		if (!value.is_object() || value.size() != 1) return nullptr;
		const auto member = value.find("$ref");
		if (member == value.end() || !member->is_string()) return nullptr;
		return &value;
	}

	RefResolution ResolveRef(std::string_view reference, const std::vector<Json::Document>& results)
	{
		RefResolution resolved;
		const std::string name(reference);
		const std::size_t dot = name.find('.');
		const std::string index = name.substr(0, dot);
		if (index.empty() || index.find_first_not_of("0123456789") != std::string::npos)
		{
			resolved.Ok = false;
			resolved.Message = "a reference starts with the index of an earlier request";
			return resolved;
		}
		const std::size_t position = std::stoul(index);
		if (position >= results.size())
		{
			resolved.Ok = false;
			resolved.Message = "the reference names a request that has not run yet";
			return resolved;
		}

		Json::Document current = results[position];
		const std::string rest = dot == std::string::npos ? "" : name.substr(dot + 1);
		std::size_t cursor = 0;
		while (cursor < rest.size())
		{
			const std::size_t next = rest.find('.', cursor);
			const std::string segment = rest.substr(cursor, next == std::string::npos ? std::string::npos : next - cursor);
			cursor = next == std::string::npos ? rest.size() : next + 1;

			if (segment.empty())
			{
				resolved.Ok = false;
				resolved.Message = "a reference has an empty path segment";
				return resolved;
			}

			if (current.is_array())
			{
				if (!IsArrayIndex(segment))
				{
					resolved.Ok = false;
					resolved.Message = "the value at this point is an array";
					return resolved;
				}
				const std::size_t element = std::stoul(segment);
				if (element >= static_cast<std::size_t>(current.size()))
				{
					resolved.Ok = false;
					resolved.Message = "the array has no such element";
					return resolved;
				}
				current = current[element];
				continue;
			}

			if (!current.is_object())
			{
				resolved.Ok = false;
				resolved.Message = "the value at this point is neither an object nor an array";
				return resolved;
			}
			const auto member = current.find(segment);
			if (member == current.end())
			{
				resolved.Ok = false;
				resolved.Message = "the value has no key '" + segment + "'";
				return resolved;
			}
			current = *member;
		}

		resolved.Value = current;
		return resolved;
	}

	// Section 11.4.22: replaces every single-key `$ref` object anywhere in `value`.
	// The substitution happens before the inner schema is checked, so a reference is
	// what makes a request's params valid in the first place.
	//
	// A substituted document is returned rather than written in place: the params
	// come from a const request the caller still owns, and a copy is the only place a
	// reference can be replaced without touching it.
	Json::Document SubstituteRefs(const Json::Document& value, const std::vector<Json::Document>& results, RefResolution& outProblem)
	{
		if (const Json::Document* reference = FindRef(value))
		{
			const std::string name = reference->at("$ref").get<std::string>();
			const RefResolution resolved = ResolveRef(name, results);
			if (!resolved.Ok)
			{
				outProblem.Message = "{\"$ref\": \"" + name + "\"}: " + resolved.Message;
				return Json::Document(nullptr);
			}
			return resolved.Value;
		}

		if (value.is_object())
		{
			Json::Document copy = Json::Document::object();
			for (auto it = value.begin(); it != value.end(); ++it)
			{
				Json::Document substituted = SubstituteRefs(it.value(), results, outProblem);
				if (!outProblem.Ok) return Json::Document(nullptr);
				copy[it.key()] = std::move(substituted);
			}
			return copy;
		}

		if (value.is_array())
		{
			Json::Document copy = Json::Document::array();
			for (const Json::Document& element : value)
			{
				Json::Document substituted = SubstituteRefs(element, results, outProblem);
				if (!outProblem.Ok) return Json::Document(nullptr);
				copy.push_back(std::move(substituted));
			}
			return copy;
		}

		return value;
	}

	Json::Document BuildBatchResult(const std::vector<BatchResultEntry>& entries, bool ok)
	{
		Json::Document document = Json::Document::object();
		document["Format"] = "BatchResult";
		document["Version"] = BatchVersion;
		document["Ok"] = ok;

		Json::Document results = Json::Document::array();
		for (const BatchResultEntry& entry : entries)
		{
			Json::Document result = Json::Document::object();
			result["Index"] = entry.Index;
			result["Method"] = entry.Method;
			result["Ok"] = entry.Ok;
			if (entry.Ok)
			{
				result["Result"] = entry.Result;
			}
			else
			{
				result["Error"] = entry.Error;
			}
			results.push_back(std::move(result));
		}
		document["Results"] = std::move(results);
		return document;
	}
} // namespace Basalt::Editor
