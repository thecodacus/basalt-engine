#include "Basalt/Project/GameManifest.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Reflection/EnumTraits.h"

#include <format>

namespace Basalt
{
	namespace
	{
		std::string Describe(const Json::Document& value)
		{
			if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
			if (value.is_number_integer()) return std::to_string(value.get<int64_t>());
			if (value.is_number_float()) return std::format("{:g}", value.get<double>());
			if (value.is_string()) return value.get<std::string>();
			return value.type_name();
		}

		const Json::Document* FindMember(const Json::Document& object, std::string_view key)
		{
			if (!object.is_object()) return nullptr;
			const auto member = object.find(std::string(key));
			return member == object.end() ? nullptr : &*member;
		}

		// Reads one section of a manifest and keeps the first problem it finds.
		//
		// Every getter returns the documented default when its key is absent and
		// records a problem when the key is there with the wrong type, so the
		// reading code stays a flat list of the section's rules rather than a
		// chain of early returns. 10-Editor.md section 10.2.2's rule is the reason:
		// a value outside its range is refused, never clamped.
		class SectionReader
		{
		public:
			SectionReader(std::string prefix, const Json::Document& object, std::string& error)
				: m_Prefix(std::move(prefix)),
				  m_Object(object),
				  m_Error(error)
			{
			}

			bool HasProblems() const { return !m_Error.empty(); }

			// The key must be present.
			bool Require(std::string_view key)
			{
				const Json::Document* member = Find(m_Object, key);
				if (member == nullptr) Record(std::format("'{}' is missing", Path(key)));
				return member != nullptr;
			}

			std::string String(std::string_view key, std::string fallback)
			{
				const Json::Document* member = Find(m_Object, key);
				if (member == nullptr) return fallback;
				if (!member->is_string())
				{
					Record(std::format("'{}' must be a string but is {}", Path(key), Describe(*member)));
					return fallback;
				}
				return member->get<std::string>();
			}

			int64_t Int(std::string_view key, int64_t fallback)
			{
				const Json::Document* member = Find(m_Object, key);
				if (member == nullptr) return fallback;
				if (!member->is_number_integer())
				{
					Record(std::format("'{}' must be an integer but is {}", Path(key), Describe(*member)));
					return fallback;
				}
				return member->get<int64_t>();
			}

			double Number(std::string_view key, double fallback)
			{
				const Json::Document* member = Find(m_Object, key);
				if (member == nullptr) return fallback;
				if (!member->is_number())
				{
					Record(std::format("'{}' must be a number but is {}", Path(key), Describe(*member)));
					return fallback;
				}
				return member->get<double>();
			}

			bool Bool(std::string_view key, bool fallback)
			{
				const Json::Document* member = Find(m_Object, key);
				if (member == nullptr) return fallback;
				if (!member->is_boolean())
				{
					Record(std::format("'{}' must be a boolean but is {}", Path(key), Describe(*member)));
					return fallback;
				}
				return member->get<bool>();
			}

			// An integer in an inclusive range, returned as the type the setting
			// uses.
			uint32_t UInt(std::string_view key, uint32_t fallback, uint32_t low, uint32_t high)
			{
				const int64_t value = Int(key, fallback);
				if (HasProblems()) return fallback;
				if (value < low || value > high)
				{
					Record(std::format("'{}' is {} but must be in [{}, {}]", Path(key), value, low, high));
					return fallback;
				}
				return static_cast<uint32_t>(value);
			}

			void CheckRange(std::string_view key, double value, double low, double high)
			{
				if (HasProblems()) return;
				if (value < low || value > high) Record(std::format("'{}' is {} but must be in [{}, {}]", Path(key), value, low, high));
			}

			void CheckOneOf(std::string_view key, std::string_view value, std::initializer_list<std::string_view> allowed)
			{
				if (HasProblems()) return;
				for (const std::string_view candidate : allowed)
					if (candidate == value) return;
				std::string options;
				for (const std::string_view candidate : allowed)
					options += (options.empty() ? "" : ", ") + std::string(candidate);
				Record(std::format("'{}' is '{}' but must be one of {}", Path(key), value, options));
			}

