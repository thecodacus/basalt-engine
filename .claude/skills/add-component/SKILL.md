---
name: add-component
description: Use when adding a new ECS component or adding/changing fields of an existing component.
status: active
---

# Add or change a component

Every step is required. The coverage gates fail the build if one is missing.

1. **Spec first.** Add or modify the row in Docs/design/05-ECS-Scene.md §5.2: every field with
   its type, unit, default, range and description.
2. **Struct.** Add it to `Basalt/Source/Basalt/Scene/Components.h`: PascalCase public fields with
   default member initialisers, and a unit comment on each field that has a unit.
3. **Reflection.** Describe the component and every field to the reflection system
   (Docs/design/03-CoreSystems.md §3.10), with the flags and the range and tooltip metadata from
   the spec table. Register it in the engine's component registration function, in
   `Basalt/Source/Basalt/Scene/ComponentRegistration.cpp`.
4. **Test values.** Give every serialized field a non-default test value in the registry's test values (Docs/design/03-CoreSystems.md §3.10).
5. **Runtime hooks.** If the component owns runtime state (physics body, sound, script instance),
   give its descriptor the added, removed and changed hooks, create the state at runtime start, and
   release it in the destroy flush (Docs/design/05-ECS-Scene.md §5.7).
6. **Render extraction.** If the component is visible, extend render-scene extraction
   (Docs/design/06-Renderer.md §6.4.4).
7. **Inspector.** The generic reflection inspector shows it automatically. Add a custom widget in
   `Editor/Source/Editor/Panels/ComponentEditors/` only if a field needs a special control.
8. **Lua.** Fields are bound automatically from reflection. If the component has behaviour
   (methods), follow the `add-script-api` skill.
9. **FeatureTest.** Add the component, with non-default values for every field, to an entity in
   `Tests/Projects/FeatureTest/Scenes/AllFeatures.scene`. Call every new method from
   `Components.test.lua` or a module test file.
10. **Tests.** The serialization round-trip test runs automatically. Add behaviour tests to the
    system's test file and list them in Docs/design/13-Testing.md §13.3.
11. **Docs.** Rebuild. `Docs/ScriptingAPI.md`, the LuaLS stubs and `Docs/AgentCommands.md` (the
    component schemas) regenerate. Commit them.
12. **Migration.** If you renamed or removed a serialized field, bump the scene format version
    and register a migration in `Basalt/Source/Basalt/Serialization/Migrations.cpp` with a test.

## Done when
`Tools/run_all_tests.sh` passes, including both coverage gates.
