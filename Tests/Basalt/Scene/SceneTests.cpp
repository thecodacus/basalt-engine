// Scene tests, docs/design/13-Testing.md section 13.3: entity creation and
// the lookup functions of 05-ECS-Scene.md section 5.1.2, the name rules of
// section 5.2.2, the hierarchy and transform tests of section 5.3, the
// destroy tests of section 5.7.2, and the copy and duplicate tests of
// section 5.4. The serializer's own tests are in
// Tests/Basalt/Serialization/SceneSerializerTests.cpp.

#include "Basalt/Scene/Scene.h"

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Reflection/ReflectMacros.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/gtx/transform.hpp>

#include <memory>
#include <string>
#include <vector>

using Basalt::ComponentDescriptor;
using Basalt::ComponentRegistry;
using Basalt::PatchResult;
using Basalt::PatchSource;
using Basalt::Result;
namespace Json = Basalt::Json;

namespace Basalt
{
	// One entity reference per component instance, the shape section 5.4.2
	// step 4 remaps. The engine's own entity-reference field,
	// Prefab.SourceEntity, names an entity inside a prefab asset and is
	// deliberately left alone by duplication, so the duplication test needs a
	// component that really does point into the scene.
	struct ReferenceTargetComponent
	{
		UUID Target = UUID::Invalid();
	};
	BS_REFLECT_COMPONENT(ReferenceTargetComponent, "ReferenceTarget", ComponentFlags::None, BS_FIELD(Target, FieldFlags::Default));
} // namespace Basalt

