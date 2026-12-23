#include "EditorSettings.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

namespace Basalt
{
	void EditorSettings::Clamp()
	{
		FontSize = std::clamp(FontSize, 10, 24);
		// 0 disables the autosave; anything else is an interval.
		AutosaveIntervalSeconds = AutosaveIntervalSeconds == 0 ? 0 : std::clamp(AutosaveIntervalSeconds, 30, 3600);

		Gizmo.TranslateSnap = std::clamp(Gizmo.TranslateSnap, 0.001f, 100.0f);
		Gizmo.RotateSnap = std::clamp(Gizmo.RotateSnap, 0.1f, 180.0f);
		Gizmo.ScaleSnap = std::clamp(Gizmo.ScaleSnap, 0.001f, 10.0f);

		Camera.FlySpeed = std::clamp(Camera.FlySpeed, 0.1f, 200.0f);
		Camera.FieldOfView = std::clamp(Camera.FieldOfView, 10.0f, 120.0f);

		Viewport.ExposureEvOffset = std::clamp(Viewport.ExposureEvOffset, -5.0f, 5.0f);
	}

	Json::Document EditorSettings::ToJson() const
	{
		Json::Document gizmo = Json::Document::object();
		gizmo["Mode"] = std::string(Reflection::EnumName(Gizmo.Mode));
		gizmo["LocalSpace"] = Gizmo.LocalSpace;
		gizmo["SnapEnabled"] = Gizmo.SnapEnabled;
		gizmo["TranslateSnap"] = Json::FromFloat(Gizmo.TranslateSnap);
		gizmo["RotateSnap"] = Json::FromFloat(Gizmo.RotateSnap);
		gizmo["ScaleSnap"] = Json::FromFloat(Gizmo.ScaleSnap);

		Json::Document camera = Json::Document::object();
		camera["FlySpeed"] = Json::FromFloat(Camera.FlySpeed);
		camera["BoostMultiplier"] = Json::FromFloat(Camera.BoostMultiplier);
		camera["LookSensitivity"] = Json::FromFloat(Camera.LookSensitivity);
		camera["OrbitSensitivity"] = Json::FromFloat(Camera.OrbitSensitivity);
		camera["FieldOfView"] = Json::FromFloat(Camera.FieldOfView);

		Json::Document viewport = Json::Document::object();
		viewport["ExposureMode"] = std::string(Reflection::EnumName(Viewport.Exposure));
		viewport["ExposureEvOffset"] = Json::FromFloat(Viewport.ExposureEvOffset);

		Json::Document document = Json::Document::object();
		document["Format"] = Format;
		document["Version"] = FormatVersion;
		document["FontSize"] = FontSize;
		document["AutosaveIntervalSeconds"] = AutosaveIntervalSeconds;
		document["ClearConsoleOnPlay"] = ClearConsoleOnPlay;
		document["ExternalScriptEditor"] = ExternalScriptEditor;
		document["ShowGrid"] = ShowGrid;
		document["ShowIcons"] = ShowIcons;
		document["ShowColliders"] = ShowColliders;
		document["ShowEditorOverlaysInPlay"] = ShowEditorOverlaysInPlay;
		document["Gizmo"] = std::move(gizmo);
		document["Viewport"] = std::move(viewport);
		document["Camera"] = std::move(camera);
		return document;
	}

	namespace
	{
		// Section 10.7.1's file is read field by field: a key it does not hold keeps the
		// default, so a file an older editor wrote still opens, and a value outside a
		// range is clamped at the end rather than rejected -- the alternative is an editor
		// that will not start.
		Result<void> ReadInto(const Json::Document& object, std::string_view key, int& field)
		{
			const Json::Document* value = Json::FindMember(object, key);
			if (value == nullptr) return {};
			const Result<int32_t> read = Json::ToInt32(*value, key);
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			field = read.GetValue();
			return {};
		}

		Result<void> ReadInto(const Json::Document& object, std::string_view key, bool& field)
		{
			const Json::Document* value = Json::FindMember(object, key);
			if (value == nullptr) return {};
			const Result<bool> read = Json::ToBool(*value, key);
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			field = read.GetValue();
			return {};
		}

