#include "Basalt/Core/Clock.h"

#include <chrono>

namespace Basalt
{
	namespace
	{
		// The default IClock, backed by std::chrono::steady_clock (03 section
		// 3.7). It stays an implementation detail here; M1.8 promotes it if the
		// rest of the Time system needs it by name.
		class SteadyClock final : public IClock
		{
		public:
			double Now() const override
			{
				return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
			}
		};
	}

	IClock& IClock::GetSteadyClock()
	{
		// Thread-safe initialisation (C++11 magic statics); the clock is
		// process-wide and lives for the whole run.
		static SteadyClock s_Clock;
		return s_Clock;
	}
}
