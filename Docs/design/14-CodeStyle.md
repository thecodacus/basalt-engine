# 14 — Code Style

The requirement is to match **Hazel's** conventions. Hazel's naming guide is at `https://docs.hazelengine.com/HazelForEngineers/DeveloperGuide#naming`.

This chapter is the complete style contract:
- every rule a reviewer checks;
- the exact configuration files that enforce the mechanical part: `.clang-format`, `.clang-tidy`, `.editorconfig` and `.gitattributes`.

When a rule here and a tool disagree, this chapter wins, and the tool configuration is fixed in the same PR.

> **Source note:** the Hazel docs page did not load from this machine while the spec was written; it timed out repeatedly. The rules below come from Hazel's public source on GitHub: `Renderer2D.cpp`, `Base.h`, `Application.h`, `Components.h` and `Log.h` under `Hazel/src/Hazel/`, plus the repository's `.editorconfig`.
>
> Where Hazel's own code is inconsistent, or says nothing, this spec picks one rule and marks it **(project rule)**.
>
> **M0.2 re-check (2026-12-12):** the official page `https://docs.hazelengine.com/HazelForEngineers/DeveloperGuide#naming` was attempted again and still times out (Open Question Q13). The re-check was therefore done against Hazel's current `master` (`1feb705`, 2023-10-27), cloned from GitHub. Every rule was checked against that source: PascalCase namespaces/types/functions, `OnX` callbacks, `m_` members, PascalCase public struct fields, `HZ_`-style macro prefix with the `BIT(x)` exception, `Scope`/`Ref` ownership aliases, `std::hash` specialisation for `UUID`, and the tab/LF/final-newline `.editorconfig` — all **same** as the rules below. Hazel's `.editorconfig` has no `charset`, `indent_size`, `tab_width` or trailing-whitespace settings; those additions in §14.6.3 stay marked as project rules. **No rule changed; none adopted.**

## 14.1 Naming

### 14.1.1 C++

| Element | Rule | Example |
|---|---|---|
| Namespaces | PascalCase. One engine namespace `Basalt`. Nested namespaces are allowed only for `Basalt::Utils` (free helper functions), `Basalt::Math`, `Basalt::UI` and `Basalt::Testing`. | `namespace Basalt {` |
| Classes, structs, unions | PascalCase noun | `class SceneRenderer`, `struct QuadVertex` |
| Type aliases | PascalCase, declared with `using` (never `typedef`) | `using AssetHandle = UUID;` |
| Functions and methods | PascalCase, starting with a verb | `void BeginScene(const Camera& camera)`, `Ref<Texture2D> LoadTexture(...)` |
| Getters / setters | `GetX()` / `SetX(value)` | `GetWindow()`, `SetVSync(bool enabled)` |
| Boolean queries | `IsX()`, `HasX()`, `CanX()` or `ShouldX()` **(project rule; Hazel mostly uses `Get`)** | `IsRunning()`, `HasComponent<T>()` |
| Event handlers and callbacks | `OnX` | `OnUpdate`, `OnEvent`, `OnWindowResize` |
| Private and protected data members of classes | `m_` + PascalCase | `m_Specification`, `m_Running` |
| Public data members of plain structs (components, specifications, POD data) | PascalCase, no prefix | `glm::vec3 Translation;`, `bool Primary = true;` |
| Static data members and file-scope `static` variables | `s_` + PascalCase | `static Application* s_Instance;`, `static Renderer2DData s_Data;` |
| Non-static global variables | `g_` + PascalCase **(project rule)**. Avoid them; each needs a reviewer-approved reason in a comment. | `g_AssertHandler` |
| Local variables and parameters | camelCase | `uint32_t quadCount`, `const glm::vec4& color` |
| Out-parameters | camelCase starting with `out` **(project rule)** | `void GetBounds(AABB& outBounds)` |
| `static constexpr` / `static const` class members, and namespace-scope `constexpr` | PascalCase | `static constexpr uint32_t MaxQuads = 20000;` |
| Local `constexpr` and local `const` | camelCase | `constexpr size_t quadVertexCount = 4;` |
| Enums | **always `enum class`**; type and values PascalCase. An explicit underlying type is required when the enum is serialized, bit-packed or stored in GPU data. | `enum class BodyType : uint8_t { Static = 0, Dynamic, Kinematic };` |
| Bit-flag enums | `enum class` + `BS_DEFINE_ENUM_FLAG_OPERATORS(Type)` (defined in `Core/Base.h`); value names are PascalCase; `None = 0` is always the first value | `FieldFlags::Serialize \| FieldFlags::EditorVisible` |
| Macros | `BS_` + UPPER_SNAKE_CASE. The only exception is `BIT(x)`. | `BS_CORE_ASSERT`, `BS_PROFILE_FUNCTION` |
| Template parameters | `T`, `U`; or PascalCase descriptive names; packs are `Args` or `TArgs` | `template<typename T, typename... Args>` |
| Concepts (C++20) | PascalCase adjective or noun | `template<typename T> concept Component = ...;` |
| Files | PascalCase, matching the main class; extensions `.h` / `.cpp` | `SceneRenderer.h`, `SceneRenderer.cpp` |
| Precompiled header | lowercase | `bspch.h`, `bspch.cpp` |
| Test files | `<Class>Tests.cpp` | `SceneSerializerTests.cpp` |

