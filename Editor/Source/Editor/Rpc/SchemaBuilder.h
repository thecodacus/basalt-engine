// The JSON Schemas of the agent interface, docs/design/11-AgentControl.md
// sections 11.3.1 and 11.2.1.
//
// One registry feeds three front-ends -- HTTP, `Docs/AgentCommands.md` and the
// MCP tool list -- so the schemas have to be written once. Section 11.3.1 names
// the types commands share (a UUID, a Vec3, an AssetRef, an enum), and this is
// where those types are spelled out; a command's params schema is then a list of
// properties built out of them.
//
// The dialect is JSON Schema draft 2020-12 restricted to what a params schema
// needs: type, properties, required, additionalProperties, enum, minimum,
// maximum, minLength, maxLength, pattern, items, minItems, maxItems and anyOf.
// `SchemaValidator` understands exactly that set, and `CheckSchema` rejects a
// schema that reaches for anything else, so the schemas the registry holds can
// never promise something nobody checks.

#pragma once

#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	namespace Schema
	{
		// Section 11.3.1's table. Every one of these is a complete schema -- it can
		// be handed to `SchemaValidator` on its own.
		[[nodiscard]] Json::Document String();
		// `integer` with a range; section 11.3.1 requires an integer value to be
		// integral, which is what "integer" means in JSON Schema.
		[[nodiscard]] Json::Document Integer(std::int64_t minimum, std::int64_t maximum);
		// A float: accepts integers too, per section 11.3.1.
		[[nodiscard]] Json::Document Number(double minimum, double maximum);
		[[nodiscard]] Json::Document Boolean();

		// Section 11.3.1's UUID: 16 lowercase hex characters. `{"0000000000000000"}`
		// is null and invalid where an ID is required, which is the caller's rule,
		// not the type's.
		[[nodiscard]] Json::Document Uuid();

		// Vec2 / Vec3 / Vec4: an array of finite numbers. NaN and infinity are
		// rejected by the validator, not by the schema -- JSON Schema has no
		// keyword for it.
		[[nodiscard]] Json::Document Vector(size_t count);
		[[nodiscard]] Json::Document Quaternion();
		// Color: 3 or 4 linear components; alpha 0-1, colour 0-1000.
		[[nodiscard]] Json::Document Color();

		// Section 11.3.2's EntityRef: a UUID string or one of the three forms.
		[[nodiscard]] Json::Document EntityRef();
		// Section 11.3.3's AssetRef: a handle, a project path or an `engine://`
		// path.
		[[nodiscard]] Json::Document AssetRef();
		// Relative to `<Project>/Assets/`, forward slashes, no `..`, no leading
		// slash (section 11.3.1).
		[[nodiscard]] Json::Document AssetsPath();
		// ISO-8601 UTC with millisecond precision (section 11.3.1).
		[[nodiscard]] Json::Document Time();

		// An exact PascalCase name from a fixed list.
		[[nodiscard]] Json::Document Enum(const std::vector<std::string>& values);

		// An array of `count` entries, each matching `item`.
		[[nodiscard]] Json::Document Array(size_t count, Json::Document item);
		// An array of at least `minimum` and at most `maximum` entries, each matching
		// `item`. Section 11.4's ranges -- `selection.set`'s 0-10000 entities, for
		// instance -- are bounds rather than a fixed length, which is what
		// `minItems`/`maxItems` say and `Array` does not.
		[[nodiscard]] Json::Document ArrayRange(size_t minimum, size_t maximum, Json::Document item);
		// An array of any number of entries, each matching `item` -- a list a
		// command builds rather than one an agent sends.
		[[nodiscard]] Json::Document List(Json::Document item);
		// A free-form object: the `Fields` of `component.set` is one of these,
		// whose properties come from reflection at run time.
		[[nodiscard]] Json::Document FreeFormObject();
		// Any of `alternatives`.
		[[nodiscard]] Json::Document AnyOf(std::vector<Json::Document> alternatives);
		// `schema`, or null. Half the command reference is written "X|null", and
		// spelling it as an anyOf with the null type is what a client that reads the
		// schema needs to see; writing it by hand at forty call sites is how the
		// forty stop agreeing.
		[[nodiscard]] Json::Document Nullable(Json::Document schema);
	}

	// Builds one command's params schema. `Build` fills in the two things section
	// 11.2.1's table requires of every params schema and that a handler must not
	// have to remember: `"type": "object"` and `"additionalProperties": false`, so
	// an unknown parameter is a `ValidationFailed` rather than a parameter a
	// handler quietly ignores.
	class ParamsSchemaBuilder
	{
	public:
		// The one-line description, which is what the generated reference and the
		// MCP tool list show under the command's name.
		ParamsSchemaBuilder& Describe(std::string_view text);
		// A property. `required` is what section 11.4's "Req" column holds.
		ParamsSchemaBuilder& Add(std::string_view name, Json::Document schema, bool required = false);

		ParamsSchemaBuilder& String(std::string_view name, bool required = false);
		ParamsSchemaBuilder& Enum(std::string_view name, const std::vector<std::string>& values, bool required = false);
		ParamsSchemaBuilder& Integer(std::string_view name, std::int64_t minimum, std::int64_t maximum, bool required = false);
		ParamsSchemaBuilder& Number(std::string_view name, double minimum, double maximum, bool required = false);
		ParamsSchemaBuilder& Boolean(std::string_view name, bool required = false);
		ParamsSchemaBuilder& Entity(std::string_view name, bool required = false);
		ParamsSchemaBuilder& Asset(std::string_view name, bool required = false);
		ParamsSchemaBuilder& AssetsPath(std::string_view name, bool required = false);
		// An array of `count` numbers, which is most of what the scene commands take.
		ParamsSchemaBuilder& Vector(std::string_view name, size_t count, bool required = false);
		ParamsSchemaBuilder& Object(std::string_view name, bool required = false);
		ParamsSchemaBuilder& FreeForm(std::string_view name, bool required = false);

		[[nodiscard]] Json::Document Build() const;

	private:
		// Insertion ordered by name, so the generated reference lists a command's
		// properties in a stable order instead of in map order.
		std::vector<std::pair<std::string, Json::Document>> m_Properties;
		std::vector<std::string> m_Required;
		std::string m_Description;
	};

	// Builds the result schema of a command the same way, without the required
	// rules: a result is whatever the handler returned, and the schema is what
	// tells the agent what it got.
	class ResultSchemaBuilder
	{
	public:
		ResultSchemaBuilder& Describe(std::string_view text);
		ResultSchemaBuilder& Add(std::string_view name, Json::Document schema);
		ResultSchemaBuilder& String(std::string_view name);
		ResultSchemaBuilder& Integer(std::string_view name);
		ResultSchemaBuilder& Number(std::string_view name);
		ResultSchemaBuilder& Boolean(std::string_view name);
		ResultSchemaBuilder& FreeForm(std::string_view name);
		[[nodiscard]] Json::Document Build() const;

	private:
		std::vector<std::pair<std::string, Json::Document>> m_Properties;
		std::string m_Description;
	};
} // namespace Basalt::Editor
