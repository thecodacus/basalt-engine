// The observation commands of sections 11.4.14, 11.4.17 and 11.4.18 of
// 11-AgentControl.md, Editor/Source/Editor/Rpc/Handlers/ObservationCommands.h.

#include "ObservationCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Events/EditorEvents.h"
#include "../../Panels/ViewportPanel.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Renderer/RendererStats.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scene/Scene.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		constexpr int64_t MaxInt = std::numeric_limits<std::int64_t>::max();

		// Section 11.3.1's time: ISO-8601 UTC with millisecond precision. The log
		// records carry a `system_clock` time point, which is what this formats.
		std::string UtcIso8601(const std::chrono::system_clock::time_point& time)
		{
			const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
			const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count() % 1000;
			std::tm parts{};
#if defined(_WIN32)
			gmtime_s(&parts, &seconds);
#else
			gmtime_r(&seconds, &parts);
#endif
			char buffer[40] = {};
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &parts);
			std::snprintf(buffer + std::strlen(buffer), sizeof(buffer) - std::strlen(buffer), ".%03ldZ", static_cast<long>(millis));
			return std::string(buffer);
		}

		std::vector<std::string> LogLevelNames()
		{
			return { "Trace", "Info", "Warn", "Error", "Critical" };
		}

		std::vector<std::string> EventTypeNames()
		{
			return { "ScriptError", "PlayStateChanged", "SceneChanged", "ProjectChanged", "AssetImported", "AssetFailed", "AssetRemoved",
				"JobFinished", "TestFinished", "UndoStackChanged" };
		}

		RpcHandlerResult LogPoll(EditorLayer& layer, const Json::Document& params)
		{
			(void)layer;
			const uint64_t after = static_cast<uint64_t>(params.contains("After") ? params.at("After").get<int64_t>() : 0);
			const std::string level = params.contains("MinLevel") ? params.at("MinLevel").get<std::string>() : "Info";

			LogLevel minLevel = LogLevel::Info;
			if (level == "Trace")
				minLevel = LogLevel::Trace;
			else if (level == "Warn")
				minLevel = LogLevel::Warn;
			else if (level == "Error")
				minLevel = LogLevel::Error;
			else if (level == "Critical")
				minLevel = LogLevel::Critical;

			std::vector<std::string> tags;
			if (params.contains("Tags"))
			{
				for (const Json::Document& tag : params.at("Tags"))
					tags.push_back(tag.get<std::string>());
			}
			const size_t limit = static_cast<size_t>(params.contains("Limit") ? params.at("Limit").get<int64_t>() : 500);

			const LogQueryResult queried = Log::Query(after, minLevel, limit, tags);
			Json::Document records = Json::Document::array();
			for (const LogRecord& record : queried.Records)
			{
				Json::Document entry = Json::Document::object();
				entry["Seq"] = static_cast<int64_t>(record.Sequence);
				entry["Time"] = UtcIso8601(record.Time);
				entry["Level"] = std::string(LogLevelToString(record.Level));
				entry["Logger"] = record.Source == LogSource::Script ? "Script" : "Core";
				entry["Tag"] = record.Tag;
				entry["Message"] = record.Message;
				// Section 11.4.14: the file and the line belong to script records, and
				// are null for the engine's own.
				entry["File"] = record.File.empty() ? nullptr : Json::Document(record.File);
				entry["Line"] = record.Line == 0 ? nullptr : Json::Document(static_cast<int64_t>(record.Line));
				records.push_back(entry);
			}

			Json::Document result = Json::Document::object();
			result["Records"] = records;
			result["Next"] = static_cast<int64_t>(queried.NextSequence);
			result["Dropped"] = queried.Truncated;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult LogClear(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			// Section 10.3.6: Clear hides records from the Console panel and leaves the
			// ring buffer alone, so `log.poll` still answers with everything it had.
			const uint64_t sequence = Log::GetLatestSequence();
			layer.GetContext().SetConsoleClearedThrough(sequence);

			Json::Document result = Json::Document::object();
			result["Seq"] = static_cast<int64_t>(sequence);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EventsPoll(EditorLayer& layer, const Json::Document& params)
		{
			const uint64_t after = static_cast<uint64_t>(params.contains("After") ? params.at("After").get<int64_t>() : 0);
			std::vector<std::string> types;
			if (params.contains("Types"))
			{
				for (const Json::Document& type : params.at("Types"))
					types.push_back(type.get<std::string>());
			}
			const size_t limit = static_cast<size_t>(params.contains("Limit") ? params.at("Limit").get<int64_t>() : 500);

			const EditorEventQueryResult queried = layer.GetContext().GetEvents().Query(after, types, limit);
			Json::Document events = Json::Document::array();
			for (const EditorEvent& event : queried.Events)
			{
				Json::Document entry = Json::Document::object();
				entry["Seq"] = static_cast<int64_t>(event.Sequence);
				entry["Time"] = UtcIso8601(event.Time);
				entry["Type"] = event.Type;
				entry["Data"] = event.Data;
				events.push_back(entry);
			}

			Json::Document result = Json::Document::object();
			result["Events"] = events;
			result["Next"] = static_cast<int64_t>(queried.NextSequence);
			result["Dropped"] = queried.Truncated;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult StatsGet(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			EditorContext& context = layer.GetContext();

			Json::Document result = Json::Document::object();
			result["Frame"] = layer.GetFrameCount();
			result["FrameTimeMs"] = layer.GetMeanFrameTimeMs();
			const double frameTime = layer.GetMeanFrameTimeMs();
			result["Fps"] = frameTime > 0.0 ? 1000.0 / frameTime : 0.0;

			// Section 11.4.18: under --null-gpu there is no renderer, and the field is
			// null rather than a row of zeros that looks like a machine doing nothing.
			const ViewportPanel* viewport = layer.GetViewportPanel();
			const SceneRenderer* renderer = viewport != nullptr ? viewport->GetSceneRenderer() : nullptr;
			if (renderer == nullptr)
			{
				result["Renderer"] = nullptr;
			}
			else
			{
				const RendererStats& stats = renderer->GetStats();
				Json::Document rendererJson = Json::Document::object();
				rendererJson["DrawCalls"] = stats.DrawCalls;
				rendererJson["OpaqueDrawCalls"] = stats.OpaqueDrawCalls;
				rendererJson["Instances"] = stats.Instances;
				rendererJson["Triangles"] = stats.Triangles;
				rendererJson["VisibleSubmeshes"] = stats.VisibleSubmeshes;
				rendererJson["CulledSubmeshes"] = stats.CulledSubmeshes;
				rendererJson["CulledObjects"] = stats.CulledObjects;
				rendererJson["Lights"] = stats.Lights;
				rendererJson["ShadowViews"] = stats.ShadowViews;
				rendererJson["GpuFrameMs"] = stats.GpuFrameMs;
				// NOTE (M10.6): the smoothed timings of section 11.4.18 are the panel's:
				// the stats panel keeps the moving average of the passes it draws, and
				// nothing keeps one for a caller that never opens it. The raw times are
				// what the renderer measured, so they are what this answers with.
				rendererJson["GpuFrameMsSmoothed"] = stats.GpuFrameMs;
				Json::Document passes = Json::Document::array();
				for (const auto& [name, gpuMs] : stats.PassGpuMs)
				{
					Json::Document pass = Json::Document::object();
					pass["Name"] = name;
					pass["GpuMs"] = gpuMs;
					pass["GpuMsSmoothed"] = gpuMs;
					passes.push_back(pass);
				}
				rendererJson["Passes"] = passes;
				rendererJson["GpuMemoryBytes"] = stats.GpuMemoryBytes;
				result["Renderer"] = rendererJson;
			}

			const Scene* scene = context.GetActiveScene();
			result["Entities"] = scene != nullptr ? scene->GetEntityCount() : 0;

			// Section 11.4.18's two live counts, both of which belong to the running scene:
			// the edit scene has no physics system and no scripts, so in Edit they answer 0
			// and null exactly as the section says. The scene owns its physics system
			// (07-Physics.md) and the session owns the VM whose memory the runtime session
			// reports (09-Scripting.md section 9.3.1's `Used`).
			result["PhysicsBodies"] = scene != nullptr && scene->GetPhysics() != nullptr ? scene->GetPhysics()->GetBodyCount() : 0;
			const RuntimeSession* session = context.GetSession();
			if (session != nullptr)
			{
				result["LuaMemoryKB"] = static_cast<int64_t>(session->GetScriptMemoryBytes() / 1024ull);
			}
			else
			{
				result["LuaMemoryKB"] = nullptr;
			}

			uint32_t loaded = 0;
			if (const EditorAssetManager* assets = context.GetAssetManager(); assets != nullptr)
			{
				for (const auto& [handle, metadata] : assets->GetAllMetadata())
				{
					if (assets->IsAssetLoaded(handle)) ++loaded;
				}
			}
			result["AssetsLoaded"] = loaded;
			// The live jobs: what is queued or running right now, not the
			// finished ones `job.list` retains.
			result["JobsRunning"] = static_cast<int64_t>(context.GetJobs().List(false).size());
			return RpcHandlerResult::Ok(std::move(result));
		}

		Json::Document ObjectSchema()
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = "object";
			schema["properties"] = Json::Document::object();
			return schema;
		}
	} // namespace

	void RegisterObservationCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		RpcCommandInfo info;

		info.Method = "log.poll";
		info.Description = "The log records after a sequence number.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Integer("After", 0, MaxInt)
								.Enum("MinLevel", LogLevelNames())
								.Add("Tags", Schema::List(Schema::String()))
								.Integer("Limit", 1, 5000)
								.Build();
		info.Example = Json::Document::object();
		info.Example["MinLevel"] = "Warn";
		Json::Document recordSchema = ObjectSchema();
		recordSchema["properties"]["Records"] = Schema::List(Schema::FreeFormObject());
		recordSchema["properties"]["Next"] = Schema::Integer(0, MaxInt);
		recordSchema["properties"]["Dropped"] = Schema::Boolean();
		info.ResultSchema = recordSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return LogPoll(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "log.clear";
		info.Description = "Hides older records from the Console panel. The log itself is untouched.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document clearedSchema = ObjectSchema();
		clearedSchema["properties"]["Seq"] = Schema::Integer(0, MaxInt);
		info.ResultSchema = clearedSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return LogClear(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "events.poll";
		info.Description = "The editor events after a sequence number.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Integer("After", 0, MaxInt)
								.Add("Types", Schema::List(Schema::Enum(EventTypeNames())))
								.Integer("Limit", 1, 5000)
								.Build();
		info.Example = Json::Document::object();
		Json::Document eventsSchema = ObjectSchema();
		eventsSchema["properties"]["Events"] = Schema::List(Schema::FreeFormObject());
		eventsSchema["properties"]["Next"] = Schema::Integer(0, MaxInt);
		eventsSchema["properties"]["Dropped"] = Schema::Boolean();
		info.ResultSchema = eventsSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return EventsPoll(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "stats.get";
		info.Description = "The frame time, the renderer's counts and what the editor holds.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document statsSchema = ObjectSchema();
		statsSchema["properties"]["Frame"] = Schema::Integer(0, MaxInt);
		statsSchema["properties"]["FrameTimeMs"] = Schema::Number(0.0, 1e9);
		statsSchema["properties"]["Fps"] = Schema::Number(0.0, 1e9);
		statsSchema["properties"]["Renderer"] = Schema::Nullable(Schema::FreeFormObject());
		statsSchema["properties"]["Entities"] = Schema::Integer(0, MaxInt);
		statsSchema["properties"]["PhysicsBodies"] = Schema::Integer(0, MaxInt);
		statsSchema["properties"]["LuaMemoryKB"] = Schema::Nullable(Schema::Integer(0, MaxInt));
		statsSchema["properties"]["AssetsLoaded"] = Schema::Integer(0, MaxInt);
		statsSchema["properties"]["JobsRunning"] = Schema::Integer(0, MaxInt);
		info.ResultSchema = statsSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return StatsGet(layer, params); });
	}
} // namespace Basalt::Editor
