// Scene tests, docs/design/13-Testing.md section 13.3: entity creation and
// the lookup functions of 05-ECS-Scene.md section 5.1.2, plus the name
// rules of section 5.2.2. The hierarchy, destroy, copy and serialization
// tests of the same section join this file with their milestones.

#include "Basalt/Scene/Scene.h"

#include "Common/TestEnvironment.h"

#include <doctest.h>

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
}
