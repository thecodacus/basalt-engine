---
name: build
description: Use when configuring, building, or fixing a broken build of the engine (CMake, dependencies, shaders, platform toolchains).
status: active
---

# Build the engine

1. Check prerequisites:
   - `cmake --version` must be at least 3.30;
   - `echo $VULKAN_SDK` (or `$env:VULKAN_SDK` in PowerShell) must be non-empty;
   - `dxc --version` must work.

   If any check fails, see "Fixes" below.
2. Configure with `cmake --preset <debug|release|dist|asan>`. The first run downloads the
   dependencies into `build/_deps` (pinned commits from `cmake/Dependencies.cmake`).
3. Build with `cmake --build --preset <preset>`. Shaders build first (target `BasaltShaders`).
4. Binaries are in `build/<preset>/bin/`.

## Fixes
- "Could NOT find Vulkan": install the LunarG SDK at the version in `Tools/ci/versions.env`;
  on macOS/Linux, `source <sdk>/setup-env.sh`.
- ShaderMake error `dxc: command not found`: add `$VULKAN_SDK/bin` to `PATH`.
- HLSL compile error: the message gives `file(line,col)`. Fix the shader. Never add `-Wno-*` to
  `Shaders.cfg`.
- Warning-as-error in first-party code: fix the code. Never lower the warning level.
- A dependency failed to download: retry once. If it fails again, check `cmake/Dependencies.cmake`
  for a typo in `GIT_TAG`. Never switch a pin to a branch name.
- Changing a dependency version: follow Docs/design/02-RepoAndBuild.md §2.3 (licence check,
  `Docs/ThirdParty.md` entry, full CI run). The `GIT_TAG` is always a full 40-character SHA with
  the release tag in a comment.
- Linux link errors mentioning X11/Wayland: install the packages from Docs/design/02-RepoAndBuild.md §2.4.

## Done when
`cmake --build --preset debug` and `--preset release` both finish with zero warnings.
