// The `Math` and `Random` modules, docs/design/09-Scripting.md sections 9.6.3
// and 9.6.4.
//
// Both are pure numbers: neither reaches the scene, and both exist so that a
// script's arithmetic is spelled the same way as the engine's. They are separate
// globals because the reference lists them separately, and one file because the
// two share every argument check -- a missing number is the same mistake in
// `Math.Lerp` and in `Random.Range`.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <cstdint>

struct lua_State;

namespace Basalt::Scripting
{
	// Describes `Math`, so that the reference carries it without a session
	// (section 9.5.1).
	void DescribeScriptMath(ScriptApiRegistry& registry);

	// Installs the `Math` global on `state`, counting every call against
	// `registry`. A null `registry` installs the same callables uncounted.
	void BindScriptMath(lua_State* state, const ScriptApiRegistry* registry);

	// Describes `Random`, so that the reference carries it without a session.
	void DescribeScriptRandom(ScriptApiRegistry& registry);

	// Installs the `Random` global on `state` and re-points `math.random` and
	// `math.randomseed` at the same generator, counting every call against
	// `registry`.
	//
	// `deterministic` seeds the generator from `seed` instead of the clock, which
	// is what `Settings.Test.Seed` and a replay are for (section 9.9): a test run
	// that picks a different spawn point every time is a test that cannot fail
	// reproducibly.
	void BindScriptRandom(lua_State* state, const ScriptApiRegistry* registry, bool deterministic, std::uint64_t seed);
} // namespace Basalt::Scripting
