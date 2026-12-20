# 05 — ECS and Scene

This chapter defines entities, components, scenes, the scene and prefab file formats, and the exact per-frame order of the running game. Code lives in `Basalt/Source/Basalt/Scene/`. Conventions used throughout:
- right-handed, +Y up, −Z forward, metres;
- user-facing angles in degrees;
- colours as linear RGBA;
- IDs as 16-character hex strings in files and APIs.

## 5.1 ECS library: EnTT (decision)

**Decision:** use **EnTT** (version pinned in [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md)), wrapped by our own `Scene` and `Entity` classes. No engine code outside `Scene/` uses `entt::` directly.

**Why not a custom ECS:**
- The requirement asks for a *simple* ECS, and EnTT is that from the user's side: entities are integers and components are plain structs.
- It is header-only, MIT, battle-tested (Minecraft and others) and fast.
- It has versioned entity identifiers that catch stale handles.
- Writing and testing a custom ECS to the same quality would cost weeks and buy nothing. The wrapper keeps the option to swap it later.

### 5.1.1 `Entity`

`Entity` (`Basalt/Scene/Entity.h`) is a 16-byte value handle: an EnTT entity id plus a non-owning `Scene*`. A default-constructed `Entity` is invalid. Two entities are equal when both the id and the scene pointer are equal. It converts to `bool` via `IsValid()`.

Component access is templated on the component type `T`:

| Operation | Contract |
|---|---|
| `AddComponent<T>(args...) → T&` | asserts the component is absent (Debug/Release); constructs it from `args`; runs the component's `OnAdded` hook (§5.7.1) |
| `GetOrAddComponent<T>(args...) → T&` | returns the existing component, or adds one as `AddComponent` does |
| `GetComponent<T>() → T&` (const and non-const) | asserts present. The reference is valid only until the next add or remove of **any** component in this scene. |
| `TryGetComponent<T>() → T*` (const and non-const) | null if absent; same lifetime rule |
| `HasComponent<T>() → bool` | |
| `RemoveComponent<T>()` | asserts present and removable (`ID`, `Name`, `Transform`, `Relationship` are not); runs `OnRemoved` |

Identity, state and hierarchy:

| Operation | Contract |
|---|---|
| `GetUUID() → UUID` | |
| `GetName() → const string&`, `SetName(string_view)` | `SetName` applies the name rules of §5.2.2 |
| `GetTag() → const string&` | empty if there is no `TagComponent` |
| `IsValid() → bool` | the scene pointer is non-null, the registry still holds the id, and the entity has no `PendingDestroyTag` |
| `IsActiveSelf() → bool` | no `InactiveTag` on this entity |
| `IsActive() → bool` | `IsActiveSelf()` on this entity and on every ancestor |
| `SetActive(bool)` | adds or removes `InactiveTag`; at runtime fires the activation flow (§5.7.3) |
| `GetParent() → Entity` | invalid for roots |
| `GetChildren() → Entity array` | in child order |
| `SetParent(Entity parent, bool keepWorldTransform = true) → Result<void>` | forwards to `Scene::SetParent`; an invalid parent makes the entity a root |
| `GetScene() → Scene*`, `GetHandle() → entt::entity` | for `Scene/` internals |

Transform helpers. Each **setter** writes `TransformComponent` and then calls `Scene::NotifyTransformChanged` (§5.3.5). Each **getter** computes the value now by walking the parent chain, so it is always current.

| Operation | Space |
|---|---|
| `SetTranslation(vec3)`, `SetRotation(quat)`, `SetScale(vec3)` | local |
| `GetWorldTransform() → mat4`, `GetWorldPosition() → vec3`, `GetWorldRotation() → quat`, `GetWorldScale() → vec3` | world |
| `SetWorldPosition(vec3)`, `SetWorldRotation(quat)` | world; converted to local through the parent's world matrix |

**Lifetime and threading:**
- `Entity` is valid only while its `Scene` is alive. It must not be stored across frames in C++ systems: store the `UUID` and resolve with `Scene::FindEntityByUUID`.
- All `Entity` and `Scene` operations are **main-thread only**.
- Calling any operation other than `IsValid`/`GetUUID` on an invalid entity is a programming error (assert). Scripting and RPC check `IsValid()` first and report errors instead.

### 5.1.2 `Scene`

**`SceneSettings`** — per-scene values, saved in the scene file's `Settings` object (§5.5):

| Field (JSON key) | Type | Default | Range / meaning |
|---|---|---|---|
| `Gravity` | vec3 | (0, −9.81, 0) | m/s², each component [−1000, 1000]; overrides the project gravity while the scene runs |
| `AmbientColor` | vec3 | (0, 0, 0) | linear RGB, each [0, 100]; constant ambient used when there is no `SkyLight` |
| `FixedDeltaTime` | optional float | null | seconds in [1/240, 1/20]; null or absent = `1 / Settings.Physics.FixedRate` |

**`PrefabSpawnParams`** — every field is optional:

| Field | Type | Default when absent |
|---|---|---|
| `Translation` | vec3 | the prefab root's; local to `Parent` (world if no parent) |
| `Rotation` | quat | the prefab root's |
| `Scale` | vec3 | the prefab root's |
| `Parent` | Entity | invalid = root |
| `Name` | string | the prefab root's name |

**`RuntimeContext`** — filled by the play session that owns the scene ([09-Scripting.md §9.3](09-Scripting.md)). All pointers are non-owning.

| Field | Type | Meaning |
|---|---|---|
| `Assets` | `AssetManagerBase*` | |
| `Audio` | `AudioEngine*` | |
| `Scripts` | `ScriptEngine*` | the Lua VM lives in the play session (`RuntimeSession`), not in the scene |
| `Settings` | `const ProjectSettings*` | |
| `Deterministic` | bool, default false | §5.8.2 |

**`SceneState`** (`uint8_t`): `Edit` = 0, `Running` = 1, `Paused` = 2.

**`Scene`** (`Basalt/Scene/Scene.h`). Not copyable. The constructor takes a name (default `"Untitled"`). The destructor calls `OnRuntimeStop()` first if the scene is `Running` or `Paused`.

| Group | Operation | Contract |
|---|---|---|
| Copy | `static Copy(const Ref<Scene>& source) → Ref<Scene>` | deep copy for play mode (§5.4.1); `source` must be in `Edit` |
| Entities | `CreateEntity(string_view name = "Entity", Entity parent = {}) → Entity` | new random UUID; adds the always-present components (§5.2.1) |
| | `CreateEntityWithUUID(UUID, string_view name, Entity parent = {}) → Entity` | asserts the UUID is non-zero and unused |
| | `DestroyEntity(Entity)` | `Edit`: immediate. `Running`/`Paused`: deferred (§5.7.2) |
| | `DuplicateEntity(Entity, span<const UUID> forcedIds = {}) → Entity` | §5.4.2 |
| | `InstantiatePrefab(AssetHandle, const PrefabSpawnParams& = {}, span<const UUID> forcedIds = {}) → Entity` | §5.6.3 |
| Queries | `FindEntityByUUID(UUID) → Entity` | invalid if not found |
| | `FindEntityByName(string_view) → Entity` | first match in pre-order from the roots |
| | `FindEntitiesByName(string_view)`, `FindEntitiesByTag(string_view) → Entity array` | pre-order |
| | `FindEntityByPath(string_view) → Entity` | `"Board/Row 3/Cell 7"`; invalid if any segment is missing or ambiguous (§5.4.3) |
| | `GetRootEntities() → const UUID array&` | in root order |
| | `GetEntityCount() → uint32_t` | |
| | `GetAllEntitiesWith<T...>()` | the raw EnTT view, for engine systems; iteration order is **not** creation order |
| | `GetEntitiesInCreationOrder() → Entity array` | the deterministic order (§5.8.2) |
| Hierarchy | `SetParent(Entity child, Entity parent, bool keepWorldTransform = true) → Result<void>` | §5.3.2 |
| | `SetSiblingIndex(Entity, uint32_t index) → Result<void>` | reorder within its parent (or the roots); an index past the end means last |
| | `GetWorldTransform(Entity) → mat4` | always current: multiplies up the parent chain (§5.3.4) |
| | `NotifyTransformChanged(Entity)` | must be called by every code path that writes `TransformComponent` from outside physics (§5.3.5); forwards to `PhysicsSystem::NotifyTransformChanged` when running |
| Runtime | `OnRuntimeStart(const RuntimeContext&) → Result<void>` | §5.7.4 |
| | `OnRuntimeStop()` | §5.7.5 |
| | `OnUpdateRuntime(Timestep)` | §5.8 |
| | `OnUpdateEditor(Timestep)` | advances the scene's `TimeState` with `ts` and runs `TransformSystem::Update`, and no simulation stage. The clock is not a stage: §6.4.4 publishes `TimeState::UnscaledDeltaTime` as `RenderScene::DeltaTime`, §6.10.3's exposure adaptation is driven by it, and an edit scene whose clock never moved would hold the exposure at its initial 1 for the whole session |
| | `SetPaused(bool)` | `Running` ↔ `Paused` |
| | `Step(uint32_t frames = 1)` | `Paused` only: runs exactly `frames` runtime updates with `dt` = the fixed delta time |
| | `RequestLoadScene(AssetHandle)`, `ConsumePendingSceneLoad() → AssetHandle` | the request is consumed by the play session after the frame (§5.8); `Consume` returns 0 if none |
| | `PreloadDependencies() → Result<void>` | loads every referenced asset ([04 §4.3.3](04-AssetSystem.md)) |
| Rendering | `BuildRenderScene(RenderScene& out, AssetManagerBase* assets, uint32_t outputWidth, uint32_t outputHeight)` | [06-Renderer.md §6.4.4](06-Renderer.md). It needs the asset manager because a material or mesh handle only resolves through one, and the editor extracts an *edit* scene that has no runtime context; the output size gives the aspect of §6.4.4 step 1. It runs after `TransformSystem::Update` and does not call it. `NOTE (M9)`: the editor viewport camera override joins the signature then. |
| State | `GetState() → SceneState`, `IsRunning() → bool` | `IsRunning` is true for `Running` and `Paused` |
| | `GetName()`, `SetName(string_view)` | |
| | `GetSettings() → SceneSettings&` | |
| | `GetTime() → const TimeState&` | [03 §3.7](03-CoreSystems.md) |
| | `GetPhysics() → PhysicsSystem*` | null in `Edit` |

