// HierarchyPanel, docs/design/10-Editor.md section 10.3.3.

#include "HierarchyPanel.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../Commands/CommandUtils.h"
#include "../Commands/ComponentCommands.h"
#include "../Commands/CompositeCommand.h"
#include "../Commands/EntityClipboard.h"
#include "../Commands/HierarchyCommands.h"
#include "../Commands/PrefabCommands.h"
#include "../EditorContext.h"
#include "../EditorLayer.h"
#include "../EntityFactory.h"
#include "../ImGui/EditorTokens.h"
#include "../ImGui/EmptyState.h"
#include "../ImGui/TreeRows.h"
#include "../Selection.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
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
		// Section 10.3.3: a prefab instance is named in the prefab token, an inactive
		// entity at the disabled reading of text.
		const ImVec4 PrefabBlue = Ui::Colour(Ui::Prefab);
		const ImVec4 InactiveHalf = Ui::Colour(Ui::TextDisabled, 0.5f);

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

		// The drag payload of a row. The section 10.3.3 clipboard envelope belongs to
		// `EntityClipboard`, which the Edit menu reads as well.
		constexpr const char* DragPayloadType = "basalt.hierarchy.entity";

		// The payload the Content Browser puts on a drag (10-Editor.md section 10.3.5):
		// the dragged file's path, which section 10.3.2's drop turns into an instance.
		constexpr const char* AssetPayloadType = "basalt.contentbrowser.item";

		std::string Lower(std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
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

		// One subtree of the search. `insideMatch` says an ancestor matched, so everything
		// under it is shown whatever its own name is; the answer says whether this subtree
		// keeps anything at all, which is what its parent needs to know to stay reachable.
		//
		// Both directions matter and one walk carries them: down, because a match shows its
		// subtree, and up, because a match's parent has to be in the tree for the row to be
		// anywhere. Inserting unconditionally -- what this walk used to do -- put every root
		// in the set, which is every row.
		bool CollectShown(Entity& entity, const std::string& needle, std::unordered_set<UUID>& shown, const bool insideMatch)
		{
			const bool matches = !insideMatch && Lower(entity.GetName()).find(needle) != std::string::npos;
			bool descendantKept = false;
			for (Entity child : entity.GetChildren())
			{
				if (CollectShown(child, needle, shown, insideMatch || matches)) descendantKept = true;
			}

			const bool keep = matches || insideMatch || descendantKept;
			if (keep) shown.insert(entity.GetUUID());
			return keep;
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

	std::unordered_set<UUID> SearchMatches(Scene& scene, const std::string_view needle)
	{
		std::unordered_set<UUID> shown;
		if (needle.empty()) return shown;

		for (const UUID& rootId : scene.GetRootEntities())
		{
			const Result<Entity> root = scene.FindEntityByUUID(rootId);
			if (!root.IsOk()) continue;
			Entity rootEntity = root.GetValue();
			CollectShown(rootEntity, Lower(std::string{ needle }), shown, false);
		}
		return shown;
	}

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
		const std::unordered_set<UUID> shown = SearchMatches(*scene, needle);

		// The area the tree owns, measured before the rows: an empty state is drawn over
		// the space its rows would have taken, and after them the cursor is somewhere else.
		const ImVec2 treeTop = ImGui::GetCursorScreenPos();
		const ImVec2 treeArea = ImGui::GetContentRegionAvail();

		m_GuideRows.clear();
		int drawnRoots = 0;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, TreeRows::RowSpacing());
		for (const UUID& rootId : scene->GetRootEntities())
		{
			const Result<Entity> root = scene->FindEntityByUUID(rootId);
			if (!root.IsOk()) continue;
			if (!needle.empty() && !shown.contains(rootId)) continue;
			DrawEntityRow(context, *scene, root.GetValue(), 0, needle, shown);
			++drawnRoots;
		}
		DrawTreeLines();
		ImGui::PopStyleVar();

		// 20-EditorUX.md section 20.6.5: an empty scene and a search that matched nothing
		// are different facts and say different things.
		if (drawnRoots == 0)
		{
			const bool filtered = !needle.empty();
			// Built before the struct: a `string_view` of a temporary is dangling by the
			// end of the statement that made it.
			const std::string noMatchTitle = "No entities match '" + m_Search + "'";
			const EmptyState state{ .Icon = filtered ? UiIcon::Search : UiIcon::Empty,
				.Title = filtered ? std::string_view{ noMatchTitle } : "This scene is empty",
				.Line = filtered ? "Check the spelling, or clear the search." : "Create an entity, or drag a model or prefab here.",
				.Button = filtered ? "Clear search" : "Create entity" };
			if (DrawEmptyState(state, context.GetIcons(), treeTop, treeArea))
			{
				if (filtered) m_Search.clear();
				// The same popup the panel's "+" opens; drawing it here would need the
				// button to exist in an empty panel.
				else
					ImGui::OpenPopup("##hierarchy-create");
			}
		}

		// Dropping a row on the empty part of the panel makes it a root (section
		// 10.3.3): it keeps its world transform and is appended last. A prefab asset
		// dropped here is a root instance (section 10.3.2).
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragPayloadType); payload != nullptr && payload->Data != nullptr)
			{
				ReparentTo(context, *scene, *static_cast<const UUID*>(payload->Data), UUID::Invalid());
			}
			else if (const ImGuiPayload* asset = ImGui::AcceptDragDropPayload(AssetPayloadType); asset != nullptr && asset->Data != nullptr)
			{
				DropPrefabAsset(context, *scene, UUID::Invalid(), static_cast<const char*>(asset->Data));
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
		// Double-click frames the viewport camera on this entity (section 10.3.3, "as
		// F does"). It is the row's entity and not the whole selection: the double
		// click happens on a row, and framing everything the row's click had selected
		// would move the view further than the gesture asked for.
		if (rowClicked && !boxHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && Layer != nullptr)
		{
			Layer->FrameEntity(scene.FindEntityByUUID(id));
		}

		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragPayloadType); payload != nullptr && payload->Data != nullptr)
			{
				ReparentTo(context, scene, *static_cast<const UUID*>(payload->Data), id);
			}
			else if (const ImGuiPayload* asset = ImGui::AcceptDragDropPayload(AssetPayloadType); asset != nullptr && asset->Data != nullptr)
			{
				// Section 10.3.2: a prefab dropped on a row becomes that row's last child.
				DropPrefabAsset(context, scene, id, static_cast<const char*>(asset->Data));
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

		// Section 10.3.2's three items for a prefab instance: write the instance's
		// claims back into the prefab, take the prefab's values, or make the instance
		// ordinary entities. Greying rather than omitting: an instance with nothing
		// overridden has nothing to apply or revert, and a menu that hides the item
		// cannot say so.
		if (PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>(); marker != nullptr)
		{
			ImGui::Separator();
			const bool hasOverrides = !marker->Overrides.empty();
			if (ImGui::MenuItem("Apply Overrides", nullptr, false, hasOverrides))
			{
				PushPrefabCommand(context, CreateScope<ApplyPrefabOverridesCommand>(id, std::vector<std::string>{}), "Applying overrides");
			}
			if (ImGui::MenuItem("Revert Overrides", nullptr, false, hasOverrides))
			{
				PushPrefabCommand(context, CreateScope<RevertPrefabOverridesCommand>(id), "Reverting overrides");
			}
			if (ImGui::MenuItem("Unpack Prefab"))
			{
				// The section's item acts on the instance, so a click on a child of one
				// unpacks the whole of it rather than nothing at all.
				PushPrefabCommand(context, CreateScope<UnpackPrefabCommand>(InstanceRootOf(entity)), "Unpacking");
			}
		}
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

	void HierarchyPanel::PushPrefabCommand(EditorContext& context, auto command, const char* what) const
	{
		const Result<uint64_t> pushed = PushCommand(context, std::move(command), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "{} failed: {}", what, pushed.GetError().Message);
		}
	}

	UUID HierarchyPanel::InstanceRootOf(Entity& entity) const
	{
		UUID root = entity.GetUUID();
		Entity current = entity;
		while (current.GetParent().IsValid())
		{
			const Entity parent = current.GetParent();
			if (!parent.HasComponent<PrefabComponent>()) break;
			root = parent.GetUUID();
			current = parent;
		}
		return root;
	}

	bool HierarchyPanel::DropPrefabAsset(EditorContext& context, Scene& scene, const UUID& parent, const std::string& path)
	{
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return false;

		const AssetHandle prefab = assets->FindAssetByFsPath(FileSystem::FromUtf8(path));
		const Basalt::AssetMetadata* metadata = prefab.IsValid() ? assets->GetMetadata(prefab) : nullptr;
		if (metadata == nullptr || metadata->Type != Basalt::AssetType::Prefab)
		{
			BS_CORE_WARN_TAG("Editor", "Dropping '{}' on the hierarchy needs a prefab asset of this project", path);
			return false;
		}

		const Result<uint64_t> pushed =
			PushCommand(context, CreateScope<InstantiatePrefabCommand>(prefab, parent, Scene::PrefabSpawnParams{}), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "Instantiating '{}' failed: {}", path, pushed.GetError().Message);
			return false;
		}
		return true;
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
		// Section 10.3.3: the clipboard holds the selected entities and their subtrees,
		// in the envelope `EntityClipboard` writes. The Edit menu of section 10.3 copies
		// the same selection the same way, so the two never disagree about the format.
		Scene& mutableScene = const_cast<Scene&>(scene);
		ImGui::SetClipboardText(EntityClipboard::BuildText(mutableScene, context.GetSelection()).c_str());
	}

	void HierarchyPanel::Paste(EditorContext& context, Scene& scene, const bool asChild)
	{
		const Json::Document entities = EntityClipboard::ReadText(ImGui::GetClipboardText());
		if (entities.is_null()) return;

		const Result<Entity> active = scene.FindEntityByUUID(context.GetSelection().GetActive());
		const UUID parent = asChild && active.IsOk() ? active.GetValue().GetUUID() : UUID::Invalid();

		const Result<uint64_t> pushed = EntityClipboard::Paste(context, entities, parent);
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
