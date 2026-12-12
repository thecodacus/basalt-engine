---
name: code-review
description: Use before every commit to review your own diff against the project's quality bar; also when asked to review someone else's change.
status: active
---

# Code review checklist

Run `git diff --staged` (or the PR diff) and check every item. Fix findings before committing.

## Correctness
- [ ] The change does what the spec says (Docs/design). Any divergence is reflected in the spec.
- [ ] Every new code path is covered by a test that would fail without the change.
- [ ] Error handling: external failures return `Result` errors with useful messages; asserts are
      used only for programmer errors; nothing asserts on user or agent input.
- [ ] Missing assets and invalid handles fall back gracefully (error asset plus one warning).
- [ ] No use of component references across frames or after adding components.

## Lifetime and threading
- [ ] Ownership is clear (`Scope` by default, `Ref` only for shared, raw pointers non-owning and
      commented).
- [ ] No ECS, Lua, ImGui or NVRHI command-list access off the main thread.
- [ ] Mutex-guarded members are commented; no detached threads.

## Engine rules
- [ ] `Basalt/` includes nothing from `Editor/` (`Tools/check_includes.py`).
- [ ] Editor mutations go through `EditorCommand`.
- [ ] New components, Lua API and RPC commands are registered through the registries and
      appear in FeatureTest and the RPC tests (coverage gates).
- [ ] Generated docs (`Docs/ScriptingAPI.md`, `Docs/AgentCommands.md`) are regenerated, not hand-edited.

## Style (Docs/design/14-CodeStyle.md)
- [ ] clang-format clean; clang-tidy clean on changed files.
- [ ] Naming, includes, casts, `[[nodiscard]]`, `explicit` and `override` are correct.
- [ ] Unit comments on public fields with units; every TODO has an issue number.

## Performance
- [ ] No heap allocation per entity per frame in hot paths (use the frame allocator).
- [ ] `BS_PROFILE_FUNCTION()` on per-frame functions.

## Hygiene
- [ ] No debug leftovers (commented-out code, temporary logs, `#if 0`).
- [ ] No files over 5 MB, and no `build/`, `Cache/` or `.basalt/` content.
- [ ] `AGENTS.md` and the skills are updated if a workflow changed.
- [ ] The commit message follows the format in `AGENTS.md` §4.

## Verify
- [ ] `Tools/run_all_tests.sh` passed after the last edit.
