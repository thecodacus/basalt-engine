// Autosave and crash recovery, docs/design/10-Editor.md sections 10.6.1 and 10.6.2.
//
// An autosave is two files per scene in `.basalt/autosave/`: the scene's serialised
// JSON and a sidecar record that says when it was written, by which process and for
// which scene. The scene text is produced on the main thread (only the main thread
// touches the ECS) and the two files are written by one thread-pool task, so a
// slow disk never stalls a frame.
//
// Recovery is a separate decision (10.6.2): an autosave belongs to a *previous*
// session and is newer than the scene file on disk. Nothing here deletes one
// automatically -- only Recover, Discard or `scene.recoverAutosave` do.

#pragma once

#include <Basalt/Asset/AssetTypes.h>
#include <Basalt/Core/Clock.h>
#include <Basalt/Core/Result.h>
#include <Basalt/Serialization/JsonUtils.h>

#include <cstdint>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	class Scene;
	class ThreadPool;

	namespace Editor
	{
		class EditorContext;

		// Section 10.6.1 step 3's sidecar. Field names are exact.
		struct AutosaveRecord
		{
			static constexpr const char* Format = "Autosave";
			static constexpr uint32_t FormatVersion = 1;

			// The scene's handle, or nothing for a never-saved scene.
			std::optional<AssetHandle> Scene;
			// Assets-relative scene path, empty for a never-saved scene.
			std::string ScenePath;
			// ISO 8601 UTC, second precision.
			std::string Time;
			uint64_t SessionPid = 0;
			uint64_t UndoIndex = 0;

			// Where the files this record describes live; the reader fills it in.
			std::filesystem::path Directory;

			[[nodiscard]] Json::Document ToJson() const;

			// false when the document is not an autosave record of this version.
			static bool FromJson(const Json::Document& document, AutosaveRecord& record);
		};

		class AutosaveService
		{
		public:
			// The pool and the clock are borrowed and outlive the service. The clock
			// is the autosave timer's only time source (13 section 13.2.5).
			AutosaveService(ThreadPool& pool, const IClock& clock);

			AutosaveService(const AutosaveService&) = delete;
			AutosaveService& operator=(const AutosaveService&) = delete;

			// Section 10.6.1's "when", checked once per frame (10.1.1 step 8):
			// the interval, Edit state, IsDirty and one write in flight.
			// Writes at most once per call and returns whether it asked for one.
			bool Update(EditorContext& context) const;

			// Writes one autosave now: the scene is serialised on the calling thread
			// and the files are written by a single pool task. Returns as soon as the
			// task is submitted; a failure is logged as section 10.6.1's warning.
			void WriteNow(EditorContext& context) const;

			// true once the task submitted by the last WriteNow has finished. Tests and
			// shutdown wait on this; the editor never does.
			[[nodiscard]] bool IsWriteSettled() const;

			// --- the file names of section 10.6.1 ---

			// `.basalt/autosave` of a project directory.
			[[nodiscard]] static std::filesystem::path AutosaveDirectory(const std::filesystem::path& projectDirectory);

			// The scene handle's hex, or `untitled` for a never-saved scene.
			[[nodiscard]] static std::string KeyFor(const AssetHandle& handle);

			[[nodiscard]] static std::filesystem::path SceneFile(const std::filesystem::path& directory, std::string_view key);
			[[nodiscard]] static std::filesystem::path RecordFile(const std::filesystem::path& directory, std::string_view key);

			// --- cleanup (10.6.1) ---

			// Deletes a scene's two autosave files.
			static void DeleteForKey(const std::filesystem::path& directory, std::string_view key);

			// A clean shutdown deletes the autosaves this process wrote (10.6.1).
			static void DeleteThisSession(const std::filesystem::path& directory, uint64_t sessionId);

			// --- recovery (10.6.2) ---

			// Every autosave in `directory`, readable or not skipped silently, oldest
			// first. Recovery asks FindRecoverable; Discard asks this, because work the
			// user wants gone may well belong to this session.
			[[nodiscard]] static std::vector<AutosaveRecord> ReadAll(const std::filesystem::path& directory);

			// Every autosave in `directory` that belongs to another session and is
			// newer than the scene file it describes, oldest first. A never-saved
			// scene is always recoverable.
			[[nodiscard]] static std::vector<AutosaveRecord> FindRecoverable(const std::filesystem::path& directory);

			// The key of the autosave a record describes.
			[[nodiscard]] static std::string KeyOf(const AutosaveRecord& record);

			// The scene text of one autosave, or an error naming the file.
			[[nodiscard]] static Result<std::string> ReadSceneText(const AutosaveRecord& record);

			// The record of one autosave, or an error.
			[[nodiscard]] static Result<AutosaveRecord> ReadRecord(const std::filesystem::path& directory, std::string_view key);

			[[nodiscard]] const IClock& GetClock() const { return m_Clock; }

		private:
			// Every member but the clock is touched on the main thread only: Update and
			// WriteNow are called from the editor's frame, and the pool task writes the
			// files without touching any of them.
			ThreadPool& m_Pool;
			const IClock& m_Clock;
			mutable double m_LastWriteSeconds = 0.0;
			mutable bool m_HasWritten = false;
			mutable bool m_WritePending = false;
			mutable std::shared_future<void> m_InFlightWrite;
		};
	}
}
