// Probing an encoded audio file, docs/design/08-Audio.md section 8.2 and
// 04-AssetSystem.md section 4.4.6.
//
// The audio *engine* of 08-Audio.md is M13.1 and owns `EngineAudioVfs`, the
// miniaudio VFS bridge clips play through. Decoding a file at *import* time is
// a different job — read the header, count the channels, measure the length —
// and it needs no engine, no device and no scene, so it lives here as a plain
// function over miniaudio's file decoder. Keeping it inside `Basalt` is also
// what keeps miniaudio a PRIVATE dependency of `Basalt` (02-RepoAndBuild.md
// section 2.2.6): the editor's importer calls this and never includes
// miniaudio itself.
//
// NOTE (M13.1): when `EngineAudioVfs` lands, the import-time probe can be
// rebuilt on it so that both paths read through the virtual file system;
// nothing here is part of the runtime contract.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace Basalt
{
	// What section 4.4.6 step 2 reads out of a file.
	struct AudioProbe
	{
		uint32_t Channels = 0;
		uint32_t SampleRate = 0;
		uint64_t PcmFrames = 0;
		// `PcmFrames / SampleRate`, seconds.
		float DurationSeconds = 0.0f;
	};

	// Opens `path` with miniaudio, reads its format and length, and decodes the
	// first 1024 frames to prove the file really decodes (section 4.4.6's three
	// failure cases). `reportName` is what an error names; the editor passes the
	// assets-relative path, so a log line never carries an absolute one.
	//
	// A file with no decodable frames, a corrupt header or a channel count other
	// than 1 or 2 is an error; nothing here logs.
	[[nodiscard]] Result<AudioProbe> ProbeAudioFile(const std::filesystem::path& path, std::string_view reportName);
} // namespace Basalt
