// 07-Physics.md's own test table (section 7.11) and 13-Testing.md section 13.3's
// physics rows.
//
// These cases need no scene and no play session: the layer mapping is built
// from settings and read back through the filters Jolt is given, which is the
// whole of what `Physics: layer mapping` asks for.

#include "Basalt/Physics/PhysicsSystem.h"

#include "Basalt/Core/Result.h"
#include "Basalt/Physics/JoltLayers.h"
#include "Basalt/Physics/PhysicsSettingsJson.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/PhysicsTestHelpers.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <string>
#include <vector>

namespace
{
	// Jolt's allocator, type factory and assert hook are process globals that
	// 07-Physics.md section 7.2.1 has `Application` set up once per process. A
	// case that builds a `PhysicsSystem` needs them whether or not an Application
	// exists, and Jolt calls its allocator through a function pointer that is null
	// until `RegisterDefaultAllocator` has run -- so this guard is what keeps a
	// crash from looking like a physics bug. RAII, because a case that fails in the
	// middle must still leave the globals consistent for the next one.
	class JoltGlobals
	{
	public:
		JoltGlobals() { Basalt::PhysicsSystem::InitializeGlobal(); }
		~JoltGlobals() { Basalt::PhysicsSystem::ShutdownGlobal(); }
		JoltGlobals(const JoltGlobals&) = delete;
		JoltGlobals& operator=(const JoltGlobals&) = delete;
	};
} // namespace