**State the scene owns** (private; listed so the behaviour sections can name it):

| State | Meaning |
|---|---|
| EnTT registry | all component data |
| UUID → entity map | for `FindEntityByUUID` |
| root list | root UUIDs in root order |
| next creation index | `uint64_t`, starts at 1; stamped into `IDComponent.CreationIndex` |
| name, settings, state, `TimeState` | |
| fixed-step accumulator | seconds (§5.8.1) |
| destroy queue | UUIDs pending destroy (§5.7.2) |
| unknown entity data | per entity UUID, the component and field names a load did not recognise (§5.5.3 rule 4.1), re-emitted on save |
| pending scene load | AssetHandle, 0 = none |
| deferred-script-create depth and list | delays script instance creation while a prefab subtree is being built (§5.7.1) |
| `RuntimeContext` | copy of the one given to `OnRuntimeStart` |
| `PhysicsSystem` | owned; created in `OnRuntimeStart`, destroyed in `OnRuntimeStop` |
| audio source instances | owned, one per `AudioSource` entity, runtime only ([08 §8.1.2](08-Audio.md)); plus their creation order, for deterministic iteration |

**Ownership:**
- Scenes are owned by `Ref<Scene>`. The editor holds the edit scene and the play copy; the play session (`RuntimeSession`, see [09-Scripting.md §9.3](09-Scripting.md)) holds the running scene.
- A `Scene` owns its registry (all component data), its `PhysicsSystem` and its audio source instances.
- It does **not** own the Lua VM, the asset manager or the audio engine; those come from the `RuntimeContext`.

## 5.2 Component list

All components are plain structs with PascalCase public fields, reflected per [03-CoreSystems.md §3.10](03-CoreSystems.md). In Lua, in RPC and in files, the names drop the `Component` suffix.

**Validation rule for every reflected field:**
- All external writes go through `ComponentRegistry::ApplyPatch` ([03-CoreSystems.md §3.10.3](03-CoreSystems.md)). That covers the inspector (`PatchSource::Editor`), RPC `component.set` (`Rpc`), Lua proxies (`Script`) and scene/prefab loading (`Internal`).
- Numbers outside a field's `Range` are clamped and logged once (Warn, tag `Scene`).
- Any invalid value (wrong JSON type, unknown field, bad enum name, non-finite number, wrong asset type) rejects **the whole patch**: `ValidationFailed` in RPC, a Lua error in scripts.
- Scene loading handles a rejected patch per field instead (§5.5.3).
- Direct C++ writes skip validation, so engine code must write valid values.
- Component-specific fix-ups that a `Range` can't express (Transform scale magnitude, Camera near/far ordering, spot inner/outer ordering, CharacterController height/radius, AudioSource min/max distance) run in the component's `OnChanged` hook after the patch is applied, and log a Warn when they change a value.

### 5.2.1 Summary

| Component (C++ / script name) | Serialized | Removable | Script-visible |
|---|---|---|---|
| `IDComponent` / `ID` | entity header | no | read-only |
| `NameComponent` / `Name` | entity header | no | read/write via `e.Name` |
| `TagComponent` / `Tag` | yes | yes | yes |
| `TransformComponent` / `Transform` | yes | no | yes |
| `RelationshipComponent` / — | entity header (`Parent`) | no | via hierarchy functions only |
| `InactiveTag` / — | entity header (`Active`) | via `SetActive` | via `SetActive`/`IsActive` |
| `WorldTransformComponent` / — | no (runtime cache) | no | no |
| `PendingDestroyTag` / — | not registered (plain EnTT tag used only by `Scene`) | no | no |
| `CameraComponent` / `Camera` | yes | yes | yes |
| `PostProcessComponent` / `PostProcess` | yes | yes | yes |
| `MeshComponent` / `Mesh` | yes | yes | yes |
| `DirectionalLightComponent` / `DirectionalLight` | yes | yes | yes |
| `PointLightComponent` / `PointLight` | yes | yes | yes |
| `SpotLightComponent` / `SpotLight` | yes | yes | yes |
| `SkyLightComponent` / `SkyLight` | yes | yes | yes |
| `RigidBodyComponent` / `RigidBody` | yes | yes | yes |
| `BoxColliderComponent` / `BoxCollider` | yes | yes | yes |
| `SphereColliderComponent` / `SphereCollider` | yes | yes | yes |
| `CapsuleColliderComponent` / `CapsuleCollider` | yes | yes | yes |
| `MeshColliderComponent` / `MeshCollider` | yes | yes | yes |
| `CharacterControllerComponent` / `CharacterController` | yes | yes | yes |
| `ScriptComponent` / `Script` | yes | yes | yes (`Instance` read-only) |
| `AudioSourceComponent` / `AudioSource` | yes | yes | yes |
| `AudioListenerComponent` / `AudioListener` | yes | yes | yes |
| `TextComponent` / `Text` | yes | yes | yes |
| `PrefabComponent` / `Prefab` | yes | via `prefab.unpack` only | read-only |

Every entity always has `ID`, `Name`, `Transform`, `Relationship` and `WorldTransform` (added by `CreateEntity`).

**Registration order** (`RegisterEngineComponents`, 03 §3.10.4) is the row order of this table, minus `PendingDestroyTag`. That order is also the order of components in saved files and in the inspector.

**Mutual exclusion and pairing rules:**
- These are checked by `ComponentDescriptor::CanAdd` ([03-CoreSystems.md §3.10.3](03-CoreSystems.md)) before any add: `CharacterControllerComponent` and `RigidBodyComponent` each set `CanAdd` to refuse when the other is present, with the message `"CharacterController and RigidBody cannot be on the same entity"`. Violations return `ValidationFailed` in RPC, raise a Lua error, and in the inspector the menu item is disabled with a tooltip.
- `CharacterController` and `RigidBody` are mutually exclusive.
- The same component type can't be added twice.

**Editor widget legend:**

| Widget | Meaning |
|---|---|
| Drag | ImGui `DragFloat`/`DragInt` with the given speed |
| Slider | `SliderFloat` over the range |
| Check | checkbox |
| Color3/Color4 | colour picker editing linear values, displayed sRGB-converted |
| Combo | enum dropdown |
| AssetSlot(T) | drop target plus picker filtered to type T, with a clear button |
| EntitySlot | drop target plus picker |
| Text | single-line input; TextMulti is multi-line |
| Euler | three drags in degrees with the per-entity cache (§5.3.1) |
| Bool3 | three checkboxes labelled X Y Z |

### 5.2.2 Core components

The C++ type of each component is a plain struct named as in §5.2.1 whose data members are exactly the fields in the tables below, in table order, with the listed defaults (`InactiveTag` and `PendingDestroyTag` are empty tag structs). All live in `Basalt/Scene/Components.h`.

Fields not shown in the tables:
- `IDComponent.CreationIndex` (`uint64_t`): assigned from the scene's counter at creation, never serialized; it defines the deterministic order (§5.8.2).
- `RelationshipComponent`: `Parent` (UUID, 0 = root) and `Children` (UUID array, ordered).
- `WorldTransformComponent.Matrix` (mat4, identity): written by `TransformSystem::Update` (§5.3.4).
- `TransformComponent` operations: `GetLocalMatrix() → mat4` = T × R × S; `GetEulerDegrees() → vec3` and `SetEulerDegrees(vec3)` per §5.3.1.

**ID**

| Field | C++ type | Script/JSON name | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|---|
| ID | `UUID` | `ID` (header) | — | random | non-zero, not reserved (< `0x10000`), unique in scene; duplicate on load → the second entity gets a new ID, Warn | read-only text |

- JSON: `"ID": "1b2c3d4e5f607182"`
- Lua: `local id = e.ID  -- "1b2c3d4e5f607182"`

**Name**

| Field | C++ type | Name | Default | Validation | Widget |
|---|---|---|---|---|---|
| Name | `std::string` | `Name` (header) | `"Entity"` | UTF-8, max 256 bytes (longer is truncated at a code-point boundary, Warn); empty → `"Entity"`; `/` is replaced with `_` (paths use `/`), Warn; leading and trailing whitespace trimmed | Text |

Names need not be unique.
- JSON: `"Name": "Player"`
- Lua: `e.Name = "Player"`

**Tag**

| Field | C++ type | Name | Default | Validation | Widget |
|---|---|---|---|---|---|
| Tag | `std::string` | `Tag.Tag` | `""` | max 64 bytes, same trimming as Name | Text with a dropdown of tags used in the scene |

- JSON: `"Tag": { "Tag": "Block" }`
- Lua: `e.Tag = "Block"` (a shorthand that adds `TagComponent` if missing); `Scene.FindAllByTag("Block")`

**Transform** (local to the parent)

| Field | C++ type | Name | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|---|
| Translation | `glm::vec3` | `Translation` | m | `[0,0,0]` | each in [−1000000, 1000000] | Drag 0.1 |
| Rotation | `glm::quat` | `Rotation` (JSON `[x,y,z,w]`) | — | `[0,0,0,1]` | normalised on write; a zero-length quaternion → identity, Warn | Euler |
| Scale | `glm::vec3` | `Scale` | — | `[1,1,1]` | `Range` [−10000, 10000]; then the `OnChanged` fix-up sets any component with `|s| < 1e-4` to ±1e-4, keeping the sign (exactly 0 → +1e-4), Warn; negative = mirror | Drag 0.01 |
| EulerAngles | computed | `EulerAngles` (Lua/RPC only, not serialized) | degrees | — | §5.3.1 | — |

- JSON: `"Transform": { "Translation": [0, 1.5, -3], "Rotation": [0, 0.7071068, 0, 0.7071068], "Scale": [1, 1, 1] }`
- Lua: `local t = e.Transform.Translation; t.y = t.y + 1; e.Transform.Translation = t`, or `e.Transform.EulerAngles = Vec3(0, 90, 0)`

