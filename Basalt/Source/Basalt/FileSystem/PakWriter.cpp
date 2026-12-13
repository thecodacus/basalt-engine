// PakWriter implementation, docs/design/04-AssetSystem.md section 4.6.3.

#include "Basalt/FileSystem/PakWriter.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakArchive.h" // PakFormatVersion
#include "Basalt/Platform/PlatformUtils.h"

#include <zstd.h>

#include <algorithm>
#include <cstdio>

namespace Basalt
{
	namespace
	{
		// The zstd compression level for pak entries (04 section 4.6.3);
		// fixed so the output stays deterministic.
		constexpr int PakCompressionLevel = 19;

		// Entry data starts at 16-byte-aligned offsets (04 section 4.6.3).
		constexpr uint64_t PakAlignment = 16;

		// Little-endian binary writer with a sticky error flag; every integer
		// is written byte by byte so the output does not depend on the host
		// endianness.
		class PakBinaryWriter
		{
		public:
			explicit PakBinaryWriter(std::FILE* file) : m_File(file) {}

			void Bytes(std::span<const uint8_t> bytes)
			{
				if (bytes.empty()) return;
				if (std::fwrite(bytes.data(), 1, bytes.size(), m_File) != bytes.size()) m_Ok = false;
			}

			void U8(uint8_t value)
			{
				const uint8_t byte = value;
				Bytes(std::span<const uint8_t>(&byte, 1));
			}

			void U16(uint16_t value)
			{
				const uint8_t bytes[2] = { static_cast<uint8_t>(value & 0xFF), static_cast<uint8_t>((value >> 8) & 0xFF) };
				Bytes(std::span<const uint8_t>(bytes, 2));
			}

			void U32(uint32_t value)
			{
				uint8_t bytes[4];
				for (int index = 0; index < 4; ++index)
					bytes[index] = static_cast<uint8_t>((value >> (8 * index)) & 0xFF);
				Bytes(std::span<const uint8_t>(bytes, 4));
			}

			void U64(uint64_t value)
			{
				uint8_t bytes[8];
				for (int index = 0; index < 8; ++index)
					bytes[index] = static_cast<uint8_t>((value >> (8 * index)) & 0xFF);
				Bytes(std::span<const uint8_t>(bytes, 8));
			}

			// Zero bytes, for the header placeholder and the alignment
			// padding.
			void Zeroes(uint64_t count)
			{
				const uint8_t zero = 0;
				const std::span<const uint8_t> zeroes(&zero, 1);
				for (uint64_t index = 0; index < count; ++index)
					Bytes(zeroes);
			}

			// Pads with zeroes up to the next alignment boundary.
			void Align()
			{
				std::FILE* handle = PositionFile();
				if (handle == nullptr)
				{
					m_Ok = false;
					return;
				}
				const uint64_t remainder = static_cast<uint64_t>(std::ftell(handle)) % PakAlignment;
				if (remainder != 0) Zeroes(PakAlignment - remainder);
			}

			uint64_t Position()
			{
				std::FILE* handle = PositionFile();
				if (handle == nullptr)
				{
					m_Ok = false;
					return 0;
				}
				return static_cast<uint64_t>(std::ftell(handle));
			}

			bool Ok() const { return m_Ok; }

		private:
			// ftell needs a non-const FILE*; Position/Align are the only
			// callers and they are non-const.
			std::FILE* PositionFile() { return m_Ok ? m_File : nullptr; }

			std::FILE* m_File;
			bool m_Ok = true;
		};
	} // namespace

