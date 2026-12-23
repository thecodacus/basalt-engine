# 09 — Scripting (Lua 5.4 + sol2)

**Conventions in this chapter:**
- **Units:** distances in metres, time in seconds, angles in **degrees** (every Lua API), colours in linear RGBA floats.
- **Screen space:** every screen position and size in Lua is in **logical pixels** = framebuffer pixels ÷ the window content scale (`Window::GetContentScale().y`; headless and RPC-injected input use scale 1). The origin is the **top-left** of the game view, +X right, +Y down. This one rule covers `UI.*`, `Input.GetMousePosition`/`GetMouseDelta`, `Camera:ScreenToWorldRay`/`WorldToScreen`, `Application.GetWindowSize` and the `Test.Mouse*` functions, and it matches [06-Renderer.md §6.13](06-Renderer.md). Basalt-internal state (`InputState`, events) stays in framebuffer pixels ([03-CoreSystems.md §3.6](03-CoreSystems.md)); the bindings divide by the content scale when reading and multiply when injecting.
- **Indexing:** all index arguments in Lua are **1-based** (material slots, gamepad numbers, array results), following Lua convention. The RPC/JSON API stays 0-based where it has indices.
- **Lua type names** used in signatures: `nil`, `boolean`, `integer`, `number`, `string`, `table`, `function`, and the engine userdata types `Vec2`, `Vec3`, `Vec4`, `Color` (= `Vec4`), `Quat`, `Entity`, `Asset`, `MaterialInstance`, `Voice`, `Coroutine`, and the component proxy types named after components (`Transform`, `RigidBody`, …).
- `[x = d]` marks an optional parameter `x` with default `d`. `T|nil` means "a T or nil".

## 9.1 Language: Lua 5.4 + sol2 (decision confirmed)

**Decision:** **Lua 5.4** (PUC-Rio reference implementation, built from source), bound with **sol2 v3**. Exact versions are pinned in [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md).

**Why Lua:**
- small, embeddable and portable: one C library, no JIT, so none of the W^X problems on Apple Silicon;
- fast enough for gameplay logic;
- coroutines fit game timing;
- hot reload is simple;
- agents write Lua fluently, and the full API fits in an agent's context.

**Alternatives rejected:**
- LuaJIT: Lua 5.1 semantics, JIT restrictions on macOS, uncertain maintenance.
- C#/.NET: a heavy runtime and complex embedding and hot reload.
- AngelScript/Wren: small ecosystems that agents know poorly.

**Why sol2:** type-safe usertypes, automatic stack handling, protected calls with tracebacks, header-only.

### 9.1.1 How Lua and sol2 are built and linked

Versions: **Lua 5.4.9** and **sol2 v3.5.0**. **[02-RepoAndBuild.md §2.3](02-RepoAndBuild.md) owns the exact CMake.** The scripting design depends on these facts from it:

- Lua is compiled from source into the static target `lua_static`. **Its sources are compiled as C++** (`LANGUAGE CXX`), so `lua_error` throws a C++ exception instead of calling `longjmp`, and C++ destructors in binding code run when a Lua error crosses them.
- sol2 is our own header-only INTERFACE target `sol2` with `SOL_USING_CXX_LUA=1`, `SOL_ALL_SAFETIES_ON` (1 in Debug/Release, 0 in Dist), `SOL_SAFE_NUMERICS=1` and `SOL_PRINT_ERRORS=0`.
- `SOL_PROPAGATE_EXCEPTIONS` is **not** defined. In sol2 3.5.0 that keeps the default trampoline (`sol/trampoline.hpp`), which catches `std::exception` thrown by a bound function and turns it into a Lua error with `e.what()` as the message. That is how `ScriptException` (§9.5.4) becomes a Lua error.
- Only files under `Basalt/Source/Basalt/Scripting/` include `<sol/sol.hpp>` or Lua headers.
- Compile time is contained by placing each API module's bindings in its own `.cpp` (`Scripting/Bindings/Bind<Module>.cpp`). Every binding file is excluded from the PCH and includes `ScriptBindingCommon.h`.

**API verification:** every Lua C API name in this chapter (`luaL_loadbufferx`, `lua_sethook`, `LUA_MASKCOUNT`, `luaL_error`, `lua_gc`, `LUA_GCCOLLECT`, `LUA_GCSTEP`, `lua_Alloc`, `lua_close`, `luaL_traceback`) was checked against the `lua.h`/`lauxlib.h` headers at tag `v5.4.9`. Every sol2 name was checked against `include/sol/*.hpp` at tag `v3.5.0`:
- `sol::state(lua_CFunction, lua_Alloc, void*)`, `sol::default_at_panic`, `open_libraries`, `sol::lib::{base, package, coroutine, string, os, math, table, debug, utf8}`;
- `new_usertype`, `create_named_table`, `set_function`, `sol::call_constructor`, `sol::factories`, `sol::overload`, `sol::property`, `sol::meta_function::{addition, subtraction, multiplication, division, unary_minus, equal_to, to_string}`;
- `sol::this_state`, `sol::optional`, `sol::make_object`, `sol::lua_nil`, `sol::protected_function`, `sol::protected_function_result`, `sol::thread`, `sol::coroutine`, `sol::table`, `sol::object`.

## 9.2 Script files and the class model

### 9.2.1 File layout

One `.lua` file in `Assets/Scripts/` (any subfolder) defines one **script class** and **returns** it:

```lua
-- Assets/Scripts/Spinner.lua
local Spinner = {
	Properties = {
		Speed    = { Type = "Float", Default = 90.0, Min = 0, Max = 720, Tooltip = "Degrees per second" },
		Axis     = { Type = "Vec3", Default = Vec3(0, 1, 0) },
		Target   = { Type = "Entity" },
		Bullet   = { Type = "Prefab" },
		HitSound = { Type = "AudioClip" },
		Mode     = { Type = "Enum", Values = { "Local", "World" }, Default = "Local" },
	},
	PausedUpdate = false,       -- optional; true = OnUpdate still runs while the scene is paused
}

function Spinner:OnCreate()
	self.angle = 0
end

function Spinner:OnUpdate(dt)
	self.angle = self.angle + self.Speed * dt
	self.Entity.Transform.Rotation = Quat.AngleAxis(self.angle, self.Axis)
end

return Spinner
```

Rules:
- The chunk must **return a table**. Returning anything else is an asset error: `"<path>: script must return a class table"`.
- Top-level code runs **once per VM** when the class is first loaded, and again on hot reload. It must not have side effects beyond defining the class (no entity creation). During **import** the chunk runs in a scratch VM where only the value types (`Vec2`, `Vec3`, `Vec4`, `Color`, `Quat`) exist ([04-AssetSystem.md §4.4.8](04-AssetSystem.md)). Any other engine global at top level is an undeclared-global error there, and the import records it as a script error.
- **Reserved class keys:**
  - `Properties` (schema) and `PausedUpdate` (boolean);
  - the callback names in §9.3.4;
  - names starting with `_`.
- **Reserved instance keys:** `Entity` and names starting with `_`. Property names may not use either (asset error).
- `require("Utils.Math")` resolves to `Assets/Scripts/Utils/Math.lua` (dots → folders) through the VFS searcher (§9.3.2), so it works inside the `.pak` too. Module results are cached in `package.loaded` for the session.
- **One script per entity.** Compose behaviour with child entities or plain Lua modules.

### 9.2.2 Property schema grammar

`Properties` is a table mapping **property name** → **descriptor table**.

- Names match `[A-Za-z][A-Za-z0-9_]{0,63}`.
- Descriptor keys:

| Key | Required | Applies to | Meaning |
|---|---|---|---|
| `Type` | yes | all | one of the type names below (case-sensitive) |
| `Default` | no | all except `Entity` and the asset types | the default value (literal syntax below); omitted → the type's implicit default |
| `Min`, `Max` | no | `Int`, `Float` | inclusive clamp range; `Min ≤ Max` |
| `Values` | yes for `Enum` | `Enum` | non-empty array of distinct strings `[A-Za-z0-9_ ]{1,64}` |
| `Tooltip` | no | all | inspector tooltip, ≤ 256 chars |

Unknown descriptor keys → asset warning `"<path>: property '<name>': unknown key '<key>'"`. The inspector, docs and `component.get` list properties **sorted by name** ([04-AssetSystem.md §4.4.8](04-AssetSystem.md)); the inspector drag step is 1 for `Int` and 0.1 for `Float`.

**Types:**

| `Type` | Lua value (instance field) | `Default` literal | Implicit default | JSON in `ScriptComponent.Properties` | Validation of `Default` and of overrides |
|---|---|---|---|---|---|
| `Bool` | `boolean` | `true` / `false` | `false` | `true` | must be boolean |
| `Int` | `integer` | `5` | `0` | `5` | integer-valued number; clamped to `[Min, Max]`; range [−2^53, 2^53] |
| `Float` | `number` | `2.5` | `0.0` | `2.5` | finite number; clamped to `[Min, Max]` |
| `String` | `string` | `"Hello"` | `""` | `"Hello"` | ≤ 4096 bytes, valid UTF-8 |
| `Vec2` | `Vec2` | `Vec2(1, 2)` | `Vec2(0, 0)` | `[1, 2]` | finite components |
| `Vec3` | `Vec3` | `Vec3(1, 2, 3)` | `Vec3(0, 0, 0)` | `[1, 2, 3]` | finite components |
| `Vec4` | `Vec4` | `Vec4(1, 2, 3, 4)` | `Vec4(0, 0, 0, 0)` | `[1, 2, 3, 4]` | finite components |
| `Color` | `Color` | `Color(1, 0, 0)` or `Color.FromHex("#FF8800")` | `Color(1, 1, 1, 1)` | `[1, 0, 0, 1]` (linear) | finite, ≥ 0 |
| `Quat` | `Quat` | `Quat.Euler(0, 90, 0)` | `Quat.Identity` | `[0, 0.7071, 0, 0.7071]` (x, y, z, w) | normalised on load |
| `Enum` | `string` | `"World"` | `Values[1]` | `"World"` | must be in `Values` |
| `Entity` | `Entity\|nil` | (not allowed) | `nil` | `"9f3c0a1b22e4d5f6"` or `null` | override must be a UUID present in the scene at instance creation; else `nil` + `Warn` |
| `Prefab`, `Scene`, `Material`, `Mesh`, `Texture`, `AudioClip`, `Font`, `EnvironmentMap` | `Asset\|nil` | (not allowed) | `nil` | `"a0b1c2d3e4f50617"` (handle) or `null`; RPC input also accepts a path | override must be an existing asset of that type; else `nil` + `Warn`. Assign per entity in the inspector, RPC (`component.set`) or the scene file. |

**Schema errors** (bad `Type`, bad `Default`, `Min > Max`, empty `Values`, reserved name) make the **whole script asset errored**: entities using it get no instance, and the console shows `"<path>: property '<name>': <reason>"`. Override values with the wrong type are ignored (default used) with `Warn` `"'<entity>': script property '<name>' has invalid value; using default"`.

**NOTE (implementation, M11.3):** the grammar of §9.2.2 is `Basalt/Scripting/ScriptProperties.h`, in the
engine and not in the importer. Two reasons: §9.2.3 converts values when an instance is created, which
is runtime work; and 13-Testing.md §13.3.2 places `Scripting: property schema` in `BasaltTests`, which
links the engine and not the editor. `ScriptImporter` keeps the asset-pipeline half of 04 §4.4.8 and
calls `ParseScriptSchema` for the rest. Two further points the section leaves open:

- **Assigning an override is checked, not healed.** `AssignScriptProperty` refuses a name the script
  does not declare or a value that is not a value of its type, with `ValidationFailed`, and changes
  nothing — so `ScriptComponent::Properties` holds only overrides the schema accepts, and every reader
  after it may treat an entry as a value of the declared type. This is what `component.set` needs
  (11 §11.4) and what `Scripting: property values are typed` asserts. `ResolveScriptProperties`, which
  is what an instance is created from, is the lenient half: a bad override falls back to the default
  with the `Warn` above.
- **A reference is checked for its shape here, and resolved by whoever creates the instance.** Whether
  the UUID names an entity in the scene or an asset of the type needs a `Scene` and an asset manager,
  which §9.3.5 owns.

### 9.2.3 Data structures

`ScriptAsset`, `ScriptPropertyType`, `ScriptPropertyDesc` and `ScriptError` are defined in [04-AssetSystem.md §4.2.2](04-AssetSystem.md). The type names in §9.2.2 are exactly the `ScriptPropertyType` enumerator names:

`Bool, Int, Float, String, Vec2, Vec3, Vec4, Color, Quat, Enum, Entity, Prefab, Scene, Material, Mesh, Texture, AudioClip, Font, EnvironmentMap`

The importer that fills them (scratch VM, validation, the error list) is [04-AssetSystem.md §4.4.8](04-AssetSystem.md).

**Converting values when an instance is created** (`ScriptPropertyDesc::Default` and `ScriptComponent.Properties` are JSON):

| Type | JSON → Lua |
|---|---|
| `Bool`, `String`, `Enum` | as-is |
| `Int` | integer, clamped to Min/Max |
| `Float` | number, clamped to Min/Max |
| `Vec2`/`Vec3`/`Vec4`/`Color`/`Quat` | array → the userdata (Quat normalised) |
| `Entity` | hex UUID → `Scene::FindEntityByUUID` → `Entity`, or `nil` |
| asset types | hex handle → the `Asset` userdata if the asset exists and has the right type, else `nil` |

The class-level `PausedUpdate` flag is read from the class table at load time; it is not part of the asset.

## 9.3 VM, sandbox and lifecycle

### 9.3.1 Types and public interface

All types are in namespace `Basalt`, in `Basalt/Source/Basalt/Scripting/`. sol2 types appear only in members of types private to that folder.

**`ScriptSessionSettings`** (struct, passed to `BeginSession`):

| Field | Type | Default | Meaning |
|---|---|---|---|
| `EditorSession` | bool | true | play-in-editor (true) or runtime game (false) |
| `TestMode` | bool | false | enables the `Test` module and API coverage counting |
| `Deterministic` | bool | false | seeds `Random` and `math.random` from `Seed` |
| `Seed` | uint64 | 1 | — |
| `TimeBudgetMs` | uint32 | 2000 | watchdog budget per top-level call (§9.3.3); 0 = watchdog disabled |
| `SoftMemoryLimitBytes` | size_t | 512 MiB | from `Scripting.SoftMemoryLimitMB` (§9.9) |
| `HardMemoryLimitBytes` | size_t | 1024 MiB | from `Scripting.HardMemoryLimitMB` (§9.9) |
| `StoragePath` | `std::filesystem::path` | empty | `user://Storage.json` in games, `<Project>/.basalt/Storage.json` in the editor |

**`ScriptCallback`** (`enum class`, `uint8_t`), in this order: `OnCreate`, `OnEnable`, `OnDisable`, `OnFixedUpdate`, `OnUpdate`, `OnLateUpdate`, `OnCollisionEnter`, `OnCollisionExit`, `OnTriggerEnter`, `OnTriggerExit`, `OnDestroy`, `OnReload`, then `Count` (the number of callbacks).

**`ScriptClass`** (struct; one per loaded script asset):

