// Vulkan physical-device listing for the --list-gpus test flag,
// docs/design/13-Testing.md section 13.1.2. Shared by BasaltTests' main and
// its test so both exercise the same code.

#pragma once

#include <string>
#include <vector>

namespace Basalt::Testing
{
	// One string per Vulkan physical device, "<index>: <name> (<type>)",
	// in enumeration order with indices from 0; empty when there is none.
	// Throws std::exception when the Vulkan loader or an instance is
	// unavailable, which callers read as "no devices".
	std::vector<std::string> ListPhysicalDeviceLines();
}
