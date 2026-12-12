---
name: add-rpc-command
description: Use when adding or changing an editor JSON-RPC command (and therefore an basaltctl subcommand and MCP tool).
status: planned
---

# Add an RPC command

1. **Spec first.** Add the command to Docs/design/11-AgentControl.md §11.4: method name
   (`namespace.verb`), params with types, defaults and ranges, the result, error codes, whether it
   mutates, and an example request/response.
2. **Handler.** One file per namespace: `Editor/Source/Editor/Rpc/Handlers/<Namespace>Handlers.cpp`.
   Register the command in the command registry with its method name, description, params schema,
   result schema, flags and handler (Docs/design/11-AgentControl.md §11.2.4).
3. **Schemas** are JSON Schema 2020-12 and reject unknown params (`additionalProperties` false).
4. **Mutations** go through an `EditorCommand` executed by the editor context, and the result
   includes `UndoIndex`. Never mutate the scene directly from a handler.
5. **Errors** use the codes in §11.3. Validation errors put field paths in `data.Errors`.
6. **Long work** (more than one frame) returns `{ JobID }` and runs as a job.
7. **Tests.** Add `Rpc: <method> succeeds` and `Rpc: <method> rejects invalid params` to
   `Tests/Editor/Rpc/<Namespace>CommandsTests.cpp`.
8. The `basaltctl` subcommand, MCP tool and `Docs/AgentCommands.md` are generated. Rebuild and
   commit `Docs/AgentCommands.md`.
9. If agents will commonly use the command, add it to `Docs/AgentGuide.md` and the `drive-editor` skill.

## Done when
`BasaltEditorTests` passes, including the RPC coverage gate.
