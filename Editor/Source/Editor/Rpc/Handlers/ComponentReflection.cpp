// The reflection bridge of section 11.4.6, Editor/Source/Editor/Rpc/Handlers/ComponentReflection.h.

#include "ComponentReflection.h"

#include "../SchemaBuilder.h"
#include "AssetRef.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Scene/Scene.h"

#include <map>

namespace Basalt::Editor
{
	std::string ComponentFieldTypeName(const FieldType type)
	{
		switch (type)
		{
			case FieldType::Bool:
				return "Bool";
			case FieldType::Int32:
				return "Int";
			case FieldType::UInt32:
				return "UInt";
			case FieldType::Float:
				return "Float";
			case FieldType::Vec2:
				return "Vec2";
			case FieldType::Vec3:
				return "Vec3";
			case FieldType::Vec4:
				return "Vec4";
			case FieldType::Quat:
				return "Quat";
			case FieldType::Color3:
				return "Color3";
			case FieldType::Color4:
				return "Color4";
			case FieldType::BVec3:
				// RigidBody.LockTranslation and friends: three independent flags in one
				// member. Section 11.4.6's list did not name it before M10.4.
				return "BVec3";
			case FieldType::String:
				return "String";
			case FieldType::Enum:
				return "Enum";
			case FieldType::EntityRef:
				return "Entity";
			case FieldType::UUIDList:
				return "UUIDList";
			case FieldType::AssetRef:
				return "Asset";
			case FieldType::AssetRefList:
				return "AssetList";
			case FieldType::Custom:
				// A field with its own serialiser has no JSON type a schema could
				// promise; an object is all that is true of it.
				return "Object";
		}
		BS_CORE_ASSERT(false, "unhandled FieldType");
		return "Object";
	}

	namespace
	{
		// The two JSON types the dialect of section 11.3.1 has that SchemaBuilder does
		// not spell: a bare number and a bare integer, with no range of its own.
		Json::Document JsonType(const char* type)
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = type;
			return schema;
		}

		// The defaults of every registered component, read from one real instance of
		// each. The registry hands out member addresses into a default-constructed
		// component but no instance to read them from, and a second opinion about what
		// a default is would be a default that can be wrong.
		struct DefaultCache
		{
			Scene Scratch;
			std::map<std::string, Json::Document> Values;
		};

		DefaultCache& AllDefaults()
		{
			// Built on first use rather than at start-up: a Scene is not something to
			// construct before main, and only `component.types` needs it.
			static DefaultCache s_Defaults;
			return s_Defaults;
		}

		const Json::Document& DefaultsOf(const ComponentDescriptor& descriptor)
		{
			DefaultCache& cache = AllDefaults();
			const auto found = cache.Values.find(descriptor.Name);
			if (found != cache.Values.end()) return found->second;

			Json::Document values = Json::Document::object();
			if (Entity entity = cache.Scratch.CreateEntity(descriptor.Name); entity.IsValid())
			{
				// The components every entity has are already on the scratch entity, and
				// adding one of them again is an error, so those are read where they are
				// and the rest are added.
				void* storage = nullptr;
				if (descriptor.Has != nullptr && descriptor.Has(entity))
				{
					storage = descriptor.TryGet(entity);
				}
				else if (descriptor.Add != nullptr)
				{
					storage = descriptor.Add(entity);
				}
				if (storage != nullptr)
				{
					// Every Serialize field, at the value it starts at.
					values = ComponentRegistry::Serialize(descriptor, storage, false);
				}
			}
			return cache.Values.emplace(descriptor.Name, std::move(values)).first->second;
		}

