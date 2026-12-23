# 04 — Asset System

This chapter defines how files on disk become engine objects: the editor imports source files, the runtime loads cooked data from `.pak` archives, and both hand out `Ref<Asset>` objects identified by handles. All code lives in `Basalt/Source/Basalt/Asset/` (runtime side) and `Editor/Source/Editor/AssetPipeline/` (import side).

## 4.1 Concepts

- **AssetHandle**: `using AssetHandle = UUID;` (a 64-bit value, [03-CoreSystems.md §3.1](03-CoreSystems.md)). `0` = null. Every asset has exactly one handle for its whole life, stable across renames and moves. Handles below `0x0000000000010000` are **reserved for built-in engine assets** (§4.9). The UUID generator re-rolls any random value below that threshold.
- **Source asset**: a file in the project's `Assets/` folder with one of these extensions (case-insensitive):

| Extension(s) | Asset type created |
|---|---|
| `.gltf`, `.glb` | `Model` (plus sub-assets) |
| `.png`, `.jpg`, `.jpeg`, `.tga`, `.bmp` | `Texture2D` |
| `.hdr`, `.exr` | `EnvironmentMap` |
| `.wav`, `.mp3`, `.flac`, `.ogg` | `AudioClip` |
| `.ttf`, `.otf` | `Font` |
| `.lua` | `Script` |
| `.scene` | `Scene` |
| `.prefab` | `Prefab` |
| `.mat` | `Material` |

  Files with any other extension are ignored (no `.meta` is created, and they are not listed). These are always ignored: files and folders whose name starts with `.`, `*.meta`, `*.tmp`, `.DS_Store`, `Thumbs.db`, `desktop.ini`.
- **Sidecar `.meta` file**: `<file>.meta` next to every source asset (`Assets/Models/Helmet.glb.meta`). It stores the handle, the asset type, the importer version, the import settings and the sub-asset handles.
  - **Decision:** sidecar files rather than one central registry file. Moving or renaming a file together with its `.meta` keeps references intact, merges cleanly in git, and agents can create assets with plain file writes followed by `asset.refresh`.
- **Sub-asset**: an asset produced by importing another asset (a `Model` produces `Mesh`, `Material`, `Texture2D` and `Prefab` sub-assets). It has its own handle, recorded in the parent's `.meta` under `SubAssets`, and its **path** is `<parent path>#<sub-asset key>` (e.g. `Models/Helmet.glb#Mesh:Helmet`). Sub-assets can't be edited directly. They change only when the parent is re-imported.
- **Runtime blob**: the single binary (or compact-JSON) form of each asset type that the engine loads (§4.6.2).
  - The importer produces it, the derived-data cache stores it, the `.pak` stores it (zstd-compressed), and both asset managers load from it through `AssetSerializer::Deserialize`.
  - **Decision:** one runtime form per type. Editor loading and runtime loading then share one code path and one set of tests, and cooking is just "copy the cached blob into the pak".
- **Derived data**: a runtime blob cached in `Cache/DerivedData/`, keyed by a hash of everything that affects it (§4.5). It is regenerable and git-ignored.
- **Cooked asset**: a runtime blob inside a `.pak`.

### 4.1.1 `.meta` file format

Every `.meta` file has this shape (JSON, written pretty-printed with a 2-space indent and a trailing newline):

| Key | Type | Meaning |
|---|---|---|
| `Format` | string, always `"AssetMeta"` | file kind |
| `Version` | int, currently `1` | `.meta` format version |
| `Handle` | hex string | the asset's handle |
| `Type` | string, an `AssetType` name (§4.2.1) | the asset's type |
| `ImporterVersion` | int | version of the importer that last wrote it |
| `Settings` | object | importer settings (§4.4); missing keys take defaults |
| `SubAssets` | object `key → hex handle` | only for `Model`; keys sorted alphabetically when written |

```json
// Assets/Models/Helmet.glb.meta
{
  "Format": "AssetMeta",
  "Version": 1,
  "Handle": "5a1c9e0f7b3d2e11",
  "Type": "Model",
  "ImporterVersion": 1,
  "Settings": {
    "Scale": 1.0,
    "RecalculateNormals": "None",
    "GenerateTangents": "IfMissing",
    "ImportMaterials": true,
    "OptimizeMeshes": true
  },
  "SubAssets": {
    "Material:Helmet_Mat": "1122334455667788",
    "Mesh:Helmet": "a0b1c2d3e4f50617",
    "Prefab:Helmet": "0f1e2d3c4b5a6978",
    "Texture:Default_albedo": "99aabbccddeeff00",
    "Texture:Default_normal": "8899aabbccddeeff"
  }
}
```

## 4.2 Asset types

| Type | Source | In-memory class (`Ref<...>`) | Notes |
|---|---|---|---|
| `Texture2D` | png, jpg, jpeg, tga, bmp (stb_image) | `Texture2D` (NVRHI texture + sampler settings) | §4.4.2. 1.0 stores textures uncompressed; BC7 is a later optimisation. |
| `EnvironmentMap` | hdr (stb_image `stbi_loadf`), exr (tinyexr) | `EnvironmentMap` (radiance cube, prefiltered cube, SH9) | GPU-processed at import ([06-Renderer.md §6.7](06-Renderer.md)) |
| `Model` | gltf, glb (cgltf) | none (a container; `GetAsset` on a Model handle returns its `Prefab` sub-asset) | Produces sub-assets: `Mesh` ×N, `Material` ×N, `Texture2D` ×N, and one `Prefab` reproducing the node hierarchy (§4.4.4) |
| `Mesh` | sub-asset of `Model`, or built-in | `Mesh` (vertex/index buffers, submeshes, bounds, CPU positions/indices) | one submesh per glTF primitive |
| `Material` | `.mat` (JSON) or sub-asset | `Material` (parameters; GPU data owned by the renderer) | [06-Renderer.md §6.5](06-Renderer.md) |
| `AudioClip` | wav, mp3, flac, ogg | `AudioClip` (encoded bytes + format info) | §4.4.6 |
| `Font` | ttf, otf | `Font` (SDF atlas texture + glyph metrics) | §4.4.7, [06-Renderer.md §6.13](06-Renderer.md) |
| `Script` | lua | `ScriptAsset` (source text, parsed `Properties` schema) | §4.4.8, [09-Scripting.md](09-Scripting.md) |
| `Prefab` | `.prefab` (JSON) or sub-asset | `Prefab` (entity subtree as JSON) | [05-ECS-Scene.md §5.6](05-ECS-Scene.md) |
| `Scene` | `.scene` (JSON) | `SceneAsset` (JSON document; instantiated into a `Scene` on load) | [05-ECS-Scene.md §5.5](05-ECS-Scene.md) |

Built-in engine assets are listed with their exact handles in §4.9. Agents can build whole games from them without importing anything.

### 4.2.1 `AssetType` and asset base class

All types in this chapter are in namespace `Basalt`, with headers under `Basalt/Asset/` unless stated.

**`AssetType`** (`uint16_t`, header `AssetTypes.h`). The values are written into `.pak` files and cooked blobs: never renumber, only append.

| Value | Name | Value | Name |
|---|---|---|---|
| 0 | `None` | 6 | `Texture2D` |
| 1 | `Scene` | 7 | `EnvironmentMap` |
| 2 | `Prefab` | 8 | `AudioClip` |
| 3 | `Model` | 9 | `Font` |
| 4 | `Mesh` | 10 | `Script` |
| 5 | `Material` | | |

Free functions: `AssetTypeToString(AssetType) → const char*` returns the name exactly as in the table (`"Texture2D"`). `AssetTypeFromString(std::string_view) → AssetType` returns `None` for an unknown name.

**`AssetFlags`** (`uint32_t` bit flags, with the bitwise operators defined):

| Flag | Bit | Meaning |
|---|---|---|
| `None` | — | 0 |
| `Builtin` | 0 | one of the reserved engine assets (§4.9) |
| `Error` | 1 | this object is a type's error/fallback asset (§4.8) |
| `SubAsset` | 2 | produced by importing a parent asset |

**`Asset`** — abstract base of every asset object.

| Member | Kind | Contract |
|---|---|---|
| `GetAssetType() → AssetType` | pure virtual | the concrete type |
| `ReplaceContents(Asset& source)` | pure virtual | `source` has the same concrete type (asserted). Moves every piece of data except handle and flags from `source` into this object, then calls `IncrementVersion()`. Used by hot reload so existing `Ref` holders see new data (§4.7). |
| `GetHandle() → AssetHandle` | | set by the asset manager when the object is registered |
| `GetFlags() → AssetFlags`, `HasFlag(AssetFlags) → bool` | | |
| `GetVersion() → uint32_t` | | starts at 0. Incremented on every `ReplaceContents` and every runtime edit of the asset's data. GPU caches (material binding sets, mesh buffers) compare it to decide whether to rebuild. |
| `IncrementVersion()` | | `+1` |

Handle and flags are writable only by `AssetManagerBase` and `BuiltinAssets`.

Rules:
- Assets are created **only** by asset managers (or `BuiltinAssets`) and owned through `Ref<Asset>`. The manager keeps one `Ref` per loaded handle in its cache. Callers keep `Ref`s as long as they use the asset. The manager drops its `Ref` only on `UnloadAsset` (editor) or shutdown.
- **Lifetime:** an asset object lives until the last `Ref` is released. GPU objects inside an asset are NVRHI handles (ref-counted), and NVRHI defers their destruction until the GPU is done with them, so releasing an asset mid-frame is safe.
- All asset objects are **main-thread only** after creation (§4.10).

### 4.2.2 Asset classes

Every class below derives from `Asset`, returns its own `AssetType` from `GetAssetType()`, and implements `ReplaceContents` as described in §4.2.1. "Getter" means a const accessor with the field's name prefixed by `Get` (`Width` → `GetWidth()`). Fields are filled only by `AssetSerializer` (§4.3.3) and the importers.

#### `Texture2D` (`Texture2D.h`)

`TextureFormat` (`uint32_t`):

> The enumerators are the PascalCase spellings of these names (`Rgba8Srgb`,
> `Rgba8Unorm`, `Rgba16Unorm`, `Rgba16Float`, `R8Unorm`), because 14-CodeStyle.md
> section 14.1.1 requires PascalCase enum values. The tables below and the
> renderer keep the GPU spelling.

| Value | Name | Used for |
|---|---|---|
| 1 | `RGBA8_SRGB` | colour data from 8-bit sources |
| 2 | `RGBA8_UNORM` | non-colour data from 8-bit sources (normal, metallic-roughness, occlusion) |
| 3 | `RGBA16_UNORM` | non-colour data from 16-bit PNG sources |
| 4 | `RGBA16_FLOAT` | reserved for HDR 2D textures (not produced by 1.0 importers) |
| 5 | `R8_UNORM` | font SDF atlases |

`TextureFilter` (`uint8_t`): `Nearest` = 0, `Linear` = 1, `Anisotropic` = 2. `TextureWrap` (`uint8_t`): `Repeat` = 0, `ClampToEdge` = 1, `MirroredRepeat` = 2.

`SamplerSettings`:

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `Filter` | `TextureFilter` | `Anisotropic` | |
| `MaxAnisotropy` | `uint8_t` | 8 | 1–16; used only when `Filter` is `Anisotropic` |
| `WrapU`, `WrapV` | `TextureWrap` | `Repeat` | |

`Texture2D` data (all with getters):

| Field | Type | Meaning |
|---|---|---|
| `Width`, `Height`, `MipCount` | `uint32_t` | pixels; mips in the GPU texture |
| `Format` | `TextureFormat` | default `RGBA8_SRGB` |
| `SamplerSettings` | `SamplerSettings` | |
| `Texture` | NVRHI texture handle | owned by the asset; `GetTexture()` returns a non-owning `nvrhi::ITexture*`. |
| `Mips` | CPU pixel data | **kept for the whole life of the asset**, not released after upload. The asset pipeline re-serialises and re-packages from it (04 §4.9), and a hot reload re-uploads from it, so dropping it would make both impossible. `Texture2D` is the one asset whose CPU and GPU copies both live on. |

