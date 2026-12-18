// Reflection and component registry tests,
// docs/design/13-Testing.md section 13.6 (the "Reflection:" group) against
// the contracts of 03-CoreSystems.md section 3.10 and 05-ECS-Scene.md
// section 5.2. The engine registers its 25 components (M3.2), so the
// generic cases below start from a clean registry (Shutdown) and register
// their own test components, while the two engine cases exercise the full
// registration.

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Reflection/ReflectMacros.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <string>
#include <vector>

using Basalt::ComponentDescriptor;
using Basalt::ComponentRegistry;
using Basalt::ErrorCode;
using Basalt::FieldDescriptor;
using Basalt::FieldFlags;
using Basalt::FieldType;
namespace Json = Basalt::Json;
using Basalt::LogLevel;
using Basalt::LogRecord;
using Basalt::PatchResult;
using Basalt::PatchSource;
using Basalt::Result;
using Basalt::UUID;
using Basalt::Testing::TestEnvironment;

namespace Basalt
{
	enum class TestBodyType : uint8_t
	{
		Static = 0,
		Dynamic,
		Kinematic,
	};
	BS_REFLECT_ENUM(TestBodyType, "Static", "Dynamic", "Kinematic");

	struct TransformTestComponent
	{
		glm::vec3 Translation = glm::vec3(0.0f);
		glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale = glm::vec3(1.0f);
	};
	BS_REFLECT_COMPONENT(TransformTestComponent, "Transform", ComponentFlags::None,
		BS_FIELD(Translation, FieldFlags::Default, Reflection::Units{ "m" }), BS_FIELD(Rotation, FieldFlags::Default),
		BS_FIELD(Scale, FieldFlags::Default, Reflection::Range{ -10000.0, 10000.0 }));

	struct RigidBodyTestComponent
	{
		float Mass = 1.0f;
		TestBodyType BodyType = TestBodyType::Static;
		bool UseGravity = true;
		std::string Tag;
	};
	BS_REFLECT_COMPONENT(RigidBodyTestComponent, "RigidBody", ComponentFlags::None,
		BS_FIELD(Mass, FieldFlags::Default, Reflection::Range{ 0.001, 1000.0 }), BS_FIELD(BodyType, FieldFlags::Default),
		BS_FIELD(UseGravity, FieldFlags::Default), BS_FIELD(Tag, FieldFlags::Default));

