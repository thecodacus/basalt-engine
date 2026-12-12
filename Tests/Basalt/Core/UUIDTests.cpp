// UUID tests, docs/design/13-Testing.md section 13.3.2 (Core table).

#include "Basalt/Core/UUID.h"

#include <doctest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <unordered_set>

TEST_SUITE("Unit")
{
	TEST_CASE("Core: UUID generates unique values")
	{
		// 1,000,000 UUIDs are generated; none is 0, none lands in a reserved
		// range and there are no duplicates (13 section 13.3.2, Core table;
		// reserved ranges per 03 section 3.1.2).
		std::unordered_set<Basalt::UUID> uuids;
		uuids.reserve(1000000);
		bool sawNull = false;
		bool sawReserved = false;
		for (int i = 0; i < 1000000; ++i)
		{
			const Basalt::UUID uuid;
			const uint64_t value = uuid.GetValue();
			sawNull = sawNull || value == 0;
			sawReserved = sawReserved || value < 0x10000 || value >= 0x8000000000000000;
			uuids.insert(uuid);
		}
		CHECK_FALSE(sawNull);
		CHECK_FALSE(sawReserved);
		CHECK(uuids.size() == 1000000);

		// Value semantics: equality, ordering and the std::hash
		// specialization (03 section 3.1.2).
		CHECK(Basalt::UUID(5) == Basalt::UUID(5));
		CHECK(Basalt::UUID(5) < Basalt::UUID(6));
		CHECK(std::hash<Basalt::UUID>{}(Basalt::UUID(5)) == std::hash<Basalt::UUID>{}(Basalt::UUID(5)));
	}

	TEST_CASE("Core: UUID hex round-trip")
	{
		// 1,000 random UUIDs each round-trip through the hex form exactly;
		// the hex form is 16 lowercase hex characters and "xyz" is rejected
		// (13 section 13.3.2, Core table).
		std::mt19937_64 generator(20260611);
		for (int i = 0; i < 1000; ++i)
		{
			const Basalt::UUID uuid;
			const std::string hex = uuid.ToString();

			CHECK(hex.size() == 16);
			CHECK(std::all_of(hex.begin(), hex.end(),
				[](char character) { return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'); }));

			const Basalt::Result<Basalt::UUID> parsed = Basalt::UUID::FromString(hex);
			REQUIRE(parsed.IsOk());
			CHECK(parsed.GetValue() == uuid);
		}

		// "xyz" gives an error result with the documented code and message
		// (03 section 3.1.2).
		const Basalt::Result<Basalt::UUID> rejected = Basalt::UUID::FromString("xyz");
		CHECK_FALSE(rejected.IsOk());
		CHECK(rejected.GetError().Code == Basalt::ErrorCode::InvalidArgument);
		CHECK(rejected.GetError().Message == "Invalid UUID 'xyz': expected 16 hex digits");

		// Uppercase hex digits are accepted too (03 section 3.1.2).
		const Basalt::Result<Basalt::UUID> upper = Basalt::UUID::FromString("000000000000ABCD");
		REQUIRE(upper.IsOk());
		CHECK(upper.GetValue() == Basalt::UUID(0xABCD));

		// All-zero parses to Invalid() successfully: the caller decides
		// whether null is allowed (03 section 3.1.2).
		const Basalt::Result<Basalt::UUID> null = Basalt::UUID::FromString("0000000000000000");
		REQUIRE(null.IsOk());
		CHECK(null.GetValue() == Basalt::UUID::Invalid());
		CHECK_FALSE(null.GetValue().IsValid());
	}
}
