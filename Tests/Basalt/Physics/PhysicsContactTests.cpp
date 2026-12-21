// 07-Physics.md section 7.2's `PhysicsContactEvent`, section 7.3.5's synthetic exit
// and section 7.4.4's contact dispatch, which is what M12.4's three named cases ask
// for: `Physics: contact pairing`, `Physics: triggers report enter and exit` and
// `Physics: destroyed entity contacts are skipped`.
//
// The first two drive a `PhysicsSystem` alone and read `ConsumeContactEvents`. The
// third goes through `ScriptEngine::DispatchContactEvents`, because dropping an
// event addressed to an entity that does not exist is the scripting rule of
// 09-Scripting.md section 9.3.4 rather than a physics one.

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Physics/PhysicsContacts.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptSessionSettings.h"
#include "Common/PhysicsTestHelpers.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"
#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using Basalt::Testing::CloseTo;
using Basalt::Testing::ContactFieldOf;
using Basalt::Testing::JoltGlobals;
using Basalt::Testing::kDt;
using Basalt::Testing::kGravity;
using Basalt::Testing::LogNumberOf;
using Basalt::Testing::MakeBox;
using Basalt::Testing::MakeGround;
using Basalt::Testing::ReadScriptLog;
using Basalt::Testing::RecordingScriptAssets;
using Basalt::Testing::Within;

namespace
{
	// Section 7.2's two events per contact, counted by what the event is addressed to
	// and what it says.
	size_t CountEvents(
		std::span<const Basalt::PhysicsContactEvent> events, const Basalt::UUID& entity, Basalt::PhysicsContactEvent::EventType type)
	{
		size_t count = 0;
		for (const Basalt::PhysicsContactEvent& event : events)
		{
			if (event.EntityA == entity && event.Type == type) ++count;
		}
		return count;
	}

	// Every event addressed to an entity, of whatever kind.
	size_t CountFor(std::span<const Basalt::PhysicsContactEvent> events, const Basalt::UUID& entity)
	{
		size_t count = 0;
		for (const Basalt::PhysicsContactEvent& event : events)
		{
			if (event.EntityA == entity) ++count;
		}
		return count;
	}

	size_t CountType(std::span<const Basalt::PhysicsContactEvent> events, Basalt::PhysicsContactEvent::EventType type)
	{
		size_t count = 0;
		for (const Basalt::PhysicsContactEvent& event : events)
		{
			if (event.Type == type) ++count;
		}
		return count;
	}

