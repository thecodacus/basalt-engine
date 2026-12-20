// The `Assets` module and the `Asset` value, docs/design/09-Scripting.md
// section 9.6.9.
//
// A script asks for an asset by path or by handle and gets a value that names
// it. The value carries no bytes: `asset.ID`, `asset.Type` and `asset.Path` are
// answered by the asset manager of the scene being driven, so what a script
// reads follows a hot reload rather than the state of a snapshot.
//
// `PushScriptAsset` and `ReadScriptAsset` are the seam the rest of the engine
// needs. `Scene.Load` takes an `Asset`, and so will `UI.DrawImage` and the
// asset-valued script properties of 04-AssetSystem.md section 4.4.8; every one
// of them converts a Lua value with `ReadScriptAsset` and puts one on the stack
// with `PushScriptAsset`.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

struct lua_State;

namespace Basalt::Scripting
{
	class ScriptEngine;

	// The registry name of the metatable every `Asset` value shares. It is a name
	// rather than a constant in a .cpp because pushing a value and reading one
	// happen in different files.
	[[nodiscard]] constexpr const char* AssetMetatableName()
	{
		return "Basalt.Asset";
	}

	// Describes the two functions and the three fields of section 9.6.9 for the
	// reference and the coverage report (section 9.5.1).
	void DescribeScriptAssets(ScriptApiRegistry& registry);

	// Installs the `Assets` global and the `Asset` metatable on `state`, counting
	// every call against `registry`. The asset manager is found through `engine`
	// on every call: a session outlives the scenes it runs in, and the manager
	// belongs to the scene.
	void BindScriptAssets(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine);

	// Puts the `Asset` value of `handle` on the stack. An invalid handle pushes
	// nil, because a value that names nothing is nothing for a script to hold.
	void PushScriptAsset(lua_State* state, AssetHandle handle);

	// True when `index` holds an `Asset` value; `handle` then receives its handle.
	// Anything else, including nil, gives false and leaves `handle` untouched.
	[[nodiscard]] bool ReadScriptAsset(lua_State* state, int index, AssetHandle& handle);
} // namespace Basalt::Scripting
