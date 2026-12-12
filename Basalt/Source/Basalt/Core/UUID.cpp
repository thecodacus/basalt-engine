// UUID implementation, docs/design/03-CoreSystems.md section 3.1.2.

#include "Basalt/Core/UUID.h"

#include <spdlog/fmt/fmt.h>

#include <chrono>
#include <random>
#include <thread>

namespace Basalt
{
	// The random-draw bounds of section 3.1.2: draws below RandomMinimum are
	// reserved for built-in engine assets, draws at or above RandomMaximum
	// have the top bit set and are reserved for non-asset pak entries.
	static constexpr uint64_t RandomMinimum = 0x10000;
	static constexpr uint64_t RandomMaximum = 0x8000000000000000;

	// One mt19937_64 per thread, seeded once from random-device entropy mixed
	// with the steady clock and a hash of the thread id; thread-safe because
	// the generator is thread-local (03 section 3.1.2).
	static std::mt19937_64& GetThreadGenerator()
	{
		thread_local std::mt19937_64 s_Generator(
			[]
			{
				std::random_device device;
				uint64_t seed = static_cast<uint64_t>(device());
				seed ^= static_cast<uint64_t>(device());
				seed ^= static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
				seed ^= std::hash<std::thread::id>{}(std::this_thread::get_id());
				return seed;
			}());
		return s_Generator;
	}

	UUID::UUID()
	{
		std::mt19937_64& generator = GetThreadGenerator();
		// Reroll while the draw lands in a reserved range (03 section 3.1.2).
		do
		{
			m_Value = static_cast<uint64_t>(generator());
		} while (m_Value < RandomMinimum || m_Value >= RandomMaximum);
	}

	std::string UUID::ToString() const
	{
		return fmt::format("{:016x}", m_Value);
	}

	Result<UUID> UUID::FromString(std::string_view text)
	{
		if (text.size() != 16) return MakeError(ErrorCode::InvalidArgument, "Invalid UUID '{}': expected 16 hex digits", text);

		uint64_t value = 0;
		for (const char character : text)
		{
			uint64_t digit = 0;
			if (character >= '0' && character <= '9')
				digit = static_cast<uint64_t>(character - '0');
			else if (character >= 'a' && character <= 'f')
				digit = static_cast<uint64_t>(character - 'a') + 10;
			else if (character >= 'A' && character <= 'F')
				digit = static_cast<uint64_t>(character - 'A') + 10;
			else
				return MakeError(ErrorCode::InvalidArgument, "Invalid UUID '{}': expected 16 hex digits", text);
			value = (value << 4) | digit;
		}
		return UUID(value);
	}
}
