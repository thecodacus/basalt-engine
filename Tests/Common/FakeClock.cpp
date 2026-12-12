// Compiles FakeClock.h as part of the test build and checks at compile time
// that the fixture satisfies the engine clock interface (13-Testing.md
// section 13.2.5). FakeClock itself is header-only; this translation unit
// exists so the fixture is built and type-checked even before a test uses it.

#include "Common/FakeClock.h"

#include <type_traits>

namespace Basalt::Testing
{
	static_assert(std::is_base_of_v<Basalt::IClock, FakeClock>, "FakeClock must implement Basalt::IClock");
}
