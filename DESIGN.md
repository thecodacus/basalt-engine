# Basalt — Design Specification (index)

**Status:** draft for owner review · **Spec version:** 0.2 (contract-level detail; implementation code removed) · **Date:** 2026-12-12
**Source requirements:** [REQUIREMENTS.md](REQUIREMENTS.md)

The engine is named **Basalt** (decided in milestone M0; see [01-Architecture.md §1.8](Docs/design/01-Architecture.md) for the token table).

This spec describes a production-grade, simple 3D game engine in C++20/CMake for Windows, macOS and Ubuntu 24+:
- rendering on NVRHI over Vulkan;
- a standalone editor that AI agents fully control;
- Lua scripting;
- Jolt physics;
- miniaudio audio;
- one-command export of a distributable game.

It is written so that an engineer or agent can build the engine from it without guessing. Where the requirements left room, it makes a decision and gives the reason. Every such decision is collected in [19-DecisionsAndRationale.md](Docs/design/19-DecisionsAndRationale.md), and every engine term is defined in [18-Glossary.md](Docs/design/18-Glossary.md).

## Engine name

**Chosen: Basalt** (milestone M0, task M0.1; Open Question Q1). Hard volcanic rock: "solid as a rock" is the brief. Short, easy to say, no major engine with this name. The rename from the placeholder tokens was applied to the whole spec in M0. Candidates that were considered:

| Name | Namespace / macro prefix | Rationale |
|---|---|---|
| **Basalt** (chosen) | `Basalt` / `BS_` | Hard volcanic rock: "solid as a rock" is the brief. Short, easy to say, no major engine with this name. |
| **Kiln** | `Kiln` / `KN_` | Where raw material is fired into something durable. Fits an engine that turns agent-written assets into shipped games. |
| **Lodestone** | `Lode` / `LD_` | A natural magnet: the editor is the point that agents, tools and assets are drawn to. |
| **Tessera** | `Tessera` / `TS_` | A single mosaic tile: games built from small composable entities and components. |
| **Keystone** | `Keystone` / `KS_` | The stone that locks an arch: the core library holds editor, runtime and tools together. |
| **Orrery** | `Orrery` / `OR_` | A clockwork model of the heavens: deterministic, inspectable simulation, which the test strategy depends on. |

## Key decisions at a glance

| Area | Decision | Where |
|---|---|---|
| Editor model | **Standalone `BasaltEditor` executable.** Games run on `BasaltRuntime`, which never links editor code (stripping by link graph, verified by a CI symbol check). | [01](Docs/design/01-Architecture.md) |
| Configs | Debug / Release (editor + runtime), Dist (runtime only: no asserts, no editor, no RPC) | [01](Docs/design/01-Architecture.md) |
| Dependencies | FetchContent pinned to commit SHAs; single-file libs vendored; the Vulkan SDK is the only system dependency | [02](Docs/design/02-RepoAndBuild.md) |
| Serialization | JSON everywhere (scenes, prefabs, materials, `.meta`, project, RPC), versioned with migrations; binary only for cooked assets | [03](Docs/design/03-CoreSystems.md) |
| Reflection | One reflection registry drives serialization, inspector, Lua field access, RPC schemas and test coverage | [03](Docs/design/03-CoreSystems.md) |
| Assets | UUID handles, sidecar `.meta` files, derived-data cache, zstd `.pak` for export | [04](Docs/design/04-AssetSystem.md) |
| ECS | **EnTT** behind `Scene`/`Entity` wrappers; 25 components; deferred destroy; deterministic update order | [05](Docs/design/05-ECS-Scene.md) |
| Prefabs | Subtree assets with per-field override tracking and propagation; no nesting in 1.0 | [05](Docs/design/05-ECS-Scene.md) |
| Renderer | **Clustered forward+** with a depth/normal prepass; a fixed pass list (no frame graph; NVRHI tracks barriers); HLSL → SPIR-V via DXC/ShaderMake | [06](Docs/design/06-Renderer.md) |
| Materials | glTF metallic-roughness PBR, GGX + height-correlated Smith + multiscatter compensation | [06](Docs/design/06-Renderer.md) |
| IBL | HDRI → cube → **SH9 diffuse** + GGX prefiltered specular (filtered importance sampling) + DFG LUT at startup | [06](Docs/design/06-Renderer.md) |
| Shadows | **Stable CSM (4 cascades) + PCSS**; spot atlas with PCSS; point cube maps with PCF | [06](Docs/design/06-Renderer.md) |
| AO | **GTAO** (half-res, spatial denoise, bent-normal specular occlusion, multi-bounce) | [06](Docs/design/06-Renderer.md) |
| HDR | RGBA16F, threshold-free dual-filter bloom, histogram auto exposure, **ACES** default (AgX, Khronos Neutral optional), explicit sRGB encode, FXAA | [06](Docs/design/06-Renderer.md) |
| Physics | **Jolt Physics 5.x**; fixed 60 Hz; explicit push/step/pull sync; contacts queued and dispatched on the main thread | [07](Docs/design/07-Physics.md) |
| Audio | miniaudio `ma_engine` with a VFS hook; sources, listener, groups, one-shot pool; null backend for tests | [08](Docs/design/08-Audio.md) |
| Scripting | **Lua 5.4 + sol2**; one class-table script per entity; sandbox + watchdog; coroutines; hot reload preserving state; complete API with a coverage gate | [09](Docs/design/09-Scripting.md) |
| Editor | ImGui docking + ImGuizmo; every mutation is an undoable `EditorCommand`; play mode on a scene copy | [10](Docs/design/10-Editor.md) |
| Editor UI/UX | **Design tokens** for colour, type, spacing, shape and motion, applied instead of literal values; **Lucide** icon font; one pattern per concept; every action answers and nothing fails silently; this chapter takes precedence over 10-Editor.md for appearance, layout, wording and feel | [20](Docs/design/20-EditorUX.md) |
| **Agent control** | **JSON-RPC 2.0 over localhost HTTP (token auth)** served by the editor (headless capable), with three front-ends: the **`basaltctl` CLI**, **`basaltctl mcp`** (MCP stdio server), and **batch files**. 110 commands covering project, scene, entity, component, asset, prefab, script, play, input injection, screenshots, logs, tests and export. | [11](Docs/design/11-AgentControl.md) |
| Export | Validate → collect → cook → deterministic pak → platform layout (`.app` with MoltenVK on macOS) → headless smoke test | [12](Docs/design/12-Export.md) |
| Testing | **doctest**; 5 test layers; FeatureTest project; **coverage gates** for script API, components, RPC commands and goldens; lavapipe GPU tests in CI | [13](Docs/design/13-Testing.md) |
| Style | Hazel conventions (PascalCase types and functions, `m_`/`s_` prefixes, camelCase locals, tabs, Allman braces, `Ref`/`Scope`) | [14](Docs/design/14-CodeStyle.md) |

