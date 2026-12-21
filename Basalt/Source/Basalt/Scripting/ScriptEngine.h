// The session VM: the Lua state a running game or play-in-editor session owns,
// with its sandbox, its watchdog and its memory limits.
// docs/design/09-Scripting.md section 9.3.
//
// One ScriptEngine per play session, owned by the RuntimeSession: the editor's
// during play-in-editor and test runs, the game's RuntimeLayer otherwise. The
// VM survives a scene load. Everything here is main-thread only.
//
// Milestone M11.1 delivers the VM itself. Instances, callbacks, the API
// modules and hot reload are added by M11.3 to M11.7 on top of it.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Physics/PhysicsContacts.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEval.h"
#include "Basalt/Scripting/ScriptSessionSettings.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

struct lua_State;

namespace Basalt
{
	class AudioEngine;
	class VirtualFileSystem;
}

namespace Basalt::Scripting
{
	struct TestRun;

	// What the VM is using, 09-Scripting.md section 9.3.1.
	struct ScriptMemoryStats
	{
		std::size_t Used = 0;
		std::size_t Peak = 0;
		std::size_t SoftLimit = 0;
		std::size_t HardLimit = 0;
	};

	class ScriptEngine
	{
	public:
		ScriptEngine();
		~ScriptEngine();

		ScriptEngine(const ScriptEngine&) = delete;
		ScriptEngine& operator=(const ScriptEngine&) = delete;

		// The process-wide API registry, 09-Scripting.md section 9.5.1. Built once
		// at application start with no VM, so the reference and the stubs can be
		// generated without a session, and released at shutdown.
		static void InitializeGlobal();
		static void ShutdownGlobal();
		// Asserts that InitializeGlobal ran.
		[[nodiscard]] static ScriptApiRegistry& GetApiRegistry();

		// Creates the VM, applies the sandbox and installs the watchdog. Fails
		// only when the state itself cannot be allocated.
		[[nodiscard]] Result<void> BeginSession(const ScriptSessionSettings& settings);
		// Closes the VM and forgets everything in it.
		void EndSession();
		[[nodiscard]] bool IsSessionActive() const;

		[[nodiscard]] ScriptMemoryStats GetMemoryStats() const;
		// Script errors this session, counted at the call that produced them.
		[[nodiscard]] std::uint32_t GetErrorCount() const;

		// Runs `code` in the session VM and copies what it returns out into JSON,
		// 09-Scripting.md section 9.7.3. There is no `self`; the chunk has the
		// full API. An error is a failed Result and faults nothing.
		//
		// `failure`, when given, is filled with the line, the message and the
		// traceback of that error: 11-AgentControl.md section 11.3.5's `ScriptError`
		// carries all three, and a traceback is only worth anything while the VM is
		// still on the stack that raised it.
		[[nodiscard]] Result<Json::Document> Evaluate(std::string_view code, ScriptEvalFailure* failure = nullptr);

		// 09-Scripting.md section 9.3.5's scene start: create an instance for every
		// entity with a `ScriptComponent`, in creation order, each with its
		// properties assigned (section 9.2.3's conversion). Once every instance
		// exists, `OnCreate` runs on each in that order and then `OnEnable` on
		// each enabled one -- so a script can reach another script's instance from
		// its own `OnCreate`.
		void OnSceneStart(Scene& scene);
		// Section 9.3.6's stop order: for every instance in reverse creation order,
		// `OnDisable` if enabled and then `OnDestroy`, then the instances and the
		// classes go.
		void OnSceneStop();

		// Runtime creation (section 9.3.5): the scene calls this with the new
		// script entities in pre-order, and it returns before the creating call
		// does. An entity whose class cannot be loaded gets no instance and one
		// error.
		void CreateInstances(std::span<const Entity> entities);

		// Section 9.3.6: the destroy-queue flush and `RemoveComponent("Script")`
		// call this per entity, deepest first. An error in `OnDisable` or
		// `OnDestroy` is logged and the destruction carries on.
		void DestroyInstance(const Entity& entity);

		// Section 9.3.6: the effective active state of an entity became `active`.
		// `OnDisable` on the way out, `OnEnable` on the way in, and the instance's
		// enabled flag follows the state either way.
		void OnEntityActiveChanged(const Entity& entity, bool active);

		// Section 9.3.4's per-frame callbacks: `OnFixedUpdate` before physics,
		// `OnUpdate` every frame and `OnLateUpdate` after every `OnUpdate`. Only
		// enabled instances run them, and a paused scene runs `OnUpdate` for the
		// classes that set `PausedUpdate` and nothing else.
		void FixedUpdate(float fixedDeltaTime);
		void Update(float deltaTime);
		void LateUpdate(float deltaTime);

