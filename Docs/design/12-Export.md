# 12 — Export and Packaging

Export turns a project into a game a player can run: a folder (an `.app` bundle on macOS) with the runtime executable, two `.pak` archives, a manifest and platform libraries. Code: `Editor/Source/Editor/Export/` (exporter) and `Runtime/Source/` (startup).

## 12.1 What an exported game is

A distributable folder (or `.app` on macOS) containing:
- the **Dist** build of `BasaltRuntime`, renamed to the game's name. The **Release** runtime is used instead for a "development build" (§12.2);
- `Basalt.pak`: engine shaders and file-backed engine assets (04 §4.6.1);
- `<Name>.pak`: cooked project assets;
- `game.json`: the game manifest (§12.4);
- platform runtime libraries (§12.3).

It has no editor, no importers, no ImGui and no RPC server (verified by the CI symbol check in [01-Architecture.md §1.5](01-Architecture.md)).

**Export targets the host platform only in 1.0.**

### 12.1.1 Where the exporter finds the runtime

The exporter copies a prebuilt runtime directory. The search order:
1. `ExportOptions.RuntimeDirectory`, if set;
2. `<directory of the BasaltEditor executable>/Runtimes/<Platform>-<Config>/`, the layout of an installed editor;
3. `BS_RUNTIMES_DIR/<Platform>-<Config>/`, a compile-time define pointing at `<repo>/build/Runtimes` in source builds.

`<Platform>` is `Windows`, `macOS` or `Linux`; `<Config>` is `Dist` or `Release`. The `dist` and `release` CMake presets fill these directories as a post-build step ([02-RepoAndBuild.md](02-RepoAndBuild.md)).

| Platform | Runtime directory contents |
|---|---|
| Windows | `BasaltRuntime.exe`, `vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, `runtime.json` |
| macOS | `BasaltRuntime`, `libvulkan.1.dylib`, `libMoltenVK.dylib`, `MoltenVK_icd.json`, `runtime.json` |
| Linux | `BasaltRuntime`, `runtime.json` |

`runtime.json`: `{ "EngineVersion": "1.0.0", "Platform": "Windows", "Config": "Dist", "PakFormatVersion": 1 }`. The exporter refuses a runtime whose `EngineVersion` differs from the editor's (E011).

## 12.2 Exporter pipeline (`Editor/Export/Exporter`)

**Data types** (all in namespace `Basalt`, header `Editor/Export/Exporter.h`):

`ExportConfig` enum (`uint8_t`): `Dist` = 0, `Release` = 1.

`ExportOptions`:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `OutputDirectory` | path | `<Project>/Build/<Platform>` | where the package folder (or `.app`) is created |
| `Config` | `ExportConfig` | `Dist` | runtime configuration to package |
| `SmokeTestFrames` | `uint32_t` | 300 | 0 = skip the smoke test; otherwise [1, 100000] |
| `RuntimeDirectory` | path | empty | empty = search (§12.1.1) |

`SmokeTestResult`:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Ran` | bool | false | the smoke test was started |
| `Passed` | bool | false | §12.6 pass rules held |
| `ExitCode` | `int32_t` | 0 | the runtime's exit code |
| `Frames` | `uint32_t` | 0 | frames the runtime reported |
| `Summary` | string | empty | the runtime's `SMOKE TEST ...` line |
| `LogTail` | string array | empty | last 200 lines of the runtime log |

`ExportResult`:

| Field | Type | Meaning |
|---|---|---|
| `PackagePath` | path | the package folder, or the `.app` on macOS |
| `ExecutablePath` | path | the game executable inside it |
| `GamePakSize`, `EnginePakSize` | `uint64_t` | bytes |
| `AssetCount` | `uint32_t` | asset entries in the game pak |
| `Warnings` | `ExportMessage` array | every W-code produced |
| `SmokeTest` | `SmokeTestResult` | |

`ExportMessage`:

| Field | Type | Meaning |
|---|---|---|
| `Code` | string | `"E001"`, `"W003"`: the codes in §12.2.1 |
| `Message` | string | the exact text from §12.2.1 |
| `AssetPath` | string | assets-relative path; empty when not about one asset |
| `Line` | `uint32_t` | script line; 0 when not applicable |

