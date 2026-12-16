// Asset, the base of every asset object, docs/design/04-AssetSystem.md
// section 4.2.1.
//
// Assets are created only by asset managers and BuiltinAssets, and are held
// through Ref<Asset>: an asset lives until the last reference is released. An
// object is replaced in place by hot reload (ReplaceContents), so the Refs
// everyone holds keep pointing at the new data.

#pragma once

#include "Basalt/Asset/AssetTypes.h"

#include <cstdint>

namespace Basalt
{
	class AssetSerializer;

	class Asset
	{
	public:
		virtual ~Asset() = default;

		// An asset lives behind a Ref and is never copied: hot reload replaces
		// the contents of the object every holder already points at.
		Asset(const Asset&) = delete;
		Asset& operator=(const Asset&) = delete;

		// The concrete type of this object (section 4.2.1).
		[[nodiscard]] virtual AssetType GetAssetType() const = 0;

		// Moves every piece of data except the handle and the flags out of
		// `source` and bumps the version, which is how hot reload updates the
		// objects that already hold a Ref (section 4.7). `source` is the same
		// concrete type; the assert is the contract the callers keep.
		virtual void ReplaceContents(Asset& source) = 0;

		// Set by the asset manager when the object is registered, so it is not
		// part of the constructor.
		[[nodiscard]] AssetHandle GetHandle() const { return m_Handle; }
		[[nodiscard]] AssetFlags GetFlags() const { return m_Flags; }
		[[nodiscard]] bool HasFlag(AssetFlags flag) const { return (m_Flags & flag) == flag; }

		// Starts at 0 and grows on every ReplaceContents and every runtime edit
		// of the data; GPU caches compare it to decide whether to rebuild.
		[[nodiscard]] uint32_t GetVersion() const { return m_Version; }
		void IncrementVersion() { ++m_Version; }

	protected:
		Asset() = default;

		// Section 4.2.1: the handle and the flags are set by the manager that
		// registers the object, so those two are friends. AssetSerializer is one
		// because a cooked blob's identity comes from the pak entry, and the
		// object it decodes has to carry it before the manager caches it.
		friend class AssetManagerBase;
		friend class AssetSerializer;

		void SetHandle(AssetHandle handle) { m_Handle = handle; }
		void SetFlags(AssetFlags flags) { m_Flags = flags; }

		// Zero until the registering manager sets it: UUID() draws a random
		// value, and an unregistered asset must not look like a random handle.
		AssetHandle m_Handle = AssetHandle(0);
		AssetFlags m_Flags = AssetFlags::None;
		uint32_t m_Version = 0;
	};
}
