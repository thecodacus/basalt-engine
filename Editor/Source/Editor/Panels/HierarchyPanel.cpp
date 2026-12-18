// HierarchyPanel, docs/design/10-Editor.md section 10.3.3.

#include "HierarchyPanel.h"

#include "../Commands/CommandUtils.h"
#include "../Commands/ComponentCommands.h"
#include "../Commands/CompositeCommand.h"
#include "../Commands/HierarchyCommands.h"
#include "../EditorContext.h"
#include "../Selection.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <imgui.h>
// imgui_stdlib.h declares the std::string overloads of InputText and needs
// imgui.h first; clang-format keeps the two together by putting it here.
#include "misc/cpp/imgui_stdlib.h"

#include <algorithm>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace Basalt::Editor
{
	namespace
	{
		// The width the active checkbox reserves in front of a row's label.
		constexpr float CheckboxSlotWidth = 24.0f;

		// Section 10.3.3: a prefab instance is named in blue, an inactive entity at
		// half alpha.
		const ImVec4 PrefabBlue = ImVec4(0.365f, 0.663f, 0.914f, 1.0f);
		const ImVec4 InactiveHalf = ImVec4(0.5f, 0.5f, 0.5f, 0.5f);

		// The section 10.3.3 clipboard envelope and the drag payload of a row.
		constexpr const char* ClipboardFormat = "EntityClipboard";
		constexpr int ClipboardVersion = 1;
		constexpr const char* DragPayloadType = "basalt.hierarchy.entity";

		std::string Lower(std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		}

		// The ID an entity JSON holds, or the null UUID when it holds none.
		UUID ReadId(const Json::Document& document)
		{
			const auto it = document.find("ID");
			if (it == document.end() || !it->is_string()) return UUID::Invalid();
			const Result<UUID> parsed = UUID::FromString(it->get<std::string>());
			return parsed.IsOk() ? parsed.GetValue() : UUID::Invalid();
		}

		// A name no other entity in the scene holds, so two creates do not collide.
		std::string UniqueName(Scene& scene, const std::string& base)
		{
			if (!scene.FindEntityByName(base).IsValid()) return base;
			for (int index = 2;; ++index)
			{
				const std::string candidate = base + " " + std::to_string(index);
				if (!scene.FindEntityByName(candidate).IsValid()) return candidate;
			}
		}

		// Whether `candidate` is `entity` or one of its descendants, which is what
		// keeps a drag from parenting an entity into itself.
		bool IsSelfOrDescendant(Scene& scene, Entity& entity, const UUID& candidate)
		{
			if (entity.GetUUID() == candidate) return true;
			for (Entity child : entity.GetChildren())
			{
				if (IsSelfOrDescendant(scene, child, candidate)) return true;
			}
			return false;
		}

		// The UUIDs a non-empty search shows: the matches and every entity on the way
		// to one, so a matching child stays under the parents that lead to it.
		void CollectShown(Scene& scene, Entity& entity, const std::string& needle, std::unordered_set<UUID>& shown)
		{
			shown.insert(entity.GetUUID());
			for (Entity child : entity.GetChildren())
			{
				const bool childMatches = Lower(child.GetName()).find(needle) != std::string::npos;
				if (childMatches || shown.contains(child.GetUUID())) CollectShown(scene, child, needle, shown);
			}
		}

		// The rows in draw order, which is the order a Shift-click ranges over.
		void CollectOrder(Scene& scene, const std::string& needle, const std::unordered_set<UUID>& shown, std::vector<UUID>& order)
		{
			std::function<void(Entity&)> walk = [&](Entity& entity)
			{
				if (!needle.empty() && !shown.contains(entity.GetUUID())) return;
				order.push_back(entity.GetUUID());
				for (Entity child : entity.GetChildren())
					walk(child);
			};
			for (const UUID& rootId : scene.GetRootEntities())
			{
				const Result<Entity> root = scene.FindEntityByUUID(rootId);
				if (!root.IsOk()) continue;
				Entity rootEntity = root.GetValue();
				walk(rootEntity);
			}
		}
	} // namespace

	void HierarchyPanel::OnImGuiRender(EditorContext& context)
	{
		if (!ImGui::Begin(GetName(), nullptr, ImGuiWindowFlags_NoScrollbar))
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

		// Section 10.1.2: the selection is validated once per frame, before the
		// panels draw, so a UUID whose entity is gone never reaches the inspector.
		context.GetSelection().Validate(*scene);

		DrawCreateMenu(context, *scene);
		ImGui::SameLine();
		ImGui::SetNextItemWidth(-1.0f);
		ImGui::InputTextWithHint("##hierarchy-search", "Search entities", &m_Search);

		const std::string needle = Lower(m_Search);
		std::unordered_set<UUID> shown;
		if (!needle.empty())
		{
			for (const UUID& rootId : scene->GetRootEntities())
			{
				const Result<Entity> root = scene->FindEntityByUUID(rootId);
				if (!root.IsOk()) continue;
				Entity rootEntity = root.GetValue();
				CollectShown(*scene, rootEntity, needle, shown);
			}
		}

		for (const UUID& rootId : scene->GetRootEntities())
		{
			const Result<Entity> root = scene->FindEntityByUUID(rootId);
			if (!root.IsOk()) continue;
			if (!needle.empty() && !shown.contains(rootId)) continue;
			DrawEntityRow(context, *scene, root.GetValue(), 0, needle, shown);
		}

		// Dropping a row on the empty part of the panel makes it a root (section
		// 10.3.3): it keeps its world transform and is appended last.
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragPayloadType); payload != nullptr && payload->Data != nullptr)
			{
				ReparentTo(context, *scene, *static_cast<const UUID*>(payload->Data), UUID::Invalid());
			}
			ImGui::EndDragDropTarget();
		}

		ImGui::End();
	}

	void HierarchyPanel::OnEvent(EditorContext& context, Event& event)
	{
		// F2 renames the active entity (section 10.3.3).
		if (event.GetEventType() != EventType::KeyPressed) return;
		const auto& key = static_cast<const KeyPressedEvent&>(event);
		if (key.GetKey() == KeyCode::F2 && context.GetEditScene() != nullptr)
		{
			StartRename(context.GetSelection().GetActive());
		}
	}

	void HierarchyPanel::DrawEntityRow(
		EditorContext& context, Scene& scene, Entity entity, int depth, const std::string& needle, const std::unordered_set<UUID>& shown)
	{
		const UUID id = entity.GetUUID();
		const bool isSelected = context.GetSelection().Contains(id);
		const bool isPrefab = entity.HasComponent<PrefabComponent>();
		const bool isActive = entity.IsActiveSelf();
		const std::string name = entity.GetName();
		const float rowHeight = ImGui::GetFrameHeightWithSpacing();

		ImGui::PushID(static_cast<int>(id.GetValue() & 0x7fffffffULL));

		// The rename box replaces the label while it is open (section 10.3.3): Enter
		// commits, Escape cancels, and losing focus commits what was typed.
		if (id == m_Renaming)
		{
			DrawRenameRow(context, scene, entity);
			ImGui::PopID();
			return;
		}

		Entity& self = entity;
		const std::vector<Entity> children = self.GetChildren();
		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
		// A leaf does not open an id scope, so it must not be popped either.
		bool pushedIdScope = true;
		if (children.empty())
		{
			flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
			pushedIdScope = false;
		}

		// The selected row is filled, the way every list row in the editor is; the
		// fill goes in before the label so the text stays on top of it.
		const ImVec2 rowStart = ImGui::GetCursorScreenPos();
		if (isSelected)
		{
			const ImVec2 rowEnd(rowStart.x + ImGui::GetContentRegionAvail().x, rowStart.y + rowHeight);
			ImGui::GetWindowDrawList()->AddRectFilled(
				rowStart, rowEnd, ImGui::GetColorU32(ImGuiCol_HeaderActive), ImGui::GetStyle().FrameRounding);
		}

		// The active checkbox sits in front of the name (section 10.3.3). It is drawn
		// before the row so the row's own click does not steal it, and the row label
		// follows on the same line, so neither widget needs the cursor moved back.
		ImGui::PushID(1);
		bool active = isActive;
		ImGui::SetNextItemAllowOverlap();
		ImGui::SetCursorScreenPos(ImVec2(rowStart.x + 4.0f + static_cast<float>(depth) * 16.0f, rowStart.y));
		if (ImGui::Checkbox("##active", &active))
		{
			const Result<uint64_t> pushed = PushCommand(context, CreateScope<SetActiveCommand>(id, active), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Setting active failed: {}", pushed.GetError().Message);
			}
		}
		const bool checkboxHovered = ImGui::IsItemHovered();
		ImGui::PopID();

		if (isPrefab) ImGui::PushStyleColor(ImGuiCol_Text, PrefabBlue);
		if (!isActive && !isPrefab) ImGui::PushStyleColor(ImGuiCol_Text, InactiveHalf);
		ImGui::SetNextItemAllowOverlap();
		ImGui::SameLine(rowStart.x + CheckboxSlotWidth + static_cast<float>(depth) * 16.0f);
		const bool open = ImGui::TreeNodeEx("##row", flags, "%s", name.c_str());
		if (isPrefab || !isActive) ImGui::PopStyleColor();

		const bool rowClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
		const bool rowHovered = ImGui::IsItemHovered();

		// The right-click menu of the row.
		if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && rowHovered && !checkboxHovered)
		{
			if (!isSelected) context.GetSelection().Select(id);
			ImGui::OpenPopup("##row-menu");
		}
		if (ImGui::BeginPopup("##row-menu"))
		{
			DrawRowMenu(context, scene, self);
			ImGui::EndPopup();
		}

		if (rowClicked && !checkboxHovered)
		{
			const bool control = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
			const bool shift = ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift);
			if (control)
			{
				context.GetSelection().Select(id, SelectionMode::Toggle);
				m_SelectAnchor = id;
			}
			else if (shift)
			{
				// A range in the order the panel draws the rows (section 10.3.3).
				std::vector<UUID> order;
				CollectOrder(scene, needle, shown, order);
				const auto anchorIt = std::find(order.begin(), order.end(), m_SelectAnchor);
				const auto endIt = std::find(order.begin(), order.end(), id);
				if (anchorIt != order.end() && endIt != order.end())
				{
					context.GetSelection().Set(
						anchorIt <= endIt ? std::vector<UUID>(anchorIt, endIt + 1) : std::vector<UUID>(endIt, anchorIt + 1));
				}
				else
				{
					context.GetSelection().Select(id, SelectionMode::Add);
				}
			}
			else
			{
				context.GetSelection().Select(id);
				m_SelectAnchor = id;
			}
		}
		// Double-click focuses the viewport camera (section 10.3.3).
		// NOTE (M9.5): the editor camera does not exist yet, so a double-click
		// selects the entity and focuses nothing.

		// Drag a row to reparent it: onto a row the entity becomes that entity's last
		// child, onto the empty part of the panel it becomes a root. Either way it
		// keeps its world transform (section 10.3.3).
		if (ImGui::BeginDragDropSource())
		{
			ImGui::SetDragDropPayload(DragPayloadType, &id, sizeof(UUID));
			ImGui::TextUnformatted(name.c_str());
			ImGui::EndDragDropSource();
		}

		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragPayloadType); payload != nullptr && payload->Data != nullptr)
			{
				ReparentTo(context, scene, *static_cast<const UUID*>(payload->Data), id);
			}
			ImGui::EndDragDropTarget();
		}

		if (open)
		{
			for (Entity child : self.GetChildren())
			{
				if (!needle.empty() && !shown.contains(child.GetUUID())) continue;
				DrawEntityRow(context, scene, child, depth + 1, needle, shown);
			}
			if (pushedIdScope) ImGui::TreePop();
		}

		ImGui::PopID();
	}

	void HierarchyPanel::DrawRenameRow(EditorContext& context, Scene& /*scene*/, Entity& entity)
	{
		const std::string& name = entity.GetName();
		if (m_RenameBuffer.empty()) m_RenameBuffer = name;

		ImGui::PushItemWidth(-1.0f);
		ImGui::SetNextItemAllowOverlap();
		const bool submitted = ImGui::InputText("##rename", &m_RenameBuffer,
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CharsNoBlank);
		ImGui::PopItemWidth();
		const bool lostFocus = ImGui::IsItemDeactivatedAfterEdit();

		if (submitted || lostFocus)
		{
			if (m_RenameBuffer != name)
			{
				const Result<uint64_t> pushed =
					PushCommand(context, CreateScope<RenameEntityCommand>(entity.GetUUID(), m_RenameBuffer), CommandSource::UI);
				if (!pushed.IsOk())
				{
					BS_CORE_WARN_TAG("Editor", "Renaming failed: {}", pushed.GetError().Message);
				}
			}
			EndRename();
			return;
		}
		if (ImGui::IsKeyPressed(ImGuiKey_Escape)) EndRename();
	}

	void HierarchyPanel::DrawRowMenu(EditorContext& context, Scene& scene, Entity& entity)
	{
		const UUID id = entity.GetUUID();

		if (ImGui::BeginMenu("Create Child"))
		{
			CreateEmpty(context, scene, id);
			ImGui::EndMenu();
		}

		if (ImGui::MenuItem("Rename")) StartRename(id);

		if (ImGui::MenuItem("Duplicate"))
		{
			const Result<uint64_t> pushed =
				PushCommand(context, CreateScope<DuplicateEntityCommand>(id, 1, glm::vec3{ 0.0f, 0.0f, 0.0f }), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Duplicating failed: {}", pushed.GetError().Message);
			}
		}

		ImGui::Separator();

		if (ImGui::MenuItem("Delete"))
		{
			const Result<uint64_t> pushed = PushCommand(context, CreateScope<DestroyEntityCommand>(id), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Deleting failed: {}", pushed.GetError().Message);
			}
		}

		ImGui::Separator();

		if (ImGui::MenuItem("Copy")) CopySelected(context, scene);
		if (ImGui::MenuItem("Paste")) Paste(context, scene, false);
		if (ImGui::MenuItem("Paste as Child")) Paste(context, scene, true);

		// NOTE (M9.6): "Create Prefab Instance" and an entity's own prefab items
		// arrive with the prefab system.
	}

	void HierarchyPanel::DrawCreateMenu(EditorContext& context, Scene& scene)
	{
		if (ImGui::Button("+")) ImGui::OpenPopup("##hierarchy-create");
		if (ImGui::BeginPopup("##hierarchy-create"))
		{
			CreateEmpty(context, scene, UUID::Invalid());
			// NOTE (M9.3): the rest of the Entity menu — camera, the three lights,
			// the sky light, the primitives, an audio source and text — needs the
			// builtin mesh and material assets and the component fields each of them
			// carries. Section 10.3 offers those here and in the Entity menu; they
			// arrive with the menu bar and the builtin assets they place.
			ImGui::EndPopup();
		}
	}

	void HierarchyPanel::CreateEmpty(EditorContext& context, Scene& scene, const UUID& parent)
	{
		Json::Document fields;
		fields["Name"] = UniqueName(scene, "Empty Entity");
		if (parent.IsValid()) fields["Parent"] = parent.ToString();
		const Result<uint64_t> pushed =
			PushCommand(context, CreateScope<CreateEntityCommand>(std::move(fields), parent, -1), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "Creating an entity failed: {}", pushed.GetError().Message);
		}
	}

	void HierarchyPanel::ReparentTo(EditorContext& context, Scene& scene, const UUID& dragged, const UUID& newParent)
	{
		if (!dragged.IsValid() || dragged == newParent) return;
		const Result<Entity> entity = scene.FindEntityByUUID(dragged);
		if (!entity.IsOk()) return;
		if (newParent.IsValid())
		{
			const Result<Entity> target = scene.FindEntityByUUID(newParent);
			// An entity is never its own parent and never a descendant of itself.
			if (!target.IsOk()) return;
			Entity targetEntity = target.GetValue();
			if (IsSelfOrDescendant(scene, targetEntity, dragged)) return;
		}
		const Result<uint64_t> pushed =
			PushCommand(context, CreateScope<SetParentCommand>(dragged, newParent, true, -1), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "Reparenting failed: {}", pushed.GetError().Message);
		}
	}

	void HierarchyPanel::CopySelected(EditorContext& context, const Scene& scene) const
	{
		// Section 10.3.3: the clipboard holds the selected entities and their
		// subtrees, each in the entity-JSON shape, inside the section 10.3.3
		// envelope. SerializeEntities needs a non-const scene, and copying the
		// selection changes nothing, so the constness stops at this method.
		Scene& mutableScene = const_cast<Scene&>(scene);
		Json::Document entities = Json::Document::array();
		for (const UUID& id : context.GetSelection().GetAll())
		{
			const Result<Entity> entity = mutableScene.FindEntityByUUID(id);
			if (!entity.IsOk()) continue;
			const Json::Document subtree = SceneSerializer::SerializeEntities(mutableScene, entity.GetValue());
			for (const Json::Document& item : subtree)
				entities.push_back(item);
		}

		Json::Document clipboard;
		clipboard["Format"] = ClipboardFormat;
		clipboard["Version"] = ClipboardVersion;
		clipboard["Entities"] = std::move(entities);
		ImGui::SetClipboardText(clipboard.dump().c_str());
	}

	void HierarchyPanel::Paste(EditorContext& context, Scene& scene, const bool asChild)
	{
		const char* text = ImGui::GetClipboardText();
		if (text == nullptr || text[0] == '\0') return;

		Json::Document parsed;
		try
		{
			parsed = Json::Document::parse(text);
		}
		catch (const nlohmann::json::exception&)
		{
			BS_CORE_WARN_TAG("Editor", "The clipboard does not hold JSON; nothing was pasted");
			return;
		}

		const auto format = parsed.find("Format");
		const auto version = parsed.find("Version");
		const auto entitiesIt = parsed.find("Entities");
		if (!parsed.is_object() || format == parsed.end() || !format->is_string() || format->get<std::string>() != ClipboardFormat ||
			version == parsed.end() || !version->is_number_integer() || version->get<int>() != ClipboardVersion ||
			entitiesIt == parsed.end() || !entitiesIt->is_array() || entitiesIt->empty())
		{
			// Anything that is not a section 10.3.3 clipboard is ignored rather than
			// pasted as scene data.
			return;
		}

		Json::Document entities = *entitiesIt;

		// The copied IDs, so a root is an entity whose parent is not among them.
		std::unordered_set<UUID> copied;
		for (const Json::Document& item : entities)
			copied.insert(ReadId(item));

		std::vector<Json::Document> roots;
		std::unordered_map<UUID, UUID> remap;
		for (Json::Document& item : entities)
		{
			remap.emplace(ReadId(item), UUID());
			const auto parent = item.find("Parent");
			UUID parentId = UUID::Invalid();
			const Result<UUID> parsedParent = (parent != item.end() && parent->is_string()) ? UUID::FromString(parent->get<std::string>())
																							: Result<UUID>(UUID::Invalid());
			if (parsedParent.IsOk()) parentId = parsedParent.GetValue();
			if (!copied.contains(parentId)) roots.push_back(item);
		}

		// Fresh IDs everywhere, and the internal references rewritten the way a
		// duplicated subtree is (05-ECS-Scene.md section 5.4.2 step 4).
		SceneSerializer::RemapEntityUuids(entities, remap);

		const Result<Entity> active = scene.FindEntityByUUID(context.GetSelection().GetActive());
		const UUID parent = asChild && active.IsOk() ? active.GetValue().GetUUID() : UUID::Invalid();

		// One composite command, so a paste is a single undo step (section 10.3.3).
		Scope<CompositeCommand> composite = CreateScope<CompositeCommand>("Paste entities");
		for (const Json::Document& root : roots)
		{
			Json::Document fields = root;
			if (parent.IsValid()) fields["Parent"] = parent.ToString();
			composite->Add(CreateScope<CreateEntityCommand>(std::move(fields), parent, -1));
		}

		const Result<uint64_t> pushed = PushCommand(context, std::move(composite), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "Pasting failed: {}", pushed.GetError().Message);
		}
	}

	void HierarchyPanel::StartRename(const UUID& id)
	{
		if (!id.IsValid()) return;
		m_Renaming = id;
		m_RenameBuffer.clear();
	}

	void HierarchyPanel::EndRename()
	{
		m_Renaming = UUID::Invalid();
		m_RenameBuffer.clear();
	}
} // namespace Basalt::Editor
