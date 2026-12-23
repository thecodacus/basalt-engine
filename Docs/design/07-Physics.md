# 07 — Physics (Jolt)

Conventions used in this chapter: right-handed, +Y up, metres, seconds, kilograms, Newtons. Angles in components and in Lua are **degrees**; everything handed to Jolt is **radians**. Jolt types (`JPH::Vec3`, `JPH::Quat`, `JPH::RVec3`) are converted from and to glm only inside `Basalt/Source/Basalt/Physics/` through `JoltUtils.h` (`ToJolt(glm::vec3)`, `ToGlm(JPH::Vec3)`, `ToJolt(glm::quat)`, `ToGlm(JPH::Quat)`). **No other folder includes a Jolt header.**

## 7.1 Library choice: Jolt Physics (decision)

**Decision:** Jolt Physics **v5.7.0** (MIT, C++17, CMake), pinned by commit in [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md). Jolt is built as a static library from its `Build/` CMake project. **02 §2.3 owns the exact option block.** For reference, it sets:

| CMake option | Value | Why |
|---|---|---|
| `USE_STATIC_MSVC_RUNTIME_LIBRARY` | `OFF` | the engine uses `/MD` everywhere |
| `OVERRIDE_CXX_FLAGS` | `OFF` | Jolt must not rewrite `CMAKE_CXX_FLAGS_*` |
| `INTERPROCEDURAL_OPTIMIZATION` | `OFF` | LTO is controlled by our Dist configuration |
| `ENABLE_ALL_WARNINGS` | `OFF` | Jolt's warnings-as-errors must not break our builds |
| `ENABLE_INSTALL` | `OFF` | |
| `ENABLE_OBJECT_STREAM` | `OFF` | we never use Jolt serialization |
| `CPP_RTTI_ENABLED` | `OFF` | Jolt does not need RTTI |
| `CPP_EXCEPTIONS_ENABLED` | `OFF` | Jolt does not throw |
| `FLOATING_POINT_EXCEPTIONS_ENABLED` | `OFF` | engine and Lua code may produce NaN/Inf; trapping would crash |
| `DOUBLE_PRECISION` | `OFF` | single precision is enough for game-sized worlds (< 10 km) |
| `CROSS_PLATFORM_DETERMINISTIC` | `OFF` | costs performance; we only need same-binary determinism (§7.2.6) |
| `GENERATE_DEBUG_SYMBOLS` | `ON` | |
| `JPH_BUILD_SHARED_LIBS` | `OFF` | static library |
| `JPH_USE_DX12`, `JPH_USE_VK`, `JPH_USE_MTL`, `JPH_USE_CPU_COMPUTE` | `OFF` | no GPU or compute physics |
| `DEBUG_RENDERER_IN_DEBUG_AND_RELEASE` | `ON` | Jolt's debug-draw hooks are available; collider wireframes are still drawn by our `DebugRenderer` (§7.8) |
| `PROFILER_IN_DEBUG_AND_RELEASE` | `OFF` | Tracy is used instead |
| `USE_AVX`, `USE_AVX2`, `USE_AVX512`, `USE_LZCNT`, `USE_TZCNT`, `USE_F16C`, `USE_FMADD` | `OFF` | x86-64 baseline is SSE4.2, so exported games run on any 2011+ CPU; ignored on arm64 |
| `USE_ASSERTS` | `ON` in Debug, `OFF` otherwise | Jolt asserts route to our assert handler (§7.2.1) |
| `OBJECT_LAYER_BITS` | `16` (Jolt default, not set by us) | we use 32 object layers (§7.2.4) |

The `Basalt` target links `Jolt` **PRIVATE**. No Jolt symbol appears in any public engine header.

**Why Jolt:**
- It is modern, actively maintained and shipped in AAA titles (Horizon Forbidden West).
- It is multithreaded with its own job system.
- It simulates deterministically for a given binary and API call order, which our deterministic test mode needs.
- It has a stable broadphase and good stacking (important for block games).
- It includes a ready-made `CharacterVirtual`.
- It builds cleanly with CMake on all three platforms.

**Alternatives rejected:**
- **Bullet:** dated API, weaker stacking, little maintenance.
- **PhysX 5:** heavy build, GPU features we don't need, awkward on macOS.
- **ReactPhysics3D:** smaller community, slower.

"Simple" is delivered by our wrapper: users see components and a small Lua API, never Jolt.

Reference: Jolt Physics documentation and samples, https://jrouwe.github.io/JoltPhysics/ and https://github.com/jrouwe/JoltPhysics.

**API verification:** every Jolt identifier in this chapter (classes, functions, members and enum values) was checked against the v5.7.0 headers (`Jolt/Physics/...`, `Jolt/Core/...` at the pinned commit). Jolt v5.7.0 has **no** `PhysicsSettings::mDeterministicSimulation` member; determinism needs no setting.

## 7.2 PhysicsSystem

### 7.2.1 Process-level initialisation (once per process)

Jolt's global state is owned by two static functions of `PhysicsSystem`. `Application` calls `PhysicsSystem::InitializeGlobal()` as step 14 of its startup sequence, and `PhysicsSystem::ShutdownGlobal()` as step 6 of its shutdown sequence, after every scene has stopped, so no `PhysicsSystem` instance can still exist ([01-Architecture.md](01-Architecture.md)). Both are main-thread only.

**`PhysicsSystem::Initialize()` calls `InitializeGlobal()` itself**, before it touches Jolt. `Application` is the owner in a game, but a test harness that drives the engine library directly has no `Application` -- the same gap that makes `Application::IsMainThread` answer yes for one (§12.2.1) -- and step 4's factory is a global pointer that step 5 writes through, so a scene started by such a harness would dereference a null factory. Jolt's state is process-wide either way, so the second caller is simply told nothing new.

Both functions are therefore **idempotent**, the way `ScriptEngine::InitializeGlobal` is (09-Scripting.md §9.5.1): a second `InitializeGlobal` returns without doing anything, and a `ShutdownGlobal` after the state is gone does nothing either. `InitializeGlobal` keeps no live-instance assertion, because the instance that reaches it first is the one bringing the state up; `ShutdownGlobal` still asserts that no `PhysicsSystem` instance is alive, which is what §7.2.5's ordering has to guarantee.

`PhysicsSystem::InitializeGlobal()` performs exactly these steps:

1. Call `JPH::RegisterDefaultAllocator()`.
2. Set `JPH::Trace` to `JoltTraceCallback`, which formats Jolt's printf-style message and logs it at Trace level with tag `Physics`.
3. Only when Jolt asserts are compiled in (`JPH_ENABLE_ASSERTS`, i.e. `USE_ASSERTS=ON`): set `JPH::AssertFailed` to `JoltAssertCallback`. It logs Critical with the expression, message, file and line; then it returns `true` (break into the debugger) when a debugger is attached, and otherwise calls `std::abort()`.
4. Create the global factory: `JPH::Factory::sInstance` is set to a heap-allocated `JPH::Factory`. This is Jolt's required pattern and one of the two sanctioned uses of `new` in the physics folder (the other is §7.5.1).
5. Call `JPH::RegisterTypes()`.

`PhysicsSystem::ShutdownGlobal()` reverses them:

1. Call `JPH::UnregisterTypes()`.
2. Delete `JPH::Factory::sInstance` and set it to nullptr.

`Application` initialises physics even with `--null-gpu` and `--headless`, because physics has no GPU dependency.

### 7.2.2 Types and public interface

All types are in namespace `Basalt`, in `Basalt/Source/Basalt/Physics/`.

**`PhysicsSettings`** (struct): built from the project settings (§7.9) with the scene overrides applied, and passed to the `PhysicsSystem` constructor.

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `Gravity` | `glm::vec3` | (0, −9.81, 0) | each component [−1000, 1000] m/s² |
| `FixedRate` | uint32 | 60 | [30, 240] Hz (project setting `Physics.FixedRate`) |
| `MaxFixedStepsPerFrame` | uint32 | 5 | [1, 16] |
| `Layers` | `std::vector<std::string>` | `{"Default", "Static"}` | index = layer index; `[0]` = `"Default"`, `[1]` = `"Static"`; at most 16 |
| `CollisionMask` | `std::array<uint16_t, 16>` | every bit set | bit `j` of `CollisionMask[i]` = layer `i` collides with layer `j`; symmetric (§7.2.4) |
| `MaxBodies` | uint32 | 65536 | [1024, 1048576] |
| `MaxBodyPairs` | uint32 | 65536 | [1024, 1048576] |
| `MaxContactConstraints` | uint32 | 10240 | [1024, 1048576] |
| `TempAllocatorMB` | uint32 | 16 | [4, 512] |
| `WorkerThreads` | int32 | −1 | −1 = max(1, hardware_concurrency − 1); otherwise [1, 64] |

**`ForceMode`** (`enum class`, `uint8_t`): `Force` = 0, `Impulse` = 1, `VelocityChange` = 2, `Acceleration` = 3. Semantics in §7.7.

**`RaycastHit`** (struct):