TEST_SUITE("Unit")
{
	TEST_CASE("Scene: Euler degrees follow the convention of 5.3.1")
	{
		// Section 5.3.1: q = AngleAxis(yaw, +Y) * AngleAxis(pitch, +X) * AngleAxis(roll, +Z),
		// in degrees, and the triple comes back out again.
		const std::pair<glm::vec3, glm::vec3> cases[] = {
			{ { 0.0f, 0.0f, 0.0f },      { 0.0f, 0.0f, 0.0f }      },
			{ { 30.0f, 45.0f, 0.0f },    { 30.0f, 45.0f, 0.0f }    },
			{ { -60.0f, 180.0f, 90.0f }, { -60.0f, 180.0f, 90.0f } },
			{ { 0.0f, -135.0f, 0.0f },   { 0.0f, -135.0f, 0.0f }   },
			{ { 10.0f, 0.0f, -170.0f },  { 10.0f, 0.0f, -170.0f }  },
		};

		for (const auto& [degrees, expected] : cases)
		{
			CAPTURE(degrees);
			const glm::quat fromSpec = glm::angleAxis(glm::radians(degrees.y), glm::vec3(0.0f, 1.0f, 0.0f)) *
				glm::angleAxis(glm::radians(degrees.x), glm::vec3(1.0f, 0.0f, 0.0f)) *
				glm::angleAxis(glm::radians(degrees.z), glm::vec3(0.0f, 0.0f, 1.0f));
			const glm::quat built = Basalt::QuatFromEulerDegrees(degrees);
			CHECK(glm::dot(built, fromSpec) == doctest::Approx(1.0f).epsilon(0.0001f));

			const glm::vec3 back = Basalt::EulerDegreesFromQuat(built);
			CHECK(back.x == doctest::Approx(expected.x).epsilon(0.001f));
			CHECK(back.y == doctest::Approx(expected.y).epsilon(0.001f));
			CHECK(back.z == doctest::Approx(expected.z).epsilon(0.001f));
		}
	}

	TEST_CASE("Scene: create entity has required components")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::Entity entity = scene.CreateEntity();

		CHECK(entity.IsValid());
		CHECK(entity.HasComponent<Basalt::IDComponent>());
		CHECK(entity.HasComponent<Basalt::NameComponent>());
		CHECK(entity.HasComponent<Basalt::TransformComponent>());
		CHECK(entity.HasComponent<Basalt::RelationshipComponent>());

		// Its UUID resolves through lookup (13-Testing.md section 13.3).
		Basalt::UUID uuid = entity.GetUUID();
		CHECK(uuid.IsValid());
		Basalt::Entity found = scene.FindEntityByUUID(uuid);
		CHECK(found == entity);

		// The default name is "Entity" (05-ECS-Scene.md section 5.2.2).
		CHECK(entity.GetName() == "Entity");
	}

	TEST_CASE("Scene: find by uuid name and tag")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		// Fixed UUIDs so the lookups below use known values
		// (13-Testing.md section 13.3); both are non-zero and outside the
		// reserved range (03-CoreSystems.md section 3.1.2).
		const Basalt::UUID alphaUuid{ 0x1b2c3d4e5f607182 }; // the section 5.2.2 example id
		const Basalt::UUID betaUuid{ 0x0f1e2d3c4b5a6978 };

		Basalt::Entity alpha = scene.CreateEntityWithUUID(alphaUuid, "Alpha");
		Basalt::Entity beta = scene.CreateEntityWithUUID(betaUuid, "Beta");
		Basalt::Entity gamma = scene.CreateEntity("Gamma");
		Basalt::Entity delta = scene.CreateEntity("Alpha"); // names need not be unique
		alpha.AddComponent<Basalt::TagComponent>().Tag = "Block";
		beta.AddComponent<Basalt::TagComponent>().Tag = "Block";
		gamma.AddComponent<Basalt::TagComponent>().Tag = "Prop";

		// UUID lookups (05-ECS-Scene.md section 5.1.2).
		CHECK(scene.FindEntityByUUID(alphaUuid) == alpha);
		CHECK_FALSE(scene.FindEntityByUUID(Basalt::UUID{ 0x12345 }).IsValid());

		// Name lookups: the first match in pre-order from the roots.
		CHECK(scene.FindEntityByName("Beta") == beta);
		CHECK_FALSE(scene.FindEntityByName("Missing").IsValid());
		std::vector<Basalt::Entity> alphas = scene.FindEntitiesByName("Alpha");
		REQUIRE(alphas.size() == 2);
		CHECK(alphas[0] == alpha);
		CHECK(alphas[1] == delta);

		// Tag lookups return entities in creation order (13-Testing.md
		// section 13.3); every entity here is a root, so pre-order from the
		// roots is creation order.
		std::vector<Basalt::Entity> blocks = scene.FindEntitiesByTag("Block");
		REQUIRE(blocks.size() == 2);
		CHECK(blocks[0] == alpha);
		CHECK(blocks[1] == beta);
		CHECK(scene.FindEntitiesByTag("Prop").size() == 1);
		CHECK(scene.FindEntitiesByTag("Nope").empty());
	}

	TEST_CASE("Scene: entity names are sanitized")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::Entity entity = scene.CreateEntity();

		// Creation applies the same rules (05-ECS-Scene.md section 5.7.1).
		CHECK(scene.CreateEntity("  New  ").GetName() == "New");

		// Trim and '/' replacement (section 5.2.2).
		entity.SetName("  Enemy/Spawn  ");
		CHECK(entity.GetName() == "Enemy_Spawn");

		// An all-whitespace name falls back to "Entity" (section 5.2.2).
		entity.SetName("   ");
		CHECK(entity.GetName() == "Entity");

		// Truncation to 256 bytes lands on a code-point boundary: the
		// 4-byte emoji starting at byte 255 crosses it and is dropped
		// whole, leaving the 255 'a' bytes.
		std::string crossing(255, 'a');
		crossing.append("\U0001F600");
		entity.SetName(crossing);
		CHECK(entity.GetName().size() == 255);
		CHECK(entity.GetName() == std::string(255, 'a'));

		// A name that fits in exactly 256 bytes is kept in full.
		std::string exact(252, 'b');
		exact.append("\U0001F600"); // 252 + 4 bytes: ends exactly at 256
		entity.SetName(exact);
		CHECK(entity.GetName().size() == 256);
		CHECK(entity.GetName() == exact);
	}

	TEST_CASE("Scene: reparent keeps world transform")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");

		// A child under a translated, rotated parent has a known world position
		// (13-Testing.md section 13.3). Transforms are set without holding a
		// component reference across a creation (AGENTS.md, Scene/ECS).
		Basalt::Entity parent = scene.CreateEntity("Parent");
		parent.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(2.0f, 1.0f, 0.0f);
		parent.GetComponent<Basalt::TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));

		Basalt::Entity child = scene.CreateEntity("Child", parent);
		child.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -1.0f);

		Basalt::Entity newParent = scene.CreateEntity("NewParent");
		newParent.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(-3.0f, 0.5f, 2.0f);

		const glm::vec3 worldBefore = glm::vec3(scene.GetWorldTransform(child)[3]);

		Basalt::Result<void> result = scene.SetParent(child, newParent);
		REQUIRE(result.IsOk());
		CHECK(child.GetParent() == newParent); // the reparent actually happened

		// The world position is unchanged (eps 1e-5, section 5.3.2).
		const glm::vec3 worldAfter = glm::vec3(scene.GetWorldTransform(child)[3]);
		CHECK(worldAfter.x == doctest::Approx(worldBefore.x));
		CHECK(worldAfter.y == doctest::Approx(worldBefore.y));
		CHECK(worldAfter.z == doctest::Approx(worldBefore.z));
	}

	TEST_CASE("Scene: reparent rejects cycles")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");

		// A chain root -> child -> grandchild. Reparenting the root under the
		// grandchild would close a cycle (13-Testing.md section 13.3).
		Basalt::Entity root = scene.CreateEntity("Root");
		Basalt::Entity child = scene.CreateEntity("Child", root);
		Basalt::Entity grandchild = scene.CreateEntity("Grandchild", child);

		Basalt::Result<void> result = scene.SetParent(root, grandchild);
		CHECK(result.IsError());

		// The hierarchy is unchanged: the root is still a root and the chain
		// root -> child -> grandchild is intact.
		CHECK_FALSE(root.GetParent().IsValid());
		CHECK(child.GetParent() == root);
		CHECK(grandchild.GetParent() == child);
		REQUIRE(scene.GetRootEntities().size() == 1);
		CHECK(scene.GetRootEntities()[0] == root.GetUUID());
	}

	TEST_CASE("Scene: transform propagation")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");

		// A parent at (1, 0, 0) rotated +90 degrees about Y, with a child at
		// local (0, 0, -1) (13-Testing.md section 13.3).
		Basalt::Entity parent = scene.CreateEntity("Parent");
		Basalt::Entity child = scene.CreateEntity("Child", parent);
		parent.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
		parent.GetComponent<Basalt::TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		child.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -1.0f);

		Basalt::TransformSystem::Update(scene);

		const glm::mat4 world = child.GetComponent<Basalt::WorldTransformComponent>().Matrix;

		// The world position is (0, 0, 0): rotY(90) maps (0, 0, -1) to
		// (-1, 0, 0), and the parent translation (1, 0, 0) brings it home.
		const glm::vec3 worldPosition = glm::vec3(world[3]);
		CHECK(worldPosition.x == doctest::Approx(0.0f));
		CHECK(worldPosition.y == doctest::Approx(0.0f));
		CHECK(worldPosition.z == doctest::Approx(0.0f));

		// The world matrix equals the hand-computed product
		// translate(1,0,0) * rotY(90) * translate(0,0,-1) (section 5.3.1); the
		// scales are (1,1,1) and the child rotation is the identity, so they drop
		// out of the translate * mat4_cast * scale composition.
		const glm::mat4 expected = glm::translate(glm::vec3(1.0f, 0.0f, 0.0f)) *
			glm::mat4_cast(parent.GetComponent<Basalt::TransformComponent>().Rotation) * glm::translate(glm::vec3(0.0f, 0.0f, -1.0f));
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				CHECK(world[column][row] == doctest::Approx(expected[column][row]));
			}
		}
	}

	TEST_CASE("Scene: deferred destroy invalidates entity immediately")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::Entity entity = scene.CreateEntity("Entity");
		// Section 5.7.2 defers only while the scene is running; an Edit scene
		// removes the subtree at once, so the deferral is asserted on a running
		// scene, which is the state this test is about.
		const Basalt::Result<void> started = scene.OnRuntimeStart({});
		CHECK(started.IsOk());

		// The destroy is deferred: the entity is queued, not removed yet.
		scene.DestroyEntity(entity);

		// It reports invalid immediately (05-ECS-Scene.md section 5.7.2 step
		// 2): the PendingDestroyTag is already on it.
		CHECK_FALSE(entity.IsValid());

		// Its storage still exists until the end-of-frame flush: the UUID map
		// holds the entity until FlushDestroyQueue removes it, so the count is
		// unchanged.
		CHECK(scene.GetEntityCount() == 1);

		// After the flush it is gone.
		scene.FlushDestroyQueue();
		CHECK(scene.GetEntityCount() == 0);
		CHECK_FALSE(entity.IsValid());
	}

	TEST_CASE("Scene: destroy removes descendants")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");

		// A 3-level hierarchy of 7 entities (13-Testing.md section 13.3): one
		// root, two children and four grandchildren.
		Basalt::Entity root = scene.CreateEntity("Root");
		Basalt::Entity childA = scene.CreateEntity("ChildA", root);
		Basalt::Entity childB = scene.CreateEntity("ChildB", root);
		Basalt::Entity grandchild1 = scene.CreateEntity("Grandchild1", childA);
		Basalt::Entity grandchild2 = scene.CreateEntity("Grandchild2", childA);
		Basalt::Entity grandchild3 = scene.CreateEntity("Grandchild3", childB);
		Basalt::Entity grandchild4 = scene.CreateEntity("Grandchild4", childB);

		const std::vector<Basalt::Entity> all = { root, childA, childB, grandchild1, grandchild2, grandchild3, grandchild4 };
		CHECK(scene.GetEntityCount() == 7);

		scene.DestroyEntity(root);

		// Destroying the root tags the whole subtree: every entity reports
		// invalid immediately (section 5.7.2 step 2).
		for (const Basalt::Entity& entity : all)
		{
			CHECK_FALSE(entity.IsValid());
		}

		// The flush removes all 7 from the scene.
		scene.FlushDestroyQueue();
		CHECK(scene.GetEntityCount() == 0);
		CHECK(scene.GetRootEntities().empty());
	}

	TEST_CASE("Scene: destroy twice is a no-op")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::Entity entity = scene.CreateEntity("Entity");
		// The pending-destroy warning belongs to the running path (section 5.7.2).
		const Basalt::Result<void> started = scene.OnRuntimeStart({});
		CHECK(started.IsOk());

		scene.DestroyEntity(entity); // first destroy: queued, now pending
		scene.DestroyEntity(entity); // second: already pending, so a no-op

		// Exactly one Warn names the entity (section 5.7.2 step 1).
		int alreadyDestroyed = 0;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Warn))
		{
			if (record.Message.find("already destroyed") != std::string::npos)
			{
				++alreadyDestroyed;
			}
		}
		CHECK(alreadyDestroyed == 1);

		// Nothing else happened: the entity was queued once and is still
		// pending, not destroyed a second time over.
		CHECK(scene.GetEntityCount() == 1);
	}
	TEST_CASE("Scene: copy is deep and equal")
	{
		Basalt::Testing::TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();

		auto source = std::make_shared<Basalt::Scene>("CopySource");
		Basalt::Entity root = source->CreateEntity("Root");
		Basalt::Entity child = source->CreateEntity("Child", root);
		root.SetActive(false); // exercises the Active key and the InactiveTag

		// Every registered component the file does not carry as a header key,
		// filled with the registry's own test values (03 section 3.10.3).
		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			if (Basalt::SceneSerializer::IsEntityLevelComponent(descriptor.Name))
			{
				continue;
			}
			// Add asserts when the component is already there, and Transform is
			// one of the components every entity carries (section 5.2.1).
			void* component = nullptr;
			if (descriptor.Has(root))
			{
				component = descriptor.TryGet(root);
			}
			else
			{
				component = descriptor.Add(root);
			}
			if (component == nullptr)
			{
				continue; // a tag component carries no fields
			}
			const Result<PatchResult> patched =
				ComponentRegistry::ApplyPatch(descriptor, component, ComponentRegistry::GetTestValues(descriptor), PatchSource::Internal);
			REQUIRE_MESSAGE(patched.IsOk(), "the test values of '" << descriptor.Name << "' were rejected");
		}
		child.GetOrAddComponent<Basalt::TagComponent>().Tag = "ChildTag";

		const Json::Document before = Basalt::SceneSerializer::Serialize(*source);

		const std::shared_ptr<Basalt::Scene> copy = Basalt::Scene::Copy(source);
		REQUIRE_MESSAGE(copy != nullptr, "Scene::Copy returned null");
		CHECK(copy->GetName() == "CopySource");
		CHECK(copy->GetEntityCount() == source->GetEntityCount());
		CHECK(copy->GetRootEntities() == source->GetRootEntities());
		// The guarantee of section 5.4.1: the two scenes serialize the same.
		CHECK(Basalt::SceneSerializer::Serialize(*copy) == before);

		// Modifying the copy leaves the source alone: nothing in the copy is a
		// reference into it.
		Basalt::Entity copyChild = copy->FindEntityByUUID(child.GetUUID());
		copyChild.SetName("Renamed");
		copyChild.GetComponent<Basalt::TagComponent>().Tag = "Changed";
		copy->CreateEntity("Extra");

		CHECK(Basalt::SceneSerializer::Serialize(*source) == before);
		CHECK(copy->FindEntityByName("Renamed").IsValid());
		CHECK_FALSE(source->FindEntityByName("Renamed").IsValid());
		CHECK(child.GetComponent<Basalt::TagComponent>().Tag == "ChildTag");
		CHECK(copy->GetEntityCount() == source->GetEntityCount() + 1);

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Scene: duplicate remaps internal entity refs")
	{
		Basalt::Testing::TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();
		ComponentRegistry::Register<Basalt::ReferenceTargetComponent>();

		Basalt::Scene scene("DuplicateScene");
		Basalt::Entity outside = scene.CreateEntity("Outside");
		Basalt::Entity root = scene.CreateEntity("Root");
		Basalt::Entity child = scene.CreateEntity("Child", root);
		Basalt::Entity grandchild = scene.CreateEntity("Grandchild", child);

		root.GetOrAddComponent<Basalt::ReferenceTargetComponent>().Target = child.GetUUID();
		grandchild.GetOrAddComponent<Basalt::ReferenceTargetComponent>().Target = outside.GetUUID();

		Basalt::Entity duplicate = scene.DuplicateEntity(root);
		REQUIRE_MESSAGE(duplicate.IsValid(), "DuplicateEntity returned an invalid entity");
		CHECK(duplicate.GetUUID() != root.GetUUID());
		CHECK(duplicate.GetName() == "Root (2)");

		// The reference to an entity inside the subtree now names the duplicate's
		// own child (section 5.4.2 step 4).
		std::vector<Basalt::Entity> children = duplicate.GetChildren();
		REQUIRE_MESSAGE(children.size() == 1, "the duplicate has " << children.size() << " children");
		CHECK(children.front().GetName() == "Child");
		CHECK(children.front().GetUUID() != child.GetUUID());
		CHECK(duplicate.GetComponent<Basalt::ReferenceTargetComponent>().Target == children.front().GetUUID());

		// The reference to an entity outside the subtree is untouched, and so is
		// the descendant that holds it.
		std::vector<Basalt::Entity> grandchildren = children.front().GetChildren();
		REQUIRE_MESSAGE(grandchildren.size() == 1, "the duplicated child has " << grandchildren.size() << " children");
		Basalt::Entity duplicateGrandchild = grandchildren.front();
		CHECK(duplicateGrandchild.GetName() == "Grandchild");
		CHECK(duplicateGrandchild.GetComponent<Basalt::ReferenceTargetComponent>().Target == outside.GetUUID());

		// The original still points where it did.
		CHECK(root.GetComponent<Basalt::ReferenceTargetComponent>().Target == child.GetUUID());

		ComponentRegistry::Shutdown();
	}

	TEST_CASE("Scene: set sibling index reorders roots and children")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("SiblingScene");

		// Three roots and three children of the middle one, so the same call has
		// to work on both lists (05-ECS-Scene.md section 5.3.2).
		Basalt::Entity first = scene.CreateEntity("First");
		Basalt::Entity second = scene.CreateEntity("Second");
		Basalt::Entity third = scene.CreateEntity("Third");
		scene.CreateEntity("A", second);
		scene.CreateEntity("B", second);
		Basalt::Entity childC = scene.CreateEntity("C", second);

		std::vector<Basalt::UUID> roots = scene.GetRootEntities();
		std::vector<Basalt::UUID> expectedRoots{ third.GetUUID(), first.GetUUID(), second.GetUUID() };
		Result<void> moved = scene.SetSiblingIndex(third, 0);
		REQUIRE(moved.IsOk());
		CHECK(scene.GetRootEntities() == expectedRoots);

		// The first root is now in the middle.
		moved = scene.SetSiblingIndex(first, 1);
		REQUIRE(moved.IsOk());
		expectedRoots = { third.GetUUID(), first.GetUUID(), second.GetUUID() };
		CHECK(scene.GetRootEntities() == expectedRoots);

		// An index past the end means last, not an error and not a position before
		// the siblings that follow (05-ECS-Scene.md section 5.3.2).
		moved = scene.SetSiblingIndex(third, 99);
		REQUIRE(moved.IsOk());
		expectedRoots = { first.GetUUID(), second.GetUUID(), third.GetUUID() };
		CHECK(scene.GetRootEntities() == expectedRoots);

		// Moving an entity onto its own index changes nothing.
		moved = scene.SetSiblingIndex(second, 1);
		REQUIRE(moved.IsOk());
		CHECK(scene.GetRootEntities() == expectedRoots);

		moved = scene.SetSiblingIndex(childC, 0);
		REQUIRE(moved.IsOk());
		std::vector<Basalt::Entity> children = second.GetChildren();
		REQUIRE_MESSAGE(children.size() == 3, "the parent has " << children.size() << " children");
		CHECK(children[0].GetName() == "C");
		CHECK(children[1].GetName() == "A");
		CHECK(children[2].GetName() == "B");

		// The child order is the order the serializer writes entities in
		// (05-ECS-Scene.md section 5.5.1).
		const Json::Document document = Basalt::SceneSerializer::Serialize(scene);
		const Json::Document* entities = Json::FindMember(document, "Entities");
		REQUIRE_MESSAGE(entities != nullptr, "the scene document has no Entities");
		const bool sixEntities = entities->is_array() && entities->size() == 6;
		REQUIRE_MESSAGE(sixEntities, "the scene document holds " << (*entities).size() << " entities");
		std::vector<std::string> names;
		for (const Json::Document& entity : *entities)
		{
			const Json::Document* name = Json::FindMember(entity, "Name");
			REQUIRE_MESSAGE(name != nullptr, "an entity has no Name");
			const Result<std::string> decoded = Json::ToString(*name, "test");
			REQUIRE(decoded.IsOk());
			names.push_back(decoded.GetValue());
		}
		// Pre-order: First, Second with its reordered children, Third.
		const std::vector<std::string> expectedNames{ "First", "Second", "C", "A", "B", "Third" };
		REQUIRE_MESSAGE(names.size() == expectedNames.size(), "the document holds " << names.size() << " entity names");
		for (size_t index = 0; index < expectedNames.size(); ++index)
		{
			CHECK(names[index] == expectedNames[index]);
		}

		// A new root goes to the end of the root list, and the index of an existing
		// root counts the roots alone: not the entities the serializer writes.
		Basalt::Entity stranger = scene.CreateEntity("Stranger");
		moved = scene.SetSiblingIndex(stranger, 0);
		REQUIRE(moved.IsOk());
		expectedRoots = { stranger.GetUUID(), first.GetUUID(), second.GetUUID(), third.GetUUID() };
		CHECK(scene.GetRootEntities() == expectedRoots);
	}
}