### 14.1.2 Other languages and formats

| Element | Rule | Example |
|---|---|---|
| HLSL files | PascalCase `.hlsl`; shared include files `.hlsli` | `ForwardLit.hlsl`, `Common.hlsli` |
| HLSL entry points | `<Pass><Stage>` with Stage ∈ `VS`, `PS`, `CS` | `ForwardLitPS`, `GTAOMainCS` |
| HLSL structs, constant-buffer members, functions | PascalCase | `struct ViewConstants { float4x4 ViewProjection; }`, `float3 EvaluateBRDF(...)` |
| HLSL locals and parameters | camelCase | `float3 normalWS` |
| HLSL space suffixes | `WS` world, `VS` view, `CS` clip, `TS` tangent, `LS` light, `SS` screen | `positionWS`, `normalVS` |
| Lua engine API (bound from C++) | modules, functions, methods and properties PascalCase | `Physics.Raycast(...)`, `e.Transform.Translation` |
| Lua game code (engine samples, FeatureTest, templates) | script classes PascalCase; locals and instance fields camelCase; callbacks `OnX`; constants UPPER_SNAKE_CASE at file scope | `local Board = {}`, `self.dropTimer`, `local GRID_WIDTH = 10` |
| JSON keys (files and RPC) | PascalCase | `"Translation"`, `"UndoIndex"` |
| RPC methods | `namespace.verb` in lowerCamel | `entity.create`, `play.runFrames` |
| CMake | commands lowercase; target names PascalCase; cache options `BS_` + UPPER_SNAKE; local variables lowercase_snake | `option(BS_BUILD_EDITOR ...)`, `target_link_libraries(Basalt PUBLIC glm)` |
| Python tools | PEP 8 (4 spaces, snake_case functions, PascalCase classes) | `Tools/check_includes.py` |
| Shell / PowerShell | file names `snake_case.sh` / `snake_case.ps1`; `set -euo pipefail` at the top of every bash script; `$ErrorActionPreference = 'Stop'` at the top of every PowerShell script | `Tools/run_all_tests.sh` |

## 14.2 Formatting

All formatting is enforced by `.clang-format` (CI job `format`) and `.editorconfig`. Never hand-format against the tool.

