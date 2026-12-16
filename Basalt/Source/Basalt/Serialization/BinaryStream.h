// Binary stream, docs/design/03-CoreSystems.md section 3.11.4.
//
// All engine binary formats are little-endian; the writer appends field by
// field with no implicit padding, the reader never throws or asserts on bad
// data (a sticky failed flag turns every later read into a
// value-initialized result).

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace Basalt
{
	// The host check of 03 section 3.11.4: every supported platform is
	// little-endian.
	static_assert(std::endian::native == std::endian::little, "Basalt binary formats are little-endian");

	namespace Detail
	{
		// The stored type of Write/Read: the underlying integer of an enum,
		// the type itself for arithmetic types.
		template<typename T>
		struct UnderlyingOf
		{
			// CamelCase because 14-CodeStyle.md requires it of every type
			// alias, the conventional `type` included.
			using Type = T;
		};
		template<typename T>
			requires std::is_enum_v<T>
		struct UnderlyingOf<T>
		{
			using Type = std::underlying_type_t<T>;
		};
	} // namespace Detail

	class BinaryStreamWriter
	{
	public:
		void WriteBytes(std::span<const uint8_t> bytes) { m_Buffer.insert(m_Buffer.end(), bytes.begin(), bytes.end()); }

		// T is arithmetic or an enum; its little-endian bytes, field by
		// field, never a struct memcpy.
		template<typename T>
			requires std::is_arithmetic_v<T> || std::is_enum_v<T>
		void Write(const T& value)
		{
			using Underlying = typename Detail::UnderlyingOf<T>::Type;
			const Underlying widened = static_cast<Underlying>(value);
			const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&widened);
			WriteBytes(std::span(bytes, sizeof(Underlying)));
		}

		void WriteString(std::string_view text)
		{
			Write<uint32_t>(static_cast<uint32_t>(text.size()));
			WriteBytes(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		}

		template<typename T>
			requires std::is_arithmetic_v<T> || std::is_enum_v<T>
		void WriteArray(std::span<const T> items)
		{
			Write<uint64_t>(static_cast<uint64_t>(items.size()));
			for (const T& item : items)
				Write(item);
		}

		void WriteVec2(const glm::vec2& value)
		{
			Write(value.x);
			Write(value.y);
		}
		void WriteVec3(const glm::vec3& value)
		{
			Write(value.x);
			Write(value.y);
			Write(value.z);
		}
		void WriteVec4(const glm::vec4& value)
		{
			Write(value.x);
			Write(value.y);
			Write(value.z);
			Write(value.w);
		}
		// Quaternion as x, y, z, w (03 section 3.11.4).
		void WriteQuat(const glm::quat& value)
		{
			Write(value.x);
			Write(value.y);
			Write(value.z);
			Write(value.w);
		}
		// mat4 as 16 floats column-major.
		void WriteMat4(const glm::mat4& value)
		{
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					Write(value[column][row]);
		}

		// Zero bytes until the size is a multiple of `alignment`.
		void Align(uint32_t alignment)
		{
			if (alignment == 0) return;
			const size_t remainder = m_Buffer.size() % alignment;
			if (remainder == 0) return;
			for (size_t index = 0; index < alignment - remainder; ++index)
				m_Buffer.push_back(0);
		}

		const std::vector<uint8_t>& GetBuffer() const { return m_Buffer; }
		std::vector<uint8_t> TakeBuffer() { return std::move(m_Buffer); }

	private:
		std::vector<uint8_t> m_Buffer;
	};

	class BinaryStreamReader
	{
	public:
		explicit BinaryStreamReader(std::span<const uint8_t> data) : m_Data(data) {}

		template<typename T>
			requires std::is_arithmetic_v<T> || std::is_enum_v<T>
		T Read()
		{
			using Underlying = typename Detail::UnderlyingOf<T>::Type;
			Underlying value{};
			const uint8_t* bytes = reinterpret_cast<uint8_t*>(&value);
			ReadInto(std::span<uint8_t>(const_cast<uint8_t*>(bytes), sizeof(Underlying)));
			if (!IsOk()) return T{};
			return static_cast<T>(value);
		}

		std::string ReadString(uint32_t maxLength = 1u << 20)
		{
			const uint32_t length = Read<uint32_t>();
			if (!IsOk() || length > maxLength)
			{
				Fail();
				return {};
			}
			std::string text;
			text.resize(length);
			if (length > 0) ReadInto(std::span<uint8_t>(reinterpret_cast<uint8_t*>(text.data()), length));
			return text;
		}

		template<typename T>
			requires std::is_arithmetic_v<T> || std::is_enum_v<T>
		std::vector<T> ReadArray(uint64_t maxCount)
		{
			const uint64_t count = Read<uint64_t>();
			if (!IsOk() || count > maxCount)
			{
				Fail();
				return {};
			}
			std::vector<T> items;
			items.reserve(static_cast<size_t>(count));
			for (uint64_t index = 0; index < count && IsOk(); ++index)
				items.push_back(Read<T>());
			if (!IsOk()) return {};
			return items;
		}

		// Raw bytes: the length is the caller's, so the reader only bounds it by
		// what is left (03 section 3.11.4: a short read sets the sticky flag).
		std::vector<uint8_t> ReadBytes(size_t count)
		{
			std::vector<uint8_t> bytes;
			if (count > GetRemaining())
			{
				Fail();
				return bytes;
			}
			bytes.resize(count);
			if (count > 0) ReadInto(bytes);
			return bytes;
		}

		// True when every byte of the input has been consumed.
		bool IsAtEnd() const { return m_Position == m_Data.size(); }

		glm::vec2 ReadVec2() { return { Read<float>(), Read<float>() }; }
		glm::vec3 ReadVec3() { return { Read<float>(), Read<float>(), Read<float>() }; }
		glm::vec4 ReadVec4() { return { Read<float>(), Read<float>(), Read<float>(), Read<float>() }; }
		glm::quat ReadQuat()
		{
			// The format stores x, y, z, w; glm's constructor is (w, x, y, z).
			const float x = Read<float>();
			const float y = Read<float>();
			const float z = Read<float>();
			const float w = Read<float>();
			return glm::quat(w, x, y, z);
		}
		glm::mat4 ReadMat4()
		{
			glm::mat4 value = glm::mat4(1.0f);
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					value[column][row] = Read<float>();
			return value;
		}

		void Skip(size_t bytes)
		{
			if (bytes > GetRemaining())
			{
				Fail();
				return;
			}
			m_Position += bytes;
		}

		void Align(uint32_t alignment)
		{
			if (alignment == 0) return;
			const size_t remainder = m_Position % alignment;
			if (remainder == 0) return;
			Skip(alignment - remainder);
		}

		bool IsOk() const { return m_Failed == false; }
		size_t GetPosition() const { return m_Position; }
		size_t GetRemaining() const { return m_Data.size() - m_Position; }

	private:
		// Sets the sticky failed flag; every later read returns a
		// value-initialized result (03 section 3.11.4).
		void Fail() { m_Failed = true; }

		void ReadInto(std::span<uint8_t> target)
		{
			if (m_Failed) return;
			// Split so neither subtraction can underflow: the length is checked
			// against the whole span first, then the position against what is left.
			// The single `target.size() > size() - position` form is correct but
			// GCC -O2 -Warray-bounds cannot prove it safe (it will not assume the
			// position stays within the span across Skip/ReadInto).
			if (target.size() > m_Data.size() || m_Position > m_Data.size() - target.size())
			{
				Fail();
				return;
			}
			std::memcpy(target.data(), m_Data.data() + m_Position, target.size());
			m_Position += target.size();
		}

		std::span<const uint8_t> m_Data;
		size_t m_Position = 0;
		bool m_Failed = false;
	};
}