**Relationship** is serialized only as the header field `"Parent"`. `Children` is rebuilt from the file order on load.

### 5.2.3 Camera and post-processing

`ProjectionType` (`uint8_t`): `Perspective` = 0, `Orthographic` = 1.

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Projection | enum `Perspective`, `Orthographic` | — | `Perspective` | | Combo |
| FieldOfView | float | degrees (vertical) | 60 | [1, 179] | Slider |
| OrthographicSize | float | m (full height) | 10 | [0.01, 100000] | Drag 0.1 |
| NearClip | float | m | 0.1 | [0.001, 100000] | Drag 0.01 |
| FarClip | float | m | 1000 | [0.01, 1000000]; if `FarClip ≤ NearClip` → `FarClip = NearClip + 0.01`, Warn | Drag 1 |
| Primary | bool | — | true | | Check |
| ClearColor | vec4 | linear RGBA | (0.1, 0.1, 0.1, 1) | each in [0, 1]; used only when no SkyLight shows a skybox | Color4 |

- The aspect ratio always comes from the render target (width / height). The camera looks down its entity's local −Z with +Y up.
- **Active camera selection** (every frame, in `BuildRenderScene`): the first entity in creation order that is active and has `Camera` with `Primary == true`. If there is none, `RenderScene::Camera` keeps its defaults and the renderer clears to black with the overlay text `"No active camera"` ([06-Renderer.md §6.4.4 step 1](06-Renderer.md)). A scene whose cameras are all non-primary therefore renders nothing; marking one `Primary` is the fix.
  - With none, the runtime renders a black frame and logs Warn `"No active camera in scene '<name>'"` once per scene.
  - The editor viewport always uses the editor camera unless the game view is shown.
- JSON: `"Camera": { "Projection": "Orthographic", "OrthographicSize": 24, "FarClip": 100 }`
- Lua: `e.Camera.FieldOfView = 75`, `local origin, dir = e.Camera:ScreenToWorldRay(Input.GetMousePosition())`

`ExposureMode` (`uint8_t`): `Auto` = 0, `Manual` = 1. `TonemapperType` (`uint8_t`): `ACES` = 0, `AgX` = 1, `KhronosNeutral` = 2, `Linear` = 3. `AntiAliasingMode` (`uint8_t`): `FXAA` = 0, `None` = 1.

| Field | Type | Unit | Default | Range | Meaning | Widget |
|---|---|---|---|---|---|---|
| Exposure | enum `Auto`, `Manual` | — | `Auto` | | | Combo |
| ExposureCompensation | float | EV | 0 | [−10, 10] | added in both modes; +1 = twice as bright | Drag 0.1 |
| ManualExposure | float | EV | 0 | [−16, 16] | Manual only: scene radiance × `2^(ExposureCompensation − ManualExposure)` | Drag 0.1 |
| AdaptationSpeed | float | 1/s | 1.5 | [0.01, 20] | Auto only | Drag 0.1 |
| Bloom | bool | — | true | | | Check |
| BloomIntensity | float | — | 0.04 | [0, 1] | | Slider |
| AmbientOcclusion | bool | — | true | | GTAO on or off (also off on the Low preset) | Check |
| AORadius | float | m | 0.5 | [0.05, 5] | | Drag 0.01 |
| AOIntensity | float | — | 1.0 | [0, 4] | | Slider |
| Tonemapper | enum `ACES`, `AgX`, `KhronosNeutral`, `Linear` | — | `ACES` | | | Combo |
| AntiAliasing | enum `FXAA`, `None` | — | `FXAA` | | | Combo |
| Vignette | float | — | 0 | [0, 1] | 0 = off | Slider |

- It applies when it is on the **active camera's entity**. If absent, the defaults above apply. The editor camera uses the active game camera's `PostProcess` if there is one.
- JSON: `"PostProcess": { "Tonemapper": "AgX", "BloomIntensity": 0.08 }`
- Lua: `Scene.GetPrimaryCamera().PostProcess.ExposureCompensation = -1`

### 5.2.4 Rendering components

| Field | Type | Default | Validation | Widget |
|---|---|---|---|---|
| Mesh | AssetHandle (Mesh) | 0 (nothing rendered) | must be a Mesh handle; a wrong type → Error and treated as 0 | AssetSlot(Mesh) |
| Materials | AssetHandle[] (Material) | `[]` | max 256 entries; entries beyond the submesh count are kept but ignored, with an inspector warning; non-Material handles → Error and treated as 0 | one AssetSlot per submesh |
| CastShadows | bool | true | | Check |
| ReceiveShadows | bool | true | | Check |

- JSON: `"Mesh": { "Mesh": "0000000000000001", "Materials": ["a1b2c3d4e5f60718"] }`
- Lua: `e.Mesh:SetMaterial(0, Assets.Get("Materials/Red.mat"))`; `e.Mesh.CastShadows = false`

| Field | Type | Unit | Default | Range | Widget |
|---|---|---|---|---|---|
| Color | vec3 | linear RGB | (1, 1, 1) | each [0, 1] | Color3 |
| Intensity | float | artist units (radiance = Color × Intensity) | 3 | [0, 100000] | Drag 0.1 |
| CastShadows | bool | | true | only the first shadow-casting directional light in creation order casts; others log one Warn | Check |
| ShadowDistance | float | m | 100 | [1, 10000] | Drag 1 |
| CascadeCount | uint | | 4 | [1, 4] | Slider |
| LightSize | float | degrees (angular diameter; the sun ≈ 0.53) | 1.0 | [0, 10]; 0 = hard shadows (PCF only) | Drag 0.05 |
| ShadowBias | float | normalised light-space depth of the cascade | 0.0005 | [0, 0.01] | Drag 0.0001 |
| NormalBias | float | shadow-map texels | 0.5 | [0, 10] | Drag 0.05 |

- Light direction = the entity's world −Z.
- JSON: `"DirectionalLight": { "Intensity": 4, "LightSize": 0.53 }`
- Lua: `e.DirectionalLight.Color = Color(1, 0.9, 0.8)`

`PointLightComponent` has the fields Color, Intensity, Range, SourceRadius and CastShadows, in that order. `SpotLightComponent` has Color, Intensity, Range, InnerAngle, OuterAngle, SourceRadius and CastShadows.

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Color | vec3 | linear RGB | (1, 1, 1) | each [0, 1] | Color3 |
| Intensity | float | artist units | 10 | [0, 100000] | Drag 0.1 |
| Range | float | m | 10 | [0.01, 10000] | Drag 0.1 |
| InnerAngle (spot) | float | degrees, half-angle from the axis | 20 | [0, OuterAngle − 0.5]: `Range` [0, 79.5], then `OnChanged` sets `Inner = Outer − 0.5` if `Inner > Outer − 0.5`, Warn | Slider |
| OuterAngle (spot) | float | degrees, half-angle | 30 | [1, 80] | Slider |
| SourceRadius | float | m | 0.05 | [0, 10] | Drag 0.01 |
| CastShadows | bool | | false | caps: 4 shadowed point and 16 shadowed spot lights per view, chosen by screen-space size (06 §6.8) | Check |

- Spot direction = the entity's world −Z.
- JSON: `"SpotLight": { "Range": 15, "OuterAngle": 25, "CastShadows": true }`
- Lua: `e.PointLight.Intensity = 20`

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Environment | AssetHandle (EnvironmentMap) | | 0 (no IBL; the component is ignored) | | AssetSlot(EnvironmentMap) |
| Intensity | float | | 1 | [0, 100] | Drag 0.01 |
| Rotation | float | degrees, yaw about +Y | 0 | any value, wrapped to [0, 360) | Drag 1 |
| ShowSkybox | bool | | true | | Check |
| SkyboxBlur | float | | 0 | [0, 1] (0 = sharp, 1 = the roughest prefiltered mip) | Slider |

- The first active `SkyLight` in creation order is used. Others log one Warn.
- JSON: `"SkyLight": { "Environment": "000000000000000f", "Intensity": 0.8 }`
- Lua: `e.SkyLight.Rotation = e.SkyLight.Rotation + 10 * dt`

`TextSpace` (`uint8_t`): `Screen` = 0, `World` = 1. `TextAnchor` (`uint8_t`): `TopLeft` = 0, `Top` = 1, `TopRight` = 2, `Left` = 3, `Center` = 4, `Right` = 5, `BottomLeft` = 6, `Bottom` = 7, `BottomRight` = 8. `TextAlignment` (`uint8_t`): `Left` = 0, `Center` = 1, `Right` = 2.

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Text | string | | `""` | max 4096 bytes UTF-8 (truncated, Warn); `\n` starts a new line; characters missing from the font render as `?` | TextMulti |
| Font | AssetHandle (Font) | | 0 → DefaultFont | | AssetSlot(Font) |
| Size | float | logical px (framebuffer px ÷ window content scale) | 32 | [1, 512] | Drag 1 |
| WorldSize | float | m | 0.5 | [0.001, 1000] | Drag 0.01 |
| Color | vec4 | linear RGBA | (1, 1, 1, 1) | each [0, 1] | Color4 |
| Space | enum `Screen`, `World` | | `Screen` | | Combo |
| Anchor | enum `TextAnchor` (9 values above) | | `TopLeft` | Screen only: the screen point and the block point that coincide ([06-Renderer.md §6.13.3](06-Renderer.md)) | Combo |
| Alignment | enum `Left`, `Center`, `Right` | | `Left` | | Combo |
| Offset | vec2 | logical px (framebuffer px ÷ window content scale), +x right, +y down | (0, 0) | each [−100000, 100000] | Drag 1 |
| Billboard | bool | | true | World only: true = face the camera; false = use the entity rotation (text in the local XY plane, facing +Z) | Check |

- JSON: `"Text": { "Text": "Score: 0", "Size": 40, "Anchor": "Top", "Alignment": "Center", "Offset": [0, 20] }`
- Lua: `self.ScoreText.Text.Text = "Score: " .. self.Score`

### 5.2.5 Physics components

The full behaviour is in [07-Physics.md](07-Physics.md). This section defines the data.

