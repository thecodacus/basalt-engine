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
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace Basalt::Scripting
{
	// How a session is configured, 09-Scripting.md section 9.3.1.
	struct ScriptSessionSettings
	{
		// True for play-in-editor, false for a runtime game.
		bool EditorSession = true;
		// Enables the Test module and API coverage counting.
		bool TestMode = false;
		// Seeds Random and math.random from Seed instead of the clock.
		bool Deterministic = false;
		std::uint64_t Seed = 1;
		// The watchdog budget of one top-level call; 0 disables the watchdog.
		std::uint32_t TimeBudgetMs = 2000;
		std::size_t SoftMemoryLimitBytes = static_cast<std::size_t>(512) * 1024 * 1024;
		std::size_t HardMemoryLimitBytes = static_cast<std::size_t>(1024) * 1024 * 1024;
		// user://Storage.json in a game, <Project>/.basalt/Storage.json in the
		// editor.
		std::filesystem::path StoragePath;
	};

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
		[[nodiscard]] Result<Json::Document> Evaluate(std::string_view code);

		// 09-Scripting.md section 9.3.5's scene start: create an instance for every
		// entity with a `ScriptComponent`, in creation order, each with its
		// properties assigned (section 9.2.3's conversion). NOTE (M11.4): no
		// callback runs yet -- section 9.3.4's `OnCreate` and `OnEnable` are the
		// next task -- so an instance exists with its values and no behaviour.
		void OnSceneStart(Scene& scene);
		// Drops every instance and class. NOTE (M11.4): section 9.3.6's stop order
		// adds `OnDisable` and `OnDestroy` to this.
		void OnSceneStop();

		// Runtime creation (section 9.3.5): the scene calls this with the new
		// script entities in pre-order, and it returns before the creating call
		// does. An entity whose class cannot be loaded gets no instance and one
		// error.
		void CreateInstances(std::span<const Entity> entities);

		// NOTE (M11.4): section 9.3.6's destroy-queue flush calls this per entity.
		void DestroyInstance(const Entity& entity);

		// nullptr for an entity with no instance.
		[[nodiscard]] ScriptInstance* GetInstance(const Entity& entity) const;
		// Instances in creation order, which is the order every iteration of
		// section 9.3.4 uses.
		[[nodiscard]] std::span<ScriptInstance*> GetInstances() const;

	private:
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
