// The Name validation rules, docs/design/05-ECS-Scene.md section 5.2.2.

#pragma once

#include <string>
#include <string_view>

namespace Basalt
{
	// Applies the Name rules of section 5.2.2: leading and trailing whitespace
	// is trimmed, '/' is replaced with '_' (paths use '/'), the result is
	// truncated to 256 bytes at a code-point boundary, and an empty result
	// falls back to "Entity". The '/' replacement and the truncation each
	// log one Warn (tag "Scene", section 5.2.2); the other rules do not.
	std::string SanitizeName(std::string_view name);
}