## Chapters

1. [Goals and overall architecture](Docs/design/01-Architecture.md): goals and non-goals, editor model, targets, configurations, main loop and threads, headless mode, name tokens
2. [Repository layout, CMake, dependencies, platforms](Docs/design/02-RepoAndBuild.md)
3. [Core systems](Docs/design/03-CoreSystems.md): base types, logging, asserts, memory and ownership, app/layer/event, window and input, time, file system and VFS, threading, reflection, serialization
4. [Asset system](Docs/design/04-AssetSystem.md): handles, `.meta`, asset types, managers, importers, cache, pak packing
5. [ECS and scene](Docs/design/05-ECS-Scene.md): EnTT, component list, hierarchy, scene format, prefabs, runtime create/destroy, update order
6. [Renderer](Docs/design/06-Renderer.md): device, shaders, meshes, materials, pass list, IBL, shadows, GTAO, HDR/tonemapping, editor rendering, text/UI
7. [Physics](Docs/design/07-Physics.md): Jolt, components, ECS sync, character controller, queries, scripting surface
8. [Audio](Docs/design/08-Audio.md): miniaudio engine, components, API
9. [Scripting](Docs/design/09-Scripting.md): Lua, class model, lifecycle, sandbox, hot reload, binding approach, **full API**, script tests
10. [Editor](Docs/design/10-Editor.md): structure, project format, panels, commands/undo, play mode
11. [AI-agent control](Docs/design/11-AgentControl.md): interface decision, transport, conventions, **full command set**, `basaltctl`, MCP, observation, Tetris walkthrough, safety
12. [Export and packaging](Docs/design/12-Export.md)
13. [Testing strategy and CI](Docs/design/13-Testing.md): fixtures, the normative test list (given/when/then), FeatureTest project, goldens, coverage gates, CI and nightly workflows
14. [Code style](Docs/design/14-CodeStyle.md): naming, formatting, language rules, and every `.clang-format`, `.clang-tidy`, `.editorconfig`, `.gitattributes` and `.gitignore` setting
15. [AGENTS.md and dev skills](Docs/design/15-AgentsAndSkills.md): full `AGENTS.md` text and every `SKILL.md` (process only, no code templates)
16. [Phased implementation plan](Docs/design/16-ImplementationPlan.md): M0–M17 broken into 0.5–3-day tasks, each with a deliverable, acceptance criteria and the tests that must pass
17. [Open questions and risks](Docs/design/17-OpenQuestions.md): every open question with a recommended default
18. [Glossary](Docs/design/18-Glossary.md): every engine term used in the spec, alphabetical, with links to where it is defined
19. [Decisions and rationale](Docs/design/19-DecisionsAndRationale.md): every significant decision, with the alternatives considered, the reasons, the consequences and where it is specified
20. [Editor UI and UX](Docs/design/20-EditorUX.md): how `BasaltEditor` looks, feels and behaves — design tokens, iconography, layout, interaction states, common patterns, feedback and messaging, viewport chrome, per-panel refinements, accessibility and scaling, the UI test strategy, and every change this chapter makes to 10-Editor.md

## Decisions needed from the owner

The full list with defaults is in [17-OpenQuestions.md](Docs/design/17-OpenQuestions.md). These need the owner's call:

1. **Engine name**: **Basalt** (decided in M0).
2. **macOS driver**: ship MoltenVK as the requirements say (default), while tracking KosmicKrisp, which Khronos now recommends for Apple Silicon.
3. **Skeletal animation** out of 1.0 (default: yes, out).
4. **Signing/notarisation** for exported games (default: ad-hoc only until certificates are provided).
5. **Self-hosted GPU runners** for Windows/macOS nightly tests (default: add before 1.0).
6. **Repository and licence** for the implementation phase (default: a new GitHub repo owned by the user, MIT).
