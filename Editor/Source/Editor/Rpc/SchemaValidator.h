// Params validation, docs/design/11-AgentControl.md sections 11.2.1, 11.2.4 and
// 11.3.1.
//
// Section 11.2.1 says a handler receives params that are "already schema-
// validated", and section 11.2.4 says the validation happens before the request
// is queued. So a request whose `Entity` is a number never reaches a handler at
// all: the agent gets -32003 with the list of what was wrong, and the editor's
// main thread does not run.
//
// The dialect is the subset `SchemaBuilder` emits, and that subset is checked
// rather than assumed: `CheckSchema` rejects a schema that uses a keyword nobody
// here implements, so a schema cannot silently promise a rule that is not
// enforced. Keywords outside the subset are allowed by JSON Schema 2020-12 --
// unknown keywords are ignored -- but a params schema that used one would be
// telling the agent about a rule the engine does not have.

#pragma once

#include "Basalt/Serialization/JsonUtils.h"

#include <string>
#include <vector>

namespace Basalt::Editor
{
	// One problem: where it is (`""` is the params object itself, `"Entity"` a
	// property, `"Fields.Scale"` a nested one) and what is wrong. This is exactly
	// section 11.3.5's `data.Errors` entry, so nothing has to be reformatted on
	// the way out.
	struct RpcValidationError
	{
		std::string Path;
		std::string Message;
	};

	// Validates `params` against a params schema. Empty when it is fine.
	//
	// The keywords understood are type, properties, required,
	// additionalProperties, enum, minimum, maximum, minLength, maxLength, pattern,
	// items, minItems, maxItems and anyOf, plus the `x-basalt-*` markers
	// `SchemaBuilder` sets for the rules JSON Schema cannot spell: finite numbers,
	// colour ranges, asset references, assets paths and component fields.
	[[nodiscard]] std::vector<RpcValidationError> ValidateParams(const Json::Document& params, const Json::Document& schema);

	// Checks that a schema document is one this engine can enforce: an object,
	// with well-formed uses of the keywords above. Used by `Rpc: schemas match
	// registry` over every registered command, so a schema that drifted from what
	// the validator understands fails a test instead of quietly doing nothing.
	[[nodiscard]] std::vector<RpcValidationError> CheckSchema(const Json::Document& schema, const std::string& path);
} // namespace Basalt::Editor