		// The schema of one field: the field's JSON type plus the ranges and
		// enumerators its reflection metadata carries.
		Json::Document FieldSchema(const FieldDescriptor& field)
		{
			Json::Document schema;
			switch (field.Type)
			{
				case FieldType::Bool:
					schema = Schema::Boolean();
					break;
				case FieldType::Int32:
				case FieldType::UInt32:
					schema = JsonType("integer");
					break;
				case FieldType::Float:
					schema = JsonType("number");
					break;
				case FieldType::String:
					schema = Schema::String();
					break;
				case FieldType::Enum:
				{
					std::vector<std::string> values;
					values.reserve(field.Meta.EnumNames.size());
					for (const std::string_view name : field.Meta.EnumNames)
						values.emplace_back(name);
					schema = Schema::Enum(values);
					break;
				}
				case FieldType::Vec2:
					schema = Schema::Vector(2);
					break;
				case FieldType::Vec3:
					schema = Schema::Vector(3);
					break;
				case FieldType::Vec4:
					schema = Schema::Vector(4);
					break;
				case FieldType::Quat:
					schema = Schema::Quaternion();
					break;
				case FieldType::Color3:
				case FieldType::Color4:
					schema = Schema::Color();
					break;
				case FieldType::BVec3:
					// Three independent flags, so three booleans rather than numbers.
					schema = Schema::Array(3, Schema::Boolean());
					break;
				case FieldType::EntityRef:
					schema = Schema::EntityRef();
					break;
				case FieldType::UUIDList:
					schema = Schema::List(Schema::Uuid());
					break;
				case FieldType::AssetRef:
					schema = Schema::AssetRef();
					break;
				case FieldType::AssetRefList:
					schema = Schema::List(Schema::AssetRef());
					break;
				case FieldType::Custom:
					schema = Schema::FreeFormObject();
					break;
			}

			// `readOnly` is not in the dialect of section 11.3.1, so it travels as a
			// marker: a rule the validator ignores would be a rule nobody enforces, and
			// `component.set` refuses a read-only field whatever the schema says.
			if ((field.Flags & FieldFlags::ReadOnly) != FieldFlags::None) schema["x-basalt-readonly"] = true;

			if (field.Meta.Min.has_value()) schema["minimum"] = *field.Meta.Min;
			if (field.Meta.Max.has_value()) schema["maximum"] = *field.Meta.Max;
			if (!field.Meta.Tooltip.empty()) schema["description"] = field.Meta.Tooltip;
			return schema;
		}

