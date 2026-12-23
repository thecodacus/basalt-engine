// The section 10.3.3 clipboard: Copy writes the selected entities and their
// subtrees to the system clipboard inside a versioned envelope, and Paste
// reads it back and creates the entities with fresh IDs.
//
// It lives outside `HierarchyPanel` because two callers need it -- the
// hierarchy's row menu and the Edit menu of section 10.3 -- and neither owns
// the other. The unit is ImGui-free: it answers a string and consumes one, so
// the caller decides where the clipboard is and a test can drive it without a
// window (13-Testing.md section 13.3.3).

#pragma once

#include "../EditorContext.h"
#include "../Selection.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>
#include <string_view>

namespace Basalt
{
	class Scene;
}

namespace Basalt::Editor::EntityClipboard
{
	// The envelope's `Format` and `Version`. A clipboard whose version this build
	// does not know is refused rather than pasted, so a file written by a newer
	// editor never lands in a scene as half-understood data.
	inline constexpr const char* Format = "EntityClipboard";
	inline constexpr int Version = 1;

	// The envelope holding the selection's subtrees, each in the entity-JSON shape
	// `SceneSerializer` writes. An empty selection writes an empty `Entities`
	// array, which `ReadText` refuses -- pasting nothing is not a paste.
	[[nodiscard]] std::string BuildText(Scene& scene, const Selection& selection);

	// The `Entities` array of a clipboard, or nothing when `text` is empty, is not
	// JSON, is not this format, carries an unknown version or holds no entities.
	// Anything else -- a URL, a UUID copied out of the inspector -- is ignored
	// rather than pasted as scene data, and the reason is logged as `Warn`.
	[[nodiscard]] Json::Document ReadText(std::string_view text);

	// Creates the entities of a clipboard as roots, or as children of `parent` when
	// it is a valid UUID. Every ID is fresh and the internal references are
	// rewritten the way a duplicated subtree is (05-ECS-Scene.md section 5.4.2
	// step 4), so a paste never collides with what is already in the scene. One
	// composite command, so the whole paste is a single undo step (section 10.3.3).
	[[nodiscard]] Result<uint64_t> Paste(EditorContext& context, const Json::Document& entities, const UUID& parent);
} // namespace Basalt::Editor::EntityClipboard
