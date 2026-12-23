#include "Basalt/Project/InputActions.h"

#include "Basalt/Core/KeyCodes.h"

#include <cmath>
#include <optional>
#include <string>
#include <utility>

namespace Basalt
{
	namespace
	{
		// ^[A-Za-z][A-Za-z0-9_]{0,63}$ (03-CoreSystems.md section 3.6.3).
		bool IsValidActionName(std::string_view name)
		{
			if (name.empty() || name.size() > 64) return false;
			if (!((name.front() >= 'A' && name.front() <= 'Z') || (name.front() >= 'a' && name.front() <= 'z'))) return false;
			for (const char c : name.substr(1))
			{
				const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
				if (!ok) return false;
			}
			return true;
		}

		// The keys a binding of `type` may carry, beyond "Type" itself: section
		// 3.6.4 allows exactly one of the value key and no other, so a stray key is
		// a mistake in the file rather than something to ignore.
		std::string_view BindingValueKey(std::string_view type)
		{
			if (type == "Key") return "Key";
			if (type == "MouseButton" || type == "GamepadButton") return "Button";
			if (type == "GamepadAxis") return "Axis";
			return {};
		}
	} // namespace

	Result<std::vector<InputAction>> ParseInputActions(const Json::Document& inputSection, std::string_view pathPrefix)
	{
		std::vector<InputAction> actions;
		if (!inputSection.is_object()) return MakeError(ErrorCode::ValidationFailed, "{} is not an object", pathPrefix);

		const auto list = inputSection.find("Actions");
		if (list == inputSection.end()) return actions;
		if (!list->is_array()) return MakeError(ErrorCode::ValidationFailed, "{}.Actions is not an array", pathPrefix);

		std::size_t index = 0;
		for (const Json::Document& actionObject : *list)
		{
			const std::string path = std::string{ pathPrefix } + ".Actions[" + std::to_string(index) + "]";
			++index;
			if (!actionObject.is_object()) return MakeError(ErrorCode::ValidationFailed, "{} is not an object", path);

			const auto name = actionObject.find("Name");
			if (name == actionObject.end() || !name->is_string())
				return MakeError(ErrorCode::ValidationFailed, "{} has no string Name", path);
			const std::string actionName = name->get<std::string>();
			if (!IsValidActionName(actionName))
				return MakeError(ErrorCode::ValidationFailed, "{}.Name '{}' is not a valid action name", path, actionName);
			for (const InputAction& existing : actions)
			{
				if (existing.Name == actionName)
					return MakeError(ErrorCode::ValidationFailed, "{}.Name '{}' is declared twice", path, actionName);
			}

			const auto bindings = actionObject.find("Bindings");
			if (bindings == actionObject.end() || !bindings->is_array())
				return MakeError(ErrorCode::ValidationFailed, "{}.Bindings is not an array", path);
			if (bindings->size() > 16)
				return MakeError(ErrorCode::ValidationFailed, "{} has {} bindings; at most 16 are allowed", path, bindings->size());

			InputAction action;
			action.Name = actionName;

			std::size_t bindingIndex = 0;
			for (const Json::Document& bindingObject : *bindings)
			{
				const std::string bindingPath = path + ".Bindings[" + std::to_string(bindingIndex) + "]";
				++bindingIndex;
				if (!bindingObject.is_object()) return MakeError(ErrorCode::ValidationFailed, "{} is not an object", bindingPath);

				const auto type = bindingObject.find("Type");
				if (type == bindingObject.end() || !type->is_string())
					return MakeError(ErrorCode::ValidationFailed, "{} has no string Type", bindingPath);
				const std::string kind = type->get<std::string>();
				const std::string_view valueKey = BindingValueKey(kind);
				if (valueKey.empty())
					return MakeError(ErrorCode::ValidationFailed, "{}.Type '{}' is not a binding type", bindingPath, kind);

				// No other key is allowed (section 3.6.4).
				for (const auto& [key, value] : bindingObject.items())
				{
					const bool allowed = key == "Type" || key == valueKey || (kind == "GamepadAxis" && key == "Threshold");
					if (!allowed)
						return MakeError(ErrorCode::ValidationFailed, "{}.{} is not a key of a {} binding", bindingPath, key, kind);
					(void)value;
				}

				InputBinding binding;
				if (kind == "Key")
				{
					const auto key = bindingObject.find("Key");
					if (key == bindingObject.end() || !key->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Key", bindingPath);
					const std::optional<KeyCode> code = KeyCodeFromString(key->get<std::string>());
					if (!code.has_value())
						return MakeError(
							ErrorCode::ValidationFailed, "{}.Key '{}' is not a key name", bindingPath, key->get<std::string>());
					binding.Type = InputBindingType::Key;
					binding.Key = *code;
				}
				else if (kind == "MouseButton")
				{
					const auto button = bindingObject.find("Button");
					if (button == bindingObject.end() || !button->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Button", bindingPath);
					const std::optional<MouseButton> code = MouseButtonFromString(button->get<std::string>());
					if (!code.has_value())
						return MakeError(ErrorCode::ValidationFailed, "{}.Button '{}' is not a mouse button name", bindingPath,
							button->get<std::string>());
					binding.Type = InputBindingType::MouseButton;
					binding.Mouse = *code;
				}
				else if (kind == "GamepadButton")
				{
					const auto button = bindingObject.find("Button");
					if (button == bindingObject.end() || !button->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Button", bindingPath);
					const std::optional<GamepadButton> code = GamepadButtonFromString(button->get<std::string>());
					if (!code.has_value())
						return MakeError(ErrorCode::ValidationFailed, "{}.Button '{}' is not a gamepad button name", bindingPath,
							button->get<std::string>());
					binding.Type = InputBindingType::GamepadButton;
					binding.Button = *code;
				}
				else
				{
					const auto axis = bindingObject.find("Axis");
					if (axis == bindingObject.end() || !axis->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Axis", bindingPath);
					const std::optional<GamepadAxis> code = GamepadAxisFromString(axis->get<std::string>());
					if (!code.has_value())
						return MakeError(
							ErrorCode::ValidationFailed, "{}.Axis '{}' is not a gamepad axis name", bindingPath, axis->get<std::string>());
					binding.Type = InputBindingType::GamepadAxis;
					binding.Axis = *code;

					const auto threshold = bindingObject.find("Threshold");
					if (threshold != bindingObject.end())
					{
						if (!threshold->is_number())
							return MakeError(ErrorCode::ValidationFailed, "{}.Threshold is not a number", bindingPath);
						const double value = threshold->get<double>();
						if (std::fabs(value) < 0.05 || std::fabs(value) > 1.0)
							return MakeError(
								ErrorCode::ValidationFailed, "{}.Threshold {} is outside [0.05, 1] in magnitude", bindingPath, value);
						binding.Threshold = static_cast<float>(value);
					}
				}
				action.Bindings.push_back(binding);
			}
			actions.push_back(std::move(action));
		}
		return actions;
	}
} // namespace Basalt
