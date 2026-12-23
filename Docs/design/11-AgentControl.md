# 11 — AI-Agent Control of the Editor

**Requirement:** an agent asked to "build me a game like Tetris" can do it end to end with no human intervention: create the project, author scenes, prefabs, materials and scripts, play and observe, test, debug, and export. This chapter specifies how, down to every command's parameters.

## 11.1 Interface decision

**Decision:** a single **JSON-RPC 2.0** command API served by the editor, with three thin front-ends over it:

1. **`basaltctl` CLI** (§11.5). Every command can be called from a shell. This is what coding agents that drive tools through a shell use, and it is scriptable in CI.
2. **MCP server mode (`basaltctl mcp`)** (§11.5.6). A stdio Model Context Protocol server that exposes each RPC command as an MCP tool with its JSON Schema, so MCP-capable agents get native, typed tools.
3. **Batch files** (`BasaltEditor --run-batch file.json`, [§10.1.4.2](10-Editor.md)). A list of requests executed headlessly. This is the file-based mode, for reproducible scripted builds.

**Why this combination:**
- RPC gives typed requests and responses, errors with codes, and low latency against a *running* editor that keeps the asset cache, the scene and the play session warm.
- A file-based-only interface would restart the editor on every action and could not observe a running game.
- A CLI-only interface would reload the project on every call.

One `CommandRegistry` with JSON Schemas feeds all three front-ends and the generated reference `Docs/AgentCommands.md`, so they can't drift.

**Same rules as humans.** Every undoable mutation executes as an `EditorCommand` ([§10.4](10-Editor.md)) on the main thread, between frames. The agent sees exactly what a human would, and a human can undo agent actions.

## 11.2 Transport and session

### 11.2.1 Components and threads

All types below live in `Editor/Source/Editor/Rpc/`, namespace `Basalt`. JSON values are `nlohmann::json`.

**`RpcCommandInfo`** — the static description of one command:

| Field | Type | Meaning |
|---|---|---|
| `Method` | string | e.g. `"entity.create"` |
| `Description` | string | one sentence, shown in the docs and in MCP |
| `ParamsSchema` | JSON | JSON Schema draft 2020-12, `"type": "object"`, `"additionalProperties": false` |
| `ResultSchema` | JSON | JSON Schema of the result |
| `Example` | JSON | `{ "Params": {...}, "Result": {...} }`: the example shown for the command in §11.4; rendered into `Docs/AgentCommands.md` by `--generate-docs` ([§10.1.4](10-Editor.md)). Required for every command. |
| `Flags` | `RpcCommandFlags` (bit set) | `Mutating`, `Undoable`, `RequiresProject`, `EditOnly`, `RequiresPlay`, `FrameSpanning`, `ReturnsJob`, `AllowedInAtomicBatch` (legend §11.3.6) |

**Handlers.** A handler is a callable taking `(EditorContext&, const json& params)` (params already schema-validated) and returning an **`RpcHandlerResult`**:

| Field | Type | Meaning |
|---|---|---|
| `Status` | `RpcStatus` (`Completed` = 0, `Pending`) | default `Completed` |
| `Value` | `Result<json>` | the result or error; valid when `Completed` |
| `Continuation` | callable `(EditorContext&)` → optional `Result<json>` | set when `Pending`; called once per frame by `UpdateContinuations`; an empty optional means "still pending" |

**`CommandRegistry`** (`EditorContext::Commands`) — all commands, registered at start-up and immutable afterwards:

| Operation | Inputs | Output | Behaviour |
|---|---|---|---|
| `Register` | `RpcCommandInfo`, handler | — | start-up only; asserts on a duplicate `Method` |
| `Find` | method name | pointer to `RpcCommandInfo`, or null | |
| `FindHandler` | method name | pointer to the handler, or null | |
| `List` | optional namespace filter (e.g. `"entity"`) | list of `RpcCommandInfo` pointers | sorted by method |
| `RecordCall` | method name, success flag | — | per-method success/failure counters used by test coverage |

