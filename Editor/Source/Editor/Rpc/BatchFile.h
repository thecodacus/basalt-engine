// The `--run-batch` file and its result, docs/design/10-Editor.md section
// 10.1.4.2, with the `Batch` and `BatchResult` documents of
// 03-CoreSystems.md section 3.11.
//
// This is the file form of the `batch` command of 11-AgentControl.md section
// 11.4.22, and the two are not the same thing. The command runs its requests
// inside one handler call and is atomic; a batch file runs them in order
// through the dispatcher, one per frame slice, so a request that spans frames
// or returns a job can finish before the next one starts. What they share is
// the shape of a request and the `$ref` grammar, which lives with the command.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// One entry of a batch file's `Requests`.
	struct BatchFileRequest
	{
		std::string Method;
		Json::Document Params = Json::Document::object();
	};

	// A parsed `Batch` document.
	struct BatchSpecification
	{
		// True (the default) stops at the first failure; false runs every request.
		bool StopOnError = true;
		std::vector<BatchFileRequest> Requests;
	};

	// One entry of the `BatchResult` the run produces.
	struct BatchResultEntry
	{
		uint64_t Index = 0;
		std::string Method;
		bool Ok = false;
		// The RPC result on success.
		Json::Document Result = Json::Document::object();
		// The RPC error object on failure: `{ "code", "message", "data" }`.
		Json::Document Error = Json::Document::object();
	};

	// Reads and validates the file at `path`. A file that does not parse, is not
	// `"Format": "Batch"`, carries another `Version` or holds a malformed request
	// is a usage error, and the message names what is wrong.
	[[nodiscard]] Result<BatchSpecification> LoadBatchFile(const std::filesystem::path& path);

	// The same, from text already in memory; `sourceName` appears in errors.
	[[nodiscard]] Result<BatchSpecification> ParseBatchDocument(const Json::Document& document, std::string_view sourceName);

	// Section 11.4.22's `$ref` grammar, shared with the `batch` command: a 0-based
	// index into the earlier requests of the same run, then object keys and array
	// indices. A batch file and the command answer to the same references, so the
	// grammar lives in one place.
	struct RefResolution
	{
		Json::Document Value = Json::Document(nullptr);
		bool Ok = true;
		std::string Message;
	};

	// A JSON object with exactly one key, `$ref`, or null when `value` is not one.
	[[nodiscard]] const Json::Document* FindRef(const Json::Document& value);

	// Resolves `<index>.<path>` against the results of the requests that ran.
	[[nodiscard]] RefResolution ResolveRef(std::string_view reference, const std::vector<Json::Document>& results);

	// Replaces every single-key `$ref` object anywhere in `value`, before the inner
	// schema is checked. `outProblem` says why a reference could not be resolved.
	[[nodiscard]] Json::Document SubstituteRefs(
		const Json::Document& value, const std::vector<Json::Document>& results, RefResolution& outProblem);

	// Section 10.1.4.2's output document.
	[[nodiscard]] Json::Document BuildBatchResult(const std::vector<BatchResultEntry>& entries, bool ok);
} // namespace Basalt::Editor
