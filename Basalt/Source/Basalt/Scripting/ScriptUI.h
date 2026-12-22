// The `UI` module, docs/design/09-Scripting.md section 9.6.16.
//
// Five immediate-mode screen draws over the finished frame
// (06-Renderer.md section 6.13). Every position and size is in **logical
// pixels** -- framebuffer pixels divided by the window content scale, so the
// same number lands on the same piece of the window on a 1x and a 2x display
// alike -- measured from the top-left of the game view with +X right and +Y
// down.
//
// A call is drawn in the frame it was made in, on top of the screen-space
// `TextComponent`s and in call order. The overlay it draws on belongs to a view
// layer, so the layer that creates a SceneRenderer registers it with the
// Renderer facade (the same arrangement the `Debug` module uses) and every
// draw call is then a no-op when no layer has registered one. `UI.MeasureText`
// is the exception: it is a question about the font, answered from the layout
// of 06-Renderer.md section 6.13.2 whether or not anything is on screen.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

struct lua_State;

namespace Basalt::Scripting
{
	class ScriptEngine;

	// Describes section 9.6.16's five functions for the reference and the LuaLS
	// stubs (section 9.5.1).
	void DescribeScriptUI(ScriptApiRegistry& registry);

	// Installs the `UI` global on `state`, counting every call against
	// `registry`. The asset manager behind an `Asset` or a path is found through
	// `engine` on every call, like `Assets` and `Physics` do. A null `registry`
	// installs the same callables uncounted.
	void BindScriptUI(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine);
} // namespace Basalt::Scripting
