# Third-party dependencies

Every dependency of the engine, with its pinned version, licence and reason. Pinned commits are
listed in `cmake/Dependencies.cmake` (FetchContent) or `ThirdParty/<lib>/VERSION.txt` (vendored);
the normative table is docs/design/02-RepoAndBuild.md §2.3.1. Upgrade procedure: same chapter,
§2.3.4 — one PR per library, licence check, this file updated, full CI run.

Licences allowed by the policy: MIT, MIT-0, BSD-2/3, zlib, Apache-2.0, public domain.

## Fetched with FetchContent (pinned to full commit SHAs)

| Library | Version | Licence | Why |
|---|---|---|---|
| Vulkan SDK (LunarG) | 1.4.363.1 (system install, the only system dependency) | Apache-2.0 / MIT components | Vulkan loader, headers, DXC, validation layers, MoltenVK on macOS |
| NVRHI | HEAD `648f745` | MIT | The rendering hardware interface over Vulkan |
| ShaderMake | HEAD `d7550f0` (host tool) | MIT | HLSL → SPIR-V compilation and blob packing |
| GLFW | 3.5.1 | zlib | Window, context, input events |
| glm | 1.0.3 | MIT | Vector/matrix math (public header types) |
| EnTT | v3.16.0 | MIT | ECS storage, behind the `Scene`/`Entity` wrappers only |
| Jolt Physics | v5.7.0 | MIT | Rigid-body physics and the character controller |
| Lua | v5.4.9 (fetched as sources, compiled as C++ by our CMake) | MIT | The game scripting language |
| sol2 | v3.5.0 | MIT | C++ ↔ Lua bindings (header-only) |
| spdlog | v1.17.0 (bundled fmt) | MIT | Logging sinks and formatting |
| nlohmann/json | v3.12.0 | MIT | JSON for scenes, `.meta`, project files and RPC |
| meshoptimizer | v1.3 | MIT | Import-time mesh optimisation (editor only) |
| zstd | v1.6.0 | BSD-3-Clause (we use the BSD grant) | `.pak` compression (level 19, deterministic) |
| Dear ImGui | v1.93.1-docking (sources + our CMake) | MIT | Editor UI |
| ImGuizmo | HEAD `5b473bc` (sources + our CMake) | MIT | Viewport gizmos; always upgraded together with ImGui |
| nativefiledialog-extended | v1.4.1 | zlib | Native file/folder pickers (editor only) |
| cpp-httplib | v0.70.0 | MIT | The localhost HTTP transport of the agent RPC (header-only) |
| Tracy | v0.15.0, only with `BS_ENABLE_PROFILING=ON` | BSD-3-Clause | Profiler |

## Vendored (byte-for-byte from the pinned commit, with `VERSION.txt` and `LICENSE`)

| Library | Version | Licence | Why |
|---|---|---|---|
| stb (`stb_image.h` 2.34, `stb_image_write.h` 1.19, `stb_truetype.h` 1.28, `stb_vorbis.c` 1.25) | HEAD `2186693` | Public domain or MIT | Image/texture loading, PNG writing, font rasterising, Vorbis (via miniaudio) |
| stb_image_resize2 | v2.51, HEAD `a4f303e` (same folder, `LICENSE.stb_image_resize`) | Public domain or MIT | Texture resizing at import |
| cgltf | v1.15 | MIT | glTF parsing (editor importer only; primitive meshes are generated in code) |
| tinyexr | v1.0.13 | BSD-3-Clause | EXR (HDRI) loading; uses stb's zlib instead of miniz |
| MikkTSpace | HEAD `3e895b4` | zlib-style (the MikkTSpace license; upstream ships no LICENSE file, the text is the header of `mikktspace.c`) | Tangent generation at import (editor only) |
| xxHash | v0.8.4 | BSD-2-Clause | Fast hashing for handles and cache keys |
| doctest | v2.5.3 | MIT | The test framework (`doctest_discover_tests`, JUnit output) |
| miniaudio | 0.11.26 | Public domain or MIT-0 | Audio playback |

## Content assets (not libraries)

Bundled content is not a dependency and is not governed by the licence list of
02-RepoAndBuild.md §2.3.4, which is about code. Every asset carries a `SOURCES.md`
next to it with its upstream, version, byte size and MD5, so a re-download can be
checked instead of trusted.

| Asset | Version | Licence | Why |
|---|---|---|---|
| Inter (`Inter-Regular.ttf`, `Inter-Bold.ttf`, `Basalt/Resources/Fonts/`) | Inter 4.1 (`extras/ttf/` of the release zip) | SIL OFL 1.1 | The built-in font asset `engine://Fonts/DefaultFont` (04 §4.9) and the editor UI's fonts (10 §10.1.5). OFL is not on the library list, and is allowed here because both chapters name Inter; `LICENSE.txt` sits next to the two TTFs |
| Lucide (`Lucide-Regular.ttf`, `LucideCodepoints.json`, `Editor/Resources/Fonts/`) | Lucide 1.96.0 (`lucide-font-1.96.0.zip` of the release) | ISC | The editor's icons (20 §20.3), merged into Inter in ImGui's font atlas. Not on the library list: nothing here is compiled or linked, and `LICENSE.txt` sits next to the two files |

The engine's default HDRI (`Basalt/Resources/HDRIs/DefaultSky.hdr`, CC0, Poly
Haven) is added the same way when the environment map is processed.

## Notes on pin resolution (M0.5, 2026-12-12)

The pins in docs/design/02-RepoAndBuild.md §2.3.1 were verified against the upstream repositories
on the implementation machine. All commit SHAs resolved, with four URL/layout facts recorded here
so the build files and the spec agree:

- **ShaderMake** lives at `https://github.com/NVIDIA-RTX/ShaderMake.git` in this environment
  (`TeamPL/ShaderMake` does not resolve); its HEAD is exactly the pinned `d7550f0`.
- **cgltf** is fetched from the `jkuhlmann/cgltf` mirror (`syoyo/cgltf` does not resolve here);
  the pinned SHA `360db1a` (v1.15) exists there.
- **tinyexr v1.0.13** is a header-with-implementation library: `tinyexr.h` with
  `TINYEXR_IMPLEMENTATION` also includes `exr_reader.hh` and `streamreader.hh`, so those two
  upstream files are vendored next to it. The spec's §2.3.1 method cell was updated to match.
- **MikkTSpace** is vendored from `https://github.com/mmikk/MikkTSpace.git` (the author's
  repository; `TheSpyroom/mikktspace` does not resolve here) at the pinned SHA.
- **MikkTSpace carries one local fix** (M4.6): `QuickSortEdges` rotated its seed left by
  `uSeed & 31`, which shifts a 32-bit value by 32 when the count is 0 — undefined behaviour that
  UBSan stops the sanitiser build on. The rotate now skips the shift when the count is 0, which is
  the identity, so the sequence of values is exactly the one upstream produces. The fix is recorded
  in `ThirdParty/mikktspace/VERSION.txt` and belongs upstream.