| Field | Type | Meaning |
|---|---|---|
| `HitEntity` | `Entity` | the entity owning the hit body (a character's entity for its inner body) |
| `Point` | `glm::vec3` | world-space hit point, metres |
| `Normal` | `glm::vec3` | world space, unit length, pointing away from the hit surface |
| `Distance` | float (default 0) | metres from the ray origin |

**`PhysicsContactEvent`** (struct). One event is addressed to one receiver:

| Field | Type | Meaning |
|---|---|---|
| `Type` | `PhysicsContactEvent::EventType` (`uint8_t`) | `CollisionEnter` = 0, `CollisionExit` = 1, `TriggerEnter` = 2, `TriggerExit` = 3 |
| `EntityA` | `UUID` | the entity whose callback receives this event |
| `EntityB` | `UUID` | the "other" entity |
| `Point` | `glm::vec3` | Enter only: world-space contact point (first manifold point on A) |
| `Normal` | `glm::vec3` | Enter only: world-space normal pointing from B towards A |
| `Impulse` | float (default 0) | Enter only: estimated impulse magnitude, N·s (§7.4.4) |

For Exit events `Point`, `Normal` and `Impulse` are zero.

**`BodyChange`** (flag `enum class`, `uint8_t`, bitwise operators from `BS_DEFINE_ENUM_FLAG_OPERATORS`):

| Value | Bit | Set when these change |
|---|---|---|
| `None` | 0 | — |
| `Recreate` | `BIT(0)` | shape, motion type, DOF locks, character dimensions (full list in §7.3.6) |
| `Properties` | `BIT(1)` | damping, gravity factor, mass, friction, restitution, layer, sensor, motion quality |

**`PhysicsSystem`** (class; non-copyable). Static operations:

| Operation | Behaviour |
|---|---|
| `static void InitializeGlobal()` | §7.2.1 |
| `static void ShutdownGlobal()` | §7.2.1 |

The constructor `PhysicsSystem(Scene* scene, const PhysicsSettings& settings)` only stores its arguments and does not touch Jolt; the destructor calls `Shutdown()` if needed. **Every instance operation is main-thread only.** An `Entity` argument that has no body (or whose body is out of the simulation, §7.3.7) makes the `Result` operations return `ErrorCode::PhysicsNoBody`.

| Operation | Inputs → output | Behaviour |
|---|---|---|
| `Initialize` | → `Result<void>` | §7.2.3 |
| `Shutdown` | — | §7.2.5; idempotent |
| `CreateBodiesForScene` | — | at `OnRuntimeStart`: every eligible entity in creation order (§7.2.3) |
| `CreateBody` | `Entity` | §7.3.4; not eligible (§7.3.1) → no-op with the warning listed there |
| `DestroyBody` | `Entity` | §7.3.5; no body → no-op |
| `MarkBodyChanged` | `Entity`, `BodyChange` | queues the change; flags merge per entity (§7.3.6) |
| `NotifyTransformChanged` | `Entity` | §7.4.1; called only through `Scene::NotifyTransformChanged` |
| `OnEntityActiveChanged` | `Entity`, bool active | removes or re-adds the body (§7.3.7) |
| `FixedStep` | float fixedDeltaTime (s) | §7.4.2 |
| `ConsumeContactEvents` | → `std::vector<PhysicsContactEvent>` | moves out the event list built by the last `FixedStep`, leaving it empty |
| `Raycast` | origin, direction (`glm::vec3`), float maxDistance, uint32 layerMask = 0xFFFF, bool includeTriggers = false → `std::optional<RaycastHit>` | §7.6 |
| `RaycastAll` | the same inputs → `std::vector<RaycastHit>` | §7.6 |
| `SphereCast` | origin, float radius, direction, float maxDistance, layerMask = 0xFFFF, includeTriggers = false → `std::optional<RaycastHit>` | §7.6 |
| `OverlapSphere` | center, float radius, layerMask = 0xFFFF, includeTriggers = false → `std::vector<Entity>` | §7.6 |
| `OverlapBox` | center, halfExtents (`glm::vec3`), rotation (`glm::quat`), layerMask = 0xFFFF, includeTriggers = false → `std::vector<Entity>` | §7.6 |
| `AddForce` | `Entity`, `glm::vec3` value, `ForceMode` → `Result<void>` | §7.7 |
| `AddForceAtPosition` | `Entity`, value, world position, `ForceMode` → `Result<void>` | §7.7 |
| `AddTorque` | `Entity`, value, `ForceMode` (`Force` or `Impulse` only) → `Result<void>` | §7.7 |
| `GetLinearVelocity` / `SetLinearVelocity` | `Entity` [, `glm::vec3` m/s] → `Result<glm::vec3>` / `Result<void>` | §7.7 |
| `GetAngularVelocity` / `SetAngularVelocity` | `Entity` [, `glm::vec3` degrees/s] → `Result<glm::vec3>` / `Result<void>` | §7.7; degrees per second |
| `MovePosition` | `Entity`, world position → `Result<void>` | Kinematic only (§7.7) |
| `MoveRotation` | `Entity`, world rotation (`glm::quat`) → `Result<void>` | Kinematic only (§7.7) |
| `IsSleeping` | `Entity` → `Result<bool>` | §7.7 |
| `WakeUp` / `Sleep` | `Entity` → `Result<void>` | §7.7 |
| `GetMass` / `SetMass` | `Entity` [, float kg] → `Result<float>` / `Result<void>` | §7.7 |
| `CharacterMove` | `Entity`, horizontal velocity (`glm::vec3`, m/s; y ignored) → `Result<void>` | stores `DesiredHorizontalVelocity` (§7.5) |
| `CharacterJump` | `Entity`, float speed (m/s) → `Result<bool>` | stores `PendingJumpSpeed`; returns whether the character is grounded now (§7.5) |
| `CharacterSetVelocity` | `Entity`, `glm::vec3` → `Result<void>` | stores `PendingSetVelocity` (§7.5) |
| `CharacterIsGrounded` | `Entity` → `Result<bool>` | §7.5.2 |
| `CharacterGetGroundNormal` | `Entity` → `Result<glm::vec3>` | §7.5.2 |
| `CharacterGetVelocity` | `Entity` → `Result<glm::vec3>` | §7.5.2 |
| `GetGravity` / `SetGravity` | [`glm::vec3`] → `glm::vec3` / — | world gravity, m/s² |
| `GetLayerMask` | `std::span<const std::string_view>` layer names → uint32 | OR of the named layers' bits; an unknown name logs `Error` and its bit is skipped |
| `GetLayerIndex` | `std::string_view` → int32 | −1 if unknown |
| `GetBodyCount` | → uint32 | number of records in `m_Bodies` |
| `HasBody` | `Entity` → bool | true if a record exists (in or out of the simulation) |

The character operations on an entity without a character return `ErrorCode::PhysicsNoBody`.

`PhysicsSystem` private state (§7.2.3–§7.5 refer to these names):

| Member | Type | Meaning |
|---|---|---|
| `m_Scene` | `Scene*` | non-owning; the `Scene` owns this `PhysicsSystem` |
| `m_Settings` | `PhysicsSettings` | clamped settings |
| `m_TempAllocator` | `Scope<JPH::TempAllocatorImpl>` | — |
| `m_JobSystem` | `Scope<JPH::JobSystemThreadPool>` | — |
| `m_BroadPhaseLayers`, `m_ObjectVsBroadPhaseFilter`, `m_ObjectLayerPairFilter` | `Scope<>` of the §7.2.4 classes | — |
| `m_ContactListener` | `Scope<JoltContactListener>` | §7.4.4 |
| `m_JoltSystem` | `Scope<JPH::PhysicsSystem>` | — |
| `m_Bodies` | `std::unordered_map<entt::entity, PhysicsBodyRecord>` | entity → body data; never iterated without sorting |
| `m_BodyToEntity` | `std::unordered_map<uint32_t, entt::entity>` | key = `BodyID::GetIndexAndSequenceNumber()` |
| `m_Characters` | `std::unordered_map<entt::entity, Scope<CharacterRecord>>` | §7.5 |
| `m_TeleportQueue` / `m_TeleportQueued` | `std::vector<entt::entity>` / `std::unordered_set<entt::entity>` | insertion order, deduplicated (§7.4.1) |
| `m_ChangeQueue` | `std::vector<std::pair<entt::entity, BodyChange>>` | insertion order, flags merged per entity |
| `m_PairRefCounts` | `std::map<BodyPairKey, uint32_t>` | §7.4.4; `BodyPairKey` = the two bodies' `GetIndexAndSequenceNumber()` values, smaller first |
| `m_PendingEvents` | `std::vector<PhysicsContactEvent>` | built by `FixedStep`, moved out by `ConsumeContactEvents` |
| `m_UpdateErrorReported` | `std::array<bool, 3>` | one flag per `EPhysicsUpdateError` bit (§7.4.2 step 5) |

**`PhysicsBodyRecord`** (struct, private to the Physics folder):

| Field | Type | Meaning |
|---|---|---|
| `BodyID` | `JPH::BodyID` | — |
| `MotionType` | `JPH::EMotionType` | the motion type the body was created with |
| `CreationIndex` | uint64 | `IDComponent.CreationIndex` ([05-ECS-Scene.md §5.2.2](05-ECS-Scene.md)); makes every iteration in this chapter deterministic |
| `IsSensor` | bool | — |
| `InSimulation` | bool | false while the entity is inactive (§7.3.7) |
| `BuiltScale` | `glm::vec3` | the world scale the shape was built with (§7.4.2 step 2) |
| `SavedLinearVelocity`, `SavedAngularVelocity` | `glm::vec3` | velocities saved on deactivation (§7.3.7) |

**Ownership:**
- `Scene` owns its `PhysicsSystem` as `Scope<PhysicsSystem>`, created in `Scene::OnRuntimeStart` and destroyed in `Scene::OnRuntimeStop`.
- The `PhysicsSystem` owns every Jolt object it creates.
- Jolt `Shape` objects are reference-counted by Jolt (`JPH::Ref<JPH::Shape>`). The body holds the last reference.
- No entity, component or script holds a Jolt pointer. Everything goes through `Entity` → `m_Bodies`.

**Threading:** every public method is main-thread only and asserts it (`BS_CORE_ASSERT(Application::IsMainThread())`). Jolt worker threads run only inside `m_JoltSystem->Update` (§7.4.3) and only call back into `JoltContactListener` (§7.4.4).

### 7.2.3 Initialize

`PhysicsSystem::Initialize()`:

1. Validate `m_Settings`. Values outside the ranges in §7.2.2 are clamped, with one `Warn` each (tag `Physics`, message `"Physics setting '<Name>' out of range, clamped to <value>"`). More than 16 layers → only the first 16 are used, with an `Error`.
2. Create `m_TempAllocator`: a `JPH::TempAllocatorImpl` of `TempAllocatorMB × 1024 × 1024` bytes.
3. Create `m_JobSystem`: a `JPH::JobSystemThreadPool` constructed with `(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, workerThreads)`, where `workerThreads` = `WorkerThreads` if it is ≥ 1, otherwise max(1, `std::thread::hardware_concurrency()` − 1).
4. Create the three layer objects (§7.2.4) from `Layers` and `CollisionMask`.
5. Create `m_JoltSystem` (a `JPH::PhysicsSystem`) and call its `Init` with, in order: `MaxBodies`, `0` (Jolt picks its default body-mutex count), `MaxBodyPairs`, `MaxContactConstraints`, the broadphase layer mapping, the object-vs-broadphase filter and the object-layer-pair filter.
6. `m_JoltSystem->SetGravity` with `Gravity` converted by `ToJolt`.
7. Create `m_ContactListener` and register it with `m_JoltSystem->SetContactListener`.
8. Jolt's `JPH::PhysicsSettings` are left at their defaults. `SetPhysicsSettings` is not called. Jolt v5.7.0 has no determinism switch: it is deterministic by construction for identical API call order (§7.2.6).

Initialize returns `ErrorCode::PhysicsInitFailed` only if an allocation throws `std::bad_alloc`, which is caught at this boundary. On error the scene starts with no physics, logs `Error`, and every physics call raises "physics unavailable".

`CreateBodiesForScene()` (called by `Scene::OnRuntimeStart` right after `Initialize`):

1. Iterate all entities in **creation order**.
2. For each eligible entity (§7.3.1): build its `BodyCreationSettings` and call `bodyInterface.CreateBody(settings)`, collecting the IDs.
3. `bodyInterface.AddBodiesPrepare(ids, count)` + `AddBodiesFinalize(..., JPH::EActivation::Activate)` for all non-static bodies; the same with `EActivation::DontActivate` for static bodies.
4. Create characters (§7.5).
5. `m_JoltSystem->OptimizeBroadPhase();` once.

### 7.2.4 Collision layers

- **Project layers:**
  - Up to **16 named layers**, index 0–15. Index 0 is `"Default"` and index 1 is `"Static"`; both are fixed, and the editor prevents renaming or removing them.
  - `CollisionMask[i]` is a 16-bit mask of layers that layer `i` collides with. The loader makes it symmetric: if `i` lists `j` or `j` lists `i`, both bits are set.
  - The default matrix is all layers colliding with all layers.
- **Jolt object layers:** `ObjectLayer = layerIndex * 2 + (isMoving ? 1 : 0)`, giving 32 object layers. Static bodies use `isMoving = false`; dynamic bodies, kinematic bodies and character inner bodies use `isMoving = true`. Encoding motion into the object layer is the standard Jolt pattern for mapping onto broadphase layers.
- **Broadphase layers:** `0 = NonMoving`, `1 = Moving`. `BroadPhaseLayerMapping::GetBroadPhaseLayer(objectLayer) = objectLayer & 1`.

Filter classes (`Physics/JoltLayers.h`, private to the Physics folder). Each is `final` and derives from the Jolt interface named:

| Class (Jolt base) | Method → result |
|---|---|
| `BroadPhaseLayerMapping` (`JPH::BroadPhaseLayerInterface`) | `GetNumBroadPhaseLayers()` → 2. `GetBroadPhaseLayer(objectLayer)` → `JPH::BroadPhaseLayer(objectLayer & 1)`. `GetBroadPhaseLayerName(layer)` → `"NonMoving"` or `"Moving"`; it is declared only when `JPH_EXTERNAL_PROFILE` or `JPH_PROFILE_ENABLED` is defined, matching the base class. |
| `ObjectVsBroadPhaseFilter` (`JPH::ObjectVsBroadPhaseLayerFilter`) | `ShouldCollide(objectLayer, broadPhaseLayer)` → true if the object is moving (`objectLayer & 1`) or the broadphase layer is `Moving` (value 1). A non-moving object only tests against moving objects; a moving one tests against both. |
| `ObjectLayerPairFilterImpl` (`JPH::ObjectLayerPairFilter`), constructed from a copy of `CollisionMask` | `ShouldCollide(a, b)` → false if both are non-moving (static never collides with static); otherwise bit `b >> 1` of `mask[a >> 1]`. |

**Query filters:**
- `LayerMaskObjectFilter : JPH::ObjectLayerFilter`: `ShouldCollide(l) = (mask >> (l >> 1)) & 1`.
- `TriggerBodyFilter : JPH::BodyFilter`: `ShouldCollideLocked(const JPH::Body& b) = includeTriggers || !b.IsSensor()`.
- `DefaultBroadPhaseLayerFilter` accepts both broadphase layers.

### 7.2.5 Shutdown

`PhysicsSystem::Shutdown()` (called by `Scene::OnRuntimeStop` **after** scripts received `OnDestroy`, so scripts can still query physics in `OnDestroy`):

1. Destroy all characters: `Scope<JPH::CharacterVirtual>` reset, in reverse creation order.
2. Collect all body IDs; `bodyInterface.RemoveBodies(ids, n)`; `bodyInterface.DestroyBodies(ids, n)`.
3. `m_JoltSystem.reset()`.
4. `m_ContactListener.reset()`, the filter objects, `m_JobSystem.reset()`, `m_TempAllocator.reset()`.
5. Clear all maps and queues.

### 7.2.6 Determinism

Same binary + same platform + same inputs in the same order → bit-identical simulation. This relies on:
- every engine-side iteration over bodies, characters, teleports and contacts happening in sorted order (creation index or body-pair key), never in `unordered_map` order;
- the fixed timestep.

Tests compare positions exactly only on the same binary and use tolerances otherwise ([13-Testing.md](13-Testing.md)).

## 7.3 Components → Jolt

Component fields are defined in [05-ECS-Scene.md §5.2.5](05-ECS-Scene.md), which is the source of truth; this table repeats them. Ranges used by physics (values outside them are clamped by `ComponentDescriptor::Set`, which logs one `Warn` per entity and field):

| Component.Field | Type | Default | Range / values | Unit |
|---|---|---|---|---|
| `RigidBody.Type` | enum | `Dynamic` | `Static`, `Dynamic`, `Kinematic` | — |
| `RigidBody.Mass` | float | 1.0 | [0.001, 1000000] | kg |
| `RigidBody.LinearDamping` | float | 0.05 | [0, 100] | 1/s |
| `RigidBody.AngularDamping` | float | 0.05 | [0, 100] | 1/s |
| `RigidBody.GravityFactor` | float | 1.0 | [−100, 100] | — |
| `RigidBody.IsTrigger` | bool | false | — | — |
| `RigidBody.ContinuousDetection` | bool | false | — | — |
| `RigidBody.LockTranslation` | bvec3 | (false, false, false) | per world axis X, Y, Z | — |
| `RigidBody.LockRotation` | bvec3 | (false, false, false) | per world axis X, Y, Z | — |
| `RigidBody.Layer` | string | `"Default"` | a name in `Physics.Layers` | — |
| `RigidBody.InitialLinearVelocity` | vec3 | (0,0,0) | each component [−10000, 10000] | m/s |
| `RigidBody.InitialAngularVelocity` | vec3 | (0,0,0) | each component [−100000, 100000] | **degrees/s** |
| `BoxCollider.HalfExtents` | vec3 | (0.5, 0.5, 0.5) | each [0.001, 10000] | m |
| `SphereCollider.Radius` | float | 0.5 | [0.001, 10000] | m |
| `CapsuleCollider.Radius` | float | 0.5 | [0.001, 10000] | m |
| `CapsuleCollider.HalfHeight` | float | 0.5 | [0, 10000] (half-length of the cylinder part) | m |
| `MeshCollider.Mesh` | asset handle | null | null or a `Mesh` | — |
| `MeshCollider.Convex` | bool | true | — | — |
| `*Collider.Offset` | vec3 | (0,0,0) | each [−10000, 10000] | m, entity-local |
| `*Collider.Friction` | float | 0.5 | [0, 2] | — |
| `*Collider.Restitution` | float | 0.0 | [0, 1] | — |
| `*Collider.Density` | float | 1000 | [0.001, 100000] | kg/m³ |
| `CharacterController.Height` | float | 1.8 | [0.1, 100]; if `Height < 2 × Radius` → `Height = 2 × Radius`, Warn | m (total, including caps) |
| `CharacterController.Radius` | float | 0.3 | [0.01, 10] | m |
| `CharacterController.MaxSlopeAngle` | float | 45 | [0, 89] | deg |
| `CharacterController.StepHeight` | float | 0.3 | [0, 2] | m |
| `CharacterController.Layer` | string | `"Default"` | a name in `Physics.Layers` | — |
| `CharacterController.GravityFactor` | float | 1.0 | [−100, 100] | — |

`LockTranslation`/`LockRotation` use the reflection field type `BVec3` (serialized as `[false, true, false]`, and in Lua as `{ X = false, Y = true, Z = false }`).

### 7.3.1 Eligibility

An entity is **eligible for a body** when it is active (`Entity::IsActive()`) and either:

- it has a `RigidBody` and at least one of `BoxCollider`, `SphereCollider`, `CapsuleCollider`, `MeshCollider`; or
- it has at least one collider and no `RigidBody`. This is an **implicit static body**: `Type = Static`, `Layer = "Static"`, `IsTrigger = false`.

Special cases, each with its log level and message (tag `Physics`):

| Case | Behaviour |
|---|---|
| `RigidBody` without any collider | No body. `Warn` once per entity: `"RigidBody on '<name>' has no collider component; no body created"`. |
| `CharacterController` | Handled by §7.5, never a rigid body. If the entity also has `RigidBody`: `Error` once, the `RigidBody` and colliders are ignored, and the character is created. |
| Inactive entity | At scene start or runtime creation: no body is created until the entity becomes active (then `CreateBody`). An existing body whose entity becomes inactive is **removed from the simulation, not destroyed**, and re-added when the entity becomes active again (§7.3.7). |

### 7.3.2 World transform used by physics

`Scene::GetWorldTransform(entity)` returns the world matrix by multiplying the local matrices up the parent chain at call time ([05-ECS-Scene.md §5.3.4](05-ECS-Scene.md)). This is always current, even between `TransformSystem::Update` passes. Physics decomposes it with `Math::DecomposeTransform(const glm::mat4&, glm::vec3& outT, glm::quat& outR, glm::vec3& outS)`:
- Translation and rotation go to the body.
- `worldScale` is applied to shape dimensions (§7.3.3).
- If decomposition detects shear (a non-uniformly scaled parent with a rotated child), physics uses the decomposed TRS anyway and logs `Warn` once per entity: `"'<name>' has a sheared world transform; physics uses its nearest TRS approximation"`.

### 7.3.3 Shape creation

Let `s = abs(worldScale)`, a component-wise absolute value. Negative scale mirrors only mesh data (below). All shapes are built with Jolt `*ShapeSettings` objects and `settings.Create()`. If `ShapeResult::HasError()`, log `Error` `"Failed to create <type> collider on '<name>': <Jolt error string>"` and treat that collider as absent.

| Collider | Jolt shape | Dimensions |
|---|---|---|
| Box | `BoxShapeSettings(halfExtent, convexRadius)` | `halfExtent = HalfExtents * s`; `convexRadius = min(0.05, 0.1 * min(halfExtent.x, halfExtent.y, halfExtent.z))` |
| Sphere | `SphereShapeSettings(radius)` | `radius = Radius * max(s.x, s.y, s.z)` |
| Capsule | `CapsuleShapeSettings(halfHeight, radius)` (axis = local Y) | `halfHeight = HalfHeight * s.y`; `radius = Radius * max(s.x, s.z)`. `halfHeight == 0` → `SphereShapeSettings(radius)`. |
| Mesh, `Convex = true` | `ConvexHullShapeSettings(points, maxConvexRadius = 0.05)` | see the hull algorithm below |
| Mesh, `Convex = false` | `MeshShapeSettings(vertices, triangles)` | vertices = mesh positions × `worldScale` (signed). If `worldScale.x * worldScale.y * worldScale.z < 0`, swap the 2nd and 3rd index of every triangle so winding stays outward. All submeshes are merged into one triangle list. |

**`Offset`:** if `Offset != (0,0,0)`, wrap the shape in `RotatedTranslatedShapeSettings(Offset * worldScale, JPH::Quat::sIdentity(), innerShape)`.

**Several colliders on one entity:** build each as above, then `StaticCompoundShapeSettings` with `AddShape(position, rotation, shape)` for each. The children are added in a fixed order: Box, Sphere, Capsule, Mesh. Since each component type appears at most once per entity, the compound has at most 4 children. Friction and restitution of the body come from the first collider in that order.

**MeshCollider mesh source:** `MeshCollider.Mesh` if non-null, else the entity's `MeshComponent.Mesh`. If both are null or the asset fails to load: `Warn` once, `"MeshCollider on '<name>' has no mesh; collider ignored"`.

**Convex hull algorithm (deterministic):**
1. Gather all positions of all submeshes, multiplied by `worldScale` (signed).
2. Deduplicate exactly-equal positions (sort by x, y, z, then unique).
3. If more than 4096 points remain, keep every k-th point with `k = ceil(count / 4096)` (stride sampling over the sorted list).
4. Set `settings.mHullTolerance = 0.005` m and create.
5. If the result has an error (for example, too many points on the hull), double `mHullTolerance` and retry, up to 5 retries (tolerance up to 0.16 m).
6. If it still fails: fall back to a `BoxShape` of the scaled mesh AABB (half extents ≥ 0.001), and log `Warn` `"Convex hull for '<name>' failed (<error>); using bounding box"`.

What reaches step 6 is a mesh no simplex can be built from -- collinear points, or a mesh collapsed to one -- where Jolt answers *"Could not find a suitable initial triangle because its area was too small"*. A **flat** mesh does not: Jolt builds a perfectly good flat hull out of four coplanar points, so a planar collider keeps its hull and logs nothing. The warning is not decoration. A collider that silently became a box is a physics bug nobody can find from outside the engine, and the mesh's name plus Jolt's own sentence are the only way to tell a scene that was always wrong from one that changed.

**Non-convex mesh on a Dynamic body** (Jolt cannot simulate dynamic triangle meshes; the same rule is in [05-ECS-Scene.md §5.2.5](05-ECS-Scene.md)): log `Error` once, `"MeshCollider on '<name>' is non-convex but the body is Dynamic; using a convex hull"`, and build the convex hull instead. Kinematic and Static bodies use the triangle mesh as configured.

**Shape caching:** none in 1.0. Shapes are rebuilt per body. Mesh-based shapes for the same (mesh handle, scale, convex) could be shared later. For the 1.0 target scenes this is not a bottleneck.

**Debug outline:** the editor's collider wireframe (§7.8) is generated by `Basalt/Source/Basalt/Physics/ColliderOutlines.h` from the same shape factory this section calls -- the outline and the Jolt body cannot disagree, and a mesh outline is extracted from the Jolt shape itself. The header stays Jolt-free (X716 keeps Jolt inside `Physics/`) and returns plain point and segment lists in the body frame; the caller places them with the body's translation and rotation and the primitive's `Centre`.

### 7.3.4 Body creation (`CreateBody`)

1. If the entity is not eligible (§7.3.1) → return. If it already has a body → `DestroyBody` first (this path only happens through `MarkBodyChanged(Recreate)`).
2. Build the shape (§7.3.3). No shape → return.
3. Construct `JPH::BodyCreationSettings` from the shape, the world position (`ToJoltR`), the world rotation, the motion type and the object layer:
   - motion type: `Static` → `EMotionType::Static`, `Dynamic` → `EMotionType::Dynamic`, `Kinematic` → `EMotionType::Kinematic`;
   - object layer from §7.2.4. An unknown layer name falls back to `"Default"` with `Warn` once: `"Unknown physics layer '<layer>' on '<name>'; using Default"`.
4. Set these `BodyCreationSettings` members:

   | Member | Value |
   |---|---|
   | `mFriction`, `mRestitution` | from the first collider (§7.3.3) |
   | `mLinearDamping`, `mAngularDamping`, `mGravityFactor` | from `RigidBody`; implicit static bodies keep Jolt's defaults |
   | `mIsSensor` | `IsTrigger` |
   | `mCollideKinematicVsNonDynamic` | `IsTrigger`, so kinematic triggers detect static bodies |
   | `mMotionQuality` | `EMotionQuality::LinearCast` if `ContinuousDetection`, else `EMotionQuality::Discrete` |
   | `mAllowedDOFs` | `EAllowedDOFs::All` with `TranslationX/Y/Z` and `RotationX/Y/Z` cleared for each locked axis |
   | `mOverrideMassProperties` | Dynamic only: `EOverrideMassProperties::CalculateInertia` |
   | `mMassPropertiesOverride.mMass` | Dynamic only: `Mass` |
   | `mLinearVelocity` | `InitialLinearVelocity` (creation only, never at recreation) |
   | `mAngularVelocity` | `InitialAngularVelocity` converted to radians/s (creation only, never at recreation) |
   | `mUserData` | the entity's `entt` integral value as uint64 |
   | `mAllowSleeping` | true |

   - If **all six** DOFs are locked on a Dynamic body: create it as **Kinematic** instead, with `Warn` `"All degrees of freedom locked on '<name>'; body created as Kinematic"` (Jolt requires at least one free DOF for dynamic bodies).
   - With `CalculateInertia`, Jolt computes the inertia tensor from the shape and collider `Density`, then scales it to `Mass`. **`Density` therefore only affects the mass distribution inside compound shapes; `Mass` is always the total mass.**
5. `bodyInterface.CreateBody(settings)`. A null result means the body limit was reached: log `Error` once per session, `"Physics body limit (<MaxBodies>) reached; '<name>' has no body"`, and return.
6. `bodyInterface.AddBody(id, activation)` with `EActivation::DontActivate` for Static and `EActivation::Activate` otherwise. `CreateBodiesForScene` does not use this step; it batches instead.
7. Record it in `m_Bodies` and `m_BodyToEntity`.

### 7.3.5 Body destruction (`DestroyBody`)

1. Look up the record; none → return.
2. **Synthesise exit events** (§7.4.4): for every pair in `m_PairRefCounts` that contains this body, append an Exit event *for the other entity only*, then erase the pair.
3. If `InSimulation`: `bodyInterface.RemoveBody(id)`. Then `bodyInterface.DestroyBody(id)`. Jolt later reports `OnContactRemoved` for the destroyed body's pairs; §7.4.4 ignores them because the pairs were already erased.
4. Erase it from both maps; remove the entity from `m_TeleportQueue`/`m_ChangeQueue`.

Called from:
- the destroy-queue flush ([05-ECS-Scene.md §5.7](05-ECS-Scene.md)), step 2, after `OnDestroy`;
- removal of `RigidBody` or the last collider;
- recreation (§7.4.2 step 1).

Deactivation does **not** destroy the body (§7.3.7).

### 7.3.6 Runtime component changes

Every write path (`ComponentDescriptor::Set` from the inspector, RPC or Lua; `AddComponent`; `RemoveComponent`) calls the component's `OnChanged`/`OnAdded`/`OnRemoved` hook. The physics hooks call `MarkBodyChanged` with:

| Change | Flag |
|---|---|
| `RigidBody.Type`, `LockTranslation`, `LockRotation`; any collider dimension, `Offset`, `Mesh` or `Convex`; collider added or removed; `RigidBody` added or removed; any `CharacterController` field except `GravityFactor` | `Recreate` |
| `LinearDamping`, `AngularDamping`, `GravityFactor`, `Mass`, `IsTrigger`, `ContinuousDetection`, `Layer`, collider `Friction` or `Restitution`, `CharacterController.GravityFactor` | `Properties` |
| `Density` | `Recreate` (inertia depends on it) |
| `InitialLinearVelocity`, `InitialAngularVelocity` | none (creation-only) |

Changes are applied at the start of the next `FixedStep` (§7.4.2 step 1), not immediately. A script that changes a collider and casts a ray in the same frame sees the old shape until the next fixed step. This is documented in the scripting reference.

### 7.3.7 Activation and deactivation (`OnEntityActiveChanged`)

The `Scene` calls `PhysicsSystem::OnEntityActiveChanged(entity, active)` for each entity whose effective activity changed, in pre-order ([05-ECS-Scene.md §5.7.3](05-ECS-Scene.md)).

- **Becoming inactive** (record exists and `InSimulation`):
  1. synthesise Exit events exactly as `DestroyBody` does (§7.3.5 step 2);
  2. save the linear and angular velocity into the record;
  3. `bodyInterface.RemoveBody(id)`, keeping the `BodyID` and the record;
  4. set `InSimulation = false`.

  Characters: remove the inner body (`RemoveBody(character.GetInnerBodyID())`) and skip the character in §7.5.2 while it is inactive.
- **Becoming active:**
  - If a record exists and `!InSimulation`:
    1. `bodyInterface.SetPositionAndRotation(id, currentWorldPos, currentWorldRot, EActivation::DontActivate)`;
    2. `bodyInterface.AddBody(id, Static ? DontActivate : Activate)`;
    3. restore the saved velocities (Dynamic only);
    4. set `InSimulation = true`.

    If the world scale changed while inactive, recreate the body instead (§7.4.2 step 1).
  - If no record exists (the entity was inactive at scene start or creation) → `CreateBody(entity)`.
- Queries, contacts, pulls, teleports and kinematic targets skip records with `InSimulation == false`. Body operations on them (§7.7) return `ErrorCode::PhysicsNoBody`.
- `DestroyBody` on an inactive entity destroys the removed body without removing it again (`DestroyBody` only).

## 7.4 ECS ↔ physics synchronisation

### 7.4.1 Transform write notifications

Every code path that writes `TransformComponent` calls `Scene::NotifyTransformChanged(entity)`:
- `ComponentDescriptor::Set` on `Transform`;
- the Lua `Transform` setters;
- the editor gizmo;
- `Entity::SetParent`;
- prefab instantiation with a transform.

`Scene::NotifyTransformChanged(entity)` forwards to `PhysicsSystem::NotifyTransformChanged(entity)` when a physics system exists. That call:
- appends the entity, and each **descendant** that has a `Static` body, to `m_TeleportQueue` (deduplicated by `m_TeleportQueued`, keeping first-insertion order);
- does **not** queue Dynamic descendants (physics owns their pose; §7.4.5);
- does **not** queue Kinematic descendants (they are driven every step anyway).

The physics pull (§7.4.2 step 5) writes transforms through a private path that does **not** notify.

### 7.4.2 `FixedStep(fixedDeltaTime)` algorithm

Called by `Scene::OnUpdateRuntime` once per fixed step, after the scripts' `OnFixedUpdate` ([05-ECS-Scene.md §5.8](05-ECS-Scene.md)):

1. **Apply body changes.** Process `m_ChangeQueue` in insertion order (flags merged per entity):
   - **Recreate:**
     1. Save the linear and angular velocity if a body exists.
     2. `DestroyBody`. Exit events are synthesised as usual; if the new body still overlaps the other body, Jolt reports a fresh contact and an Enter follows on this same step.
     3. `CreateBody`, with no initial velocities applied.
     4. If both old and new bodies are Dynamic, restore the saved velocities.
     5. For characters: destroy and recreate the character (§7.5).
   - **Properties** (body exists, no `Recreate` flag) via `BodyInterface` / `BodyLockWrite`:
     - `SetFriction`, `SetRestitution`, `SetGravityFactor`;
     - `SetIsSensor(IsTrigger)` under a write lock, which also sets `mCollideKinematicVsNonDynamic`;
     - `SetMotionQuality`;
     - `SetObjectLayer`;
     - damping via `body.GetMotionProperties()->SetLinearDamping/SetAngularDamping` under `JPH::BodyLockWrite`;
     - mass via `motionProperties->ScaleToMass(Mass)` under the write lock (Dynamic only).
   - Clear the queue.
2. **Teleports.** For each entity in `m_TeleportQueue` that has a body:
   - compute the world T and R (§7.3.2);
   - if any component is NaN or Inf → `Error` once per entity, `"Non-finite transform on '<name>'; physics teleport skipped"`, and skip it;
   - Static or Dynamic: `bodyInterface.SetPositionAndRotation(id, pos, rot, EActivation::Activate)`;
   - Kinematic entities are skipped here (step 3 handles them);
   - if the world **scale** changed since the body was built (stored in the record, compared exactly) → recreate the body immediately (as in step 1).
   - Clear the queue.
3. **Kinematic targets.** For each Kinematic body, in creation order:
   - target = the pending `MovePosition`/`MoveRotation` values if set this step (consumed), otherwise the entity's current world T and R;
   - `bodyInterface.MoveKinematic(id, targetPos, targetRot, fixedDeltaTime)`.

   Jolt derives velocity from the displacement, so kinematic platforms push dynamic bodies.
4. **Characters, pre-step** (§7.5.2), in creation order.
5. **Step.** Call `m_JoltSystem->Update(fixedDeltaTime, 1, tempAllocator, jobSystem)` (one collision step) and keep the returned `JPH::EPhysicsUpdateError` flags. For each flag set in `err` (`ManifoldCacheFull`, `BodyPairCacheFull`, `ContactConstraintsFull`) log `Warn` once per session: `"Physics capacity exceeded: <flag>; increase Physics.<setting>"`.
6. **Pull dynamic bodies.**
   - `m_JoltSystem->GetActiveBodies(JPH::EBodyType::RigidBody, activeIds)`, then sort `activeIds` by the entity's creation index.
   - For each Dynamic body: `bodyInterface.GetPositionAndRotation(id, pos, rot)`.
   - `local = inverse(parentWorld) * TRS(pos, rot, currentWorldScale)`, decomposed; write local Translation and Rotation to `TransformComponent` **without** notifying (§7.4.1). Local Scale is never written.
   - `WorldTransformComponent` is refreshed by `TransformSystem::Update` later in the frame ([05-ECS-Scene.md §5.8](05-ECS-Scene.md) step 6); `Scene::GetWorldTransform` is already correct immediately.
7. **Contacts.** Drain the listener queue and build `PhysicsContactEvent`s (§7.4.4).

### 7.4.3 Frame-level loop (for reference; owned by `Scene`)

1. `accumulator += DeltaTime`; `steps = 0`.
2. While `accumulator ≥ fixedDt` and `steps < MaxFixedStepsPerFrame`:
   1. `ScriptEngine::FixedUpdate(fixedDt)` (`OnFixedUpdate` and `WaitForFixedUpdate` coroutines);
   2. `PhysicsSystem::FixedStep(fixedDt)`;
   3. `ScriptEngine::DispatchContactEvents(PhysicsSystem::ConsumeContactEvents())`;
   4. `accumulator −= fixedDt`; `steps += 1`.
3. If `steps == MaxFixedStepsPerFrame` and `accumulator ≥ fixedDt`, set `accumulator = 0` (drop the backlog; [05-ECS-Scene.md §5.8.1](05-ECS-Scene.md)).

`fixedDt = 1 / Physics.FixedRate` (or the scene's `FixedDeltaTimeOverride`, [05-ECS-Scene.md §5.1.2](05-ECS-Scene.md)). In deterministic mode `dt == fixedDt` exactly, so there is one step per frame.

### 7.4.4 Contact listener and pair reference counting

`JoltContactListener` (private to the Physics folder) is a `final` class deriving from `JPH::ContactListener`:

| Method | Thread | Behaviour |
|---|---|---|
| `OnContactValidate(body1, body2, baseOffset, collisionResult)` | Jolt worker | returns `JPH::ValidateResult::AcceptAllContactsForThisBodyPair` |
| `OnContactAdded(body1, body2, manifold, settings)` | Jolt worker | builds one `RawContact` of kind `Added` and queues it |
| `OnContactPersisted(...)` | Jolt worker | does nothing |
| `OnContactRemoved(subShapePair)` | Jolt worker | builds one `RawContact` of kind `Removed` (IDs only) and queues it |
| `Drain()` → `std::vector<RawContact>` | main, after `Update` returns | moves the queue out under the mutex |

Private state: `m_Mutex` (`std::mutex`) and `m_Queue` (`std::vector<RawContact>`).

`RawContact` fields:

| Field | Type | Meaning |
|---|---|---|
| `Type` | `Kind` (`uint8_t`): `Added`, `Removed` | — |
| `Body1`, `Body2` | `JPH::BodyID` | ordered so that `Body1 < Body2` by `GetIndexAndSequenceNumber()` |
| `SubShape1`, `SubShape2` | `JPH::SubShapeID` | swapped together with the bodies |
| `Point` | `JPH::Vec3` | Added only: `manifold.GetWorldSpaceContactPointOn1(0)` |
| `Normal` | `JPH::Vec3` | Added only: `manifold.mWorldSpaceNormal` (points from Body1 to Body2), negated if the bodies were swapped |
| `PenetrationDepth` | float | Added only: `manifold.mPenetrationDepth` |
| `RelativeVelocity` | `JPH::Vec3` | Added only: v1 − v2 at the contact point, read from both bodies |
| `CombinedMass` | float | Added only: reduced mass 1 / (invM1 + invM2); 0 if both are infinite |
| `AnySensor` | bool | Added: `body1.IsSensor() || body2.IsSensor()`. Removed: false; the drain step (below) takes the sensor state from the two bodies' `PhysicsBodyRecord.IsSensor` instead |

**Thread rules:**
- `OnContactAdded` and `OnContactRemoved` run on Jolt worker threads during `Update`. They may only:
  - read the two `const Body&` arguments (Added), which Jolt has already locked;
  - lock `m_Mutex` and `push_back` one `RawContact`.
- They never touch the ECS, the engine's maps, logging or Lua.
- `OnContactRemoved` gets only IDs, and it may refer to bodies already removed.

**Draining and pairing** (main thread, step 7 of §7.4.2):
1. `raw = Drain()`. Sort `raw` by `(Body1, Body2, SubShape1, SubShape2, Kind)`. The ordering removes thread-timing nondeterminism.
2. For each record, the key is `BodyPairKey{ Body1.GetIndexAndSequenceNumber(), Body2.GetIndexAndSequenceNumber() }`.
   - Records whose bodies are no longer in `m_BodyToEntity` (destroyed this frame) are skipped.
   - **Added:** if the key is in `m_SleptPairs` → the pair is the touch it already was (see the exception below): erase the mark, keep the count, report nothing. Otherwise `count = ++m_PairRefCounts[key]`. If `count == 1` → an Enter event.
   - **Removed:** if the key is absent → ignore (already synthesised by `DestroyBody`). Otherwise, if either body is **out of Jolt's active list** (see the exception below) → insert the key into `m_SleptPairs`, keep the count, report nothing. Otherwise erase the key and `m_SleptPairs`, and when `count == 0` produce an Exit event.

   The counter is per *sub-shape contact pair*, so a body pair touching through several compound children produces one Enter and one Exit.

   **The sleeping exception.** Jolt takes a body out of the active list when it has come to rest, and a body that left the list has its contacts dropped — so `OnContactRemoved` arrives for a pair that is *still touching*. A body at rest has not left its surface, so that record is not a separation: the pair keeps its count, no Exit is produced, and the pair is marked. Waking the body makes Jolt add the contacts again, and the mark turns that into the same touch instead of a second Enter. A removal that arrives while both bodies are awake is a real separation and ends the touch, mark or no mark.

   "Out of the active list" is `!BodyInterface::IsActive(id)` for a non-static body; a static body is never in the list, so it is never treated as asleep. The known cost: if a body is asleep and something *else* moves away from it, the pair's Exit is held back and never produced, because Jolt has no contact left to remove.
3. Each Enter or Exit produces **two** `PhysicsContactEvent`s, one per entity (A = the receiver): one with A = entity of Body1, one with A = entity of Body2.
   - Type is `Trigger*` if either body is a sensor (`AnySensor` for an Added record; either `PhysicsBodyRecord.IsSensor` for a Removed record), else `Collision*`.
   - `RawContact.Normal` points from Body1 to Body2. For the receiver = Body1 it is negated; for the receiver = Body2 it is used as is. The event normal therefore always points from B towards the receiver A.
   - `Impulse = |dot(RelativeVelocity, Normal)| * CombinedMass * (1 + restitution)`, an estimate of the collision impulse (Jolt does not expose the solved impulse at `OnContactAdded` time). `restitution` = max of the two bodies' restitution.
4. Exit events synthesised by `DestroyBody` (§7.3.5) and by deactivation (§7.3.7) since the last drain are appended to the same list.
5. **Final dispatch order.** Stable-sort the event list by:
   - `min(creationIndexA, creationIndexB)`;
   - then `max(creationIndexA, creationIndexB)`;
   - then type, with **Enter before Exit** (Collision and Trigger share the same position);
   - then receiver, lower creation index first.

   This is the order `ScriptEngine::DispatchContactEvents` delivers them ([05-ECS-Scene.md §5.8.2](05-ECS-Scene.md)). For a destroyed entity the creation index stored in its `PhysicsBodyRecord` is used.
6. Sensor vs sensor contacts are not reported: Jolt does not detect them.

### 7.4.5 Parenting rule

A Dynamic body's entity *may* have a parent, but physics then owns its world pose: the parent's movement does not drag it, and each pull rewrites its local transform relative to the parent's current world transform. Kinematic and Static bodies follow their parents (Kinematic through step 3, Static through teleports queued for descendants).

## 7.5 Character controller

### 7.5.1 Creation

For each active entity with `CharacterController` (and in `CreateBodiesForScene`, after bodies), in creation order:

`CharacterRecord` (struct, private to the Physics folder; one per character, held in `m_Characters` as `Scope<CharacterRecord>`):

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Character` | `JPH::Ref<JPH::CharacterVirtual>` | — | owns the Jolt character (Jolt intrusive reference count) |
| `DesiredHorizontalVelocity` | `glm::vec3` | (0, 0, 0) | set by `CharacterMove`; y is always 0; persists until changed |
| `PendingJumpSpeed` | `std::optional<float>` | empty | set by `CharacterJump`; consumed by the next step |
| `PendingSetVelocity` | `std::optional<glm::vec3>` | empty | set by `CharacterSetVelocity`; consumed by the next step |
| `PreviousContacts` | `std::set<uint32_t>` | empty | `GetIndexAndSequenceNumber()` of the bodies touched last step |
| `CreationIndex` | uint64 | — | the entity's creation index |

1. Validate: if `Height < 2 * Radius` → use `Height = 2 * Radius` and `Warn` once ([05-ECS-Scene.md §5.2.5](05-ECS-Scene.md)).
2. Build the shape, **centred on the entity origin** (05 §5.2.5): `halfHeightCyl = 0.5 * Height − Radius`. If `halfHeightCyl > 0` → `CapsuleShapeSettings(halfHeightCyl, Radius)`; otherwise → `SphereShapeSettings(Radius)`. Scale is ignored for characters (`Warn` once if the world scale ≠ 1). The feet are at `origin − (0, 0.5 * Height, 0)`.
3. The character's wireframe (§7.8) is `ColliderOutlines.h`'s capsule outline of exactly this step-2 shape, centred on the entity origin like the body, so the cyan capsule the editor draws is the capsule Jolt walks against.

4. Fill a `JPH::CharacterVirtualSettings`:

   | Member | Value |
   |---|---|
   | `mShape` | the shape from step 2 |
   | `mUp` | `Vec3::sAxisY()` |
   | `mMaxSlopeAngle` | `MaxSlopeAngle` in radians |
   | `mMaxStrength` | 100 N (how hard the character pushes dynamic bodies) |
   | `mCharacterPadding` | 0.02 m |
   | `mPenetrationRecoverySpeed` | 1.0 |
   | `mPredictiveContactDistance` | 0.1 m |
   | `mSupportingVolume` | `JPH::Plane(Vec3::sAxisY(), halfHeightCyl)`: the plane y = −halfHeightCyl in character space, through the centre of the bottom hemisphere. Only contacts below it count as support. |
   | `mEnhancedInternalEdgeRemoval` | true |
   | `mInnerBodyShape` | the same shape as `mShape` |
   | `mInnerBodyLayer` | the moving object layer of `Layer` (§7.2.4). The inner body makes rigid bodies, raycasts and triggers see the character. |

5. Construct the `JPH::CharacterVirtual` with `new`, passing the settings, the world position, `worldRotYawOnly`, the entity's `entt` integral value as user data, and `m_JoltSystem`; store it in `record.Character`. Jolt characters are held in `JPH::Ref`, whose intrusive count deletes them; this is the second sanctioned use of `new` in the physics folder (§7.2.1). `worldRotYawOnly` is the world rotation with pitch and roll removed. Characters never tilt.
6. Register the inner body ID in `m_BodyToEntity`, so contacts and queries resolve to the entity.

### 7.5.2 Per fixed step (§7.4.2 step 4)

For each character whose entity is active, in creation order, with `g = gravity × GravityFactor` and `dt` = the fixed step:

1. Read `groundState = GetGroundState()` and `vertical = GetLinearVelocity().y`.
2. **Override.** If `PendingSetVelocity` is set (knockback): the step's velocity is exactly that value. Clear `PendingSetVelocity` and `PendingJumpSpeed`, and go to step 6.
3. **Vertical.** If `groundState == OnGround` and `vertical ≤ 0`: `vertical = GetGroundVelocity().y` (stick to moving platforms). Otherwise `vertical += g.y × dt`.
4. **Jump.** If `PendingJumpSpeed` is set: when `groundState == OnGround`, `vertical = PendingJumpSpeed`. Clear it either way.
5. **Horizontal.** `horizontal = DesiredHorizontalVelocity`; when `groundState == OnGround`, add `GetGroundVelocity()` with its y set to 0. The step's velocity is `horizontal + (0, vertical, 0)`.
6. `SetLinearVelocity(velocity)` and `SetRotation(yaw-only world rotation of the entity)`.
7. Call `ExtendedUpdate(dt, g, updateSettings, broadPhaseLayerFilter, objectLayerFilter, bodyFilter, shapeFilter, *m_TempAllocator)` with:
   - the filters: `DefaultBroadPhaseLayerFilter` and `DefaultObjectLayerFilter` for the character's moving object layer, `IgnoreSingleBodyFilter` with the inner body's ID, and a default `ShapeFilter`;
   - these `JPH::CharacterVirtual::ExtendedUpdateSettings` members:

   | Member | Value |
   |---|---|
   | `mStickToFloorStepDown` | (0, −0.5, 0) |
   | `mWalkStairsStepUp` | (0, `StepHeight`, 0) |
   | `mWalkStairsMinStepForward` | 0.02 |
   | `mWalkStairsStepForwardTest` | 0.15 |
   | `mWalkStairsCosAngleForwardContact` | cos(75°) |
   | `mWalkStairsStepDownExtra` | (0, 0, 0) |

8. Write `GetPosition()` back to the entity's transform (world → local, without notifying; §7.4.1).
9. **Contacts.** `current` = the set of `mBodyB` IDs (as `GetIndexAndSequenceNumber()`) of the entries in `GetActiveContacts()` whose `mHadCollision` is true. Produce Enter events for `current − PreviousContacts` and Exit events for `PreviousContacts − current`, each in ascending ID order. The type is `Trigger*` if the contact's `mIsSensorB` is true (for an Exit: if the other body's `PhysicsBodyRecord.IsSensor` is true), else `Collision*`. Events go only to the character entity and the other entity. Then `PreviousContacts = current`.

`IsGrounded()` = `GetGroundState() == OnGround`. `GetGroundNormal()` = `GetGroundNormal()` (zero vector when not supported). `GetVelocity()` = `GetLinearVelocity()`.

A transform write on a character entity (teleport) calls `character.SetPosition(worldPos)` during §7.4.2 step 2.

## 7.6 Queries

All queries run on the main thread against the state after the last completed step. They use `m_JoltSystem->GetNarrowPhaseQuery()` (locking variant). Directions are normalised internally. A zero-length direction is a caller error: Lua raises; C++ returns `std::nullopt` or empty and logs `Error`.

| Query | Jolt call | Result rules |
|---|---|---|
| `Raycast` | `JPH::RRayCast ray{ origin, dir * maxDistance }`; `JPH::RayCastResult hit;` `CastRay(ray, hit, bpFilter, LayerMaskObjectFilter, TriggerBodyFilter)` | Hit → `Point = origin + dir * maxDistance * hit.mFraction`; `Normal = body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point)` under `BodyLockRead`; `Distance = maxDistance * mFraction`. A ray starting inside a convex shape hits at distance 0 with the normal `−dir`. |
| `RaycastAll` | `CastRay(ray, JPH::RayCastSettings{ mBackFaceModeTriangles = IgnoreBackFaces, mTreatConvexAsSolid = true }, AllHitCollisionCollector<CastRayCollector>, filters)` | One hit per body (closest per body), sorted by `Distance`, then by entity creation index |
| `SphereCast` | `JPH::RShapeCast::sFromWorldTransform(SphereShape(radius), Vec3::sOne(), RMat44::sTranslation(origin), dir * maxDistance)`; `CastShape(cast, ShapeCastSettings{}, origin, ClosestHitCollisionCollector<CastShapeCollector>, filters)` | `Point = result.mContactPointOn2`; `Normal = −result.mPenetrationAxis.Normalized()`; `Distance = maxDistance * mFraction` |
| `OverlapSphere` | `CollideShape(SphereShape(radius), Vec3::sOne(), RMat44::sTranslation(center), CollideShapeSettings{}, center, AllHitCollisionCollector<CollideShapeCollector>, filters)` | Unique entities, sorted by creation index |
| `OverlapBox` | the same with `BoxShape(halfExtents)` and `RMat44::sRotationTranslation(rotation, center)` | Unique entities, sorted by creation index |

Character inner bodies are included in all queries (they resolve to the character's entity). `includeTriggers = false` excludes sensor bodies.

## 7.7 Body operations

All return `Result`. Lua converts errors into raised errors ([09-Scripting.md §9.5.4](09-Scripting.md)). Error codes are `ErrorCode::PhysicsNoBody` and `ErrorCode::PhysicsWrongMotionType`.

| Operation | Applies to | Jolt implementation | Units and semantics |
|---|---|---|---|
| `AddForce(v, Force)` | Dynamic | `bodyInterface.AddForce(id, v)` | N. Jolt accumulates forces and clears them after each step, so the force acts during the **next** fixed step only. For continuous forces call it every `OnFixedUpdate`. |
| `AddForce(v, Acceleration)` | Dynamic | `AddForce(id, v * mass)` | m/s², next step only, mass-independent |
| `AddForce(v, Impulse)` | Dynamic | `AddImpulse(id, v)` | N·s, applied immediately to velocity |
| `AddForce(v, VelocityChange)` | Dynamic | `AddLinearVelocity(id, v)` | m/s, immediate, mass-independent |
| `AddForceAtPosition(v, p, mode)` | Dynamic | `AddForce(id, v, p)` or `AddImpulse(id, v, p)`. Acceleration/VelocityChange are multiplied by mass first. | as above; `p` in world space |
| `AddTorque(v, Force)` | Dynamic | `AddTorque(id, v)` | N·m, next step only |
| `AddTorque(v, Impulse)` | Dynamic | `AddAngularImpulse(id, v)` | N·m·s, immediate. Other modes → `ErrorCode::InvalidArgument`. |
| `Get/SetLinearVelocity` | Dynamic, Kinematic (get only on Kinematic; set → error) | `GetLinearVelocity` / `SetLinearVelocity` (activates) | m/s. Static → get returns (0,0,0); set errors. |
| `Get/SetAngularVelocity` | as above | `Get/SetAngularVelocity` | **degrees/s** at the API, radians/s to Jolt |
| `MovePosition(p)`, `MoveRotation(q)` | Kinematic | stored as the step-3 target (§7.4.2) | world space; consumed by the next fixed step |
| `IsSleeping` | any | `!bodyInterface.IsActive(id)` | Static is always sleeping |
| `WakeUp` / `Sleep` | Dynamic, Kinematic | `ActivateBody` / `DeactivateBody` | |
| `GetMass` / `SetMass` | Dynamic | `1 / motionProperties.GetInverseMass()` / `ScaleToMass` under the write lock; also writes `RigidBody.Mass` | kg, [0.001, 1000000] (the `RigidBody.Mass` range) |
| `Get/SetGravity` | world | `GetGravity` / `SetGravity` | m/s² |

## 7.8 Editor

- **No simulation in edit mode.** "Simulate" play mode ([10-Editor.md §10.5](10-Editor.md)) runs physics with the editor camera.
- **Collider wireframes** are drawn by `DebugRenderer` in the colour code of [06-Renderer.md §6.12](06-Renderer.md): green static, blue dynamic, orange kinematic, yellow trigger, cyan character. They show for selected entities, or for all entities via the viewport toggle "Show Colliders". In play mode the wireframes follow the bodies. They are drawn as overlay primitives ([06-Renderer.md §6.6.8](06-Renderer.md), pass 13, no depth), so a collider inside its mesh -- a character's capsule, a convex hull -- shows through the mesh instead of hiding in it.
- **"Fit to mesh"** button on Box/Sphere/Capsule colliders (RPC `component.fitCollider`). Using the entity's `MeshComponent` mesh local AABB (union of submeshes):
  - Box: `HalfExtents = aabb.extents`, `Offset = aabb.center`;
  - Sphere: `Radius = length(aabb.extents)`, `Offset = aabb.center`;
  - Capsule: `Radius = max(extents.x, extents.z)`, `HalfHeight = max(0, extents.y − Radius)`, `Offset = aabb.center`.

  No mesh → the command fails with `ValidationFailed` ("entity has no MeshComponent").
- The inspector shows a warning line on a `RigidBody` without colliders, on a Dynamic body whose parent has a transform (§7.4.5), and on a non-convex mesh collider on a Dynamic body.

## 7.9 Physics project settings

Stored in `<Game>.bsproj` under `Settings.Physics`. A scene may override `Gravity` in its own `Settings` ([05-ECS-Scene.md §5.5](05-ECS-Scene.md)); when it does, the scene value wins while that scene runs.

```json
"Physics": {
  "Gravity": [0.0, -9.81, 0.0],
  "FixedRate": 60,
  "MaxFixedStepsPerFrame": 5,
  "Layers": ["Default", "Static", "Player", "Enemy", "Pickup"],
  "Collisions": {
    "Default": ["Default", "Static", "Player", "Enemy", "Pickup"],
    "Static":  ["Default", "Player", "Enemy", "Pickup"],
    "Player":  ["Default", "Static", "Enemy", "Pickup"],
    "Enemy":   ["Default", "Static", "Player"],
    "Pickup":  ["Default", "Static", "Player"]
  },
  "MaxBodies": 65536,
  "MaxBodyPairs": 65536,
  "MaxContactConstraints": 10240,
  "TempAllocatorMB": 16,
  "WorkerThreads": -1
}
```

| Key | Type | Default | Range |
|---|---|---|---|
| `Gravity` | vec3 | (0, −9.81, 0) | each [−1000, 1000] m/s² |
| `FixedRate` | int (Hz) | 60 | [30, 240] |
| `MaxFixedStepsPerFrame` | int | 5 | [1, 16] |
| `Layers` | string[] | `["Default", "Static"]` | 2–16 unique names, `[A-Za-z0-9_]{1,32}`; first two fixed |
| `Collisions` | map name → name[] | every layer collides with every layer | names must exist; symmetrised on load (union) |
| `MaxBodies`, `MaxBodyPairs`, `MaxContactConstraints` | int | 65536, 65536, 10240 | [1024, 1048576] |
| `TempAllocatorMB` | int | 16 | [4, 512] |
| `WorkerThreads` | int | −1 | −1 or [1, 64] |

**Error handling:**
- Unknown keys → `Warn` and ignore.
- Missing keys → defaults.
- Invalid names in `Collisions` → `Error`, entry ignored.
- A missing layer in `Collisions` keys → that layer collides with everything.
- Renaming a layer in the editor updates every `RigidBody.Layer` and `CharacterController.Layer` that uses it, in open scenes and in all scene and prefab files: one undoable `SetProjectSettings` command plus asset rewrites.

## 7.10 Scripting surface (summary; the full reference with signatures and examples is in [09-Scripting.md §9.6](09-Scripting.md))

- `RigidBody` component methods: `AddForce`, `AddForceAtPosition`, `AddTorque`, `GetLinearVelocity`, `SetLinearVelocity`, `GetAngularVelocity`, `SetAngularVelocity`, `MovePosition`, `MoveRotation`, `IsSleeping`, `WakeUp`, `Sleep`, `GetMass`, `SetMass`.
- `Physics` module: `Raycast`, `RaycastAll`, `SphereCast`, `OverlapSphere`, `OverlapBox`, `GetGravity`, `SetGravity`, `LayerMask`.
- `CharacterController` methods: `Move`, `Jump`, `SetVelocity`, `IsGrounded`, `GetGroundNormal`, `GetVelocity`.
- Callbacks: `OnCollisionEnter(other, contact)`, `OnCollisionExit(other)`, `OnTriggerEnter(other)`, `OnTriggerExit(other)`, with `contact = { Point = Vec3, Normal = Vec3, Impulse = number }`.

## 7.11 Tests (minimum, in addition to [13-Testing.md §13.3](13-Testing.md))

Unless a row says otherwise: a scene with the default physics settings, gravity (0, −9.81, 0), `FixedRate` 60 (dt = 1/60 s), deterministic mode, and a static ground box with its top face at y = 0.

| Test | Given | When | Then |
|---|---|---|---|
| `Physics: layer mapping` | layers `Default`, `Static`, `A`, `B`, with `A` listing `B` but `B` not listing `A` | the settings are loaded and the filters built | object layer = index × 2 + isMoving for every layer and motion; static-vs-static never collides; `A`–`B` collide in both directions |
| `Physics: shape dimensions` | one entity per collider type with world scale (2, 3, −1) | bodies are created | each Jolt shape has the §7.3.3 dimensions; the non-convex mesh has flipped triangle winding |
| `Physics: hull fallback` | a convex `MeshCollider` on a 100k-vertex sphere mesh, and one on a planar (degenerate) mesh | bodies are created | the sphere gets a hull; the planar mesh gets an AABB box and exactly one `Warn` |
| `Physics: falling box` | a 1 kg dynamic box whose bottom is 10 m above the ground | the scene runs until the box rests | first contact happens at t = √(2h/g) ± one step; a second run on the same binary gives bit-identical positions every step |
| `Physics: contact pairing` | a dynamic compound (box + sphere children) falling onto a box | it lands, then the box under it is destroyed | exactly one Enter per entity on landing; on destruction, an Exit for the compound in the same frame |
| `Physics: force modes` | a dynamic box of mass m in zero gravity | `Impulse` of m × 1; separately `Force` of m × 10 for one step; separately `Acceleration` and `VelocityChange` with two different masses | velocity changes by 1 m/s; by 10 × dt m/s; and identically for both masses |
| `Physics: kinematic push` | a kinematic platform with a dynamic box resting on it | the platform moves 1 m along +X with `MovePosition` over 60 steps | the box moves with it (X changes by 1 m ± 0.05) |
| `Physics: teleport` | a dynamic box falling | `Transform.Translation` is written | the body is at the new position after the next step and keeps the velocity it had before the write |
| `Physics: runtime change` | a dynamic box moving at (3, 0, 0) m/s in zero gravity | `BoxCollider.HalfExtents` is changed during play | the body is recreated with the new size and its velocity is still (3, 0, 0) |
| `Physics: character` | a character with `StepHeight` 0.3 and `MaxSlopeAngle` 45 | it walks into a 0.25 m step, a 0.4 m step and a 60° slope; it calls `Jump` on the ground and in the air | it climbs the 0.25 m step, stops at 0.4 m, slides down the 60° slope; `Jump` returns true and lifts it only when grounded |
| `Physics: queries` | a box at the origin, a second box on another layer, and a trigger box, all on the ray's line | `Raycast`, `Raycast` with a layer mask, `RaycastAll` | distance and normal match the box face; the mask excludes the other layer; the trigger is excluded by default; `RaycastAll` hits are sorted by distance |
| `Physics: settings clamp` | `FixedRate` 500, `MaxBodies` 10, `TempAllocatorMB` 0 | `Initialize` | the values become 240, 1024 and 4, with one `Warn` each |
