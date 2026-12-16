// Binary stream tests, docs/design/13-Testing.md section 13.6 (the
// "Serialization: binary stream round-trip" test) against the contract of
// 03-CoreSystems.md section 3.11.4.

#include "Basalt/Serialization/BinaryStream.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

using Basalt::BinaryStreamReader;
using Basalt::BinaryStreamWriter;

namespace
{
	enum class TestStreamEnum : uint8_t
	{
		First = 0,
		Second = 200,
	};
}

TEST_SUITE("Unit")
{
	TEST_CASE("Serialization: binary stream round-trip")
	{
		BinaryStreamWriter writer;

		// Every primitive, including the narrow integers and an enum.
		writer.Write<int8_t>(-128);
		writer.Write<uint8_t>(255);
		writer.Write<int16_t>(-32768);
		writer.Write<uint16_t>(65535);
		writer.Write<int32_t>(-123456789);
		writer.Write<uint32_t>(4000000000u);
		writer.Write<int64_t>(-9000000000000000000LL);
		writer.Write<uint64_t>(18000000000000000000ULL);
		writer.Write<float>(0.5f);
		writer.Write<double>(3.141592653589793);
		writer.Write<bool>(true);
		writer.Write<TestStreamEnum>(TestStreamEnum::Second);

		// Strings: empty, ASCII and UTF-8.
		writer.WriteString("");
		writer.WriteString("hello");
		writer.WriteString("h\u00e4llo \u4e16\u754c");

		// Arrays of two element types (WriteArray takes a span).
		const std::vector<float> floats{ 1.5f, -2.5f, 3.0f };
		const std::vector<uint32_t> ones{ 7u };
		const std::vector<int32_t> none{};
		writer.WriteArray(std::span<const float>(floats));
		writer.WriteArray(std::span<const uint32_t>(ones));
		writer.WriteArray(std::span<const int32_t>(none));

		// Vectors, quaternion and matrix.
		writer.WriteVec2({ 1.0f, 2.0f });
		writer.WriteVec3({ 1.0f, 2.0f, 3.0f });
		writer.WriteVec4({ 1.0f, 2.0f, 3.0f, 4.0f });
		// glm's constructor is (w, x, y, z); the format stores x, y, z, w.
		writer.WriteQuat(glm::quat(0.75f, 0.5f, 0.25f, 0.125f));
		writer.WriteMat4(glm::mat4(2.0f));

		// Aligned block whose padding must round-trip as zeros.
		writer.Align(16);
		writer.Write<uint32_t>(99u);

		const std::vector<uint8_t>& buffer = writer.GetBuffer();

		BinaryStreamReader reader(buffer);
		CHECK(reader.IsOk());

		CHECK(reader.Read<int8_t>() == -128);
		CHECK(reader.Read<uint8_t>() == 255);
		CHECK(reader.Read<int16_t>() == -32768);
		CHECK(reader.Read<uint16_t>() == 65535);
		CHECK(reader.Read<int32_t>() == -123456789);
		CHECK(reader.Read<uint32_t>() == 4000000000u);
		CHECK(reader.Read<int64_t>() == -9000000000000000000LL);
		CHECK(reader.Read<uint64_t>() == 18000000000000000000ULL);
		CHECK(reader.Read<float>() == doctest::Approx(0.5f));
		CHECK(reader.Read<double>() == doctest::Approx(3.141592653589793));
		CHECK(reader.Read<bool>() == true);
		CHECK(reader.Read<TestStreamEnum>() == TestStreamEnum::Second);

		CHECK(reader.ReadString() == "");
		CHECK(reader.ReadString() == "hello");
		CHECK(reader.ReadString() == "h\u00e4llo \u4e16\u754c");

		CHECK(reader.ReadArray<float>(8) == std::vector<float>({ 1.5f, -2.5f, 3.0f }));
		CHECK(reader.ReadArray<uint32_t>(8) == std::vector<uint32_t>({ 7u }));
		CHECK(reader.ReadArray<int32_t>(8).empty());

		CHECK(reader.ReadVec2() == glm::vec2(1.0f, 2.0f));
		CHECK(reader.ReadVec3() == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(reader.ReadVec4() == glm::vec4(1.0f, 2.0f, 3.0f, 4.0f));
		CHECK(reader.ReadQuat() == glm::quat(0.75f, 0.5f, 0.25f, 0.125f));
		CHECK(reader.ReadMat4() == glm::mat4(2.0f));

		// The alignment padded to a multiple of 16 with zeros; the reader
		// aligns the same way.
		reader.Align(16);
		CHECK(reader.GetPosition() % 16 == 0);
		CHECK(reader.Read<uint32_t>() == 99u);
		CHECK(reader.IsOk());
		CHECK(reader.GetRemaining() == 0);

		// A read past the end sets the sticky failed flag and every later
		// read returns a value-initialized result.
		const std::vector<uint8_t> tiny = { 1, 2, 3 };
		BinaryStreamReader overrun(tiny);
		CHECK(overrun.Read<uint32_t>() == 0u);
		CHECK(!overrun.IsOk());
		CHECK(overrun.Read<uint32_t>() == 0u);
		CHECK(overrun.ReadString() == "");
		CHECK(overrun.ReadString(4) == "");

		// A length above maxLength fails without a huge allocation.
		const std::vector<uint8_t> huge = { 0xFF, 0xFF, 0xFF, 0xFF, 0x01 };
		BinaryStreamReader limited(huge);
		CHECK(limited.ReadString(1024) == "");
		CHECK(!limited.IsOk());
	}

	TEST_CASE("Serialization: binary stream raw bytes")
	{
		// ReadBytes: the derived-data cache of 04-AssetSystem.md section 4.5
		// stores keys and blobs whose length the reader cannot know.
		BinaryStreamWriter writer;
		const std::vector<uint8_t> marker = { 0xde, 0xad, 0xbe, 0xef };
		writer.WriteBytes(marker);
		writer.Write<uint32_t>(7u);
		writer.WriteBytes(std::span<const uint8_t>{});

		BinaryStreamReader reader(writer.GetBuffer());
		CHECK(reader.ReadBytes(4) == std::vector<uint8_t>({ 0xde, 0xad, 0xbe, 0xef }));
		CHECK(reader.Read<uint32_t>() == 7u);
		CHECK(reader.ReadBytes(0).empty());
		CHECK(reader.IsAtEnd());
		CHECK(reader.IsOk());

		// More bytes than the input holds fails with an empty result and leaves
		// the position untouched, so the sticky flag is the only signal.
		BinaryStreamReader overrun(writer.GetBuffer());
		CHECK(overrun.ReadBytes(64).empty());
		CHECK(!overrun.IsOk());
		CHECK(!overrun.IsAtEnd());

		// A short read is caught the same way.
		const std::vector<uint8_t> three = { 1, 2, 3 };
		BinaryStreamReader truncated(three);
		CHECK(truncated.ReadBytes(2) == std::vector<uint8_t>({ 1, 2 }));
		CHECK(!truncated.IsAtEnd());
		CHECK(truncated.ReadBytes(2).empty());
		CHECK(!truncated.IsOk());
	}
}
