// Input enumeration name conversions, docs/design/03-CoreSystems.md
// section 3.6.2. The names used in JSON, Lua and RPC are the enumerator
// names; the conversions are case-sensitive exact matches.

#include "Basalt/Core/KeyCodes.h"

#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt
{
	namespace
	{
		// One name/value pair per enumerator; linear search keeps the
		// tables the single source of truth.
		template<typename Enum>
		struct NameEntry
		{
			const char* Name;
			Enum Value;
		};

		template<typename Enum>
		std::string_view EnumToString(const NameEntry<Enum>* entries, size_t count, Enum value)
		{
			for (size_t index = 0; index < count; ++index)
				if (entries[index].Value == value) return entries[index].Name;
			return "Unknown";
		}

		template<typename Enum>
		std::optional<Enum> EnumFromString(const NameEntry<Enum>* entries, size_t count, std::string_view name)
		{
			for (size_t index = 0; index < count; ++index)
				if (name == entries[index].Name) return entries[index].Value;
			return std::nullopt;
		}

		constexpr NameEntry<KeyCode> KeyCodeNames[] = {
			{ "Space",        KeyCode::Space        },
			{ "Apostrophe",   KeyCode::Apostrophe   },
			{ "Comma",        KeyCode::Comma        },
			{ "Minus",        KeyCode::Minus        },
			{ "Period",       KeyCode::Period       },
			{ "Slash",        KeyCode::Slash        },
			{ "Semicolon",    KeyCode::Semicolon    },
			{ "Equal",        KeyCode::Equal        },
			{ "D0",           KeyCode::D0           },
			{ "D1",           KeyCode::D1           },
			{ "D2",           KeyCode::D2           },
			{ "D3",           KeyCode::D3           },
			{ "D4",           KeyCode::D4           },
			{ "D5",           KeyCode::D5           },
			{ "D6",           KeyCode::D6           },
			{ "D7",           KeyCode::D7           },
			{ "D8",           KeyCode::D8           },
			{ "D9",           KeyCode::D9           },
			{ "A",            KeyCode::A            },
			{ "B",            KeyCode::B            },
			{ "C",            KeyCode::C            },
			{ "D",            KeyCode::D            },
			{ "E",            KeyCode::E            },
			{ "F",            KeyCode::F            },
			{ "G",            KeyCode::G            },
			{ "H",            KeyCode::H            },
			{ "I",            KeyCode::I            },
			{ "J",            KeyCode::J            },
			{ "K",            KeyCode::K            },
			{ "L",            KeyCode::L            },
			{ "M",            KeyCode::M            },
			{ "N",            KeyCode::N            },
			{ "O",            KeyCode::O            },
			{ "P",            KeyCode::P            },
			{ "Q",            KeyCode::Q            },
			{ "R",            KeyCode::R            },
			{ "S",            KeyCode::S            },
			{ "T",            KeyCode::T            },
			{ "U",            KeyCode::U            },
			{ "V",            KeyCode::V            },
			{ "W",            KeyCode::W            },
			{ "X",            KeyCode::X            },
			{ "Y",            KeyCode::Y            },
			{ "Z",            KeyCode::Z            },
			{ "LeftBracket",  KeyCode::LeftBracket  },
			{ "Backslash",    KeyCode::Backslash    },
			{ "RightBracket", KeyCode::RightBracket },
			{ "GraveAccent",  KeyCode::GraveAccent  },
			{ "World1",       KeyCode::World1       },
			{ "World2",       KeyCode::World2       },
			{ "Escape",       KeyCode::Escape       },
			{ "Enter",        KeyCode::Enter        },
			{ "Tab",          KeyCode::Tab          },
			{ "Backspace",    KeyCode::Backspace    },
			{ "Insert",       KeyCode::Insert       },
			{ "Delete",       KeyCode::Delete       },
			{ "Right",        KeyCode::Right        },
			{ "Left",         KeyCode::Left         },
			{ "Down",         KeyCode::Down         },
			{ "Up",           KeyCode::Up           },
			{ "PageUp",       KeyCode::PageUp       },
			{ "PageDown",     KeyCode::PageDown     },
			{ "Home",         KeyCode::Home         },
			{ "End",          KeyCode::End          },
			{ "CapsLock",     KeyCode::CapsLock     },
			{ "ScrollLock",   KeyCode::ScrollLock   },
			{ "NumLock",      KeyCode::NumLock      },
			{ "PrintScreen",  KeyCode::PrintScreen  },
			{ "Pause",        KeyCode::Pause        },
			{ "F1",           KeyCode::F1           },
			{ "F2",           KeyCode::F2           },
			{ "F3",           KeyCode::F3           },
			{ "F4",           KeyCode::F4           },
			{ "F5",           KeyCode::F5           },
			{ "F6",           KeyCode::F6           },
			{ "F7",           KeyCode::F7           },
			{ "F8",           KeyCode::F8           },
			{ "F9",           KeyCode::F9           },
			{ "F10",          KeyCode::F10          },
			{ "F11",          KeyCode::F11          },
			{ "F12",          KeyCode::F12          },
			{ "F13",          KeyCode::F13          },
			{ "F14",          KeyCode::F14          },
			{ "F15",          KeyCode::F15          },
			{ "F16",          KeyCode::F16          },
			{ "F17",          KeyCode::F17          },
			{ "F18",          KeyCode::F18          },
			{ "F19",          KeyCode::F19          },
			{ "F20",          KeyCode::F20          },
			{ "F21",          KeyCode::F21          },
			{ "F22",          KeyCode::F22          },
			{ "F23",          KeyCode::F23          },
			{ "F24",          KeyCode::F24          },
			{ "F25",          KeyCode::F25          },
			{ "KP0",          KeyCode::KP0          },
			{ "KP1",          KeyCode::KP1          },
			{ "KP2",          KeyCode::KP2          },
			{ "KP3",          KeyCode::KP3          },
			{ "KP4",          KeyCode::KP4          },
			{ "KP5",          KeyCode::KP5          },
			{ "KP6",          KeyCode::KP6          },
			{ "KP7",          KeyCode::KP7          },
			{ "KP8",          KeyCode::KP8          },
			{ "KP9",          KeyCode::KP9          },
			{ "KPDecimal",    KeyCode::KPDecimal    },
			{ "KPDivide",     KeyCode::KPDivide     },
			{ "KPMultiply",   KeyCode::KPMultiply   },
			{ "KPSubtract",   KeyCode::KPSubtract   },
			{ "KPAdd",        KeyCode::KPAdd        },
			{ "KPEnter",      KeyCode::KPEnter      },
			{ "KPEqual",      KeyCode::KPEqual      },
			{ "LeftShift",    KeyCode::LeftShift    },
			{ "LeftControl",  KeyCode::LeftControl  },
			{ "LeftAlt",      KeyCode::LeftAlt      },
			{ "LeftSuper",    KeyCode::LeftSuper    },
			{ "RightShift",   KeyCode::RightShift   },
			{ "RightControl", KeyCode::RightControl },
			{ "RightAlt",     KeyCode::RightAlt     },
			{ "RightSuper",   KeyCode::RightSuper   },
			{ "Menu",         KeyCode::Menu         },
		};

		constexpr NameEntry<MouseButton> MouseButtonNames[] = {
			{ "Left",    MouseButton::Left    },
			{ "Right",   MouseButton::Right   },
			{ "Middle",  MouseButton::Middle  },
			{ "Button4", MouseButton::Button4 },
			{ "Button5", MouseButton::Button5 },
			{ "Button6", MouseButton::Button6 },
			{ "Button7", MouseButton::Button7 },
			{ "Button8", MouseButton::Button8 },
		};

		constexpr NameEntry<GamepadButton> GamepadButtonNames[] = {
			{ "A",           GamepadButton::A           },
			{ "B",           GamepadButton::B           },
			{ "X",           GamepadButton::X           },
			{ "Y",           GamepadButton::Y           },
			{ "LeftBumper",  GamepadButton::LeftBumper  },
			{ "RightBumper", GamepadButton::RightBumper },
			{ "Back",        GamepadButton::Back        },
			{ "Start",       GamepadButton::Start       },
			{ "Guide",       GamepadButton::Guide       },
			{ "LeftThumb",   GamepadButton::LeftThumb   },
			{ "RightThumb",  GamepadButton::RightThumb  },
			{ "DpadUp",      GamepadButton::DpadUp      },
			{ "DpadRight",   GamepadButton::DpadRight   },
			{ "DpadDown",    GamepadButton::DpadDown    },
			{ "DpadLeft",    GamepadButton::DpadLeft    },
		};

		constexpr NameEntry<GamepadAxis> GamepadAxisNames[] = {
			{ "LeftX",        GamepadAxis::LeftX        },
			{ "LeftY",        GamepadAxis::LeftY        },
			{ "RightX",       GamepadAxis::RightX       },
			{ "RightY",       GamepadAxis::RightY       },
			{ "LeftTrigger",  GamepadAxis::LeftTrigger  },
			{ "RightTrigger", GamepadAxis::RightTrigger },
		};

		constexpr size_t KeyCodeNameCount = sizeof(KeyCodeNames) / sizeof(KeyCodeNames[0]);
		constexpr size_t MouseButtonNameCount = sizeof(MouseButtonNames) / sizeof(MouseButtonNames[0]);
		constexpr size_t GamepadButtonNameCount = sizeof(GamepadButtonNames) / sizeof(GamepadButtonNames[0]);
		constexpr size_t GamepadAxisNameCount = sizeof(GamepadAxisNames) / sizeof(GamepadAxisNames[0]);
	}

	template<typename Enum>
	std::span<const std::string_view> AllNames(const NameEntry<Enum>* entries, size_t count)
	{
		// The tables above are the source of truth for the names, so a list built from
		// them cannot drift from the conversions: a combo or a documentation page that
		// offers a name has a key or a button behind it by construction.
		static std::vector<std::string_view> cached;
		if (cached.size() != count)
		{
			cached.clear();
			cached.reserve(count);
			for (size_t index = 0; index < count; ++index)
				cached.push_back(entries[index].Name);
		}
		return std::span<const std::string_view>(cached.data(), cached.size());
	}

	std::span<const std::string_view> AllKeyCodeNames()
	{
		return AllNames(KeyCodeNames, KeyCodeNameCount);
	}

	std::span<const std::string_view> AllMouseButtonNames()
	{
		return AllNames(MouseButtonNames, MouseButtonNameCount);
	}

	std::span<const std::string_view> AllGamepadButtonNames()
	{
		return AllNames(GamepadButtonNames, GamepadButtonNameCount);
	}

	std::span<const std::string_view> AllGamepadAxisNames()
	{
		return AllNames(GamepadAxisNames, GamepadAxisNameCount);
	}

	std::string_view KeyCodeToString(KeyCode key)
	{
		return EnumToString(KeyCodeNames, KeyCodeNameCount, key);
	}

	std::optional<KeyCode> KeyCodeFromString(std::string_view name)
	{
		return EnumFromString(KeyCodeNames, KeyCodeNameCount, name);
	}

	std::string_view MouseButtonToString(MouseButton button)
	{
		return EnumToString(MouseButtonNames, MouseButtonNameCount, button);
	}

	std::optional<MouseButton> MouseButtonFromString(std::string_view name)
	{
		return EnumFromString(MouseButtonNames, MouseButtonNameCount, name);
	}

	std::string_view GamepadButtonToString(GamepadButton button)
	{
		return EnumToString(GamepadButtonNames, GamepadButtonNameCount, button);
	}

	std::optional<GamepadButton> GamepadButtonFromString(std::string_view name)
	{
		return EnumFromString(GamepadButtonNames, GamepadButtonNameCount, name);
	}

	std::string_view GamepadAxisToString(GamepadAxis axis)
	{
		return EnumToString(GamepadAxisNames, GamepadAxisNameCount, axis);
	}

	std::optional<GamepadAxis> GamepadAxisFromString(std::string_view name)
	{
		return EnumFromString(GamepadAxisNames, GamepadAxisNameCount, name);
	}
}
