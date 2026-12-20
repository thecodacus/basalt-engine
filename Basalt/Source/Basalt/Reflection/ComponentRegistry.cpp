// ComponentRegistry implementation, docs/design/03-CoreSystems.md section
// 3.10.3: registration, the JSON serialization of Serialize fields, the
// ApplyPatch validate-then-apply rules and the GetTestValues rules.

#include "Basalt/Reflection/ComponentRegistry.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/ComponentRegistration.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cmath>
#include <cstring>

namespace Basalt
{
	namespace
	{
		// Decodes one JSON value into the FieldValue of the field (03
		// section 3.10.3 rule 2); `problem` receives "<Field>: <what>" on
		// failure. Enum values become int32_t indices into Meta.EnumNames.
		Result<FieldValue> DecodeFieldValue(const FieldDescriptor& field, const nlohmann::ordered_json& value, std::string& problem)
		{
			const std::string context = field.Name;
			auto fail = [&](const std::string& what) -> Result<FieldValue>
			{
				problem = field.Name + ": " + what;
				return MakeError(ErrorCode::ValidationFailed, "{}", problem);
			};
			auto decoded = [&](auto&& result) -> Result<FieldValue>
			{
				if (!result) return fail(result.GetError().Message);
				return FieldValue(result.GetValue());
			};

			switch (field.Type)
			{
				case FieldType::Bool:
					return decoded(Json::ToBool(value, context));
				case FieldType::Int32:
					return decoded(Json::ToInt32(value, context));
				case FieldType::UInt32:
					return decoded(Json::ToUInt32(value, context));
				case FieldType::Float:
					return decoded(Json::ToFloat(value, context));
				case FieldType::Vec2:
					return decoded(Json::ToVec2(value, context));
				case FieldType::Vec3:
				case FieldType::Color3:
					return decoded(Json::ToVec3(value, context));
				case FieldType::Vec4:
				case FieldType::Color4:
					return decoded(Json::ToVec4(value, context));
				case FieldType::Quat:
					return decoded(Json::ToQuat(value, context));
				case FieldType::BVec3:
				{
					// [bool, bool, bool] (03 section 3.10.1).
					if (!value.is_array() || value.size() != 3) return fail("expected array of 3 booleans");
					glm::bvec3 mask{ false, false, false };
					int index = 0;
					for (const Json::Document& element : value)
					{
						const Result<bool> component = Json::ToBool(element, field.Name);
						if (!component) return fail("expected array of 3 booleans");
						mask[index] = component.GetValue();
						++index;
					}
					return FieldValue{ mask };
				}
				case FieldType::String:
					return decoded(Json::ToString(value, context));
				case FieldType::Enum:
				{
					// Names only (13-Testing.md): a number or any other type is
					// a validation error.
					if (!value.is_string()) return fail("expected an enumerator name");
					const std::string name = value.get<std::string>();
					for (int index = 0; index < static_cast<int>(field.Meta.EnumNames.size()); ++index)
					{
						if (field.Meta.EnumNames[static_cast<size_t>(index)] == name) return FieldValue{ static_cast<int32_t>(index) };
					}
					return fail("unknown enum name '" + name + "'");
				}
				case FieldType::EntityRef:
				case FieldType::AssetRef:
					return decoded(Json::ToUUID(value, context));
				case FieldType::UUIDList:
				case FieldType::AssetRefList:
					return decoded(Json::ToUUIDList(value, context));
				case FieldType::Custom:
					// Custom fields are applied from their JSON directly, never
					// through a FieldValue.
					return MakeError(ErrorCode::InvalidState, "field '{}' is Custom", field.Name);
			}
			return MakeError(ErrorCode::ValidationFailed, "{}", problem);
		}

