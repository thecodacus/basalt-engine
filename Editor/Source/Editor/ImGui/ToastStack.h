#pragma once

#include "EditorIcons.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	/// The rectangle of one button in a toast. Dear ImGui keeps its own ImRect out of the
	/// public header, and a toast needs two of them and nothing else.
	struct ToastRect
	{
		ImVec2 Min;
		ImVec2 Max;

		[[nodiscard]] bool Empty() const { return Min.x >= Max.x || Min.y >= Max.y; }
		[[nodiscard]] bool Contains(const ImVec2& point) const
		{
			return point.x >= Min.x && point.x < Max.x && point.y >= Min.y && point.y < Max.y;
		}
	};
	// 20-EditorUX.md section 20.7.1's toast: a short message in the bottom-right corner,
	// above the status bar, that says what just happened without taking the editor away
	// from whoever was using it.
	enum class ToastKind : uint8_t
	{
		Info,
		Success,
		Warning,
		Error,
	};

	// How long a kind stays up: info and success four seconds, warning eight, and an
	// error until it is closed. Zero is the "never" of the last one.
	[[nodiscard]] float ToastLifetime(ToastKind kind) noexcept;
	[[nodiscard]] UiIcon ToastIcon(ToastKind kind) noexcept;
	[[nodiscard]] uint32_t ToastColour(ToastKind kind) noexcept;
	[[nodiscard]] std::string_view ToastKindName(ToastKind kind) noexcept;

	struct Toast
	{
		/// The dedupe key of section 20.7.1's "the same toast is not stacked twice".
		/// Two toasts with the same key are one toast: the second refreshes the first and
		/// shows how many times it has happened. An empty key never dedupes.
		std::string Id;
		ToastKind Kind = ToastKind::Info;
		/// One line, in the body font.
		std::string Title;
		/// Optional second line, in the small font and the secondary colour: the reason.
		std::string Detail;
		/// The label of the one button the toast may have -- "Undo", "Show", "Open log".
		/// Empty draws no button.
		std::string Action;
		/// What that button does. Run on the main thread, then the toast closes.
		std::function<void()> OnAction;
	};

	class ToastStack
	{
	public:
		/// Section 20.7.1: at most four at once, and the oldest goes first.
		static constexpr int MaxVisible = 4;
		/// The width the section fixes.
		static constexpr float Width = 320.0F;

		void Show(Toast toast);
		void Clear() { m_Toasts.clear(); }

		// Ages every toast that was not under the pointer when it was last drawn, and
		// drops the ones whose kind has run out. An error has no expiry.
		void Update(float deltaTime);

		// Draws the stack in the bottom-right corner, `bottomInset` pixels above the
		// bottom of the window -- the status bar's height, so the stack never covers it.
		// `icons` draws the status glyph of each toast and may be null, which draws the
		// toast without one rather than not drawing it at all.
		void Draw(float bottomInset, const EditorIcons* icons = nullptr);

		[[nodiscard]] size_t Count() const { return m_Toasts.size(); }

		/// What is up, oldest first. Tests read the stack rather than guess from the
		/// pixels; the pixels are checked by the same test where the geometry matters.
		struct Entry
		{
			std::string_view Id;
			ToastKind Kind = ToastKind::Info;
			std::string_view Title;
			int Count = 1;
			float Age = 0.0F;
			bool Hovered = false;
			/// Where it was drawn, in screen coordinates, from the last frame. A test uses
			/// this to put a pointer on a toast; the geometry itself is asserted against
			/// the section's own numbers, not against this.
			ImVec2 Position;
			ImVec2 Size;
			/// Where the cross and the action landed. The action's rect is empty on a toast
			/// that has no action, which is how a test tells the two apart.
			ToastRect CloseRect;
			ToastRect ActionRect;
		};
		[[nodiscard]] std::vector<Entry> Entries() const;

	private:
		struct Live
		{
			/// What the toast says. Not called Toast: a member with the same name as
			/// its own type changes the meaning of that name inside the class, which GCC
			/// treats as an error under -Werror.
			Toast Message;
			float Age = 0.0F;
			int Count = 1;
			bool Hovered = false;
			ImVec2 Position;
			ImVec2 Size;
			ToastRect CloseRect;
			ToastRect ActionRect;
		};

		void Remove(size_t index) { m_Toasts.erase(m_Toasts.begin() + static_cast<ptrdiff_t>(index)); }

		std::vector<Live> m_Toasts;
	};
} // namespace Basalt::Editor
