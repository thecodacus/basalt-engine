// The cooking half of the exporter. See Cooker.h.

#include "Editor/Export/Cooker.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/EditorContext.h"
#include "Editor/Export/ScriptLiterals.h"
#include "Editor/Project/Project.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <string_view>

namespace Basalt
{
	namespace
	{
		// 04-AssetSystem.md section 4.6.1's rule 3: the three calls whose string
		// argument names an asset the export has to carry even though nothing in
		// the scene graph references it.
		constexpr std::string_view AssetCalls[] = { "Assets.Get", "Scene.Instantiate", "Scene.Load" };

		// A built-in lives at an `engine://` path and is created in code by the
		// runtime, so section 4.6.1 keeps it out of the game pak: "built-in
		// generated assets are not packed".
		bool IsBuiltInPath(const std::string& path)
		{
			return path.starts_with("engine://");
		}

		// The assets-relative half of an `assets://` path.
		std::string AssetsRelative(std::string_view vfsPath)
		{
			constexpr std::string_view prefix = "assets://";
			return vfsPath.starts_with(prefix) ? std::string(vfsPath.substr(prefix.size())) : std::string(vfsPath);
		}

		// Every regular file under `root`, with paths relative to `root` and
		// forward slashes. Order does not matter: PakWriter sorts the entries.
		void WalkFiles(const std::filesystem::path& root, std::vector<std::string>& out)
		{
			std::error_code error;
			if (!std::filesystem::exists(root, error)) return;
			for (const auto& entry : std::filesystem::recursive_directory_iterator(root, error))
			{
				if (error) break;
				if (!entry.is_regular_file()) continue;
				std::string relative = FileSystem::ToUtf8(entry.path().lexically_relative(root));
				std::replace(relative.begin(), relative.end(), '\\', '/');
				out.push_back(std::move(relative));
			}
		}
	} // namespace

	uint64_t Cooker::RawFileHandle(std::string_view path)
	{
		const std::span<const uint8_t> bytes{ reinterpret_cast<const uint8_t*>(path.data()), path.size() };
		return FileSystem::HashBytes(bytes) | 0x8000000000000000ULL;
	}

	Result<std::vector<PackedAsset>> Cooker::CollectAssets(const Editor::Project& project) const
	{
		Editor::EditorAssetManager* assets = m_Context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "the editor has no asset manager");

		const Editor::ProjectFile& file = project.GetFile();
		std::vector<PackedAsset> out;
		std::set<uint64_t> seen;

		// Rules 1, 2 and 4: the build scenes, the always-include list and every
		// script. A script is packed whole because a `require` target is not
		// statically known.
		std::vector<AssetHandle> queue = file.BuildScenes;
		queue.insert(queue.end(), file.AlwaysInclude.begin(), file.AlwaysInclude.end());
		std::vector<std::string> scriptPaths;
		for (const auto& [handle, metadata] : assets->GetAllMetadata())
		{
			if (metadata.Type != AssetType::Script) continue;
			scriptPaths.push_back(metadata.Path);
			queue.push_back(handle);
		}

		// Rule 3: every literal those scripts pass to the three calls.
		for (const std::string& path : scriptPaths)
		{
			const AssetHandle scriptHandle = assets->FindAssetByPath(path);
			if (!scriptHandle.IsValid()) continue;
			const Ref<ScriptAsset> script = assets->GetAsset<ScriptAsset>(scriptHandle);
			if (script == nullptr) continue;

			std::vector<LiteralHit> hits;
			FindLuaCallLiterals(script->GetSource(), AssetCalls, hits);
			for (const LiteralHit& hit : hits)
			{
				// A literal that names nothing is W003's business and has already
				// been reported; there is nothing to pack.
				const AssetHandle referenced = assets->FindAssetByPath(hit.Value);
				if (referenced.IsValid()) queue.push_back(referenced);
			}
		}

		// Rule 5: the transitive closure, breadth first so a diamond cooks once.
		// Everything the walk reaches is packed, not only the seeds: a scene's
		// materials, textures, clips and font are what the game actually loads, and
		// a pak holding the seed alone leaves the runtime with an error asset for
		// every one of them.
		std::vector<AssetHandle> ordered;
		std::vector<AssetHandle> frontier;
		for (const AssetHandle handle : queue)
		{
			if (seen.insert(handle.GetValue()).second)
			{
				ordered.push_back(handle);
				frontier.push_back(handle);
			}
		}