		// True when a decoded number is outside the field's [Min, Max]; used
		// to report clamps before applying (03 section 3.10.3 rule 3).
		bool NeedsClamp(const FieldDescriptor& field, const FieldValue& value)
		{
			if (!field.Meta.Min && !field.Meta.Max) return false;
			const auto inRange = [&](double number)
			{
				if (field.Meta.Min && number < *field.Meta.Min) return false;
				if (field.Meta.Max && number > *field.Meta.Max) return false;
				return true;
			};
			return std::visit(
				[&](auto& held)
				{
					using Held = std::remove_cvref_t<decltype(held)>;
					if constexpr (std::is_same_v<Held, bool> || std::is_same_v<Held, std::string> || std::is_same_v<Held, UUID> ||
						std::is_same_v<Held, std::vector<UUID>> || std::is_same_v<Held, glm::bvec3> || std::is_same_v<Held, glm::quat>)
						return false;
					else if constexpr (std::is_arithmetic_v<Held>)
						return !inRange(held);
					else
					{
						// glm::vecN: every component counts.
						for (int index = 0; index < Held::length(); ++index)
							if (!inRange(held[index])) return true;
						return false;
					}
				},
				value);
		}

		// The JSON encoding of one field value (03 section 3.11.3).
		Json::Document EncodeFieldValue(const FieldDescriptor& field, const FieldValue& value)
		{
			// Enum fields travel as their enumerator name (03 section 3.11.3);
			// the value slot holds the int32_t index.
			if (field.Type == FieldType::Enum)
			{
				const int32_t index = std::get<int32_t>(value);
				if (index >= 0 && index < static_cast<int32_t>(field.Meta.EnumNames.size()))
					return std::string_view(field.Meta.EnumNames[index]);
				return index;
			}
			return std::visit(
				[&](auto& held) -> Json::Document
				{
					using Held = std::remove_cvref_t<decltype(held)>;
					if constexpr (std::is_same_v<Held, bool> || std::is_same_v<Held, int32_t> || std::is_same_v<Held, uint32_t> ||
						std::is_same_v<Held, std::string>)
						return held;
					else if constexpr (std::is_same_v<Held, float>)
						return Json::FromFloat(held);
					else if constexpr (std::is_same_v<Held, glm::vec2>)
						return Json::FromVec2(held);
					else if constexpr (std::is_same_v<Held, glm::vec3>)
						return Json::FromVec3(held);
					else if constexpr (std::is_same_v<Held, glm::vec4>)
						return Json::FromVec4(held);
					else if constexpr (std::is_same_v<Held, glm::quat>)
						return Json::FromQuat(held);
					else if constexpr (std::is_same_v<Held, glm::bvec3>)
					{
						Json::Document array = Json::Document::array();
						for (int index = 0; index < 3; ++index)
							array.push_back(held[index]);
						return array;
					}
					else if constexpr (std::is_same_v<Held, UUID>)
						return Json::FromUUID(held);
					else
						return Json::FromUUIDList(held);
				},
				value);
		}

		// A short human-readable form for the clamp log (03 section 3.10.3).
		std::string FormatFieldValue(const FieldValue& value)
		{
			return std::visit(
				[]<typename Held>(const Held& held) -> std::string
				{
					if constexpr (std::is_same_v<Held, bool>)
						return held ? "true" : "false";
					else if constexpr (std::is_same_v<Held, float>)
						return fmt::format("{}", held);
					else if constexpr (std::is_arithmetic_v<Held>)
						return std::to_string(held);
					else if constexpr (std::is_same_v<Held, glm::vec2>)
						return fmt::format("[{:.6g}, {:.6g}]", held.x, held.y);
					else if constexpr (std::is_same_v<Held, glm::vec3>)
						return fmt::format("[{:.6g}, {:.6g}, {:.6g}]", held.x, held.y, held.z);
					else if constexpr (std::is_same_v<Held, glm::vec4>)
						return fmt::format("[{:.6g}, {:.6g}, {:.6g}, {:.6g}]", held.x, held.y, held.z, held.w);
					else if constexpr (std::is_same_v<Held, std::string>)
						return held;
					else
						return "<value>";
				},
				value);
		}