`BodyType` (`uint8_t`): `Static` = 0, `Dynamic` = 1, `Kinematic` = 2.

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Type | enum `Static`, `Dynamic`, `Kinematic` | | `Dynamic` | | Combo |
| Mass | float | kg | 1 | [0.001, 100000]; Dynamic only; always the total mass (07 §7.3.4) | Drag 0.1 |
| LinearDamping | float | 1/s | 0.05 | [0, 100] | Drag 0.01 |
| AngularDamping | float | 1/s | 0.05 | [0, 100] | Drag 0.01 |
| GravityFactor | float | | 1 | [−10, 10] | Drag 0.1 |
| IsTrigger | bool | | false | sensor: no collision response, trigger events only | Check |
| ContinuousDetection | bool | | false | | Check |
| LockTranslation | `glm::bvec3`, reflection FieldType `BVec3` (JSON `[false, true, false]`; Lua `{ X = false, Y = true, Z = false }`) | per world axis X, Y, Z | all false | locking all six axes on a Dynamic body creates it as Kinematic (07 §7.3.4) | Bool3 |
| LockRotation | `glm::bvec3`, FieldType `BVec3` | per world axis X, Y, Z | all false | | Bool3 |
| Layer | string | | `"Default"` | must name a layer in project settings; unknown → `"Default"`, Warn | Combo of project layers |
| InitialLinearVelocity | vec3 | m/s | 0 | each [−10000, 10000]; applied once when the body is created | Drag 0.1 |
| InitialAngularVelocity | vec3 | degrees/s | 0 | each [−36000, 36000]; applied once when the body is created | Drag 1 |

- JSON: `"RigidBody": { "Type": "Kinematic", "Layer": "Platforms" }`
- Lua: `e.RigidBody:AddForce(Vec3(0, 500, 0), "Impulse")`

Four components share the collider fields: `BoxColliderComponent` (HalfExtents, Offset, Friction, Restitution, Density), `SphereColliderComponent` (Radius, Offset, Friction, Restitution, Density), `CapsuleColliderComponent` (Radius, HalfHeight, Offset, Friction, Restitution, Density) and `MeshColliderComponent` (Mesh, Convex, Friction, Restitution, Density).

| Field | Components | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|---|
| HalfExtents | Box | vec3 | m | (0.5, 0.5, 0.5) | each [0.001, 10000] | Drag 0.01 |
| Radius | Sphere, Capsule | float | m | 0.5 | [0.001, 10000] | Drag 0.01 |
| HalfHeight | Capsule | float | m (half-length of the cylinder part along local Y) | 0.5 | [0, 10000] | Drag 0.01 |
| Offset | Box, Sphere, Capsule | vec3 | m (local) | (0, 0, 0) | each [−10000, 10000] | Drag 0.01 |
| Mesh | MeshCollider | AssetHandle (Mesh) | | 0 = use the `Mesh` component's mesh | if both are 0 → no shape, Warn | AssetSlot(Mesh) |
| Convex | MeshCollider | bool | | true | non-convex is allowed only on Static/Kinematic bodies; on a Dynamic body → Error once, and a convex hull is used instead (07 §7.3.3) | Check |
| Friction | all | float | | 0.5 | [0, 10]; for compound shapes the first collider in the order Box, Sphere, Capsule, Mesh supplies the body's friction and restitution (07 §7.3.3) | Drag 0.01 |
| Restitution | all | float | | 0 | [0, 1] | Slider |
| Density | all | float | kg/m³ | 1000 | [0.001, 100000]; affects only the mass distribution inside compound shapes; `Mass` is always the total (07 §7.3.4) | Drag 10 |

- JSON: `"BoxCollider": { "HalfExtents": [5, 0.5, 5] }`, `"CapsuleCollider": { "Radius": 0.3, "HalfHeight": 0.6 }`
- Lua: `e.SphereCollider.Radius = 1.0` (the shape is recreated at the next physics sync)

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Height | float | m (total, including the caps) | 1.8 | [0.1, 100]; must be > 2 × Radius, else `Height = 2 × Radius + 0.01` is used, Warn | Drag 0.01 |
| Radius | float | m | 0.3 | [0.01, 50] | Drag 0.01 |
| MaxSlopeAngle | float | degrees | 45 | [0, 89] | Slider |
| StepHeight | float | m | 0.3 | [0, 5] | Drag 0.01 |
| Layer | string | | `"Default"` | as for RigidBody | Combo |
| GravityFactor | float | | 1 | [−10, 10] | Drag 0.1 |

The entity origin is at the character's **feet**: the capsule extends from y = 0 to y = Height in the entity's frame (07 §7.5.1). Scale is ignored for characters, and characters never tilt (yaw only).
- JSON: `"CharacterController": { "Height": 2.0 }`
- Lua: `e.CharacterController:Move(Vec3(1, 0, 0) * 5)`

### 5.2.6 Scripting, audio and prefab components

| Field | Type | Default | Validation | Widget |
|---|---|---|---|---|
| Script | AssetHandle (Script) | 0 (no instance) | | AssetSlot(Script) |
| Properties | object `name → value` | `{}` | On load and on script reload, each entry is checked against the script's schema (04 §4.4.8). Unknown names are kept until the scene is saved, then dropped with Info. Type mismatches → the property default is used, `Warn` (09 §9.2.2 owns script properties and gives the message; a scene file already on disk is worked around, not refused). Numbers are clamped to Min/Max. Values equal to the schema default are removed on save. | one widget per schema property, by type |

- Property value JSON: Entity → UUID hex string; asset types → handle hex string (or a path in RPC input); Vec/Color/Quat → arrays; Enum → string.
- JSON: `"Script": { "Script": "abcdef0123456789", "Properties": { "DropInterval": 0.5, "BlockPrefab": "0f1e2d3c4b5a6978" } }`
- Lua (from another script): `local board = Scene.FindByName("Board"):GetScript(); print(board.DropInterval)`

`AudioGroup` (`uint8_t`): `Master` = 0, `Music` = 1, `SFX` = 2. `AudioListenerComponent` has the single field `Active`, the last row of the table.

| Field | Type | Unit | Default | Range / validation | Widget |
|---|---|---|---|---|---|
| Clip | AssetHandle (AudioClip) | | 0 | | AssetSlot(AudioClip) |
| Volume | float | linear gain | 1 | [0, 2] | Slider |
| Pitch | float | playback-rate multiplier | 1 | [0.1, 4] | Slider |
| Loop | bool | | false | | Check |
| PlayOnStart | bool | | false | | Check |
| Spatial | bool | | true | | Check |
| MinDistance | float | m | 1 | [0.01, 10000] | Drag 0.1 |
| MaxDistance | float | m | 50 | [0.02, 100000]; if `≤ MinDistance` → `MinDistance + 0.01`, Warn (08 §8.3.2) | Drag 1 |
| Rolloff | float | | 1 | [0, 10] | Drag 0.05 |
| Group | enum `Master`, `Music`, `SFX` | | `SFX` | | Combo |
| Active (Listener) | bool | | true | the first active listener in creation order is used; with none, the active camera's entity is the listener; with neither, the listener stays at the origin facing −Z | Check |

- JSON: `"AudioSource": { "Clip": "0a1b2c3d4e5f6071", "Spatial": false, "Group": "Music", "Loop": true, "PlayOnStart": true }`
- Lua: `e.AudioSource:Play()`; `e.AudioSource.Volume = 0.5`

| Field | Type | Default | Notes | Widget |
|---|---|---|---|---|
| Prefab | AssetHandle (Prefab) | 0 | | read-only, with a "Select prefab asset" button |
| SourceEntity | UUID | 0 | the prefab-local UUID this entity was created from | read-only |
| Overrides | string[] | `[]` | sorted, unique override paths (§5.6.4); maintained by the editor | read-only list, with Apply/Revert buttons |

- JSON: `"Prefab": { "Prefab": "77665544332211aa", "SourceEntity": "0102030405060708", "Overrides": ["Transform.Translation"] }`
- Lua: `if e:HasComponent("Prefab") then Log.Info(e.Prefab.Prefab) end` (read-only)

### 5.2.7 Reflection registration

Every component in §5.2.1 except `PendingDestroyTag` is registered with the reflection system of [03-CoreSystems.md §3.10](03-CoreSystems.md), in the §5.2.1 row order, by `RegisterEngineComponents`. Every enum in §5.2.2–§5.2.6 is registered as a reflected enum, with its names in value order (values 0..N−1). The registration of each component states the following.

| Component | Script name | `ComponentFlags` | Fields **not** reflected | Special field kinds |
|---|---|---|---|---|
| `IDComponent` | `ID` | `Required`, `HeaderField` | `CreationIndex` | `ID`: serialized, read-only, script-readable |
| `NameComponent` | `Name` | `Required`, `HeaderField` | | |
| `TagComponent` | `Tag` | none | | |
| `TransformComponent` | `Transform` | `Required` | | `EulerAngles` is a computed Lua/RPC property (§5.3.1), not a field |
| `RelationshipComponent` | `Relationship` | `Required`, `Internal`, `HeaderField` | | `Parent`: serialized, read-only. `Children`: read-only, not serialized (rebuilt from file order). |
| `InactiveTag` | `Inactive` | `Internal`, `HeaderField` | (no fields) | written as the header `"Active": false` |
| `WorldTransformComponent` | `WorldTransform` | `Internal`, `RuntimeOnly` | `Matrix` | |
| `CameraComponent` | `Camera` | none | | colour field: `ClearColor` |
| `PostProcessComponent` | `PostProcess` | none | | |
| `MeshComponent` | `Mesh` | none | | asset fields: `Mesh` (Mesh), `Materials` (Material, an asset-handle list) |
| `DirectionalLightComponent` | `DirectionalLight` | none | | colour field: `Color` |
| `PointLightComponent` | `PointLight` | none | | colour field: `Color` |
| `SpotLightComponent` | `SpotLight` | none | | colour field: `Color` |
| `SkyLightComponent` | `SkyLight` | none | | asset field: `Environment` (EnvironmentMap) |
| `RigidBodyComponent` | `RigidBody` | none | | `LockTranslation`, `LockRotation`: field type `BVec3` |
| `BoxColliderComponent` | `BoxCollider` | none | | |
| `SphereColliderComponent` | `SphereCollider` | none | | |
| `CapsuleColliderComponent` | `CapsuleCollider` | none | | |
| `MeshColliderComponent` | `MeshCollider` | none | | asset field: `Mesh` (Mesh) |
| `CharacterControllerComponent` | `CharacterController` | none | | |
| `ScriptComponent` | `Script` | none | | asset field: `Script` (Script). Custom field: `Properties` (custom serialize, deserialize and is-default functions, plus the `TestValue` meta every custom field must declare, [03-CoreSystems.md §3.10](03-CoreSystems.md); validated against the script schema as in §5.2.6). Lua reads properties on the script instance, not through this field. |
| `AudioSourceComponent` | `AudioSource` | none | | asset field: `Clip` (AudioClip) |
| `AudioListenerComponent` | `AudioListener` | none | | |
| `TextComponent` | `Text` | none | | asset field: `Font` (Font); colour field: `Color` |
| `PrefabComponent` | `Prefab` | none | | asset field: `Prefab` (Prefab), read-only. `SourceEntity`: read-only, an entity reference that is **not** remapped by duplication or prefab instantiation (§5.4.2, §5.6.3), because it names a prefab-local ID. Custom field: `Overrides` (string list, with a `TestValue` meta), read-only. |