**`Exporter` class.** It is constructed with a non-owning `EditorContext&` and lives for one job.

| Operation | Thread | Behaviour |
|---|---|---|
| `Validate() → ExportMessage array` | main | runs §12.2.1 only; used by RPC `export.validate` |
| `Start(const ExportOptions&, JobContext&)` | main (returns immediately) | runs the pipeline below as a job; used by RPC `export.build`, `--export` and File > Export. Completion and the `ExportResult` arrive through the job. |

**Pipeline steps**, in order. Each step returns `Result<void>`; the first failure ends the job. "Main" steps run on the main thread between frames; "worker" steps run on the thread pool. The weight is the step's share of job progress.

| # | Step | Thread | Weight | What it does |
|---|---|---|---|---|
| 1 | `ValidateProject` | main | 10% | §12.2.1; any E-code stops the export |
| 2 | `CollectAssets` | main | 5% | the packing set ([04 §4.6.1](04-AssetSystem.md)) |
| 3 | `CookAssets` | worker | 43% | derived-data blobs for every packed asset, importing on a cache miss (04 §4.5–§4.6.2) |
| 4 | `WriteGamePak` | worker | 10% | `<Name>.pak` (04 §4.6.3) |
| 5 | `WriteEnginePak` | worker | 5% | `Basalt.pak`: built-ins, `DefaultFont`, `DefaultSky`, shader binaries |
| 6 | `WriteGameManifest` | worker | 1% | `game.json` (§12.4) |
| 7 | `GenerateIcons` | worker | 2% | §12.3.4 |
| 8 | `LayoutPackage` | worker | 7% | the platform layout (§12.3) |
| 9 | `RunSigningCommand` | worker | 2% | runs the project's `Export.SigningCommand` on the laid-out package (below); skipped when it is empty |
| 10 | `RunSmokeTest` | worker | 15% | §12.6, on the signed package; skipped when `SmokeTestFrames` = 0 |
| 11 | `Finalize` | main | — | staging → final (below) |

**Export settings** (`.bsproj` → `Settings.Export`; defined in [10-Editor.md §10.2.2](10-Editor.md); not copied into `game.json`):

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `SigningCommand` | string | `""` | 0–4096 bytes. Empty = no signing step (macOS packages keep the ad-hoc signature from §12.3.2). Otherwise a command line run after `LayoutPackage` with the package path as its last argument. This is the hook behind the default of Open Question Q7 ([17-OpenQuestions.md](17-OpenQuestions.md)). |

**`RunSigningCommand`** (step 9):
1. Skip if `SigningCommand` is empty.
2. Build the command line: `SigningCommand`, a space, then the **absolute staging path of the package** (the `<Name>` folder, or `<Name>.app` on macOS) in double quotes.
3. Run it through the platform shell (`/bin/sh -c` on macOS and Linux, `cmd.exe /c` on Windows), with the project root as the working directory. The command's stdout and stderr are written to the editor log at Info (tag `Export`).
4. Wait at most **600 s**. On timeout the process is killed, and the job fails with `JobFailed "Signing command timed out after 600 s"`.
5. A non-zero exit code fails the job with `JobFailed "Signing command failed (exit <code>): <last non-empty stderr line>"`. As for any failed step, the staging directory is deleted.
6. Exit code 0: continue with `RunSmokeTest`. The command may modify the package in place (sign, notarise, staple); it must not move or rename it.

**Job behaviour:**
- Only one export job runs at a time. A second request returns `Busy`.
- While the job runs, editing commands keep working, but **asset writes and `project.save` return `Busy`**, so the cooked data matches what was validated.
- Cancelling (`job.cancel`) stops at the next step boundary and deletes the staging directory.

**Staging:**
- Everything is written into `<OutputDirectory>/.staging-<8 random hex>/`.
- `Finalize` deletes the previous `<OutputDirectory>/<Name>` (or `<Name>.app`) if present and renames the staging directory to it.
- On any failure the staging directory is deleted and a previous export stays untouched.

**Outcome:**
- The job **succeeds** only if every step succeeded and the smoke test passed (or was skipped).
- If the smoke test fails, the package is still finalized (so it can be inspected), and the job **fails** with `JobFailed "Smoke test failed: <Summary>"`. The full `ExportResult` is in the error data.

