# 06 — Renderer (NVRHI on Vulkan)

This chapter is the complete renderer specification. Every structure that the CPU shares with shaders is given byte-exact. Every pass lists its inputs, outputs, formats, dispatch sizes, algorithm and defaults. Every technique has a reference in §6.19. If code and this chapter disagree, the chapter wins until it is changed in a reviewed PR.

## 6.1 Principles

- **NVRHI is the RHI.** We do not wrap it in another abstraction. Engine code uses `nvrhi::` handles directly inside `Basalt/Source/Basalt/Renderer/`. Nothing outside `Renderer/` touches NVRHI, except the editor's ImGui backend and the editor render hooks (§6.12).
- **The renderer never reads the ECS.** Each frame the scene is *extracted* into a plain `RenderScene` (§6.4.3): camera, lights, draw items, environment, settings. `SceneRenderer` consumes only that, so render tests build `RenderScene`s by hand.
- **One code path on all platforms**, within the MoltenVK constraints:
  - no geometry or tessellation shaders;
  - no bindless or descriptor indexing;
  - no 64-bit atomics;
  - no float atomics;
  - compute groups ≤ 1024 threads and ≤ 32 KB groupshared;
  - storage-image (UAV) formats only from the Vulkan base set listed in §6.3.9.
- **Clustered forward (Forward+) with a depth/normal prepass.** Why not deferred:
  - forward handles transparency and the material model in one shader path;
  - it keeps bandwidth low on tile-based Apple GPUs;
  - the prepass still gives GTAO the depth and normals it needs;
  - deferred buys nothing at our light counts (≤ 1024 per view).

### 6.1.1 Coordinate conventions