		// The field's default value, read from the DefaultValue address that
		// BS_REFLECT_COMPONENT fills (Get needs a component pointer, so the
		// default is read field by field here).
		FieldValue ReadMember(const FieldDescriptor& field, const void* member)
		{
			const size_t size = field.MemberSize == 0 ? sizeof(int32_t) : field.MemberSize;
			switch (field.Type)
			{
				case FieldType::Bool:
					return *static_cast<const bool*>(member);
				case FieldType::Int32:
					return *static_cast<const int32_t*>(member);
				case FieldType::UInt32:
					return *static_cast<const uint32_t*>(member);
				case FieldType::Float:
					return *static_cast<const float*>(member);
				case FieldType::Vec2:
					return *static_cast<const glm::vec2*>(member);
				case FieldType::Vec3:
				case FieldType::Color3:
					return *static_cast<const glm::vec3*>(member);
				case FieldType::Vec4:
				case FieldType::Color4:
					return *static_cast<const glm::vec4*>(member);
				case FieldType::Quat:
					return *static_cast<const glm::quat*>(member);
				case FieldType::BVec3:
					return *static_cast<const glm::bvec3*>(member);
				case FieldType::String:
					return *static_cast<const std::string*>(member);
				case FieldType::Enum:
				{
					uint64_t raw = 0;
					std::memcpy(&raw, member, size);
					if (size < sizeof(int32_t)) return static_cast<int32_t>(static_cast<uint8_t>(raw));
					return static_cast<int32_t>(static_cast<uint32_t>(raw));
				}
				case FieldType::EntityRef:
				case FieldType::AssetRef:
					return *static_cast<const UUID*>(member);
				case FieldType::UUIDList:
				case FieldType::AssetRefList:
					return *static_cast<const std::vector<UUID>*>(member);
				case FieldType::Custom:
					return std::string();
			}
			return std::string();
		}

		// The test value of one field per the 03 section 3.10.4 rules; the
		// scalar rule is shared by the vector types.
		Json::Document TestValueForScalar(const FieldDescriptor& field, double defaultValue, double step)
		{
			// The vector and colour types carry float components, so they take the float
			// path too; truncating them to int would erase the step (e.g. 0 + 0.01 -> 0)
			// and the test value would equal the default. Only Int32 and UInt32 are
			// integral.
			const bool isFloat = field.Type == FieldType::Float || field.Type == FieldType::Vec2 || field.Type == FieldType::Vec3 ||
				field.Type == FieldType::Vec4 || field.Type == FieldType::Color3 || field.Type == FieldType::Color4;
			const double effectiveStep = step != 0.0 ? step : (isFloat ? 0.5 : 1.0);
			double candidate = defaultValue + effectiveStep;
			if (field.Meta.Max && candidate > *field.Meta.Max) candidate = defaultValue - effectiveStep;
			if (field.Meta.Min && candidate < *field.Meta.Min) candidate = *field.Meta.Min;
			if (field.Meta.Max && candidate > *field.Meta.Max) candidate = *field.Meta.Max;
			if (isFloat) return Json::FromFloat(static_cast<float>(candidate));
			return static_cast<int64_t>(candidate);
		}