### 12.2.1 Validation rules

`ValidateProject` runs these checks in order and collects every message. Errors (E) stop the export; warnings (W) are returned in the result.

| Code | Check | Exact message |
|---|---|---|
| E001 | `StartupScene` is set | `Project has no startup scene. Set StartupScene in Project Settings.` |
| E002 | startup scene is in `BuildScenes` | `Startup scene '<path>' is not in BuildScenes.` |
| E003 | every `BuildScenes` entry exists | `Build scene '<path>' does not exist.` |
| E004 | every build scene parses and deserializes | `Scene '<path>' failed to load: <error>` |
| E005 | every collected asset exists | `Asset '<path>' (<handle>) referenced by '<referrer>' is missing.` |
| E006 | every collected asset imports | `Asset '<path>' failed to import: <error>` |
| E007 | every script compiles and its properties parse | `Script '<path>' has <n> error(s); first: line <line>: <message>` |
| E008 | **load test**: each build scene runs 1 frame headless with no errors (below) | `Load test of scene '<path>' logged <n> error(s); first: <message>` |
| E009 | the project `Name` is a valid package name: regex `^[A-Za-z0-9][A-Za-z0-9 _-]{0,63}$` | `Project name '<name>' is not valid for export (letters, digits, space, '-' and '_'; 1-64 characters; must start with a letter or digit).` |
| E010 | runtime directory found (§12.1.1) | `Runtime binary for <Platform>-<Config> not found (searched: <paths>). Build the '<dist or release>' preset (cmake --build --preset <dist or release>) or set RuntimeDirectory.` |
| E011 | `runtime.json` `EngineVersion` == editor version | `Runtime version <a> does not match editor version <b>.` |
| E012 | icon (if set) is a square PNG ≥ 256×256 | `Icon '<path>' must be a square PNG of at least 256x256 pixels (got <w>x<h>).` |
| E013 | output directory writable (a probe file is created and deleted) | `Output directory '<path>' is not writable: <error>` |
| E014 | `GameVersion` matches `^\d{1,5}\.\d{1,5}\.\d{1,5}$` | `GameVersion '<v>' must be MAJOR.MINOR.PATCH (numbers only).` |
| W001 | input action names used as string literals exist in settings: regex `(IsActionDown\|IsActionPressed\|IsActionReleased\|GetActionValue\|PressAction\|SetAction)\s*\(\s*["']([^"']+)["']` | `Input action '<name>' used in '<script>:<line>' is not defined in Project Settings.` |
| W002 | each non-startup build scene is referenced by a `Scene.Load("<path>")` literal somewhere | `Build scene '<path>' is never loaded by a Scene.Load call with a literal path.` |
| W003 | `Assets.Get` / `Scene.Instantiate` / `Scene.Load` literal paths resolve | `Asset path '<path>' used in '<script>:<line>' does not resolve.` |
| W004 | an icon is set | `No icon set; using the default engine icon.` |
| W005 | each build scene has an active camera | `Scene '<path>' has no active camera; it will render black.` |
| W006 | `Company` is not the default | `Company is 'DefaultCompany'; set Company in Project Settings before distributing.` |

**Load test (E008):** for each build scene:
1. create a `Scene` from its `SceneAsset`;
2. create a fresh `ScriptSession` in deterministic mode, with audio in headless (`noDevice`) mode;
3. `OnRuntimeStart`, one `OnUpdateRuntime(FixedDeltaTime)`, `OnRuntimeStop`;
4. no rendering.

Errors are counted from the error-counter sink before and after (all tags, Error and Critical). The test runs on the main thread inside the job's main step, for about 50 ms per scene.

## 12.3 Platform layout

### 12.3.1 Windows

```
Build/Windows/Tetris/
  Tetris.exe            (copied BasaltRuntime.exe, resources patched: icon + version info)
  Basalt.pak
  Tetris.pak
  game.json
  vcruntime140.dll  vcruntime140_1.dll  msvcp140.dll
```

