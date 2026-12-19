// The `play` commands of section 11.4.10 of 11-AgentControl.md,
// Editor/Source/Editor/Rpc/Handlers/PlayCommands.h.

#include "PlayCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../PlaySession.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Scene/Scene.h"

#include <limits>
#include <memory>
#include <string>

namespace Basalt::Editor
{
	namespace
	{
		constexpr int64_t MaxInt = std::numeric_limits<std::int64_t>::max();

		// Section 10.5.1 bounds a queued run at 100000 frames and the schema bounds
		// `Frames` the same way, so the only thing left to bound here is the wait: one
		// queued frame runs per editor frame, and a run that has not finished after
		// this many editor frames is not going to.
		constexpr int64_t MaxWaitFrames = 100000;

		// The session's clock. `play.state` reports it and the frame counters read it;
		// in Edit there is no runtime scene and the section says the play fields are
		// then 0, false or empty.
		uint64_t PlayFrame(const EditorContext& context)
		{
			const Scene* scene = context.GetRuntimeScene().get();
			return scene != nullptr ? scene->GetTime().FrameCount : 0;
		}

		double PlayTime(const EditorContext& context)
		{
			const Scene* scene = context.GetRuntimeScene().get();
			return scene != nullptr ? scene->GetTime().TimeSinceStart : 0.0;
		}

		Json::Document PlayStateDocument(EditorContext& context)
		{
			Json::Document result = Json::Document::object();
			result["State"] = std::string(PlayStateToString(context.GetPlayState()));
			result["Frame"] = static_cast<int64_t>(PlayFrame(context));
			result["Time"] = PlayTime(context);
			result["Deterministic"] = context.GetPlayOptions().Deterministic;
			result["Simulate"] = context.GetPlayOptions().Simulate;

			const Scene* scene = context.GetRuntimeScene().get();
			result["TimeScale"] = scene != nullptr ? scene->GetTime().TimeScale : 1.0f;

			// NOTE (M10.6): `ScriptErrors` and `FaultedScripts` are the script engine's
			// (§9), which has no VM in this build yet, so a session has none of either
			// rather than a count nobody keeps.
			result["ScriptErrors"] = 0;
			result["FaultedScripts"] = Json::Document::array();
			return result;
		}

		Json::Document StateResult(const EditorContext& context)
		{
			Json::Document result = Json::Document::object();
			result["State"] = std::string(PlayStateToString(context.GetPlayState()));
			return result;
		}