#### `EnvironmentMap` (`EnvironmentMap.h`)

| Field | Type | Getter | Meaning |
|---|---|---|---|
| `RadianceSize` (R) | `uint32_t` | **yes**, see below | 512, 1024 or 2048 |
| `PrefilteredSize` (P) | `uint32_t` | **yes**, see below | 128, 256 or 512 |
| `RadianceMipCount` | `uint32_t` | yes | **exactly** `log2(R) + 1` (down to 1×1): 10, 11 or 12 |
| `PrefilteredMipCount` | `uint32_t` | yes | **exactly** `log2(P) − 2` (smallest mip 8×8): 5, 6 or 7. Mip `i` has roughness `i / (PrefilteredMipCount − 1)` ([06-Renderer.md §6.7](06-Renderer.md)). |
| `SH9` | 9 × `vec3` | yes | irradiance spherical harmonics, order in §4.6.2 |
| `RadianceCube` | NVRHI texture handle | `GetRadianceCube() → nvrhi::ITexture*` | `RGBA16_FLOAT` cube, `RadianceMipCount` mips |
| `PrefilteredCube` | NVRHI texture handle | `GetPrefilteredCube() → nvrhi::ITexture*` | `RGBA16_FLOAT` cube, `PrefilteredMipCount` mips |

`GetRadianceSize()` and `GetPrefilteredSize()` exist even though the mip counts above are derivable from them, because the `EENV` codec (§4.6.2) writes both sizes and needs them, and because a caller that wants the sizes should not have to invert `log2(R) + 1`.

#### `Mesh` (`Mesh.h`)

`AABB`: `Min`, `Max` (`vec3`, metres, default zero).

`VertexAttributes` — 36 bytes, the GPU `Attributes` stream ([06-Renderer.md §6.4](06-Renderer.md)):

| Field | Type | Offset | Size | Meaning |
|---|---|---|---|---|
| `Normal` | float3 | 0 | 12 | unit normal, mesh space |
| `Tangent` | float4 | 12 | 16 | xyz = unit tangent; w = bitangent sign, +1 or −1 |
| `UV0` | float2 | 28 | 8 | (0,0) = top-left of the image, as in glTF |

Positions are a separate stream of float3 (12 bytes per vertex). Indices are `uint32`.

`Submesh`:

| Field | Type | Meaning |
|---|---|---|
| `IndexOffset` | `uint32_t` | first index in the mesh index buffer |
| `IndexCount` | `uint32_t` | multiple of 3 |
| `VertexOffset` | `uint32_t` | base vertex, added to every index of this submesh |
| `VertexCount` | `uint32_t` | |
| `LocalBounds` | `AABB` | mesh space, metres |
| `Name` | string | `"<meshName>_<primitiveIndex>"` |

`Mesh` data (all with getters):

| Field | Type | Meaning |
|---|---|---|
| `Submeshes` | `Submesh` array | |
| `DefaultMaterials` | `AssetHandle` array | one per submesh; index `i` belongs to submesh `i` |
| `Bounds` | `AABB` | union of the submesh bounds |
| `Positions` | `vec3` array | CPU copy, **always kept** (editor and runtime): physics mesh shapes and edit-mode `scene.raycast` triangle tests |
| `Indices` | `uint32` array | CPU copy, always kept, same reason |
| `PositionBuffer`, `AttributeBuffer`, `IndexBuffer` | NVRHI buffer handles | getters return non-owning `nvrhi::IBuffer*`; float3, `VertexAttributes` and `uint32` per element |

#### `Material` (`Material.h`)

`ShadingModel` (`uint8_t`): `Lit` = 0, `Unlit` = 1. `AlphaMode` (`uint8_t`): `Opaque` = 0, `Mask` = 1, `Blend` = 2.

`MaterialParameters` — the JSON keys of a `.material` file are these field names (except `Alpha`, whose key is `"AlphaMode"`):

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `Shading` | `ShadingModel` | `Lit` | |
| `BaseColor` | vec4 | (1, 1, 1, 1) | linear RGBA, each [0, 1] |
| `BaseColorMap` | AssetHandle (Texture2D) | 0 | sRGB |
| `Metallic` | float | 0 | [0, 1] |
| `Roughness` | float | 0.5 | [0, 1], perceptual roughness |
| `MetallicRoughnessMap` | AssetHandle (Texture2D) | 0 | linear; G = roughness, B = metallic |
| `NormalMap` | AssetHandle (Texture2D) | 0 | linear, tangent space, +Y up (OpenGL/glTF convention) |
| `NormalScale` | float | 1 | [0, 10] |
| `OcclusionMap` | AssetHandle (Texture2D) | 0 | linear; R = occlusion |
| `OcclusionStrength` | float | 1 | [0, 1] |
| `Emissive` | vec3 | (0, 0, 0) | linear RGB, each [0, 1] |
| `EmissiveStrength` | float | 1 | [0, 1000], multiplier on `Emissive` |
| `EmissiveMap` | AssetHandle (Texture2D) | 0 | sRGB |
| `Alpha` | `AlphaMode` | `Opaque` | |
| `AlphaCutoff` | float | 0.5 | [0, 1]; used only when `Alpha` is `Mask` |
| `DoubleSided` | bool | false | |
| `UVOffset` | vec2 | (0, 0) | each [−10000, 10000] |
| `UVScale` | vec2 | (1, 1) | each [−10000, 10000] with `|value| ≥ 0.0001` |
| `UVRotation` | float | 0 | degrees, [−360, 360], counter-clockwise (KHR_texture_transform) |

`Material` operations:

| Operation | Contract |
|---|---|
| `GetParameters() → const MaterialParameters&` | |
| `SetParameters(const MaterialParameters&)` | clamps every field to its range, logging one Warn per clamped field (tag `Asset`); stores the result; calls `IncrementVersion()` |
| `GetRenderData() → MaterialRenderData*` | renderer-owned GPU state, opaque to this chapter ([06-Renderer.md §6.5](06-Renderer.md)); null until the renderer creates it |
| `SetRenderData(Scope<MaterialRenderData>)` | the material owns it; the renderer rebuilds it when the version changes. `ReplaceContents` resets it to null. |

#### `AudioClip` (`AudioClip.h`; the same contract as [08-Audio.md §8.3.1](08-Audio.md))

`AudioClip::LoadMode` (`uint8_t`): `Decompress` = 0, `Stream` = 1. Public data fields:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `VfsPath` | string | empty | e.g. `"assets://Audio/LineClear.ogg"`; miniaudio opens it through the VFS bridge (08 §8.2) |
| `Mode` | `LoadMode` | `Decompress` | |
| `Duration` | float | 0 | seconds, measured at import |
| `Channels` | `uint32_t` | 0 | 1 or 2 |
| `SampleRate` | `uint32_t` | 0 | Hz of the source file |

It also has `static GetStaticType() → AssetType` (`AudioClip`). The clip holds **no sample data**. miniaudio reads the encoded file through the VFS: in the editor the loose file in `Assets/`, at runtime an uncompressed raw-file entry in the pak (§4.6.3).

#### `Font` (`Font.h`)

`Glyph`:

| Field | Type | Meaning |
|---|---|---|
| `Codepoint` | `uint32_t` | Unicode code point |
| `AtlasUV` | vec4 | u0, v0, u1, v1 in [0, 1] |
| `Size` | vec2 | quad size in pixels at `GlyphPixelSize` |
| `Bearing` | vec2 | offset from the pen position to the quad's top-left, pixels, +Y down |
| `Advance` | float | pen advance, pixels |

`Font` data and operations:

| Member | Type / signature | Meaning |
|---|---|---|
| `GlyphPixelSize` | float, default 48 | pixel height the SDF was rendered at |
| `SdfSpread` | float, default 8 | SDF range in pixels |
| `LineHeight`, `Ascent` | float | pixels at `GlyphPixelSize` |
| `Descent` | float | pixels, negative |
| `Atlas` | NVRHI texture handle | `R8_UNORM`; getter returns `nvrhi::ITexture*` |
| `GetGlyph(uint32_t codepoint) → const Glyph*` | | null when absent; callers then use `?` (U+003F) |
| `GetKerning(uint32_t left, uint32_t right) → float` | | pixels; 0 when the pair has no kerning |

Glyphs are stored in a map keyed by code point; kerning in a map keyed by `(left << 32) | right` (64-bit).

#### `ScriptAsset` (`ScriptAsset.h`)

`ScriptPropertyType` (`uint8_t`, values 0..18 in this order): `Bool`, `Int`, `Float`, `String`, `Vec2`, `Vec3`, `Vec4`, `Color`, `Quat`, `Enum`, `Entity`, `Prefab`, `Scene`, `Material`, `Mesh`, `Texture`, `AudioClip`, `Font`, `EnvironmentMap`.

`ScriptPropertyDesc`:

| Field | Type | Meaning |
|---|---|---|
| `Name` | string | Lua identifier, unique within the script |
| `Type` | `ScriptPropertyType` | default `Float` |
| `Default` | JSON value | encoding per [03 §3.11](03-CoreSystems.md); null for `Entity` and asset types |
| `Min`, `Max` | optional double | `Int`/`Float` only |
| `EnumValues` | string array | `Enum` only, at least 1 value |
| `Tooltip` | string | |

`ScriptError`: `Line` (`uint32_t`, 0 when unknown), `Message` (string).

`ScriptAsset` data (all with getters):

| Field | Type | Meaning |
|---|---|---|
| `Source` | string | the Lua source text |
| `ChunkName` | string | `"@Scripts/Board.lua"` form; used in Lua error messages |
| `Properties` | `ScriptPropertyDesc` array | the property schema (§4.4.8) |
| `Errors` | `ScriptError` array | empty when the script is valid |

`IsValid() → bool` is `Errors` empty.

#### `Prefab` and `SceneAsset` (`Prefab.h`, `SceneAsset.h`)

| Class | Data (with getters) | Meaning |
|---|---|---|
| `Prefab` | `Document` (ordered JSON), `RootEntity` (UUID) | the full `.prefab` document ([05 §5.6](05-ECS-Scene.md)) and its root entity's prefab-local ID |
| `SceneAsset` | `Document` (ordered JSON) | the full `.scene` document ([05 §5.5](05-ECS-Scene.md)); instantiated into a `Scene` on load |

### 4.2.3 `AssetMetadata`

`AssetState` (`uint8_t`):

| Value | Name | Meaning |
|---|---|---|
| 0 | `NotLoaded` | known, not imported/loaded yet |
| 1 | `Importing` | an import job is running (editor only) |
| 2 | `Loaded` | object in the cache |
| 3 | `Failed` | last import/load failed; `GetAsset` returns the error asset |
| 4 | `Missing` | the `.meta` (or TOC entry) exists but the source file is gone |

