#pragma once

// EntityRef resolution, section 11.3.2.
//
// Every command that takes an entity takes an EntityRef: a UUID string, or an
// object naming it by `ID`, by its `Path` from a root, or by `Name`. The rules
// are the same wherever an EntityRef appears -- zero matches is `NotFound`, more
// than one is `Ambiguous` carrying `data.Candidates` -- so they are written here
// once rather than in the file of every command that accepts one.

#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "Editor/Rpc/RpcError.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// The entity's path: its own name, prefixed by each ancestor's and joined with
	// "/". Names cannot contain "/" (section 5.2 replaces it with "_"), so a path
	// needs no escaping. The result is empty for an invalid entity.
	[[nodiscard]] std::string EntityPathOf(Entity entity);

	// One resolved EntityRef. `Error` is set when `Entity` is not: `NotFound` for
	// nothing matching, `ValidationFailed` for a reference that is not shaped like an
	// EntityRef, and `Ambiguous` -- with `data.Candidates` -- for more than one.
	//
	// The failure is an RpcErrorObject rather than an engine Error because Ambiguous
	// exists only on the wire and because it has data to carry (03 section 3.1.3
	// keeps the engine's Error to a code and a message).
	// `Resolved` rather than `Entity`: inside namespace Basalt::Editor a member named
	// after the type it has changes the meaning of that name for everything declared
	// after it in this scope, which GCC rejects.
	struct EntityRefResult
	{
		Entity Resolved;
		RpcErrorObject Error;

		[[nodiscard]] bool Ok() const { return Resolved.IsValid(); }
	};

	[[nodiscard]] EntityRefResult ResolveEntityRef(Scene& scene, const Json::Document& ref);

	// The UUIDs of `entities`, in order, for a result document (section 11.3.2:
	// "every result that returns an entity returns its ID").
	[[nodiscard]] Json::Document ToUuidList(std::span<const Entity> entities);
} // namespace Basalt::Editor