		// Section 11.4.6: only the fields a component stores are its fields; the ones
		// the engine recomputes are not something a caller can name.
		bool IsListed(const FieldDescriptor& field)
		{
			return (field.Flags & FieldFlags::Serialize) != FieldFlags::None;
		}
	} // namespace

	Json::Document BuildComponentSchema(const ComponentDescriptor& descriptor)
	{
		Json::Document schema = Json::Document::object();
		schema["type"] = "object";
		schema["additionalProperties"] = false;

		Json::Document properties = Json::Document::object();
		for (const FieldDescriptor& field : descriptor.Fields)
		{
			if (!IsListed(field)) continue;
			properties[field.Name] = FieldSchema(field);
		}
		schema["properties"] = std::move(properties);
		// Nothing is required: a patch names what it changes, and a field the caller
		// did not name keeps the value it has.
		schema["required"] = Json::Document::array();
		return schema;
	}

	Json::Document BuildComponentTypes()
	{
		Json::Document components = Json::Document::array();
		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			// The components only the engine writes are not things a caller adds, and
			// listing them would invite a request the registry refuses.
			const bool internal = (descriptor.Flags & (ComponentFlags::Internal | ComponentFlags::RuntimeOnly)) != ComponentFlags::None;
			if (internal) continue;

			Json::Document entry = Json::Document::object();
			entry["Name"] = descriptor.Name;
			// Section 5.1.1: the components every entity has, and the ones only the
			// engine writes, cannot be removed.
			entry["Removable"] = (descriptor.Flags & (ComponentFlags::Required | ComponentFlags::Internal)) == ComponentFlags::None;
			// Nothing declares a conflict yet; the list is here so an agent can read
			// it rather than guess that an empty one means the field is unknown.
			entry["ConflictsWith"] = Json::Document::array();

			const Json::Document& defaults = DefaultsOf(descriptor);
			Json::Document fields = Json::Document::array();
			for (const FieldDescriptor& field : descriptor.Fields)
			{
				if (!IsListed(field)) continue;

				Json::Document listed = Json::Document::object();
				listed["Name"] = field.Name;
				listed["Type"] = ComponentFieldTypeName(field.Type);
				if (const auto found = defaults.find(field.Name); found != defaults.end()) listed["Default"] = *found;
				if (field.Meta.Min.has_value()) listed["Min"] = *field.Meta.Min;
				if (field.Meta.Max.has_value()) listed["Max"] = *field.Meta.Max;
				if (field.Type == FieldType::Enum)
				{
					Json::Document names = Json::Document::array();
					for (const std::string_view name : field.Meta.EnumNames)
						names.push_back(std::string(name));
					listed["EnumValues"] = std::move(names);
				}
				if ((field.Type == FieldType::AssetRef || field.Type == FieldType::AssetRefList) && field.Meta.AssetKind != 0)
				{
					listed["AssetType"] = static_cast<uint32_t>(field.Meta.AssetKind);
				}
				listed["ReadOnly"] = (field.Flags & FieldFlags::ReadOnly) != FieldFlags::None;
				if (!field.Meta.Tooltip.empty()) listed["Tooltip"] = field.Meta.Tooltip;
				fields.push_back(std::move(listed));
			}
			entry["Fields"] = std::move(fields);
			components.push_back(std::move(entry));
		}

		Json::Document result = Json::Document::object();
		result["Components"] = std::move(components);
		return result;
	}

	// One asset reference of a `Fields` object: on success `handle` holds the 16 hex
	// digits it names, and on failure the returned error is what to answer the caller
	// with. `param` is "<Component>.<Field>", so a bad reference says which field it was
	// for. A field with no `AssetKind` accepts any asset, as the inspector does.
	std::optional<Error> ResolveOneAssetRef(
		AssetManagerBase& assets, const FieldDescriptor& field, std::string_view reference, std::string_view param, std::string& handle)
	{
		const Result<AssetHandle> resolved = ResolveAssetRef(assets, reference, param);
		if (!resolved.IsOk()) return resolved.GetError();

		const AssetHandle asset = resolved.GetValue();
		if (field.Meta.AssetKind == 0)
		{
			handle = asset.ToString();
			return std::nullopt;
		}

		const AssetMetadata* metadata = assets.GetMetadata(asset);
		const bool wrongKind = metadata == nullptr || static_cast<uint32_t>(metadata->Type) != field.Meta.AssetKind;
		if (wrongKind)
		{
			// Section 11.3.3: a texture in `Mesh.Mesh` is a ValidationFailed, and the
			// inspector already refuses it (10-Editor.md section 10.5), so both say the
			// same thing about what was found and what the field wanted.
			const std::string found = metadata != nullptr ? AssetTypeToString(metadata->Type) : "nothing";
			const std::string wanted = AssetTypeToString(static_cast<AssetType>(field.Meta.AssetKind));
			return MakeError(ErrorCode::ValidationFailed, "{}: '{}' is {}, not a {}", param, reference, found, wanted);
		}

		handle = asset.ToString();
		return std::nullopt;
	}

	std::optional<Error> ResolveAssetRefsInFields(
		AssetManagerBase& assets, const ComponentDescriptor& descriptor, Json::Document& fields, std::string_view component)
	{
		for (auto& [name, value] : fields.items())
		{
			const FieldDescriptor* field = descriptor.FindField(name);
			if (field == nullptr) continue;
			const bool isList = field->Type == FieldType::AssetRefList;
			if (field->Type != FieldType::AssetRef && !isList) continue;

			const std::string param = fmt::format("{}.{}", component, name);
			if (field->Type == FieldType::AssetRef)
			{
				// Anything that is not a string is left for the registry to refuse, so
				// this only ever rewrites a reference into the handle it names.
				if (!value.is_string()) continue;
				std::string handle;
				if (const std::optional<Error> failure = ResolveOneAssetRef(assets, *field, value.get<std::string>(), param, handle))
					return failure;
				value = handle;
				continue;
			}

			if (!value.is_array()) continue;
			Json::Document handles = Json::Document::array();
			for (const Json::Document& item : value)
			{
				if (!item.is_string())
				{
					// The registry is the one that reports what is in the array and is
					// not a UUID, so it stays in the patch to be reported.
					handles.push_back(item);
					continue;
				}
				std::string handle;
				if (const std::optional<Error> failure = ResolveOneAssetRef(assets, *field, item.get<std::string>(), param, handle))
					return failure;
				handles.push_back(handle);
			}
			value = std::move(handles);
		}
		return std::nullopt;
	}
} // namespace Basalt::Editor
