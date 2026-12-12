#pragma once

namespace Basalt
{
	// A placeholder for the editor library that BasaltRuntime never links.
	// Real editor code (EditorLayer, EditorContext, ...) replaces it as the
	// milestones land.
	const char* GetEditorLibraryTag();
}