**`RpcServerSpecification`:**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Port` | optional uint16 | empty = ephemeral port | |
| `Token` | string | — | 32 lowercase hex chars (§11.2.2) |
| `Dispatcher` | non-owning pointer to `RpcDispatcher` | null | |
| `Registry` | non-owning pointer to `CommandRegistry` | null | used for schema validation |

**`RpcServer`** — the HTTP front of the RPC API. Owned by `EditorLayer`. State: an `httplib::Server`, the listen thread, an atomic "shutting down" flag and the bound port.

| Operation | Inputs | Output | Behaviour |
|---|---|---|---|
| `Start` | `RpcServerSpecification` | `Result<uint16_t>`: the actual port | the steps below; failure → `IoError` (port in use, bind failed) and the editor exits 3 |
| `BeginShutdown` | — | — | from now on every request gets `−32009 Busy` with `data.Reason = "ShuttingDown"` |
| `Stop` | — | — | `httplib::Server::stop()`, then joins the listen thread; idempotent |
| `GetPort` | — | uint16 | |

**`RpcDispatcher`** — hands requests from HTTP threads to the main thread. Owned by `EditorLayer`.

| Operation | Thread | Inputs | Output | Behaviour |
|---|---|---|---|---|
| `Enqueue` | HTTP worker (thread-safe, mutex) | `PendingRequest` | `std::future` of the full JSON-RPC response object | appends to the FIFO queue |
| `ProcessQueue` | main, §10.1.1 step 1 | — | — | §11.2.4 |
| `UpdateContinuations` | main, §10.1.1 step 6 | — | — | §11.2.4 |
| `SetPaused` | main | bool | — | the Agent Activity "Pause agent" toggle (§11.2.4) |
| `CancelAll` | main | RPC error code, message | — | answers every queued and pending request with that error (shutdown; play stop for play-context requests) |

**`PendingRequest`** (moved into the queue):

| Field | Type | Meaning |
|---|---|---|
| `Id` | JSON | the JSON-RPC id (number or string) |
| `Method` | string | |
| `Params` | JSON | already schema-validated |
| `Deadline` | steady-clock time point | now + `_timeoutMs` (§11.2.4) |
| `ClientName` | string | from the `User-Agent` header; shown in Agent Activity |
| `Response` | promise of JSON | fulfilled with the full JSON-RPC response object |
| `Cancelled` | shared atomic bool | set by the HTTP thread when the deadline passes |

**`RpcServer::Start` with cpp-httplib** (API verified against: cpp-httplib `v0.70.0` (`1f59c57`), the version pinned in [§2.3](02-RepoAndBuild.md)):
1. Set `httplib::Server::new_task_queue` to a factory returning `new httplib::ThreadPool(2)`: 2 worker threads.
2. `set_payload_max_length(64 MiB)`.
3. `set_pre_routing_handler(...)`: runs the checks of §11.2.2/§11.2.3 in this order: path and method, `Host`, `Origin`, `Authorization`, `Content-Type`, shutting down. A failing check fills the response and returns `httplib::Server::HandlerResponse::Handled`; otherwise it returns `Unhandled`.
4. `Post("/rpc", handler)`: the JSON-RPC handler (parse, validate, `Enqueue`, wait for the future until the deadline, respond).
5. Bind to `127.0.0.1`: with no port, `bind_to_any_port("127.0.0.1")` (returns the port, −1 = failure); with a port, `bind_to_port("127.0.0.1", port)` (false = failure).
6. Start the listen thread running `listen_after_bind()`, then call `wait_until_ready()` on the calling thread before returning the port.

**NOTE (implementation, M10.1):** the server sets its own socket options: `SO_REUSEADDR` and `TCP_NODELAY`, and *not* `SO_REUSEPORT`. cpp-httplib's default is `SO_REUSEPORT` on Linux, which lets a second editor bind a port the first one already owns and have the kernel share it between the two, so step 5's "in use" could never happen and the exit code of §11.2.2 would be unreachable. With `SO_REUSEADDR` alone a port left in `TIME_WAIT` by the previous editor is still reusable, and a port another process listens on is a bind failure.

**NOTE (implementation, M10.1):** cpp-httplib appears only inside `RpcServer.cpp`; `RpcServer` holds an `httplib::Server` behind a pimpl and no public editor header names it. The editor library links it privately, and `BasaltEditorTests` links it too, because the transport tests of [§13.3.3](13-Testing.md) send real HTTP.

**NOTE (implementation, M10.1):** the whole transport of §11.2.2 and §11.2.3 is one pure static function, `RpcServer::CheckTransport(path, method, host, origin, authorization, contentType, bodySize, token, port, shuttingDown)`, which returns `{Rejected, Status, Reason}`. The pre-routing handler does nothing but fill the response with its answer. The rules can therefore be tested for the cases a socket cannot easily produce (a 64 MiB body, a shutting-down server) as well as over one.

**Threads:**

| Thread | Count | Does |
|---|---|---|
| cpp-httplib listener | 1 | accepts connections on `127.0.0.1:<port>` |
| cpp-httplib workers | 2 (`new_task_queue` = `httplib::ThreadPool(2)`) | HTTP parsing, auth (§11.2.2), JSON parsing, schema validation, `Enqueue`, waiting on the future with the deadline, writing the response. More concurrent requests wait in httplib's queue. |
| main | 1 | executes handlers and continuations; owns all editor state |

The command schemas are immutable after startup, so validation on HTTP threads needs no lock.

### 11.2.2 Connection info, authentication and stale detection

**Connection info file** (`RpcInfo`), written atomically (tmp + rename) as soon as the server is listening:

```json
{
  "Format": "RpcInfo",
  "Version": 1,
  "Port": 51234,
  "Token": "3f9a0c17b2e44d6a8c1e5f7b9d2a4c60",
  "Pid": 4242,
  "EngineVersion": "1.0.0",
  "ProtocolVersion": 1,
  "ProjectPath": "/home/me/Games/Tetris/Tetris.bsproj",
  "StartTime": "2026-12-12T10:00:00Z"
}
```

| Copy | When written | When deleted |
|---|---|---|
| `<UserConfigDir>/BasaltEditor/instances/<pid>.json` | always, at server start; rewritten when `ProjectPath` changes | clean shutdown |
| `<Project>/.basalt/rpc.json` | when a project is opened (at startup or by `project.open`/`project.new`) | when the project closes, and at clean shutdown |
| `--rpc-info-file <path>` | at server start, if the option is given; rewritten on project change | clean shutdown |

**Rules:**
- **Token:** 16 bytes from the OS CSPRNG (`BCryptGenRandom` on Windows, `getentropy` on macOS/Linux), written as 32 lowercase hex characters. It is generated once per editor process.
- **NOTE (implementation, M10.1):** the `Authorization` comparison lowercases *both* sides before comparing, so `Bearer`, `bearer` and `BEARER` are all accepted: the scheme is case-insensitive and a client that spells it differently is not an attacker.
- **File permissions:** POSIX mode `0600`. On Windows the file is created with a DACL that grants access to the current user's SID only.
- **Startup cleanup:** the editor deletes `instances/*.json` files whose `Pid` is not alive. When opening a project it overwrites a stale `.basalt/rpc.json`. The session lock ([§10.6.2](10-Editor.md)) guarantees that no live editor owns that project.
- **Port:**
  - `auto` binds port 0 and reads back the assigned port;
  - an explicit port that is in use → `Start` fails → the editor exits with code 4 and the message "RPC port <n> is in use".
- **Authentication:**
  - every request must carry `Authorization: Bearer <token>`. A missing or wrong token gets HTTP `401`, compared in constant time;
  - the `Host` header must be `127.0.0.1:<port>` or `localhost:<port>`, else `403`. This defeats DNS-rebinding attacks from web pages;
  - requests with an `Origin` header are rejected with `403` (browsers always send one; legitimate clients don't).

**Stale detection** (used by `basaltctl`):
- an info file is stale if its `Pid` is not alive;
- if the `Pid` is alive but a TCP connect to `Port` fails for 5 s (10 attempts, 500 ms apart), the editor is "not responding" (exit code 3 with that message);
- a `401` reply means the token is from an older process (stale file).

### 11.2.3 HTTP layer

| Item | Rule |
|---|---|
| Endpoint | `POST /rpc` only. Any other path → `404`; any other method on `/rpc` → `405` |
| Request headers | `Content-Type: application/json` (else `415`); `Authorization` as above; `User-Agent` recommended (`basaltctl/1.0.0`, `basaltctl-mcp/1.0.0`) and shown in Agent Activity |
| Body limit | 64 MiB (else `413`) |
| Shutting down (after `BeginShutdown`) | `200` with JSON-RPC error `−32009` `Busy`, `data.Reason: "ShuttingDown"` |
| All JSON-RPC responses, including JSON-RPC errors | `200` with `Content-Type: application/json` |
| Notification (request without `id`) | executed; response `204`, no body |
| JSON-RPC batch (top-level array, ≤ 1000 entries) | each entry is executed independently in order (**not** atomic). The response is an array of responses; notifications are omitted. For atomic groups, use the `batch` method (§11.4.22). |
| Invalid JSON | JSON-RPC error `−32700` (Parse error), `id: null` |
| Not a valid request object | `−32600` (Invalid Request) |
| Unknown method | `−32601` (Method not found), with `data.Suggestions` = up to 3 registered methods within edit distance 3 |
| Params fail the schema | `−32003` `ValidationFailed` (the engine code is used instead of `−32602`, so `data.Errors` is always present) |
| Unexpected exception in a handler | `−32603` (Internal error) + a `Critical` log under tag `Rpc`. The editor keeps running. |

### 11.2.4 Dispatch on the main thread

**Queue:** a FIFO shared by all clients, guarded by a mutex. Requests run in arrival order. Each `ProcessQueue()` call (once per frame) records its start time, then repeats:
1. If the dispatcher is paused, stop (requests stay queued).
2. If the queue is empty, stop.
3. If 8 ms have passed since the start **and** at least one request ran in this call, stop.
4. Pop the oldest request. If its `Cancelled` flag is set (its HTTP thread already timed out), drop it and go to step 1.
5. If a Busy rule (below) applies, respond `Busy` and go to step 1.
6. If its precondition flags fail (project open, Edit/Play state), respond with that error and go to step 1.
7. Call the handler with the context and `Params`, then `CommandRegistry::RecordCall(method, success)`.
8. If the result is `Completed`, respond with its `Value`; if `Pending`, append the request and its `Continuation` to the continuation list. Go to step 1.

**Continuations** (frame-spanning commands) are evaluated in `UpdateContinuations()`, after the scene update. In insertion order, each continuation:
- is completed with `InvalidState` ("play stopped") if it depends on play and play stopped;
- is dropped if its request was cancelled (deadline passed);
- otherwise has its function called; a returned value completes the request.

**NOTE (implementation, M10.1):** "a returned value" means a value at all — a continuation that returns an empty `std::optional` is *still pending* and goes back on the continuation list for the next frame. Dropping it would destroy the request's promise, and the HTTP thread waiting on it would see a broken promise instead of an answer when the deadline arrives.

While continuations are pending, other requests keep executing normally.

**Timeouts:**
- Each request has a deadline of `params._timeoutMs`, an integer 1000–3600000 that defaults to 120000. `_timeoutMs` is a reserved optional parameter accepted by every command and stripped before schema validation.
- When the deadline passes, the HTTP thread answers JSON-RPC error `−32007` `Timeout` ("request timed out after N ms; it may still complete") and sets `Cancelled`.
  - If the request had not started, it is dropped.
  - If it was a pending continuation, it is dropped at the next `UpdateContinuations()`.
  - If it had already completed, its effects stand and are visible through `editor.history` and `events.poll`.

**Busy rules** (`−32009`):
- While a `test.run` job is running (it owns the play machinery), every command flagged `Mutating`, every `play.*` and every `input.*` command returns `Busy`.
- While an `export.build` job runs (any phase), a second `export.build` returns `Busy`, and so does every **asset-writing** command, so the cooked data matches what was validated ([§12.2](12-Export.md)). The asset-writing commands are `asset.import`, `asset.reimport`, `asset.refresh`, `asset.create`, `asset.setData`, `asset.move`, `asset.delete`, `script.create`, `script.write`, `prefab.create`, `prefab.applyOverrides`, `scene.new`, `scene.save`, `project.save`, `project.setSettings` and `project.clearCache`. Scene edits and play commands keep working.
- Read-only commands always run.

**Pause agent:** while paused, no request starts. Running continuations still progress. HTTP clients wait, subject to their deadlines.

**Frame pacing:**
- Windowed editor: VSync, as configured. While a `play.runFrames {Realtime: false}` or `viewport.captureSequence` is pending, VSync is disabled so frames run as fast as possible.
- Headless editor:
  - runs uncapped while the queue or continuations are non-empty, a job is running, or `PendingStepFrames > 0`;
  - while `Playing` with none of those, it paces to the project's `FixedUpdateRate` in real time;
  - otherwise it is idle: it sleeps on a condition variable signalled by `Enqueue`, job completion and file-watcher events, waking at least every 100 ms.

**NOTE (implementation, M10.1):** what exists and what does not yet.
- `EditorLayer` owns the `CommandRegistry`, the `RpcDispatcher` and the `RpcServer`, starts the server in `OnAttach` and stops it in `OnDetach` (`BeginShutdown`, then `CancelAll`, then the objects are reset before the context they borrow goes away). `OnUpdate` runs `ProcessQueue()` before the scene update and `UpdateContinuations()` after it.
- `--no-rpc`, `--rpc-port <0..65535>` and `--rpc-info-file <path>` are parsed by `EditorApp.cpp` and read into `EditorLayer::RpcOptions` before the layer is pushed, because pushing it is what starts the server. A server that will not start exits 3; an explicit port in use exits 4 (§11.2.2). `--rpc-port 0` means "pick one", the same as leaving it out.
- `params._timeoutMs` is stripped and clamped to 1000–3600000 on the HTTP thread, and the deadline is what `Enqueue` carries.
- The registry holds only the commands written so far; `CommandRegistry::GetUncalledMethods` is the list of commands no test has exercised, and the coverage gate of [13-Testing.md §13.6](13-Testing.md) reads it.
- The Busy hook (`RpcDispatcher::SetBusyCheck`) exists and is tested, but nothing installs it: the rules above need the job system of M10.5/M10.6, and a rule that refuses everything until then would be worse than none.
- `CommandRegistry::Register` copies the method name out of the info *before* moving the info into the map. `emplace(info.Method, Entry{ std::move(info), … })` reads the key and moves its source in unsequenced order, which stores an empty method name and makes every registered command unfindable.

### 11.2.5 Protocol versioning

- `engine.info` returns `ProtocolVersion` (1 for this spec).
- Within a protocol version:
  - commands, optional params and result fields may be **added**;
  - nothing is removed or renamed;
  - no default changes meaning.
- Any breaking change increments `ProtocolVersion`.
- `basaltctl` refuses to talk to an editor with a different `ProtocolVersion`: exit code 3, message "protocol mismatch (basaltctl 1, editor 2)".

## 11.3 Conventions

### 11.3.1 Common types (as used in schemas)

| Type name | JSON | Rules |
|---|---|---|
| `UUID` | string | 16 lowercase hex chars (`"9f3c0a1b22e4d5f6"`); `"0000000000000000"` is null and is invalid where an ID is required |
| `Vec2` / `Vec3` / `Vec4` | array of 2/3/4 numbers | finite numbers only (no NaN/Inf) |
| `Quat` | `[x, y, z, w]` | normalised by the engine on input; a zero-length quaternion → `ValidationFailed` |
| `Color` | `[r, g, b]` or `[r, g, b, a]` | linear values; alpha defaults to 1; each component 0–1000 (HDR allowed), alpha 0–1 |
| `EntityRef` | string or object | §11.3.2 |
| `AssetRef` | string | §11.3.3 |
| `AssetsPath` | string | relative to `<Project>/Assets/`, forward slashes, no `..`, no leading `/` |
| `Time` | string | ISO-8601 UTC, millisecond precision (`"2026-12-12T10:00:00.123Z"`) |
| Enum | string | exact PascalCase value names; case-sensitive |
| `int` / `float` | number | `int` must be integral; `float` accepts integers |

**Pixel units (same as [§6.13](06-Renderer.md)):**
- **Logical pixels** = framebuffer pixels ÷ the window content scale `s` (`Window::GetContentScale().y`; `s = 1` in `--headless`). Origin top-left, +X right, +Y down. Used for every screen-space **position** an agent sends or receives (`input.mouse` `Position`, `viewport.pick` `X`/`Y` and `Width`/`Height`) and for screen text sizes (`TextComponent.Size`, `UI.DrawText`).
- **Physical (output) pixels** = pixels of an image. Used only for the size of an image the engine writes: `viewport.screenshot` and `viewport.captureSequence` `Width`/`Height`, and the PNG they produce. These are not multiplied by `s`.
- Conversion: `physical = logical × s`; `logical = physical / s`. Example: on a 2× display, `input.mouse {Position: [360, 450]}` reaches the game at framebuffer pixel (720, 900).

**Validation:**
- Every params schema has `"additionalProperties": false`, so an unknown parameter → `ValidationFailed`.

**NOTE (implementation, M10.2):** the schemas are built by `SchemaBuilder`, which spells out the types in the table above once, and checked by `SchemaValidator` on the HTTP thread before a request is queued (§11.2.4 step 6), so a request the handler could not have run never reaches the main thread and the agent gets every problem in one reply.

The dialect is JSON Schema draft 2020-12 restricted to what a params schema needs: `type`, `properties`, `required`, `additionalProperties`, `enum`, `minimum`, `maximum`, `minLength`, `maxLength`, `pattern`, `items`, `minItems`, `maxItems` and `anyOf`. That set is not a convention but a contract in both directions -- `CheckSchema` rejects a schema that uses a keyword outside it, because a schema the engine serves is also the schema the generated reference and the MCP tool list show, and a keyword it ignores would be a rule promised to the agent and never enforced. `Rpc: schemas the engine cannot enforce are a test failure` runs `CheckSchema` over every schema the builders produce, and `Rpc: schemas match registry` over every schema a running editor serves.

Four rules of the table above have no JSON Schema spelling and are `x-basalt-*` markers checked by name: finite numbers in a `Vec` (NaN and infinity are not valid JSON numbers at all), a zero-length `Quat`, the colour and alpha ranges of a `Color`, and the three rules of an `AssetsPath`. A `Fields` object is a marker too, because its properties come from reflection at run time and no static schema can name them.

- Out-of-range values in **params** → `ValidationFailed`.
- Out-of-range values in **component fields** (`component.set`, `Fields` objects) are clamped to the reflected `Range` and reported in the result (`Clamped`). This matches the inspector.

### 11.3.2 Entity references and paths

An `EntityRef` is any of:
- `"9f3c0a1b22e4d5f6"`: a UUID;
- `{ "ID": "9f3c0a1b22e4d5f6" }`;
- `{ "Path": "Board/Row 3/Cell 7" }`;
- `{ "Name": "Player" }`.

**Rules:**
- **Path:** entity names from a root, joined with `/`. Entity names can never contain `/` (it is replaced with `_` when a name is set, [§5.2](05-ECS-Scene.md)), so paths need no escaping. Resolution walks from the roots. At each level exactly one entity must have that name: zero → `NotFound`, more than one → `Ambiguous` with `data.Candidates` = `[{ID, Path}]`.
- **Name:** must match exactly one entity in the scene, else `NotFound` or `Ambiguous`.
- **Results:** every result that returns an entity returns its `ID`, and also its `Path` where the table says so. Agents should use IDs after creation.
**NOTE (implementation, M10.3):** every `EntityRef` in the editor is resolved by one function, `ResolveEntityRef`, so the four forms and the two failure codes mean the same thing in `selection.set` as they will in `entity.*`. Its failure is an `RpcErrorObject` rather than an engine `Error`, because `Ambiguous` exists only on the wire and because it has to carry `data.Candidates` while §3.1.3 keeps the engine's error to a code and a message; `RpcHandlerResult::FailedWith` is the handler's way of answering with one. An `EntityRef` object with two of `ID`, `Path` and `Name` is `ValidationFailed`: it has two readings, and guessing which the caller meant would act on the wrong entity.



### 11.3.3 Asset references

An `AssetRef` is any of:
- a 16-hex-digit handle;
- an `AssetsPath` (`"Prefabs/Block.prefab"`);
- a built-in path (`"engine://Meshes/Cube"`, [§4.2](04-AssetSystem.md));
- for sub-assets, `"<source path>#<SubAssetKey>"` (`"Models/Helmet.glb#Mesh:Helmet"`).

The same forms are accepted for asset-typed fields inside `Fields` objects. Results always return handles; `asset.info` maps a handle to its path. An unknown reference → `NotFound`. A reference of the wrong type for a field (a texture in `Mesh.Mesh`) → `ValidationFailed`.

**NOTE (implementation):** one function resolves every form, `ResolveAssetRef` (Editor/Source/Editor/Rpc/Handlers/AssetRef.cpp), and it is called from two places: the `Asset`/`Scene`/`Prefab` parameters of the commands that take one, and `ResolveAssetRefsInFields`, which rewrites an asset-typed field of a `Fields` object into its handle before the patch reaches the registry ([§3.10.3](03-CoreSystems.md)). The registry decodes those fields as UUIDs and knows nothing of paths, so the rewrite happens on the wire side; it also happens **before** the `EditorCommand` is pushed, so an undo entry records the handle rather than the path the caller happened to type, and undoing restores the same asset. The wrong-kind check reads the field's reflected `AssetKind` and is the check the inspector already makes ([§10.5](10-Editor.md)), so both refuse a texture in `Mesh.Mesh` with the same code. A reference is only rewritten when it is a string where the field is an asset and an array of strings where it is an asset list; anything else is left for the registry to refuse, so this never turns a bad patch into a good one.

### 11.3.4 Scene context

Commands that read or write scene data take `"Context": "Edit" | "Play"`.
- Default: `Play` while the state is `Playing`/`Paused`, otherwise `Edit`.
- `"Play"` in `Edit` state → `InvalidState`.
- Writes to `Play` are not undoable, are lost on Stop, and return no `UndoIndex`.
- Writes to `Edit` while playing are refused (`InvalidState`, "stop play mode first"), as in [§10.5.1](10-Editor.md).

### 11.3.5 Errors

Error object: `{ "code": int, "message": string, "data": { "Name": string, ... } }`. `data.Name` is always present.

| Code | Name | Meaning | Extra `data` |
|---|---|---|---|
| −32700 | `ParseError` | invalid JSON | — |
| −32600 | `InvalidRequest` | not a JSON-RPC request | — |
| −32601 | `MethodNotFound` | unknown method | `Suggestions: [string]` |
| −32603 | `InternalError` | handler threw, or an internal error (`ErrorCode::Unknown`, `OutOfMemory`) | `ErrorCode` |
| −32001 | `NotFound` | entity, component, asset, file, job, test or undo index not found | `What: "Entity"\|"Component"\|"Asset"\|"File"\|"Job"\|"Test"\|"UndoIndex"`, `Ref` |
| −32002 | `InvalidState` | wrong editor state (no project, play state, unsaved changes, `--null-gpu`, nothing to undo) | `State: "Edit"\|"Playing"\|"Paused"`, `Reason` |
| −32003 | `ValidationFailed` | params or values invalid | `Errors: [{ "Path": "Fields.Scale", "Message": "expected array of 3 numbers" }]` |
| −32004 | `Ambiguous` | name or path matched several entities | `Candidates: [{ "ID", "Path" }]` |
| −32005 | `ImportFailed` | importer error | `Path`, `ImporterMessage` |
| −32006 | `ScriptError` | Lua error in `lua.eval`, `play.waitUntil` or script validation | `File`, `Line`, `Traceback` |
| −32007 | `Timeout` | deadline or wait condition not met | `Frames` (for frame waits), `State` (for `job.wait`) |
| −32008 | `JobFailed` | a waited job failed | `JobID`, `Log: [string]` (last 50 records) |
| −32009 | `Busy` | blocked by a test run or export (§11.2.4), or the editor is shutting down | `JobID` or `Reason: "ShuttingDown"` |
| −32010 | `IoError` | a file operation failed at the OS level | `Path`, `OsMessage` |
| −32011 | `DeviceError` | a GPU, window or audio device operation failed | `Device: "Gpu"\|"Window"\|"Audio"` |

**Mapping from engine `ErrorCode`** ([§3.1](03-CoreSystems.md)) **to RPC errors.** A handler that receives a failed `Result` converts it with this table. The original enumerator name is always put in `data.ErrorCode`, so the conversion loses nothing.

| `ErrorCode` | RPC code | Name |
|---|---|---|
| `Unknown`, `OutOfMemory` | −32603 | `InternalError` |
| `InvalidArgument`, `AlreadyExists`, `ParseError`, `VersionTooNew`, `VersionUnsupported`, `ValidationFailed`, `TypeMismatch`, `OutOfRange` | −32003 | `ValidationFailed` |
| `NotFound`, `FileNotFound` | −32001 | `NotFound` |
| `IoError` | −32010 | `IoError` |
| `Unsupported`, `InvalidState` | −32002 | `InvalidState` |
| `GraphicsUnavailable` | −32002 | `InvalidState`, message `"GPU unavailable (--null-gpu or device lost)"`, `data.Reason: "GraphicsUnavailable"` |
| `UnsupportedFormat`, `ImportFailed`, `CorruptAsset` | −32005 | `ImportFailed` |
| `Busy` | −32009 | `Busy` |
| `DeviceError` | −32011 | `DeviceError` |
| `Timeout` | −32007 | `Timeout` |
| `Cancelled` | −32008 | `JobFailed` (a job that was cancelled; `data.ErrorCode: "Cancelled"`) |
| `ScriptError` | −32006 | `ScriptError` |

### 11.3.6 Command flags legend

Each command in §11.4 lists its flags:

| Flag | Meaning |
|---|---|
| **M** | mutating |
| **U** | undoable: the result includes `UndoIndex` (the index of the undo entry it created, [§10.4.1](10-Editor.md)) when the write went to the edit scene |
| **P** | requires an open project (else `InvalidState`, "no project open") |
| **E** | only in `Edit` state |
| **R** | requires `Playing` or `Paused` |
| **F** | frame-spanning: completes in a later frame |
| **J** | returns `{ "JobID": "<uuid>" }` immediately (§11.6) |
| **A** | allowed inside an atomic `batch` (§11.4.22) |

The common errors are: `ValidationFailed` (any command), `InvalidState` (P/E/R preconditions) and `Busy` (M commands). Each command lists only its additional errors. Examples show only `params` and `result`; the envelope is always `{ "jsonrpc": "2.0", "id": <n>, "method": "<method>", "params": { ... } }` → `{ "jsonrpc": "2.0", "id": <n>, "result": { ... } }`.

## 11.4 Command reference (protocol v1, 110 commands)

### 11.4.1 `engine`

**`engine.info`**: no flags. Params: none.
- Result: `{ EngineVersion, ProtocolVersion, BuildConfig: "Debug"|"Release", Platform: "Windows"|"macOS"|"Linux", Headless: bool, NullGpu: bool, Gpu: { Name, VendorID: int, DriverVersion: string, ApiVersion: string } | null, Project: { Name, Path } | null, PlayState: "Edit"|"Playing"|"Paused", Frame: int }`.

```json
{}
{ "EngineVersion": "1.0.0", "ProtocolVersion": 1, "BuildConfig": "Release", "Platform": "Linux", "Headless": true, "NullGpu": false,
  "Gpu": { "Name": "llvmpipe (LLVM 18.1.3, 256 bits)", "VendorID": 65541, "DriverVersion": "24.0.5", "ApiVersion": "1.3.274" },
  "Project": { "Name": "Tetris", "Path": "/home/me/Games/Tetris/Tetris.bsproj" }, "PlayState": "Edit", "Frame": 812 }
```

**`engine.listCommands`**: no flags.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Namespace` | string | no | all | e.g. `"entity"` |
| `IncludeSchemas` | bool | no | true | |

- Result: `{ Commands: [{ Method, Description, Flags: [string], ParamsSchema?, ResultSchema? }] }`, sorted by `Method`.

```json
{ "Namespace": "selection", "IncludeSchemas": false }
{ "Commands": [ { "Method": "selection.get", "Description": "Returns the selected entity IDs.", "Flags": [] },
                { "Method": "selection.set", "Description": "Replaces the selection.", "Flags": [] } ] }
```

**`engine.ping`**: no flags. Params: none. Result `{ Frame: int, Time: Time }`.

```json
{}
{ "Frame": 815, "Time": "2026-12-12T10:00:03.511Z" }
```

**`engine.docs`**: no flags.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Name` | enum `AgentGuide`, `ScriptingAPI`, `AgentCommands` | yes | |

- Result: `{ Markdown: string }`. `ScriptingAPI` and `AgentCommands` are generated from the registries at call time; `AgentGuide` is `Docs/AgentGuide.md` from the editor installation.

```json
{ "Name": "AgentGuide" }
{ "Markdown": "# Agent Guide\n..." }
```

**NOTE (implementation, M16.5):** `engine.docs` is registered. `AgentCommands` and `ScriptingAPI` are rendered at call time by the same functions that write the two committed files (`BuildAgentCommandsMarkdown` over the registry the running editor answers from, `BuildScriptingApiMarkdown` over `ScriptApiRegistry`), so neither can be a version behind. `AgentGuide` is the hand-written `Docs/AgentGuide.md` (M16.5), staged beside the editor's own resources at `bin/Resources/Editor/Docs/AgentGuide.md` and read through the `engine://` mount (02-RepoAndBuild.md §2.2.6); a build without it answers `NotFound` rather than an empty document. Because the command exists, `basaltctl mcp`'s three resources (§11.5.6) are served by calling it, which is also what §11.5.6 says they are.

**NOTE (implementation, M10.3, superseded):** `engine.docs` was not registered until M16.5. Its three answers are documents that did not exist until later milestones -- `AgentCommands` can be rendered since M10.10 (`--generate-docs`, [§10.1.4](10-Editor.md)), `ScriptingAPI` needs the scripting API of M11.9 and `AgentGuide` is M16.5 -- and a command that answers "the file is missing" for two of its three names would be a command that fails its own named test. `engine.info`, `engine.ping` and `engine.listCommands` are registered.

**NOTE (implementation, M10.3):** `engine.info` reports the Vulkan version the device reports as `major.minor.patch`, re-formatted from the packed integer, and `BuildConfig` is `Debug`, `Release` or `Dist` from the build's own macros rather than from a setting. `engine.ping`'s `Time` is the only `Time` on the wire at millisecond resolution, because §11.3.1's precision requirement is what a timestamp of a *frame* needs; every other `Time` is second-resolution. Both spellings come from one function, `FormatUtcTime` in `RpcProtocol`, which also owns `RpcProtocolVersion`: a server that answers for its own protocol version cannot be trusted to answer for a constant held somewhere else.

### 11.4.2 `editor`

**`editor.undo`** / **`editor.redo`**: flags M, P, E. Params: none.
- Result: `{ UndoIndex: int (the current index after the operation), Description: string (of the entry undone/redone) }`.
- Errors: `InvalidState` ("nothing to undo" / "nothing to redo").

```json
{}
{ "UndoIndex": 41, "Description": "Set Transform on 'Block'" }
```

**`editor.undoTo`**: flags M, P, E.

| Param | Type | Req | Rules |
|---|---|---|---|
| `UndoIndex` | int | yes | `BaseIndex ≤ value ≤ current` |

- Result: `{ UndoIndex, Undone: int (entries undone) }`. Errors: `NotFound` (`What: "UndoIndex"`).

```json
{ "UndoIndex": 30 }
{ "UndoIndex": 30, "Undone": 11 }
```

**`editor.history`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Limit` | int | no | 50 | 1–500, newest first |

- Result: `{ Current: int, Base: int, Entries: [{ Index, Description, Source: "UI"|"Rpc"|"Internal", Time, Applied: bool }] }`.

```json
{ "Limit": 2 }
{ "Current": 41, "Base": 0, "Entries": [ { "Index": 42, "Description": "Create Entity 'Wall'", "Source": "Rpc", "Time": "2026-12-12T10:01:00.000Z", "Applied": false },
                                         { "Index": 41, "Description": "Set Transform on 'Block'", "Source": "UI", "Time": "2026-12-12T10:00:40.000Z", "Applied": true } ] }
```

**`editor.quit`**: flag M.

| Param | Type | Req | Default |
|---|---|---|---|
| `Force` | bool | no | false |

- Result `{}` is sent first; the editor then shuts down at the end of the frame with exit code 0.
- Errors: `InvalidState` (unsaved changes and `Force` false).

```json
{ "Force": true }
{}
```

**`editor.setLogLevel`**: no flags.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Level` | enum `Trace`, `Info`, `Warn`, `Error` | yes | minimum level for the console and file sinks; the ring buffer always keeps `Trace`+ |

- Result: `{ Previous: string }`.

```json
{ "Level": "Trace" }
{ "Previous": "Info" }
```

**`editor.getState`**: no flags. Params: none.
- Result: `{ PlayState, Scene: { Handle|null, Path|null, Dirty: bool } | null, Selection: [UUID], RunningJobs: int, AgentPaused: bool }`.

```json
{}
{ "PlayState": "Edit", "Scene": { "Handle": "77aa00bb11cc22dd", "Path": "Scenes/Main.scene", "Dirty": true }, "Selection": [], "RunningJobs": 0, "AgentPaused": false }
```

**NOTE (implementation, M10.3):** `editor.history` lists from the top of the stack *down* -- redoable entries first, `Applied: false`, and `Current` below them -- not from the cursor, because the example above shows `Index 42, Applied false` above `Current 41`. `Description` names the entry an undo took back or a redo re-applied, not the one the cursor landed on. An `UndoEntry` therefore carries two clocks: a steady one for the merge window (a duration, immune to a wall-clock jump) and a wall-clock `WallTime` for the wire, because a steady clock cannot be printed as a time of day.

**NOTE (implementation, M10.3):** the names of the play state and of a log level come from the module that owns the enumeration -- `PlayStateToString` and `LogLevelToString` -- so `engine.info`, `editor.getState`, `play.getState` and `editor.setLogLevel` cannot drift in spelling. `LogLevelToString` deliberately does not assert on a value outside the enumeration: asking the logger what to print is not a question a logger should be asked.


### 11.4.3 `project`

**`project.new`**: flag M (not undoable).

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Directory` | string | yes | — | absolute path; must not exist or be empty |
| `Name` | string | yes | — | `^[A-Za-z][A-Za-z0-9 _-]{0,63}$` |
| `Open` | bool | no | true | false = only write the files |
| `Force` | bool | no | false | discard unsaved changes in the open project |

- Result: `{ Path: string (the .bsproj), Directory: string }`. Creates the skeleton of [§10.2.3](10-Editor.md).
- Errors: `ValidationFailed` (directory not empty, bad name, write failure), `InvalidState` (unsaved changes, playing).

```json
{ "Directory": "/home/me/Games/Tetris", "Name": "Tetris" }
{ "Path": "/home/me/Games/Tetris/Tetris.bsproj", "Directory": "/home/me/Games/Tetris" }
```

**`project.open`**: flag M.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Path` | string | yes | — | `.bsproj` file, or a directory with exactly one `.bsproj` |
| `Force` | bool | no | false | |

- Result: `{ Name, Path, OpenScene: { Handle, Path } }`.
- Errors: `NotFound` (`What: "File"`), `ValidationFailed` (invalid project file, locked by another editor), `InvalidState`.

```json
{ "Path": "/home/me/Games/Tetris" }
{ "Name": "Tetris", "Path": "/home/me/Games/Tetris/Tetris.bsproj", "OpenScene": { "Handle": "77aa00bb11cc22dd", "Path": "Scenes/Main.scene" } }
```

**`project.close`**: flags M, P. Params: `Force` (bool, default false). Result `{}`. Errors: `InvalidState`.

```json
{ "Force": false }
{}
```

**`project.save`**: flags M, P, E. Params: none. Saves the `.bsproj` (if changed) and the edit scene (if dirty and it has a path).
- Result: `{ SavedScene: AssetsPath|null, SavedProject: bool }`.
- Errors: `InvalidState` ("scene has never been saved; use scene.save with Path").

```json
{}
{ "SavedScene": "Scenes/Main.scene", "SavedProject": true }
```

**`project.info`**: flag P. Params: none.
- Result: `{ Name, Path, Directory, EngineVersion, StartupScene: UUID, BuildScenes: [UUID], AssetCount: int, OpenScene: { Handle|null, Path|null, Dirty }, RecoverableAutosaves: [{ Scene: UUID|null, ScenePath: string|null, Time }] }`.

```json
{}
{ "Name": "Tetris", "Path": "/home/me/Games/Tetris/Tetris.bsproj", "Directory": "/home/me/Games/Tetris", "EngineVersion": "1.0.0",
  "StartupScene": "77aa00bb11cc22dd", "BuildScenes": [ "77aa00bb11cc22dd" ], "AssetCount": 14,
  "OpenScene": { "Handle": "77aa00bb11cc22dd", "Path": "Scenes/Main.scene", "Dirty": false }, "RecoverableAutosaves": [] }
```

**`project.getSettings`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Section` | enum `Project`, `Window`, `Input`, `Physics`, `Rendering`, `Audio`, `Scripting`, `Test`, `Export` | no | all | `Project` = the top-level fields of [§10.2.2](10-Editor.md) (`Company`, `GameVersion`, `BundleIdentifier`, `Icon`, `StartupScene`, `BuildScenes`, `AlwaysInclude`) |

- Result: `{ Document: object, _paths: { <handle>: <AssetsPath> } }`.
  - `Document` is the **settings document**: the `.bsproj` without `Format`, `Version`, `Name` and `EngineVersion`, with all defaults filled in, filtered to the requested section.
  - `_paths` covers every asset handle in the returned document.

```json
{ "Section": "Window" }
{ "Document": { "Settings": { "Window": { "Title": "Tetris", "Width": 1280, "Height": 720, "Fullscreen": false, "Resizable": true } } }, "_paths": {} }
```

**`project.setSettings`**: flags M, U, P, E, A.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Patch` | object | yes | JSON Merge Patch (RFC 7386) applied to the settings document (see `project.getSettings`): top-level fields plus `Settings`. Arrays are replaced whole. Asset fields accept `AssetRef`. The merged result is validated against [§10.2.2](10-Editor.md) before anything is applied. |

- Result: `{ UndoIndex }`. Executes `SetProjectSettingsCommand`, which writes the `.bsproj` immediately.

```json
{ "Patch": { "GameVersion": "1.0.0", "Settings": { "Window": { "Title": "Tetris", "Width": 720, "Height": 900, "Resizable": false } } } }
{ "UndoIndex": 3 }
```

**`project.clearCache`**: flags M, P, E. Params: none. Deletes `Cache/`. Assets re-import lazily on next use.
- Result: `{ DeletedBytes: int }`.

```json
{}
{ "DeletedBytes": 48211337 }
```

**NOTE (implementation, M10.3):** `project.setSettings` merges with RFC 7386's JSON Merge Patch, which is `Json::MergePatch` -- a JSON operation, not an editor one, and already used by the editor's own settings overlay. The four identity fields of §10.2.2 (`Format`, `Version`, `Name`, `EngineVersion`) are refused in a patch rather than dropped: an agent that renamed the project this way would be renaming a file out from under the editor that has it open, and a silently ignored parameter would look like one that worked. `project.save` reports what `Project::Save` and `EditorLayer::SaveProject` actually wrote -- an unchanged `.bsproj` is not rewritten -- and `project.clearCache` deletes the whole of `<Project>/Cache`, derived data and thumbnails alike, reporting the bytes it removed.

**NOTE (implementation, M10.3):** `project.new` does not yet write `.basalt/types/engine.d.lua` (§10.2.3 item 7); that file is the Lua stub of M11.9, so there is nothing to write into it yet.


### 11.4.4 `scene`

**`scene.new`**: flags M, P, E.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Path` | AssetsPath | yes | — | ends `.scene`; must not exist unless `Overwrite` |
| `Template` | enum `Empty`, `Default3D` | no | `Default3D` | [§10.2.3](10-Editor.md) |
| `Open` | bool | no | true | |
| `Overwrite` | bool | no | false | |
| `Force` | bool | no | false | discard unsaved changes when `Open` |

- Result: `{ Handle: UUID, Path }`.

```json
{ "Path": "Scenes/GameOver.scene", "Template": "Empty", "Open": false }
{ "Handle": "5d1e0b6f3a2c9e88", "Path": "Scenes/GameOver.scene" }
```

**`scene.open`**: flags M, P, E. Params: `Scene` (AssetRef, required), `Force` (bool, default false). Clears the undo stack.
- Result: `{ Handle, Path, EntityCount }`. Errors: `NotFound`, `InvalidState` (unsaved changes).

```json
{ "Scene": "Scenes/Main.scene" }
{ "Handle": "77aa00bb11cc22dd", "Path": "Scenes/Main.scene", "EntityCount": 9 }
```

**`scene.save`**: flags M, P, E.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Path` | AssetsPath | no | the current path | save-as: ends `.scene`; a new handle is assigned; the editor switches to the new asset |
| `Overwrite` | bool | no | false | needed when `Path` names an existing file other than the current scene |

- Result: `{ Handle, Path }`. Errors: `InvalidState` (never-saved scene without `Path`).

```json
{}
{ "Handle": "77aa00bb11cc22dd", "Path": "Scenes/Main.scene" }
```

**`scene.info`**: flag P. Params: `Context` (default per §11.3.4).
- Result: `{ Handle|null, Path|null, Name, EntityCount, Dirty, Settings: { Gravity: Vec3|null, AmbientColor: Color, FixedDeltaTime: float|null } }`. A null override means the project value applies.

```json
{}
{ "Handle": "77aa00bb11cc22dd", "Path": "Scenes/Main.scene", "Name": "Main", "EntityCount": 9, "Dirty": false,
  "Settings": { "Gravity": null, "AmbientColor": [0, 0, 0, 1], "FixedDeltaTime": null } }
```

**`scene.setSettings`**: flags M, U, P, E, A. Params: `Patch` (object; merge patch over the scene `Settings` fields above; `null` clears an override). Result `{ UndoIndex }`.

```json
{ "Patch": { "Gravity": [0, -20, 0] } }
{ "UndoIndex": 7 }
```

**`scene.tree`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Root` | EntityRef | no | all roots | |
| `Depth` | int | no | 64 | 1–64 |
| `IncludeComponents` | bool | no | true | include component names |
| `Context` | enum | no | §11.3.4 | |

- Result: `{ Entities: [Node] }`, where `Node = { ID, Name, Active: bool, Tag: string, Components: [string], Children: [Node] }`. Children beyond `Depth` are omitted, and the node gets `"ChildCount": n` instead.

```json
{ "Depth": 2 }
{ "Entities": [ { "ID": "1b2c3d4e5f607182", "Name": "Main Camera", "Active": true, "Tag": "", "Components": [ "Transform", "Camera", "PostProcess" ], "Children": [] },
                { "ID": "77aa00bb11cc22dd", "Name": "Board", "Active": true, "Tag": "", "Components": [ "Transform", "Script" ], "Children": [] } ] }
```

**`scene.query`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `With` | [string] | no | `[]` | component names; all required |
| `Without` | [string] | no | `[]` | |
| `Tag` | string | no | any | exact match |
| `NameGlob` | string | no | any | `*` and `?`, case-sensitive |
| `Under` | EntityRef | no | whole scene | descendants only |
| `ActiveOnly` | bool | no | false | |
| `Limit` | int | no | 1000 | 1–100000 |
| `Context` | enum | no | §11.3.4 | |

- Result: `{ Entities: [{ ID, Name, Path }], Total: int, Truncated: bool }`, in pre-order.

```json
{ "Tag": "Block", "Limit": 2, "Context": "Play" }
{ "Entities": [ { "ID": "a1a1a1a1a1a1a1a1", "Name": "Block", "Path": "Block" }, { "ID": "b2b2b2b2b2b2b2b2", "Name": "Block", "Path": "Block" } ], "Total": 37, "Truncated": true }
```

**`scene.dump`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Entities` | [EntityRef] | no | whole scene | |
| `IncludeChildren` | bool | no | true | |
| `Context` | enum | no | §11.3.4 | |

- Result: `{ Scene: object }`, the scene JSON exactly as [§5.5](05-ECS-Scene.md), with only the requested entities (and their subtrees).

```json
{ "Entities": [ { "Name": "Main Camera" } ] }
{ "Scene": { "Format": "Scene", "Version": 1, "Name": "Main", "Settings": {}, "Entities": [ { "ID": "1b2c3d4e5f607182", "Name": "Main Camera", "Parent": null, "Components": { "Transform": { "Translation": [0, 2, 8] }, "Camera": {}, "PostProcess": {} } } ] } }
```

**`scene.raycast`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Origin` | Vec3 | yes | — | |
| `Direction` | Vec3 | yes | — | non-zero; normalised |
| `MaxDistance` | float | no | 1000 | (0, 100000] |
| `Context` | enum | no | §11.3.4 | |

- `Play` uses `Physics.Raycast` (colliders, no triggers). `Edit` tests the triangles of every active `Mesh` entity (CPU mesh data kept by `EditorAssetManager`), after an AABB pre-test.
- Result: `{ Hit: bool, Entity: UUID|null, Point: Vec3|null, Normal: Vec3|null, Distance: float|null }`.

```json
{ "Origin": [0, 10, 0], "Direction": [0, -1, 0] }
{ "Hit": true, "Entity": "4f0c2a9b8d7e6f51", "Point": [0, 0, 0], "Normal": [0, 1, 0], "Distance": 10.0 }
```

**`scene.recoverAutosave`**: flags M, P, E.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Scene` | AssetRef or `"untitled"` | yes | — | one of `project.info.RecoverableAutosaves` |
| `Discard` | bool | no | false | true = delete the autosave instead of recovering it |
| `Force` | bool | no | false | discard unsaved changes in the current scene |

- Result: `{ Recovered: bool, Path|null }`. Behaviour as [§10.6.2](10-Editor.md). Errors: `NotFound`.

```json
{ "Scene": "Scenes/Main.scene" }
{ "Recovered": true, "Path": "Scenes/Main.scene" }
```

**NOTE (implementation, M10.4):** three points this chapter left to the reader.

- **`scene.raycast` refuses `Context: Play` with `InvalidState`.** The row above sends
  `Play` through `Physics.Raycast`, and the physics subsystem's `Raycast` is M6.3's
  `PhysicsSystem::Raycast` over Jolt colliders — which exists, but nothing populates
  with scene bodies until a runtime exists to run them (M6.5). Answering a `Play` query
  from meshes in the edit scene would tell an agent about surfaces that a body passes
  straight through in the running game, which is worse than the refusal. The `Edit`
  branch is as specified: the CPU triangles of every active `Mesh` entity, one inverse
  world matrix per entity, an AABB pre-test, and the mesh's own normal where its
  attribute stream has one.
- **`scene.info` reports the edit scene in both contexts.** The play scene is a copy of
  it (§10.5.2 step 4) and is discarded when play stops, so its name and path are the
  edit scene's; `Dirty` is likewise the edit scene's undo stack, because the play scene
  has no save point of its own. `EntityCount` counts the scene the request names, so it
  is the only field that differs between the two contexts.
- **`Force` is the unsaved-changes answer.** §10.6.2's prompt is a window; an agent has
  none to show, so a dirty scene without `Force` is `InvalidState` and the message says
  so, rather than the RPC quietly discarding work. With `Force` the same path the
  windowed "Don't save" button takes runs.

Every file operation delegates to `EditorLayer`: a scene file written by two code paths
is a scene file with two ideas about `.meta` sidecars and `StartupScene`, and the RPC
layer's job is to reshape the `Result`s, not to write the format.

### 11.4.5 `entity`

Every `entity.*` command takes `Context` (default per §11.3.4). Mutations in `Play` are applied directly with runtime semantics ([§5.7](05-ECS-Scene.md)).

**`entity.create`**: flags M, U, P, A.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Name` | string | no | `"Entity"` | normalised by the `Name` rules of [§5.2](05-ECS-Scene.md): trimmed; `/` → `_`; empty → `"Entity"`; max 256 bytes. The result's `Path` shows the final name. |
| `Parent` | EntityRef or null | no | null (root) | |
| `SiblingIndex` | int | no | −1 (last) | −1 or 0–n |
| `Tag` | string | no | `""` | 0–64 chars |
| `Active` | bool | no | true | |
| `Components` | object | no | `{}` | `{ "<ComponentName>": { <fields> } }`. `Transform` is always added (default if absent). Field values follow [§5.2](05-ECS-Scene.md); `Transform` also accepts `EulerAngles` (Vec3, degrees) instead of `Rotation`. |

- Result: `{ ID, Path, UndoIndex?, Clamped: [string] }`. `Clamped` lists `"<Component>.<Field>"` paths whose values were clamped to their range.
- Errors: `NotFound` (`Parent`, asset refs), `ValidationFailed` (unknown component or field, wrong type, `RigidBody` together with `CharacterController`, both `Rotation` and `EulerAngles` given).

```json
{ "Name": "Ground", "Components": { "Transform": { "Translation": [0, -0.5, 0], "Scale": [20, 1, 20] },
                                    "Mesh": { "Mesh": "engine://Meshes/Cube" }, "BoxCollider": {} } }
{ "ID": "4f0c2a9b8d7e6f51", "Path": "Ground", "UndoIndex": 12, "Clamped": [] }
```

**`entity.createMany`**: flags M, U, P, A.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Entities` | array of create-params objects | yes | 1–10000. Each may also have `Key` (string, unique in this call). `Parent` may be `{ "Key": "<key>" }` to reference an entity created earlier in the same call. |

- Result: `{ IDs: [UUID] (same order), Keys: { <key>: UUID }, UndoIndex? }`. One undo entry (a `CompositeCommand`).
- Errors: as `entity.create`, with `data.Errors[].Path` like `Entities[3].Components.Mesh.Mesh`. Nothing is created on error.

```json
{ "Entities": [
    { "Key": "frame", "Name": "Frame" },
    { "Name": "Left Wall",  "Parent": { "Key": "frame" }, "Components": { "Transform": { "Translation": [-1, 9.5, 0], "Scale": [1, 21, 1] }, "Mesh": { "Mesh": "engine://Meshes/Cube", "Materials": [ "Materials/Frame.mat" ] } } },
    { "Name": "Right Wall", "Parent": { "Key": "frame" }, "Components": { "Transform": { "Translation": [10, 9.5, 0], "Scale": [1, 21, 1] }, "Mesh": { "Mesh": "engine://Meshes/Cube", "Materials": [ "Materials/Frame.mat" ] } } } ] }
{ "IDs": [ "c0c0c0c0c0c0c0c1", "c0c0c0c0c0c0c0c2", "c0c0c0c0c0c0c0c3" ], "Keys": { "frame": "c0c0c0c0c0c0c0c1" }, "UndoIndex": 13 }
```

**`entity.destroy`**: flags M, U, P, A. Params: `Entity` (EntityRef, required).
- Result: `{ Destroyed: int (including descendants), UndoIndex? }`. Errors: `NotFound`.

```json
{ "Entity": { "Name": "Block" } }
{ "Destroyed": 1, "UndoIndex": 14 }
```

**`entity.duplicate`**: flags M, U, P, A.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Entity` | EntityRef | yes | — | |
| `Count` | int | no | 1 | 1–1000 |
| `Offset` | Vec3 | no | `[0,0,0]` | copy *i* gets `i × Offset` added to its local translation |

- Result: `{ IDs: [UUID] (root of each copy), UndoIndex? }`. Semantics as `DuplicateEntityCommand` ([§10.4.2](10-Editor.md)).

```json
{ "Entity": "c0c0c0c0c0c0c0c2", "Count": 2, "Offset": [0, 0, 2] }
{ "IDs": [ "d1d1d1d1d1d1d1d1", "d2d2d2d2d2d2d2d2" ], "UndoIndex": 15 }
```

**`entity.get`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Entity` | EntityRef | yes | — | |
| `Components` | [string] | no | all | filter |
| `IncludeWorld` | bool | no | false | |

- Result: `{ ID, Name, Path, Tag, Active: bool (own flag), ActiveInHierarchy: bool, Parent: UUID|null, Children: [UUID], Components: { <name>: { <all fields> } }, World?: { Position: Vec3, Rotation: Quat, Scale: Vec3 } }`.
- Every field is returned, defaults included. `Transform` additionally returns `EulerAngles` (degrees). `Script` returns `{ Script, Properties }`, with `Properties` holding the effective values (defaults merged with overrides).

```json
{ "Entity": { "Name": "Board" }, "IncludeWorld": true }
{ "ID": "77aa00bb11cc22dd", "Name": "Board", "Path": "Board", "Tag": "", "Active": true, "ActiveInHierarchy": true, "Parent": null, "Children": [],
  "Components": { "Transform": { "Translation": [0, 0, 0], "Rotation": [0, 0, 0, 1], "Scale": [1, 1, 1], "EulerAngles": [0, 0, 0] },
                  "Script": { "Script": "abcdef0123456789", "Properties": { "DropInterval": 0.8, "BlockPrefab": "0f1e2d3c4b5a6978", "ScoreText": "9e9e9e9e9e9e9e9e" } } },
  "World": { "Position": [0, 0, 0], "Rotation": [0, 0, 0, 1], "Scale": [1, 1, 1] } }
```

**`entity.rename`**: flags M, U, P, A. Params: `Entity` (EntityRef), `Name` (string; normalised as in `entity.create`). Result `{ Path, UndoIndex? }`.

```json
{ "Entity": "4f0c2a9b8d7e6f51", "Name": "Floor" }
{ "Path": "Floor", "UndoIndex": 16 }
```

**`entity.setParent`**: flags M, U, P, A.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Entity` | EntityRef | yes | — | |
| `Parent` | EntityRef or null | yes | — | null = root; cycles rejected |
| `KeepWorld` | bool | no | true | |
| `SiblingIndex` | int | no | −1 | |

- Result: `{ Path, UndoIndex? }`.

```json
{ "Entity": { "Name": "Floor" }, "Parent": { "Name": "Frame" } }
{ "Path": "Frame/Floor", "UndoIndex": 17 }
```

**`entity.setActive`**: flags M, U, P, A. Params: `Entity`, `Active` (bool). Result `{ UndoIndex? }`.

```json
{ "Entity": { "Name": "Frame" }, "Active": false }
{ "UndoIndex": 18 }
```

**`entity.setTag`**: flags M, U, P, A. Params: `Entity`, `Tag` (string 0–64). Result `{ UndoIndex? }`.

```json
{ "Entity": { "Name": "Floor" }, "Tag": "Static" }
{ "UndoIndex": 19 }
```

**NOTE (implementation, M10.4):** four decisions this namespace left open:

- **A create is one undo entry.** `entity.create` and every entry of `entity.createMany` build a single
  `CompositeCommand` — the create, one command per component, the tag and the active flag — so an agent that
  undoes once gets its entity back whole rather than unwinding a component at a time. `CompositeCommand`
  already rolls back in reverse order when a step fails, which is what "nothing is created on error" means for
  the failures validation cannot see, and it names the step that failed in the message.
- **A batch fixes its IDs up front.** [10-Editor.md §10.4.1](10-Editor.md) rule 7 lets a scene fix an entity's
  UUID from its data, so `entity.createMany` chooses every UUID before it creates anything. That is what makes
  `{ "Parent": { "Key": … } }` work: entry 3 can name entry 1 because the UUIDs exist already.
- **A Required component is written, not added.** `Transform` is on an entity the moment it exists, so
  `"Components": { "Transform": … }` writes that component's fields instead of putting a second one beside it.
  The Play path does the same thing through the registry's `Has`/`TryGet`.
- **The Euler convention has one home.** `Transform.EulerAngles` is a computed property
  ([05-ECS-Scene.md §5.3.1](05-ECS-Scene.md)), so `entity.create` folds it into `Rotation` and `entity.get`
  computes it back with the engine's own `QuatFromEulerDegrees` / `EulerDegreesFromQuat` rather than a second
  copy of the convention in the editor.

In Play (`Context: Play`) the same specs are applied straight to the play scene through the component
registry, and the result carries no `UndoIndex` — §11.3.4's rule that a play-context write is not undoable.

### 11.4.6 `component`

`component.add`, `component.remove`, `component.get` and `component.set` take `Context` (default per §11.3.4).

**`component.types`**: no flags. Params: none.
- Result: `{ Components: [{ Name, Removable: bool, ConflictsWith: [string], Fields: [{ Name, Type, Default, Min?, Max?, EnumValues?, AssetType?, ReadOnly: bool, Tooltip? }] }] }`.
- `Type` is one of `Bool`, `Int`, `UInt`, `Float`, `Vec2`, `Vec3`, `Vec4`, `Quat`, `Color3`, `Color4`, `String`, `Enum`, `Asset`, `AssetList`, `BVec3`, `Entity`, `UUIDList`, `Object` (for `Custom` fields).

**NOTE (implementation, M10.4):** two names were added to that list because the reflected field types of
[03-CoreSystems.md §3.10.1](03-CoreSystems.md) already have them and a listing that left them out would have
to lie about the components that use them: `BVec3` for the three independent booleans in one member
(`RigidBody.LockTranslation`), reported as an array of three booleans, and `AssetList` for a list of asset
handles (`Mesh.Materials`).

```json
{}
{ "Components": [ { "Name": "BoxCollider", "Removable": true, "ConflictsWith": [], "Fields": [
    { "Name": "HalfExtents", "Type": "Vec3", "Default": [0.5, 0.5, 0.5], "Min": 0.001, "Max": 10000, "ReadOnly": false },
    { "Name": "Offset", "Type": "Vec3", "Default": [0, 0, 0], "ReadOnly": false },
    { "Name": "Friction", "Type": "Float", "Default": 0.5, "Min": 0, "Max": 10, "ReadOnly": false } ] } ] }
```

**NOTE (implementation, M10.4):** the listing leaves out the components only the engine writes
(`ComponentFlags::Internal` and `RuntimeOnly`: `Inactive`, `WorldTransform`), because they are not things a
caller can add and offering them would invite a request the registry refuses. The components every entity has
(`ID`, `Name`, `Transform`, `Relationship`) **are** listed, with `Removable: false`.

**`component.schema`**: no flags. Params: `Component` (string, required). Result: `{ Schema: object }`, the JSON Schema of the component's `Fields` object. Errors: `NotFound`.

```json
{ "Component": "Camera" }
{ "Schema": { "type": "object", "additionalProperties": false, "properties": { "Projection": { "enum": [ "Perspective", "Orthographic" ] }, "FieldOfView": { "type": "number", "minimum": 1, "maximum": 179 } } } }
```

**NOTE (implementation, M10.4):** the schema is built from the same descriptors, so a property exists for
every field the component serialises and nothing is `required` -- a patch names what it changes. A read-only
field carries the marker `"x-basalt-readonly": true` rather than the `readOnly` keyword: the keyword is not in
the dialect of §11.3.1, and a rule the validator does not enforce would be a rule nobody enforces. What
enforces it is [§3.10.3](03-CoreSystems.md) rule 2, which `component.set` and `entity.create` inherit.

**`component.add`**: flags M, U, P, A.

| Param | Type | Req | Default |
|---|---|---|---|
| `Entity` | EntityRef | yes | — |
| `Component` | string | yes | — |
| `Fields` | object | no | `{}` |

- Result: `{ UndoIndex?, Clamped: [string] }`.
- Errors: `NotFound` (entity, component type), `ValidationFailed` ("component already present", conflicts).

```json
{ "Entity": { "Name": "Floor" }, "Component": "RigidBody", "Fields": { "Type": "Static" } }
{ "UndoIndex": 20, "Clamped": [] }
```

**`component.remove`**: flags M, U, P, A. Params: `Entity`, `Component`. Result `{ UndoIndex? }`.
- Errors: `NotFound` (not present), `ValidationFailed` (the component is not removable: `ID`, `Name`, `Transform`, `Relationship`).

```json
{ "Entity": { "Name": "Floor" }, "Component": "RigidBody" }
{ "UndoIndex": 21 }
```

**`component.get`**: flag P. Params: `Entity`, `Component`.
- Result: `{ Fields: object }`, every field as in `entity.get`. Errors: `NotFound`.

```json
{ "Entity": { "Name": "Main Camera" }, "Component": "Camera" }
{ "Fields": { "Projection": "Perspective", "FieldOfView": 60, "OrthographicSize": 10, "NearClip": 0.1, "FarClip": 1000, "Primary": true, "ClearColor": [0.1, 0.1, 0.1, 1] } }
```

**NOTE (implementation, M10.4):** `Fields` is every field the component serialises, including the ones
never written -- they read at their default, which is what the scene file would store and what the inspector
shows. A component the entity does not have is `NotFound` with `data.What: "Component"`, not an empty object:
an agent that reads a field must be able to tell "unset" from "not there".

**`component.set`**: flags M, U, P, A.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Entity` | EntityRef | yes | |
| `Component` | string | yes | |
| `Fields` | object | yes | partial update; arrays replaced whole; unknown or read-only fields → `ValidationFailed`. For `Script`: `{ "Script": AssetRef, "Properties": { name: value \| null } }`. `Properties` merges by key, and `null` removes an override. Changing `Script` drops overrides not declared by the new script. |

- Result: `{ Applied: object (the values after validation and clamping), Clamped: [string], UndoIndex? }`.

```json
{ "Entity": { "Name": "Main Camera" }, "Component": "Camera", "Fields": { "Projection": "Orthographic", "OrthographicSize": 24, "NearClip": -5 } }
{ "Applied": { "Projection": "Orthographic", "OrthographicSize": 24, "NearClip": 0.001 }, "Clamped": [ "Camera.NearClip" ], "UndoIndex": 22 }
```

**NOTE (implementation, M10.4):** `Applied` and `Clamped` are read back from the component rather than
computed from the request, so they cannot disagree with what was stored: `Applied` is the keys of `Fields` at
the values the component now holds, and `Clamped` is what the registry reported clamping, qualified with the
component name. `ComponentRegistry::ApplyPatch` reports the latter as `PatchResult::ClampedFields`, and
`AddComponentCommand` and `SetComponentFieldsCommand` now keep it so a caller outside the editor can see it
too. In `Context: "Play"` the same write goes straight to the component (§11.3.4) and returns no
`UndoIndex`.

**`component.fitCollider`**: flags M, U, P, E, A. Params: `Entity`.
- Fits every collider component on the entity to the local AABB of its `Mesh` component's mesh (union over submeshes):
  - `BoxCollider`: `HalfExtents` = AABB half size, `Offset` = AABB centre;
  - `SphereCollider`: `Radius` = largest half extent, `Offset` = centre;
  - `CapsuleCollider`: `Radius = max(halfX, halfZ)`, `HalfHeight = max(0, halfY − Radius)`, `Offset` = centre;
  - `MeshCollider`: unchanged.
- Result: `{ Fitted: [string], UndoIndex }`.
- Errors: `NotFound` ("entity has no Mesh component", "entity has no collider").

```json
{ "Entity": { "Name": "Floor" } }
{ "Fitted": [ "BoxCollider" ], "UndoIndex": 23 }
```

**NOTE (implementation, M10.4):** the fit is one `CompositeCommand`, so one undo takes every collider back.
The bounds are `Mesh::GetBounds()`, the union of the submesh bounds in local space, which is what the section
asks for; a `MeshCollider` is left alone and is not in `Fitted`. An entity with a `Mesh` and no box, sphere or
capsule collider is `NotFound` ("'X' has no collider to fit"), as is one with no `Mesh` at all.

### 11.4.7 `asset`

**`asset.list`**: flag P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Type` | enum (asset types, [§4.2](04-AssetSystem.md)) | no | all | |
| `Folder` | AssetsPath | no | root | recursive |
| `Glob` | string | no | `*` | matched against the assets-relative path; `*` does not cross `/`, `**` does |
| `IncludeSubAssets` | bool | no | true | |
| `IncludeEngine` | bool | no | false | include `engine://` assets |

- Result: `{ Assets: [{ Handle, Path, Type, Loaded: bool, Parent: UUID|null }] }`, sorted by path.

```json
{ "Type": "Material" }
{ "Assets": [ { "Handle": "aa00000000000001", "Path": "Materials/I.mat", "Type": "Material", "Loaded": true, "Parent": null } ] }
```

**NOTE (implementation, M10.5):** an omitted `Glob` is `**` in effect. The table's default is spelled `*`, but `*`
does not cross a `/` and the example above lists `Materials/I.mat` from a call that names no `Glob`, so the two
together can only mean "everything under the folder" when the parameter is left out. A pattern the caller spelled
out is matched by the letter: `Materials/*` reaches `Materials/Red.mat` and stops there, `Materials/**` reaches
everything below it. `Folder` is a directory prefix, so `Materials` reaches `Materials/Pieces` and not
`Materials2`.

**`asset.info`**: flag P. Params: `Asset` (AssetRef).
- Result: `{ Handle, Path, Type, ImporterVersion, Settings: object, SubAssets: { key: UUID }, Dependencies: [UUID], Dependents: [UUID], Loaded: bool, ImportStatus: "Ok"|"Failed"|"Pending", ImportError: string|null }`.

```json
{ "Asset": "Models/Helmet.glb" }
{ "Handle": "5a1c9e0f7b3d2e11", "Path": "Models/Helmet.glb", "Type": "Model", "ImporterVersion": 3, "Settings": { "Scale": 1.0, "GenerateTangents": "IfMissing", "ImportMaterials": true },
  "SubAssets": { "Mesh:Helmet": "a0b1c2d3e4f50617", "Prefab:Helmet": "0f1e2d3c4b5a6978" }, "Dependencies": [], "Dependents": [], "Loaded": false, "ImportStatus": "Ok", "ImportError": null }
```

**`asset.import`**: flags M, P, E, J.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `SourcePath` | string | yes | — | absolute path to a readable file with a supported extension |
| `Destination` | AssetsPath (folder) | yes | — | created if missing |
| `Name` | string | no | source file name | target file name, same extension |
| `Settings` | object | no | importer defaults | merged over the defaults; validated |
| `Overwrite` | bool | no | false | replace an existing file but keep its handle and `.meta` handles |

- The file is copied into the project and then imported.
- Job result: `{ Handle, Path, Type, SubAssets: { key: UUID } }`. A failed import → the job fails with `ImportFailed`. The copied file is kept so it can be fixed with `asset.reimport`.
- Errors (immediate): `NotFound` (source), `ValidationFailed` (extension, destination exists).

```json
{ "SourcePath": "/tmp/downloads/kloofendal_48d_partly_cloudy_puresky_2k.hdr", "Destination": "HDRIs" }
{ "JobID": "6c1d2e3f4a5b6c7d" }
```

**`asset.refresh`**: flags M, P, E, F.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Wait` | bool | no | true | wait for the imports this refresh triggered to finish |

- Rescans `Assets/`: creates `.meta` files for new files, retires orphans, and queues imports for changed files.
- Result: `{ Added: [AssetsPath], Removed: [AssetsPath], Changed: [AssetsPath], Failed: [{ Path, Message }] }`.

**NOTE (implementation, M10.5):** the rescan itself finishes in one pass and the imports it queued do not, so
`Wait` waits on the editor's import queue rather than on the rescan. `Failed` lists the assets this refresh added
or changed and found in a failed state when the wait ended -- a rescan cannot fail on its own, and an asset that
failed to import earlier is `asset.info`'s business. The wait is bounded: when it runs out, the answer is the
three lists the rescan produced and what is still running goes to the log.

```json
{}
{ "Added": [ "Audio/clear.wav" ], "Removed": [], "Changed": [], "Failed": [] }
```

**`asset.reimport`**: flags M, P, E, J. Params: `Asset` (AssetRef), `Settings` (object; merge patch into the `.meta` settings). Job result as `asset.import`.

```json
{ "Asset": "Textures/Logo.png", "Settings": { "ColorSpace": "sRGB", "MaxSize": 512 } }
{ "JobID": "6c1d2e3f4a5b6c7e" }
```

**`asset.create`**: flags M, P, E.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Type` | enum `Material`, `Prefab`, `Folder` | yes | — | scenes: `scene.new`; scripts: `script.create` |
| `Path` | AssetsPath | yes | — | extension `.mat` / `.prefab`; a folder has none |
| `Data` | object | no | defaults | Material: material fields ([§6.5](06-Renderer.md)); omitted fields take their defaults. Prefab: a prefab document ([§5.6](05-ECS-Scene.md)); default = one root entity named after the file. |
| `Overwrite` | bool | no | false | |

- Result: `{ Handle: UUID|null (null for folders), Path }`. Not undoable (it is a file operation).

```json
{ "Type": "Material", "Path": "Materials/I.mat", "Data": { "BaseColor": [0.0, 0.9, 0.9, 1.0], "Roughness": 0.35, "Emissive": [0.0, 0.9, 0.9], "EmissiveStrength": 0.6 } }
{ "Handle": "aa00000000000001", "Path": "Materials/I.mat" }
```

**`asset.getData`**: flag P. Params: `Asset` (a `Material`, `Prefab` or `Scene` asset). Result: `{ Data: object }`, the file content with defaults filled in.

```json
{ "Asset": "Materials/I.mat" }
{ "Data": { "Format": "Material", "Version": 1, "Shading": "Lit", "BaseColor": [0, 0.9, 0.9, 1], "Metallic": 0, "Roughness": 0.35, "Emissive": [0, 0.9, 0.9], "EmissiveStrength": 0.6, "AlphaMode": "Opaque" } }
```

**`asset.setData`**: flags M, U, P, E, A.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Asset` | AssetRef | yes | `Material` or `Prefab` |
| `Data` | object | one of | full replacement |
| `Patch` | object | one of | merge patch |

- Result: `{ UndoIndex }`. Executes `SetAssetDataCommand`: writes the file, hot reloads it, and propagates prefabs.

```json
{ "Asset": "Materials/I.mat", "Patch": { "Roughness": 0.2 } }
{ "UndoIndex": 24 }
```

**`asset.move`**: flags M, P, E. Params: `Asset` (an AssetRef or a folder AssetsPath), `NewPath` (AssetsPath, must not exist).
- Moves the file (or folder) and its `.meta`. Handles are unchanged, so references keep working.
- Result: `{ Path }`. Errors: `NotFound`, `ValidationFailed` (target exists, engine asset).

```json
{ "Asset": "Materials/I.mat", "NewPath": "Materials/Pieces/I.mat" }
{ "Path": "Materials/Pieces/I.mat" }
```

**`asset.delete`**: flags M, P, E. Params: `Asset` (AssetRef or folder path), `Force` (bool, default false).
- Moves the file and its `.meta` to the OS trash. If the asset has dependents and `Force` is false → `ValidationFailed` with `data.Dependents`.
- Result: `{ Deleted: [AssetsPath] }`.

```json
{ "Asset": "Materials/Unused.mat" }
{ "Deleted": [ "Materials/Unused.mat" ] }
```

**`asset.thumbnail`**: flags P, F. Params: `Asset`, `Size` (int 32–1024, default 256).
- Renders or loads the cached thumbnail ([§10.3.5](10-Editor.md)).
- Result: `{ PngPath: string (absolute) }`. Errors: `InvalidState` with `--null-gpu`.

```json
{ "Asset": "Prefabs/Block.prefab" }
{ "PngPath": "/home/me/Games/Tetris/Cache/Thumbnails/0f1e2d3c4b5a6978-91ab33c0d2e1f4a5.png" }
```

### 11.4.8 `prefab`

**`prefab.create`**: flags M, U, P, E.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Entity` | EntityRef | yes | — | the root of the subtree |
| `Path` | AssetsPath | yes | — | ends `.prefab` |
| `Overwrite` | bool | no | false | |

- Result: `{ Handle, Path, UndoIndex }`. The entity becomes an instance. Undo removes the instance link but keeps the file ([§10.4.2](10-Editor.md)).

```json
{ "Entity": { "Name": "Block" }, "Path": "Prefabs/Block.prefab" }
{ "Handle": "0f1e2d3c4b5a6978", "Path": "Prefabs/Block.prefab", "UndoIndex": 25 }
```

**`prefab.instantiate`**: flags M, U, P, A.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Prefab` | AssetRef | yes | — | |
| `Parent` | EntityRef or null | no | null | |
| `Translation` | Vec3 | no | the prefab root's | |
| `Rotation` | Quat | no | the prefab root's | exclusive with `EulerAngles` |
| `EulerAngles` | Vec3 (degrees) | no | — | |
| `Scale` | Vec3 | no | the prefab root's | |
| `Name` | string | no | the prefab root's | |
| `Context` | enum | no | §11.3.4 | in `Play`: runtime instantiation with `OnCreate` ([§5.6](05-ECS-Scene.md)) |

- Result: `{ ID (root), IDs: [UUID] (pre-order), UndoIndex? }`.

```json
{ "Prefab": "Prefabs/Block.prefab", "Translation": [3, 5, 0] }
{ "ID": "e1e1e1e1e1e1e1e1", "IDs": [ "e1e1e1e1e1e1e1e1" ], "UndoIndex": 26 }
```

**`prefab.applyOverrides`**: flags M, U, P, E.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Entity` | EntityRef | yes | — | any entity of an instance |
| `Fields` | [string] | no | all overrides | paths like `"Mesh.Materials"` |

- Result: `{ PropagatedInstances: int, UndoIndex }`. Errors: `ValidationFailed` ("entity is not a prefab instance").

```json
{ "Entity": "e1e1e1e1e1e1e1e1", "Fields": [ "Transform.Scale" ] }
{ "PropagatedInstances": 3, "UndoIndex": 27 }
```

**`prefab.revertOverrides`**: flags M, U, P, E. Params as `applyOverrides`, so `Fields` names the paths to put back and an absent or empty list is every claim on the instance. Result `{ UndoIndex }`.

```json
{ "Entity": "e1e1e1e1e1e1e1e1", "Fields": [ "RigidBody.Mass" ] }
{ "UndoIndex": 28 }
```

**`prefab.unpack`**: flags M, U, P, E. Params: `Entity` (any entity of the instance; the whole instance is unpacked, so there is no `Fields`). Result `{ Unpacked: int, UndoIndex }`.

```json
{ "Entity": "e1e1e1e1e1e1e1e1" }
{ "Unpacked": 1, "UndoIndex": 29 }
```

### 11.4.9 `script`

**`script.create`**: flags M, P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Path` | AssetsPath | yes | — | ends `.lua` |
| `Template` | enum `Behaviour`, `Empty` | no | `Behaviour` | |
| `ClassName` | string | no | the stem of `Path` made into a Lua identifier | a Lua identifier `^[A-Za-z_][A-Za-z0-9_]*$`. A file name is not always one -- "Board 2.lua" is a name the content browser picks -- so the stem's characters outside `[A-Za-z0-9_]` become `_` and a leading digit gains a `_`; an explicit `ClassName` that is not an identifier is refused |
| `Overwrite` | bool | no | false | |

- Result: `{ Handle, Path, Source }`.
- Generated source (`{C}` = `ClassName`; tab indentation, LF line endings, one trailing newline):
  - Template `Behaviour`: a local table `{C}` whose only field is an empty `Properties` table; empty methods `{C}:OnCreate()` and `{C}:OnUpdate(dt)` (in that order, separated by blank lines); then `return {C}`. The class model is [§9.2](09-Scripting.md); the callbacks are [§9.3.4](09-Scripting.md).
  - Template `Empty`: `local {C} = {}`, a blank line, `return {C}`.

```json
{ "Path": "Scripts/Board.lua" }
{ "Handle": "abcdef0123456789", "Path": "Scripts/Board.lua", "Source": "local Board = {\n\tProperties = {\n\t}\n}\n..." }
```

**`script.read`**: flag P. Params: `Asset` (AssetRef). Result `{ Handle, Path, Source }`.

```json
{ "Asset": "Scripts/Board.lua" }
{ "Handle": "abcdef0123456789", "Path": "Scripts/Board.lua", "Source": "local Board = { ... }" }
```

**`script.write`**: flags M, P.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Path` | AssetsPath | yes | — | `.lua`; created (with `.meta`) if missing |
| `Source` | string | yes | — | ≤ 4 MiB UTF-8 |

- The file is **always written** (atomically). It is then validated (syntax + `Properties` schema, [§4.4](04-AssetSystem.md)).
- If it is valid, it is hot reloaded ([§9.4](09-Scripting.md)), including into a running play session. If it is invalid, the previous code stays live.
- Result: `{ Handle, Path, Ok: bool, Errors: [{ Line, Column, Message }], Properties: object|null }`. `Properties` is the parsed schema `{ name: { Type, Default, ... } }`.
- Not undoable.

```json
{ "Path": "Scripts/Spinner.lua", "Source": "local S = { Properties = { Speed = { Type = \"Float\", Default = 90 } } }\nfunction S:OnUpdate(dt) end\nreturn S\n" }
{ "Handle": "1212121212121212", "Path": "Scripts/Spinner.lua", "Ok": true, "Errors": [], "Properties": { "Speed": { "Type": "Float", "Default": 90 } } }
```

**`script.validate`**: flag P. Params: exactly one of `Source` (string) or `Asset` (AssetRef).
- Result: `{ Ok, Errors: [{ Line, Column, Message }], Properties: object|null }`. Nothing is written or reloaded.

```json
{ "Source": "local S = {\nreturn S" }
{ "Ok": false, "Errors": [ { "Line": 2, "Column": 1, "Message": "'}' expected (to close '{' at line 1) near 'return'" } ], "Properties": null }
```

**`script.lint`**: flag P. Params: `Asset` (AssetRef; default: all scripts).
- Runs `lua-language-server --check <project> --checklevel=Warning --logpath=<tmp>` if `lua-language-server` is on `PATH`. Otherwise it runs syntax checks only.
- Result: `{ Linter: "LuaLS"|"Syntax", Diagnostics: [{ Path, Line, Column, Severity: "Error"|"Warning"|"Info", Message }] }`.

```json
{}
{ "Linter": "Syntax", "Diagnostics": [] }
```

**`script.reload`**: flag P. Params: `Asset` (AssetRef; default: all scripts). Forces the hot-reload flow.
- Result: `{ Reloaded: [AssetsPath], Errors: [{ Path, Line, Message }] }`.

```json
{ "Asset": "Scripts/Board.lua" }
{ "Reloaded": [ "Scripts/Board.lua" ], "Errors": [] }
```

**`script.apiReference`**: no flags.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Module` | enum `Globals`, `Entity`, `Components`, `Scene`, `Assets`, `Physics`, `Audio`, `Input`, `Time`, `Coroutines`, `UI`, `Debug`, `Log`, `Renderer`, `Application`, `Storage`, `Test` | no | all | the module groups of [§9.6](09-Scripting.md) |

- Result: `{ Markdown }`.

```json
{ "Module": "Input" }
{ "Markdown": "## Input\n\n`Input.IsKeyDown(key) -> bool` ..." }
```

### 11.4.10 `play`

**`play.start`**: flags M, P, E.

| Param | Type | Req | Default |
|---|---|---|---|
| `Deterministic` | bool | no | false |
| `Simulate` | bool | no | false |
| `StartPaused` | bool | no | false |

- Result: `{ State: "Playing"|"Paused" }`. Transition steps as [§10.5.2](10-Editor.md).
- Agents should use `Deterministic: true, StartPaused: true`, then `play.runFrames`, for reproducible observations.

```json
{ "Deterministic": true, "StartPaused": true }
{ "State": "Paused" }
```

**`play.stop`**: flags M, P, R. Params: none. Result `{ State: "Edit", Frames: int (frames simulated in the session), ScriptErrors: int }`.

```json
{}
{ "State": "Edit", "Frames": 360, "ScriptErrors": 0 }
```

**`play.pause`** / **`play.resume`**: flags M, P, R. Params: none. Result `{ State }`.

```json
{}
{ "State": "Paused" }
```

**`play.step`**: flags M, P, R, F. Params: `Frames` (int 1–100000, default 1).
- Pauses if playing, steps the frames ([§10.5.2](10-Editor.md)), and completes when they have run.
- Result: `{ Frame: int }`.

```json
{ "Frames": 10 }
{ "Frame": 130 }
```

**`play.runFrames`**: flags M, P, R, F.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Frames` | int | yes | — | 1–100000 |
| `Realtime` | bool | no | false | false: run uncapped (no VSync) |
| `StopOnError` | bool | no | false | complete early after the first script error |

- From `Paused`, it runs the frames and returns to `Paused`. From `Playing`, it counts N frames.
- Result: `{ Frame, FramesRun, Errors: [{ Seq, Message, File, Line, Entity: UUID|null }] }`. `Errors` holds the script errors that occurred during these frames.

```json
{ "Frames": 120 }
{ "Frame": 120, "FramesRun": 120, "Errors": [] }
```

**`play.waitUntil`**: flags P, R, F.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Lua` | string | yes | — | a chunk that `return`s a value, evaluated in the session VM after each frame's `OnLateUpdate`. Truthy = done. |
| `TimeoutFrames` | int | no | 600 | 1–100000 |

- Advances frames as `runFrames` does (resuming from `Paused` and returning to it).
- Result: `{ Frame, FramesRun, Value: any (the returned value, converted per §11.4.15) }`.
- Errors: `Timeout` (`data.Frames`), `ScriptError` (the chunk raised an error).

```json
{ "Lua": "return Scene.FindByName('Board'):GetScript().Score >= 100", "TimeoutFrames": 3000 }
{ "Frame": 1730, "FramesRun": 1610, "Value": true }
```

**`play.state`**: flag P. Params: none.
- Result: `{ State, Frame, Time: float (TimeSinceStart), Deterministic, Simulate, TimeScale, ScriptErrors: int, FaultedScripts: [{ Entity: UUID, EntityName, Script: AssetsPath }] }`. In `Edit` the play fields are 0, false or empty.

```json
{}
{ "State": "Paused", "Frame": 120, "Time": 2.0, "Deterministic": true, "Simulate": false, "TimeScale": 1.0, "ScriptErrors": 0, "FaultedScripts": [] }
```

**`play.setTimeScale`**: flags M, P, R. Params: `TimeScale` (float 0–100). Result `{ Previous: float }`.

> **NOTE (implementation, M10.6).** `Frame`, `Time` and `TimeScale` are the runtime
> scene's own `TimeState` (03-CoreSystems.md §3.7), not a second clock the editor keeps:
> a session's frame count is the frames its scene has simulated, and the scale is written
> through the scene, so it stops with the session. `play.step` and `play.runFrames` queue
> their frames through `EditorLayer::StepPlay`, which pauses a running session first, so
> both end in `Paused` and both answer with the frame the session reached. `ScriptErrors`,
> `FaultedScripts` and `runFrames`' `Errors` are empty in this build: they are §9's, and
> there is no VM yet. `play.waitUntil` answers `Unsupported` rather than a timeout, because
> there is no VM to evaluate the chunk in.

```json
{ "TimeScale": 4.0 }
{ "Previous": 1.0 }
```

### 11.4.11 `input` (flags M, P, R for all)

**How injection works:**
- Injected events apply at the start of the next simulated frame (the next frame in which `OnUpdateRuntime` runs), through `Input::Inject` ([§3.6](03-CoreSystems.md)).
- These commands do not advance frames: follow them with `play.runFrames` or `play.step`.
- Result for all of them: `{ AppliesAtFrame: int }`.

**`input.key`**:

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Key` | string | yes | — | a `KeyCode` name ([§3.6](03-CoreSystems.md)) |
| `Mode` | enum `Tap`, `Press`, `Release` | no | `Tap` | `Tap` = down for `Frames` frames, then up; `Press` = down until a `Release` |
| `Frames` | int | no | 1 | 1–100000 (Tap only) |

```json
{ "Key": "Space", "Mode": "Tap" }
{ "AppliesAtFrame": 121 }
```

**`input.action`**: drives an action directly through `Input::InjectAction(name, value, frames)` ([§3.6.3](03-CoreSystems.md)). The action is Down with `Value` for `Frames` frames, then released. The release frame reports `IsActionReleased`. Actions are one-directional, so values are in [0, 1].

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Action` | string | yes | — | an action defined in `Settings.Input` (else `NotFound`) |
| `Value` | float | no | 1.0 | (0, 1] |
| `Frames` | int | no | 1 | 1–100000. To hold an action, pass a large value; a later `input.action` for the same action replaces the earlier one. |

```json
{ "Action": "MoveLeft", "Frames": 1 }
{ "AppliesAtFrame": 121 }
```

**`input.mouse`**:

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Position` | Vec2 | no | unchanged | **logical pixels** (§11.3.1) relative to the game view, origin top-left. The engine multiplies by the content scale `s` and injects the result as the framebuffer-pixel mouse position of [§3.6.3](03-CoreSystems.md). |
| `Button` | enum `Left`, `Right`, `Middle`, `Button4`–`Button8` | no | — | used with `Mode` |
| `Mode` | enum `Tap`, `Press`, `Release` | no | `Tap` | |
| `Frames` | int | no | 1 | |
| `Scroll` | Vec2 | no | — | applied for one frame |

At least one of `Position`, `Button` or `Scroll` is required.

```json
{ "Position": [360, 450], "Button": "Left", "Mode": "Tap" }
{ "AppliesAtFrame": 121 }
```

**`input.gamepad`**:

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Index` | int | no | 0 | 0–3. Injection marks the gamepad connected for the session. |
| `Button` | enum (as `GamepadButton`, [§10.2.2](10-Editor.md)) | one of | — | with `Mode` and `Frames` as for keys |
| `Axis` | enum (as `GamepadAxis`) | one of | — | with `Value`, which stays until changed: −1–1 for sticks (+Y = up), 0–1 for triggers |
| `Mode` | enum | no | `Tap` | |
| `Frames` | int | no | 1 | |
| `Value` | float | with `Axis` | — | |

```json
{ "Axis": "LeftX", "Value": -1.0 }
{ "AppliesAtFrame": 121 }
```

> **NOTE (implementation, M10.6).** A `Tap` injects its press at once and schedules
> its release on the context (`EditorContext::GetPendingInput`), because these commands
> do not advance frames and so cannot wait for the frame that releases it; the editor
> injects what is due after each frame's scene update, and stopping a session drops what
> is still pending -- nothing is left to release it in. `AppliesAtFrame` is the frame the
> session will simulate next, read from the runtime scene's own frame count. An unknown
> key, button, axis or action is `NotFound`, and `input.action` needs the action to be
> one the open project defines. `Advance` is the one part of the namespace that
> moves the session on: the frames the steps are spread over are queued through
> `play.step`'s own mechanism and the command answers when that queue empties.

**`input.sequence`**: flag F (completes when the last step has been applied).

| Param | Type | Req | Rules |
|---|---|---|---|
| `Steps` | array | yes | 1–10000 items `{ Frame: int ≥ 0 (offset from the next simulated frame), Command: "input.key"\|"input.action"\|"input.mouse"\|"input.gamepad", Params: object }` |
| `Advance` | bool | no (default true) | true: run frames until the last step's frame has been simulated; false: just schedule and return at once |

- Result: `{ FirstFrame, LastFrame }`.

```json
{ "Steps": [ { "Frame": 0, "Command": "input.action", "Params": { "Action": "Rotate" } },
             { "Frame": 10, "Command": "input.action", "Params": { "Action": "HardDrop" } } ] }
{ "FirstFrame": 121, "LastFrame": 131 }
```

### 11.4.12 `viewport`

> **NOTE (implementation, M10.6/M10.8).** All eight commands of this section are
> registered. The three that came last take what `viewport.screenshot` already had — a
> frame the panel renders on demand at a size that is asked for — and one more thing each:
>
> - **`viewport.pick`** renders the frame offscreen at the size that follows from the
>   caller's `Width × Height` and the window's content scale (§11.3.1), then asks
>   `EntityPicker::PickImmediate` (§6.12.2), which renders nothing of its own and reads
>   the texel of the frame it was given. Empty space is `null`.
> - **`viewport.captureSequence`** queues the frames in batches of `Every` through the
>   play session's step queue (§10.5.1) and takes a picture after every full batch, so it
>   is the one command here whose flag F really spans frames: the request is open across
>   the run. A batch shorter than `Every` is the remainder of `Frames`; it is run, and no
>   picture follows it, because the pictures are of frames `k × Every`. The files are
>   `<stamp>-seq-NNN.png` in `.basalt/screenshots`, beside the screenshots rather than in
>   a folder of their own, because the 500-file prune below reads that folder alone.
>   `Frames / Every` is refused with `ValidationFailed` outside 1–120 — a call that could
>   not return a single picture is a caller's mistake rather than an empty answer.
> - **`viewport.captureRenderDoc`** is registered with the documented precondition and
>   nothing else; see the note under it.

**`viewport.screenshot`**: flags P, F.

> **NOTE (implementation, M10.8).** Registered, with four differences from the algorithm
> below, each of which is smaller rather than larger than the promise:
>
> - **Flag F is not set.** The handler runs at the top of `EditorLayer::OnUpdate`, before
>   any command list is open (§11.6.1), so the capture is one extra render *between*
>   frames and never spans one. A client that tolerates `Pending` sees an answer; a client
>   that does not, is told the truth rather than made to wait for a continuation.
> - **The frame is rendered by the viewport panel's own renderer**, resized to the size
>   asked for and resized back inside the same handler, rather than by a second renderer of
>   its own. Nothing is presented at the capture size: the next frame renders at the size
>   the panel measures.
> - **The pixels come from `Output`, not `Ldr`.** `Output` is the image the panel shows —
>   after the tonemapper and the anti-aliasing pass — and it is already at the output size,
>   where `Ldr` is at the internal one and would need a resample of its own (§6.6.1).
> - **The PNG is encoded on the main thread**, where the pixels already are. At 1280×720
>   stb_image_write costs a few milliseconds, which is less than the frame the capture just
>   rendered.
>
> Two details the table below does not spell out: the post-process chain follows a *named*
> camera (`Scene::SetRenderCamera` re-runs §6.4.4's step 5 for that entity, because the
> camera and its grading live on one entity), and a `Camera` that is a bare UUID string is
> an entity like `{ "ID": … }` is (§11.3.2), so the two names are tried first.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Camera` | `"Editor"`, `"Game"` or EntityRef | no | `"Game"` while playing, else `"Editor"` | `Game` = the primary camera; an EntityRef must have `Camera` |
| `Width` / `Height` | int | no | 1280 / 720 | 16–8192 **physical (output) pixels** (§11.3.1): the PNG is exactly this size, whatever the content scale |
| `Path` | string | no | `.basalt/screenshots/<yyyyMMdd-HHmmss-SSS>-<camera>.png` | absolute or project-relative; must end `.png` |
| `Overlays` | bool | no | false | editor grid, icons, selection outline and collider lines (editor camera only) |
| `DebugView` | enum `Lit`, `Normals`, `AmbientOcclusion`, `ShadowCascades`, `Overdraw`, `Wireframe` (the `DebugViewMode` names of [§6.17](06-Renderer.md)) | no | `Lit` | |
| `ReturnBase64` | bool | no | false | also return the PNG bytes |
| `Context` | enum | no | §11.3.4 | |

- **Algorithm:**
  1. Build a `RenderScene` from the context scene with the chosen camera.
  2. Render into a dedicated offscreen target of the requested size (a full frame, without advancing the simulation).
  3. Copy `LDR` to a staging texture and submit.
  4. The continuation polls the frame fence each frame (never blocking), then maps and copies the pixels.
  5. A worker encodes the PNG (stb_image_write); the request completes when the file exists.
- `.basalt/screenshots/` keeps at most 500 files; the oldest are deleted.
- Result: `{ PngPath (absolute), Width, Height, Frame, PngBase64? }`. `Bytes` — the size of
  the file on disk — is returned as well, so a client can show it without reading it.
- Errors: `InvalidState` (`--null-gpu`), `NotFound` ("no primary camera", entity without `Camera`).

```json
{ "Camera": "Game", "Width": 720, "Height": 900 }
{ "PngPath": "/home/me/Games/Tetris/.basalt/screenshots/20261212-100512-031-Game.png", "Width": 720, "Height": 900, "Frame": 120 }
```

**`viewport.captureSequence`**: flags P, R, F.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Frames` | int | yes | — | 1–6000 |
| `Every` | int | no | 1 | 1–600; `Frames / Every ≤ 120` |
| `Camera`, `Width`, `Height`, `DebugView` | as `screenshot` (`Width`/`Height` in physical pixels) | no | `Game`, 640, 360, `Lit` | |

- Advances `Frames` frames (as `runFrames`) and captures after every `Every`-th frame (frames `k × Every` for k = 1 … `Frames / Every`, rounded down).
- Result: `{ PngPaths: [string], Frame }`.

```json
{ "Frames": 60, "Every": 20 }
{ "PngPaths": [ ".../seq-000.png", ".../seq-001.png", ".../seq-002.png" ], "Frame": 180 }
```

**`viewport.getCamera`**: flag P. Params: none.
- Result: `{ Position: Vec3, Rotation: Quat, Pitch: float, Yaw: float, FocalPoint: Vec3, FocalDistance: float, FieldOfView: float }`.

```json
{}
{ "Position": [0, 3, 10], "Rotation": [-0.130526, 0, 0, 0.991445], "Pitch": -15, "Yaw": 0, "FocalPoint": [0, 0.41, 0.34], "FocalDistance": 10, "FieldOfView": 60 }
```

**`viewport.setCamera`**: flag P.

| Param | Type | Req | Rules |
|---|---|---|---|
| `Position` | Vec3 | yes | |
| `Rotation` | Quat | one of | roll is discarded |
| `LookAt` | Vec3 | one of | must differ from `Position` |
| `FocalDistance` | float | no | 0.05–100000; with `LookAt` it defaults to the distance to that point |

- Result: `{ Pitch, Yaw }`.

```json
{ "Position": [4.5, 9.5, 30], "LookAt": [4.5, 9.5, 0] }
{ "Pitch": 0, "Yaw": 0 }
```

**`viewport.focus`**: flag P. Params: `Entity` (EntityRef). Frames the entity instantly (no animation over RPC). Result `{ Position, FocalDistance }`.

```json
{ "Entity": { "Name": "Board" } }
{ "Position": [0, 0, 2.08], "FocalDistance": 2.08 }
```

**`viewport.pick`**: flags P, F.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `X`, `Y` | float | yes | — | **logical pixels** (§11.3.1) in a view of logical size `Width × Height`, origin top-left; `0 ≤ X < Width`, `0 ≤ Y < Height` |
| `Width` / `Height` | int | no | 1280 / 720 | 16–8192 logical pixels |
| `Camera` | as `screenshot` | no | as `screenshot` | |

- **Algorithm:** with content scale `s`, render one frame offscreen at output size `round(Width × s) × round(Height × s)` physical pixels, then call `EntityPicker::PickImmediate` ([§6.12.2](06-Renderer.md)) with `(floor(X × s), floor(Y × s))`.
- Result: `{ Entity: UUID|null }`. `PickImmediate` returns UUID 0 for empty space, which the result reports as `Entity: null`.

```json
{ "X": 640, "Y": 360 }
{ "Entity": "4f0c2a9b8d7e6f51" }
```

**`viewport.setDebugView`**: flag P. Params: `View` (enum as `DebugView`). Sets the editor Viewport panel's view. Result `{ Previous }`.

```json
{ "View": "AmbientOcclusion" }
{ "Previous": "Lit" }
```

**`viewport.captureRenderDoc`**: flag F. Params: none (`{}`). Captures one full engine frame with the RenderDoc in-app API, for GPU debugging ([§15](15-AgentsAndSkills.md) debug-gpu skill). Works in `Edit` and in play mode, windowed or headless.
- **Precondition:** the RenderDoc API is loaded. That happens only when the editor was started with `--renderdoc` ([§1.9.1](01-Architecture.md)), RenderDoc is installed, and the build is not Dist. Otherwise → `InvalidState` with `data.Reason: "RenderDocNotLoaded"` and message `"RenderDoc is not loaded (start the editor with --renderdoc)"`. With `--null-gpu` the API is never loaded, so the same error applies.
- **Algorithm:**
  1. Set the capture path template to `<Project>/.basalt/renderdoc/<yyyyMMdd-HHmmss-SSS>` (with no project open: `<UserConfigDir>/BasaltEditor/renderdoc/<yyyyMMdd-HHmmss-SSS>`). RenderDoc appends its own suffix and `.rdc`.
  2. At the start of the next frame's rendering, call `StartFrameCapture` with the device pointer derived from the `VkInstance` (`RENDERDOC_DEVICEPOINTER_FROM_VKINSTANCE`) and a null window handle, so the capture works without a swapchain. After that frame's command lists are submitted, call `EndFrameCapture` with the same arguments.
  3. If `EndFrameCapture` returns 0 → `DeviceError` (`Device: "Gpu"`, message `"RenderDoc capture failed"`). Otherwise read the newest capture with `GetNumCaptures` / `GetCapture` and complete.
- RenderDoc's own capture hotkeys are disabled at load (`SetCaptureKeys` with an empty list). The editor's F12 shortcut ([§10.3.12](10-Editor.md)) runs this command.
- `.basalt/renderdoc/` keeps at most 20 captures; the oldest are deleted.
- RenderDoc API names verified against `renderdoc_app.h` on the RenderDoc `v1.x` branch (in-app API `1.6.0`, `eRENDERDOC_API_Version_1_6_0`), checked 2026-12-12. RenderDoc is a run-time tool, not a pinned dependency of [§2.3](02-RepoAndBuild.md).
- Result: `{ CapturePath: string (absolute), Frame: int }`.

> **NOTE (implementation, M10.6).** Registered, and it can only answer the precondition
> error so far: this build has no loader for the in-app API, so `--renderdoc` loads
> nothing and the error is the same with the flag as without it. What is missing is the
> `RENDERDOC_GetAPI` load, the capture keys, the capture path template and the two
> markers around one frame. The ABI is a run-time contract that cannot be checked without
> a RenderDoc installation, and no CI job has one, so it is written against the header
> with the debug-gpu work rather than from memory (§15). Until then the coverage gate
> carries the command as deferred (§13.6.3), and the F12 shortcut of
> [§10.3.12](10-Editor.md) calls this command and shows what it says.


```json
{}
{ "CapturePath": "/home/me/Games/Tetris/.basalt/renderdoc/20261212-101530-004_frame412.rdc", "Frame": 412 }
```

### 11.4.13 `selection`

**`selection.get`**: flag P. Result: `{ Entities: [UUID], Active: UUID|null }`.

```json
{}
{ "Entities": [ "4f0c2a9b8d7e6f51" ], "Active": "4f0c2a9b8d7e6f51" }
```

**`selection.set`**: flag P. Params: `Entities` ([EntityRef], 0–10000; the last one becomes active). Not undoable. Result `{ Entities: [UUID] }`.

```json
{ "Entities": [ { "Name": "Floor" } ] }
{ "Entities": [ "4f0c2a9b8d7e6f51" ] }
```
**NOTE (implementation, M10.3):** `selection.get` and `selection.set` read and write the same `Selection` object the hierarchy panel writes, so what an agent selects is what the user sees and back. `selection.set` resolves every reference against the *edit* scene before it selects anything, and the first one that does not resolve fails the whole call: a half-applied selection is worse than an error. The flags are `P` only -- selection is editor state, not scene state, so it never reaches the undo stack.



### 11.4.14 `log`

**`log.poll`**: no flags.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `After` | int | no | 0 | return records with `Seq > After` |
| `MinLevel` | enum `Trace`, `Info`, `Warn`, `Error`, `Critical` | no | `Info` | |
| `Tags` | [string] | no | all | [§3.2](03-CoreSystems.md) tags |
| `Limit` | int | no | 500 | 1–5000 |

- Result: `{ Records: [{ Seq, Time, Level, Logger: "Core"|"Script", Tag, Message, File: string|null, Line: int|null }], Next: int (pass as After), Dropped: bool }`. `Dropped` is true when records after `After` were already evicted from the 10,000-record ring.

```json
{ "After": 0, "MinLevel": "Warn" }
{ "Records": [ { "Seq": 88, "Time": "2026-12-12T10:05:00.100Z", "Level": "Error", "Logger": "Script", "Tag": "Script", "Message": "attempt to index a nil value (field 'Text')", "File": "Scripts/Board.lua", "Line": 88 } ], "Next": 88, "Dropped": false }
```

> **NOTE (implementation, M10.6).** `log.poll` reads the log's own ring buffer
> (03-CoreSystems.md §3.2) through `Log::Query`, so its sequences are the log's and
> `Dropped` is the ring's eviction flag. `log.clear` writes the Console panel's cut-off
> rather than emptying anything: `EditorContext::SetConsoleClearedThrough`, which the
> panel applies to its own filter, and a later poll still answers with every record.

**`log.clear`**: no flags. Params: none. Hides older records from the Console panel only; `log.poll` is unaffected.
- Result: `{ Seq: int (the current sequence number) }`.

```json
{}
{ "Seq": 88 }
```

### 11.4.15 `lua`

**`lua.eval`**: flag P (and F when `Frames > 0`).

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Code` | string | yes | — | a Lua chunk, ≤ 1 MiB |
| `Context` | enum | no | §11.3.4 | |

- **`Play` context:** runs in the session VM, with full API access including writes. Writes are not undoable.
- **`Edit` context:** runs in a scratch VM with the full **read** API over the edit scene. Any write (component field assignment, `Scene.CreateEntity`, `Destroy` and every other mutating call) raises `"read-only in Edit context"` ([§9.7.3](09-Scripting.md)). Agents mutate the edit scene only through commands, so every change is undoable.
- Same sandbox and watchdog as scripts ([§9.3](09-Scripting.md)).
- **Return-value conversion:**

| Lua value | JSON |
|---|---|
| `nil` | `null` |
| boolean, number, string | the same; NaN/Inf become `null` |
| table with keys exactly `1..n` | array |
| any other table | object (non-string keys converted with `tostring`) |
| `Vec2`/`Vec3`/`Vec4`/`Quat` | array |
| `Entity` | `{ "ID", "Name" }` |
| asset | `{ "ID", "Path", "Type" }` |
| function / thread / other userdata | `"<function>"`, `"<thread>"`, `"<userdata>"` |

  Nesting deeper than 16 levels gives `"<depth limit>"`; a cycle gives `"<cycle>"`. A chunk returning several values → an array of them.
- Result: `{ Result: any, Logs: [string] }`. `Logs` holds `print` and `Log.*` output from the chunk.
- Errors: `ScriptError` (`File: "eval"`, `Line`, `Traceback`).

```json
{ "Code": "local b = Scene.FindByName('Board'):GetScript()\nreturn { Score = b.Score, Lines = b.LinesCleared }" }
{ "Result": { "Score": 100, "Lines": 1 }, "Logs": [] }
```

### 11.4.16 `shaders`

**`shaders.reload`**: flag M.
- Only in editor builds where ShaderMake and DXC are present (source builds). Otherwise → `InvalidState` ("shader compiler not available").
- Recompiles changed `.hlsl` files and recreates the affected pipelines ([§6.3](06-Renderer.md)).
- Result: `{ Recompiled: [string], Errors: [{ File, Line, Message }] }`. On errors the old shaders stay active.

```json
{}
{ "Recompiled": [ "ForwardLit.hlsl" ], "Errors": [] }
```

### 11.4.17 `events`

**`events.poll`**: no flags.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `After` | int | no | 0 | |
| `Types` | [enum] | no | all | the types below |
| `Limit` | int | no | 500 | 1–5000 |

- Result: `{ Events: [{ Seq, Time, Type, Data }], Next, Dropped }`. Events live in a 10,000-entry ring with their own sequence numbers (independent of log sequences).

| `Type` | `Data` |
|---|---|
| `ScriptError` | `{ Script: AssetsPath, Entity: UUID\|null, EntityName: string\|null, Callback: string, Message, File, Line, Traceback }` |
| `PlayStateChanged` | `{ From, To, Frame }` |
| `SceneChanged` | `{ Handle: UUID\|null, Path: string\|null, Reason: "Opened"\|"New"\|"Saved"\|"Recovered"\|"Closed" }` |
| `ProjectChanged` | `{ Path: string\|null, Reason: "Opened"\|"Created"\|"Closed"\|"SettingsChanged" }` |
| `AssetImported` | `{ Handle, Path, Type, Reimport: bool }` |
| `AssetFailed` | `{ Path, Message }` |
| `AssetRemoved` | `{ Handle, Path }` |
| `JobFinished` | `{ JobID, Kind, State, Error: string\|null }` |
| `TestFinished` | `{ Name, Status, Frames, Message: string\|null }` |
| `UndoStackChanged` | `{ Current, Reason: "Execute"\|"Undo"\|"Redo"\|"Cleared" }` |

```json
{ "After": 40, "Types": [ "ScriptError", "JobFinished" ] }
{ "Events": [ { "Seq": 41, "Time": "2026-12-12T10:06:00.000Z", "Type": "JobFinished", "Data": { "JobID": "6c1d2e3f4a5b6c7d", "Kind": "Import", "State": "Succeeded", "Error": null } } ], "Next": 41, "Dropped": false }
```

> **NOTE (implementation, M10.6).** The bus is `EditorEvents`, owned by `EditorContext`
> and published to from the subsystems that change something: `PlayStateChanged` from
> the play transitions, `JobFinished` from the job manager's finished hook. The rest of
> the table is still to come -- `ScriptError` and `TestFinished` are §9's, and the asset,
> scene, project and undo types have no publisher yet -- so `events.poll` answers with
> what has been published and says nothing about what has not.

### 11.4.18 `stats`

**`stats.get`**: no flags. Params: none.
- Result:
  - `Frame` (int), `FrameTimeMs` (CPU, mean of the last 60 frames), `Fps` (`1000 / FrameTimeMs`);
  - `Renderer`: the `RendererStats` struct of [§6.15](06-Renderer.md), field for field, plus the smoothed timings:

    | Key | Type | Source |
    |---|---|---|
    | `DrawCalls` | int | `RendererStats::DrawCalls` |
    | `OpaqueDrawCalls` | int | `RendererStats::OpaqueDrawCalls` |
    | `Instances` | int | `RendererStats::Instances` |
    | `Triangles` | int | `RendererStats::Triangles` |
    | `VisibleSubmeshes` | int | `RendererStats::VisibleSubmeshes` |
    | `CulledSubmeshes` | int | `RendererStats::CulledSubmeshes` |
    | `CulledObjects` | int | `RendererStats::CulledObjects` |
    | `Lights` | int | `RendererStats::Lights` |
    | `ShadowViews` | int | `RendererStats::ShadowViews` |
    | `GpuFrameMs` | float | `RendererStats::GpuFrameMs` (raw) |
    | `GpuFrameMsSmoothed` | float | exponential moving average of `GpuFrameMs`, α = 0.1 ([§6.15](06-Renderer.md)) |
    | `Passes` | array of `{ Name: string, GpuMs: float, GpuMsSmoothed: float }` | `RendererStats::PassGpuMs` in pass order, hooks included. `Name` is the pass's exact marker name ([§6.6.1](06-Renderer.md): `FrameSetup`, `Shadows`, `DepthPrepass`, `LightCulling`, `GTAO`, `ForwardOpaque`, `Skybox`, `ForwardTransparent`, `DebugLines`, `Bloom`, `AutoExposure`, `Tonemap`, `AntiAliasing`, `Overlay`, `Present`) or the hook's `RenderPassHook::GetName()` (editor hooks: `EntityIdPass`, `Grid`, `Icons`, `SelectionOutline`); `GpuMs` is raw; `GpuMsSmoothed` is the EMA (α = 0.1) kept per name. A pass that did not run this frame is absent. |
    | `GpuMemoryBytes` | int | `RendererStats::GpuMemoryBytes` (the `GpuMemoryTracker` estimate) |

    Counts are for the latest rendered frame; GPU timings are from 2 frames earlier ([§6.15](06-Renderer.md)). In the editor these are the stats of the view rendered for the Game View while playing, else of the editor Viewport.
  - `Entities` (int, context scene), `PhysicsBodies` (int, 0 in `Edit`);
  - `LuaMemoryKB` (int, or null in `Edit`);
  - `AssetsLoaded`, `JobsRunning` (int).
- With `--null-gpu`, `Renderer` is null.

> **NOTE (implementation, M10.6).** `Frame` and `FrameTimeMs` are the editor's own:
> `EditorLayer` counts every frame and keeps the mean of the last 60 CPU frame times,
> which is also the window the stats panel plots. The `*Smoothed` fields answer with the
> raw time for now -- the moving average belongs to the panel that draws it, and nothing
> keeps one for a caller that never opens it.

```json
{}
{ "Frame": 900, "FrameTimeMs": 4.1, "Fps": 243.9,
  "Renderer": { "DrawCalls": 14, "OpaqueDrawCalls": 9, "Instances": 212, "Triangles": 2544, "VisibleSubmeshes": 212, "CulledSubmeshes": 0, "CulledObjects": 0, "Lights": 1, "ShadowViews": 4,
                "GpuFrameMs": 3.2, "GpuFrameMsSmoothed": 3.15,
                "Passes": [ { "Name": "FrameSetup", "GpuMs": 0.02, "GpuMsSmoothed": 0.02 }, { "Name": "Shadows", "GpuMs": 0.4, "GpuMsSmoothed": 0.41 },
                            { "Name": "DepthPrepass", "GpuMs": 0.2, "GpuMsSmoothed": 0.19 }, { "Name": "ForwardOpaque", "GpuMs": 1.1, "GpuMsSmoothed": 1.08 } ],
                "GpuMemoryBytes": 113770496 },
  "Entities": 215, "PhysicsBodies": 0, "LuaMemoryKB": 812, "AssetsLoaded": 19, "JobsRunning": 0 }
```

(The example lists four passes only; a real result has one entry per pass and hook that ran, in pass order.)

### 11.4.19 `test`

Test files live in `<Project>/Tests/<Name>.test.lua` ([§9.8](09-Scripting.md)). `Name` matches `^[A-Za-z][A-Za-z0-9_]{0,63}$`.

**`test.list`**: flag P.
- Result: `{ Tests: [{ Name, Path (project-relative), Tags: [string] }] }`, sorted by name.
- A file with `Tests = { ... }` contributes one entry per case, named `<file stem>/<case>` ([§9.8.1](09-Scripting.md)).
- An invalid file is listed with `"Tags": []` and fails as `Error` when run.

```json
{}
{ "Tests": [ { "Name": "LineClear", "Path": "Tests/LineClear.test.lua", "Tags": [ "Gameplay" ] } ] }
```

**`test.create`**: flags M, P. Params: `Name`, `Scene` (AssetRef, default = `StartupScene`), `Overwrite` (bool, default false).
- Writes a test file ([§9.8](09-Scripting.md)) that returns a table with `Scene` = the scene's assets-relative path, `TimeoutFrames = 3600`, and a `Run` function that calls `Test.WaitFrames(1)` then `Test.Pass()`.

- Result: `{ Name, Path, Source }`.

```json
{ "Name": "Movement" }
{ "Name": "Movement", "Path": "Tests/Movement.test.lua", "Source": "return {\n\tScene = \"Scenes/Main.scene\",\n..." }
```

**`test.read`**: flag P. Params: `Name`. Result `{ Name, Path, Source }`. Errors: `NotFound` (`What: "Test"`).

```json
{ "Name": "Movement" }
{ "Name": "Movement", "Path": "Tests/Movement.test.lua", "Source": "return { ... }" }
```

**`test.write`**: flags M, P. Params: `Name`, `Source` (≤ 4 MiB).
- Always writes the file, then validates its syntax and that it returns a table with a `Run` function and a `Scene` string.
- Result: `{ Name, Path, Ok, Errors: [{ Line, Column, Message }] }`.

```json
{ "Name": "LineClear", "Source": "return { Scene = \"Scenes/Main.scene\", Run = function() Test.Pass() end }" }
{ "Name": "LineClear", "Path": "Tests/LineClear.test.lua", "Ok": true, "Errors": [] }
```

**`test.run`**: flags M, P, E, J.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Filter` | string | no | `*` | a glob over test names (`LineClear*`, `Board/*`), or `tag:<Tag>` |
| `StopOnFailure` | bool | no | false | |
| `Coverage` | bool | no | false | count script API calls; the job result gets `Coverage`, and the run counts as failed if any entry is uncovered (as `--coverage`) |
| `JUnitPath` | string | no | `.basalt/test-results/junit.xml` | project-relative or absolute |

- Each test runs on its **own** `Scene` instance loaded from the test's scene file (not the edit scene), following the runner semantics of [§9.8.2](09-Scripting.md): deterministic unless the file says otherwise, seeded from `Settings.Test.Seed`, rendering offscreen. The editor state is unchanged afterwards.
- While the job runs, the Busy rules of §11.2.4 apply.
- Job result: `{ Passed, Failed, Errored, DurationSeconds, JUnitPath, Results: [{ Name, Path, Status: "Passed"|"Failed"|"Error", Frames, DurationSeconds, Message: string|null, File: string|null, Line: int|null, Screenshots: [string], Log: [string] (last 50 records, failures only) }], Coverage: { Covered: int, Total: int, Uncovered: [string] } | null }`.
  - A timeout is `Failed` with the message `"timed out after <n> frames"`.
  - `Error` means the test file itself is invalid.
- The job **succeeds** even when tests fail. It fails (`JobFailed`) only if the run itself could not execute, for example when no test matched or a test file is unreadable.

```json
{ "Filter": "*" }
{ "JobID": "7a7a7a7a7a7a7a7a" }
```

> **NOTE (implementation, M11.8).** All five commands are implemented over
> `ScriptTestRun` (`Editor/Source/Editor/Testing/ScriptTestBatch.{h,cpp}`), which drives one
> play session one frame at a time so `job.status` shows a real `Progress` and `Phase`
> instead of a job that is somehow finished in one frame. Four points the section left open:
>
> - **The Busy rules of §11.2.4 are enforced through the dispatcher's `SetBusyCheck`,** and
>   the hook blocks a `Mutating` command, `play.*` and `input.*`, and nothing else: an agent
>   must still be able to watch a run with `test.list`, `job.status` and `editor.getState`.
>   The editor layer holds the run as a shared pointer plus the job id rather than a flag, so
>   the rule cannot outlive the run -- and `CloseProject` clears it, because a job cancelled
>   that way is never asked to finish.
> - **A `Filter` that matches nothing is answered by the call, not by the job.** §11.4.19
>   lists "no test matched" as a `JobFailed` case; the selection is resolved in the handler
>   instead, so the agent gets §9.8's own `ValidationFailed` for it without paying for a job.
>   An unreadable *individual* file is still discovered by the run and comes back as an
>   `Error` result, which is what §9.8.2 wants; a project with no `Tests` directory at all is
>   a `NotFound`. A `JobFailed` is left for the cases the run cannot survive -- the report
>   could not be written, or the run was cancelled.
> - **`Coverage` resolves the sentence's two halves against each other.** The run counts as
>   failed when an entry is uncovered, and the job succeeds even when tests fail: a failing
>   *test* is a result, a failing *gate* is a run that did not do its job. So the gate fails
>   the job with `JobFailed`, and `error.data` carries `Covered`, `Total` and `Uncovered`,
>   because a failed job's `Result` is not read.
> - **`Errors[].Column` is always 0.** The syntax check is `LoadString`'s, which reports a
>   line and no column; §9.8's own errors do not carry one either.

### 11.4.20 `export`

**`export.validate`**: flags P, E, F. Params: none.
- Runs the validation rules of [§12.2.1](12-Export.md).
- Result: `{ Ok: bool, Errors: [ExportMessage], Warnings: [ExportMessage] }`. `ExportMessage = { Code: "E001"…"E014" | "W001"…"W006", Message, AssetPath: string ("" if none), Line: int (0 if none) }`, with the exact codes and messages of §12.2.1.

```json
{}
{ "Ok": true, "Errors": [], "Warnings": [ { "Code": "W006", "Message": "Company is 'DefaultCompany'; set Company in Project Settings before distributing.", "AssetPath": "", "Line": 0 } ] }
```

**`export.build`**: flags M, P, E, J.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `OutputDir` | string | no | `<Project>/Build/<Platform>` | absolute or project-relative |
| `Config` | enum `Dist`, `Release` | no | `Dist` | |
| `SmokeTestFrames` | int | no | 300 | 0–100000; 0 skips the smoke test |
| `RuntimeDirectory` | string | no | search order of [§12.1.1](12-Export.md) | absolute path to a runtime directory |

- Job result: the `ExportResult` of [§12.2](12-Export.md) as JSON: `{ PackagePath, ExecutablePath, GamePakSize, EnginePakSize, AssetCount, Warnings: [ExportMessage], SmokeTest: { Ran, Passed, ExitCode, Frames, Summary, LogTail: [string] } }`.
- The job fails (`job.status.State = "Failed"`; `job.wait` → `JobFailed`) if:
  - validation reports an E-code (`data.Messages` = the `ExportMessage` list);
  - a pipeline step fails;
  - the smoke test fails: `"Smoke test failed: <Summary>"`, with the full `ExportResult` in `data.ExportResult`. The package is still finalised, so it can be inspected.
- Errors (immediate): `Busy` if another export is running.

```json
{ "SmokeTestFrames": 300 }
{ "JobID": "8b8b8b8b8b8b8b8b" }
```

### 11.4.21 `job`

**`job.status`**: no flags. Params: `JobID`.
- Result: `{ JobID, Kind: "Import"|"Reimport"|"TestRun"|"Export", State: "Queued"|"Running"|"Succeeded"|"Failed"|"Cancelled", Progress: float (0–1), Phase: string, Result: object|null, Error: { code, message, data }|null, StartTime, EndTime: Time|null }`.
- Errors: `NotFound`.

```json
{ "JobID": "8b8b8b8b8b8b8b8b" }
{ "JobID": "8b8b8b8b8b8b8b8b", "Kind": "Export", "State": "Running", "Progress": 0.62, "Phase": "Cook", "Result": null, "Error": null, "StartTime": "2026-12-12T10:20:00.000Z", "EndTime": null }
```

**`job.wait`**: flag F.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `JobID` | UUID | yes | — | |
| `TimeoutMs` | int | no | 600000 | 0–3600000 |

- Result: as `job.status`, once the job is finished.
- Errors: `Timeout` (`data.State`), `JobFailed` (the job failed; `data.Log`).
- The HTTP deadline is extended automatically to `TimeoutMs + 5000`.

```json
{ "JobID": "8b8b8b8b8b8b8b8b" }
{ "JobID": "8b8b8b8b8b8b8b8b", "Kind": "Export", "State": "Succeeded", "Progress": 1.0, "Phase": "Done",
  "Result": { "PackagePath": "/home/me/Games/Tetris/Build/Linux/Tetris", "ExecutablePath": "/home/me/Games/Tetris/Build/Linux/Tetris/Tetris", "GamePakSize": 1302211, "EnginePakSize": 9811022, "AssetCount": 19, "Warnings": [],
              "SmokeTest": { "Ran": true, "Passed": true, "ExitCode": 0, "Frames": 300, "Summary": "SMOKE TEST PASSED frames=300 errors=0", "LogTail": [] } }, "Error": null, "StartTime": "2026-12-12T10:20:00.000Z", "EndTime": "2026-12-12T10:20:21.400Z" }
```

**`job.cancel`**: no flags. Params: `JobID`. Result `{ State }` (§11.6).

```json
{ "JobID": "6c1d2e3f4a5b6c7d" }
{ "State": "Cancelled" }
```

**`job.list`**: no flags. Params: `IncludeFinished` (bool, default true).
- Result: `{ Jobs: [job.status objects without Result] }`. Covers the running jobs and the last 100 finished.

```json
{ "IncludeFinished": false }
{ "Jobs": [] }
```

### 11.4.22 `batch`

**`batch`**: flags M, P (if any inner request needs P).

> **NOTE (implementation, M10.7).** An atomic batch does not merge its undoable
> requests into one `CompositeCommand`: each inner handler pushes its own entry,
> because the handler is the only thing that knows which command its change is. The
> guarantee the section is after holds either way -- a batch that fails part-way is
> undone back to the index it started at, so the editor is left as it was, and the
> answer is the inner error with `data.{Name, FailedIndex, Inner}`. Merging on
> success is what is missing, not atomicity.
>
> `$ref` substitution runs on a copy of the request's params before the inner schema
> is checked, so a reference is what makes those params valid. Both a forward or
> self reference and a path that does not resolve are `ValidationFailed` naming
> `Requests[k].Params`. The flag rules are checked for every request before the first
> one runs, so an atomic batch that cannot be atomic fails whole.

| Param | Type | Req | Default | Rules |
|---|---|---|---|---|
| `Requests` | array | yes | — | 1–1000 items `{ Method: string, Params: object }` |
| `Atomic` | bool | no | true | |

**Execution:** all requests run in order **within a single frame**, ignoring the 8 ms budget.

**Atomic mode:**
- Every inner method must have flag **A**. A non-A method fails validation before anything runs. Frame-spanning, job, file-operation, play, input, project/scene lifecycle and `batch` methods are not A.
- The undoable inner commands form one `CompositeCommand` and so one undo entry.
- If request *k* fails, requests 0..k−1 are undone, and the batch returns the inner error code with `data = { Name, FailedIndex: k, Inner: <inner error object> }`.
- Result: `{ Results: [result], UndoIndex }`.

**Non-atomic mode:**
- Any method is allowed except frame-spanning (F) and job (J) methods and `batch` itself. Each request is executed and recorded independently.
- Result: `{ Results: [{ Ok: true, Result } | { Ok: false, Error }] }`.

**`$ref` substitution:** before request *k* is validated, every JSON object in its `Params` that has **exactly one key, `"$ref"`**, is replaced by a value from an earlier result. The grammar (ABNF):

```
ref      = index *( "." segment )
index    = 1*DIGIT                 ; 0-based index of an earlier request; must be < k
segment  = key / 1*DIGIT           ; object key, or array index when the current value is an array
key      = 1*( ALPHA / DIGIT / "_" )
```

- Examples: `{"$ref": "0.ID"}`, `{"$ref": "2.IDs.3"}`, `{"$ref": "1.Keys.frame"}`.
- A reference to a failed request (non-atomic mode), a forward or self reference, or a path that does not resolve → `ValidationFailed` for request *k*, with `Errors[].Path = "Requests[k].Params.<path>"`.
- Substituted values are inserted as-is (any JSON type).

```json
{ "Atomic": true, "Requests": [
    { "Method": "entity.create", "Params": { "Name": "Player", "Components": { "Mesh": { "Mesh": "engine://Meshes/Capsule" } } } },
    { "Method": "component.add", "Params": { "Entity": { "$ref": "0.ID" }, "Component": "CharacterController" } },
    { "Method": "component.add", "Params": { "Entity": { "$ref": "0.ID" }, "Component": "Script", "Fields": { "Script": "Scripts/Player.lua" } } } ] }
{ "Results": [ { "ID": "f0f0f0f0f0f0f0f0", "Path": "Player", "Clamped": [] }, { "Clamped": [] }, { "Clamped": [] } ], "UndoIndex": 30 }
```

## 11.5 `basaltctl`

A small stand-alone C++ executable shipped next to the editor. It links only nlohmann/json and cpp-httplib ([§1.4](01-Architecture.md)).

### 11.5.1 Global options and endpoint discovery

| Option | Env var | Meaning |
|---|---|---|
| `--project <path>` | `ENGINE_PROJECT` | project (`.bsproj` or its directory) |
| `--endpoint <host:port>` | `ENGINE_RPC_ENDPOINT` | explicit endpoint (host must be `127.0.0.1` or `localhost`) |
| `--token <hex>` | `ENGINE_RPC_TOKEN` | required with `--endpoint` |
| `--editor <path>` | `ENGINE_EDITOR` | editor binary for `start`/`new`/`mcp` |
| `--timeout <ms>` | — | sent as `_timeoutMs` (default 120000); the HTTP client waits that long + 5000 ms |
| `--pretty` | — | indent JSON output by 2 spaces |
| `--quiet` | — | print nothing on success |
| `--no-wait` | — | job commands return `{ JobID }` instead of waiting |

**Discovery order** (first match wins):
1. `--endpoint` + `--token`, or the environment variables;
2. `--project` or `ENGINE_PROJECT` → `<project dir>/.basalt/rpc.json`;
3. walk up from the current directory to the first directory that contains a `*.bsproj` → its `.basalt/rpc.json`;
4. `<UserConfigDir>/BasaltEditor/instances/*.json`: if exactly one has a live `Pid`, use it.

The chosen info file is checked for staleness (§11.2.2). If nothing usable is found → exit 3 with "No running editor found. Start one with: basaltctl start --project <path>".

**Editor binary resolution** (for `start`, `new`, `mcp`):
1. `--editor` or `ENGINE_EDITOR`;
2. the sibling `BasaltEditor[.exe]` next to `basaltctl`;
3. the `BasaltEditor` found on `PATH`.

If none is found → exit 3.

### 11.5.2 Subcommands

| Subcommand | Behaviour | Output |
|---|---|---|
| `basaltctl version` | prints its own version and protocol | `{ "Version": "1.0.0", "ProtocolVersion": 1 }` |
| `basaltctl start --project <p> [--headless] [--wait <s>]` | §11.5.5 | `engine.info` result |
| `basaltctl new <dir> --name <N> [--headless] [--wait <s>]` | starts `BasaltEditor --new-project <dir> --name <N>` and waits for readiness as `start` does | `engine.info` result |
| `basaltctl stop [--force] [--kill]` | `editor.quit { Force }`, then waits up to 30 s for the process to exit. With `--kill`, terminates it after the wait. | `{ "Stopped": true }` |
| `basaltctl status` | `engine.info` if reachable | the result, or exit 3 |
| `basaltctl call <method> [<json> \| @file.json]` | raw call; params default `{}` | the result |
| `basaltctl <namespace> <verb> [--Param value ...]` | generated, §11.5.3 | the result |
| `basaltctl batch <file.json> [--atomic]` | runs a batch file ([§10.1.4.2](10-Editor.md) format). Without `--atomic`, requests are sent one by one, with `$ref` resolved client-side, and job and frame-spanning commands are awaited. With `--atomic`, one `batch` RPC is sent. | `BatchResult` JSON |
| `basaltctl logs [--follow] [--level <L>] [--tag <T>]... [--after <seq>] [--json]` | `log.poll` (every 250 ms with `--follow`, until Ctrl+C) | one line per record: `[<seq>] <LEVEL> <Tag>: <message> (<file>:<line>)`, or NDJSON with `--json` |
| `basaltctl events [--follow] [--type <T>]...` | `events.poll` | NDJSON |
| `basaltctl screenshot [--camera <Editor\|Game\|id>] [--size WxH] [--out <file.png>] [--debug-view <V>]` | `viewport.screenshot`; `--out` copies the PNG there | the output path |
| `basaltctl test [<filter>] [--test-report <path>] [--stop-on-failure] [--coverage]` | `test.run` + `job.wait` | per-test lines and a summary as [§10.1.4.1](10-Editor.md); exit 0 only if all passed |
| `basaltctl export [--out <dir>] [--config Dist\|Release] [--smoke-frames <n>]` | `export.build`, polling `job.status` every 500 ms | progress lines as [§10.1.4.3](10-Editor.md); exit 0/1 |
| `basaltctl commands [<namespace>] [--schemas]` | `engine.listCommands` | a table (method, flags, description), or JSON with `--schemas` |
| `basaltctl mcp [--project <p>] [--windowed]` | MCP server (§11.5.6) | MCP on stdout |

> **NOTE (implementation, M10.8, updated M15.5).** Of the table above, `version`, `status`,
> `call`, `commands`, the generated `<namespace> <verb>` form, `logs`, `events`, `mcp`,
> `screenshot`, `test`, `export` and the `start`/`new`/`stop` algorithms of §11.5.5 are
> implemented. `batch` is not: it needs a client-side batch file runner, which does not exist
> yet. The parser accepts it and the executable says so and exits 2 rather than pretending.
>
> **`test` polls `job.status` every 500 ms rather than awaiting one `job.wait`,** which is
> the one row where this chapter's table and the implementation disagree: a batch of tests
> runs for minutes, and a client blocked inside a single request shows nothing while it does.
> `export` is specified the same way for the same reason. The table's `job.wait` is what a
> client that wants one answer should use.
>
> **`export` prints §10.1.4.3's lines from the job's `Phase`** -- one line per phase change --
> and then the warnings, the package path and the smoke-test verdict, so its output is the
> editor's `--export` output even though the phases are reported rather than stepped through.
> On failure it prints `[export] FAILED: <message>` and up to 50 lines of the run's log tail
> out of the job's error, which is where §11.4.20 puts the `ExportResult`.
>
> `screenshot` asks the editor for the picture rather than copying one afterwards: `--out`
> becomes the command's `Path` when it is absolute and the process's working directory
> otherwise, so a relative name lands next to the caller and not somewhere inside the editor.
> `--camera` accepts the two names, a UUID, a scene path or a name, and is sent as the
> EntityRef shape each of those needs (§11.3.2). The path the picture went to is the only
> thing printed, so `--out` is what a script reads.
> Details of the implemented part worth recording:
>
> - **`start` spawns the editor with `--rpc-port 0`,** which is how BasaltEditor's option
>   parser spells §11.5.5 step 4's `--rpc-port auto`.
> - **A process that has exited but not been reaped is not alive.** A zombie answers
>   `kill(pid, 0)` and would keep an endpoint file looking reachable, so liveness on Linux
>   also reads the process state; that is what lets `stop` report a terminated editor.
> - **`new` cannot put the child's log in the project,** because the directory does not
>   exist until the editor creates it: `start` writes `.basalt/logs/editor-stdout.log` in the
>   project, and `new` writes `basaltctl-editor-stdout.log` in the temporary directory.
> - **`FindEditor` looks next to `basaltctl` before `PATH`,** which is what makes
>   `basaltctl start` work in a build tree with nothing installed.
>
> - **A flag the schema does not declare is a usage error**, whether or not the command's
>   schema says `additionalProperties: false`. §11.5.3 says an unknown flag is exit 2, and the
>   schema is what says what a command takes, so a typo is caught before it is sent instead of
>   coming back as a validation error from the editor.
> - **A dotted flag is typed by the property at the end of its path**, not by the first
>   segment: `--Fields.Translation` takes the type of `Fields`' `Translation`.
> - **The command line is parsed twice.** The first pass has no registry, so it cannot know
>   whether `entity createMany` exists or what `--Count` is; it connects, asks
>   `engine.listCommands` with `IncludeSchemas`, and parses again. A pass with no registry
>   never reports an unknown command.
> - **`--endpoint` takes a path to an RpcInfo file**, not a `host:port`: the token lives in
>   the file too, and a client that was given one by hand is given the same thing discovery
>   would have found.

### 11.5.3 Generated subcommands and flag parsing

- `basaltctl <ns> <verb>` maps to the method `<ns>.<verb>`. The verb may be written as in the method (`createMany`) or in kebab-case (`create-many`).
- `--help` after the verb prints the parameter table from the command schema.
- **Base params:** `--params '<json>'` or `--params @file.json` supplies a base object. Individual flags override it.
- **Flag names** are the param names: `--Name`, `--Components`. A dotted flag sets a nested value: `--Fields.Translation '[0,1,0]'` sets `Fields.Translation`.
- **Value parsing**, by the schema type of the target property:

| Schema type | Parsing |
|---|---|
| `string` | taken literally |
| `integer` | base-10 integer, else a usage error |
| `number` | decimal or exponent notation |
| `boolean` | `true`, `false`, `1` or `0`; a flag without a value means `true` |
| `array`, `object` | JSON text, or `@file.json` |
| `oneOf` string/object (`EntityRef`, `AssetRef`) | parsed as JSON if it starts with `{`, else a string |
| nullable | the literal `null` gives JSON `null` |

- An unknown flag, or a required param that is missing → exit 2, printing the parameter table.

```bash
basaltctl entity create --Name Block --Components '{"Mesh":{"Mesh":"engine://Meshes/Cube"}}'
```

### 11.5.4 Output and exit codes

**Output:**
- On success, the JSON `result` goes to stdout: compact on one line, or indented with `--pretty`. Subcommands with a documented text format use that instead.
- On an RPC error, the error object `{ code, message, data }` goes to stderr.

**Exit codes:**

| Code | Meaning |
|---|---|
| 0 | success |
| 1 | the editor returned a JSON-RPC error; or, for `test`/`export`/`batch`, a test, export or request failed |
| 2 | usage error |
| 3 | no editor reachable, stale or not responding, protocol mismatch, or `start`/`new` failed |
| 4 | the client-side HTTP timeout expired |

### 11.5.5 `start`, `new` and `stop` algorithms

**`start`:**
1. Resolve the project (required) and the editor binary.
2. If `<project>/.basalt/rpc.json` exists, is not stale, and `engine.ping` succeeds → print `engine.info` and exit 0. `start` is idempotent.
3. Create a temporary info-file path `<tmp>/basaltctl-<random>.json`.
4. Spawn the editor detached from the console: `BasaltEditor --project <p> --rpc-port auto --rpc-info-file <tmp> [--headless]`. Redirect its stdout and stderr to `<project>/.basalt/logs/editor-stdout.log` (truncated at each start).
5. Every 100 ms until `--wait` seconds have passed (default 60, range 1–600):
   - if the child has exited → exit 3, printing its exit code and the last 50 lines of that log;
   - if the info file exists, its `Pid` is the child's, and `engine.ping` succeeds → print `engine.info`, delete the temp file, exit 0.
6. On timeout → kill the child, then exit 3 with the log tail.

**`new`:** the same, but with `--new-project <dir> --name <N>` instead of `--project`, and without step 2.

**`stop`:**
1. `editor.quit { Force: --force }`. If unsaved changes and no `--force` → print the error and exit 1.
2. Wait up to 30 s for the `Pid` to exit.
3. With `--kill`, terminate it after the wait (`TerminateProcess` on Windows, `SIGKILL` elsewhere) and delete its stale info files.

### 11.5.6 MCP mode

`basaltctl mcp` implements the Model Context Protocol over **stdio**: newline-delimited JSON-RPC 2.0 on stdin/stdout, with diagnostics on stderr only.

**Protocol revisions: dual-era.** The server supports:
- the current **modern** revision `2026-07-28` (stateless; every request carries its version in `_meta`);
- the **legacy** handshake revisions `2025-11-25` and `2025-06-18`, through `initialize`.

It follows the dual-era rules of the MCP versioning page (`https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning`):
- **Modern requests:** a request whose `_meta` carries `io.modelcontextprotocol/protocolVersion` is served statelessly under that revision.
  - If the version is not one of the three above, the server answers error `−32022` "Unsupported protocol version" with `data = { "supported": ["2026-07-28", "2025-11-25", "2025-06-18"], "requested": "<v>" }`.
  - `server/discover` is implemented and returns the `DiscoverResult` defined by the `2026-07-28` schema: the supported versions above, capabilities `{ "tools": { "listChanged": false }, "resources": { "listChanged": false } }`, and identity `{ "name": "basaltctl", "version": "<version>" }`.
- **Legacy session:** an `initialize` request selects legacy semantics for the rest of the process. The server answers with the requested revision if it is `2025-11-25` or `2025-06-18`, else with `2025-11-25`. It then expects `notifications/initialized`. The capabilities and identity are the same as for `server/discover`.
- **Methods (both eras):** `tools/list`, `tools/call`, `resources/list`, `resources/read` and `ping`. Modern: `server/discover`. Legacy: `initialize` and `notifications/initialized`.

**Editor session:**
- On the first request (`server/discover`, `initialize` or any tool call), `basaltctl` attaches to a running editor (discovery §11.5.1) or starts one with the `start` algorithm (§11.5.5). The editor is headless unless `--windowed` is given; without a project, it starts with none.
- That first request waits up to 60 s for the editor. The editor then stays attached for the life of the `basaltctl mcp` process.
- If the editor dies, the next `tools/call` returns `isError: true` with "editor not running; it will be restarted on the next call", and the call after that restarts it.

**Tools:** one per RPC command.
- Name: `engine_<namespace>_<verb>` (e.g. `engine_entity_createMany`, `engine_lua_eval`). Names use only `[A-Za-z0-9_]`.
- `description`: the command description, plus a final line with its flags, e.g. `"Flags: mutating, undoable."`.
- `inputSchema`: `ParamsSchema`. Job commands get an extra optional boolean property `NoWait`.
- `outputSchema`: `ResultSchema`.

**`tools/call` results:**
- `structuredContent` = the RPC result, and `content` = `[{ "type": "text", "text": "<compact JSON of the result>" }]`.
- **Job commands:** they wait for the job (as the CLI does, at most 600 s) unless `NoWait` is true. The waited result is the job's `Result`.
- **Screenshots:** `engine_viewport_screenshot` calls the RPC with `ReturnBase64: true`, adds `{ "type": "image", "data": "<base64>", "mimeType": "image/png" }`, and drops `PngBase64` from `structuredContent`.
- `engine_viewport_captureSequence` adds up to 8 images, evenly sampled and including the first and last.
- `engine_asset_thumbnail` adds its image.

**Errors:**
- An RPC error becomes a tool result with `isError: true` and the text `"<Name> (<code>): <message>\n<compact data JSON>"`.
- An unknown tool name or invalid arguments JSON → JSON-RPC error `−32602`.

**Resources:** each is served by `engine.docs` and has mime type `text/markdown`:
- `engine://docs/agent-guide`;
- `engine://docs/scripting-api`;
- `engine://docs/commands`.

**Tests** (§11.10):
- the modern path (`server/discover`, version rejection with `−32022`, `tools/call` with `_meta`);
- the legacy path (`initialize` with `2025-11-25` and with `2025-06-18`, then `tools/list`);
- an `initialize` naming an unknown revision gets `2025-11-25` back.

> **NOTE (implementation, M10.9).** §11.5.6 is implemented over `HandleLine(session, line)`,
> a function of one request line and a session, so the whole protocol is testable in-process
> without a subprocess or a client: the two named tests drive a `HeadlessEditorFixture` editor
> and hand it lines. Four details of the implemented part are worth recording:
>
> - **`server/discover` is served with or without `_meta`.** The section lists it among the
>   modern methods, which a strict reading makes it a `_meta`-only method; a client that sends
>   it without `_meta` is a legacy client, and answering it "method not found" helps nobody.
>   Every request attaches, not only the three named ones, for the same reason.
> - **Attaching starts, and says why it could not.** §11.5.6 says the first request starts an
>   editor when none is running, so `Attach` runs §11.5.5's algorithm on the session's project
>   when discovery finds nothing (§11.5.5 step 1 requires a project, so a session with none
>   still reports the discovery failure). The editor it starts is **not** stopped when the MCP
>   process exits: an agent's server disappearing must not take the editor's unsaved scene with
>   it, and `stop` is how one is asked to leave.
> - **The stub editor is a real program.** §11.5.5 is about a child process, so
>   `Tests/Editor/Enginectl/StubEditor.cpp` is the smallest thing that is an editor from
>   `basaltctl`'s point of view — an info file, `engine.ping`, `engine.info`,
>   `engine.listCommands` and `editor.quit` — and it takes BasaltEditor's option names, so
>   `start --editor` spawns it with the command line it would give the real thing. What it
>   does instead of becoming ready (`never-ready`, `exit:<code>`, `ignore-quit`) comes from
>   `BS_STUB_EDITOR_MODE`, because the client passes the child a command line, not options of
>   its own.
> - **`resources/read` answers `-32002` until M10.10.** The three documents are served by
>   `engine.docs`, which does not exist, so there is nothing to read: `resources/list` still
>   names all three URIs and mime types, and reading one says the document is not generated
>   in this build. A URI this server does not serve stays `-32602`, because that one is the
>   client's mistake and the other is the build's.
> - **`engine.listCommands` answers with flag names, not the bitmask.** That is what a person
>   reading the table wants, so the tool builder maps the names back to bits before deciding
>   which tools take `NoWait` and what their `Flags:` line says.
>
> Job tools wait by calling `job.wait` with `TimeoutMs: 600000` and return the job's `Result`,
> and `NoWait` is stripped before the RPC call because the RPC layer has no such parameter.

### 11.5.7 External APIs verified

API verified against:
- **cpp-httplib `v0.70.0`** (`1f59c57`; `httplib.h` at that tag, `CPPHTTPLIB_VERSION "0.70.0"`), for `httplib::Server::new_task_queue`, `httplib::ThreadPool(size_t)`, `set_payload_max_length`, `set_pre_routing_handler` / `HandlerResponse::Handled|Unhandled`, `Post`, `bind_to_port`, `bind_to_any_port`, `listen_after_bind`, `wait_until_ready`, `stop`, and on the client side `httplib::Client(host, port)`, `set_connection_timeout`, `set_read_timeout`, `set_bearer_token_auth`, `Post(path, headers, body, content_type)`;
- **the MCP specification site** (`modelcontextprotocol.io`, versioning page of revision `2026-07-28`), for the current revision string, the modern/legacy split, `server/discover`, the `−32022` UnsupportedProtocolVersionError shape and the dual-era rules.

Both were checked on 2026-12-12. Re-check them when bumping either pin.

## 11.6 Jobs

```
           start            all steps done              
 Queued ─────────▶ Running ───────────────▶ Succeeded
   │                 │  │
   │ cancel          │  └── error ────────▶ Failed
   ▼                 ▼ cancel (checked between steps)
 Cancelled ◀─────────┘
```

**Rules:**
- **Concurrency:** at most 4 import/reimport jobs run concurrently (worker pool). `TestRun` and `Export` jobs are exclusive: they wait in `Queued` until no other `TestRun` or `Export` job is running.
- **Cancellation:**
  - cancelling a `Queued` job makes it `Cancelled` immediately;
  - for a `Running` job it sets a cancel flag. The job checks the flag between steps (per asset for imports and cooking, per test for test runs) and then becomes `Cancelled`. A step already in progress completes first;
  - cancelling a finished job returns its current state unchanged.
- **Progress:** `Progress` is `completedSteps / totalSteps`. `Phase` values per kind:
  - Import: `Read`, `Process`, `Upload`;
  - TestRun: `Running <Name>`;
  - Export: `Validate`, `Collect`, `Cook`, `Pak`, `Package`, `SmokeTest`.
- Every finished job emits a `JobFinished` event. The last 100 finished jobs are kept for `job.status`.
- `basaltctl` waits on jobs by default (§11.5.2).

**NOTE (implementation, M10.5):** the registry is `Editor/Source/Editor/Jobs/JobManager.{h,cpp}`, owned by `EditorContext` and driven by the editor layer's per-frame update, which is what makes `Progress`, the slots and the cancellation rules main-thread phenomena: a job's work may run on the worker pool -- an import already does -- but it reports back through a step function the manager calls once per frame, so the manager holds two atomics and nothing else. A job is submitted with a kind, a step count and that step; it answers its outcome -- a result, an error, or nothing yet -- and the manager turns that into the state machine above.

Two details the tests pin down. **Promotion is in submission order,** not in the order the registry happens to hold its ids: the ids are random UUIDs, so a map-order promotion would let whichever exclusive job drew the smaller id jump the queue. And a step whose kind has no slot is not run at all -- the promotion pass and the step pass are separate, and a job cancelled between them does no work.

`job.wait` is the first user of §11.2.4's flag F, and it is why a continuation answers a *wire error object* rather than an engine `Error`: `JobFailed` and `Timeout` have no engine code behind them (§11.3.5), and `job.wait`'s `Timeout` carries `data.State`. The HTTP deadline extension of "TimeoutMs + 5000" is a client rule and belongs to `basaltctl` (§11.5).

## 11.7 How an agent observes state

| Need | Command |
|---|---|
| What exists | `scene.tree`, `scene.query`, `entity.get`, `component.get`, `asset.list`, `asset.info`, `project.getSettings` |
| What it looks like | `viewport.screenshot` (editor or game camera, any size), `viewport.captureSequence` for motion, `asset.thumbnail` |
| What happened | `log.poll` (cursor-based, never misses records unless `Dropped`), `events.poll`, `play.state`, `editor.history` |
| Game-internal state | `lua.eval` (`Context: "Play"`), `play.waitUntil` |
| Correctness | `test.run` with project tests; `export.validate`; `script.validate`/`script.lint` |
| Performance | `stats.get` |

## 11.8 Reference workflow: an agent builds Tetris

This sequence is the acceptance test for milestone M17 ([16-ImplementationPlan.md](16-ImplementationPlan.md)) and the backbone of the `make-game` skill. Each step shows the exact call. The JSON after `→` is the essential part of the result.

**Board conventions** used throughout:
- the 10×20 grid has cell (col, row) with its centre at `(col, row, 0)`, col 0–9, row 0–19, and row 0 at the bottom;
- the camera looks along −Z at the board centre `(4.5, 9.5)`.

**1. Create the project** (headless editor, stays running):

```bash
basaltctl new ~/Games/Tetris --name Tetris --headless
```
→ `{"EngineVersion":"1.0.0", ..., "Project":{"Name":"Tetris","Path":"/home/me/Games/Tetris/Tetris.bsproj"}}`

**2. Window and input actions.** Merge patch: the `Actions` array is replaced whole.

```bash
basaltctl call project.setSettings '{"Patch":{"GameVersion":"1.0.0","Settings":{
  "Window":{"Title":"Tetris","Width":720,"Height":900,"Resizable":false},
  "Input":{"Actions":[
    {"Name":"MoveLeft","Bindings":[{"Type":"Key","Key":"Left"},{"Type":"Key","Key":"A"}]},
    {"Name":"MoveRight","Bindings":[{"Type":"Key","Key":"Right"},{"Type":"Key","Key":"D"}]},
    {"Name":"SoftDrop","Bindings":[{"Type":"Key","Key":"Down"},{"Type":"Key","Key":"S"}]},
    {"Name":"RotateCW","Bindings":[{"Type":"Key","Key":"Up"},{"Type":"Key","Key":"X"}]},
    {"Name":"RotateCCW","Bindings":[{"Type":"Key","Key":"Z"}]},
    {"Name":"HardDrop","Bindings":[{"Type":"Key","Key":"Space"}]},
    {"Name":"Restart","Bindings":[{"Type":"Key","Key":"R"}]},
    {"Name":"Pause","Bindings":[{"Type":"Key","Key":"Escape"}]}]}}}}'
```
→ `{"UndoIndex":1}`

**NOTE (implementation, M16.1):** the list is eight actions, not the six this section used to name. A game that calls `Input.IsActionPressed("RotateCW")` faults on its first frame when the project has no such action, and `Tests/Projects/Samples/Tetris` -- the game this section produces -- reads `RotateCW`, `RotateCCW` and `Restart`. `Enginectl: tetris workflow` runs this exact patch and the sample's script against it. The sample also binds a gamepad to every action; a keyboard binding per action is what the section is for.

**3. Materials.** One `asset.create` per piece colour, plus the frame. Every material has `Roughness` 0.35 and `EmissiveStrength` 0.6, and `Emissive` equal to `BaseColor`'s RGB. The frame material is `[0.25, 0.25, 0.3, 1]` with no emissive.

| Path | `BaseColor` |
|---|---|
| `Materials/I.mat` | `[0.0, 0.9, 0.9, 1]` |
| `Materials/O.mat` | `[0.95, 0.85, 0.1, 1]` |
| `Materials/T.mat` | `[0.6, 0.2, 0.85, 1]` |
| `Materials/S.mat` | `[0.2, 0.85, 0.25, 1]` |
| `Materials/Z.mat` | `[0.9, 0.15, 0.15, 1]` |
| `Materials/J.mat` | `[0.15, 0.35, 0.95, 1]` |
| `Materials/L.mat` | `[0.95, 0.55, 0.1, 1]` |
| `Materials/Frame.mat` | `[0.25, 0.25, 0.3, 1]` |

```bash
basaltctl asset create --Type Material --Path Materials/I.mat \
  --Data '{"BaseColor":[0.0,0.9,0.9,1],"Roughness":0.35,"Emissive":[0.0,0.9,0.9],"EmissiveStrength":0.6}'
```
→ `{"Handle":"aa00000000000001","Path":"Materials/I.mat"}` (repeat for each row of the table)

**4. Block prefab:**

```bash
basaltctl entity create --Name Block --Components '{"Transform":{"Scale":[0.95,0.95,0.95]},"Mesh":{"Mesh":"engine://Meshes/Cube","Materials":["Materials/I.mat"]}}'
```
→ `{"ID":"b10cb10cb10cb10c","Path":"Block","UndoIndex":2,"Clamped":[]}`

```bash
basaltctl prefab create --Entity b10cb10cb10cb10c --Path Prefabs/Block.prefab
basaltctl entity destroy --Entity b10cb10cb10cb10c
```
→ `{"Handle":"0f1e2d3c4b5a6978",...}` then `{"Destroyed":1,"UndoIndex":4}`

**5. Camera, light, sky, post-processing** (one atomic batch):

```json
{ "Atomic": true, "Requests": [
  { "Method": "component.set", "Params": { "Entity": { "Name": "Main Camera" }, "Component": "Transform", "Fields": { "Translation": [4.5, 9.5, 30], "Rotation": [0, 0, 0, 1] } } },
  { "Method": "component.set", "Params": { "Entity": { "Name": "Main Camera" }, "Component": "Camera", "Fields": { "Projection": "Orthographic", "OrthographicSize": 24, "ClearColor": [0.02, 0.02, 0.04, 1] } } },
  { "Method": "component.set", "Params": { "Entity": { "Name": "Main Camera" }, "Component": "PostProcess", "Fields": { "Bloom": true, "BloomIntensity": 0.06, "AmbientOcclusion": false } } },
  { "Method": "component.set", "Params": { "Entity": { "Name": "Directional Light" }, "Component": "DirectionalLight", "Fields": { "Intensity": 1.5, "CastShadows": false } } },
  { "Method": "component.set", "Params": { "Entity": { "Name": "Sky Light" }, "Component": "SkyLight", "Fields": { "Intensity": 0.3, "ShowSkybox": false } } } ] }
```

Sent as `basaltctl call batch @step5.json` → `{"Results":[...],"UndoIndex":5}`.

**6. Board script.** `script.write` with `Path` `Scripts/Board.lua`. The agent writes the game logic itself; what the script must contain, and the engine APIs it relies on ([09-Scripting.md](09-Scripting.md)), is:

| Part | Contents |
|---|---|
| Class table `Board` | `Properties`: `DropInterval` (Float, default 0.8, 0.05–5.0, seconds per gravity step), `BlockPrefab` (Prefab), `ScoreText` (Entity). Returned at the end of the file. |
| Constants | piece kind → material path map with **literal** paths `Materials/I.mat` … `Materials/L.mat`, so the exporter's script scan packs them ([§4.6](04-AssetSystem.md)); the 7 tetromino shapes, 4 rotation states each, as `{col, row}` offsets (SRS rotation). |
| Instance state | `Cells[row][col]` (rows 0–19, columns 0–9; a block entity or nil); `Piece` (`Kind`, `Rotation`, `Col`, `Row`, 4 block entities); `Score`, `LinesCleared`, `GameOver`, `HighScore`. |
| `OnCreate` | initialise the state; `HighScore` from `Storage.Get("HighScore", 0)`; spawn the first piece; start a coroutine (`self:StartCoroutine`) that, until `GameOver`, waits `DropInterval` seconds (`Wait`) and moves the piece down one row, locking it when blocked. |
| `Spawn` | pick a kind with `Random.Choice`; create 4 blocks with `Scene.Instantiate(BlockPrefab, …)` and set each block's material with `Mesh:SetMaterial(0, Assets.Get(path))`; if the new piece does not fit, end the game. |
| `OnUpdate(dt)` | while playing: `Input.IsActionPressed` for `MoveLeft`, `MoveRight` (move one column), `Rotate`, `SoftDrop` (one row down), `HardDrop` (drop until blocked, then lock). After game over, `HardDrop` reloads the scene with `Scene.Load("Scenes/Main.scene")`. |
| Piece sync | after every move, set each block's `Transform.Translation` to `Vec3(col, row, 0)` by assigning a whole vector ([§9.5](09-Scripting.md)). |
| Lock and line clear | write the piece into `Cells`; for each full row destroy its entities (`e:Destroy()`) and shift the rows above down; add 100 / 300 / 500 / 800 points for 1 / 2 / 3 / 4 lines; set `ScoreText`'s `Text.Text` to `"Score <n>"`; spawn the next piece. |
| Game over | set `GameOver`; if `Score > HighScore`, `Storage.Set("HighScore", Score)` and `Storage.Save()`. In `OnLateUpdate`, draw `"GAME OVER - press Space"` centred with `UI.DrawText`, using `UI.GetScreenSize()`. |
| Test hook | `DebugFillRow(row, exceptCol)`: fills `Cells[row]` with blocks except one column; used by the `LineClear` test. |

→ `{"Handle":"abcdef0123456789","Path":"Scripts/Board.lua","Ok":true,"Errors":[],"Properties":{"DropInterval":{"Type":"Float","Default":0.8,"Min":0.05,"Max":5.0},"BlockPrefab":{"Type":"Prefab"},"ScoreText":{"Type":"Entity"}}}`

If `Ok` is false, the agent fixes the reported lines and calls `script.write` again.

**7. Frame, board and score entities** (one call, with keys):

```json
{ "Entities": [
  { "Key": "frame", "Name": "Frame" },
  { "Name": "Left Wall",  "Parent": { "Key": "frame" }, "Components": { "Transform": { "Translation": [-1, 9.5, 0],  "Scale": [1, 22, 1] },  "Mesh": { "Mesh": "engine://Meshes/Cube", "Materials": [ "Materials/Frame.mat" ] } } },
  { "Name": "Right Wall", "Parent": { "Key": "frame" }, "Components": { "Transform": { "Translation": [10, 9.5, 0],  "Scale": [1, 22, 1] },  "Mesh": { "Mesh": "engine://Meshes/Cube", "Materials": [ "Materials/Frame.mat" ] } } },
  { "Name": "Floor",      "Parent": { "Key": "frame" }, "Components": { "Transform": { "Translation": [4.5, -1, 0],  "Scale": [12, 1, 1] },  "Mesh": { "Mesh": "engine://Meshes/Cube", "Materials": [ "Materials/Frame.mat" ] } } },
  { "Key": "score", "Name": "ScoreText", "Components": { "Text": { "Text": "Score 0", "Space": "Screen", "Anchor": "TopLeft", "Offset": [24, 24], "Size": 36 } } },
  { "Name": "Board", "Components": { "Script": { "Script": "Scripts/Board.lua",
      "Properties": { "BlockPrefab": "Prefabs/Block.prefab", "ScoreText": { "Key": "score" } } } } } ] }
```

Sent as `basaltctl call entity.createMany @step7.json` → `{"IDs":[...6 ids...],"Keys":{"frame":"...","score":"9e9e9e9e9e9e9e9e"},"UndoIndex":6}`. Inside `entity.createMany`, an `Entity`-typed field (here the `ScoreText` script property) may also use `{ "Key": ... }`.

Then save:

```bash
basaltctl call project.save
```
→ `{"SavedScene":"Scenes/Main.scene","SavedProject":true}`

**8. Play and observe:**

```bash
basaltctl call play.start '{"Deterministic":true,"StartPaused":true}'      # → {"State":"Paused"}
basaltctl call play.runFrames '{"Frames":120}'                              # → {"Frame":120,"FramesRun":120,"Errors":[]}
basaltctl screenshot --camera Game --size 720x900 --out /tmp/tetris-120.png # → /tmp/tetris-120.png
basaltctl call log.poll '{"After":0,"MinLevel":"Warn"}'                     # → {"Records":[],"Next":57,"Dropped":false}
basaltctl call input.action '{"Action":"HardDrop"}'                         # → {"AppliesAtFrame":121}
basaltctl call play.runFrames '{"Frames":2}'
basaltctl call lua.eval '{"Code":"local b = Scene.FindByName(\"Board\"):GetScript()\nreturn { Score = b.Score, Locked = #Scene.FindAllByName(\"Block\") }"}'
                                                                            # → {"Result":{"Score":0,"Locked":8},"Logs":[]}
basaltctl call play.stop                                                    # → {"State":"Edit","Frames":122,"ScriptErrors":0}
```

The agent looks at the PNG and checks the logs. If anything is wrong, it fixes `Board.lua` with `script.write` (hot reload also applies during play) and repeats this step.

**9. Tests.** One `test.write` per test ([§9.8](09-Scripting.md) file format), all with `Scene` `Scenes/Main.scene`:

| Test | Given | When | Then |
|---|---|---|---|
| `LineClear` (`TimeoutFrames` 600) | `Board:DebugFillRow(0, 4)` (row 0 full except column 4) and a vertical I piece over column 4 | `Test.PressAction("HardDrop")`, then `Test.WaitUntil` `LinesCleared > 0` (120 frames) | `LinesCleared == 1`, `Score == 100` (`Test.AssertEqual`); `Test.Screenshot("after_clear")` |
| `Movement` | a fresh board | `MoveLeft` / `MoveRight` presses | the piece column changes by one per press and stops at the walls |
| `GameOver` | the board filled to the top | the next piece spawns | `GameOver` is true and the high score is stored |

Then:

```bash
basaltctl test
```
→ `PASS LineClear (31 frames, 0.05 s)` … `Tests: 3 passed, 0 failed, 0 errored (3 total) in 0.40 s`, exit code 0.

**10. Export:**

```bash
basaltctl call project.save
basaltctl call export.validate                 # → {"Ok":true,"Errors":[],"Warnings":[]}
basaltctl export                               # progress lines, then exit code 0
```

The last progress line names the package path, which the agent reports to the user.

`Docs/AgentGuide.md` contains this walkthrough with the full `Board.lua` and all three tests. It is generated from `Tests/Projects/Samples/Tetris` so the guide never drifts from a working game.

## 11.9 Safety and limits

- RPC is localhost-only, with a bearer token and `Host`/`Origin` checks. The info files are readable only by the user.
- `lua.eval` and scripts run in the sandbox ([§9.3](09-Scripting.md)): no file or OS access beyond `Storage`. `lua.eval` in `Edit` is read-only.
- `asset.import` may **read** any file the editor's user can read (agents import downloaded files). Every command **writes** only inside the open project, except `project.new` (its own new directory), `viewport.screenshot` with an explicit `Path`, `export.build` with an explicit `OutputDir`, and `test.run` with an explicit `JUnitPath`.
- `asset.delete` moves files to the OS trash. No command permanently deletes user files, except `project.clearCache` (the regenerable `Cache/`) and the rotation of `.basalt/screenshots`.
- **Rate:** requests are serialised, with an 8 ms main-thread budget per frame (§11.2.4), so the windowed editor stays responsive while an agent floods it.
- **Limits:** body 64 MiB; JSON-RPC batch 1000 entries; `batch.Requests` 1000; `createMany` 10000 entities; script and test sources 4 MiB; `lua.eval` code 1 MiB.

## 11.10 Tests for this chapter

All in `BasaltEditorTests` (headless, lavapipe):
1. **Coverage gate:** every registered command has at least one successful call and one error-path call ([§13.4](13-Testing.md)). The one exception is `viewport.captureRenderDoc`, which needs only its error-path call (`RenderDocNotLoaded`), because CI runners have no RenderDoc installation.
2. **Transport:**
   - `401` (no token, wrong token);
   - `403` (bad `Host`, any `Origin`);
   - `404`, `405`, `413`, `415`;
   - notification → `204`;
   - JSON-RPC array batches;
   - `Timeout` after `_timeoutMs`, with the cancelled request never executing when it was still queued.
3. **Dispatcher:** FIFO order across 4 concurrent clients; the 8 ms budget (a synthetic 3 ms handler lets at most 3 run per frame); continuations completing after N frames; `InvalidState` on play stop for pending `runFrames`; the pause-agent queueing behaviour.
4. **`batch`:** atomic rollback restores a byte-identical scene; a non-A method is rejected before execution; every `$ref` grammar case, including errors.
5. **Every `EntityRef`/`AssetRef` form**, including the `Ambiguous` and `NotFound` cases.
6. **`basaltctl`:** flag parsing table (every schema type); discovery order with fake info files; `start` readiness and timeout using a stub editor executable; exit codes.
7. **MCP:**
   - both eras as listed in §11.5.6;
   - `tools/list` equals `engine.listCommands` (names, schemas);
   - `tools/call` for a mutating command, for an error (`isError`), and for a screenshot (image content present);
   - `resources/read`.
8. **Tetris workflow:** the §11.8 steps (with the full sample sources) run by a test script against a headless editor. The game's three tests must pass and the export smoke test must pass.
