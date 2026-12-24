// The inspector's component menu: Reset, Copy Component and Paste Component Values,
// docs/design/10-Editor.md section 10.3.4.
//
// All three are one JSON patch of a component's writable fields written through
// SetComponentFieldsCommand, so what these tests cover is the patch itself: that a
// reset carries the declared defaults of every writable field, and that a copy carries
// the values the component held at the moment of the copy.

#include "Editor/Commands/ComponentClipboard.h"

#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/Commands/ComponentCommands.h"
#include "Editor/EditorContext.h"

#include <doctest.h>
#include <glm/gtc/type_ptr.hpp>

#include <memory>

using Basalt::ComponentRegistry;
using Basalt::CreateRef;
using Basalt::CreateScope;
using Basalt::Entity;
using Basalt::FieldDescriptor;
using Basalt::FieldFlags;
using Basalt::FieldType;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::Editor::ComponentClipboard;
using Basalt::Editor::EditorCommand;
using Basalt::Editor::EditorContext;
using Basalt::Editor::SetComponentFieldsCommand;
using Basalt::Editor::WritableFieldPatch;
using Basalt::Json::Document;

namespace
{
	void InitializeRegistry()
	{
		static const bool once = []
		{
			ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;
	}

	const Basalt::ComponentDescriptor& Describe(const char* name)
	{
		InitializeRegistry();
		const Basalt::ComponentDescriptor* found = ComponentRegistry::FindByName(name);
		REQUIRE_MESSAGE(found != nullptr, "the registry has no component named that");
		return *found;
	}

	// An entity with the component the reset is tested on, in a context of its own.
	struct ComponentFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };

		ComponentFixture()
		{
			InitializeRegistry();
			Ref<Scene> scene = CreateRef<Scene>("ClipboardScene");
			Entity entity = scene->CreateEntity("Box");
			entity.GetOrAddComponent<Basalt::BoxColliderComponent>();
			Context.SetEditScene(scene);
		}

		Entity Target() { return Context.GetEditScene()->FindEntityByName("Box"); }
	};
} // namespace

TEST_SUITE_BEGIN("Editor");
TEST_CASE("Editor: a component's patch names every field it can write")
{
	const Basalt::ComponentDescriptor& collider = Describe("BoxCollider");
	const Document patch = WritableFieldPatch(collider, nullptr);

	for (const FieldDescriptor& field : collider.Fields)
	{
		const bool writable = (field.Flags & FieldFlags::ReadOnly) != FieldFlags::ReadOnly && field.Type != FieldType::Custom &&
			field.DefaultValue != nullptr;
		// A read-only field in a patch is refused whole (03-CoreSystems.md section
		// 3.10.3), and a Custom field holds no FieldValue, so neither can be named.
		CHECK_MESSAGE(patch.contains(field.Name) == writable, "the patch should name a field exactly when it can reset it");
	}

	// A box defaults to half a metre, not to the origin: the values come from the
	// component's declaration.
	CHECK(patch["HalfExtents"] == Document::array({ 0.5, 0.5, 0.5 }));
	CHECK(patch["Friction"] == doctest::Approx(0.5));
}

TEST_CASE_FIXTURE(ComponentFixture, "Editor: resetting a component writes the declared defaults and undoes")
{
	Entity entity = Target();
	Basalt::BoxColliderComponent& collider = entity.GetComponent<Basalt::BoxColliderComponent>();
	collider.HalfExtents = { 2.0f, 3.0f, 4.0f };
	collider.Friction = 9.0f;

	const Basalt::ComponentDescriptor& descriptor = Describe("BoxCollider");
	Basalt::Scope<EditorCommand> command =
		CreateScope<SetComponentFieldsCommand>(entity.GetUUID(), descriptor.Name, WritableFieldPatch(descriptor, nullptr));
	REQUIRE(command->Execute(Context).IsOk());

	CHECK(collider.HalfExtents.x == doctest::Approx(0.5f));
	CHECK(collider.HalfExtents.z == doctest::Approx(0.5f));
	CHECK(collider.Friction == doctest::Approx(0.5f));

	// Undo puts the values back, because the command captured them before it wrote.
	REQUIRE(command->Undo(Context).IsOk());
	CHECK(collider.HalfExtents.x == doctest::Approx(2.0f));
	CHECK(collider.Friction == doctest::Approx(9.0f));
}

TEST_CASE("Editor: a copied component's values paste onto that component and no other")
{
	const Basalt::ComponentDescriptor& collider = Describe("BoxCollider");
	Basalt::BoxColliderComponent source;
	source.HalfExtents = { 1.5f, 1.5f, 1.5f };

	ComponentClipboard::Clear();
	CHECK_FALSE(ComponentClipboard::Holds("BoxCollider"));

	ComponentClipboard::Copy(collider, &source);
	CHECK(ComponentClipboard::Holds("BoxCollider"));
	// Section 10.3.4 offers Paste Component Values only while the clipboard holds the
	// same component type, so another component's name is not held.
	CHECK_FALSE(ComponentClipboard::Holds("MeshRenderer"));
	CHECK(ComponentClipboard::Patch()["HalfExtents"] == Document::array({ 1.5, 1.5, 1.5 }));

	// The copy holds the values as they were at the time of the copy.
	source.HalfExtents = { 9.0f, 9.0f, 9.0f };
	CHECK(ComponentClipboard::Patch()["HalfExtents"] == Document::array({ 1.5, 1.5, 1.5 }));

	// Pasting through the command writes them onto a component that had other values.
	Basalt::BoxColliderComponent target;
	target.HalfExtents = { 0.25f, 0.25f, 0.25f };
	Document paste = ComponentClipboard::Patch();
	REQUIRE(ComponentRegistry::ApplyPatch(Describe("BoxCollider"), &target, paste, Basalt::PatchSource::Editor).IsOk());
	CHECK(target.HalfExtents.x == doctest::Approx(1.5f));

	ComponentClipboard::Clear();
	CHECK_FALSE(ComponentClipboard::Holds("BoxCollider"));
	CHECK(ComponentClipboard::Patch().empty());
}
TEST_SUITE_END;