**Resource patching** (`WindowsPackager::PatchResources`, Win32 `BeginUpdateResourceW` / `UpdateResourceW` / `EndUpdateResourceW`):
- `BasaltRuntime.exe` is built with `Runtime/Resources/Runtime.rc`. It contains `RT_GROUP_ICON` id `101` built from `DefaultIcon.ico` (exactly 7 images, `RT_ICON` ids 1–7 for sizes 16, 24, 32, 48, 64, 128 and 256), and `RT_VERSION` id `1`.
- The exporter replaces `RT_ICON` 1–7 with the generated PNG images of the same sizes (§12.3.4), and `RT_GROUP_ICON` 101 with a matching `GRPICONDIR` (language `MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL)`).
- `RT_VERSION` 1 is replaced with a `VS_VERSIONINFO` built from:
  - `FileVersion`/`ProductVersion` = GameVersion + `.0`;
  - `CompanyName`;
  - `ProductName` = `FileDescription` = Name;
  - `OriginalFilename` = `<Name>.exe`;
  - `LegalCopyright` = `"Copyright (C) <year> <Company>"`.

### 12.3.2 macOS

```
Build/macOS/Tetris.app/
  Contents/
    Info.plist
    MacOS/Tetris                                   (copied BasaltRuntime, mode 0755)
    Frameworks/libvulkan.1.dylib
    Frameworks/libMoltenVK.dylib
    Resources/Basalt.pak
    Resources/Tetris.pak
    Resources/game.json
    Resources/AppIcon.icns
    Resources/vulkan/icd.d/MoltenVK_icd.json       ("library_path": "../../../Frameworks/libMoltenVK.dylib")
```

- `BasaltRuntime` is linked with `-Wl,-rpath,@executable_path/../Frameworks`.
- `MoltenVK_icd.json` is copied from the runtime directory, with `library_path` rewritten to the relative path above.
- After layout: `codesign --force --deep --sign - <Name>.app` (ad-hoc). A non-zero exit fails the export with `"codesign failed: <stderr>"`.
- Developer ID signing and notarisation are an open question (Q7, [17-OpenQuestions.md](17-OpenQuestions.md)). A project can do them today through `Export.SigningCommand` (§12.2), which runs after this ad-hoc signature.

**Info.plist** (all values come from project settings; `<...>` are substitutions):

```xml
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key>      <string>en</string>
	<key>CFBundleExecutable</key>             <string>Tetris</string>
	<key>CFBundleIconFile</key>               <string>AppIcon</string>
	<key>CFBundleIdentifier</key>             <string>com.defaultcompany.tetris</string>
	<key>CFBundleInfoDictionaryVersion</key>  <string>6.0</string>
	<key>CFBundleName</key>                   <string>Tetris</string>
	<key>CFBundleDisplayName</key>            <string>Tetris</string>
	<key>CFBundlePackageType</key>            <string>APPL</string>
	<key>CFBundleShortVersionString</key>     <string>1.0.0</string>
	<key>CFBundleVersion</key>                <string>1.0.0</string>
	<key>LSMinimumSystemVersion</key>         <string>13.0</string>
	<key>LSApplicationCategoryType</key>      <string>public.app-category.games</string>
	<key>NSHighResolutionCapable</key>        <true/>
	<key>NSSupportsAutomaticGraphicsSwitching</key> <true/>
	<key>NSHumanReadableCopyright</key>       <string>Copyright (C) 2026 DefaultCompany</string>
</dict>
</plist>
```

`CFBundleName` is truncated to 15 characters, as Apple recommends. `CFBundleDisplayName` holds the full name. XML special characters in values are escaped (`&amp;`, `&lt;`, `&gt;`, `&quot;`, `&apos;`).

### 12.3.3 Linux

The launcher script is always `<Name>.sh` (01 §1.9.2). For the Tetris example `<Name>` is `Tetris`:

```
Build/Linux/Tetris/
  Tetris          (copied BasaltRuntime, mode 0755)
  Tetris.sh       (mode 0755)
  Basalt.pak
  Tetris.pak
  game.json
  Tetris.png      (256x256 icon, for desktop launchers the user creates)
```

`Tetris.sh`:

```sh
#!/bin/sh
HERE="$(cd "$(dirname "$0")" && pwd)"
exec "$HERE/Tetris" "$@"
```