		RpcHandlerResult PlayStart(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			PlaySessionOptions options;
			options.Deterministic = params.contains("Deterministic") ? params.at("Deterministic").get<bool>() : false;
			options.Simulate = params.contains("Simulate") ? params.at("Simulate").get<bool>() : false;
			options.StartPaused = params.contains("StartPaused") ? params.at("StartPaused").get<bool>() : false;

			const Result<void> started = layer.StartPlay(options);
			if (started.IsError()) return RpcHandlerResult::Failed(started.GetError());

			Json::Document result = Json::Document::object();
			result["State"] = std::string(PlayStateToString(context.GetPlayState()));
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult PlayStop(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			EditorContext& context = layer.GetContext();
			// Read before the runtime scene goes away with the session.
			const uint64_t frames = PlayFrame(context);

			const Result<void> stopped = layer.StopPlay();
			if (stopped.IsError()) return RpcHandlerResult::Failed(stopped.GetError());

			Json::Document result = StateResult(context);
			result["Frames"] = static_cast<int64_t>(frames);
			result["ScriptErrors"] = 0;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult PlayPause(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			const Result<void> done = layer.PausePlay();
			if (done.IsError()) return RpcHandlerResult::Failed(done.GetError());
			return RpcHandlerResult::Ok(StateResult(layer.GetContext()));
		}

		RpcHandlerResult PlayResume(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			const Result<void> done = layer.ResumePlay();
			if (done.IsError()) return RpcHandlerResult::Failed(done.GetError());
			return RpcHandlerResult::Ok(StateResult(layer.GetContext()));
		}

		RpcHandlerResult PlaySetTimeScale(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Scene* running = context.GetRuntimeScene().get();
			if (running == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "not playing"));

			// The clock belongs to the runtime scene and is written through it, so the
			// session's scale is the scene's and stops with the session.
			const float previous = running->GetTime().TimeScale;
			context.GetRuntimeScene()->GetTime().TimeScale = static_cast<float>(params.at("TimeScale").get<double>());

			Json::Document result = Json::Document::object();
			result["Previous"] = previous;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult PlayStateCommand(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			return RpcHandlerResult::Ok(PlayStateDocument(layer.GetContext()));
		}

		RpcHandlerResult PlayWaitUntil(EditorLayer& layer, const Json::Document& params)
		{
			(void)layer;
			(void)params;
			// Section 11.4.10 evaluates the chunk in the session's VM after every frame's
			// OnLateUpdate. There is no VM in this build (§9), so there is nothing to
			// evaluate the chunk in -- which is a different answer from "the condition was
			// not met", and has to be one.
			return RpcHandlerResult::Failed(
				MakeError(ErrorCode::Unsupported, "play.waitUntil needs the script engine, which this build does not have"));
		}

		// Section 11.4.10: `play.step` and `play.runFrames` queue frames and then wait
		// for them, one per editor frame, and answer with the frame the session reached.
		// `StepPlay` pauses a running session first, so from either state the frames are
		// queued and the session ends Paused -- which is what the section asks of a run
		// that started from Paused, and the same frame count either way.
		RpcHandlerResult PlayRunFrames(EditorLayer& layer, const Json::Document& params)
		{
			const uint64_t frames = static_cast<uint64_t>(params.at("Frames").get<int64_t>());
			// NOTE (M10.6): `Realtime` asks for the frames to run at the rate the window
			// presents them, which is what every editor frame already does; a headless
			// editor's uncapped run is the same thing, so the flag is accepted and changes
			// nothing here. `StopOnError` waits on script errors, of which there are none
			// until §9's VM exists.
			const Result<void> queued = layer.StepPlay(static_cast<uint32_t>(frames));
			if (queued.IsError()) return RpcHandlerResult::Failed(queued.GetError());

			// The queue is drained by the frame's scene update, one frame per editor
			// frame, so this resolves on its own. The counter is shared because the
			// continuation runs once per editor frame and has to remember how many.
			const auto waited = std::make_shared<int64_t>(0);
			return RpcHandlerResult::Deferred(
				[frames, waited](EditorContext& waiting) -> ContinuationAnswer
				{
					if (waiting.GetPendingStepFrames() != 0)
					{
						if (++*waited > MaxWaitFrames)
						{
							return ContinuationAnswer::FailedAnswer(RpcTimeout("the frames did not run"));
						}
						return ContinuationAnswer::PendingAnswer();
					}

					Json::Document result = Json::Document::object();
					result["Frame"] = static_cast<int64_t>(PlayFrame(waiting));
					result["FramesRun"] = static_cast<int64_t>(frames);
					// See `PlayStateDocument`: the script errors of a run belong to §9's VM.
					result["Errors"] = Json::Document::array();
					return ContinuationAnswer::ValueAnswer(std::move(result));
				});
		}

		RpcHandlerResult PlayStep(EditorLayer& layer, const Json::Document& params)
		{
			Json::Document run = Json::Document::object();
			run["Frames"] = params.contains("Frames") ? params.at("Frames") : Json::Document(static_cast<int64_t>(1));
			return PlayRunFrames(layer, run);
		}

		Json::Document ObjectSchema()
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = "object";
			schema["properties"] = Json::Document::object();
			return schema;
		}

		Json::Document StateSchema()
		{
			Json::Document schema = ObjectSchema();
			schema["properties"]["State"] = Schema::Enum({ "Playing", "Paused" });
			return schema;
		}

		Json::Document FrameSchema()
		{
			Json::Document schema = ObjectSchema();
			schema["properties"]["Frame"] = Schema::Integer(0, MaxInt);
			return schema;
		}
	} // namespace

