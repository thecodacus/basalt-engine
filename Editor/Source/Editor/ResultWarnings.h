// Reporting a failed Result where the user will see it.
//
// Every editor action that can fail ends the same way: a warning naming the action and
// the error's own message. That was the whole of it until section 20.7.1 of
// 20-EditorUX.md set the rule -- an error the user caused gets a toast, an inline message
// or a modal, and never only a log line, because a log line is read by whoever thinks to
// open the console after the damage is done.
//
// So each helper does both: the line goes to the log as it always did, and the same
// message goes up as a toast the user has to close. The context comes first because a
// helper that reports has to be told where "the user" is; a caller with no window -- a
// headless run, a test -- has no corner to raise a toast in and passes the context it
// already holds anyway, because the stack simply goes unread.
#pragma once

#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"
#include "EditorContext.h"
#include "ImGui/ToastStack.h"

#include <string>
#include <utility>

namespace Basalt::Editor
{
	class EditorContext;

	namespace Detail
	{
		inline void Report(EditorContext& context, const char* action, std::string message)
		{
			BS_CORE_WARN_TAG("Editor", "{}: {}", action, message);

			Toast toast;
			// The id is the action rather than the message, so ten failures of the same
			// action are one toast that says "x10" rather than ten toasts of the same news.
			toast.Id = std::string("warn:").append(action);
			toast.Kind = ToastKind::Error;
			toast.Title = action;
			toast.Detail = std::move(message);
			context.GetToasts().Show(std::move(toast));
		}
	} // namespace Detail

	inline void WarnFailed(EditorContext& context, const char* action, const Result<void>& result)
	{
		if (!result.IsOk()) Detail::Report(context, action, result.GetError().Message);
	}

	template<typename TResult>
	inline void WarnFailedValue(EditorContext& context, const char* action, const Result<TResult>& result)
	{
		if (!result.IsOk()) Detail::Report(context, action, result.GetError().Message);
	}
} // namespace Basalt::Editor