- The binary has `RPATH=$ORIGIN`. It links glibc, `libvulkan.so.1`, `libdl`, `libpthread` and `libm` dynamically, and libstdc++/libgcc **statically** (`-static-libstdc++ -static-libgcc`), which avoids libstdc++ version mismatches across distributions.
- X11/Wayland libraries are loaded by GLFW at runtime, and audio libraries by miniaudio.
- The minimum glibc is the one of the build machine (Ubuntu 24.04: 2.39).

### 12.3.4 Icons

| Item | Rule |
|---|---|
| Source | the `.bsproj` top-level `Icon` field ([10-Editor.md §10.2.2](10-Editor.md)): a Texture2D asset handle whose source file is a PNG. The exporter reads the **source PNG bytes** (not the imported texture). It must be square, ≥ 256×256 (1024×1024 recommended), RGBA or RGB (E012). `null` → `Basalt/Resources/Branding/DefaultIcon.png` (1024×1024) with W004. |
| Resampling | decode with stb_image (`stbi_load_from_memory`, forced to 4 channels); resize to each size with `stbir_resize_uint8_srgb` and pixel layout `STBIR_RGBA` (stb_image_resize2: sRGB-correct colour, linear alpha, non-premultiplied input); encode each size as PNG in memory with `stbi_write_png_to_func` |
| Windows | PNG images at 16, 24, 32, 48, 64, 128 and 256 px embedded as `RT_ICON` 1–7 (§12.3.1). PNG payloads are valid in icon resources on Windows Vista and later. |
| macOS | `AppIcon.icns`, written by `IcnsWriter`: header `'icns'` + total length (big-endian u32), then for each entry the OSType (4 bytes) + entry length including its 8-byte header (big-endian u32) + PNG bytes. Entries in this order: `icp4` 16, `icp5` 32, `icp6` 64, `ic07` 128, `ic08` 256, `ic09` 512, `ic10` 1024, `ic11` 32 (16@2x), `ic12` 64 (32@2x), `ic13` 256 (128@2x), `ic14` 512 (256@2x). |
| Linux | `<Name>.png` at 256×256 |

## 12.4 `game.json` (the game manifest)

Written by `WriteGameManifest` from the project file. The runtime reads nothing else for configuration. Sections `Window`, `Input`, `Physics`, `Rendering`, `Audio` and `Scripting` are copied **verbatim** from the project's `Settings` of the same names, after the project loader has filled defaults. **Their keys, types, defaults and ranges are defined once, in [10-Editor.md §10.2.2](10-Editor.md)** (with the owning chapters 07 §7.9, 08 §8.7, 09 §9.9, 06). The table below lists the same keys, defaults and ranges so this chapter can be read alone; 10 §10.2.2 is authoritative. `Settings.Test` and `Settings.Export` are **not** copied.