`AssetMetadata` — one registry entry:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Handle` | AssetHandle | 0 | |
| `Type` | `AssetType` | `None` | |
| `Path` | string | | assets-relative with `/` separators; sub-assets `"<parent>#<key>"`; built-ins `"engine://..."` |
| `Parent` | AssetHandle | 0 | owning asset for sub-assets, else 0 |
| `SubAssetKey` | string | empty | `"Mesh:Helmet"` for sub-assets |
| `ImporterVersion` | `uint32_t` | 0 | |
| `Settings` | ordered JSON | empty | import settings with defaults filled in (editor only; empty at runtime) |
| `SourceHash` | `uint64_t` | 0 | XXH3-64 of the source file at last import (editor only) |
| `State` | `AssetState` | `NotLoaded` | |
| `LastError` | string | empty | set when `State` is `Failed` |

## 4.3 Asset manager interface

**`AssetManagerBase`** (`AssetManagerBase.h`) — abstract. All operations are **main thread only**.

| Operation | Contract |
|---|---|
| `GetAsset(AssetHandle) → Ref<Asset>` | Loads synchronously if not loaded. For a handle the registry knows it never returns null: on any failure it returns the type's error asset (§4.8) and logs one Warn per handle per session. Returns null for handle 0 and for a handle the registry does not know, because without a type there is no error asset that could stand in — callers that know the type they want use `GetAsset<T>`. |
| `GetAsset<T>(AssetHandle) → Ref<T>` | typed form, implemented once in the base. Null for handle 0 **and for a type mismatch**: if the asset's type is not `T::GetStaticType()`, logs Error (tag `Asset`) `"Asset <h> is a <actual>, not a <T>"` once per handle and returns null. A mismatch is a bug rather than a missing asset, and serving another type's error asset would hide it. Every other failure serves `T`'s error asset with one Warn per handle. |
| `IsAssetHandleValid(AssetHandle) → bool` | known to the registry, in any state |
| `IsAssetLoaded(AssetHandle) → bool` | state is `Loaded` |
| `GetAssetType(AssetHandle) → AssetType` | `None` if unknown |
| `GetMetadata(AssetHandle) → const AssetMetadata*` | null if unknown; valid until the next registry change |
| `FindAssetByPath(std::string_view) → AssetHandle` | accepts `"Prefabs/Block.prefab"`, `"Models/Helmet.glb#Mesh:Helmet"` and `"engine://Meshes/Cube"`; case-sensitive; 0 if not found |
| `Preload(std::span<const AssetHandle>) → uint32_t` | loads every listed asset and its dependencies; returns how many failed |
| `GetErrorAsset(AssetType) → Ref<Asset>` | the §4.8 object; always available because built-ins are registered first |

Every concrete asset class has `static GetStaticType() → AssetType`. Two implementations follow.

### 4.3.1 `EditorAssetManager` (in `BasaltEditorLib`)

Implements every `AssetManagerBase` operation, plus the operations below. All are main-thread calls; import work runs on the thread pool.

| Group | Operation | Contract |
|---|---|---|
| Lifetime | `Initialize(const Project&, ThreadPool&, GraphicsDevice&) → Result<void>` | order below |
| | `Shutdown()` | order below |
| Registry | `Refresh() → AssetRefreshResult` | full rescan of `Assets/`; also RPC `asset.refresh` |
| | `OnFilesChanged(const FileChangeBatch&)` | called by `FileWatcher` on the main thread (§4.7) |
| | `GetAllMetadata() → const map<AssetHandle, AssetMetadata>&` | |
| Import | `ImportAsync(AssetHandle) → JobID` | if already importing, returns the running job and does nothing else. `0` for a handle that is unknown or `Missing`; a type no importer covers logs Error and sets `State = Failed` |
| | `PumpImports()` | runs the main-thread steps (4–6) of every job whose worker part has finished (§4.4). The editor layer calls it once per frame (§10.1.1), which is what makes the import asynchronous without any thread touching the registry |
| | `UpdateImports()` | `PumpImports()` plus an `ImportAsync` for every `NotLoaded` asset whose type has a registered importer, so an asset that appears on disk is imported without anyone asking |
| | `Reimport(AssetHandle, const ordered_json* newSettings) → JobID` | bypasses the derived-data cache; null settings = keep current |
| | `ImportExternalFile(path absoluteSource, string_view destinationFolder, const ordered_json* settings) → JobID` | copies the file into `Assets/<destinationFolder>/`, creates its `.meta`, imports |
| Authoring | `CreateAsset(AssetType, string_view assetsRelativePath, const ordered_json& data) → Result<AssetHandle>` | writes the file and its `.meta` atomically. `Material`, `Scene` and `Prefab`; a `Folder` writes no file, so its caller makes the directory |
| | `SetAssetData(AssetHandle, const ordered_json& data) → Result<void>` | `Material`, `Prefab`, `Scene` only; rewrites the file, then waits for that asset's import to finish so the `Ref` a caller holds already has the new bytes |
| | `WriteScriptSource(AssetHandle, string_view source) → Result<void>` | rewrites a `.lua` file |
| | `MoveAsset(AssetHandle, string_view newAssetsRelativePath) → Result<void>` | moves file and `.meta`; handle unchanged |
| | `DeleteAsset(AssetHandle, bool force) → Result<void>` | moves file and `.meta` to the OS trash; without `force`, fails with `ValidationFailed "Asset is referenced by <N> assets"` when it has dependents |
| Dependencies | `GetDependencies(AssetHandle)`, `GetDependents(AssetHandle) → const AssetHandle array&` | direct only; callers walk transitively |
| Cache | `UnloadAsset(AssetHandle)` | drops the manager's `Ref`; other holders keep theirs |
| Hot reload | `AddReloadListener(callback(AssetHandle)) → CallbackID`, `RemoveReloadListener(CallbackID)` | callbacks run on the main thread after `ReplaceContents` (§4.7) |
| Importers | `RegisterImporter(Scope<Importer>)` | called once per importer during `Initialize` |

**NOTE (implementation, M10.5):** two rows above name methods the manager does not have, because the operations
they describe turned out to be about paths rather than about handles.

`MoveAsset` and `DeleteAsset` are implemented as `MoveSource(path, path)` and `TrashSource(path)`: the content
browser moves and deletes *folders*, which an `AssetHandle` cannot name, and a folder's assets keep their handles
either way (§4.1). Moving or trashing a folder rescans -- what moved with it are assets whose paths changed.
A move also re-paths the registry entries of everything that moved, by handle, because `RegisterMetadata` keeps a
**loaded** asset's metadata whole (§4.3.3) and so cannot follow a path on its own.

`ImportExternalFile` answers `Result<{ Handle, Path, Job }>` rather than a bare job id: `asset.import` returns the
job, and the caller needs the handle and the path to name the asset afterwards. It also takes the target file name
and an `overwrite` flag, which §11.4.7's `Name` and `Overwrite` ask for, and it keeps the copied file when the
import fails so `asset.reimport` can fix it.

The dependent check `DeleteAsset` describes is made by the `asset.delete` command rather than by the manager, which
moves what it is told to move.

`AssetRefreshResult`: `Added`, `Removed` (now `Missing`), `Changed` (source hash differs from `SourceHash`) — each an `AssetHandle` array — and `Warnings` (string array: handle collisions, corrupt `.meta` files).

**Initialize order:**
1. Register the built-in assets (§4.9). They are always `Loaded`.
2. Register the importers (§4.4).
3. `Refresh()`:
   1. Walk `Assets/` recursively in sorted path order.
   2. For each supported file: read its `.meta` or create one. Register the metadata, and register its sub-assets from `SubAssets`.
   3. Resolve handle collisions (§4.8).
   4. Mark entries whose source file is gone as `Missing`.
4. Compute the dependency graph lazily: an entry is filled when the asset is first imported. For `Scene`, `Prefab` and `Material` files, the dependencies are also scanned at `Refresh` by parsing the JSON for asset-handle fields (§4.4.9), so the exporter and `asset.info` work without loading everything.
5. Validate every `Script` asset immediately (import on the pool), so script errors surface at project open.

**Shutdown:** cancel running import jobs and wait for them, clear the cache (drop all `Ref`s), clear the registry.

An asset type with **no importer registered** is not importable: `UpdateImports` skips it silently, because in a build where only some importers exist that is the normal state rather than an error. Asking for such an asset through `ImportAsync` is a request that cannot be honoured, and that logs Error.

### 4.3.2 `RuntimeAssetManager` (in `Basalt`)

Implements only the `AssetManagerBase` operations, plus:

| Operation | Contract |
|---|---|
| `Initialize(std::span<const path> pakPaths) → Result<void>` | opens and mounts the paks in order. A handle present in several paks resolves to the **last** one mounted. |
| `Shutdown()` | clears the cache, closes the paks |

`GetAsset` reads the entry from the pak (§4.6.3), calls `AssetSerializer::Deserialize`, uploads GPU data, caches the `Ref` and returns it. It has no importers, no `.meta` files, no file watching and no derived-data cache.

The device the deserializer uploads through arrives in the constructor (`RuntimeAssetManager(GraphicsDevice*)`, null under `--null-gpu`), because it outlives every `Initialize`. `Initialize` registers the metadata of every asset entry through the base's protected `RegisterMetadata`, which is why `FindAssetByPath`, `IsAssetHandleValid` and `GetAssetType` answer for the whole game before anything is read. It also registers the built-ins when nobody has (§4.9), so the error assets of §4.8 are always there.

### 4.3.3 `AssetSerializer`

Two static operations:

| Operation | Used by | Contract |
|---|---|---|
| `Serialize(const Asset&) → Result<byte vector>` | importers | encodes the runtime blob (§4.6.2) |
| `Deserialize(AssetType, AssetHandle, span<const uint8_t> blob, GraphicsDevice* device) → Result<Ref<Asset>>` | both managers | decodes a blob into a new asset object, uploading GPU data |

`Deserialize` validates the 16-byte header (magic, version, type) and every length field against the remaining bytes. It returns `ErrorCode::CorruptAsset` with the message `"<type> blob for <handle>: <what> (offset <n>)"` on any mismatch. GPU uploads go through a `GraphicsDevice` upload command list on the main thread. With `--null-gpu`, `device` is null: GPU handles stay null, and CPU fields are still filled, so logic tests work.

**Loading policy for 1.0:** synchronous loads on the main thread. Before a scene starts, `Scene::PreloadDependencies()` loads every asset the scene references, so nothing hitches during play. Import, the expensive part, runs on the worker pool in the editor. Until it finishes, `GetAsset` on an `Importing` asset returns the type's **placeholder**, which is the same object as the error asset (§4.8). The placeholder is not cached under the real handle. When the import completes, the real object is created, and later `GetAsset` calls return it. Users of the placeholder (material binding sets, mesh components) check `IsAssetLoaded` once per frame in the editor and re-fetch. Async streaming at runtime is future work.

## 4.4 Importers (editor only)

All in `Editor/AssetPipeline/`.

`ImportContext` — the input to one import:

| Field | Type | Meaning |
|---|---|---|
| `Handle` | AssetHandle | |
| `Type` | `AssetType` | |
| `SourcePath` | path | absolute |
| `AssetsRelativePath` | string | |
| `Settings` | ordered JSON | validated, defaults filled |
| `ExistingSubAssets` | map string → AssetHandle | from the `.meta`; reuse these handles for matching keys |
| `CancelRequested` | pointer to atomic bool | poll between expensive steps; on true, return `ErrorCode::Cancelled` |

`ImportedSubAsset`: `Key` (string, `"<Type>:<Name>"`, §4.4.4), `Type` (`AssetType`), `Handle` (existing handle from `ExistingSubAssets` or a new UUID), `Blob` (runtime blob bytes, §4.6.2), `Dependencies` (AssetHandle array).

`ImportResult` — the output:

| Field | Type | Meaning |
|---|---|---|
| `Blob` | bytes | runtime blob of the main asset (a `Model` writes its manifest blob, §4.6.2) |
| `SubAssets` | `ImportedSubAsset` array | |
| `Dependencies` | AssetHandle array | |
| `Warnings` | string array | each logged at Warn, tag `Asset`, prefixed with the asset path |
| `GpuStage` | optional callable `(GraphicsDevice&) → Result<bytes>` | set only by importers that need the GPU (`EnvironmentMap`). Runs on the main thread after the CPU part, and returns the final blob. |

**`Importer`** — abstract; one instance per asset type:

| Operation | Contract |
|---|---|
| `GetAssetType() → AssetType` | |
| `GetExtensions() → span<const string_view>` | lowercase, with the dot |
| `GetVersion() → uint32_t` | bump whenever the output changes (part of the derived-data key, §4.5) |
| `GetDefaultSettings() → ordered JSON` | the §4.4.1 defaults |
| `ValidateSettings(const ordered_json&) → Result<void>` | rules below |
| `UsesDerivedDataCache() → bool` | false for the cheap JSON/text types |
| `Import(const ImportContext&) → Result<ImportResult>` | runs on a worker thread |

**Import job sequence** (`EditorAssetManager::ImportAsync`):
1. (main) Set the state to `Importing`, build the `ImportContext`, compute the derived-data key (§4.5).
2. (main) If `UsesDerivedDataCache()` and the cache has the key: read the blob(s) and go to step 5.
3. (worker) `Importer::Import(context)`.
4. (main) If `GpuStage` is set, run it: blocking, typically < 1 s for a 2K HDRI on a discrete GPU. Store the blob(s) in the cache.
5. (main) `AssetSerializer::Deserialize`, then either cache the new object or `ReplaceContents` the existing one (§4.7). Update `SubAssets` in the `.meta` if keys changed (atomic write), set `SourceHash` and `State = Loaded`, record dependencies, emit `AssetImported` (or `AssetFailed`) on the event bus used by RPC `events.poll`.
6. On failure at any step: `State = Failed`, `LastError` = the message. Log Error tag `Asset`: `"Import failed for '<path>': <message>"`. The previous object, if any, stays in use.
7. **Exception — the asset moved while the job was in flight.** Step 3 read the path the asset had when the job started, and §4.1 lets a move change the registry's path underneath it, so the failure is about a path the asset never had. When the job's source path is no longer the registry's path for that handle, the failure is not reported and the state is not `Failed`: log Warn tag `Asset`: `"Asset '<old>' moved while it was importing; importing '<new>' instead"`, put the entry back to `NotLoaded` if the pump is the only thing holding it in `Importing`, and let the next `UpdateImports` import it from its current path. The job records the path it reads for exactly this comparison.

Importers are pure functions of `(source bytes, settings, existing sub-asset handles)`. They never touch the registry, the ECS or the GPU (except in `GpuStage`).

Settings validation: unknown keys are ignored with a Warn. Values outside a range are clamped with a Warn. Wrong JSON types are an Error, and the default is used.

**Where the importers live:** every importer and its third-party libraries (cgltf, mikktspace, tinyexr, meshoptimizer) are in `BasaltEditorLib` ([02-RepoAndBuild.md §2.3](02-RepoAndBuild.md)). `Basalt` contains no importer code. stb_image and stb_truetype are linked into `Basalt` for other uses, but only the editor's importers call the image/font *decoding* paths described here.

**API verified against** the pinned sources (headers read on GitHub, 2026-12-12):
- cgltf `v1.15` (`cgltf.h`; commit `360db1a95480fe102ae9c69b27c5d101167ff5ba`, which the tag object `bbeb5b0b…` peels to): `cgltf_parse_file`, `cgltf_load_buffers`, `cgltf_validate`, `cgltf_free`, `cgltf_accessor_unpack_floats`, `cgltf_accessor_unpack_indices`, `cgltf_load_buffer_base64`, `cgltf_decode_uri`, `cgltf_buffer_view_data`, `cgltf_texture_view::has_transform`/`transform`, `cgltf_material::unlit`/`has_emissive_strength`/`emissive_strength`.
- stb `21866938dc8288aec83f31bb02e655a0d3847cd7`: `stb_image.h` (`stbi_info_from_memory`, `stbi_is_16_bit_from_memory`, `stbi_load_from_memory`, `stbi_load_16_from_memory`, `stbi_loadf_from_memory`, `stbi_failure_reason`), `stb_truetype.h` (`stbtt_GetFontOffsetForIndex`, `stbtt_InitFont`, `stbtt_ScaleForPixelHeight`, `stbtt_GetFontVMetrics`, `stbtt_FindGlyphIndex`, `stbtt_GetCodepointSDF`, `stbtt_FreeSDF`, `stbtt_GetCodepointHMetrics`, `stbtt_GetCodepointKernAdvance`).
- tinyexr `v1.0.13` (`4946b5d9…`): `LoadEXRFromMemory(float**, int*, int*, const unsigned char*, size_t, const char**)`, `FreeEXRErrorMessage`.
- MikkTSpace `3e895b49…`: `genTangSpaceDefault`, `SMikkTSpaceInterface` callbacks as listed in §4.4.4.
- meshoptimizer `v1.3` (`9e1f07b1…`, `MESHOPTIMIZER_VERSION 1030`): `meshopt_optimizeVertexCache`, `meshopt_optimizeVertexFetchRemap`, `meshopt_remapIndexBuffer`, `meshopt_remapVertexBuffer`.
- zstd `v1.6.0` (`lib/zstd.h`; commit `916e8e70b33317d469a41ee837e47317807815c8`, which the tag object `f51e6be6…` peels to): `ZSTD_compress`, `ZSTD_compressBound`, `ZSTD_decompress`, `ZSTD_isError`, `ZSTD_getErrorName`.
- Not verified here: miniaudio (`ma_decoder_init_vfs`, `ma_decoder_get_length_in_pcm_frames`) is owned and verified by [08-Audio.md](08-Audio.md); xxHash (`XXH3_64bits`) by 03.

### 4.4.1 Settings per importer (with `.meta` examples)

| Importer | Setting | Type | Default | Valid range / values |
|---|---|---|---|---|
| Texture | `Usage` | enum | `Auto` | `Auto`, `Color`, `Data`, `NormalMap` |
| | `GenerateMips` | bool | `true` | |
| | `Filter` | enum | `Anisotropic` | `Nearest`, `Linear`, `Anisotropic` |
| | `MaxAnisotropy` | int | `8` | 1–16 |
| | `WrapU`, `WrapV` | enum | `Repeat` | `Repeat`, `ClampToEdge`, `MirroredRepeat` |
| | `MaxSize` | int | `4096` | power of two, 32–8192 |
| EnvironmentMap | `RadianceSize` | int | `1024` | 512, 1024, 2048 |
| | `PrefilteredSize` | int | `256` | 128, 256, 512 |
| | `FireflyClamp` | float | `64.0` | 1–65504 (max luminance of source texels before processing) |
| Model | `Scale` | float | `1.0` | 0.0001–10000 (uniform, baked into vertices and node translations) |
| | `RecalculateNormals` | enum | `None` | `None` (use file normals; flat if missing), `Flat`, `Smooth` |
| | `GenerateTangents` | enum | `IfMissing` | `IfMissing`, `Always` |
| | `ImportMaterials` | bool | `true` | false → every submesh uses built-in `DefaultLit` |
| | `OptimizeMeshes` | bool | `true` | meshoptimizer vertex-cache + vertex-fetch optimisation |
| AudioClip | `LoadMode` | enum | `Auto` | `Auto` (Stream if duration ≥ 10 s, else Decompress), `Decompress`, `Stream` |
| Font | `GlyphPixelSize` | int | `48` | 16–128 |
| | `SdfSpread` | int | `8` | 2–32 pixels |
| | `Charset` | enum | `Latin1` | `Ascii` (U+0020–U+007E), `Latin1` (Ascii + U+00A0–U+00FF) |
| | `AtlasMaxSize` | int | `2048` | 512, 1024, 2048, 4096 |
| Script, Material, Prefab, Scene | (none) | | | `Settings` is `{}` |

```json
// Assets/Textures/Bricks_normal.png.meta
{ "Format": "AssetMeta", "Version": 1, "Handle": "3c5e7a9b1d2f4061", "Type": "Texture2D", "ImporterVersion": 1,
  "Settings": { "Usage": "Auto", "GenerateMips": true, "Filter": "Anisotropic", "MaxAnisotropy": 8,
                "WrapU": "Repeat", "WrapV": "Repeat", "MaxSize": 4096 } }

