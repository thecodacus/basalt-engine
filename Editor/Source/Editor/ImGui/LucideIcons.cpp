#include "LucideIcons.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace Basalt::Editor
{
	namespace Json = Basalt::Json;

	// How far above the text baseline an icon's middle sits, as a fraction of the em.
	constexpr float IconAlignmentNudgeEm = 0.1F;

	bool LucideIcons::Load(VirtualFileSystem& fileSystem)
	{
		// Read through the virtual file system rather than the file system: the same code
		// has to work from a .pak and from a build tree (03 section 3.8). Json's own
		// ParseVirtualFile is a stub, so the bytes are read here and parsed.
		const Result<std::vector<std::uint8_t>> bytes = fileSystem.ReadBytes(LucideCodepointsPath);
		if (bytes.IsError())
		{
			BS_CORE_WARN_TAG(
				"Editor", "{} could not be read; the editor's icons will draw nothing: {}", LucideCodepointsPath, bytes.GetError().Message);
			return false;
		}

		const Result<Json::Document> document =
			Json::Parse(std::string_view(reinterpret_cast<const char*>(bytes.GetValue().data()), bytes.GetValue().size()),
				std::string(LucideCodepointsPath));
		if (document.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "{} is not valid JSON and the editor's icons will draw nothing: {}", LucideCodepointsPath,
				document.GetError().Message);
			return false;
		}

		const Json::Document& root = document.GetValue();
		if (!root.is_object())
		{
			BS_CORE_WARN_TAG("Editor", "{} is not a mapping of icon name to codepoint", LucideCodepointsPath);
			return false;
		}

		m_CodePoints.clear();
		m_CodePoints.reserve(root.size());
		for (const auto& [name, value] : root.items())
		{
			// Read as the widest integer nlohmann stores rather than as a uint16_t: a
			// narrowing get goes through a conversion path GCC's -O2 warns about inside
			// the library (RecentProjects.cpp names the same trap).
			if (!value.is_number_integer()) continue;
			const int64_t codePoint = value.get<int64_t>();
			if (codePoint <= 0 || codePoint > 0xFFFF) continue;
			m_CodePoints.emplace(name, static_cast<std::uint16_t>(codePoint));
		}

		m_Loaded = !m_CodePoints.empty();
		if (!m_Loaded)
		{
			BS_CORE_WARN_TAG("Editor", "{} held no codepoints", LucideCodepointsPath);
		}
		return m_Loaded;
	}

	bool LucideIcons::MergeIconFont(VirtualFileSystem& fileSystem, ImGuiIO& io, const float referenceSizePixels)
	{
		const Result<std::filesystem::path> resolved = fileSystem.ResolveToDisk(LucideFontPath);
		if (!resolved.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "{} could not be resolved; the editor's icons will draw nothing", LucideFontPath);
			return false;
		}

		// Merged rather than added beside Inter, because a separate font is a separate
		// ImFont and Dear ImGui does not fall back from one to the next -- an icon drawn
		// through the second font would not resize with the first, and the editor changes
		// its font size from Preferences.
		//
		// Only the Private Use Area is merged. Lucide's 2557 icons live in U+E038..U+E8F5,
		// so the range is what keeps the merge from rasterising every glyph in the font, and
		// it is the same range the text fonts exclude (see IconRanges in the header).

		ImFontConfig config;
		config.MergeMode = true;
		config.OversampleH = 1;
		config.OversampleV = 1;
		// Lucide draws on a 24-unit grid whose baseline is the bottom of the grid, so its
		// glyphs sit lower than Inter's x-height. Lifting them by a tenth of an em puts the
		// middle of an icon on the middle of the text beside it; without it every icon rides
		// below its own label. Dear ImGui refuses a glyph offset without a reference size,
		// which is what `referenceSizePixels` is for.
		config.GlyphOffset.y = -referenceSizePixels * IconAlignmentNudgeEm;

		io.Fonts->AddFontFromFileTTF(resolved.GetValue().string().c_str(), referenceSizePixels, &config, // check-allow: string()
			IconRanges);
		return true;
	}

	IconGlyph LucideIcons::FindGlyph(ImGuiIO& io, const ImWchar code, const float size)
	{
		IconGlyph found;
		if (code == 0 || size <= 0.0F) return found;
		for (int index = 0; index < io.Fonts->Fonts.Size; ++index)
		{
			ImFont* font = io.Fonts->Fonts[index];
			if (font == nullptr) continue;
			ImFontBaked* baked = font->GetFontBaked(size);
			ImFontGlyph* glyph = baked != nullptr ? baked->FindGlyphNoFallback(code) : nullptr;
			if (glyph == nullptr) continue;
			found.Font = font;
			found.Baked = baked;
			found.Glyph = glyph;
			return found;
		}
		return found;
	}

	std::uint16_t LucideIcons::CodePoint(const std::string_view lucideName) const
	{
		const auto found = m_CodePoints.find(std::string(lucideName));
		if (found == m_CodePoints.end()) return 0;
		return found->second;
	}
} // namespace Basalt::Editor
