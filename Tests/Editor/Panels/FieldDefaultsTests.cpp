// The default an axis label resets to, docs/design/10-Editor.md section 10.3.4
// ("clicking an axis label resets it to the field's default").
//
// It has to come from the component's declaration rather than from the origin: a
// transform's scale defaults to one, a box collider's half extents to half a metre,
// and a field that is not a vector has no per-axis default at all.

#include "Editor/Panels/FieldDefaults.h"

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"

#include <doctest.h>

using Basalt::ComponentDescriptor;
using Basalt::FieldDescriptor;
using Basalt::Editor::AxisDefaultOf;

namespace
{
	void InitializeRegistry()
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;
	}

	const ComponentDescriptor& Describe(const char* name)
	{
		InitializeRegistry();
		const ComponentDescriptor* found = Basalt::ComponentRegistry::FindByName(name);
		REQUIRE_MESSAGE(found != nullptr, "the registry has no component named that");
		return *found;
	}

	std::optional<float> AxisOf(const ComponentDescriptor& descriptor, const char* component, const char* field, int axis)
	{
		const FieldDescriptor* found = descriptor.FindField(field);
		REQUIRE_MESSAGE(found != nullptr, "the component has no field named that");
		return AxisDefaultOf(*found, axis);
	}
} // namespace

TEST_SUITE_BEGIN("Editor");
TEST_CASE("Editor: an axis resets to the default its component declares")
{
	// A translation defaults to the origin, so all three axes reset to zero.
	const ComponentDescriptor& transform = Describe("Transform");
	CHECK(AxisOf(transform, "Transform", "Translation", 0).value_or(-1.0f) == doctest::Approx(0.0f));
	CHECK(AxisOf(transform, "Transform", "Translation", 2).value_or(-1.0f) == doctest::Approx(0.0f));

	// A scale does not: every axis of it goes back to one, which is the whole reason the
	// default is read out of the descriptor instead of assumed.
	CHECK(AxisOf(transform, "Transform", "Scale", 0).value_or(-1.0f) == doctest::Approx(1.0f));
	CHECK(AxisOf(transform, "Transform", "Scale", 1).value_or(-1.0f) == doctest::Approx(1.0f));
	CHECK(AxisOf(transform, "Transform", "Scale", 2).value_or(-1.0f) == doctest::Approx(1.0f));

	// Half extents are declared at half a metre, and an axis past the vector's end has
	// no default at all -- the caller leaves the label unclickable rather than resetting
	// it to a guess.
	const ComponentDescriptor& collider = Describe("BoxCollider");
	CHECK(AxisOf(collider, "BoxCollider", "HalfExtents", 1).value_or(-1.0f) == doctest::Approx(0.5f));
	CHECK_FALSE(AxisOf(collider, "BoxCollider", "HalfExtents", 3).has_value());

	// A field that is not a vector has no per-axis default.
	CHECK_FALSE(AxisOf(transform, "Transform", "Translation", -1).has_value());
	const FieldDescriptor& rotation = *Describe("Transform").FindField("Rotation");
	CHECK_FALSE(AxisDefaultOf(rotation, 0).has_value());
}
TEST_SUITE_END;