Rules for every registration:
- Each field's `Range`, `Units`, `Step`, `Tooltip` and `DisplayName` metadata are the Range, Unit, Widget step and Meaning columns of the component's table in §5.2.2–§5.2.6. `AORadius` and `AOIntensity` have the display names `"AO Radius"` and `"AO Intensity"`.
- Where a table states a range that depends on another field (`FarClip > NearClip`, `InnerAngle ≤ OuterAngle − 0.5`, `MaxDistance > MinDistance`, `Height > 2 × Radius`) or a magnitude rule (`Transform.Scale`), the field's `Range` is the fixed outer bound from the table, and the dependent rule runs in the component's `OnChanged` hook.
- Fields without a stated read-only or "not serialized" note use the default field flags (serialized, editor-visible, script-readable and writable).
- Hooks:
  - `CanAdd` on `RigidBody` and `CharacterController` (§5.2.1);
  - `OnAdded`, `OnRemoved` and `OnChanged` for the physics components, `Script` and `AudioSource` (§5.7.1);
  - `OnChanged` fix-ups for `Transform`, `Camera`, `SpotLight`, `CharacterController` and `AudioSource` (§5.2);
  - `OnChanged` on `Transform` calls `Scene::NotifyTransformChanged` (§5.3.5).

Rules for adding a component are in the `add-component` skill ([15-AgentsAndSkills.md](15-AgentsAndSkills.md)): struct, reflection, serialization test, inspector, Lua (automatic via reflection, plus methods if needed), RPC schema (automatic), FeatureTest scene entry, docs.

## 5.3 Hierarchy and transforms

### 5.3.1 Matrices and Euler angles

- **Local matrix** = `translate(Translation) * mat4_cast(Rotation) * scale(Scale)`.
- **World matrix:** `World(root) = Local(root)`; `World(child) = World(parent) * Local(child)`.
- **Euler convention** (used by `EulerAngles`, `Quat.Euler`, the inspector and RPC):
  - `EulerAngles = (pitch, yaw, roll)` in degrees, rotations about X, Y, Z;
  - composition `q = AngleAxis(yaw, +Y) * AngleAxis(pitch, +X) * AngleAxis(roll, +Z)` (roll applied first, yaw last);
  - `GetEulerDegrees` returns pitch in [−90, 90] and yaw, roll in (−180, 180].
- **Inspector cache:** the inspector keeps the last-displayed Euler triple per entity in an editor-only map from UUID to Euler degrees. When the quaternion produced from the cached triple equals the stored rotation (dot > 0.99999), it displays the cached triple. Otherwise it recomputes from the quaternion. This prevents values jumping (e.g. 180/0/180 replacing 0/180/0) while the user drags.

### 5.3.2 `SetParent`

`Scene::SetParent(child, newParent, keepWorldTransform)`:
1. Validate:
   - `child` valid;
   - `newParent` invalid (= make root) or valid and in the same scene;
   - `newParent != child`;
   - `newParent` is not a descendant of `child` (walk up from `newParent`).

   On failure return `ValidationFailed` with `"Cannot parent '<child>' to its descendant '<parent>'"` (or the matching message).
2. If the parent doesn't change, return Ok (no reordering).
3. If `keepWorldTransform`:
   1. `W = GetWorldTransform(child)`, `P = newParent ? GetWorldTransform(newParent) : identity`;
   2. `L = inverse(P) * W`;
   3. decompose `L` into translation, rotation, scale and skew (`glm::decompose`);
   4. write `Translation`, `Rotation` (normalised) and `Scale`.

   If `length(skew) > 1e-4`, log Warn `"Reparenting '<child>' under a non-uniformly scaled, rotated parent; shear was dropped"`.
4. Remove the child's UUID from the old parent's `Children` (or from the root list). Append it to the new parent's `Children` (or the root list). Set `Relationship.Parent`.
5. Call `NotifyTransformChanged(child)` (its world pose may have changed for physics).
6. At runtime, if the active state of `child` changed (old vs. new ancestors), fire `OnEnable`/`OnDisable` per §5.7.3.

### 5.3.3 Non-uniform scale (the rule we choose)

- Non-uniform and negative scale are allowed on any entity.
- World matrices are exact products and may contain shear.
- Everything that consumes a matrix (rendering) uses it exactly.
- Everything that needs separate TRS values decomposes with these definitions:
  - `GetWorldPosition = vec3(World[3])`;
  - `GetWorldScale = (length(World[0]), length(World[1]), length(World[2]))`, with the X sign negated when `determinant(mat3(World)) < 0`;
  - `GetWorldRotation = quat_cast(orthonormalised mat3 of World with columns divided by the scale)`. Orthonormalisation is Gram-Schmidt in X, Y, Z order.
- Users of decomposition: physics, audio, `SetParent`, Lua `GetWorld*`.
- Mirrored entities (negative determinant) flip triangle winding. The renderer handles that per draw (06 §6.4).
- The inspector shows a warning icon on entities whose world matrix has shear (skew length > 1e-4).

### 5.3.4 `TransformSystem::Update(Scene&)`

**Decision:** recompute every world matrix every frame, with no dirty tracking in 1.0. It is O(n), about 0.1 ms for 10,000 entities, and it can never be stale.

Algorithm:
1. For each root, in root order, visit it with the identity matrix as the parent matrix.
2. Visiting an entity with parent matrix `P`: `world = P × LocalMatrix(Transform)`; store `world` in `WorldTransformComponent.Matrix`; then visit each child, in child order, with `world` as the parent matrix.

The traversal uses an explicit stack (no recursion) so deep hierarchies can't overflow. Entities with `PendingDestroyTag` are still updated (they are removed at the flush). Between updates, code that needs a current world transform calls `Scene::GetWorldTransform(entity)`, which multiplies up the parent chain directly.

### 5.3.5 Transform writes and physics

Every write to `TransformComponent` from outside physics calls `Scene::NotifyTransformChanged(entity)` right after the write. These write paths are:
- `Entity::SetTranslation/SetRotation/SetScale/SetWorldPosition/SetWorldRotation`;
- `ComponentRegistry::ApplyPatch` on Transform (inspector, RPC `component.set`, prefab propagation);
- the Lua `Transform` proxy setters and methods (`Translate`, `Rotate`, `LookAt`, `SetWorld*`);
- the editor gizmo;
- `SetParent`;
- `InstantiatePrefab` with spawn params.

**Scene loading does not notify**, because bodies are created afterwards from the current transforms.

- In Edit state `NotifyTransformChanged` does nothing.
- When Running or Paused it forwards to `PhysicsSystem::NotifyTransformChanged(entity)`, which queues teleports for the next fixed step (07 §7.4.1).
- The physics pull step writes `TransformComponent` through a private path that does **not** notify.
- World matrices need no notification, because they are recomputed every frame (§5.3.4).

Hierarchy rule for physics bodies: [07-Physics.md §7.4.5](07-Physics.md).

## 5.4 Scene operations

### 5.4.1 `Scene::Copy`

Used for Play (the edit scene must be in Edit state, asserted).
1. Create a new scene with the source's name, and copy its settings.
2. For each entity of the source **in creation order**: create an entity with the same UUID and name, without a parent, and set its `CreationIndex` to the source value. After the loop, set the copy's next creation index to the source's.
3. Copy the hierarchy verbatim: the root list and every `RelationshipComponent`, in the same order.
4. For every registered component type except `ID`, `Name`, `Relationship`, `WorldTransform` and the runtime tags: `ComponentDescriptor::CopyTo(srcEntity, dstEntity)` (a value copy; asset handles copied as handles). `InactiveTag` is copied.
5. Run `TransformSystem::Update` on the copy.

**Guarantee (tested):** `SceneSerializer::Serialize(*copy) == SceneSerializer::Serialize(*source)`, byte for byte.

### 5.4.2 `Scene::DuplicateEntity`

1. Collect the subtree of `entity` in pre-order.
2. Build `remap: oldUUID → newUUID` for every entity in the subtree: `forcedIds[i]` for the i-th entity in pre-order if `forcedIds` is non-empty, otherwise a new random UUID.
3. Serialize the subtree with `SceneSerializer::SerializeEntities` (same JSON as the scene file).
4. In the JSON, replace every UUID value in the remap for:
   - each entity's `ID` and `Parent`;
   - every reflected field of type `EntityRef` or `UUIDList`;
   - every `Script.Properties` value whose schema type is `Entity`.

   UUIDs outside the subtree are left as they are, so references to outside entities are preserved.
5. Deserialize into the scene. The copy's root becomes a sibling inserted **directly after** the original in its parent's `Children` (or the roots).
6. **Name:** if the original's name ends with ` (<n>)`, strip it to get the base name. The copy is named `"<base> (<k>)"`, with the smallest `k ≥ 2` not used by a sibling. Descendants keep their names.
7. `PrefabComponent`s are copied unchanged, so a duplicate of an instance is also an instance.
8. If the scene is running, runtime state is created for the new entities as in §5.6.3 step 5.

