// The built-in death scenarios of `BasaltTests --death-test <name>`
// (docs/design/13-Testing.md section 13.1.2). Each scenario terminates the
// way the scenario it models terminates.

#include "Basalt/Core/Assert.h"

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
		return false;
	}
}
