---
name: debug-gpu
description: Use when rendering is wrong (artifacts, black screen, wrong colours), a GPU test or golden fails, or a Vulkan validation error appears.
status: planned
---

# Debug GPU problems

1. **Validation first.** Run the failing case in Debug (validation is always on). Read the first
   `[Vulkan]` error in the log; it usually names the exact object and rule. Fix it before
   anything else.
2. **Isolate with debug views.** `basaltctl call viewport.setDebugView '{"View": "<Lit|Normals|AmbientOcclusion|ShadowCascades|Overdraw|Wireframe>"}'`
   and take screenshots.
3. **Compare with goldens.** Run the closest golden test; open the `.diff.png` to see where pixels differ.
4. **Capture a frame.** Start with `--renderdoc` and press F12 (or `basaltctl call viewport.captureRenderDoc`).
   Open the capture in RenderDoc and inspect pass inputs and outputs in pass-list order (§6.6).
5. **Common causes:**
   - wrong colour space (sRGB vs linear texture import setting);
   - reversed-Z mistakes (depth compare must be GREATER, clear depth 0);
   - NVRHI tracks barriers itself; look instead at resource states around manual copies
     (Docs/design/06-Renderer.md §6.2);
   - binding-offset mismatch: register shifts must come from the shared CMake variable;
   - MoltenVK-only issues: check the portability subset features in the device creation log.
6. **Fix and protect.** Fix the cause, add a test or golden that would have caught it, and run
   `Tools/run_all_tests.sh`.
