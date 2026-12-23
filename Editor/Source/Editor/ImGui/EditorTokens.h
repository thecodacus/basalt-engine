// The editor's design tokens, docs/design/20-EditorUX.md section 20.2.
//
// The theme is defined once, here, and every panel takes its colours, sizes and spacing
// from these names rather than from literals. A literal colour in panel code is a
// review finding: it is a second opinion about how the editor looks, and the editor
// only looks like one product while there is one opinion.
//
// The colour tokens are sRGB hex. The engine's ImGui backend draws these values
// straight into an sRGB target, so a token's bytes are its bytes -- `Colour()` divides
// by 255 and converts no gamma, which is what makes #16191D the grey the pixels show.

#pragma once

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Basalt::Editor::Ui
{
	// Section 20.2.1's neutrals. `bg.*` are the surfaces from the deepest gap to a
	// control under the cursor; `line` is the only edge anything gets; `text.*` are the
	// three readings text can have and the one used on a solid fill.
	inline constexpr std::uint32_t BgDeepest = 0x0E1013;
	inline constexpr std::uint32_t BgSurface = 0x16191D;
	inline constexpr std::uint32_t BgRaised = 0x21252B;
	inline constexpr std::uint32_t BgLifted = 0x2E333B;
	inline constexpr std::uint32_t BgPressed = 0x383E47;
	inline constexpr std::uint32_t Line = 0x2E333B;
	inline constexpr std::uint32_t LineStrong = 0x454C57;
	inline constexpr std::uint32_t TextPrimary = 0xE0E3E8;
	inline constexpr std::uint32_t TextSecondary = 0xA9AFB8;
	inline constexpr std::uint32_t TextDisabled = 0x8B919B;
	inline constexpr std::uint32_t TextInverse = 0x0E1013;

	// Section 20.2.1's accent: one hue, used to mark state and nothing else. The two washes
	// are the accent at a percentage, so a selected row never becomes a louder thing than
	// the text on it.
	inline constexpr std::uint32_t Accent = 0xE8A33D;
	inline constexpr std::uint32_t AccentHover = 0xF0B55E;
	inline constexpr float AccentWashAlpha = 0.28f;
	inline constexpr float AccentWashHoverAlpha = 0.38f;

	// Section 20.2.1's status colours. A status colour is never the only signal: it is
	// always paired with an icon or a word, so a colour-blind reader loses nothing.
	inline constexpr std::uint32_t StatusInfo = 0x4A90D9;
	inline constexpr std::uint32_t StatusSuccess = 0x4CAF50;
	inline constexpr std::uint32_t StatusWarning = 0xE6B23C;
	inline constexpr std::uint32_t StatusError = 0xE5484D;
	inline constexpr std::uint32_t StatusPlaying = 0xE8833D;
	inline constexpr std::uint32_t Prefab = 0x5DA9E9;

	// Section 20.2.1's asset-type tints (10-Editor.md section 10.3.5): one colour per type,
	// so a Content Browser icon reads at a glance. The types that render a picture of the
	// asset keep their picture; these are what the rest, and the frames before a thumbnail
	// exists, fall back to.
	inline constexpr std::uint32_t TypeScene = 0x598CC7;
	inline constexpr std::uint32_t TypePrefab = 0x966EC7;
	inline constexpr std::uint32_t TypeMesh = 0xC7964F;
	inline constexpr std::uint32_t TypeMaterial = 0x4FB596;
	inline constexpr std::uint32_t TypeTexture = 0x78A159;
	inline constexpr std::uint32_t TypeEnvironmentMap = 0xC7BF59;
	inline constexpr std::uint32_t TypeAudioClip = 0xC76E78;
	inline constexpr std::uint32_t TypeFont = 0x9696AB;
	inline constexpr std::uint32_t TypeScript = 0x6E82C7;
	inline constexpr std::uint32_t TypeOther = 0x787878;

	// Section 20.2.1's axis colours (10-Editor.md section 10.3.4).
	inline constexpr std::uint32_t AxisX = 0xD64545;
	inline constexpr std::uint32_t AxisY = 0x4CAF50;
	inline constexpr std::uint32_t AxisZ = 0x4A90D9;
	inline constexpr std::uint32_t AxisW = 0x8B919B;

	// Section 20.2.3: a 4 px grid. Every gap and fixed size is a multiple of four;
	// borders and the focus ring are the two exceptions the section names.
	inline constexpr float Space1 = 4.0f;
	inline constexpr float Space2 = 8.0f;
	inline constexpr float Space3 = 12.0f;
	inline constexpr float Space4 = 16.0f;
	inline constexpr float Space6 = 24.0f;

	inline constexpr float IconSize = 16.0f;
	inline constexpr float IconSizeLarge = 20.0f;
	inline constexpr float BorderWidth = 1.0f;
	inline constexpr float FocusRingWidth = 2.0f;

	// Section 20.2.4's radii: windows and popups, and controls.
	inline constexpr float WindowRounding = 6.0f;
	inline constexpr float ControlRounding = 4.0f;

	// Section 20.2.5's durations, in milliseconds. `EditorSettings.ReduceMotion` makes
	// every one of them zero, so anything that animates reads this through one place.
	inline constexpr float MotionFastMs = 100.0f;
	inline constexpr float MotionNormalMs = 200.0f;
	inline constexpr float MotionSlowMs = 300.0f;

	// The sizes that scale with the font, so a larger `FontSize` never clips a row.
	// `base` is `EditorSettings.FontSize`.
	[[nodiscard]] inline float RowSize(float base)
	{
		return base + 9.0f;
	}
	[[nodiscard]] inline float ToolbarSize(float base)
	{
		return base + 17.0f;
	}
	[[nodiscard]] inline float StatusBarSize(float base)
	{
		return base + 11.0f;
	}
	// Section 20.2.2's type scale, relative to the base size.
	[[nodiscard]] inline float TypeSmall(float base)
	{
		return base - 2.0f;
	}
	[[nodiscard]] inline float TypeTitle(float base)
	{
		return base + 5.0f;
	}
	[[nodiscard]] inline float TypeMono(float base)
	{
		return base - 1.0f;
	}

	// A token as the float4 ImGui takes. `hex` is one of the values above; `alpha` is
	// 1.0 unless the token is a wash.
	[[nodiscard]] inline ImVec4 Colour(std::uint32_t hex, float alpha = 1.0f) noexcept
	{
		return ImVec4{ static_cast<float>((hex >> 16) & 0xFFu) / 255.0f, static_cast<float>((hex >> 8) & 0xFFu) / 255.0f,
			static_cast<float>(hex & 0xFFu) / 255.0f, alpha };
	}

	// The same, as the packed u32 a draw list takes.
	[[nodiscard]] inline ImU32 ColourU32(std::uint32_t hex, float alpha = 1.0f) noexcept
	{
		return ImGui::ColorConvertFloat4ToU32(Colour(hex, alpha));
	}

	// Section 20.2.1's two washes, which are the accent rather than colours of their own.
	[[nodiscard]] inline ImVec4 AccentWash() noexcept
	{
		return Colour(Accent, AccentWashAlpha);
	}
	[[nodiscard]] inline ImVec4 AccentWashHover() noexcept
	{
		return Colour(Accent, AccentWashHoverAlpha);
	}

	// Section 20.2.1's contrast rule, as a number a test can check: the WCAG ratio of two
	// colours, from their relative luminances. 4.5:1 is ordinary text on a surface, 3:1 is
	// the disabled reading, and a new text colour has to be measured rather than eyeballed.
	[[nodiscard]] inline float RelativeLuminance(std::uint32_t hex) noexcept
	{
		const auto channel = [](float byte) noexcept
		{
			const float normalised = byte / 255.0f;
			// sRGB's transfer function: the linear segment near black, the curve above it.
			return normalised <= 0.04045f ? normalised / 12.92f : std::pow((normalised + 0.055f) / 1.055f, 2.4f);
		};
		const float red = channel(static_cast<float>((hex >> 16) & 0xFFu));
		const float green = channel(static_cast<float>((hex >> 8) & 0xFFu));
		const float blue = channel(static_cast<float>(hex & 0xFFu));
		return 0.2126f * red + 0.7152f * green + 0.0722f * blue;
	}

	[[nodiscard]] inline float ContrastRatio(std::uint32_t foreground, std::uint32_t background) noexcept
	{
		const float lighter = std::max(RelativeLuminance(foreground), RelativeLuminance(background));
		const float darker = std::min(RelativeLuminance(foreground), RelativeLuminance(background));
		return (lighter + 0.05f) / (darker + 0.05f);
	}
} // namespace Basalt::Editor::Ui
