// The `engine.*` commands, Editor/Source/Editor/Rpc/Handlers/EngineCommands.h.

#include "EngineCommands.h"

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/PlaySession.h"
#include "Editor/Project/Project.h"
#include "Editor/Rpc/AgentCommandsDoc.h"
#include "Editor/Rpc/CommandRegistry.h"
#include "Editor/Rpc/RpcDispatcher.h"
#include "Editor/Rpc/RpcProtocol.h"
#include "Editor/Rpc/SchemaBuilder.h"
#include "Editor/Rpc/ScriptingApiDoc.h"

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.3.6's legend. The name an agent sees is the one the table
		// spells, not the letter, because the letters are a printing shortcut.
		const std::pair<RpcCommandFlag, const char*> FlagNames[] = {
			{ RpcCommandFlag::Mutating,             "Mutating"             },
			{ RpcCommandFlag::Undoable,             "Undoable"             },
			{ RpcCommandFlag::RequiresProject,      "RequiresProject"      },
			{ RpcCommandFlag::EditOnly,             "EditOnly"             },
			{ RpcCommandFlag::RequiresPlay,         "RequiresPlay"         },
			{ RpcCommandFlag::FrameSpanning,        "FrameSpanning"        },
			{ RpcCommandFlag::ReturnsJob,           "ReturnsJob"           },
			{ RpcCommandFlag::AllowedInAtomicBatch, "AllowedInAtomicBatch" },
		};

		Json::Document FlagNamesFor(RpcCommandFlags flags)
		{
			Json::Document document = Json::Document::array();
			for (const auto& [flag, name] : FlagNames)
			{
				if (HasFlag(flags, flag)) document.push_back(name);
			}
			return document;
		}

		RpcHandlerResult ListCommands(EditorContext& context, const Json::Document& params)
		{
			const std::string nameSpace =
				params.contains("Namespace") && params["Namespace"].is_string() ? params["Namespace"].get<std::string>() : std::string();
			const bool includeSchemas =
				!params.contains("IncludeSchemas") || !params["IncludeSchemas"].is_boolean() || params["IncludeSchemas"].get<bool>();

			CommandRegistry* registry = context.GetCommandRegistry();
			if (registry == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "the editor has no command registry"));

			Json::Document commands = Json::Document::array();
			// The registry is ordered by method, so this comes out sorted without a
			// second sort (section 11.2.1's List).
			for (const RpcCommandInfo* info : registry->List(nameSpace))
			{
				Json::Document entry = Json::Document::object();
				entry["Method"] = info->Method;
				entry["Description"] = info->Description;
				entry["Flags"] = FlagNamesFor(info->Flags);
				if (includeSchemas)
				{
					entry["ParamsSchema"] = info->ParamsSchema;
					entry["ResultSchema"] = info->ResultSchema;
				}
				commands.push_back(std::move(entry));
			}

			Json::Document result = Json::Document::object();
			result["Commands"] = std::move(commands);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.1's BuildConfig. The editor is never built as Dist, so that
		// branch exists only so the answer is never empty.
		std::string_view BuildConfigName()
		{
#if BS_DEBUG
			return "Debug";
#elif BS_RELEASE
			return "Release";
#else
			return "Dist";
#endif
		}

		// `{ Name, Path }`, or null with no project open -- which is what an agent
		// that has not opened one yet is looking at.
		Json::Document ProjectJson(const EditorContext& context)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return Json::Document();
			Json::Document document = Json::Document::object();
			document["Name"] = project->GetName();
			document["Path"] = FileSystem::ToUtf8(project->GetFilePath());
			return document;
		}

		// Section 6.2.1's GpuInfo as engine.info reports it, and null under
		// --null-gpu: an agent that cannot see it has no GPU has to be told so.
		Json::Document GpuJson(const GraphicsDevice* device)
		{
			if (device == nullptr) return Json::Document();
			const GpuInfo& info = device->GetGpuInfo();
			Json::Document document = Json::Document::object();
			document["Name"] = info.Name;
			document["VendorID"] = info.VendorID;
			document["DriverVersion"] = info.DriverVersion;
			// Vulkan packs the version as MAJOR * 1000000 + MINOR * 1000 + PATCH; the
			// dotted string is what an agent prints in a bug report.
			document["ApiVersion"] =
				fmt::format("{}.{}.{}", info.ApiVersion / 1'000'000U, (info.ApiVersion / 1'000U) % 1'000U, info.ApiVersion % 1'000U);
			return document;
		}

		RpcHandlerResult EngineInfo(EditorContext& context, const Json::Document& params)
		{
			(void)params;
			const Application& application = Application::Get();
			Json::Document result = Json::Document::object();
			result["EngineVersion"] = EngineVersionString;
			result["ProtocolVersion"] = RpcProtocolVersion;
			result["BuildConfig"] = std::string(BuildConfigName());
			result["Platform"] = PlatformUtils::GetPlatformName();
			result["Headless"] = application.GetSpecification().Headless;
			result["NullGpu"] = application.GetSpecification().NullGpu;
			result["Gpu"] = GpuJson(context.GetDevice());
			result["Project"] = ProjectJson(context);
			result["PlayState"] = std::string(PlayStateToString(context.GetPlayState()));
			result["Frame"] = application.GetFrameIndex();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EnginePing(EditorContext& context, const Json::Document& params)
		{
			(void)context;
			(void)params;
			Json::Document result = Json::Document::object();
			result["Frame"] = Application::Get().GetFrameIndex();
			// Millisecond resolution: a ping that a caller measures has to resolve
			// better than the second its own round trip may take.
			result["Time"] = FormatUtcTime(std::chrono::system_clock::now(), true);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.1's engine.docs. Two of the three answers are rendered from the
		// registries of the editor that is answering, so they cannot be a version behind;
		// the third is the one file staged beside the editor's own resources.
		constexpr const char* AgentGuideVirtualPath = "engine://Resources/Editor/Docs/AgentGuide.md";

		std::string ReadAgentGuide(const EditorContext& context)
		{
			const VirtualFileSystem* fileSystem = context.GetFileSystem();
			if (fileSystem == nullptr) return std::string();
			const Result<std::string> text = fileSystem->ReadText(AgentGuideVirtualPath);
			return text.IsOk() ? text.GetValue() : std::string();
		}

		RpcHandlerResult EngineDocs(EditorContext& context, const Json::Document& params)
		{
			const std::string name = params.at("Name").get<std::string>();

			if (name == "AgentGuide")
			{
				const std::string markdown = ReadAgentGuide(context);
				if (markdown.empty())
				{
					return RpcHandlerResult::Failed(
						MakeError(ErrorCode::NotFound, "{} is not installed beside this editor", AgentGuideVirtualPath));
				}
				Json::Document result = Json::Document::object();
				result["Markdown"] = markdown;
				return RpcHandlerResult::Ok(std::move(result));
			}

			if (name == "ScriptingAPI")
			{
				Json::Document result = Json::Document::object();
				result["Markdown"] = BuildScriptingApiMarkdown();
				return RpcHandlerResult::Ok(std::move(result));
			}

			// AgentCommands: this editor's registry, not the committed file.
			CommandRegistry* registry = context.GetCommandRegistry();
			if (registry == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "the editor has no command registry"));

			Json::Document result = Json::Document::object();
			result["Markdown"] = BuildAgentCommandsMarkdown(*registry, EngineVersionString);
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterEngineCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "engine.listCommands";
		info.Description = "Lists every command this build registered, with its parameters schema.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().String("Namespace").Boolean("IncludeSchemas").Build();
		info.Example = Json::Document::object();
		info.Example["Namespace"] = "selection";
		info.Example["IncludeSchemas"] = false;

		Json::Document entries = Json::Document::object();
		entries["type"] = "object";
		info.ResultSchema = ResultSchemaBuilder().Add("Commands", Schema::List(std::move(entries))).Build();
		registry.Register(std::move(info), &ListCommands);

		info = RpcCommandInfo{};
		info.Method = "engine.info";
		info.Description = "What this editor is: versions, platform, GPU, open project and play state.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document resultSchema = Json::Document::object();
		resultSchema["type"] = "object";
		resultSchema["properties"] = Json::Document::object();
		resultSchema["properties"]["EngineVersion"] = Schema::String();
		resultSchema["properties"]["ProtocolVersion"] = Schema::Integer(0, 255);
		resultSchema["properties"]["BuildConfig"] = Schema::Enum({ "Debug", "Release", "Dist" });
		resultSchema["properties"]["Platform"] = Schema::Enum({ "Windows", "macOS", "Linux" });
		resultSchema["properties"]["Headless"] = Schema::Boolean();
		resultSchema["properties"]["NullGpu"] = Schema::Boolean();
		resultSchema["properties"]["Gpu"] = Schema::FreeFormObject();
		resultSchema["properties"]["Project"] = Schema::FreeFormObject();
		resultSchema["properties"]["PlayState"] = Schema::Enum({ "Edit", "Playing", "Paused" });
		resultSchema["properties"]["Frame"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		info.ResultSchema = std::move(resultSchema);
		registry.Register(info, &EngineInfo);

		info = RpcCommandInfo{};
		info.Method = "engine.ping";
		info.Description = "Proves the server answers, and reports the frame it answered on.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		info.ResultSchema = ResultSchemaBuilder()
								.Add("Frame", Schema::Integer(0, std::numeric_limits<std::int64_t>::max()))
								.Add("Time", Schema::String())
								.Build();
		registry.Register(std::move(info), &EnginePing);

		info = RpcCommandInfo{};
		info.Method = "engine.docs";
		info.Description = "One of the engine's agent documents, as markdown.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().Enum("Name", { "AgentGuide", "ScriptingAPI", "AgentCommands" }, true).Build();
		info.Example = Json::Document::object();
		info.Example["Name"] = "AgentGuide";
		info.ResultSchema = ResultSchemaBuilder().Add("Markdown", Schema::String()).Build();
		registry.Register(std::move(info), &EngineDocs);
	} // namespace RegisterEngineCommands
} // namespace Basalt::Editor