| Key | Type | Notes |
|---|---|---|
| `Format` | `"GameManifest"` | |
| `Version` | int | `1` |
| `Name` | string | the project name (E009-validated) |
| `Company` | string | `.bsproj` `Company` (default `"DefaultCompany"`) |
| `GameVersion` | string | `.bsproj` `GameVersion` (`MAJOR.MINOR.PATCH`, default `"0.1.0"`) |
| `Identifier` | string | `.bsproj` `BundleIdentifier` verbatim when non-empty (it is already validated as reverse-DNS). Empty → `com.<company>.<name>`, with company and name lowercased and stripped to `[a-z0-9]`. |
| `EngineVersion` | string | editor version |
| `PakFormatVersion` | int | `1` |
| `SmokeTestSeed` | int | the project's `Settings.Test.Seed` (default 1). Used only with `--smoke-test` (§12.6). |
| `StartupScene` | string | assets-relative path of the `.bsproj` `StartupScene` handle |
| `BuildScenes` | string[] | assets-relative paths of the `.bsproj` `BuildScenes` handles, in order |
| `Paks` | string[] | mount order: `["Basalt.pak", "<Name>.pak"]` |
| `Window` | object | `Title` (string, 1–128 chars, default the project `Name`), `Width` (int, 320–7680, default 1280), `Height` (int, 240–4320, default 720), `Fullscreen` (bool, default false), `Resizable` (bool, default true). `VSync` is not a `Window` key. |
| `Input` | object | `Actions`: array of `{ Name, Bindings[] }`; schema in [03-CoreSystems.md §3.6](03-CoreSystems.md). The runtime decodes it with the same decoder the editor runs on the project file's `Settings.Input` (§3.6.4) and hands the result to the input system before the first frame, so an action means the same thing in an exported game as it did in the editor. An `Input` section that does not decode is a start-up failure: the player gets a dialog and the process exits 3 |
| `Physics` | object | `Gravity` (vec3 m/s², each −1000–1000, default `[0,-9.81,0]`), `FixedRate` (Hz, 30–240, default 60), `MaxFixedStepsPerFrame` (1–16, default 5), `Layers` (2–16 unique names `^[A-Za-z0-9_]{1,32}$`; `Default` and `Static` always first; default `["Default", "Static"]`), `Collisions` (layer name → array of layer names; symmetrised on load; a layer missing as a key collides with everything), `MaxBodies` (default 65536), `MaxBodyPairs` (65536), `MaxContactConstraints` (10240) (each 1024–1048576), `TempAllocatorMB` (4–512, default 16), `WorkerThreads` (−1 or 1–64, default −1) |
| `Rendering` | object | exactly four keys: `Quality` (`Low`/`Medium`/`High`/`Ultra`, default `Medium`), `VSync` (bool, default true), `RenderScale` (0.5–2.0, default 1.0), `MaxShadowedPointLights` (0–4, default 4). The runtime applies `Quality` as its `SceneRenderer`'s preset (`GameRenderingSettings::Preset`, which reads an unknown name as the default) and `VSync` on the window before the swapchain is created; the other two have no renderer behind them yet (06 §6.13.5's NOTEs) |
| `Audio` | object | `MasterVolume`, `MusicVolume`, `SFXVolume` (each 0–1, default 1), `SampleRate` (22050–192000, default 48000), `MaxOneShotVoices` (8–256, default 64), `MuteWhenUnfocused` (bool, default true) |
| `Scripting` | object | `SoftMemoryLimitMB` (64–8192, default 512), `HardMemoryLimitMB` (128–16384, default 1024; must exceed `SoftMemoryLimitMB`, else soft + 128 with a Warn), `EditorTimeBudgetMs` (100–60000, default 2000; unused by the runtime), `RuntimeTimeBudgetMs` (0 = disabled, or 100–600000; default 10000; the Dist runtime always uses 0) |

```json
{
  "Format": "GameManifest",
  "Version": 1,
  "Name": "Tetris",
  "Company": "DefaultCompany",
  "GameVersion": "1.0.0",
  "Identifier": "com.defaultcompany.tetris",
  "EngineVersion": "1.0.0",
  "PakFormatVersion": 1,
  "SmokeTestSeed": 1,
  "StartupScene": "Scenes/Main.scene",
  "BuildScenes": ["Scenes/Main.scene", "Scenes/GameOver.scene"],
  "Paks": ["Basalt.pak", "Tetris.pak"],
  "Window": { "Title": "Tetris", "Width": 720, "Height": 900, "Fullscreen": false, "Resizable": true },
  "Input": {
    "Actions": [
      { "Name": "MoveLeft", "Bindings": [ { "Type": "Key", "Key": "Left" }, { "Type": "Key", "Key": "A" },
                                           { "Type": "GamepadButton", "Button": "DPadLeft" },
                                           { "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": -0.5 } ] },
      { "Name": "HardDrop", "Bindings": [ { "Type": "Key", "Key": "Space" }, { "Type": "GamepadButton", "Button": "A" } ] }
    ]
  },
  "Physics": { "FixedRate": 60, "MaxFixedStepsPerFrame": 5, "Gravity": [0, -9.81, 0],
               "Layers": ["Default", "Static", "Blocks"],
               "Collisions": { "Default": ["Default", "Static", "Blocks"], "Static": ["Default", "Blocks"], "Blocks": ["Default", "Static"] },
               "MaxBodies": 65536, "MaxBodyPairs": 65536, "MaxContactConstraints": 10240, "TempAllocatorMB": 16, "WorkerThreads": -1 },
  "Rendering": { "Quality": "Medium", "VSync": true, "RenderScale": 1.0, "MaxShadowedPointLights": 4 },
  "Audio": { "MasterVolume": 1.0, "MusicVolume": 0.8, "SFXVolume": 1.0, "SampleRate": 48000, "MaxOneShotVoices": 64, "MuteWhenUnfocused": true },
  "Scripting": { "SoftMemoryLimitMB": 512, "HardMemoryLimitMB": 1024, "EditorTimeBudgetMs": 2000, "RuntimeTimeBudgetMs": 10000 }
}
```

