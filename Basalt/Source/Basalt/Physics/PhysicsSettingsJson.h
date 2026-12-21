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

namespace Basalt
{
	// Reads one `Settings.Physics` object into `out`, leaving `out` at its
	// defaults for every key the object omits. Fails only when the document is
	// not an object at all: an invalid layer name or a collision entry naming a
	// layer that does not exist is an `Error` and the entry is ignored
	// (section 7.9's error handling).
	[[nodiscard]] Result<void> ReadPhysicsSettings(const Json::Document& document, PhysicsSettings& out);
} // namespace Basalt