| Field | Type | Meaning |
|---|---|---|
| `Script` | `AssetHandle` | the script asset |
| `Table` | `sol::table` | the class table; patched in place on reload (§9.4) |
| `Callbacks` | `std::bitset` with `ScriptCallback::Count` bits | which callbacks the class defines (a function value under the callback's name) |

**`CoroutineRecord`** (struct; one per managed coroutine). `CoroutineWaitKind` (`uint8_t`): `None`, `Seconds`, `Frames`, `Until`, `FixedUpdate`.

| Field | Type | Default | Meaning |
|---|---|---|---|
| `ID` | uint32 | 0 | unique per instance, starting at 1 |
| `Thread` | `sol::thread` | — | owns the Lua thread (keeps it alive in the registry) |
| `Coroutine` | `sol::coroutine` | — | the function running on `Thread` |
| `Wait` | `CoroutineWaitKind` | `None` | what the coroutine waits for |
| `WakeTime` | double | 0 | for `Seconds`: the scaled `TimeSinceStart` at which it resumes |
| `WakeFrame` | uint64 | 0 | for `Frames`: the `FrameCount` at which it resumes |
| `Predicate` | `sol::protected_function` | — | for `Until` |
| `Finished` | bool | false | — |

**`ScriptInstance`** (class; created and owned only by `ScriptEngine`). Public read-only accessors:

| Operation | Output |
|---|---|
| `GetEntity()` | `Entity` |
| `GetEntityID()` | `UUID` |
| `GetScript()` | `AssetHandle` of its class |
| `GetSelf()` | `sol::table`, the instance table |
| `IsFaulted()` | bool |
| `IsEnabled()` | bool |

Private state (written only by `ScriptEngine`, a friend):

| Member | Type | Default | Meaning |
|---|---|---|---|
| `m_Scene` | `Scene*` | nullptr | non-owning |
| `m_Handle` | `entt::entity` | `entt::null` | — |
| `m_EntityID` | `UUID` | 0 | — |
| `m_CreationIndex` | uint64 | 0 | the entity's creation index |
| `m_Class` | `ScriptClass*` | nullptr | non-owning; owned by `ScriptEngine::m_Classes` |
| `m_Self` | `sol::table` | — | the instance table, whose metatable is `{ __index = classTable }` |
| `m_Created` | bool | false | `OnCreate` has run (or is running) |
| `m_Enabled` | bool | false | `OnEnable` delivered and no `OnDisable` since |
| `m_Faulted` | bool | false | §9.3.7 |
| `m_Destroyed` | bool | false | `OnDestroy` has run |
| `m_Coroutines` | `std::vector<CoroutineRecord>` | empty | in start order |
| `m_NextCoroutineID` | uint32 | 1 | — |

**`ScriptEngine`** (class; non-copyable). Static operations:

| Operation | Behaviour |
|---|---|
| `static void InitializeGlobal()` | builds the process-wide `ScriptApiRegistry` by calling every module's `Describe` function (§9.5.1); creates no VM |
| `static void ShutdownGlobal()` | releases the registry |
| `static ScriptApiRegistry& GetApiRegistry()` | the registry; asserts `InitializeGlobal` ran |

The constructor creates nothing; the destructor calls `EndSession()` if a session is active. **Every operation is main-thread only.**

| Operation | Inputs → output | Behaviour |
|---|---|---|
| `BeginSession` | `const ScriptSessionSettings&` → `Result<void>` | creates the VM (§9.3.2) |
| `EndSession` | — | §9.3.6 |
| `IsSessionActive` | → bool | — |
| `OnSceneStart` | `Scene&` | §9.3.5 |
| `OnSceneStop` | `Scene&` | §9.3.6 |
| `CreateInstances` | `std::span<const Entity>` (pre-order) | runtime creation (§9.3.5) |
| `DestroyInstance` | `Entity` | destroy-queue flush or `Script` component removal (§9.3.6) |
| `OnEntityActiveChanged` | `Entity`, bool active | `OnEnable`/`OnDisable` and coroutine pausing (§9.3.6) |
| `FixedUpdate` | float fixedDeltaTime | `OnFixedUpdate`, then `WaitForFixedUpdate` coroutines (§9.6.14) |
| `DispatchContactEvents` | `std::span<const PhysicsContactEvent>` | calls `OnCollision*`/`OnTrigger*` in the given order ([07-Physics.md §7.4.4](07-Physics.md)) |
| `Update` | float deltaTime | `OnUpdate`, then coroutine resumes. While the scene is paused it is called with 0 and only classes with `PausedUpdate = true` run. |
| `LateUpdate` | float deltaTime | `OnLateUpdate` |
| `ReloadScript` | `AssetHandle` | §9.4 |
| `Evaluate` | `std::string_view code` → `Result<nlohmann::ordered_json>` | RPC `lua.eval` (§9.7.3) |
| `GetInstance` | `Entity` → `ScriptInstance*` | nullptr if the entity has none |
| `GetMemoryStats` | → `ScriptMemoryStats` | `Used`, `Peak`, `SoftLimit`, `HardLimit` (bytes) |
| `GetErrorCount` | → uint32 | script errors this session |
| `GetFaultedEntities` | → `std::vector<UUID>` | in creation order |

Private state (§9.3–§9.5 refer to these names):

| Member | Type | Meaning |
|---|---|---|
| `m_Registry` | `ScriptApiRegistry&` | `GetApiRegistry()`; process lifetime |
| `m_Settings` | `ScriptSessionSettings` | — |
| `m_Memory` | `Scope<ScriptMemoryState>` | §9.3.3; declared before `m_Lua` so it outlives the VM |
| `m_Lua` | `Scope<sol::state>` | the VM |
| `m_Classes` | `std::unordered_map<AssetHandle, Scope<ScriptClass>>` | class cache |
| `m_Instances` | `std::unordered_map<entt::entity, Scope<ScriptInstance>>` | — |
| `m_Ordered` | `std::vector<ScriptInstance*>` | non-owning; creation order; every iteration uses it |
| `m_ActiveScene` | `Scene*` | non-owning |
| — | — | the watchdog deadline is not a member of the engine. A Lua hook is handed the `lua_State` and nothing else, and
5.4.9 has no `lua_userdatum` to carry a pointer through, so the deadline of the call in flight lives with the
`ScriptCallScope` that set it (`Scripting/ScriptVM.h`), which is also what the one-off importer of §4.4.8 uses. |
| `m_ErrorCount` | uint32 | — |

**Ownership:**
- A play session is a **`RuntimeSession`**: owned by `EditorContext` during play-in-editor and test runs, and by `RuntimeLayer` in the game. It owns the running `Scene` and one `ScriptEngine` for the whole session. The VM survives `Scene.Load`; the `RuntimeSession` performs the load **after** the frame ([05-ECS-Scene.md §5.8.1](05-ECS-Scene.md)).
- The process-wide `ScriptApiRegistry` is built by `ScriptEngine::InitializeGlobal()` at application start (01 startup step 7), with no VM, and released by `ScriptEngine::ShutdownGlobal()` (§9.5.1).
- `ScriptEngine` owns the VM, every `ScriptClass` and every `ScriptInstance`.
- Lua values referencing engine objects (`Entity`, proxies, `Asset`) hold **IDs, not pointers**, and are validated on every use (§9.5.3). So they can safely outlive the objects they refer to.

**Threading:** everything in this chapter is **main-thread only**, including the VM, all bindings and all callbacks. The ScriptEngine asserts it on every public entry point.

### 9.3.2 VM creation (`BeginSession`) — exact order

1. Create `m_Memory` with the soft and hard limits. Create `m_Lua` with the `sol::state(lua_CFunction, lua_Alloc, void*)` constructor, passing `sol::default_at_panic`, `ScriptAllocator` and `m_Memory` (§9.3.3).
2. Open the libraries with `open_libraries`: `sol::lib::base`, `coroutine`, `string`, `table`, `math`, `utf8`, `os`, `package` and `debug`.
3. **Apply the sandbox.** After this step only these globals exist (everything else is set to `nil`):

| Global | Contents kept |
|---|---|
| base | `assert`, `error`, `getmetatable`, `ipairs`, `next`, `pairs`, `pcall`, `rawequal`, `rawget`, `rawlen`, `rawset`, `select`, `setmetatable`, `tonumber`, `tostring`, `type`, `xpcall`, `_VERSION`, `_G` |
| `print` | replaced: concatenates `tostring` of its arguments separated by tabs → `Log.Info` |
| `load` | replaced: `load(chunk: string, [chunkname="=load"], [mode], [env])`. `mode` is forced to `"t"` (text only), and `chunk` must be a string (function readers rejected). Otherwise standard. |
| `collectgarbage` | replaced: accepts only `"count"`, `"collect"` and `"step"`; anything else raises |
| `coroutine` | all functions |
| `string` | all functions **except** `string.dump` |
| `table`, `utf8` | all functions |
| `math` | all functions; `math.random` and `math.randomseed` are replaced by versions backed by the session PRNG (§9.6.4) |
| `os` | only `clock`, `time`, `date`, `difftime` |
| `debug` | only `traceback` |
| `package` | `loaded` and `preload`; `package.searchers` is replaced by `{ preloadSearcher, vfsSearcher }` and is internal: no script API describes it |
| `require` | the standard `require` using the searchers above |

   Removed: `dofile`, `loadfile`, `io`, `os.execute`/`exit`/`getenv`/`remove`/`rename`/`tmpname`/`setlocale`, `package.loadlib`, `package.cpath`, `package.path`, `package.searchpath`, every other `debug` function.

   `vfsSearcher(name)`: maps `"Utils.Math"` → `assets://Scripts/Utils/Math.lua`, reads it through the VFS, compiles it with `luaL_loadbufferx(..., "@Scripts/Utils/Math.lua", "t")`, and returns the loader. Not found → returns the message `no script 'Scripts/Utils/Math.lua'` as its first result (the standard searcher protocol: `findloader` puts its own `"\n\t"` in front of whatever a searcher reports, so the searcher does not repeat it).

   **Implementation notes (M11.6).** `ScriptRequire/ScriptRequire.cpp` holds both searchers and the `package` trim, and `ApplyScriptSandbox` is the only thing that decides what `package` looks like. Three things worth writing down:

   1. *The searchers are the only way in.* The four `package` fields above are removed before the searchers are replaced, so a module comes from a mount and from nowhere else. A session whose `ScriptSessionSettings::Vfs` is null therefore answers every module with "no script" rather than reaching for the file system: nothing is mounted, so nothing is found.
   2. *A module's chunk name is its path*, `"@Scripts/Utils/Math.lua"`, so a syntax error inside a module points at the file that has it and not at the `require` that asked for it.
   3. *A module is an ordinary chunk of the session's VM.* It is compiled and run there, so it gets that VM's sandbox, allocator and watchdog: a module cannot open a file, and a module that loops ends the call the way a callback that loops does.

   The searcher records nothing about which file a module came from, so [§9.4](#94-hot-reload-editor-sessions-only) step 4 does not ask it to: a reload drops `package.loaded[name]`, requires the name again and patches the table the first `require` returned (see the notes under §9.4).
4. Install the watchdog hook (§9.3.3).
5. Bind all API modules in this order: value types → `Math` → `Random` → `Log` → `Time` → `Input` (+ `Key`, `Mouse`, `Gamepad`) → `Entity` + component proxies → `Scene` → `Assets` → `Physics` → `Audio` → `UI` → `Debug` → `Renderer` → `Application` → `Storage` → `Test` → `ScriptBase` (coroutine methods). Each `Bind<Module>` looks up its entries' IDs in the already-built `ScriptApiRegistry` (§9.5.1) for coverage counting.
6. Create the persistent `Game` table: `Game = {}`.
7. **Strict globals.** Set a metatable on `_G`:
   - `__newindex(t, k, v)` raises `"assignment to undeclared global '<k>' (use 'local', or store shared data in Game)"`;
   - `__index(t, k)` raises `"undeclared global '<k>'"`.

   Engine code that defines globals after this point uses `rawset`.
8. Seed the PRNG: `Seed` if `Deterministic`, otherwise from `std::random_device`.
9. Load `Storage` from `StoragePath` (a missing file is an empty store; a corrupt file → `Warn` + empty store; the corrupt file is renamed to `Storage.json.corrupt`).

Any failure in steps 1–5 is an engine bug: `BS_CORE_VERIFY`.

### 9.3.3 Watchdog and allocator

**Allocator:**

`ScriptMemoryState` (struct, private to the Scripting folder):

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Used` | size_t | 0 | bytes currently allocated by the VM |
| `Peak` | size_t | 0 | highest `Used` this session |
| `SoftLimit`, `HardLimit` | size_t | from the settings | bytes |
| `SoftLimitExceeded` | bool | false | set by the allocator, handled after the current call |
| `SoftLimitReported` | bool | false | the `Error` log is written once per session |

`ScriptAllocator` is a free function with Lua's `lua_Alloc` signature (`void* (void* ud, void* ptr, size_t osize, size_t nsize)`); `ud` is the `ScriptMemoryState`. Behaviour:

- `nsize == 0` → `free(ptr)`; if `ptr != nullptr`, `Used -= osize`; return `nullptr`.
- Otherwise:
  - `newUsed = Used − (ptr ? osize : 0) + nsize`. When `ptr` is null, `osize` is a type tag, not a size.
  - If `newUsed > HardLimit` → return `nullptr`, and Lua raises `"not enough memory"` in the running code.
  - Otherwise `realloc(ptr, nsize)`; on success `Used = newUsed` and update `Peak`; if `Used > SoftLimit`, set `SoftLimitExceeded`.
- After every top-level call, the `ScriptEngine` checks `SoftLimitExceeded`. If set:
  - run `lua_gc(L, LUA_GCCOLLECT)`;
  - if still `Used > SoftLimit` and not yet reported, log `Error` `"Lua memory above soft limit: <Used> MB (limit <SoftLimit> MB)"`;
  - clear the flag.

**Watchdog:**
- `lua_sethook(L, &WatchdogHook, LUA_MASKCOUNT, 100000)` (every 100,000 VM instructions).
- Every top-level entry from C++ into Lua (callbacks, coroutine resumes, contact dispatch, `Evaluate`, `require` at session level) is wrapped in a `ScriptCallScope` RAII object:
  - **constructor**: if no deadline is active, `m_Deadline = now + TimeBudgetMs` and `m_DeadlineActive = true`;
  - **destructor**: clears it, but only if this scope set it, so nested calls (e.g. `SendMessage`) share the outer budget.
- `WatchdogHook`: if `m_DeadlineActive && steady_clock::now() > m_Deadline`, it calls `luaL_error(L, "script exceeded time budget of %d ms (infinite loop?)", TimeBudgetMs)`. The error unwinds that call only, and the instance becomes faulted (§9.3.7).
- `TimeBudgetMs` defaults (project settings, §9.9): editor sessions 2000, runtime Debug/Release 10000, runtime Dist 0 (disabled), test runs 2000.

The script importer of [04-AssetSystem.md §4.4.8](04-AssetSystem.md) needs the same three things — allocator, watchdog and sandbox — long before a session VM exists, and it gets them from `Basalt/Scripting/ScriptScratch.h`: `ScratchState` creates a `lua_State` with this allocator (`ScratchLimits::MemoryLimitBytes`), a `LUA_MASKCOUNT` watchdog of `ScratchLimits::TimeBudget` and the §9.3.3 sandbox, and copies whatever the chunk returned out into JSON so the caller never holds a Lua value. The session VM of §9.3.2 reuses `ScriptAllocator`, `WatchdogHook` and the sandbox list rather than reimplementing them.

### 9.3.4 Lifecycle callbacks

All callbacks are optional methods on the class, called with `self` = the instance table:

| Callback | Arguments | When |
|---|---|---|
| `OnCreate()` | — | Once per instance, see §9.3.5 |
| `OnEnable()` | — | After `OnCreate` if the entity is active, and whenever the entity's effective active state becomes true |
| `OnDisable()` | — | Whenever the effective active state becomes false; before `OnDestroy` if currently enabled |
| `OnFixedUpdate(dt)` | `dt: number` = fixed step | Each fixed step, before physics; enabled instances only |
| `OnUpdate(dt)` | `dt: number` = scaled frame delta | Each frame; enabled instances only; skipped while the scene is paused unless the class sets `PausedUpdate = true` |
| `OnLateUpdate(dt)` | `dt: number` | Each frame after every `OnUpdate`; enabled; skipped while paused |
| `OnCollisionEnter(other, contact)` | `other: Entity`, `contact: { Point: Vec3, Normal: Vec3, Impulse: number }` | Physics contact began ([07-Physics.md §7.4.4](07-Physics.md)) |
| `OnCollisionExit(other)` | `other: Entity` | Physics contact ended. `other` may already be marked destroyed; `other:IsValid()` tells you. |
| `OnTriggerEnter(other)` / `OnTriggerExit(other)` | `other: Entity` | A sensor overlap began or ended |
| `OnDestroy()` | — | Once, before the entity is removed (§9.3.6) |
| `OnReload()` | — | After a hot reload patched this instance's class (§9.4) |

Faulted, destroyed or disabled instances receive no callbacks, except that `OnDisable` and `OnDestroy` are still attempted on faulted instances at destruction. Errors in those two are logged and ignored.

### 9.3.5 Creation order

**Scene start** (`OnSceneStart`, called from `Scene::OnRuntimeStart` **after** physics bodies and audio sources exist):
1. Iterate all entities with a `ScriptComponent` in **creation order**, active or not.
2. For each: resolve the `ScriptClass` (load and cache the class table on first use: compile, run, validate it is a table, and set its metatable to `{ __index = ScriptBase }`). Create `self = setmetatable({}, { __index = classTable })`, `self.Entity = <Entity>`, and assign every property: the override if valid, else the default.
   - Script asset missing or errored → no instance; `Error` once per entity: `"'<entity>': script '<path>' failed to load; entity has no behaviour"`.
3. After **all** instances exist (so `e:GetScript()` works on any of them), call `OnCreate` on each instance in creation order.
4. Then, in creation order, call `OnEnable` for each instance whose entity is effectively active.

**Runtime creation** (`Scene.CreateEntity` + `AddComponent("Script")`, `Scene.Instantiate`, RPC entity creation during play): the `Scene` calls `CreateInstances(list)` with the new script entities in pre-order. The same steps 2–4 run for that list only, **synchronously** before the creating call returns. Instances created during a frame get their first `OnUpdate` in the **next** frame. Instances created during `OnFixedUpdate` get `OnFixedUpdate` from the next fixed step.

**NOTE (implementation, M11.3):** steps 1 and 2 of the creation order and step 2 of the stop order are
implemented (`ScriptClass.h`, `ScriptEngine::CreateInstances` / `OnSceneStart` / `OnSceneStop`). What is
**not** implemented yet, and where it lands:

- The class cache is `ScriptEngine::m_Classes`, keyed by asset handle. A class whose asset fails to
  load yields no instance and the one `Error` of step 2, once per entity.
- `self` is a Lua table with `{ __index = classTable }`, exactly as step 2 says. §9.3.5 also names a
  `ScriptBase` in the class table's own metatable; that base is the script API object model of §9.5.3
  and arrives with M11.5, so the class table is cached as the importer produced it.
- `self.Entity` and the property references of §9.3.5 are part of that same object model. A property
  whose type is a reference is left unset for now, and one `Warn` says so; the shape of a reference
  value is checked by `ScriptProperties.h` (see the M11.3 note at §9.2.3).
- Steps 3, 4 and everything in §9.3.6 are the callback surface: M11.4.

**NOTE (implementation, M11.4):** the callback surface exists. What follows is where it deviates or
is still owed.

- **Creation runs per entity, updates run per callback.** `OnCreate`/`OnEnable` of one entity both run
  before the next entity's, so `e:GetScript()` on a neighbour already works during `OnCreate` — that is
  step 3's whole point. The update callbacks run across all instances for one callback before the next
  callback, in creation order, which is what makes them comparable frame to frame.
- **A frame's creation is reconciled at the end of the frame**, not synchronously inside the creating
  call ([05-ECS-Scene.md §5.8.1](05-ECS-Scene.md) step 8). "Synchronously before the creating call
  returns" is unreachable from Lua because the `Script` component arrives after the entity it is added
  to. The observable rule the spec asks for is unchanged: `OnCreate` runs in the creating frame and the
  first `OnUpdate` in the next.
- **A callback whose class does not declare it is not looked up.** `ScriptClass::Callbacks` is a mask
  filled once when the class loads, so a frame with no scripts costs no Lua calls.
- **`OnUpdate` and `OnLateUpdate` are gated on the component's `Enabled`, `OnFixedUpdate` too;**
  `OnEnable`/`OnDisable`/`OnDestroy` are not, because toggling `Enabled` is not deactivation
  (§9.3.6 owns the active-state callbacks).
- **A faulted instance is skipped everywhere except teardown** (§9.3.7).
- **`SetActive` reaches the engine through `Scene::NotifyActiveChanged`**, which walks the subtree in
  depth-first pre-order and calls `ScriptEngine::OnEntityActiveChanged` per entity, parent before
  children. Coroutine pausing is M11.6.
- **A script error is one `Error` record carrying the Lua message and its traceback, and the instance
  is faulted.** §9.3.7's structured `File`/`Line` fields are not parsed out yet: they belong to the
  `script.error` event of M11.9, where they will be real fields on a real record rather than a parse of
  a log line nobody reads.

### 9.3.6 Destruction and stop order

- **Destroy-queue flush** ([05-ECS-Scene.md §5.7](05-ECS-Scene.md)), per entity, deepest first:
  1. stop and discard all of its coroutines;
  2. if enabled → `OnDisable`;
  3. `OnDestroy`;
  4. mark it destroyed and remove the instance.

  Physics and audio teardown for that entity happens after this.
- **`RemoveComponent("Script")` at runtime**: the same steps run immediately inside the call. If a script removes its own `Script` component, the currently running function finishes normally, and the instance receives no further callbacks.
- **`SetActive(false)`** on an entity: for it and every descendant whose effective state changes, in pre-order, `OnDisable` is called immediately. Coroutines of inactive instances are **paused** (not resumed) and continue once the entity is active again. `SetActive(true)` → `OnEnable` in pre-order.
- **Scene stop** (`OnSceneStop`, called from `Scene::OnRuntimeStop` **before** audio and physics shut down, so `OnDestroy` can still query them, and also before a deferred `Scene.Load` switches scenes):
  1. for every instance in **reverse** creation order: discard coroutines, `OnDisable` if enabled, then `OnDestroy`;
  2. clear the instances and the UI draw lists.

  The VM, `Game`, `package.loaded`, `Storage` and the class cache survive a `Scene.Load`.
- **EndSession** (play stop, game exit):
  1. `OnSceneStop` if a scene is active;
  2. `Storage.Save()` (errors → `Error` log);
  3. `lua_close` (by destroying `m_Lua`; `__gc` metamethods run here);
  4. destroy `m_Memory`.

> **NOTE (implementation, M11.4):** `EndSession` closes the VM but does not destroy the `sol::table`
> handles a caller is still holding — unreffing one of those after `lua_close` is a use-after-free, not
> a null. Callers that read a table out of a running session must copy the value or scope the handle
> before the session ends; the engine itself clears its own handles first.

### 9.3.7 Error handling

- Every C++ → Lua call uses `sol::protected_function` with a message handler that appends `debug.traceback`.
- **On error:**
  1. `m_ErrorCount++`;
  2. log `Error`, tag `Script`, message `"<file>:<line>: <message>\n<traceback>"`, with the structured fields `File` and `Line` filled for the console and the RPC;
  3. emit the RPC event `ScriptError { Entity, Script, File, Line, Message }`;
  4. mark the instance **faulted** and discard its coroutines.

  The game keeps running.
- An error inside a coroutine faults the owning instance in the same way.
- An error in a `WaitUntil` predicate faults it too.
- Errors in `OnDisable` or `OnDestroy` during destruction are logged, and destruction continues.
- Faulted instances are un-faulted by hot reload of their script (§9.4) or a play restart.
- In test mode, any script error fails the running test (§9.8).

## 9.4 Hot reload (editor sessions only)

Triggered by `FileWatcher` (a `.lua` file changed), by `script.write`, or by `script.reload`. Steps, for script asset `S`:

1. **Re-import `S`** (§9.2.3). On a compile, runtime or schema error: log the diagnostics, **keep the old class and the old asset data**, and stop. Running instances are untouched.
2. **Update the asset.** The asset manager swaps the `ScriptAsset` contents in place (`ReplaceContents`, [04-AssetSystem.md §4.7](04-AssetSystem.md)). The inspector refreshes. New properties appear with defaults. Overrides for removed properties stay in `ScriptComponent.Properties` until the scene is saved; saving drops them with one `Info` per entity.
3. **Patch the class.** If a session is active and `S` is in `m_Classes`:
   1. in the session VM, run the new chunk inside a `ScriptCallScope` to get `newTable`. If this fails, log it and stop (the old class stays);
   2. let `old` = the existing class table. For every key in `old` not in `newTable`: `old[key] = nil`. For every key in `newTable`: `old[key] = newTable[key]`. The metatable of `old` stays `{ __index = ScriptBase }`;
   3. recompute `ScriptClass::Callbacks`;
   4. for every instance of `S`, in creation order:
      - for each property in the new schema that the instance table doesn't have (`rawget(self, name) == nil`), assign the override or default;
      - un-fault the instance (its coroutines were already discarded when it faulted);
      - if `OnReload` exists, call it.
4. **Required modules.** If the changed file is a module loaded with `require` (present in `package.loaded`):
   - if its old value is a table, re-run the module chunk and patch the old table in place with the same key rules as step 3.2;
   - otherwise set `package.loaded[name] = nil`, so the next `require` reloads it.

   Script classes that captured module *locals* (`local M = require(...)`) see the patched table, because the table identity is unchanged.

Instances keep all their state (`self.*` fields) through a reload. That is the point of patching in place.

**Implementation notes (M11.7).** `ScriptEngine::ReloadClass` and `ScriptEngine::ReloadModule` are step 3 and step 4. Four things worth writing down:

1. *Step 3 takes the source from its caller.* Steps 1 and 2 belong to whoever imports the file: the importer re-reads it, and the asset manager swaps the contents. `ReloadClass(handle, source, chunkName, properties)` is handed the new source and the new schema, so a source that will not run can be refused without the old class, its instances or their state going with it -- and without an import having to happen first.
2. *The patch is two passes over string keys, and the keys come off after the walk.* A class table is keyed by the names of its methods, and `lua_tolstring` on a key that is not a string would rewrite that key on the way to reading it, so anything that is not a string is left alone. Removal happens after the first walk finishes, because taking a key out of a table `lua_next` is walking is not something the manual allows. The metatable is not a key, so `{ __index = ScriptBase }` survives on its own.
3. *A property the instance already has is not touched.* Step 3.4's `rawget(self, name) == nil` is the whole rule: a field a script wrote is its own, whether or not the new schema declares it, and only the ones the table does not have get the override or the default. A reload therefore never overwrites work a running game did.
4. *Step 4 patches by re-requiring, not by finding the file.* The searcher records no path, so `ReloadModule(name)` takes the old table out of `package.loaded[name]`, requires the name again -- which reads the file -- and patches the old table in place with step 3.2's rules. The identity a class captured as `local M = require(...)` is the one that survives, which is the property the step exists for. A module that raises on the way back is put back as it was, and a module whose value is not a table has no identity to keep and is simply dropped.

What step 3 does **not** do is undo anything: it un-faults an instance and runs `OnReload`, and a chunk that fails on load leaves the class exactly as it was. A reload is not a transaction over the game's state, and the section does not claim one.

## 9.5 Binding implementation

### 9.5.1 Registration pattern

Every API element is registered through the `ScriptApiRegistry`, which records documentation and wraps the callable for coverage counting.

**`ScriptApiKind`** (`enum class`, `uint8_t`): `Function`, `Method`, `PropertyRead`, `PropertyWrite`, `Constant`, `Callback`.

**`ScriptApiEntry`** (struct):

| Field | Type | Meaning | Example value |
|---|---|---|---|
| `ID` | uint32 | index in the registry, assigned by `Register` | `57` |
| `Module` | string | the global table, value type or component | `"Physics"`, `"RigidBody"`, `"Vec3"` |
| `Name` | string | function, method, property or constant name | `"Raycast"`, `"AddForce"`, `"x"` |
| `Kind` | `ScriptApiKind` | — | `Function` |
| `Signature` | string | the §9.6 signature in the documented notation | `"Physics.Raycast(origin: Vec3, direction: Vec3, maxDistance: number, [layerMask: integer = 0xFFFF], [includeTriggers: boolean = false]) -> RaycastHit\|nil"` |
| `Description` | string | one or more sentences, Markdown allowed | — |
| `Example` | string | 1–3 lines of Lua for the generated docs and stubs, written by the implementer of the entry | — |
| `CallCount` | uint64 | incremented only while coverage is enabled | 0 |

**`ScriptApiRegistry`** (class; one process-wide instance):

| Operation | Inputs → output | Behaviour |
|---|---|---|
| `Register` | `ScriptApiEntry` → uint32 ID | asserts that (`Module`, `Name`, `Kind`) is unique and that `Signature`, `Description` and `Example` are non-empty |
| `FindID` | module, name (`std::string_view`), `ScriptApiKind` → uint32 | asserts the entry exists |
| `Hit` | uint32 ID | increments `CallCount` if coverage is enabled; otherwise nothing |
| `SetCoverageEnabled` | bool | — |
| `ResetCounts` | — | sets every `CallCount` to 0 |
| `GetUncovered` | → `std::vector<const ScriptApiEntry*>` | entries with `CallCount == 0`, excluding `Kind == Callback`, in ID order |
| `GetEntries` | → `const std::vector<ScriptApiEntry>&` | index = ID |
| `GenerateMarkdown` | optional module filter → string | `Docs/ScriptingAPI.md` and RPC `script.apiReference` (§9.5.6) |
| `GenerateLuaLSStubs` | → string | `.basalt/types/engine.d.lua` (§9.5.6) |

**`Instrument(registry, id, callable)`** (function template): returns a callable with exactly the same parameters and return type as `callable`, which first calls `registry.Hit(id)` and then forwards every argument and the return value unchanged.

**Binding rules.** The registry is built once by `ScriptEngine::InitializeGlobal()`, **without a Lua VM**:

| Rule | Detail |
|---|---|
| Two functions per binding file | `void Describe<Module>(ScriptApiRegistry&)` registers the module's entries (name, kind, signature, description, example). `void Bind<Module>(sol::state&, const ScriptApiRegistry&, ScriptContext&)` binds the callables into a VM. |
| Docs without a VM | `InitializeGlobal` calls every `Describe<Module>`, so docs and LuaLS stubs can be generated without a session. |
| Registration macros | `BS_SCRIPT_FUNCTION(registry, table, Module, Name, callable)`, `BS_SCRIPT_METHOD(registry, usertype, Module, Name, callable)` and `BS_SCRIPT_PROPERTY(registry, usertype, Module, Name, memberPointer)`. Each looks the ID up with `FindID` (asserting it was described), wraps the callable with `Instrument` and installs it (`set_function` on a table, or a usertype member). A property registers both its `PropertyRead` and `PropertyWrite` entry, or only `PropertyRead` when read-only. No callable is installed any other way. |
| Module tables | Global modules (`Physics`, `Audio`, …) are created with `create_named_table("<Module>")`. |
| Value types | `Vec2`, `Vec3`, `Vec4`, `Quat` are `new_usertype<glm::…>` by value. Constructors use `sol::call_constructor` with `sol::factories`, one factory per constructor form in §9.6.2. Operators use `sol::meta_function::addition`, `subtraction`, `multiplication`, `division`, `unary_minus`, `equal_to` and `to_string`, with `sol::overload` where §9.6.2 lists several operand forms. `to_string` prints `Vec3(x, y, z)` with each component in `{:.4g}` format (the same pattern for the other types). |
| Optional parameters | `sol::optional<T>`; the binding applies the default documented in §9.6. |
| Returning nil | `sol::make_object(state, sol::lua_nil)` using a `sol::this_state` parameter. |
| Validation order | 1. the play-only check (`ScriptContext::RequirePhysics`, `RequireAudio`, `RequireScene`, `RequireInput`, each raising `"<Module>.<Function>: <system> is not running"`); 2. argument checks with `ScriptRequire` (§9.5.4); 3. the engine call; 4. result conversion (`ScriptUnwrap` for `Result<T>`). |
| Result tables | Tables returned to Lua (for example a raycast hit, §9.6.10) are built fresh on every call; no table is cached or shared. |
| Completeness | A test asserts that every described entry is bound and every bound entry is described (§9.10). |

`ScriptContext` holds the active `Scene*`, `PhysicsSystem*`, `AudioEngine*`, the `Input` state, the `OverlayRenderer` draw lists and the session settings. It is refreshed by the `ScriptEngine` on `OnSceneStart` and `OnSceneStop`.

**Implementation notes (§9.5.1, milestone M11.2).**

- `Hit` is a **const** member and the entry list is `mutable`. `Bind<Module>` is handed a `const ScriptApiRegistry&` and still has to count through it, and a call count is an observation of the registry rather than part of its logical state.
- `ScriptApiRegistry` is **not itself a singleton**: it is default-constructible, and `ScriptEngine` owns the one process-wide instance behind `GetApiRegistry`. A test therefore builds its own registry instead of registering throwaway entries into the process-wide one, where every later test in the binary would inherit them. `InitializeGlobal` is idempotent, so re-initialising after `ShutdownGlobal` keeps the first registry rather than describing every module into it twice.
- The list of `Describe<Module>` calls is one function, `DescribeAllModules(ScriptApiRegistry&)`, so adding a module is a one-line change in one place and the order §9.3.2 step 5 gives is visible at a glance.
- `Instrument` is declared in `ScriptApiRegistry.h` and needs no Lua. The `BS_SCRIPT_*` macros land with M11.5, the first module with a usertype to install onto. One question is settled there rather than here: how `BS_SCRIPT_PROPERTY(registry, usertype, Module, Name, memberPointer)` decides between registering a `PropertyWrite` entry and registering only `PropertyRead`. Component fields do not use this macro at all — §9.5.3 installs those generically from reflection, one `(Component, Field, PropertyRead|PropertyWrite)` pair per reflected field.

**Implementation notes (§9.5.1, milestone M11.5).**

- **The value types are not `new_usertype<glm::…>`.** They are full userdata over the engine's own `Vec2Value`/`Vec3Value`/`Vec4Value`/`ColorValue`/`QuatValue`, bound with the Lua C API in `ScriptValueTypes.cpp`, and the quaternion arithmetic is written out rather than delegated to glm. Two reasons, both load-bearing. First, `ScriptProperties.cpp` and the asset importer already read and write these five structs through the C API, so a sol2 usertype would be a second representation of the same value with its own conversion rules. Second, `QuatValue` is `(x, y, z, w)` while `glm::quat` is `(w, x, y, z)`; §9.6.2 fixes the former, and glm's ordering is the kind of difference that costs a day per reader. The row of the table above that says `new_usertype<glm::…>` describes the shape — by value, operators as metamethods, `{:.4g}` in `to_string` — and the implementation keeps that shape.
- **The instrumented closure lives in `ScriptApiBinding.{h,cpp}`**, not in `ScriptApiRegistry.{h,cpp}`: the registry has no Lua in its include graph and must not gain any. `ScriptPushFunction` carries the function, its entry ID and a pointer to the registry as three upvalues, so `Hit` happens on the way in and nothing else has to know about counting. `BS_SCRIPT_FUNCTION`, `BS_SCRIPT_METHOD`, `BS_SCRIPT_PROPERTY_READ` and `BS_SCRIPT_PROPERTY_WRITE` are the four macros; there is no `BS_SCRIPT_PROPERTY` that guesses, because whether a field is writable is a property of the reflected field (`FieldFlags::ScriptWritable`), not of the binding site.
- **Operators are installed without an entry.** `ScriptApiKind` has no kind for `+`, and inventing one would put six kinds in the registry that describe metamethods rather than callables. The operators are therefore bound uncounted, and `Scripting: registry complete` counts callables only. `tostring` is a metamethod too, for the same reason.
- **A constructor and a static are the same thing to Lua.** `Vec3` and friends are tables, so `Vec3(1, 2, 3)` goes through the table's `__call` with the table as the first argument and `Vec3.Lerp(a, b, t)` is a plain field. Every static therefore reads its arguments from index 1 upward, where a method reads them from index 2 — the one place in the value-type bindings where the two look alike and are not.
- **A partial constructor defaults the rest.** §9.6.2 lists `Vec3(x, y, z)`, `Vec3()` and `Vec3(other)`; `Vec3(1)` is not in the table, and it produces `(1, 0, 0)` rather than raising. `Color(r, g, b)` is the case that matters — the optional `a = 1` of the Color row falls out of the type's own default rather than out of an argument check.
- **A component the type does not have reads as `nil`.** §9.6.2 says "only the components the type has" and does not say what a missing one does; `nil` is what a table would do, and it fails loudly at the next use instead of silently reading 0.
- **`tostring` prints `-0` as `0`.** A rotation built from a quaternion product leaves a component that is negative zero, and a script author reading `Vec3(-1, -0, 0)` looks for a sign that is not there.
- **The type tables and the instance metatables are built once per VM.** `RegisterMetatables` uses `luaL_newmetatable` and skips a name already present, so `BeginSession` on a reused `lua_State` does not rebind; the type table itself is rebuilt every session because it holds no state.

### 9.5.2 Value types

- `Vec2`, `Vec3`, `Vec4` (with `Color` an alias of `Vec4`) and `Quat` are sol2 usertypes **over the glm types by value**.
- Crossing the C++ boundary **copies**. A component field read returns a new userdata; a write copies the value in. So `e.Transform.Translation.x = 5` modifies a temporary and does **not** change the transform. Write `local t = e.Transform.Translation; t.x = 5; e.Transform.Translation = t`.
- Inside Lua, assignment shares the userdata: after `local b = a`, `b.x = 1` changes `a` too. Use `Vec3(a)` or `a:Clone()` for a copy.

The generated docs and stubs state both rules on every vector-typed field.

### 9.5.3 Entity and component proxies

Two userdata types carry entity references. Both are plain value types private to the Scripting folder:

| Type | Field | Type | Meaning |
|---|---|---|---|
| `ScriptEntity` (the Lua `Entity`) | `SceneContext` | `Scene*` | non-owning; nullptr by default |
| | `Handle` | `entt::entity` | `entt::null` by default |
| | `ID` | `UUID` | 0 by default |
| `ComponentProxy` (the Lua `Transform`, `RigidBody`, …) | `Owner` | `ScriptEntity` | the entity the component belongs to |
| | `Descriptor` | `const ComponentDescriptor*` | non-owning; lives as long as the component registry |

- **Validation on every use:** `ResolveEntity(const ScriptEntity&)` checks that the `Scene` is the active scene, `registry.valid(Handle)`, the UUID matches, and the entity is not `PendingDestroy`. On failure it raises `"Entity '<name>#<id>' has been destroyed"` (the name is cached at userdata creation for this message).
- **Component proxies** look the component up **on every field access**, never caching a pointer: EnTT storage relocates when components are added. If the component was removed, accessing it raises `"<Component> was removed from entity '<name>#<id>'"`.
- `ComponentProxy` is one sol2 usertype with `__index`, `__newindex`, `__tostring` and `__eq` metamethods:
  - `__index(proxy, key)`:
    1. look in the descriptor's **method table** (hand-written methods registered by the component's binding file, §9.6.7);
    2. otherwise look in the **reflected fields** with `ScriptReadable` (converted per §9.5.5);
    3. otherwise raise `"<Component> has no field or method '<key>'"`.
  - `__newindex(proxy, key, value)`:
    1. the field must exist, else raise `"... no field '<key>'"`;
    2. it must be `ScriptWritable`, else raise `"<Component>.<key> is read-only"`;
    3. convert the value (a type mismatch raises `"<Component>.<key> expects <type>, got <luatype>"`);
    4. call `Descriptor->SetField(entity, fieldIndex, value)`. This path is shared with the inspector and RPC: it validates, clamps to `Range` (with `Warn` once per entity and field), runs the `OnChanged` hooks (physics body change, transform notification, audio apply) and marks the scene dirty in the editor.

  Every read and write records a coverage hit for the `(Component, Field, PropertyRead|PropertyWrite)` entry.
- **Shorthand:** `entity.<ComponentName>` resolves to `entity:GetComponent("<ComponentName>")` for every component except `ID`, `Name` and `Tag`. Those names are plain string properties of `Entity` (`e.Name`); the components remain reachable through `GetComponent("Name")`.

**Implementation notes (M11.5).** `ScriptEntity/ScriptEntity.cpp` implements the section, with four things written down here so the code and this chapter do not diverge:

1. *Validation resolves by UUID, never by handle.* `ResolveEntity` looks the entity up through `Scene::FindEntityByUUID` and requires both `Entity::IsValid()` — which is what folds in `PendingDestroyTag` — and a matching `GetHandle()`. An `entt::entity` is recycled, so a script holding a destroyed entity's userdata must not be able to see a stranger's components; the handle check is what stops that. The `Scene*` in the cache is the scene the userdata was made in.
2. *`ComponentProxy` holds no pointer.* It holds the owner `ScriptEntity` and the `const ComponentDescriptor*`, and re-runs `Descriptor->TryGet(entity)` on every field access. A `Descriptor->SetField` step 4 names does not exist; the shared path is `ComponentRegistry::ApplyPatch(descriptor, storage, {Field: value}, PatchSource::Script)` followed by `Descriptor->OnChanged`, which is exactly what the inspector and the JSON-RPC `component.set` handler run, and which is why clamping, validation and the `OnChanged` hooks are one implementation rather than three (§9.5.5).
3. *A field is installed only if it is visible **and** its type has a Lua form.* One predicate, `HasScriptForm`, is asked by the describe pass, `__index` and `__newindex`, so a type with no Lua spelling yet (an asset reference, an entity reference, a list of UUIDs, a `BVec3`, a `Custom` field) is not installed even where the flags say it is readable, and reads and writes raise the step 3 message rather than tripping an assert. The `ScriptReadable`/`ScriptWritable` flags are being filled in component by component as each module's Lua surface lands (§9.5.5); `Transform` and `BoxCollider` are the first.
4. *The coverage entries are generated.* `DescribeScriptEntity` describes one `(Component, Field, PropertyRead)` and `(Component, Field, PropertyWrite)` pair per script-visible field, with the signature `<Component>.<Field>: <Type>`, the field's tooltip as the description and the access this section documents as the example, so a described field and an installed field are the same list. `__index` and `__newindex` each record one hit.

`self.Entity` is set on every instance table when the instance is built, so a class method reaches its entity without a parameter. `GetScript(name)` and `SendMessage` are deferred: the engine has `ScriptEngine::GetInstance` but no call-by-name path yet, and both belong with the module that adds one.

### 9.5.4 Error convention: raise vs. return nil

**Raise a Lua error** for programmer mistakes. Message format: `"<Module>.<Function>: <reason>"` or `"<Type>:<Method>: <reason>"`. Cases:
- wrong argument type or count;
- an argument outside its documented range;
- unknown component, enum value, action, layer or property name;
- using a destroyed entity or a removed component;
- writing a read-only field;
- writing a field with no script form, including an asset reference, whether it is written through the proxy (`e.Mesh.Mesh = …`) or through `AddComponent`'s fields table (`AddComponent('Mesh', { Mesh = … })`). Both give the step 3 message, and a call that raises before writing has added nothing. A mesh or material belongs to the prefab the script instantiates, because a script cannot name an asset in a component field;
- calling an operation that doesn't apply (e.g. `AddForce` on a Static body, `MovePosition` on a Dynamic body);
- an invalid asset reference passed to an *action* (`Scene.Instantiate`, `Scene.Load`, `Mesh:SetMaterial`);
- calling a play-only API without a running scene (physics, audio and input in Edit context);
- calling `Test.*` outside a test run;
- `Wait*` outside a managed coroutine.

**Return `nil` (or `false`, or an empty table)** for *lookups* whose miss is a normal outcome:
- `Scene.FindByName`/`FindByID` → `nil`; `FindAll*` → `{}`;
- `Assets.Get` → `nil` (plus `Warn` once per path);
- the field shorthand `e.<Component>` → `nil` when the entity does not carry it. **`e:GetComponent(name)` raises** instead, and the two are not interchangeable: the shorthand is a read, and the method is how a script asks for something it is about to use, where a silent `nil` becomes `e:GetComponent('RigidBody').AddForce(...)`;
- `e:GetParent` → `nil` for a root; `e:GetScript` → `nil`;
- `Physics.Raycast` miss → `nil`;
- `Storage.Get` with no default → `nil`;
- `Scene.Destroy(entity)` → `false` when nothing was queued. **Not** `entity:Destroy()` on an already-destroyed entity: that entity is destroyed, so the raise bullet above owns it.

**Implementation:**
- Binding functions report errors by calling `ScriptRaise(fmt, args...)`, which throws `ScriptException` (derived from `std::runtime_error`). sol2's trampoline catches it and converts it into a Lua error with that message.
- `ScriptRequire(cond, fmt, args...)` raises when `cond` is false.
- `Result<T>` values from engine systems are converted by `ScriptUnwrap(result, "<Module>.<Function>")`, which raises with the error's message.
- **This is the only place engine code throws**, and the exception never leaves a sol2 trampoline ([03-CoreSystems.md §3.1](03-CoreSystems.md)).

### 9.5.5 Type conversion (reflected `FieldType` ↔ Lua)

| FieldType | Lua read | Lua write accepts | Error on write |
|---|---|---|---|
| `Bool` | `boolean` | `boolean` | other types |
| `Int32` / `UInt32` | `integer` | integer-valued `number` | fractional, or out of the C++ type's range |
| `Float` | `number` | `number` (finite) | NaN/Inf |
| `Vec2`/`Vec3`/`Vec4` | `VecN` (copy) | `VecN` | other types |
| `Quat` | `Quat` (copy) | `Quat` (normalised on write) | zero-length quaternion |
| `Color3` | `Color` with `a = 1` | `Color` (alpha ignored) or `Vec3` | — |
| `Color4` | `Color` | `Color` | — |
| `String` | `string` | `string` | > 65,536 bytes or invalid UTF-8 |
| `Enum` | `string` (value name) | `string` | unknown name (the message lists the valid names) |
| `BVec3` | `{ X = boolean, Y = boolean, Z = boolean }` (new table) | a table with boolean `X`, `Y`, `Z` | missing keys |
| `AssetHandle` | `Asset\|nil` | `Asset`, an assets-relative path `string`, or `nil` | wrong asset type, unknown path |
| `EntityRef` | `Entity\|nil` | `Entity` or `nil` | destroyed entity |
| `UUIDList` | `{Entity}` (read-only array) | — (read-only) | write |
| `Custom` | per-component binding (`Mesh.Materials` → `{Asset\|nil}`; `Script.Properties` is not exposed, use the instance) | per binding | per binding |

**Implementation notes (M11.5).** Both directions go through `ComponentRegistry::DecodeField` / `ComponentRegistry::EncodeField`, promoted from private helpers of `ComponentRegistry.cpp` to public statics for this purpose: the inspector, the JSON-RPC layer and the Lua proxy now share one conversion, so a range, a clamp, an enum name and a validation rule are one implementation. A conversion failure raises the message `DecodeField` builds, which already names the field.

The `BVec3`, `AssetHandle`, `EntityRef`, `UUIDList` and `Custom` rows are not reachable yet: a field whose type is one of them is not installed by the proxy (§9.5.3 note 3), whichever flags it carries. They arrive with the module that owns each — `BVec3` with the physics bodies, `AssetHandle` with `Mesh`/`MaterialInstance`/`Camera`, `EntityRef` and `UUIDList` with the relationship and prefab APIs.

### 9.5.6 Coverage and documentation

- Coverage counting is enabled only for test runs (`ScriptSessionSettings::TestMode`). The FeatureTest suite runs with it and fails on any uncovered entry ([13-Testing.md §13.4](13-Testing.md)).
- `Docs/ScriptingAPI.md` is regenerated by the build target `GenerateScriptDocs` (it runs `BasaltEditor --headless --null-gpu --generate-script-docs <out>`). CI fails if the committed file differs from the generated one, and `Editor: the committed references are the ones the registry renders` (13-Testing.md) compares both generated references with their checked-in copies on every test run.
- **LuaLS stubs** are written to `<Project>/.basalt/types/engine.d.lua` when a project opens. Every entry becomes `---@class` / `---@field` / `---@param` / `---@return` annotations with the description and example as comments.

## 9.6 Complete scripting API (1.0)

Every entry below is registered in `ScriptApiRegistry`, documented in the generated reference and covered by the FeatureTest suite. "Raises" lists the error conditions beyond the generic ones of §9.5.4 (wrong argument types always raise).

### 9.6.1 Global names

These are the only globals besides the sandboxed standard library: `Vec2`, `Vec3`, `Vec4`, `Color`, `Quat`, `Math`, `Random`, `Log`, `Time`, `Input`, `Key`, `Mouse`, `Gamepad`, `Scene`, `Assets`, `Physics`, `Audio`, `UI`, `Debug`, `Renderer`, `Application`, `Storage`, `Test`, `Game`, `Wait`, `WaitFrames`, `WaitUntil`, `WaitForFixedUpdate`.

`Game` is a plain table owned by the session. It persists across `Scene.Load` and is discarded when the session ends. Example: `Game.HighScore = Game.HighScore or 0`.

### 9.6.2 Value types

**Vec2 / Vec3 / Vec4**

| API | Returns | Details |
|---|---|---|
| `Vec2(x, y)`, `Vec3(x, y, z)`, `Vec4(x, y, z, w)` | `VecN` | numbers, finite |
| `Vec2()`, `Vec3()`, `Vec4()` | `VecN` | zero vector |
| `VecN(other)` | `VecN` | copy constructor |
| `v.x`, `v.y`, `v.z`, `v.w` | `number` | read/write; only the components the type has |
| `v + w`, `v - w`, `v * s`, `s * v`, `v * w`, `v / s`, `v / w`, `-v`, `v == w`, `tostring(v)` | `VecN`/`boolean`/`string` | component-wise; division by zero yields ±Inf (no raise); `==` is exact |
| `v:Length()` | `number` | Euclidean length |
| `v:LengthSquared()` | `number` | |
| `v:Normalized()` | `VecN` | unit vector; a zero vector returns a zero vector |
| `v:Dot(w)` | `number` | |
| `v:Cross(w)` (Vec3 only) | `Vec3` | right-handed |
| `v:Clone()` | `VecN` | copy |
| `VecN.Distance(a, b)` | `number` | |
| `VecN.Lerp(a, b, t)` | `VecN` | `t` clamped to [0, 1] |
| `Vec2.Zero`, `Vec2.One` | `Vec2` | a new value on each access |
| `Vec3.Zero`, `One`, `Up` (0,1,0), `Down`, `Right` (1,0,0), `Left`, `Forward` (0,0,−1), `Back` (0,0,1) | `Vec3` | a new value on each access |
| `Vec4.Zero`, `Vec4.One` | `Vec4` | |

**Color** (= `Vec4`; fields `r`, `g`, `b`, `a` alias `x`, `y`, `z`, `w`)

| API | Returns | Details |
|---|---|---|
| `Color(r, g, b, [a = 1])` | `Color` | linear values ≥ 0; values > 1 are allowed (HDR emissive) |
| `Color.FromHex(hex)` | `Color` | `"#RRGGBB"` or `"#RRGGBBAA"`, **sRGB** hex converted to linear (alpha stays linear); raises on malformed input |
| `Color.White`, `Black`, `Red`, `Green`, `Blue`, `Yellow`, `Cyan`, `Magenta`, `Gray` (0.5 linear), `Clear` (0,0,0,0) | `Color` | a new value on each access |

**Quat** (fields `x`, `y`, `z`, `w`; the constructor takes **x, y, z, w**, unlike glm's C++ constructor)

| API | Returns | Details |
|---|---|---|
| `Quat(x, y, z, w)` | `Quat` | not normalised by the constructor |
| `Quat.Identity` | `Quat` | a new value on each access |
| `Quat.Euler(pitch, yaw, roll)` | `Quat` | degrees, rotations about X, Y, Z: `q = AngleAxis(yaw, +Y) * AngleAxis(pitch, +X) * AngleAxis(roll, +Z)` (roll applied first, yaw last), the convention of [05-ECS-Scene.md §5.3.1](05-ECS-Scene.md) |
| `Quat.AngleAxis(degrees, axis)` | `Quat` | `axis` is normalised; zero axis raises |
| `Quat.LookRotation(forward, [up = Vec3.Up])` | `Quat` | rotation whose −Z points along `forward`; zero `forward` raises; `forward` parallel to `up` uses `Vec3.Back` as up |
| `Quat.Slerp(a, b, t)` | `Quat` | `t` clamped to [0, 1]; shortest path |
| `q * r` | `Quat` | composition (apply `r` then `q`) |
| `q * v` | `Vec3` | rotates the vector |
| `q:ToEuler()` | `Vec3` | `(pitch, yaw, roll)` in degrees, inverse of `Quat.Euler`; pitch in [−90, 90], yaw and roll in (−180, 180] |
| `q:Inverse()`, `q:Normalized()`, `q:Clone()` | `Quat` | |
| `q == r`, `tostring(q)` | `boolean`/`string` | exact component equality |

### 9.6.3 Math

| API | Returns | Details |
|---|---|---|
| `Math.Clamp(v, min, max)` | `number` | raises if `min > max` |
| `Math.Lerp(a, b, t)` | `number` | `t` clamped to [0, 1] |
| `Math.InverseLerp(a, b, v)` | `number` | clamped to [0, 1]; returns 0 when `a == b` |
| `Math.SmoothStep(a, b, t)` | `number` | Hermite interpolation; `t` clamped |
| `Math.Sign(x)` | `integer` | −1, 0 or 1 |
| `Math.Round(x)` | `integer` | half away from zero |
| `Math.MoveTowards(current, target, maxDelta)` | `number` | never overshoots; `maxDelta ≥ 0` (raises otherwise) |
| `Math.Approximately(a, b, [epsilon = 1e-5])` | `boolean` | `abs(a − b) ≤ epsilon` |
| `Math.Deg2Rad`, `Math.Rad2Deg` | `number` | constants π/180 and 180/π |

*Implementation status (M11.6).* Implemented. Two points the table leaves open:

- "`number`" keeps the type of its inputs. A function whose arguments all arrived as Lua integers answers with an integer, so `Math.Clamp(5, 0, 10)` is `5` and not `5.0`; one real argument anywhere makes the answer a real. `Math.Sign` and `Math.Round` are always integers, as the table says.
- `Math.InverseLerp` and `Math.Approximately` answer a fraction and a boolean, so they keep their own type whatever the endpoints were.

### 9.6.4 Random

One **xoshiro256\*\*** generator per session. In deterministic mode it is seeded with `Settings.Test.Seed` ([§9.9](#99-scripting-project-settings)), otherwise from `std::random_device`. `math.random`/`math.randomseed` use the same generator, with standard Lua semantics.

| API | Returns | Details |
|---|---|---|
| `Random.Seed(n)` | — | `n` integer; resets the generator |
| `Random.Value()` | `number` | in [0, 1) |
| `Random.Range(min, max)` | `integer` or `number` | both integers → integer in **[min, max] inclusive**; otherwise number in [min, max); raises if `min > max` |
| `Random.InsideUnitSphere()` | `Vec3` | uniform in the unit ball |
| `Random.Choice(array)` | any | uniform element of a non-empty array table; raises if empty |

*Implementation status (M11.6).* Implemented, with xoshiro256\*\* and splitmix64 seeding. The generator is one object for the process rather than one per `ScriptEngine`, because a session's bindings are installed into a single Lua state at a time; `BeginSession` reseeds, so two sessions in sequence do not share a stream and a deterministic seed gives the same draws on every machine. `Random.Value` is `next() / 2^64`, which tiles [0, 1) exactly; `Random.Range` with two integers adds the low end to `next() % span`, so both endpoints are reachable. `InsideUnitSphere` is spherical with a `cbrt` radius, so it needs no rejection loop and cannot spin. `math.random` and `math.randomseed` are re-pointed at the same generator with standard Lua semantics, and are **not** API entries: §9.6.1 does not list `math` as a module, and the reference would otherwise have to document a module the sandbox does not name.

### 9.6.5 Log

| API | Details |
|---|---|
| `Log.Trace(fmt, ...)`, `Log.Info`, `Log.Warn`, `Log.Error` | With no extra arguments, `tostring(fmt)` is logged as-is (no `%` processing); otherwise `string.format(fmt, ...)`, and a format error raises. Logged to the `Script` logger with the caller's `file:line`. `Log.Error` counts as an error in tests. |
| `print(...)` | `Log.Info` of the tab-joined `tostring` values |

*Implementation status (M11.6).* Implemented. `print` and `Log.Info` are one function: both build the message and hand it to the same writer, so they share the chunk-and-line attribution and differ only in the level, which is the caller's decision rather than the writer's. A value that is not a string goes through `tostring`, `luaL_tolstring` rather than `lua_tolstring`, so `print(nil)` prints `nil` and a table prints its address the way Lua does. The caller's position comes from `lua_getstack(state, 1, …)` plus `lua_getinfo(state, "Sl", …)` — the `l` is what fills `currentline`. A format error raises before anything is written, so a failed `Log` call never leaves a half-formatted line in the log.

### 9.6.6 Entity

| API | Returns | Details |
|---|---|---|
| `e.ID` | `string` | 16-char hex UUID, read-only |
| `e.Name` | `string` | read/write, ≤ 256 bytes |
| `e.Tag` | `string` | read/write, ≤ 64 bytes; `""` = no tag |
| `e:IsValid()` | `boolean` | false once destroyed (including pending destroy); **never raises** |
| `e:IsActive()` | `boolean` | effective state (self and all ancestors) |
| `e:IsActiveSelf()` | `boolean` | own flag only |
| `e:SetActive(active)` | — | `OnEnable`/`OnDisable` fire immediately (§9.3.6) |
| `e:HasComponent(name)` | `boolean` | raises for an unknown component name |
| `e:GetComponent(name)` | proxy or `nil` | |
| `e:AddComponent(name, [fields])` | proxy | `fields` is a table of field values applied after defaults (same conversions as proxy writes). Raises if the entity already has it, or for the always-present `ID`, `Name`, `Transform`. Runtime systems (physics, audio, scripts) start immediately. |
| `e:RemoveComponent(name)` | `boolean` | false if absent; raises for `ID`, `Name`, `Transform` |
| `e.<Component>` | proxy or `nil` | shorthand for `GetComponent` (all except `ID`, `Name`, `Tag`) |
| `e:GetParent()` | `Entity\|nil` | |
| `e:SetParent(parent, [keepWorld = true])` | — | `parent` an `Entity` or `nil` (root); raises on cycles |
| `e:GetChildren()` | `{Entity}` | ordered array (a new table) |
| `e:FindChild(name, [recursive = true])` | `Entity\|nil` | first match, depth-first pre-order |
| `e:Destroy()` | `boolean` | queues destruction of the entity and its descendants (end of frame); `false` if already destroyed |
| `e:GetScript()` | `table\|nil` | that entity's script instance (also when faulted) |
| `e:SendMessage(method, ...)` | any or `nil` | if the target's instance defines `method`, calls `instance:method(...)` in a protected call and returns its first result. An error faults the *target* instance and returns `nil`. Missing method or no script → `nil`. |
| `e == f`, `tostring(e)` | | equality by UUID; `"Entity(Player#9f3c0a1b22e4d5f6)"` |

### 9.6.7 Components

Every reflected field of every component is readable and writable from Lua with the names, types, defaults and ranges listed in [05-ECS-Scene.md §5.2](05-ECS-Scene.md) (physics ranges: [07-Physics.md §7.3](07-Physics.md); audio ranges: [08-Audio.md §8.3.2](08-Audio.md)), converted per §9.5.5. Writes clamp to range (with a warning) and take effect as described in each system's chapter. Fields marked read-only below raise on write. The tables list each component's **methods** and **script-only properties**.

**Transform** (fields `Translation: Vec3`, `Rotation: Quat`, `Scale: Vec3`, all local to the parent)

| API | Returns | Details |
|---|---|---|
| `t.EulerAngles` | `Vec3` | script-only property, degrees, read/write; derived from `Rotation` with `Quat:ToEuler`/`Quat.Euler` |
| `t:GetWorldPosition()` | `Vec3` | |
| `t:GetWorldRotation()` | `Quat` | |
| `t:GetWorldScale()` | `Vec3` | lossy for sheared transforms |
| `t:SetWorldPosition(p)` | — | writes the local Translation so the world position = `p` |
| `t:SetWorldRotation(q)` | — | |
| `t:GetForward()`, `t:GetRight()`, `t:GetUp()` | `Vec3` | world −Z, +X, +Y axes, unit length |
| `t:LookAt(target, [up = Vec3.Up])` | — | `target` a `Vec3` (world) or an `Entity`; sets the world rotation so −Z faces it; no-op if the target is at the same position |
| `t:Translate(delta, [space = "Local"])` | — | `"Local"`: `delta` along the entity's own axes; `"World"`: a world-space delta |
| `t:Rotate(eulerDegrees, [space = "Local"])` | — | `"Local"`: `Rotation = Rotation * Euler`; `"World"`: `worldRot = Euler * worldRot` |
| `t:TransformPoint(p)` / `t:InverseTransformPoint(p)` | `Vec3` | local ↔ world, including scale |
| `t:TransformDirection(d)` / `t:InverseTransformDirection(d)` | `Vec3` | rotation only |

*Implementation status.* The Transform table above is implemented, in
`ScriptEntity.cpp`, together with the `EulerAngles` script-only property. The rest of the
components' tables arrive with the subsystem that owns them. Three decisions the table leaves
open:

- **A member table is read by three places, not written in three.** `ComponentMembers` in
  `ScriptEntity.cpp` holds every method and script-only property, and `ProxyIndex`,
  `ProxyNewIndex` and the describe pass all consult that one table. The list a script can
  reach, the order names resolve in and the list `engine.docs` describes therefore cannot
  drift apart, and the (Component, Name, Kind) entry each hit is counted against comes from
  the same row (§9.5.3 step 1 and §9.5.6).
- **A method is a callable, a property is a value.** `t:GetForward` answers with the
  instrumented callable, so `t:GetForward()` works and the counted hit is the *call*;
  `t.EulerAngles` answers with the value, because reading the key *is* the read. Both go
  through the same `Hit`, and both are checked before the reflected fields of the same name
  (§9.5.3), so a method and a field can never both answer for one key.
- **A world matrix is decomposed, not quaternion-cast.** `quat_cast` of a mirrored basis
  answers with something unrelated to any rotation, so the determinant's sign is moved into
  the scale first, and a zero-length column keeps the identity rotation rather than dividing
  by nothing. A component's own scale cannot be zero (§5.2), but a chain of parents can make
  one column of the product degenerate.

Every scripted write ends in `Scene::NotifyTransformChanged`, because §5.3.5 gives that call
to every path outside physics, and every world reading goes through `Scene::GetWorldTransform`
rather than a cache: it multiplies the parent chain, so it is current between updates.

**Camera** (fields per §5.2)

| API | Returns | Details |
|---|---|---|
| `c:ScreenToWorldRay(screen)` | `Vec3, Vec3` | origin and unit direction for `screen: Vec2` in logical pixels (top-left origin of the game view) |
| `c:WorldToScreen(p)` | `Vec2, boolean` | logical-pixel position; `true` if in front of the camera and inside the view |
| `c:GetAspectRatio()` | `number` | width / height of the game view |

**Mesh** (fields `Mesh: Asset|nil`, `Materials: {Asset|nil}`, `CastShadows`, `ReceiveShadows`)

| API | Returns | Details |
|---|---|---|
| `m:GetSubmeshCount()` | `integer` | 0 if no mesh |
| `m:GetMaterial(slot)` | `Asset\|nil` | `slot` in [1, submesh count] (raises otherwise); the override or the mesh's default material |
| `m:SetMaterial(slot, material)` | — | `material`: an `Asset` of type Material, a path string, or `nil` (reset to the mesh default). Discards that slot's `MaterialInstance`. Invalid asset → raises. |
| `m:GetMaterialInstance(slot)` | `MaterialInstance` | a runtime-only clone of the slot's current material, owned by the entity; the same instance is returned on repeated calls; destroyed with the entity or by `SetMaterial` |

**MaterialInstance**

| API | Returns | Details |
|---|---|---|
| `mi:SetColor(param, color)` / `mi:GetColor(param)` | — / `Color` | `param`: `"BaseColor"` or `"Emissive"` |
| `mi:SetFloat(param, v)` / `mi:GetFloat(param)` | — / `number` | `"Metallic"` [0,1], `"Roughness"` [0,1], `"NormalScale"` [0,4], `"OcclusionStrength"` [0,1], `"EmissiveStrength"` [0,1000], `"AlphaCutoff"` [0,1], `"UVRotation"` (degrees); clamped |
| `mi:SetVec2(param, v)` / `mi:GetVec2(param)` | — / `Vec2` | `"UVOffset"`, `"UVScale"` |
| `mi:SetTexture(param, texture)` / `mi:GetTexture(param)` | — / `Asset\|nil` | `"BaseColorMap"`, `"MetallicRoughnessMap"`, `"NormalMap"`, `"OcclusionMap"`, `"EmissiveMap"`; `nil` = the built-in default |

An unknown `param`, or a type that doesn't match it, raises with the list of valid names.

**PostProcess, DirectionalLight, PointLight, SpotLight, SkyLight, Text, AudioListener, BoxCollider, SphereCollider, CapsuleCollider, MeshCollider** expose their fields only. For example `e.PointLight.Intensity = 20`.

**RigidBody** (fields per [07-Physics.md §7.3](07-Physics.md); the semantics of every method are in [07-Physics.md §7.7](07-Physics.md))

| API | Returns | Details |
|---|---|---|
| `rb:AddForce(v, [mode = "Force"])` | — | modes `"Force"` (N, next step), `"Impulse"` (N·s), `"VelocityChange"` (m/s), `"Acceleration"` (m/s², next step); Dynamic only |
| `rb:AddForceAtPosition(v, worldPos, [mode = "Force"])` | — | same modes |
| `rb:AddTorque(v, [mode = "Force"])` | — | `"Force"` (N·m) or `"Impulse"`; other modes raise |
| `rb:GetLinearVelocity()` / `rb:SetLinearVelocity(v)` | `Vec3` / — | m/s; set on Static or Kinematic raises |
| `rb:GetAngularVelocity()` / `rb:SetAngularVelocity(v)` | `Vec3` / — | **degrees/s** |
| `rb:MovePosition(p)` / `rb:MoveRotation(q)` | — | **Kinematic only**; world space; applied at the next fixed step |
| `rb:IsSleeping()` | `boolean` | |
| `rb:WakeUp()` / `rb:Sleep()` | — | Static raises |
| `rb:GetMass()` / `rb:SetMass(kg)` | `number` / — | [0.001, 1000000]; Dynamic only |

All `RigidBody` methods raise `"RigidBody:<Method>: '<name>' has no physics body"` if the body wasn't created (no collider, body limit), and `"... requires a Dynamic body"` / `"... requires a Kinematic body"` on a motion-type mismatch.

**CharacterController**

| API | Returns | Details |
|---|---|---|
| `cc:Move(velocity)` | — | sets the desired **horizontal** velocity (m/s, y ignored); persists until changed |
| `cc:Jump(speed)` | `boolean` | `speed` m/s > 0; true if grounded (the jump is applied at the next fixed step), false otherwise |
| `cc:SetVelocity(v)` | — | overrides the full velocity once at the next step (knockback) |
| `cc:IsGrounded()` | `boolean` | |
| `cc:GetGroundNormal()` | `Vec3` | zero vector when not grounded |
| `cc:GetVelocity()` | `Vec3` | |

**Script**: `s.Instance` → `table` (read-only; the same as `e:GetScript()`). `s.Script` → `Asset` (read-only at runtime; changing scripts at runtime is done with `RemoveComponent` + `AddComponent("Script", { Script = "Scripts/X.lua" })`).

**AudioSource** (fields per [08-Audio.md §8.3.2](08-Audio.md))

| API | Returns | Details |
|---|---|---|
| `a:Play()` | — | from the start, or resumes if paused |
| `a:Stop()` | — | stops and rewinds |
| `a:Pause()` / `a:Resume()` | — | |
| `a:IsPlaying()` / `a:IsPaused()` | `boolean` | |
| `a:Seek(seconds)` | — | clamped to [0, length] |
| `a:GetPlaybackPosition()` / `a:GetLength()` | `number` | seconds |

**Prefab** (read-only): `p.Prefab` → `Asset`, `p.SourceEntity` → `string`, `p.Overrides` → `{string}`.

**Implementation status (M12.7).** The reflected fields of every component are installed generically from reflection (§9.5.3). The **methods** arrive per component, each from the module that owns it, because most of them need a subsystem that does not exist yet. **The `RigidBody`, `CharacterController` and `AudioSource` methods in the tables above are implemented** (§9.6.10, `Scripting/ScriptPhysics.cpp`; §9.6.11, `Scripting/ScriptAudio.cpp`); `Mesh`, `MaterialInstance` and `Camera` are not. A method name that is not there is simply a key the component does not have, and `__index` raises the §9.5.3 step 3 message rather than returning nil — which is the documented behaviour for a key a component does not have, so nothing here is silently missing.

**A method is called with a colon.** `entity.RigidBody:GetMass()` passes the component proxy as `self` (§9.5.3 step 1); `entity.RigidBody.GetMass()` passes nothing, and the binding raises `"…; got no self at all"`. A method's owner is checked in two domains: a proxy of another component gets §9.5.3's message naming the type it got, and a dead entity gets `"Entity '<name>#<uuid>' has been destroyed"`.

**A physics method that the body cannot serve raises the engine's own error**, with the call named in front of it: `"RigidBody:SetLinearVelocity: 'Player' is not a body this operation applies to"`. §9.6.7's wording is a `Result` the script never sees; a Lua method has nowhere to put one but an error, and the engine's text is more useful than a paraphrase of it.

### 9.6.8 Scene

| API | Returns | Details |
|---|---|---|
| `Scene.CreateEntity([name = "Entity"], [parent])` | `Entity` | `Transform` at the identity (local to `parent`) |
| `Scene.Instantiate(prefab, [position], [rotation], [parent])` | `Entity` | `prefab`: an `Asset` or a path. `position`/`rotation` are **world space** (converted to local under `parent`); omitted → the prefab root's transform. Scripts in the new subtree get `OnCreate`/`OnEnable` before this returns. Raises for a missing or non-prefab asset. |
| `Scene.Destroy(entity)` | `boolean` | same as `entity:Destroy()` |
| `Scene.FindByID(id)` | `Entity\|nil` | `id`: 16-char hex string |
| `Scene.FindByName(name)` | `Entity\|nil` | first match, depth-first from roots in order |
| `Scene.FindAllByName(name)` / `Scene.FindAllByTag(tag)` | `{Entity}` | in creation order |
| `Scene.FindAllWith(componentName, ...)` | `{Entity}` | entities having **all** the listed components, in creation order; unknown names raise |
| `Scene.GetPrimaryCamera()` | `Entity\|nil` | the camera that renders the game |
| `Scene.Load(scene)` | — | `scene`: an `Asset` or a path. Records the request (`Scene::RequestLoadScene`); the `RuntimeSession` performs it **after the current frame** ([05-ECS-Scene.md §5.8.1](05-ECS-Scene.md)). A second call in the same frame replaces the first. Raises for a missing or non-scene asset. |
| `Scene.GetName()` | `string` | |
| `Scene.SetPaused(paused)` / `Scene.IsPaused()` | — / `boolean` | pause = no fixed updates, physics, `OnUpdate` or `OnLateUpdate`, except classes with `PausedUpdate = true`; audio is paused ([08-Audio.md §8.6](08-Audio.md)); `Time.DeltaTime` is 0 while paused |

Implementation notes (M11.6):

1. `Scene.Instantiate` is M14 and is not bound: it clones a prefab, which is the part of the asset system that
   arrives with it. The other eleven are bound.
2. Every call asks the engine for the scene it is driving rather than keeping one. A session outlives the scene
   it ran in, and a session that has not started its scene raises `Scene: there is no scene running` instead of
   answering nil: "there is no scene" and "there is no such entity" are different mistakes.
3. The two collection queries answer in **creation order** (5.8.2), not in the hierarchy order
   `Scene::FindEntitiesByName` uses. Creation order is the order the frame iterates in, and it is the order a
   script that spawned a hundred enemies expects back.
4. `Scene.Load` refuses an asset that is not a scene at once, and its message quotes the path or the handle the
   script passed. A request that cannot be honoured should not cost a frame to say so.
5. `Scene.Destroy` answers `false` for an entity that is already gone rather than raising, which is
   9.5.3's rule for a destroyed entity applied to a function that takes one.
6. `Scene.GetPrimaryCamera` is the script's view of the rule of 06-Renderer.md §6.4.4 step 1, and the rule now
   lives in `Scene::FindPrimaryCamera()`; the editor's two copies of it were replaced with that call.

### 9.6.9 Assets

| API | Returns | Details |
|---|---|---|
| `Assets.Get(path)` | `Asset\|nil` | an assets-relative path or `engine://` path; `Warn` once per missing path |
| `Assets.GetByID(id)` | `Asset\|nil` | 16-char hex handle |
| `asset.ID` | `string` | read-only |
| `asset.Type` | `string` | `"Texture2D"`, `"EnvironmentMap"`, `"Mesh"`, `"Material"`, `"AudioClip"`, `"Font"`, `"Script"`, `"Prefab"`, `"Scene"` |
| `asset.Path` | `string` | assets-relative or `engine://` path |
| `asset == other` | `boolean` | by handle |

Implementation notes (M11.6):

1. An `Asset` value names an asset; it does not carry one. It holds the handle, and `Type` and `Path` are read
   from the registry of the scene's asset manager on every access, so a hot reload of the source behind a handle
   shows up in what the script reads rather than in a snapshot taken when the value was pushed.
2. `Assets.Get` on a path the registry does not know warns once per path, which is the module's own doing: the
   manager reports once per **handle**, and a path with no handle has nothing to report against. A handle the
   registry knows but cannot load is the manager's case and serves the type's error asset.
3. `Assets.GetByID` raises for anything that is not 16 hex digits, and answers nil for one the registry does not
   know. The two are different mistakes: the first is a malformed argument and the second is an asset that is
   not there.
4. A session that has not started its scene has no manager, so both lookups raise rather than answer nil: "no
   asset" and "nowhere to look" are different things to a script.

### 9.6.10 Physics

`layerMask` defaults to all layers (`0xFFFF`). All functions raise `"Physics.<Function>: physics is not running"` outside a play session. A hit is a table `{ Entity = Entity, Point = Vec3, Normal = Vec3, Distance = number }`.

| API | Returns | Details |
|---|---|---|
| `Physics.Raycast(origin, direction, maxDistance, [layerMask], [includeTriggers = false])` | hit or `nil` | `direction` non-zero (normalised internally); `maxDistance` > 0 |
| `Physics.RaycastAll(origin, direction, maxDistance, [layerMask], [includeTriggers = false])` | `{hit}` | sorted by distance |
| `Physics.SphereCast(origin, radius, direction, maxDistance, [layerMask], [includeTriggers = false])` | hit or `nil` | `radius` > 0 |
| `Physics.OverlapSphere(center, radius, [layerMask], [includeTriggers = false])` | `{Entity}` | creation order |
| `Physics.OverlapBox(center, halfExtents, [rotation = Quat.Identity], [layerMask], [includeTriggers = false])` | `{Entity}` | |
| `Physics.GetGravity()` / `Physics.SetGravity(v)` | `Vec3` / — | m/s², each component [−1000, 1000] |
| `Physics.LayerMask(name, ...)` | `integer` | OR of the named layers' bits; unknown name raises |

**Implementation status (M12.7).** Implemented, with three notes. `Physics.LayerMask` raises with no name at all as well as with an unknown one, because §9.6.10's variadic signature has no other reading of "OR of the named layers". A non-positive `maxDistance`, `radius` or `speed`, and a zero-length or non-finite `direction`, raise rather than returning nothing. `Physics.SetGravity` clamps each component to ±1000 and warns, which is the §9.6.12 rule for a value out of range rather than a raise: gravity is a setting a script writes on a timer.

The overlap functions report a sensor only when `includeTriggers` is true, which is what the flag says and what Jolt's `CollideShape` does with a body filter; a sensor is otherwise invisible to an overlap.

### 9.6.11 Audio

| API | Returns | Details |
|---|---|---|
| `Audio.PlayOneShot(clip, [position], [volume = 1], [group = "SFX"])` | `Voice\|nil` | `clip`: an `Asset` or a path; `position` `Vec3` → spatial, `nil` → 2D; `volume` [0, 2]; `group` `"Master"`, `"Music"`, `"SFX"`. Returns `nil` (with a warning) if the clip can't play. Raises for a non-audio asset. |
| `Audio.StopOneShot(voice)` | — | no-op if it already finished or was stolen |
| `Audio.SetGroupVolume(group, volume)` / `Audio.GetGroupVolume(group)` | — / `number` | [0, 1]; session-only |
| `Audio.StopAll()` | — | one-shots and all sources |

### 9.6.12 Input

Keys, buttons and axes are given as enum values (`Key.Space`) or their name strings (`"Space"`); unknown names raise. Gamepads are numbered **1–4**. Mouse coordinates are logical pixels in the game view (top-left origin). In the editor, input reaches the game only while the viewport is focused in play mode, or when injected (RPC, `Test`).

| API | Returns | Details |
|---|---|---|
| `Input.IsKeyDown(key)` | `boolean` | held this frame |
| `Input.IsKeyPressed(key)` / `Input.IsKeyReleased(key)` | `boolean` | transition this frame |
| `Input.IsMouseButtonDown(button)`, `IsMouseButtonPressed`, `IsMouseButtonReleased` | `boolean` | |
| `Input.GetMousePosition()` | `Vec2` | logical pixels (`InputState.MousePosition ÷ content scale`) |
| `Input.GetMouseDelta()` | `Vec2` | logical pixels since last frame (valid in `Locked` mode too) |
| `Input.GetScrollDelta()` | `Vec2` | wheel ticks this frame (y = vertical) |
| `Input.IsGamepadConnected(index)` | `boolean` | `index` in [1, 4] (raises otherwise) |
| `Input.IsGamepadButtonDown(index, button)`, `IsGamepadButtonPressed`, `IsGamepadButtonReleased` | `boolean` | |
| `Input.GetGamepadAxis(index, axis)` | `number` | sticks [−1, 1] with **+Y = up**, radial dead zone 0.15 (rescaled); triggers [0, 1] |
| `Input.IsActionDown(action)`, `IsActionPressed`, `IsActionReleased` | `boolean` | actions from project settings; unknown name raises |
| `Input.GetActionValue(action)` | `number` | [−1, 1]; buttons give 0/1, axis bindings their value |
| `Input.SetCursorMode(mode)` / `Input.GetCursorMode()` | — / `string` | `"Normal"`, `"Hidden"`, `"Locked"` |

**`Key` values** (integer values equal GLFW key codes):

`Space`, `Apostrophe`, `Comma`, `Minus`, `Period`, `Slash`, `D0`, `D1`, `D2`, `D3`, `D4`, `D5`, `D6`, `D7`, `D8`, `D9`, `Semicolon`, `Equal`, `A`, `B`, `C`, `D`, `E`, `F`, `G`, `H`, `I`, `J`, `K`, `L`, `M`, `N`, `O`, `P`, `Q`, `R`, `S`, `T`, `U`, `V`, `W`, `X`, `Y`, `Z`, `LeftBracket`, `Backslash`, `RightBracket`, `GraveAccent`, `Escape`, `Enter`, `Tab`, `Backspace`, `Insert`, `Delete`, `Right`, `Left`, `Down`, `Up`, `PageUp`, `PageDown`, `Home`, `End`, `CapsLock`, `ScrollLock`, `NumLock`, `PrintScreen`, `Pause`, `F1`, `F2`, `F3`, `F4`, `F5`, `F6`, `F7`, `F8`, `F9`, `F10`, `F11`, `F12`, `F13`, `F14`, `F15`, `F16`, `F17`, `F18`, `F19`, `F20`, `F21`, `F22`, `F23`, `F24`, `F25`, `KP0`, `KP1`, `KP2`, `KP3`, `KP4`, `KP5`, `KP6`, `KP7`, `KP8`, `KP9`, `KPDecimal`, `KPDivide`, `KPMultiply`, `KPSubtract`, `KPAdd`, `KPEnter`, `KPEqual`, `LeftShift`, `LeftControl`, `LeftAlt`, `LeftSuper`, `RightShift`, `RightControl`, `RightAlt`, `RightSuper`, `World1`, `World2`, `Menu`.

**`Mouse` values:** `Left`, `Right`, `Middle`, `Button4`, `Button5`, `Button6`, `Button7`, `Button8`.

**`Gamepad` values** (GLFW gamepad mapping):
- buttons: `A`, `B`, `X`, `Y`, `LeftBumper`, `RightBumper`, `Back`, `Start`, `Guide`, `LeftThumb`, `RightThumb`, `DpadUp`, `DpadRight`, `DpadDown`, `DpadLeft`;
- axes: `LeftX`, `LeftY`, `RightX`, `RightY`, `LeftTrigger`, `RightTrigger`.

Passing an axis to a button function, or a button to an axis function, raises.

*Implementation status (M11.6).* Implemented, with three notes.

**The constants are not registry entries.** `Key`, `Mouse` and `Gamepad` are empty tables whose `__index` resolves through the engine's own name tables (`KeyCodeFromString` and its three siblings), so a value a script reads and a name it may pass to `Input` are one list and cannot drift. They are deliberately not `ScriptApiRegistry` entries: §9.5.1 requires every entry to carry a description and an example, which for 161 keys would be 161 copies of one sentence, and §13.6.1's coverage kinds have no `Constant`, so describing them would fail the coverage gate by construction. A constant is a read and not a call (§9.5.3), and nothing here is counted.

**A button and an axis of the same name are two different numbers.** `Gamepad.A` is 0 and so is `Gamepad.LeftX`, so a whole number is read as the calling function's own kind — `Input.GetGamepadAxis(1, 0)` is an axis — while a *name* carries its own kind and a name from the neighbouring namespace raises with what it actually is.

**`Input` carries the two things a window owns.** `SetCursorMode` has to reach the window, so `Application` registers it with `Input::SetWindow` at startup and `Input` forwards; `GetCursorMode` answers from the window when there is one and from the remembered mode otherwise, so a headless or unit-test run never raises. The content scale is cached in `Input` from `WindowContentScaleEvent` for the same reason: the division §9.6.12 asks for happens in the binding (03-CoreSystems.md §3.6.3) and the value is 1 when no window has ever reported one.

### 9.6.13 Time (all read-only except `TimeScale`)

| API | Type | Details |
|---|---|---|
| `Time.DeltaTime` | `number` | scaled frame delta, seconds (0 while paused); equals `FixedDeltaTime` in deterministic mode |
| `Time.UnscaledDeltaTime` | `number` | real frame delta, clamped to 0.1 |
| `Time.FixedDeltaTime` | `number` | `1 / Physics.FixedRate` (or the scene's `FixedDeltaTimeOverride`) |
| `Time.TimeSinceStart` | `number` | scaled seconds since the scene started |
| `Time.FrameCount` | `integer` | frames since the scene started (first frame = 1) |
| `Time.TimeScale` | `number` | read/write, [0, 100], default 1 |

*Implementation status (M11.6).* Implemented. `Time` keeps no clock: every field is a read of the `TimeState` of the scene the session is driving, so a callback that runs between two updates sees this frame's delta and a `TimeScale` a script writes reaches the fixed step. Before the scene starts and after it stops every field reads zero, which is what a scene that has not run reads anyway, and a write raises rather than going nowhere.

A read-only field **raises** on a write rather than being ignored, and a field the section does not list raises too; a *read* of an unknown field is `nil`, the way a value type answers a constant it does not have (§9.6.2). Counting follows §9.5.3: the read is counted by the lookup and the write by the assignment, so `TimeScale` has one entry of each kind.

### 9.6.14 Coroutines

Coroutine methods live on every script instance (via `ScriptBase`). Wait functions are globals that may only be called inside a coroutine the engine is running.

| API | Returns | Details |
|---|---|---|
| `self:StartCoroutine(fn, ...)` | `Coroutine` | creates the coroutine and **runs it immediately** until its first wait or its end |
| `self:StopCoroutine(co)` | — | no-op if already finished |
| `self:StopAllCoroutines()` | — | |
| `co:IsRunning()` | `boolean` | false when finished or stopped |
| `Wait(seconds)` | — | resumes after `seconds` of **scaled** time; `seconds ≥ 0` |
| `WaitFrames(n)` | — | resumes `n ≥ 1` frames later |
| `WaitUntil(predicate)` | — | `predicate()` is evaluated each frame at the resume point; resumes when it returns truthy |
| `WaitForFixedUpdate()` | — | resumes after the next fixed step's `OnFixedUpdate` |

**Resume points:**
- `Seconds`, `Frames` and `Until` waits resume after all `OnUpdate` calls of the frame. Instances are taken in creation order, and each instance's coroutines in start order.
- `FixedUpdate` waits resume right after `OnFixedUpdate` in each fixed step.

**Lifetime:**
- Coroutines are **paused** while their entity is inactive or the scene is paused (unless the class has `PausedUpdate = true`).
- They are discarded when the entity is destroyed, when the instance faults, or at scene stop.

**Misuse:**
- `Wait*` called outside an engine-managed coroutine raises `"Wait can only be used inside a coroutine started with StartCoroutine"`.
- `coroutine.yield` with any other value inside a managed coroutine raises `"managed coroutines must yield through Wait/WaitFrames/WaitUntil/WaitForFixedUpdate"`.

Example:

```lua
function Board:OnCreate()
	self:StartCoroutine(function()
		while true do
			Wait(self.DropInterval)
			self:StepDown()
		end
	end)
end
```

**Implementation notes (M11.6).** `ScriptCoroutine/ScriptCoroutine.cpp` implements the section, with five things written down here so the code and this chapter do not diverge:

1. *The wait is the yield.* A C function that returns from inside a coroutine does not suspend it, so each `Wait*` validates its argument, pushes a light-userdata marker of its own followed by what it waits for, and calls `lua_yieldk`. The pump reads what came back after `lua_resume` and classifies it, which is why there is no thread-to-record map to keep in step: the yield itself carries the kind. A `coroutine.yield` of a script's own classifies as none of the four, and that is the misuse rule above.
2. *Where a wait may run is asked of the running thread, not of the module.* `lua_isyieldable` is the question the wait actually has: the call a script's callback is in is not suspendable, because the engine reaches it with a plain call which Lua marks non-yieldable, while a coroutine `StartCoroutine` resumed is. **Known limit:** a coroutine the *script* created and resumed inside one of its own frames is yieldable there too, so a `Wait` in it yields into that script's resumer instead of raising. Telling those two apart needs a registry of threads the engine started, which is more state than the rule is worth.
3. *A coroutine that raises carries no traceback.* When `lua_resume` gives up on a thread it discards that thread's frames and then clamps the thread's `ci->top` to the message it pushes, so nothing can be walked and nothing can be pushed: `luaL_traceback` on such a thread trips Lua's own stack-overflow check. §9.3.7 step 2's log line therefore carries the coroutine's message and no traceback, where a callback's error carries both.
4. *The handle is a userdata named `Basalt.Coroutine`, and its metatable is its own `__index`.* It names the entity and the ID, which is what makes stopping another instance's coroutine as well defined as stopping one's own. `IsRunning` is installed through the described-callable path like every other entry of the section, so asking a handle covers it.
5. *The pump iterates by ID.* A predicate that raises faults its instance and discards every record, and a resumed coroutine may start or stop one, so the due records are collected first and looked up again before each resume. The engine's own `ReportScriptError` is what discards a faulted instance's coroutines (§9.3.7 step 4), and `Scene`'s destroy stage and `OnSceneStop` reach the same discard through `RunTeardown`.

Frames are driven through `Scene::OnUpdateRuntime` in the tests rather than straight at the engine, so a wait is measured against the clock, the fixed-step accumulator and the destroy stage a real game uses.

### 9.6.15 Storage (persistent per-user data)

Values are booleans, numbers, strings, or tables nested at most 8 levels deep. Table keys must be strings, or form a 1..n array. The whole store is at most 1 MB serialized. It is backed by JSON at `user://Storage.json` in games and `<Project>/.basalt/Storage.json` in the editor.

| API | Returns | Details |
|---|---|---|
| `Storage.Set(key, value)` | — | `key` string, 1–256 bytes; raises on an unsupported value type, a depth > 8, or a store size > 1 MB |
| `Storage.Get(key, [default])` | any | a deep copy of the stored value, or `default`/`nil` |
| `Storage.Has(key)` | `boolean` | |
| `Storage.Delete(key)` | `boolean` | true if the key existed |
| `Storage.Save()` | `boolean` | writes atomically; false + `Error` log on I/O failure. Also called automatically at session end and on `Application.Quit()`. |

Implementation notes (M11.6):

1. The store is the session's in-memory copy of the file, loaded when the session starts (§9.3.2 step 9)
   and written when it ends. `Get` hands out a fresh table each call, which is what "a deep copy" buys a
   script: nothing changes the store except `Set`.
2. The 1 MB limit is measured on the compact serialization of the store **with the new value in place**, and a
   `Set` that would pass it raises without changing the store. A script that fills the store therefore never
   sees a half-written value.
3. An integer stays an integer. A store that turned `7` into `7.0` would come back a different-looking number,
   and `tostring` on it would say so.
4. A table that is neither a 1..n array nor a set of string keys is refused rather than quietly narrowed: a hole
   in the array is a hole in the file, and a table with both kinds of key is neither kind.
5. **A session with no storage path has no `Storage` global at all.** Reading it then raises as an undeclared
   name, which says what happened; a module that discarded its writes, or that logged an `Error` on every
   session end, would hide it instead.

### 9.6.16 UI (immediate-mode screen overlay)

Calls are valid in any callback and are drawn at the end of the frame in which they were made, on top of `TextComponent`s, in call order ([06-Renderer.md §6.13](06-Renderer.md)). Coordinates and sizes are logical pixels from the top-left of the game view.

| API | Returns | Details |
|---|---|---|
| `UI.DrawText(text, x, y, [size = 32], [color = Color.White], [font = default], [align = "Left"])` | — | `size` logical-pixel height [4, 512]; `font` an `Asset` or path; `align` `"Left"` (x = left edge), `"Center"` (x = centre), `"Right"` (x = right edge); `y` = top of the line; `\n` starts new lines |
| `UI.MeasureText(text, [size = 32], [font])` | `number, number` | width, height in logical pixels |
| `UI.DrawRect(x, y, width, height, color)` | — | filled rectangle; `width, height ≥ 0` |
| `UI.DrawImage(texture, x, y, width, height, [tint = Color.White])` | — | `texture` an `Asset` (Texture2D) or path |
| `UI.GetScreenSize()` | `number, number` | game view size in logical pixels |

### 9.6.17 Debug (no-ops in Dist builds)

`duration` is in seconds of **unscaled** time; `0` = this frame only. Default colour `Color.White`.

| API | Draws |
|---|---|
| `Debug.DrawLine(from, to, [color], [duration = 0])` | a line between two world points |
| `Debug.DrawRay(origin, direction, [color], [duration = 0])` | a line from `origin` to `origin + direction` (length = `direction` length) |
| `Debug.DrawBox(center, halfExtents, [rotation = Quat.Identity], [color], [duration = 0])` | a wireframe oriented box |
| `Debug.DrawSphere(center, radius, [color], [duration = 0])` | a wireframe sphere |

### 9.6.18 Renderer

| API | Type | Details |
|---|---|---|
| `Renderer.Settings.Quality` | `string` | `"Low"`, `"Medium"`, `"High"`, `"Ultra"`; read/write |
| `Renderer.Settings.VSync` | `boolean` | read/write (no effect in the editor viewport) |
| `Renderer.Settings.RenderScale` | `number` | [0.5, 2.0], read/write |

### 9.6.19 Application

| API | Returns | Details |
|---|---|---|
| `Application.Quit()` | — | runtime: saves `Storage` and exits after the current frame; editor: stops play mode |
| `Application.GetWindowSize()` | `number, number` | window size in logical pixels (framebuffer ÷ content scale) |
| `Application.SetFullscreen(enabled)` | — | runtime only; in the editor `Warn` once and no-op |
| `Application.IsEditor()` | `boolean` | |
| `Application.GetPlatform()` | `string` | `"Windows"`, `"macOS"`, `"Linux"` |

### 9.6.20 Test (test runs only; every function raises `"Test API is only available in test runs"` otherwise)

Functions marked *yields* may only be called from the test's `Run` coroutine. They advance frames.

| API | Details |
|---|---|
| `Test.Assert(condition, [message])` | fails the test if falsy |
| `Test.AssertEqual(actual, expected, [message])` | deep equality for tables; exact for numbers and vectors |
| `Test.AssertNear(actual, expected, epsilon, [message])` | numbers or vectors (component-wise) |
| `Test.Fail(message)` | fails immediately |
| `Test.Pass()` | ends the test as passed immediately |
| `Test.Log(message)` | appears in the test report |
| `Test.ExpectLogError(tag, messagePattern, [count = 1])` | declares that this test produces `count` `Error` records from `tag` whose message matches the Lua pattern (section 9.8.2 fails a case on any record the case did not expect; `tag` `"*"` accepts any tag) |
| `Test.WaitFrames(n)` *yields* | `n ≥ 1` |
| `Test.WaitSeconds(s)` *yields* | simulated (scaled) seconds |
| `Test.WaitUntil(predicate, [timeoutFrames = 600])` *yields* | fails the test on timeout |
| `Test.PressKey(key, [frames = 1])` *yields* | key down from the next frame for `frames` frames, then released; returns one frame after the release (so `IsKeyReleased` was observable) |
| `Test.SetKey(key, down)` | non-yielding; held until changed |
| `Test.PressAction(action, [frames = 1])` *yields* | as `PressKey`, for an action with value 1 |
| `Test.SetAction(action, value)` | non-yielding; `value` [−1, 1]; 0 releases |
| `Test.MouseMove(x, y)` | non-yielding; logical pixels; the position takes effect next frame |
| `Test.MouseClick(button, x, y)` *yields* | `x, y` in logical pixels; move, press for 1 frame, release; returns after 2 frames |
| `Test.Screenshot(name)` | captures the game camera at the end of this frame to `<Project>/.basalt/test-results/<test>/<name>.png`; `name` `[A-Za-z0-9_-]{1,64}` |

#### Implementation notes (M11.8)

- **The run belongs to the session, not to the runner** (§9.8.2 step 2 hands the runner a
  `TestRun` it did not create). `ScriptEngine::BeginSession` resets a `TestRun` and hands its
  address to `BindScriptTest` only when `ScriptSessionSettings::TestMode` is on; §9.8.2's rules are
  then written onto it through `ScriptEngine::GetTestRun()`. The binding happens inside the session,
  before a runner exists, so it cannot be the other way round.
- **`Test` is a global of every session, not only a test run's.** The section requires the message
  `"Test API is only available in test runs"`, which a missing global cannot produce, so each of the
  seventeen functions raises it when the session has no run to write to. The module is described in
  `ScriptApiRegistry` either way, so the coverage gate and `script.apiReference` see it.
- **A failure is recorded and then raised.** `Test.Assert`, `Test.AssertEqual`, `Test.AssertNear`,
  `Test.Fail` and `Test.Pass` all end the test's function with an error, which is the only way a C
  function stops the rest of a Lua function from running. The runner reads `TestRun::Status` before
  it reads the error, so the raise is a way out and not a second failure: the first failure of a test
  is the one that is kept (§9.8.2 step 5).
- **`Test.AssertEqual`'s message names the first differing key** -- `"key 'B': actual 2, expected 3"`,
  `"key 'A' is missing"`, or, when the shapes differ, both tables. Tables are rejected in O(1) by
  counting entries first, which is why a table of a different size never walks.
- **The six waits are the module's only interface with the runner.** A C function that returns from
  inside a coroutine does not suspend it, so each wait pushes a marker light userdata and its payload
  and yields; the runner reads the pair with `ClassifyTestYield` and does the frame arithmetic. The
  markers are the `Test` module's own rather than §9.6.14's, because a test coroutine belongs to the
  runner rather than to a `ScriptInstance` and the two sets have different rules (`WaitFrames` wants
  n ≥ 1, `WaitUntil` has a timeout). A yield with no marker is not a wait, so a runner that cannot
  read one treats it as a bare `coroutine.yield` instead of holding the test forever.
- **`PressKey`, `PressAction` and `MouseClick` hand the runner the whole schedule**, not a request:
  the code after a `lua_yieldk` never runs again, so one C function cannot inject, wait, release and
  wait. The runner owns `Input::Inject`, so it holds the key from the next frame for `frames` frames,
  releases it for one observable frame and only then resumes the test (§9.6.20's "returns one frame
  after the release").
- **The logical-pixel division is the binding's** (§11-AgentControl.md's rule, applied where the
  script's numbers arrive): `MouseMove` and `MouseClick` multiply by `Input::GetContentScale()` before
  injecting, so the input system keeps working in framebuffer pixels.
- **`Test.Screenshot` records a name and the runner takes the picture.** The module has neither the
  game camera nor a way to read a framebuffer, so the request lands in `TestRun::Screenshots` and the
  runner drains it after the frame is rendered, into the test's own results directory.
- **A wait outside the test's function raises**, named by the call that was made:
  `"Test.WaitFrames: can only be called from the test's Run function"`. `lua_isyieldable` is the test.
- **Key and mouse-button names are §9.6.12's rule, not a second copy of it**: the module reads them
  through `ReadScriptKey` and `ReadScriptMouseButton`, which `ScriptInput` exposes for this.

## 9.7 Agent and editor support

### 9.7.1 Generated reference and stubs
See §9.5.6. RPC `script.apiReference { Module }` returns `GenerateMarkdown(Module)`.

### 9.7.2 Templates (`script.create`)

- `Behaviour`: the class skeleton with `Properties = {}` and empty `OnCreate`/`OnUpdate`.
- `Empty`: `local M = {}` + `return M`.
- `Test`: the §9.8 file skeleton.

`ClassName` (default: the file name made into a Lua identifier, [§11.4.9](11-AgentControl.md)) becomes the local variable name.

The three skeletons live in one place, `Editor/Source/Editor/ScriptTemplates.h`, because the content browser's "New Lua script"
([§10.3.5](10-Editor.md)) and `script.create` both write them and an author and an agent must be handed the same file.

### 9.7.3 `Evaluate` (RPC `lua.eval`)

1. Compile `code` with `load(code, "=eval", "t")`. If compilation fails, retry with `"return " .. code` so plain expressions work. If both fail, return the first error.
2. Run it in the session VM inside a `ScriptCallScope` (watchdog applies). There is no `self`; it has full API access.
3. Convert the results to JSON:
   - one result → the value; several → an array; none → `null`;
   - `nil` → `null`; booleans, numbers and strings as-is;
   - `Vec*`/`Quat` → arrays;
   - `Entity` → `{ "Entity": "<id>", "Name": "<name>" }`;
   - `Asset` → `{ "Asset": "<id>", "Path": "<path>" }`;
   - tables → an object if all keys are strings, an array if the keys are exactly 1..n, otherwise an object with stringified keys;
   - depth > 16 → `"<max depth>"`; cycles → `"<cycle>"`; functions, threads and other userdata → `"<function>"`, `"<thread>"`, `"<userdata>"`.
4. Errors are returned as `ScriptError` with message and traceback. They do **not** fault any instance.

Without an active play session, `lua.eval` with `Context: "Edit"` creates a temporary read-only VM bound to the edit scene: every setter, `Create*`, `Destroy`, `Instantiate`, `Load`, physics, audio and input function raises `"read-only in Edit context"`. The VM is destroyed after the call.

## 9.8 Script tests (`Tests/*.test.lua`)

### 9.8.1 File format

```lua
-- Tests/LineClear.test.lua
return {
	Scene = "Scenes/Main.scene",       -- required: assets-relative path
	TimeoutFrames = 3600,              -- optional, default 3600, range [1, 1000000]
	Deterministic = true,              -- optional, default true
	Tags = { "Gameplay" },             -- optional; used by filters (tag:Gameplay)
	Run = function()                   -- exactly one of Run / Tests
		local board = Scene.FindByName("Board"):GetScript()
		board:DebugFillRow(1)
		Test.PressAction("HardDrop")
		Test.WaitUntil(function() return board.Score > 0 end, 300)
		Test.AssertEqual(board.LinesCleared, 1)
		Test.Screenshot("after_clear")
	end,
}
```

Instead of `Run`, a file may define `Tests = { CaseName = function() … end, ... }`. Each case runs in its **own fresh play session**, in name order. Test names are `<file stem>` (Run) or `<file stem>/<case>`. Invalid files (missing `Scene`, both or neither of `Run`/`Tests`, a bad type) produce a test **error** result with the reason.

### 9.8.2 Runner semantics (per test)

1. Load the scene, then start a play session with `TestMode = true`, `Deterministic` as declared, `Seed = Settings.Test.Seed`, and API coverage counting when the runner was asked for coverage.
2. Run the scene's normal start (§9.3.5).
3. Create the test coroutine from `Run` (or the case function). Each frame, after `OnLateUpdate` and the coroutine resumes, resume the test coroutine once, unless it is waiting (Test waits).
4. **Pass:** the function returns, or `Test.Pass()` is called.
5. **Fail** (the first one wins; the message is recorded):
   - an assertion fails;
   - `Test.Fail`;
   - any script error in any instance;
   - any `Error`/`Critical` log record (including Vulkan validation) that the case did not declare
     with `Test.ExpectLogError` -- a case that means to produce an error says so first, with the tag,
     the message pattern and the count, and a declaration that saw fewer records than it asked for is
     itself a failure;
   - `TimeoutFrames` frames elapse.
6. Stop the session. Results:
   - JUnit XML at `<Project>/.basalt/test-results/junit.xml`;
   - per test: name, status (`Passed`, `Failed`, `Error`), frames, duration, message, screenshots and log excerpt;
   - returned by RPC `test.run`.

Command line: `BasaltEditor --headless --project <P> --run-tests [--test-filter <glob>] [--test-report <file>]` ([01-Architecture.md §1.9.1](01-Architecture.md)).
- `--test-filter`: a glob on test names (`LineClear*`), or `tag:<Tag>`; default `*`.
- `--test-report`: JUnit XML path; default `<Project>/.basalt/test-results/junit.xml`.
- Exit code 0 if everything passed, 1 otherwise.
- `--coverage` enables API coverage and fails the run if any entry is uncovered (used by FeatureTest).

## 9.9 Scripting project settings

`<Game>.bsproj` → `Settings.Scripting` and `Settings.Test`:

```json
"Scripting": {
  "SoftMemoryLimitMB": 512,
  "HardMemoryLimitMB": 1024,
  "EditorTimeBudgetMs": 2000,
  "RuntimeTimeBudgetMs": 10000
},
"Test": {
  "Seed": 1
}
```

| Key | Type | Default | Range |
|---|---|---|---|
| `Scripting.SoftMemoryLimitMB` | int | 512 | [64, 8192] |
| `Scripting.HardMemoryLimitMB` | int | 1024 | [128, 16384]; must exceed `SoftMemoryLimitMB` (else it is set to soft + 128 with a Warn) |
| `Scripting.EditorTimeBudgetMs` | int | 2000 | [100, 60000] |
| `Scripting.RuntimeTimeBudgetMs` | int | 10000 | 0 (disabled) or [100, 600000]; Dist always uses 0 |
| `Test.Seed` | int | 1 | [0, 2^53] |

## 9.10 Tests of the scripting system (C++, in addition to [13-Testing.md §13.3](13-Testing.md))

Scripts used below are the fixtures in `Tests/Data/Lua/` ([13-Testing.md §13.3.1](13-Testing.md)). Unless a row says otherwise, each test starts an editor session (`EditorSession = true`, `TestMode = true`, `TimeBudgetMs = 2000`) on a scene containing only the entities the row names.

| Test | Given | When | Then |
|---|---|---|---|
| `Scripting: sandbox` | a fresh session | the sandbox probes read `io`, `dofile`, `loadfile`, `os.execute`, `string.dump`, `debug.getinfo`; call `load` with a binary chunk; read and write an undeclared global | every probed name is nil; `load` fails; both global accesses raise the §9.3.2 messages |
| `Scripting: watchdog` | `Spin.lua` (`while true do end` in `OnUpdate`) on one entity | one frame runs | the call is interrupted within the budget + 100 ms with the §9.3.3 message; the instance is faulted; the next frame runs normally |
| `Scripting: memory limit` | soft limit 64 MiB, hard limit 128 MiB | a script grows a table past 64 MiB, then past 128 MiB | one `Error` for the soft limit (not repeated); the hard limit raises `"not enough memory"` in the script |
| `Scripting: lifecycle order` | a script that appends each callback name to `Game.Log` | scene start, `Scene.Instantiate`, `SetActive(false)`/`SetActive(true)`, `Destroy`, scene stop | `Game.Log` equals the exact order of §9.3.4–§9.3.6 |
| `Scripting: property schema` | one script per property type with defaults, valid overrides and invalid overrides, plus one script per schema error | instances are created | values follow §9.2.2; invalid overrides use the default with a `Warn`; each schema error makes its asset errored with the §9.2.2 message |
| `Scripting: proxies` | a proxy for a component | the component is removed and the field written; separately, 1,000 components are added to other entities between two reads; separately, the entity is destroyed and accessed | the write raises the §9.5.3 message; both reads return the correct value; the access raises the documented destroyed-entity message |
| `Scripting: vector semantics` | an entity at Translation (0, 0, 0) | `e.Transform.Translation.x = 5`; then a whole-value assignment of `Vec3(5, 0, 0)` | the first leaves the transform unchanged; the second changes it |
| `Scripting: hot reload` | `Counter_v1.lua` running with `self.count` > 0 | reload to `Counter_v2.lua` (changed method, new property); then to `Broken_v2.lua` (syntax error); separately, a faulted instance's script is reloaded; separately, a required module is changed | the new method runs and `self.count` is kept; the new property has its default; the syntax error keeps the v2 code; the faulted instance runs again; the module table is patched in place |
| `Scripting: coroutines` | coroutines using `Wait`, `WaitFrames`, `WaitUntil` and `WaitForFixedUpdate` | frames run; the entity is deactivated and reactivated; the entity is destroyed | each resumes at the §9.6.14 resume point; none resumes while inactive; all are discarded on destroy |
| `Scripting: error convention` | one call for each raise case and each return-nil case listed in §9.5.4 | each is called | every raise case raises with the `"<Module>.<Function>: <reason>"` format; every lookup case returns nil, false or `{}` as listed |
| `Scripting: storage` | an empty store | set and save values of every supported type, reload; set a value making the store exceed 1 MB; start with a corrupt `Storage.json` | values round-trip; the oversized set raises; the corrupt file is renamed to `Storage.json.corrupt` and the store starts empty |
| `Scripting: eval` | a running session and, separately, the Edit context | `Evaluate` an expression, a statement, and values of every kind; in Edit context, a setter | the JSON results match §9.7.3; the Edit-context setter raises `"read-only in Edit context"` |
| `Scripting: API coverage gate` | coverage enabled and one described entry that the test never calls | `GetUncovered()` | it returns exactly that entry |
| `Scripting: registry complete` | `InitializeGlobal` has run and a session is active | every described entry is looked up in the VM | every described entry is bound and every bound callable has an entry |
