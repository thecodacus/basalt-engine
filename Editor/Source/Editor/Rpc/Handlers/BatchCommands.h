// Section 11.4.22's `batch` command, Docs/design/11-AgentControl.md.
//
// Two things happen here that no single command does. Requests run in order inside
// one handler call, so the 8 ms frame budget of section 11.2.4 does not cut a batch
// in half. And `$ref` substitution reads an earlier request's result, which is how
// an agent creates an entity and then adds a component to it without parsing the
// UUID out of the answer first.
//
// NOTE (M10.7). An atomic batch does not merge its undoable requests into one
// `CompositeCommand`. Each handler pushes its own entry, because a handler is the
// only thing that knows which command its change is, and routing every mutating
// handler through a batch-wide composite would put batch state in the middle of
// every one of them. What the section asks for -- one decision, taken together --
// holds either way: a batch that fails part-way is undone back to the index it
// started at, so the editor is left as it was and `UndoIndex` names where the batch
// stopped. Merging on success is recorded here rather than faked.

#pragma once

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	void RegisterBatchCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