	std::vector<std::string> ReadLog(const Basalt::Scripting::ScriptEngine& engine, const Basalt::Entity& entity)
	{
		return ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, entity));
	}

	bool Contains(const std::vector<std::string>& values, const std::string& needle)
	{
		return std::find(values.begin(), values.end(), needle) != values.end();
	}

	std::string Joined(const std::vector<std::string>& values)
	{
		std::string text;
		for (const std::string& value : values)
		{
			if (!text.empty()) text += ", ";
			text += value;
		}
		return text;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Physics: contact pairing")
	{
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Contacts");
		Basalt::PhysicsSettings settings;
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		const Basalt::Entity ground = MakeGround(*scene);

		// A compound: a box child and a sphere child hanging under the entity's
		// origin. Section 7.4.4 pairs bodies, not sub-shapes, so a compound resting
		// on the ground through both of its children is one pair and reports one
		// enter -- which is what this case is about.
		Basalt::Entity compound = scene->CreateEntity("Compound");
		compound.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
		Basalt::RigidBodyComponent& body = compound.AddComponent<Basalt::RigidBodyComponent>();
		body.Type = Basalt::BodyType::Dynamic;
		body.Mass = 2.0f;
		body.LinearDamping = 0.0f;
		body.AngularDamping = 0.0f;

		Basalt::BoxColliderComponent& box = compound.AddComponent<Basalt::BoxColliderComponent>();
		box.HalfExtents = glm::vec3(0.5f, 0.25f, 0.5f);
		box.Offset = glm::vec3(0.0f, 0.5f, 0.0f);
		box.Restitution = 0.0f;

		Basalt::SphereColliderComponent& sphere = compound.AddComponent<Basalt::SphereColliderComponent>();
		sphere.Radius = 0.25f;
		sphere.Offset = glm::vec3(0.0f, -0.25f, 0.0f);
		sphere.Restitution = 0.0f;

		physics.CreateBodiesForScene();
		REQUIRE_MESSAGE(physics.GetBodyCount() == 2, "the ground and the compound did not both get a body");

		// The sphere is 3.25 m below the ground's top face at the start and the body
		// is dynamic, so the first contact is about 0.79 s in.
		std::vector<Basalt::PhysicsContactEvent> entered;
		bool landed = false;
		for (int step = 0; step < 180 && !landed; ++step)
		{
			physics.FixedStep(kDt);
			const std::vector<Basalt::PhysicsContactEvent> events = physics.ConsumeContactEvents();
			for (const Basalt::PhysicsContactEvent& event : events)
			{
				if (event.Type == Basalt::PhysicsContactEvent::EventType::CollisionEnter) entered.push_back(event);
			}
			landed = CountType(entered, Basalt::PhysicsContactEvent::EventType::CollisionEnter) >= 2;
		}
		REQUIRE_MESSAGE(landed, "the compound never reached the ground");

		// Section 7.2's two events per contact: one addressed to each entity, each
		// naming the other. Section 13.3's `Physics: contact pairing` is about exactly
		// this -- the pair, not the sub-shapes -- so the compound gets one enter even
		// though two of its children are in contact with the ground.
		CHECK_MESSAGE(CountEvents(entered, compound.GetUUID(), Basalt::PhysicsContactEvent::EventType::CollisionEnter) == 1,
			"the compound did not get exactly one collision enter");
		CHECK_MESSAGE(CountEvents(entered, ground.GetUUID(), Basalt::PhysicsContactEvent::EventType::CollisionEnter) == 1,
			"the ground did not get exactly one collision enter");

		const Basalt::PhysicsContactEvent forCompound = *std::find_if(entered.begin(), entered.end(),
			[&compound](const Basalt::PhysicsContactEvent& event) { return event.EntityA == compound.GetUUID(); });
		CHECK(forCompound.EntityB == ground.GetUUID());
		// The normal points from the other body towards the receiver: the ground is
		// under the compound, so it points up.
		CHECK_MESSAGE(CloseTo(forCompound.Normal.y, 1.0f, 1e-3f), "the enter normal does not point away from the ground it touched");
		CHECK_MESSAGE(forCompound.Impulse >= 0.0f, "the impulse estimate is negative");
		// Section 7.4.4's point is the contact point on the ground's child that the
		// manifold reported, which is under the compound and on the ground's top face.
		CHECK_MESSAGE(CloseTo(forCompound.Point.y, 0.0f, 0.05f), "the contact point is not on the ground's top face");

		// The point and the normal are the same for both events of a pair, up to the
		// sign of the normal.
		const Basalt::PhysicsContactEvent forGround = *std::find_if(entered.begin(), entered.end(),
			[&ground](const Basalt::PhysicsContactEvent& event) { return event.EntityA == ground.GetUUID(); });
		CHECK(forGround.Normal == -forCompound.Normal);
		CHECK(forGround.Impulse == forCompound.Impulse);

		// Section 7.3.5 step 2: destroying one entity reports one exit -- the one
		// addressed to the entity that survived -- in the same frame, without another
		// simulation step.
		const std::vector<Basalt::PhysicsContactEvent> discarded = physics.ConsumeContactEvents();
		CHECK_MESSAGE(discarded.empty(), "the landing left events behind after the checks above");
		physics.DestroyBody(compound);
		const std::vector<Basalt::PhysicsContactEvent> exits = physics.ConsumeContactEvents();
		CHECK_MESSAGE(CountEvents(exits, ground.GetUUID(), Basalt::PhysicsContactEvent::EventType::CollisionExit) == 1,
			"destroying the compound did not report exactly one exit to the ground");
		CHECK_MESSAGE(CountEvents(exits, compound.GetUUID(), Basalt::PhysicsContactEvent::EventType::CollisionExit) == 0,
			"the destroyed entity got an exit of its own");
		CHECK_MESSAGE(exits.size() == 1, "a destroyed body reported more than the one exit it owes");
		CHECK_MESSAGE(
			exits.front().Type == Basalt::PhysicsContactEvent::EventType::CollisionExit, "the synthetic exit is not a collision exit");

		// Section 7.4.4 step 2: Jolt still reports the pairs of the body that was
		// destroyed when the simulation next runs. The pair is gone from the counts,
		// so nothing is reported a second time.
		physics.FixedStep(kDt);
		const std::vector<Basalt::PhysicsContactEvent> after = physics.ConsumeContactEvents();
		CHECK_MESSAGE(CountEvents(after, ground.GetUUID(), Basalt::PhysicsContactEvent::EventType::CollisionExit) == 0,
			"the destroyed body's pair was reported again after the destroy");

		// Section 7.2's contract: consuming empties the queue.
		CHECK_MESSAGE(physics.ConsumeContactEvents().empty(), "consuming contact events did not empty the queue");
	}

	TEST_CASE("Physics: triggers report enter and exit")
	{
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Triggers");
		Basalt::PhysicsSettings settings;
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		// A sensor volume spanning y in [-2, 2] and a ball that falls straight
		// through it. The volume is built first so that the ball is the younger of
		// the two and section 7.4.4 step 5's order is the one the test reads.
		Basalt::Entity volume = scene->CreateEntity("Volume");
		volume.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		Basalt::RigidBodyComponent& volumeBody = volume.AddComponent<Basalt::RigidBodyComponent>();
		volumeBody.Type = Basalt::BodyType::Static;
		volumeBody.IsTrigger = true;
		Basalt::BoxColliderComponent& volumeShape = volume.AddComponent<Basalt::BoxColliderComponent>();
		volumeShape.HalfExtents = glm::vec3(5.0f, 2.0f, 5.0f);

		constexpr float kStartY = 5.0f;
		const Basalt::Entity ball =
			MakeBox(*scene, "Ball", glm::vec3(0.0f, kStartY, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);

		physics.CreateBodiesForScene();
		REQUIRE_MESSAGE(physics.GetBodyCount() == 2, "the volume and the ball did not both get a body");

		// The fall is recorded step by step, so the same run can say when the ball
		// entered, when it left and how far it fell in between.
		std::vector<Basalt::PhysicsContactEvent> events;
		int enterStep = -1;
		int exitStep = -1;
		for (int step = 1; step <= 200; ++step)
		{
			physics.FixedStep(kDt);
			const std::vector<Basalt::PhysicsContactEvent> frame = physics.ConsumeContactEvents();
			for (const Basalt::PhysicsContactEvent& event : frame)
			{
				if (event.EntityA == ball.GetUUID())
				{
					if (event.Type == Basalt::PhysicsContactEvent::EventType::TriggerEnter && enterStep < 0) enterStep = step;
					if (event.Type == Basalt::PhysicsContactEvent::EventType::TriggerExit && exitStep < 0) exitStep = step;
				}
				events.push_back(event);
			}
			if (exitStep > 0) break;
		}

		REQUIRE_MESSAGE(enterStep > 0, "the ball never entered the volume");
		REQUIRE_MESSAGE(exitStep > 0, "the ball never left the volume");
		CHECK_MESSAGE(CountFor(events, ball.GetUUID()) == 2, "the ball got more than one trigger enter and one trigger exit");
		// Section 7.2: a sensor reports a trigger event, not a collision event, and it
		// does so for both bodies of the pair.
		CHECK_MESSAGE(
			CountType(events, Basalt::PhysicsContactEvent::EventType::CollisionEnter) == 0, "a sensor reported a collision event");
		CHECK_MESSAGE(CountFor(events, volume.GetUUID()) == 2, "the sensor itself did not get its trigger enter and trigger exit");

		// Section 7.4.4's enter carries the contact: the normal points from the
		// volume towards the ball, which is above it on the way down and below it on
		// the way out, so the two normals point away from each other.
		const Basalt::PhysicsContactEvent enter = *std::find_if(events.begin(), events.end(),
			[](const Basalt::PhysicsContactEvent& event) { return event.Type == Basalt::PhysicsContactEvent::EventType::TriggerEnter; });
		const Basalt::PhysicsContactEvent exit = *std::find_if(events.begin(), events.end(),
			[](const Basalt::PhysicsContactEvent& event) { return event.Type == Basalt::PhysicsContactEvent::EventType::TriggerExit; });
		CHECK_MESSAGE(enter.Impulse >= 0.0f, "the trigger enter's impulse estimate is negative");
		// Section 7.4.4's exit carries no contact at all.
		const bool noContact = exit.Point == glm::vec3{ 0.0f } and exit.Normal == glm::vec3{ 0.0f } and exit.Impulse == 0.0f;
		CHECK_MESSAGE(noContact, "a trigger exit carried a contact with it");

		// "The body's motion is unaffected": a sensor generates no impulse, so the
		// fall is the free fall of section 7.11 -- the ball is at the height free fall
		// predicts on the step it left the volume, and it is still falling after it.
		// The exit is reported when Jolt next sees the pair, which is up to one step
		// after the ball has actually passed the volume's bottom face, and one step of
		// fall at this speed is 0.16 m. The tolerance covers that and nothing more: a
		// sensor that pushed back would move the ball by far more.
		const int leaveStep = exitStep;
		const float freeFall = kGravity * kDt * kDt * static_cast<float>(leaveStep) * (static_cast<float>(leaveStep) + 1.0f) * 0.5f;
		// Free fall describes the centre of the ball from the first step, and the exit
		// happens when its top face passes the volume's bottom face -- which is where
		// free fall has it by then. No offset is added.
		const float expectedY = kStartY - freeFall;
		CHECK_MESSAGE(
			CloseTo(ball.GetComponent<Basalt::TransformComponent>().Translation.y, expectedY, 0.2f), "the sensor changed the ball's fall");
		const Basalt::Result<glm::vec3> velocity = physics.GetLinearVelocity(ball);
		REQUIRE_MESSAGE(velocity.IsOk(), "the ball has no body");
		CHECK_MESSAGE(velocity.GetValue().y < 0.0f, "the ball stopped falling inside the sensor");
	}

	TEST_CASE("Physics: destroyed entity contacts are skipped")
	{
		Basalt::Testing::TestEnvironment env;
		JoltGlobals globals;

		RecordingScriptAssets assets;
		Basalt::Scripting::ScriptEngine engine;
		Basalt::RuntimeContext context;
		context.Assets = &assets;
		context.Scripts = &engine;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Destroyed");

		// Three bodies that touch: `Victim` between `Left` and `Right`, one on each
		// side. Each gets a script of its own -- the recording table lives on the class
		// table (09-Scripting.md section 9.3.4), so two entities sharing a class would
		// record into one table.
		const Basalt::AssetHandle victimScript = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0xC01), "Victim.lua");
		const Basalt::AssetHandle leftScript = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0xC02), "Left.lua");
		const Basalt::AssetHandle rightScript = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0xC03), "Right.lua");

		// `Left` and `Right` reach 5 cm into `Victim`'s sides and are four times as
		// deep in z, so both contacts exist from the first step and the victim is
		// pressed along x rather than resting on either of them.
		Basalt::Entity left =
			MakeBox(*scene, "Left", glm::vec3(-1.45f, 0.25f, 0.0f), glm::vec3(0.5f, 0.5f, 2.0f), Basalt::BodyType::Static);
		Basalt::Entity right =
			MakeBox(*scene, "Right", glm::vec3(1.45f, 0.25f, 0.0f), glm::vec3(0.5f, 0.5f, 2.0f), Basalt::BodyType::Static);
		Basalt::Entity victim =
			MakeBox(*scene, "Victim", glm::vec3(0.0f, 0.25f, 0.0f), glm::vec3(1.0f, 0.25f, 1.0f), Basalt::BodyType::Dynamic);

		// `Entity::AddComponent` is not const, so the entities go in by value -- an
		// `Entity` is a handle and a scene pointer.
		const auto scriptEntity = [](Basalt::Entity entity, const Basalt::AssetHandle script, std::string_view name)
		{
			Basalt::ScriptComponent& component = entity.AddComponent<Basalt::ScriptComponent>();
			component.Script = script;
			component.Properties["Name"] = std::string{ name };
		};
		scriptEntity(left, leftScript, "Left");
		scriptEntity(right, rightScript, "Right");
		scriptEntity(victim, victimScript, "Victim");

		Basalt::Scripting::ScriptSessionSettings sessionSettings;
		REQUIRE_MESSAGE(engine.BeginSession(sessionSettings).IsOk(), "the session did not start");
		REQUIRE_MESSAGE(scene->OnRuntimeStart(context).IsOk(), "the scene did not start");

		// Section 7.2.2: the running scene owns the system, so this case drives the
		// one the scene created rather than a system of its own -- two systems over
		// one scene would each see the contacts and report them twice.
		Basalt::PhysicsSystem* const physics = scene->GetPhysics();
		REQUIRE_MESSAGE(physics != nullptr, "the running scene has no physics system");
		REQUIRE_MESSAGE(physics->GetBodyCount() == 3, "the three entities did not all get a body");

		// One step is enough: both side contacts are there from the first step, so the
		// physics addresses the victim twice and the two sides once each.
		physics->FixedStep(kDt);
		const std::vector<Basalt::PhysicsContactEvent> events = physics->ConsumeContactEvents();
		REQUIRE_MESSAGE(
			CountFor(events, victim.GetUUID()) >= 2, "the victim was addressed by fewer than two events, so nothing was skipped");
		CHECK_MESSAGE(CountFor(events, left.GetUUID()) == 1, "Left was not addressed by exactly one event");
		CHECK_MESSAGE(CountFor(events, right.GetUUID()) == 1, "Right was not addressed by exactly one event");

		// The recording table is held by reference, so it can be read after the
		// instance that wrote to it is gone -- which is the whole point of this case.
		const sol::table victimLog = Basalt::Testing::ScriptLogOf(engine, victim);
		REQUIRE_MESSAGE(victimLog.valid(), "the victim has no recording table");

		// The victim leaves the scene before the events are dispatched: it is destroyed
		// and the destroy queue is flushed, which is 05-ECS-Scene.md section 5.8.1
		// step 7's teardown, and inside a flush an entity already reports
		// `IsValid() == false`. 07-Physics.md section 7.4.4 step 2 keeps the physics
		// from producing such an event; 09-Scripting.md section 9.3.4 keeps the script
		// engine from delivering one.
		// The frame that destroys the victim also steps physics, and that step
		// reports nothing new: Jolt raises a contact once per pair, and the pair's
		// contacts are already in the batch above.
		scene->DestroyEntity(victim);
		scene->OnUpdateRuntime(Basalt::Timestep{ kDt });
		REQUIRE_MESSAGE(!victim.IsValid(), "the victim did not leave the scene");

		engine.DispatchContactEvents(events);

		// Nothing reached the victim: its instance is gone, and an event addressed to
		// an entity that does not exist is dropped rather than delivered.
		const std::vector<std::string> victimEntries = ReadScriptLog(victimLog);
		const std::string victimMessage = "the victim was told about a contact after it was gone: " + Joined(victimEntries);
		CHECK_MESSAGE(!Contains(victimEntries, "Victim.OnCollisionEnter"), victimMessage);
		CHECK_MESSAGE(!Contains(victimEntries, "Victim.OnCollisionExit"), victimMessage);

		// The other two are untouched by it: their events are in the same batch and the
		// victim is the `other` they were told about.
		const std::vector<std::string> leftLog = ReadLog(engine, left);
		const std::vector<std::string> rightLog = ReadLog(engine, right);
		const std::string leftMessage = "Left never got its enter: " + Joined(leftLog);
		const std::string rightMessage = "Right never got its enter: " + Joined(rightLog);
		CHECK_MESSAGE(std::count(leftLog.begin(), leftLog.end(), std::string{ "Left.OnCollisionEnter" }) == 1, leftMessage);
		CHECK_MESSAGE(std::count(rightLog.begin(), rightLog.end(), std::string{ "Right.OnCollisionEnter" }) == 1, rightMessage);

		// The contact table section 9.3.4 hands an enter reached Lua whole: a point, a
		// normal and an impulse estimate. `Left` sits to the left of `Victim`, so the
		// normal that points from the other body towards it points in -x.
		CHECK_MESSAGE(!std::isnan(ContactFieldOf(engine, left, "Contact.Impulse")), "the enter's contact table had no impulse");
		CHECK_MESSAGE(CloseTo(static_cast<float>(ContactFieldOf(engine, left, "Contact.Normal.x")), -1.0f, 1e-3f),
			"the enter's contact normal does not point away from the victim");
		CHECK_MESSAGE(!std::isnan(ContactFieldOf(engine, left, "Contact.Point.y")), "the enter's contact table had no point");
	}
} // TEST_SUITE
