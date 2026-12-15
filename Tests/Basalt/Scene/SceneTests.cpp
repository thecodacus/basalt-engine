// Scene tests, docs/design/13-Testing.md section 13.3: entity creation and
// the lookup functions of 05-ECS-Scene.md section 5.1.2, the name rules of
// section 5.2.2, and the hierarchy and transform tests of section 5.3. The
// destroy, copy and serialization tests join this file with their milestones.

#include "Basalt/Scene/Scene.h"

#include "Basalt/Scene/TransformSystem.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/gtx/transform.hpp>

TEST_SUITE("Unit")
{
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
}
