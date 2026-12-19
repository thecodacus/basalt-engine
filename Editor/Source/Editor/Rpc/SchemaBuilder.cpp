// The JSON Schemas of section 11.3.1, Editor/Source/Editor/Rpc/SchemaBuilder.h.

#include "SchemaBuilder.h"

#include "Basalt/Core/Assert.h"

namespace Basalt::Editor::Schema
{
	namespace
	{
		Json::Document Type(const char* type)
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = type;
			return schema;
		}
	} // namespace

	Json::Document String()
	{
		return Type("string");
	}

	Json::Document Integer(std::int64_t minimum, std::int64_t maximum)
	{
		Json::Document schema = Type("integer");
		schema["minimum"] = minimum;
		schema["maximum"] = maximum;
		return schema;
	}

	Json::Document Number(double minimum, double maximum)
	{
		Json::Document schema = Type("number");
		schema["minimum"] = minimum;
		schema["maximum"] = maximum;
		return schema;
	}

	Json::Document Boolean()
	{
		return Type("boolean");
	}

	Json::Document Uuid()
	{
		Json::Document schema = Type("string");
		// Lowercase, because section 11.3.1 says so and because an ID that can be
		// spelled two ways is an ID that arrives in two spellings.
		schema["pattern"] = "^[0-9a-f]{16}$";
		return schema;
	}

	Json::Document Vector(size_t count)
	{
		BS_CORE_ASSERT(count > 0 && count <= 4, "a vector type has 1 to 4 components");
		Json::Document schema = Json::Document::object();
		schema["type"] = "array";
		schema["items"] = Type("number");
		schema["minItems"] = static_cast<std::int64_t>(count);
		schema["maxItems"] = static_cast<std::int64_t>(count);
		// Section 11.3.1: finite numbers only. NaN and infinity have no JSON Schema
		// spelling, so `SchemaValidator` checks them by name for this keyword.
		schema["x-basalt-finite"] = true;
		return schema;
	}

	Json::Document Quaternion()
	{
		Json::Document schema = Vector(4);
		schema["x-basalt-normalise"] = true;
		return schema;
	}

	Json::Document Color()
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "array";
		schema["items"] = Type("number");
		schema["minItems"] = 3;
		schema["maxItems"] = 4;
		// Colour is HDR up to 1000; alpha is 0-1 (section 11.3.1).
		schema["x-basalt-color"] = true;
		return schema;
	}

	Json::Document EntityRef()
	{
		// Section 11.3.2: a UUID, or { ID }, or { Path }, or { Name }. Exactly one
		// key in the object form -- a form that could be read two ways is a form an
		// agent will send by mistake and never notice.
		Json::Document byId = Json::Document::object();
		byId["type"] = "object";
		byId["required"] = { "ID" };
		byId["additionalProperties"] = false;
		byId["properties"] = Json::Document::object();
		byId["properties"]["ID"] = Uuid();

		Json::Document byPath = Json::Document::object();
		byPath["type"] = "object";
		byPath["required"] = { "Path" };
		byPath["additionalProperties"] = false;
		byPath["properties"] = Json::Document::object();
		byPath["properties"]["Path"] = String();

		Json::Document byName = Json::Document::object();
		byName["type"] = "object";
		byName["required"] = { "Name" };
		byName["additionalProperties"] = false;
		byName["properties"] = Json::Document::object();
		byName["properties"]["Name"] = String();

		return AnyOf({ Uuid(), byId, byPath, byName });
	}

	Json::Document AssetRef()
	{
		// Section 11.3.3: an asset handle, a project-relative path, or an
		// `engine://` path. All three are strings; which one it is is decided by the
		// resolver, not by the schema.
		Json::Document schema = Type("string");
		schema["x-basalt-assethref"] = true;
		return schema;
	}

	Json::Document AssetsPath()
	{
		Json::Document schema = Type("string");
		// Section 11.3.1's three rules -- forward slashes, no leading slash, no `..`
		// -- are one check in the validator rather than a pattern nobody can read.
		schema["x-basalt-assetspath"] = true;
		return schema;
	}

	Json::Document Time()
	{
		Json::Document schema = Type("string");
		schema["pattern"] = "^\\d{4}-\\d{2}-\\d{2}T\\d{2}:\\d{2}:\\d{2}\\.\\d{3}Z$";
		return schema;
	}

	Json::Document Enum(const std::vector<std::string>& values)
	{
		BS_CORE_ASSERT(!values.empty(), "an enum with no values accepts nothing at all");
		Json::Document schema = Type("string");
		Json::Document allowed = Json::Document::array();
		for (const std::string& value : values)
			allowed.push_back(value);
		schema["enum"] = allowed;
		return schema;
	}

	Json::Document Array(size_t count, Json::Document item)
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "array";
		schema["items"] = std::move(item);
		schema["minItems"] = static_cast<std::int64_t>(count);
		schema["maxItems"] = static_cast<std::int64_t>(count);
		return schema;
	}

	Json::Document ArrayRange(size_t minimum, size_t maximum, Json::Document item)
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "array";
		schema["items"] = std::move(item);
		schema["minItems"] = static_cast<std::int64_t>(minimum);
		schema["maxItems"] = static_cast<std::int64_t>(maximum);
		return schema;
	}

	Json::Document List(Json::Document item)
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "array";
		schema["items"] = std::move(item);
		return schema;
	}

	Json::Document FreeFormObject()
	{
		// The properties of a `Fields` object come from the component's reflection
		// at run time, so the schema can only say what every one of them has in
		// common: it is an object, and its keys are checked against reflection.
		Json::Document schema = Type("object");
		schema["x-basalt-fields"] = true;
		return schema;
	}

	Json::Document AnyOf(std::vector<Json::Document> alternatives)
	{
		BS_CORE_ASSERT(!alternatives.empty(), "anyOf with no alternatives is always invalid");
		Json::Document schema = Json::Document::object();
		Json::Document list = Json::Document::array();
		for (Json::Document& alternative : alternatives)
			list.push_back(std::move(alternative));
		schema["anyOf"] = std::move(list);
		return schema;
	}

	Json::Document Nullable(Json::Document schema)
	{
		return AnyOf({
			std::move(schema), Json::Document({ { "type", "null" } }
             )
        });
	}
} // namespace Basalt::Editor::Schema

