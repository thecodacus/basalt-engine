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
#include <span>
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

	// --- Settings.Input: section 10.3.7's action editor ---
	//
	// The rows of the input section and the document behind them. Every function here
	// takes and returns the `Actions` array of a `Settings.Input` section and changes
	// nothing else, so the panel can draw a widget, ask for the array it should now
	// hold and hand that to SetProjectSettingsCommand -- which validates the section
	// with the decoder of 03-CoreSystems.md section 3.6.4 and refuses one that does not
	// parse, in memory and on disk alike. The widgets never have to know the schema.

	// The `Actions` array of a `Settings.Input` object, empty when the project has not
	// declared any. Section 10.2.3's defaults are an array of seven, and a project that
	// never opened the input editor has no section at all.
	[[nodiscard]] Json::Document ReadActionsArray(const Json::Document& input);

	// The four binding types of section 3.6.4, in the order the panel's Type combo
	// offers them.
	[[nodiscard]] std::span<const std::string_view> AllBindingTypes();

	[[nodiscard]] std::string ActionNameAt(const Json::Document& actions, size_t index);
	[[nodiscard]] size_t ActionCount(const Json::Document& actions);
	[[nodiscard]] size_t BindingCountAt(const Json::Document& actions, size_t actionIndex);

	// Renames an action. A name section 3.6.4 refuses, or one another action already
	// holds, is written all the same: the command that carries it is what refuses it,
	// and the panel then shows the project's own array again.
	void WithActionName(Json::Document& actions, size_t index, std::string_view name);

	// Appends an action named `Action<N>` with one Key/A binding, N the first number no
	// existing action takes, and removes one. Section 3.6.4 allows 0 to 16 actions' worth
	// of bindings each and no limit on the actions themselves.
	void AddAction(Json::Document& actions);
	void RemoveAction(Json::Document& actions, size_t index);

	// Section 3.6.4's binding object holds exactly one value key and, for an axis, an
	// optional Threshold. Changing the type writes a new binding of that type's first
	// value and drops the old key: a Key binding that kept its "Axis" would be a
	// document the decoder refuses for a stray key.
	void AddBinding(Json::Document& actions, size_t actionIndex);
	void RemoveBinding(Json::Document& actions, size_t actionIndex, size_t bindingIndex);
	[[nodiscard]] std::string BindingTypeAt(const Json::Document& actions, size_t actionIndex, size_t bindingIndex);
	[[nodiscard]] std::string BindingValueAt(const Json::Document& actions, size_t actionIndex, size_t bindingIndex);
	[[nodiscard]] float BindingThresholdAt(const Json::Document& actions, size_t actionIndex, size_t bindingIndex);
	void WithBindingType(Json::Document& actions, size_t actionIndex, size_t bindingIndex, std::string_view type);
	void WithBindingValue(Json::Document& actions, size_t actionIndex, size_t bindingIndex, std::string_view value);
	void WithBindingThreshold(Json::Document& actions, size_t actionIndex, size_t bindingIndex, float threshold);

	// Writes `changes` into the open project's file and rewrites the `.bsproj`.
	// Undo writes and applies the old document.
	//
	// Writing the file is half of "apply live"; the other half is pushing the sections
	// that have a subsystem behind one into it, on execute and on undo alike, so a
	// project and the editor running it never disagree (10-Editor.md section 10.3.7):
	//  - `Settings.Input.Actions` through `Input::SetActions` (03-CoreSystems.md
	//    section 3.6.3), because a running game reads the actions the engine holds
	//    rather than the file;
	//  - `Settings.Audio`'s three group volumes through `EditorContext::
	//    ApplyProjectAudioVolumes`, which are heard rather than read at the next play;
	//  - `Settings.Rendering`'s quality and VSync, which `ViewportPanel::
	//    ApplyProjectRendering` reads back out of the file every frame -- the command
	//    writes, the viewport applies.
	//
	// The rest waits for the subsystem: `Settings.Physics` reaches a *play session*
	// through `RuntimeSessionOptions::Physics` rather than the edit scene, the audio
	// rate and voice count are fixed at engine initialisation
	// (`EditorContext::ReconfigureAudio`), and `RenderScale` and
	// `MaxShadowedPointLights` have no renderer behind them yet.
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