| Space | Convention |
|---|---|
| World | Right-handed, +X right, +Y up, −Z forward, 1 unit = 1 m (identical to glTF 2.0) |
| View (camera) | Right-handed, camera at origin, looking down **−Z**, +Y up, +X right. View-space depth of a visible point is negative; "linear depth" in this chapter always means the **positive** distance `zLinear = -viewPosition.z`. |
| Clip / NDC | Vulkan clip volume `0 ≤ z ≤ w` (Vulkan spec, "Primitive Clipping"), so z ∈ [0, 1]; x ∈ [−1, 1] left→right; **y ∈ [−1, 1] bottom→top** (y = +1 is the top row — NVRHI's viewport flip makes NDC Y-up, §6.1.3) |
| Depth | **Reversed-Z everywhere** (camera, shadow maps, cube shadows): near plane → 1.0, far plane → 0.0. Depth buffers are cleared to **0.0**. "Closer" means "larger depth value". The depth compare for "passes if closer or equal" is `GreaterOrEqual`. |
| Texture UV | (0, 0) = top-left texel corner, (1, 1) = bottom-right. |
| NDC ↔ UV | `uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5)` and `ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2)` — exactly one Y flip between NDC (Y-up) and UV (top-left origin), so this one formula is correct for every pass, shadow map and screen-space effect. |
| Pixel coordinates | Integer pixel `(px, py)` with py = 0 at the top row; pixel centre UV = `(px + 0.5, py + 0.5) / size`. |
| Cube maps | Vulkan/D3D face order and orientation (§6.1.4). |
| Angles in shaders | Radians. Component fields in degrees are converted during extraction (§6.4.4). |

### 6.1.2 Projection matrices (`Basalt/Math/Projection.h`)

glm stores matrices column-major: `m[c][r]` is column `c`, row `r`. All entries not listed are 0. `n` = near clip (> 0), `f` = far clip (> n), all in metres.

| Function (namespace `Basalt::Math`) | Parameters | Returns | Behaviour |
|---|---|---|---|
| `PerspectiveReversedZ` | `float fovY` (radians, full vertical angle), `float aspect` (width / height), `float n`, `float f` | `glm::mat4` | entries in the first table below |
| `OrthographicReversedZ` | `float height` (full vertical extent, metres), `float aspect`, `float n`, `float f` | `glm::mat4` | symmetric volume; second table below |
| `OrthographicReversedZ` | `float left`, `float right`, `float bottom`, `float top`, `float n`, `float f` | `glm::mat4` | off-centre volume, used by shadow cascades |
| `LookAt` | `const glm::vec3& eye`, `const glm::vec3& target`, `const glm::vec3& up` | `glm::mat4` | right-handed view matrix (the inverse of the camera's world matrix), identical to `glm::lookAtRH`; `up` must not be parallel to `target − eye` |

**`PerspectiveReversedZ`**, with `t = tan(fovY / 2)`:

| Entry | Value |
|---|---|
| `m[0][0]` | `1 / (aspect * t)` |
| `m[1][1]` | `1 / t` (NVRHI's NDC is Y-up — no flip needed, §6.1.1) |
| `m[2][2]` | `n / (f - n)` |
| `m[2][3]` | `-1` (so clip `w = -z_view`) |
| `m[3][2]` | `n * f / (f - n)` |

Check: a view point at z = −n gives depth 1; at z = −f gives depth 0. The inverse mapping used by shaders to linearise depth `d` is **`zLinear = n * f / (d * (f - n) + n)`**.

**`OrthographicReversedZ(height, aspect, n, f)`**, with `h = height / 2`, `w = h * aspect`:

| Entry | Value |
|---|---|
| `m[0][0]` | `1 / w` |
| `m[1][1]` | `1 / h` |
| `m[2][2]` | `1 / (f - n)` |
| `m[3][2]` | `f / (f - n)` |
| `m[3][3]` | `1` |

Depth is linear: `d = (f - zLinear) / (f - n)`, so **`zLinear = f - d * (f - n)`**.

**`OrthographicReversedZ(l, r, b, t, n, f)`**: `m[0][0] = 2/(r-l)`, `m[3][0] = -(r+l)/(r-l)`, `m[1][1] = 2/(t-b)`, `m[3][1] = -(t+b)/(t-b)`, `m[2][2] = 1/(f-n)`, `m[3][2] = f/(f-n)`, `m[3][3] = 1`.

Precision: reversed-Z with a `D32_FLOAT` depth buffer gives near-uniform precision over distance (Reed 2015, §6.19). glm's own `perspective` and `ortho` are **never** used for rendering. A unit test compares these functions against the table entries and the depth round-trip formulas at 100 random points: **1e-6 relative** for the perspective round-trip, and **1e-6 of the depth range (`f - n`)** for the orthographic ones. The round trips evaluate in double, so the only error is the float32 storage rounding of the matrix entries: the perspective z entries are O(n)-sized and the worst round-trip miss measures 5.7e-8 relative at f / n = 833, which 1e-6 bounds with 17x margin; the orthographic inverse `zLinear = f - d * (f - n)` is well conditioned but inherits the rounding of its entries — worst miss 2.4e-6 absolute at f = 60 against the 5.8e-5 tolerance (a relative tolerance could not be met at engine far/near ratios at any evaluation precision). Any wrong entry or convention deviates by orders of magnitude more, so the round trips stay a strong check.

### 6.1.3 Clip space, front faces and the fullscreen triangle

- **Viewport and Y orientation:** NVRHI's Vulkan backend converts every viewport with `VKViewportWithDXCoords`, which negates its height, so the engine's positive-height `nvrhi::Viewport(0, width, 0, height, 0, 1)` yields **Y-up NDC** (y = +1 is the top row) and the projection matrices apply no Y flip to compensate (`m[1][1]` positive, §6.1.2). Viewports are always positive-height: `addViewportAndScissorRect` derives the scissor as `Rect(v)`, which keeps `minY > maxY` for a negative-height viewport, and nvrhi uses `v.minY` directly as the Vulkan scissor offset — the scissor would land outside the framebuffer and clip every draw.
- **Front faces:** glTF front faces are counter-clockwise when seen from the front. Under NVRHI's Y-up NDC those triangles are front-facing with `cullMode = Back` and **`RasterState::frontCounterClockwise = true`** (verified by §6.1.5). Every graphics pipeline uses them, except:
  - double-sided materials (`cullMode = None`);
  - point-light cube faces, whose view matrices are reflections (determinant −1, §6.8.6). They use `frontCounterClockwise = false`.
- **Fullscreen passes** draw one triangle with no vertex buffer (`FullscreenVS` in `Common/Fullscreen.hlsli`):

  For vertex index `i` ∈ {0, 1, 2}: `uv = ((i << 1) & 2, i & 2)`, which gives (0, 0), (2, 0), (0, 2), and `position = (uv * float2(2, -2) + float2(-1, 1), 0, 1)` — one Y flip, so uv (0, 0) maps to NDC (−1, +1) = the top-left pixel (§6.1.1).

  The z = 0.0 written here is the far plane in reversed-Z. The skybox relies on this (§6.6.6).

### 6.1.4 Cube map faces

Face index → (forward, right, up), in world directions. Texel `(x, y)` of a face of size `S` maps to direction `normalize(forward + (2u − 1)·right + (1 − 2v)·up)`, where `u = (x + 0.5)/S` and `v = (y + 0.5)/S`. This is `CubeTexelToDirection(face, uv)` in `Common/Cube.hlsli`. It is used by every cube-writing pass: IBL conversion, prefiltering and point shadows. It matches Vulkan's cube sampling rules, so `TextureCube.Sample(direction)` returns what was written.

| Face | Index | Forward | Right | Up |
|---|---|---|---|---|
| +X | 0 | (1, 0, 0) | (0, 0, −1) | (0, 1, 0) |
| −X | 1 | (−1, 0, 0) | (0, 0, 1) | (0, 1, 0) |
| +Y | 2 | (0, 1, 0) | (1, 0, 0) | (0, 0, −1) |
| −Y | 3 | (0, −1, 0) | (1, 0, 0) | (0, 0, 1) |
| +Z | 4 | (0, 0, 1) | (1, 0, 0) | (0, 1, 0) |
| −Z | 5 | (0, 0, −1) | (−1, 0, 0) | (0, 1, 0) |

A face view matrix (point shadows) has rows `(right, up, −forward)` and translation `−dot(row, lightPosition)`. These matrices have determinant −1: the cube coordinate system is left-handed. That is why point-shadow pipelines flip `frontCounterClockwise`.

### 6.1.5 Orientation test (mandatory, GPU suite)

`Renderer: clip-space orientation and winding` renders, headless at 256×256, with:
- a perspective camera at (0, 0, 5) looking at the origin, fov 60° (`PerspectiveReversedZ`, near 1, far 100), `cullMode = Back`, `frontCounterClockwise = true`;
- a red quad centred at world (−1, 1, 0), z = 0, 0.5 m half-wide, wound counter-clockwise as seen from +Z;
- a green quad centred at (1, −1, 0), z = 0, 0.5 m half-wide, wound **clockwise** as seen from +Z;
- a blue quad centred at (1, 1, −1), 0.9 m half-wide, and a white quad centred at (1, 1, 0), 0.5 m half-wide: the blue quad is larger, so it stays partially visible around the white one, and it still reaches behind the asserted white pixel (depth test).

The quads are drawn by `OrientationTest.hlsl` (§6.3.2) through the real `ViewConstants.ViewProjection` path. In a second render the test samples a 2×2 texture whose top-left texel is yellow onto the fullscreen triangle (`FullscreenVS` + `PresentPS`) (UV orientation).

Assertions on the read-back PNG (row 0 = top):
1. Pixel (64, 64) is red. This proves Y-up, X-right and front-face culling keep CCW triangles.
2. No pixel is green. Clockwise triangles are culled.
3. Pixel (192, 64) is white. Reversed-Z depth test works.
4. In the texture render, pixel (0, 0) is yellow. UV (0, 0) is the top-left.

This test runs before any other GPU test in CI; if it fails, the others are skipped.

### 6.1.6 Ownership, threading and lifetime

- **Every renderer class is main-thread only:** `GraphicsDevice`, `Renderer`, `SceneRenderer`, `ShaderLibrary`, `PipelineCache`, `SamplerCache`, `Material` (GPU side), `Mesh` (GPU side), `OverlayRenderer`, `DebugRenderer`. **Worker threads never call NVRHI.** They produce CPU data (`TextureData`, `MeshData`, `EnvironmentData`) and submit it through an `UploadContext` (§6.2.11). The main thread creates and uploads the GPU resources.
- NVRHI resources are held by `nvrhi::RefCountPtr` handles (`nvrhi::TextureHandle`, ...). Releasing a handle while the GPU still uses the resource is safe: NVRHI defers destruction until the command lists that reference it have finished. `GraphicsDevice::EndFrame` calls `device->runGarbageCollection()` once per frame.
- Assets that own GPU data (`Texture2D`, `Mesh`, `Material`, `EnvironmentMap`, `Font`) are `Ref<>`-owned by the asset manager (chapter 04). Hot reload replaces their GPU handles in place on the main thread, between frames.
- `RenderScene` holds **non-owning** raw pointers to assets, valid until `SceneRenderer::Render` returns. The asset manager never unloads an asset in the middle of a frame.

### 6.1.7 Initialisation and shutdown order

`Application` startup, renderer part, in order:
1. `GraphicsDevice::Create(window, spec)` (§6.2). On failure: native message box + exit code 3 (01 §1.7).
2. `Renderer::Initialize(device)` (static facade owning the global renderer resources):
   1. `SamplerCache`;
   2. `ShaderLibrary` (loads the blob index);
   3. `PipelineCache`;
   4. built-in GPU textures `White`, `Black`, `FlatNormal`, `Checker`, registered under their fixed built-in handles (chapter 04 §4.2);
   5. the BRDF/DFG LUT (§6.7.6);
   6. the `ErrorMaterial` pipeline.
3. `SceneRenderer` instances are created by layers: the runtime creates one; the editor creates one per viewport, one for the game view and one for thumbnails.

Shutdown is the exact reverse:
1. `device->waitForIdle()`;
2. destroy all `SceneRenderer`s;
3. `Renderer::Shutdown()`, which releases caches and built-ins;
4. the asset manager releases its GPU assets (this happens inside `Application::~Application`, before the next step);
5. `~GraphicsDevice()`: `WaitIdle()`, `runGarbageCollection()`, then the NVRHI handles the device owns (upload command list, frame fences, backbuffer, swapchain textures and framebuffers) → swapchain → NVRHI device → `VkDevice` → surface → debug messenger → `VkInstance`.
   The last four are explicit `vkDestroy*` calls, not member destruction: `vk::Device` and `vk::Instance` are handle wrappers whose destructors do nothing and NVRHI does not destroy the `VkDevice` it was given either. Left to the members, the driver keeps the device — and everything it allocates for it, down to the threads of its own worker pool, one per core — alive for the life of the process. A game that makes one device never notices; anything that makes many leaks one per device, which is how the test suites, which open an editor per case, ran out of memory. `Renderer: destroying a device releases the driver's per-device state` (13 §13.3) is the test.

Creating or destroying a `SceneRenderer` mid-run is allowed on the main thread between frames.

## 6.2 GraphicsDevice

### 6.2.1 Interface

All operations are main-thread only (§6.1.6) unless the Thread column says otherwise.

**`GraphicsDeviceSpecification`**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `EnableValidation` | bool | false | Debug builds pass true; Release/Dist pass true only with `--vk-validation` |
| `PreferredGpuIndex` | int32 | −1 | `--gpu N`; −1 = automatic choice (§6.2.4) |
| `ApplicationName` | string | `"Basalt"` | `VkApplicationInfo::pApplicationName` |

**`GpuInfo`** (filled at creation, read-only afterwards)

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Name` | string | empty | `VkPhysicalDeviceProperties::deviceName` |
| `DriverVersion` | string | empty | decoded per vendor: NVIDIA uses 10.8.8.6 bits; others use the `VK_API_VERSION_*` fields |
| `VendorID` | uint32 | 0 | PCI vendor id |
| `ApiVersion` | uint32 | 0 | `VkPhysicalDeviceProperties::apiVersion` |
| `DeviceLocalMemoryBytes` | uint64 | 0 | sum of the `DEVICE_LOCAL` heaps |
| `IsDiscrete` | bool | false | device type is discrete GPU |
| `SupportsWireframe` | bool | false | `fillModeNonSolid` is supported |

**`UploadContext`**: a CPU-side batch of upload requests, built on any thread (§6.2.11). It never calls NVRHI; the GPU objects are created and filled on the main thread.

| Operation | Parameters | Thread | Behaviour |
|---|---|---|---|
| `AddTexture` | `Ref<Texture2D> target`, `TextureData&& data` | any | queues a texture creation + fill |
| `AddMesh` | `Ref<Mesh> target`, `MeshData&& data` | any | queues vertex/index buffer creation + fill |
| `AddEnvironmentMap` | `Ref<EnvironmentMap> target`, `EnvironmentData&& data` | any | queues the GPU import stage (§6.7.2) |
| `Submit` | none | any, thread-safe | hands the batch to `GraphicsDevice`'s pending-upload queue |

**`GraphicsDevice`**

| Operation | Parameters | Returns | Behaviour |
|---|---|---|---|
| `Create` (static) | `Window& window`, `const GraphicsDeviceSpecification& specification` | `Result<Scope<GraphicsDevice>>` | `window` is non-owning and must outlive the device. `window.IsHeadless()` selects the headless path (§6.2.8). Errors per §6.16. |
| destructor | | | `WaitIdle()`, then destruction in the order of §6.1.7 |
| `BeginFrame` | none | bool | frame protocol §6.2.7. false = this frame must not render (minimised window, zero-size framebuffer); the caller then skips rendering, `EndFrame()` and `Present()` for this iteration |
| `EndFrame` | none | | signals the present semaphore and the frame fence |
| `Present` | none | | `vkQueuePresentKHR` (headless: no-op); advances the frame index |
| `SetFrameBeginCallback` | `std::function<void(uint32_t frameInFlightIndex)> callback` | | called from `BeginFrame`; Application resets its frame allocator here |
| `WaitIdle` | none | | `device->waitForIdle()` |
| `CreateUploadContext` | none | `UploadContext` | Thread: any |
| `FlushUploads` | none | | drains the pending-upload queue completely, then `WaitIdle()` |
| `GetUploadCommandList` | none | `nvrhi::ICommandList*` | see §6.4.7. Creates and opens the one upload command list if none is open, and returns it; the caller must not close it |
| `SubmitUploadCommandList` | none | | closes the open upload command list and executes it. A no-op when none is open. Every writer that obtains a list from `GetUploadCommandList` calls this when it is done, because a caller holding only the pointer cannot execute it (`executeCommandList` needs a handle) |
| `GetDevice` | none | `nvrhi::IDevice*` | the validation-wrapped device when validation is on |
| `GetBackbuffer` | none | `nvrhi::ITexture*` | current swapchain image, or the headless backbuffer |
| `GetBackbufferFramebuffer` | none | `nvrhi::IFramebuffer*` | framebuffer of `GetBackbuffer()` |
| `GetBackbufferFormat` | none | `nvrhi::Format` | `BGRA8_UNORM` or `RGBA8_UNORM` (§6.2.6) |
| `GetBackbufferWidth`, `GetBackbufferHeight` | none | uint32 | pixels |
| `GetFrameIndex` | none | uint32 | starts at 0, increments in `Present()` |
| `GetFrameInFlightIndex` | none | uint32 | `GetFrameIndex() % FramesInFlight` |
| `GetGpuInfo` | none | `const GpuInfo&` | |
| `IsHeadless` | none | bool | |

Constant: `GraphicsDevice::FramesInFlight = 2` (`static constexpr uint32_t`).

`GraphicsDevice` owns: the Vulkan instance, debug messenger, surface, physical device choice, `VkDevice`, the queue, the NVRHI device (plus its validation wrapper), the swapchain and its NVRHI texture/framebuffer wrappers, the frame fences (`nvrhi::EventQueryHandle` × 2) and the semaphores. Nothing else creates Vulkan objects directly.

### 6.2.2 Vulkan loader and dispatch

- We use **vulkan.hpp with the dynamic dispatcher**, as NVRHI's Vulkan backend expects. Exactly one translation unit (`GraphicsDevice.cpp`) contains `VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE`.
- The engine **links the Vulkan loader** (`Vulkan::Vulkan` from `find_package(Vulkan)`). `VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr)` runs before instance creation, `.init(instance)` after it, and `.init(device)` after device creation.
- **Windows:** the loader DLL is **delay-loaded** (`/DELAYLOAD:vulkan-1.dll`, linking `delayimp.lib`). Before any Vulkan call, `GraphicsDevice::Create` does `LoadLibraryW(L"vulkan-1.dll")`. If that fails it returns `Error{ErrorCode::GraphicsUnavailable, "Vulkan is not installed. Update your graphics driver."}`, so a missing loader produces our message box instead of a Windows loader error.
- **macOS:** the loader is linked with `@rpath/libvulkan.1.dylib`, rpath `@executable_path/../Frameworks` (exported app) plus the SDK lib directory (development). GLFW uses the same linked loader via `glfwInitVulkanLoader` (03 section 3.6.1); its own `dlopen` by name would miss the SDK lib directory.
- **Linux:** links `libvulkan.so.1` from the system.

### 6.2.3 Instance creation

1. `vk::enumerateInstanceVersion()` must be ≥ 1.3.0. Otherwise: `Error{GraphicsUnavailable, "Vulkan 1.3 is required; found X.Y.Z"}`.
2. Instance extensions:
   - **windowed:** everything `glfwGetRequiredInstanceExtensions` returns (required);
   - `VK_KHR_portability_enumeration` if the loader advertises it (required on macOS; if present, also set `vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR`);
   - `VK_EXT_debug_utils` if available (optional; it enables object names in validation messages and in RenderDoc).
3. Layers: `VK_LAYER_KHRONOS_validation` when `EnableValidation`. If the layer is missing: `BS_CORE_WARN_TAG("Vulkan", "Validation requested but VK_LAYER_KHRONOS_validation is not installed")` and continue without it.
4. `vk::ApplicationInfo`: `apiVersion = VK_API_VERSION_1_3`, `pApplicationName = ApplicationName`, `pEngineName = "Basalt"`, engine version = the engine's semantic version packed with `VK_MAKE_API_VERSION(0, major, minor, patch)`.
5. If validation is on, create the debug messenger (§6.2.9).

### 6.2.4 Physical device selection

Enumerate the physical devices. A device is **suitable** only if all of these hold:
1. `apiVersion ≥ 1.3`;
2. it has a queue family with `eGraphics | eCompute` and, when windowed, present support for the surface (`getSurfaceSupportKHR`);
3. it supports every required device extension (§6.2.5);
4. it supports every required feature (§6.2.5);
5. when windowed, the surface has at least one supported format and present mode.

Score = `1000` if discrete, `100` integrated, `50` virtual, `10` CPU; plus `DeviceLocalMemoryBytes / 2^30` as a tiebreak. Pick the highest score.

With `PreferredGpuIndex ≥ 0`, pick that index in enumeration order. If it is out of range or unsuitable, `Create` fails with an error naming each failed criterion, and does **not** fall back.

If no device is suitable, the error lists every device with the reasons it was rejected, e.g. `"AMD Radeon RX 580: missing feature imageCubeArray"`.

Log at Info, tag `Renderer`: chosen device name, driver version, API version and VRAM.

### 6.2.5 Device, queue, extensions and features

- **Queue:** one queue from the first family with `eGraphics | eCompute` (+ present). It is used for graphics, compute, copies and present. No async compute or transfer queues in 1.0.
- **Device extensions:**
  - `VK_KHR_swapchain`: required when windowed;
  - `VK_KHR_portability_subset`: required when the device advertises it (MoltenVK). The spec requires enabling it.
- **Required features** (creation fails without them):

| Feature struct | Feature | Why |
|---|---|---|
| `VkPhysicalDeviceFeatures` | `samplerAnisotropy` | material texture filtering |
| `VkPhysicalDeviceFeatures` | `imageCubeArray` | point-light shadow cube array (§6.8.6) |
| `VkPhysicalDeviceVulkan12Features` | `timelineSemaphore` | NVRHI queue tracking (core-mandatory in 1.2) |
| `VkPhysicalDeviceVulkan13Features` | `dynamicRendering`, `synchronization2`, `maintenance4` | mandatory in 1.3; enabled for NVRHI |
| `VkPhysicalDeviceVulkan13Features` | `shaderDemoteToHelperInvocation` | `clip()` in alpha-mask materials (§6.3.3 `ALPHA_MODE`, §6.5.3) compiles to SPIR-V `DemoteToHelperInvocation`; without it those pipelines cannot be created |

- **Optional features** (enabled if supported; the renderer checks the flag before use):

| Feature | Used for | Fallback |
|---|---|---|
| `fillModeNonSolid` | Wireframe debug view | the view shows Lit plus overlay text "Wireframe not supported" |
| `VkPhysicalDeviceVulkan12Features::bufferDeviceAddress` | enabled only because NVRHI benefits from it | none needed |

- **NVRHI device:**
  - `nvrhi::vulkan::DeviceDesc` is filled with the instance, physical device, device, queue and queue family index, and with the enabled instance/device extension name lists;
  - `errorCB` = our `NvrhiMessageCallback`, which maps NVRHI `MessageSeverity::Info/Warning/Error/Fatal` to `BS_CORE_INFO/WARN/ERROR/CRITICAL_TAG("Renderer", ...)`;
  - then `nvrhi::vulkan::createDevice(desc)`;
  - when `EnableValidation`, wrap it: `m_Device = nvrhi::validation::createValidationLayer(m_DeviceVk)`.

### 6.2.6 Swapchain

- **Surface format:** `B8G8R8A8_UNORM` + `SRGB_NONLINEAR`; else `R8G8B8A8_UNORM` + `SRGB_NONLINEAR`; else the first 8-bit `_UNORM` format. `_SRGB` formats are **never** used (§6.10.5). If only `_SRGB` formats exist, `Create` fails with `"No UNORM swapchain format available"`.
- **Present mode:** VSync on → `FIFO`. VSync off → `MAILBOX` if available, else `IMMEDIATE`, else `FIFO`.
- **Image count:** `max(minImageCount + 1, 3)`, clamped to `maxImageCount` when it is non-zero.
- **Extent:** `glfwGetFramebufferSize`, clamped to `[minImageExtent, maxImageExtent]`.
- **Usage:** `eColorAttachment | eTransferDst`. Composite alpha `eOpaque`. `preTransform = currentTransform`. `clipped = true`.
- Each swapchain image is wrapped with `device->createHandleForNativeTexture(nvrhi::ObjectTypes::VK_Image, ...)` plus a framebuffer.
- **Recreation** is triggered by:
  - `vk::Result::eErrorOutOfDateKHR` or `eSuboptimalKHR` from acquire or present;
  - a `WindowResize` event whose framebuffer size differs from the swapchain extent;
  - `window.IsVSync()` differing from the current mode (checked every `BeginFrame`).

  Algorithm:
  1. `WaitForIdle()`;
  2. release the NVRHI image handles and framebuffers;
  3. create the new swapchain with `oldSwapchain` = the old one;
  4. destroy the old one;
  5. wrap the new images;
  6. recreate the per-image present semaphores.
- **Minimised window** (framebuffer 0×0): `BeginFrame` returns false without acquiring. The main loop then sleeps 16 ms (`std::this_thread::sleep_for`) and polls events.

### 6.2.7 Frame protocol

State:
- `m_FrameFence[2]` (`nvrhi::EventQueryHandle`, created with `device->createEventQuery()`);
- `m_AcquireSemaphores` (count = image count + 1, used round-robin);
- `m_PresentSemaphores[imageCount]` (one per swapchain image; binary `VkSemaphore`s created by `GraphicsDevice`);
- `m_FrameIndex`.

`BeginFrame()`:
1. If `window.IsMinimized()` or the framebuffer size is 0×0, return false.
2. `device->waitEventQuery(m_FrameFence[slot])`, where `slot = m_FrameIndex % 2`. This blocks until the GPU has finished the frame that last used this slot, which limits frames in flight to 2. A fence that was never set counts as signalled.
3. Call the frame-begin callback with `slot`. `Application` resets that slot's `LinearAllocator` (03 §3.4.1).
4. `device->runGarbageCollection()`.
5. Process the pending upload queue (§6.2.11).
6. Recreate the swapchain if a recreation is pending, if `window.IsVSync()` differs from the current present mode's VSync state, or if the framebuffer size differs from the swapchain extent (§6.2.6).
7. Windowed: `acquireNextImageKHR(swapchain, UINT64_MAX, m_AcquireSemaphores[s])`.
   - `eErrorOutOfDateKHR` → recreate and retry once; if the retry fails too, return false.
   - Then `device->queueWaitForSemaphore(nvrhi::CommandQueue::Graphics, m_AcquireSemaphores[s], 0)`, so the next submission waits for the image.
8. `device->resetEventQuery(m_FrameFence[slot])`.
9. Return true.

Rendering: layers record and execute their command lists (each `SceneRenderer` executes its own, §6.6.1; the editor's ImGui renderer executes last).

`EndFrame()`:
1. Windowed: `device->queueSignalSemaphore(Graphics, m_PresentSemaphores[imageIndex], 0)`. NVRHI has no swapchain support, so it never moves a swapchain image to `VK_IMAGE_LAYOUT_PRESENT_SRC_KHR`; `EndFrame` opens an empty command list, records a `vkCmdPipelineBarrier` that transitions the acquired image from `VK_IMAGE_LAYOUT_UNDEFINED` (the layout `acquireNextImageKHR` leaves it in) to `VK_IMAGE_LAYOUT_PRESENT_SRC_KHR` into the command list's `VkCommandBuffer` (`getNativeObject(VK_CommandBuffer)`), then `close()` and `executeCommandList`. The barrier and the present signal ride the same submission, after all of the frame's work, so the image is presentable when `Present()` runs.
2. `device->setEventQuery(m_FrameFence[slot], nvrhi::CommandQueue::Graphics)`.

`Present()`:
1. Windowed: `vkQueuePresentKHR`, waiting on `m_PresentSemaphores[imageIndex]`.
   - `eErrorOutOfDateKHR` or `eSuboptimalKHR` → mark recreation pending.
   - `eErrorDeviceLost` → device-lost handling (§6.2.10).
2. `++m_FrameIndex`. Headless performs only this step.

### 6.2.8 Headless path

- No surface, no swapchain, and no `VK_KHR_swapchain`.
- The "backbuffer" is an `RGBA8_UNORM` texture (`isShaderResource = false`, `isRenderTarget = true`) sized to `window.GetFramebufferWidth/Height()` (the `HeadlessWindow` size, `--size WxH`), with a framebuffer. It is recreated in `BeginFrame` step 6 when the size changes. It is not a copy source: `nvrhi::TextureDesc` has no `usage` field and `SharedResourceFlags` has no `CopySource` (that is a `TextureUsage` flag), and nothing reads the headless backbuffer back — screenshots copy the `SceneRenderer` output instead (§6.14.4).
- `BeginFrame` skips step 7. `EndFrame` skips step 1. `Present` only advances the frame index.
- Screenshots copy the `SceneRenderer` output, not the backbuffer (§6.14.4).

### 6.2.9 Validation messenger

- Severities: `eWarning | eError`. Types: `eGeneral | eValidation | ePerformance`.
- The callback maps:
  - `eError` → `BS_CORE_ERROR_TAG("Vulkan", "[{}] {}", pMessageIdName, pMessage)`, which increments the error counter (chapter 03 §3.2), so any validation error fails the running test;
  - `eWarning` → `BS_CORE_WARN_TAG("Vulkan", ...)`.
- It returns `VK_FALSE`.
- **No message IDs are suppressed in 1.0.** Adding a suppression requires a code comment linking a tracked issue and a code review.

### 6.2.10 Device lost and fatal GPU errors

- **Device lost** is detected by `eErrorDeviceLost` from present or acquire, or by an NVRHI `Fatal` message.
  1. `BS_CORE_CRITICAL_TAG("Vulkan", "Device lost during pass '{}'", Renderer::GetCurrentPassName())`. The renderer records the current pass name in a static string before each pass: a "breadcrumb".
  2. The editor tries to autosave the edit scene (chapter 10 §10.6). The runtime does nothing extra.
  3. Write the crash log.
  4. Show the native message box `"The graphics device stopped responding (device lost). The log was written to <path>."`.
  5. `std::exit(3)`.

  There is no recovery in 1.0. A unit test calls the handler with a fake reason and checks the log text and that the exit callback is invoked (the exit function is injectable in tests).
- **Out of GPU memory and other per-resource failures:** see §6.16.

### 6.2.11 Upload contexts and worker threads

**Rule: worker threads never call NVRHI.** NVRHI does not document thread safety for resource creation, and its validation wrapper is not thread-safe.

What `UploadContext` does:
- A worker (asset import/load) decodes data into CPU structures (`TextureData`, `MeshData`, `EnvironmentData`: plain vectors of bytes plus descriptors) and adds them to an `UploadContext`.
- `Submit()` moves the batch into a mutex-protected queue in `GraphicsDevice`.
- At `BeginFrame` step 5 the main thread drains the queue. It creates the NVRHI resources, records the copies into the upload command list and executes it, then stores the handles in the target assets (`Texture2D`, `Mesh`, `EnvironmentMap`) and increments their versions.
- Budget: at most 64 MB of upload data per frame in the editor (the rest waits for later frames). The runtime has no budget during scene preload, because it calls `GraphicsDevice::FlushUploads()` (main thread, drains everything) before `OnRuntimeStart`.
- The budget takes **whole requests from the front of the queue** and always takes at least one, however large it is. A single request bigger than the budget is therefore never a stall: it goes through on its own and the requests behind it resume next frame. Requests are never split, because a half-uploaded asset would serve stale data under a new version.

Until an asset's upload has finished, the asset manager serves the placeholder or error asset (04 §4.8).

## 6.3 Shaders

### 6.3.1 Language and compilation

- **HLSL**, Shader Model 6.0 feature set. Compiled with **DXC → SPIR-V** by **ShaderMake** at build time. The DXC binary is the one in the Vulkan SDK.
- ShaderMake invocation: `cmake/Shaders.cmake` ([02-RepoAndBuild.md §2.2.7](02-RepoAndBuild.md)). The renderer requires these options, all present in ShaderMake's README at the pinned commit:
  - `--platform SPIRV --vulkanVersion 1.3 --shaderModel 6_0 --WX`;
  - **`--binaryBlob`**, because the engine loads one blob per entry point containing all its permutations;
  - **`--vulkanMemoryLayout dx`**;
  - **`--matrixRowMajor`** (DXC `-Zpr`, "pack matrices in row-major order"): verified with standalone `dxc` to change neither the emitted instructions nor the `ColMajor` decorations for the engine's shader syntax — the glm-compatible column-major layout comes from `--vulkanMemoryLayout dx` (matrices bullet below);
  - `--tRegShift 0 --sRegShift 128 --bRegShift 256 --uRegShift 384`;
  - `-O3` outside Debug; `--embedPDB` in Debug.

  The engine links ShaderMake's `ShaderMakeBlob` library and looks permutations up with `ShaderMake::FindPermutationInBlob(blob, blobSize, constants, numConstants, &binary, &binarySize)`, where `constants` is an array of `ShaderMake::ShaderConstant { const char* name; const char* value; }`. On failure it logs `ShaderMake::FormatShaderNotFoundMessage(...)`.
- The register shifts match `nvrhi::VulkanBindingOffsets` (`shaderResource = 0`, `sampler = 128`, `constantBuffer = 256`, `unorderedAccess = 384`, verified in `nvrhi.h`). Binding layouts are created with the default `VulkanBindingOffsets`, and `static_assert`s compare them with the CMake values (02 §2.2.7).
- `--vulkanMemoryLayout dx` (DXC `-fvk-use-dx-layout`) makes buffer layouts follow D3D rules. On top of that, every shared struct is built only from 16-byte rows (§6.3.7), so D3D and std430 layouts coincide anyway.
- Matrices: HLSL default `column_major` packing, which matches glm's column-major memory. **Every matrix-vector product is written `mul(vector, matrix)`**: under the emitted SPIR-V that compiles to `OpMatrixTimesVector` = M·v, the correct product, while `mul(matrix, vector)` compiles to `OpVectorTimesMatrix` = vᵀ·M and reads every glm matrix transposed — `Renderer: clip-space orientation and winding` (§6.1.5) pins this down on real hardware. The `ColMajor` decorations come from `-fvk-use-dx-layout`, not from `--matrixRowMajor` (verified with standalone `dxc`).
- Every `RWTexture*` declaration carries `[[vk::image_format("...")]]`, so the `shaderStorageImageWriteWithoutFormat` feature is never needed.
- Output: `${CMAKE_BINARY_DIR}/Shaders/<dir>/<File>_<Entry>.spirv`. ShaderMake inserts the non-`main` entry-point suffix and appends the platform extension `.spirv`. Each file is a blob covering every permutation of that entry point. Keeping `<dir>` in the output path for shaders in subfolders is ShaderMake runtime behaviour that the README does not state, so it is **(unverified)** ([17-OpenQuestions.md](17-OpenQuestions.md) Q27). The GPU test `ShaderLibrary: every Shaders.cfg entry resolves` loads every (entry, permutation) pair listed in §6.3.3, so any naming mismatch fails CI.
- Shader sources live in `Basalt/Shaders/` (engine) and `Editor/Shaders/` (editor-only: grid, outline, icons, ImGui). Shared includes are `Basalt/Shaders/Common/*.hlsli`.

### 6.3.2 `Shaders.cfg` format

One line per entry point, in ShaderMake syntax: `<file> -T <stage> -E <entry> [-D NAME={v1,v2,...}]...`. Every combination of `-D` values is compiled. Defines are integers; names for the values are `#define`d in `Common/Permutations.hlsli` (e.g. `#define ALPHA_MODE_OPAQUE 0`).

**`Basalt/Shaders/Shaders.cfg`** (one row = one line of the file; every row compiles every combination of its defines):

| File | Stage (`-T`) | Entry (`-E`) | Permutation defines (`-D`) |
|---|---|---|---|
| `Common/Fullscreen.hlsl` | vs | `FullscreenVS` | |
| `DepthPrepass.hlsl` | vs | `DepthVS` | `ALPHA_MODE={0,1}` |
| `DepthPrepass.hlsl` | ps | `DepthPS` | `ALPHA_MODE={0,1}` |
| `Shadow.hlsl` | vs | `ShadowVS` | `ALPHA_MODE={0,1}` |
| `Shadow.hlsl` | ps | `ShadowMaskPS` | |
| `ForwardLit.hlsl` | vs | `ForwardVS` | |
| `ForwardLit.hlsl` | ps | `ForwardPS` | `ALPHA_MODE={0,1,2}`, `UNLIT={0,1}`, `SHADOW_QUALITY={0,1}` |
| `Wireframe.hlsl` | ps | `WireframePS` | |
| `Skybox.hlsl` | ps | `SkyboxPS` | |
| `DebugLines.hlsl` | vs | `DebugLinesVS` | |
| `DebugLines.hlsl` | ps | `DebugLinesPS` | `OVERLAY={0,1}` |
| `WorldText.hlsl` | vs | `WorldTextVS` | |
| `WorldText.hlsl` | ps | `WorldTextPS` | |
| `Overlay.hlsl` | vs | `OverlayVS` | |
| `Overlay.hlsl` | ps | `OverlayPS` | |
| `Tonemap.hlsl` | ps | `TonemapPS` | `TONEMAPPER={0,1,2,3}` |
| `Fxaa.hlsl` | ps | `FxaaPS` | `FXAA={0,1}` |
| `Present.hlsl` | ps | `PresentPS` | |
| `ClusterBuild.hlsl` | cs | `ClusterBuildCS` | |
| `LightCulling.hlsl` | cs | `LightCullingCS` | |
| `GTAO.hlsl` | cs | `PrefilterDepthCS` | `MIP0={0,1}` |
| `GTAOResolve.hlsl` | cs | `GTAOMainCS` | |
| `GTAOResolve.hlsl` | cs | `GTAODenoiseCS` | |
| `GTAOResolve.hlsl` | cs | `GTAOUpsampleCS` | |
| `Bloom.hlsl` | cs | `BloomDownsampleCS` | `KARIS={0,1}` |
| `Bloom.hlsl` | cs | `BloomUpsampleCS` | |
| `Exposure.hlsl` | cs | `HistogramCS` | |
| `Exposure.hlsl` | cs | `ExposureAdaptCS` | |
| `IBL/EquirectToCube.hlsl` | cs | `EquirectToCubeCS` | |
| `IBL/CubeDownsample.hlsl` | cs | `CubeDownsampleCS` | |
| `IBL/ShProject.hlsl` | cs | `ShProjectCS` | |
| `IBL/ShProject.hlsl` | cs | `ShReduceCS` | |
| `IBL/PrefilterSpecular.hlsl` | cs | `PrefilterSpecularCS` | |
| `IBL/BrdfLut.hlsl` | cs | `BrdfLutCS` | |
| `ShaderInteropTest.hlsl` | cs | `ShaderInteropLayoutCS` | |
| `OrientationTest.hlsl` | vs | `OrientationVS` | |
| `OrientationTest.hlsl` | ps | `OrientationPS` | |

**`Editor/Shaders/Shaders.cfg`**:

| File | Stage (`-T`) | Entry (`-E`) | Permutation defines (`-D`) |
|---|---|---|---|
| `EntityId.hlsl` | vs | `EntityIdVS` | `ALPHA_MODE={0,1}` |
| `EntityId.hlsl` | ps | `EntityIdPS` | `ALPHA_MODE={0,1}` |
| `Icons.hlsl` | vs | `IconsVS` | |
| `Icons.hlsl` | ps | `IconsPS` | `ID_PASS={0,1}` |
| `Grid.hlsl` | ps | `GridPS` | |
| `Outline.hlsl` | ps | `OutlinePS` | |
| `ImGui.hlsl` | vs | `ImGuiVS` | |
| `ImGui.hlsl` | ps | `ImGuiPS` | |

### 6.3.3 Permutation axes (complete list)

| Define | Values | Meaning |
|---|---|---|
| `ALPHA_MODE` | 0 Opaque, 1 Mask, 2 Blend | material alpha mode; Mask enables `clip()` |
| `UNLIT` | 0, 1 | 1 = output `BaseColor * texture + emissive`, no lighting |
| `SHADOW_QUALITY` | 0 Low (3×3 PCF), 1 High (PCSS) | from the quality preset (§6.10.6) |
| `TONEMAPPER` | 0 ACES, 1 AgX, 2 Khronos PBR Neutral, 3 Linear | |
| `FXAA` | 0 plain bilinear copy, 1 FXAA 3.11 | |
| `OVERLAY` | 0 depth-tested (HDR), 1 overlay (LDR, no depth) | debug lines |
| `MIP0` | 1 = first depth mip (from the depth buffer), 0 = downsample | GTAO prefilter |
| `KARIS` | 1 = first bloom downsample with Karis average | |
| `ID_PASS` | 1 = icon writes the entity ID, 0 = visible icon | editor |

No other defines may be added without updating this table. A CI script (`Tools/check_shader_permutations.py`) checks that the table and `Shaders.cfg` agree.

### 6.3.4 ShaderLibrary

**`ShaderDefine`**: `Name` (string) and `Value` (int32, default 0).

**`ShaderLibrary`**

| Operation | Parameters | Returns | Behaviour |
|---|---|---|---|
| constructor | `nvrhi::IDevice* device`, `VirtualFileSystem* fileSystem` | | both non-owning; must outlive the library |
| `Get` | `std::string_view file`, `std::string_view entry`, `nvrhi::ShaderType type`, `std::span<const ShaderDefine> defines` (default empty) | `nvrhi::ShaderHandle` | loads `engine://Shaders/<file without .hlsl>_<entry>.spirv` (blob cached by file + entry) and extracts the permutation with `ShaderMake::FindPermutationInBlob`. Returns null on failure (missing blob or permutation), logged once per key. |
| `Reload` | none | | editor only: drops all cached blobs and shaders. `PipelineCache::Clear()` must follow. |

The cache key is the string `file|entry|NAME=V;NAME=V` with defines sorted by name. Shader debug names are set to the key.

### 6.3.5 PipelineCache and SamplerCache

**`GraphicsPipelineKey`**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `VertexShader` | `nvrhi::ShaderHandle` | null | |
| `PixelShader` | `nvrhi::ShaderHandle` | null | |
| `InputLayout` | `nvrhi::InputLayoutHandle` | null | null for fullscreen passes |
| `Topology` | `nvrhi::PrimitiveType` | `TriangleList` | |
| `State` | `nvrhi::RenderState` | NVRHI defaults | blend, depth-stencil and raster state |
| `BindingLayouts` | `std::array<nvrhi::BindingLayoutHandle, 2>` | null, null | set 0, set 1 |
| `FramebufferInfo` | `nvrhi::FramebufferInfo` | | attachment formats + sample count |

**`PipelineCache`**

| Operation | Parameters | Returns | Behaviour |
|---|---|---|---|
| constructor | `nvrhi::IDevice* device` | | |
| `GetGraphics` | `const GraphicsPipelineKey& key` | `nvrhi::GraphicsPipelineHandle` | creates on first use; null on failure (logged once per key) |
| `GetCompute` | `nvrhi::ShaderHandle shader`, `std::span<const nvrhi::BindingLayoutHandle> layouts` | `nvrhi::ComputePipelineHandle` | same caching and failure rule |
| `Clear` | none | | called after `ShaderLibrary::Reload`; pipelines are recreated lazily |

**`SamplerCache`**: one operation, `Get(const nvrhi::SamplerDesc& desc)` → `nvrhi::SamplerHandle`, keyed by a hash of every field of the desc.

- Keys are hashed field by field (`Hash::Combine` over every member, including all of `RenderState`) and compared with full equality.
- Pipelines are created lazily, and also **warmed** at scene load: `SceneRenderer::WarmPipelines(const RenderScene&)` creates the pipelines for every material permutation, pass and framebuffer used by the scene, so the first frame doesn't hitch.

### 6.3.6 Binding model

`space` N in HLSL = descriptor set N = index N in the pipeline's `bindingLayouts` array.

**Set 0, `ViewSet`** (one per view per frame; visibility = all stages):

| HLSL register | Resource | Type / format |
|---|---|---|
| `b0` | `ViewConstants` (§6.3.7) | volatile constant buffer, 800 B |
| `b1` | `ShadowConstants` (§6.3.7) | volatile constant buffer, 2016 B |
| `t0` | `Lights` | `StructuredBuffer<LightData>`, 1024 × 64 B |
| `t1` | `ClusterLightCounts` | `StructuredBuffer<uint>`, 3456 entries |
| `t2` | `ClusterLightIndices` | `StructuredBuffer<uint>`, 3456 × 128 entries |
| `t3` | `Instances` | `StructuredBuffer<InstanceData>` (§6.4.7) |
| `t4` | `CascadeShadowMap` | `Texture2DArray<float>`, D32 (read as R32_FLOAT), 4 layers |
| `t5` | `SpotShadowAtlas` | `Texture2D<float>`, D32 |
| `t6` | `PointShadowCubes` | `TextureCubeArray<float>`, D32, 4 cubes |
| `t7` | `SkyPrefiltered` | `TextureCube<float4>`, RGBA32F, `PrefilteredSize²` (default 256), `PrefilteredMipCount` mips (§6.7) |
| `t8` | `BrdfLut` | `Texture2D<float4>`, RGBA16_FLOAT, 256² (only `.rg` used; RG16F is not a guaranteed UAV format, §6.3.9) |
| `t9` | `AmbientOcclusion` | `Texture2D<float4>`, RGBA32_FLOAT (rgb = bent normal, a = visibility), full res; 1×1 white when AO is off |
| `t10` | `SkyRadiance` | `TextureCube<float4>`, RGBA32F, `RadianceSize²` (default 1024), full mip chain; used by the skybox |
| `t11` | `ExposureBuffer` | `StructuredBuffer<float>`, 4 entries (§6.10.3) |
| `t12` | `BloomChain[0]` | `Texture2D<float4>`, RGBA32_FLOAT, half the internal resolution (§6.10.2); read by the tonemap. A black 1×1 when the chain does not exist |
| `s0` | `LinearClamp` | min/mag/mip linear, address clamp |
| `s1` | `LinearWrap` | linear, wrap |
| `s2` | `PointClamp` | point, clamp |
| `s3` | `ShadowCompare` | linear min/mag, point mip, `ClampToEdge`, `reductionType = SamplerReductionType::Comparison`. NVRHI's Vulkan backend fixes the compare op to `VK_COMPARE_OP_LESS` (verified in `src/vulkan/vulkan-texture.cpp` at the pinned commit), so `SampleCmp` returns 1 when `reference < stored`: with reversed-Z, the receiver is **farther** from the light than the occluder, i.e. **shadowed**. Every shadow lookup therefore uses `ShadowTap(tex, coord, ref) = 1 − SampleCmpLevelZero(ShadowCompare, coord, ref)`, which returns *lit*. |

When a resource doesn't exist this frame (no sky, no shadows), a 1×1 dummy of the right dimension and format is bound: a black sky cube, depth 0.0 shadow textures, which read as "lit" because `ref < 0` is never true, white occlusion, and a BrdfLut of `(1, 0)` — the neutral split-sum pair, which makes the multiscatter energy compensation of §6.5.3 a no-op until the real table exists (§6.7.6). A dummy is bound and read, so its contents are always defined; an uninitialized image reads as whatever the allocator left behind.

`t0` to `t2` are not in that class. The light buffer and the two cluster lists are created with the
renderer and exist from the first frame, so binding a dummy there is not a fallback but a bug: it
zeroes every clustered light, and nothing but a test that compares a shadow against no shadow
(`Shadows: spot light casts`, 13 §13.3.2) would ever notice. The substitutes exist for the
per-frame resources that genuinely may not have been built.

**Set 1, `MaterialSet`** (one per `Material`, cached on it; visibility = pixel, plus vertex for Mask):

| Register | Resource |
|---|---|
| `b0` | `MaterialConstants` (§6.3.7), static constant buffer, 96 B |
| `t0` | `BaseColorMap`: RGBA8_SRGB (or White) |
| `t1` | `MetallicRoughnessMap`: RGBA8_UNORM or RGBA16_UNORM (04 `TextureFormat`), or White |
| `t2` | `NormalMap`: RGBA8_UNORM or RGBA16_UNORM, or FlatNormal = (0.5, 0.5, 1.0) |
| `t3` | `OcclusionMap`: RGBA8_UNORM or RGBA16_UNORM, or White |
| `t4` | `EmissiveMap`: RGBA8_SRGB (or White) |
| `s0`…`s4` | one sampler per texture slot, from that texture's `SamplerSettings` (04 §4.2.2). Filter `Nearest` → min/mag/mip point; `Linear` → min/mag/mip linear; `Anisotropic` → linear + `maxAnisotropy = MaxAnisotropy` (1..16). Wrap `Repeat` → `Wrap`, `ClampToEdge` → `Clamp`, `MirroredRepeat` → `Mirror`, per axis (U, V; W = U). Samplers are shared through `SamplerCache`. |

**Push constants** (graphics passes that draw meshes): `DrawConstants`, 8 bytes, declared in HLSL as a `[[vk::push_constant]]` constant buffer named `g_Draw`, and in the binding layout of set 0 as `nvrhi::BindingLayoutItem::PushConstants(2, 8)`. The Vulkan backend ignores the slot (the push-constant range is fixed at 0..size), but NVRHI's validation layer maps push constants onto the same (type, space, slot) key as constant buffers, so the slot must not collide with `b0` or `b1`; 2 follows them. Layout:

| Field | Type | Offset | Size | Meaning |
|---|---|---|---|---|
| `InstanceOffset` | uint32 | 0 | 4 | first `InstanceData` index of this draw; the shader reads `Instances[InstanceOffset + SV_InstanceID]` |
| `DrawFlags` | uint32 | 4 | 4 | bit 0: the material is double-sided (flip the normal on back faces); other bits 0 |

Draws always use `startInstance = 0` (DXC's `SV_InstanceID` then equals Vulkan's `InstanceIndex` with no base-instance ambiguity).

Two things the layout item alone does not cover, both found by the validation layer:

- **Every binding set must also carry `nvrhi::BindingSetItem::PushConstants(2, sizeof(DrawConstants))`.** The layout item reserves the range; the *set* item is what makes `setPushConstants` legal, and a set without it makes the call an error ("setPushConstants is only valid when a graphics ... state is set" is what a failed `setGraphicsState` reports next, which hides the real cause).
- **The layout item slot is the HLSL register number.** Set 0's SRVs are `t0`..`t12` at slots 0..12 and its samplers `s0`..`s3` at slots 0..3; set 1's are `t0`..`t4` and `s0`..`s4`. `BindingSetItem::Texture_SRV(slot, ...)` and `Sampler(slot, ...)` take that same number. `registerSpace` is 0 for set 0 and 1 for set 1, with `registerSpaceIsDescriptorSet = true`.

### 6.3.6.1 Resource states

NVRHI tracks a resource's state **per command list**, so a resource the device owns rather than a pass has to say once what state it lives in:

| Resource | How its state is declared |
|---|---|
| Mesh buffers (§6.4.2) | `initialState` + `keepInitialState` on the descriptor |
| `MaterialConstants`, `Instances` | `initialState = Common` + `keepInitialState` |
| The set-0 dummies and the built-in textures | `ICommandList::setPermanentTextureState(t, ShaderResource)` / `setPermanentBufferState(b, ShaderResource)` once, in `Renderer::Initialize` |
| `Depth`, `Normals` and every other attachment | nothing on the descriptor; the pass that owns them calls `beginTrackingTextureState` and then clears them (§6.6.2) |

`keepInitialState` must **not** be used with `initialState = Common` on a texture: NVRHI returns such a texture to `Common` when a command list closes, `Common` is `VK_IMAGE_LAYOUT_UNDEFINED`, and the barrier NVRHI records then trips its own assertion. Attachments instead have no initial state at all, and the pass that clears and writes them declares the prior state.

**Compute-pass layouts** are listed with each pass. Each compute pass has one set (`space0`), and its constants are a volatile constant buffer at `b0`.

### 6.3.7 Structures shared with shaders

**Rule:** every shared struct is a sequence of 16-byte rows. A row is one `float4`/`uint4`, or `float3` + one 4-byte scalar, or `float2` + `float2`, or four 4-byte scalars. Matrices are `float4x4` only. Under this rule HLSL cbuffer packing, D3D structured-buffer layout and std430 are identical. In C++ every struct is `struct alignas(16)` with `static_assert(sizeof(X) == N)` and `static_assert(offsetof(X, Field) == M)` for every field listed below (`Renderer/ShaderInterop.h`). HLSL definitions live in `Common/ShaderInterop.hlsli`. C++ uses `glm::vec4`/`glm::vec3`/`glm::vec2`/`glm::mat4`, `uint32_t` and `float`.

**`DirectionalLightGpu`**, 32 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `DirectionToLight` | float3 | normalised, world space, points **toward** the light (= entity +Z axis, i.e. −forward) |
| 12 | `ShadowIndex` | uint | 0 = uses the CSM; `0xFFFFFFFF` = unshadowed |
| 16 | `Radiance` | float3 | `Color × Intensity`, linear |
| 28 | `TanHalfAngularDiameter` | float | `tan(AngularDiameter / 2)` for PCSS |

**`ViewConstants`**, cbuffer `b0, space0`, 800 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `View` | float4x4 | world → view |
| 64 | `Projection` | float4x4 | §6.1.2 |
| 128 | `ViewProjection` | float4x4 | `Projection × View` |
| 192 | `InverseView` | float4x4 | |
| 256 | `InverseProjection` | float4x4 | |
| 320 | `InverseViewProjection` | float4x4 | |
| 384 | `CameraPosition` | float3 | world |
| 396 | `NearClip` | float | metres |
| 400 | `FarClip` | float | metres |
| 404 | `Time` | float | seconds since play start, wrapped with `fmod(t, 3600)` |
| 408 | `FrameIndex` | uint | `GraphicsDevice::GetFrameIndex()` |
| 412 | `Flags` | uint | bit 0 `HasSky`, bit 1 `AOEnabled`, bit 2 `ShadowsEnabled`, bit 3 `IsOrthographic` |
| 416 | `ViewportSize` | float2 | internal render size, pixels |
| 424 | `InverseViewportSize` | float2 | |
| 432 | `ClusterSliceScale` | float | §6.6.4 |
| 436 | `ClusterSliceBias` | float | §6.6.4 |
| 440 | `ClusterTileSizeX` | float | pixels |
| 444 | `ClusterTileSizeY` | float | pixels |
| 448 | `ClusterCountX` | uint | 16 |
| 452 | `ClusterCountY` | uint | 9 |
| 456 | `ClusterCountZ` | uint | 24 |
| 460 | `LightCount` | uint | entries used in `Lights` |
| 464 | `AmbientColor` | float3 | linear; used when there is no sky |
| 476 | `SkyIntensity` | float | `SkyLight.Intensity` |
| 480 | `SkyRotationCos` | float | `cos(−Rotation)` |
| 484 | `SkyRotationSin` | float | `sin(−Rotation)` |
| 488 | `PrefilteredMaxMip` | float | `PrefilteredMipCount − 1` (5 for the default 256²) |
| 492 | `DirectionalLightCount` | uint | 0..4 |
| 496 | `DirectionalLights[4]` | DirectionalLightGpu ×4 | ends at 624 |
| 624 | `SkySH[9]` | float4 ×9 | rgb = coefficient `C_lm` (§6.7.4), a unused; ends at 768 |
| 768 | `ViewRayScale` | float2 | perspective: `(tan(fovX/2), tan(fovY/2))`; orthographic: `(halfWidth, halfHeight)` in metres |
| 776 | `DebugView` | uint | §6.17 |
| 780 | `SkyboxBlur` | float | `SkyLight.SkyboxBlur`, 0..1 (§6.6.6) |

**`LightData`**, `StructuredBuffer` element, 64 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `Position` | float3 | world |
| 12 | `Range` | float | metres (> 0) |
| 16 | `Radiance` | float3 | `Color × Intensity` |
| 28 | `SourceRadius` | float | metres |
| 32 | `Direction` | float3 | spot only: direction the spot points (entity −Z), normalised |
| 44 | `CosOuterAngle` | float | spot only: `cos(OuterAngle)` |
| 48 | `CosInnerAngle` | float | spot only: `cos(InnerAngle)` |
| 52 | `Type` | uint | 0 = Point, 1 = Spot |
| 56 | `ShadowIndex` | uint | index into `SpotShadows` (spot) or `PointShadows` (point); `0xFFFFFFFF` = none |
| 60 | `InverseRangeSquared` | float | `1 / Range²` |

**`SpotShadowGpu`**, 96 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `ViewProjection` | float4x4 | world → spot clip |
| 64 | `AtlasScaleOffset` | float4 | `atlasUV = tileUV * xy + zw` |
| 80 | `NearClip` | float | metres |
| 84 | `FarClip` | float | = `Range` |
| 88 | `LightSizeUV` | float | `(2 × SourceRadius) / (2 × tan(fov/2))`: light size over the frustum width at distance 1 |
| 92 | `TanHalfFov` | float | `tan(fov / 2)` of the spot shadow projection; the tile resolution is `AtlasScaleOffset.x × SpotAtlasResolution` |

**`PointShadowGpu`**, 32 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `Position` | float3 | world |
| 12 | `NearClip` | float | metres |
| 16 | `FarClip` | float | = `Range` |
| 20 | `SourceRadius` | float | metres |
| 24 | `CubeIndex` | uint | 0..3 in `PointShadowCubes` |
| 28 | `TexelAngle` | float | `2 / faceResolution`: texel size at unit distance |

**`ShadowConstants`**, cbuffer `b1, space0`, 2016 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `CascadeViewProjection[4]` | float4x4 ×4 | world → cascade clip; ends at 256 |
| 256 | `CascadeSplits` | float4 | far linear depth of each cascade, metres |
| 272 | `CascadeTexelWorldSize` | float4 | metres per shadow texel, per cascade |
| 288 | `CascadeDepthRange` | float4 | `far − near` of each cascade projection, metres |
| 304 | `ShadowDistance` | float | metres |
| 308 | `ShadowFadeStart` | float | `0.9 × ShadowDistance` |
| 312 | `DirectionalNormalBias` | float | texels |
| 316 | `DirectionalConstantBias` | float | normalised cascade depth (component `ShadowBias`) |
| 320 | `CascadeCount` | uint | 1..4 |
| 324 | `BlockerSampleCount` | uint | §6.10.6 |
| 328 | `FilterSampleCount` | uint | §6.10.6 |
| 332 | `MaxPenumbraTexels` | float | 16 |
| 336 | `CascadeResolution` | float | texels |
| 340 | `SpotAtlasResolution` | float | texels |
| 344 | `SpotShadowCount` | uint | |
| 348 | `PointShadowCount` | uint | |
| 352 | `SpotShadows[16]` | SpotShadowGpu ×16 | ends at 1888 |
| 1888 | `PointShadows[4]` | PointShadowGpu ×4 | ends at 2016 |

**`InstanceData`**, `StructuredBuffer` element, 128 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `World` | float4x4 | object → world |
| 64 | `NormalRow0` | float4 | xyz = row 0 of `transpose(inverse(float3x3(World)))`, w = 0 |
| 80 | `NormalRow1` | float4 | row 1 |
| 96 | `NormalRow2` | float4 | row 2 |
| 112 | `PickId` | uint | index into `RenderScene::PickIdToEntity`; 0 = not pickable |
| 116 | `Flags` | uint | bit 0 `ReceiveShadows` |
| 120 | `Padding` | uint2 | 0 |

In the shader: `worldNormal = normalize(float3(dot(NormalRow0.xyz, n), dot(NormalRow1.xyz, n), dot(NormalRow2.xyz, n)))`.

**`MaterialConstants`**, cbuffer `b0, space1`, 96 B:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `BaseColorFactor` | float4 | linear RGBA |
| 16 | `EmissiveFactor` | float3 | linear |
| 28 | `EmissiveStrength` | float | ≥ 0 |
| 32 | `Metallic` | float | 0..1 |
| 36 | `Roughness` | float | perceptual, 0..1 |
| 40 | `NormalScale` | float | |
| 44 | `OcclusionStrength` | float | 0..1 |
| 48 | `AlphaCutoff` | float | 0..1 |
| 52 | `Flags` | uint | bit 0 Unlit, bit 1 DoubleSided, bits 2–3 AlphaMode (0 Opaque, 1 Mask, 2 Blend) |
| 56 | `Padding` | float2 | 0 |
| 64 | `UVTransform0` | float4 | `(m00, m01, m02, 0)`: `u' = dot(xyz, float3(u, v, 1))` |
| 80 | `UVTransform1` | float4 | `(m10, m11, m12, 0)`: `v' = dot(xyz, float3(u, v, 1))` |

`MaterialConstants` is filled on the CPU by `BuildUVTransform(offset, rotationRadians, scale)`, which computes the 3×3 matrix `T × R × S` exactly as defined by the `KHR_texture_transform` specification (§6.19). The Khronos `TextureTransformTest` sample is its conformance golden image (§6.18).

**`ClusterAABB`**, 32 B: `float4 Min` (xyz view-space, w = 0), `float4 Max`.

All other per-pass constant structs (`GTAOConstants`, `BloomConstants`, `ExposureConstants`, `TonemapConstants`, `IblConstants`, `OverlayConstants`) are defined with the pass that uses them, under the same rules. The editor grid (§6.12.4) reads only `ViewConstants` and has no constant struct of its own.

### 6.3.8 Common HLSL helpers (`Common/*.hlsli`)

| File | Contents |
|---|---|
| `ShaderInterop.hlsli` | all structs of §6.3.7 |
| `Bindings.hlsli` | set 0 and set 1 declarations of §6.3.6 |
| `Permutations.hlsli` | define names |
| `Math.hlsli` | `PI = 3.14159265358979`, `Square`, `Pow5`, `Luminance(rgb) = dot(rgb, float3(0.2126, 0.7152, 0.0722))`, `InterleavedGradientNoise(float2 pixel) = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))))` (Jimenez 2014), `VogelDiskSample(i, n, phi)` (§6.8.4), `Hammersley(i, n)` (§6.7.5), `LinearizeDepthPerspective(d, n, f)`, `LinearizeDepthOrtho(d, n, f)` |
| `Octahedral.hlsli` | `OctEncode`, `OctDecode` (§6.6.3) |
| `Cube.hlsli` | `CubeTexelToDirection`, the face table of §6.1.4 |
| `Brdf.hlsli` | §6.5.4 |
| `Lighting.hlsli` | light loops, shadows, IBL |
| `Fullscreen.hlsli` | `FullscreenVS` |
| `ColorSpace.hlsli` | `LinearToSrgb`, `SrgbToLinear` (§6.10.5) |

### 6.3.9 Permitted UAV formats

Only formats that Vulkan guarantees for storage images without `shaderStorageImageExtendedFormats`: `rgba32f`, `rgba16f`, `r32f`, `rgba8` (UNORM), `rgba8_snorm`, `r32ui`, `r32i`, `rgba32ui`, `rgba16ui`, `rgba8ui`. In particular, **R8, RG16F and R11G11B10 are never UAVs**; such data is written through a render target or stored in one of the formats above.

For a **typed** UAV (`RWTexture2D<float4>` and friends) the format is part of the
declaration: the SPIR-V carries one image type per declared element type, so
`RWTexture2D<float4>` is `R32G32B32A32_SFLOAT` and `half4` is `R16G16B16A16_SFLOAT`,
and a view of any other format makes every load and store read undefined values
(`VUID-RuntimeSpirv-ImageFormatStorage-06714`, reported per access by the validation
layers). A typed UAV therefore writes an image of exactly its own format. The engine's
IBL chain (§6.7.2) writes through a typed UAV, so its images are `RGBA32_FLOAT` — a
format Vulkan guarantees for storage images, and one whose range a real HDRI's clamped
fireflies need anyway. `RWStructuredBuffer`, `RWBuffer` and `RWByteAddressBuffer` are
not images and are unaffected; they may bind an image only as a buffer view, which
nvrhi does not expose.

`copyTexture` may not change an image's format either, so every image in such a chain
shares one format from the first writer to the last reader. The cost is stated here
rather than left to the reader: a `RadianceCube` is RGBA32F, which is 8 B per texel
instead of 4, so its full chain is `16/3 · R² · 8 B` (22 MB at the default R = 1024)
rather than 11 MB. It is written once per environment map, read every frame at one
texel per sky pixel, and the same bytes hold a firefly-clamped 0..64 radiance either
way.

## 6.4 Meshes and draw submission

### 6.4.1 Vertex format

There are two vertex streams, so depth-only passes fetch only positions:

| Stream (binding) | Attribute | Semantic | Format | Offset | Stride |
|---|---|---|---|---|---|
| 0 | Position | `POSITION` | `RGB32_FLOAT` | 0 | 12 |
| 1 | Normal | `NORMAL` | `RGB32_FLOAT` | 0 | 36 |
| 1 | Tangent (xyz, w = handedness ±1) | `TANGENT` | `RGBA32_FLOAT` | 12 | 36 |
| 1 | UV0 | `TEXCOORD0` | `RG32_FLOAT` | 28 | 36 |

- Indices are `uint32` (`nvrhi::Format::R32_UINT`), triangle lists only.
- Tangents are used exactly as stored: the renderer never generates or re-orthogonalises them. Imported meshes carry mikktspace tangents (04 §4.4.4); built-in meshes carry analytic tangents with `w = +1` (04 §4.9), which the renderer accepts as-is.
- Two `nvrhi::InputLayout`s exist:
  - `PositionOnly` (stream 0): shadow Opaque;
  - `Full` (streams 0 + 1): everything else, including shadow Mask and the prepass, because the prepass writes normals.
- **The order of the attributes in the layout is what maps to a SPIR-V location**, not the order of the declarations in HLSL: DXC numbers `VertexInput` locations by declaration order, while NVRHI's Vulkan backend numbers them by the order of the `nvrhi::VertexAttributeDesc`s passed to `createInputLayout`. `Full` therefore lists Position, Normal, **UV0**, Tangent — locations 0, 1, 2, 3 — so `TEXCOORD0` is location 2 and `TANGENT` is location 3 in every shader. Offsets and strides are as in the table above.
- A pass whose vertex shader does not read every attribute of `Full` makes the validation layer report `WARNING-Shader-OutputNotConsumed` for the locations it ignores (the prepass reads Position and Normal, so location 3 is unused). It is a warning about an unused input, not an error, and it is the accepted cost of one layout for every pass; nothing is disabled to hide it.

### 6.4.2 Mesh (GPU side)

`Mesh`, `Submesh`, `AABB` and `VertexAttributes` are declared in [04-AssetSystem.md §4.2.2](04-AssetSystem.md). The renderer uses:
- `GetPositionBuffer()`, `GetAttributeBuffer()`, `GetIndexBuffer()`;
- `GetSubmeshes()`;
- `GetDefaultMaterials()`, where index i belongs to submesh i;
- `GetBounds()` and each `Submesh::LocalBounds`.

**Buffer creation** (`MeshGpu::Upload(GraphicsDevice&, Mesh&)`, called by `AssetSerializer` on the main thread after the CPU blob is decoded):

| Buffer | `nvrhi::BufferDesc` |
|---|---|
| position | `byteSize = 12 × VertexCount`, `isVertexBuffer = true`, `initialState = VertexBuffer`, `keepInitialState = true`, `debugName = "<asset path>/Positions"` |
| attribute | same, `36 × VertexCount` |
| index | `isIndexBuffer = true`, `4 × IndexCount` |

- Data is written with `GraphicsDevice::GetUploadCommandList()` (§6.4.7).
- **Validation before upload**, failing with `ErrorCode::ValidationFailed` (§3.1.3 of [03-CoreSystems.md](03-CoreSystems.md) is the normative list; there is no `ErrorCode::InvalidData`) and the error asset (`Cube`, 04 §4.8): vertex count > 0, every index < vertex count, every `IndexCount % 3 == 0`, submesh ranges inside the buffers, no NaN/Inf positions.

### 6.4.3 RenderScene (the extraction output)

`RenderScene` and its parts are plain data, filled on the main thread by extraction (§6.4.4) and read by `SceneRenderer::Render`. Pointers are **non-owning** and valid for the frame (§6.1.6).

**`DebugViewMode`** (uint32): `Lit` = 0, `Normals` = 1, `AmbientOcclusion` = 2, `ShadowCascades` = 3, `Overdraw` = 4, `Wireframe` = 5 (§6.17).

**`RenderCamera`**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `View` | mat4 | identity | |
| `Projection` | mat4 | identity | built with `Math::*ReversedZ` (§6.1.2) |
| `Position` | vec3 | (0, 0, 0) | world |
| `Forward` | vec3 | (0, 0, −1) | world, unit |
| `IsOrthographic` | bool | false | |
| `VerticalFov` | float | 1.0471976 | radians (60°) |
| `OrthographicHeight` | float | 10 | metres |
| `NearClip` | float | 0.1 | metres |
| `FarClip` | float | 1000 | metres |
| `AspectRatio` | float | 16 / 9 | width / height |
| `ClearColor` | vec4 | (0.1, 0.1, 0.1, 1) | linear; used when there is no skybox |

**`MeshItemFlags`** (uint8 bit set): `MeshItemCastShadows` = bit 0, `MeshItemReceiveShadows` = bit 1, `MeshItemMirrored` = bit 2 (set when `determinant(mat3(World)) < 0`).

**`RenderMeshItem`**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `MeshAsset` | `const Mesh*` | null | |
| `SubmeshIndex` | uint32 | 0 | |
| `MaterialAsset` | `const Material*` | null | never null after extraction (§6.4.4) |
| `World` | mat4 | identity | |
| `PickId` | uint32 | 0 | frame-local id; 0 = not pickable |
| `Flags` | uint8 | CastShadows \| ReceiveShadows | `MeshItemFlags` |

**`RenderDirectionalLight`** (every field is always written by extraction)

| Field | Type | Meaning |
|---|---|---|
| `DirectionToLight` | vec3 | normalised, world |
| `Color` | vec3 | linear |
| `Intensity` | float | ≥ 0 |
| `CastShadows` | bool | |
| `ShadowDistance` | float | metres, 1..1000 |
| `CascadeCount` | uint32 | 1..4 |
| `AngularDiameter` | float | radians, from `DirectionalLightComponent::LightSize` (degrees); 0 = hard shadows |
| `ShadowBias` | float | normalised light-space depth of the cascade (component `ShadowBias`) |
| `NormalBias` | float | shadow-map texels (component `NormalBias`) |

**`RenderPointLight`**: `Position` (vec3), `Color` (vec3, linear), `Intensity` (float), `Range` (float, metres), `SourceRadius` (float, metres), `CastShadows` (bool).

**`RenderSpotLight`**: `Position` (vec3), `Direction` (vec3, unit), `Color` (vec3, linear), `Intensity` (float), `Range` (float, metres), `InnerAngle` and `OuterAngle` (float, radians, half-angles), `SourceRadius` (float, metres), `CastShadows` (bool).

**`RenderEnvironment`**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Map` | `const EnvironmentMap*` | null | null = no sky |
| `Intensity` | float | 1 | |
| `Rotation` | float | 0 | radians, yaw |
| `ShowSkybox` | bool | true | |
| `SkyboxBlur` | float | 0 | 0..1 |
| `AmbientColor` | vec3 | (0, 0, 0) | `SceneSettings.AmbientColor`, linear |

**`RenderPostProcess`** (copied from `PostProcessComponent`, chapter 05, with units converted)

| Field | Type | Default | Unit |
|---|---|---|---|
| `Exposure` | `ExposureMode` | `Auto` | |
| `ExposureCompensation` | float | 0 | EV |
| `ManualExposure` | float | 0 | EV |
| `AdaptationSpeed` | float | 1.5 | 1/s |
| `Bloom` | bool | true | |
| `BloomIntensity` | float | 0.04 | |
| `AmbientOcclusion` | bool | true | |
| `AORadius` | float | 0.5 | metres |
| `AOIntensity` | float | 1 | |
| `ToneMapper` | `Tonemapper` | `ACES` | |
| `AA` | `AntiAliasing` | `FXAA` | |
| `Vignette` | float | 0 | |

**`RenderWorldText`**

| Field | Type | Meaning |
|---|---|---|
| `FontAsset` | `const Font*` | |
| `Text` | string | UTF-8 |
| `World` | mat4 | entity world matrix |
| `WorldSize` | float | metres, line height (`TextComponent::WorldSize`) |
| `Billboard` | bool | `TextComponent::Billboard` |
| `Color` | vec4 | linear |
| `Anchor` | `TextAnchor` | which point of the text block sits at the entity origin |
| `Alignment` | `TextAlignment` | |
| `PickId` | uint32 | |

**`RenderScene`**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Camera` | `RenderCamera` | | |
| `Meshes` | vector of `RenderMeshItem` | empty | |
| `DirectionalLights` | vector of `RenderDirectionalLight` | empty | at most 4 are used; the first with `CastShadows` owns the CSM |
| `PointLights` | vector of `RenderPointLight` | empty | |
| `SpotLights` | vector of `RenderSpotLight` | empty | |
| `Environment` | `RenderEnvironment` | | |
| `PostProcess` | `RenderPostProcess` | | |
| `WorldTexts` | vector of `RenderWorldText` | empty | |
| `PickIdToEntity` | vector of `UUID` | empty | index 0 = invalid (UUID 0) |
| `DebugView` | `DebugViewMode` | `Lit` | |
| `DeltaTime` | float | 0 | unscaled seconds (exposure adaptation, debug line lifetimes) |
| `Time` | double | 0 | seconds |
| `ResetTemporalState` | bool | false | true on scene start or a camera cut: auto exposure snaps (§6.10.3) |

Operation `RenderScene::Clear()` clears every vector and keeps its capacity.

### 6.4.4 Extraction (`Scene::BuildRenderScene`, main thread)

It runs after `TransformSystem::Update` (chapter 05 §5.8, step 10). For edit-mode viewports it runs in `OnUpdateEditor`. Steps:

1. **Camera.**
   - With an editor override, use it.
   - Otherwise use the first active entity (creation order) with `CameraComponent.Primary == true`.
   - If none exists: `Camera` stays default, and `SceneRenderer` clears the output to black and draws the overlay text `"No active camera"` centred (24 logical px, white). Logged once per scene at Warn, tag `Renderer`.
   - `View = inverse(WorldTransform)` with the scale removed. `Forward` = −Z of the world rotation.
   - Projection via §6.1.2; `aspect` = output width / height.
   - Field conversion: `FieldOfView` degrees → radians, clamped [1°, 179°]; `NearClip` clamped ≥ 0.001; `FarClip` clamped ≥ `NearClip + 0.01`.
   > **NOTE (implementation, M10.12).** A frame from a camera that is not the scene's
   > primary one is `Scene::SetRenderCamera(RenderScene&, Entity)` (11-AgentControl.md
   > §11.4.12's `viewport.screenshot` names one): it re-runs step 1 for that entity and
   > step 5 for its own `PostProcessComponent`, keeping the target's aspect. It returns
   > false, changing nothing, when the entity has no `CameraComponent`.

2. **Meshes.** For each active entity with `MeshComponent` + `WorldTransformComponent` whose `Mesh` handle resolves to a loaded `Mesh`:
   - if `World` has a NaN/Inf element, skip the entity (Warn once per entity UUID);
   - otherwise, for each submesh `i`, the material is the first of these that resolves:
     1. `Materials[i]` if that slot exists and its handle is non-null;
     2. `Mesh.GetDefaultMaterials()[i]` if non-null;
     3. built-in `DefaultLit`.

     A non-null handle that fails to resolve gives `ErrorMaterial` (magenta), with a Warn once per handle.
   - Flags come from `CastShadows`/`ReceiveShadows`, plus `MeshItemMirrored` when `determinant(glm::mat3(World)) < 0`. `PickId` = index of the entity's UUID in `PickIdToEntity`, added once per entity.
3. **Lights.**
   - Entities that are inactive or have `Intensity ≤ 0` are skipped.
   - Directional lights: the first 4 in creation order. `DirectionToLight` = the world rotation applied to (0, 0, 1). `AngularDiameter = radians(LightSize)`. `ShadowBias`, `NormalBias`, `ShadowDistance` and `CascadeCount` are copied unchanged.
   - Point and spot lights: all of them (culled and capped in §6.6.4). Spot `Direction` = world rotation × (0, 0, −1); angles converted to radians; `OuterAngle` clamped [1°, 80°]; `InnerAngle` clamped [0, OuterAngle − 0.5°].
4. **Environment.** The first active `SkyLightComponent` whose `Environment` resolves. A null or invalid handle means `Map = nullptr`, so ambient comes from `AmbientColor`.
5. **PostProcess.** From the active camera entity's `PostProcessComponent`, or defaults if it is absent.
6. **World texts.** From active entities with `TextComponent.Space == World`, copying `Text`, `Font` (or `DefaultFont`), `WorldSize`, `Billboard`, `Color`, `Anchor` and `Alignment`.
7. `DebugView` comes from the editor viewport setting (the runtime is always `Lit`).

### 6.4.5 Frustum culling

- **Planes** are extracted from `ViewProjection` (Gribb & Hartmann 2001), adapted to reversed-Z and the [0, 1] depth range. With `row(i) = (M[0][i], M[1][i], M[2][i], M[3][i])`:

  | Plane | Formula |
  |---|---|
  | left | `row3 + row0` |
  | right | `row3 − row0` |
  | top/bottom | `row3 ± row1` |
  | near | `row3 − row2` (depth ≤ 1) |
  | far | `row2` (depth ≥ 0) |

  Each plane `(n, d)` is normalised by `|n|`.
- **World AABB of a submesh** (Arvo 1990): `c' = World × c`, `e'_i = Σ_j |World[j][i]| × e_j`, where c and e are the local centre and half-extent.
- **Test:** outside if `dot(n, c') + d < −dot(abs(n), e')` for any plane. Otherwise the submesh is visible (intersecting counts as visible).
- The same function culls shadow casters against each cascade, spot frustum and cube face (§6.8).
- Counters are kept in `RendererStats` (§6.15) for the main view: `CulledSubmeshes`, `VisibleSubmeshes`, and `CulledObjects` (mesh entities, identified by `PickId`, all of whose submeshes were culled).

### 6.4.6 Sorting and automatic instancing

- **Opaque and masked items** get a 64-bit sort key:

  | Bits | Field |
  |---|---|
  | 63–62 | `AlphaMode` (0 Opaque, 1 Mask) |
  | 61 | `Mirrored` (`MeshItemMirrored`) |
  | 60–48 | `PipelineId` (13 bits, dense id of the forward pipeline variant from `PipelineCache`) |
  | 47–32 | frame-local material id (16 bits) |
  | 31–16 | frame-local mesh id (16 bits) |
  | 15–0 | `SubmeshIndex` (16 bits) |

  **Frame-local ids:** `SceneRenderer` keeps two `std::unordered_map<const void*, uint16_t>`, one for materials and one for meshes, cleared each frame. The first time an asset pointer is seen this frame it gets the next id (0, 1, 2, ...). If a frame contains more than 65,536 distinct materials or meshes, the overflowing ones all get id 65535 and are drawn unbatched (Warn once per second).
- **Mirrored items** (negative-determinant world matrix, e.g. a scale of −1 on one axis) flip their winding. They use a pipeline variant whose `RasterState::frontCounterClockwise` is inverted. `Mirrored` is part of `GraphicsPipelineKey::State` and of the sort key, so mirrored and normal items never share a batch. Shadow caster lists apply the same rule.
- Items are sorted ascending (`std::sort` over a vector of `{uint64_t key, uint32_t itemIndex}`).
- **Batching:** walk the sorted list. A new batch starts when (mirrored, material, mesh, submesh) changes. Each batch = `{ firstInstance, instanceCount, submesh, material, mesh }`. Instance data is written in sorted order, so a batch's instances are contiguous. Each batch is one `drawIndexed`: `indexCount = submesh.IndexCount`, `instanceCount`, `startIndexLocation = submesh.IndexOffset`, `baseVertexLocation = submesh.VertexOffset`, `startInstanceLocation = 0`, with push constant `InstanceOffset = firstInstance`.
- **Transparent (Blend) items:** key = distance from the camera to the world AABB centre, sorted **back to front** (descending). One draw per item, no batching.
- **Shadow caster lists** (per cascade/light/face):
  - Opaque items sort by (mesh, submesh) only, since the material is irrelevant for depth, which gives larger batches.
  - Mask items sort by (material, mesh, submesh).
  - Blend items are excluded.
- Everything happens on the main thread. Lists are member `std::vector`s of `SceneRenderer`, cleared every frame with their capacity kept.

### 6.4.7 Per-frame GPU data and upload

| Buffer | Type | Size | Written |
|---|---|---|---|
| `ViewConstants` | volatile CB | 800 B | `writeBuffer` once per view per frame (main view, each cascade/spot/cube face writes its own `ShadowViewConstants` instead) |
| `ShadowViewConstants` | volatile CB | `float4x4 ViewProjection; float4 Params` = 80 B (`Params.x` = 1 if the view is a reflected cube face) | before each shadow view |
| `ShadowConstants` | volatile CB | 2016 B | once per frame |
| `Lights` | structured buffer | 1024 × 64 B = 64 KB | `writeBuffer` of `LightCount × 64` B once per frame |
| `Instances` | structured buffer | capacity starts at 16,384 × 128 B = 2 MB | `writeBuffer` once per frame with every view's instances, concatenated: main view first, then shadow views |
| `ClusterAABBs` | structured buffer (UAV + SRV) | 3456 × 32 B | GPU-written (§6.6.4) |
| `ClusterLightCounts` / `ClusterLightIndices` | structured buffer (UAV + SRV) | 3456 × 4 B / 3456 × 128 × 4 B (1.77 MB) | GPU-written |
| `RendererFeedback` | structured `uint[4]` + staging copy | 16 B | GPU-written; read back 2 frames later (§6.6.4) |

- **Volatile constant buffers** (`isVolatile = true`, `isConstantBuffer = true`) must set `maxVersions` on Vulkan (verified in `nvrhi.h`). Every `writeBuffer` consumes one version until the GPU finishes with it. Values:
  - `ViewConstants`: `maxVersions = 16` (one write per view per frame, 2 frames in flight, headroom for editor thumbnails);
  - `ShadowConstants`: 8;
  - `ShadowViewConstants`: 128 (≤ 4 cascades + 16 spot tiles + 24 cube faces = 44 writes per frame × 2 frames);
  - per-pass compute constants: 16, which covers §6.9.1's seven AO writes per frame
    over two frames in flight;
  - `BloomConstants`: 32, because §6.10.2's chain writes `2L - 1` times a frame --
    one downsample per level plus one upsample per level below the last -- which is
    11 writes at the deepest allowed chain of L = 6, so 22 versions are live at once
    across two frames in flight.
- **Instance capacity:** when the frame needs more instances than the capacity, the buffer is recreated at double size, up to 1,048,576 instances (128 MB). Beyond that, extra items are dropped and `BS_CORE_ERROR_TAG("Renderer", "Instance limit (1048576) exceeded; {} draws dropped", n)` is logged once per second.
- **Upload mechanics:** `nvrhi::ICommandList::writeBuffer` copies through NVRHI's internal upload ring. Copies run in command order on the single queue, so frame N+1's copy cannot overtake frame N's draws, and one buffer instance per resource is enough.
- **A volatile constant buffer is written on the command list that binds it**, not on `GetUploadCommandList()`. NVRHI records volatile writes per command list (`m_VolatileBufferStates`) and rejects a binding of a volatile buffer the current list has not written; the engine's own §6.1.7 rule that only the main thread records command lists makes this a one-line change of list, not a threading problem.
- **Static data** (mesh buffers, material constants, textures) is uploaded at creation and when it changes. Each upload uses `GraphicsDevice::GetUploadCommandList()`: opened, written, closed and executed immediately, without waiting.
- **A texture leaves the upload command list in `ShaderResource`.** NVRHI tracks resource states per command list and forgets them when the list ends, so a texture written by an upload and sampled by a later list -- the frame that first draws the mesh using it -- would find no state to transition from and bind an image still in the transfer layout, which samples as black. `TextureGpu::Create` therefore creates the image with `keepInitialState` and `initialState = ShaderResource` and barriers the written chain into that state before the upload list ends (the same contract the IBL cubes follow).
- **Upload budget:** the editor finalises imported assets at most 64 MB of uploads per frame, deferring the rest to the next frame. Runtime scene preload has no budget.

## 6.5 Material model (PBR, metallic-roughness)

The parameters mirror glTF 2.0 so imports are lossless. `MaterialParameters`, the `.mat` JSON format, ranges and clamping are defined in [04-AssetSystem.md §4.2.2](04-AssetSystem.md). Missing or failed map textures resolve per 04 §4.8: `Checker` for `BaseColorMap`/`EmissiveMap`, `FlatNormal` for `NormalMap`, `White` for the others. **A null map handle** binds the neutral built-in: `White` for base colour, metallic-roughness, occlusion and emissive maps, `FlatNormal` for the normal map. Either way the shader has no branches on map presence.

### 6.5.1 MaterialRenderData (renderer-owned GPU data of a `Material`)

`Material` (04 §4.2.2) owns a `Scope<MaterialRenderData>`, an opaque type defined here in `Renderer/MaterialRenderData.h`, with these fields:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `ConstantBuffer` | `nvrhi::BufferHandle` | null | `MaterialConstants`, 96 B, static (not volatile), `initialState = ConstantBuffer` |
| `BindingSet` | `nvrhi::BindingSetHandle` | null | set 1 (§6.3.6) |
| `Textures` | `std::array<const Texture2D*, 5>` | all null | non-owning: the resolved textures bound in t0..t4 (built-ins when absent) |
| `TextureVersions` | `std::array<uint32_t, 5>` | all 0 | `Asset::GetVersion()` of each bound texture when the set was built |
| `MaterialVersion` | uint32 | 0 | `Material::GetVersion()` when built |
| `PipelineFlags` | `MaterialPipelineFlags` | all clear | `AlphaMode` (2 bits), `Unlit`, `DoubleSided` |

**`Renderer::PrepareMaterial(GraphicsDevice& device, Material& material)` → `MaterialRenderData&`** (main thread). `SceneRenderer` calls it for every material in the frame before recording.
1. If `Material::GetRenderData()` is null, build the data: create the constant buffer, fill it, create the binding set.
2. Otherwise, if `MaterialVersion != Material::GetVersion()` or any bound texture's current version differs from `TextureVersions` (texture hot reload), rebuild: rewrite the constant buffer contents with `writeBuffer` and recreate the binding set.
3. Return the data.

`MaterialConstants` is filled from `MaterialParameters` as follows:
- `BaseColorFactor = BaseColor`;
- `EmissiveFactor = Emissive`, and `EmissiveStrength` is copied;
- `Metallic`, `Roughness`, `NormalScale`, `OcclusionStrength` and `AlphaCutoff` are copied;
- `Flags` from `Shading`, `DoubleSided` and `Alpha`;
- the UV rows from `BuildUVTransform(UVOffset, radians(UVRotation), UVScale)`.

**Runtime material instances** (Lua `Mesh:GetMaterialInstance`, chapter 09) are ordinary `Material` objects with handle 0, never registered with the asset manager. They own their own `MaterialRenderData` and are rendered exactly like assets.

**Pipeline state per material:**

| AlphaMode | Prepass | Forward depth | Forward blend | Cull |
|---|---|---|---|---|
| Opaque | yes (writes depth + normal) | test `GreaterOrEqual`, no write | off | Back (None if `DoubleSided`) |
| Mask | yes, with `clip(alpha − cutoff)` | test `GreaterOrEqual`, no write | off | same |
| Blend | no | test `GreaterOrEqual`, no write | premultiplied: `src = One`, `dst = OneMinusSrcAlpha` (colour and alpha); the shader outputs `rgb × alpha` | same |

The forward pass uses `GreaterOrEqual` rather than `Equal` after the prepass. It gives identical results for bit-exact depths and tolerates tiny differences, because both passes use the same vertex function `TransformPosition()` with `precise` on the position computation.

### 6.5.2 Surface evaluation (pixel shader, in order)

1. `uv = float2(dot(UVTransform0.xyz, float3(uv0, 1)), dot(UVTransform1.xyz, float3(uv0, 1)))`.
2. `baseColor = BaseColorFactor × BaseColorMap.Sample(s0, uv)` (the texture is sRGB-decoded by the hardware).
3. Mask: `clip(baseColor.a − AlphaCutoff)`. Blend: `alpha = baseColor.a`. Opaque: `alpha = 1`.
4. `mr = MetallicRoughnessMap.Sample(s1, uv)`; `metallic = Metallic × mr.b`; `perceptualRoughness = clamp(Roughness × mr.g, 0.045, 1.0)`; `alphaR = perceptualRoughness²`.
5. **Normal.**
   - `N = normalize(interpolated world normal)`. If `DoubleSided` and `!isFrontFace`, `N = −N`.
   - `T = normalize(interpolated tangent.xyz)`; `B = tangent.w × cross(N, T)`. The bitangent is computed per pixel, as MikkTSpace requires.
   - `t = NormalMap.Sample(s2, uv).xyz × 2 − 1`; `t.xy *= NormalScale`; `N = normalize(T × t.x + B × t.y + N × t.z)`.
   - The normal map always runs, since the default FlatNormal gives (0, 0, 1).
6. `ao = lerp(1, OcclusionMap.Sample(s3, uv).r, OcclusionStrength)`.
7. `emissive = EmissiveFactor × EmissiveStrength × EmissiveMap.Sample(s4, uv).rgb`.
8. `diffuseColor = baseColor.rgb × (1 − metallic)`; `F0 = lerp(0.04, baseColor.rgb, metallic)`.
9. Unlit: `output = baseColor.rgb + emissive` and stop.

### 6.5.3 BRDF (`Common/Brdf.hlsli`)

With `NoV = max(dot(N, V), 1e-4)`, `NoL = saturate(dot(N, L))`, `NoH = saturate(dot(N, H))`, `VoH = saturate(dot(V, H))`, `H = normalize(V + L)`, `α = alphaR`:

| Term | Formula |
|---|---|
| `D_GGX(NoH, α)` | `α² / (π · (NoH² · (α² − 1) + 1)²)` |
| `V_SmithGGXCorrelated(NoV, NoL, α)` | `0.5 / (NoL · sqrt(NoV² · (1 − α²) + α²) + NoV · sqrt(NoL² · (1 − α²) + α²))` |
| `F_Schlick(VoH, F0)` | `F0 + (1 − F0) · (1 − VoH)⁵` |
| `energyCompensation` | `1 + F0 · (1 / (dfg.x + dfg.y) − 1)`, with `dfg` from the LUT at (NoV, perceptualRoughness), §6.7.6 |
| `Fr` (specular lobe) | `D · V · F · energyCompensation` |
| `Fd` (diffuse lobe) | `diffuseColor / π` |
| `direct(L)` | `(Fd + Fr) · radiance(L) · NoL · shadow(L)` |

- Height-correlated Smith visibility: Heitz 2014.
- GGX/Schlick and the split-sum: Karis 2013.
- Multiscatter energy compensation: Fdez-Agüera 2019, in the form used by Filament.
- The diffuse lobe is not multiplied by (1 − F) for direct light, following Filament.

### 6.5.4 Light evaluation

- **Directional light** `k`: `L = DirectionToLight`, `radiance = Radiance`. Shadow from §6.8 if `ShadowIndex == 0` and the instance has `ReceiveShadows`.
- **Point/spot light** (Karis 2013 falloff):

  1. `Lvec = light.Position − worldPos`, `dist² = dot(Lvec, Lvec)`, `L = Lvec / sqrt(dist²)`.
  2. `window = saturate(1 − (dist² · InverseRangeSquared)²)²`, which equals `(saturate(1 − (d/R)⁴))²`.
  3. `atten = window / max(dist², 1e-4)`.
  4. Spot only (`Type == 1`): `cd = dot(light.Direction, −L)`; `t = saturate((cd − CosOuterAngle) / max(CosInnerAngle − CosOuterAngle, 1e-4))`; `atten *= t²`.
  5. `radiance = Radiance · atten`.

  Lights with `dist² ≥ Range²` contribute nothing (window = 0).
- **Spherical source** (`SourceRadius > 0`), representative-point specular (Karis 2013). The specular term uses a modified L and an energy normalisation; the diffuse term uses the centre direction:

  1. `R = reflect(−V, N)`.
  2. `centerToRay = dot(Lvec, R) · R − Lvec`.
  3. `closest = Lvec + centerToRay · saturate(SourceRadius / length(centerToRay))`.
  4. `Lspec = normalize(closest)`.
  5. `αPrime = saturate(α + SourceRadius / (2 · length(closest)))`.
  6. `normalization = (α / αPrime)²`, which multiplies D.
- Point/spot shadows multiply in when the light has a `ShadowIndex` and the instance has `ReceiveShadows`.
- **Clustered loop:** `cluster = ClusterIndex(pixel, zLinear)` (§6.6.4); `count = min(ClusterLightCounts[cluster], 128)`; for `i < count`: `light = Lights[ClusterLightIndices[cluster × 128 + i]]`.

### 6.5.5 Image-based and ambient lighting (per pixel)

1. Lookup directions are rotated by −`SkyLight.Rotation` about +Y: `RotateY(d) = (c·d.x − s·d.z, d.y, s·d.x + c·d.z)`, with `c = SkyRotationCos` and `s = SkyRotationSin`.
2. Occlusion from the AO texture (§6.9) at this pixel: visibility `v = pow(aoTex.a, AOIntensity) · ao(material)`; `bentNormalWorld` = the upper-left 3×3 of `InverseView` times `(aoTex.rgb · 2 − 1)`; `Nd = normalize(lerp(N, bentNormalWorld, 0.5))`. When AO is off: `v = ao(material)` and `Nd = N`.
3. `irradiance = max(0, Σ_lm SkySH[lm].rgb · Y_lm(RotateY(Nd)))`. The coefficients are already divided by π (§6.7.4).
4. `dfg` = `BrdfLut` sampled with `LinearClamp` at (NoV, perceptualRoughness), mip 0, `.rg`; `E = F0 · dfg.x + dfg.y`.
5. Dominant direction (Lagarde 2014): `Rdom = normalize(lerp(N, R, (1 − α) · (sqrt(1 − α) + α)))`.
6. `prefiltered` = `SkyPrefiltered` sampled with `LinearClamp` in direction `RotateY(Rdom)` at mip level `perceptualRoughness · PrefilteredMaxMip`, `.rgb`.
7. `vMB = MultiBounce(v, diffuseColor)` (§6.9.5).
8. Specular occlusion (Lagarde 2014): `specOcc = saturate(pow(NoV + v, exp2(−16 · α − 1)) − 1 + v)`.
9. `diffuseIBL = diffuseColor · irradiance · (1 − E) · vMB`; `specularIBL = prefiltered · E · energyCompensation · specOcc`.
10. `ambient = (diffuseIBL + specularIBL) · SkyIntensity` when `HasSky`, else `diffuseColor · AmbientColor · vMB`.
11. `color = ambient + Σ direct + emissive`.

Output for Opaque/Mask: `float4(color, 1)`. For Blend: `float4(color × alpha, alpha)`.

## 6.6 Frame structure (pass list)

**Decision: a fixed, ordered pass list, not a general frame graph.**
- NVRHI tracks resource states and inserts barriers automatically, which removes the main reason for a frame graph.
- The pass set is static.
- A pass list is simpler to debug, test and document.

Screen-size textures are owned by `FrameResources` (§6.14.2): created for a given (internal size, output size, quality) and recreated when any of these changes. There is no transient aliasing in 1.0. Memory at 1080p Medium is about 90 MB, which is acceptable for the targets.

The editor injects passes through hooks (§6.6.10).

### 6.6.1 Pass table

The internal resolution is `round(outputSize × RenderScale)`, min 64×64. Passes 1–11 run at internal resolution; 12–14 at output resolution.

| # | Pass | Marker name | Inputs | Outputs | Section |
|---|---|---|---|---|---|
| 0 | Frame setup: extraction already done; cull, sort, batch; write `ViewConstants`, `ShadowConstants`, `Lights`, `Instances`; prepare materials | `FrameSetup` | `RenderScene` | uploaded buffers | §6.4 |
| 1 | Shadow maps | `Shadows` | instances, meshes | `CascadeShadowMap`, `SpotShadowAtlas`, `PointShadowCubes` | §6.8 |
| 2 | Depth/normal prepass | `DepthPrepass` | instances, meshes, materials (Mask) | `Depth` D32_FLOAT, `Normals` RG16_SNORM | §6.6.3 |
| 2h | hook `AfterPrepass` (editor: Entity ID pass, icon IDs) | hook names | Depth | `EntityId` R32_UINT | §6.12 |
| 3 | Cluster AABB build (only when projection or internal size changed) + light culling | `LightCulling` | `ViewConstants`, `Lights` | `ClusterAABBs`, `ClusterLightCounts`, `ClusterLightIndices` | §6.6.4 |
| 4 | GTAO (9 dispatches) | `GTAO`, `GTAOResolve` | Depth, Normals | `AmbientOcclusion` full res | §6.9 |
| 5 | Forward opaque (Opaque + Mask) | `ForwardOpaque` | everything in set 0, materials | `SceneColor` RGBA16_FLOAT | §6.6.5 |
| 6 | Skybox | `Skybox` | Depth, sky cubes | `SceneColor` | §6.6.6 |
| 6h | hook `AfterOpaque` | hook names | | | |
| 7 | Forward transparent (Blend) + world text | `ForwardTransparent` | set 0, materials, fonts | `SceneColor` | §6.6.7, §6.13 |
| 8 | Debug geometry, depth-tested | `DebugLines` | `DebugRenderer` lines | `SceneColor` | §6.6.8 |
| 8w | The wireframe debug view: every visible mesh again, as lines | `Wireframe` | set 0, materials | `SceneColor` | §6.17 |
| 9 | Bloom (11 dispatches at 1080p) | `Bloom` | `SceneColor` | `BloomChain` | §6.10.2 |
| 10 | Auto exposure (2 dispatches) | `AutoExposure` | `SceneColor` | `ExposureBuffer` | §6.10.3 |
| 11 | Tonemap + composite | `Tonemap` | `SceneColor`, `BloomChain[0]`, `ExposureBuffer` | `Ldr` RGBA8_UNORM (internal res; rgb = sRGB-encoded, a = luma) | §6.10.4 |
| 12 | FXAA, or a bilinear copy if AA is off; also the RenderScale resample | `AntiAliasing` | `Ldr` | `Output` RGBA8_UNORM (output res) | §6.10.7 |
| 12h | hook `AfterTonemap` (editor: grid, icons, selection outline) | hook names | Depth, EntityId | `Output` | §6.12 |
| 13 | Overlay: overlay debug lines, screen text, UI | `Overlay` | `OverlayRenderer` | `Output` | §6.13 |
| 13h | hook `Overlay` | hook names | | `Output` | |
| 14 | Present (runtime only): fullscreen copy of `Output` to the swapchain image (the formats differ, BGRA vs RGBA). The editor shows `Output` in an ImGui image, and ImGui renders to the swapchain. | `Present` | `Output` | backbuffer | §6.6.9 |

**Marker names** are exact, case-sensitive ASCII strings and part of the contract: each is used for `Renderer::SetCurrentPassName` (the device-lost breadcrumb), `commandList->beginMarker(name)` / `endMarker()` (visible in RenderDoc), the GPU timer of the pass (§6.15), `RendererStats::PassGpuMs` and `stats.get` `Passes[].Name` (11). A hook row uses each hook's `RenderPassHook::GetName()`; the editor hooks are named `EntityIdPass` (2h), `Grid`, `Icons` and `SelectionOutline` (12h, run in that order). Pass 3 has one marker covering both dispatches; pass 12 uses `AntiAliasing` whether FXAA is on or off. Pass 8w exists only in the `Wireframe` debug view and is drawn where pass 8 would be; passes 8 and 13 have no implementation until the debug renderer of 16-ImplementationPlan.md M9.6 and the overlay text of M14.4, so no frame has their markers today. A pass that does not run in a frame (14 in the editor, 4 with AO off, 9 with bloom off) has no marker, timer or `PassGpuMs` entry that frame.

**Command recording:** `SceneRenderer::Render` records the whole frame into **one** `nvrhi::CommandListHandle` owned by the `SceneRenderer` (`open()` → passes → `close()` → `device->executeCommandList()`).

### 6.6.2 Clears

| Target | Clear value | When |
|---|---|---|
| `Depth` | 0.0 (reversed-Z far) | start of pass 2 |
| `Normals` | (0, 0) | start of pass 2 |
| `SceneColor` | `ClearColor × exposure⁻¹`, i.e. the clear colour divided by the current exposure so it displays at its nominal value; (0, 0, 0, 1) when a skybox is shown | start of pass 5 |
| `EntityId` | 0 | start of pass 2h |
| shadow depth | 0.0 | per shadow view |
| `ClusterLightCounts` | not cleared; each cluster thread writes its count | |
| `RendererFeedback` | 0 (`clearBufferUInt`) | start of pass 3 |
| histogram | 0 (`clearBufferUInt`) | start of pass 10 |

The clear colour's division by the exposure is a feedback the reader should know about: pass 10's histogram reads `SceneColor`, where a sky-less background now holds `ClearColor / exposure`, so the darker the exposure goes the darker the background it measures. Geometry is not divided, so a frame with geometry has a fixed point -- but its exposure is amplified by how much of the frame is background, and a frame that is *entirely* background has none: every frame the target sits `0.18 / ClearColor` above the current exposure and the adaptation runs to the clamp of step 4. That is what the table says, and it is only visible in a sky-less frame, which is also the only case where the division matters at all.

### 6.6.3 Depth/normal prepass

| | |
|---|---|
| Draws | the main view's Opaque and Mask batches, in sort order |
| Pipeline | `DepthVS`/`DepthPS` (`ALPHA_MODE` 0 or 1), input layout `Full`; depth test `Greater`, depth write on; cull per material |
| Outputs | `Depth` D32_FLOAT internal res; `Normals` RG16_SNORM internal res, holding the **octahedral-encoded view-space geometric normal** (interpolated vertex normal; normal maps are not applied). This is the normal GTAO uses. Double-sided back faces flip it. |
| Mask | `DepthPS` samples `BaseColorMap` alpha with the material UV transform and calls `clip(alpha − AlphaCutoff)` |

Octahedral encoding (Cigolle et al. 2014):

- **Encode** (unit `n` → `[−1, 1]²`, stored in RG16_SNORM): `p = n.xy / (|n.x| + |n.y| + |n.z|)`. If `n.z ≥ 0` the result is `p`; otherwise it is `OctWrap(p) = ((1 − |p.y|) · s(p.x), (1 − |p.x|) · s(p.y))`, where `s(x) = +1` for `x ≥ 0` and −1 otherwise.
- **Decode** (`f` → unit vector): `n = (f.x, f.y, 1 − |f.x| − |f.y|)`; `t = saturate(−n.z)`; for each component c of x and y, `n.c += (n.c ≥ 0 ? −t : t)`; the result is `normalize(n)`.

### 6.6.4 Clustered light culling

**Grid:** 16 × 9 × 24 = **3456 clusters**.
- Tile size in pixels: `ClusterTileSizeX = ceil(W / 16)`, `ClusterTileSizeY = ceil(H / 9)` (internal resolution).
- Depth slices are logarithmic between `n = NearClip` and `fc = min(FarClip, 500 m)`:

  - `slice(zLinear) = clamp(floor(log(zLinear) · ClusterSliceScale + ClusterSliceBias), 0, 23)`;
  - `ClusterSliceScale = 24 / log(fc / n)` and `ClusterSliceBias = −24 · log(n) / log(fc / n)`;
  - slice k spans `sliceNear(k) = n · (fc / n)^(k / 24)` to `sliceFar(k) = n · (fc / n)^((k + 1) / 24)`;
  - `clusterIndex = x + 16 · (y + 9 · slice)`, with `x = floor(px / TileSizeX)` and `y = floor(py / TileSizeY)`.

  Orthographic cameras use linear slices instead: `slice = clamp(floor((zLinear − n) / (fc − n) · 24), 0, 23)`. `ClusterSliceScale = 24 / (fc − n)`, `ClusterSliceBias = −n · ClusterSliceScale`, and the shader uses `zLinear` instead of `log(zLinear)` when `Flags.IsOrthographic`.

**`ClusterBuildCS`**: **64×1×1 threads**, dispatch `(54, 1, 1)` (3456 / 64). It runs only when the projection or the internal size changed. One thread per cluster:
1. Tile pixel rectangle → NDC min/max: `ndc.x = (px / W) × 2 − 1` and `ndc.y = 1 − (py / H) × 2` (NDC is Y-up: top = +1, §6.1.1).
2. **Perspective:** unproject the 4 tile corners at NDC depth 1.0 (the near plane in reversed-Z) with `InverseProjection` to get view-space points `p_i` on the near plane. For each `p_i`, intersect the ray from the eye through `p_i` with the planes `z = −sliceNear(k)` and `z = −sliceFar(k)`: `q = p_i × (zPlane / p_i.z)`.
3. **Orthographic:** the corners are directly `(x, y, −sliceNear)` and `(x, y, −sliceFar)`.
4. AABB = component-wise min/max of the 8 points → `ClusterAABBs[i]`.

**`LightCullingCS`**, **128×1×1 threads**, dispatch `(27, 1, 1)`, one thread per cluster:

1. The group keeps 128 view-space bounding spheres in groupshared memory (`float4`: xyz centre, w radius). Each thread starts with `count = 0` and `overflow = false` for its cluster.
2. For each batch of 128 lights (`base = 0, 128, 256, …` while `base < LightCount`):
   1. Thread t loads light `base + t` (when `base + t < LightCount`), transforms it to view space and stores its bounding sphere:
      - point: centre = position, radius = `Range`;
      - spot (apex p, unit direction d, range R, half-angle θ = outer angle; Wronski 2017): if θ > π/4, centre = `p + d·R·cos θ` and radius = `R·sin θ`; otherwise centre = `p + d·R / (2·cos θ)` and radius = `R / (2·cos θ)`.
   2. Group barrier.
   3. For each sphere j of the batch (`j < min(128, LightCount − base)`), test it against the thread's cluster AABB. On intersection: if `count < 128`, write `base + j` to `ClusterLightIndices[cluster · 128 + count]` and increment `count`; otherwise set `overflow`.
   4. Group barrier.
3. Write `ClusterLightCounts[cluster] = count`.
4. If `overflow`, atomically add 1 to `RendererFeedback[0]`.

Sphere–AABB test (centre c, radius r, box min/max): `d² = Σ over x, y, z of (max(0, min − c) + max(0, c − max))²`; they intersect when `d² ≤ r²`.

- **Overflow:** `RendererFeedback` is cleared at the start of the pass, so the counter is per frame, and copied to a
  staging buffer at the end of it. The staging buffer asks for `CpuAccessMode::Read`, which is what puts it in
  host-visible memory; there is one per frame in flight, and the one written two frames ago is the one read, because
  that is the frame whose fence `BeginFrame` has already waited on. "The one written two frames ago" is a statement
  about *slots*: it is the slot of the frame in flight, never one picked by a counter of its own, because the other
  slot belongs to the frame that is still in flight and its copy may not have landed. Until `FramesInFlight` frames
  have been presented no slot holds a copy at all and `RendererStats` keeps its neutral values. A non-zero `[0]` logs `BS_CORE_WARN_TAG("Renderer", "{} clusters exceeded 128 lights; extra lights ignored in those clusters")`, at most once per 5 seconds.
- **Light list preparation (CPU, pass 0):**
  1. collect point and spot lights whose bounding sphere intersects the camera frustum;
  2. if more than 1024 remain, keep the 1024 with the highest `Intensity × max(Color) / max(distance², 1)` and Warn once per second;
  3. order them points first, then spots.
- **Binding layout (both CS):** `b0 ViewConstants`; `t0 Lights`; `u0 ClusterAABBs` (build) / `t1 ClusterAABBs` (culling); `u1 ClusterLightCounts`; `u2 ClusterLightIndices`; `u3 RendererFeedback`.

### 6.6.5 Forward opaque

| | |
|---|---|
| Draws | the main view's Opaque and Mask batches, same order as the prepass |
| Pipeline | `ForwardVS`/`ForwardPS` (`ALPHA_MODE` 0/1, `UNLIT`, `SHADOW_QUALITY`), input layout `Full`; depth `GreaterOrEqual`, no write; no blending |
| Output | `SceneColor` RGBA16_FLOAT internal res; alpha = 1 |
| Shader | §6.5.2 → §6.5.5, with direct light from §6.5.4 and shadows from §6.8. Mask permutations repeat the `clip`, which keeps derivatives consistent. |
| Debug views | handled at the end of `ForwardPS` (§6.17) |

### 6.6.6 Skybox

| | |
|---|---|
| Runs | if `Environment.Map != nullptr && ShowSkybox` |
| Pipeline | `FullscreenVS` + `SkyboxPS`; depth test `GreaterOrEqual` against `Depth` (the triangle is at z = 0, so only pixels still at the clear value 0 pass); no depth write |
| Direction | perspective: `worldFar = mul(float4(ndc, 0, 1), InverseViewProjection)`; `dir = normalize(worldFar.xyz / worldFar.w − CameraPosition)`. Orthographic: `dir = camera forward` for every pixel, so the sky is a uniform colour (documented behaviour). |
| Colour | `SkyboxBlur == 0`: `SkyRadiance.SampleLevel(LinearClamp, RotateY(dir), 0)`. Otherwise: `SkyPrefiltered.SampleLevel(LinearClamp, RotateY(dir), SkyboxBlur × PrefilteredMaxMip)`. Multiplied by `SkyIntensity`. |

> **Implementation note.** An environment map the IBL pass never filled — sizes only, no cube maps — is not an
> environment: `Scene::BuildRenderScene` publishes `Environment.Map` only for a map with cube data
> (`EnvironmentMap::HasCubeData`), so the pass does not run and the camera's clear colour shows instead of a sky
> sampled from an unbound texture.
>
> The built-in `DefaultSky` (04-AssetSystem.md §4.9) is cooked from `Basalt/Resources/HDRIs/DefaultSky.hdr` by
> `EditorAssetManager::CookDefaultSky` when the editor has a device and a shader library, and cached in
> `<EditorBinaryDir>/EngineCache` (§4.6.4), so the sky light of a new project shows a real sky. A process with no
> device keeps the sizes only and therefore has no environment at all.
>
> The environment map's cubes are the one resource the frame command list binds that no pass of that frame
> creates, so `SceneRenderer::Render` declares their prior state (`Common`) next to the frame targets, the way
> §6.8.6 declares the point-light cubes.

### 6.6.7 Forward transparent

- Blend items one at a time, back to front.
- Pipeline: `ForwardPS` with `ALPHA_MODE = 2`, premultiplied blending (§6.5.1), depth `GreaterOrEqual` without writes.
- Ambient occlusion is not applied: `v = material ao`, `Nd = N`, because the AO texture belongs to the opaque surface behind.
- Then the world texts (§6.13.5) are drawn, sorted back to front among themselves after all transparent meshes.

### 6.6.8 Debug geometry

`DebugRenderer` (main thread) collects primitives from Lua `Debug.*`, physics debug drawing and editor gizmos:

Every `Draw*` operation also takes `const glm::vec4& color` (linear RGBA), `float duration` (default 0) and `bool overlay` (default false), in that order after the shape parameters.

| Operation | Shape parameters | Lines generated |
|---|---|---|
| `DrawLine` | `const glm::vec3& a`, `const glm::vec3& b` | segment a → b |
| `DrawRay` | `const glm::vec3& origin`, `const glm::vec3& direction` | segment `origin` → `origin + direction` (length = length of `direction`, as in 09 `Debug.DrawRay`) |
| `DrawBox` | `const glm::vec3& center`, `const glm::vec3& halfExtents`, `const glm::quat& rotation` | the 12 edges of the oriented box |
| `DrawSphere` | `const glm::vec3& center`, `float radius` | 3 great circles (in the XY, YZ and XZ planes), 32 segments each |
| `DrawCapsule` | `const glm::vec3& center`, `const glm::quat& rotation`, `float radius`, `float halfHeight` | axis = rotated local Y; `halfHeight` = half-length of the cylinder part (07 §7.3.3 convention). Two 32-segment circles at the cylinder ends, 4 side lines at 90° steps, and two 16-segment half-circles per cap in the two axial planes |
| `DrawCone` | `const glm::vec3& apex`, `const glm::vec3& direction`, `float length`, `float halfAngleRadians` | base circle of 32 segments at `apex + normalize(direction) · length`, radius `length · tan(halfAngleRadians)`, plus 4 lines from the apex to the circle at 90° steps |
| `DrawFrustum` | `const glm::mat4& inverseViewProjection` | the 12 edges between the 8 NDC corners (x, y ∈ {−1, 1}, z ∈ {0, 1}) transformed by `inverseViewProjection` and divided by w |

| Operation | Behaviour |
|---|---|
| `Update(float unscaledDeltaTime)` | ages timed primitives and drops expired ones; called once per frame before render |
| `Clear()` | drops every primitive |
| `IsEnabled()` → bool | false in Dist builds of the runtime, where every `Draw*` call returns immediately |

- **Vertex:** `float3 Position; float4 Color` (28 B, linear colour). Topology `LineList`, width 1.0 (wide lines are not portable).
- **Capacity:** 262,144 vertices per frame, one dynamic buffer per frame written with `writeBuffer`. Primitives beyond capacity are dropped, with `Warn` once per second.
- `duration = 0` means this frame only. `duration > 0` keeps the primitive for that many unscaled seconds.
- **Depth-tested primitives** (`overlay = false`): `DebugLinesPS` with `OVERLAY = 0` into `SceneColor`; depth `GreaterOrEqual`, no write; alpha blending `SrcAlpha / OneMinusSrcAlpha`. The colour is divided by the current exposure (read from `ExposureBuffer[0]`), so a debug colour shows at its nominal value whatever the exposure. It is not tonemap-exact.
- **Overlay primitives:** `OVERLAY = 1` into `Output` in pass 13; no depth; the colour is converted to sRGB in the shader.

### 6.6.9 Present (runtime)

`FullscreenVS` + `PresentPS` (`Output.Sample(PointClamp, uv)`) into the swapchain framebuffer. `Output` has the swapchain size in the runtime, so this is a 1:1 copy that handles the RGBA → BGRA swizzle.

### 6.6.10 Pass hooks (editor extension point)

**`PassHookPoint`** (uint8): `AfterPrepass`, `AfterOpaque`, `AfterTonemap`, `Overlay`.

**`RenderContext`**: a read-only view of the frame, valid during `Execute`.

| Field | Type | Meaning |
|---|---|---|
| `Device` | `nvrhi::IDevice*` | |
| `Scene` | `const RenderScene*` | |
| `Resources` | `const FrameResources*` | `Depth`, `Normals`, `SceneColor`, `Output`, and `EntityId` if enabled |
| `ViewBindingSet` | `nvrhi::IBindingSet*` | set 0 of the main view |
| `OpaqueBatches` | `std::span<const DrawBatch>` | main view, sorted (Opaque + Mask) |
| `InternalSize` | `glm::uvec2` | |
| `OutputSize` | `glm::uvec2` | |

**`RenderPassHook`**: abstract base class with a virtual destructor.

| Operation | Kind | Behaviour |
|---|---|---|
| `Execute(nvrhi::ICommandList* commandList, const RenderContext& context)` | pure virtual | records the hook's work into the frame's command list |
| `OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight)` | virtual, default does nothing | called when `FrameResources` are recreated (§6.14.2) |
| `GetName()` → `const char*` | pure virtual | used for GPU markers and timers |

**`SceneRenderer` operations for hooks** (main thread, between frames):
- `AddPassHook(PassHookPoint point, Scope<RenderPassHook> hook)`: hooks at the same point run in insertion order.
- `SetEntityIdPassEnabled(bool enabled)`: creates or destroys `FrameResources::EntityId`.

Hooks run inside the same command list, right after the pass named in the table (§6.6.1). The runtime registers none.

## 6.7 Image-based lighting from HDRIs

Sources are equirectangular `.hdr`/`.exr` HDRIs, for example Poly Haven's CC0 2K/4K files. The agent or user downloads the file into `Assets/` and the HDRI importer processes it. Processing runs **once at import**, on the GPU in compute shaders, on the main thread (the import job's GPU stage). The results are stored as derived data; at runtime the cooked blob is loaded and uploaded with no processing.

### 6.7.1 EnvironmentMap and sizes

`EnvironmentMap` and its `EENV` blob are declared in [04-AssetSystem.md §4.2.2 and §4.6.2](04-AssetSystem.md). The import settings (04 §4.4.1) that drive this section:

| Setting | Default | Allowed | Symbol here |
|---|---|---|---|
| `RadianceSize` | 1024 | 512, 1024, 2048 | `R` |
| `PrefilteredSize` | 256 | 128, 256, 512 | `P` |
| `FireflyClamp` | 64.0 | 1–65504 | (applied by the CPU stage in 04 §4.4.3) |

Derived quantities:
- `RadianceMipCount = log2(R) + 1` (the full chain down to 1×1);
- `PrefilteredMipCount = log2(P) − 2`, so the smallest mip is 8×8 (6 mips for 256);
- `prefilterBaseMip = log2(R / P)`, the radiance mip whose size equals P;
- `shSourceMip = log2(R / 64)`, the radiance mip of size 64.

The **radiance cube** is both the skybox and the source of the prefilter and SH steps.

### 6.7.2 GPU import stage (`EnvironmentMapImporter::GpuStage`, main thread)

Input: the sanitised, 2:1, firefly-clamped float RGB image from the CPU stage (04 §4.4.3).

The whole of this section, steps 1 to 6, is `Basalt/Asset/EnvironmentMapBlob.h`, which takes that image and the two §6.7.1 sizes and returns the `EENV` blob; §4.4.3 of [04-AssetSystem.md](04-AssetSystem.md) says why it is an engine function rather than code inside the importer.

1. Upload it as an `RGBA32_FLOAT` `Texture2D` (alpha = 1), no mips.
2. **`EquirectToCubeCS`** → `RadianceCube` (RGBA32_FLOAT cube, R², `RadianceMipCount` mips, SRV), mip 0. Groups **8×8×1**, dispatch `(R/8, R/8, 6)`; `SV_DispatchThreadID.z` = face. Each texel takes 4 sub-samples at offsets `(±0.25, ±0.25)` texels:

   For each sub-sample: `dir = CubeTexelToDirection(face, (xy + 0.5 + offset) / R)`; `u = 0.5 + atan2(dir.x, −dir.z) / (2π)`; `v = acos(clamp(dir.y, −1, 1)) / π`; add a quarter of `Equirect` sampled with `LinearWrapUClampV` at (u, v), mip 0, `.rgb`.

   Convention: the centre of the equirect image (u = 0.5, v = 0.5) maps to world −Z (forward), and v = 0 is straight up (+Y). The inverse used by tests is `φ = (u − 0.5)·2π`, `θ = v·π`, `d = (sin θ sin φ, cos θ, −sin θ cos φ)`.

   **The dispatch does not write the cube itself.** A compute shader can only reach a
   cube face through a `RWTexture2D` view of one layer, and nvrhi's Vulkan backend
   creates a cube texture with `VK_IMAGE_VIEW_TYPE_CUBE` views only and without
   `VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT`, so no single face is bindable as a UAV.
   The shader therefore writes a six-layer `RWTexture2DArray<float4>` — one array per
   mip, because a bound texture addresses its own mip 0 — whose layer *f* is face *f*
   in the EENV blob order of 04 §4.6.2, and step 3 copies each (mip, face) pair into
   the cube. `vkCmdCopyImage` addresses a cube as a 2D image with six layers, so the
   copy is an ordinary one. Both are **RGBA32_FLOAT**: the UAV is typed `float4`,
   which declares `R32G32B32A32_SFLOAT` in the SPIR-V, and §6.3.9 makes the image's
   format part of that contract.

   The face bases are §6.1.4's table, which `Math/CubeMap.h` and `Common/Math.hlsli`
   both carry and which "Math: cube face basis" checks:

   | Face | Forward | Right | Up | Texel (0, 0) |
   |---|---|---|---|---|
   | 0 `+X` | (1, 0, 0) | (0, 0, −1) | (0, 1, 0) | (1, 1, 1)/√3 |
   | 1 `−X` | (−1, 0, 0) | (0, 0, 1) | (0, 1, 0) | (−1, 1, −1)/√3 |
   | 2 `+Y` | (0, 1, 0) | (1, 0, 0) | (0, 0, −1) | (−1, 1, −1)/√3 |
   | 3 `−Y` | (0, −1, 0) | (1, 0, 0) | (0, 0, 1) | (−1, −1, 1)/√3 |
   | 4 `+Z` | (0, 0, 1) | (1, 0, 0) | (0, 1, 0) | (−1, 1, 1)/√3 |
   | 5 `−Z` | (0, 0, −1) | (−1, 0, 0) | (0, 1, 0) | (1, 1, −1)/√3 |

   `CubeTexelToDirection(face, u, v) = normalize(Forward + (2u − 1)·Right + (1 − 2v)·Up)`,
   so texel (0, 0) is the face's top-left corner and v grows downwards. Each face's view
   matrix maps Forward to (0, 0, −1) and has determinant −1, as §6.1.4 says of all six.

   The two Z faces' `Up` is `+Y`, not `−Y`: the API's addressing rule for a face is
   `(sc, tc) / major` with `sc, tc` derived from the direction and the texel at `(s, t)`
   equal to `(1 + sc/major) / 2`, `(1 + tc/major) / 2`, and for ±Z that rule is
   `tc = −ry`. With `Up = (0, 1, 0)` a texel's direction has `ry = 1 − 2v`, so the
   hardware lands on `t = v`; with `Up = (0, −1, 0)` it lands on `1 − v` and the face is
   stored mirrored, which reads back correctly to nothing. §6.1.4 is the normative copy
   of this table.
3. **`CubeDownsampleCS`** for radiance mips 1..`RadianceMipCount − 1`. Each output texel is the average of the 4 child texels of the same face in the previous mip (a box filter). Groups 8×8×1, dispatch `(ceil(s/8), ceil(s/8), 6)` per mip, writing the next six-layer array. Then one `copyTexture` per (mip, face) pair from the arrays into `RadianceCube`.
4. **SH projection** (§6.7.4) on radiance mip `shSourceMip` (64²).
5. **Specular prefilter** (§6.7.5) → `PrefilteredCube` (RGBA32_FLOAT, P², `PrefilteredMipCount` mips). Mip 0 is a `copyTexture` of radiance mip `prefilterBaseMip`, which a copy cannot change the format of (§6.3.9).
6. **Read back:** copy every mip of both cubes, and the SH buffer, into staging resources; then `device->waitForIdle()` (allowed: import is not per-frame); map them and hand the data to the CPU stage, which writes the `EENV` blob.
7. Release the temporary resources (the equirect texture and the partial-sum buffers). The `RadianceCube` and `PrefilteredCube` handles are kept by the resulting asset, so the editor doesn't re-upload them.

**Errors:**
- Any GPU resource creation failure → `ImportFailed` "out of GPU memory while importing <path>". The asset becomes the `DefaultSky` error asset (04 §4.8).
- Missing IBL shader blobs → `ImportFailed` "IBL shaders not found".

### 6.7.3 Constants (`IblConstants`, 32 B, volatile CB at `b0`)

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `FaceSize` | uint | destination face size in texels at `MipLevel` |
| 4 | `MipLevel` | uint | destination mip |
| 8 | `Roughness` | float | perceptual roughness of the mip (§6.7.5) |
| 12 | `SampleCount` | uint | §6.7.5 |
| 16 | `SourceTexelSolidAngle` | float | §6.7.5 |
| 20 | `SourceMaxMip` | float | §6.7.5 |
| 24 | `SourceWidth` | uint | width of the equirect source, §6.7.2 step 2 |
| 28 | `SourceHeight` | uint | height of the equirect source |

Fields a dispatch does not use are written as 0. `SourceWidth`/`SourceHeight` are
given rather than queried because a bound `Texture2D` exposes no extent to HLSL, and
the 2:1 sanitise step of 04 §4.4.3 does not fix the pixel size.

### 6.7.4 Diffuse irradiance as SH L2

**Real SH basis** (y-up world directions `(x, y, z)`):

| lm | Y_lm |
|---|---|
| 00 | 0.282095 |
| 1,−1 | 0.488603 · y |
| 1,0 | 0.488603 · z |
| 1,1 | 0.488603 · x |
| 2,−2 | 1.092548 · x · y |
| 2,−1 | 1.092548 · y · z |
| 2,0 | 0.315392 · (3z² − 1) |
| 2,1 | 1.092548 · x · z |
| 2,2 | 0.546274 · (x² − y²) |

The coefficient array order is exactly this table's order (index 0..8).

**`ShProjectCS`**: groups **8×8×1**, dispatch `(8, 8, 6)`, input radiance mip `shSourceMip` (64×64 per face). Per thread (one texel):

1. Face coordinates of the texel centre: `a = 2(x + 0.5)/64 − 1`, `b = 2(y + 0.5)/64 − 1`.
2. Texel solid angle: `dω = (2/64)² / (1 + a² + b²)^(3/2)`.
3. `dir = CubeTexelToDirection(face, (xy + 0.5) / 64)`; `L` = the texel radiance (rgb).
4. Contributions: `L · Y_lm(dir) · dω` for each of the 9 coefficients (float3 each), plus the weight `dω`.

Group reduction: a groupshared `float4 s_Sum[64][10]` (10 KB; entry 9 holds the weight in `.x`), tree-reduced over 64 threads. Thread 0 writes `PartialSums[groupIndex × 10 + k]` (`RWStructuredBuffer<float4>`, 384 × 10 entries).

**`ShReduceCS`**: **one** group of 64 threads, dispatch `(1, 1, 1)`. Thread t sums groups `t, t + 64, ...` (6 each), followed by a tree reduction. Thread 0 then computes, for each coefficient:

- `L_lm = Sum_lm · (4π / Σ dω)`: the solid angle is renormalised to exactly 4π.
- `Â_l = { π, 2π/3, π/4 }` for l = 0, 1, 2: the cosine lobe (Ramamoorthi & Hanrahan 2001).
- `h_l = { 1.0, 0.854, 0.5 }`: a Hanning window of width 4, `h_l = (1 + cos(π·l/4)) / 2` (Sloan 2008).
- `C_lm = L_lm · Â_l · h_l / π`: pre-divided by π, so the shader computes irradiance/π directly.

It writes `ShResult[9]` (`RWStructuredBuffer<float4>`). In the shader, `irradiance/π = max(0, Σ C_lm · Y_lm(n))` (§6.5.5).

### 6.7.5 Specular prefilter

**`PrefilterSpecularCS`**: groups **8×8×1**, one dispatch per mip m = 1..`PrefilteredMipCount − 1`, `(ceil(S_m/8), ceil(S_m/8), 6)`, with `S_m = P >> m`. Source `RadianceCube` via `LinearClamp` (trilinear). Constants:
- `Roughness = m / (PrefilteredMipCount − 1)` (perceptual); `α = Roughness²`;
- `SampleCount = 512`;
- `SourceTexelSolidAngle = 4π / (6 · R²)`;
- `SourceMaxMip = RadianceMipCount − 1`.

Per texel:

1. `N = V = R = CubeTexelToDirection(face, (xy + 0.5) / S_m)`.
2. Tangent basis: `up = (0, 0, 1)` if `|N.z| < 0.999`, else `(1, 0, 0)`; `T = normalize(cross(up, N))`; `B = cross(N, T)`.
3. For each sample i in 0..`SampleCount − 1`:
   1. `Xi = Hammersley(i, SampleCount) = (i / SampleCount, radicalInverse_VdC(i))`.
   2. GGX importance sample: `φ = 2π · Xi.x`; `cosθ = sqrt((1 − Xi.y) / (1 + (α² − 1) · Xi.y))`; `sinθ = sqrt(1 − cosθ²)`; `H = T · sinθ cos φ + B · sinθ sin φ + N · cosθ`.
   3. `L = 2 · dot(V, H) · H − V`; `NoL = dot(N, L)`. Skip the sample when `NoL ≤ 0`.
   4. `NoH = saturate(dot(N, H))`; `D = α² / (π · (NoH² (α² − 1) + 1)²)`; `pdf = D / 4` (the general `D·NoH / (4·VoH)` with N = V, so NoH = VoH).
   5. Sample solid angle `Ωs = 1 / (SampleCount · pdf + 1e-4)`; source mip `mip = clamp(0.5 · log2(Ωs / SourceTexelSolidAngle) + 1.0, 0, SourceMaxMip)`.
   6. `color += RadianceCube(L, mip).rgb · NoL` (trilinear, `LinearClamp`); `weight += NoL`.
4. Write `color / weight` to mip m of `PrefilteredCube` at this face and texel.

`radicalInverse_VdC(i)`: reverse the 32 bits of `i` and multiply by `2.3283064365386963e-10`.

References: Karis 2013 (split-sum, GGX sampling); Colbert & Křivánek 2007, *GPU Gems 3* ch. 20 (PDF-based mip selection, the "+1" bias).

### 6.7.6 BRDF / DFG lookup table

Generated **once at engine startup** in `Renderer::Initialize` (< 1 ms) into `BrdfLut`: `RGBA32_FLOAT` 256×256 (`.rg` used), UAV + SRV, and a permanent shader resource from the moment it is generated (6.2.4). `BrdfLutCS` writes straight into it — a 2D image is bindable as a UAV, so unlike the cube-map passes there is no intermediate to copy from. It reads `IblConstants` (6.7.3) for its two numbers, `FaceSize` = 256 and `SampleCount` = 1024, and nothing else, so it is the only IBL entry with no sampler and no sampled image. The format is `RGBA32_FLOAT` rather than the `RGBA16_FLOAT` this section used to name because `BrdfLutCS` writes through a typed UAV, and a typed UAV's SPIR-V image format (`R32G32B32A32_SFLOAT` for `RWTexture2D<float4>`) has to match the image view exactly — the same rule 6.7.2 step 2 follows for the radiance cube. A 16-bit view under it is the validation layer's `Undefined-Value-StorageImage-FormatMismatch-ImageView`, i.e. undefined values across the whole image; only `.rg` is read, so the cost is 512 KB. This is the same call 6.10.2 already records for the bloom chain. **`BrdfLutCS`**, groups 8×8×1, dispatch `(32, 32, 1)`. Per texel:

1. `NoV = (x + 0.5) / 256`, `r = (y + 0.5) / 256`, `α = r²`; `V = (sqrt(1 − NoV²), 0, NoV)`, `N = (0, 0, 1)`; `A = B = 0`.
2. For i in 0..1023:
   1. `H` = the GGX importance sample of §6.7.5 step 3.2 for `Hammersley(i, 1024)` and α; `L = 2 · dot(V, H) · H − V`.
   2. `NoL = saturate(L.z)`, `NoH = saturate(H.z)`, `VoH = saturate(dot(V, H))`. Skip the sample when `NoL ≤ 0`.
   3. `Vis = V_SmithGGXCorrelated(NoV, NoL, α)` (§6.5.3); `G = Vis · 4 · NoL · VoH / NoH`; `Fc = (1 − VoH)⁵`.
   4. `A += (1 − Fc) · G`; `B += Fc · G`.
3. Store `(A / 1024, B / 1024)` in `.rg`.

**Meaning:** with Schlick Fresnel, `∫ F·BRDF·cos = F0·A + B`, so the IBL specular scale is `E = F0·dfg.x + dfg.y`, and the multiscatter compensation uses `dfg.x + dfg.y` (§6.5.3).

**Test:** 16 fixed (NoV, r) points — the centres of a 4 × 4 subdivision of the table — are compared with a CPU double-precision reference using 65,536 samples of the same estimator, and the texel at NoV = 1, r = 0 is checked against its exact answer `(1, 0)`.

The tolerance is **1e-2 absolute**, and it is measured rather than chosen. The shader integrates with 1024 samples while the reference uses 65,536, so the difference between them is the Monte-Carlo error of the table, not a disagreement about the formula: at NoV = 0.125, r = 0.375 a 1024-sample estimate is already 4.2e-3 away from the converged integral, and in the grazing columns, where half the samples fall below the horizon, further still. A tolerance below that noise would measure the sample count. What the test does measure is the formula, and it measures it sharply: changing the Fresnel exponent from 5 to 4 moves the worst point by 7.4e-2, more than seven times the tolerance, and 18 of the 76 assertions fail.

## 6.8 Soft shadows: cascaded shadow maps + PCSS

**Decision: PCSS (percentage-closer soft shadows) on top of hardware PCF.**
- Stable cascaded shadow maps for the directional light;
- the same PCSS filter for spot lights;
- a PCF disk scaled by the source radius for point lights.

**Why PCSS:** shadows harden near contact and soften with distance, which looks right and is what "soft shadow maps" implies. The cost is a fixed-size blocker search plus PCF, predictable on all GPUs. Variance and moment shadow maps were rejected: they leak light where occluders overlap and need extra memory and blur passes.

### 6.8.1 Resources (per `SceneRenderer`, sized by quality preset §6.10.6)

| Resource | Format | Size | Views |
|---|---|---|---|
| `CascadeShadowMap` | D32_FLOAT `Texture2DArray` | `CascadeResolution²` × 4 layers | DSV per layer; SRV as 2D array |
| `SpotShadowAtlas` | D32_FLOAT `Texture2D` | `SpotAtlasResolution²` | DSV; SRV |
| `PointShadowCubes` | D32_FLOAT `TextureCubeArray` | `PointResolution²` × 6 faces × 4 cubes = 24 layers | DSV per layer (`arraySlice = cube × 6 + face`); SRV as cube array |

Memory at Medium: 64 MB + 16 MB + 6 MB.

When shadows are disabled for a light type (count 0), that resource is still bound, but its contents are never read (`ShadowIndex = 0xFFFFFFFF`).

### 6.8.2 Shadow caster pipelines (all shadow views)

| State | Value |
|---|---|
| Shaders | `ShadowVS` (`ALPHA_MODE=0`, layout `PositionOnly`, no PS) for Opaque; `ShadowVS` (`ALPHA_MODE=1`, layout `Full`) + `ShadowMaskPS` (alpha clip) for Mask |
| Depth | test `Greater`, write on, clear 0.0 |
| Raster | `depthBias = 0`, `slopeScaledDepthBias = −2.0` (negative because reversed-Z pushes away from the light toward smaller values), `depthBiasClamp = 0`. **This bias does nothing on Vulkan and must not be relied on:** NVRHI sets `depthBiasEnable` only when the integer `depthBias` is non-zero, so the slope factor never reaches the pipeline (§6.8.5 step 4 carries the grazing-angle compensation instead). Switching the stage on was measured to erase the shadow of a caster resting on the ground at every slope that helps a grazing face, from −1 to −8, and `Shadows: contact hardening` fails at all of them |
| Cull | Back (None for double-sided); `frontCounterClockwise = true`, except point faces (`false`, §6.1.4) |
| Viewport | the full layer, or the atlas tile rectangle for spots (with a scissor of the same rect) |
| Casters | items with `MeshItemCastShadows`, Opaque or Mask, culled against the shadow view's frustum (§6.4.5) |
| Constants | `ShadowViewConstants` (§6.4.7): `ViewProjection` of this shadow view |

### 6.8.3 Directional light: cascade fitting (CPU, per frame)

Only the **first** directional light with `CastShadows` gets shadows (`ShadowIndex = 0`). The rest have `0xFFFFFFFF`.

Inputs:
- `n = camera NearClip`;
- `s = min(ShadowDistance, FarClip)`;
- `C = min(CascadeCount, preset cap)`;
- `res = CascadeResolution`;
- `λ = 0.75`.

1. **Splits** for i = 1..C:

   `log_i = n · (s / n)^(i / C)`, `uni_i = n + (s − n) · i / C`, `split_i = λ · log_i + (1 − λ) · uni_i`, with `split_0 = n`.

   `CascadeSplits[i−1] = split_i`; unused entries = s.
2. For cascade i, compute the **8 corners** of the camera frustum slice `[split_{i−1}, split_i]` in world space:
   - perspective: at linear depth d, half extents `(d · tanHalfFovY · aspect, d · tanHalfFovY)`;
   - orthographic: `(halfWidth, halfHeight)`.

   Transform them with `InverseView`.
3. **Bounding sphere:** `center` = the mean of the 8 corners; `radius = max |corner − center|`, rounded up to 1/16 m: `radius = ceil(radius × 16) / 16`. Being rotation-invariant, its size doesn't change when the camera rotates.
4. **Light view:**
   - `dir = −DirectionToLight` (the direction light travels);
   - `up = |dir.y| > 0.99 ? (0, 0, 1) : (0, 1, 0)`;
   - `eye = center − dir · (radius + 100)`;
   - `View = LookAt(eye, center, up)`.

   The 100 m extension captures casters outside the slice (tall buildings behind the camera) without needing depth clamp.
5. **Projection:** `OrthographicReversedZ(−radius, radius, −radius, radius, 0, 2·radius + 100)`. Store `CascadeDepthRange[i] = 2·radius + 100` and `CascadeTexelWorldSize[i] = 2·radius / res`.
6. **Texel snapping** (no shimmering under camera translation):

   `origin = (Projection · View · (0, 0, 0, 1)).xy · (res / 2)`; `offset = (round(origin) − origin) · (2 / res)`; then `Projection[3][0] += offset.x` and `Projection[3][1] += offset.y`.

   `CascadeViewProjection[i] = Projection × View`.

   What snapping guarantees is narrower than "the map never changes": a camera
   translation moves a fixed world point by a whole number of texels, so the depth
   *pattern* is stable. Two things still move the bytes. Motion along the light
   direction is invisible to `origin` and shifts every stored depth by a constant
   (the near plane moved, not the map). And `round` flips when the origin crosses a
   half texel, which shifts the whole map by exactly one texel; that is the same
   stable pattern seen from the next texel over, not shimmer.

7. Biases: `DirectionalConstantBias = ShadowBias`, a depth offset in the cascade's normalised [0, 1] depth, added toward the light. `DirectionalNormalBias = NormalBias`, in shadow texels, converted to metres with `CascadeTexelWorldSize`. Both come straight from the component (05 §5.2).

### 6.8.4 Sampling patterns

- **Vogel disk** (Vogel 1979): sample k of N with rotation φ: `r = sqrt((k + 0.5) / N)`, `θ = k · 2.39996323 + φ`, `offset = r · (cos θ, sin θ)`. It is a unit disk; callers scale it by a radius.
- **Per-pixel rotation:** `φ = 2π · InterleavedGradientNoise(pixel)` (Jimenez 2014). It is stable in screen space, so there is no temporal shimmer.
- **Low quality** (`SHADOW_QUALITY = 0`): 3×3 grid of `ShadowTap` taps at integer texel offsets −1..1, equally weighted.
- `ShadowTap` (§6.3.6) always returns the *lit* fraction of one bilinear comparison footprint.

### 6.8.5 Directional shadow lookup (pixel shader)

1. `zLinear = −viewPos.z`. If `zLinear ≥ ShadowDistance`, the result is 1 (lit).
2. Cascade `i` = the first cascade with `zLinear < CascadeSplits[i]`.
3. Blend band: the last 10 % of cascade i dithers into cascade i + 1. `bandStart = CascadeSplits[i] − 0.1 · (CascadeSplits[i] − prev)`, where `prev = NearClip` for i = 0 and `CascadeSplits[i−1]` otherwise. If `i + 1 < CascadeCount`, `zLinear > bandStart` and `IGN(pixel) < (zLinear − bandStart) / (CascadeSplits[i] − bandStart)`, use cascade i + 1.
4. `texelWorld = CascadeTexelWorldSize[i]`; `incidence = max(dot(Ngeom, DirectionToLight), 0.1)`; `p = CascadeViewProjection[i] · (worldPos + Ngeom · DirectionalNormalBias · texelWorld / incidence, 1)`; `uv = float2(p.x · 0.5 + 0.5, 0.5 − p.y · 0.5)` (section 6.1.1's NDC-to-UV conversion, which flips Y); receiver depth `dR = p.z + DirectionalConstantBias` (toward the light = larger depth).
5. **LOW:** `shadow` = the average of the 9 taps `ShadowTap(CascadeShadowMap, (uv + o / CascadeResolution, i), dR)` over the integer offsets o ∈ {−1, 0, 1}².
6. **HIGH (PCSS):**
   1. Blocker search: `searchUV = MaxPenumbraTexels / CascadeResolution`. For k < `BlockerSampleCount`, point-sample `z` from `CascadeShadowMap` (`PointClamp`, mip 0) at `(uv + Vogel(k, BlockerSampleCount, φ) · searchUV, i)`. A sample with `z > dR` is a blocker (closer to the light): add `z` to `sum` and increment `count`.
   2. If `count == 0`: `shadow = 1`.
   3. Otherwise: blocker-to-receiver distance `Δworld = (sum / count − dR) · CascadeDepthRange[i]` metres; penumbra width `wTexels = Δworld · 2 · TanHalfAngularDiameter / texelWorld`; `radiusUV = clamp(0.5 · wTexels, 1, MaxPenumbraTexels) / CascadeResolution`; `shadow` = the average over k < `FilterSampleCount` of `ShadowTap(CascadeShadowMap, (uv + Vogel(k, FilterSampleCount, φ) · radiusUV, i), dR)`.
7. Distance fade: `fade = saturate((zLinear − ShadowFadeStart) / (ShadowDistance − ShadowFadeStart))`; the result is `lerp(shadow, 1, fade)`.

- `Ngeom` is the interpolated vertex normal, before normal mapping.
- **Step 4 divides the normal offset by the cosine of the incidence.** The offset relieves self-shadowing only by how far it moves the receiver along the light, which is its length times that cosine. A texel of the cascade map spans half a texel of depth, so the component's default of half a texel is exactly enough on a surface facing the sun and ten times too little on one the sun grazes at 84°, where it buys a twentieth of one: the face shadows itself in bands. Dividing by the cosine makes the relief constant in depth rather than in texels, which is what a depth comparison measures. The floor of 0.1 bounds the push at ten times the component's `NormalBias` (`Shadows: no acne on a grazing face`, 13 §13.3.2, measures a column spread of 0 with it and 0.066 without). The caster-side slope-scaled bias of §6.8.2 is not a substitute: it scales with the caster's depth gradient, which in a tightly fitted cascade is large on every surface tilted to the light, so the magnitudes that clear a grazing face also detach a caster from the ground it rests on.
- `LightSize = 0` gives `TanHalfAngularDiameter = 0`, hence `radiusUV` = 1 texel: hard shadows with minimal PCF, as 05 §5.2 specifies.
- A blocker is a stored depth **greater** than `dR` (closer to the light, reversed-Z). `ShadowTap` returns lit when `dR ≥ stored`, by inverting NVRHI's fixed `LESS` comparison (§6.3.6).
- References: Fernando 2005 (PCSS); Zhang et al. 2006 (practical split scheme); Microsoft "Common Techniques to Improve Shadow Depth Maps" (texel snapping, sphere fitting).

### 6.8.6 Spot lights: atlas allocation and lookup

**Candidates** (CPU, per frame):
1. spot lights with `CastShadows` whose bounding sphere (§6.6.4) intersects the camera frustum;
2. **importance** = projected radius fraction: perspective `frac = radius / (max(distance(cameraPos, centre), 0.01) · tanHalfFovY)`, orthographic `frac = radius / (OrthographicHeight / 2)`;
3. sort descending and keep the first *shadowed spot cap* of the preset (§6.10.6).

**Tile size** (atlas size A): `frac ≥ 0.5` → A/4; `frac ≥ 0.15` → A/8; else A/16.

**Allocator:** a 3-level quadtree over the atlas.
- Level 0 is the 4×4 grid of A/4 tiles. Each splits into 4 level-1 tiles (A/8), each of which splits into 4 level-2 tiles (A/16).
- Allocation order = importance order. For a request at level L: take a free node at level L; else split the smallest free node above L; else retry at level L+1 (smaller).
- If no level-2 node is free, the light is unshadowed (Trace log).
- The allocator is reset every frame (no caching in 1.0).

**Projection per shadowed spot:**
- `fov = min(2 · OuterAngle · 1.1, 170°)`;
- `near = clamp(0.01 · Range, 0.02, 0.5)`, `far = Range`;
- `View = LookAt(position, position + direction, |direction.y| > 0.99 ? (0,0,1) : (0,1,0))`;
- `Projection = PerspectiveReversedZ(fov, 1, near, far)`.

`SpotShadowGpu`:
- `AtlasScaleOffset = (tile / A, tile / A, tileX / A, tileY / A)`;
- `LightSizeUV = (2 · SourceRadius) / (2 · tan(fov/2))`;
- `TanHalfFov = tan(fov / 2)`.

**Lookup (HIGH):**

1. `tileRes = AtlasScaleOffset.x · SpotAtlasResolution`.
2. Normal offset of 1.5 texels: `p = ViewProjection · (worldPos + Ngeom · 1.5 · (2 · zLin · TanHalfFov / tileRes), 1)`.
3. `ndc = p.xyz / p.w`; `tileUV = float2(ndc.x · 0.5 + 0.5, 0.5 − ndc.y · 0.5)` (NDC is Y-up, §6.1.1); `dR = ndc.z`; `zR = LinearizeDepthPerspective(dR, NearClip, FarClip)`.
4. Every atlas coordinate goes through `toAtlas(t) = clamp(t, 0.5 / tileRes, 1 − 0.5 / tileRes) · AtlasScaleOffset.xy + AtlasScaleOffset.zw`, so taps never bleed into neighbouring tiles.
5. Blocker search (Bavoil 2008): radius `searchUV = LightSizeUV · (zR − NearClip) / zR`; `BlockerSampleCount` point-sampled Vogel taps around `tileUV`; blockers are taps with `z > dR`. No blocker → 1 (lit).
6. `zB = LinearizeDepthPerspective(average blocker depth)`; `radiusUV = clamp((zR − zB) / zB · LightSizeUV · NearClip / zR, 1 / tileRes, MaxPenumbraTexels / tileRes)`.
7. `shadow` = the average of `FilterSampleCount` taps `ShadowTap(SpotShadowAtlas, toAtlas(tileUV + Vogel_k · radiusUV), dR)`.

`zLin` in the normal offset is the receiver's distance along the spot axis, computed as `dot(worldPos − position, direction)`. The `LOW` path is a 3×3 PCF in the tile.

`BlockerSampleCount`, `FilterSampleCount` and `MaxPenumbraTexels` belong to the quality preset of
§6.10.6, not to the cascade fit, and are written **every frame** whether or not a cascade was
fitted. A scene with a shadowing spot and no sun fits no cascade, and a `BlockerSampleCount` left
at its initial zero runs step 5's loop zero times, finds no blocker, and returns 1 — every spot
shadow silently lit.

### 6.8.7 Point lights: cube shadow maps

**Candidates:**
1. lights with `CastShadows` whose sphere intersects the camera frustum;
2. importance = `Intensity · max(Color) · min(1, (Range / max(dist, 0.01))²)`;
3. keep the top `min(MaxShadowedPointLights, preset cap)`, with cube indices 0.. in importance order.

**Per light, per face f** (6 passes, no geometry shader):
- `View_f` = rows (right_f, up_f, −forward_f) from §6.1.4, with translation `−dot(row, lightPos)`;
- `Projection = PerspectiveReversedZ(90°, 1, near, far)`, with `near = clamp(0.01·Range, 0.02, 0.5)`, `far = Range`;
- casters are culled against the face frustum;
- the raster state uses `frontCounterClockwise = false`, because the face views are reflections.

**Lookup:**

1. `v0 = worldPos − Position`; `zMajor0 = max(|v0.x|, |v0.y|, |v0.z|)`; world size of one texel at the receiver: `texel = TexelAngle · zMajor0`.
2. Normal offset: `v = (worldPos + Ngeom · 1.5 · texel) − Position`; `zMajor = max(|v.x|, |v.y|, |v.z|)`.
3. Reversed-Z depth on the major face: `dR = NearClip · (FarClip − zMajor) / ((FarClip − NearClip) · zMajor)`.
4. Basis `T`, `B` perpendicular to `normalize(v)`, built as in §6.7.5 step 2.
5. `radius = max(SourceRadius, 1.5 · texel)`; taps: HIGH 16, LOW 4 Vogel samples `o_k`.
6. `shadow` = the average of `ShadowTap(PointShadowCubes, (v + (T · o.x + B · o.y) · radius, CubeIndex), dR)`.


## 6.9 Ambient occlusion: GTAO

**Decision: Ground-Truth Ambient Occlusion** (Jimenez et al. 2016), implemented from the paper.

**Why GTAO** over HBAO+ or classic SSAO:
- it integrates cosine-weighted visibility analytically per horizon slice, so it matches ray-traced AO at HBAO cost;
- it provides bent normals from the same horizons;
- its multi-bounce fit prevents over-darkening of bright albedo.

Crytek-style SSAO over-darkens flat surfaces and is noisy; HBAO is not cosine-weighted.

### 6.9.1 Resources and constants

| Resource | Format | Size |
|---|---|---|
| `AODepthMips` | R32_FLOAT, UAV + SRV, 5 mips | half internal res `(ceil(W/2), ceil(H/2))`; full res on Ultra |
| `AORaw`, `AOPing` | RGBA32_FLOAT, UAV + SRV | half res (full on Ultra) |
| `AmbientOcclusion` | RGBA32_FLOAT, UAV + SRV | full internal res; rgb = view-space bent normal × 0.5 + 0.5, a = visibility |

The four AO colour images are RGBA32_FLOAT rather than the RGBA8_UNORM of the first draft of this
section because the shaders declare them as `RWTexture2D<float4>`: the SPIR-V `Format` operand of a
typed storage image is then `Rgba32f`, and Vulkan only guarantees defined results when it matches the
view format (the `Undefined-Value-StorageImage-FormatMismatch-ImageView` validation message, which
lavapipe satisfies by dropping the store). The same rule is why `BrdfLutOutput` is RGBA32_FLOAT.
32-bit floats also keep the §6.9.4 weights from quantising at 1/255, which a four-sample average
would otherwise amplify.

**`GTAOConstants`** (96 B, volatile constant buffer at `b0`):

| Field | Type | Offset | Size | Meaning |
|---|---|---|---|---|
| `AOResSize` | float2 | 0 | 8 | AO working resolution (half or full) |
| `InvAOResSize` | float2 | 8 | 8 | 1 / `AOResSize` |
| `FullResSize` | float2 | 16 | 8 | internal resolution |
| `InvFullResSize` | float2 | 24 | 8 | 1 / `FullResSize` |
| `ViewRayScale` | float2 | 32 | 8 | perspective: `(tanHalfFovY · aspect, tanHalfFovY)`; orthographic: `(halfWidth, halfHeight)` |
| `Radius` | float | 40 | 4 | see below |
| `RadiusToPixels` | float | 44 | 4 | see below |
| `FalloffMul` | float | 48 | 4 | see below |
| `FalloffAdd` | float | 52 | 4 | see below |
| `SliceCount` | uint | 56 | 4 | from the preset |
| `StepsPerSlice` | uint | 60 | 4 | from the preset |
| `IsOrthographic` | uint | 64 | 4 | 0 or 1 |
| `MaxRadiusPixels` | float | 68 | 4 | see below |
| `DenoiseStride` | uint | 72 | 4 | 1 or 2 (§6.9.4) |
| `MipLevel` | uint | 76 | 4 | destination mip of `PrefilterDepthCS` |
| `NearClip` | float | 80 | 4 | §6.9.3 step 6.4 |
| `FarClip` | float | 84 | 4 | §6.9.3 step 6.4 |
| `Padding` | float3 | 88 | 12 | aligns the struct to 16 B; written by the renderer, never left uninitialised |

| Constant | Value |
|---|---|
| `Radius` | `AORadius` (metres, default 0.5, range 0.05–5) |
| `RadiusToPixels` | perspective: `AOResSize.y / (2 · tanHalfFovY)`, so `rPx = Radius · RadiusToPixels / zLinear`; orthographic: `AOResSize.y / (2 · halfHeight)`, so `rPx = Radius · RadiusToPixels` |
| `MaxRadiusPixels` | `0.25 · AOResSize.y` |
| Falloff | `falloffRange = 0.615 · Radius`; `falloffFrom = Radius · (1 − 0.615)`; `FalloffMul = −1 / falloffRange`; `FalloffAdd = falloffFrom / falloffRange + 1` |
| `SliceCount` / `StepsPerSlice` | from the preset (§6.10.6) |

All GTAO dispatches use groups **8×8×1** and dispatch `(ceil(w/8), ceil(h/8), 1)` over their output.

### 6.9.2 Step 1: prefilter depth (`PrefilterDepthCS`)

- `MIP0 = 1` (mip 0 from `Depth`): each output texel = `LinearizeDepth(Depth[2x, 2y])` (half res) or `Depth[x, y]` (Ultra). Perspective or orthographic linearisation per §6.1.2.
- `MIP0 = 0` (mip k from mip k−1, k = 1..4): **rotated-grid subsampling** (McGuire et al. 2012):

  `mip_k[x, y] = mip_{k−1}[2x + ((y AND 1) XOR 1), 2y + ((x AND 1) XOR 1)]`

  with coordinates clamped to the source size.

### 6.9.3 Step 2: horizon search (`GTAOMainCS`)

Per AO-resolution pixel `px` (centre `uv = (px + 0.5) · InvAOResSize`):

1. `z` = `AODepthMips` mip 0 at `px`. If `z ≥ FarClip · 0.999`, output `(0.5, 0.5, 1.0, 1.0)` (no occlusion) and stop.
2. `P = ViewPos(uv, z)`: perspective `(ndc.x · ViewRayScale.x · z, ndc.y · ViewRayScale.y · z, −z)`; orthographic `(ndc.x · ViewRayScale.x, ndc.y · ViewRayScale.y, −z)` (NDC is Y-up, §6.1.1 — no flip). `V = normalize(−P)`, or `(0, 0, 1)` when orthographic.
3. `N = OctDecode(Normals)` at the full-res pixel (`2·px` at half resolution, `px` on Ultra).
4. `rPx = min(radius in pixels per RadiusToPixels, MaxRadiusPixels)`. If `rPx < 1`, output visibility 1 with bent normal N and stop.
5. Noise: `noiseSlice = IGN(px)`, `noiseStep = IGN((px.y, px.x) + 17)`. `visibility = 0`, `bent = 0`.
6. For each slice s in 0..`SliceCount − 1`:
   1. `φ = (π / SliceCount) · (s + noiseSlice)`; screen direction `ωs = (cos φ, sin φ)` in pixels (+y down); the same direction in view space `dir3 = (cos φ, −sin φ, 0)`.
   2. `orthoDir = dir3 − dot(dir3, V) · V`; `axis = normalize(cross(orthoDir, V))`.
   3. Projected normal: `projN = N − axis · dot(N, axis)`, `projNLen = length(projN)`; `sgnN = sign(dot(orthoDir, projN))`; `cosN = saturate(dot(projN, V) / projNLen)`; `n = sgnN · acos(cosN)`.
   4. For each side ∈ {+1, −1}:
      1. `lowCos = cos(n + side · π/2)`; `horCos = lowCos`.
      2. For step j in 0..`StepsPerSlice − 1`: `t = (j + noiseStep) / StepsPerSlice`; `sPx = max(t² · rPx, j + 1)`; sample position `spx = px + 0.5 + side · ωs · sPx`, skipping the step when it is outside `[0, AOResSize)`; `mip = clamp(floor(log2(sPx)) − 3, 0, 4)`; `S = ViewPos(spx · InvAOResSize, AODepthMips at that uv and mip, PointClamp)`; `Δ = S − P`, `dist = length(Δ)`, `c = dot(Δ / dist, V)`; falloff weight `w = saturate(dist · FalloffMul + FalloffAdd)`; `horCos = max(horCos, lerp(lowCos, c, w))`.
      3. `h[side] = side · acos(clamp(horCos, −1, 1))`.
   5. Clamp the horizons to the hemisphere: `h0 = n + max(h[−1] − n, −π/2)`, `h1 = n + min(h[+1] − n, π/2)`.
   6. Arc integral: `â = 0.25 · (−cos(2·h0 − n) + cos n + 2·h0·sin n) + 0.25 · (−cos(2·h1 − n) + cos n + 2·h1·sin n)`.
   7. `visibility += projNLen · â`.
   8. `θc = 0.5 · (h0 + h1)`; `bent += (cos θc · V + sin θc · normalize(orthoDir)) · projNLen · â`.
7. `visibility /= SliceCount`; `bent = normalize(bent)` if `length(bent) > 1e-4`, else `N`.
8. `AORaw[px] = (bent · 0.5 + 0.5, saturate(visibility))`.

The bent-normal accumulation is a simplification of the paper's analytic bent normal: it uses the centre of the unoccluded arc per slice. It is documented here as the chosen behaviour.

Two points of step 6.4.2 are worth stating exactly, because both are easy to get silently wrong:

- The texel a step reads is `px >> mip`, clamped to `GtaoPyramidSize(mip) − 1`, where
  `GtaoPyramidSize(k) = max(AOResSize >> k, (1, 1))`. It is *not* the level's own uv converted back to
  a pixel: `InvAOResSize` refers to level 0 only, so scaling by it at a coarser level addresses the
  wrong texel and clamps to the edge, which flattens the whole term to about 1.
- `ViewPos` in this section takes a **pixel** coordinate and applies `InvAOResSize` itself, unlike the
  `ViewPos(uv, ...)` of step 2. Passing `spx · InvAOResSize` to it would divide by the resolution
  twice.

`GTAOMainCS`, `GTAODenoiseCS` and `GTAOUpsampleCS` live in `GTAOResolve.hlsl` and
`PrefilterDepthCS` in `GTAO.hlsl`: the four entry points do not share a resource type map (the
prefilter writes a `RWTexture2D<float>` pyramid while the resolve passes read and write colour
targets), and one file cannot hold two such maps.

### 6.9.4 Steps 3–4: denoise and upsample

**`GTAODenoiseCS`** runs twice: `AORaw → AOPing` with `DenoiseStride = 1`, then `AOPing → AORaw` with `DenoiseStride = 2` (à-trous). Per pixel c:

1. For the 25 taps at offsets `(dx, dy) · DenoiseStride`, dx, dy ∈ −2..2: spatial weight `g = exp(−(dx² + dy²) / (2 · 1.5²))`; depth weight `wz = exp(−((z_i − z_c) / (0.05 · z_c))²)`; normal weight `wn = pow(saturate(dot(N_i, N_c)), 16)`, with normals read from `Normals` at the matching full-res pixel.
2. `acc += AO_i · g · wz · wn`; `wsum += g · wz · wn`.
3. Output `acc / max(wsum, 1e-5)`. rgb (encoded bent normal) and a (visibility) are filtered together.

On Ultra the second pass writes `AmbientOcclusion` directly, and there is no upsample.

**`GTAOUpsampleCS`** (half → full), per full-res pixel p:

1. `h = (p + 0.5) / 2 − 0.5`; `base = floor(h)`; `f = h − base`.
2. For the 4 texels `q = base + {(0,0), (1,0), (0,1), (1,1)}` (clamped to the image): `bil_q` = the bilinear weight from `f`; `w_q = bil_q / (ε + |z_q − z_full|)` with `ε = 0.001 · z_full`.
3. `AmbientOcclusion[p] = Σ w_q · AO_q / Σ w_q`. If `Σ w_q < 1e-5`, use the AO of the q with the smallest `|z_q − z_full|`.

### 6.9.5 Step 5: apply (in `ForwardPS`)

- `v = pow(aoTex.a, AOIntensity) × material occlusion`; `AOIntensity` range 0.1–4, default 1.
- **Multi-bounce** (Jimenez 2016, per channel, `albedo = diffuseColor`):

  `a = 2.0404 · albedo − 0.3324`, `b = −4.7951 · albedo + 0.6417`, `c = 2.7552 · albedo + 0.6903`; `MultiBounce(v, albedo) = max(v, ((v · a + b) · v + c) · v)`.
- Specular occlusion: Lagarde 2014 formula (§6.5.5).
- The bent normal blends 50/50 with the shading normal for the SH lookup (§6.5.5).
- AO affects **indirect light only**. Direct lights are never multiplied by GTAO.

## 6.10 HDR pipeline and tonemapping

Scene radiance accumulates in **`SceneColor`**: RGBA16_FLOAT, linear Rec.709, internal resolution.

### 6.10.1 Order

Bloom (§6.10.2) → auto exposure (§6.10.3) → tonemap + composite (§6.10.4) → FXAA/resample (§6.10.7). Bloom and exposure both read the pre-bloom `SceneColor`.

### 6.10.2 Bloom

Physically based, threshold-free dual filter (Jimenez 2014).

- **Chain:** `BloomChain`, RGBA32_FLOAT, UAV + SRV, one texture per level. Level k has size `max(1, internal >> (k+1))`, i.e. level 0 is half res. The format is the full float one, not the half of an earlier draft, for the reason §6.9.1 gives for the AO targets: the chain is written through typed UAVs, whose SPIR-V carries `Rgba32f` as the image's format operand whatever the shader calls the element, and a view of any other format is a validation error whose loads and stores are undefined.
- **Level count:** `L = clamp(floor(log2(min(W, H))) − 1, 1, 6)`, so 6 at 1080p.
- **Constants** (`BloomConstants`, 32 B, a separate volatile CB write per dispatch): offset 0
  `InvSourceSize` (float2, 1 / source texture size), offset 8 `InvDestSize` (float2), offset 16
  `DestSize` (float2, the destination in texels), offset 24 `ResultScale` (float), offset 28
  `Padding` (float). The two sizes travel together because the dispatch is over the destination and
  the smallest level is clamped to one texel, so the destination is not always exactly half the
  source; the shader bounds its own threads against `DestSize`. `ResultScale` is where the "bloom =
  U(0) / L" of the result below happens: 1/L for the finest level's upsample, which is that level's
  last writer, and 1 for every other dispatch, whose level is read by the one above it.

**Downsample** (`BloomDownsampleCS`, groups 8×8×1, dispatch over the destination): `SceneColor → B0` (with `KARIS = 1`), then `B(k−1) → Bk` (`KARIS = 0`). Per destination texel, with `uv` = its centre, 13 bilinear taps of the source at texel offsets:

- Taps and their texel offsets: a(−2,−2), b(0,−2), c(2,−2), d(−1,−1), e(1,−1), f(−2,0), g(0,0), h(2,0), i(−1,1), j(1,1), k(−2,2), l(0,2), m(2,2).
- Five box averages: `inner = (d+e+i+j)/4` with weight 0.5; `tl = (a+b+f+g)/4`, `tr = (b+c+g+h)/4`, `bl = (f+g+k+l)/4`, `br = (g+h+l+m)/4`, each with weight 0.125.
- `KARIS = 0`: result = `0.5 · inner + 0.125 · (tl + tr + bl + br)`.
- `KARIS = 1`: for each box B with weight wB, `k_B = wB / (1 + Luminance(B))`; result = `Σ k_B · B / Σ k_B`.

Every tap is sanitised first: NaN or Inf → 0.

**Upsample** (`BloomUpsampleCS`), from the smallest level up: `U(L−1) = B(L−1)`; for k = L−2..0, `U(k) = B(k) + Tent(U(k+1))`, computed in place into `Bk`. `Tent` is a 3×3 tent filter, `[1 2 1; 2 4 2; 1 2 1] / 16`, sampling `U(k+1)` bilinearly at offsets of ±1 **destination** texel around the destination texel centre. One destination texel is two source texels, so a tap lands on a source texel boundary and bilinear filtering averages a 2×2 block of it: the filter's footprint is three destination texels, which is what a tent over the finer level means. Offsetting by one *source* texel instead would give a 1.5-destination-texel footprint and leave the chain blocky.

The pass binds the level it writes as a UAV and the level above it as a sampled view, and reads the base back **from the UAV** at the texel the thread also writes. An image is in one layout per dispatch, so a level cannot be both a sampled descriptor and a UAV of the same dispatch (§6.9.1's pyramid splits the same problem two ways); reading its own texel needs no barrier, because no thread reads a neighbour of what it writes.

**Result:** `bloom = U(0) / L`, consumed by the tonemap pass (§6.10.4), which reads level 0 as `t12` of set 0. When `PostProcess.Bloom == false` the pass dispatches nothing at all and the tonemap composites nothing, so the levels may hold anything.

### 6.10.3 Auto exposure

**`ExposureBuffer`** (`RWStructuredBuffer<float>`, 4 entries, persistent per `SceneRenderer`):
- `[0]` = current exposure multiplier;
- `[1]` = log2 of the current exposure;
- `[2]` = average log2 luminance (for stats);
- `[3]` = reserved.

It is initialised to `{1, 0, 0, 0}`. `Histogram` is a `RWStructuredBuffer<uint>` of 256 entries, cleared to 0 each frame.

**`ExposureConstants`** (48 B):

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `MinLog2Luminance` | float | −10 |
| 4 | `Log2LuminanceRange` | float | 30 |
| 8 | `LowPercentile` | float | 0.5 |
| 12 | `HighPercentile` | float | 0.95 |
| 16 | `DeltaTime` | float | unscaled frame time, seconds |
| 20 | `AdaptationSpeed` | float | `PostProcess.AdaptationSpeed`, 1/s, range 0.1–20 |
| 24 | `ExposureCompensation` | float | EV |
| 28 | `Mode` | uint | 0 Auto, 1 Manual |
| 32 | `ManualExposure` | float | EV |
| 36 | `SampleCount` | uint | number of histogram samples, `ceil(W/2) · ceil(H/2)` (informational; `ExposureAdaptCS` uses the histogram total) |
| 40 | `Reset` | uint | 1 = snap to the target (conditions below), else 0 |
| 44 | `Padding` | float | 0 |

**`HistogramCS`:** groups 16×16×1 over a half-resolution grid, sampling `SceneColor` at pixel `(2x, 2y)`. Per sample:

1. `lum = Luminance(color)`.
2. `bin = 0` if `lum < 2^−10 · 10^−3`; otherwise `bin = 1 + uint(saturate((log2(lum) − MinLog2Luminance) / Log2LuminanceRange) · 254)`.
3. Count into a 256-entry groupshared histogram with atomic adds. After a group barrier, thread t atomically adds groupshared bin t into `Histogram[t]`.

**`ExposureAdaptCS`:** a single group of 256 threads, dispatch (1, 1, 1). Thread 0 does the sequential part (256 iterations):

1. `total = Σ Histogram`; `lowCut = total · LowPercentile`; `highCut = total · HighPercentile`; `sumLog = 0`; `weight = 0`.
2. For bin i in 0..255, with `c = Histogram[i]`: `sub = min(c, lowCut)`; `c −= sub`; `lowCut −= sub`; `highCut −= sub`; then `c = min(c, highCut)`; `highCut −= c`. Bin centre: `center = MinLog2Luminance` for i = 0, else `MinLog2Luminance + ((i − 1) + 0.5) / 254 · Log2LuminanceRange`. `sumLog += center · c`; `weight += c`.
3. `avgLog = sumLog / weight` when `weight > 0`, else 0.
4. `log2Exposure`, with `prev = ExposureBuffer[1]`:
   - Manual mode: `ExposureCompensation − ManualExposure` (multiplier `2^(Comp − Manual)`, 05 §5.2);
   - Auto with `weight == 0`: `prev` (unchanged);
   - Auto otherwise: `target = clamp(log2(0.18) − avgLog + ExposureCompensation, −16, 16)` (key value 0.18); `log2Exposure = target` when `Reset`, else `prev + (target − prev) · (1 − exp(−DeltaTime · AdaptationSpeed))`.
5. Write `ExposureBuffer = { exp2(log2Exposure), log2Exposure, avgLog, 0 }`.

`Reset = 1` on the first frame of a `SceneRenderer`, when `RenderScene::ResetTemporalState` is set (scene start, play start, `Scene.Load`), and after a resize.

**How the three buffers are held.** `ExposureBuffer`, `Histogram` and the volatile `ExposureConstants` are created by `SceneRenderer::CreateExposureBuffers` and are *not* part of `FrameResources`: none of them depends on the resolution, so a resize does not recreate them and sets the reset flag instead. `ExposureBuffer` needs a typed view and a UAV (`initialState` Common, because the frame's view set reads it at `t11` before anything writes it); `Histogram` is a UAV only. Both are written through the upload command list once at creation, with the initial values above.

The two dispatches bind their own set-0 layouts (`Renderer::GetExposureHistogramLayout`, `Renderer::GetExposureAdaptLayout`) because a compute pass binds nothing of the view (§6.3.6): `HistogramCS` declares `ExposureInput` at `t0` and the histogram at `u0`, `ExposureAdaptCS` the exposure buffer at `u0` and the histogram at `u1`.

**Read-back.** Pass 10 copies `ExposureBuffer` into a host-visible staging buffer, one per frame in flight, and `RendererStats::Exposure` reads the copy two frames later exactly as `OverflowingClusters` does (§6.15) — the
slot of the frame in flight, which is the only fenced one (§6.6.4). The renderer's own use of the exposure -- the pass-5 clear of §6.6.2 -- reads the same value, so the clear divides by an exposure two frames old; at any adaptation speed in §6.4.3's range that is indistinguishable from the current one.

### 6.10.4 Tonemap and composite (`TonemapPS`, fullscreen → `Ldr`)

**`TonemapConstants`** (16 B):

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `BloomEnabled` | uint | 0 or 1 |
| 4 | `BloomIntensity` | float | 0..1 |
| 8 | `Vignette` | float | 0..1 |
| 12 | `DebugView` | uint | `DebugViewMode` (§6.17) |

Per pixel:

1. `hdr = SceneColor[px].rgb`.
2. If `BloomEnabled`: `hdr = lerp(hdr, bloom(uv).rgb, BloomIntensity)`, bloom sampled with `LinearClamp` (`BloomIntensity` 0..1, default 0.04).
3. `hdr *= ExposureBuffer[0]`.
4. `tone = Tonemap(hdr)`, chosen by the `TONEMAPPER` permutation; output in [0, 1].
5. Vignette: `d = length(uv − 0.5) · 1.41421356` (0 at the centre, 1 at the corners); `tone *= 1 − Vignette · d²` (`Vignette` 0..1, default 0).
6. `srgb = LinearToSrgb(saturate(tone))`.
7. Dither before 8-bit quantisation: `srgb += (InterleavedGradientNoise(px) − 0.5) / 255`.
8. `Ldr[px] = (srgb, dot(srgb, (0.299, 0.587, 0.114)))`: alpha holds luma for FXAA.

**Tonemappers** (all take linear, exposed Rec.709 and return display-linear [0, 1]):

**ACES (default)**: Stephen Hill's fit of the ACES RRT+ODT. Matrices multiply column vectors, `v' = M · v`, with rows as written:

| Row | `ACESInput` | `ACESOutput` |
|---|---|---|
| 0 | 0.59719, 0.35458, 0.04823 | 1.60475, −0.53108, −0.07367 |
| 1 | 0.07600, 0.90834, 0.01566 | −0.10208, 1.10813, −0.00605 |
| 2 | 0.02840, 0.13383, 0.83777 | −0.00327, −0.07276, 1.07602 |

- `RRTAndODTFit(v) = (v · (v + 0.0245786) − 0.000090537) / (v · (0.983729 · v + 0.4329510) + 0.238081)`, per channel.
- `ACES(c) = saturate(ACESOutput · RRTAndODTFit(ACESInput · c))`.

**AgX**: the minimal AgX of Wrensch 2023 (Sobotka's AgX). Matrices are given as **columns**: `v' = c0 · v.r + c1 · v.g + c2 · v.b`.

| Column | `AgxInset` | `AgxOutset` |
|---|---|---|
| c0 | 0.842479062253094, 0.0423282422610123, 0.0423756549057051 | 1.19687900512017, −0.0528968517574562, −0.0529716355144438 |
| c1 | 0.0784335999999992, 0.878468636469772, 0.0784336 | −0.0980208811401368, 1.15190312990417, −0.0980434501171241 |
| c2 | 0.0792237451477643, 0.0791661274605434, 0.879142973793104 | −0.0990297440797205, −0.0989611768448433, 1.15107367264116 |

1. `v = AgxInset · c`.
2. Log encode with `minEv = −12.47393`, `maxEv = 4.026069`: `v = clamp(log2(max(v, 1e-10)), minEv, maxEv)`; `v = (v − minEv) / (maxEv − minEv)`.
3. Sigmoid polynomial, with `x2 = v²` and `x4 = x2²`: `v = 15.5·x4·x2 − 40.14·x4·v + 31.96·x4 − 6.868·x2·v + 0.4298·x2 + 0.1191·v − 0.00232`.
4. `v = AgxOutset · v`; the result is `saturate(pow(max(v, 0), 2.2))`.

**Khronos PBR Neutral** (Khronos 2024), with `startCompression = 0.8 − 0.04` and `desaturation = 0.15`:
1. `x = min(c.r, c.g, c.b)`; `offset = x − 6.25 · x²` if `x < 0.08`, else 0.04; `c −= offset`.
2. `peak = max(c.r, c.g, c.b)`. If `peak < startCompression`, return `c`.
3. `d = 1 − startCompression`; `newPeak = 1 − d² / (peak + d − startCompression)`; `c *= newPeak / peak`.
4. `g = 1 − 1 / (desaturation · (peak − newPeak) + 1)`; return `lerp(c, (newPeak, newPeak, newPeak), g)`.

**Linear:** `saturate(c)` (debugging only).

**How the choice is made.** `PostProcessSettings::ToneMapper` selects a *permutation*, not a branch, so the renderer builds one `TonemapPS` pipeline per tonemapper and `PipelineCache` keeps one of each; a scene that never leaves the default compiles only the default. `TonemapperType`'s enumerator values are `Common/Permutations.hlsli`'s `TONEMAPPER_*` values, which is what `ShaderLibrary::Get` is asked for.

The four curves live in `Common/Tonemap.hlsli` and are the section's arithmetic and no other: ACES's matrices multiply column vectors and are written with their rows in order, which is also the order an HLSL `float3x3` constructor fills, and each of ACES's rows sums to one so white stays white through both matrices. AgX's are given as columns and applied by hand for the same reason. `Tonemap: reference values` in 13 §13.3.2 checks all four, and the vignette of step 5, against an independent CPU implementation of this section.

### 6.10.5 Output encoding

- The swapchain and every LDR target are **UNORM**. The tonemap pass applies the exact sRGB OETF:
  `LinearToSrgb(c) = c ≤ 0.0031308 ? 12.92·c : 1.055·pow(c, 1/2.4) − 0.055` (and the inverse `SrgbToLinear` for overlay inputs).
- **Why not an `_SRGB` swapchain:** ImGui and overlay colours are authored and blended as sRGB values on a UNORM target, and FXAA wants perceptual input. A single explicit encode point means no double-gamma bugs.
- HDR display output (scRGB/PQ) is out of scope for 1.0.

### 6.10.6 Quality presets

| Setting | Low | Medium (default) | High | Ultra |
|---|---|---|---|---|
| `CascadeResolution` | 1024 | 2048 | 2048 | 4096 |
| Cascade count cap | 2 | 4 | 4 | 4 |
| `SHADOW_QUALITY` | 0 (PCF 3×3) | 1 (PCSS) | 1 | 1 |
| `BlockerSampleCount` / `FilterSampleCount` | n/a | 16 / 16 | 16 / 32 | 32 / 48 |
| `MaxPenumbraTexels` | n/a | 16 | 16 | 16 |
| `SpotAtlasResolution` | 1024 | 2048 | 4096 | 4096 |
| Shadowed spot cap | 4 | 8 | 16 | 16 |
| Point cube face resolution | 256 | 512 | 512 | 1024 |
| Shadowed point cap | 1 | 2 | 4 | 4 |
| GTAO | off | half res, 2 slices × 4 steps | half res, 3 × 6 | full res, 4 × 8 |
| Bloom | on | on | on | on |

The preset caps combine with `RenderSettings` (§6.11) by taking the minimum. Changing the preset recreates the affected `FrameResources` at the next `Render`.

**Implemented so far:** the cascade rows, the spot and point caps and the GTAO row, by
`SceneRenderer::SetQuality`, `GetShadowPreset` and `GetGtaoPreset`. The Bloom row is "on" at all four
because §6.10.2's chain depends only on the resolution: it is created at every quality and only
`PostProcess.Bloom` turns it off. `RenderSettings` (§6.11) does not exist yet, so for now
`SceneRendererSpecification::Quality` is the source of the preset and takes no minimum with
anything; `NOTE (M9.8)` records that.

The GTAO row is the slice count and the step count of §6.9.3 together with the pyramid resolution:
"half res" means `AOResSize = (ceil(W/2), ceil(H/2))` and the pyramid's five levels are built from
that, "full res" means `AOResSize` equals the internal resolution and `PrefilterDepthCS` runs with
`MIP0 = 1`. A quality whose row says "off" creates no AO resources at all, `HasGtao()` is false, the
forward pass binds the 1×1 white occlusion substitute and `RenderAmbientOcclusion` dispatches nothing.

### 6.10.7 Anti-aliasing and resample (`FxaaPS` → `Output`)

`Output` is RGBA8_UNORM at output resolution. The pass runs at output resolution and samples `Ldr` (internal resolution) with `LinearClamp`.

**Constants.** The pass reads the post chain's one set-1 `b0`: `PostPassConstants` of `ShaderInterop.h`, 32 bytes -- §6.10.4's four tonemap fields, then `InputTexelSize` (float2, 1 / the internal texture's size) and 8 bytes of padding. A cbuffer's members start at their own offset zero, so `Fxaa.hlsl` names the tonemap's four fields to get past them. `RenderTonemap` writes the whole buffer once a frame and the FXAA pass binds it as it stands; the pass rewrites nothing.

- **`FXAA = 1`** (`PostProcess.AA == FXAA`): the filter of FXAA 3.11's PC "Quality" path (Lottes 2011), ported to HLSL in `Fxaa.hlsl`. Per output pixel:
  1. Read the neighbourhood's five lumina -- the centre and the four diagonal neighbours -- from the `.a` channel the tonemapper wrote, and their `lumaMin`, `lumaMax` and `lumaRange`.
  2. **Early out** unless `lumaRange ≥ max(fxaaQualityEdgeThresholdMin, lumaMax * fxaaQualityEdgeThreshold)`, with `fxaaQualityEdgeThreshold = 0.166` and `fxaaQualityEdgeThresholdMin = 0.0833`. The two thresholds are the section's named constants; the min keeps dark detail from being skipped for being dark.
  3. **Direction.** `dir = (-((NW + NE) - (SW + SE)), (NW + SW) - (NE + SE))`, then `dirReduce = max((NW + NE + SW + SE) * 0.25 * fxaaQualityEdgeThreshold, 1/128)` and `rcpDirMin = 1 / (min(|dir.x|, |dir.y|) + dirReduce)`. The step along the edge is `clamp(dir * rcpDirMin, ±2) * fxaaQualityRcpFrame`, where `fxaaQualityRcpFrame = 1 / internalSize`: the search never looks further than two texels either way.
  4. **Blur.** The centre and the taps at ±1 and ±2 steps, each dropped if its own luma falls outside `[lumaMin, lumaMax]` -- which is what stops the filter mixing across a boundary it was only asked to soften. The average of what survives is `blurred`.
  5. **Blend.** `deviation = |blurred.a - lumaCentre| / max(lumaRange, 1e-5)` and `blend = saturate(lerp(fxaaQualitySubpix, 1, 1 - deviation))`, with `fxaaQualitySubpix = 0.75`; the pixel is `lerp(centre.rgb, blurred.rgb, blend)` and keeps the centre's alpha.

  A subpixel blend that *shrinks* with `deviation` would undo the filter in exactly the case it exists for: at a hard edge the blur legitimately reaches the opposite extreme, `deviation` reaches 1 and the blend would reach 0. So `fxaaQualitySubpix` is the **least** the pixel moves, and no pixel is ever replaced outright.

  **A 45° boundary is the method's blind spot**, not this port's. The gradient is built from the four diagonal neighbours, and for a boundary at exactly 45° opposite pairs of them sit symmetrically about it, so the gradient cancels, no direction is found and nothing is filtered. This is true of FXAA quality as published; scenes are not usually made of nothing but 45° edges.
- **`FXAA = 0`:** a bilinear copy.

When `RenderScale = 1`, the pass is a 1:1 filter. Otherwise FXAA runs on the internal-resolution neighbourhood around the output pixel's UV, which doubles as the upscale.

## 6.11 Render settings and scripting

`RenderSettings` has exactly these four keys. It lives in the project settings `Rendering` section (`Settings.Rendering`, chapter 10 §10.2.2). It is applied by `SceneRenderer::SetSettings` and readable and writable at runtime from Lua as `Renderer.Settings.<Field>` (chapter 09):

| Field | Type | Default | Range | Effect |
|---|---|---|---|---|
| `Quality` | enum `Low`, `Medium`, `High`, `Ultra` | `Medium` | | preset of §6.10.6 |
| `VSync` | bool | true | | `SceneRenderer::SetSettings` (and a Lua write of `Renderer.Settings.VSync`) calls `Window::SetVSync(value)`. The renderer keeps no VSync state of its own: `GraphicsDevice::BeginFrame` reads the effective value with `Window::IsVSync()` every frame (§6.2.7 step 6) and recreates the swapchain when it differs from the current present mode (§6.2.6), so the change applies at the next `BeginFrame`. |
| `RenderScale` | float | 1.0 | 0.5–2.0 | internal resolution = output × scale (min 64×64) |
| `MaxShadowedPointLights` | int | 4 | 0–4 | min with the preset cap |

Out-of-range values are clamped with one Warn per field (tag `Renderer`).

## 6.12 Editor rendering features (editor library, via pass hooks)

All of these live in `Editor/Source/Editor/Gizmos/` and are registered through `SceneRenderer::AddPassHook` (§6.6.10).

### 6.12.1 Entity ID pass (`AfterPrepass`)

- `EntityId`: R32_UINT render target, internal resolution, cleared to 0. Depth test `GreaterOrEqual` against `Depth`, no depth write.
- Pipeline `EntityIdVS`/`EntityIdPS` (`ALPHA_MODE` 0/1), drawing the main view's Opaque/Mask batches. The pixel shader outputs `Instances[...].PickId`.
- Blend items are drawn afterwards, one by one, with depth test `GreaterOrEqual`, so a transparent object is pickable where it is the front-most surface.
- Icon quads (§6.12.4) write their entity's `PickId`, with an alpha test at 0.5.

### 6.12.2 Picking readback

**`EntityPicker`** (editor, main thread)

| Operation | Parameters | Returns | Behaviour |
|---|---|---|---|
| `RequestPick` | `uint32_t outputX`, `uint32_t outputY` (output-resolution pixel, viewport-local) | | starts the asynchronous path below |
| `PollResult` | none | `std::optional<UUID>` | `std::nullopt` until the result is ready (≥ 2 frames after the request); then returns it exactly once. UUID 0 = empty space. |
| `PickImmediate` | `SceneRenderer& renderer`, `const RenderScene& scene`, `uint32_t outputX`, `uint32_t outputY` | `UUID` | synchronous path, used by RPC; UUID 0 = empty space |

**Asynchronous (mouse click):**
1. Scale the coordinates to internal resolution: `floor(x × internal / output)`.
2. After pass 2h, `copyTexture` the 1×1 region to an `nvrhi::StagingTexture` (`CpuAccessMode::Read`, R32_UINT 1×1). The `PickIdToEntity` vector of that frame is kept in a ring of 3.
3. Two frames later, after `BeginFrame` has waited on the fence, `mapStagingTexture` → read the value `v` → `PickIdToEntity[v]`. `v = 0` gives UUID 0 (empty space: the caller clears the selection).

**Synchronous (`viewport.pick` RPC):** render a frame, copy, `WaitIdle()`, map, then resolve.

### 6.12.3 Selection outline (`AfterTonemap`, `OutlinePS`, fullscreen over `Output`)

- **Inputs:** `EntityId` (point-sampled at the corresponding internal-resolution texel), and `SelectionMask`, a `StructuredBuffer<uint>` indexed by `PickId`: 0 = not selected, 1 = selected, 2 = descendant of a selected entity. It is written per frame from `Selection`.
- **Per output pixel p:** `m(q) = SelectionMask[EntityId[q]]`. If `m(p) == 0`:
  - if any neighbour at offsets `(±1,0), (0,±1), (±2,0), (0,±2), (±1,±1)` (internal texels) has `m = 1`, output orange `(1.0, 0.5, 0.0)` with alpha 1;
  - else, if any of the 4 direct neighbours has `m = 2`, output yellow `(1.0, 0.85, 0.2)` with alpha 0.8;
  - else discard.
- Alpha blending `SrcAlpha / OneMinusSrcAlpha`. Colours are given in sRGB (the output is sRGB-encoded).

### 6.12.4 Grid, icons and debug visualisation

**Grid** (`GridPS`, `AfterTonemap`, fullscreen, blended over `Output`). Per pixel:

1. Unproject: `near = InverseViewProjection · (ndc, 1, 1)` and `far = InverseViewProjection · (ndc, 0, 1)`, each divided by w.
2. Intersect with the plane y = 0: `t = −near.y / (far.y − near.y)`; discard if `t < 0` or `t > 1`; `P = lerp(near, far, t)`.
3. Scene depth test: `clip = ViewProjection · P`, `gridDepth = clip.z / clip.w`; discard if the point-sampled `Depth` is `> gridDepth + 1e-6` (the scene is in front, reversed-Z).
4. Lines: `alpha = 0`. For the grids (cell 1 m, alphaMax 0.35) and (cell 10 m, alphaMax 0.6): `coord = P.xz / cell`; `w = fwidth(coord)`; `g = abs(frac(coord − 0.5) − 0.5) / w`; `line = 1 − min(min(g.x, g.y), 1)`; `alpha = max(alpha, line · alphaMax)`.
5. Colour: the x axis (`abs(P.z) < w.y · cell`, using the 1 m grid's w) is (0.9, 0.2, 0.2); the z axis (`abs(P.x) < w.x · cell`) is (0.2, 0.4, 0.9); everything else is (0.5, 0.5, 0.5).
6. Distance fade: `alpha *= 1 − smoothstep(0.6 · F, F, length(P.xz − CameraPosition.xz))`, with `F = clamp(CameraPosition.y · 50, 50, 2000)` metres.

This is the basic `fwidth` grid of Golus 2022. Colours are in sRGB.

**Icons:** 32×32 logical-pixel camera-facing quads at the world positions of entities with a light, camera or audio source component. Textures: `Editor/Resources/Icons/{DirectionalLight,PointLight,SpotLight,Camera,AudioSource}.png` (RGBA8 sRGB).
- Drawn twice: in the ID pass (`ID_PASS = 1`, writes `PickId`, alpha test 0.5); and visibly in `AfterTonemap` (`ID_PASS = 0`), where the pixel is discarded when the scene depth is in front of the icon depth.
- Tinted with the light colour (lights) or white.

**Debug visualisation**, drawn through `DebugRenderer` by `EditorDebugDraw::Collect` each frame. The collider wireframes are drawn as **overlay** primitives (§6.6.8, pass 13, no depth), so a collider inside its mesh -- a character's capsule, a convex hull -- shows through the mesh instead of hiding in it; every other gizmo below stays depth-tested:

| What | When | Colour (linear) |
|---|---|---|
| Collider wireframes | when selected, or always if the viewport toggle "Colliders" is on | static green (0, 1, 0); dynamic blue (0.2, 0.4, 1); kinematic orange (1, 0.5, 0); trigger yellow (1, 1, 0); character controller cyan (0, 1, 1). Physics chapter 07 §7.8 defines the shapes. |
| Light range | point lights: a sphere of radius `Range`; spots: a cone of `Range`/`OuterAngle` plus the inner cone | the light colour |
| Directional light | 1 m arrow along `−DirectionToLight` | the light colour |
| Camera frustum | selected cameras: a frustum of `NearClip`..`min(FarClip, 50 m)` | white |
| Audio range | spatial sources: spheres of `MinDistance` and `MaxDistance` | (0.3, 0.8, 1) / (0.3, 0.5, 0.7) |

## 6.13 Text and UI overlay

Units: screen-space positions and sizes are **logical pixels**, i.e. framebuffer pixels ÷ the window content scale (`Window::GetContentScale().y`; headless = 1). The origin is the top-left of the game view, +X right, +Y down. `UI.GetScreenSize()` returns the logical size.

### 6.13.1 Fonts

Font assets are baked by the font importer (04 §4.4.7): a single-channel SDF atlas (`R8_UNORM`), `GlyphPixelSize` 48 px, `SdfSpread` 8 px, on-edge value 128/255, plus glyph metrics (`Glyph::AtlasUV`, `Size`, `Bearing` with +Y down, `Advance`) and kerning. The renderer only samples it.

### 6.13.2 Layout (shared by screen and world text; `TextLayout::Build`)

1. Decode UTF-8. Invalid sequences become U+FFFD, rendered as `?`. A codepoint without a glyph uses `?` (U+003F).
2. `scale = size / font.GetLineHeight()`, where `size` is `TextComponent.Size` in logical pixels for screen text, `WorldSize` in metres for world text, or the `size` argument of `UI.DrawText`.
3. Lines are split at `\n`. Line i's baseline is `ascent·scale + i · LineHeight · scale` below the block top.
4. Pen advance per glyph: `Advance + Kerning(prev, cur)`, scaled.
5. Quad per glyph: top-left = `pen + Bearing · scale`, size = `Glyph::Size · scale`, UV = `AtlasUV`.
6. Alignment: each line is shifted by 0 (Left), `(blockWidth − lineWidth)/2` (Center) or `blockWidth − lineWidth` (Right).
7. `MeasureText` returns `(blockWidth, lineCount · LineHeight · scale)`.

### 6.13.3 OverlayRenderer (screen space, pass 13)

**`OverlayAlign`** (uint8): `Left`, `Center`, `Right`. These are the three values of the reflected
`TextAlignment` a `TextComponent` already carries (05 §5.2), so the renderer's `OverlayAlign` is an alias of it
rather than a second enum: one layout serves a scene component and a `UI.DrawText` call, and the two must not
be able to disagree.

All positions and sizes are logical pixels; colours are linear RGBA.

| Operation | Parameters | Returns | Behaviour |
|---|---|---|---|
| `BeginFrame` | `glm::vec2 logicalSize`, `float contentScale` | | clears the quad list; called once per frame before any `UI.*` call and before `SceneRenderer::Render` (see the note below) |
| `DrawRect` | `const glm::vec2& position`, `const glm::vec2& size`, `const glm::vec4& color` | | solid quad, `position` = top-left |
| `DrawImage` | `const Texture2D& texture`, `const glm::vec2& position`, `const glm::vec2& size`, `const glm::vec4& tint` = (1, 1, 1, 1), `const glm::vec2& uvMin` = (0, 0), `const glm::vec2& uvMax` = (1, 1) | | textured quad |
| `DrawText` | `std::string_view text`, `const glm::vec2& position`, `float size`, `const glm::vec4& color`, `const Font& font`, `OverlayAlign align` = `Left` | | layout per §6.13.2; `position` is the top-left (Left), top-centre (Center) or top-right (Right) of the text block |
| `MeasureText` | `std::string_view text`, `float size`, `const Font& font` | `glm::vec2` | §6.13.2 step 7; const |
| `Render` | `nvrhi::ICommandList* commandList`, `const FrameResources& resources` | | pass 13, into the frame's `Output`; builds and caches its own no-depth framebuffer over it |

- **Who clears, and when.** A game's UI draws from Lua, which runs *before* the layer renders, so a list
  cleared when the frame is recorded would erase every `UI.*` call of that frame. The list is therefore
  cleared once per frame at the start of the update, and `SceneRenderer::Render` begins the frame itself
  only when nobody else did. `SceneRenderer::BeginOverlayFrame()` is that call for a layer that draws UI;
  it also carries the display's content scale, which comes from the window.

- **Vertex** (36 B): `float2 Position` (output framebuffer pixels = logical × content scale), `float2 UV`, `float4 Color` (linear), `uint Mode` (0 solid, 1 textured, 2 SDF).
- **`OverlayConstants`** (16 B, volatile CB): offset 0 `InvOutputSize` (float2, 1 / output framebuffer size in pixels), offset 8 `Padding` (float2, 0). `OverlayVS` outputs `position = (Position · InvOutputSize * float2(2, -2) + float2(-1, 1), 0, 1)` — one Y flip, because NDC is Y-up (§6.1.1) while pixel space is Y-down.
- **Capacity:** 16,384 quads per frame (dynamic vertex buffer + a static index buffer of 6 indices per quad). Overflow drops quads, with Warn once per second.
- **Order:** draw calls are in submission order (painter's algorithm). `SceneRenderer` submits screen-space `TextComponent`s first, in entity creation order, then the Lua `UI.*` calls in call order. A new draw starts whenever the texture changes.
- **Shader** (`OverlayPS`):
  - `col = Color`; Mode 1 multiplies by the texture (sRGB-decoded texel);
  - Mode 2 uses `d = atlas.r; w = 0.7 · fwidth(d); a = smoothstep(0.5 − w, 0.5 + w, d); col.a *= a`;
  - output `float4(LinearToSrgb(col.rgb), col.a)`.

  Blending is `SrcAlpha / OneMinusSrcAlpha` on `Output` (sRGB-space blending, the accepted convention for UI).
- **Screen `TextComponent` placement:** the anchor point on the screen is `(ax·W, ay·H)`, with `(ax, ay)` = (0, 0) for TopLeft, (0.5, 0) Top, (1, 0) TopRight, (0, 0.5) Left, (0.5, 0.5) Center, (1, 0.5) Right, (0, 1) BottomLeft, (0.5, 1) Bottom, (1, 1) BottomRight. Then `+ Offset`. The text block is positioned so that the **same** relative point of its bounding box sits on that point: block top-left = `anchorPoint + Offset − (ax·blockW, ay·blockH)`.

### 6.13.4 Lua immediate API mapping

`UI.DrawText(text, x, y, size, color, font, align)` → `OverlayRenderer::DrawText`. `UI.DrawRect`, `UI.DrawImage` and `UI.MeasureText` map one-to-one. `UI.GetScreenSize()` returns the logical size. Calls are valid during script update callbacks and are drawn in the current frame. Calls outside a frame (e.g. in `OnCreate` during scene load) are recorded into the next frame.

### 6.13.5 World-space text (pass 7)

- **Quads:** from §6.13.2 with `size = WorldSize`, in the text's local plane (+X right, +Y up, so layout's +Y down is negated). Anchored so the block's anchor point (same `(ax, ay)` table) is at the entity origin.
- **Orientation:**
  - `Billboard = true`: the quad basis is the camera's right and up vectors, scaled by the entity's world scale (x, y) and positioned at the entity's world position;
  - `Billboard = false`: the entity's world matrix (text in local XY, facing +Z).
- **Rendering:** `WorldTextVS`/`WorldTextPS`, the SDF shader in linear HDR (colour × `exposure⁻¹`, like debug lines, so text keeps its nominal brightness). Depth test `GreaterOrEqual`, no write, alpha blending, back-to-front by distance after transparent meshes. Double-sided: cull none.
- **Picking:** world text is pickable in the editor via an extra draw in the ID pass with alpha test 0.5. **Not implemented yet**: the ID pass has no text draw, so a `Text` entity is picked through its other components alone. See [16-ImplementationPlan.md](16-ImplementationPlan.md) M14.4.

## 6.14 SceneRenderer API, frame resources and screenshots

### 6.14.1 Interface

**`SceneRendererSpecification`**

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `OutputWidth` | uint32 | 1280 | 16..16384 |
| `OutputHeight` | uint32 | 720 | 16..16384 |
| `EnableEntityIdPass` | bool | false | editor viewports pass true |
| `PresentToBackbuffer` | bool | false | pass 14 (§6.6.1) records a blit of Output to the swapchain. The runtime passes true; an editor viewport leaves it false and shows Output in an ImGui image instead (§6.6.9) |
| `DebugName` | string | `"SceneRenderer"` | prefix of texture debug names (§6.14.2) |

**`SceneRenderer`** (main thread)

| Operation | Parameters | Returns | Behaviour |
|---|---|---|---|
| constructor | `GraphicsDevice& device`, `const SceneRendererSpecification& specification` | | |
| `SetOutputSize` | `uint32_t width`, `uint32_t height` | | takes effect at the next `Render` |
| `SetContentScale` | `float scale` | | for logical-pixel overlay units (§6.13) |
| `SetSettings` | `const RenderSettings& settings` | | §6.11 |
| `WarmPipelines` | `const RenderScene& scene` | | §6.3.5 |
| `Render` | `const RenderScene& scene` | | records and executes one command list (§6.6.1) |
| `GetOutput` | none | `nvrhi::ITexture*` | RGBA8_UNORM, sRGB-encoded, output size |
| `GetDepth` | none | `nvrhi::ITexture*` | D32_FLOAT, internal size |
| `ReadbackOutput` | none | `Result<ImageData>` | §6.14.4 |
| `AddPassHook`, `SetEntityIdPassEnabled` | | | §6.6.10 |
| `GetOverlay` | none | `OverlayRenderer&` | |
| `GetDebug` | none | `DebugRenderer&` | |
| `GetStats` | none | `const RendererStats&` | GPU timings are from 2 frames ago (§6.15) |

`ImageData` = `{ uint32_t Width, Height; std::vector<uint8_t> Pixels; }`: RGBA8, rows top to bottom, alpha forced to 255.

**Ownership:** `SceneRenderer` is owned by a `Scope` in the layer or panel that created it.
- It owns its `FrameResources`, command list, per-frame buffers, `ExposureBuffer`, shadow resources, `OverlayRenderer` and `DebugRenderer`.
- It never owns assets.
- Multiple `SceneRenderer`s may exist. Each renders independently, so editor thumbnails don't disturb viewport exposure.

### 6.14.2 FrameResources

Created by `FrameResources::Create(device, internalSize, outputSize, quality, enableEntityId)`. Every texture has a debug name `"<SceneRenderer name>/<texture name>"`.

| Texture | Format | Size | Usage flags |
|---|---|---|---|
| `Depth` | D32_FLOAT | internal | render target (depth), SRV |
| `Normals` | RG16_SNORM | internal | RT, SRV |
| `SceneColor` | RGBA16_FLOAT | internal | RT, SRV |
| `AmbientOcclusion` (+ `AODepthMips`, `AORaw`, `AOPing`) | §6.9.1 | | UAV, SRV |
| `BloomChain[L]` | RGBA32_FLOAT | §6.10.2 | UAV, SRV |
| `Ldr` | RGBA8_UNORM | internal | RT, SRV |
| `Output` | RGBA8_UNORM | output | RT, SRV, copy source |
| `EntityId` (editor) | R32_UINT | internal | RT, SRV, copy source |
| shadow textures | §6.8.1 | by quality | |

**Recreation:** `SceneRenderer::Render` compares (internal size, output size, quality, EntityId flag) with the current values. On a change it drops the handles and creates new ones. NVRHI keeps the old textures alive until in-flight command lists finish, so no `WaitIdle` is needed. Hooks get `OnResize`. Cluster AABBs are flagged for rebuild, and exposure `Reset = 1`.

> **NOTE (implementation).** The output size has to be compared in its own right: §6.6.1
> floors the internal resolution at 64×64, so a 16×16 output and a 64×48 one share an
> internal size while their `Output` targets do not. Comparing the internal size alone left
> the smaller frame drawing into the larger set's `Output` — which the validation layers do
> not catch, because a viewport of 16×16 into a 64×48 attachment is legal, and the readback
> that then copies the `Output` into a staging texture of the size asked for walks off the
> end of it. `SceneRenderer` therefore remembers the output size it built the set for
> (`m_DesiredOutputWidth/Height`), and
> `Tests/Basalt/Renderer/PrepassTests.cpp` "Renderer: an output size below the internal floor
> still recreates the frame" fails without it.

Two things a recreation has to carry with it, both of which fail silently if they are
forgotten:

- **Every cached framebuffer is dropped.** A framebuffer binds the textures it was built
  from, so one that outlived its set keeps drawing the frame into textures that are no
  longer the renderer's. The image is then wrong rather than broken, because NVRHI keeps
  the released textures alive until in-flight command lists finish.
- **The new textures' prior state is declared on the coming frame's command list.** NVRHI
  tracks texture state per command list and has no record of a texture it has not seen in
  this list, so the first pass to bind one reports an unknown prior state. Declaring it on
  a command list of its own does not help: the record does not survive the list.

### 6.14.3 Resource lifetime summary

| Object | Owner | Lifetime |
|---|---|---|
| `nvrhi::IDevice` and swapchain | `GraphicsDevice` | application |
| shader blobs, pipelines, samplers, BRDF LUT, built-in textures | `Renderer` (static facade) | `Renderer::Initialize` → `Shutdown` |
| asset GPU data (`Texture2D`, `Mesh`, `EnvironmentMap`, `Font`, `MaterialRenderData`) | the asset (`Ref`, owned by the asset manager) | asset lifetime; replaced in place on hot reload |
| frame textures, per-frame buffers | `SceneRenderer` | `SceneRenderer` lifetime; recreated on resize or quality change |
| `RenderScene` | the layer that extracts it (member, reused each frame) | one frame |

### 6.14.4 Screenshots (`ReadbackOutput`)

1. Create (or reuse, if the size matches) an `nvrhi::StagingTexture` with `CpuAccessMode::Read`, the size and format of `Output`.
2. `copyTexture(staging, Output)` in a command list, then `executeCommandList`.
3. `WaitIdle()`.
4. `mapStagingTexture` → copy row by row, respecting `rowPitch`, into `ImageData`, forcing alpha to 255 → `unmapStagingTexture`.

PNG encoding (`stb_image_write`) happens on a worker thread (chapter 11 `viewport.screenshot`). With `--null-gpu`, `ReadbackOutput` returns `Error{InvalidState, "No graphics device"}`.

## 6.15 GPU timing and statistics

- **Timers:** each pass (and each hook) has one `nvrhi::TimerQueryHandle` per frame in flight (`device->createTimerQuery()`), with `commandList->beginTimerQuery` / `endTimerQuery` around the pass. After `BeginFrame` has waited on a slot's fence, `device->pollTimerQuery(q)` is true, and `device->getTimerQueryTime(q)` (seconds) is read, then `resetTimerQuery(q)`. This adds 2 frames of latency.
**Implemented:** the passes of §6.6.1 that exist record a timer around themselves -- `GTAO`, `Bloom`, `LightCulling`, `ForwardOpaque`, `Skybox`, `ForwardTransparent`, `Wireframe` (8w), `Tonemap`, `AntiAliasing`, `AutoExposure` and `Present` -- into `RendererStats::PassGpuMs` in that order, and `GpuFrameMs` is their sum. The queries of a slot are read at the start of the frame that reuses the slot, i.e. two frames later, and returned to a pool that the next frames reuse rather than creating and destroying one set per frame. A query that has not resolved when its slot comes round is left in place and simply missing from that frame's times. A device that cannot create a timer query logs one warning and records none at all, so the statistics stay empty rather than wrong.
- **Smoothing:** the stats panel shows an exponential moving average, `α = 0.1`. `stats.get` (chapter 11) returns both the raw and the smoothed values.

**`RendererStats`** (counts are per `Render` call; GPU times are from 2 frames ago)

| Field | Type | Meaning |
|---|---|---|
| `DrawCalls` | uint32 | `drawIndexed` / `draw` calls issued (all views) |
| `OpaqueDrawCalls` | uint32 | draw calls issued by pass 5, forward opaque (main view, Opaque + Mask) |
| `Instances` | uint32 | instances drawn (all views) |
| `Triangles` | uint64 | main view + shadows |
| `VisibleSubmeshes` | uint32 | main view |
| `CulledSubmeshes` | uint32 | main view |
| `CulledObjects` | uint32 | main view: mesh entities (distinct `PickId`) whose submeshes were **all** culled |
| `Lights` | uint32 | `LightCount` uploaded |
| `OverflowingClusters` | uint32 | `RendererFeedback[0]` of two frames ago: how many clusters hit the 128-light cap (section 6.6.4) |
| `ShadowViews` | uint32 | cascades + spot tiles + cube faces rendered |
| `Exposure` | float | `ExposureBuffer[0]` of two frames ago: the exposure multiplier the tonemap applied (§6.10.3) |
| `GpuFrameMs` | float | sum of the pass timers |
| `PassGpuMs` | vector of (string name, float ms) | in pass order, hooks included; names per §6.6.1 |
| `GpuMemoryBytes` | uint64 | `GpuMemoryTracker` estimate (below) |

`GpuMemoryTracker`: each texture and buffer created by engine code is registered with `width × height × depth × arrayLayers × bytesPerTexel × (mips > 1 ? 4/3 : 1)` (or `byteSize` for buffers) and unregistered on destruction. It is an estimate, labelled "estimated" in the UI.

## 6.16 Error handling summary

| Situation | Detection | Behaviour | Log (tag `Renderer` unless noted) |
|---|---|---|---|
| No Vulkan loader or device | `GraphicsDevice::Create` | `Result` error → message box, exit 3 (01 §1.7) | Critical |
| Shader blob missing | `ShaderLibrary::Get` returns null | Pipelines using it are null; their passes are skipped (Error once per pass). If a **core** pass (prepass, forward, tonemap, present) is missing, `SceneRenderer` clears `Output` to magenta `(1, 0, 1)` every frame and logs Critical once. `Renderer::Initialize` treats a missing core blob as fatal (exit 3, 01 §1.7). | Error / Critical |
| Shader permutation missing | `FindPermutationInBlob` false | same as a missing blob, for that permutation; materials fall back to the `ErrorMaterial` pipeline | Error with `FormatShaderNotFoundMessage` |
| Pipeline creation fails | `createGraphicsPipeline` returns null | same as a missing shader; the key is remembered and not retried until `PipelineCache::Clear` | Error once per key |
| Texture/buffer creation fails (out of memory) for an asset | null handle | the asset becomes its error asset (04 §4.8) | Error `"Failed to create <kind> '<name>' (<details>): out of GPU memory"` |
| Frame resource creation fails | null handle in `FrameResources::Create` | retry with `RenderScale` halved, down to 0.5; if it still fails → device-lost-style fatal exit (§6.2.10) | Error, then Critical |
| Device lost | §6.2.10 | autosave (editor), message box, exit 3 | Critical (`Vulkan`) |
| Validation error | messenger | continue; counts as a test failure | Error (`Vulkan`) |
| NaN/Inf world matrix | extraction | item skipped | Warn once per entity |
| Mesh or material not loaded yet | extraction | the mesh is skipped this frame; the material falls back to its placeholder (04 §4.8) | none |
| No active camera | extraction | black output + overlay text "No active camera" | Warn once per scene |
| Instance, line, quad or cluster capacity exceeded | counters | excess dropped (§6.4.7, §6.6.8, §6.13.3, §6.6.4) | Error/Warn, rate-limited |
| Wireframe unsupported | `GpuInfo::SupportsWireframe` | Lit view plus overlay note | Warn once |

## 6.17 Debug views

`DebugViewMode` comes from the editor viewport menu or the RPC `viewport.setDebugView`. It reaches `ViewConstants.DebugView` and `TonemapConstants.DebugView`.

| View | Implementation |
|---|---|
| `Lit` | normal rendering |
| `Normals` | `ForwardPS` outputs `N_world × 0.5 + 0.5`; the tonemap pass bypasses exposure, bloom and the tonemapper (`Linear`, exposure 1) |
| `AmbientOcclusion` | `ForwardPS` outputs `v` (GTAO visibility × material AO) as grey; tonemap bypassed |
| `ShadowCascades` | Lit, multiplied by the cascade tint: 0 = (1, 0.25, 0.25), 1 = (0.25, 1, 0.25), 2 = (0.25, 0.25, 1), 3 = (1, 1, 0.25); beyond the shadow distance = no tint |
| `Overdraw` | the forward opaque pass is drawn with depth test **off** and additive blending, outputting 0.1 per fragment; the tonemap pass maps the value through the ramp black → blue (0.2) → green (0.5) → red (1.0+); tonemap bypassed |
| `Wireframe` | Lit, then every visible mesh drawn again with `RasterFillMode::Wireframe`, `WireframePS` outputting white × `exposure⁻¹` in pass 8; requires `fillModeNonSolid` |

### 6.17.1 What the passes do

`SceneRenderer` reads `RenderScene::DebugView` and writes the same number to `ViewConstants.DebugView` (offset 776, §6.3.7) and to `PostPassConstants.Tonemap.DebugView` (offset 12 of the post chain's one constant buffer, §6.10.6). The six values live in `Basalt/Shaders/Common/DebugView.hlsli` as `DebugViewLit` … `DebugViewWireframe`; the post chain includes that header on its own, because it does not include `Common/ShaderInterop.hlsli` and has no use for the view constant buffer in it.

The tonemap pass bypasses steps 2 to 5 of §6.10.6 -- bloom, the exposure multiply, the curve and the vignette -- for the `Normals`, `AmbientOcclusion` and `Overdraw` views. Those three are answers to a question about the frame, and a curve applied to an answer is a wrong answer. `ShadowCascades` and `Wireframe` are pictures of the frame and go through the whole chain.

| View | Notes on the implementation |
|---|---|
| `Normals` | `ForwardPS` returns `normal × 0.5 + 0.5` at the point where the shading normal is known, so emissive, unlit and masked branches all show the same normal. |
| `AmbientOcclusion` | Returns the visibility the ambient term would have used, `pow(AO.a, View.AOIntensity) × ao`, after the emissive add. With GTAO off it is the material's own AO alone. |
| `ShadowCascades` | Multiplies the lit colour by the tint of the cascade the fragment's linear depth falls in (`CascadeIndexForDepth`, the same step the shadow lookup takes, so the tint agrees with the shadow the pixel has). Beyond `Shadows.ShadowDistance` the colour is untouched, and so is it with shadows off. |
| `Overdraw` | Pass 5's pipeline is created with the depth test **off** and additive blending, and `ForwardPS` returns `0.1` grey at its first line, before any lighting. The skybox is not drawn (§6.6.6 would put a fragment behind every pixel) and the §6.6.2 clear stays **black** rather than the camera's colour divided by the exposure: the multiply that would have restored it is one of the steps this view bypasses, so the camera's colour would drift with the adaptation under a ramp whose black is black. |
| `Wireframe` | Pass 8w, marker `Wireframe`, after the transparent pass. The pipeline is the forward vertex stage with `WireframePS` and `RasterFillMode::Wireframe`; the depth test is the forward one and nothing is written to depth, so a hidden edge stays hidden and the next frame's depth is intact. The view is skipped, silently, when `GpuInfo::SupportsWireframe` is false (§6.16 wants an overlay note there, and the overlay is M14.4). |

**Test:** `Renderer: golden debug views` captures the materials scene once per view. It uses one `SceneRenderer` per view, because the six views differ in mean brightness by two orders of magnitude and the exposure of §6.10.3 adapts over the frames a renderer draws: a renderer that had just drawn the near-black overdraw frame would hand the next view an exposure adapted to it. The exposure is pinned to 1 (manual, zero compensation) so that each golden is a number rather than a moment in an adaptation.

## 6.18 Renderer tests (GPU suite, lavapipe in CI)

Each test renders headless and asserts on a read-back image or buffer. Golden images follow 13 §13.5. Validation errors fail every test (03 §3.2).

| Test | Assertion |
|---|---|
| `Renderer: clip-space orientation and winding` | §6.1.5 |
| `Math: reversed-Z projections` (CPU) | §6.1.2 table and round-trip |
| `Math: cube face basis` (CPU) | for every face, `CubeTexelToDirection(face, (0.5, 0.5)) == forward`; texel (0, 0) direction has components along `−right` and `+up`; face view matrices have determinant −1 |
| `ShaderInterop: layouts` | compile time: every size and offset of §6.3.7 is `static_assert`ed. GPU: the CPU fills one instance of each struct with field i = float(i + 1) (uints = i + 1), uploads it, and a compute shader copies each field by name into a `RWStructuredBuffer<float>` in declaration order; the readback must equal 1, 2, 3, … |
| `ShaderLibrary: every Shaders.cfg entry resolves` | every entry and permutation in §6.3.3 loads and creates a pipeline |
| `Renderer: mirrored mesh` | an entity with scale (−1, 1, 1) renders identically (mirrored) to the unmirrored reference, with no missing faces |
| `IBL: constant environment` | a uniform-radiance HDRI (1.0): the SH gives irradiance/π = 1 ± 1e-3 in 32 directions; prefiltered mips are all 1 ± 1e-3. The same case is run for a gradient environment of 1 + direction.y, whose projection is the constant case plus one degree-1 coefficient (13-Testing.md §13.3.2), and all nine coefficients are compared against the same integral done on the CPU over the cube's own texels |
| `IBL: equirect mapping` | an HDRI whose only bright texel is at u = 0.5, v = 0.5: the brightest texel of radiance mip 0 is at the centre of face −Z (index 5); one at u = 0.5, v = 0 → face +Y (index 2) |
| `IBL: BRDF LUT` | §6.7.6 reference comparison |
| `Shadows: stabilisation` | translating the camera by 0.3 texel-world-sizes leaves the cascade-0 shadow map byte-identical after re-render (texel snapping) |
| `Shadows: contact hardening` | a pole on a plane: penumbra width (measured on a scanline) at 0.1 m from the contact is < 1/3 of the width at 2 m |
| `Shadows: point light 6 faces` | a light inside a box of 6 occluder planes with holes: each hole's lit patch appears on the correct wall |
| `Clusters: overflow` | 200 overlapping point lights: `RendererFeedback[0] > 0` and the Warn is logged |
| `GTAO: flat plane` | a camera facing a plane: mean visibility > 0.98 |
| `GTAO: corner` | a 90° inner corner: visibility at the crease < 0.75 |
| `Exposure: adaptation` | constant 0.18-luminance scene → exposure converges to 1 ± 2% within 5 s of simulated time at `AdaptationSpeed` 1.5; manual mode gives exactly `2^(Comp − Manual)` |
| `Tonemap: reference values` | for inputs {0, 0.18, 1, 10} per tonemapper, `Ldr` matches CPU reference implementations within 1/255 |
| `Picking` | 3 cubes: picking their pixel centres returns their UUIDs; empty space returns nullopt |
| `Text: layout` (CPU) | `MeasureText` of "Hello\nWorld" with DefaultFont at size 32 equals stored reference metrics; anchor table positions |
| Goldens | `Cam_Materials` (metal/roughness grid + Khronos `MetalRoughSpheres`, `TextureTransformTest`, `NormalTangentMirrorTest`, `AlphaBlendModeTest`), `Cam_Shadows`, `Cam_IBL` (DamagedHelmet under a Poly Haven HDRI), `Cam_AO`, `Cam_Transparency`, `Cam_Text`, `Cam_Bloom`, every `DebugViewMode`, every quality preset |

## 6.19 References

- **API verified against:** NVRHI commit `648f745142a929a1a61c91799a3be1f6969bbcf8` (`include/nvrhi/nvrhi.h`, `include/nvrhi/vulkan.h`, `include/nvrhi/validation.h`, `src/vulkan/vulkan-device.cpp`, `src/vulkan/vulkan-texture.cpp`); ShaderMake commit `d7550f0fc69e724461eafbb0462467f2bec1b708` (`README.md`, `ShaderMake/ShaderBlob.h`). glm `1.0.3` (`8d1fd52`): `glm::lookAtRH` in `glm/ext/matrix_transform.hpp`. NVRHI's thread safety for resource creation is undocumented, hence **(unverified)** and designed around (§6.2, Q27).
- Reed, N. 2015. "Depth Precision Visualized." NVIDIA Developer Blog. https://developer.nvidia.com/content/depth-precision-visualized
- Karis, B. 2013. "Real Shading in Unreal Engine 4." SIGGRAPH 2013 course *Physically Based Shading in Theory and Practice*. https://blog.selfshadow.com/publications/s2013-shading-course/
- Heitz, E. 2014. "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs." *JCGT* 3(2). https://jcgt.org/published/0003/02/03/
- Fdez-Agüera, C. J. 2019. "A Multiple-Scattering Microfacet Model for Real-Time Image-based Lighting." *JCGT* 8(1). https://jcgt.org/published/0008/01/03/
- Google. *Filament: Physically Based Rendering in Filament.* https://google.github.io/filament/Filament.html
- Lagarde, S., de Rousiers, C. 2014. "Moving Frostbite to Physically Based Rendering 3.0." SIGGRAPH 2014 course notes (dominant direction, specular occlusion).
- Colbert, M., Křivánek, J. 2007. "GPU-Based Importance Sampling." *GPU Gems 3*, ch. 20. https://developer.nvidia.com/gpugems/gpugems3/part-iii-rendering/chapter-20-gpu-based-importance-sampling
- Křivánek, J., Colbert, M. 2008. "Real-time Shading with Filtered Importance Sampling." *Computer Graphics Forum* 27(4) (EGSR 2008).
- Ramamoorthi, R., Hanrahan, P. 2001. "An Efficient Representation for Irradiance Environment Maps." SIGGRAPH 2001.
- Sloan, P.-P. 2008. "Stupid Spherical Harmonics (SH) Tricks." GDC 2008.
- Jimenez, J., Wu, X., Pesce, A., Jarabo, A. 2016. "Practical Realtime Strategies for Accurate Indirect Occlusion." Activision Technical Memo ATVI-TR-16-01 / SIGGRAPH 2016 course.
- McGuire, M., Mara, M., Luebke, D. 2012. "Scalable Ambient Obscurance." HPG 2012.
- Jimenez, J. 2014. "Next Generation Post Processing in Call of Duty: Advanced Warfare." SIGGRAPH 2014 *Advances in Real-Time Rendering* (bloom, interleaved gradient noise, Vogel disk). http://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare
- Fernando, R. 2005. "Percentage-Closer Soft Shadows." SIGGRAPH 2005 Sketches.
- Bavoil, L. 2008. "Integrating Realistic Soft Shadows into Your Game Engine." NVIDIA white paper.
- Zhang, F., Sun, H., Xu, L., Lun, L. K. 2006. "Parallel-Split Shadow Maps for Large-scale Virtual Environments." VRCIA 2006.
- Microsoft. "Common Techniques to Improve Shadow Depth Maps." https://learn.microsoft.com/en-us/windows/win32/dxtecharts/common-techniques-to-improve-shadow-depth-maps
- Olsson, O., Billeter, M., Assarsson, U. 2012. "Clustered Deferred and Forward Shading." HPG 2012.
- Wronski, B. 2017. "Cull that cone! Improved cone/spotlight visibility tests for tiled and clustered lighting." https://bartwronski.com/2017/04/13/cull-that-cone/
- Gribb, G., Hartmann, K. 2001. "Fast Extraction of Viewing Frustum Planes from the World-View-Projection Matrix."
- Arvo, J. 1990. "Transforming Axis-Aligned Bounding Boxes." *Graphics Gems*.
- Vogel, H. 1979. "A better way to construct the sunflower head." *Mathematical Biosciences* 44.
- Cigolle, Z. H., et al. 2014. "A Survey of Efficient Representations for Independent Unit Vectors." *JCGT* 3(2). https://jcgt.org/published/0003/02/01/
- Hill, S. 2016. ACES fitted curve, `ACES.hlsl` in BakingLab. https://github.com/TheRealMJP/BakingLab/blob/master/BakingLab/ACES.hlsl
- Wrensch, B. 2023. "Minimal AgX Implementation." https://iolite-engine.com/blog_posts/minimal_agx_implementation
- Khronos Group. 2024. "Khronos PBR Neutral Tone Mapper." https://github.com/KhronosGroup/ToneMapping
- Lottes, T. 2011. "FXAA 3.11." NVIDIA.
- Khronos Group. `KHR_texture_transform` extension specification. https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_texture_transform
- Mikkelsen, M. *MikkTSpace* tangent space. http://www.mikktspace.com/
- Green, C. 2007. "Improved Alpha-Tested Magnification for Vector Textures and Special Effects." SIGGRAPH 2007 course.
- Golus, B. 2022. "The Best Darn Grid Shader (Yet)." https://bgolus.medium.com/the-best-darn-grid-shader-yet-727f9278b9d8
