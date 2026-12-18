#include "EditorState.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <algorithm>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace Json = Basalt::Json;

	Json::Document EditorCameraSnapshot::ToJson() const
	{
		Json::Document object = Json::Document::object();
		object["Position"] = Json::FromVec3(Position);
		object["Pitch"] = Json::FromFloat(Pitch);
		object["Yaw"] = Json::FromFloat(Yaw);
		object["FocalDistance"] = Json::FromFloat(FocalDistance);
		return object;
	}

	namespace
	{
		// Section 10.7.2's file is read key by key: one it does not hold keeps the
		// default, so a session state written by an older editor still opens.
		Result<void> ReadInto(const Json::Document& object, std::string_view key, float& field)
		{
			const Json::Document* value = Json::FindMember(object, key);
			if (value == nullptr) return {};
			const Result<float> read = Json::ToFloat(*value, key);
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			field = read.GetValue();
			return {};
		}

		std::string HandleKey(AssetHandle handle)
		{
			return AssetHandleToString(handle);
		}
	} // namespace

	Result<EditorCameraSnapshot> EditorCameraSnapshot::FromJson(const Json::Document& object)
	{
		EditorCameraSnapshot snapshot;
		if (const Json::Document* position = Json::FindMember(object, "Position"))
		{
			const Result<glm::vec3> read = Json::ToVec3(*position, "Cameras/Position");
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			snapshot.Position = read.GetValue();
		}
		BS_RETURN_IF_ERROR(ReadInto(object, "Pitch", snapshot.Pitch));
		BS_RETURN_IF_ERROR(ReadInto(object, "Yaw", snapshot.Yaw));
		BS_RETURN_IF_ERROR(ReadInto(object, "FocalDistance", snapshot.FocalDistance));

		// A camera the file left pointing somewhere impossible would put the user
		// under the floor, so the ranges of 10.3.13 apply here too.
		snapshot.Pitch = std::clamp(snapshot.Pitch, -89.0F, 89.0F);
		snapshot.FocalDistance = std::clamp(snapshot.FocalDistance, 0.05F, 100000.0F);
		return snapshot;
	}

	Json::Document EditorState::ToJson() const
	{
		Json::Document cameras = Json::Document::object();
		for (const auto& [handle, snapshot] : Cameras)
		{
			cameras[HandleKey(handle)] = snapshot.ToJson();
		}

		Json::Document panels = Json::Document::object();
		for (const auto& [name, open] : OpenPanels)
		{
			panels[name] = open;
		}

		Json::Document document = Json::Document::object();
		document["Format"] = Format;
		document["Version"] = FormatVersion;
		document["LastScene"] = LastScene.IsValid() ? Json::Document(AssetHandleToString(LastScene)) : Json::Document();
		document["Cameras"] = std::move(cameras);
		document["OpenPanels"] = std::move(panels);
		document["AgentActivityClosedByUser"] = AgentActivityClosedByUser;
		document["ContentBrowserFolder"] = ContentBrowserFolder;
		return document;
	}

	Result<EditorState> EditorState::FromJson(const Json::Document& document)
	{
		const Json::Document* format = Json::FindMember(document, "Format");
		if (format == nullptr) return MakeError(ErrorCode::ValidationFailed, "EditorState.json has no Format");
		const Result<std::string> formatName = Json::ToString(*format, "/Format");
		if (formatName.IsError()) return MakeError(formatName.GetError().Code, "{}", formatName.GetError().Message);
		if (formatName.GetValue() != Format)
		{
			return MakeError(ErrorCode::ValidationFailed, "EditorState.json is a {}, not editor state", formatName.GetValue());
		}

		if (const Json::Document* version = Json::FindMember(document, "Version"); version != nullptr)
		{
			const Result<uint32_t> readVersion = Json::ToUInt32(*version, "/Version");
			if (readVersion.IsError()) return MakeError(readVersion.GetError().Code, "{}", readVersion.GetError().Message);
			if (readVersion.GetValue() > FormatVersion)
			{
				return MakeError(ErrorCode::VersionTooNew, "EditorState.json is version {}, this build writes {}", readVersion.GetValue(),
					FormatVersion);
			}
		}

		EditorState state;

		if (const Json::Document* last = Json::FindMember(document, "LastScene"); last != nullptr && !last->is_null())
		{
			const Result<UUID> read = Json::ToUUID(*last, "LastScene");
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			state.LastScene = read.GetValue();
		}

		if (const Json::Document* cameras = Json::FindMember(document, "Cameras"); cameras != nullptr && cameras->is_object())
		{
			for (const auto& [key, value] : cameras->items())
			{
				const Result<UUID> handle = UUID::FromString(key);
				if (handle.IsError())
				{
					BS_CORE_WARN_TAG("Editor", "EditorState.json ignores the camera of '{}': not a handle", key);
					continue;
				}
				const Result<EditorCameraSnapshot> snapshot = EditorCameraSnapshot::FromJson(value);
				if (snapshot.IsError())
				{
					BS_CORE_WARN_TAG("Editor", "EditorState.json ignores a camera: {}", snapshot.GetError().Message);
					continue;
				}
				state.Cameras[handle.GetValue()] = snapshot.GetValue();
			}
		}

		if (const Json::Document* panels = Json::FindMember(document, "OpenPanels"); panels != nullptr && panels->is_object())
		{
			for (const auto& [name, value] : panels->items())
			{
				if (!value.is_boolean()) continue;
				state.OpenPanels[name] = value.get<bool>();
			}
		}

		if (const Json::Document* closed = Json::FindMember(document, "AgentActivityClosedByUser");
			closed != nullptr && closed->is_boolean())
		{
			state.AgentActivityClosedByUser = closed->get<bool>();
		}

		if (const Json::Document* folder = Json::FindMember(document, "ContentBrowserFolder"); folder != nullptr)
		{
			const Result<std::string> read = Json::ToString(*folder, "ContentBrowserFolder");
			if (read.IsError()) return MakeError(read.GetError().Code, "{}", read.GetError().Message);
			state.ContentBrowserFolder = read.GetValue();
		}

		return state;
	}

	Result<EditorState> LoadEditorState(const std::filesystem::path& projectDirectory)
	{
		const std::filesystem::path path = projectDirectory / ".basalt" / "EditorState.json";
		if (!std::filesystem::exists(path)) return EditorState{};

		const Result<Json::Document> parsed = Json::ParseFile(path);
		if (parsed.IsError()) return MakeError(parsed.GetError().Code, "{}", parsed.GetError().Message);

		Result<EditorState> state = EditorState::FromJson(parsed.GetValue());
		if (state.IsError()) return MakeError(state.GetError().Code, "{}", state.GetError().Message);
		return std::move(state).GetValue();
	}

	Result<void> SaveEditorState(const std::filesystem::path& projectDirectory, const EditorState& state)
	{
		const std::filesystem::path directory = projectDirectory / ".basalt";
		if (const Result<void> created = FileSystem::CreateDirectories(directory); created.IsError())
		{
			return MakeError(created.GetError().Code, "{}", created.GetError().Message);
		}

		const Result<void> written = Json::WriteFile(directory / "EditorState.json", state.ToJson());
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		return {};
	}
} // namespace Basalt::Editor
