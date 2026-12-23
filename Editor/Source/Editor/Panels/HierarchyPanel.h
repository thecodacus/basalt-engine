// HierarchyPanel, docs/design/10-Editor.md section 10.3.3: the tree of the edit
// scene's entities, in RelationshipComponent order.
//
// Every mutation goes through an EditorCommand on the undo stack (section 10.4),
// so what the panel does and what `basaltctl` does are the same operations.

#pragma once

#include "../ImGui/TreeRows.h"
#include "Basalt/Core/UUID.h"
#include "EditorPanel.h"

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Basalt
{
	class Entity;
	class Scene;
}

namespace Basalt::Editor
{
	// Which entities the hierarchy's search field shows (10-Editor.md section 10.3.3):
	// everything that matches, its ancestors -- so the row is reachable in the tree --
	// and, under a match, its whole subtree.
	//
	// A free function and not a member of the panel because the panel cannot be drawn in
	// a test without a scene, a context and a window, and the filter is the part that can
	// be wrong: it decides whether the tree hides anything at all, and therefore whether
	// 20-EditorUX.md section 20.6.5's "no entities match" state can ever appear.
	//
	// An empty needle matches everything, which is represented by an empty set; callers
	// test the needle first, as the panel does.
	[[nodiscard]] std::unordered_set<UUID> SearchMatches(Scene& scene, std::string_view needle);

	class HierarchyPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Scene Hierarchy"; }

		void OnImGuiRender(EditorContext& context) override;
		void OnEvent(EditorContext& context, Event& event) override;

		// Section 10.3.2: dropping a Prefab asset out of the Content Browser onto a row
		// instantiates it as that row's last child, and onto the panel's empty space as
		// a root. `parent` is the null UUID for the latter. False, with one warning, when
		// the file is not a prefab of this project: a drop that cannot do what it looks
		// like it does says so in the Console rather than in silence.
		//
		// Public because the gesture is Dear ImGui's and cannot be arranged from a test
		// -- a drag payload needs a real drag -- while the thing worth testing is the
		// drop's answer.
		bool DropPrefabAsset(EditorContext& context, Scene& scene, const UUID& parent, const std::string& path);

		// The root of the instance `entity` belongs to: the topmost ancestor that is
		// itself marked as one, which is what section 10.3.2's "Unpack Prefab" acts on.
		// Public for the same reason as the drop above: it is the menu item's answer,
		// and it is the half of that item that can be wrong.
		[[nodiscard]] UUID InstanceRootOf(Entity& entity) const;

	private:
		// One prefab command from the row menu, logged where it happens like the rest of
		// the menu's.
		void PushPrefabCommand(EditorContext& context, auto command, const char* what) const;

		// One row of the tree, recursively: the active checkbox, the name in the
		// section 10.3.3 colours, the selection and the drag-and-drop.
		void DrawEntityRow(EditorContext& context, Scene& scene, Entity entity, int depth, const std::string& needle,
			const std::unordered_set<UUID>& shown);

		// The row while its name is being edited (section 10.3.3: F2 or a slow second
		// click; Enter commits, Escape cancels).
		void DrawRenameRow(EditorContext& context, Scene& scene, Entity& entity);

		// The tree's guide lines, drawn once every row is known (section 10.3.3).
		void DrawTreeLines();

		// Every row's share of the tree's lines, recorded while the rows are drawn and
		// drawn once the whole hierarchy is known.
		std::vector<TreeRows::GuideRow> m_GuideRows;

		// The right-click menu of one row, and the "+" button's create menu.
		void DrawRowMenu(EditorContext& context, Scene& scene, Entity& entity);
		void DrawCreateMenu(EditorContext& context, Scene& scene);

		// Section 10.3's list of things to create, one menu item per kind, each
		// creating an entity under `parent` (a root when `parent` is the null UUID).
		// The "+" button and the row menu's "Create Child" share it with the Entity
		// menu of 10-Editor.md section 10.3.
		void DrawCreateItems(EditorContext& context, Scene& scene, const UUID& parent);

		// Section 10.3.3's drag-reparent: `dragged` becomes the last child of
		// `newParent`, or a root when that is the null UUID. A no-op when the drop
		// would put an entity inside itself.
		void ReparentTo(EditorContext& context, Scene& scene, const UUID& dragged, const UUID& newParent);

		// The rows between `anchor` and `to` in draw order, for a Shift-click.
		[[nodiscard]] std::vector<UUID> VisibleRange(
			const Scene& scene, const UUID& to, const UUID& anchor, const std::string& needle, const std::unordered_set<UUID>& shown);

		// The section 10.3.3 clipboard: Copy writes the selection, Paste creates it
		// with fresh IDs, as roots or as children of the active entity. Both are
		// `EntityClipboard` with the system clipboard as the medium; the Edit menu of
		// section 10.3 calls the same two.
		void CopySelected(EditorContext& context, const Scene& scene) const;
		void Paste(EditorContext& context, Scene& scene, bool asChild);

		void StartRename(const UUID& id);
		void EndRename();

		// Section 10.3.3's search: an empty filter shows every entity.
		std::string m_Search;
		// The row being renamed and what has been typed into it.
		UUID m_Renaming = UUID::Invalid();
		std::string m_RenameBuffer;
		// The row the last plain click landed on: a Shift-click ranges from it.
		UUID m_SelectAnchor = UUID::Invalid();
	};
} // namespace Basalt::Editor
