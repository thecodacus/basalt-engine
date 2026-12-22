// The exported game's icons. See Icons.h.

#include "Editor/Export/Icons.h"

#include "Basalt/FileSystem/FileSystem.h"

#include <stb_image.h>
#include <stb_image_resize2.h>
#include <stb_image_write.h>

#include <array>
#include <cstring>
#include <memory>

namespace Basalt::Editor
{
	namespace
	{
		// One decoded PNG: RGBA8, top row first, which is what stb_image and every
		// writer here agree on.
		struct DecodedImage
		{
			std::vector<uint8_t> Pixels;
			uint32_t Width = 0;
			uint32_t Height = 0;
		};

		DecodedImage Decode(const std::vector<uint8_t>& bytes)
		{
			DecodedImage image;
			int width = 0;
			int height = 0;
			// Four channels always: an RGB source has to become RGBA before it can
			// go into an icon, and a grayscale or palette source too.
			std::unique_ptr<uint8_t, void (*)(void*)> pixels(
				stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, nullptr, 4), &stbi_image_free);
			if (pixels == nullptr || width <= 0 || height <= 0) return image;
			image.Width = static_cast<uint32_t>(width);
			image.Height = static_cast<uint32_t>(height);
			image.Pixels.assign(pixels.get(), pixels.get() + static_cast<std::size_t>(width) * height * 4);
			return image;
		}

		// Resamples to a square of `size`, in sRGB with linear alpha (section
		// 12.3.4's Resampling row).
		Result<DecodedImage> Resize(const DecodedImage& source, uint32_t size)
		{
			DecodedImage resized;
			resized.Width = size;
			resized.Height = size;
			resized.Pixels.resize(static_cast<std::size_t>(size) * size * 4);
			const unsigned char* result = stbir_resize_uint8_srgb(source.Pixels.data(), static_cast<int>(source.Width),
				static_cast<int>(source.Height), static_cast<int>(source.Width) * 4, resized.Pixels.data(), static_cast<int>(size),
				static_cast<int>(size), static_cast<int>(size) * 4, STBIR_RGBA);
			if (result == nullptr)
				return Result<DecodedImage>(MakeError(ErrorCode::CorruptAsset, "the icon could not be resized to {}x{}", size, size));
			return resized;
		}

		// The collector `stbi_write_png_to_func` writes into.
		struct PngSink
		{
			std::vector<uint8_t>& Bytes;
		};

		void WriteToSink(void* context, void* data, int size)
		{
			auto* sink = static_cast<PngSink*>(context);
			auto* bytes = static_cast<uint8_t*>(data);
			sink->Bytes.insert(sink->Bytes.end(), bytes, bytes + size);
		}

		// One PNG in memory, or an error saying which size failed.
		Result<std::vector<uint8_t>> EncodePng(const DecodedImage& image)
		{
			std::vector<uint8_t> png;
			PngSink sink{ png };
			const int ok = stbi_write_png_to_func(&WriteToSink, &sink, static_cast<int>(image.Width), static_cast<int>(image.Height), 4,
				image.Pixels.data(), static_cast<int>(image.Width) * 4);
			if (ok == 0 || png.empty())
				return Result<std::vector<uint8_t>>(
					MakeError(ErrorCode::CorruptAsset, "the {}x{} icon could not be encoded", image.Width, image.Height));
			return png;
		}

		// Section 12.3.4's macOS row, in the order the section lists them. The last
		// four are the retina copies of the first four sizes, which is why 32 and 64
		// appear twice.
		const std::pair<const char*, uint32_t> IcnsEntries[11] = {
			{ "icp4", 16   },
			{ "icp5", 32   },
			{ "icp6", 64   },
			{ "ic07", 128  },
			{ "ic08", 256  },
			{ "ic09", 512  },
			{ "ic10", 1024 },
			{ "ic11", 32   },
			{ "ic12", 64   },
			{ "ic13", 256  },
			{ "ic14", 512  },
		};

		// The four bytes of `value`, most significant first. Both writers of the
		// `.icns` format need these and neither may write past the end of the
		// vector, so appending and overwriting are two functions, not one.
		void AppendBigEndian32(std::vector<uint8_t>& bytes, uint32_t value)
		{
			for (int shift = 24; shift >= 0; shift -= 8)
				bytes.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
		}

		void RewriteBigEndian32(std::vector<uint8_t>& bytes, std::size_t at, uint32_t value)
		{
			for (std::size_t index = 0; index < 4; ++index)
				bytes[at + index] = static_cast<uint8_t>((value >> (24 - 8 * index)) & 0xFF);
		}