	void RegisterPlayCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		const auto mutating = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		const auto inSession = static_cast<RpcCommandFlags>(mutating | static_cast<uint32_t>(RpcCommandFlag::RequiresPlay));
		const auto spanning = static_cast<RpcCommandFlags>(inSession | static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		RpcCommandInfo info;

		info.Method = "play.start";
		info.Description = "Starts the session: a copy of the edit scene runs.";
		info.Flags = static_cast<RpcCommandFlags>(mutating | static_cast<uint32_t>(RpcCommandFlag::EditOnly));
		info.ParamsSchema = ParamsSchemaBuilder().Boolean("Deterministic").Boolean("Simulate").Boolean("StartPaused").Build();
		info.Example = Json::Document::object();
		info.Example["Deterministic"] = true;
		info.Example["StartPaused"] = true;
		info.ResultSchema = StateSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayStart(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.stop";
		info.Description = "Stops the session and restores the edit scene.";
		info.Flags = inSession;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document stopSchema = ObjectSchema();
		stopSchema["properties"]["State"] = Schema::Enum({ "Edit" });
		stopSchema["properties"]["Frames"] = Schema::Integer(0, MaxInt);
		stopSchema["properties"]["ScriptErrors"] = Schema::Integer(0, MaxInt);
		info.ResultSchema = stopSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayStop(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.pause";
		info.Description = "Freezes the session.";
		info.Flags = inSession;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		info.ResultSchema = StateSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayPause(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.resume";
		info.Description = "Resumes the session.";
		info.Flags = inSession;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		info.ResultSchema = StateSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayResume(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.step";
		info.Description = "Steps frames while paused, pausing first when playing. Spans frames.";
		info.Flags = spanning;
		info.ParamsSchema = ParamsSchemaBuilder().Integer("Frames", 1, 100000).Build();
		info.Example = Json::Document::object();
		info.Example["Frames"] = 10;
		info.ResultSchema = FrameSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayStep(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.runFrames";
		info.Description = "Runs frames and answers with the session's frame. Spans frames.";
		info.Flags = spanning;
		info.ParamsSchema = ParamsSchemaBuilder().Integer("Frames", 1, 100000, true).Boolean("Realtime").Boolean("StopOnError").Build();
		info.Example = Json::Document::object();
		info.Example["Frames"] = 120;
		Json::Document runSchema = FrameSchema();
		runSchema["properties"]["FramesRun"] = Schema::Integer(0, MaxInt);
		runSchema["properties"]["Errors"] = Schema::List(Schema::FreeFormObject());
		info.ResultSchema = runSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayRunFrames(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.waitUntil";
		info.Description = "Runs frames until a Lua chunk returns true. Spans frames.";
		info.Flags = spanning;
		info.ParamsSchema = ParamsSchemaBuilder().String("Lua", true).Integer("TimeoutFrames", 1, 100000).Build();
		info.Example = Json::Document::object();
		info.Example["Lua"] = "return true";
		info.Example["TimeoutFrames"] = 3000;
		info.ResultSchema = ObjectSchema();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayWaitUntil(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.state";
		info.Description = "The session's state, frame, clock and script errors.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document stateSchema = ObjectSchema();
		stateSchema["properties"]["State"] = Schema::Enum({ "Edit", "Playing", "Paused" });
		stateSchema["properties"]["Frame"] = Schema::Integer(0, MaxInt);
		stateSchema["properties"]["Time"] = Schema::Number(0.0, 1e9);
		stateSchema["properties"]["Deterministic"] = Schema::Boolean();
		stateSchema["properties"]["Simulate"] = Schema::Boolean();
		stateSchema["properties"]["TimeScale"] = Schema::Number(0.0, 100.0);
		stateSchema["properties"]["ScriptErrors"] = Schema::Integer(0, MaxInt);
		stateSchema["properties"]["FaultedScripts"] = Schema::List(Schema::FreeFormObject());
		info.ResultSchema = stateSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlayStateCommand(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "play.setTimeScale";
		info.Description = "Scales the session's clock. Result is the previous scale.";
		info.Flags = inSession;
		info.ParamsSchema = ParamsSchemaBuilder().Number("TimeScale", 0.0, 100.0, true).Build();
		info.Example = Json::Document::object();
		info.Example["TimeScale"] = 4.0;
		Json::Document scaleSchema = ObjectSchema();
		scaleSchema["properties"]["Previous"] = Schema::Number(0.0, 100.0);
		info.ResultSchema = scaleSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PlaySetTimeScale(layer, params); });
	}
} // namespace Basalt::Editor
