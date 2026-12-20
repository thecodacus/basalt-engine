// The script property schema and its values, docs/design/09-Scripting.md sections
// 9.2.2 and 9.2.3 with 05-ECS-Scene.md section 5.2.6.
//
// Two halves that meet at a value. `ParseScriptSchema` reads a script's class table
// and validates its `Properties` the way section 9.2.2 requires. The rest takes a
// schema and answers what a property's value is: its implicit default, whether an
// override is a value of its type, and the set of values an instance is created
// with.
//
// Both halves are in the engine rather than in the importer because section 9.2.3
// converts values "when an instance is created", which is runtime work, and because
// 13-Testing.md section 13.3.2 places `Scripting: property schema` in `BasaltTests`,
// which links the engine and not the editor. The importer keeps the asset-pipeline
// half of section 4.4.8 -- the source text, the chunk name, the blob -- and calls in
// here for the schema.
//
// A reference property (`Entity` and the eight asset types) is checked here for the
// shape section 9.2.2 gives its JSON: a 16-byte hex string or null. Whether the UUID
// names an entity in the scene, or the handle an asset of that type, is section
// 9.3.5's question and belongs to whoever creates the instance.

#pragma once

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// Section 9.2.3: the type names are exactly the enumerator names. Empty for a
	// value the enumerator does not have.
	[[nodiscard]] std::string_view ToName(ScriptPropertyType type);

	// Section 9.2.2's implicit default for a type that declared no `Default`, in the
	// JSON form of the same section. `enumValues` is an Enum's `Values`; ignored for
	// every other type.
	[[nodiscard]] Json::Document ImplicitPropertyDefault(ScriptPropertyType type, const std::vector<std::string>& enumValues);

	// The nine types of section 9.2.2 that take no `Default` and hold nothing until an
	// entity, an RPC call or a scene file gives them one.
	[[nodiscard]] bool IsReferencePropertyType(ScriptPropertyType type);

	// Whether `value` is a value of `property`'s type. The rules are section 9.2.2's
	// table, whose last column covers a `Default` and an override alike: an
	// integer-valued number for `Int`, a finite number for `Float`, an array of finite
	// components for the vectors, a non-negative one for `Color`, a member of `Values`
	// for `Enum`, a 16-byte hex string or null for a reference.
	//
	// Clamping is not part of this: a number outside `[Min, Max]` is still a number of
	// the right type, and section 9.2.2 clamps it rather than rejecting it.
	[[nodiscard]] bool IsPropertyDefaultValue(const ScriptPropertyDesc& property, const Json::Document& value);

	// Section 9.2.2's bound and normalisation rules applied to a value that passed
	// `IsPropertyDefaultValue`: `Int` and `Float` clamped to `[Min, Max]`, a `Quat`
	// normalised. Returns the value to use; a type this does not touch comes back
	// unchanged.
	[[nodiscard]] Json::Document NormalizePropertyValue(const ScriptPropertyDesc& property, Json::Document value);

	// One script's schema, by name. Section 9.2.2 lists properties sorted by name
	// everywhere they are shown -- the inspector, the generated docs and
	// `component.get` -- so the order is fixed here rather than at each caller.
	class ScriptPropertySchema
	{
	public:
		ScriptPropertySchema() = default;

		// Sorts `properties` by name. Duplicates cannot occur: section 9.2.2 makes a
		// repeated name a schema error, and `ParseScriptSchema` reports it.
		explicit ScriptPropertySchema(std::vector<ScriptPropertyDesc> properties);

		// A copy and a move alike rebuild the index, which names elements of this
		// object's own vector rather than another's.
		ScriptPropertySchema(const ScriptPropertySchema& other);
		ScriptPropertySchema& operator=(const ScriptPropertySchema& other);
		ScriptPropertySchema(ScriptPropertySchema&& other) noexcept;
		ScriptPropertySchema& operator=(ScriptPropertySchema&& other) noexcept;

		[[nodiscard]] const std::vector<ScriptPropertyDesc>& GetProperties() const { return m_Properties; }

		// nullptr for a name the script does not declare.
		[[nodiscard]] const ScriptPropertyDesc* Find(std::string_view name) const;

	private:
		void Reindex();

		std::vector<ScriptPropertyDesc> m_Properties;
		std::map<std::string, const ScriptPropertyDesc*> m_ByName;
	};

	// One script's parsed schema: the properties, the errors that make the asset
	// errored, and the warnings section 9.2.2 reports without failing.
	struct ScriptSchemaResult
	{
		std::vector<ScriptPropertyDesc> Properties; // sorted by name
		std::vector<ScriptError> Errors;            // empty means the schema is valid
		std::vector<std::string> Warnings;
	};

	// Runs `source` in a scratch state and reads the returned class table's
	// `Properties` (section 4.4.8 step 5). A chunk with a syntax error, one that
	// errors at runtime, or one that does not return a table is a single error in the
	// result and an empty schema.
	[[nodiscard]] ScriptSchemaResult ParseScriptSchema(std::string_view source, std::string_view chunkName);

	// Assigns one override to a component's `Properties` (05-ECS-Scene.md section
	// 5.2.6, and 11-AgentControl.md section 11.4's `component.set`, where a null
	// value removes an override).
	//
	// A name the script does not declare, or a value that is not a value of its type,
	// fails with `ValidationFailed` and changes nothing: `Properties` holds only
	// overrides that the schema accepts, so every reader afterwards can treat an entry
	// as a value of the declared type.
	Result<void> AssignScriptProperty(std::map<std::string, Json::Document>& properties, const ScriptPropertySchema& schema,
		std::string_view name, const Json::Document& value);

	// The values an instance is created with (section 9.2.3): one entry per declared
	// property, in name order, each clamped and normalised. An override of the wrong
	// type is replaced by its default and reported through `onInvalid` with the message
	// section 9.2.2 gives the console; the scene file is already on disk, so a bad
	// value is worked around here rather than refused.
	//
	// An override whose name the schema does not declare is left out: section 5.2.6
	// keeps unknown entries until the scene is saved and drops them then.
	std::map<std::string, Json::Document> ResolveScriptProperties(const ScriptPropertySchema& schema,
		const std::map<std::string, Json::Document>& overrides, const std::function<void(const std::string&)>& onInvalid = {});
} // namespace Basalt
