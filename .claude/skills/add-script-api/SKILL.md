---
name: add-script-api
description: Use when adding or changing Lua scripting API functions, methods, modules or callbacks.
status: planned
---

# Add Lua API

1. **Spec first.** Add or modify the entry in Docs/design/09-Scripting.md §9.6: signature,
   parameter types and units (degrees, metres, seconds), defaults, valid ranges, return value,
   error behaviour and a usage example.
2. **Binding file.** One file per module: `Basalt/Source/Basalt/Scripting/Bindings/<Module>Bindings.cpp`.
   Its registration function is called from the script engine's binding registration
   (Docs/design/09-Scripting.md §9.5).
3. **Register through the registry.** Every function, method, field and callback is registered in
   the script API registry with its module, name, kind, signature and doc string. Never bind
   directly through sol2: unregistered functions escape the docs and the coverage gate.
4. **Error conventions:**
   - wrong argument types or a destroyed entity raise a Lua error with a message naming the
     function and the argument;
   - "not found" results return `nil`;
   - never return error codes as numbers.
5. **Angles** are degrees at the API boundary; convert to radians inside. Vectors are returned by
   value (copies).
6. **Main thread only.** Bindings never block and never start threads.
7. **Tests:**
   - call the function with valid and invalid arguments in the module's FeatureTest file
     `Tests/Projects/FeatureTest/Tests/<Module>.test.lua`;
   - add C++ tests for tricky semantics in `Tests/Basalt/Scripting/`.
8. Rebuild and commit the regenerated `Docs/ScriptingAPI.md` and the LuaLS stubs.

## Done when
The FeatureTest runner passes with `--coverage`.
