// SetProjectSettingsCommand, docs/design/10-Editor.md section 10.4.2.
//
// The project's settings are one JSON document rather than a struct, so the
// command carries documents too: the whole project document except Format,
// Version, Name and EngineVersion (those four are not settings, and the project
// file's own identity stays out of an undo entry).

#pragma once

#include "../Project/Project.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EditorCommand.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// The part of a project file that section 10.4.2 stores in the command: every
	// top-level field except Format, Version, Name and EngineVersion, plus the
	// Settings object.
	[[nodiscard]] Json::Document MakeSettingsDocument(const ProjectFile& file);

	// Section 10.4.2: true for the four fields that name the project file itself --
	// Format, Version, Name and EngineVersion -- rather than its settings. A caller
	// that merges into a settings document refuses a patch naming one of these before
	// it merges, so the list lives here rather than at each call site.
	[[nodiscard]] bool IsProjectIdentityKey(std::string_view key);

	// Overlays `changes` on `base`, dropping the keys `changes` does not have: the
	// merge a caller of project.setSettings does by hand.
	[[nodiscard]] Json::Document ApplySettingsChanges(const Json::Document& base, const Json::Document& changes);

	// The dotted-path accessors the project settings panel edits with: "Settings",
	// "Settings.Window.Title", "Settings.Physics.Layers". A path component never
	// contains a dot, and a component that names a non-object along the way makes
	// the read return null and the write fail.
	[[nodiscard]] Json::Document GetJsonPath(const Json::Document& document, std::string_view path);

	// `document` with `path` set to `value`, creating the objects the path needs. A
	// component along the way that is neither missing nor an object is a
	// programmer error -- every caller passes a path it owns -- so it asserts and
	// leaves the document alone.
	void WithJsonPath(Json::Document& document, std::string_view path, const Json::Document& value);

	// Section 10.3.7's collision matrix, over the `Settings.Physics` object of
	// section 10.2.2. `layers` is that object's `Layers` array and `first` and
	// `second` two of its indices; the pair is one cell of the triangular grid.
	//
	// Section 7.9 stores which layers a layer collides with and symmetrises the
	// result on load, so a cell is written on both sides: turning a pair on adds
	// each name to the other's entry, and turning it off removes each from the
	// other's entry and materialises both -- a layer with no entry collides with
	// everything (section 10.2.2), so removing one pair has to write out what the
	// rest of that layer's list is. Other layers keep their entries: their lists
	// never named this pair.
	void WithCollisionPair(Json::Document& physics, const std::vector<std::string>& layers, size_t first, size_t second, bool collides);

	// Whether a pair of layers collides under `physics`, which is how a cell of the
	// grid draws itself. A layer with no entry collides with everything, so a pair
	// collides when either side does not restrict it -- the same rule the loader
	// applies when it symmetrises.
	[[nodiscard]] bool IsCollisionEnabled(
		const Json::Document& physics, const std::vector<std::string>& layers, size_t first, size_t second);

	// The names of a `Layers` array, skipping entries that are not strings. The
	// panel draws both widgets from this, and the loader refuses the document
	// anyway when an entry is malformed.
	[[nodiscard]] std::vector<std::string> ReadLayerNames(const Json::Document& physics);

	// Writes `changes` into the open project's file and rewrites the `.bsproj`.
	// Undo writes and applies the old document.
	//
	// NOTE (M9.8): "apply live" also means pushing the new input actions, physics
	// layers, quality and volumes into their subsystems. None of those exist yet,
	// so the file is the only thing this changes (10-Editor.md section 10.3.7).
	class SetProjectSettingsCommand final : public EditorCommand
	{
	public:
		SetProjectSettingsCommand(Json::Document oldSettings, Json::Document newSettings);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// The two documents, so a caller can tell what changed and a test can
		// assert on what the command holds.
		[[nodiscard]] const Json::Document& GetOldSettings() const { return m_OldSettings; }
		[[nodiscard]] const Json::Document& GetNewSettings() const { return m_NewSettings; }

	private:
		// Writes `document` into the project and the file, or fails without
		// touching either.
		[[nodiscard]] Result<void> Write(const Json::Document& document, EditorContext& context) const;

		Json::Document m_OldSettings = Json::Document::object();
		Json::Document m_NewSettings = Json::Document::object();
	};
} // namespace Basalt::Editor