The runtime validates `game.json` with the same rules as the project loader (10 §10.2.2: no silent clamping). Any violation is a fatal startup error: dialog D10, exit code 3 (§12.5.2).

## 12.5 Runtime startup and shutdown

### 12.5.1 Command line

The runtime's options, their defaults, which ones exist in Dist, and the exit codes are defined in **[01-Architecture.md §1.9.2–§1.9.3](01-Architecture.md)**. This chapter does not repeat them. Points the exporter and packaging depend on:
- `--game-dir <dir>` replaces the base directory of step 2 below. The exporter's smoke test does not pass it: it runs the packaged executable, so the default (the executable's directory, or `Contents/Resources` on macOS) is what gets tested.
- `--windowed` and `--fullscreen` override `Window.Fullscreen` and are mutually exclusive. `--size` overrides `Window.Width`/`Height`.
- `--null-gpu` (logic-only run, requires `--headless`) does not exist in Dist, and the exporter never uses it. The packaged smoke test always runs the real GPU path.
- `--vk-validation` is accepted by the Dist runtime only together with `--smoke-test`, which is how the exporter runs it (§12.6). If the layers are not installed: Warn `"Vulkan validation layers not available"` and continue.
- **Usage errors** (unknown option, malformed value, a broken cross-option rule) print `error: <problem>` plus the usage text and exit with **2**. In the Windows Dist runtime, which has no console, the text goes to the parent console via `AttachConsole(ATTACH_PARENT_PROCESS)`. If that fails (launched from Explorer), it is shown in a message box titled `"<Name>"`.

### 12.5.2 Startup sequence (`RuntimeApp.cpp`, `main`)

| Step | Action | On failure |
|---|---|---|
| 1 | Parse the command line (01 §1.9.2) | usage error, exit **2** (§12.5.1) |
| 2 | Determine the base directory: `--game-dir` if given; else the executable's directory (Windows, Linux) or `Contents/Resources` (macOS, via `_NSGetExecutablePath` + `../Resources`) | — (`--game-dir` existence is checked in step 1) |
| 3 | Read and validate `<base>/game.json` | dialog **D10**, exit **3** |
| 4 | Initialise logging. `user://` = `%LOCALAPPDATA%\<Company>\<Name>\` (Windows), `~/Library/Application Support/<Company>/<Name>/` (macOS), `${XDG_DATA_HOME:-~/.local/share}/<Company>/<Name>/` (Linux). The first record is Info `"<Name> <GameVersion> (engine <EngineVersion>, <Platform>, <Config>)"`. | If the log directory can't be created, log to stderr only, Warn |
| 5 | Install the crash handler (03 §3.3) | — |
| 6 | Mount each pak in `Paks` from `<base>` into the VFS (`Basalt.pak` → `engine://`, the game pak → `assets://`), and check `PakFormatVersion` | dialog **D11**, exit **3** |
| 7 | Create the window (`GlfwWindow`), unless headless | dialog **D12**, exit **3** |
| 8 | Create the `GraphicsDevice` | dialog **D12**, exit **3** |
| 9 | Initialise the `AudioEngine` | not fatal: Warn `"Audio device unavailable: <error>; continuing without sound"`, then headless audio |
| 10 | Create the `RuntimeAssetManager` over the mounted paks; `BuiltinAssets::Register` | dialog **D11**, exit **3** |
| 11 | Create the `RuntimeSession`: load `StartupScene`, `PreloadDependencies`, `OnRuntimeStart` | dialog **D13**, exit **3** |
| 12 | Main loop (01 §1.6) until the window closes, `Application.Quit()` is called, or the smoke-test frame count is reached | — |
| 13 | Shutdown in reverse: `RuntimeSession` (`OnRuntimeStop`), asset manager, audio, device (`waitForIdle` first), window, VFS, logging (flush) | — |

