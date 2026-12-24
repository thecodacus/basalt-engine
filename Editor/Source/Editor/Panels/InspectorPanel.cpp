// InspectorPanel, docs/design/10-Editor.md section 10.3.4.

#include "InspectorPanel.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../Commands/CommandUtils.h"
#include "../Commands/ComponentClipboard.h"
#include "../Commands/ComponentCommands.h"
#include "../Commands/CompositeCommand.h"
#include "../Commands/HierarchyCommands.h"
#include "../Commands/PrefabCommands.h"
#include "../EditorContext.h"
#include "../ImGui/EditorTokens.h"
#include "../ImGui/EditorTooltips.h"
#include "../ImGui/EmptyState.h"
#include "../Selection.h"
#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/PrefabSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "FieldDefaults.h"

#include <imgui.h>
// imgui_stdlib.h declares the std::string overloads of InputText and needs
// imgui.h first; clang-format keeps the two together by putting it here.
#include "misc/cpp/imgui_stdlib.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <climits>
#include <ranges>
#include <string_view>
#include <variant>

namespace Basalt::Editor
{
	namespace
	{
		// Whether the pointer is inside a rectangle drawn between `min` and `max`, with
		// a couple of pixels of slack top and bottom: a label's box is the text's, and a
		// pointer a pixel off the glyph is still on the row. Section 10.3.4's right-click
		// names the label, so the row has to be one target rather than two.
		bool PointerIsInBox(const ImVec2& min, const ImVec2& max)
		{
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			return mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y - 2.0f && mouse.y <= max.y + 2.0f;
		}

		// How many components a type's JSON array holds. Section 9.2.2 gives the
		// array lengths; the enumerators are not counts.
		std::size_t PropertyComponentCount(Basalt::ScriptPropertyType type)
		{
			switch (type)
			{
				case Basalt::ScriptPropertyType::Vec2:
					return 2;
				case Basalt::ScriptPropertyType::Vec3:
					return 3;
				case Basalt::ScriptPropertyType::Vec4:
				case Basalt::ScriptPropertyType::Color:
				case Basalt::ScriptPropertyType::Quat:
					// A colour and a quaternion are four components like a Vec4.
					return 4;
				default:
					return 0;
			}
		}

		// A property's JSON array as floats, zero-filled when it is short. The schema
		// rejects a short array, so this only meets a value the schema has not seen
		// yet -- and a widget still has to draw something.
		std::vector<float> ReadComponents(const Basalt::ScriptPropertyDesc& property, const Basalt::Json::Document& value)
		{
			std::vector<float> components(PropertyComponentCount(property.Type), 0.0f);
			if (!value.is_array()) return components;
			std::size_t index = 0;
			for (const auto& component : value)
			{
				if (index == components.size()) break;
				components[index] = static_cast<float>(component.get<double>());
				++index;
			}
			return components;
		}

		// An Enum's values as the comma-separated list ImGui::Combo wants.
		std::string JoinNames(const std::vector<std::string>& names)
		{
			std::string joined;
			for (const std::string& name : names)
			{
				if (!joined.empty()) joined += ", ";
				joined += name;
			}
			return joined;
		}

		// The override a component holds for one property, or nullptr when it holds
		// none. `Properties` is a map, so a missing key is looked up, never indexed:
		// nlohmann's const operator[] asserts on a key that is not there.
		const Basalt::Json::Document* FindOverride(const std::map<std::string, Basalt::Json::Document>& properties, std::string_view name)
		{
			const auto found = properties.find(std::string(name));
			return found == properties.end() ? nullptr : &found->second;
		}

		// One script property's value as a JSON document: null when the widget did not
		// change it. Section 5.2.6's last column gives a widget per type; a reference
		// property shows the handle it holds, because resolving it to an Entity or an
		// asset is 09-Scripting.md section 9.3.5's object model and not this panel's.
		Basalt::Json::Document DrawScriptPropertyWidget(
			const std::string& name, const Basalt::ScriptPropertyDesc& property, const Basalt::Json::Document& value)
		{
			const float labelWidth = std::max(ImGui::CalcTextSize(name.c_str()).x + 8.0f, ImGui::GetContentRegionAvail().x * 0.4f);
			ImGui::SetNextItemWidth(labelWidth);

			switch (property.Type)
			{
				case Basalt::ScriptPropertyType::Bool:
				{
					bool held = value.get<bool>();
					if (ImGui::Checkbox(name.c_str(), &held) && held != value.get<bool>())
					{
						return Basalt::Json::Document(held);
					}
					return {};
				}
				case Basalt::ScriptPropertyType::Int:
				{
					int32_t held = static_cast<int32_t>(value.get<int64_t>());
					if (ImGui::DragInt(name.c_str(), &held, 0.1f,
							property.Min.has_value() ? static_cast<int>(property.Min.value()) : INT32_MIN,
							property.Max.has_value() ? static_cast<int>(property.Max.value()) : INT32_MAX) &&
						held != static_cast<int32_t>(value.get<int64_t>()))
					{
						return Basalt::Json::Document(held);
					}
					return {};
				}
				case Basalt::ScriptPropertyType::Float:
				{
					float held = static_cast<float>(value.get<double>());
					const float low = property.Min.has_value() ? static_cast<float>(property.Min.value()) : -FLT_MAX;
					const float high = property.Max.has_value() ? static_cast<float>(property.Max.value()) : FLT_MAX;
					// Section 5.2.6 clamps to Min/Max, so the widget is clamped with it.
					if (ImGui::DragFloat(name.c_str(), &held, 0.01f, low, high) && held != static_cast<float>(value.get<double>()))
					{
						return Basalt::Json::Document(held);
					}
					return {};
				}
				case Basalt::ScriptPropertyType::String:
				{
					std::string held = value.get<std::string>();
					if (ImGui::InputText(name.c_str(), &held) && held != value.get<std::string>())
					{
						return Basalt::Json::Document(held);
					}
					return {};
				}
				case Basalt::ScriptPropertyType::Enum:
				{
					const std::string held = value.get<std::string>();
					int current = 0;
					for (std::size_t index = 0; index < property.EnumValues.size(); ++index)
					{
						if (property.EnumValues[index] == held) current = static_cast<int>(index);
					}
					int chosen = current;
					const std::string choices = JoinNames(property.EnumValues);
					if (ImGui::Combo(name.c_str(), &chosen, choices.c_str()))
					{
						if (chosen >= 0 && chosen < static_cast<int>(property.EnumValues.size()) && chosen != current)
						{
							return Basalt::Json::Document(property.EnumValues[static_cast<std::size_t>(chosen)]);
						}
					}
					return {};
				}
				case Basalt::ScriptPropertyType::Entity:
				case Basalt::ScriptPropertyType::Mesh:
				case Basalt::ScriptPropertyType::Texture:
				case Basalt::ScriptPropertyType::Material:
				case Basalt::ScriptPropertyType::AudioClip:
				case Basalt::ScriptPropertyType::Font:
				case Basalt::ScriptPropertyType::EnvironmentMap:
				case Basalt::ScriptPropertyType::Prefab:
				case Basalt::ScriptPropertyType::Scene:
				{
					ImGui::TextDisabled("%s", value.is_null() ? "none" : value.get<std::string>().c_str());
					return {};
				}
				case Basalt::ScriptPropertyType::Vec2:
				case Basalt::ScriptPropertyType::Vec3:
				case Basalt::ScriptPropertyType::Vec4:
				case Basalt::ScriptPropertyType::Color:
				case Basalt::ScriptPropertyType::Quat:
				{
					// The components of the array, one DragFloat each, the way a
					// reflected vector field is drawn.
					const std::vector<float> before = ReadComponents(property, value);
					std::vector<float> held = before;
					bool changed = false;
					ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
					for (std::size_t index = 0; index < held.size(); ++index)
					{
						ImGui::PushID(static_cast<int>(index));
						const bool edited = ImGui::DragFloat("##c", &held[index], 0.01f);
						ImGui::PopID();
						if (index != 0) ImGui::SameLine();
						if (edited && held[index] != before[index]) changed = true;
					}
					if (changed)
					{
						Basalt::Json::Document array = Basalt::Json::Document::array();
						for (const float number : held)
							array.push_back(number);
						return array;
					}
					return {};
				}
			}
			return {};
		}

