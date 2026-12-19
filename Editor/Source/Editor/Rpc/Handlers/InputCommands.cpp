// The `input` commands of section 11.4.11 of 11-AgentControl.md,
// Editor/Source/Editor/Rpc/Handlers/InputCommands.h.

#include "InputCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Scene/Scene.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// One injected event and the offset, in simulated frames from the frame this
		// command is answered on, at which it applies.
		struct Injection
		{
			uint64_t Offset = 0;
			InjectedEvent Event;
		};

		// Section 11.3.1's logical pixel positions are already the engine's viewport
		// pixels here: the editor hands the input system the game view's rectangle, and
		// a headless session has no content scale.
		uint64_t SessionFrame(const EditorContext& context)
		{
			const Scene* scene = context.GetRuntimeScene().get();
			return scene != nullptr ? scene->GetTime().FrameCount : 0;
		}

		std::vector<std::string> MouseButtonNames()
		{
			return { "Left", "Right", "Middle", "Button4", "Button5", "Button6", "Button7", "Button8" };
		}

		std::vector<std::string> GamepadButtonNames()
		{
			return { "A", "B", "X", "Y", "LeftBumper", "RightBumper", "Back", "Start", "Guide", "LeftThumb", "RightThumb", "DpadUp",
				"DpadRight", "DpadDown", "DpadLeft" };
		}

		std::vector<std::string> GamepadAxisNames()
		{
			return { "LeftX", "LeftY", "RightX", "RightY", "LeftTrigger", "RightTrigger" };
		}

		// Section 11.4.11: the press is injected now and the release is scheduled on
		// the context, because these commands do not advance frames and so cannot wait
		// for the one that releases. EditorLayer injects what is due after each frame's
		// scene update.
		RpcHandlerResult InjectAll(EditorLayer& layer, const std::vector<Injection>& injections)
		{
			EditorContext& context = layer.GetContext();
			const uint64_t from = SessionFrame(context);
			for (const Injection& injection : injections)
			{
				if (injection.Offset == 0)
				{
					Input::Inject(injection.Event);
					continue;
				}
				EditorContext::InputRelease pending;
				pending.Event = injection.Event;
				pending.Frame = from + injection.Offset;
				context.GetPendingInput().push_back(pending);
			}

			Json::Document result = Json::Document::object();
			result["AppliesAtFrame"] = static_cast<int64_t>(from + 1);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// `Tap` is a press and a release `Frames` frames later; `Press` is a press that
		// waits for a `Release`; `Release` is the release alone.
		InjectedEvent KeyedEvent(InjectedEvent::Kind kind, KeyCode key, MouseButton button)
		{
			InjectedEvent event;
			event.Type = kind;
			event.Key = key;
			event.Mouse = button;
			return event;
		}

		RpcHandlerResult InputKey(EditorLayer& layer, const Json::Document& params)
		{
			const std::optional<KeyCode> key = KeyCodeFromString(params.at("Key").get<std::string>());
			if (!key.has_value()) return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such key"));

			const std::string mode = params.contains("Mode") ? params.at("Mode").get<std::string>() : "Tap";
			const uint64_t frames = params.contains("Frames") ? static_cast<uint64_t>(params.at("Frames").get<int64_t>()) : 1;

			std::vector<Injection> injections;
			if (mode == "Press" || mode == "Tap")
			{
				injections.push_back({ 0, KeyedEvent(InjectedEvent::Kind::KeyDown, *key, MouseButton::Left) });
			}
			if (mode == "Release")
			{
				injections.push_back({ 0, KeyedEvent(InjectedEvent::Kind::KeyUp, *key, MouseButton::Left) });
			}
			else if (mode == "Tap")
			{
				// Down for `frames` frames, then up: the release is injected once the
				// frame it belongs to has been simulated.
				injections.push_back({ frames, KeyedEvent(InjectedEvent::Kind::KeyUp, *key, MouseButton::Left) });
			}
			else
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::ValidationFailed, "Mode is not Tap, Press or Release"));
			}
			return InjectAll(layer, injections);
		}

		RpcHandlerResult InputAction(EditorLayer& layer, const Json::Document& params)
		{
			const std::string action = params.at("Action").get<std::string>();
			if (!Input::HasAction(action)) return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such action"));

			const double value = params.contains("Value") ? params.at("Value").get<double>() : 1.0;
			const uint64_t frames = params.contains("Frames") ? static_cast<uint64_t>(params.at("Frames").get<int64_t>()) : 1;
			Input::InjectAction(action, static_cast<float>(value), static_cast<uint32_t>(frames));

			Json::Document result = Json::Document::object();
			result["AppliesAtFrame"] = static_cast<int64_t>(SessionFrame(layer.GetContext()) + 1);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult InputMouse(EditorLayer& layer, const Json::Document& params)
		{
			const Result<glm::vec2> position = Json::ToVec2(params, "Position");
			const bool hasPosition = params.contains("Position");
			if (hasPosition && position.IsError()) return RpcHandlerResult::Failed(position.GetError());

			const bool hasButton = params.contains("Button");
			const bool hasScroll = params.contains("Scroll");
			if (!hasPosition && !hasButton && !hasScroll)
			{
				return RpcHandlerResult::FailedWith(
					MakeRpcError(RpcErrorCode::ValidationFailed, "at least one of Position, Button or Scroll is required"));
			}

			std::vector<Injection> injections;
			if (hasPosition)
			{
				InjectedEvent move;
				move.Type = InjectedEvent::Kind::MouseMove;
				move.Vector = position.GetValue();
				injections.push_back({ 0, move });
			}
			if (hasButton)
			{
				const std::optional<MouseButton> button = MouseButtonFromString(params.at("Button").get<std::string>());
				if (!button.has_value()) return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such mouse button"));
				const std::string mode = params.contains("Mode") ? params.at("Mode").get<std::string>() : "Tap";
				const uint64_t frames = params.contains("Frames") ? static_cast<uint64_t>(params.at("Frames").get<int64_t>()) : 1;
				InjectedEvent event;
				event.Type = InjectedEvent::Kind::MouseDown;
				event.Mouse = *button;
				if (mode == "Press" || mode == "Tap") injections.push_back({ 0, event });
				event.Type = InjectedEvent::Kind::MouseUp;
				if (mode == "Release") injections.push_back({ 0, event });
				if (mode == "Tap")
					injections.push_back({ frames, event });
				else
				{
					return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::ValidationFailed, "Mode is not Tap, Press or Release"));
				}
			}
			if (hasScroll)
			{
				const Result<glm::vec2> scroll = Json::ToVec2(params.at("Scroll"), "Scroll");
				if (scroll.IsError()) return RpcHandlerResult::Failed(scroll.GetError());
				InjectedEvent event;
				event.Type = InjectedEvent::Kind::Scroll;
				event.Vector = scroll.GetValue();
				injections.push_back({ 0, event });
			}
			return InjectAll(layer, injections);
		}

		RpcHandlerResult InputGamepad(EditorLayer& layer, const Json::Document& params)
		{
			const uint64_t index = static_cast<uint64_t>(params.contains("Index") ? params.at("Index").get<int64_t>() : 0);
			const std::string mode = params.contains("Mode") ? params.at("Mode").get<std::string>() : "Tap";
			const uint64_t frames = params.contains("Frames") ? static_cast<uint64_t>(params.at("Frames").get<int64_t>()) : 1;

			std::vector<Injection> injections;
			// Injection marks the gamepad connected for the session, so a script sees the
			// slot even on a machine with no gamepad plugged in.
			InjectedEvent connect;
			connect.Type = InjectedEvent::Kind::GamepadConnect;
			connect.Gamepad = static_cast<uint32_t>(index);
			injections.push_back({ 0, connect });

			if (params.contains("Button"))
			{
				const std::optional<GamepadButton> button = GamepadButtonFromString(params.at("Button").get<std::string>());
				if (!button.has_value())
					return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such gamepad button"));
				InjectedEvent event;
				event.Type = InjectedEvent::Kind::GamepadButtonDown;
				event.Gamepad = static_cast<uint32_t>(index);
				event.Button = *button;
				if (mode == "Press" || mode == "Tap") injections.push_back({ 0, event });
				event.Type = InjectedEvent::Kind::GamepadButtonUp;
				if (mode == "Release") injections.push_back({ 0, event });
				if (mode == "Tap") injections.push_back({ frames, event });
			}
			if (params.contains("Axis"))
			{
				const std::optional<GamepadAxis> axis = GamepadAxisFromString(params.at("Axis").get<std::string>());
				if (!axis.has_value()) return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such gamepad axis"));
				if (!params.contains("Value"))
					return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::ValidationFailed, "Axis needs a Value"));
				InjectedEvent event;
				event.Type = InjectedEvent::Kind::GamepadAxis;
				event.Gamepad = static_cast<uint32_t>(index);
				event.Axis = *axis;
				event.Value = static_cast<float>(params.at("Value").get<double>());
				// A stick stays where it is put until the next `input.gamepad`.
				injections.push_back({ 0, event });
			}
			return InjectAll(layer, injections);
		}

		// `input.sequence` schedules the whole list, and with `Advance` waits for the
		// last step's frame to have been simulated.
		RpcHandlerResult InputSequence(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Json::Document& steps = params.at("Steps");
			const bool advance = params.contains("Advance") ? params.at("Advance").get<bool>() : true;

			std::vector<Injection> injections;
			uint64_t last = 0;
			for (const Json::Document& step : steps)
			{
				const std::string command = step.at("Command").get<std::string>();
				const uint64_t offset = static_cast<uint64_t>(step.contains("Frame") ? step.at("Frame").get<int64_t>() : 0);
				const Json::Document& stepParams = step.contains("Params") ? step.at("Params") : Json::Document::object();

				// Every step is one of the four commands above, so the sequence is
				// those commands scheduled at an offset rather than a language of its
				// own: an unknown key in a step is the same NotFound the same call
				// alone would answer.
				if (command == "input.key")
				{
					const std::optional<KeyCode> key = KeyCodeFromString(stepParams.at("Key").get<std::string>());
					if (!key.has_value()) return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such key"));
					InjectedEvent event;
					event.Type = stepParams.contains("Mode") && stepParams.at("Mode") == "Release" ? InjectedEvent::Kind::KeyUp
																								   : InjectedEvent::Kind::KeyDown;
					event.Key = *key;
					injections.push_back({ offset, event });
				}
				else if (command == "input.action")
				{
					const std::string action = stepParams.at("Action").get<std::string>();
					if (!Input::HasAction(action))
						return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::NotFound, "no such action"));
					const double value = stepParams.contains("Value") ? stepParams.at("Value").get<double>() : 1.0;
					const uint32_t frames =
						static_cast<uint32_t>(stepParams.contains("Frames") ? stepParams.at("Frames").get<int64_t>() : 1);
					Input::InjectAction(action, static_cast<float>(value), frames);
				}
				else if (command == "input.mouse")
				{
					const Result<glm::vec2> position = Json::ToVec2(stepParams, "Position");
					if (position.IsError()) return RpcHandlerResult::Failed(position.GetError());
					InjectedEvent event;
					event.Type = InjectedEvent::Kind::MouseMove;
					event.Vector = position.GetValue();
					injections.push_back({ offset, event });
				}
				else if (command == "input.gamepad")
				{
					const uint32_t slot = static_cast<uint32_t>(stepParams.contains("Index") ? stepParams.at("Index").get<int64_t>() : 0);
					InjectedEvent connect;
					connect.Type = InjectedEvent::Kind::GamepadConnect;
					connect.Gamepad = slot;
					injections.push_back({ offset, connect });

					const std::optional<GamepadAxis> axis =
						GamepadAxisFromString(stepParams.contains("Axis") ? stepParams.at("Axis").get<std::string>() : "");
					if (axis.has_value())
					{
						InjectedEvent event;
						event.Type = InjectedEvent::Kind::GamepadAxis;
						event.Gamepad = slot;
						event.Axis = *axis;
						event.Value = static_cast<float>(stepParams.contains("Value") ? stepParams.at("Value").get<double>() : 0.0);
						injections.push_back({ offset, event });
					}
				}
				else
				{
					return RpcHandlerResult::FailedWith(
						MakeRpcError(RpcErrorCode::ValidationFailed, "a step's Command is not an input command"));
				}
				last = std::max(last, offset);
			}

			const uint64_t from = SessionFrame(context);
			for (const Injection& injection : injections)
			{
				if (injection.Offset == 0)
				{
					Input::Inject(injection.Event);
					continue;
				}
				EditorContext::InputRelease pending;
				pending.Event = injection.Event;
				pending.Frame = from + injection.Offset;
				context.GetPendingInput().push_back(pending);
			}

			Json::Document result = Json::Document::object();
			result["FirstFrame"] = static_cast<int64_t>(from + 1);
			result["LastFrame"] = static_cast<int64_t>(from + last + 1);
			if (!advance) return RpcHandlerResult::Ok(std::move(result));

			// `Advance` is the one thing here that moves the session on: the frames the
			// steps are spread over have to be simulated, so they are queued the way
			// `play.step` queues them and the wait is for that queue to empty.
			if (last > 0)
			{
				const Result<void> queued = layer.StepPlay(static_cast<uint32_t>(last));
				if (queued.IsError()) return RpcHandlerResult::Failed(queued.GetError());
			}

			const auto waited = std::make_shared<int64_t>(0);
			return RpcHandlerResult::Deferred(
				[from, last, waited](EditorContext& waiting) -> ContinuationAnswer
				{
					if (waiting.GetPendingStepFrames() != 0)
					{
						if (++*waited > 100000) return ContinuationAnswer::FailedAnswer(RpcTimeout("the sequence did not run"));
						return ContinuationAnswer::PendingAnswer();
					}
					Json::Document done = Json::Document::object();
					done["FirstFrame"] = static_cast<int64_t>(from + 1);
					done["LastFrame"] = static_cast<int64_t>(from + last + 1);
					return ContinuationAnswer::ValueAnswer(std::move(done));
				});
		}

		Json::Document AppliesSchema()
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = "object";
			schema["properties"] = Json::Document::object();
			schema["properties"]["AppliesAtFrame"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
			return schema;
		}

		Json::Document SequenceSchema()
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = "object";
			schema["properties"] = Json::Document::object();
			schema["properties"]["FirstFrame"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
			schema["properties"]["LastFrame"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
			return schema;
		}
	} // namespace

	void RegisterInputCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		const auto session = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::RequiresPlay));
		RpcCommandInfo info;

		info.Method = "input.key";
		info.Description = "Injects a key press. Does not advance frames.";
		info.Flags = session;
		info.ParamsSchema =
			ParamsSchemaBuilder().String("Key", true).Enum("Mode", { "Tap", "Press", "Release" }).Integer("Frames", 1, 100000).Build();
		info.Example = Json::Document::object();
		info.Example["Key"] = "Space";
		info.ResultSchema = AppliesSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return InputKey(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "input.action";
		info.Description = "Drives an action from the project's input settings. Does not advance frames.";
		info.Flags = session;
		info.ParamsSchema = ParamsSchemaBuilder().String("Action", true).Number("Value", 0.0, 1.0).Integer("Frames", 1, 100000).Build();
		info.Example = Json::Document::object();
		info.Example["Action"] = "MoveLeft";
		info.ResultSchema = AppliesSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return InputAction(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "input.mouse";
		info.Description = "Injects a mouse position, button or scroll. Does not advance frames.";
		info.Flags = session;
		info.ParamsSchema = ParamsSchemaBuilder()
								.Vector("Position", 2)
								.Enum("Button", MouseButtonNames())
								.Enum("Mode", { "Tap", "Press", "Release" })
								.Integer("Frames", 1, 100000)
								.Vector("Scroll", 2)
								.Build();
		info.Example = Json::Document::object();
		info.Example["Position"] = Json::Document::array({ 360, 450 });
		info.ResultSchema = AppliesSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return InputMouse(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "input.gamepad";
		info.Description = "Injects a gamepad button or axis and marks the slot connected.";
		info.Flags = session;
		info.ParamsSchema = ParamsSchemaBuilder()
								.Integer("Index", 0, 3)
								.Enum("Button", GamepadButtonNames())
								.Enum("Axis", GamepadAxisNames())
								.Enum("Mode", { "Tap", "Press", "Release" })
								.Integer("Frames", 1, 100000)
								.Number("Value", -1.0, 1.0)
								.Build();
		info.Example = Json::Document::object();
		info.Example["Axis"] = "LeftX";
		info.Example["Value"] = -1.0;
		info.ResultSchema = AppliesSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return InputGamepad(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "input.sequence";
		info.Description = "Schedules input steps at frame offsets, optionally running to the last one.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(session) | static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		Json::Document stepSchema = Json::Document::object();
		stepSchema["type"] = "object";
		stepSchema["properties"] = Json::Document::object();
		stepSchema["properties"]["Frame"] = Schema::Integer(0, 100000);
		stepSchema["properties"]["Command"] = Schema::Enum({ "input.key", "input.action", "input.mouse", "input.gamepad" });
		stepSchema["properties"]["Params"] = Schema::FreeFormObject();
		stepSchema["required"] = Json::Document::array({ "Command" });
		info.ParamsSchema = ParamsSchemaBuilder().Add("Steps", Schema::ArrayRange(1, 10000, stepSchema), true).Boolean("Advance").Build();
		info.Example = Json::Document::object();
		info.ResultSchema = SequenceSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return InputSequence(layer, params); });
	}
} // namespace Basalt::Editor