// Assets/HDRIs/studio_small_09_2k.hdr.meta
{ "Format": "AssetMeta", "Version": 1, "Handle": "7d1e2f3a4b5c6d70", "Type": "EnvironmentMap", "ImporterVersion": 1,
  "Settings": { "RadianceSize": 1024, "PrefilteredSize": 256, "FireflyClamp": 64.0 } }

// Assets/Audio/LineClear.wav.meta
{ "Format": "AssetMeta", "Version": 1, "Handle": "0a1b2c3d4e5f6071", "Type": "AudioClip", "ImporterVersion": 1,
  "Settings": { "LoadMode": "Auto" } }

// Assets/Fonts/PressStart.ttf.meta
{ "Format": "AssetMeta", "Version": 1, "Handle": "1f2e3d4c5b6a7980", "Type": "Font", "ImporterVersion": 1,
  "Settings": { "GlyphPixelSize": 48, "SdfSpread": 8, "Charset": "Latin1", "AtlasMaxSize": 2048 } }

// Assets/Scripts/Board.lua.meta
{ "Format": "AssetMeta", "Version": 1, "Handle": "abcdef0123456789", "Type": "Script", "ImporterVersion": 1, "Settings": {} }
```

### 4.4.2 Texture importer (`TextureImporter`, version 1)

1. Read the file bytes. `stbi_info_from_memory` → width, height, channel count, `stbi_is_16_bit_from_memory`. Fail with `UnsupportedFormat` if stb can't parse it (message from `stbi_failure_reason()`).
2. **Resolve `Usage = Auto`:** take the file stem lowercased. If it ends with one of `_n`, `_nrm`, `_normal`, `_normalgl` → `NormalMap`. If it ends with one of `_rough`, `_roughness`, `_metal`, `_metallic`, `_mr`, `_orm`, `_arm`, `_ao`, `_occlusion`, `_mask`, `_height`, `_disp`, `_displacement`, `_spec`, `_gloss` → `Data`. Otherwise `Color`.
3. **Decode:**
   - 8-bit sources: `stbi_load_from_memory(..., 4)` → RGBA8. 1-channel images replicate into RGB with A = 255; 2-channel images give grey + alpha.
   - 16-bit sources with Usage `Data` or `NormalMap`: `stbi_load_16_from_memory(..., 4)` → RGBA16, format `RGBA16_UNORM`.
   - 16-bit sources with Usage `Color`: 8-bit decode.
   - Rows are stored top-to-bottom as stb returns them, so UV (0,0) = top-left. **No vertical flip.**
4. **Format:** `Color` → `RGBA8_SRGB`; `Data`/`NormalMap` → `RGBA8_UNORM` (or `RGBA16_UNORM` from step 3).
5. **MaxSize:** while `max(width, height) > MaxSize`, halve both dimensions (minimum 1) with the box filter from step 6.
6. **Mips** (if `GenerateMips`): the full chain down to 1×1. Each level: `w' = max(1, w/2)`, `h' = max(1, h/2)` (integer division). Destination texel `(x, y)` averages the source texels `(2x..2x+1, 2y..2y+1)`, clamped to the source extent (so odd sizes average fewer texels).
   - `Color`: average in **linear** space (sRGB → linear with the exact piecewise function, average, linear → sRGB, round to nearest). Alpha is averaged linearly.
   - `Data`: average the raw values.
   - `NormalMap`: decode each texel to `n = rgb * 2 - 1`, average, **renormalise**, re-encode `rgb = n * 0.5 + 0.5`; alpha averaged.
7. Sampler settings come from the import settings.
8. Blob: §4.6.2 `ETEX`.

The decoded chain travels in the blob, so a texture asset owns its mip levels until the renderer's upload context
([06-Renderer.md §6.2.11](06-Renderer.md)) copies them to the GPU. `Texture2D` therefore carries the levels next to its
`nvrhi::ITexture`, which is also what lets the cooker serialise a texture that was never uploaded.

### 4.4.3 Environment-map importer (`EnvironmentMapImporter`, version 1)

- CPU part:
  - `.hdr`: `stbi_loadf_from_memory(..., 3)` → float RGB.
  - `.exr`: tinyexr `LoadEXRFromMemory` → float RGBA, alpha dropped. A failure fails the import with tinyexr's error text (released with `FreeEXRErrorMessage`).
  - The image must be equirectangular with width = 2 × height (±1 pixel). Otherwise the import fails: `"Environment map must be equirectangular (2:1), got <w>x<h>"`.
  - NaN and Inf values are replaced with 0 and logged as one Warn with the count. Texels whose luminance `dot(rgb, (0.2126, 0.7152, 0.0722))` exceeds `FireflyClamp` are scaled down to exactly that luminance.
- `GpuStage`: uploads the float image as `RGBA32_FLOAT` and runs the processing steps of [06-Renderer.md §6.7](06-Renderer.md) at `RadianceSize`/`PrefilteredSize`. It reads back the radiance cube (all mips), the prefiltered cube (all mips) and the SH9 buffer, and produces the `EENV` blob (§4.6.2).

**Where the GPU stage's code lives.** The steps themselves are `Renderer/IblGenerator.h` (§6.7.2 steps 2 to 5) plus `Renderer/CubeReadback.h` (step 6) plus the `EENV` codec (§4.6.2), and the sequence that joins them is `Basalt/Asset/EnvironmentMapBlob.h`, which takes the decoded image and the two sizes and returns the blob. It is an engine function rather than code inside the importer for the reason §6.7.2 gives for the generator: `BasaltEditorTests` has no Vulkan device (§13.2.3), so a stage that lived in the editor could not be tested at all, and here the GPU tests of §13.3.2 drive image, cubes, harmonics, blob and decode in one case.

The importer's `GpuStage` is therefore one call to it, plus a `ShaderLibrary`. That is the piece the editor does not have yet: §1.6.1 of [01-Architecture.md](01-Architecture.md) steps 9 and 12 mount `engine://` and run `Renderer::Initialize`, neither is editor-only, and the shader library resolves `engine://Shaders/<file>_<entry>.spirv` through that mount. Until they exist the importer is not registered (§4.3.1 step 2), and an asset with no importer is skipped rather than silently failing.