Exit codes follow 01 §1.9.3: **0** after a normal shutdown or a passed smoke test; **1** after a failed smoke test; **2** for a usage error; **3** for any fatal startup error (D10–D13). A crash re-raises, so its exit code is the platform's (01 §1.9.3); D3 is shown first unless headless.

> **Implementation note.** Steps 6 and 7 are in the other order in the runtime: `Application` owns the window and
> creates it before the layer stack exists, so the paks are mounted after it, not before. Nothing else changes -- a
> missing pak is still D11 and exit 3 -- and a headless run has no window to flash. Taking the window out of
> `Application` to follow the table exactly would touch every host in the engine, which is not worth it for the
> ordering of two lines at startup.

**Dialogs:**
- Windows: `MessageBoxW` with `MB_OK | MB_ICONERROR`.
- macOS: `NSAlert` with the critical style, in `Platform/MacOS/MacDialogs.mm`.
- Linux: run `zenity --error --title=<t> --text=<m>` if found on `PATH`, else `kdialog --error <m> --title <t>`, else stderr only.
- In `--headless` or `--smoke-test` mode no dialog is shown: the same text goes to stderr.
- The title is always `"<Name> cannot start"`, except for D3.

| Id | Message text |
|---|---|
| D10 | `The game's configuration file (game.json) is missing or damaged.\n\nPlease reinstall the game.\n\nDetails: <error>` |
| D11 | `The game data file '<file>' is missing or damaged.\n\nPlease reinstall the game.\n\nDetails: <error>\nLog: <log path>` |
| D12 | `No compatible graphics device was found.\n\nThis game needs a GPU that supports Vulkan 1.3 and an up-to-date graphics driver.\n\nDetails: <error>\nLog: <log path>` |
| D13 | `The game failed to load its first scene.\n\nDetails: <error>\nLog: <log path>` |
| D3 | title `"<Name> has stopped"`: `<Name> stopped because of an unexpected error.\n\nA crash report was saved to:\n<crash file path>` (shown by the crash handler, which then re-raises) |

## 12.6 Smoke test

`--smoke-test N` turns on deterministic mode (03 §3.7) and counts frames. The exporter runs:

```
<package executable> --headless --smoke-test <SmokeTestFrames> --vk-validation --log-file <staging>/smoke.log
```

The process timeout is `max(60 s, N × 0.2 s)`. On timeout the exporter kills the process, and the result is failed with `"timed out after <t> s"`.

**The run passes if and only if all of these hold:**
1. Startup (steps 1–11) completed.
2. Either N frames ran, or the game called `Application.Quit()` earlier.
3. The error-counter sink saw **0** records of level Error or Critical across all tags. That includes `Vulkan` validation, `Script` errors and `Asset` errors.
4. No script instance is faulted at exit.
5. The process exited normally (no crash handler).

At exit the runtime prints exactly one line to stdout and the log:
- `SMOKE TEST PASSED frames=<n> seconds=<s>`, with exit code 0;
- or `SMOKE TEST FAILED frames=<n> errors=<e> faulted=<f> first="<first error message>"`, with exit code 1.

Deterministic mode seeds `Random`/`math.random` with `Settings.Test.Seed` (int, default 1). `Settings.Test` is not in `game.json`, so `WriteGameManifest` passes the seed separately: it is written as the top-level `game.json` key `SmokeTestSeed` (int, the project's `Settings.Test.Seed`), read only when `--smoke-test` is given.

The exporter puts that line into `SmokeTestResult.Summary` and the last 200 lines of `smoke.log` into `LogTail`. `smoke.log` is deleted from the package before `Finalize`.

## 12.7 Versioning

- `game.json` records `EngineVersion` and `PakFormatVersion`, and each pak header records its format version (04 §4.6.3).
- At startup (step 6), a pak whose format version differs from the runtime's gives D11 with `Details: "Pak format <a> is not supported by this runtime (expects <b>)"`.
- Exports always use a runtime of the same engine version (E011), so this only happens if files from different exports are mixed by hand.
