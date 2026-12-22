// HierarchyPanel, docs/design/10-Editor.md section 10.3.3.

#include "HierarchyPanel.h"

#include "../Commands/CommandUtils.h"
#include "../Commands/ComponentCommands.h"
#include "../Commands/CompositeCommand.h"
#include "../Commands/HierarchyCommands.h"
#include "../EditorContext.h"
#include "../EntityFactory.h"
#include "../ImGui/TreeRows.h"
#include "../Selection.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <imgui.h>
#include <imgui_internal.h>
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
		// Section 10.3.3: a prefab instance is named in blue, an inactive entity at
		// half alpha.
		const ImVec4 PrefabBlue = ImVec4(0.365f, 0.663f, 0.914f, 1.0f);
		const ImVec4 InactiveHalf = ImVec4(0.5f, 0.5f, 0.5f, 0.5f);

		// The active box of a hierarchy row, drawn by hand because its hit area has to go in
		// ahead of the row's tree node while its pixels have to go in behind the node's hover
		// background: an item cannot be split that way, so the box is a control with no
		// drawing of its own and this is its drawing. The look is Dear ImGui's checkbox's --
		// an outlined square, the row's hover colour under the mouse and a tick in the text
		// colour -- so a row's box reads as the same kind of control as any other in the
		// editor.
		void DrawActiveBox(
			ImDrawList* drawList, const ImVec2 boxMin, const ImVec2 boxMax, const bool isActive, const bool isHovered, const bool isHeld)
		{
			const float rounding = ImGui::GetStyle().FrameRounding;
			if (isHeld)
			{
				drawList->AddRectFilled(boxMin, boxMax, ImGui::GetColorU32(ImGuiCol_ButtonActive), rounding);
			}
			else if (isHovered)
			{
				drawList->AddRectFilled(boxMin, boxMax, ImGui::GetColorU32(ImGuiCol_ButtonHovered), rounding);
			}
			drawList->AddRect(boxMin, boxMax, ImGui::GetColorU32(ImGuiCol_Text), rounding, 1.0f);
			if (!isActive)
			{
				return;
			}
			// The tick keeps a sixth of the box as its margin, which is the proportion a
			// Dear ImGui checkbox draws its own at, and a tick that ran to the border reads
			// as a different control from the ones the inspector draws.
			const float square = boxMax.x - boxMin.x;
			const float pad = ImMax(1.0f, static_cast<float>(static_cast<int>(square / 6.0f)));
			ImGui::RenderCheckMark(drawList, boxMin + ImVec2(pad, pad), ImGui::GetColorU32(ImGuiCol_Text), square - pad * 2.0f);
		}

		// The glyph of one entity. A light is drawn before a camera and an audio source,
		// in 06-Renderer.md section 6.12.4's order, so that an entity which is several of
		// those shows the same thing here as it does in the viewport; the rest of the table
		// is the hierarchy's own, because a viewport has nothing to draw for an empty
		// entity or a script.
		UiIcon IconForEntity(const Entity& entity)
		{
			if (entity.HasComponent<PointLightComponent>()) return UiIcon::PointLight;
			if (entity.HasComponent<SpotLightComponent>()) return UiIcon::SpotLight;
			if (entity.HasComponent<DirectionalLightComponent>()) return UiIcon::DirectionalLight;
			if (entity.HasComponent<SkyLightComponent>()) return UiIcon::SkyLight;
			if (entity.HasComponent<CameraComponent>()) return UiIcon::Camera;
			if (entity.HasComponent<AudioSourceComponent>()) return UiIcon::AudioSource;
			// A prefab instance is a mesh with a script on it, and it is the instance that
			// matters to the person reading the list.
			if (entity.HasComponent<PrefabComponent>()) return UiIcon::Prefab;
			if (entity.HasComponent<MeshComponent>()) return UiIcon::Mesh;
			if (entity.HasComponent<TextComponent>()) return UiIcon::Text;
			return UiIcon::Empty;
		}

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

		m_GuideRows.clear();
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, TreeRows::RowSpacing());
		for (const UUID& rootId : scene->GetRootEntities())
		{
			const Result<Entity> root = scene->FindEntityByUUID(rootId);
			if (!root.IsOk()) continue;
			if (!needle.empty() && !shown.contains(rootId)) continue;
			DrawEntityRow(context, *scene, root.GetValue(), 0, needle, shown);
		}
		DrawTreeLines();
		ImGui::PopStyleVar();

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
		const float rowWidth = ImGui::GetContentRegionAvail().x;
		const float frameHeight = ImGui::GetFrameHeight();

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
		// Open by default: a hierarchy that arrives collapsed is not a tree a person can
		// read, and DefaultOpen only decides the first frame, so collapsing one stays
		// collapsed. The flags themselves are the content browser's folder navigation's.
		const ImGuiTreeNodeFlags flags = TreeRows::NodeFlags(!children.empty(), true);

		const ImVec2 rowStart = ImGui::GetCursorScreenPos();

		// The row's own geometry, from the tree-row layout the content browser's folder
		// navigation uses too (ImGui/TreeRows.h): the arrow, the glyph immediately in front
		// of the name, then the name.
		const TreeRows::Layout layout = TreeRows::LayoutRow(rowStart, depth);

		// Where the name goes, and the height the glyph and the tree's elbow line up with:
		// both are centred on the text and not on the row, because the spacing under a row
		// is not part of it and anything centred on both sits low against the label.
		const ImVec2 labelPosition = TreeRows::LabelPosition(rowStart, layout.LabelX);
		const float labelCentre = TreeRows::TextCentreY(labelPosition.y);

		// The tree's own lines are recorded here and drawn once every row is known
		// (DrawTreeLines): a rule has to stop where the last of a node's children is, and
		// that is only knowable with the rows below in hand.
		TreeRows::Record(m_GuideRows, layout, depth, rowStart.y, rowStart.y + rowHeight, labelCentre,
			children.empty() ? layout.GlyphX - TreeRows::IconGap : layout.NodeX - TreeRows::ArrowGap);

		// The box is a font's height and a padding's worth of margin on each side, which is
		// what keeps its tick from reading as a control of its own, and it is centred on the
		// row rather than placed against the top of it: a tick a few pixels under the name it
		// belongs to reads as belonging to the row below.
		constexpr float kCheckPadY = 1.0F;
		const float checkSize = ImGui::GetFontSize() + kCheckPadY * 2.0F;
		const ImVec2 boxMin(rowStart.x + rowWidth - frameHeight - 4.0f, rowStart.y + (frameHeight - checkSize) * 0.5F);
		const ImVec2 boxMax(boxMin.x + checkSize, boxMin.y + checkSize);

		// The active flag lives at the right edge of the row, out of the way of the glyph
		// and the name, which is where a control that applies to the whole row belongs.
		// Only its hit area is submitted here, ahead of the node: ImGui gives a click to the
		// first item that claims the hover and refuses later ones, so a box submitted after
		// the row would never see the mouse -- and asking it to overlap does not work either,
		// because an overlapping item is only allowed the hover it already had the frame
		// before. What the box looks like is drawn after the node instead, because the node
		// paints the whole row's hover background and would otherwise put the row's own
		// highlight over the box wherever the mouse was.
		ImGui::PushID(1);
		ImGui::SetCursorScreenPos(boxMin);
		ImGui::InvisibleButton("##active", boxMax - boxMin);
		const bool boxClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
		const bool boxHovered = ImGui::IsItemHovered();
		const bool boxHeld = ImGui::IsItemActive();
		ImGui::PopID();
		if (boxHovered)
		{
			ImGui::SetTooltip("Active -- an inactive entity is neither simulated nor drawn");
		}

		// The arrow's own padding, narrowed: at the style's default it would take a quarter
		// of the panel to draw a triangle, and every level of depth costs another arrow.
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, TreeRows::ArrowStyle());
		TreeRows::PlaceNode(rowStart, layout);
		// No label of its own -- the id doubles as an empty one, because `##` hides it -- so
		// the node contributes the arrow, the open state and the hit box, and nothing else. The glyph and the name are drawn below it.
		const bool open = ImGui::TreeNodeEx("##row", flags);
		ImGui::PopStyleVar();

		// Read off the node before anything else is submitted on this line.
		const bool rowClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
		const bool rowHovered = ImGui::IsItemHovered();

		// The selected row is filled with the row's own box, taken off the node while the
		// node is still the last item, and drawn here rather than before it: a tree node
		// paints the row's hover background itself, so a fill that went in ahead of it
		// showed only at the edges of a row that was both selected and under the mouse.
		const ImVec2 rowMin = ImGui::GetItemRectMin();
		const ImVec2 rowMax = ImGui::GetItemRectMax();
		if (isSelected)
		{
			ImGui::GetWindowDrawList()->AddRectFilled(
				rowMin, rowMax, ImGui::GetColorU32(ImGuiCol_HeaderActive), ImGui::GetStyle().FrameRounding);
		}

		// Almost every row is active, so the box must not shout: an outlined box with a tick
		// in the text colour says "on" without spending the accent colour, which stays
		// reserved for the selection. An inactive row reads differently on its own -- an
		// empty box, a dimmed name and a dimmed glyph.
		if (boxClicked)
		{
			const Result<uint64_t> pushed = PushCommand(context, CreateScope<SetActiveCommand>(id, !isActive), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "Setting active failed: {}", pushed.GetError().Message);
			}
		}
		DrawActiveBox(ImGui::GetWindowDrawList(), boxMin, boxMax, isActive, boxHovered, boxHeld);

		// The glyph and the name are drawn here and not before the node, because a tree node
		// paints the row's hover background itself and would cover whatever went in ahead of
		// it -- and they are drawn and not submitted as items, because ImGui sizes a line
		// from its last item and a name submitted after the node would leave the next row
		// inside this one's highlight. The node stays the last item on the line and the row
		// keeps its own height, and the name stays on top of the row.
		if (isPrefab) ImGui::PushStyleColor(ImGuiCol_Text, PrefabBlue);
		if (!isActive && !isPrefab) ImGui::PushStyleColor(ImGuiCol_Text, InactiveHalf);
		// The active box owns the last columns of the row, so the name is clipped short of
		// it: a long name that ran under the box would read as two things at once, and a
		// row the panel scrolls horizontally is a row nobody can scan.
		const float activeSlot = frameHeight + 10.0f;
		ImGui::PushClipRect(
			ImVec2(rowStart.x - 1.0f, rowStart.y - 2.0f), ImVec2(rowStart.x + rowWidth - activeSlot, rowStart.y + rowHeight + 2.0f), true);
		ImGui::GetWindowDrawList()->AddText(labelPosition, ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
		ImGui::PopClipRect();

		// The glyph sits immediately in front of the name, which is where a person reads
		// it from. It is tinted the way the name is, so an inactive entity's icon dims with
		// the rest of the row.
		EditorIcons& icons = context.GetIcons();
		if (icons.IsReady())
		{
			const ImVec4 glyphTint = isPrefab ? PrefabBlue : (!isActive ? InactiveHalf : ImGui::GetStyleColorVec4(ImGuiCol_Text));
			const float glyphSize = std::clamp(frameHeight - 4.0f, 12.0f, 18.0f);
			icons.DrawAt(ImVec2(layout.GlyphX, TreeRows::GlyphTop(labelCentre, glyphSize)), IconForEntity(entity), glyphSize, glyphTint);
		}
		if (isPrefab || !isActive) ImGui::PopStyleColor();

		// Drag a row to reparent it: onto a row the entity becomes that entity's last
		// child, onto the empty part of the panel it becomes a root. Either way it
		// keeps its world transform (section 10.3.3).
		//
		// The source is begun here and only here: Dear ImGui hit-tests a drag source
		// against the item submitted immediately before it, and everything below -- the
		// glyph and the name -- is drawn with items that carry no id of their own. A
		// source begun after one of them asserts, which took the editor down the first
		// time a row was dragged.
		if (ImGui::BeginDragDropSource())
		{
			ImGui::SetDragDropPayload(DragPayloadType, &id, sizeof(UUID));
			ImGui::TextUnformatted(name.c_str());
			ImGui::EndDragDropSource();
		}

		// The right-click menu of the row.
		if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && rowHovered && !boxHovered)
		{
			if (!isSelected) context.GetSelection().Select(id);
			ImGui::OpenPopup("##row-menu");
		}
		if (ImGui::BeginPopup("##row-menu"))
		{
			DrawRowMenu(context, scene, self);
			ImGui::EndPopup();
		}

		if (rowClicked && !boxHovered)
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
		}

		ImGui::PopID();
	}

	// The tree's lines, drawn once every row is recorded (section 10.3.3).
	void HierarchyPanel::DrawTreeLines()
	{
		TreeRows::DrawLines(ImGui::GetWindowDrawList(), m_GuideRows);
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
			// Section 10.3's list, one item per kind: the popup shows what it will
			// create instead of creating something the moment it opens.
			DrawCreateItems(context, scene, id);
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

	void HierarchyPanel::DrawCreateItems(EditorContext& context, Scene& scene, const UUID& parent)
	{
		for (uint8_t index = 0; index < static_cast<uint8_t>(BuiltinEntity::Text) + 1; ++index)
		{
			const BuiltinEntity kind = static_cast<BuiltinEntity>(index);
			// The four-argument form takes the enabled flag last, and these are always
			// enabled: an item passed as disabled draws greyed and never answers a click.
			if (!ImGui::MenuItem(GetBuiltinEntityMenuName(kind).data(), nullptr, false, true)) continue;
			const Result<uint64_t> pushed = PushCommand(
				context, CreateScope<CreateEntityCommand>(MakeBuiltinEntityDocument(scene, kind, parent), parent, -1), CommandSource::UI);
			if (!pushed.IsOk())
			{
				BS_CORE_WARN_TAG(
					"Editor", "Creating a {} failed: {}", std::string_view{ GetBuiltinEntityMenuName(kind) }, pushed.GetError().Message);
			}
		}
	}

	void HierarchyPanel::DrawCreateMenu(EditorContext& context, Scene& scene)
	{
		if (ImGui::Button("+")) ImGui::OpenPopup("##hierarchy-create");
		if (ImGui::BeginPopup("##hierarchy-create"))
		{
			// Section 10.3: the same items as the Entity menu, created as roots. The
			// items are menu items and not calls of their own, because a popup runs its
			// body every frame it is open.
			DrawCreateItems(context, scene, UUID::Invalid());
			ImGui::EndPopup();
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
