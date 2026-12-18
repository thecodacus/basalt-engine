// The importer interface, docs/design/04-AssetSystem.md section 4.4: the input
// to one import, its output, and the abstract importer one instance of which
// exists per asset type.
//
// Importers are pure functions of (source bytes, settings, existing sub-asset
// handles). They never touch the registry, the ECS or the GPU; the one exception
// is `ImportResult::GpuStage`, which the manager runs on the main thread.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class ShaderLibrary;
}

namespace Basalt::Editor
{
	// Section 4.4's ImportContext.
	struct ImportContext
	{
		AssetHandle Handle = AssetHandle(0);
		AssetType Type = AssetType::None;
		// Absolute.
		std::filesystem::path SourcePath;
		// Assets-relative, the form the logs and the `.meta` files use.
		std::string AssetsRelativePath;
		// Validated, defaults filled in.
		Json::Document Settings;
		// From the `.meta`: reuse these handles for matching keys.
		std::map<std::string, AssetHandle> ExistingSubAssets;
		// Polled between expensive steps; on true the importer returns
		// ErrorCode::Cancelled. Owned by the import job, which outlives the
		// import: the manager cancels and waits before it destroys one.
		const std::atomic<bool>* CancelRequested = nullptr;
	};

	// Section 4.4's ImportedSubAsset.
	struct ImportedSubAsset
	{
		// "<Type>:<Name>" (section 4.4.4).
		std::string Key;
		AssetType Type = AssetType::None;
		AssetHandle Handle;
		// Runtime blob bytes (section 4.6.2).
		std::vector<uint8_t> Blob;
		std::vector<AssetHandle> Dependencies;
	};

	// Section 4.4's ImportResult.
	struct ImportResult
	{
		std::vector<uint8_t> Blob;
		std::vector<ImportedSubAsset> SubAssets;
		std::vector<AssetHandle> Dependencies;
		// Each already prefixed with the asset path when logged.
		std::vector<std::string> Warnings;
		// Only the importers that need the GPU set it (EnvironmentMap). It runs
		// on the main thread after the CPU part and returns the final blob.
		// NOTE (M6.1): the environment-map importer is the first user.
		//
		// The shader library is 06-Renderer.md section 6.3's, which the editor has from
		// Renderer::Initialize (01-Architecture.md section 1.6.1 step 12) and hands to the
		// manager, because the IBL passes of section 6.7 are shaders like every other
		// pass. Null means there is no device-backed renderer to ask, and the stage fails.
		std::function<Result<std::vector<uint8_t>>(GraphicsDevice&, ShaderLibrary*)> GpuStage;
	};

	class Importer
	{
	public:
		Importer() = default;
		Importer(const Importer&) = delete;
		Importer& operator=(const Importer&) = delete;
		virtual ~Importer() = default;

		[[nodiscard]] virtual AssetType GetAssetType() const = 0;
		// Lowercase, with the dot.
		[[nodiscard]] virtual std::span<const std::string_view> GetExtensions() const = 0;
		// Bump whenever the output changes; part of the derived-data key
		// (section 4.5).
		[[nodiscard]] virtual uint32_t GetVersion() const = 0;
		// Section 4.4.1's defaults for this type.
		[[nodiscard]] virtual Json::Document GetDefaultSettings() const = 0;
		// Unknown keys are ignored with a Warn, out-of-range values clamped with
		// a Warn, wrong JSON types an Error and the default.
		[[nodiscard]] virtual Result<void> ValidateSettings(const Json::Document& settings) const = 0;
		// False for the cheap JSON/text types.
		[[nodiscard]] virtual bool UsesDerivedDataCache() const { return true; }

		// Runs on a worker thread.
		[[nodiscard]] virtual Result<ImportResult> Import(const ImportContext& context) = 0;
	};
} // namespace Basalt::Editor
