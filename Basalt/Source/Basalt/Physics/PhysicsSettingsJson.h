// The project's `Settings.Physics` object, 07-Physics.md section 7.9.
//
// The `.bsproj` format belongs to the editor (10-Editor.md section 10.2) and
// the engine must not include it, so the physics folder reads the settings
// object itself: a caller hands it the `Physics` sub-document it found and gets
// back clamped `PhysicsSettings`. Unknown keys are a warning rather than an
// error, because a project written by a newer build keeps opening.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "PhysicsSystem.h"

#include <array>
#include <cstdint>
#include <vector>

namespace Basalt
{
	// Reads one `Settings.Physics` object into `out`, leaving `out` at its
	// defaults for every key the object omits. Fails only when the document is
	// not an object at all: an invalid layer name or a collision entry naming a
	// layer that does not exist is an `Error` and the entry is ignored
	// (section 7.9's error handling).
	[[nodiscard]] Result<void> ReadPhysicsSettings(const Json::Document& document, PhysicsSettings& out);

	// The `Collisions` object alone, read against `layers`: the matrix a project's
	// or a game manifest's physics section asks for. Section 7.9's rules are the
	// same for both -- a layer missing from the object collides with everything,
	// an entry naming a layer that does not exist is an error and is ignored, and
	// the matrix is symmetric afterwards -- so the project reader and the runtime
	// share this one implementation rather than each keeping half of it.
	//
	// A `collisions` that is not an object yields the all-colliding matrix of
	// section 7.2.2.
	[[nodiscard]] std::array<uint16_t, 16> BuildCollisionMask(const Json::Document& collisions, const std::vector<std::string>& layers);
} // namespace Basalt
