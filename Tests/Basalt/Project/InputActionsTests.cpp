// 03-CoreSystems.md section 3.6.4's decoder, which two readers share: the editor
// decodes a project file's `Settings.Input` and the runtime decodes the exported
// manifest's `Input` (12-Export.md section 12.4). The runtime half is why this file
// exists at all -- an exported game that never installed the project's actions
// faults on its first `Input.IsActionPressed`, which the Tetris sample's export
// smoke test found.
//
// The rule under test is the section's: nothing is clamped silently, and the first
// problem is refused with the JSON path and the value it refused.

#include "Basalt/Project/InputActions.h"

#include "Basalt/Core/KeyCodes.h"

#include <doctest.h>

#include <cmath>
#include <string>
#include <vector>

using namespace Basalt;

namespace
{
	// The section of 3.6.4's example, and the one the Tetris sample ships.
	Json::Document SampleSection()
	{
		return Json::Document::parse(R"JSON({
			"Actions": [
				{ "Name": "MoveLeft", "Bindings": [
					{ "Type": "Key", "Key": "Left" },
					{ "Type": "Key", "Key": "A" },
					{ "Type": "GamepadButton", "Button": "DpadLeft" },
					{ "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": -0.5 } ] },
				{ "Name": "Fire", "Bindings": [
					{ "Type": "MouseButton", "Button": "Left" },
					{ "Type": "GamepadButton", "Button": "RightBumper" } ] }
			]
		})JSON");
	}

	std::string DecodeOne(const std::string& json, std::string_view prefix = "Settings.Input")
	{
		const Json::Document section = Json::Document::parse(json);
		const Result<std::vector<InputAction>> parsed = ParseInputActions(section, prefix);
		if (parsed.IsError()) return parsed.GetError().Message;
		return {};
	}
} // namespace

TEST_SUITE_BEGIN("Unit");
TEST_CASE("Project: the input decoder reads a section the same way from a project and a manifest")
{
	const Result<std::vector<InputAction>> fromProject = ParseInputActions(SampleSection(), "Settings.Input");
	REQUIRE(fromProject.IsOk());
	const std::vector<InputAction>& actions = fromProject.GetValue();
	CHECK(actions.size() == 2);
	CHECK(actions[0].Name == "MoveLeft");
	CHECK(actions[0].Bindings.size() == 4);
	CHECK(actions[1].Name == "Fire");

	// The key bindings and the two gamepad ones.
	CHECK(actions[0].Bindings[0].Type == InputBindingType::Key);
	CHECK(actions[0].Bindings[0].Key == KeyCode::Left);
	CHECK(actions[0].Bindings[1].Key == KeyCode::A);
	CHECK(actions[0].Bindings[2].Type == InputBindingType::GamepadButton);
	CHECK(actions[0].Bindings[2].Button == GamepadButton::DpadLeft);
	CHECK(actions[1].Bindings[0].Type == InputBindingType::MouseButton);
	CHECK(actions[1].Bindings[0].Mouse == MouseButton::Left);
	CHECK(actions[1].Bindings[1].Button == GamepadButton::RightBumper);

	// The axis carries its signed threshold, which is what makes "left" and "right"
	// one binding each rather than two.
	CHECK(actions[0].Bindings[3].Type == InputBindingType::GamepadAxis);
	CHECK(actions[0].Bindings[3].Axis == GamepadAxis::LeftX);
	CHECK(std::fabs(actions[0].Bindings[3].Threshold - (-0.5f)) < 1.0e-6f);

	// The manifest's copy of the same section decodes to the same actions, and only
	// the path in an error differs. This is the whole point of one decoder.
	const Result<std::vector<InputAction>> fromManifest = ParseInputActions(SampleSection(), "Input");
	REQUIRE(fromManifest.IsOk());
	CHECK(fromManifest.GetValue().size() == actions.size());
	CHECK(fromManifest.GetValue()[0].Name == actions[0].Name);
	CHECK(fromManifest.GetValue()[0].Bindings.size() == actions[0].Bindings.size());

	const std::string projectError = DecodeOne(R"JSON({ "Actions": [ { "Name": "MoveLeft" } ] })JSON", "Settings.Input");
	CHECK(projectError.find("Settings.Input.Actions[0].Bindings is not an array") != std::string::npos);
	const std::string manifestError = DecodeOne(R"JSON({ "Actions": [ { "Name": "MoveLeft" } ] })JSON", "Input");
	CHECK(manifestError.find("Input.Actions[0].Bindings is not an array") != std::string::npos);
}