		private:
			static const Json::Document* Find(const Json::Document& object, std::string_view key)
			{
				if (!object.is_object()) return nullptr;
				// `find` rather than `operator[]`: nlohmann asserts on a missing key
				// of a const object, and a manifest without a key is the normal case.
				const auto member = object.find(std::string(key));
				return member == object.end() ? nullptr : &*member;
			}

			std::string Path(std::string_view key) const { return m_Prefix.empty() ? std::string(key) : m_Prefix + "." + std::string(key); }

			void Record(std::string message)
			{
				// The first problem only: a manifest with three bad keys is not
				// three times as broken, and the author fixes them one at a time.
				if (m_Error.empty()) m_Error = std::move(message);
			}

			std::string m_Prefix;
			const Json::Document& m_Object;
			std::string& m_Error;
		};

		// A layer name of 07-Physics.md section 7.9: `^[A-Za-z0-9_]{1,32}$`.
		bool IsLayerName(std::string_view name)
		{
			if (name.empty() || name.size() > 32) return false;
			for (const char character : name)
			{
				const bool isLetter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
				const bool isDigit = character >= '0' && character <= '9';
				if (!isLetter && !isDigit && character != '_') return false;
			}
			return true;
		}

		// `title` is the project name, which the `Title` default is taken from.
		Result<GameWindowSettings> ReadWindow(const Json::Document& section, std::string_view title, std::string& error)
		{
			constexpr std::string_view prefix = "Window";
			SectionReader reader(std::string(prefix), section, error);

			GameWindowSettings window;
			window.Title = reader.String("Title", std::string(title));
			if (!reader.HasProblems() && (window.Title.empty() || window.Title.size() > 128))
				error = std::format("'{}.Title' must be 1 to 128 characters", prefix);
			window.Width = reader.UInt("Width", window.Width, 320, 7680);
			window.Height = reader.UInt("Height", window.Height, 240, 4320);
			window.Fullscreen = reader.Bool("Fullscreen", window.Fullscreen);
			window.Resizable = reader.Bool("Resizable", window.Resizable);

			if (reader.HasProblems()) return Result<GameWindowSettings>(MakeError(ErrorCode::ValidationFailed, "{}", error));
			return window;
		}

