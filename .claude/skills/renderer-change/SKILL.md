---
name: renderer-change
description: Use when changing render passes, shaders, materials, lighting, shadows, post-processing or GPU resource code.
status: planned
---

# Change the renderer

1. Read Docs/design/06-Renderer.md, at least §6.1–6.6 and the section you are touching.
2. **Constraints (all platforms):**
   - no geometry or tessellation shaders, no bindless or descriptor indexing, no 64-bit atomics;
   - compute workgroups at most 1024 threads with at most 32 KB of groupshared memory;
   - Vulkan 1.3 core features only, unless the spec lists an optional feature with a fallback.
3. **Shaders:**
   - HLSL in `Basalt/Shaders/`, registered in `Shaders.cfg`;
   - follow the naming in Docs/design/14-CodeStyle.md §14.1.2;
   - keep permutations within the axes listed in §6.3, and justify any new axis in the spec.
4. **Binding model:**
   - set 0 per view, set 1 per material, push constants per draw;
   - register shifts come from the single CMake variable; never hard-code offsets.
5. **New pass:**
   - add it to the spec's pass table (§6.6.1) first, with its inputs, outputs and position;
   - screen-size targets belong to the frame resources (§6.14.2);
   - give it a GPU timer (§6.15).
6. **Hot reload while iterating:** `basaltctl call shaders.reload`.
7. **Tests:**
   - "every pass runs validation clean" must still pass;
   - add a golden for any visible change;
   - update existing goldens with `Tools/update_goldens.sh` and review every diff image.
8. **Performance:** check `basaltctl call stats.get` before and after on FeatureTest (Medium
   preset); a GPU-time increase of more than 5% needs a note in the PR.
