// The editor's session state, docs/design/10-Editor.md section 10.7.2:
// `.basalt/EditorState.json`, per project and per machine, gitignored with the
// rest of `.basalt/`. It is what makes reopening a project feel like continuing:
// the scene that was open, where the camera was and which panels were showing.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <glm/glm.hpp>

#include <filesystem>
#include <map>
#include <string>

namespace Basalt::Editor
{
	// One camera's view of one scene, as section 10.7.2's `Cameras` map holds it.
	struct EditorCameraSnapshot
	{
		static constexpr float DefaultPitch = -15.0F;
		static constexpr float DefaultYaw = 0.0F;
		static constexpr float DefaultFocalDistance = 10.0F;

		glm::vec3 Position = glm::vec3(0.0F, 3.0F, 10.0F);
		float Pitch = DefaultPitch;
		float Yaw = DefaultYaw;
		float FocalDistance = DefaultFocalDistance;

		[[nodiscard]] Json::Document ToJson() const;

		// A snapshot from a document; a missing key keeps the default, so a file an
		// older editor wrote still opens.
		[[nodiscard]] static Result<EditorCameraSnapshot> FromJson(const Json::Document& object);
	};

	struct EditorState
	{
		static constexpr const char* Format = "EditorState";
		static constexpr uint32_t FormatVersion = 1;

		// The scene that was open when the project closed, 0 when there was none.
		AssetHandle LastScene = AssetHandle(0);

		// Per scene, so switching scenes does not lose where the camera was.
		std::map<AssetHandle, EditorCameraSnapshot> Cameras;

		// By panel name, as section 10.3's View menu labels them.
		std::map<std::string, bool> OpenPanels;

		bool AgentActivityClosedByUser = false;
		std::string ContentBrowserFolder;

		[[nodiscard]] Json::Document ToJson() const;

		// Section 10.7.2: a document whose Format is not `EditorState`, one newer than
		// this build, or one that cannot be read is an error, and the caller ignores
		// the file rather than refusing to open the project.
		[[nodiscard]] static Result<EditorState> FromJson(const Json::Document& document);
	};

	// `<Project>/.basalt/EditorState.json`. A project that has never been closed with
	// this build has no file, which is not an error: the caller starts from the
	// defaults.
	[[nodiscard]] Result<EditorState> LoadEditorState(const std::filesystem::path& projectDirectory);
	[[nodiscard]] Result<void> SaveEditorState(const std::filesystem::path& projectDirectory, const EditorState& state);
} // namespace Basalt::Editor
