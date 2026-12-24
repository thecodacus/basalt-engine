// The hierarchy's search field, docs/design/10-Editor.md section 10.3.3 and
// docs/design/20-EditorUX.md section 20.6.5.
//
// The filter decides whether the tree hides anything at all, and therefore whether the
// panel can ever say "No entities match '<text>'". It was wrong in the direction that
// matters: the walk inserted every root before looking at any name, so `shown` held every
// root and the panel's "skip the roots that are not shown" never skipped one. The field
// accepted typing and the tree did not change, which is a control that tells its user
// nothing happened.

#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/Panels/HierarchyPanel.h"

#include <doctest.h>

using Basalt::Entity;
using Basalt::Scene;
using Basalt::UUID;
using Basalt::Editor::SearchMatches;

namespace
{
	// Three roots, the middle one with a named child: enough to tell "matches",
	// "ancestor of a match" and "unrelated" apart.
	struct Tree
	{
		UUID Camera;
		UUID Rig;
		UUID RigChild;
		UUID Light;
	};

	Tree BuildTree(Scene& scene)
	{
		const Entity camera = scene.CreateEntity("Main Camera");
		const Entity rig = scene.CreateEntity("Rig");
		const Entity child = scene.CreateEntity("Spotlight");
		const Entity light = scene.CreateEntity("Sun");
		[[maybe_unused]] const Basalt::Result<void> parented = scene.SetParent(child, rig);
		return Tree{ .Camera = camera.GetUUID(), .Rig = rig.GetUUID(), .RigChild = child.GetUUID(), .Light = light.GetUUID() };
	}
} // namespace

TEST_SUITE_BEGIN("Editor");
TEST_CASE("Hierarchy: search shows a match, its ancestors and its subtree")
{
	Basalt::Testing::TestEnvironment environment;
	Scene scene;
	const Tree tree = BuildTree(scene);

	SUBCASE("a match keeps the row and the path to it")
	{
		const std::unordered_set<UUID> shown = SearchMatches(scene, "spot");
		CHECK_MESSAGE(shown.contains(tree.RigChild), "the match itself is shown");
		CHECK_MESSAGE(shown.contains(tree.Rig), "its parent is shown, or the row is unreachable in the tree");
		CHECK_MESSAGE(!shown.contains(tree.Camera), "an unrelated root is hidden");
		CHECK_MESSAGE(!shown.contains(tree.Light), "an unrelated root is hidden");
	}

	SUBCASE("a match keeps its children")
	{
		// "Rig" matches; what is under it is shown whatever its own name is, which is what
		// makes a matched group readable rather than a list of one-offs.
		const std::unordered_set<UUID> shown = SearchMatches(scene, "rig");
		CHECK_MESSAGE(shown.contains(tree.Rig), "the match is shown");
		CHECK_MESSAGE(shown.contains(tree.RigChild), "everything under a match is shown");
		CHECK_MESSAGE(!shown.contains(tree.Camera), "an unrelated root is hidden");
	}

	SUBCASE("nothing matches")
	{
		// 20-EditorUX.md section 20.6.5's "No entities match" needs this to be empty.
		CHECK_MESSAGE(SearchMatches(scene, "zzz").empty(), "a search that matches nothing hides the whole tree");
	}

	SUBCASE("an empty needle matches everything")
	{
		CHECK_MESSAGE(SearchMatches(scene, "").empty(), "an empty search is not a filter; the panel draws every row");
	}
}
TEST_SUITE_END;