		while (!frontier.empty())
		{
			std::vector<AssetHandle> next;
			for (const AssetHandle handle : frontier)
			{
				const AssetMetadata* metadata = assets->GetMetadata(handle);
				if (metadata == nullptr || metadata->State == AssetState::Missing) continue;
				for (const AssetHandle dependency : assets->GetDependencies(handle))
				{
					if (!seen.insert(dependency.GetValue()).second) continue;
					ordered.push_back(dependency);
					next.push_back(dependency);
				}
			}
			frontier = std::move(next);
		}

		for (const AssetHandle handle : ordered)
		{
			const AssetMetadata* metadata = assets->GetMetadata(handle);
			// Rule 6: a model is never packed, but its used sub-assets are, and
			// they arrived above as dependencies of the model itself.
			if (metadata == nullptr || metadata->Type == AssetType::Model) continue;
			// Built-ins are created in code by the runtime (section 4.6.1).
			if (IsBuiltInPath(metadata->Path)) continue;
			out.push_back(PackedAsset{ handle, metadata->Path, metadata->Type });
		}

		// Sorted so two exports of the same project compare equal before the pak
		// sorts them again; a diff of the inputs is easier to read than a diff of
		// the bytes.
		std::sort(out.begin(), out.end(),
			[](const PackedAsset& left, const PackedAsset& right)
			{
				if (left.Path != right.Path) return left.Path < right.Path;
				return left.Handle.GetValue() < right.Handle.GetValue();
			});
		return out;
	}

	Result<std::vector<uint8_t>> Cooker::CookBlob(const PackedAsset& entry) const
	{
		Editor::EditorAssetManager* assets = m_Context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "the editor has no asset manager");

		const Ref<Asset> asset = assets->GetAsset(entry.Handle);
		if (asset == nullptr) return MakeError(ErrorCode::ImportFailed, "'{}' could not be loaded to be cooked", entry.Path);

		// Section 4.6.2: the blob is the asset. An EnvironmentMap needs a device
		// because its two cubes exist nowhere on the CPU (section 4.2.2).
		return AssetSerializer::Serialize(*asset, m_Context.GetDevice());
	}

	Result<CookedPakInputs> Cooker::CookGameAssets(const Editor::Project& project, const std::vector<PackedAsset>& set) const
	{
		Editor::EditorAssetManager* assets = m_Context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "the editor has no asset manager");

		CookedPakInputs cooked;
		cooked.Blobs.reserve(set.size());
		cooked.Inputs.reserve(set.size() * 2);
		auto& blobs = cooked.Blobs;
		auto& inputs = cooked.Inputs;

		for (const PackedAsset& entry : set)
		{
			const Result<std::vector<uint8_t>> blob = CookBlob(entry);
			if (blob.IsError())
				return Result<CookedPakInputs>(
					MakeError(blob.GetError().Code, "'{}' could not be cooked: {}", entry.Path, blob.GetError().Message));
			blobs.push_back(std::move(blob.GetValue()));
			inputs.push_back(PakInput{
				.Handle = entry.Handle.GetValue(),
				.Type = static_cast<uint32_t>(entry.Type),
				.Path = entry.Path,
				.Blob = blobs.back(),
				.Store = false,
			});

			// Rule 7: the encoded audio of a packed clip is a second, stored entry
			// at the same path, because an audio format is already compressed and
			// streaming has to read byte ranges of it directly (section 4.6.3).
			if (entry.Type != AssetType::AudioClip) continue;
			const Ref<AudioClip> clip = assets->GetAsset<AudioClip>(entry.Handle);
			if (clip == nullptr) continue;
			const std::string rawPath = AssetsRelative(clip->GetVfsPath());
			const Result<std::vector<uint8_t>> encoded =
				FileSystem::ReadBytes(project.GetAssetsDirectory() / FileSystem::FromUtf8(rawPath));
			if (encoded.IsError())
				return MakeError(
					encoded.GetError().Code, "the encoded audio of '{}' could not be read: {}", rawPath, encoded.GetError().Message);
			blobs.push_back(std::move(encoded.GetValue()));
			inputs.push_back(PakInput{
				.Handle = RawFileHandle(rawPath),
				.Type = static_cast<uint32_t>(AssetType::None),
				.Path = rawPath,
				.Blob = blobs.back(),
				.Store = true,
			});
		}
		return cooked;
	}

	Result<CookedPakInputs> Cooker::CookEngineAssets() const
	{
		Editor::EditorAssetManager* assets = m_Context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "the editor has no asset manager");

		CookedPakInputs cooked;
		auto& blobs = cooked.Blobs;
		auto& inputs = cooked.Inputs;

		// The file-backed built-ins, through the same cooker as everything else
		// (section 4.6.1). A manager that never baked them has nothing to write,
		// and an export without a font or a sky is not the export the section
		// describes, so a missing one fails rather than being skipped.
		const AssetHandle builtIns[] = { AssetHandle(BuiltinAssets::FontDefault), AssetHandle(BuiltinAssets::EnvironmentDefaultSky) };
		for (const AssetHandle handle : builtIns)
		{
			const AssetMetadata* metadata = assets->GetMetadata(handle);
			if (metadata == nullptr)
				return MakeError(ErrorCode::InvalidState, "the built-in asset {} is not registered", handle.GetValue());
			const Ref<Asset> asset = assets->GetAsset(handle);
			if (asset == nullptr) return MakeError(ErrorCode::InvalidState, "the built-in asset '{}' could not be loaded", metadata->Path);

			const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*asset, m_Context.GetDevice());
			if (blob.IsError())
				return MakeError(
					blob.GetError().Code, "the built-in asset '{}' could not be cooked: {}", metadata->Path, blob.GetError().Message);
			blobs.push_back(std::move(blob.GetValue()));
			inputs.push_back(PakInput{
				.Handle = handle.GetValue(),
				.Type = static_cast<uint32_t>(metadata->Type),
				.Path = metadata->Path,
				.Blob = blobs.back(),
				.Store = false,
			});
		}

		// The raw engine files the runtime reads through `engine://`, as raw
		// entries. A raw entry's path is what is left of the virtual path once
		// the scheme is stripped (03-CoreSystems.md section 3.8.3), so the
		// entries carry `Shaders/...` and not `engine://Shaders/...`.
		const auto addRawDirectory = [&blobs, &inputs](const std::filesystem::path& directory, std::string_view entryPrefix) -> Result<void>
		{
			std::vector<std::string> files;
			WalkFiles(directory, files);
			std::sort(files.begin(), files.end());
			for (const std::string& relative : files)
			{
				// Editor shaders and the editor's own resources exist only next to
				// the editor and are never packed (section 4.6.1).
				if (relative.starts_with("Editor/")) continue;
				const std::string entryPath = std::string(entryPrefix) + relative;
				const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(directory / FileSystem::FromUtf8(relative));
				if (bytes.IsError())
					return MakeError(bytes.GetError().Code, "'{}' could not be read: {}", entryPath, bytes.GetError().Message);
				blobs.push_back(std::move(bytes.GetValue()));
				inputs.push_back(PakInput{
					.Handle = RawFileHandle(entryPath),
					.Type = static_cast<uint32_t>(AssetType::None),
					.Path = entryPath,
					.Blob = blobs.back(),
					.Store = false,
				});
			}
			return Result<void>{};
		};

		if (const Result<void> added = addRawDirectory(PlatformUtils::GetExecutableDirectory() / "Shaders", "Shaders/"); added.IsError())
			return MakeError(added.GetError().Code, "{}", added.GetError().Message);

		// The font source of the built-in default font. The runtime bakes it at
		// start-up exactly as the editor does (section 4.9), so the bytes it
		// bakes from have to ship with the game; the cooked font entry above is
		// what a runtime that loads rather than bakes would read.
		if (const Result<void> added = addRawDirectory(PlatformUtils::GetExecutableDirectory() / "Resources" / "Fonts", "Resources/Fonts/");
			added.IsError())
			return MakeError(added.GetError().Code, "{}", added.GetError().Message);

		return cooked;
	}
} // namespace Basalt