		// The startup self-test of 03 section 3.10.4: runs in Debug and Release right
		// after RegisterEngineComponents and asserts the registration is coherent.
		// Dist has no asserts, so the self-test does not exist there: its body is a
		// sequence of asserts and the values they read, and building it (decoding
		// every enumerator name, parsing every TestValue) would be work nobody
		// looks at. The definition goes with the call, so Dist has no unused one.
#if defined(BS_ENABLE_ASSERTS)
		void RunRegistrationSelfTest()
		{
			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				// Field names are unique within a component.
				for (size_t first = 0; first < descriptor.Fields.size(); ++first)
				{
					for (size_t second = first + 1; second < descriptor.Fields.size(); ++second)
						BS_CORE_ASSERT(descriptor.Fields[first].Name != descriptor.Fields[second].Name,
							"component '{}' has duplicate field name '{}'", descriptor.Name, descriptor.Fields[first].Name);
				}

				for (const FieldDescriptor& field : descriptor.Fields)
				{
					const std::string where = descriptor.Name + "." + field.Name;

					// No field is both RuntimeOnly and Serialize.
					const bool runtimeOnly = (field.Flags & FieldFlags::RuntimeOnly) != FieldFlags::None;
					const bool serialized = (field.Flags & FieldFlags::Serialize) != FieldFlags::None;
					BS_CORE_ASSERT(!runtimeOnly || !serialized, "field '{}' is RuntimeOnly and Serialize", where);

					switch (field.Type)
					{
						case FieldType::Enum:
						{
							// Every enumerator name is present and unique, and every name
							// round-trips: decoding it yields its index, encoding that
							// index yields the name back.
							BS_CORE_ASSERT(!field.Meta.EnumNames.empty(), "enum field '{}' has no names", where);
							for (size_t first = 0; first < field.Meta.EnumNames.size(); ++first)
							{
								for (size_t second = first + 1; second < field.Meta.EnumNames.size(); ++second)
									BS_CORE_ASSERT(field.Meta.EnumNames[first] != field.Meta.EnumNames[second],
										"enum field '{}' has duplicate name '{}'", where, field.Meta.EnumNames[first]);
							}
							for (size_t index = 0; index < field.Meta.EnumNames.size(); ++index)
							{
								const std::string name(field.Meta.EnumNames[index]);
								std::string problem;
								const Result<FieldValue> decoded = DecodeFieldValue(field, nlohmann::ordered_json(name), problem);
								const bool decodedOk = static_cast<bool>(decoded);
								BS_CORE_ASSERT(decodedOk, "enum field '{}' name '{}' does not decode", where, name);
								if (!decodedOk) continue;
								const FieldValue& value = decoded.GetValue();
								const bool indexOk = std::get<int32_t>(value) == static_cast<int32_t>(index);
								BS_CORE_ASSERT(indexOk, "enum field '{}' name '{}' does not decode to its index", where, name);
								const Json::Document encoded = EncodeFieldValue(field, value);
								const bool roundTripOk = encoded.is_string() && encoded.get<std::string>() == name;
								BS_CORE_ASSERT(roundTripOk, "enum field '{}' index {} does not encode to its name", where, index);
							}
							break;
						}
						case FieldType::AssetRef:
						case FieldType::AssetRefList:
							// Every asset field names its kind (AssetType::None is not one).
							BS_CORE_ASSERT(field.Meta.AssetKind != 0, "asset field '{}' has no AssetKind", where);
							break;
						case FieldType::Custom:
						{
							// Every custom field declares a TestValue meta, and it parses.
							BS_CORE_ASSERT(!field.Meta.TestValue.empty(), "custom field '{}' has no TestValue meta", where);
							const Result<Json::Document> parsed = Json::Parse(field.Meta.TestValue, where);
							const bool parsedOk = static_cast<bool>(parsed);
							BS_CORE_ASSERT(parsedOk, "custom field '{}' TestValue does not parse", where);
							break;
						}
						default:
							break;
					}
				}
			}
		}
#endif
	} // namespace

	const FieldDescriptor* ComponentDescriptor::FindField(std::string_view name) const
	{
		for (const FieldDescriptor& field : Fields)
		{
			if (field.Name == name) return &field;
		}
		return nullptr;
	}

	void ComponentRegistry::Initialize()
	{
		// Registering twice would trip the duplicate-name assert of Register<T>. A
		// second call is a no-op: the registry is process-wide and immutable once it
		// holds the engine components, so a test that wants a clean one calls
		// Shutdown first.
		if (!s_Descriptors.empty()) return;

		RegisterEngineComponents();
#if defined(BS_ENABLE_ASSERTS)
		RunRegistrationSelfTest();
#endif
	}

	void ComponentRegistry::Shutdown()
	{
		s_Descriptors.clear();
		s_Types.clear();
	}

	const ComponentDescriptor* ComponentRegistry::FindByName(std::string_view name)
	{
		for (const ComponentDescriptor& descriptor : s_Descriptors)
		{
			if (descriptor.Name == name) return &descriptor;
		}
		return nullptr;
	}

	const ComponentDescriptor& ComponentRegistry::GetById(ComponentTypeId id)
	{
		BS_CORE_ASSERT(id < s_Descriptors.size(), "component id {} is not registered", id);
		return s_Descriptors[id];
	}

	std::span<const ComponentDescriptor> ComponentRegistry::GetAll()
	{
		return std::span<const ComponentDescriptor>(s_Descriptors);
	}

	Json::Document ComponentRegistry::Serialize(const ComponentDescriptor& descriptor, const void* component, bool omitDefaults)
	{
		Json::Document object = Json::Document::object();
		for (const FieldDescriptor& field : descriptor.Fields)
		{
			if ((field.Flags & FieldFlags::Serialize) == FieldFlags::None) continue;
			if (field.Type == FieldType::Custom)
			{
				BS_CORE_ASSERT(
					field.CustomSerialize != nullptr, "Custom field '{}.{}' has no CustomSerialize", descriptor.Name, field.Name);
				object[field.Name] = field.CustomSerialize(component);
				continue;
			}
			if (omitDefaults && field.IsDefault(component)) continue;
			object[field.Name] = EncodeFieldValue(field, field.Get(component));
		}
		return object;
	}

	Result<PatchResult> ComponentRegistry::ApplyPatch(
		const ComponentDescriptor& descriptor, void* component, const nlohmann::ordered_json& patch, PatchSource source)
	{
		if (!patch.is_object()) return MakeError(ErrorCode::ValidationFailed, "Component '{}' patch must be an object", descriptor.Name);

		// Rule 2: validate the whole patch first; one line per problem.
		std::vector<std::string> problems;
		struct Decoded
		{
			const FieldDescriptor* Field = nullptr;
			FieldValue Value;
			nlohmann::ordered_json JsonValue; // Custom fields keep their JSON
			bool Custom = false;
		};
		std::vector<Decoded> decoded;
		for (const auto& [key, value] : patch.items())
		{
			const FieldDescriptor* field = descriptor.FindField(key);
			if (field == nullptr)
			{
				problems.push_back(descriptor.Name + "." + key + ": unknown field");
				continue;
			}
			if (source != PatchSource::Internal && (field->Flags & FieldFlags::ReadOnly) != FieldFlags::None)
			{
				problems.push_back(descriptor.Name + "." + key + ": field is read-only");
				continue;
			}
			// NOTE: the wrong-AssetType check (03 section 3.10.3 rule 2)
			// needs the asset manager; it arrives with the asset milestone.
			if (field->Type == FieldType::Custom)
			{
				decoded.push_back(Decoded{ field, FieldValue{}, value, true });
				continue;
			}
			std::string problem;
			Result<FieldValue> decodedValue = DecodeFieldValue(*field, value, problem);
			if (!decodedValue)
			{
				problems.push_back(descriptor.Name + "." + problem);
				continue;
			}
			decoded.push_back(Decoded{ field, std::move(decodedValue).GetValue(), {}, false });
		}
		if (!problems.empty())
		{
			std::string message;
			for (const std::string& problem : problems)
			{
				if (!message.empty()) message += "\n";
				message += problem;
			}
			return MakeError(ErrorCode::ValidationFailed, "{}", message);
		}

		PatchResult result;
		for (Decoded& entry : decoded)
		{
			if (entry.Custom)
			{
				BS_CORE_ASSERT(entry.Field->CustomDeserialize != nullptr, "Custom field '{}.{}' has no CustomDeserialize", descriptor.Name,
					entry.Field->Name);
				if (Result<void> applied = entry.Field->CustomDeserialize(component, entry.JsonValue); !applied) return applied.GetError();
				result.ChangedFields.push_back(entry.Field->Name);
				continue;
			}

			const FieldValue before = entry.Field->Get(component);
			const bool clamped = NeedsClamp(*entry.Field, entry.Value);

			if (Result<void> applied = entry.Field->Set(component, entry.Value); !applied) return applied.GetError();

			const FieldValue after = entry.Field->Get(component);
			if (clamped)
			{
				BS_CORE_WARN_TAG("Scene", "{}.{} clamped from {} to {}", descriptor.Name, entry.Field->Name, FormatFieldValue(entry.Value),
					FormatFieldValue(after));
				result.ClampedFields.push_back(entry.Field->Name);
			}
			if (after != before) result.ChangedFields.push_back(entry.Field->Name);
		}
		return result;
	}

	Json::Document ComponentRegistry::GetTestValues(const ComponentDescriptor& descriptor)
	{
		Json::Document object = Json::Document::object();
		for (const FieldDescriptor& field : descriptor.Fields)
		{
			if ((field.Flags & FieldFlags::Serialize) == FieldFlags::None) continue;

			if (field.Type == FieldType::Custom)
			{
				// The TestValue meta is required on every Custom field
				// (03 section 3.10.4).
				BS_CORE_ASSERT(!field.Meta.TestValue.empty(), "Custom field '{}.{}' has no TestValue meta", descriptor.Name, field.Name);
				const Result<Json::Document> parsed = Json::Parse(field.Meta.TestValue, descriptor.Name + "." + field.Name);
				BS_CORE_ASSERT(parsed, "TestValue of '{}.{}' is not valid JSON: {}", descriptor.Name, field.Name,
					parsed ? "" : parsed.GetError().Message);
				object[field.Name] = parsed.GetValue();
				continue;
			}

			const FieldValue defaultValue = ReadMember(field, field.DefaultValue);

			if (field.Type == FieldType::Bool)
			{
				object[field.Name] = !std::get<bool>(defaultValue);
				continue;
			}
			if (field.Type == FieldType::Int32 || field.Type == FieldType::UInt32 || field.Type == FieldType::Float)
			{
				double base = 0.0;
				std::visit(
					[&](auto& held)
					{
						using Held = std::remove_cvref_t<decltype(held)>;
						if constexpr (std::is_arithmetic_v<Held>) base = static_cast<double>(held);
					},
					defaultValue);
				object[field.Name] = TestValueForScalar(field, base, field.Meta.Step);
				continue;
			}
			if (field.Type == FieldType::Vec2 || field.Type == FieldType::Vec3 || field.Type == FieldType::Vec4 ||
				field.Type == FieldType::Color3 || field.Type == FieldType::Color4)
			{
				Json::Document array = Json::Document::array();
				std::visit(
					[&](auto& held)
					{
						using Held = std::remove_cvref_t<decltype(held)>;
						if constexpr (std::is_same_v<Held, glm::vec2> || std::is_same_v<Held, glm::vec3> || std::is_same_v<Held, glm::vec4>)
						{
							for (int index = 0; index < Held::length(); ++index)
								array.push_back(TestValueForScalar(field, static_cast<double>(held[index]), field.Meta.Step));
						}
					},
					defaultValue);
				object[field.Name] = std::move(array);
				continue;
			}
			if (field.Type == FieldType::Quat)
			{
				// 90 degrees about +Y; when the default already is that, 90
				// degrees about +X (03 section 3.10.4).
				const glm::quat aboutY(0.70710678f, 0.70710678f, 0.0f, 0.0f);
				const glm::quat aboutX(0.70710678f, 0.0f, 0.70710678f, 0.0f);
				const glm::quat current = std::get<glm::quat>(defaultValue);
				object[field.Name] = Json::FromQuat(current == aboutY ? aboutX : aboutY);
				continue;
			}
			if (field.Type == FieldType::BVec3)
			{
				Json::Document array = Json::Document::array();
				const glm::bvec3 mask = std::get<glm::bvec3>(defaultValue);
				for (int index = 0; index < 3; ++index)
					array.push_back(!mask[index]);
				object[field.Name] = std::move(array);
				continue;
			}
			if (field.Type == FieldType::String)
			{
				const std::string& base = std::get<std::string>(defaultValue);
				object[field.Name] = base.empty() ? "Test" : base + "_test";
				continue;
			}
			if (field.Type == FieldType::Enum)
			{
				const size_t count = field.Meta.EnumNames.size();
				BS_CORE_ASSERT(count > 0, "field '{}.{}' has no enum names", descriptor.Name, field.Name);
				const int32_t current = std::get<int32_t>(defaultValue);
				object[field.Name] = std::string(field.Meta.EnumNames[static_cast<size_t>((current + 1) % static_cast<int32_t>(count))]);
				continue;
			}
			if (field.Type == FieldType::EntityRef)
			{
				object[field.Name] = "00000000000a0001";
				continue;
			}
			if (field.Type == FieldType::UUIDList)
			{
				object[field.Name] = Json::Document::array({ "00000000000a0001", "00000000000a0002" });
				continue;
			}
			if (field.Type == FieldType::AssetRef)
			{
				object[field.Name] = "00000000000b0001";
				continue;
			}
			if (field.Type == FieldType::AssetRefList)
			{
				object[field.Name] = Json::Document::array({ "00000000000b0001", "00000000000b0002" });
				continue;
			}
		}
		return object;
	}

	Result<FieldValue> ComponentRegistry::DecodeField(
		const FieldDescriptor& field, const nlohmann::ordered_json& value, std::string& problem)
	{
		return DecodeFieldValue(field, value, problem);
	}

	Json::Document ComponentRegistry::EncodeField(const FieldDescriptor& field, const FieldValue& value)
	{
		return EncodeFieldValue(field, value);
	}

}