TEST_SUITE("Unit")
{
	// 07-Physics.md section 7.11: layers Default, Static, A and B, with A
	// listing B but B not listing A.
	namespace
	{
		Basalt::Json::Document MakePhysicsDocument()
		{
			return Basalt::Json::Document::object({
				{ "Layers",     Basalt::Json::Document::array({ "Default", "Static", "A", "B" }) },
				{ "Collisions",
                 Basalt::Json::Document::object({ { "Default", Basalt::Json::Document::array({ "Default", "Static" }) },
						{ "Static", Basalt::Json::Document::array({ "Default" }) }, { "A", Basalt::Json::Document::array({ "B" }) },
						{ "B", Basalt::Json::Document::array() } })                              }
            });
		}
	} // namespace

	TEST_CASE("Physics: layer mapping")
	{
		JoltGlobals globals;

		Basalt::PhysicsSettings settings;
		const Basalt::Result<void> read = Basalt::ReadPhysicsSettings(MakePhysicsDocument(), settings);
		REQUIRE_MESSAGE(read.IsOk(), "the settings were refused: " << read.GetError().Message);

		// --- The named layers are the project's, in order ---
		CHECK_MESSAGE(settings.Layers.size() == 4, "the four layers were not read");
		REQUIRE_MESSAGE(settings.Layers.size() == 4, "the checks below index four layers");
		CHECK(settings.Layers[0] == "Default");
		CHECK(settings.Layers[1] == "Static");
		CHECK(settings.Layers[2] == "A");
		CHECK(settings.Layers[3] == "B");

		// --- The matrix is symmetric, which is what section 7.2.4 asks the
		// loader to do: A lists B, so B collides with A even though it does not
		// list A. ---
		CHECK_MESSAGE((settings.CollisionMask[2] & (1u << 3)) != 0, "A does not collide with B");
		CHECK_MESSAGE((settings.CollisionMask[3] & (1u << 2)) != 0, "B does not collide with A although it does not list it");

		// A collision system over those settings.
		Basalt::PhysicsSystem system{ nullptr, settings };
		const Basalt::Result<void> initialized = system.Initialize();
		REQUIRE_MESSAGE(initialized.IsOk(), "the physics system did not initialize: " << initialized.GetError().Message);

		// --- The encoding round-trips for every layer and both motion states ---
		for (uint32_t index = 0; index < settings.Layers.size(); ++index)
		{
			for (const bool moving : { false, true })
			{
				const uint32_t objectLayer = Basalt::MakePhysicsObjectLayer(index, moving);
				CAPTURE(settings.Layers[index]);
				CAPTURE(moving);
				CHECK_MESSAGE(Basalt::PhysicsObjectLayerIndex(objectLayer) == index, "the index did not survive");
				CHECK_MESSAGE(Basalt::PhysicsObjectLayerIsMoving(objectLayer) == moving, "the motion state did not survive");
				CHECK_MESSAGE(objectLayer == index * 2 + (moving ? 1u : 0u), "the object layer is not index * 2 + isMoving");
			}
		}

		// --- The filters are the ones the settings describe ---
		// Jolt's object layer is a uint16; the engine's is a uint32 so that no
		// Jolt type reaches a Basalt header.
		const auto objectLayer = [](uint32_t index, bool moving)
		{ return static_cast<JPH::ObjectLayer>(Basalt::MakePhysicsObjectLayer(index, moving)); };
		const Basalt::ObjectLayerPairFilterImpl pairFilter{ settings.CollisionMask };
		const Basalt::ObjectVsBroadPhaseFilter broadPhaseFilter{};
		const Basalt::BroadPhaseLayerMapping mapping{};

		// Static never collides with static, on any pair of layers.
		for (uint32_t a = 0; a < settings.Layers.size(); ++a)
		{
			for (uint32_t b = 0; b < settings.Layers.size(); ++b)
			{
				CAPTURE(settings.Layers[a]);
				CAPTURE(settings.Layers[b]);
				CHECK_MESSAGE(
					!pairFilter.ShouldCollide(objectLayer(a, false), objectLayer(b, false)), "two static bodies were said to collide");
			}
		}

		// A and B collide in both directions, whichever of them moves.
		const uint32_t a = static_cast<uint32_t>(system.GetLayerIndex("A"));
		const uint32_t b = static_cast<uint32_t>(system.GetLayerIndex("B"));
		const bool indicesAreTheProjects = a == 2;
		const bool bIsFourth = b == 3;
		REQUIRE_MESSAGE(indicesAreTheProjects, "A is not the third layer");
		REQUIRE_MESSAGE(bIsFourth, "B is not the fourth layer");
		CHECK(pairFilter.ShouldCollide(objectLayer(a, true), objectLayer(b, true)));
		CHECK(pairFilter.ShouldCollide(objectLayer(b, true), objectLayer(a, true)));
		CHECK(pairFilter.ShouldCollide(objectLayer(a, false), objectLayer(b, true)));
		CHECK(pairFilter.ShouldCollide(objectLayer(b, false), objectLayer(a, true)));

		// And Default and Static, which the project listed both ways round.
		CHECK(pairFilter.ShouldCollide(objectLayer(0, true), objectLayer(1, true)));
		CHECK(pairFilter.ShouldCollide(objectLayer(1, true), objectLayer(0, true)));
		// Static and A were never listed by either, so after symmetrisation they
		// still do not collide.
		CHECK_MESSAGE(
			!pairFilter.ShouldCollide(objectLayer(1, true), objectLayer(2, true)), "Static and A collide although neither lists the other");

		// The broadphase half of section 7.2.4: two layers, and a non-moving
		// object only ever meets a moving one.
		CHECK(mapping.GetNumBroadPhaseLayers() == Basalt::PhysicsBroadPhaseLayerCount);
		CHECK(mapping.GetBroadPhaseLayer(objectLayer(a, false)).GetValue() == 0);
		CHECK(mapping.GetBroadPhaseLayer(objectLayer(a, true)).GetValue() == 1);
		CHECK_MESSAGE(!broadPhaseFilter.ShouldCollide(objectLayer(a, false), JPH::BroadPhaseLayer{ 0 }),
			"a static object was said to collide with the non-moving broadphase layer");
		CHECK(broadPhaseFilter.ShouldCollide(objectLayer(a, false), JPH::BroadPhaseLayer{ 1 }));
		CHECK(broadPhaseFilter.ShouldCollide(objectLayer(a, true), JPH::BroadPhaseLayer{ 0 }));

		// The layer lookups a query mask is built from.
		CHECK(system.GetLayerIndex("B") == 3);
		CHECK(system.GetLayerIndex("Nowhere") == -1);
		const std::vector<std::string_view> someLayers{ "A", "Nowhere" };
		CHECK_MESSAGE(system.GetLayerMask(someLayers) == (1u << 2), "an unknown name was not skipped");
		const std::vector<std::string_view> both{ "Default", "Static" };
		CHECK_MESSAGE(system.GetLayerMask(both) == 0b11, "both bits were not set");

		system.Shutdown();
		// Shutting down twice is the idempotence section 7.2.5 asks for.
		system.Shutdown();
	}

	// 07-Physics.md section 7.2.1 hands Jolt's process globals to `Application`,
	// and a ctest run has no Application: every case is its own process, and the
	// Scene cases start a runtime that owns a `PhysicsSystem`. A system that
	// assumed somebody else had run `InitializeGlobal` dereferences a null factory
	// pointer, which reads as a segfault in a scene test with no physics in it --
	// so `PhysicsSystem::Initialize` brings the globals up itself, and this case,
	// which deliberately has no `JoltGlobals` guard, is what holds that.
	TEST_CASE("Physics: a scene runs physics without an application")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("NoApplicationScene");
		Basalt::Testing::MakeGround(scene);
		const Basalt::Entity box =
			Basalt::Testing::MakeBox(scene, "Box", { 0.0f, 5.0f, 0.0f }, { 0.5f, 0.5f, 0.5f }, Basalt::BodyType::Dynamic, 1.0f);

		const Basalt::Result<void> started = scene.OnRuntimeStart({});
		REQUIRE_MESSAGE(started.IsOk(), "the scene did not start: " << started.GetError().Message);
		REQUIRE_MESSAGE(scene.GetPhysics() != nullptr, "the scene owns no physics system");

		// A second of frames at 60 Hz: the box falls under gravity and lands on
		// the ground whose top face is at y = 0, so its centre comes to rest on
		// the box's own half-height rather than passing through it.
		for (int frame = 0; frame < 60; ++frame)
			scene.OnUpdateRuntime(Basalt::Timestep(Basalt::Testing::kDt));

		const float height = box.GetComponent<Basalt::TransformComponent>().Translation.y;
		CHECK_MESSAGE(height < 5.0f, "the box did not fall: y = " << height);
		CHECK_MESSAGE(Basalt::Testing::Within(height, 0.5f, 0.05f), "the box did not come to rest on the ground: y = " << height);

		// Stopping the scene is what takes Jolt's simulation down with it: the
		// system is shut down and released, so the next start builds a new one.
		scene.OnRuntimeStop();
		CHECK_MESSAGE(scene.GetPhysics() == nullptr, "the physics system survived the stop");
	}

	TEST_CASE("Physics: settings are clamped with one warning each")
	{
		JoltGlobals globals;

		Basalt::Json::Document document = Basalt::Json::Document::object({
			{ "FixedRate",       500 },
            { "MaxBodies",       10  },
            { "TempAllocatorMB", 0   },
            { "Nonsense",        1   }
        });

		Basalt::PhysicsSettings settings;
		const Basalt::Result<void> read = Basalt::ReadPhysicsSettings(document, settings);
		REQUIRE_MESSAGE(read.IsOk(), "the settings were refused: " << read.GetError().Message);

		Basalt::PhysicsSystem system{ nullptr, settings };
		const Basalt::Result<void> initialized = system.Initialize();
		REQUIRE_MESSAGE(initialized.IsOk(), "the physics system did not initialize: " << initialized.GetError().Message);

		// Section 7.2.3 step 1 clamps and warns; the settings it hands back are
		// the ones Jolt was built with.
		CHECK(system.GetSettings().FixedRate == 240);
		CHECK(system.GetSettings().MaxBodies == 1024);
		CHECK(system.GetSettings().TempAllocatorMB == 4);
		// Everything the document did not name kept its default.
		CHECK(system.GetSettings().MaxBodyPairs == 65536);
		CHECK(system.GetGravity().y == doctest::Approx(-9.81f));

		system.Shutdown();
	}
}