- **Tabs** for indentation, tab width 4, LF line endings, a final newline, and no trailing whitespace (from Hazel's `.editorconfig`; whitespace trimming is a **project rule**).
- **Allman braces:** the opening brace goes on its own line for namespaces, classes, structs, enums with more than one line, functions, lambdas spanning several lines, and control statements.
- **Namespace contents are indented** one level, as in Hazel. Namespaces get no closing comment.
- **Trivial one-line bodies** are allowed for in-class getters, setters and lambdas: `Window& GetWindow() { return *m_Window; }`.
- **Spacing:** one space after the control keywords `if`, `for`, `while`, `switch` and `catch`. No space inside parentheses. No space between a function name and its `(`.
- **Pointer and reference attach to the type:** `Window* window`, `const std::string& name`, `auto& entity`.
- **Column limit:** 140. Long argument lists break with a one-level indent on the continuation line, never aligned to the open parenthesis (`AlignAfterOpenBracket: DontAlign`).
- **Access specifiers** sit at the class's own indentation level.
- **Class member order:** `public` → `protected` → `private`. Inside each section, in this order:
  1. nested types and aliases;
  2. static factory functions;
  3. constructors and destructor;
  4. other methods;
  5. static data;
  6. data members.

  The `friend` declarations and `BS_` reflection macros go at the very end of the class.
- **Braces in control statements:** always used for multi-line bodies. A single-statement `if` without braces is allowed only when the whole statement fits on one line (`if (!entity) return;`) **(project rule)**. `else`, `for` and `while` always use braces.
- **`switch`:** case labels are indented one level inside the switch. Every `switch` over an `enum class` lists all values and has no `default:`, so the compiler warns about missing cases. If a default is genuinely needed, it calls `BS_CORE_ASSERT_NOT_REACHED()`.
- **Blank lines:**
  - one blank line between function definitions;
  - at most one consecutive blank line anywhere;
  - no blank line at the start or end of a block.
- **Initializer lists:** columns are aligned when they are written one row per line, as with Hazel's buffer layouts (`AlignArrayOfStructures: Left`).

A class header therefore reads, in order:
1. `#pragma once`, then the include groups of §14.3.1;
2. `namespace Basalt {`, with its contents indented one tab;
3. each type with its brace on its own line, `public:` first, private methods, then a **second `private:` label** before the data members (Hazel practice, kept);
4. a closing `}` for the namespace with no comment.

Tiny example of brace, indentation and member style:

```cpp
	class SceneCamera
	{
	public:
		bool IsOrthographic() const { return m_ProjectionType == ProjectionType::Orthographic; }
	private:
		ProjectionType m_ProjectionType = ProjectionType::Perspective;
	};
```

## 14.3 Language rules

### 14.3.1 Headers and includes

- `#pragma once` in every header. No include guards.
- **Include order in a `.cpp`**, with one blank line between groups:
  1. `"bspch.h"` (engine and editor sources; tests and tools don't use the PCH);
  2. the file's own header;
  3. other first-party headers (`"Basalt/..."`, `"Editor/..."`), using the full path from `Source/`;
  4. third-party headers in angle brackets (`<glm/...>`, `<nvrhi/...>`);
  5. C++ standard library headers.

  Within a group, includes are sorted case-sensitively. `.clang-format` regroups automatically.
- **Include order in a header:** the same as above without the PCH, and the header has no "own header" group.
- **`<windows.h>` sorts ahead of the Win32 headers that need it.** `dbghelp.h` declares functions using `HANDLE` and the other Win32 types without including `windows.h` itself, so MSVC reports C3646 on the first of them when the order is alphabetical. `.clang-format` gives `<windows.h>` its own include category, which keeps the sort from undoing the order; no `// clang-format off` is needed.
- First-party headers use quotes; third-party and standard headers use angle brackets **(project rule; Hazel is inconsistent)**.
- **Include what you use.** A file includes every header it uses symbols from, and doesn't rely on transitive includes. Exception: the standard and third-party headers in `bspch.h` may be assumed in `.cpp` files.
- **Forward declarations** are preferred in headers whenever only pointers or references are needed.
- Headers never include `bspch.h`.

### 14.3.2 Types, ownership and memory

- Smart pointers are `Ref<T>` / `Scope<T>` / `WeakRef<T>`, created with `CreateRef` / `CreateScope` (Hazel's `Base.h`). The ownership rules are in [03-CoreSystems.md §3.4](03-CoreSystems.md).
- No `new` or `delete` expressions outside allocators. No `malloc` or `free` outside allocators and the Lua `lua_Alloc` function.
- Pass objects as `const T&`. Pass scalars, `glm` vectors and matrices up to `glm::mat4`, handles (`UUID`, `Entity`, `AssetHandle`, `nvrhi::...Handle`) and `std::string_view` by value. Non-const reference parameters are only for out-parameters named `out...`.
- Return values by value. Rely on copy elision and move semantics; never return `const T` by value.
- Prefer `std::string_view` for read-only string parameters that are not stored. Store strings as `std::string`.
- Use `std::span<const T>` for read-only array parameters.
- Fixed-width integers (`uint32_t`, `int64_t`) for sizes in data structures and anything serialized or sent to the GPU. `size_t` for container indices and sizes in local code. Never `long` or `unsigned long`.
- Floating point: `float` by default. Use `double` only for accumulated time and where precision is documented.
- `auto` is used only where:
  - the type is obvious from the right-hand side (`auto mesh = CreateRef<Mesh>(...)`);
  - the type is unspellable (lambdas);
  - it is an iterator.

  Range-for over non-trivial elements uses `const auto&` or `auto&`.
- **Casts:** `static_cast`, `reinterpret_cast` and `const_cast` (the last only to call third-party C APIs). No C-style casts and no functional casts on non-class types **(project rule; Hazel mixes them)**. The compiler enforces this with `-Wold-style-cast` on GCC and Clang ([02-RepoAndBuild.md §2.2.5](02-RepoAndBuild.md)) and clang-tidy's `cppcoreguidelines-pro-type-cstyle-cast` on all code.
- `nullptr` only, never `NULL` or `0`.
- Every single-argument constructor and conversion operator is `explicit` unless implicit conversion is intended and commented.
- Virtual functions in derived classes use `override` (or `final`), never `virtual` again.
- Destructors of polymorphic base classes are `virtual`.
- Mark copy and move operations `= delete` or `= default` explicitly in classes that own resources.
- `const` correctness: methods that don't mutate observable state are `const`. Locals that never change are `const`.
- `[[nodiscard]]` on every function returning `Result<T>`, a resource handle, or a value whose only purpose is to be used (`Create*`, `Find*`, `Try*`).
- `noexcept` on move constructors, move assignments, destructors, and functions guaranteed not to throw that are called in hot paths.
- No `using namespace` in headers. In `.cpp` files, `using namespace` is allowed only for `Basalt` inside tests and `std::literals` inside function bodies.
- File-local functions and variables in `.cpp` files are `static` (Hazel practice), not in anonymous namespaces.
- Lambdas: capture explicitly (`[this, &scene]`). `[=]` and `[&]` are only allowed in lambdas that don't outlive the enclosing scope and are at most 5 lines.
- Exceptions: engine code never throws. `try`/`catch` appears only at third-party boundaries (nlohmann/json parse and access, sol2 calls, `std::filesystem` calls without an `error_code` overload), converting the exception into `Result` or a log error ([03-CoreSystems.md §3.1](03-CoreSystems.md)).
- `std::filesystem` calls use the `std::error_code&` overloads.
- **Paths and strings:** never call `path.string()`, and never construct a `std::filesystem::path` from a `std::string` or `const char*`. Both use the ANSI code page on Windows. Use `FileSystem::ToUtf8(path)` and `FileSystem::FromUtf8(text)` ([03-CoreSystems.md §3.8](03-CoreSystems.md)).
  - clang-tidy 18 has no configurable banned-member check, so this is enforced by the banned-pattern pass of `Tools/check_includes.py`, which fails on the regex `\.string\(\)` in first-party code.
  - A genuine non-path use is suppressed with a trailing `// check-allow: string()` comment, which needs a reviewer's approval.
- **Threading:** no detached `std::thread`. Use `ThreadPool` or `Application::SubmitToMainThread`. Every mutex-protected member is commented with `// Guarded by m_Mutex`.
- **Profiling:** `BS_PROFILE_FUNCTION();` is the first statement of every function that runs at least once per frame or is known to take more than 0.1 ms. `BS_PROFILE_SCOPE("Name")` marks sub-sections.

### 14.3.3 Errors, asserts and logging

- Use `BS_CORE_ASSERT` for programmer errors only (invariants, preconditions inside the engine).
- Use `BS_CORE_VERIFY` for invariants whose violation would corrupt user data even in Dist.
- Never assert on user, agent or file input. Validate it and return a `Result` error ([03-CoreSystems.md §3.1](03-CoreSystems.md)).
- **Code whose only use is an assert does not exist in Dist.** Wrap it in `#if defined(BS_ENABLE_ASSERTS)` rather than leaving it to run and be discarded: the value it computes becomes an unused variable (an error under `-Werror`), and in a hot path the discarded work is real work. A validation routine that is nothing but asserts is guarded whole, definition and call together, so Dist has neither an empty function nor an unused one.
- **Log message style:**
  - start with a capital letter;
  - no trailing period;
  - name what failed and why;
  - put identifiers in single quotes;
  - include the asset path or entity name and UUID when one is involved.

  Example: `BS_CORE_ERROR_TAG("Asset", "Failed to import 'Models/Helmet.glb': {}", error.Message);`
- **Log levels:**
  - `Trace`: per-frame detail (off by default).
  - `Info`: lifecycle events (project opened, export finished).
  - `Warn`: recoverable problems the user should fix (a missing asset that fell back to a default).
  - `Error`: an operation failed.
  - `Critical`: the engine can't continue.
- No `printf`, `std::cout`, `std::cerr` or `std::endl` in engine or editor code. `basaltctl` (which has no engine logger) writes to stdout/stderr with `std::fputs`/`fmt::print`.

## 14.4 Comments

- `//` line comments only. No Doxygen blocks, no `/* */` blocks. The exception is inline default-argument markers in definitions: `float thickness /*= 1.0f*/`.
- Comments explain *why*, constraints, units and ownership; never restate the code.
- Units are commented on every public field and parameter that has a unit and doesn't spell it in its name: `float Range = 10.0f; // metres`.
- Section separators inside long files: `// ---- Physics ----`.
- `// TODO(<handle>): #<issue> <text>` and `// NOTE(<handle>): <text>`, where `<handle>` is the author's GitHub handle (Hazel uses `TODO(Yan)`). A TODO without an issue number fails review **(project rule)**.
- Non-owning raw pointer members carry `// Non-owning`.
- Every public class in a header has a one- to three-line `//` comment above it saying what it is for and which thread may use it.

## 14.5 Engine-specific rules

- No global constructors with side effects. Registration (components, script APIs, RPC commands, importers) is explicit, in `Register*()` functions called from `Application`/`EditorApplication` ([03-CoreSystems.md §3.10](03-CoreSystems.md)).
- No platform `#ifdef`s outside `Basalt/Source/Basalt/Platform/`, `Core/Base.h`, `Core/Assert.h` and the CMake files. Platform macros are `BS_PLATFORM_WINDOWS`, `BS_PLATFORM_MACOS` and `BS_PLATFORM_LINUX`, defined by CMake.
- Build-configuration macros are `BS_DEBUG`, `BS_RELEASE` and `BS_DIST` (exactly one is defined, by CMake). Code tests them with `#if BS_DEBUG` (always defined as 0 or 1), never `#ifdef`.
- `Basalt/` never includes `Editor/` ([01-Architecture.md §1.4](01-Architecture.md)), checked by `Tools/check_includes.py`.
- Every new component, Lua binding and RPC command comes with tests, and the coverage gates ([13-Testing.md §13.6](13-Testing.md)) enforce it.
- **Commit messages:**
  - an imperative subject line of at most 72 characters, without a trailing period, e.g. `Add PCSS blocker search to CSM shadows`;
  - a blank line;
  - a body that explains why;
  - each commit builds and passes tests on its own.

## 14.6 Configuration files (complete settings)

### 14.6.1 `.clang-format`

Targets clang-format 18 (the version in the CI image). The repository file `.clang-format` contains exactly these options (with `Language: Cpp` and `Standard: c++20`), and no others.

**Indentation: tabs (Hazel .editorconfig), width 4**

| Option | Value |
|---|---|
| `UseTab` | `ForContinuationAndIndentation` |
| `IndentWidth` | `4` |
| `TabWidth` | `4` |
| `ContinuationIndentWidth` | `4` |
| `ConstructorInitializerIndentWidth` | `4` |
| `AccessModifierOffset` | `-4` |
| `NamespaceIndentation` | `All` |
| `IndentCaseLabels` | `true` |
| `IndentCaseBlocks` | `false` |
| `IndentGotoLabels` | `false` |
| `IndentPPDirectives` | `None` |
| `IndentWrappedFunctionNames` | `false` |
| `IndentRequiresClause` | `true` |
| `IndentExternBlock` | `NoIndent` |
| `LambdaBodyIndentation` | `Signature` |

**Braces: Allman**

| Option | Value |
|---|---|
| `BreakBeforeBraces` | `Allman` |
| `InsertBraces` | `false` |
| `RemoveBracesLLVM` | `false` |

**Line length and wrapping**

| Option | Value |
|---|---|
| `ColumnLimit` | `140` |
| `AlignAfterOpenBracket` | `DontAlign` |
| `AllowAllArgumentsOnNextLine` | `true` |
| `AllowAllParametersOfDeclarationOnNextLine` | `true` |
| `BinPackArguments` | `true` |
| `BinPackParameters` | `true` |
| `BreakBeforeBinaryOperators` | `None` |
| `BreakBeforeTernaryOperators` | `true` |
| `BreakStringLiterals` | `false` |
| `BreakConstructorInitializers` | `BeforeColon` |
| `PackConstructorInitializers` | `CurrentLine` |
| `BreakInheritanceList` | `BeforeColon` |
| `AlwaysBreakTemplateDeclarations` | `Yes` |
| `AlwaysBreakAfterReturnType` | `None` |
| `PenaltyReturnTypeOnItsOwnLine` | `1000` |
| `RequiresClausePosition` | `OwnLine` |

**Short forms**

| Option | Value |
|---|---|
| `AllowShortBlocksOnASingleLine` | `Empty` |
| `AllowShortCaseLabelsOnASingleLine` | `false` |
| `AllowShortEnumsOnASingleLine` | `true` |
| `AllowShortFunctionsOnASingleLine` | `InlineOnly` |
| `AllowShortIfStatementsOnASingleLine` | `WithoutElse` |
| `AllowShortLambdasOnASingleLine` | `All` |
| `AllowShortLoopsOnASingleLine` | `false` |

**Alignment**

| Option | Value |
|---|---|
| `AlignArrayOfStructures` | `Left` |
| `AlignConsecutiveAssignments` | `None` |
| `AlignConsecutiveBitFields` | `None` |
| `AlignConsecutiveDeclarations` | `None` |
| `AlignConsecutiveMacros` | `None` |
| `AlignEscapedNewlines` | `Left` |
| `AlignOperands` | `DontAlign` |
| `AlignTrailingComments` | `Kind: Always; OverEmptyLines: 0` |

**Pointers and references attach to the type**

| Option | Value |
|---|---|
| `DerivePointerAlignment` | `false` |
| `PointerAlignment` | `Left` |
| `ReferenceAlignment` | `Pointer` |
| `QualifierAlignment` | `Leave` |

**Spacing**

| Option | Value |
|---|---|
| `Cpp11BracedListStyle` | `false` |
| `SpaceAfterCStyleCast` | `false` |
| `SpaceAfterLogicalNot` | `false` |
| `SpaceAfterTemplateKeyword` | `false` |
| `SpaceAroundPointerQualifiers` | `Default` |
| `SpaceBeforeAssignmentOperators` | `true` |
| `SpaceBeforeCaseColon` | `false` |
| `SpaceBeforeCpp11BracedList` | `false` |
| `SpaceBeforeCtorInitializerColon` | `true` |
| `SpaceBeforeInheritanceColon` | `true` |
| `SpaceBeforeParens` | `ControlStatements` |
| `SpaceBeforeRangeBasedForLoopColon` | `true` |
| `SpaceBeforeSquareBrackets` | `false` |
| `SpaceInEmptyBlock` | `false` |
| `SpacesBeforeTrailingComments` | `1` |
| `SpacesInAngles` | `Never` |
| `SpacesInContainerLiterals` | `false` |
| `SpacesInLineCommentPrefix` | `Minimum: 1; Maximum: -1` |
| `SpacesInParens` | `Never` |
| `SpacesInSquareBrackets` | `false` |

**Blank lines**

| Option | Value |
|---|---|
| `EmptyLineAfterAccessModifier` | `Never` |
| `EmptyLineBeforeAccessModifier` | `LogicalBlock` |
| `KeepEmptyLinesAtTheStartOfBlocks` | `false` |
| `MaxEmptyLinesToKeep` | `1` |
| `SeparateDefinitionBlocks` | `Leave` |

**Namespaces and comments**

| Option | Value |
|---|---|
| `FixNamespaceComments` | `false` |
| `CompactNamespaces` | `false` |
| `ReflowComments` | `false` |

**Includes**

| Option | Value |
|---|---|
| `SortIncludes` | `CaseSensitive` |
| `IncludeBlocks` | `Regroup` |
| `IncludeIsMainRegex` | `(Tests)?$` |
| `IncludeCategories` | see the include-category table below |
| `SortUsingDeclarations` | `LexicographicNumeric` |

**Misc**

| Option | Value |
|---|---|
| `InsertNewlineAtEOF` | `true` |
| `KeepEmptyLinesAtEOF` | `false` |
| `LineEnding` | `LF` |

**Include categories** (`IncludeCategories`, matched in this order; lower priority sorts first):

| Order | Regex | Priority | Meaning |
|---|---|---|---|
| 1 | `^"bspch\.h"$` | -1 | the precompiled header |
| 2 | `^"(Basalt\|Editor\|Runtime\|Testing\|basaltctl)/` | 2 | first-party headers by path |
| 3 | `^"` | 2 | any other quoted header |
| 4 | `^<(glm\|nvrhi\|entt\|Jolt\|sol\|spdlog\|fmt\|nlohmann\|GLFW\|imgui\|ImGuizmo\|httplib\|miniaudio\|cgltf\|stb_\|tinyexr\|zstd\|meshoptimizer\|mikktspace\|doctest\|vulkan\|tracy\|nfd\|lua)` | 3 | listed third-party libraries |
| 5 | `^<.*\.h>$` | 3 | any other `.h` in angle brackets (third-party) |
| 6 | `^<` | 4 | standard library |

### 14.6.2 `.clang-tidy`

Targets clang-tidy 18. In clang-tidy terms, `CamelCase` means PascalCase and `camelBack` means camelCase. The repository file `.clang-tidy` has these settings:

| Setting | Value |
|---|---|
| `Checks` | all checks off (`-*`), then the enabled list below, minus the disabled list |
| `WarningsAsErrors` | `'*'` |
| `HeaderFilterRegex` | `'.*/(Basalt\|Editor\|Runtime)/Source/.*\|.*/Tools/basaltctl/.*'` |
| `FormatStyle` | `file` |

**Enabled checks:** `bugprone-*`, `bugprone-assert-side-effect`, `clang-analyzer-*`, `concurrency-mt-unsafe`, `cppcoreguidelines-avoid-goto`, `cppcoreguidelines-no-malloc`, `cppcoreguidelines-pro-type-cstyle-cast`, `cppcoreguidelines-pro-type-member-init`, `cppcoreguidelines-slicing`, `cppcoreguidelines-virtual-class-destructor`, `misc-definitions-in-headers`, `misc-redundant-expression`, `misc-unused-using-decls`, `misc-unused-parameters`, `modernize-deprecated-headers`, `modernize-loop-convert`, `modernize-make-shared`, `modernize-make-unique`, `modernize-redundant-void-arg`, `modernize-use-emplace`, `modernize-use-equals-default`, `modernize-use-equals-delete`, `modernize-use-nullptr`, `modernize-use-override`, `modernize-use-using`, `performance-*`, `readability-container-size-empty`, `readability-delete-null-pointer`, `readability-identifier-naming`, `readability-misleading-indentation`, `readability-redundant-smartptr-get`, `readability-redundant-string-cstr`, `readability-static-accessed-through-instance`.

**Disabled checks** (removed from the enabled groups): `bugprone-easily-swappable-parameters`, `bugprone-exception-escape`, `bugprone-unchecked-optional-access`, `clang-analyzer-optin.cplusplus.VirtualCall`, `performance-enum-size`.

**Check options:**

| Key | Value |
|---|---|
| `readability-identifier-naming.NamespaceCase` | `CamelCase` |
| `readability-identifier-naming.ClassCase` | `CamelCase` |
| `readability-identifier-naming.StructCase` | `CamelCase` |
| `readability-identifier-naming.UnionCase` | `CamelCase` |
| `readability-identifier-naming.EnumCase` | `CamelCase` |
| `readability-identifier-naming.EnumConstantCase` | `CamelCase` |
| `readability-identifier-naming.TypeAliasCase` | `CamelCase` |
| `readability-identifier-naming.TypedefCase` | `CamelCase` |
| `readability-identifier-naming.TemplateParameterCase` | `CamelCase` |
| `readability-identifier-naming.ConceptCase` | `CamelCase` |
| `readability-identifier-naming.FunctionCase` | `CamelCase` |
| `readability-identifier-naming.MethodCase` | `CamelCase` |
| `readability-identifier-naming.PrivateMemberPrefix` | `m_` |
| `readability-identifier-naming.PrivateMemberCase` | `CamelCase` |
| `readability-identifier-naming.ProtectedMemberPrefix` | `m_` |
| `readability-identifier-naming.ProtectedMemberCase` | `CamelCase` |
| `readability-identifier-naming.PublicMemberCase` | `CamelCase` |
| `readability-identifier-naming.ClassConstantCase` | `CamelCase` |
| `readability-identifier-naming.ClassMemberPrefix` | `s_` |
| `readability-identifier-naming.ClassMemberCase` | `CamelCase` |
| `readability-identifier-naming.StaticVariablePrefix` | `s_` |
| `readability-identifier-naming.StaticVariableCase` | `CamelCase` |
| `readability-identifier-naming.StaticConstantCase` | `CamelCase` |
| `readability-identifier-naming.GlobalConstantCase` | `CamelCase` |
| `readability-identifier-naming.GlobalVariablePrefix` | `g_` |
| `readability-identifier-naming.GlobalVariableCase` | `CamelCase` |
| `readability-identifier-naming.LocalVariableCase` | `camelBack` |
| `readability-identifier-naming.LocalConstantCase` | `camelBack` |
| `readability-identifier-naming.ParameterCase` | `camelBack` |
| `readability-identifier-naming.MacroDefinitionCase` | `UPPER_CASE` |
| `readability-identifier-naming.MacroDefinitionIgnoredRegexp` | `^BIT$` |
| `performance-unnecessary-value-param.AllowedTypes` | `Ref;WeakRef;Entity;UUID;AssetHandle;.*Handle$;.*RefCountPtr$` |
| `misc-unused-parameters.StrictMode` | `false` |
| `bugprone-assert-side-effect.AssertMacros` | `assert,BS_CORE_ASSERT` |
| `bugprone-assert-side-effect.CheckFunctionCalls` | `true` |


`bugprone-assert-side-effect` is configured for `BS_CORE_ASSERT` because its condition is not evaluated in Dist ([03-CoreSystems.md §3.3](03-CoreSystems.md)). `BS_CORE_VERIFY` is deliberately not listed: it evaluates its condition in every configuration.

`readability-identifier-naming` can't tell a public field of a plain struct (PascalCase) from a public field of a class. We use `PublicMemberCase: CamelCase` for both, which fits, because classes have no public data members (§14.2).

**Inline suppressions.** The tree carries two. One is in the Lua `lua_Alloc` function, on the two C calls it makes: the `realloc` and the `free` of the `nsize == 0` path, both of §14.3.2 and [09-Scripting.md §9.3.3](09-Scripting.md). `lua_Alloc` has to hand a real `realloc` to the VM ([09-Scripting.md §9.3.3](09-Scripting.md)), and no container offers those semantics, so the check cannot be satisfied there without changing the contract. The other is the deleter of the EXR pixel buffer in the environment-map importer: tinyexr `LoadEXRFromMemory` allocates with `malloc` and the caller must release it with `free` ([04-AssetSystem.md §2.3.2 and §4.4.3](04-AssetSystem.md)), so the buffer is owned by a `std::unique_ptr` and only the release inside it is a raw `free`. Nothing else may add a suppression without amending this paragraph.

### 14.6.3 `.editorconfig`

The repository file `.editorconfig` has `root = true` and these sections, in this order:

| Section | Settings |
|---|---|
| `[*]` | `charset=utf-8`, `end_of_line=lf`, `insert_final_newline=true`, `trim_trailing_whitespace=true`, `indent_style=tab`, `indent_size=4`, `tab_width=4` |
| `[*.{json,bsproj,scene,prefab,mat,meta,yml,yaml}]` | `indent_style=space`, `indent_size=2` |
| `[*.md]` | `indent_style=space`, `indent_size=2`, `trim_trailing_whitespace=false` |
| `[*.py]` | `indent_style=space`, `indent_size=4` |
| `[*.{sh,ps1}]` | `indent_style=space`, `indent_size=4` |
| `[*.{bat,cmd}]` | `end_of_line=crlf` |

C++, HLSL, Lua and CMake files use the `[*]` defaults (tabs).

### 14.6.4 `.gitattributes`

The repository file `.gitattributes` has these entries, with the catch-all line first:

| Patterns | Attributes |
|---|---|
| `*` | `text=auto eol=lf` |
| `*.bat`, `*.cmd` | `text eol=crlf` |
| `*.bsproj`, `*.scene`, `*.prefab`, `*.mat`, `*.meta`, `*.lua`, `*.hlsl`, `*.hlsli` | `text eol=lf` |
| `*.png`, `*.jpg`, `*.jpeg`, `*.tga`, `*.bmp`, `*.hdr`, `*.exr`, `*.glb`, `*.bin`, `*.wav`, `*.ogg`, `*.mp3`, `*.flac`, `*.ttf`, `*.otf`, `*.ico`, `*.icns`, `*.pak`, `*.spv` | `binary` |

**No Git LFS in 1.0.** The largest committed files are the 1K test HDRIs and the glTF samples. The code-review checklist rejects any newly committed file over 5 MB ([15-AgentsAndSkills.md](15-AgentsAndSkills.md), skill `code-review`), with **one documented exception**: `Tests/Data/glTF/MetalRoughSpheres/MetalRoughSpheres.glb` (11.2 MB). It is the heaviest of the seven sample models of [13-Testing.md §13.3.1](13-Testing.md), it has no smaller equivalent that exercises the same 1.5 M-index path, and fetching it at test time would make the suite depend on the network. No other file may exceed 5 MB, and the exception is re-checked whenever the sample set changes.

### 14.6.5 `.gitignore`

The repository file `.gitignore` has exactly these entries: `/build/`, `/out/`, `/.vs/`, `/.vscode/`, `/.idea/`, `*.user`, `.DS_Store`, `compile_commands.json`, `/Tests/Projects/**/Cache/`, `/Tests/Projects/**/Build/`, `/Tests/Projects/**/.basalt/`, `/Tests/Goldens/CHANGES.md`, `__pycache__/`.

## 14.7 Review checklist (style subset)

The full review checklist lives in the `code-review` skill ([15-AgentsAndSkills.md §15.2](15-AgentsAndSkills.md)). For style it requires:

1. `clang-format` clean.
2. `clang-tidy` clean on changed files.
3. Naming matches §14.1, including the parts tools can't check:
   - `out` prefixes;
   - `Is`/`Has` boolean names;
   - unit comments.
4. Include groups are in order and include-what-you-use holds.
5. No C-style casts, no `new`/`delete`, no `throw`, and no platform `#ifdef` outside `Platform/`.
6. Every new public class has a purpose and thread comment.
7. Every TODO has an issue number.