TEST_CASE("Project: the input decoder refuses what section 3.6.4 lists")
{
	// A section that is not an object, and an Actions that is not an array.
	CHECK(DecodeOne("[]").find("is not an object") != std::string::npos);
	CHECK(DecodeOne(R"JSON({ "Actions": {} })JSON").find(".Actions is not an array") != std::string::npos);

	// An action with no name, and one whose name breaks the pattern.
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Bindings": [] } ] })JSON").find("has no string Name") != std::string::npos);
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "9jump", "Bindings": [] } ] })JSON").find("is not a valid action name") !=
		std::string::npos);
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump!", "Bindings": [] } ] })JSON").find("is not a valid action name") !=
		std::string::npos);

	// A name declared twice, which is a mistake in the file rather than a second
	// binding.
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [] }, { "Name": "Jump", "Bindings": [] } ] })JSON")
			  .find("is declared twice") != std::string::npos);

	// Sixteen bindings are allowed and the seventeenth is not.
	std::string sixteen = R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ )JSON";
	for (int i = 0; i < 16; ++i)
	{
		if (i > 0) sixteen += ", ";
		sixteen += R"JSON({ "Type": "Key", "Key": "Space" })JSON";
	}
	sixteen += R"JSON( ] } ] })JSON";
	CHECK(DecodeOne(sixteen).empty());

	std::string seventeen = R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ )JSON";
	for (int i = 0; i < 17; ++i)
	{
		if (i > 0) seventeen += ", ";
		seventeen += R"JSON({ "Type": "Key", "Key": "Space" })JSON";
	}
	seventeen += R"JSON( ] } ] })JSON";
	CHECK(DecodeOne(seventeen).find("at most 16") != std::string::npos);

	// An unknown binding type, and a key the engine has no name for.
	CHECK(
		DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ { "Type": "Touch" } ] } ] })JSON").find("is not a binding type") !=
		std::string::npos);
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ { "Type": "Key", "Key": "Nope" } ] } ] })JSON")
			  .find("is not a key name") != std::string::npos);

	// A binding carries exactly its type's value key: `Button` on a `Key` binding is a
	// stray key, and a `Key` binding with no key at all is missing one.
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ { "Type": "Key", "Button": "Left" } ] } ] })JSON")
			  .find("is not a key of a Key binding") != std::string::npos);
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ { "Type": "Key" } ] } ] })JSON").find("has no string Key") !=
		std::string::npos);

	// A threshold outside [0.05, 1] in magnitude, and one that is not a number.
	CHECK(
		DecodeOne(
			R"JSON({ "Actions": [ { "Name": "Move", "Bindings": [ { "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": 0.01 } ] } ] })JSON")
			.find("is outside [0.05, 1]") != std::string::npos);
	CHECK(
		DecodeOne(
			R"JSON({ "Actions": [ { "Name": "Move", "Bindings": [ { "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": 4 } ] } ] })JSON")
			.find("is outside [0.05, 1]") != std::string::npos);
	CHECK(
		DecodeOne(
			R"JSON({ "Actions": [ { "Name": "Move", "Bindings": [ { "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": "half" } ] } ] })JSON")
			.find("is not a number") != std::string::npos);

	// A threshold on anything but an axis is a stray key.
	CHECK(DecodeOne(R"JSON({ "Actions": [ { "Name": "Jump", "Bindings": [ { "Type": "Key", "Key": "Space", "Threshold": 0.5 } ] } ] })JSON")
			  .find("is not a key of a Key binding") != std::string::npos);
}

TEST_CASE("Project: the input decoder gives an axis its default threshold")
{
	const Result<std::vector<InputAction>> parsed = ParseInputActions(
		Json::Document::parse(
			R"JSON({ "Actions": [ { "Name": "Move", "Bindings": [ { "Type": "GamepadAxis", "Axis": "LeftY" } ] } ] })JSON"),
		"Input");
	REQUIRE(parsed.IsOk());
	REQUIRE(parsed.GetValue().size() == 1);
	CHECK(parsed.GetValue()[0].Bindings.size() == 1);
	CHECK(parsed.GetValue()[0].Bindings[0].Axis == GamepadAxis::LeftY);
	// Section 3.6.3's default: active when the axis is at or above half throw.
	CHECK(std::fabs(parsed.GetValue()[0].Bindings[0].Threshold - 0.5f) < 1.0e-6f);

	// A section with no Actions is a project that never opened the input editor, and
	// that is no error at all.
	const Result<std::vector<InputAction>> none = ParseInputActions(Json::Document::object(), "Input");
	CHECK(none.IsOk());
	CHECK(none.GetValue().empty());
}
TEST_SUITE_END;
