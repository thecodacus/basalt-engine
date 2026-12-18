# Engine HDRI fixtures

| File | Source asset | Format | Bytes | MD5 |
|---|---|---|---|---|
| `DefaultSky.hdr` | [kloofendal_48d_partly_cloudy_puresky](https://polyhaven.com/a/kloofendal_48d_partly_cloudy_puresky) | Radiance (RGBE), 1024x512 | 1435119 | `c69498687e876bf68d2a8b8a62234eb9` |

Poly Haven, CC0, downloaded at 1K. This is the source of the built-in default sky of
04-AssetSystem.md section 4.9 (`engine://HDRIs/DefaultSky`, handle `000000000000000f`).
The MD5 is the one the Poly Haven file API reports.

The Radiance file and not the OpenEXR one: the 1K EXR of the same asset is 5498182
bytes (`ca0c1317a4b22bb25e826cb3640ee833`) and this repository does not carry files
over 5 MB (AGENTS.md section 4.6). The importer decodes both formats to the same
`EnvironmentMap`, and the previous built-in was a Radiance file too.

It is the *puresky* variant of `kloofendal_48d_partly_cloudy` on purpose. The plain
asset is the same sky over a photograph of South African hill country, and a panorama
that carries its own ground draws a second horizon under the editor's grid, which
reads as a broken scene however faithfully it is rendered. A pure sky has one horizon
and nothing below it.

The default is an outdoor photograph and not a neutral studio on purpose: the built-in
sky is what every new project looks at first, and a photograph of a studio *room* --
walls, softboxes, a tiled ceiling -- renders as a grey box with furniture in it, which
reads as a rendering bug however faithfully it is drawn. A neutral environment for
authoring materials is a project's decision: import `studio_small_09` or any other HDRI
and point the sky light at it.

The file is not the test fixture `Tests/Data/HDRI/TestOutdoor_1k.exr` any more: that
one is still the `kloofendal_48d_partly_cloudy` photograph with its ground, because a
test that imports an outdoor image wants the sun and the terrain in it.

The editor cooks it into the built-in `EnvironmentMap` through the IBL passes of
06-Renderer.md section 6.7 and caches the `EENV` blob under `<EditorBinaryDir>/
EngineCache` (04-AssetSystem.md section 4.6.4); the runtime reads the cooked blob out
of `Basalt.pak` (12-Export.md section 12.3 step 5). There is no `.meta` beside it: the
built-in registry of `BuiltinAssets.cpp` is the handle-to-path mapping of section 4.9,
and the derived-data key is computed from the file's bytes rather than from a `.meta`.

The file is not edited after the download.