		// Section 9.3.4's four contact callbacks, in the order
		// 07-Physics.md section 7.4.4 step 5 gave them: for every event the entity it
		// is addressed to gets `OnCollisionEnter`, `OnCollisionExit`,
		// `OnTriggerEnter` or `OnTriggerExit` with the other entity and, for an enter,
		// the contact's point, normal and impulse.
		//
		// An event addressed to an entity that does not exist is dropped: an entity
		// destroyed while the physics step ran is already invalid here, and its
		// instance is gone before the scene's next update. The *other* entity may be
		// destroyed as well; that one is still passed to the script, because
		// section 9.3.4 has the script ask `other:IsValid()` itself.
		void DispatchContactEvents(std::span<const PhysicsContactEvent> events);

		// nullptr for an entity with no instance.
		[[nodiscard]] ScriptInstance* GetInstance(const Entity& entity) const;
		// The instance of the entity with this UUID, or nullptr. 09-Scripting.md
		// section 9.6.14's coroutine handles name their instance by UUID rather than
		// by pointer, which is section 9.5.3's rule for every script-visible
		// reference, so resolving one goes through the ID.
		[[nodiscard]] ScriptInstance* GetInstanceByEntityID(const UUID& id) const;
		// The instance whose table is the value at `index`, or nullptr. The methods
		// of section 9.6.14 are called on an instance and are given nothing but that
		// table, so the engine matches it against the `m_Self` of the instances it
		// owns rather than trusting a pointer a script could keep.
		[[nodiscard]] ScriptInstance* FindInstanceBySelf(lua_State* state, int index) const;
		// Instances in creation order, which is the order every iteration of
		// section 9.3.4 uses.
		[[nodiscard]] std::span<ScriptInstance*> GetInstances() const;
		// Section 9.3.7: the instances an error has faulted, in creation order.
		// Only a hot reload of their script or a play restart un-faults one.
		[[nodiscard]] std::vector<UUID> GetFaultedEntities() const;

		// The clock of the scene being driven, or nullptr before `OnSceneStart` and
		// after `OnSceneStop`. The `Time` module of 09-Scripting.md section 9.6.13
		// reads it rather than keeping a copy, so that a callback running between two
		// updates sees this frame's delta and a `TimeScale` it writes reaches the
		// fixed step.
		[[nodiscard]] TimeState* GetTimeState();

		// The scene being driven, or nullptr before `OnSceneStart` and after
		// `OnSceneStop`. 09-Scripting.md sections 9.6.8 and 9.6.9 act on it -- creating
		// an entity, pausing the scene, looking an asset up -- and neither module keeps
		// a copy, because a session outlives the scene it ran in and the scene is the
		// one that owns both the entity list and the asset manager.
		[[nodiscard]] Scene* GetActiveScene() const;

		// The session's audio engine, 08-Audio.md section 8.1: the owner (the
		// RuntimeSession, from RuntimeSessionOptions) hands it the engine before the
		// scene starts, and the `Audio` module of 09-Scripting.md section 9.6.11 acts
		// on it. A session with no engine simply has no audio: the module raises the
		// message section 9.5's verification order names.
		void SetAudioEngine(AudioEngine* audio);
		[[nodiscard]] AudioEngine* GetAudioEngine() const;

		// 09-Scripting.md section 9.8.2: what the `Test` module of section 9.6.20
		// writes while this session runs a script test, and only when
		// `TestMode` was on -- a session that is not a test run binds `Test` with no
		// run to write to, so every function there raises. The runner reads it after
		// the test's function returns and clears it before it starts one.
		[[nodiscard]] TestRun& GetTestRun();

		// The session's VM, or nullptr between sessions. 09-Scripting.md section
		// 9.6.14's pump resumes Lua threads, which is the one operation that needs
		// the state itself rather than a value sol2 can carry; everything else in
		// the engine reaches Lua through a table the engine built.
		[[nodiscard]] lua_State* GetState();