		// One `.icns` entry: the type, the length including this header, the PNG.
		Result<void> AppendIcnsEntry(std::vector<uint8_t>& file, const DecodedImage& image, const char* type)
		{
			const Result<std::vector<uint8_t>> png = EncodePng(image);
			if (png.IsError()) return Result<void>(png.GetError());

			const std::size_t start = file.size();
			file.insert(file.end(),
				{ static_cast<uint8_t>(type[0]), static_cast<uint8_t>(type[1]), static_cast<uint8_t>(type[2]),
					static_cast<uint8_t>(type[3]) });
			// The length field takes its four bytes now, and is filled in once the
			// payload says how long the entry is.
			AppendBigEndian32(file, 0);
			file.insert(file.end(), png.GetValue().begin(), png.GetValue().end());
			RewriteBigEndian32(file, start + 4, static_cast<uint32_t>(file.size() - start));
			return {};
		}
	} // namespace

	bool ReadPngSize(const std::vector<uint8_t>& bytes, uint32_t& width, uint32_t& height)
	{
		static constexpr uint8_t Signature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
		if (bytes.size() < 24) return false;
		for (std::size_t i = 0; i < 8; ++i)
			if (bytes[i] != Signature[i]) return false;
		if (bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R') return false;
		const auto be32 = [&](std::size_t at)
		{
			return (static_cast<uint32_t>(bytes[at]) << 24) | (static_cast<uint32_t>(bytes[at + 1]) << 16) |
				(static_cast<uint32_t>(bytes[at + 2]) << 8) | static_cast<uint32_t>(bytes[at + 3]);
		};
		width = be32(16);
		height = be32(20);
		return width > 0 && height > 0;
	}

	Result<std::vector<uint8_t>> ReadIconFile(const std::filesystem::path& path)
	{
		const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
		if (bytes.IsError())
			return Result<std::vector<uint8_t>>(
				MakeError(bytes.GetError().Code, "'{}' could not be read: {}", FileSystem::ToUtf8(path), bytes.GetError().Message));
		return bytes;
	}

	Result<IconSet> BuildIconSet(const std::filesystem::path& sourcePng)
	{
		const Result<std::vector<uint8_t>> file = ReadIconFile(sourcePng);
		if (file.IsError()) return Result<IconSet>(file.GetError());

		uint32_t width = 0;
		uint32_t height = 0;
		if (!ReadPngSize(file.GetValue(), width, height) || width != height)
			return Result<IconSet>(MakeError(ErrorCode::ValidationFailed, "'{}' is not a square PNG", FileSystem::ToUtf8(sourcePng)));

		const DecodedImage source = Decode(file.GetValue());
		if (source.Pixels.empty())
			return Result<IconSet>(MakeError(ErrorCode::CorruptAsset, "'{}' could not be decoded", FileSystem::ToUtf8(sourcePng)));

		IconSet set;
		set.WindowsPng.reserve(IconSet::WindowsSizes.size());
		for (const uint32_t size : IconSet::WindowsSizes)
		{
			const Result<DecodedImage> resized = Resize(source, size);
			if (resized.IsError()) return Result<IconSet>(resized.GetError());
			const Result<std::vector<uint8_t>> png = EncodePng(resized.GetValue());
			if (png.IsError()) return Result<IconSet>(png.GetError());
			set.WindowsPng.push_back(png.GetValue());
		}

		const Result<DecodedImage> linux256 = Resize(source, 256);
		if (linux256.IsError()) return Result<IconSet>(linux256.GetError());
		const Result<std::vector<uint8_t>> linuxPng = EncodePng(linux256.GetValue());
		if (linuxPng.IsError()) return Result<IconSet>(linuxPng.GetError());
		set.LinuxPng = linuxPng.GetValue();

		std::vector<uint8_t>& icns = set.Icns;
		icns.insert(icns.end(), { 'i', 'c', 'n', 's' });
		AppendBigEndian32(icns, 0); // the total length, filled in below
		for (const auto& [type, size] : IcnsEntries)
		{
			const Result<DecodedImage> resized = Resize(source, size);
			if (resized.IsError()) return Result<IconSet>(resized.GetError());
			if (const Result<void> appended = AppendIcnsEntry(icns, resized.GetValue(), type); appended.IsError())
				return Result<IconSet>(appended.GetError());
		}
		RewriteBigEndian32(icns, 4, static_cast<uint32_t>(icns.size()));
		return set;
	}
} // namespace Basalt::Editor
