# 17 — Open Questions and Risks

Every item has a **recommended default**, and the rest of the spec and the plan ([16-ImplementationPlan.md](16-ImplementationPlan.md)) assume that default. Nothing here is "to be decided": if nobody answers, the default stands.

- Items marked **(user's call)** need a decision from the project owner before the milestone listed under *Decide by*.
- The other items are engineering defaults that stand unless someone objects. They are recorded here so the alternative is visible.

**Changing a default:**
1. Update this table.
2. Update the chapters listed under *Affects*.
3. Add or update the entry in [19-DecisionsAndRationale.md](19-DecisionsAndRationale.md).

Do all three in one PR.

## 17.1 Open questions

### Q1 — Engine name **(user's call)** — **decided: Basalt (M0)**
- **Decision:** **Basalt**, confirmed by the owner at the start of implementation. The rename was applied in M0, task M0.1. The candidates are in [DESIGN.md](../../DESIGN.md#engine-name).
- **Decide by:** M0, task M0.1 (done).
- **Affects:** every token in [01-Architecture.md §1.8](01-Architecture.md).
- **Alternative's cost:** none. Any candidate works with the same mechanical rename.

### Q2 — macOS Vulkan driver **(user's call)**
Khronos has deprecated MoltenVK and recommends KosmicKrisp on Apple Silicon. The requirement says MoltenVK.
- **Default:** ship **MoltenVK** in 1.0, as required, and keep the engine ICD-agnostic (it uses only the Vulkan loader). Nightly GPU tests also run on KosmicKrisp. Switch the bundled driver to KosmicKrisp once it passes the full GPU suite for 2 consecutive weeks.
- **Decide by:** M15.
- **Affects:** [02-RepoAndBuild.md §2.4](02-RepoAndBuild.md), [12-Export.md §12.3](12-Export.md), [13-Testing.md §13.8.4](13-Testing.md).

### Q3 — Scripting language
- **Default:** **Lua 5.4 + sol2** (justified in [09-Scripting.md §9.1](09-Scripting.md)).
- **Decide by:** M11.
- **Affects:** [09-Scripting.md](09-Scripting.md).

### Q4 — Skeletal animation and glTF animations **(user's call)**
These are not in the requirements.
- **Default:** out of 1.0; the glTF importer ignores skins and animations with a warning. Plan for 1.1: skinning plus an animation clip player.
- **Decide by:** M4.
- **Affects:** [04-AssetSystem.md §4.4](04-AssetSystem.md), [01-Architecture.md §1.2](01-Architecture.md).

### Q5 — Nested prefabs
- **Default:** not in 1.0. Instances are unpacked, with a warning, when a prefab is created. Revisit in 1.1 with per-instance override paths.
- **Decide by:** M14.
- **Affects:** [05-ECS-Scene.md §5.6](05-ECS-Scene.md).

### Q6 — Cross-platform export
For example, exporting a Windows build from macOS.
- **Default:** host-only in 1.0. Each OS's editor bundles its own Dist runtime, and CI produces all three.
- **Decide by:** M15.
- **Affects:** [12-Export.md](12-Export.md).

### Q7 — Code signing and notarisation **(user's call: needs certificates)**
macOS Developer ID and Windows Authenticode.
- **Default:** ad-hoc signing in 1.0. The exporter has a signing hook (`Settings.Export.SigningCommand` in the `.bsproj`, [10-Editor.md §10.2.2](10-Editor.md), [12-Export.md §12.2](12-Export.md)) that runs when the user configures credentials.
- **Decide by:** M15.
- **Affects:** [12-Export.md §12.3](12-Export.md).

### Q8 — Intel Macs and Windows on ARM
- **Default:** not supported in 1.0, because there is no CI for them.
- **Decide by:** M16.
- **Affects:** [02-RepoAndBuild.md §2.4](02-RepoAndBuild.md).

### Q9 — Anti-aliasing beyond FXAA (TAA or MSAA)
- **Default:** FXAA only in 1.0; GTAO uses a spatial denoiser. TAA in 1.1; it would also let GTAO use temporal accumulation.
- **Decide by:** M8.
- **Affects:** [06-Renderer.md §6.10](06-Renderer.md).

### Q10 — Physics render interpolation for high-refresh displays
- **Default:** off in 1.0, with a 60 Hz fixed step. Add interpolated transforms in 1.1 if users on 120 Hz+ displays report judder.
- **Decide by:** M12.
- **Affects:** [07-Physics.md §7.4](07-Physics.md).

### Q11 — Texture compression (BC7/ASTC)
- **Default:** uncompressed RGBA8 in 1.0. BC7 at cook time in 1.1; it is a memory-only optimisation, and the format is supported on all targets.
- **Decide by:** M15.
- **Affects:** [04-AssetSystem.md §4.2](04-AssetSystem.md).

### Q12 — Interactive in-game UI (buttons, layout)
- **Default:** 1.0 offers text, rect and image drawing only; games build simple menus from those. A retained UI is a 1.1 candidate.
- **Decide by:** M14.
- **Affects:** [06-Renderer.md §6.13](06-Renderer.md), [09-Scripting.md §9.6](09-Scripting.md).

### Q13 — Hazel style-guide verification — **resolved in M0 (no changes)**
The official page was unreachable while this spec was written, and the M0.2 re-check (2026-12-12)
tried it again: it still times out. The re-check was done against Hazel's current `master`
(`1feb705`); every rule matched 14-CodeStyle.md and nothing was adopted. See the source note in
[14-CodeStyle.md](14-CodeStyle.md).
- **Decision:** keep [14-CodeStyle.md](14-CodeStyle.md) as the style contract, verified against Hazel's source rather than the docs page.
- **Decide by:** M0 (done).
- **Affects:** [14-CodeStyle.md](14-CodeStyle.md).

### Q14 — GPU CI for Windows and macOS **(user's call: hardware and cost)**
GitHub-hosted runners lack reliable GPUs.
- **Default:** lavapipe on Linux gates merges. Before 1.0, add self-hosted Windows (NVIDIA or AMD) and Apple Silicon runners for the nightly real-GPU run.
- **Decide by:** M16.
- **Affects:** [13-Testing.md §13.8.4](13-Testing.md).

### Q15 — Repository hosting, licence and CI image registry **(user's call)**
`REQUIREMENTS.md` names a GitHub repository (`TheCherno/AIGameEngine`) that belongs to a third party. The project does not push there.
- **Default:**
  - create a new GitHub repository owned by the user and push there once implementation starts; the user names the account and repository at M0;
  - MIT licence, which is compatible with every dependency;
  - publish the CI container image to the user's GHCR namespace (the owner of that new repository).
- **Decide by:** M0.
- **Affects:** [02-RepoAndBuild.md](02-RepoAndBuild.md), [13-Testing.md §13.8](13-Testing.md).

### Q16 — Agent network access for assets
Poly Haven HDRIs must be downloaded.
- **Default:** the engine has no downloader. Agents fetch files with their own tools and then call `asset.import`. A small CC0 default HDRI ships with the engine, so games work offline.
- **Decide by:** M10.
- **Affects:** [11-AgentControl.md](11-AgentControl.md), [04-AssetSystem.md §4.2](04-AssetSystem.md).

### Q17 — Multiple scripts per entity
- **Default:** no. Exactly one `ScriptComponent` (one script class) per entity in 1.0. Compose behaviour with child entities and Lua modules.
- **Decide by:** M11.
- **Affects:** [09-Scripting.md §9.2](09-Scripting.md), [05-ECS-Scene.md §5.2](05-ECS-Scene.md).

### Q18 — Prefab revert and instance-only children
Should "Revert overrides" destroy child entities that exist only on the instance?
- **Default:** **yes**. Revert makes the instance match the prefab exactly. The removal is part of the undoable command.
- **Decide by:** M14.
- **Affects:** [05-ECS-Scene.md §5.6](05-ECS-Scene.md).

### Q19 — CPU copies of mesh data
- **Default:** **yes** in 1.0. Meshes always keep CPU positions and indices after upload, for physics mesh colliders and edit-mode raycasts. The memory cost is accepted; an opt-out import flag is a 1.1 candidate.
- **Decide by:** M4.
- **Affects:** [04-AssetSystem.md](04-AssetSystem.md), [07-Physics.md §7.3](07-Physics.md).

### Q20 — Names of duplicated entities
- **Default:** **yes**, duplicated entities are renamed `"<Name> (n)"`, where n is the smallest integer ≥ 2 that makes the name unique among its siblings. This keeps path addressing (`{"Path": ...}`) unique among siblings.
- **Decide by:** M3.
- **Affects:** [05-ECS-Scene.md §5.4](05-ECS-Scene.md), [11-AgentControl.md §11.3](11-AgentControl.md).

### Q21 — Lua 5.5 upgrade
- **Default:** stay on **Lua 5.4.9** for 1.0. Lua 5.5 changes language semantics (global declarations), and sol2 v3.5.0 targets 5.4. Re-evaluate after 1.0, as a deliberate migration with its own spec update.
- **Decide by:** after 1.0.
- **Affects:** [02-RepoAndBuild.md §2.3.1](02-RepoAndBuild.md), [09-Scripting.md](09-Scripting.md).

### Q22 — EnTT 4.x upgrade
- **Default:** stay on **EnTT v3.16.0** for 1.0. Upgrade after 1.0, once 4.0.x patch releases exist. Only `Scene/` is affected, because EnTT is wrapped.
- **Decide by:** after 1.0.
- **Affects:** [02-RepoAndBuild.md §2.3.1](02-RepoAndBuild.md), [05-ECS-Scene.md §5.1](05-ECS-Scene.md).

### Q23 — Exclusive fullscreen
- **Default:** **borderless fullscreen only** in 1.0. `Application.SetFullscreen(true)` and the `Fullscreen` window setting use a borderless window covering the current monitor, with no display-mode change. Exclusive fullscreen is a 1.1 candidate.
- **Decide by:** M15.
- **Affects:** [03-CoreSystems.md §3.6](03-CoreSystems.md), [12-Export.md §12.4](12-Export.md).

### Q24 — MCP protocol revisions
- **Default:** **dual-era** support in `basaltctl mcp`:
  - the modern revision `2026-07-28`;
  - the legacy `initialize` handshake revisions `2025-11-25` and `2025-06-18`.

  Drop the legacy revisions in the first minor release after the major MCP clients (Claude Code, Claude Desktop, Cursor, VS Code) all support `2026-07-28`.
- **Decide by:** reviewed at each minor release after 1.0.
- **Affects:** [11-AgentControl.md §11.5.6](11-AgentControl.md), [13-Testing.md §13.3](13-Testing.md) (`Enginectl: mcp protocol revisions`).

### Q25 — Shadow-map caching across frames
- **Default:** **no caching** in 1.0. Every shadow view (cascades, spot tiles, point cubes) is re-rendered every frame, and the spot atlas allocator is reset every frame. Caching static casters is a 1.1 candidate if profiling on the minimum hardware shows shadow rendering above 3 ms.
- **Decide by:** after the M16 performance pass.
- **Affects:** [06-Renderer.md §6.8](06-Renderer.md).

### Q26 — `Test` settings in `game.json`
- **Default:** **no**. `game.json` carries only `SmokeTestSeed`, copied from `Settings.Test.Seed`. The other `Settings.Test` fields are used only by the editor's test runner.
- **Decide by:** M15.
- **Affects:** [12-Export.md §12.4](12-Export.md).

### Q27 — Third-party behaviour that cannot be verified from headers
Every third-party **name** in the spec was checked against the library source at its pinned commit ([02-RepoAndBuild.md §2.3](02-RepoAndBuild.md), the "API verified against" lines in each chapter). Three facts are runtime behaviour rather than names, so reading headers cannot settle them. Each is marked **(unverified)** where it appears:
- **GLFW gamepad Y sign.** The spec assumes GLFW's gamepad mapping reports +Y = down on sticks and negates it ([03-CoreSystems.md §3.6](03-CoreSystems.md)). **Default:** keep the negation; check with a real controller in M1 and flip the rule if wrong.
- **ShaderMake blob path for shaders in subfolders.** The spec assumes `<File>_<Entry>.spirv` with the subfolder kept ([06-Renderer.md §6.3](06-Renderer.md)). **Default:** keep it; `Tools/check_shader_permutations.py` fails CI in M2 if the real output path differs, and the loader rule is then updated.
- **NVRHI thread safety for resource creation.** Undocumented. **Default:** worker threads never call NVRHI ([06-Renderer.md §6.2](06-Renderer.md)), so the question does not block anything.
- **Decide by:** M2 (shader path, NVRHI), M1 (gamepad).
- **Affects:** 03, 06.

### Q28 — cgltf reads the legacy `"index"` key in a texture view
- **Default:** accept it, and note the gap. cgltf v1.15's `cgltf_parse_json_texture_view` reads only the legacy `"index"` key of a texture view, not the `"texture"` key the glTF 2.0 schema defines, so a `.glb` that uses `"texture"` loses its textures silently instead of failing. The vendored file is not patched: the fix belongs upstream, and [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md) forbids a local fork of a third-party library without one.
- **Workaround until the pin moves:** none in the importer — a texture view cgltf reports as null is treated as absent, which is what the file asked for in the legacy spelling.
- **Decide by:** the next cgltf upgrade, or M16.1 if a real-world asset in the sample set hits it.
- **Affects:** [04-AssetSystem.md §4.4.4](04-AssetSystem.md).

## 17.2 Summary of the owner's decisions

These are the items marked **(user's call)**:

| # | Decision | Default |
|---|---|---|
| Q1 | Engine name | Basalt — **decided in M0** |
| Q2 | macOS driver | MoltenVK now; KosmicKrisp later, once it passes the suite |
| Q4 | Skeletal animation | out of 1.0 |
| Q7 | Signing and notarisation | ad-hoc until certificates are provided |
| Q14 | Self-hosted GPU runners | add before 1.0 |
| Q15 | Repository, licence, registry | a new GitHub repository owned by the user (never the one named in the requirements); MIT; the user's GHCR |

## 17.3 Risks

| # | Risk | Likelihood / impact | Mitigation (default) |
|---|---|---|---|
| R1 | **NVRHI on MoltenVK.** NVRHI documents Windows and Linux only, and requires Vulkan 1.3. MoltenVK reports Vulkan 1.4 support, but gaps may exist (portability subset, format support, barriers). | Medium / High | M2 is a go/no-go spike that runs on macOS first. Fallbacks, in order: (a) patch NVRHI locally for portability, as an upstreamable fix; (b) try KosmicKrisp; (c) as a last resort, maintain a pinned NVRHI fork with the targeted macOS patches until they are upstreamed. The renderer already avoids geometry shaders, bindless resources and 64-bit atomics. |
| R2 | **Golden-image flakiness** across drivers. | Medium / Medium | Strict goldens gate only on lavapipe pinned in the CI image. Real GPUs use loose thresholds. Diff images are uploaded as artifacts ([13-Testing.md §13.5](13-Testing.md)). |
| R3 | **Scope.** Full PBR, physics, audio, scripting, an editor and an agent API is a lot for "simple". | High / High | Hard non-goals ([01-Architecture.md §1.2](01-Architecture.md)), a milestone order that yields a usable engine early, and coverage gates that stop half-finished features from merging. |
| R4 | **sol2 compile times and error messages.** | High / Low | One binding file per module, a PCH, and reflection-generated field access instead of per-field templates. |
| R5 | **Lua performance** for heavy games. | Low / Medium | Per-frame work stays in C++ systems; scripts drive logic only. The profiler shows script time per instance. LuaJIT could replace Lua later behind the same API if it is ever needed. |
| R6 | **Agent misuse or hangs** (infinite loops, request floods, destructive actions). | Medium / Medium | The watchdog, memory limits, frame-time-sliced RPC, undo for every mutation, trash instead of permanent delete, and the Agent Activity panel with pause. |
| R7 | **Jolt determinism assumptions** in tests. | Low / Low | Tests compare within a tolerance and per platform. Exact determinism is only asserted within a single binary. |
| R8 | **Third-party drift** (ImGui docking branch, NVRHI head). | Medium / Low | Pin by SHA; upgrade in separate PRs with a full CI run. |
| R9 | **CMake ≥ 3.30** (required by ShaderMake) is newer than Ubuntu 24.04's packaged CMake. | High / Low | Documented install via pip (`cmake==3.31.6`); the CI image pins it. |
| R10 | **Thread-safety bugs** at the RPC, asset-import and Jolt-callback boundaries. | Medium / High | Strict thread rules ([01-Architecture.md §1.6](01-Architecture.md), [03-CoreSystems.md §3.9](03-CoreSystems.md)), a TSan job from M16, and all cross-thread data passed through queues. |
| R11 | **The LunarG SDK download URL or layout changes** and breaks the CI install scripts. | Low / Medium | Pinned SDK version and SHA-256 checksums. The Linux container image caches the SDK, so only Windows and macOS jobs download it. |
| R12 | **The spec and the code drift apart** over time. | Medium / Medium | The "spec is the contract" rule in `AGENTS.md`, the `code-review` checklist, and the test-name audit (`check_test_list.py`, M16.1), which ties the spec's test lists to the code. |
