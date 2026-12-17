// Probing an encoded audio file: docs/design/04-AssetSystem.md section 4.4.6.
//
// miniaudio is a PRIVATE dependency of Basalt (02-RepoAndBuild.md section
// 2.2.6), so this is the only place in the engine that includes it.

#include "Basalt/Audio/AudioProbe.h"

#include "Basalt/FileSystem/FileSystem.h"

// miniaudio.h is a C header whose inline helpers use C-style casts; the
// diagnostic is scoped to the include, as in the link test of M0.6. MSVC has no
// such pragma and reports an unknown one as C4068, so the guard keeps it off
// there, as in RuntimeApp.cpp.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
#include <miniaudio.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <format>
#include <vector>

namespace Basalt
{
	namespace
	{
		// Section 4.4.6: decoding this many frames proves the file decodes.
		constexpr ma_uint64 ProbeFrames = 1024;

		// Miniaudio's own message for a failed result, as a std::string.
		std::string MaMessage(ma_result result)
		{
			return std::format("{}", ma_result_description(result));
		}

		// Opens the file and reports the three failures of section 4.4.6 in its
		// own words. A decoder is always unmapped, so the caller owns it.
		Result<ma_decoder> OpenDecoder(const std::filesystem::path& path, std::string_view reportName)
		{
			// miniaudio converts a UTF-8 path itself, on Windows too.
			const std::string nativePath = FileSystem::ToUtf8(path);
			ma_decoder decoder{};
			// A null config asks miniaudio for the file's own format and channel
			// count, which is what the probe has to read.
			const ma_result result = ma_decoder_init_file(nativePath.c_str(), nullptr, &decoder);
			if (result != MA_SUCCESS)
			{
				return MakeError(ErrorCode::UnsupportedFormat, "Cannot decode audio file '{}': {}", reportName, MaMessage(result));
			}
			return decoder;
		}
	} // namespace

	Result<AudioProbe> ProbeAudioFile(const std::filesystem::path& path, std::string_view reportName)
	{
		const Result<ma_decoder> opened = OpenDecoder(path, reportName);
		if (opened.IsError()) return MakeError(opened.GetError().Code, "{}", opened.GetError().Message);

		// A decoder owns an allocation and a file handle. It is a POD, so the
		// copy inside the Result and this one share it and only this one is
		// uninitialized, once, here.
		ma_decoder decoder = opened.GetValue();
		struct DecoderGuard
		{
			ma_decoder* Decoder;
			~DecoderGuard() { ma_decoder_uninit(Decoder); }
		} guard{ &decoder };

		// Step 2: the format.
		const uint32_t channels = decoder.outputChannels;
		if (channels != 1 && channels != 2)
		{
			return MakeError(
				ErrorCode::UnsupportedFormat, "Audio file '{}' has {} channels; only mono and stereo are supported", reportName, channels);
		}

		// Step 1's third case: the first 1024 frames have to decode. A file
		// shorter than that decodes what it has, which is still a success.
		std::vector<float> samples(static_cast<size_t>(ProbeFrames) * channels, 0.0f);
		ma_uint64 framesRead = 0;
		const ma_result decoded = ma_decoder_read_pcm_frames(&decoder, samples.data(), ProbeFrames, &framesRead);
		if (decoded != MA_SUCCESS && decoded != MA_AT_END)
		{
			return MakeError(ErrorCode::UnsupportedFormat, "Cannot decode audio file '{}': {}", reportName, MaMessage(decoded));
		}

		// Step 2: the length.
		ma_uint64 totalFrames = 0;
		const ma_result length = ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames);
		if (length != MA_SUCCESS)
		{
			return MakeError(ErrorCode::UnsupportedFormat, "Cannot decode audio file '{}': {}", reportName, MaMessage(length));
		}

		AudioProbe probe;
		probe.Channels = channels;
		probe.SampleRate = decoder.outputSampleRate;
		probe.PcmFrames = totalFrames;
		// Miniaudio documents a zero length for some decoders; the frames read so
		// far are the fallback, and only a lower bound on the real length.
		if (probe.PcmFrames == 0) probe.PcmFrames = framesRead;
		if (probe.SampleRate != 0)
		{
			probe.DurationSeconds = static_cast<float>(static_cast<double>(probe.PcmFrames) / static_cast<double>(probe.SampleRate));
		}
		return probe;
	}
} // namespace Basalt