namespace Basalt::Editor
{
	namespace
	{
		// The `properties` object of a schema, in insertion order.
		Json::Document Properties(const std::vector<std::pair<std::string, Json::Document>>& properties)
		{
			Json::Document document = Json::Document::object();
			for (const auto& [name, schema] : properties)
				document[name] = schema;
			return document;
		}
	} // namespace

	ParamsSchemaBuilder& ParamsSchemaBuilder::Describe(std::string_view text)
	{
		m_Description = text;
		return *this;
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Add(std::string_view name, Json::Document schema, bool required)
	{
		for (auto& [existing, document] : m_Properties)
		{
			if (existing != name) continue;
			document = std::move(schema);
			if (required)
			{
				for (const std::string& listed : m_Required)
					if (listed == name) return *this;
				m_Required.emplace_back(name);
			}
			return *this;
		}
		m_Properties.emplace_back(std::string(name), std::move(schema));
		if (required) m_Required.emplace_back(name);
		return *this;
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::String(std::string_view name, bool required)
	{
		return Add(name, Schema::String(), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Enum(std::string_view name, const std::vector<std::string>& values, bool required)
	{
		return Add(name, Schema::Enum(values), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Integer(std::string_view name, std::int64_t minimum, std::int64_t maximum, bool required)
	{
		return Add(name, Schema::Integer(minimum, maximum), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Number(std::string_view name, double minimum, double maximum, bool required)
	{
		return Add(name, Schema::Number(minimum, maximum), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Boolean(std::string_view name, bool required)
	{
		return Add(name, Schema::Boolean(), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Entity(std::string_view name, bool required)
	{
		return Add(name, Schema::EntityRef(), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Asset(std::string_view name, bool required)
	{
		return Add(name, Schema::AssetRef(), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::AssetsPath(std::string_view name, bool required)
	{
		return Add(name, Schema::AssetsPath(), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Vector(std::string_view name, size_t count, bool required)
	{
		return Add(name, Schema::Vector(count), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::Object(std::string_view name, bool required)
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "object";
		return Add(name, std::move(schema), required);
	}

	ParamsSchemaBuilder& ParamsSchemaBuilder::FreeForm(std::string_view name, bool required)
	{
		return Add(name, Schema::FreeFormObject(), required);
	}

	Json::Document ParamsSchemaBuilder::Build() const
	{
		Json::Document schema = Json::Document::object();
		if (!m_Description.empty()) schema["description"] = m_Description;
		schema["type"] = "object";
		schema["properties"] = Properties(m_Properties);
		schema["required"] = m_Required;
		// Section 11.2.1: every params schema says no to unknown parameters, which
		// is what turns a typo into a `ValidationFailed` instead of a parameter that
		// is silently ignored.
		schema["additionalProperties"] = false;
		return schema;
	}

	ResultSchemaBuilder& ResultSchemaBuilder::Describe(std::string_view text)
	{
		m_Description = text;
		return *this;
	}

	ResultSchemaBuilder& ResultSchemaBuilder::Add(std::string_view name, Json::Document schema)
	{
		for (auto& [existing, document] : m_Properties)
		{
			if (existing != name) continue;
			document = std::move(schema);
			return *this;
		}
		m_Properties.emplace_back(std::string(name), std::move(schema));
		return *this;
	}

	ResultSchemaBuilder& ResultSchemaBuilder::String(std::string_view name)
	{
		return Add(name, Schema::String());
	}

	ResultSchemaBuilder& ResultSchemaBuilder::Integer(std::string_view name)
	{
		// Unbounded: a result schema says what a field is, not how far it may go,
		// and JSON has no way to write "unbounded" into minimum or maximum.
		Json::Document schema = Json::Document::object();
		schema["type"] = "integer";
		return Add(name, std::move(schema));
	}

	ResultSchemaBuilder& ResultSchemaBuilder::Number(std::string_view name)
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "number";
		return Add(name, std::move(schema));
	}

	ResultSchemaBuilder& ResultSchemaBuilder::Boolean(std::string_view name)
	{
		return Add(name, Schema::Boolean());
	}

	ResultSchemaBuilder& ResultSchemaBuilder::FreeForm(std::string_view name)
	{
		return Add(name, Schema::FreeFormObject());
	}

	Json::Document ResultSchemaBuilder::Build() const
	{
		Json::Document schema = Json::Document::object();
		if (!m_Description.empty()) schema["description"] = m_Description;
		schema["type"] = "object";
		schema["properties"] = Properties(m_Properties);
		return schema;
	}
} // namespace Basalt::Editor
