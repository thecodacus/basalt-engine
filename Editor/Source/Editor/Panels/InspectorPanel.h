// InspectorPanel, docs/design/10-Editor.md section 10.3.4: the reflection-driven
// editor for the active selection's components.
//
// Every widget reads the component through the reflected field table
// (03-CoreSystems.md section 3.10) and writes through a SetComponentFieldsCommand
// on the undo stack, so a field edit is undoable exactly like an RPC one, and a
// drag merges into one step (section 10.4.1).

#pragma once

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Reflection/FieldDescriptor.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EditorPanel.h"

#include <glm/glm.hpp>

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Dear ImGui's font handle, as a parameter of the two pickers below. Forward declared
// because this header has no reason to include ImGui.
struct ImFont;

namespace Basalt
{
	class Entity;
	class Scene;
	struct ComponentDescriptor;
	struct ScriptComponent;
} // namespace Basalt

namespace Basalt::Editor
{
	class InspectorPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Inspector"; }

		void OnImGuiRender(EditorContext& context) override;

		// The change a widget makes: `value` for `fieldName` of `descriptor` on every
		// target, through one command on the undo stack. The widgets call this, and so
		// do the tests, which is how an inspector edit is covered without a window.
		void EditField(EditorContext& context, Scene& scene, Entity& entity, const std::vector<Entity>& targets,
			const ComponentDescriptor& descriptor, std::string_view fieldName, const Basalt::Json::Document& value, bool continuous);

		// A whole patch of fields at once, which is how section 10.3.4's Reset and Paste
		// Component Values write: the same command a typed value goes through, so both are
		// undoable and both are validated on the way in. An empty patch writes nothing.
		void PushFieldPatch(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
			const std::vector<Entity>& targets, const Basalt::Json::Document& patch);

		// One property's new value on the undo stack, checked against the schema first:
		// a null removes the override again (section 11.4's rule, which section 5.2.6
		// shares). Nothing is written for a value the script's property is not. Public
		// for the same reason as EditField: this is how the editor's half of the
		// script property schema is covered without a window.
		void WriteScriptProperty(EditorContext& context, Scene& scene, Entity& entity, const std::vector<Entity>& targets,
			const ComponentDescriptor& descriptor, const Basalt::ScriptComponent& script, const Basalt::ScriptPropertySchema& schema,
			std::string_view name, const Basalt::Json::Document& value);

		// 07-Physics.md section 7.8's three inspector warnings for one entity, as the
		// text lines the panel draws: a RigidBody without colliders, a Dynamic body
		// whose parent has a transform (section 7.4.5), and a non-convex MeshCollider
		// on a Dynamic body. Empty when the entity is consistent. Public for the same
		// reason as EditField: this is how section 7.8's warnings are covered without
		// a window.
		[[nodiscard]] static std::vector<std::string> CollectPhysicsWarnings(Scene& scene, Entity& entity);

		// The prefab the entity belongs to, as the project-relative path the Content
		// Browser names it by; empty when the entity is not an instance or the asset is
		// gone. Public because the bar's own "Select Asset" is this question and an
		// answer, and it is the half of the bar that can be wrong.
		[[nodiscard]] std::string PrefabPathOf(EditorContext& context, Entity& entity) const;
		bool SelectInstancePrefab(EditorContext& context, Entity& entity) const;

	private:
		// Section 10.3.4's bar above the component sections: which prefab this entity
		// belongs to, and the four things one does with that fact.
		void DrawPrefabBar(EditorContext& context, Entity& entity) const;

		// Section 10.3.4's per-field affordance: whether this field is one of the
		// instance's claims (05-ECS-Scene.md section 5.6.4's "<Component>.<Field>"), the
		// bold face an overridden label is drawn in, and the bar and right-click that
		// go with it.
		[[nodiscard]] bool IsOverriddenField(Entity& entity, std::string_view component, std::string_view fieldName) const;
		[[nodiscard]] static ImFont* BoldLabelFont();
		void DrawOverrideMark(
			EditorContext& context, Entity& entity, std::string_view component, std::string_view fieldName, bool labelHovered) const;
		void PushPrefabCommand(EditorContext& context, auto command, const char* what) const;

		// The header row: the active checkbox, the name, the tag and the UUID.
		void DrawHeader(EditorContext& context, Scene& scene, Entity& entity);

		// Section 7.8: draws CollectPhysicsWarnings as amber warning lines under the
		// header.
		void DrawPhysicsWarnings(EditorContext& context, Scene& scene, Entity& entity);

		// One collapsible section per component.
		void DrawComponent(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor, void* component,
			const std::vector<Entity>& targets);

		// One row of a vector field: the coloured axis letter and its DragFloat, whose
		// value lands in m_AxisValues.
		// One axis of a vector field: the coloured letter, then the value. `axisDefault`
		// is the field's own default for this axis and may be empty; clicking the letter
		// puts the axis back on it (section 10.3.4), and `resetToDefault` says it happened
		// so the caller can write the field the same way a drag writes it.
		void DrawAxisRow(
			const std::string& label, int axis, float value, bool readOnly, std::optional<float> axisDefault, bool& resetToDefault);

		// One reflected field.
		void DrawField(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
			const FieldDescriptor& field, void* component, const std::vector<Entity>& targets);

		// The "Add Component" popup: every registered component the entity does not
		// have, searchable, with the conflicting ones disabled.
		void DrawAddComponentButton(EditorContext& context, Scene& scene, Entity& entity);

		// Section 5.2.6's script property editor: one widget per property the script
		// declares, instead of the JSON the Custom field's serializer produces.
		void DrawScriptProperties(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
			void* component, const std::vector<Entity>& targets);

		// The pickers of the AssetHandle and EntityRef widgets.
		void DrawAssetPicker(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
			const FieldDescriptor& field, void* component, const std::vector<Entity>& targets, ImFont* labelFont = nullptr);
		void DrawEntityPicker(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
			const FieldDescriptor& field, void* component, const std::vector<Entity>& targets, ImFont* labelFont = nullptr);

		// Section 10.3.4: the search boxes of the Add Component and asset picker
		// popups.
		std::string m_AddSearch;
		std::string m_AssetSearch;

		// The header's name and tag buffers, which belong to one entity at a time.
		UUID m_NameOwner = UUID::Invalid();
		std::string m_NameBuffer;
		UUID m_TagOwner = UUID::Invalid();
		std::string m_TagBuffer;

		// The last value each axis widget showed, so a vector field commits once.
		float m_AxisValues[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

		// The Euler cache of a quaternion field, so a Transform rotation does not
		// flip while it is dragged (section 10.3.4).
		std::unordered_map<uint64_t, glm::vec3> m_EulerCache;
		std::unordered_set<uint64_t> m_EulerDragging;
	};
} // namespace Basalt::Editor
