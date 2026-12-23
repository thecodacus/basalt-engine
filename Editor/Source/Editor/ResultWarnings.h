// Logging a failed Result where the user will see it, and only there.
//
// Every editor action that can fail ends the same way: a warning naming the action
// and the error's own message. It was a private helper of the menu code until two
// panels needed it, and a helper two callers need does not belong to either.
#pragma once

#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"

namespace Basalt::Editor
{
	inline void WarnFailed(const char* action, const Result<void>& result)
	{
		if (!result.IsOk()) BS_CORE_WARN_TAG("Editor", "{}: {}", action, result.GetError().Message);
	}

	template<typename TResult>
	inline void WarnFailedValue(const char* action, const Result<TResult>& result)
	{
		if (!result.IsOk()) BS_CORE_WARN_TAG("Editor", "{}: {}", action, result.GetError().Message);
	}
} // namespace Basalt::Editor