		Result<void> ReadInto(const Json::Document& object, std::string_view key, float& field)
		{
			const Json::Document* value = Json::FindMember(object, key);
			if (value == nullptr) return {};
			const Result<float> read = Json::ToFloat(*value, key);
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			field = read.GetValue();
			return {};
		}

		Result<void> ReadInto(const Json::Document& object, std::string_view key, std::string& field)
		{
			const Json::Document* value = Json::FindMember(object, key);
			if (value == nullptr) return {};
			const Result<std::string> read = Json::ToString(*value, key);
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			field = read.GetValue();
			return {};
		}

		Result<void> ReadMode(const Json::Document& gizmo, GizmoMode& field)
		{
			const Json::Document* value = Json::FindMember(gizmo, "Mode");
			if (value == nullptr) return {};
			const Result<std::string> read = Json::ToString(*value, "Gizmo/Mode");
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			GizmoMode parsed = GizmoMode::Translate;
			if (!Reflection::EnumFromName(read.GetValue(), parsed))
			{
				return MakeError(ErrorCode::ValidationFailed, "Gizmo/Mode: '{}' is not a gizmo mode", read.GetValue());
			}
			field = parsed;
			return {};
		}
		Result<void> ReadExposureMode(const Json::Document& viewport, ViewExposureMode& field)
		{
			const Json::Document* value = Json::FindMember(viewport, "ExposureMode");
			if (value == nullptr) return {};
			const Result<std::string> read = Json::ToString(*value, "Viewport/ExposureMode");
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			ViewExposureMode parsed = ViewExposureMode::Auto;
			if (!Reflection::EnumFromName(read.GetValue(), parsed))
			{
				return MakeError(ErrorCode::ValidationFailed, "Viewport/ExposureMode: '{}' is not an exposure mode", read.GetValue());
			}
			field = parsed;
			return {};
		}
	} // namespace

