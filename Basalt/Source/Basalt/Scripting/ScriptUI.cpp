// The `UI` module, docs/design/09-Scripting.md section 9.6.16.

#include "ScriptUI.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Renderer/OverlayRenderer.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/TextLayout.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptAssets.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		const ScriptApiRegistry* g_Registry = nullptr;
		ScriptEngine* g_Engine = nullptr;

		struct FunctionInfo
		{
			std::string_view Name;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// The engine's default font, which is what `UI.DrawText` and
		// `UI.MeasureText` fall back to (BuiltinAssets.h's FontDefault).
		const AssetHandle DefaultFont = AssetHandle(BuiltinAssets::FontDefault);

		// Section 9.6.16's defaults.
		constexpr float DefaultSize = 32.0F;
		constexpr float MinSize = 4.0F;
		constexpr float MaxSize = 512.0F;
		const glm::vec4 DefaultColour = glm::vec4(1.0F, 1.0F, 1.0F, 1.0F);

		// Raises "UI.<method>: <reason>". ScriptRaise is [[noreturn]], so a function
		// that raises must not return a value the caller can use.
		[[noreturn]] void Raise(lua_State* state, std::string_view method, const std::string& reason)
		{
			ScriptRaise(state, "UI.%.*s: %s", static_cast<int>(method.size()), method.data(), reason.c_str());
		}

		std::string TypeName(lua_State* state, int index)
		{
			return ScriptTypeName(state, index);
		}

		// The asset manager of the scene being driven, or nullptr before
		// `OnSceneStart` and after `OnSceneStop`.
		AssetManagerBase* AssetManagerOf()
		{
			if (g_Engine == nullptr) return nullptr;
			Scene* const scene = g_Engine->GetActiveScene();
			return scene != nullptr ? scene->GetRuntimeContext().Assets : nullptr;
		}

		float ReadNumber(lua_State* state, int index, std::string_view method, std::string_view name)
		{
			if (!lua_isnumber(state, index)) Raise(state, method, std::string(name) + " must be a number, got " + TypeName(state, index));
			return static_cast<float>(lua_tonumber(state, index));
		}

		// Section 9.6.16's `size`: a logical-pixel height in [4, 512].
		float ReadSize(lua_State* state, int index, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return DefaultSize;
			const float size = ReadNumber(state, index, method, "size");
			if (size < MinSize || size > MaxSize) Raise(state, method, "size must be between 4 and 512, got " + std::to_string(size));
			return size;
		}

		glm::vec4 ReadColour(lua_State* state, int index, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return DefaultColour;
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || (name != "Color" && name != "Vec4") || components.size() != 4)
				Raise(state, method, "expects a Color, got " + TypeName(state, index));
			return glm::vec4{ components[0], components[1], components[2], components[3] };
		}

		// Section 9.6.16's `align`: the three names of 06-Renderer.md's TextAlignment.
		TextAlignment ReadAlignment(lua_State* state, int index, std::string_view method)
		{
			if (lua_isnoneornil(state, index)) return TextAlignment::Left;
			if (lua_type(state, index) != LUA_TSTRING) Raise(state, method, "align must be a string, got " + TypeName(state, index));
			const std::string_view align = lua_tostring(state, index);
			if (align == "Left") return TextAlignment::Left;
			if (align == "Center") return TextAlignment::Center;
			if (align == "Right") return TextAlignment::Right;
			Raise(state, method, "align must be \"Left\", \"Center\" or \"Right\", got \"" + std::string(align) + "\"");
		}

		// A string argument, which is what `lua_isstring` would also answer yes to for
		// a number -- the same distinction `Assets.Get` draws.
		std::string_view ReadString(lua_State* state, int index, std::string_view method, std::string_view name)
		{
			if (lua_type(state, index) != LUA_TSTRING)
				Raise(state, method, std::string(name) + " must be a string, got " + TypeName(state, index));
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			return std::string_view(text, length);
		}

		// The handle behind an asset-valued argument: an `Asset` value or a path to
		// one. `fallback` is what an absent argument means -- the engine's default font
		// for `font`, and nothing at all for `texture`, which is required.
		[[nodiscard]] AssetHandle HandleOf(
			lua_State* state, int index, std::string_view method, std::string_view name, const AssetHandle* fallback)
		{
			if (lua_isnoneornil(state, index))
			{
				if (fallback == nullptr) Raise(state, method, std::string(name) + " is required");
				return *fallback;
			}

			AssetHandle handle{};
			if (ReadScriptAsset(state, index, handle))
			{
				// An `Asset` value already names an asset; the manager answers for it.
			}
			else if (lua_type(state, index) == LUA_TSTRING)
			{
				handle = AssetManagerOf()->FindAssetByPath(ReadString(state, index, method, name));
			}
			else
			{
				Raise(state, method, std::string(name) + " must be an Asset or a path, got " + TypeName(state, index));
			}

			if (!handle.IsValid()) Raise(state, method, "there is no asset at the " + std::string(name) + " that was given");
			return handle;
		}

		// Section 9.6.16's `font`: the engine's DefaultFont when the argument is
		// absent, an `Asset` or a path when it is there. A Font asset has already had
		// its atlas uploaded by the asset serializer (04-AssetSystem.md section
		// 4.4.9), so a draw can sample it at once.
		[[nodiscard]] const Font* ReadFont(lua_State* state, int index, std::string_view method)
		{
			if (AssetManagerOf() == nullptr) Raise(state, method, "there is no scene to look the font up in");
			const AssetHandle handle = HandleOf(state, index, method, "font", &DefaultFont);
			// Section 4.3: a handle the registry knows but cannot load serves the type's
			// error asset with one Warn, which is not a font to draw with.
			const Ref<Font> font = AssetManagerOf()->GetAsset<Font>(handle);
			if (!font || font->GetAssetType() != AssetType::Font)
				Raise(state, method, "the asset at " + handle.ToString() + " is not a Font");
			return font.get();
		}

		// Section 9.6.16's `texture`: a Texture2D `Asset` or a path to one. Unlike the
		// font this one is required -- an image with nothing to draw is a mistake worth
		// saying out loud.
		[[nodiscard]] const Texture2D* ReadTexture(lua_State* state, int index, std::string_view method)
		{
			if (AssetManagerOf() == nullptr) Raise(state, method, "there is no scene to look the texture up in");
			const AssetHandle handle = HandleOf(state, index, method, "texture", nullptr);
			const Ref<Texture2D> texture = AssetManagerOf()->GetAsset<Texture2D>(handle);
			if (!texture || texture->GetAssetType() != AssetType::Texture2D)
				Raise(state, method, "the asset at " + handle.ToString() + " is not a Texture2D");
			return texture.get();
		}

		int DrawText(lua_State* state)
		{
			const std::string_view text = ReadString(state, 1, "DrawText", "text");
			const std::string_view method = "DrawText";
			const float x = ReadNumber(state, 2, method, "x");
			const float y = ReadNumber(state, 3, method, "y");
			const float size = ReadSize(state, 4, method);
			const glm::vec4 colour = ReadColour(state, 5, method);
			const Font* const font = ReadFont(state, 6, method);
			const TextAlignment align = ReadAlignment(state, 7, method);

			if (OverlayRenderer* const overlay = Renderer::GetOverlayRenderer())
			{
				overlay->DrawText(text, glm::vec2{ x, y }, size, colour, *font, static_cast<OverlayAlign>(align));
			}
			return 0;
		}

		int MeasureText(lua_State* state)
		{
			const std::string_view text = ReadString(state, 1, "MeasureText", "text");
			const float size = ReadSize(state, 2, "MeasureText");
			const Font* const font = ReadFont(state, 3, "MeasureText");

			// Section 6.13.2 step 7. A question about the layout, so it is answered
			// whether or not a frame is being drawn.
			const glm::vec2 measured = TextLayout::Measure(text, size, *font);
			lua_pushnumber(state, measured.x);
			lua_pushnumber(state, measured.y);
			return 2;
		}

		int DrawRect(lua_State* state)
		{
			const float x = ReadNumber(state, 1, "DrawRect", "x");
			const float y = ReadNumber(state, 2, "DrawRect", "y");
			const float width = ReadNumber(state, 3, "DrawRect", "width");
			const float height = ReadNumber(state, 4, "DrawRect", "height");
			const glm::vec4 colour = ReadColour(state, 5, "DrawRect");
			if (width < 0.0F || height < 0.0F) Raise(state, "DrawRect", "width and height must not be negative");

			if (OverlayRenderer* const overlay = Renderer::GetOverlayRenderer())
			{
				overlay->DrawRect(glm::vec2{ x, y }, glm::vec2{ width, height }, colour);
			}
			return 0;
		}

		int DrawImage(lua_State* state)
		{
			const Texture2D* const texture = ReadTexture(state, 1, "DrawImage");
			const float x = ReadNumber(state, 2, "DrawImage", "x");
			const float y = ReadNumber(state, 3, "DrawImage", "y");
			const float width = ReadNumber(state, 4, "DrawImage", "width");
			const float height = ReadNumber(state, 5, "DrawImage", "height");
			const glm::vec4 tint = ReadColour(state, 6, "DrawImage");
			if (width < 0.0F || height < 0.0F) Raise(state, "DrawImage", "width and height must not be negative");

			if (OverlayRenderer* const overlay = Renderer::GetOverlayRenderer())
			{
				overlay->DrawImage(*texture, glm::vec2{ x, y }, glm::vec2{ width, height }, tint);
			}
			return 0;
		}

		int GetScreenSize(lua_State* state)
		{
			// The logical size the overlay was told about this frame: the framebuffer
			// divided by the content scale, which is what every other number in the
			// module is measured in. With no overlay there is no game view, so the
			// answer is nothing at all.
			const OverlayRenderer* const overlay = Renderer::GetOverlayRenderer();
			const glm::vec2 size = overlay != nullptr ? overlay->GetLogicalSize() : glm::vec2{ 0.0F, 0.0F };
			lua_pushnumber(state, size.x);
			lua_pushnumber(state, size.y);
			return 2;
		}

		// Section 9.6.16's table, in its order.
		const std::array<FunctionInfo, 5> Functions = {
			FunctionInfo{ "DrawText",      &DrawText,
						 "DrawText(text: string, x: number, y: number, size?: number, color?: Color, font?: Asset, align?: string)",      "Draws `text` with its top-left at (`x`, `y`) in logical pixels. `size` is the logical-pixel height in [4, 512] and defaults to 32, `color` to white, `font` to the engine's default font and `align` to \"Left\"; \"Center\" and \"Right\" move the block so that `x` is its centre or its right edge. `\\n` starts a new line.",
						 "UI.DrawText(\"Score: 0\", 16, 16, 24, Color.White)"           },
			FunctionInfo{ "MeasureText",   &MeasureText,   "MeasureText(text: string, size?: number, font?: Asset)",
						 "The size `text` would be drawn at, in logical pixels: the width of its widest line and `line count * line height`. Answered whether or not a frame is being drawn.",
						 "local width, height = UI.MeasureText(\"Score: 0\", 24)"       },
			FunctionInfo{ "DrawRect",      &DrawRect,      "DrawRect(x: number, y: number, width: number, height: number, color: Color)",
						 "Draws a filled rectangle whose top-left corner is (`x`, `y`) in logical pixels. `width` and `height` must not be negative.",
						 "UI.DrawRect(0, 0, 200, 40, Color(0, 0, 0, 0.5))"              },
			FunctionInfo{ "DrawImage",     &DrawImage,
						 "DrawImage(texture: Asset, x: number, y: number, width: number, height: number, tint?: Color)",				  "Draws the whole of a Texture2D into the rectangle at (`x`, `y`) with the given size, in logical pixels. `tint` defaults to white.",
						 "UI.DrawImage(Assets.Get(\"Textures/Hud.png\"), 8, 8, 64, 64)" },
			FunctionInfo{ "GetScreenSize", &GetScreenSize, "GetScreenSize()",
						 "The size of the game view in logical pixels: the framebuffer divided by the window content scale. Nothing when no view is on screen.",
						 "local width, height = UI.GetScreenSize()"                     },
		};
	} // namespace

	void DescribeScriptUI(ScriptApiRegistry& registry)
	{
		for (const FunctionInfo& info : Functions)
		{
			registry.Register({ .ID = 0,
				.Module = "UI",
				.Name = std::string(info.Name),
				.Kind = ScriptApiKind::Function,
				.Signature = std::string(info.Signature),
				.Description = std::string(info.Description),
				.Example = std::string(info.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptUI(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine)
	{
		g_Registry = registry;
		g_Engine = engine;

		lua_createtable(state, 0, static_cast<int>(Functions.size()));
		// The table's absolute index: installing a function pushes it first, which
		// moves the table down one.
		const int table = lua_absindex(state, -1);

		if (registry == nullptr)
		{
			// The scratch state that parses a schema counts nothing (section 9.5.1).
			for (const FunctionInfo& info : Functions)
			{
				lua_pushcfunction(state, info.Function);
				lua_setfield(state, table, std::string(info.Name).c_str());
			}
			lua_setglobal(state, "UI");
			return;
		}

		// The macro pushes the function, sets it on the table and counts the call, so
		// the module needs none of that itself.
		for (const FunctionInfo& info : Functions)
		{
			BS_SCRIPT_FUNCTION(*g_Registry, table, "UI", info.Name, info.Function);
		}
		lua_setglobal(state, "UI");
	}
} // namespace Basalt::Scripting
