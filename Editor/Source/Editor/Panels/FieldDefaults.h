// One axis of a reflected field's default, docs/design/10-Editor.md section 10.3.4
// ("clicking an axis label resets it to the field's default").
//
// The default is read out of the descriptor's static default instance rather than
// assumed to be zero: a transform's scale defaults to one and a box collider's half
// extents to half a metre, so an axis has to go back to what the component was
// declared with, not to the origin.
#pragma once

#include "Basalt/Reflection/FieldDescriptor.h"

#include <glm/glm.hpp>

#include <optional>
#include <variant>

namespace Basalt::Editor
{
	// The default of `axis` in a vector field, or nothing when the field is not a
	// vector or the axis is outside it -- which is the caller's signal to leave the
	// label unclickable rather than to reset it to a guess.
	[[nodiscard]] inline std::optional<float> AxisDefaultOf(const FieldDescriptor& field, int axis)
	{
		if (axis < 0 || axis > 3) return std::nullopt;

		const FieldValue value = field.GetDefault();

		// A field that is not a vector has no per-axis default at all, and an axis at or
		// past the vector's end has none either: widening a vec3 into a vec4 would answer
		// a fourth axis with a zero the component never declared.
		const bool isVector = std::holds_alternative<glm::vec2>(value) || std::holds_alternative<glm::vec3>(value) ||
			std::holds_alternative<glm::vec4>(value);
		if (!isVector) return std::nullopt;
		const int arity = std::holds_alternative<glm::vec2>(value) ? 2 : (std::holds_alternative<glm::vec3>(value) ? 3 : 4);
		if (axis >= arity) return std::nullopt;

		glm::vec4 components(0.0f);
		std::visit(
			[&components](auto& held)
			{
				using Held = std::remove_cvref_t<decltype(held)>;
				if constexpr (std::is_same_v<Held, glm::vec2>)
				{
					components = glm::vec4(held.x, held.y, 0.0f, 0.0f);
				}
				else if constexpr (std::is_same_v<Held, glm::vec3>)
				{
					components = glm::vec4(held.x, held.y, held.z, 0.0f);
				}
				else if constexpr (std::is_same_v<Held, glm::vec4>)
				{
					components = held;
				}
			},
			value);

		return components[axis];
	}
} // namespace Basalt::Editor