Returns the new root.

### 5.4.3 `FindEntityByPath`

- Split on `/`. Leading and trailing slashes are ignored, and empty segments are invalid.
- Segment 1 must match exactly one root by name (case-sensitive). Each following segment must match exactly one child of the previous entity.
- Zero matches → invalid entity. Several matches → invalid entity, and the RPC layer reports `Ambiguous` with the candidate IDs (it calls `FindEntitiesByPathAll` to get them).

## 5.5 Scene file format (`.scene`)

### 5.5.1 Schema

| Key | Type | Required | Notes |
|---|---|---|---|
| `Format` | `"Scene"` | yes | |
| `Version` | int | yes | current: `1` |
| `Name` | string | yes | display name |
| `Settings` | object | no | `SceneSettings` fields: `Gravity` (vec3, m/s²), `AmbientColor` (linear RGB), `FixedDeltaTime` (seconds or `null` = use the project's `1 / Settings.Physics.FixedRate`). Omitted keys = defaults. |
| `Entities` | array | yes | in pre-order (each parent before its children; children in child order; roots in root order) |

**NOTE (implementation, M10.4):** `Settings` is written now, one commit ahead of its consumers: the
object holds only the keys the scene overrides (§5.5.1 "omitted keys = defaults"), a `null`
`FixedDeltaTime` reads as absent, and a `Settings` the ranges of §5.1.2 reject fails the whole load
rather than falling back to defaults -- a scene whose gravity silently became `−9.81` would simulate
differently from the one its author wrote. Nothing reads the three values yet: gravity belongs to the
physics subsystem (§11 of this document's consumers aside, §7), ambient light to the lighting model
that has a `SkyLight`, and the fixed step to the simulation loop.

**Entity object:**

| Key | Type | Required | Notes |
|---|---|---|---|
| `ID` | hex string | yes | |
| `Name` | string | yes | |
| `Active` | bool | no | omitted when true |
| `Parent` | hex string or `null` | no | omitted when null (root) |
| `Components` | object | no | keys = component script names; values = field objects with default-valued fields omitted |
| `_unknown` | object | no | written only if unknown components or fields were preserved (§5.5.3) |

### 5.5.2 Complete example

```json
{
  "Format": "Scene",
  "Version": 1,
  "Name": "Main",
  "Settings": { "Gravity": [0, -20, 0], "FixedDeltaTime": null },
  "Entities": [
    {
      "ID": "1b2c3d4e5f607182",
      "Name": "Main Camera",
      "Components": {
        "Transform": { "Translation": [4.5, 10, 30] },
        "Camera": { "Projection": "Orthographic", "OrthographicSize": 24, "FarClip": 100 },
        "PostProcess": { "BloomIntensity": 0.08, "Tonemapper": "AgX" },
        "AudioListener": {}
      }
    },
    {
      "ID": "2c3d4e5f60718293",
      "Name": "Sun",
      "Components": {
        "Transform": { "Rotation": [-0.3826834, 0.0, 0.0, 0.9238795] },
        "DirectionalLight": { "Intensity": 2.5, "LightSize": 0.53 }
      }
    },
    {
      "ID": "3d4e5f60718293a4",
      "Name": "Sky",
      "Components": {
        "SkyLight": { "Environment": "000000000000000f", "_path": "engine://HDRIs/DefaultSky", "Intensity": 0.3 }
      }
    },
    {
      "ID": "77aa00bb11cc22dd",
      "Name": "Board",
      "Components": {
        "Tag": { "Tag": "Board" },
        "Script": {
          "Script": "abcdef0123456789", "_path": "Scripts/Board.lua",
          "Properties": { "DropInterval": 0.8, "BlockPrefab": "0f1e2d3c4b5a6978" }
        },
        "AudioSource": { "Clip": "0a1b2c3d4e5f6071", "_path": "Audio/Music.ogg", "Spatial": false, "Loop": true,
                         "PlayOnStart": true, "Group": "Music", "Volume": 0.6 }
      }
    },
    {
      "ID": "88bb11cc22dd33ee",
      "Name": "Floor",
      "Parent": "77aa00bb11cc22dd",
      "Components": {
        "Transform": { "Translation": [4.5, -0.5, 0], "Scale": [10, 1, 1] },
        "Mesh": { "Mesh": "0000000000000001", "_path": "engine://Meshes/Cube",
                  "Materials": ["a1b2c3d4e5f60718"] },
        "RigidBody": { "Type": "Static" },
        "BoxCollider": {}
      }
    },
    {
      "ID": "99cc22dd33ee44ff",
      "Name": "ScoreText",
      "Components": {
        "Text": { "Text": "Score: 0", "Size": 40, "Anchor": "TopLeft", "Offset": [24, 24] }
      }
    },
    {
      "ID": "aa00bb11cc22dd33",
      "Name": "Helmet",
      "Components": {
        "Transform": { "Translation": [12, 2, 0] },
        "Prefab": { "Prefab": "0f1e2d3c4b5a6979", "SourceEntity": "5555666677778888", "Overrides": ["Transform.Translation"] }
      }
    },
    {
      "ID": "aa00bb11cc22dd34",
      "Name": "Helmet_Mesh",
      "Parent": "aa00bb11cc22dd33",
      "Components": {
        "Mesh": { "Mesh": "a0b1c2d3e4f50617" },
        "Prefab": { "Prefab": "0f1e2d3c4b5a6979", "SourceEntity": "5555666677778889" }
      }
    }
  ]
}
```

### 5.5.3 Load and save rules

**Save** (`SceneSerializer::Serialize(const Scene&) -> nlohmann::ordered_json`):
- Entities in pre-order.
- Within each entity, components in **registry order** (the order in which `RegisterEngineComponents` registers them, which is the row order of §5.2.1).
- Fields in reflection order.
- **Fields equal to the default are omitted.** For floats, "equal" is exact bit equality with the default. A component whose fields are all default is written as `{}`.
- A `"_path"` key holding the referenced asset's path (a readability hint for humans and agents) is written **only for components with exactly one asset-handle field** (`Mesh`, `SkyLight`, `Script`, `AudioSource`, `MeshCollider`, `Text`), and only when that field is non-zero. It is ignored on load.
- File writing: pretty-printed with a 2-space indent, LF, trailing newline, atomic (03 §3.8).

**Load** (`SceneSerializer::Deserialize(const nlohmann::ordered_json&, Scene&) -> Result<void>`):
1. Check `Format == "Scene"`, else `ValidationFailed "Not a scene file"`. Apply migrations from `Version` up to the current version. A newer version → `VersionTooNew`; an older version with no migration path → `VersionUnsupported`.
2. First pass: create every entity with its `ID` and `Name`, in file order. This order defines `CreationIndex`.
3. Second pass: resolve `Parent`. A missing parent ID makes the entity a root, with Warn. A parent that appears *after* its child in the file is accepted (the order is fixed up) with Warn.
4. Third pass: components.
   1. Unknown component names and unknown field names are moved out of the JSON first, into the entity's `_unknown` bag (`{"<Component>": {...}}` or `{"<Component>.<Field>": value}`), and re-emitted on save. One Warn per file lists them.
   2. For each component: `descriptor.Add(entity)` (`ID`, `Name`, `Transform` and `Relationship` already exist), then `ComponentRegistry::ApplyPatch(descriptor, component, fields, PatchSource::Internal)`. Missing fields keep their defaults, and out-of-range values are clamped with Warn.
   3. If the patch is rejected, it is retried **one field at a time**. Each invalid field keeps its default and logs Error `"<file>: entity <id> <Component>.<Field>: <problem>"`.
5. Duplicate entity IDs: the second gets a new ID, with Warn.
6. `TransformSystem::Update`.

Loading never crashes on malformed input (fuzz-tested, 13 §13.3).

### 5.5.4 Migrations

Migrations are implemented by `JsonMigrations` (`Basalt/Serialization/JsonMigrations.h`), the
single migration mechanism specified in full in [03-CoreSystems.md §3.11.2](03-CoreSystems.md):
`SetCurrentVersion`/`GetCurrentVersion`/`Register`/`Upgrade`. A migration step is a
`MigrationFunction`, a function that takes the whole JSON document by mutable reference and
returns `Result<void>`; it edits the document in place from version N to N+1. `Upgrade` applies
each registered step from the document's `"Version"` up to the format's current version and sets
`"Version"` after each step; a missing step returns `VersionUnsupported`. Migrations operate on
JSON only, never on live objects. Each migration has a unit test with a before/after fixture in
`Tests/Basalt/Serialization/Migrations/`.

**Example** (hypothetical v1 → v2: `Camera.FieldOfView` changed from horizontal to vertical degrees, assuming 16:9):

For every entity in `Entities` that has a `Camera` component with a `FieldOfView` value `h`, replace it with `v = 2 · atan(tan(h / 2) · 9 / 16)` (in degrees). Register it as the step `("Scene", 1)`. Its test fixture is a v1 scene with `"FieldOfView": 90`, which must become ≈ 58.72 in v2.

## 5.6 Prefabs (`.prefab`)

### 5.6.1 File format

A prefab is a serialized **entity subtree**: the same entity objects as a scene's `Entities`, plus `"Root"`. UUIDs inside a prefab are **prefab-local**. They identify entities within the prefab and never appear in scenes as entity IDs, only as `PrefabComponent.SourceEntity`.

```json
{
  "Format": "Prefab",
  "Version": 1,
  "Root": "0102030405060708",
  "Entities": [
    {
      "ID": "0102030405060708",
      "Name": "Block",
      "Components": {
        "Tag": { "Tag": "Block" },
        "Mesh": { "Mesh": "0000000000000001", "_path": "engine://Meshes/Cube", "Materials": ["a1b2c3d4e5f60718"] },
        "BoxCollider": {},
        "RigidBody": { "Type": "Kinematic" }
      }
    },
    {
      "ID": "0102030405060709",
      "Name": "Glow",
      "Parent": "0102030405060708",
      "Components": {
        "PointLight": { "Intensity": 2, "Range": 1.5 }
      }
    }
  ]
}
```

Rules:
- Exactly one entity has no `Parent`, and it must equal `Root`.
- Entities in a prefab never contain `Prefab` components (no nesting in 1.0, §5.6.6).
- Prefab files go through the same load rules as scenes (§5.5.3).

### 5.6.2 Creating a prefab (`PrefabSystem::CreatePrefab(Entity root, path) -> Result<AssetHandle>`)

1. Serialize the subtree. UUIDs are written as they are (the scene IDs become the prefab-local IDs). Any `PrefabComponent` inside is removed (unpacking nested instances) with Warn `"Nested prefab instance '<name>' was unpacked into the new prefab"`.
2. Write the file through `EditorAssetManager::CreateAsset(AssetType::Prefab, path, json)`.
3. Turn the source subtree into an instance: add `PrefabComponent { Prefab = new handle, SourceEntity = the entity's own UUID, Overrides = [] }` to every entity of the subtree.

### 5.6.3 Instantiation (`Scene::InstantiatePrefab`)

1. Load the `Prefab` asset. If it is the error asset (missing or failed), log Error `"Cannot instantiate prefab <handle>: <reason>"` and return an invalid `Entity`.
2. Build `remap: prefabLocalUUID → new UUID` for every entity: `forcedIds[i]` for the i-th entity in prefab pre-order if `forcedIds` is non-empty, otherwise a fresh random UUID. The editor's `InstantiatePrefab` and `DuplicateEntity` commands record the created IDs on first execution and pass them on redo.
3. Increment the deferred-script-create depth. Deserialize the entities with the remap applied (`ID`, `Parent`, `EntityRef`/`UUIDList` fields and `Entity`-typed script properties referencing prefab-local IDs). Each new entity is appended to its parent's `Children`; the root goes to `params.Parent`'s children or the scene roots. Every created entity gets `PrefabComponent { Prefab, SourceEntity = prefabLocalUUID, Overrides = [] }`.
4. Apply the spawn params to the root: `Translation`/`Rotation`/`Scale` when set (otherwise the prefab root's values stay), and `Name` when set.
5. If the scene is running, for each new entity in pre-order: run the `OnAdded` runtime hooks (physics body creation, audio instance creation honouring `PlayOnStart`, script instance creation). Script `OnCreate` calls are queued in the deferred-create list.
6. Decrement the depth. When it reaches 0, call `OnCreate` (then `OnEnable` if active) for every queued instance, in queue order (= pre-order), and clear the queue. A script that instantiates another prefab inside `OnCreate` nests correctly: its own queue drains when its own depth returns to 0.
7. Return the root.

### 5.6.4 Override paths

```
OverridePath  := "Name" | "Active" | ComponentName | ComponentName "." FieldName | "Script.Properties." PropertyName
ComponentName := a component script name from §5.2.1 (e.g. "Transform", "Mesh")
FieldName     := a reflected field name of that component (e.g. "Translation", "Materials")
PropertyName  := a script property name
```

Meanings:
- `"Mesh.Materials"`: this field on this instance entity is instance-local.
- `"Mesh"` (a bare component name): the **presence** of the component is instance-local. Either the instance added a component the prefab lacks, or it removed one the prefab has. All its fields are instance-local.
- The instance root's `Transform` is always treated as overridden (no path stored), and so is its `Parent`.

**Recording** (editor, inside `SetComponentFields`/`AddComponent`/`RemoveComponent`/`RenameEntity`/`SetActive` commands on an entity with a `PrefabComponent`):
- After the change, compare the instance value with the prefab entity's value (`SourceEntity`).
  - If they differ, insert the path into `Overrides`.
  - If they are equal (the user set it back), remove it.
- Adding a component the prefab entity lacks → insert `"<Component>"`. Removing one it has → insert `"<Component>"`. Re-adding or removing so presence matches the prefab again → remove `"<Component>"` and all `"<Component>.*"` paths.
- `Overrides` is kept sorted and unique.

Script and RPC writes **in Play context** never record overrides (play-mode changes are discarded).

### 5.6.5 Propagation, apply, revert, unpack

**`PrefabSystem::Propagate(Scene& scene, const Prefab& prefab)`** runs when a prefab asset is saved or hot-reloaded (for every open edit scene) and in `SceneSerializer::Deserialize` (for every instance in a scene being loaded, after step 4 of §5.5.3). Steps:
1. Index the prefab: `prefabEntities: prefabLocalUUID → entity JSON`, plus its parent and child order.
2. Find instance roots: entities with `Prefab.Prefab == prefab.Handle` and `Prefab.SourceEntity == prefab.Root`, in creation order.
3. For each instance root `R`:
   1. Build `instanceOf: prefabLocalUUID → Entity` from the entities in `R`'s subtree whose `PrefabComponent.Prefab == prefab.Handle`.
   2. **Removed entities:** every instance entity whose `SourceEntity` is not in `prefabEntities` is destroyed with its subtree (Edit: immediately; Running: deferred).
   3. **Added entities:** for each prefab entity `P` in prefab pre-order without an instance, find the instance of `P`'s prefab parent. If it is missing (the user deleted it), skip `P` and its subtree. Otherwise create the entity as in §5.6.3 step 3 (with a fresh UUID) and append it to that parent's children.
   4. **Updated entities:** for each pair `(P, I)`:
      - `Name`: if `"Name"` is not overridden, `I.Name = P.Name` (except the root).
      - `Active`: likewise for `"Active"`.
      - For each component type `C` present in `P`:
        - if `I` lacks `C` and `"C"` is not overridden → add `C` with `P`'s values;
        - if `I` has `C` and `"C"` is not overridden → for each field `F`: if `"C.F"` is not overridden (and not root `Transform`) → set `I.C.F = P.C.F` via `ComponentRegistry::ApplyPatch(..., PatchSource::Internal)`, with UUID values remapped through `instanceOf`.
      - For `Script.Properties`: per property, unless `"Script.Properties.<name>"` is overridden.
      - For each component type `C` on `I` (excluding ID, Name, Relationship, WorldTransform, Prefab and the runtime tags) that `P` lacks: if `"C"` is not overridden → remove it.
   5. Children order: non-instance children (added by the user) keep their position. Instance children are reordered to match the prefab's child order.
4. Log Info `"Propagated prefab '<path>' to <n> instances in '<scene>'"`.

- **Apply overrides** (`prefab.applyOverrides`, entity `E` in an instance):
  1. Find the instance root.
  2. For each overridden path on each instance entity, write the instance value into the prefab document (UUIDs mapped back through the inverse of `instanceOf`; references to entities outside the instance are written as-is, with Warn).
  3. Entities in the instance subtree **without** a `PrefabComponent` are added to the prefab with new prefab-local UUIDs (they get a `PrefabComponent` in this instance).
  4. Save the prefab, clear `Overrides` on this instance, then `Propagate` to all open scenes.
- **Revert overrides:** clear `Overrides` on every entity of the instance (keeping the root's `Transform`), destroy entities in the instance subtree without a `PrefabComponent`, then `Propagate` to this instance only.
- **Unpack:** remove `PrefabComponent` from every entity of the instance. The entities become ordinary entities.

All of these are `EditorCommand`s (undoable). Undo for Apply restores the previous prefab file content and the previous instance state.

### 5.6.6 Nested prefabs

**Nested prefabs are not supported in 1.0.** Creating a prefab from a subtree that contains prefab instances unpacks them (§5.6.2). `InstantiatePrefab` inside a running game is unaffected: runtime-spawned instances are ordinary instances. This keeps override semantics simple and testable; nesting is an open question for 1.1.

## 5.7 Runtime entity creation and destruction

In §5.7 and §5.8, `Scripts` is the `RuntimeContext`'s `ScriptEngine` and `Physics` is the scene's own `PhysicsSystem`; `E` is the entity being processed.

### 5.7.1 Creation (`Scene::CreateEntity`, `CreateEntityWithUUID`)

1. Create a registry entity.
2. Add `IDComponent` (the UUID, and `CreationIndex` = the scene's next creation index, which is then incremented), `NameComponent` (name rules of §5.2.2), `TransformComponent`, `RelationshipComponent`, `WorldTransformComponent`. Every entity gets a **monotonically increasing creation index**; it is never reused within a scene and defines deterministic iteration order (§5.8.2).
3. Add the entity to the UUID map. Append it to the parent's `Children`, or to the root list.
4. Return the `Entity`.

Creation is **immediate**: the entity exists and can be queried as soon as the call returns. Components added later trigger the descriptor's `OnAdded` hook ([03-CoreSystems.md §3.10.3](03-CoreSystems.md)). The hooks act only when the scene is Running or Paused:

| Component added | Runtime hook |
|---|---|
| `RigidBody`, any collider, `CharacterController` | if the entity already has a body/character: `PhysicsSystem::MarkBodyChanged(entity, BodyChange::Recreate)`; else `PhysicsSystem::CreateBody(entity)` ([07-Physics.md §7.3.4](07-Physics.md)) |
| `AudioSource` | create the `AudioSourceInstance` (`InitSound`, [08-Audio.md §8.3.2](08-Audio.md)); `Play()` immediately if `PlayOnStart` and the entity is active |
| `Script` | if the deferred-script-create depth is above 0: append the entity to the deferred-create list; else `ScriptEngine::CreateInstances({entity})` (instance + `OnCreate` + `OnEnable` if active, synchronously; [09-Scripting.md §9.3.5](09-Scripting.md)) |
| others | none |

`OnRemoved` hooks destroy that state:
- `Script` → `ScriptEngine::DestroyInstance(entity)` (coroutines discarded → `OnDisable` if enabled → `OnDestroy`);
- physics components → `PhysicsSystem::DestroyBody(entity)`, or `MarkBodyChanged(Recreate)` when other colliders remain;
- `AudioSource` → stop and uninit the instance.

Field changes at runtime go through `OnChanged` hooks: physics `MarkBodyChanged` with the change kind from 07 §7.3.6, and audio `ApplyComponent` with the changed-field bit from 08 §8.3.2.

### 5.7.2 Destruction

`Scene::DestroyEntity(entity)`:
- **Edit state:** immediate. Collect the subtree in post-order (children before parents), and for each entity: remove it from its parent's `Children` (or the root list), from the UUID map and from the registry.
- **Running/Paused:**
  1. If the entity is invalid or already pending → return (Lua returns `false`; C++ logs Warn `"Entity <uuid> is already destroyed"`).
  2. Add `PendingDestroyTag` to the entity and every descendant. `IsValid()` becomes false immediately for all of them, and queries skip them.
  3. Push the root UUID to the destroy queue.

`Scene::FlushDestroyQueue()` (step 7 of §5.8.1). **Per entity, the order is fixed:**
1. coroutines discarded;
2. `OnDisable` (if enabled);
3. `OnDestroy`;
4. physics body removed;
5. audio freed;
6. registry destroy.

Algorithm:
1. Repeat while the destroy queue is not empty, at most **16 rounds**:
   1. take the whole queue and start a fresh one (destroys requested during callbacks go to the fresh queue and are handled in the next round);
   2. for each queued root UUID, in queue order, for each entity `E` of its subtree in **post-order** (deepest first):
      1. `Scripts->DestroyInstance(E)`: discards coroutines, calls `OnDisable` if enabled, then `OnDestroy` ([09-Scripting.md §9.3.6](09-Scripting.md));
      2. `Physics->DestroyBody(E)`, which also synthesises Exit events for the other entity ([07-Physics.md §7.3.5](07-Physics.md));
      3. the entity's audio source instance is stopped, uninitialised and removed (with its entry in the creation-order list);
      4. `E` is removed from its parent's `Children` (or from the root list), from the UUID map, and from the registry.
2. If a 17th round would be needed: log Error (tag `Scene`) `"Destroy cascade exceeded 16 rounds; remaining entities destroyed without callbacks"`, and destroy every remaining entity without script callbacks (steps 2–4 above only).

Script callbacks during the flush may create entities. Those exist immediately, and their first `OnUpdate` is next frame.

### 5.7.3 Activation

- `Entity::SetActive(false)` adds `InactiveTag`; `SetActive(true)` removes it.
- At runtime, for the entity and each descendant whose **effective** activity (`IsActive()`) changed, in pre-order:
  - `Scripts->OnEntityActiveChanged(E, active)` (`OnEnable`/`OnDisable`; coroutines paused while inactive, 09 §9.3.6);
  - physics: `Physics->OnEntityActiveChanged(E, active)` (07 §7.3.7: removes or re-adds the body, synthesises Exit events, preserves velocity);
  - audio: becoming inactive → the instance is paused; becoming active → resumed if it was playing.
- Inactive entities get no script callbacks and are not rendered.

### 5.7.4 `Scene::OnRuntimeStart(context)`

Init order: **physics bodies → audio sources → scripts**.

1. Assert the state is `Edit`. Store the context.
2. `PreloadDependencies()`. Failures are already logged (error assets are used).
3. **Physics:** create the scene's `PhysicsSystem`, call `Initialize()`, then `CreateBodiesForScene()` (every eligible entity, in creation order; 07 §7.2.3).
4. **Audio:** create an `AudioSourceInstance` for every `AudioSource`, in creation order. Each instance whose `PlayOnStart` is true and whose entity is active starts playing when created (08 §8.3.2).
5. Set the state to `Running`. Reset the `TimeState` and set the fixed-step accumulator to 0.
6. **Scripts:** `Scripts->OnSceneStart(scene)` (instances for every `Script` in creation order, then `OnCreate` for all, then `OnEnable` for the active ones; 09 §9.3.5).
7. `TransformSystem::Update`.

Any error in steps 2–4 is logged and the scene still starts. Only an assertion stops it.

### 5.7.5 `Scene::OnRuntimeStop()`

Stop order: **scripts → audio sources → physics**, the reverse of start.

1. **Scripts:** `Scripts->OnSceneStop(scene)`. In reverse creation order: coroutines discarded, `OnDisable` if enabled, `OnDestroy`. Physics and audio are still alive, so `OnDestroy` can query them.
2. **Audio:** stop and destroy every `AudioSourceInstance`.
3. **Physics:** `Physics->Shutdown()`, then destroy the `PhysicsSystem`.
4. Clear the destroy queue: entities still pending are destroyed without callbacks.
5. Set the state to `Edit`.

## 5.8 Runtime update order (one frame)

### 5.8.1 `Scene::OnUpdateRuntime(Timestep ts)`

`Application` has already called `Input::BeginFrame()` before the layers update.

1. **Time:** advance the scene's `TimeState` with `ts`, the deterministic flag and the paused flag:
   - `UnscaledDeltaTime = min(ts, 0.1)`.
   - `DeltaTime = UnscaledDeltaTime × TimeScale`, or `FixedDeltaTime` in deterministic mode, or **0 while paused**.
   - `TimeSinceStart += DeltaTime` (double). `++FrameCount`.
2. **Paused:** if the state is `Paused` and this is not a `Step`:
   - run `Scripts->Update(0)`, which calls `OnUpdate` only for classes with `PausedUpdate = true` (09 §9.3.4);
   - then run steps 6, 8 and 9, and return.
3. **Fixed-step loop** (the same loop as 07 §7.4.3):

   1. `fixedDt` = the scene's `Settings.FixedDeltaTime` if set, else `1 / Settings.Physics.FixedRate`. `maxSteps` = `Settings.Physics.MaxFixedStepsPerFrame` (default 5, range 1–16).
   2. If `DeltaTime > maxSteps × fixedDt`, log Warn `"Simulation is falling behind"`, at most once per 5 s.
   3. `accumulator += min(DeltaTime, maxSteps × fixedDt)`.
   4. While `accumulator ≥ fixedDt`:
      1. `Scripts->FixedUpdate(fixedDt)`: `OnFixedUpdate`, then `WaitForFixedUpdate` coroutine resumes;
      2. `Physics->FixedStep(fixedDt)` ([07-Physics.md §7.4.2](07-Physics.md): changes, teleports, kinematics, characters, step, pull, contacts);
      3. `Scripts->DispatchContactEvents(Physics->ConsumeContactEvents())`, in the order of 07 §7.4.4;
      4. `accumulator −= fixedDt`.

   > **NOTE (implementation, M11.4):** the flush in step 7 was previously only reachable from `OnRuntimeStop`, so a running scene never tore a destroyed entity's scripts down. `Destroy` is the stage that owns the flush, which keeps §5.7.2's rule that scripts, physics and audio still see the entity for the rest of the frame it was destroyed in. Inside a flush an entity already carries `PendingDestroyTag`, so `Entity::IsValid()` — and anything built by looking it up by UUID — reports false; teardown uses the component query and the raw handle.

4. **Update:** `Scripts->Update(DeltaTime)` (`OnUpdate` for enabled instances, then coroutine resumes).
5. **Late update:** `Scripts->LateUpdate(DeltaTime)`.
6. **Transforms:** `TransformSystem::Update` on this scene.
7. **Destroy:** `FlushDestroyQueue()`.
8. **Runtime script creation:** `ReconcileInstances()` — every entity that carries a `ScriptComponent` and has no `ScriptInstance` yet gets one, in creation order (09 §9.3.5). Entities are only ever created from C++ or from RPC between frames, so the component arrives after the entity; reconciling here gives an entity created in a script the same observable rule as one created by a call that already had its component: `OnCreate` runs inside its creating frame and the first `OnUpdate` in the next frame's step 4.
9. **Audio:** `UpdateAudio()` (08 §8.4):
   - set the listener from the first active `AudioListener` in creation order, else the active camera entity, else the origin facing −Z;
   - set the position and direction of every spatial source from `WorldTransform`;
   - release finished one-shots.
10. **Overlay:** `CollectOverlay()`: gather `TextComponent`s in creation order. The Lua `UI.*` draws recorded during steps 2–5 are already in the overlay list (06 §6.13).

**Scene loads:** a `Scene.Load` request (09 §9.6) only records the pending scene load. After `OnUpdateRuntime` returns, the play session (`RuntimeSession`, which owns the `ScriptEngine` and the running scene):
1. checks `ConsumePendingSceneLoad()`. If it is set:
   1. `OnRuntimeStop()` on the old scene (scripts get `OnSceneStop` there);
   2. load the new `SceneAsset` into a new `Scene`;
   3. `OnRuntimeStart` with the same `ScriptEngine` (the VM and the `Game` table persist);
   4. replace the session's scene;
2. calls `BuildRenderScene` on the current scene;
3. renders.

The new scene's first `OnUpdate` happens in the next frame.

> **NOTE (implementation, M11.4):** `Entity::SetActive` tells the script engine, not the other way round. `Scene::NotifyActiveChanged(Entity)` walks the entity and its whole subtree in **depth-first pre-order** and calls `ScriptEngine::OnEntityActiveChanged` for each, parent before children, which is the order `OnDisable` and `OnEnable` fire in (09 §9.3.6). Pre-order is a property worth writing down: pushing children in order and popping them in reverse silently emits the last child first.

### 5.8.2 Determinism rules

With the same binary, same inputs, same project settings and deterministic mode, a run produces identical results. These rules guarantee it:
1. **Creation order** (`IDComponent.CreationIndex`) is the only order used for observable iteration: script callbacks, physics body creation, push order, listener/camera selection and overlay order. EnTT views are never iterated for observable effects without sorting first.
2. `DeltaTime = FixedDeltaTime` every frame (deterministic mode).
3. Lua `math.random` and the `Random` module are seeded from the project setting `Settings.Test.Seed` (int, default 1) at session start (09 §9.6).
4. Contact events are dispatched in the deterministic order defined in [07-Physics.md §7.4.4](07-Physics.md), and active bodies are pulled in creation order (07 §7.4.2 step 6).
5. The destroy flush order is fixed (§5.7.2).
6. No `std::unordered_map`/`unordered_set` iteration produces observable order.
7. Wall-clock time is never read by simulation code. Only the script watchdog and the profiler read it.
8. Physics determinism relies on Jolt's deterministic simulation for identical inputs on the same binary (07 §7.2).