	struct AllFieldsComponent
	{
		bool BoolField = false;
		int32_t IntField = 7;
		uint32_t UIntField = 3;
		float FloatField = 0.5f;
		glm::vec2 Vec2Field = glm::vec2(1.0f, 2.0f);
		glm::vec3 Vec3Field = glm::vec3(1.0f, 2.0f, 3.0f);
		glm::vec4 Vec4Field = glm::vec4(1.0f, 2.0f, 3.0f, 4.0f);
		glm::quat QuatField{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 ColorField = glm::vec3(0.0f);
		glm::vec4 Color4Field = glm::vec4(0.0f);
		glm::bvec3 BVec3Field = glm::bvec3(false);
		std::string StringField;
		TestBodyType EnumField = TestBodyType::Static;
		UUID EntityRefField = UUID::Invalid();
		std::vector<UUID> UUIDListField;
		UUID HandleField = UUID::Invalid();
		std::vector<UUID> HandleListField;
	};
	BS_REFLECT_COMPONENT(AllFieldsComponent, "AllFields", ComponentFlags::None, BS_FIELD(BoolField, FieldFlags::Default),
		BS_FIELD(IntField, FieldFlags::Default), BS_FIELD(UIntField, FieldFlags::Default), BS_FIELD(FloatField, FieldFlags::Default),
		BS_FIELD(Vec2Field, FieldFlags::Default), BS_FIELD(Vec3Field, FieldFlags::Default), BS_FIELD(Vec4Field, FieldFlags::Default),
		BS_FIELD(QuatField, FieldFlags::Default), BS_COLOR_FIELD(ColorField, FieldFlags::Default),
		BS_COLOR_FIELD(Color4Field, FieldFlags::Default), BS_FIELD(BVec3Field, FieldFlags::Default),
		BS_FIELD(StringField, FieldFlags::Default), BS_FIELD(EnumField, FieldFlags::Default), BS_FIELD(EntityRefField, FieldFlags::Default),
		BS_FIELD(UUIDListField, FieldFlags::Default), BS_ASSET_FIELD(HandleField, 1, FieldFlags::Default),
		BS_ASSET_FIELD(HandleListField, 1, FieldFlags::Default));
}

using Basalt::AllFieldsComponent;
using Basalt::RigidBodyTestComponent;
using Basalt::TestBodyType;
using Basalt::TransformTestComponent;

namespace
{
	// Applies the test values of one registered component and verifies the contract of
	// 13-Testing.md section 13.3 ("Reflection: test values change every field"): every
	// Serialize field is reported as changed, nothing clamps, and every Custom field
	// declares a TestValue meta. The checked component name is collected so the caller
	// can prove the list covers the whole registry.
	template<typename T>
	void CheckTestValues(std::vector<std::string>& checkedNames)
	{
		const ComponentDescriptor& descriptor = ComponentRegistry::Get<T>();
		T component;
		const Json::Document patch = ComponentRegistry::GetTestValues(descriptor);
		const Result<PatchResult> applied = ComponentRegistry::ApplyPatch(descriptor, &component, patch, PatchSource::Internal);
		const bool appliedOk = static_cast<bool>(applied);
		if (!appliedOk)
		{
			FAIL_CHECK("the test values of '" << descriptor.Name << "' failed to apply");
			return;
		}

		size_t serializeFieldCount = 0;
		for (const FieldDescriptor& field : descriptor.Fields)
		{
			if ((field.Flags & FieldFlags::Serialize) != FieldFlags::None) ++serializeFieldCount;
			if (field.Type == FieldType::Custom)
				CHECK_MESSAGE(!field.Meta.TestValue.empty(),
					"custom field '" << descriptor.Name << "." << field.Name << "' declares no TestValue meta");
		}

		CHECK_MESSAGE(applied.GetValue().ClampedFields.empty(), "the test values of '" << descriptor.Name << "' clamped a field");
		CHECK_MESSAGE(applied.GetValue().ChangedFields.size() == serializeFieldCount,
			"the test values of '" << descriptor.Name << "' changed " << applied.GetValue().ChangedFields.size() << " of "
								   << serializeFieldCount << " Serialize fields");

		for (const FieldDescriptor& field : descriptor.Fields)
		{
			if ((field.Flags & FieldFlags::Serialize) == FieldFlags::None) continue;
			const bool changed = std::find(applied.GetValue().ChangedFields.begin(), applied.GetValue().ChangedFields.end(), field.Name) !=
				applied.GetValue().ChangedFields.end();
			CHECK_MESSAGE(changed, "the test value of '" << descriptor.Name << "." << field.Name << "' did not change the field");
		}

		checkedNames.push_back(descriptor.Name);
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Reflection: every field type round-trips through JSON")
	{
		// Shutdown, not Initialize: the engine components are already registered when
		// this runs after an engine case, and the test components below reuse the
		// "Transform" and "RigidBody" script names.
		ComponentRegistry::Shutdown();
		ComponentRegistry::Register<AllFieldsComponent>();
		const ComponentDescriptor& descriptor = ComponentRegistry::Get<AllFieldsComponent>();

		// A non-default value of every field type.
		AllFieldsComponent source;
		source.BoolField = true;
		source.IntField = -42;
		source.UIntField = 4000000000u;
		source.FloatField = 0.25f;
		source.Vec2Field = glm::vec2(1.5f, -2.5f);
		source.Vec3Field = glm::vec3(7.0f, 8.0f, 9.0f);
		source.Vec4Field = glm::vec4(1.0f, 2.0f, 3.0f, 4.0f);
		source.QuatField = glm::normalize(glm::quat(0.5f, 0.5f, 0.5f, 0.5f));
		source.ColorField = glm::vec3(0.25f, 0.5f, 0.75f);
		source.Color4Field = glm::vec4(0.125f, 0.25f, 0.5f, 1.0f);
		source.BVec3Field = glm::bvec3(true, false, true);
		source.StringField = "hello \u00e4\u00f6\u00fc";
		source.EnumField = TestBodyType::Kinematic;
		source.EntityRefField = UUID(0x00000000000a0001ULL);
		source.UUIDListField = { UUID(0x00000000000a0001ULL), UUID(0x00000000000a0002ULL) };
		source.HandleField = UUID(0x00000000000b0001ULL);
		source.HandleListField = { UUID(0x00000000000b0001ULL) };

		const Json::Document json = ComponentRegistry::Serialize(descriptor, &source, false);

		// And back through a patch onto a default-constructed component.
		AllFieldsComponent target;
		const Result<PatchResult> applied = ComponentRegistry::ApplyPatch(descriptor, &target, json, PatchSource::Internal);
		REQUIRE(applied);

		CHECK(target.BoolField == source.BoolField);
		CHECK(target.IntField == source.IntField);
		CHECK(target.UIntField == source.UIntField);
		CHECK(target.FloatField == doctest::Approx(source.FloatField));
		CHECK(target.Vec2Field.x == doctest::Approx(source.Vec2Field.x));
		CHECK(target.Vec2Field.y == doctest::Approx(source.Vec2Field.y));
		CHECK(target.Vec3Field.x == doctest::Approx(source.Vec3Field.x));
		CHECK(target.Vec3Field.y == doctest::Approx(source.Vec3Field.y));
		CHECK(target.Vec3Field.z == doctest::Approx(source.Vec3Field.z));
		CHECK(target.Vec4Field.x == doctest::Approx(source.Vec4Field.x));
		CHECK(target.Vec4Field.y == doctest::Approx(source.Vec4Field.y));
		CHECK(target.Vec4Field.z == doctest::Approx(source.Vec4Field.z));
		CHECK(target.Vec4Field.w == doctest::Approx(source.Vec4Field.w));
		CHECK(glm::dot(target.QuatField, source.QuatField) == doctest::Approx(1.0f));
		CHECK(target.ColorField.x == doctest::Approx(source.ColorField.x));
		CHECK(target.ColorField.y == doctest::Approx(source.ColorField.y));
		CHECK(target.ColorField.z == doctest::Approx(source.ColorField.z));
		CHECK(target.Color4Field.x == doctest::Approx(source.Color4Field.x));
		CHECK(target.Color4Field.y == doctest::Approx(source.Color4Field.y));
		CHECK(target.Color4Field.z == doctest::Approx(source.Color4Field.z));
		CHECK(target.Color4Field.w == doctest::Approx(source.Color4Field.w));
		CHECK(target.BVec3Field == source.BVec3Field);
		CHECK(target.StringField == source.StringField);
		CHECK(target.EnumField == source.EnumField);
		CHECK(target.EntityRefField == source.EntityRefField);
		CHECK(target.UUIDListField == source.UUIDListField);
		CHECK(target.HandleField == source.HandleField);
		CHECK(target.HandleListField == source.HandleListField);

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Reflection: field set validates types")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Register<TransformTestComponent>();
		const ComponentDescriptor& descriptor = ComponentRegistry::Get<TransformTestComponent>();

		TransformTestComponent component;
		Json::Document patch = Json::Document::object();
		patch["Translation"] = "abc";

		const Result<PatchResult> applied = ComponentRegistry::ApplyPatch(descriptor, &component, patch, PatchSource::Editor);
		REQUIRE(applied.IsError());
		CHECK(applied.GetError().Code == ErrorCode::ValidationFailed);
		CHECK(applied.GetError().Message.find("Translation") != std::string::npos);

		// Nothing was applied.
		CHECK(component.Translation == glm::vec3(0.0f));

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Reflection: field set clamps to range")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Register<RigidBodyTestComponent>();
		const ComponentDescriptor& descriptor = ComponentRegistry::Get<RigidBodyTestComponent>();

		RigidBodyTestComponent component;
		Json::Document patch = Json::Document::object();
		patch["Mass"] = -5.0;

		const Result<PatchResult> applied = ComponentRegistry::ApplyPatch(descriptor, &component, patch, PatchSource::Editor);
		REQUIRE(applied);
		CHECK(applied.GetValue().ClampedFields.size() == 1);
		CHECK(applied.GetValue().ClampedFields[0] == "Mass");
		CHECK(component.Mass == doctest::Approx(0.001f));

		const std::vector<LogRecord> warnings = env.GetLogRecords(LogLevel::Warn);
		int clampWarnings = 0;
		for (const LogRecord& record : warnings)
		{
			if (record.Tag == "Scene" && record.Message.find("Mass clamped") != std::string::npos) ++clampWarnings;
		}
		CHECK(clampWarnings == 1);

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Reflection: enum fields accept names only")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Register<RigidBodyTestComponent>();
		const ComponentDescriptor& descriptor = ComponentRegistry::Get<RigidBodyTestComponent>();

		RigidBodyTestComponent component;

		Json::Document byName = Json::Document::object();
		byName["BodyType"] = "Dynamic";
		Result<PatchResult> applied = ComponentRegistry::ApplyPatch(descriptor, &component, byName, PatchSource::Editor);
		REQUIRE(applied);
		CHECK(component.BodyType == TestBodyType::Dynamic);

		byName["BodyType"] = "dynamic";
		applied = ComponentRegistry::ApplyPatch(descriptor, &component, byName, PatchSource::Editor);
		CHECK(applied.IsError());
		CHECK(applied.GetError().Code == ErrorCode::ValidationFailed);

		byName["BodyType"] = 2;
		applied = ComponentRegistry::ApplyPatch(descriptor, &component, byName, PatchSource::Editor);
		CHECK(applied.IsError());
		CHECK(applied.GetError().Code == ErrorCode::ValidationFailed);

		// The failed patches changed nothing.
		CHECK(component.BodyType == TestBodyType::Dynamic);

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Reflection: every component is registered")
	{
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		// The script names of 05-ECS-Scene.md section 5.2.1, in row order, minus
		// PendingDestroyTag (section 5.2.7 registers every other component).
		const std::vector<std::string> expected = { "ID", "Name", "Tag", "Transform", "Relationship", "Inactive", "WorldTransform",
			"Camera", "PostProcess", "Mesh", "DirectionalLight", "PointLight", "SpotLight", "SkyLight", "RigidBody", "BoxCollider",
			"SphereCollider", "CapsuleCollider", "MeshCollider", "CharacterController", "Script", "AudioSource", "AudioListener", "Text",
			"Prefab" };

		const auto all = ComponentRegistry::GetAll();
		REQUIRE_MESSAGE(all.size() == expected.size(), "registered " << all.size() << " components, expected " << expected.size());
		for (size_t index = 0; index < expected.size() && index < all.size(); ++index)
			CHECK_MESSAGE(all[index].Name == expected[index],
				"component " << index << " is '" << all[index].Name << "', expected '" << expected[index] << "'");

		// A component that can be added can also be taken away: Add and Remove are
		// wired together, and a tag component wires neither (03-CoreSystems.md
		// section 3.10.3).
		for (const ComponentDescriptor& descriptor : all)
		{
			CHECK_MESSAGE((descriptor.Add == nullptr) == (descriptor.Remove == nullptr),
				"component '" << descriptor.Name << "' has Add without Remove or Remove without Add");
			CHECK_MESSAGE((descriptor.Add == nullptr) == (descriptor.Has == nullptr),
				"component '" << descriptor.Name << "' has Add without Has or Has without Add");
		}

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Reflection: test values change every field")
	{
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		// Every registered component, checked against its own descriptor. The list is
		// verified against the registry below, so a component cannot be skipped.
		std::vector<std::string> checkedNames;
		CheckTestValues<Basalt::IDComponent>(checkedNames);
		CheckTestValues<Basalt::NameComponent>(checkedNames);
		CheckTestValues<Basalt::TagComponent>(checkedNames);
		CheckTestValues<Basalt::TransformComponent>(checkedNames);
		CheckTestValues<Basalt::RelationshipComponent>(checkedNames);
		CheckTestValues<Basalt::InactiveTag>(checkedNames);
		CheckTestValues<Basalt::WorldTransformComponent>(checkedNames);
		CheckTestValues<Basalt::CameraComponent>(checkedNames);
		CheckTestValues<Basalt::PostProcessComponent>(checkedNames);
		CheckTestValues<Basalt::MeshComponent>(checkedNames);
		CheckTestValues<Basalt::DirectionalLightComponent>(checkedNames);
		CheckTestValues<Basalt::PointLightComponent>(checkedNames);
		CheckTestValues<Basalt::SpotLightComponent>(checkedNames);
		CheckTestValues<Basalt::SkyLightComponent>(checkedNames);
		CheckTestValues<Basalt::RigidBodyComponent>(checkedNames);
		CheckTestValues<Basalt::BoxColliderComponent>(checkedNames);
		CheckTestValues<Basalt::SphereColliderComponent>(checkedNames);
		CheckTestValues<Basalt::CapsuleColliderComponent>(checkedNames);
		CheckTestValues<Basalt::MeshColliderComponent>(checkedNames);
		CheckTestValues<Basalt::CharacterControllerComponent>(checkedNames);
		CheckTestValues<Basalt::ScriptComponent>(checkedNames);
		CheckTestValues<Basalt::AudioSourceComponent>(checkedNames);
		CheckTestValues<Basalt::AudioListenerComponent>(checkedNames);
		CheckTestValues<Basalt::TextComponent>(checkedNames);
		CheckTestValues<Basalt::PrefabComponent>(checkedNames);

		// Self-verification: the checks above cover exactly the registered components.
		const auto all = ComponentRegistry::GetAll();
		REQUIRE_MESSAGE(checkedNames.size() == all.size(), "checked " << checkedNames.size() << " of " << all.size() << " components");
		for (const ComponentDescriptor& descriptor : all)
		{
			const bool checked = std::find(checkedNames.begin(), checkedNames.end(), descriptor.Name) != checkedNames.end();
			CHECK_MESSAGE(checked, "component '" << descriptor.Name << "' was registered but never checked");
		}

		ComponentRegistry::Shutdown();
	}
}