		// 09-Scripting.md section 9.4 step 3: patch a class the session has loaded,
		// in place, from the source that just replaced the one it was loaded from.
		// Every instance keeps the fields it wrote -- that is the point of patching
		// in place -- and gains the new schema's properties it does not have yet, with
		// their overrides or defaults. A faulted instance is un-faulted, and `OnReload`
		// runs on each one that has it.
		//
		// The source comes from the caller because section 9.4's steps 1 and 2 belong
		// to whoever imports the file: this is step 3, and an error here leaves the old
		// class, its instances and their state exactly as they were. `properties` is
		// the new schema, which the importer read from the class table's `Properties`
		// (section 9.2.3); an empty one declares nothing new.
		[[nodiscard]] Result<void> ReloadClass(AssetHandle handle, std::string_view source, std::string_view chunkName,
			const std::vector<ScriptPropertyDesc>& properties = {});

		// Section 9.4 step 4: reload a module a script required. A loaded table is
		// patched in place, which keeps the identity the classes that captured it as a
		// local rely on; anything else is dropped, so the next `require` reads the file
		// again. An error leaves the module as it was.
		[[nodiscard]] Result<void> ReloadModule(std::string_view name);

	private:
		// Section 9.6.14's pump and its three methods read the records, the scene's
		// pause state and the error rules, and none of those belong to the bindings.
		friend class ScriptCoroutines;
		// When a callback runs on an instance section 9.3.4 would otherwise have
		// stopped calling: `OnDisable` and `OnDestroy` are still attempted on a
		// faulted instance while it is destroyed.
		enum class CallbackPolicy
		{
			Normal,
			Destruction,
		};

		// One callback of section 9.3.4, with `self` and one optional number
		// argument. Returns whether the class defines it and it ran to completion;
		// an error is reported by section 9.3.7's rules and faults the instance.
		bool Call(ScriptInstance& instance, ScriptCallback callback, CallbackPolicy policy, std::optional<float> argument);
		// Whether `callback` may run on `instance` right now: section 9.3.4's active,
		// faulted, enabled and declared rules. `Call` and `CallContact` share it so
		// that a contact callback obeys the same gates as an update.
		[[nodiscard]] bool CanCall(const ScriptInstance& instance, ScriptCallback callback, CallbackPolicy policy) const;
		// Section 9.3.4's contact callbacks, which take the other entity and -- for an
		// Enter -- the contact table rather than a number. The guards, the protected
		// call and section 9.3.7's error handling are the ones `Call` uses; only the
		// arguments differ. Returns whether the class defines it and it ran.
		bool CallContact(ScriptInstance& instance, ScriptCallback callback, const PhysicsContactEvent& event);
		// Looks the callback up on the class table and calls it with whatever is
		// already on the stack after `self` (at base + 1). `base` is restored either
		// way, and an error is reported by section 9.3.7's rules.
		bool CallPrepared(lua_State* state, int base, ScriptInstance* instance, std::string_view callbackName);
		// Section 9.3.7 steps 1 and 2 and 4: count, log with the file and the line,
		// fault. Step 3's `ScriptError` event is the editor's and arrives with the
		// RPC surface.
		void ReportScriptError(ScriptInstance* instance, std::string_view message);
		// Section 9.3.5 steps 3 and 4 for one instance, and section 9.3.6's per
		// entity teardown.
		void RunCreationCallbacks(ScriptInstance& instance);
		void RunTeardown(ScriptInstance& instance);
		// Section 9.3.5 step 2 for a list of entities: the instances created, in the
		// order given. The caller runs the creation callbacks once it has the whole
		// list, which is what makes step 3's "after all instances exist" true.
		void CreateInstancesInto(std::span<const Entity> entities, std::vector<ScriptInstance*>& created);
		// One of the three per-frame callbacks, on every instance in creation order.
		void RunUpdates(ScriptCallback callback, float deltaTime);
		// Section 5.8.1 step 2's paused scene, which the engine reads from the scene
		// rather than being told: 09-Scripting.md section 9.3.1 gives it no setter,
		// and the state is the scene's to own.
		[[nodiscard]] bool IsScenePaused() const;

		// Section 9.2.3's conversion for one instance's properties, run again by a
		// reload (section 9.4 step 3.4): the override if it is valid, else the default,
		// for every declared property the instance table does not have yet.
		void AssignReloadedProperties(ScriptInstance& instance);

		struct Impl;
		std::unique_ptr<Impl> m_Impl;

		// 09-Scripting.md section 9.3.5 step 2: load and cache a script's class
		// table, or nullptr when the asset is missing, errored or fails to run.
		// The caller reports it, because only the caller knows the entity.
		ScriptClass* LoadClass(AssetHandle handle);
		// One entity's instance, with its properties assigned (section 9.2.3).
		ScriptInstance* CreateInstance(Entity entity, const ScriptClass& scriptClass);
	};
} // namespace Basalt::Scripting