### 4.4.4 glTF importer (`GltfImporter`, version 2)

**Parsing:**
1. Parse with `cgltf_parse_file`, then `cgltf_load_buffers`, then `cgltf_validate`. Any result other than `cgltf_result_success` fails the import with `"glTF parse error: <cgltf_result name>"`. The parsed data is released with `cgltf_free` on every exit path.
2. If `extensionsRequired` contains anything except `KHR_materials_emissive_strength`, `KHR_texture_transform` and `KHR_materials_unlit`, the import fails: `"Required glTF extension not supported: <name>"`. Unsupported names in `extensionsUsed` give one Warn listing them.
3. Ignored, with one Warn per category when present: cameras, `KHR_lights_punctual`, skins, animations, morph targets, `COLOR_n`, `JOINTS_n`, `WEIGHTS_n`, `TEXCOORD_1` and higher.

**Scene selection:** `data->scene` if set, else `data->scenes[0]`. If the file has no scenes, every root node (a node that is no other node's child) is used, in index order.

**Meshes:** one `Mesh` sub-asset per glTF mesh that is referenced by at least one node of the selected scene. Each primitive becomes one `Submesh`:

| Attribute | Accepted accessor | Conversion | If missing |
|---|---|---|---|
| `POSITION` | VEC3 float | `cgltf_accessor_unpack_floats` (also handles sparse) × `Scale` | primitive skipped, Warn `"Primitive <m>/<p> has no POSITION"` |
| `NORMAL` | VEC3 float | unpacked, normalised | flat normals: the primitive is de-indexed (3 unique vertices per triangle) and each triangle gets its face normal (as the glTF spec requires) |
| `TANGENT` | VEC4 float | unpacked; `w` forced to ±1 by sign | generated with mikktspace (`genTangSpaceDefault` with an `SMikkTSpaceInterface` implementing `m_getNumFaces`, `m_getNumVerticesOfFace` (always 3), `m_getPosition`, `m_getNormal`, `m_getTexCoord`, `m_setTSpaceBasic`) if the material has a normal map or `GenerateTangents = Always`; else `(1,0,0,1)` |
| `TEXCOORD_0` | VEC2 float, or normalised unsigned byte/short | `cgltf_accessor_unpack_floats` (normalisation applied by cgltf) | `(0,0)`; Warn if the primitive's material uses any texture |
| indices | scalar unsigned byte/short/int | `cgltf_accessor_unpack_indices`, widened to `uint32` | generated `0..vertexCount-1` |

- **Primitive modes:** `TRIANGLES` used as is. `TRIANGLE_STRIP` and `TRIANGLE_FAN` are converted to lists (strip: alternate winding for odd triangles; fan: `(0, i, i+1)`). `POINTS`, `LINES`, `LINE_LOOP` and `LINE_STRIP` are skipped with a Warn.
- `RecalculateNormals = Flat`: de-index and use face normals. `Smooth`: area-weighted average of face normals over vertices that share an index.
- **mikktspace** requires UVs. With no `TEXCOORD_0`, tangents are built from the normal with the Frisvad (2012) orthonormal basis, and a Warn is logged. mikktspace walks triangles, so the indexed primitive is read through its index buffer and the results are gathered per vertex.
- **Generated tangents reproduce the file's own.** mikktspace's `m_setTSpaceBasic` sign is the negative of the `w` a glTF file ships, because a glTF exporter builds its UVs with the image's top-left origin. The importer stores `-sign`, so a primitive imported with `GenerateTangents = Always` gets the tangents it already carries. [KhronosGroup/glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) `NormalTangentMirrorTest` is the reference: `Asset: gltf generates missing tangents` compares all 2770 of them.
- `OptimizeMeshes`, per primitive (the vertices live in two streams, so the remap form is used):
  1. reorder the indices for the post-transform vertex cache (`meshopt_optimizeVertexCache`);
  2. compute a vertex-fetch remap table and the unique vertex count (`meshopt_optimizeVertexFetchRemap`);
  3. apply the remap to the indices (`meshopt_remapIndexBuffer`) and to **both** vertex streams, positions and `VertexAttributes` (`meshopt_remapVertexBuffer`);
  4. shrink both streams to the unique vertex count.
- **Concatenation:** primitives are appended in glTF order. A submesh's `VertexOffset` is the running vertex count; its indices stay relative to its own vertices; `IndexOffset` is the running index count.
- Bounds: per-submesh AABB from the final positions; mesh AABB = union.
- Names: `Submesh.Name = "<meshName>_<primitiveIndex>"`.

**Materials:** one `Material` sub-asset per glTF material referenced by an imported primitive (when `ImportMaterials`). A primitive with no material uses the built-in `DefaultLit` (§4.9), not a sub-asset.

| glTF | `MaterialParameters` |
|---|---|
| `pbrMetallicRoughness.baseColorFactor` (default `[1,1,1,1]`) | `BaseColor` (already linear) |
| `baseColorTexture` | `BaseColorMap` → texture with usage `Color` |
| `metallicFactor` (default **1**), `roughnessFactor` (default **1**) | `Metallic`, `Roughness` (glTF defaults apply to imported materials; new `.mat` files use 0 and 0.5) |
| `metallicRoughnessTexture` | `MetallicRoughnessMap` → usage `Data` |
| `normalTexture`, `.scale` (default 1) | `NormalMap` → usage `NormalMap`; `NormalScale` |
| `occlusionTexture`, `.strength` (default 1) | `OcclusionMap` → usage `Data`; `OcclusionStrength` |
| `emissiveFactor` (default `[0,0,0]`), `emissiveTexture` | `Emissive`; `EmissiveMap` → usage `Color` |
| `KHR_materials_emissive_strength` (`material->has_emissive_strength`, `material->emissive_strength.emissive_strength`) | `EmissiveStrength` (default 1) |
| `alphaMode` `OPAQUE`/`MASK`/`BLEND`, `alphaCutoff` (default 0.5) | `AlphaMode` `Opaque`/`Mask`/`Blend`, `AlphaCutoff` |
| `doubleSided` | `DoubleSided` |
| `KHR_materials_unlit` present (`material->unlit`) | `Shading = Unlit` |
| `KHR_texture_transform` on `baseColorTexture` (`texture_view.has_transform`; `transform.offset`, `transform.scale`, `transform.rotation` in radians) | `UVOffset`, `UVScale`, `UVRotation` (converted to degrees) |

- Transforms on other textures are ignored with a Warn if they differ from the base colour's.
- `texCoord != 0` on any texture gives a Warn, and UV0 is used.
- Material factors outside our ranges are clamped with a Warn.

**Textures:** one `Texture2D` sub-asset per distinct `(image index, usage colour space, sampler index)` triple used by imported materials.
- Image bytes come from a `bufferView` (GLB/embedded; `cgltf_buffer_view_data`), a base64 `data:` URI (`cgltf_load_buffer_base64`), or a URI relative to the glTF file (percent-decoded with `cgltf_decode_uri`).
- PNG and JPEG are accepted. Anything else (KTX2, WebP) gives a Warn, and the material slot is left at `0` (the slot default).
- Usage colour space: `Color` for base colour and emissive; `Data` for metallic-roughness and occlusion; `NormalMap` for normal.
- **Sampler mapping:**
  - `magFilter` `NEAREST` (9728) → `Filter = Nearest`; otherwise `Anisotropic`;
  - `minFilter` without a `*_MIPMAP_*` value → `GenerateMips = false`;
  - `wrapS`/`wrapT`: `33071` → `ClampToEdge`, `33648` → `MirroredRepeat`, `10497` (default) → `Repeat`.
  - A key the file omits is read as the default of glTF 2.0 section 4.9, not as the zero cgltf leaves behind: a `magFilter` of
    `LINEAR`, a `minFilter` of `NEAREST_MIPMAP_LINEAR` and `REPEAT` on both wraps. A texture view with **no `sampler`** at all, or one
    whose index is out of range, takes those same three defaults. The chain is therefore built wherever the default min filter asks
    for one.
    NOTE: cgltf stores an omitted `minFilter` as `cgltf_filter_type_undefined`, which the specification does not define, and reading
    that zero as "not one of the `*_MIPMAP_*` values" built a one-level image for every file whose sampler says nothing: five of the
    seven Khronos sample models lost every chain and a sixth lost three of its five images. No golden shows it, because a missing
    chain only reads as aliasing once a surface is minified hard -- and the dark views of an imported helmet are the dark sides of a
    metal helmet, not a black one. What breaks is the contract, so the importer's version is 2 and the cached imports are rebuilt
    (section 4.3.1).
- Other texture settings use the Texture importer defaults (`MaxSize` 4096).

**Prefab:** one `Prefab` sub-asset.
- The root entity is named after the file stem, with an identity transform.
- Each root node of the selected scene becomes a child of it, recursively.
- **Node transform:** TRS properties are copied (translation × `Scale`). A `matrix` is decomposed with `glm::decompose` into translation (× `Scale`), rotation and scale. If the decomposed skew exceeds `1e-4`, the skew is dropped and a Warn is logged.
- A node with a mesh gets `MeshComponent { Mesh = <mesh sub-asset>, Materials = [] }`, so the mesh's default materials apply.
- Several nodes referencing the same mesh share the one `Mesh` sub-asset.
- Entity UUIDs in the prefab are derived **deterministically**: `xxHash3-64(parentHandle bytes ‖ "node" ‖ nodeIndex as u32)`, re-rolled into the non-reserved range. Re-imports therefore give the same entity IDs, and prefab-instance overrides survive.

**Sub-asset naming and keys:**
- Key = `"<Type>:<Name>"`, where `Type` is `Mesh`, `Material`, `Texture` or `Prefab`.
- Names: the glTF `name`, or `Mesh_<i>`, `Material_<i>`, `Image_<i>` (or the image URI's file stem) when empty. The prefab's name is the file stem.
- `/`, `#` and `:` in names are replaced with `_`.
- Texture keys get the suffix `:Linear` when the usage is `Data`/`NormalMap` and the same image is also used as `Color`, and `:S<samplerIndex>` when the same image and colour space are used with two different samplers.
- **Collisions:** when two items of the same type produce the same key, the n-th repeat (n ≥ 1, counted in glTF array order) gets the suffix `_<n>`: `Mesh:Cube`, `Mesh:Cube_1`, `Mesh:Cube_2`.
- **Handles:** a key present in `ExistingSubAssets` reuses its handle; a new key gets a fresh UUID. Keys from the old `.meta` that are no longer produced are dropped. Their handles become unknown, any reference to them resolves to the error asset, and a Warn lists every dependent asset.

### 4.4.5 Material, Prefab and Scene importers

These are JSON files authored by the editor, agents or humans.
- The importer parses the JSON. A parse error fails the import with the message `Json::Parse` gives every caller: `"<assets-relative path>:<line>:<column>: <what>"`.
- It checks `Format`, applies migrations ([03-CoreSystems.md §3.11](03-CoreSystems.md)), and validates against the reflection schema (Material: `MaterialParameters`; Prefab/Scene: 05 §5.5).
- The blob is the compact JSON. `UsesDerivedDataCache() == false`.
- Dependencies come from asset-handle fields (§4.4.9).

### 4.4.6 Audio importer (`AudioClipImporter`, version 1)

- Opens the file with `ma_decoder_init_vfs` through the engine VFS bridge (08 §8.2), with the format detected from the content. Supported: WAV (PCM 8/16/24/32-bit and float), FLAC, MP3, Ogg Vorbis (`stb_vorbis`). NOTE (M13.1): the bridge belongs to the audio engine, so until then `Basalt::ProbeAudioFile` ([08-Audio.md §8.3.1](08-Audio.md)) opens the file with `ma_decoder_init_file` and runs the same three checks; the messages below are identical either way.
- Reads channels, sample rate and length (`ma_decoder_get_length_in_pcm_frames`). Duration = frames / sample rate.
- Fails with `"Cannot decode audio file '<path>': <ma_result description>"` if:
  - initialisation fails;
  - decoding the first 1024 frames fails;
  - the channel count is not 1 or 2: `"Audio file '<path>' has <n> channels; only mono and stereo are supported"`.
- Resolves `LoadMode = Auto` (Stream if duration ≥ 10 s, else Decompress).
- Blob: `EAUD`, metadata only. The sample data stays in the source file.
- `UsesDerivedDataCache() == false` (the import is cheap).

### 4.4.7 Font importer (`FontImporter`, version 1)

1. Initialise stb_truetype on font index 0 of the file (`stbtt_GetFontOffsetForIndex`, then `stbtt_InitFont`). A failure of either fails with `"Unsupported or corrupt font file"`.
2. `scale = stbtt_ScaleForPixelHeight(GlyphPixelSize)`. Line metrics from `stbtt_GetFontVMetrics` × scale: `Ascent`, `Descent`, `LineHeight = ascent - descent + lineGap`.
3. For each codepoint in the charset: `stbtt_FindGlyphIndex` decides whether the font maps it at all, and `stbtt_GetCodepointSDF(font, scale, cp, padding = SdfSpread, onedge_value = 128, pixel_dist_scale = 128.0f / SdfSpread, ...)` gives the SDF bitmap, size and offset. Advance and bearing come from `stbtt_GetCodepointHMetrics` × scale. Codepoints the font lacks are skipped; a codepoint it maps to an empty outline (a space) keeps its advance and gets no atlas rectangle. U+003F `?` must exist, else the import fails. Freeing a bitmap uses `stbtt_FreeSDF`.
4. **Shelf packing:** sort glyphs by height, descending. Place them left to right in rows with a 1-pixel gap, starting with a 256×256 atlas. When full, double the smaller dimension (alternately), up to `AtlasMaxSize`; each candidate size is packed from scratch, so a glyph's UV always belongs to the atlas it ends up in. If they still don't fit, the import fails: `"Font atlas exceeds <AtlasMaxSize>; lower GlyphPixelSize"`. The atlas is stored whole — `AtlasWidth * AtlasHeight` bytes, empty rows included — and its background is `0`, below the on-edge value, so a texel between two glyphs can never sample as ink.
5. Kerning: for every pair of included codepoints, `stbtt_GetCodepointKernAdvance` × scale. Non-zero values are stored.
6. Blob: `EFNT`.

### 4.4.8 Script importer (`ScriptImporter`, version 1)

1. Read the UTF-8 source. Strip a UTF-8 BOM if present. Chunk name = `"@" + assetsRelativePath`.
2. Create a scratch `lua_State` with the scripting sandbox ([09-Scripting.md §9.3](09-Scripting.md)) and a 1-second watchdog, with the value types (`Vec2`, `Vec3`, `Vec4`, `Color`, `Quat`) bound, so `Default = Vec3(0,1,0)` works.
3. `luaL_loadbufferx(source, chunkName, "t")`. A syntax error adds a `ScriptError { Line, Message }` parsed from the Lua message `"<chunk>:<line>: <msg>"`.
4. Run the chunk with `lua_pcall`. It must return a table, else the error is `"Script must return its class table"`.
5. If the table has `Properties`, it must be a table of `name → descriptor table`. For each entry, sorted by name:
   - `Type` is required and must be one of the `ScriptPropertyType` names;
   - `Default` must match the type (numbers for Int/Float; booleans; strings; value-type userdata; a string in `Values` for Enum);
   - `Min`/`Max` must be numbers with `Min ≤ Max`, and only for Int/Float;
   - `Values` is required for Enum;
   - `Tooltip` must be a string;
   - unknown keys give a Warn.

   Missing defaults: `false`, `0`, `0.0`, `""`, `Vec2(0)`, `Vec3(0)`, `Vec4(0)`, `Color(1,1,1,1)`, `Quat.Identity`, the first Enum value, `null` for Entity and asset types.
6. The script is **imported even with errors**. The blob carries the source plus the error list, so the editor can show them, and the instance is not created at runtime while errors exist.
7. Blob: `ESCR`.

The scratch state is closed after the import. Scripts never run with scene access during import.

### 4.4.9 Dependency extraction

For JSON assets, dependencies are every non-zero value of reflected fields of type `AssetHandle` in every component (via `ComponentRegistry`), every asset-typed script property override in `Script.Properties`, the `Prefab` of every `PrefabComponent`, and, for Material, the five map fields. For `Model`, the dependencies are its sub-assets. For `Mesh`, its default materials. Scripts and textures have none.

## 4.5 Derived-data cache

- Location: `<Project>/Cache/DerivedData/<first two hex chars of key>/<key as 16 hex chars>.bin`.
- **Key** = xxHash3-64 (seed 0) over this byte sequence (little-endian, no padding):

| Field | Type | Notes |
|---|---|---|
| `DerivedDataVersion` | u32 | engine constant in `AssetPipeline/DerivedDataCache.h`, starts at `1`; bump to invalidate every cache |
| `AssetType` | u16 | §4.2.1 value |
| `ImporterVersion` | u32 | from `Importer::GetVersion()` |
| `SourceHash` | u64 | xxHash3-64 of the source file bytes |
| `SettingsLength` | u32 | byte length of the next field |
| `Settings` | bytes | `Settings.dump()` (compact, keys in the order stored in the `.meta`) |
| `SubAssetMapLength` | u32 | 0 except for `Model` |
| `SubAssetMap` | bytes | `Model` only: compact JSON of the `SubAssets` map with keys sorted (handles appear in the prefab blob) |

- **Cache file layout:**

| Field | Type |
|---|---|
| Magic | `char[4]` = `"EDDC"` |
| Version | u32 = 1 |
| Key | u64 |
| EntryCount | u32 (1 for single assets; 1 + sub-asset count for `Model`) |
| Reserved | u32 = 0 |
| per entry: Handle | u64 |
| per entry: AssetType | u16 |
| per entry: KeyLength | u16 |
| per entry: Key | bytes (sub-asset key, empty for the main asset) |
| per entry: BlobSize | u64 |
| per entry: BlobHash | u64 (xxHash3-64 of the blob) |
| per entry: Blob | bytes |

- Writes are atomic (`.tmp` + rename). Write failures (disk full, permissions) are logged as Warn, and the import still succeeds without caching.
- Reads validate magic, version, key and every `BlobHash`. A mismatch deletes the file, logs `Warn "Derived-data entry <key> is corrupt; regenerating"`, and re-imports.
- `asset.reimport` bypasses the cache for one asset and overwrites the entry. `project.clearCache` deletes `Cache/DerivedData/` (only while no import job runs; otherwise it returns `Busy`).
- The cache has no size limit in 1.0. Deleting the folder is always safe.
- `EditorAssetManager` owns one instance per project and hands it out through `GetDerivedDataCache()`; the importers are its only readers and writers.

## 4.6 Packing for export

### 4.6.1 What is packed

The exporter ([12-Export.md](12-Export.md)) computes the set of assets to pack:
1. Start with every scene in the `.bsproj` top-level `BuildScenes` array (the `StartupScene` is required to be among them, E002).
2. Add every handle in the `.bsproj` top-level `AlwaysInclude` array (asset handles; [10-Editor.md §10.2.2](10-Editor.md)).
3. Add every asset referenced by a **string literal** passed to `Assets.Get`, `Scene.Instantiate` or `Scene.Load` in any `Script` asset. Found by the regular expression `(Assets\.Get|Scene\.Instantiate|Scene\.Load)\s*\(\s*["']([^"']+)["']`. Paths that don't resolve are export warnings (W003 in 12 §12.2.1).
4. Add every `Script` asset (scripts are small, and `require` targets are not statically known).
5. Take the transitive closure over `GetDependencies`.
6. `Model` assets themselves are never packed. Their used sub-assets are.
7. For every packed `AudioClip`, the encoded source file is added as a raw-file entry (stored uncompressed, §4.6.3).

Built-in generated assets (meshes, textures, materials; §4.9) are not packed. The runtime creates them in code. File-backed engine assets (`DefaultFont`, `DefaultSky`) and the shader binaries go into `Basalt.pak`, which the exporter writes on every export from `Basalt/Resources` through the same cooker. The derived-data cache for engine resources lives in `<EditorBinaryDir>/EngineCache/`.

### 4.6.2 Runtime blob layouts

All blobs are little-endian, with no implicit padding (`BinaryStreamWriter` writes field by field). Strings are UTF-8 without terminator, prefixed with their byte length. Every blob starts with the **common header** (16 bytes):

| Offset | Field | Type | Value |
|---|---|---|---|
| 0 | Magic | `char[4]` | per type (below) |
| 4 | FormatVersion | u32 | `1` for every type in 1.0 |
| 8 | AssetType | u32 | §4.2.1 |
| 12 | Flags | u32 | `0` (reserved) |

**`ETEX` — Texture2D:**

| Field | Type |
|---|---|
| Width, Height, MipCount | u32 ×3 |
| Format | u32 (`TextureFormat`) |
| Filter, WrapU, WrapV, MaxAnisotropy | u8 ×4 |
| Reserved | u32 = 0 |
| per mip (0 = largest): Width, Height | u32 ×2 |
| per mip: ByteSize | u64 (= width × height × bytes per texel; rows tightly packed) |
| per mip: Data | bytes |

**`EENV` — EnvironmentMap:**

| Field | Type |
|---|---|
| RadianceSize, RadianceMipCount | u32 ×2. `RadianceMipCount` is exactly `log2(RadianceSize) + 1`. |
| PrefilteredSize, PrefilteredMipCount | u32 ×2. `PrefilteredMipCount` is exactly `log2(PrefilteredSize) − 2`. |
| SH9 | f32 ×27: coefficients L00, L1−1, L10, L11, L2−2, L2−1, L20, L21, L22, each as RGB |
| Radiance data | for mip 0..n−1, for face +X, −X, +Y, −Y, +Z, −Z: `size_mip² × 8` bytes (RGBA16_FLOAT) |
| Prefiltered data | same order, prefiltered sizes |

The importer writes these counts exactly, and the renderer relies on them ([06-Renderer.md §6.7](06-Renderer.md)). The loader checks both counts and that the data size matches; any mismatch → `CorruptAsset`.

Two implementation decisions the format forces:

- **The RGBA32 → RGBA16 conversion happens on the CPU, at read-back.** `IblGenerator` emits `RGBA32_FLOAT` cubes because a typed UAV cannot write `RGBA16_FLOAT` ([06-Renderer.md §6.3.9](06-Renderer.md)), while this blob and the asset's cubes are `RGBA16_FLOAT`. Both are normative, so the conversion has to happen somewhere, and a GPU conversion would make the blob's bit patterns depend on the driver — fatal for a blob cached on one machine (§4.5) and loaded on another. `Renderer/CubeReadback.h` therefore converts float32 to binary16 itself, and the load half writes the halves straight into an `RGBA16_FLOAT` cube with no conversion at all.
- **`AssetSerializer::Serialize` takes an optional trailing `GraphicsDevice*`, defaulting to `nullptr`.** It is the only way for the encoder to read the two cubes back, and every other asset's serialisation stays untouched by the default. Serialising an `EnvironmentMap` without a device is `InvalidState`, not a silently empty blob.

**`EMSH` — Mesh:**

| Field | Type |
|---|---|
| VertexCount, IndexCount, SubmeshCount | u32 ×3 |
| Reserved | u32 = 0 |
| BoundsMin, BoundsMax | f32 ×3, f32 ×3 |
| per submesh: IndexOffset, IndexCount, VertexOffset, VertexCount | u32 ×4 |
| per submesh: Min, Max | f32 ×3, f32 ×3 |
| per submesh: DefaultMaterial | u64 handle (0 = `DefaultLit`) |
| per submesh: Name | u16 length + bytes |
| Positions | f32 × 3 × VertexCount |
| Attributes | VertexCount × 36 bytes (`VertexAttributes`: normal f32×3, tangent f32×4, uv f32×2) |
| Indices | u32 × IndexCount |

**`EMAT` (Material), `EPFB` (Prefab), `ESCN` (Scene):** common header + u32 byte length + compact UTF-8 JSON (the file content after migration).

**`ESCR` — Script:**

| Field | Type |
|---|---|
| ChunkName | u16 length + bytes |
| Source | u32 length + bytes |
| ErrorCount | u32 |
| per error: Line, Message | u32, u16 length + bytes |
| PropertiesJson | u32 length + compact JSON array of `{Name, Type, Default, Min?, Max?, Values?, Tooltip?}` |

**`EAUD` — AudioClip** (metadata only; the encoded audio is a separate raw-file pak entry, §4.6.3):

| Field | Type |
|---|---|
| LoadMode | u8 (`AudioClip::LoadMode`) |
| Channels | u8 |
| Reserved | u16 = 0 |
| SampleRate | u32 |
| Duration | f32 (seconds) |
| VfsPath | u16 length + bytes (`"assets://Audio/LineClear.ogg"`) |

**`EFNT` — Font:**

| Field | Type |
|---|---|
| GlyphPixelSize, SdfSpread, LineHeight, Ascent, Descent | f32 ×5 |
| AtlasWidth, AtlasHeight, GlyphCount, KerningCount | u32 ×4 |
| Glyphs | GlyphCount × 40 bytes: Codepoint u32, U0, V0, U1, V1 f32×4, Width, Height f32×2, BearingX, BearingY f32×2, Advance f32 |
| Kerning | KerningCount × 12 bytes: Left u32, Right u32, Amount f32 |
| Atlas | AtlasWidth × AtlasHeight bytes (R8) |

**`EMDL` — Model manifest** (derived-data cache only, never packed): common header + u32 count + entries `{ u64 Handle, u16 AssetType, u16 KeyLength, Key }`.

### 4.6.3 Pak format and algorithms

All integers are little-endian. A pak is: the header, then the entry data, then the table of contents (TOC).

**Header** (32 bytes, offset 0):

| Field | Type | Offset | Size | Value / meaning |
|---|---|---|---|---|
| `Magic` | char[4] | 0 | 4 | `"BPAK"` |
| `Version` | u32 | 4 | 4 | 1 |
| `TocOffset` | u64 | 8 | 8 | byte offset of the TOC |
| `TocSize` | u64 | 16 | 8 | bytes |
| `EntryCount` | u32 | 24 | 4 | |
| `Flags` | u32 | 28 | 4 | 0 |

**Entry data:** each entry's bytes start at a 16-byte-aligned offset, with zero padding between entries.

**TOC:** `EntryCount` entries, sorted by `Handle` ascending, packed with no padding. One entry:

| Field | Type | Relative offset | Size | Meaning |
|---|---|---|---|---|
| `Handle` | u64 | 0 | 8 | asset handle; for raw files, see below |
| `AssetType` | u32 | 8 | 4 | `AssetType` value; 0 (`None`) for raw-file entries |
| `Compression` | u8 | 12 | 1 | 0 = stored (`CompressedSize == Size`), 1 = zstd |
| `Reserved` | u8[3] | 13 | 3 | zero |
| `Offset` | u64 | 16 | 8 | byte offset of the entry data |
| `CompressedSize` | u64 | 24 | 8 | bytes stored in the pak |
| `Size` | u64 | 32 | 8 | uncompressed bytes |
| `Checksum` | u64 | 40 | 8 | XXH3-64 of the **uncompressed** bytes |
| `PathLength` | u16 | 48 | 2 | bytes of `Path` |
| `Path` | char[`PathLength`] | 50 | `PathLength` | UTF-8, no terminator |

Entry kinds:
- **Asset entries** (`AssetType ≠ 0`): a runtime blob (§4.6.2), zstd-compressed. `Path` is the assets-relative path (`engine://` path in `Basalt.pak`; sub-assets use `parent#key`), so `Assets.Get("Prefabs/Block.prefab")` works at runtime.
- **Raw-file entries** (`AssetType = 0`): files read through the VFS by path rather than deserialized as assets.
  - The encoded audio file of every packed `AudioClip`. `Path` = the clip's assets-relative path (`Audio/LineClear.ogg`), the same string as the clip's asset entry. **Stored uncompressed** (`Compression = 0`): audio formats are already compressed, and streaming must seek and read byte ranges directly.
  - The shader binaries in `Basalt.pak`: ShaderMake blobs, one per entry point, at `engine://Shaders/<File>_<Entry>.spirv` ([02-RepoAndBuild.md §2.2](02-RepoAndBuild.md), [06-Renderer.md §6.3](06-Renderer.md)). zstd-compressed, read whole. Editor shaders (`engine://Shaders/Editor/...`) are never packed: they exist only next to the editor.
  - A raw-file entry's `Handle` is `XXH3-64(Path) | 0x8000000000000000`. It can't collide with an asset handle, because the UUID generator never sets the top bit.

**Writing — `PakWriter::Write(path outPath, span<const PakInput> inputs) → Result<void>`.** `PakInput` fields: `Handle` (AssetHandle), `Type` (`AssetType`), `Path` (string), `Blob` (bytes), `Store` (bool, default false; true for audio raw-file entries).
1. Sort the inputs by `Handle` ascending. Duplicate handles are a programming error (assert).
2. Open `<outPath>.tmp` for binary writing and write a zeroed 32-byte header.
3. For each input:
   1. pad the file with zero bytes to a multiple of 16;
   2. record `Offset`;
   3. if `Store`: write the bytes as they are, `Compression = 0`. Otherwise compress with `ZSTD_compress` at **level 19** into a buffer of `ZSTD_compressBound` bytes and write the result, `Compression = 1`. A zstd error (`ZSTD_isError`) fails the export with `"zstd error: <ZSTD_getErrorName>"`;
   4. record `CompressedSize`, `Size` and `Checksum`.
4. Pad to 16 and record `TocOffset`. Write the TOC entries in sorted order. Record `TocSize`.
5. Seek to 0 and write the real header. Flush and close. Rename `<outPath>.tmp` → `outPath`, replacing any existing file.

The output is byte-identical for identical inputs: no timestamps, a fixed compression level, sorted entries.

**Reading — `PakArchive`.** The API is defined in [03-CoreSystems.md §3.8.4](03-CoreSystems.md): `Open`, `FindByHandle`, `FindAssetByPath`, `FindRawFile`, `Read`, `OpenRawFile`. Handles and types cross that API as raw `uint64_t` (`AssetHandle` value) and `uint32_t` (`AssetType` value), because `Basalt/FileSystem` sits below `Basalt/Asset`; the asset system converts at the call site. Behaviour this chapter relies on:

| Operation | Behaviour |
|---|---|
| `Open` | magic not `"BPAK"` → `CorruptAsset "Not a pak file"`; version > 1 → `VersionTooNew`; TOC outside the file → `CorruptAsset` |
| `Read` | `Compression = 1` → decompress to `Size` bytes (a zstd error or a size mismatch → `CorruptAsset`); `Compression = 0` → the bytes as stored. Then verify `Checksum`; a mismatch → `CorruptAsset "Pak entry '<path>' failed checksum"`. |
| `FindByHandle` | used by `RuntimeAssetManager` for asset entries |
| `FindAssetByPath` | asset entries only; used by `RuntimeAssetManager::FindAssetByPath` |
| `FindRawFile` | raw-file entries only; used by the VFS for `assets://` and `engine://` paths on pak mounts (`OpenRead`, `ReadBytes`) |
| `OpenRawFile` | a seekable reader over a **stored** raw entry's byte range, without loading the whole entry (streamed music). The VFS uses `Read` plus a memory reader for compressed raw entries (shaders). |

Thread safety and lifetime are as in 03 §3.8.4.

## 4.7 Hot reload (editor)

All steps run on the main thread unless marked.
1. `FileWatcher` delivers a debounced `FileChangeBatch { Added, Modified, Removed }` (assets-relative paths).
2. **Renames and moves:** a path in `Removed` and a path in `Added` whose `.meta` has the same handle are a move. The metadata path is updated (and sub-asset paths rewritten), with no re-import.
3. `.meta` modified externally (e.g. by `git pull`): re-read it. A changed `Handle` is treated as remove + add. Changed `Settings` → reimport.
4. **Added** source without `.meta` → create the `.meta` with a new handle and default settings. With `.meta` → register it. Registration doesn't import, except for `Script` assets (validated immediately).
5. **Modified** source:
   - if its `SourceHash` is unchanged (touched but identical), nothing happens;
   - if the asset is `Loaded` (or has loaded sub-assets), `ImportAsync` runs (a running import for the same handle is cancelled first, via `CancelRequested`);
   - otherwise the state is reset to `NotLoaded`.
6. When an import job completes for a loaded asset:
   1. deserialize the new object(s);
   2. `existing->ReplaceContents(*fresh)` for the main asset and every loaded sub-asset;
   3. call every reload listener with the handle (sub-assets first, then the parent).

   The listeners registered in 1.0:
   - **Renderer:** drops `MaterialRenderData` / mesh GPU caches whose recorded version differs.
   - **ScriptEngine:** the script hot-reload flow ([09-Scripting.md §9.4](09-Scripting.md)).
   - **PrefabSystem:** propagation to instances ([05-ECS-Scene.md §5.6](05-ECS-Scene.md)).
   - **PhysicsSystem:** recreates bodies whose `MeshCollider` uses a reloaded mesh.
   - **AudioEngine:** stops and re-initialises sounds using a reloaded clip.
   - **Inspector/Content Browser:** refresh.
7. A failed re-import keeps the old contents and logs Error `"Import failed for '<path>': <message>"`. The asset is marked `Failed` but **still serves the old object** until the next successful import. Two failures are not reported as failures, because in both the registry already holds the truth and reporting would overwrite it: an import that was on a worker when its asset **moved** is handed back to step 6 to be redone from the new path (step 2), and an import that was on a worker when its asset was **deleted** is dropped silently — step 8 has marked the entry `Missing`, and `ImportAsyncInternal` refuses to start an import of a `Missing` entry for that same reason. A source that is gone is not an asset that failed.
8. **Removed** source with no matching add → `State = Missing`. The `.meta` is left on disk (the user may be mid-move). The cached object is unloaded, and later `GetAsset` calls return the error asset. `asset.refresh` reports it in `Removed`.

## 4.8 Errors and fallbacks

**Error assets** are returned by `GetAsset` for unknown handles, missing, failed and `Importing` (placeholder) states. They are built-ins (§4.9) carrying `AssetFlags::Error` on a dedicated instance:

| Type | Error asset | Visible effect |
|---|---|---|
| `Texture2D` | `Checker` (magenta/black) | In a material, a non-null map handle that resolves to the error asset binds `Checker` for `BaseColorMap`/`EmissiveMap`, `FlatNormal` for `NormalMap`, and `White` for the others |
| `Mesh` | `ErrorCube` (a dedicated cube) | rendered with `ErrorMaterial` |
| `Material` | `ErrorMaterial` (unlit magenta) | |
| `EnvironmentMap` | `DefaultSky` | |
| `Font` | `DefaultFont` | |
| `AudioClip` | `SilentClip` | the source stays silent; `Play()` logs one Warn |
| `Script` | `EmptyScript` (returns `{}`) | `ScriptComponent` creates no instance; one Error is logged |
| `Prefab` | `EmptyPrefab` (a single empty root entity) | `Scene::InstantiatePrefab` returns an invalid `Entity` and logs Error instead of instantiating it |
| `Scene` | none | `Scene.Load`/`scene.open` fail with an error; the current scene stays |

**Error table:**

| Situation | Detection | Behaviour | Log (tag `Asset`) |
|---|---|---|---|
| Source file missing, `.meta` present | `Refresh`/watcher | `State = Missing`, error asset served, `.meta` kept | Warn `"Asset '<path>' is missing (handle <h>)"` |
| `.meta` missing for a supported file | `Refresh`/watcher | new `.meta` with a new handle and default settings | Info `"Created meta for '<path>'"` |
| `.meta` unparsable or missing `Handle`/`Type` | `Refresh` | renamed to `<file>.meta.corrupt`; a new `.meta` with a **new handle** is written; old references break (error asset) | Error `"Corrupt meta '<path>.meta' (<reason>); regenerated with new handle <h>"` |
| `.meta` `Type` disagrees with the extension | `Refresh` | the `.meta` `Type` is rewritten to the extension's type, keeping the handle | Warn |
| `.meta` `Version` newer than supported (`VersionTooNew`) | `Refresh` | asset registered as `Failed`; file not modified | Error `"Meta format version <v> is newer than this editor supports"` |
| **Handle collision** (two `.meta` files with the same handle, e.g. a copied file) | `Refresh` | the asset whose path sorts first (byte-wise) keeps the handle; the other gets a new handle, written to its `.meta`; existing references keep pointing to the first | Warn `"Handle <h> used by '<a>' and '<b>'; assigned <new> to '<b>'"` |
| Collision with a reserved built-in handle | `Refresh` | the project asset gets a new handle | Warn |
| Unknown extension | `Refresh` | ignored | none |
| Importer failure | import job | `State = Failed`, `LastError` set; old object kept if one existed, else the error asset | Error `"Import failed for '<path>': <message>"` |
| Import cancelled | import job | state returns to the previous state | Info |
| Corrupt pak entry (runtime) | `PakArchive::Read` | error asset served | Error `"Pak entry <h> (<path>) is corrupt"` |
| `GetAsset<T>` type mismatch | `GetAsset<T>` | null | Error (once per handle) |
| Handle `0` | `GetAsset` | returns `nullptr`; callers treat it as "no asset" | none |

## 4.9 Built-in assets

Built-ins are created in code by `BuiltinAssets::Register(AssetManagerBase&, GraphicsDevice*)` at application start, before any project asset is loaded, in both the editor and the runtime. File-backed built-ins (`DefaultFont`, `DefaultSky`) are imported from `Basalt/Resources/` in the editor, and loaded from `Basalt.pak` at runtime. Their `.meta` files in `Basalt/Resources/` contain the fixed handles below. All built-ins carry `AssetFlags::Builtin`. They can't be edited, moved or deleted (attempts return `ValidationFailed "Built-in assets are read-only"`).

> **Implementation note.** The registry above is the handle-to-path mapping, so the file-backed built-ins carry no
> `.meta` of their own: their derived-data key is computed from the source file's bytes (§4.5).
>
> The default is an outdoor photograph and not a neutral studio: this environment is what every new project looks at
> first, and a photograph of a studio *room* renders as a grey box with walls and a ceiling in it, which reads as a
> rendering bug however faithfully it is drawn. A neutral environment for authoring materials is a project's decision
> (§4.4.3 imports any HDRI).
>
> `DefaultSky` is cooked by `EditorAssetManager::CookDefaultSky`, which `EditorAssetManager::Initialize` calls after
> it registers the importers: it decodes `engine://Resources/HDRIs/DefaultSky.hdr` with the environment-map
> importer's CPU half (§4.4.3) at the sizes of the row below, runs §6.7.2's GPU stage through the shader library
> the editor was handed, and puts the decoded result into the registered asset with `Asset::ReplaceContents` so the
> handle survives. The `EENV` blob is cached in `<EditorBinaryDir>/EngineCache/` (§4.6.4) under a key over the file
> hash, so only the first start-up on a machine cooks it.
>
> Without a device or a shader library the cook does not happen and the asset keeps the sizes of §4.2.2 alone --
> the runtime before `Basalt.pak` exists (§12.3 step 5), and the tests that run under `--null-gpu`.
> `EnvironmentMap::HasCubeData` then reports false, which `Scene::BuildRenderScene` reads as "no environment"
> (06-Renderer.md §6.6.6).
>
> The same shader library now reaches every HDRI import: `ImportResult::GpuStage` is handed the
> `ShaderLibrary`, the environment-map importer registers itself, and an import that needs the GPU fails with a
> message rather than storing an empty blob when there is none.
>
> **`DefaultFont` is an exception to "cooked by the editor".** The runtime gets the *source* `.ttf` as a stored entry
> in `Basalt.pak` and calls `FontBaker` on it at startup, with the default settings of the row below, and uploads the
> atlas through `TextureGpu::Upload` when it has a device. A baked atlas is a function of the pixel size, the spread
> and the glyph set the author asked for, so shipping one means shipping a second, larger copy of the same font and a
> number that has to be kept in step with `GlyphPixelSize` by hand; baking takes under a millisecond. Everything else
> in the file-backed built-ins is cooked as §4.6.1 says.

| Handle | Path | Type | Definition |
|---|---|---|---|
| `0000000000000001` | `engine://Meshes/Cube` | Mesh | 1×1×1 m centred at the origin; 24 vertices (4 per face, face normals), 36 indices; UV 0..1 per face, with (0,0) at the face's top-left when viewed from outside with +Y up (top and bottom faces: (0,0) toward −Z) |
| `0000000000000002` | `engine://Meshes/Sphere` | Mesh | radius 0.5; UV sphere with 32 segments × 16 rings; seam duplicated at u = 1; poles have one vertex per segment; equirectangular UVs (u along +X → −Z → ..., v = 0 at +Y) |
| `0000000000000003` | `engine://Meshes/Plane` | Mesh | 1×1 m on XZ at y = 0, normal +Y, 4 vertices, 2 triangles; UV (0,0) at (−0.5, 0, −0.5) |
| `0000000000000004` | `engine://Meshes/Quad` | Mesh | 1×1 m on XY at z = 0, facing +Z, UV (0,0) at top-left (−0.5, +0.5) |
| `0000000000000005` | `engine://Meshes/Capsule` | Mesh | along Y, radius 0.5, cylinder half-height 0.5 (total height 2.0, matching the `CapsuleCollider` defaults); 32 segments, 8 rings per hemisphere |
| `0000000000000006` | `engine://Meshes/Cylinder` | Mesh | along Y, radius 0.5, height 1.0, centred; 32 segments; capped (separate cap vertices with ±Y normals) |
| `0000000000000007` | `engine://Meshes/Cone` | Mesh | along Y, base radius 0.5 at y = −0.5, apex at y = +0.5; 32 segments; capped base |
| `0000000000000008` | `engine://Meshes/ErrorCube` | Mesh | 1×1×1 m cube, the same geometry as `Cube`; the mesh error asset of §4.8, flagged `Error` and rendered with `ErrorMaterial` |
| `000000000000000f` | `engine://HDRIs/DefaultSky` | EnvironmentMap | `Basalt/Resources/HDRIs/DefaultSky.hdr`: Poly Haven "kloofendal_48d_partly_cloudy_puresky", 1K, CC0; default settings |
| `0000000000000010` | `engine://Materials/DefaultLit` | Material | Lit, BaseColor (1,1,1,1), Metallic 0, Roughness 0.5 |
| `0000000000000011` | `engine://Materials/DefaultUnlit` | Material | Unlit, BaseColor (1,1,1,1) |
| `0000000000000012` | `engine://Materials/ErrorMaterial` | Material | Unlit, BaseColor (1, 0, 1, 1) |
| `0000000000000020` | `engine://Textures/White` | Texture2D | 1×1 RGBA8_SRGB (255,255,255,255), Linear filter, no mips |
| `0000000000000021` | `engine://Textures/Black` | Texture2D | 1×1 RGBA8_SRGB (0,0,0,255) |
| `0000000000000022` | `engine://Textures/FlatNormal` | Texture2D | 1×1 RGBA8_UNORM (128,128,255,255) |
| `0000000000000023` | `engine://Textures/Checker` | Texture2D | 64×64 RGBA8_SRGB, 8-pixel squares of (255,0,255) and (0,0,0), Nearest filter, Repeat, no mips |
| `0000000000000030` | `engine://Fonts/DefaultFont` | Font | `Basalt/Resources/Fonts/Inter-Regular.ttf` (SIL OFL 1.1), default font settings |
| `0000000000000050` | `engine://Audio/SilentClip` | AudioClip | `VfsPath` empty, `Duration` 0, flagged `Error`. The audio engine treats it as "no playable clip" (silent; 08 §8.3.2). |
| `0000000000000060` | `engine://Scripts/EmptyScript` | Script | source `return {}` |
| `0000000000000070` | `engine://Prefabs/EmptyPrefab` | Prefab | one entity named `"Empty"` |

All built-in meshes have one submesh named `"<Name>_0"`, whose default material is `DefaultLit`, and counter-clockwise front faces (as in glTF). Their tangents are computed **analytically** in code: the face U direction for Cube/Plane/Quad/cone base and cylinder caps, and the ∂P/∂u direction for Sphere/Capsule/Cylinder side/Cone side, all with `w = +1`. mikktspace is an editor-only dependency, and the runtime generates these meshes too.

## 4.10 Threading and ownership summary

| Object | Owner | Threads |
|---|---|---|
| `EditorAssetManager` / `RuntimeAssetManager` | `Application` (`Scope<AssetManagerBase>`) | main thread only (all public methods assert `IsMainThread()`) |
| asset objects | `Ref<Asset>`, shared by the manager cache and users | main thread only after creation |
| `Importer` instances | the `EditorAssetManager` (`Scope<Importer>`) | `Import` on workers (must be stateless and const); `GpuStage` on main |
| `ImportContext` / `ImportResult` | moved into and out of the job | one job at a time |
| `PakArchive` | the VFS mount (`Scope`) | `Read` from any thread (internal mutex) |
| derived-data cache files | `DerivedDataCache` (editor) | reads/writes on main or worker; one writer per key, guaranteed because there is one job per handle |