		Result<GamePhysicsSettings> ReadPhysics(const Json::Document& section, std::string& error)
		{
			SectionReader reader("Physics", section, error);
			GamePhysicsSettings physics;

			// The gravity triple is one array in the manifest, so its elements are
			// checked through the array's own path rather than the dotted one.
			const Json::Document* gravityArray = FindMember(section, "Gravity");
			if (gravityArray != nullptr)
			{
				if (!gravityArray->is_array() || gravityArray->size() != 3)
					error = std::format("'Physics.Gravity' must be an array of three numbers but is {}", Describe(*gravityArray));
				else
				{
					glm::vec3 gravity{ 0.0f, -9.81f, 0.0f };
					bool wellFormed = true;
					for (int axis = 0; axis < 3; ++axis)
					{
						const Json::Document& element = (*gravityArray)[static_cast<size_t>(axis)];
						if (!element.is_number())
						{
							error = std::format("'Physics.Gravity[{}]' must be a number but is {}", axis, Describe(element));
							wellFormed = false;
							break;
						}
						const double component = element.get<double>();
						if (component < -1000.0 || component > 1000.0)
						{
							error = std::format("'Physics.Gravity[{}]' is {} but must be in [-1000, 1000]", axis, component);
							wellFormed = false;
							break;
						}
						gravity[axis] = static_cast<float>(component);
					}
					if (wellFormed) physics.Gravity = gravity;
				}
			}

			physics.FixedRate = reader.UInt("FixedRate", physics.FixedRate, 30, 240);
			physics.MaxFixedStepsPerFrame = reader.UInt("MaxFixedStepsPerFrame", physics.MaxFixedStepsPerFrame, 1, 16);
			physics.MaxBodies = reader.UInt("MaxBodies", physics.MaxBodies, 1024, 1048576);
			physics.MaxBodyPairs = reader.UInt("MaxBodyPairs", physics.MaxBodyPairs, 1024, 1048576);
			physics.MaxContactConstraints = reader.UInt("MaxContactConstraints", physics.MaxContactConstraints, 1024, 1048576);
			physics.TempAllocatorMB = reader.UInt("TempAllocatorMB", physics.TempAllocatorMB, 4, 512);

			const int64_t workers = reader.Int("WorkerThreads", physics.WorkerThreads);
			if (!reader.HasProblems() && workers != -1 && (workers < 1 || workers > 64))
				error = std::format("'Physics.WorkerThreads' is {} but must be -1 or in [1, 64]", workers);
			else
				physics.WorkerThreads = static_cast<int32_t>(workers);

			if (FindMember(section, "Layers") != nullptr)
			{
				const Json::Document* layers = FindMember(section, "Layers");
				if (!layers->is_array())
					error = std::format("'Physics.Layers' must be an array but is {}", Describe(*layers));
				else if (layers->size() < 2 || layers->size() > 16)
					error = std::format("'Physics.Layers' must have 2 to 16 entries but has {}", layers->size());
				else
				{
					std::vector<std::string> names;
					bool wellFormed = true;
					for (const auto& entry : *layers)
					{
						if (!entry.is_string())
						{
							error = std::format("'Physics.Layers' must contain strings but has {}", Describe(entry));
							wellFormed = false;
							break;
						}
						const std::string layer = entry.get<std::string>();
						if (!IsLayerName(layer))
						{
							error = std::format("'Physics.Layers' entry '{}' is not [A-Za-z0-9_]{{1,32}}", layer);
							wellFormed = false;
							break;
						}
						if (std::find(names.begin(), names.end(), layer) != names.end())
						{
							error = std::format("'Physics.Layers' repeats '{}'", layer);
							wellFormed = false;
							break;
						}
						names.push_back(layer);
					}
					// `Default` and `Static` are always first (07-Physics.md §7.9).
					if (wellFormed && (names.empty() || names[0] != "Default" || (names.size() < 2 || names[1] != "Static")))
						error = "'Physics.Layers' must start with \"Default\", \"Static\"";
					if (wellFormed) physics.Layers = std::move(names);
				}
			}

			if (FindMember(section, "Collisions") != nullptr)
			{
				const Json::Document* collisions = FindMember(section, "Collisions");
				if (!collisions->is_object())
					error = std::format("'Physics.Collisions' must be an object but is {}", Describe(*collisions));
				else
					physics.Collisions = *collisions;
			}

			if (reader.HasProblems() || !error.empty())
				return Result<GamePhysicsSettings>(MakeError(ErrorCode::ValidationFailed, "{}", error));
			return physics;
		}

		Result<GameRenderingSettings> ReadRendering(const Json::Document& section, std::string& error)
		{
			SectionReader reader("Rendering", section, error);
			GameRenderingSettings rendering;
			rendering.Quality = reader.String("Quality", rendering.Quality);
			reader.CheckOneOf("Quality", rendering.Quality, { "Low", "Medium", "High", "Ultra" });
			const double scale = reader.Number("RenderScale", rendering.RenderScale);
			reader.CheckRange("RenderScale", scale, 0.5, 2.0);
			rendering.RenderScale = static_cast<float>(scale);
			rendering.VSync = reader.Bool("VSync", rendering.VSync);
			rendering.MaxShadowedPointLights = reader.UInt("MaxShadowedPointLights", rendering.MaxShadowedPointLights, 0, 4);

			if (reader.HasProblems() || !error.empty())
				return Result<GameRenderingSettings>(MakeError(ErrorCode::ValidationFailed, "{}", error));
			return rendering;
		}

		Result<GameAudioSettings> ReadAudio(const Json::Document& section, std::string& error)
		{
			SectionReader reader("Audio", section, error);
			GameAudioSettings audio;
			const double master = reader.Number("MasterVolume", audio.MasterVolume);
			const double music = reader.Number("MusicVolume", audio.MusicVolume);
			const double effects = reader.Number("SFXVolume", audio.SFXVolume);
			reader.CheckRange("MasterVolume", master, 0.0, 1.0);
			reader.CheckRange("MusicVolume", music, 0.0, 1.0);
			reader.CheckRange("SFXVolume", effects, 0.0, 1.0);
			audio.MasterVolume = static_cast<float>(master);
			audio.MusicVolume = static_cast<float>(music);
			audio.SFXVolume = static_cast<float>(effects);
			audio.SampleRate = reader.UInt("SampleRate", audio.SampleRate, 22050, 192000);
			audio.MaxOneShotVoices = reader.UInt("MaxOneShotVoices", audio.MaxOneShotVoices, 8, 256);
			audio.MuteWhenUnfocused = reader.Bool("MuteWhenUnfocused", audio.MuteWhenUnfocused);

			if (reader.HasProblems() || !error.empty())
				return Result<GameAudioSettings>(MakeError(ErrorCode::ValidationFailed, "{}", error));
			return audio;
		}

