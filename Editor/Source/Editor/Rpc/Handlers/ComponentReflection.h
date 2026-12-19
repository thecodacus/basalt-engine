#pragma once

// The reflection bridge the `component` namespace needs, section 11.4.6 of
// 11-AgentControl.md.
//
// `component.types`, `component.schema` and the `Fields` object of
// `component.add`/`component.set` all describe the same thing -- a registered
// component's reflected fields -- in three shapes: a listing, a JSON Schema and a
// set of values. They are built here from the descriptors so that the listing, the
// schema and what the validator accepts cannot disagree.

#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Serialization/JsonUtils.h"

namespace Basalt::Editor
{
	// The name §11.4.6 reports for a reflected field type: "Int" for an int32_t
	// member, "Asset" for an asset handle, and so on.
	[[nodiscard]] std::string ComponentFieldTypeName(FieldType type);

	// The JSON Schema of one component's `Fields` object: every serialized field as
	// a property, `additionalProperties: false`, and `required` empty, because a
	// patch names what it changes and nothing else. Read-only fields are properties
	// too -- an agent may read them -- and carry `"readOnly": true` through the
	// marker, which the validator does not enforce and `component.set` does.
	[[nodiscard]] Json::Document BuildComponentSchema(const ComponentDescriptor& descriptor);

	// The `component.types` result: every component the engine has registered, with
	// its fields in declaration order.
	[[nodiscard]] Json::Document BuildComponentTypes();

} // namespace Basalt::Editor
