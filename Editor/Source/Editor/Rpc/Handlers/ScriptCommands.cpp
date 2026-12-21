// The `script` RPC namespace, Editor/Source/Editor/Rpc/Handlers/ScriptCommands.h:
// section 11.4.9's `script.create`, `script.read`, `script.write` and
// `script.validate`.
//
// A script is a text asset, so the file is written through the asset manager and the
// `.meta` carries its handle. Validation is section 4.4.8 step 5's schema parse,
// which needs no import -- so `script.write` can answer whether what it wrote is a
// valid script in the call that wrote it, and `script.validate` can check source that
// is not on disk at all.

#include "ScriptCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Project/Project.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "../ScriptingApiDoc.h"
#include "AssetRef.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scripting/ScriptProperties.h"

#include <algorithm>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.9: a script is a `.lua` file, and section 9.2.2's class name is a
		// Lua identifier. Both are checked here rather than only in the schema, because
		// the schema cannot say "ends .lua" and a class name has to be one the VM can
		// declare.
		constexpr std::string_view ClassNamePattern = "^[A-Za-z_][A-Za-z0-9_]*$";
		constexpr std::string_view ScriptExtension = ".lua";
		// Section 11.2.5's bound on a script source.
		constexpr std::uint64_t MaxSourceBytes = 4ULL * 1024 * 1024;

		Json::Document ClassNameSchema()
		{
			Json::Document schema = Schema::String();
			schema["pattern"] = ClassNamePattern;
			return schema;
		}

		// Section 11.4.9: `Path` is relative to `<Project>/Assets/` and ends `.lua`.
		Result<std::string> ScriptRelativePath(const Json::Document& params, const std::string_view param = "Path")
		{
			const std::string path = params.at(param).get<std::string>();
			if (path.size() < ScriptExtension.size() || !path.ends_with(ScriptExtension))
				return MakeError(ErrorCode::ValidationFailed, "'{}' does not end '{}'", path, ScriptExtension);
			return path;
		}

		// The class name section 9.2.2 declares: `ClassName`, or the file's stem when the
		// caller did not name one.
		Result<std::string> ClassNameOf(const Json::Document& params, const std::filesystem::path& source)
		{
			if (!params.contains("ClassName")) return FileSystem::ToUtf8(source.stem());
			const std::string name = params.at("ClassName").get<std::string>();
			// The schema already holds the pattern; this is the same rule for a caller that
			// reached the handler without it -- a batch file, or a client that skipped the
			// schema -- and it is what keeps the generated source a chunk the VM accepts.
			const auto identifierStart = [](const char character)
			{ return character == '_' || (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z'); };
			const auto identifierPart = [](const char character)
			{
				return character == '_' || (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
					(character >= '0' && character <= '9');
			};
			if (name.empty() || !identifierStart(name.front()))
				return MakeError(ErrorCode::ValidationFailed, "'{}' is not a Lua identifier", name);
			if (!std::all_of(name.begin() + 1, name.end(), identifierPart))
				return MakeError(ErrorCode::ValidationFailed, "'{}' is not a Lua identifier", name);
			return name;
		}

		// Section 11.4.9's `Template` column and 09-Scripting.md section 9.7.2. Tab
		// indentation, LF line endings and one trailing newline, as the section says.
		std::string BehaviourTemplate(std::string_view className)
		{
			const std::string name(className);
			return "local " + name + " = {\n\tProperties = {\n\t}\n}\n\nfunction " + name + ":OnCreate()\nend\n\nfunction " + name +
				":OnUpdate(dt)\nend\n\nreturn " + name + "\n";
		}

		std::string EmptyTemplate(std::string_view className)
		{
			return "local " + std::string(className) + " = {}\n\nreturn " + std::string(className) + "\n";
		}

		// Section 11.4.9's `Properties`: an object keyed by name, each entry the property
		// with its type spelled as the enumerator name. The importer's own array form
		// (04-AssetSystem.md section 4.6.2) is a blob detail; this is the shape an agent
		// reads, and it is the one the section's example shows.
		Json::Document PropertiesSchemaJson(const std::vector<ScriptPropertyDesc>& properties)
		{
			Json::Document object = Json::Document::object();
			for (const ScriptPropertyDesc& property : properties)
			{
				Json::Document entry = Json::Document::object();
				entry["Type"] = std::string(ToName(property.Type));
				entry["Default"] = property.Default;
				if (property.Min.has_value()) entry["Min"] = *property.Min;
				if (property.Max.has_value()) entry["Max"] = *property.Max;
				if (!property.EnumValues.empty()) entry["Values"] = property.EnumValues;
				if (!property.Tooltip.empty()) entry["Tooltip"] = property.Tooltip;
				object[property.Name] = std::move(entry);
			}
			return object;
		}

		// Section 11.4.9's `Errors`: a line, a column and a message. The schema parse
		// reports a line and not a column, so `Column` is 0 -- the same as `test.write`.
		Json::Document ErrorsJson(const std::vector<ScriptError>& errors)
		{
			Json::Document list = Json::Document::array();
			for (const ScriptError& error : errors)
			{
				Json::Document entry = Json::Document::object();
				entry["Line"] = error.Line;
				entry["Column"] = 0;
				entry["Message"] = error.Message;
				list.push_back(std::move(entry));
			}
			return list;
		}

		// The source path of a script asset, and whether it is one. Section 11.3.3 leaves
		// the type check to the caller, and every command here wants a script.
		Result<std::filesystem::path> ScriptPathOf(EditorContext& context, const AssetHandle asset)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");
			const AssetMetadata* metadata = assets->GetMetadata(asset);
			if (metadata == nullptr) return MakeError(ErrorCode::NotFound, "the script is not in this project");
			if (metadata->Type != AssetType::Script)
			{
				return MakeError(
					ErrorCode::ValidationFailed, "'{}' is a {} rather than a script", metadata->Path, AssetTypeToString(metadata->Type));
			}
			return assets->GetAssetsDirectory() / FileSystem::FromUtf8(metadata->Path);
		}

		// Section 9.4 step 3's reload, for a running session: the new source patches the
		// class in place, so an instance keeps the state it wrote. A session that has no
		// class from this handle does nothing, and a reload that fails leaves the old
		// class live -- which section 11.4.9 wants reported rather than answered as a
		// failed write, because the file is already what the caller asked for.
		void ReloadLiveClass(EditorContext& context, const AssetHandle asset, std::string_view relativePath, std::string_view source,
			const std::vector<ScriptPropertyDesc>& properties)
		{
			RuntimeSession* const session = context.GetSession();
			if (session == nullptr) return;
			const std::string chunkName = "@" + std::string(relativePath);
			const Result<void> reloaded = session->ReloadScript(asset, source, chunkName, properties);
			if (reloaded.IsError())
			{
				BS_CORE_WARN_TAG("Script", "the running session kept the old class of '{}': {}", relativePath, reloaded.GetError().Message);
			}
		}

		RpcHandlerResult ScriptCreate(EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			EditorAssetManager* assets = context.GetAssetManager();
			if (project == nullptr || assets == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<std::string> relative = ScriptRelativePath(params);
			if (relative.IsError()) return RpcHandlerResult::Failed(relative.GetError());

			const std::filesystem::path source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(relative.GetValue());
			const Result<std::string> className = ClassNameOf(params, source);
			if (className.IsError()) return RpcHandlerResult::Failed(className.GetError());

			const std::string templateName = params.contains("Template") ? params.at("Template").get<std::string>() : "Behaviour";
			const bool overwrite = params.contains("Overwrite") ? params.at("Overwrite").get<bool>() : false;
			if (!overwrite && std::filesystem::exists(source))
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::ValidationFailed, "'{}' already exists; pass Overwrite", relative.GetValue()));
			}

			const std::string generated =
				templateName == "Empty" ? EmptyTemplate(className.GetValue()) : BehaviourTemplate(className.GetValue());
			const Result<AssetHandle> written = assets->WriteScriptSource(relative.GetValue(), generated);
			if (written.IsError()) return RpcHandlerResult::Failed(written.GetError());

			Json::Document result = Json::Document::object();
			result["Handle"] = AssetHandleToString(written.GetValue());
			result["Path"] = relative.GetValue();
			result["Source"] = generated;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ScriptRead(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<AssetHandle> resolved = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
			if (resolved.IsError()) return RpcHandlerResult::Failed(resolved.GetError());

			const Result<std::filesystem::path> path = ScriptPathOf(context, resolved.GetValue());
			if (path.IsError()) return RpcHandlerResult::Failed(path.GetError());

			const Result<std::string> source = FileSystem::ReadText(path.GetValue());
			if (source.IsError()) return RpcHandlerResult::Failed(source.GetError());

			const AssetMetadata* metadata = assets->GetMetadata(resolved.GetValue());
			Json::Document result = Json::Document::object();
			result["Handle"] = AssetHandleToString(resolved.GetValue());
			result["Path"] = metadata != nullptr ? metadata->Path : std::string{};
			result["Source"] = source.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ScriptWrite(EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			EditorAssetManager* assets = context.GetAssetManager();
			if (project == nullptr || assets == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<std::string> relative = ScriptRelativePath(params);
			if (relative.IsError()) return RpcHandlerResult::Failed(relative.GetError());

			const std::string source = params.at("Source").get<std::string>();
			if (source.size() > MaxSourceBytes)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "Source is larger than {} bytes", MaxSourceBytes));

			// Section 11.4.9: the file is always written, and it is the validation that
			// follows which decides whether the new code goes live.
			const Result<AssetHandle> written = assets->WriteScriptSource(relative.GetValue(), source);
			if (written.IsError()) return RpcHandlerResult::Failed(written.GetError());

			// Section 4.4.8 step 5, the same parse the importer runs: a chunk with a
			// syntax error, one that fails at run time, or one that does not return a
			// class table with a valid `Properties` is reported rather than refused.
			const std::string chunkName = "@" + relative.GetValue();
			const ScriptSchemaResult schema = ParseScriptSchema(source, chunkName);
			ReloadLiveClass(context, written.GetValue(), relative.GetValue(), source, schema.Properties);

			Json::Document result = Json::Document::object();
			result["Handle"] = AssetHandleToString(written.GetValue());
			result["Path"] = relative.GetValue();
			result["Ok"] = schema.Errors.empty();
			result["Errors"] = ErrorsJson(schema.Errors);
			result["Properties"] = schema.Errors.empty() ? PropertiesSchemaJson(schema.Properties) : Json::Document();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ScriptValidate(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			// Section 11.4.9: exactly one of `Source` and `Asset`. Both, or neither, is a
			// ValidationFailed rather than a rule the caller has to guess at.
			const bool hasSource = params.contains("Source");
			const bool hasAsset = params.contains("Asset");
			if (hasSource == hasAsset)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "pass exactly one of Source or Asset"));

			std::string source;
			std::string chunkName = "=validate";
			if (hasSource)
			{
				source = params.at("Source").get<std::string>();
				if (source.size() > MaxSourceBytes)
					return RpcHandlerResult::Failed(
						MakeError(ErrorCode::ValidationFailed, "Source is larger than {} bytes", MaxSourceBytes));
			}
			else
			{
				const Result<AssetHandle> resolved = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
				if (resolved.IsError()) return RpcHandlerResult::Failed(resolved.GetError());
				const Result<std::filesystem::path> path = ScriptPathOf(context, resolved.GetValue());
				if (path.IsError()) return RpcHandlerResult::Failed(path.GetError());
				const Result<std::string> read = FileSystem::ReadText(path.GetValue());
				if (read.IsError()) return RpcHandlerResult::Failed(read.GetError());
				source = read.GetValue();
				// The chunk name an import would give it, so a syntax error's line and
				// column match the ones the console shows for the asset.
				const AssetMetadata* metadata = assets->GetMetadata(resolved.GetValue());
				if (metadata != nullptr) chunkName = "@" + metadata->Path;
			}

			const ScriptSchemaResult schema = ParseScriptSchema(source, chunkName);
			Json::Document result = Json::Document::object();
			result["Ok"] = schema.Errors.empty();
			result["Errors"] = ErrorsJson(schema.Errors);
			result["Properties"] = schema.Errors.empty() ? PropertiesSchemaJson(schema.Properties) : Json::Document();
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.9's `script.apiReference` `Module` names: the module groups of
		// 09-Scripting.md section 9.6, which are coarser than the module names the
		// registry files entries under -- section 9.6.7's Components is every component's
		// module, so it names many of them.
		//
		// NOTE (X683): a group the engine has not bound yet -- Physics, Audio, UI, Debug,
		// Renderer, Application -- has no entry, so asking for one answers with the
		// reference's header and nothing under it. That is what the registry holds, and
		// saying so beats inventing an API that is not here.
		constexpr std::string_view UnboundMarker = "(unbound)";

		struct ModuleGroup
		{
			std::string_view Group;
			std::vector<std::string_view> Modules;
		};

		const std::vector<ModuleGroup>& ModuleGroups()
		{
			static const std::vector<ModuleGroup> groups = {
				// 09-Scripting.md section 9.6.1's global names that are not a group of
				// their own: the value types, math and random.
				{ "Globals",     { "Vec2", "Vec3", "Vec4", "Color", "Quat", "Math", "Random" } },
				{ "Entity",      { "Entity" }												  },
				// Section 9.6.7 documents every reflected component, so the group is the
				// registry's component modules together.
				{ "Components",
                 { "Transform", "Name", "Tag", "Mesh", "Camera", "Text", "RigidBody", "BoxCollider", "SphereCollider", "CapsuleCollider",
						"MeshCollider", "CharacterController", "AudioSource", "AudioListener", "DirectionalLight", "PointLight",
						"SpotLight", "SkyLight", "PostProcess" }                               },
				{ "Scene",       { "Scene" }												   },
				// `Assets` is the module and `Asset` is the asset object's own members,
				// both of which section 9.6.9 documents.
				{ "Assets",      { "Assets", "Asset" }                                         },
				{ "Physics",     { UnboundMarker }                                             },
				{ "Audio",       { UnboundMarker }											 },
				{ "Input",       { "Input" }												   },
				{ "Time",        { "Time" }													},
				{ "Coroutines",  { "Coroutines" }                                              },
				{ "UI",          { UnboundMarker }											 },
				{ "Debug",       { UnboundMarker }											 },
				{ "Log",         { "Log" }													 },
				{ "Renderer",    { UnboundMarker }                                             },
				{ "Application", { UnboundMarker }                                             },
				{ "Storage",     { "Storage" }												 },
				{ "Test",        { "Test" }													},
			};
			return groups;
		}

		// The registry's module names a group is made of. A group with no entry gets a
		// name no entry carries, because an empty list means "every module".
		std::span<const std::string_view> ModulesOf(std::string_view group)
		{
			for (const ModuleGroup& candidate : ModuleGroups())
			{
				if (candidate.Group != group) continue;
				return std::span<const std::string_view>{ candidate.Modules };
			}
			// The schema rejects a name that is not a group, so this is unreachable from
			// a request; a caller that bypassed the schema gets nothing rather than
			// everything.
			static const std::vector<std::string_view> unbound{ UnboundMarker };
			return unbound;
		}

		// Section 11.4.9's `script.lint` `Diagnostics`: a path, a position, a severity
		// and a message. A syntax or schema problem is an Error; a descriptor key the
		// engine does not know is a Warning, which is what section 4.4.8 step 5 makes it.
		//
		// NOTE (X684): section 11.4.9 also describes running `lua-language-server
		// --check` when the tool is on PATH. It is not run here: no build of this
		// engine has the tool and CI has no way to install it, so a branch that parsed
		// its log would never run anywhere. `Linter` therefore says what the diagnostics
		// really are, and a machine that does have the tool is told so on the console
		// rather than left to wonder.
		bool LuaLanguageServerOnPath()
		{
			static const bool found = []
			{
				const char* const path = std::getenv("PATH");
				if (path == nullptr) return false;
				std::string_view directories{ path };
				while (!directories.empty())
				{
					const size_t separator = directories.find(':');
					const std::string_view entry = directories.substr(0, separator);
					directories = separator == std::string_view::npos ? std::string_view{} : directories.substr(separator + 1);
					if (entry.empty()) continue;
					const std::filesystem::path candidate = std::filesystem::path(entry) / FileSystem::FromUtf8("lua-language-server");
					// The no-throw overload: a `PATH` entry this process may not stat is
					// not a LuaLS installation, and a lint that threw over it would fail a
					// caller that only wanted a syntax check.
					std::error_code error;
					if (std::filesystem::exists(candidate, error)) return true;
				}
				return false;
			}();
			return found;
		}

		// Whether a metadata path names a file inside the project. A built-in lives under
		// `engine://` (section 4.9), and section 11.4.9's "all scripts" is the project's
		// own: the engine's empty script is not something an agent authors.
		bool IsProjectPath(std::string_view path)
		{
			return path.find("://") == std::string_view::npos;
		}

		// Every script in the project, in the order the registry holds them: what the
		// registry's metadata map gives, which is handle order and therefore stable.
		std::vector<std::pair<AssetHandle, std::string>> AllScripts(EditorAssetManager& assets)
		{
			std::vector<std::pair<AssetHandle, std::string>> scripts;
			for (const auto& [handle, metadata] : assets.GetAllMetadata())
			{
				if (metadata.Type != AssetType::Script) continue;
				if (!IsProjectPath(metadata.Path)) continue;
				scripts.emplace_back(handle, metadata.Path);
			}
			return scripts;
		}

		// The scripts section 11.4.9's `Asset` selects: the named one, or all of them.
		// Fails with NotFound when the name is not a script in this project.
		Result<std::vector<std::pair<AssetHandle, std::string>>> SelectedScripts(
			EditorContext& context, EditorAssetManager& assets, const Json::Document& params)
		{
			if (!params.contains("Asset")) return AllScripts(assets);
			const Result<AssetHandle> resolved = ResolveAssetRef(assets, params.at("Asset").get<std::string>(), "Asset");
			if (resolved.IsError()) return resolved.GetError();
			const Result<std::filesystem::path> path = ScriptPathOf(context, resolved.GetValue());
			if (path.IsError()) return path.GetError();
			const AssetMetadata* metadata = assets.GetMetadata(resolved.GetValue());
			if (metadata != nullptr && !IsProjectPath(metadata->Path))
				return MakeError(ErrorCode::NotFound, "'{}' is an engine asset rather than one of this project's scripts", metadata->Path);
			std::vector<std::pair<AssetHandle, std::string>> one;
			one.emplace_back(resolved.GetValue(), metadata != nullptr ? metadata->Path : std::string{});
			return one;
		}

		RpcHandlerResult ScriptLint(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<std::vector<std::pair<AssetHandle, std::string>>> selected = SelectedScripts(context, *assets, params);
			if (selected.IsError()) return RpcHandlerResult::Failed(selected.GetError());

			if (LuaLanguageServerOnPath())
				BS_CORE_WARN_TAG("Script",
					"lua-language-server is on PATH, but section 11.4.9's LuaLS pass is not implemented: the lint is syntax-only");

			Json::Document diagnostics = Json::Document::array();
			for (const auto& [handle, relativePath] : selected.GetValue())
			{
				const std::filesystem::path source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(relativePath);
				const Result<std::string> text = FileSystem::ReadText(source);
				if (text.IsError()) continue;

				// The chunk name an import would give it, so a diagnostic's line matches
				// the one the console shows for the asset.
				const ScriptSchemaResult schema = ParseScriptSchema(text.GetValue(), "@" + relativePath);
				for (const ScriptError& error : schema.Errors)
				{
					Json::Document entry = Json::Document::object();
					entry["Path"] = relativePath;
					entry["Line"] = error.Line;
					entry["Column"] = 0;
					entry["Severity"] = "Error";
					entry["Message"] = error.Message;
					diagnostics.push_back(std::move(entry));
				}
				for (const std::string& warning : schema.Warnings)
				{
					Json::Document entry = Json::Document::object();
					entry["Path"] = relativePath;
					entry["Line"] = 0;
					entry["Column"] = 0;
					entry["Severity"] = "Warning";
					entry["Message"] = warning;
					diagnostics.push_back(std::move(entry));
				}
			}

			Json::Document result = Json::Document::object();
			result["Linter"] = "Syntax";
			result["Diagnostics"] = std::move(diagnostics);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ScriptReload(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<std::vector<std::pair<AssetHandle, std::string>>> selected = SelectedScripts(context, *assets, params);
			if (selected.IsError()) return RpcHandlerResult::Failed(selected.GetError());

			// Section 11.4.9: the hot-reload flow of 09-Scripting.md section 9.4, forced.
			// A script that does not parse keeps the code that is live -- the section says
			// the previous code stays -- and its errors come back with the path they
			// belong to. Everything that parses is reloaded into the running session and
			// re-imported, so the asset holds the source the file has.
			Json::Document reloaded = Json::Document::array();
			Json::Document errors = Json::Document::array();
			for (const auto& [handle, relativePath] : selected.GetValue())
			{
				const std::filesystem::path source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(relativePath);
				const Result<std::string> text = FileSystem::ReadText(source);
				if (text.IsError())
				{
					Json::Document entry = Json::Document::object();
					entry["Path"] = relativePath;
					entry["Line"] = 0;
					entry["Message"] = text.GetError().Message;
					errors.push_back(std::move(entry));
					continue;
				}

				const ScriptSchemaResult schema = ParseScriptSchema(text.GetValue(), "@" + relativePath);
				if (!schema.Errors.empty())
				{
					for (const ScriptError& error : schema.Errors)
					{
						Json::Document entry = Json::Document::object();
						entry["Path"] = relativePath;
						entry["Line"] = error.Line;
						entry["Message"] = error.Message;
						errors.push_back(std::move(entry));
					}
					continue;
				}

				ReloadLiveClass(context, handle, relativePath, text.GetValue(), schema.Properties);
				assets->Reimport(handle, Json::Document::object());
				reloaded.push_back(relativePath);
			}

			Json::Document result = Json::Document::object();
			result["Reloaded"] = std::move(reloaded);
			result["Errors"] = std::move(errors);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ScriptApiReference(EditorContext& /*context*/, const Json::Document& params)
		{
			// Section 11.4.9: no flags, and it needs no project -- the registry describes
			// the engine's bindings, not the open project's scripts.
			Json::Document result = Json::Document::object();
			if (!params.contains("Module"))
			{
				// No `Module` means every module, which is an empty selection rather than
				// a group of none.
				result["Markdown"] = BuildScriptingApiMarkdown();
				return RpcHandlerResult::Ok(std::move(result));
			}

			result["Markdown"] = BuildScriptingApiMarkdown(ModulesOf(params.at("Module").get<std::string>()));
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterScriptCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;

		info.Method = "script.create";
		info.Description = "Writes a new Lua script from a template, with a .meta and a fresh handle.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Path", Schema::AssetsPath(), true)
								.Enum("Template", { "Behaviour", "Empty" })
								.Add("ClassName", ClassNameSchema())
								.Boolean("Overwrite")
								.Build();
		info.Example = Json::Document::object();
		info.Example["Path"] = "Scripts/Board.lua";
		Json::Document createSchema = Json::Document::object();
		createSchema["properties"]["Handle"] = Schema::Uuid();
		createSchema["properties"]["Path"] = Schema::String();
		createSchema["properties"]["Source"] = Schema::String();
		info.ResultSchema = std::move(createSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptCreate(context, params); });

		info = RpcCommandInfo{};
		info.Method = "script.read";
		info.Description = "Reads a script's source.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Scripts/Board.lua";
		Json::Document readSchema = Json::Document::object();
		readSchema["properties"]["Handle"] = Schema::Uuid();
		readSchema["properties"]["Path"] = Schema::String();
		readSchema["properties"]["Source"] = Schema::String();
		info.ResultSchema = std::move(readSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptRead(context, params); });

		info = RpcCommandInfo{};
		info.Method = "script.write";
		info.Description = "Writes a script, then says whether it is a valid one and hot reloads it into a running play session.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().AssetsPath("Path", true).String("Source", true).Build();
		info.Example = Json::Document::object();
		info.Example["Path"] = "Scripts/Spinner.lua";
		info.Example["Source"] = "local S = { Properties = { Speed = { Type = \"Float\", Default = 90 } } }\nreturn S\n";
		Json::Document writeSchema = Json::Document::object();
		Json::Document errorSchema = Json::Document::object();
		errorSchema["properties"]["Line"] = Schema::Integer(0, 1000000);
		errorSchema["properties"]["Column"] = Schema::Integer(0, 1000000);
		errorSchema["properties"]["Message"] = Schema::String();
		writeSchema["properties"]["Handle"] = Schema::Uuid();
		writeSchema["properties"]["Path"] = Schema::String();
		writeSchema["properties"]["Ok"] = Schema::Boolean();
		writeSchema["properties"]["Errors"] = Schema::List(errorSchema);
		writeSchema["properties"]["Properties"] = Schema::Nullable(Schema::FreeFormObject());
		info.ResultSchema = std::move(writeSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptWrite(context, params); });

		info = RpcCommandInfo{};
		info.Method = "script.lint";
		info.Description = "Lints a script or every script, and reports the diagnostics.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset").Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Scripts/Board.lua";
		Json::Document diagnosticSchema = Json::Document::object();
		diagnosticSchema["properties"]["Path"] = Schema::AssetsPath();
		diagnosticSchema["properties"]["Line"] = Schema::Integer(0, 1000000);
		diagnosticSchema["properties"]["Column"] = Schema::Integer(0, 1000000);
		diagnosticSchema["properties"]["Severity"] = Schema::Enum({ "Error", "Warning", "Info" });
		diagnosticSchema["properties"]["Message"] = Schema::String();
		Json::Document lintSchema = Json::Document::object();
		lintSchema["properties"]["Linter"] = Schema::Enum({ "LuaLS", "Syntax" });
		lintSchema["properties"]["Diagnostics"] = Schema::List(diagnosticSchema);
		info.ResultSchema = std::move(lintSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptLint(context, params); });

		info = RpcCommandInfo{};
		info.Method = "script.reload";
		info.Description = "Forces the hot reload of a script or of every script.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset").Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Scripts/Board.lua";
		Json::Document reloadErrorSchema = Json::Document::object();
		reloadErrorSchema["properties"]["Path"] = Schema::AssetsPath();
		reloadErrorSchema["properties"]["Line"] = Schema::Integer(0, 1000000);
		reloadErrorSchema["properties"]["Message"] = Schema::String();
		Json::Document reloadSchema = Json::Document::object();
		reloadSchema["properties"]["Reloaded"] = Schema::List(Schema::AssetsPath());
		reloadSchema["properties"]["Errors"] = Schema::List(reloadErrorSchema);
		info.ResultSchema = std::move(reloadSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptReload(context, params); });

		info = RpcCommandInfo{};
		info.Method = "script.apiReference";
		info.Description = "The generated scripting API reference, whole or for one module group.";
		info.Flags = static_cast<RpcCommandFlags>(0);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Enum("Module",
									{ "Globals", "Entity", "Components", "Scene", "Assets", "Physics", "Audio", "Input", "Time",
										"Coroutines", "UI", "Debug", "Log", "Renderer", "Application", "Storage", "Test" })
								.Build();
		info.Example = Json::Document::object();
		info.Example["Module"] = "Input";
		Json::Document apiSchema = Json::Document::object();
		apiSchema["properties"]["Markdown"] = Schema::String();
		info.ResultSchema = std::move(apiSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptApiReference(context, params); });

		info = RpcCommandInfo{};
		info.Method = "script.validate";
		info.Description = "Checks a script's source or an existing script without writing or reloading anything.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().String("Source").Asset("Asset").Build();
		info.Example = Json::Document::object();
		info.Example["Source"] = "local S = {\nreturn S";
		Json::Document validateSchema = Json::Document::object();
		validateSchema["properties"]["Ok"] = Schema::Boolean();
		validateSchema["properties"]["Errors"] = Schema::List(errorSchema);
		validateSchema["properties"]["Properties"] = Schema::Nullable(Schema::FreeFormObject());
		info.ResultSchema = std::move(validateSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return ScriptValidate(context, params); });
	}
} // namespace Basalt::Editor