		// Section 10.3.4's axis colours.
		const ImVec4 AxisX = Ui::Colour(Ui::AxisX);
		const ImVec4 AxisY = Ui::Colour(Ui::AxisY);
		const ImVec4 AxisZ = Ui::Colour(Ui::AxisZ);

		// The components the inspector never offers: engine bookkeeping.
		bool IsEngineOnly(const ComponentDescriptor& descriptor)
		{
			const bool internal = (descriptor.Flags & ComponentFlags::Internal) != ComponentFlags::None;
			const bool runtime = (descriptor.Flags & ComponentFlags::RuntimeOnly) != ComponentFlags::None;
			return internal || runtime;
		}

		std::string Lower(std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		}

		// The label a field is drawn under: the DisplayName meta, or the name split at
		// its capitals (03-CoreSystems.md section 3.10.1).
		std::string LabelOf(const FieldDescriptor& field)
		{
			if (!field.Meta.DisplayName.empty()) return field.Meta.DisplayName;
			return std::string(SplitCamelCase(field.Name));
		}

		// How many numbers a vector-ish field writes into a patch.
		int ArityOf(FieldType type)
		{
			switch (type)
			{
				case FieldType::Vec2:
					return 2;
				case FieldType::Vec4:
				case FieldType::Color4:
					return 4;
				default:
					return 3;
			}
		}

		// A patch value for a vector field: the components in order, which is the
		// encoding ApplyPatch reads (03-CoreSystems.md section 3.10.3).
		Basalt::Json::Document VectorPatch(const float* components, int count)
		{
			Basalt::Json::Document array = Basalt::Json::Document::array();
			for (int index = 0; index < count; ++index)
				array.push_back(components[index]);
			return array;
		}

		// Every entity in the scene, parents before children, for the EntityRef
		// picker.
		void CollectEntities(Scene& scene, Entity& entity, std::vector<Entity>& out)
		{
			out.push_back(entity);
			for (Entity child : entity.GetChildren())
			{
				CollectEntities(scene, child, out);
			}
		}

		// "Parent/Child" for the picker's labels.
		std::string PathOf(Entity& entity)
		{
			// Built front to back: the chain is walked from the entity upwards, so
			// every segment goes in front of what is already there.
			std::vector<std::string_view> segments;
			Entity cursor = entity;
			while (cursor.IsValid())
			{
				segments.push_back(cursor.GetName());
				cursor = cursor.GetParent();
			}
			std::string path;
			for (std::string_view segment : std::views::reverse(segments))
			{
				if (!path.empty()) path += '/';
				path.append(segment);
			}
			return path;
		}
	} // namespace

	void InspectorPanel::OnImGuiRender(EditorContext& context)
	{
		if (!ImGui::Begin(GetName()))
		{
			ImGui::End();
			return;
		}

		Scene* scene = context.GetEditScene();
		if (scene == nullptr)
		{
			ImGui::TextDisabled("No scene is open");
			ImGui::End();
			return;
		}

		const Selection& selection = context.GetSelection();
		if (selection.IsEmpty())
		{
			// 20-EditorUX.md section 20.6.5: an empty inspector says what to do rather
			// than showing one dimmed line at the top of a blank panel.
			DrawEmptyState(
				EmptyState{
					.Icon = UiIcon::Asset,
					.Title = "Nothing selected",
					.Line = "Select an entity or an asset to see its properties.",
					.Button = "", // nothing to create here that a menu does not already have
				},
				context.GetIcons(), ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail());
			ImGui::End();
			return;
		}

		const Result<Entity> activeResult = scene->FindEntityByUUID(selection.GetActive());
		if (!activeResult.IsOk())
		{
			ImGui::TextDisabled("The selected entity is gone");
			ImGui::End();
			return;
		}
		Entity active = activeResult.GetValue();

		// Section 10.3.4: a field edit with several entities selected writes the same
		// value to all of them, in one composite command.
		std::vector<Entity> targets;
		targets.reserve(selection.GetCount());
		for (const UUID& id : selection.GetAll())
		{
			const Result<Entity> found = scene->FindEntityByUUID(id);
			if (found.IsOk()) targets.push_back(found.GetValue());
		}
		if (targets.empty()) targets.push_back(active);

		DrawHeader(context, *scene, active);
		DrawPhysicsWarnings(context, *scene, active);
		ImGui::Separator();

		// One collapsible section per component, in registry order, holding the
		// components every selected entity has (section 10.3.4).
		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			if (IsEngineOnly(descriptor)) continue;
			bool presentOnAll = true;
			void* component = nullptr;
			for (const Entity& target : targets)
			{
				void* storage = descriptor.Has(target) ? descriptor.TryGet(target) : nullptr;
				if (storage == nullptr)
				{
					presentOnAll = false;
					break;
				}
				if (component == nullptr && target.GetUUID() == active.GetUUID()) component = storage;
			}
			if (!presentOnAll) continue;
			if (component == nullptr) component = descriptor.TryGet(targets.front());
			if (component == nullptr) continue;
			DrawComponent(context, *scene, active, descriptor, component, targets);
		}

