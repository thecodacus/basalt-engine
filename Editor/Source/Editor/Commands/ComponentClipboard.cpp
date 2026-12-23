// The component clipboard of 10-Editor.md section 10.3.4. See the header.

#include "ComponentClipboard.h"

#include "Basalt/Core/Log.h"

namespace Basalt::Editor
{
	std::string ComponentClipboard::s_ComponentName;
	Basalt::Json::Document ComponentClipboard::s_Fields = Basalt::Json::Document::object();

	Basalt::Json::Document WritableFieldPatch(const ComponentDescriptor& descriptor, const void* component)
	{
		Basalt::Json::Document patch = Basalt::Json::Document::object();
		for (const FieldDescriptor& field : descriptor.Fields)
		{
			if ((field.Flags & FieldFlags::ReadOnly) == FieldFlags::ReadOnly) continue;
			if (field.Type == FieldType::Custom) continue;

			if (component == nullptr)
			{
				// A field with no declared default has nothing to reset to; the
				// descriptor's static instance is where the default lives.
				if (field.DefaultValue == nullptr) continue;
				patch[field.Name] = ComponentRegistry::EncodeField(field, field.GetDefault());
			}
			else
			{
				patch[field.Name] = ComponentRegistry::EncodeField(field, field.Get(component));
			}
		}
		return patch;
	}

	void ComponentClipboard::Copy(const ComponentDescriptor& descriptor, const void* component)
	{
		s_ComponentName = descriptor.Name;
		s_Fields = WritableFieldPatch(descriptor, component);
	}

	void ComponentClipboard::Clear()
	{
		s_ComponentName.clear();
		s_Fields = Basalt::Json::Document::object();
	}

	bool ComponentClipboard::Holds(std::string_view componentName)
	{
		return !s_ComponentName.empty() && s_ComponentName == componentName;
	}

	const Basalt::Json::Document& ComponentClipboard::Patch()
	{
		return s_Fields;
	}
} // namespace Basalt::Editor
