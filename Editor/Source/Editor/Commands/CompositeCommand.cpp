#include "CompositeCommand.h"

#include "Basalt/Core/Log.h"

namespace Basalt::Editor
{
	CompositeCommand::CompositeCommand(std::string description) : m_Description(std::move(description))
	{
	}

	void CompositeCommand::Add(Scope<EditorCommand> command)
	{
		BS_CORE_ASSERT(command != nullptr, "CompositeCommand::Add with no command");
		m_Commands.push_back(std::move(command));
	}

	Result<void> CompositeCommand::Execute(EditorContext& context)
	{
		// Section 10.4.2: the commands run in order, and a failure undoes the ones
		// that already ran, in reverse order. The index of the command that failed
		// goes into the error message: Error carries a code and a message and
		// nothing else (03-CoreSystems.md section 3.1.3), so the batch RPC that
		// reports FailedIndex reads it from here.
		size_t executed = 0;
		for (const Scope<EditorCommand>& command : m_Commands)
		{
			const Result<void> result = command->Execute(context);
			if (result.IsError())
			{
				const std::string failing = command->GetDescription();
				for (size_t index = executed; index > 0; --index)
				{
					const Result<void> undone = m_Commands[index - 1]->Undo(context);
					if (undone.IsError())
					{
						// Nothing else to try; the caller sees the original failure.
						BS_CORE_ERROR_TAG(
							"Editor", "Rolling back '{}' failed: {}", m_Commands[index - 1]->GetDescription(), undone.GetError().Message);
					}
				}
				return MakeError(result.GetError().Code, "{} (FailedIndex = {}): {}", result.GetError().Message, executed, failing);
			}
			++executed;
		}
		return {};
	}

	Result<void> CompositeCommand::Undo(EditorContext& context)
	{
		for (size_t index = m_Commands.size(); index > 0; --index)
		{
			const Result<void> undone = m_Commands[index - 1]->Undo(context);
			if (undone.IsError())
			{
				return undone;
			}
		}
		return {};
	}
} // namespace Basalt::Editor
