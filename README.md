# Basalt

A production-grade, simple 3D game engine in C++20/CMake for Windows 10/11 (x64), macOS 13+ (Apple
Silicon) and Ubuntu 24.04+ (x64): NVRHI over Vulkan, Jolt physics, miniaudio, Lua 5.4 scripting, a
standalone editor that AI agents fully control over JSON-RPC, and one-command export of a
distributable game.

- **Design specification:** [DESIGN.md](DESIGN.md) (index) and [Docs/design/](Docs/design/)
- **Developer/agent guide:** [AGENTS.md](AGENTS.md)

## Quick build

Prerequisites: CMake ≥ 3.30, Ninja, Git, Python 3.10+, and the LunarG Vulkan SDK at the version in
`Tools/ci/versions.env` (it provides DXC, the validation layers and, on macOS, MoltenVK).

```sh
cmake --preset debug          # or: release, dist, asan
cmake --build --preset debug
ctest --preset debug -L Unit  # fast CPU-only tests
```

Binaries land in `build/<preset>/bin/`. The first configure downloads all dependencies into
`build/_deps` (pinned commits); add `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` to work offline
afterwards.

## Running tests

```sh
Tools/run_all_tests.sh            # macOS/Linux: every layer, in CI order
Tools/run_all_tests.ps1           # Windows (PowerShell 7)
```

GPU tests need a Vulkan device; Mesa lavapipe is enough (`mesa-vulkan-drivers` on Ubuntu).

## Licence

MIT — see [LICENSE](LICENSE). Third-party dependencies and their licences are listed in
[Docs/ThirdParty.md](Docs/ThirdParty.md).