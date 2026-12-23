// The component clipboard of 10-Editor.md section 10.3.4, whose header context menu
// lists Reset, Copy Component and Paste Component Values.
//
// All three are the same operation underneath: build one JSON patch of a component's
// fields and write it through SetComponentFieldsCommand, so a reset, a paste and a
// typed value are one undo step each and go through the validation and clamping of
// 03-CoreSystems.md section 3.10.3.

#pragma once

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>
#include <string_view>

namespace Basalt::Editor
{
	// Every writable field of a component as one JSON patch: the values it holds now,
	// or -- when `component` is null -- the values its declaration defaults to, which
	// is what Reset writes.
	//
	// Read-only fields are left out because an editor patch that named one is refused
	// whole, and a Custom field holds no FieldValue for Get or GetDefault to read, so
	// neither a reset nor a copy can speak for it.
	[[nodiscard]] Basalt::Json::Document WritableFieldPatch(const ComponentDescriptor& descriptor, const void* component);

	// One component's values, for as long as the process lives: pasting onto a
	// different component type is not offered (section 10.3.4 qualifies the menu item
	// with "only when the clipboard holds the same component type").
	class ComponentClipboard
	{
	public:
		static void Copy(const ComponentDescriptor& descriptor, const void* component);
		static void Clear();

		[[nodiscard]] static bool Holds(std::string_view componentName);

		// The copied values, or an empty patch when nothing was copied.
		[[nodiscard]] static const Basalt::Json::Document& Patch();

	private:
		static std::string s_ComponentName;
		static Basalt::Json::Document s_Fields;
	};
} // namespace Basalt::Editor