	Result<EditorSettings> EditorSettings::FromJson(const Json::Document& document)
	{
		const Json::Document* format = Json::FindMember(document, "Format");
		if (format == nullptr) return MakeError(ErrorCode::ValidationFailed, "EditorSettings.json has no Format");
		const Result<std::string> formatName = Json::ToString(*format, "/Format");
		if (formatName.IsError()) return MakeError(formatName.GetError().Code, "{}", formatName.GetError().Message);
		if (formatName.GetValue() != Format)
		{
			return MakeError(ErrorCode::ValidationFailed, "EditorSettings.json is a {}, not editor settings", formatName.GetValue());
		}

		if (const Json::Document* version = Json::FindMember(document, "Version"); version != nullptr)
		{
			const Result<uint32_t> readVersion = Json::ToUInt32(*version, "/Version");
			if (readVersion.IsError()) return MakeError(readVersion.GetError().Code, "{}", readVersion.GetError().Message);
			if (readVersion.GetValue() > FormatVersion)
			{
				return MakeError(ErrorCode::VersionTooNew, "EditorSettings.json is version {}, this build writes {}",
					readVersion.GetValue(), FormatVersion);
			}
		}

		EditorSettings settings;
		BS_RETURN_IF_ERROR(ReadInto(document, "FontSize", settings.FontSize));
		BS_RETURN_IF_ERROR(ReadInto(document, "AutosaveIntervalSeconds", settings.AutosaveIntervalSeconds));
		BS_RETURN_IF_ERROR(ReadInto(document, "ClearConsoleOnPlay", settings.ClearConsoleOnPlay));
		BS_RETURN_IF_ERROR(ReadInto(document, "ExternalScriptEditor", settings.ExternalScriptEditor));
		BS_RETURN_IF_ERROR(ReadInto(document, "ShowGrid", settings.ShowGrid));
		BS_RETURN_IF_ERROR(ReadInto(document, "ShowIcons", settings.ShowIcons));
		BS_RETURN_IF_ERROR(ReadInto(document, "ShowColliders", settings.ShowColliders));
		BS_RETURN_IF_ERROR(ReadInto(document, "ShowEditorOverlaysInPlay", settings.ShowEditorOverlaysInPlay));

		if (const Json::Document* gizmo = Json::FindMember(document, "Gizmo"); gizmo != nullptr)
		{
			BS_RETURN_IF_ERROR(ReadMode(*gizmo, settings.Gizmo.Mode));
			BS_RETURN_IF_ERROR(ReadInto(*gizmo, "LocalSpace", settings.Gizmo.LocalSpace));
			BS_RETURN_IF_ERROR(ReadInto(*gizmo, "SnapEnabled", settings.Gizmo.SnapEnabled));
			BS_RETURN_IF_ERROR(ReadInto(*gizmo, "TranslateSnap", settings.Gizmo.TranslateSnap));
			BS_RETURN_IF_ERROR(ReadInto(*gizmo, "RotateSnap", settings.Gizmo.RotateSnap));
			BS_RETURN_IF_ERROR(ReadInto(*gizmo, "ScaleSnap", settings.Gizmo.ScaleSnap));
		}

		if (const Json::Document* viewport = Json::FindMember(document, "Viewport"); viewport != nullptr)
		{
			BS_RETURN_IF_ERROR(ReadExposureMode(*viewport, settings.Viewport.Exposure));
			BS_RETURN_IF_ERROR(ReadInto(*viewport, "ExposureEvOffset", settings.Viewport.ExposureEvOffset));
		}

		if (const Json::Document* camera = Json::FindMember(document, "Camera"); camera != nullptr)
		{
			BS_RETURN_IF_ERROR(ReadInto(*camera, "FlySpeed", settings.Camera.FlySpeed));
			BS_RETURN_IF_ERROR(ReadInto(*camera, "BoostMultiplier", settings.Camera.BoostMultiplier));
			BS_RETURN_IF_ERROR(ReadInto(*camera, "LookSensitivity", settings.Camera.LookSensitivity));
			BS_RETURN_IF_ERROR(ReadInto(*camera, "OrbitSensitivity", settings.Camera.OrbitSensitivity));
			BS_RETURN_IF_ERROR(ReadInto(*camera, "FieldOfView", settings.Camera.FieldOfView));
		}

		settings.Clamp();
		return settings;
	}

	Result<EditorSettings> LoadEditorSettings(const std::filesystem::path& projectDirectory)
	{
		const std::filesystem::path path = projectDirectory / ".basalt" / "EditorSettings.json";
		if (!FileSystem::Exists(path)) return EditorSettings{};

		const Result<Json::Document> document = Json::ParseFile(path);
		if (document.IsOk())
		{
			// Not const: the value is moved out on the success path and only read on
			// the failure one, where its message explains the reset.
			Result<EditorSettings> parsed = EditorSettings::FromJson(document.GetValue());
			if (parsed.IsOk()) return parsed;

			// Section 10.7.1: an invalid file is set aside rather than deleted, so a
			// hand-edit can be looked at, and the defaults are used.
			const std::filesystem::path broken = projectDirectory / ".basalt" / "EditorSettings.json.bad";
			const Result<void> renamed = FileSystem::Move(path, broken);
			BS_CORE_WARN_TAG("Editor", "EditorSettings.json was invalid and has been reset ({})", parsed.GetError().Message);
			if (renamed.IsError())
			{
				BS_CORE_WARN_TAG("Editor", "EditorSettings.json could not be moved aside: {}", renamed.GetError().Message);
			}
			return EditorSettings{};
		}

		BS_CORE_WARN_TAG("Editor", "EditorSettings.json was invalid and has been reset ({})", document.GetError().Message);
		return EditorSettings{};
	}

	Result<void> SaveEditorSettings(const std::filesystem::path& projectDirectory, const EditorSettings& settings)
	{
		const std::filesystem::path directory = projectDirectory / ".basalt";
		if (const Result<void> created = FileSystem::CreateDirectories(directory); created.IsError())
		{
			return MakeError(created.GetError().Code, "{}", created.GetError().Message);
		}

		const Result<void> written = Json::WriteFile(directory / "EditorSettings.json", settings.ToJson());
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		return {};
	}
} // namespace Basalt