	Result<void> PakWriter::Write(const std::filesystem::path& outPath, std::span<const PakInput> inputs)
	{
		// Sort by Handle ascending; duplicate handles are a programming
		// error (04 section 4.6.3).
		std::vector<const PakInput*> sorted;
		sorted.reserve(inputs.size());
		for (const PakInput& input : inputs)
			sorted.push_back(&input);
		std::sort(sorted.begin(), sorted.end(), [](const PakInput* lhs, const PakInput* rhs) { return lhs->Handle < rhs->Handle; });

		[[maybe_unused]] const bool hasDuplicateHandle =
			std::adjacent_find(sorted.begin(), sorted.end(),
				[](const PakInput* lhs, const PakInput* rhs) { return lhs->Handle == rhs->Handle; }) != sorted.end();
		BS_CORE_ASSERT(!hasDuplicateHandle, "Duplicate handles in pak input");

		// The atomic-write temp file, a sibling of the target (04 section
		// 4.6.3).
		const std::filesystem::path tempPath = FileSystem::FromUtf8(FileSystem::ToUtf8(outPath) + ".tmp");

		std::FILE* file = PlatformUtils::OpenFileForWrite(tempPath);
		if (file == nullptr) return MakeError(ErrorCode::IoError, "open failed for '{}'", FileSystem::ToUtf8(tempPath));

		auto fail = [&](const Error& error)
		{
			std::fclose(file);
			std::filesystem::remove(tempPath);
			return Result<void>(error);
		};

		PakBinaryWriter writer(file);

		// The zeroed 32-byte header placeholder (04 section 4.6.3); the real
		// header goes in at offset 0 once the TOC offset and size are known.
		writer.Zeroes(32);

		struct TocRecord
		{
			const PakInput* Input;
			uint64_t Offset;
			uint64_t CompressedSize;
			uint64_t Size;
			uint64_t Checksum;
			uint8_t Compression;
		};
		std::vector<TocRecord> records;
		records.reserve(sorted.size());

		for (const PakInput* input : sorted)
		{
			if (input->Path.size() > 0xFFFF)
				return fail(MakeError(ErrorCode::InvalidArgument, "Pak entry path is too long: '{}'", input->Path));

			// Pad to the alignment, then record the offset (04 section
			// 4.6.3).
			writer.Align();
			const uint64_t offset = writer.Position();

			const uint64_t checksum = FileSystem::HashBytes(input->Blob);

			uint8_t compression = 1;
			uint64_t compressedSize = input->Blob.size();
			std::vector<uint8_t> compressed;
			if (input->Store)
			{
				compression = 0;
				writer.Bytes(input->Blob);
			}
			else
			{
				compressed.resize(ZSTD_compressBound(input->Blob.size()));
				const size_t result =
					ZSTD_compress(compressed.data(), compressed.size(), input->Blob.data(), input->Blob.size(), PakCompressionLevel);
				if (ZSTD_isError(result)) return fail(MakeError(ErrorCode::IoError, "zstd error: {}", ZSTD_getErrorName(result)));
				compressedSize = result;
				writer.Bytes(std::span<const uint8_t>(compressed.data(), compressedSize));
			}
			records.push_back(TocRecord{ input, offset, compressedSize, input->Blob.size(), checksum, compression });
		}

		if (!writer.Ok()) return fail(MakeError(ErrorCode::IoError, "write failed for '{}'", FileSystem::ToUtf8(tempPath)));

		// Pad to the alignment and write the TOC (04 section 4.6.3).
		writer.Align();
		const uint64_t tocOffset = writer.Position();
		for (const TocRecord& record : records)
		{
			writer.U64(record.Input->Handle);
			writer.U32(record.Input->Type);
			writer.U8(record.Compression);
			writer.Zeroes(3); // Reserved
			writer.U64(record.Offset);
			writer.U64(record.CompressedSize);
			writer.U64(record.Size);
			writer.U64(record.Checksum);
			writer.U16(static_cast<uint16_t>(record.Input->Path.size()));
			writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(record.Input->Path.data()), record.Input->Path.size()));
		}
		const uint64_t tocSize = writer.Position() - tocOffset;

		if (!writer.Ok()) return fail(MakeError(ErrorCode::IoError, "write failed for '{}'", FileSystem::ToUtf8(tempPath)));

		// The real header at offset 0, then flush and rename over the target
		// (04 section 4.6.3).
		if (std::fseek(file, 0, SEEK_SET) != 0)
			return fail(MakeError(ErrorCode::IoError, "seek failed for '{}'", FileSystem::ToUtf8(tempPath)));
		writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>("BPAK"), 4));
		writer.U32(PakFormatVersion);
		writer.U64(tocOffset);
		writer.U64(tocSize);
		writer.U32(static_cast<uint32_t>(records.size()));
		writer.U32(0); // Flags
		if (!writer.Ok()) return fail(MakeError(ErrorCode::IoError, "write failed for '{}'", FileSystem::ToUtf8(tempPath)));

		PlatformUtils::FlushFile(file);
		std::fclose(file);

		std::error_code renameEc;
		std::filesystem::rename(tempPath, outPath, renameEc);
		if (renameEc)
		{
			std::filesystem::remove(tempPath);
			return MakeError(ErrorCode::IoError, "rename failed for '{}': {}", FileSystem::ToUtf8(outPath), renameEc.message());
		}
		return {};
	}
}
