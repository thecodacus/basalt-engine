# Engine HDRI fixtures

| File | Source asset | Format | Bytes | MD5 |
|---|---|---|---|---|
| `DefaultSky.hdr` | [studio_small_09](https://polyhaven.com/a/studio_small_09) | Radiance (RGBE), 1024x512 | 1615248 | `d5d7eb9d26d341d6aa4d11c1a54fd97c` |

Poly Haven, CC0, downloaded at 1K. This is the source of the built-in default sky of
04-AssetSystem.md section 4.9 (`engine://HDRIs/DefaultSky`, handle `000000000000000f`).

It is the same file as the test fixture `Tests/Data/HDRI/TestStudio_1k.hdr`, byte for
byte, so the engine's default look and the IBL golden of 13-Testing.md section 13.3 come
from one image. The MD5 is the one the Poly Haven file API reports.

The editor cooks it into the built-in `EnvironmentMap` through the IBL passes of
06-Renderer.md section 6.7 and caches the `EENV` blob under `<EditorBinaryDir>/
EngineCache` (04-AssetSystem.md section 4.6.4); the runtime reads the cooked blob out of
`Basalt.pak` (12-Export.md section 12.3 step 5). There is no `.meta` beside it: the
built-in registry of `BuiltinAssets.cpp` is the handle-to-path mapping of section 4.9,
and the derived-data key is computed from the file's bytes rather than from a `.meta`.

Neither file is edited after the download.
