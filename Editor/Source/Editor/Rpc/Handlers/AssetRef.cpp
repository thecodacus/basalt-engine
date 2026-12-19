// The asset references of section 11.3.3, Editor/Source/Editor/Rpc/Handlers/AssetRef.h.

#include "AssetRef.h"

#include "Basalt/Core/UUID.h"
#include "Basalt/Serialization/JsonUtils.h"

namespace Basalt::Editor
{
	Result<AssetHandle> ResolveAssetRef(AssetManagerBase& assets, std::string_view reference, std::string_view param)
	{
		if (reference.empty())
		{
			return MakeError(ErrorCode::ValidationFailed, "{}: an asset reference is not empty", param);
		}

		// A handle first: 16 hex digits and nothing else in the project is spelled
		// that way, and a path could contain a '#' or a '/' that makes the string
		// ambiguous only in principle.
		const std::string text(reference);
		if (text.size() == 16)
		{
			const Result<UUID> parsed = UUID::FromString(text);
			if (parsed && assets.GetMetadata(parsed.GetValue()) != nullptr)
			{
				return parsed.GetValue();
			}
		}

		// Every other form is a key of the metadata registry: an assets-relative path,
		// an `engine://` built-in path and a `"<source>#<key>"` sub-asset are all
		// stored that way (04-AssetSystem.md section 4.2.3), so one scan answers all
		// three. It is a scan because the registry is keyed by handle and the caller
		// has a name; the assets of one project are a few hundred entries.
		for (const auto& [handle, metadata] : assets.GetAllMetadata())
		{
			if (metadata.Path == text)
			{
				return handle;
			}
		}
		return MakeError(ErrorCode::NotFound, "{}: '{}' is not in the project", param, text);
	}
} // namespace Basalt::Editor
