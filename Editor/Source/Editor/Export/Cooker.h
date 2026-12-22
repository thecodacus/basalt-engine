// The cooking half of the exporter: what gets packed (04-AssetSystem.md
// section 4.6.1) and the runtime blob of each entry (section 4.6.2), which
// 12-Export.md section 12.2's steps 2 to 5 write into the two paks.
//
// The cooker never touches the graphics device except where an asset cannot be
// read back without one: an EnvironmentMap's two cubes exist only on the GPU
// (04 section 4.2.2), so `AssetSerializer::Serialize` reads them back through
// Renderer/CubeReadback.h and the caller has to hand it a device.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/FileSystem/PakWriter.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;

	namespace Editor
	{
		class EditorContext;
		class Project;
	} // namespace Editor

	// One entry of the packing set, before it has a blob.
	struct PackedAsset
	{
		AssetHandle Handle;
		// The assets-relative path, which is also the pak entry's path.
		std::string Path;
		AssetType Type = AssetType::None;
	};

	// Section 12.2 step 3's output. A `PakInput` borrows its blob rather than
	// copying it -- a texture is megabytes -- so the blobs and the entries live in
	// one object and die together. Moving the pair keeps every span valid: moving a
	// vector of vectors moves the inner buffers' pointers, not their data.
	struct CookedPakInputs
	{
		std::vector<std::vector<uint8_t>> Blobs;
		std::vector<PakInput> Inputs;
	};

	// Section 12.2's steps 2 to 5, minus the writing, which the exporter does.
	class Cooker
	{
	public:
		explicit Cooker(Editor::EditorContext& context) : m_Context(context) {}

		// 04-AssetSystem.md section 4.6.1's seven rules: the build scenes, the
		// always-include list, every literal a script passes to `Assets.Get`,
		// `Scene.Instantiate` or `Scene.Load`, every script, and the transitive
		// closure of their dependencies -- with models replaced by their used
		// sub-assets and nothing from the reserved built-in range.
		[[nodiscard]] Result<std::vector<PackedAsset>> CollectAssets(const Editor::Project& project) const;

		// Section 12.2 step 3 for the game pak: one runtime blob per entry of the
		// set, plus the encoded source of every packed AudioClip as a stored raw
		// entry (04 section 4.6.3).
		[[nodiscard]] Result<CookedPakInputs> CookGameAssets(const Editor::Project& project, const std::vector<PackedAsset>& set) const;

		// Section 12.2 step 5: `Basalt.pak`. The file-backed built-ins -- the
		// default font and the default sky -- cooked through the same cooker as
		// everything else, and the shader binaries next to the editor executable
		// as raw entries. Editor shaders are never packed: they exist only next
		// to the editor (04 section 4.6.1).
		[[nodiscard]] Result<CookedPakInputs> CookEngineAssets() const;

		// The handle of a raw-file entry: XXH3-64 of the path with the top bit
		// set, which no asset handle can have (04 section 4.6.3).
		[[nodiscard]] static uint64_t RawFileHandle(std::string_view path);

	private:
		// One entry's blob, or the error that says why it has none.
		[[nodiscard]] Result<std::vector<uint8_t>> CookBlob(const PackedAsset& entry) const;

		Editor::EditorContext& m_Context;
	};
} // namespace Basalt
