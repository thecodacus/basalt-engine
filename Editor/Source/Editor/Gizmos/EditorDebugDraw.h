// The editor's debug visualisation, docs/design/06-Renderer.md section 6.12.4.
//
// `Collect` walks the edit scene once per frame and draws its collider wireframes,
// light ranges, directional-light arrows, selected camera frustums and audio ranges
// through the frame's `DebugRenderer`, in the linear colours the section's table
// gives. It is the editor's only caller of the debug renderer's `Draw*` operations:
// a game script draws through the Lua `Debug` module instead, and the runtime
// registers no editor code.
//
// Main thread only, and only from the edit scene -- the debug renderer holds world
// positions, and the play scene is a copy the editor does not draw gizmos into.

#pragma once

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Renderer/DebugRenderer.h"

#include <glm/glm.hpp>

namespace Basalt
{
	class Scene;
}

namespace Basalt::Editor
{
	class Selection;
}

namespace Basalt::Editor
{
	// What `Collect` draws, each a row of 06-Renderer.md section 6.12.4's table. The
	// collider wireframes are the M12.8 deliverable; the rest complete the section.
	struct EditorDebugDrawOptions
	{
		// Section 10.3's "Show Colliders": true draws every collider whether it is
		// selected or not. False draws only the selected entities' colliders.
		bool ShowAllColliders = false;
		bool ShowLights = true;
		bool ShowCameras = true;
		bool ShowAudio = true;
		// The viewport's aspect, for a selected camera's frustum. The caller fills it
		// from the frame's render camera; 16:9 is the fallback when it has none.
		float AspectRatio = 16.0F / 9.0F;
		// The asset manager the MeshCollider wireframes read their mesh through. Null
		// means no MeshCollider can be drawn, the shape it would draw is unknown.
		AssetManagerBase* Assets = nullptr;
	};

	// Section 6.12.4's linear colours, so the palette lives in one place and a test can
	// assert against it.
	namespace EditorDebugColours
	{
		// Collider wireframes by the body's kind (07-Physics.md section 7.8).
		inline constexpr glm::vec4 Static{ 0.0F, 1.0F, 0.0F, 1.0F };
		inline constexpr glm::vec4 Dynamic{ 0.2F, 0.4F, 1.0F, 1.0F };
		inline constexpr glm::vec4 Kinematic{ 1.0F, 0.5F, 0.0F, 1.0F };
		inline constexpr glm::vec4 Trigger{ 1.0F, 1.0F, 0.0F, 1.0F };
		inline constexpr glm::vec4 Character{ 0.0F, 1.0F, 1.0F, 1.0F };
		// Audio range: the near and far spheres.
		inline constexpr glm::vec4 AudioNear{ 0.3F, 0.8F, 1.0F, 1.0F };
		inline constexpr glm::vec4 AudioFar{ 0.3F, 0.5F, 0.7F, 1.0F };
		// A selected camera's frustum.
		inline constexpr glm::vec4 Camera{ 1.0F, 1.0F, 1.0F, 1.0F };
	} // namespace EditorDebugColours

	class EditorDebugDraw
	{
	public:
		// Draws this frame's gizmos into `debug`. The caller clears `debug` first: the
		// editor's gizmos are rebuilt every frame, so a stale primitive from last frame
		// would otherwise accumulate. `selection` decides which colliders and cameras
		// the options draw when "Show all" is off.
		static void Collect(Scene& scene, DebugRenderer& debug, const Selection& selection, const EditorDebugDrawOptions& options);
	};
} // namespace Basalt::Editor