		Result<GameScriptingSettings> ReadScripting(const Json::Document& section, std::string& error)
		{
			SectionReader reader("Scripting", section, error);
			GameScriptingSettings scripting;
			const uint32_t soft = reader.UInt("SoftMemoryLimitMB", scripting.SoftMemoryLimitMB, 64, 8192);
			const uint32_t hard = reader.UInt("HardMemoryLimitMB", scripting.HardMemoryLimitMB, 128, 16384);
			scripting.EditorTimeBudgetMs = reader.UInt("EditorTimeBudgetMs", scripting.EditorTimeBudgetMs, 100, 60000);
			const int64_t budget = reader.Int("RuntimeTimeBudgetMs", scripting.RuntimeTimeBudgetMs);
			if (!reader.HasProblems() && budget != 0 && (budget < 100 || budget > 600000))
				error = std::format("'Scripting.RuntimeTimeBudgetMs' is {} but must be 0 or in [100, 600000]", budget);

			// A hard limit below the soft one is not an error: the documented
			// remedy is soft + 128 with a Warn (12-Export.md section 12.4).
			scripting.SoftMemoryLimitMB = soft;
			scripting.HardMemoryLimitMB = hard > soft ? hard : soft + 128;
			scripting.RuntimeTimeBudgetMs = static_cast<uint32_t>(budget);

			if (reader.HasProblems() || !error.empty())
				return Result<GameScriptingSettings>(MakeError(ErrorCode::ValidationFailed, "{}", error));
			return scripting;
		}

		// An absent section is the documented default, so the section readers get
		// an empty object rather than a null pointer.
		const Json::Document& FindOrObject(const Json::Document& document, std::string_view key)
		{
			static const Json::Document empty = Json::Document::object();
			const Json::Document* member = FindMember(document, key);
			return member == nullptr ? empty : *member;
		}

		Result<std::vector<std::string>> ReadStringArray(const Json::Document& document, std::string_view path)
		{
			const Json::Document* member = FindMember(document, path);
			if (member == nullptr) return std::vector<std::string>{};
			if (!member->is_array())
				return Result<std::vector<std::string>>(
					MakeError(ErrorCode::ValidationFailed, "'{}' must be an array but is {}", path, Describe(*member)));

			std::vector<std::string> values;
			for (const auto& entry : *member)
			{
				if (!entry.is_string())
					return Result<std::vector<std::string>>(
						MakeError(ErrorCode::ValidationFailed, "'{}' must contain strings but has {}", path, Describe(entry)));
				values.push_back(entry.get<std::string>());
			}
			return values;
		}

	} // namespace