		DrawAddComponentButton(context, *scene, active);

		ImGui::End();
	}

	void InspectorPanel::DrawHeader(EditorContext& context, Scene& /*scene*/, Entity& entity)
	{
		// The active checkbox (section 10.3.4).
		bool active = entity.IsActive();
		ImGui::PushItemWidth(ImGui::CalcTextSize("Active").x + 40.0f);
		if (ImGui::Checkbox("Active", &active))
		{
			const Result<uint64_t> pushed =
				PushCommand(context, CreateScope<SetActiveCommand>(entity.GetUUID(), active), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Setting active failed: {}", pushed.GetError().Message);
			}
		}
		ImGui::PopItemWidth();

		// The name field: RenameEntityCommand on Enter or focus loss. The buffer is a
		// member of the panel because the field belongs to one entity at a time.
		if (m_NameOwner != entity.GetUUID())
		{
			m_NameOwner = entity.GetUUID();
			m_NameBuffer = entity.GetName();
		}
		ImGui::SetNextItemWidth(-1.0f);
		const bool nameSubmitted =
			ImGui::InputText("Name##inspector", &m_NameBuffer, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsNoBlank);
		const bool nameLostFocus = ImGui::IsItemDeactivatedAfterEdit();
		if ((nameSubmitted || nameLostFocus) && m_NameBuffer != entity.GetName())
		{
			const Result<uint64_t> pushed =
				PushCommand(context, CreateScope<RenameEntityCommand>(entity.GetUUID(), m_NameBuffer), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Renaming failed: {}", pushed.GetError().Message);
			}
		}
		m_NameBuffer = entity.GetName();

		// The tag field: SetTagCommand.
		TagComponent* tag = entity.TryGetComponent<TagComponent>();
		if (m_TagOwner != entity.GetUUID())
		{
			m_TagOwner = entity.GetUUID();
			m_TagBuffer = tag != nullptr ? tag->Tag : std::string{};
		}
		ImGui::SetNextItemWidth(-1.0f);
		const bool tagSubmitted = ImGui::InputText("Tag##inspector", &m_TagBuffer, ImGuiInputTextFlags_EnterReturnsTrue);
		const bool tagLostFocus = ImGui::IsItemDeactivatedAfterEdit();
		if ((tagSubmitted || tagLostFocus) && (tag == nullptr || tag->Tag != m_TagBuffer))
		{
			const Result<uint64_t> pushed =
				PushCommand(context, CreateScope<SetTagCommand>(entity.GetUUID(), m_TagBuffer), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Setting the tag failed: {}", pushed.GetError().Message);
			}
		}

		// The UUID, read-only, with a copy button.
		ImGui::TextDisabled("ID");
		ImGui::SameLine();
		ImGui::TextUnformatted(entity.GetUUID().ToString().c_str());
		ImGui::SameLine();
		if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(entity.GetUUID().ToString().c_str());

		DrawPrefabBar(context, entity);
	}

	void InspectorPanel::DrawPrefabBar(EditorContext& context, Entity& entity) const
	{
		PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		if (marker == nullptr || !marker->Prefab.IsValid()) return;

		// Section 10.3.4's bar: the prefab this entity belongs to, and the four things
		// one does with that fact. Apply and Revert are greyed while there is nothing
		// overridden, because an item that would do nothing says so rather than
		// disappearing.
		//
		// The buttons are laid out in the section's order and wrap inside the panel
		// rather than running off its edge, which is how they stay clickable in the
		// narrowest panel in the editor.
		const std::string path = PrefabPathOf(context, entity);
		ImGui::Separator();
		ImGui::TextDisabled("Instance of");
		ImGui::SameLine();
		ImGui::TextUnformatted(path.c_str());
		if (ImGui::SmallButton("Select Asset")) SelectInstancePrefab(context, entity);
		ImGui::SameLine();
		const bool hasOverrides = !marker->Overrides.empty();
		// SmallButton has no disabled overload, so the two buttons that need one are
		// bracketed rather than given a flag they do not take.
		ImGui::BeginDisabled(!hasOverrides);
		if (ImGui::SmallButton("Apply All##prefab"))
		{
			PushPrefabCommand(
				context, CreateScope<ApplyPrefabOverridesCommand>(entity.GetUUID(), std::vector<std::string>{}), "Applying overrides");
		}
		EditorTooltips::WhenDisabled(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled), hasOverrides,
			"Apply all overrides to the prefab", "This entity has no overrides to apply yet.");
		ImGui::SameLine();
		if (ImGui::SmallButton("Revert All##prefab"))
		{
			PushPrefabCommand(context, CreateScope<RevertPrefabOverridesCommand>(entity.GetUUID()), "Reverting overrides");
		}
		EditorTooltips::WhenDisabled(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled), hasOverrides,
			"Revert all overrides to the prefab", "This entity has no overrides to revert yet.");
		ImGui::EndDisabled();
		if (ImGui::SmallButton("Unpack##prefab"))
		{
			PushPrefabCommand(context, CreateScope<UnpackPrefabCommand>(entity.GetUUID()), "Unpacking");
		}
		ImGui::Separator();
	}

	std::string InspectorPanel::PrefabPathOf(EditorContext& context, Entity& entity) const
	{
		const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		if (marker == nullptr || !marker->Prefab.IsValid()) return {};
		const EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return {};
		const AssetMetadata* metadata = assets->GetMetadata(marker->Prefab);
		return metadata != nullptr ? FileSystem::ToUtf8(metadata->Path) : std::string{};
	}

	bool InspectorPanel::SelectInstancePrefab(EditorContext& context, Entity& entity) const
	{
		const std::string prefabPath = PrefabPathOf(context, entity);
		if (prefabPath.empty()) return false;
		context.RequestAssetSelection(prefabPath);
		return true;
	}

	void InspectorPanel::PushPrefabCommand(EditorContext& context, auto command, const char* what) const
	{
		const Result<uint64_t> pushed = PushCommand(context, std::move(command), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "{} failed: {}", what, pushed.GetError().Message);
		}
	}

	std::vector<std::string> InspectorPanel::CollectPhysicsWarnings(Scene& /*scene*/, Entity& entity)
	{
		std::vector<std::string> warnings;
		if (!entity.IsValid()) return warnings;

		RigidBodyComponent* body = entity.TryGetComponent<RigidBodyComponent>();
		if (body == nullptr) return warnings;

		const bool hasCollider = entity.HasComponent<BoxColliderComponent>() || entity.HasComponent<SphereColliderComponent>() ||
			entity.HasComponent<CapsuleColliderComponent>() || entity.HasComponent<MeshColliderComponent>();
		if (!hasCollider)
		{
			warnings.emplace_back("RigidBody has no collider; the body will not collide with anything.");
		}

		// Section 7.4.5: physics owns a Dynamic body's world pose, so a parent's
		// movement does not drag it. Worth saying out loud when the parent moves.
		if (body->Type == BodyType::Dynamic)
		{
			const Entity parent = entity.GetParent();
			if (parent.IsValid() && parent.HasComponent<TransformComponent>())
			{
				warnings.emplace_back("A Dynamic body's parent transform does not move it; physics owns its world pose.");
			}

			// A non-convex MeshCollider on a Dynamic body: Jolt can only simulate a
			// convex hull for a dynamic shape, so the mesh is rejected at body
			// creation. Flag it here rather than let it fail silently in play mode.
			if (const MeshColliderComponent* mesh = entity.TryGetComponent<MeshColliderComponent>(); mesh != nullptr && !mesh->Convex)
			{
				warnings.emplace_back("A non-convex MeshCollider cannot drive a Dynamic body; Jolt needs a convex hull.");
			}
		}

		return warnings;
	}

	void InspectorPanel::DrawPhysicsWarnings(EditorContext& /*context*/, Scene& scene, Entity& entity)
	{
		const std::vector<std::string> warnings = CollectPhysicsWarnings(scene, entity);
		for (const std::string& warning : warnings)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{ 1.0F, 0.8F, 0.2F, 1.0F });
			ImGui::TextWrapped("%s", warning.c_str());
			ImGui::PopStyleColor();
		}
	}

	void InspectorPanel::DrawComponent(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
		void* component, const std::vector<Entity>& targets)
	{
		ImGui::PushID(static_cast<int>(descriptor.Id));
		const bool open = ImGui::CollapsingHeader(descriptor.Name.c_str(), ImGuiTreeNodeFlags_DefaultOpen);

		// Section 10.3.4's header context menu. It is raised here, while the header is
		// still the last item, because BeginPopupContextItem tests the last item's id: a
		// menu begun after the fields could only be opened by right-clicking the
		// component's last widget instead of its header.
		if (ImGui::BeginPopupContextItem("##component-menu"))
		{
			// The three field operations each build one patch of the component's writable
			// fields and write it the way a typed value is written, so each is one undo
			// step and each is validated on the way in.
			if (ImGui::MenuItem("Reset"))
			{
				PushFieldPatch(context, scene, entity, descriptor, targets, WritableFieldPatch(descriptor, nullptr));
			}
			if (ImGui::MenuItem("Copy Component"))
			{
				ComponentClipboard::Copy(descriptor, component);
			}
			// Only while the clipboard holds this same component type: one component's
			// field values mean nothing on another's.
			if (ComponentClipboard::Holds(descriptor.Name) && ImGui::MenuItem("Paste Component Values"))
			{
				PushFieldPatch(context, scene, entity, descriptor, targets, ComponentClipboard::Patch());
			}

			// Remove is hidden for the components every entity has.
			const bool removable = (descriptor.Flags & (ComponentFlags::Required | ComponentFlags::Internal)) == ComponentFlags::None;
			if (removable && ImGui::MenuItem("Remove"))
			{
				const Result<uint64_t> pushed =
					PushCommand(context, CreateScope<RemoveComponentCommand>(entity.GetUUID(), descriptor.Name), CommandSource::UI);
				if (!pushed.IsOk())
				{
					BS_CORE_WARN_TAG("Editor", "Removing {} failed: {}", descriptor.Name, pushed.GetError().Message);
				}
			}
			ImGui::EndPopup();
		}

		if (open)
		{
			ImGui::Indent();
			for (const FieldDescriptor& field : descriptor.Fields)
			{
				// The inspector draws the fields the reflection table marks
				// EditorVisible (03-CoreSystems.md section 3.10.1).
				if ((field.Flags & FieldFlags::EditorVisible) == FieldFlags::None) continue;
				DrawField(context, scene, entity, descriptor, field, component, targets);
			}
			ImGui::Unindent();
		}

		ImGui::PopID();
	}

	void InspectorPanel::DrawField(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
		const FieldDescriptor& field, void* component, const std::vector<Entity>& targets)
	{
		const std::string label = LabelOf(field);
		const bool readOnly = (field.Flags & FieldFlags::ReadOnly) != FieldFlags::None;
		if (readOnly) ImGui::BeginDisabled();

		ImGui::PushID(field.Name.c_str());

		// A Custom field holds no FieldValue: the component registers a serializer and
		// a deserializer for its JSON instead, and FieldDescriptor asserts on Get for
		// this type (FieldDescriptor.cpp). So it is drawn from the JSON, and section
		// 5.2.6 gives the Script component's Properties field one widget per declared
		// property rather than that JSON. Every other Custom field is read-only text,
		// which is what the Console and the RPC surface show too.
		// NOTE (M9.3): the other Custom fields draw the widget their component
		// registers; the reflection table has no widget hook yet.
		if (field.Type == FieldType::Custom)
		{
			if (descriptor.Name == "Script" && field.Name == "Properties" && targets.size() == 1)
			{
				DrawScriptProperties(context, scene, entity, descriptor, component, targets);
			}
			else
			{
				const Basalt::Json::Document serialized = ComponentRegistry::Serialize(descriptor, component, true);
				const auto entry = serialized.find(field.Name);
				ImGui::TextWrapped(
					"%s", (entry != serialized.end() ? entry->dump().c_str() : Basalt::Json::Document::object().dump().c_str()));
			}
			ImGui::PopID();
			if (readOnly) ImGui::EndDisabled();
			return;
		}

		// Section 10.3.4's override affordance: the label in the bold face and a
		// two-pixel bar at the left of the row. The widget is drawn without a label of
		// its own when there is one to draw, so the row still shows the name once.
		const bool overridden = IsOverriddenField(entity, descriptor.Name, field.Name);
		ImFont* labelFont = nullptr;
		std::string widgetLabel = label;
		bool labelHovered = false;
		if (overridden)
		{
			labelFont = BoldLabelFont();
			if (labelFont != nullptr) ImGui::PushFont(labelFont, 0.0f);
			const ImVec2 labelMin = ImGui::GetCursorScreenPos();
			ImGui::TextUnformatted(label.c_str());
			if (labelFont != nullptr) ImGui::PopFont();
			// The box is measured rather than read off the cursor: after a Text the
			// cursor is not sitting at the end of the glyphs, so a box built from it has
			// no width and nothing on the label is ever a target.
			const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
			labelHovered =
				PointerIsInBox(labelMin, ImVec2(labelMin.x + textSize.x + 4.0f, labelMin.y + ImGui::GetTextLineHeightWithSpacing()));
			ImGui::SameLine();
			widgetLabel = "##" + label;
		}

		const Basalt::FieldValue value = field.Get(component);
		const float labelWidth = std::max(ImGui::CalcTextSize(label.c_str()).x + 8.0f, ImGui::GetContentRegionAvail().x * 0.4f);
		ImGui::SetNextItemWidth(labelWidth);

		switch (field.Type)
		{
			case FieldType::Bool:
			{
				bool held = std::get<bool>(value);
				if (ImGui::Checkbox(widgetLabel.c_str(), &held) && held != std::get<bool>(value))
				{
					EditField(context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(held), false);
				}
				break;
			}
			case FieldType::Int32:
			case FieldType::UInt32:
			{
				// DragInt, speed 0.1, clamped to Range (section 10.3.4).
				const int32_t held = std::visit(
					[](auto& heldValue) -> int32_t
					{
						using Held = std::remove_cvref_t<decltype(heldValue)>;
						// One chain of alternatives, not three independent tests: for the
						// types that take the first branch, the ones after it are unreachable
						// code, which Microsoft reports and this build treats as an error.
						if constexpr (std::is_same_v<Held, int32_t>)
						{
							return heldValue;
						}
						else if constexpr (std::is_arithmetic_v<Held>)
						{
							// uint32_t, bool and the floating-point fields all land here.
							return static_cast<int32_t>(heldValue);
						}
						else
						{
							return 0;
						}
					},
					value);
				const int min = field.Meta.Min.has_value() ? static_cast<int>(*field.Meta.Min) : INT_MIN;
				const int max = field.Meta.Max.has_value() ? static_cast<int>(*field.Meta.Max) : INT_MAX;
				int current = held;
				// The speed is 0.1 per pixel (section 10.3.4); ImGui reads it as a
				// double, so the literal stays one.
				if (ImGui::DragInt(widgetLabel.c_str(), &current, 0.1f, min, max) && current != held)
				{
					// A drag is continuous, so it merges into one undo step.
					EditField(
						context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(current), ImGui::IsItemActive());
				}
				break;
			}
			case FieldType::Float:
			{
				const float held = std::get<float>(value);
				float current = held;
				const float min = field.Meta.Min.has_value() ? static_cast<float>(*field.Meta.Min) : -FLT_MAX;
				const float max = field.Meta.Max.has_value() ? static_cast<float>(*field.Meta.Max) : FLT_MAX;
				const float speed = field.Meta.Step > 0.0 ? static_cast<float>(field.Meta.Step) : 0.01f;
				if (ImGui::DragFloat(widgetLabel.c_str(), &current, speed, min, max) && current != held)
				{
					EditField(
						context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(current), ImGui::IsItemActive());
				}
				break;
			}
			case FieldType::Vec2:
			case FieldType::Vec3:
			case FieldType::Vec4:
			{
				// One DragFloat per component with a coloured label; clicking a label
				// resets that axis.
				const int count = ArityOf(field.Type);
				glm::vec4 components(0.0f);
				std::visit(
					[&](auto& held)
					{
						using Held = std::remove_cvref_t<decltype(held)>;
						if constexpr (std::is_same_v<Held, glm::vec2>)
						{
							components = glm::vec4(held.x, held.y, 0.0f, 0.0f);
						}
						else if constexpr (std::is_same_v<Held, glm::vec3>)
						{
							components = glm::vec4(held.x, held.y, held.z, 0.0f);
						}
						else if constexpr (std::is_same_v<Held, glm::vec4>)
						{
							components = held;
						}
					},
					value);

				bool changed = false;
				for (int index = 0; index < count; ++index)
				{
					bool resetToDefault = false;
					const std::optional<float> axisDefault = AxisDefaultOf(field, index);
					DrawAxisRow(label, index, components[index], readOnly, axisDefault, resetToDefault);
					// A click writes the default into the value the row already reported, so
					// the patch below is the same one a drag produces and undo sees one step.
					if (resetToDefault && axisDefault.has_value()) m_AxisValues[static_cast<size_t>(index)] = *axisDefault;
					const float edited = m_AxisValues[static_cast<size_t>(index)];
					if (edited != components[index])
					{
						components[index] = edited;
						changed = true;
					}
				}
				if (changed)
				{
					EditField(
						context, scene, entity, targets, descriptor, field.Name, VectorPatch(&components.x, count), ImGui::IsItemActive());
				}
				break;
			}
			case FieldType::Color3:
			case FieldType::Color4:
			{
				// ColorEdit with the Float and HDR flags: the value is linear and the
				// swatch shows its sRGB encoding (section 10.3.4).
				const int count = ArityOf(field.Type);
				glm::vec4 components(0.0f, 0.0f, 0.0f, 1.0f);
				std::visit(
					[&](auto& held)
					{
						using Held = std::remove_cvref_t<decltype(held)>;
						if constexpr (std::is_same_v<Held, glm::vec3>)
						{
							components = glm::vec4(held.x, held.y, held.z, 1.0f);
						}
						else if constexpr (std::is_same_v<Held, glm::vec4>)
						{
							components = held;
						}
					},
					value);

				ImGuiColorEditFlags flags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR;
				const bool changed = count == 3 ? ImGui::ColorEdit3(widgetLabel.c_str(), &components.x, flags)
												: ImGui::ColorEdit4(widgetLabel.c_str(), &components.x, flags);
				if (changed)
				{
					EditField(
						context, scene, entity, targets, descriptor, field.Name, VectorPatch(&components.x, count), ImGui::IsItemActive());
				}
				break;
			}
			case FieldType::Quat:
			{
				// Shown as Euler degrees. While the field is dragged the panel keeps a
				// per-entity cache, so the numbers do not flip at a gimbal boundary
				// (section 10.3.4).
				const glm::quat rotation = std::visit(
					[](auto& held) -> glm::quat
					{
						using Held = std::remove_cvref_t<decltype(held)>;
						// A chain, as the visitors above are. As two independent statements
						// the fallback is unreachable for a field that already holds a
						// quaternion, and Microsoft reports that inside the glm constructor
						// the unreachable line calls.
						if constexpr (std::is_same_v<Held, glm::quat>)
						{
							return held;
						}
						else
						{
							return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
						}
					},
					value);

				const uint64_t key = entity.GetUUID().GetValue() ^ (static_cast<uint64_t>(descriptor.Id) << 32);
				const bool dragging = m_EulerDragging.contains(key);
				glm::vec3 degrees = dragging ? m_EulerCache[key] : Basalt::EulerDegreesFromQuat(rotation);
				bool changed = false;
				for (int index = 0; index < 3; ++index)
				{
					bool resetToDefault = false;
					// A quaternion field has no per-axis default the degrees share: the
					// identity is (0, 0, 0), and clicking a degree label puts it there.
					DrawAxisRow(label, index, degrees[index], readOnly, 0.0f, resetToDefault);
					if (resetToDefault) m_AxisValues[static_cast<size_t>(index)] = 0.0f;
					const float edited = m_AxisValues[static_cast<size_t>(index)];
					if (edited != degrees[index])
					{
						degrees[index] = edited;
						changed = true;
					}
				}
				if (changed)
				{
					m_EulerCache[key] = degrees;
					m_EulerDragging.insert(key);
					const glm::quat edited = Basalt::QuatFromEulerDegrees(degrees);
					Basalt::Json::Document array = Basalt::Json::Document::array();
					array.push_back(edited.x);
					array.push_back(edited.y);
					array.push_back(edited.z);
					array.push_back(edited.w);
					EditField(context, scene, entity, targets, descriptor, field.Name, array, ImGui::IsItemActive());
				}
				else
				{
					m_EulerDragging.erase(key);
				}
				break;
			}
			case FieldType::String:
			{
				std::string held = std::get<std::string>(value);
				ImGui::SetNextItemWidth(-1.0f);
				const bool submitted = ImGui::InputText(("##" + label).c_str(), &held, ImGuiInputTextFlags_EnterReturnsTrue);
				if ((submitted || ImGui::IsItemDeactivatedAfterEdit()) && held != std::get<std::string>(value))
				{
					EditField(context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(held), false);
				}
				break;
			}
			case FieldType::Enum:
			{
				const int32_t held = std::get<int32_t>(value);
				const std::span<const std::string_view> names = field.Meta.EnumNames;
				int current = held;
				if (names.empty())
				{
					// An enum without names is still an integer the table can write.
					if (ImGui::InputInt(widgetLabel.c_str(), &current) && current != held)
					{
						EditField(context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(current), false);
					}
					break;
				}
				// The names are copied out first: the combo's preview has to outlive the
				// loop, and the span points into the descriptor's static table.
				std::vector<std::string> options;
				options.reserve(names.size());
				for (const std::string_view name : names)
					options.emplace_back(name);

				const size_t previewIndex =
					options.empty() ? 0 : static_cast<size_t>(std::clamp<int32_t>(held, 0, static_cast<int32_t>(options.size() - 1)));
				const char* preview = options.empty() ? "..." : options[previewIndex].c_str();
				if (ImGui::BeginCombo(widgetLabel.c_str(), preview))
				{
					for (size_t candidate = 0; candidate < options.size(); ++candidate)
					{
						const bool selected = static_cast<int32_t>(candidate) == held;
						if (ImGui::Selectable(options[candidate].c_str(), selected)) current = static_cast<int32_t>(candidate);
						if (selected) ImGui::SetItemDefaultFocus();
					}
					ImGui::EndCombo();
				}
				if (current != held)
				{
					EditField(context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(current), false);
				}
				break;
			}
			case FieldType::EntityRef:
				DrawEntityPicker(context, scene, entity, descriptor, field, component, targets, labelFont);
				break;
			case FieldType::AssetRef:
				DrawAssetPicker(context, scene, entity, descriptor, field, component, targets, labelFont);
				break;
			case FieldType::BVec3:
			case FieldType::UUIDList:
			case FieldType::AssetRefList:
			case FieldType::Custom:
				// Drawn above, before the value is read: it never reaches here.
				break;
		}

		if (overridden) DrawOverrideMark(context, entity, descriptor.Name, field.Name, labelHovered);

		ImGui::PopID();
		if (readOnly) ImGui::EndDisabled();
	}

	bool InspectorPanel::IsOverriddenField(Basalt::Entity& entity, std::string_view component, std::string_view fieldName) const
	{
		if (!entity.HasComponent<PrefabComponent>()) return false;
		// Section 5.6.4's grammar: "<Component>.<Field>". The Script component's
		// properties are their own paths and their own widget, so they are not here.
		const std::string path = std::string(component) + "." + std::string(fieldName);
		return Basalt::PrefabSystem::IsOverridden(entity, path);
	}

	ImFont* InspectorPanel::BoldLabelFont()
	{
		// The theme loads the bold face second (ImGuiLayer::LoadFonts); when its file
		// could not be resolved there is only the regular one, and a bold label then
		// falls back to it rather than to a null font.
		ImFontAtlas* atlas = ImGui::GetIO().Fonts;
		return (atlas != nullptr && atlas->Fonts.Size > 1 && atlas->Fonts[1] != nullptr) ? atlas->Fonts[1] : nullptr;
	}

	void InspectorPanel::DrawOverrideMark(
		EditorContext& context, Basalt::Entity& entity, std::string_view component, std::string_view fieldName, bool labelHovered) const
	{
		const std::string path = std::string(component) + "." + std::string(fieldName);

		// Section 10.3.4's bar: two pixels in the gutter the row already has, so it sits
		// to the left of the label without moving anything.
		const ImVec2 itemMin = ImGui::GetItemRectMin();
		const float barX = std::max(itemMin.x - 6.0f, ImGui::GetWindowPos().x + 2.0f);
		ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(barX, itemMin.y + 1.0f),
			ImVec2(barX + 2.0f, itemMin.y + ImGui::GetTextLineHeightWithSpacing() - 1.0f), ImGui::GetColorU32(Ui::ColourU32(Ui::Prefab)));

		// And its right-click: this one field's claim goes back to the prefab, or the
		// instance's value goes into it. Both take a single path, which is the whole
		// difference between this and the bar's Apply All and Revert All. The item Dear
		// ImGui tracks is the widget, whose rectangle starts after the label, so the
		// caller passes whether the pointer was on the name: the section names the label,
		// and a row is one target rather than two.
		if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && (ImGui::IsItemHovered() || labelHovered))
		{
			ImGui::OpenPopup("##prefabOverride");
		}
		if (ImGui::BeginPopup("##prefabOverride"))
		{
			if (ImGui::MenuItem("Revert to Prefab"))
			{
				PushPrefabCommand(context, CreateScope<RevertPrefabOverridesCommand>(entity.GetUUID(), std::vector<std::string>{ path }),
					"Reverting overrides");
			}
			if (ImGui::MenuItem("Apply to Prefab"))
			{
				PushPrefabCommand(context, CreateScope<ApplyPrefabOverridesCommand>(entity.GetUUID(), std::vector<std::string>{ path }),
					"Applying overrides");
			}
			ImGui::EndPopup();
		}
	}

	void InspectorPanel::DrawAxisRow(
		const std::string& label, int axis, float value, bool /*readOnly*/, std::optional<float> axisDefault, bool& resetToDefault)
	{
		static constexpr const char* AxisLetters = "XYZW";
		const char letter = AxisLetters[axis];
		ImGui::PushStyleColor(ImGuiCol_Text, axis == 0 ? AxisX : axis == 1 ? AxisY : AxisZ);
		ImGui::Text("%c", letter);
		ImGui::PopStyleColor();
		// Section 10.3.4: clicking the letter puts the axis back on the field's default.
		// The letter is an item like any other, so the click is read off it here and the
		// caller writes the field the same way it writes a drag.
		if (axisDefault.has_value() && ImGui::IsItemClicked()) resetToDefault = true;
		ImGui::SameLine();
		ImGui::SetNextItemWidth(-1.0f);
		float current = value;
		ImGui::PushID(axis);
		ImGui::DragFloat(("##" + label + AxisLetters[axis]).c_str(), &current, 0.01f);
		m_AxisValues[static_cast<size_t>(axis)] = current;
		ImGui::PopID();
	}

	void InspectorPanel::DrawEntityPicker(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
		const FieldDescriptor& field, void* component, const std::vector<Entity>& targets, ImFont* labelFont)
	{
		const UUID held = std::get<UUID>(field.Get(component));
		// Section 10.3.4's bold label for an overridden field: the picker draws its own
		// label, so the face comes to it rather than the label being drawn twice.
		if (labelFont != nullptr) ImGui::PushFont(labelFont, 0.0f);
		ImGui::Text("%s", LabelOf(field).c_str());
		if (labelFont != nullptr) ImGui::PopFont();
		ImGui::SameLine();

		std::string currentName = "None";
		if (held.IsValid())
		{
			const Result<Entity> found = scene.FindEntityByUUID(held);
			if (found.IsOk())
			{
				Entity foundEntity = found.GetValue();
				currentName = PathOf(foundEntity);
			}
		}
		ImGui::PushID(field.Name.c_str());
		if (ImGui::Button((currentName + "##entity").c_str(), ImVec2(160.0f, 0.0f)))
		{
			ImGui::OpenPopup(("##entity-picker" + std::string(field.Name)).c_str());
		}
		ImGui::SameLine();
		if (ImGui::SmallButton(("×##entity" + std::string(field.Name)).c_str()) && held.IsValid())
		{
			EditField(context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(UUID::Invalid().ToString()), false);
		}

		if (ImGui::BeginPopup(("##entity-picker" + std::string(field.Name)).c_str()))
		{
			std::vector<Entity> entities;
			for (const UUID& rootId : scene.GetRootEntities())
			{
				const Result<Entity> root = scene.FindEntityByUUID(rootId);
				if (!root.IsOk()) continue;
				Entity rootEntity = root.GetValue();
				CollectEntities(scene, rootEntity, entities);
			}
			for (Entity& candidate : entities)
			{
				// An entity never references itself.
				if (candidate.GetUUID() == entity.GetUUID()) continue;
				const std::string name = PathOf(candidate);
				if (ImGui::Selectable(name.c_str(), candidate.GetUUID() == held))
				{
					EditField(context, scene, entity, targets, descriptor, field.Name,
						Basalt::Json::Document(candidate.GetUUID().ToString()), false);
					ImGui::CloseCurrentPopup();
				}
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}

	void InspectorPanel::DrawAssetPicker(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
		const FieldDescriptor& field, void* component, const std::vector<Entity>& targets, ImFont* labelFont)
	{
		(void)scene;
		(void)entity;
		const UUID held = std::get<UUID>(field.Get(component));

		if (labelFont != nullptr) ImGui::PushFont(labelFont, 0.0f);
		ImGui::Text("%s", LabelOf(field).c_str());
		if (labelFont != nullptr) ImGui::PopFont();
		ImGui::SameLine();

		// The button shows the asset's path, or "None".
		std::string label = "None";
		EditorAssetManager* assets = context.GetAssetManager();
		if (held.IsValid() && assets != nullptr)
		{
			if (const AssetMetadata* metadata = assets->GetMetadata(held)) label = metadata->Path;
		}

		ImGui::PushID(field.Name.c_str());
		if (ImGui::Button((label + "##asset").c_str(), ImVec2(160.0f, 0.0f)))
		{
			ImGui::OpenPopup(("##asset-picker" + std::string(field.Name)).c_str());
		}
		ImGui::SameLine();
		if (ImGui::SmallButton(("×##asset" + std::string(field.Name)).c_str()) && held.IsValid())
		{
			EditField(context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(UUID::Invalid().ToString()), false);
		}

		if (ImGui::BeginPopup(("##asset-picker" + std::string(field.Name)).c_str()))
		{
			ImGui::SetNextItemWidth(ImGui::GetWindowWidth() * 0.9f);
			ImGui::InputTextWithHint("##asset-search", "Search", &m_AssetSearch);
			ImGui::Separator();

			const std::string needle = Lower(m_AssetSearch);
			if (assets != nullptr)
			{
				for (const auto& [handle, metadata] : assets->GetAllMetadata())
				{
					// The picker lists the assets of the field's type (section 10.3.4).
					if (field.Meta.AssetKind != 0 && static_cast<uint32_t>(metadata.Type) != field.Meta.AssetKind)
					{
						continue;
					}
					if (!needle.empty() && Lower(metadata.Path).find(needle) == std::string::npos) continue;
					if (ImGui::Selectable(metadata.Path.c_str(), handle.GetValue() == held.GetValue()))
					{
						EditField(
							context, scene, entity, targets, descriptor, field.Name, Basalt::Json::Document(handle.ToString()), false);
						ImGui::CloseCurrentPopup();
					}
				}
			}
			else
			{
				ImGui::TextDisabled("No project is open");
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}

	void InspectorPanel::DrawScriptProperties(EditorContext& context, Scene& scene, Entity& entity, const ComponentDescriptor& descriptor,
		void* component, const std::vector<Entity>& targets)
	{
		auto* const script = static_cast<Basalt::ScriptComponent*>(component);

		// A missing or errored script asset serves an error asset and logs one warning
		// (04-AssetSystem.md section 4.3), so there is no schema to draw. The raw JSON
		// is the honest fallback: the entity still has the values it has.
		const Basalt::ScriptAsset* asset = nullptr;
		if (EditorAssetManager* const assets = context.GetAssetManager())
		{
			asset = assets->GetAsset<Basalt::ScriptAsset>(script->Script).get();
		}
		if (asset == nullptr || !asset->GetErrors().empty())
		{
			ImGui::TextDisabled("Script '%s' has no usable schema", script->Script.ToString().c_str());
			return;
		}

		const Basalt::ScriptPropertySchema schema{ asset->GetProperties() };
		if (schema.GetProperties().empty())
		{
			ImGui::TextDisabled("This script declares no properties");
			return;
		}

		// What each widget shows is the resolved value (09-Scripting.md section
		// 9.2.3): the override where there is one of the right type, the schema
		// default otherwise, clamped. Resolving is what an instance is created from,
		// so the inspector shows the number the script will see.
		const std::map<std::string, Basalt::Json::Document> shown = Basalt::ResolveScriptProperties(schema, script->Properties);

		ImGui::PushID("Properties");
		for (const auto& [name, value] : shown)
		{
			ImGui::PushID(name.c_str());
			const Basalt::Json::Document* const override = FindOverride(script->Properties, name);
			const bool overridden = override != nullptr;

			const Basalt::Json::Document updated = DrawScriptPropertyWidget(name, *schema.Find(name), overridden ? *override : value);
			if (!updated.is_null())
			{
				WriteScriptProperty(context, scene, entity, targets, descriptor, *script, schema, name, updated);
			}

			// Section 10.3.4: an overridden value can be reset, which removes the
			// override and leaves the schema default.
			const std::string resetLabel = "Reset##" + name;
			if (overridden && ImGui::SmallButton(resetLabel.c_str()))
			{
				WriteScriptProperty(context, scene, entity, targets, descriptor, *script, schema, name, Basalt::Json::Document());
			}
			ImGui::PopID();
		}
		ImGui::PopID();
	}

	void InspectorPanel::WriteScriptProperty(EditorContext& context, Scene& scene, Entity& entity, const std::vector<Entity>& targets,
		const ComponentDescriptor& descriptor, const Basalt::ScriptComponent& script, const Basalt::ScriptPropertySchema& schema,
		std::string_view name, const Basalt::Json::Document& value)
	{
		// The schema is the gate: AssignScriptProperty refuses a name the script does
		// not declare and a value that is not a value of its type, and stores nothing
		// when it refuses (09-Scripting.md section 9.2.2).
		std::map<std::string, Basalt::Json::Document> properties = script.Properties;
		const Basalt::Result<void> assigned = Basalt::AssignScriptProperty(properties, schema, name, value);
		if (assigned.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "Setting '{}.{}' failed: {}", descriptor.Name, name, assigned.GetError().Message);
			return;
		}

		Basalt::Json::Document map = Basalt::Json::Document::object();
		for (const auto& [key, held] : properties)
			map[key] = held;
		EditField(context, scene, entity, targets, descriptor, "Properties", map, false);
	}

	void InspectorPanel::PushFieldPatch(EditorContext& context, Scene& /*scene*/, Entity& entity, const ComponentDescriptor& descriptor,
		const std::vector<Entity>& targets, const Basalt::Json::Document& patch)
	{
		// Nothing to write: a component whose every field is read-only or Custom.
		if (patch.empty()) return;

		if (targets.size() == 1)
		{
			Scope<SetComponentFieldsCommand> command = CreateScope<SetComponentFieldsCommand>(entity.GetUUID(), descriptor.Name, patch);
			const Result<uint64_t> pushed = PushCommand(context, std::move(command), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Writing {} failed: {}", descriptor.Name, pushed.GetError().Message);
			}
			return;
		}

		Scope<CompositeCommand> composite = CreateScope<CompositeCommand>("Edit " + descriptor.Name);
		for (const Entity& target : targets)
		{
			composite->Add(CreateScope<SetComponentFieldsCommand>(target.GetUUID(), descriptor.Name, patch));
		}
		const Result<uint64_t> pushed = PushCommand(context, std::move(composite), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "Editing {} failed: {}", descriptor.Name, pushed.GetError().Message);
		}
	}

	void InspectorPanel::EditField(EditorContext& context, Scene& scene, Entity& entity, const std::vector<Entity>& targets,
		const ComponentDescriptor& descriptor, std::string_view fieldName, const Basalt::Json::Document& value, const bool continuous)
	{
		Basalt::Json::Document patch = Basalt::Json::Document::object();
		patch[std::string(fieldName)] = value;
		PushFieldPatch(context, scene, entity, descriptor, targets, patch);
	}

	void InspectorPanel::DrawAddComponentButton(EditorContext& context, Scene& scene, Entity& entity)
	{
		if (ImGui::Button("Add Component")) ImGui::OpenPopup("##add-component");
		if (ImGui::BeginPopup("##add-component"))
		{
			ImGui::SetNextItemWidth(ImGui::GetWindowWidth() * 0.9f);
			ImGui::InputTextWithHint("##add-search", "Search", &m_AddSearch);
			ImGui::Separator();

			const std::string needle = Lower(m_AddSearch);
			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				if (IsEngineOnly(descriptor) || descriptor.Has(entity)) continue;
				if (!needle.empty() && Lower(descriptor.Name).find(needle) == std::string::npos &&
					Lower(descriptor.TypeName).find(needle) == std::string::npos)
				{
					continue;
				}

				// A component that conflicts with one the entity has is drawn disabled
				// with the reason as its tooltip (section 10.3.4).
				const Result<void> allowed = descriptor.CanAdd != nullptr ? descriptor.CanAdd(scene, entity) : Result<void>{};
				if (allowed.IsOk())
				{
					if (ImGui::MenuItem(descriptor.Name.c_str()))
					{
						const Result<uint64_t> pushed = PushCommand(context,
							CreateScope<AddComponentCommand>(entity.GetUUID(), descriptor.Name, Basalt::Json::Document::object()),
							CommandSource::UI);
						if (!pushed.IsOk())
						{
							BS_CORE_WARN_TAG("Editor", "Adding {} failed: {}", descriptor.Name, pushed.GetError().Message);
						}
						ImGui::CloseCurrentPopup();
					}
				}
				else
				{
					ImGui::BeginDisabled();
					ImGui::MenuItem(descriptor.Name.c_str());
					ImGui::EndDisabled();
					// AllowWhenDisabled: a menu item inside BeginDisabled is not hovered,
					// so without the flag this tooltip -- which is the only thing that
					// said why the item was grey -- never appeared.
					if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					{
						ImGui::SetTooltip("%s", allowed.GetError().Message.c_str());
					}
				}
			}
			ImGui::EndPopup();
		}
	}
} // namespace Basalt::Editor
