// PakArchive and PakWriter tests, docs/design/13-Testing.md section 13.3.2
// (the three M1.11 tests).

#include "Basalt/FileSystem/PakArchive.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakWriter.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

using Basalt::ErrorCode;
using Basalt::FileSystem;
using Basalt::PakArchive;
using Basalt::PakEntryInfo;
using Basalt::PakFormatVersion;
using Basalt::PakInput;
using Basalt::PakWriter;
using Basalt::Testing::TestEnvironment;

TEST_SUITE("Unit")
{
	TEST_CASE("FileSystem: pak round-trip")
	{
		TestEnvironment env;

		// 50 random blobs from 0 B to 4 MB, half asset entries (compressed),
		// half raw-file entries (stored).
		std::mt19937 rng(0xBA5A17);
		std::vector<PakInput> inputs;
		std::vector<std::vector<uint8_t>> blobs;
		inputs.reserve(50);
		blobs.reserve(50);

		for (uint32_t index = 0; index < 50; ++index)
		{
			std::uniform_int_distribution<size_t> sizeDistribution(0, 4u * 1024u * 1024u);
			std::uniform_int_distribution<unsigned int> byteDistribution(0, 255);

			std::vector<uint8_t> blob(sizeDistribution(rng));
			for (uint8_t& value : blob)
				value = static_cast<uint8_t>(byteDistribution(rng));

			PakInput input;
			input.Handle = index + 1;
			input.Type = index % 2 == 0 ? 7u : 0u; // asset entries and raw-file entries
			input.Path = "Assets/Blob" + std::to_string(index) + ".bin";
			input.Blob = blob;
			input.Store = input.Type == 0;
			inputs.push_back(input);
			blobs.push_back(std::move(blob));
		}

		const auto pakPath = env.GetTempDirectory() / "roundtrip.pak";
		REQUIRE(PakWriter::Write(pakPath, inputs).IsOk());

		const auto opened = PakArchive::Open(pakPath);
		REQUIRE(opened.IsOk());
		const auto& archive = opened.GetValue();
		CHECK(archive->GetFormatVersion() == PakFormatVersion);
		CHECK(archive->GetEntries().size() == 50);

		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const PakInput& input = inputs[index];
			const std::vector<uint8_t>& expected = blobs[index];

			// By handle.
			const PakEntryInfo* byHandle = archive->FindByHandle(input.Handle);
			REQUIRE(byHandle != nullptr);
			CHECK(byHandle->Path == input.Path);
			CHECK(byHandle->IsRawFile == (input.Type == 0));

			auto byHandleBytes = archive->Read(*byHandle);
			REQUIRE(byHandleBytes.IsOk());
			CHECK(byHandleBytes.GetValue() == expected);

			// By path: asset entries in the asset map, raw-file entries in
			// the raw-file map.
			const PakEntryInfo* byPath = input.Type == 0 ? archive->FindRawFile(input.Path) : archive->FindAssetByPath(input.Path);
			REQUIRE(byPath != nullptr);
			CHECK(byPath->Handle == input.Handle);

			auto byPathBytes = archive->Read(*byPath);
			REQUIRE(byPathBytes.IsOk());
			CHECK(byPathBytes.GetValue() == expected);
		}
	}

	TEST_CASE("FileSystem: pak detects corruption")
	{
		TestEnvironment env;

		// The checksum failure logs exactly one Asset error, which this test
		// expects.
		env.ExpectLogError("Asset", "failed checksum");

		const std::vector<uint8_t> storedBlob{ 'a', 'u', 'd', 'i', 'o', '-', 'b', 'l', 'o', 'b' };
		const std::vector<uint8_t> assetBlob{ 'p', 'r', 'e', 'f', 'a', 'b' };

		PakInput storedInput;
		storedInput.Handle = 1;
		storedInput.Type = 0;
		storedInput.Path = "Audio/Theme.ogg";
		storedInput.Blob = storedBlob;
		storedInput.Store = true;

		PakInput assetInput;
		assetInput.Handle = 2;
		assetInput.Type = 3;
		assetInput.Path = "Prefabs/Block.prefab";
		assetInput.Blob = assetBlob;

		const std::array<PakInput, 2> pakInputs{ storedInput, assetInput };
		const auto pakPath = env.GetTempDirectory() / "corrupt.pak";
		REQUIRE(PakWriter::Write(pakPath, pakInputs).IsOk());

		// Find where the stored entry's data lives, then close the archive:
		// Windows refuses to open a file for writing while another handle has
		// it open, and PakArchive holds its own (03 section 3.8.4).
		std::uint64_t dataOffset = 0;
		{
			const auto opened = PakArchive::Open(pakPath);
			REQUIRE(opened.IsOk());
			const PakEntryInfo* entry = opened.GetValue()->FindByHandle(1);
			REQUIRE(entry != nullptr);
			REQUIRE(entry->Size >= 2);
			dataOffset = entry->Offset;
		}

		// Flip one byte of the stored entry's data region; the checksum can
		// no longer match.
		auto bytes = FileSystem::ReadBytes(pakPath);
		REQUIRE(bytes.IsOk());
		std::vector<uint8_t>& file = bytes.GetValue();
		file.at(static_cast<size_t>(dataOffset) + 1) ^= 0xFF;
		REQUIRE(FileSystem::WriteBytes(pakPath, file).IsOk());

		// The open archive still holds its own handle; re-open so the read
		// sees the flipped bytes.
		const auto reopened = PakArchive::Open(pakPath);
		REQUIRE(reopened.IsOk());
		const PakEntryInfo* corrupted = reopened.GetValue()->FindByHandle(1);
		REQUIRE(corrupted != nullptr);

		auto result = reopened.GetValue()->Read(*corrupted);
		CHECK(result.IsError());
		CHECK(result.GetError().Code == ErrorCode::CorruptAsset);
	}

	TEST_CASE("FileSystem: pak output is deterministic")
	{
		TestEnvironment env;

		const std::string textA = "the quick brown fox";
		const std::string textB = "jumps over the lazy dog";
		const std::vector<uint8_t> blobA(textA.begin(), textA.end());
		const std::vector<uint8_t> blobB(textB.begin(), textB.end());

		PakInput inputA;
		inputA.Handle = 10;
		inputA.Type = 3;
		inputA.Path = "Prefabs/A.prefab";
		inputA.Blob = blobA;

		PakInput inputB;
		inputB.Handle = 4;
		inputB.Type = 0;
		inputB.Path = "Audio/B.ogg";
		inputB.Blob = blobB;
		inputB.Store = true;

		const std::array<PakInput, 2> inputs{ inputA, inputB };

		const auto firstPath = env.GetTempDirectory() / "first.pak";
		REQUIRE(PakWriter::Write(firstPath, inputs).IsOk());

		// The second time the entries arrive in shuffled order.
		std::array<PakInput, 2> shuffled = inputs;
		std::shuffle(shuffled.begin(), shuffled.end(), std::mt19937(7));
		const auto secondPath = env.GetTempDirectory() / "second.pak";
		REQUIRE(PakWriter::Write(secondPath, std::span<const PakInput>(shuffled)).IsOk());

		auto first = FileSystem::ReadBytes(firstPath);
		REQUIRE(first.IsOk());
		auto second = FileSystem::ReadBytes(secondPath);
		REQUIRE(second.IsOk());
		CHECK(second.GetValue() == first.GetValue());
	}
}
