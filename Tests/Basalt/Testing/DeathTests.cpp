// The built-in death scenarios of `BasaltTests --death-test <name>`
// (docs/design/13-Testing.md section 13.1.2). Each scenario terminates the
// way the scenario it models terminates.

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Result.h"

namespace Basalt::Testing
{
	// Runs the named scenario. Returns false for an unknown name.
	bool RunDeathScenario(const std::string& name)
	{
		if (name == "verify")
		{
			// A failing BS_CORE_VERIFY: it reports on stderr and aborts,
			// exactly like an engine verify does (03 section 3.3.1).
			BS_CORE_VERIFY(false, "Death test 'verify': this verify always fails");
			return true;
		}
		if (name == "result-get-value")
		{
			// GetValue() on a result that holds an error is a bug: the verify
			// names the error and aborts (03 section 3.1.3).
			const Basalt::Result<int> result = Basalt::MakeError(Basalt::ErrorCode::NotFound, "missing item");
			(void)result.GetValue();
			return true;
		}
		if (name == "result-get-error-on-success")
		{
			// GetError() on a successful result is a bug: the verify aborts
			// (03 section 3.1.3).
			const Basalt::Result<int> result = 42;
			(void)result.GetError();
			return true;
		}
		return false;
	}
}
