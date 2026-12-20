#pragma once

// The reflection bridge the `component` namespace needs, section 11.4.6 of
// 11-AgentControl.md.
//
// `component.types`, `component.schema` and the `Fields` object of
// `component.add`/`component.set` all describe the same thing -- a registered
// component's reflected fields -- in three shapes: a listing, a JSON Schema and a
// set of values. They are built here from the descriptors so that the listing, the
// schema and what the validator accepts cannot disagree.

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <optional>
#include <string>
#include <string_view>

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

	// Section 11.3.3's last paragraph: the same four forms an `Asset` parameter takes
	// are accepted for an asset-typed field of a `Fields` object -- a 16-hex-digit
	// handle, an assets-relative path, an `engine://` path or a `"<source>#<key>"`
	// sub-asset. The registry decodes those fields as UUIDs, so the references are
	// resolved here, where the metadata registry can be reached, and the patch carries
	// handles by the time it gets there. A reference that names nothing is the error
	// to answer the caller with; one that names an asset of the wrong kind for the
	// field is `ValidationFailed`, exactly as the inspector refuses it.
	//
	// `component` names the component in the message. `fields` is rewritten in place, so
	// a patch of a hundred fields is copied once rather than twice. Anything a field is
	// not -- a number, an object, an array where a list belongs -- is left for the
	// registry to refuse, so this only ever rewrites strings. An empty optional is
	// success; the error is what to answer the caller with, which is how
	// `ResolveEntityRef` and `ResolveTarget` answer too (11.3.2's note).
	[[nodiscard]] std::optional<Error> ResolveAssetRefsInFields(
		AssetManagerBase& assets, const ComponentDescriptor& descriptor, Json::Document& fields, std::string_view component);

} // namespace Basalt::Editor
