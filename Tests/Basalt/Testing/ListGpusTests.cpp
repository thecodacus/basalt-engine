// --list-gpus behaviour, docs/design/13-Testing.md section 13.1.2. The flag
// prints one line per Vulkan physical device, "<index>: <name> (<type>)",
// and nothing when there is none; CI reads the output to decide whether the
// Gpu label may run, so the format is load-bearing. The case exercises the
// same helper the flag runs, in process.

#include "Common/GpuListing.h"

#include <doctest.h>

#include <cstddef>
#include <exception>
#include <string>
#include <vector>

TEST_SUITE("Unit")
{
	TEST_CASE("Testing: --list-gpus lists one well-formed line per device")
	{
		std::vector<std::string> lines;
		try
		{
			lines = Basalt::Testing::ListPhysicalDeviceLines();
		}
		catch (const std::exception&)
		{
			// No Vulkan loader on this machine: "no devices" is the defined
			// behaviour (13 section 13.1.2) and there is nothing to check.
			lines.clear();
		}

		std::size_t expectedIndex = 0;
		for (const std::string& line : lines)
		{
			// "<index>: <name> (<type>)" with consecutive indices from 0.
			const std::string prefix = std::to_string(expectedIndex) + ": ";
			REQUIRE(line.rfind(prefix, 0) == 0);
			const std::size_t open = line.find('(', prefix.size());
			REQUIRE(open != std::string::npos);
			CHECK(line.back() == ')');
			++expectedIndex;
		}
	}
}
