# 18 — Glossary

This chapter defines engine terms as this spec uses them, in alphabetical order. Each entry links to the chapter that specifies the term in full. When a definition here and a chapter disagree, the chapter wins, and this glossary is corrected in the same PR.

| Term | Definition |
|---|---|
| **AABB** | Axis-aligned bounding box (min and max corners). Meshes store one local AABB per submesh. Culling uses the world AABB computed from it ([06-Renderer.md §6.4](06-Renderer.md)). |
| **Action (input action)** | A named, project-defined input, such as `Jump`, bound to keys, mouse buttons, gamepad buttons or gamepad axes with a threshold. Scripts and tests query actions rather than raw keys ([03-CoreSystems.md §3.6](03-CoreSystems.md)). |
| **Active / inactive entity** | An entity is active when it and all its ancestors lack `InactiveTag`. Inactive entities get no script, physics or render processing ([05-ECS-Scene.md §5.7](05-ECS-Scene.md)). |
| **Agent** | An AI program (for example a coding assistant) that controls the editor through the RPC API, `basaltctl` or MCP ([11-AgentControl.md](11-AgentControl.md)). |
| **Agent Activity panel** | The editor panel that lists every RPC request, its duration and its result, and has a "Pause agent" toggle ([10-Editor.md §10.3](10-Editor.md)). |
| **AgentGuide** | `Docs/AgentGuide.md`: the hand-written and generated guide for agents that build games ([15-AgentsAndSkills.md §15.4](15-AgentsAndSkills.md)). |
| **Application** | The class that owns the window, graphics device, layer stack, asset manager, audio engine, thread pool and main-thread queue, and runs the main loop ([03-CoreSystems.md §3.5](03-CoreSystems.md)). |
| **Asset** | Any engine resource with an `AssetHandle`: texture, environment map, mesh, material, audio clip, font, script, prefab or scene ([04-AssetSystem.md](04-AssetSystem.md)). |
| **AssetHandle** | The 64-bit UUID that identifies an asset for its whole life, across renames and moves. 0 means null. |
| **Asset manager** | The object that resolves handles to loaded assets. `EditorAssetManager` imports from source files; `RuntimeAssetManager` loads cooked blobs from paks ([04-AssetSystem.md §4.3](04-AssetSystem.md)). |
| **`assets://`, `engine://`, `user://`, `cache://`** | Virtual file system mount points: project assets (or the game pak), engine resources (or `Basalt.pak`), per-user writable data, and the editor's derived-data cache ([03-CoreSystems.md §3.8](03-CoreSystems.md)). |
| **Atomic batch** | A `batch` with `Atomic: true` (the default): all steps run as one undo step, and any failure rolls back the earlier steps ([11-AgentControl.md §11.4.22](11-AgentControl.md)). |
| **Auto exposure** | Exposure computed each frame from a GPU luminance histogram and adapted over time ([06-Renderer.md §6.10](06-Renderer.md)). |
| **Batch file / batch mode** | A JSON file of RPC requests run with `BasaltEditor --run-batch`. More generally, any editor run that does one job and exits (`--run-tests`, `--run-batch`, `--export`) ([10-Editor.md §10.1.4](10-Editor.md)). |
| **Batch (RPC)** | The `batch` command: several RPC requests executed in order. It is atomic by default (`Atomic: true`), and later requests can use earlier results through `$ref` ([11-AgentControl.md §11.4.22](11-AgentControl.md)). |
| **Bent normal** | The average unoccluded direction around a surface point. GTAO produces it, and it drives specular occlusion ([06-Renderer.md §6.9](06-Renderer.md)). |
| **Binding set / binding layout** | NVRHI objects that describe and bind shader resources. Set 0 is per view, set 1 per material ([06-Renderer.md §6.3](06-Renderer.md)). |
| **Blocker search** | The first PCSS step: average the depth of the occluders near the receiver to estimate penumbra width ([06-Renderer.md §6.8](06-Renderer.md)). |
| **Bloom** | A post-process that spreads bright light. Here it is the threshold-free dual-filter variant ([06-Renderer.md §6.10](06-Renderer.md)). |
| **BRDF / DFG LUT** | A 2D lookup table of the split-sum specular terms, indexed by N·V and roughness. It is generated at startup ([06-Renderer.md §6.7.6](06-Renderer.md)). |
| **Build scenes** | The project's list of scenes included in an export. The startup scene must be one of them ([10-Editor.md §10.2](10-Editor.md), [12-Export.md](12-Export.md)). |
| **Built-in asset** | An engine-provided asset (primitive meshes, default materials and textures, default font, default sky) with a fixed reserved handle and an `engine://` path. Most are generated in code ([04-AssetSystem.md §4.9](04-AssetSystem.md)). |
| **Busy rule** | A condition under which the dispatcher answers `Busy` (−32009) instead of running a request: mutating, `play.*` and `input.*` commands while a `test.run` job runs, and asset-writing commands while an `export.build` job runs ([11-AgentControl.md §11.2.4](11-AgentControl.md)) |
| **Callback (script)** | A lifecycle function the engine calls on a script instance: `OnCreate`, `OnUpdate`, `OnCollisionEnter` and the rest ([09-Scripting.md §9.3](09-Scripting.md)). |
| **Cascade / CSM** | Cascaded shadow maps: the directional light's shadow split into up to 4 depth ranges, each with its own shadow map ([06-Renderer.md §6.8](06-Renderer.md)). |
| **Character controller** | A kinematic capsule that walks, steps and slides, backed by Jolt `CharacterVirtual` ([07-Physics.md §7.5](07-Physics.md)). |
| **Clustered forward (Forward+)** | Forward shading in which lights are pre-assigned to a 3D grid of view-space clusters, so each pixel evaluates only nearby lights ([06-Renderer.md §6.6](06-Renderer.md)). |
| **Command (editor)** | See **EditorCommand**. |
| **CommandRegistry** | The editor registry of RPC commands. It drives dispatch, schema validation, `basaltctl` subcommands, MCP tools, generated docs and the RPC coverage gate. |
| **Command (RPC)** | A JSON-RPC method such as `entity.create`, registered in `CommandRegistry` with its params and result schemas ([11-AgentControl.md](11-AgentControl.md)). |
| **Component** | A plain C++ struct attached to an entity, reflected through `ComponentRegistry`. Its script and RPC name is the struct name without the `Component` suffix ([05-ECS-Scene.md §5.2](05-ECS-Scene.md)). |
| **Component proxy** | The Lua userdata returned for a component. It holds the entity and component type, and looks the component up on every access, so it never dangles ([09-Scripting.md §9.5](09-Scripting.md)). |
| **ComponentRegistry / ComponentDescriptor** | The reflection registry of component types. Each descriptor has the component's name, fields and type-erased operations ([03-CoreSystems.md §3.10](03-CoreSystems.md)). |
| **Contact event** | A collision or trigger enter/exit, queued from Jolt worker threads and dispatched to scripts on the main thread after a physics step. Events are sorted after draining ([07-Physics.md §7.4](07-Physics.md)). |
| **Context (Edit / Play)** | The scene an RPC command targets: the edit scene, or the running play-mode copy ([11-AgentControl.md §11.3](11-AgentControl.md)). |
| **Continuation** | The pending part of a frame-spanning RPC command. Continuations are evaluated in insertion order in `UpdateContinuations()` after each scene update, and the response is sent when one completes ([11-AgentControl.md §11.2.4](11-AgentControl.md)) |
| **Cooked asset / runtime blob** | The binary runtime form of an asset, stored in the derived-data cache and written into a pak. There is exactly one runtime form per asset type ([04-AssetSystem.md §4.6](04-AssetSystem.md)). |
| **Coverage gate** | A test step that fails the build when any script-API entry, component field, RPC command or render mode is never exercised ([13-Testing.md §13.6](13-Testing.md)). |
| **CreationIndex** | A per-scene, monotonically increasing number assigned to each entity at creation. It defines the deterministic iteration order ([05-ECS-Scene.md §5.8](05-ECS-Scene.md)). |
| **Debug view** | A renderer visualisation mode (normals, AO, shadow cascades, overdraw, wireframe) selectable in the viewport and over RPC ([06-Renderer.md](06-Renderer.md)). |
| **Deferred destroy** | At runtime, `DestroyEntity` makes the entity invalid at once but removes it at the end-of-frame **destroy flush** ([05-ECS-Scene.md §5.7](05-ECS-Scene.md)). |
| **Derived data / derived-data cache (DDC)** | Processed asset data (mips, prefiltered cubemaps, optimised meshes) cached in `Cache/DerivedData/`, keyed by a content hash. It is regenerable and git-ignored ([04-AssetSystem.md §4.5](04-AssetSystem.md)). |
| **Destroy flush** | The end-of-frame step that runs `OnDestroy`, removes physics bodies and sounds, and destroys entities queued for destruction ([05-ECS-Scene.md §5.7](05-ECS-Scene.md)). |
| **Deterministic mode** | A play mode in which every frame's `DeltaTime` equals `FixedDeltaTime` and random seeds are fixed, so N frames simulate identically on each run ([03-CoreSystems.md §3.7](03-CoreSystems.md)). |
| **Dist** | The distribution build configuration. Runtime only: optimised, LTO, no asserts, no editor, no RPC ([01-Architecture.md §1.5](01-Architecture.md)). |
| **Dual-era MCP server** | `basaltctl mcp`, which accepts the current MCP protocol revision and the older handshake revisions listed in [11-AgentControl.md §11.5.6](11-AgentControl.md). |
| **Dual-filter bloom** | Bloom built from a 13-tap downsample chain and a tent-filter upsample chain (Jimenez 2014). |
| **EditorCommand** | An undoable editor operation with `Execute`/`Undo`. Every mutation from the UI or RPC goes through one ([10-Editor.md §10.4](10-Editor.md)). |
| **EditorContext** | The single editor state object: project, scenes, selection, undo stack, camera and registries. |
| **Edit scene** | The scene being authored in the editor. Play mode runs on a copy of it. |
| **`basaltctl`** | The stand-alone agent CLI. It calls the editor's RPC API and also runs as an MCP server (`basaltctl mcp`) ([11-AgentControl.md §11.5](11-AgentControl.md)). |
| **`Basalt.pak`** | The pak holding engine resources and shader binaries, shipped with every exported game. |
| **Entity** | An object in a scene: an EnTT handle plus a `Scene*`, identified persistently by a UUID. |
| **EntityRef** | A reflected field type that stores an entity's UUID. It is remapped when subtrees are duplicated or instantiated ([03-CoreSystems.md §3.10](03-CoreSystems.md)). |
| **EnTT** | The header-only ECS library behind `Scene`/`Entity` ([05-ECS-Scene.md §5.1](05-ECS-Scene.md)). |
| **Environment map** | An asset made from an HDRI: radiance cubemap, prefiltered specular cubemap and SH9 diffuse coefficients ([06-Renderer.md §6.7](06-Renderer.md)). |
| **Error asset / placeholder** | A type-appropriate fallback asset (the full list is in [04-AssetSystem.md §4.8](04-AssetSystem.md)) returned for missing or still-importing assets, so nothing crashes ([04-AssetSystem.md §4.8](04-AssetSystem.md)). |
| **Event (engine)** | A window or input event dispatched through the layer stack ([03-CoreSystems.md §3.5](03-CoreSystems.md)). Not to be confused with **RPC events** (`events.poll`). |
| **Export** | Producing a distributable game: validate → collect → cook → pak → platform layout → smoke test ([12-Export.md](12-Export.md)). |
| **Faulted instance** | A script instance that raised an error. It receives no more callbacks until a hot reload or the next play session ([09-Scripting.md §9.3](09-Scripting.md)). |
| **FeatureTest project** | `Tests/Projects/FeatureTest`: a project whose scene uses every component and whose Lua tests call the whole scripting API ([13-Testing.md §13.4](13-Testing.md)). |
| **Field / FieldDescriptor / FieldFlags** | A reflected component member, with its type, flags (`Serialize`, `EditorVisible`, `ScriptReadable`, `ScriptWritable`, `ReadOnly`, `RuntimeOnly`) and metadata ([03-CoreSystems.md §3.10](03-CoreSystems.md)). |
| **Filtered importance sampling** | Prefiltering that reads each importance sample from a source mip chosen by the sample's PDF, which removes noise with few samples ([06-Renderer.md §6.7](06-Renderer.md)). |
| **Fixed step / FixedDeltaTime** | The constant timestep (default 1/60 s) used for physics and `OnFixedUpdate` ([05-ECS-Scene.md §5.8](05-ECS-Scene.md)). |
| **Forced IDs** | The pre-order list of UUIDs optionally passed to `Scene::DuplicateEntity` and `Scene::InstantiatePrefab`, so that redo recreates the subtree with the same IDs ([05-ECS-Scene.md §5.1](05-ECS-Scene.md)). |
| **Frame allocator** | A per-frame `LinearAllocator` for transient data, reset at the start of each frame ([03-CoreSystems.md §3.4](03-CoreSystems.md)). |
| **Frame in flight** | A frame the CPU has submitted while the GPU may still be working on it. The engine uses 2. |
| **Frame-in-flight slot** | The index (0 or 1) of the per-frame resource set in use for the current frame: command list, upload buffers and frame allocator ([03-CoreSystems.md §3.4](03-CoreSystems.md), [06-Renderer.md §6.2](06-Renderer.md)). |
| **Frame-local id** | A 16-bit id given to each distinct material or mesh the first time it appears in a frame, used in the draw sort key. The maps are cleared every frame ([06-Renderer.md §6.4.6](06-Renderer.md)). |
| **FrameResources** | The screen-size render targets of a `SceneRenderer` (depth, normals, scene colour, output, optional entity ID), created for a given internal size, output size and quality, and recreated when any of them changes. There is no transient aliasing ([06-Renderer.md §6.14.2](06-Renderer.md)). |
| **Frame-spanning command** | An RPC command whose response is sent only after one or more frames, for example `play.runFrames`. It returns a continuation instead of a result ([11-AgentControl.md §11.2.4](11-AgentControl.md)) |
| **`game.json`** | The exported game's manifest: name, version, startup scene, window and input settings ([12-Export.md §12.4](12-Export.md)). |
| **Game table** | A Lua table that persists across `Scene.Load` calls within one session ([09-Scripting.md §9.3](09-Scripting.md)). |
| **Golden image** | A reference PNG that a render test must match within the thresholds of [13-Testing.md §13.5](13-Testing.md). |
| **GTAO** | Ground-Truth Ambient Occlusion (Jimenez et al. 2016), the screen-space AO technique used ([06-Renderer.md §6.9](06-Renderer.md)). |
| **HDRI** | A high-dynamic-range equirectangular image (`.hdr` or `.exr`), for example from Poly Haven. It is imported as an environment map. |
| **Headless** | Running with no window: rendering goes to an offscreen target, and input comes only from injection ([01-Architecture.md §1.7](01-Architecture.md)). |
| **Hot reload** | Reloading a changed asset or script while the editor runs. Assets are swapped in place; script classes are patched in place, and instances keep their state ([04-AssetSystem.md §4.7](04-AssetSystem.md), [09-Scripting.md §9.4](09-Scripting.md)). |
| **IBL** | Image-based lighting: ambient diffuse and specular light from an environment map ([06-Renderer.md §6.7](06-Renderer.md)). |
| **IGN (interleaved gradient noise)** | A per-pixel noise function (Jimenez 2014) used to rotate sample patterns and dither cascade transitions ([06-Renderer.md §6.8.4](06-Renderer.md)). |
| **Implicit static body** | The static physics body created for an entity that has collider components but no `RigidBody` ([07-Physics.md §7.3](07-Physics.md)). |
| **Import / importer** | Converting a source file into engine data. Importers are editor-only, pure CPU and versioned ([04-AssetSystem.md §4.4](04-AssetSystem.md)). |
| **Injection (input)** | Feeding synthetic input events through `Input::Inject`. It is used by RPC `input.*` and the Lua `Test` module, and it behaves exactly like real input. |
| **Instance root** | The top entity of an instantiated prefab subtree. Its `Transform` is always treated as overridden ([05-ECS-Scene.md §5.6](05-ECS-Scene.md)). |
| **Instancing (automatic)** | Merging consecutive draws of the same mesh, submesh and material into one instanced draw ([06-Renderer.md §6.4](06-Renderer.md)). |
| **Job (RPC)** | A long-running RPC operation that returns a `JobID` and is tracked with `job.status`, `job.wait` and `job.cancel` ([11-AgentControl.md §11.6](11-AgentControl.md)). |
| **Jolt** | Jolt Physics, the physics library ([07-Physics.md](07-Physics.md)). |
| **KosmicKrisp** | A Mesa Vulkan-on-Metal driver that Khronos recommends for Apple Silicon. It is tested nightly as a MoltenVK alternative ([17-OpenQuestions.md](17-OpenQuestions.md) Q2). |
| **Lavapipe** | Mesa's CPU implementation of Vulkan. CI runs GPU tests and goldens on it. |
| **Layer / LayerStack** | Application modules (`EditorLayer`, `RuntimeLayer`) that receive update, ImGui and event callbacks in stack order ([03-CoreSystems.md §3.5](03-CoreSystems.md)). |
| **Layer (physics)** | One of up to 16 named collision layers, with a project-wide collision matrix ([07-Physics.md §7.2](07-Physics.md)). |
| **Load test (export)** | The headless one-frame load of each build scene during `export.validate` ([12-Export.md](12-Export.md)). |
| **Logical pixel** | The unit of screen-space UI positions and sizes: framebuffer pixels divided by the window content scale (1 when headless) ([06-Renderer.md §6.13](06-Renderer.md)). |
| **`lua.eval`** | An RPC command that runs a Lua chunk in the session VM or a scratch VM and returns the result as JSON ([09-Scripting.md §9.7](09-Scripting.md)). |
| **LuaLS stubs** | Generated Lua Language Server type annotations for the scripting API, for completion and static checks ([09-Scripting.md §9.7](09-Scripting.md)). |
| **Main thread** | The thread that runs the main loop. It alone touches the ECS, Lua, ImGui and NVRHI command lists ([01-Architecture.md §1.6](01-Architecture.md)). |
| **Managed coroutine** | A Lua coroutine started with `self:StartCoroutine`. The engine resumes it per its wait condition and stops it when the entity is destroyed ([09-Scripting.md §9.6](09-Scripting.md)). |
| **Material / MaterialInstance** | A PBR parameter set (an asset). A `MaterialInstance` is a runtime-only, per-entity clone that scripts can modify ([06-Renderer.md §6.5](06-Renderer.md)). |
| **MCP** | Model Context Protocol. `basaltctl mcp` exposes every RPC command as an MCP tool over stdio ([11-AgentControl.md §11.5](11-AgentControl.md)). |
| **`.meta` file** | The sidecar JSON next to every source asset: handle, type, importer version, settings and sub-asset handles ([04-AssetSystem.md §4.1](04-AssetSystem.md)). |
| **Migration** | A function that upgrades a JSON file from format version N to N+1 ([03-CoreSystems.md §3.11](03-CoreSystems.md)). |
| **Mirrored item** | A draw item whose world matrix has a negative determinant. It uses a pipeline variant with the front-face winding inverted and never shares a batch with unmirrored items ([06-Renderer.md §6.4.6](06-Renderer.md)). |
| **MoltenVK** | The Vulkan-on-Metal translation layer shipped for macOS in 1.0. |
| **Mount** | A VFS binding from a mount-point scheme (`assets://` and the others) to a directory or a pak ([03-CoreSystems.md §3.8](03-CoreSystems.md)). |
| **Multiscatter compensation** | A specular energy correction that accounts for light scattering several times between microfacets, using the DFG LUT ([06-Renderer.md §6.5](06-Renderer.md)). |
| **Null GPU (`--null-gpu`)** | Headless mode with no graphics device at all; the renderer is a no-op. Used for pure logic tests. |
| **NVRHI** | NVIDIA's rendering hardware interface library, used directly over Vulkan. |
| **Observation loop** | The agent routine of logs → screenshot → scene query after each change ([11-AgentControl.md §11.7](11-AgentControl.md)). |
| **One-shot** | A fire-and-forget sound played from a pool of 64 voices ([08-Audio.md §8.5](08-Audio.md)). |
| **Overlay** | The screen-space UI drawn after tonemapping: text, rects and images ([06-Renderer.md §6.13](06-Renderer.md)). |
| **Override / override path** | A prefab instance field that differs from the prefab, recorded as a path like `"Mesh.Materials"` in `PrefabComponent.Overrides` ([05-ECS-Scene.md §5.6](05-ECS-Scene.md)). |
| **Pair refcount** | The per-body-pair count of active sub-shape contacts. A collision Exit fires only when it returns to 0 ([07-Physics.md §7.4](07-Physics.md)). |
| **Pak** | The engine's archive format: zstd-compressed entries, a table of contents, and checksums ([04-AssetSystem.md §4.6](04-AssetSystem.md)). |
| **Pass hook** | An extension point where the editor inserts its own render passes (entity ID, outline, grid) without the engine knowing about the editor ([06-Renderer.md §6.6.10](06-Renderer.md)). |
| **Pass / pass list** | One render stage, such as the prepass or the GTAO pass. The pass list is their fixed order per frame, listed in full in [06-Renderer.md §6.6.1](06-Renderer.md) ([06-Renderer.md §6.6](06-Renderer.md)). |
| **Patch (JSON)** | A partial JSON object applied to a component, settings document or asset. It is validated as a whole first, then applied with range clamping ([03-CoreSystems.md §3.10](03-CoreSystems.md)). `project.setSettings` uses JSON Merge Patch (RFC 7386) semantics |
| **PCF** | Percentage-closer filtering: averaging several shadow-map depth comparisons. |
| **PCSS** | Percentage-closer soft shadows: blocker search + penumbra estimate + PCF with a variable radius ([06-Renderer.md §6.8](06-Renderer.md)). |
| **Picking** | Selecting an entity by reading the editor's entity-ID buffer under the cursor ([06-Renderer.md §6.12](06-Renderer.md)). |
| **Play mode / play session** | Running the game inside the editor on a copy of the edit scene. A **session** lasts from play start to stop; the Lua VM lives for the whole session and survives `Scene.Load` ([10-Editor.md §10.5](10-Editor.md), [09-Scripting.md §9.3](09-Scripting.md)). |
| **Prefab** | An asset holding an entity subtree, instantiated with fresh UUIDs ([05-ECS-Scene.md §5.6](05-ECS-Scene.md)). |
| **Prefab-local UUID** | The UUID an entity has inside the prefab file, stored on instances as `PrefabComponent.SourceEntity` to match instance entities to prefab entities. |
| **Prefilter (specular)** | Convolving the environment with the GGX lobe for a range of roughness values, stored in cubemap mips. |
| **Prepass** | The depth/normal pass before lighting. It feeds GTAO and lets the forward opaque pass test depth with `GreaterOrEqual` and no depth write ([06-Renderer.md §6.6.3](06-Renderer.md), [06-Renderer.md §6.6.5](06-Renderer.md)). |
| **Project** | A game on disk: a `.bsproj` file plus `Assets/`, `Tests/` and generated folders ([10-Editor.md §10.2](10-Editor.md)). |
| **Properties (script)** | Typed, inspector-editable fields declared by a script class. Per-entity overrides are stored in `ScriptComponent.Properties` ([09-Scripting.md §9.2](09-Scripting.md)). |
| **Quality preset** | Low, Medium, High or Ultra: bundles of shadow, GTAO and filtering settings ([06-Renderer.md §6.10](06-Renderer.md)). |
| **Raw-file entry** | A pak entry (`AssetType = None`) holding a file read through the VFS by path rather than deserialized as an asset ([04-AssetSystem.md §4.6](04-AssetSystem.md)). |
| **Recoverable autosave** | An autosave from another (crashed) session that is newer than its scene file. It is offered for recovery and never deleted automatically ([10-Editor.md §10.6](10-Editor.md)). |
| **`$ref`** | A placeholder in a `batch` request (`{"$ref": "<index>.<path>"}`) replaced by a value from an earlier step's result ([11-AgentControl.md §11.4.22](11-AgentControl.md)). |
| **Reflection** | The engine's field-description system for components and assets. It is the single source of truth for serialization, the inspector, Lua, RPC and the coverage tests ([03-CoreSystems.md §3.10](03-CoreSystems.md)). |
| **RenderScene** | The plain-data snapshot of what to render, extracted from the ECS each frame. It is the renderer's only input ([06-Renderer.md §6.4](06-Renderer.md)). |
| **Result\<T\>** | The return type for fallible operations: a value or an `Error { Code, Message }` ([03-CoreSystems.md §3.1](03-CoreSystems.md)). |
| **Reversed-Z** | A depth convention where the near plane maps to 1 and the far plane to 0, for better precision. Depth is cleared to 0, and "closer" means a larger value ([06-Renderer.md §6.1.1](06-Renderer.md)). |
| **Ring buffer (log)** | The in-memory store of the last 10,000 log records, read by the console, `log.poll` and tests ([03-CoreSystems.md §3.2](03-CoreSystems.md)). |
| **RPC** | The editor's JSON-RPC 2.0 API over localhost HTTP with a bearer token ([11-AgentControl.md](11-AgentControl.md)). |
| **RpcInfo file** | The connection info JSON (`Format: "RpcInfo"`) with port, token, pid and versions, written to `<Project>/.basalt/rpc.json` ([11-AgentControl.md §11.2.2](11-AgentControl.md)). |
| **Runtime (BasaltRuntime)** | The executable that runs exported games. It never links editor code. |
| **RuntimeSession** | The object that owns a running game: the running scene, the `ScriptEngine` (Lua VM), scene-load handling and the start/stop sequence. It is used by both play-in-editor and `BasaltRuntime` ([05-ECS-Scene.md §5.1](05-ECS-Scene.md), [09-Scripting.md §9.3](09-Scripting.md)). |
| **Runtime template** | The prebuilt `BasaltRuntime` binary (Release or Dist) staged under `build/Runtimes/<Platform>/`, which the exporter copies into a game package ([02-RepoAndBuild.md §2.2](02-RepoAndBuild.md), [12-Export.md §12.1](12-Export.md)). |
| **Sandbox** | The restricted Lua environment: no `io`, `os` (beyond clock, time and date), `debug` or native modules ([09-Scripting.md §9.3](09-Scripting.md)). |
| **Save point** | The undo-stack index at the last save. The scene is clean when the current index equals it ([10-Editor.md §10.4](10-Editor.md)). |
| **Scene** | A set of entities with settings, saved as a `.scene` JSON file ([05-ECS-Scene.md](05-ECS-Scene.md)). |
| **ScriptApiRegistry** | The registry of every bound Lua function, method, property and callback. It drives docs, LuaLS stubs and the API coverage gate ([09-Scripting.md §9.5](09-Scripting.md)). |
| **ScriptCallScope** | An RAII guard that sets the watchdog deadline for one C++→Lua call ([09-Scripting.md §9.3](09-Scripting.md)). |
| **Script class / script instance** | A script file returns a class table. Each entity with a `ScriptComponent` gets an instance table whose `__index` is the class ([09-Scripting.md §9.2](09-Scripting.md)). |
| **Session lock** | `.basalt/session.lock`: it prevents two editors from opening the same project and detects crashed sessions ([10-Editor.md §10.6](10-Editor.md)). |
| **Settings document** | The `.bsproj` without `Format`, `Version`, `Name` and `EngineVersion`, with every default filled in. `project.getSettings` returns it and `project.setSettings` applies a JSON Merge Patch (RFC 7386) to it, validated whole before anything is applied ([11-AgentControl.md §11.4.3](11-AgentControl.md), [10-Editor.md §10.2.2](10-Editor.md)) |
| **SH9 (SH L2)** | Nine spherical-harmonic coefficients per colour channel, representing diffuse irradiance ([06-Renderer.md §6.7](06-Renderer.md)). |
| **ShadowTap** | The HLSL helper that performs one bilinear shadow-map comparison and returns the *lit* fraction. It inverts NVRHI's fixed `LESS` comparison so that reversed-Z works ([06-Renderer.md §6.3.6](06-Renderer.md), [06-Renderer.md §6.8.4](06-Renderer.md)). |
| **Skill** | A task-specific instruction file for coding agents, in `.claude/skills/<name>/SKILL.md` ([15-AgentsAndSkills.md](15-AgentsAndSkills.md)). |
| **Smoke test** | Running an exported game headless for 300 deterministic frames and requiring no errors ([12-Export.md §12.6](12-Export.md)). |
| **Source asset** | An original file in `Assets/` (glTF, PNG, HDR, WAV, Lua, scene) from which engine data is imported. |
| **Split-sum** | Karis's approximation that factors the specular IBL integral into a prefiltered environment term and a BRDF (DFG) term. |
| **Stabilisation (CSM)** | Fitting each cascade to a bounding sphere and snapping to whole texels so shadows don't shimmer when the camera moves ([06-Renderer.md §6.8](06-Renderer.md)). |
| **Staging directory** | The temporary export output folder. It is renamed to the final location only on success ([12-Export.md](12-Export.md)). |
| **Strict globals** | The Lua session raises an error when code reads or writes an undeclared global, so typos fail loudly ([09-Scripting.md §9.3](09-Scripting.md)). |
| **Sub-asset / sub-asset key** | An asset produced from another source file (for example a mesh from a glTF), identified in the parent's `.meta` by a key `"<Type>:<Name>"` ([04-AssetSystem.md §4.1](04-AssetSystem.md)). |
| **Submesh** | A range of a mesh's index buffer with one material, corresponding to one glTF primitive. |
| **Tag** | A single grouping string on an entity (`TagComponent`), used for queries. |
| **Teleport queue** | Dynamic or static bodies whose transforms were written outside physics, moved to the new pose (teleported) at the next fixed step ([07-Physics.md §7.4](07-Physics.md)). |
| **TestEnvironment / GpuTestContext / HeadlessEditorFixture** | The C++ test fixtures ([13-Testing.md §13.2](13-Testing.md)). |
| **Test (Lua) / `*.test.lua`** | A project test file run in a deterministic play session by the test runner ([09-Scripting.md §9.8](09-Scripting.md)). |
| **Tonemapper** | The function mapping HDR radiance to display range: ACES (default), AgX, Khronos PBR Neutral or Linear ([06-Renderer.md §6.10](06-Renderer.md)). |
| **Trigger** | A physics body with `IsTrigger = true` (a Jolt sensor). It reports overlaps but has no collision response. |
| **UndoIndex** | The monotonically increasing index of an undo-stack entry. Mutating RPC commands return it, and indices are never reset, not even when the stack is cleared ([10-Editor.md §10.4.1](10-Editor.md)) |
| **Undo stack** | The editor's history of `EditorCommand`s, limited to 500 entries ([10-Editor.md §10.4](10-Editor.md)). |
| **Unexpected error** | An `Error`/`Critical` log record not matched by any pattern pushed with `Log::PushExpectedError`. Tests fail on any unexpected error ([03-CoreSystems.md §3.2](03-CoreSystems.md), [13-Testing.md §13.2](13-Testing.md)). |
| **UploadContext** | A CPU-side batch of texture, mesh and environment-map data built on any thread and submitted to the graphics device, which creates and fills the GPU resources on the main thread. Workers never call NVRHI ([06-Renderer.md §6.2.11](06-Renderer.md)). |
| **UUID** | A random 64-bit identifier, serialized as 16 lowercase hex characters ([03-CoreSystems.md §3.1](03-CoreSystems.md)). |
| **Validation (Vulkan)** | The Vulkan validation layers. Any validation error is logged under tag `Vulkan` and fails tests. |
| **VFS** | The virtual file system that maps mount points to directories or paks ([03-CoreSystems.md §3.8](03-CoreSystems.md)). |
| **Virtual path** | A path of the form `<scheme>://<relative/path>`, forward slashes only, resolved by the VFS. It can't escape its mount ([03-CoreSystems.md §3.8](03-CoreSystems.md)). |
| **Vogel disk** | A sample pattern on a disk using the golden angle, rotated per pixel by interleaved gradient noise. It is used for PCSS and spot-shadow sampling ([06-Renderer.md §6.8.4](06-Renderer.md)). |
| **Voice stealing** | When all 64 one-shot voices are busy, the oldest one-shot is stopped and reused ([08-Audio.md §8.5](08-Audio.md)). |
| **Watchdog** | The Lua instruction-count hook that aborts a callback exceeding its wall-clock budget ([09-Scripting.md §9.3](09-Scripting.md)). |
| **World transform** | An entity's transform relative to the world: parent world × local TRS. It is recomputed every frame by `TransformSystem` ([05-ECS-Scene.md §5.3](05-ECS-Scene.md)). |