	Result<GameManifest> ParseGameManifest(std::string_view text, std::string_view sourceName)
	{
		const Result<Json::Document> parsed = Json::Parse(text, sourceName);
		if (parsed.IsError()) return Result<GameManifest>(parsed.GetError());

		const Json::Document& document = parsed.GetValue();
		std::string error;
		SectionReader reader("", document, error);

		if (!document.is_object())
			return Result<GameManifest>(
				MakeError(ErrorCode::ValidationFailed, "'{}' is not a JSON object but is {}", sourceName, Describe(document)));

		reader.Require("Format");
		const std::string format = reader.String("Format", {});
		if (!error.empty()) return Result<GameManifest>(MakeError(ErrorCode::ValidationFailed, "{}", error));
		if (format != "GameManifest")
			return Result<GameManifest>(MakeError(ErrorCode::ValidationFailed, "'Format' is '{}' but must be 'GameManifest'", format));

		// An unknown format version is refused rather than guessed at: the reader
		// knows every key of version 1, and a document with more of them is a
		// newer game the runtime cannot read.
		const int64_t version = reader.Int("Version", 1);
		if (error.empty() && version != 1) error = std::format("'Version' is {} but this runtime reads version 1", version);

		GameManifest manifest;
		if (error.empty())
		{
			reader.Require("Name");
			manifest.Name = reader.String("Name", manifest.Name);
			if (error.empty() && (manifest.Name.empty() || manifest.Name.size() > 128)) error = "'Name' must be 1 to 128 characters";

			manifest.Company = reader.String("Company", manifest.Company);
			manifest.GameVersion = reader.String("GameVersion", manifest.GameVersion);
			manifest.Identifier = reader.String("Identifier", manifest.Identifier);
			if (error.empty() && manifest.Identifier.empty()) error = "'Identifier' is missing";

			manifest.EngineVersion = reader.String("EngineVersion", manifest.EngineVersion);
			manifest.PakFormatVersion = static_cast<uint32_t>(reader.UInt("PakFormatVersion", manifest.PakFormatVersion, 1, UINT32_MAX));
			manifest.SmokeTestSeed = static_cast<uint64_t>(reader.Int("SmokeTestSeed", 1));

			manifest.StartupScene = reader.String("StartupScene", manifest.StartupScene);
			if (error.empty() && manifest.StartupScene.empty()) error = "'StartupScene' is missing";

			const Result<std::vector<std::string>> buildScenes = ReadStringArray(document, "BuildScenes");
			const Result<std::vector<std::string>> paks = ReadStringArray(document, "Paks");
			if (buildScenes.IsError())
				error = buildScenes.GetError().Message;
			else if (paks.IsError())
				error = paks.GetError().Message;
			else
			{
				manifest.BuildScenes = buildScenes.GetValue();
				manifest.Paks = paks.GetValue();
				if (manifest.BuildScenes.empty())
					error = "'BuildScenes' is empty";
				else if (manifest.Paks.empty())
					error = "'Paks' is empty";
			}

			const Json::Document* input = FindMember(document, "Input");
			if (input != nullptr)
			{
				if (!input->is_object())
					error = std::format("'Input' must be an object but is {}", Describe(*input));
				else
					manifest.Input = *input;
			}
		}

		if (error.empty())
		{
			const Result<GameWindowSettings> window = ReadWindow(FindOrObject(document, "Window"), manifest.Name, error);
			if (window.IsOk()) manifest.Window = window.GetValue();
		}
		if (error.empty())
		{
			const Result<GamePhysicsSettings> physics = ReadPhysics(FindOrObject(document, "Physics"), error);
			if (physics.IsOk()) manifest.Physics = physics.GetValue();
		}
		if (error.empty())
		{
			const Result<GameRenderingSettings> rendering = ReadRendering(FindOrObject(document, "Rendering"), error);
			if (rendering.IsOk()) manifest.Rendering = rendering.GetValue();
		}
		if (error.empty())
		{
			const Result<GameAudioSettings> audio = ReadAudio(FindOrObject(document, "Audio"), error);
			if (audio.IsOk()) manifest.Audio = audio.GetValue();
		}
		if (error.empty())
		{
			const Result<GameScriptingSettings> scripting = ReadScripting(FindOrObject(document, "Scripting"), error);
			if (scripting.IsOk()) manifest.Scripting = scripting.GetValue();
		}

		if (!error.empty()) return Result<GameManifest>(MakeError(ErrorCode::ValidationFailed, "{}", error));
		manifest.FormatVersion = static_cast<uint32_t>(version);
		return manifest;
	}

	Result<GameManifest> LoadGameManifest(const std::filesystem::path& path)
	{
		const Result<std::string> text = FileSystem::ReadText(path);
		if (text.IsError()) return Result<GameManifest>(text.GetError());
		return ParseGameManifest(text.GetValue(), FileSystem::ToUtf8(path.filename()));
	}
	FrameQuality GameRenderingSettings::Preset() const
	{
		FrameQuality quality = FrameQuality::Medium;
		// The loader has already checked the name against the four; a hand-built manifest
		// that names something else gets the section's default rather than a value out of
		// the enum's range.
		static_cast<void>(Reflection::EnumFromName(Quality, quality));
		return quality;
	}

} // namespace Basalt
