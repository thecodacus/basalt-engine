// The miniaudio virtual-file-system bridge, docs/design/08-Audio.md section 8.2.
//
// miniaudio reads every clip through ma_vfs_callbacks. EngineAudioVfs implements
// that table over the engine's VirtualFileSystem, so a clip loads from the loose
// Assets/ folder in the editor and from a raw pak entry at runtime through the
// same code. It is a struct because miniaudio casts the ma_vfs* it is handed to
// a ma_vfs_callbacks* -- Callbacks must therefore be the first member, which is
// why this header, and not one outside Audio/, includes miniaudio.h
// (02-RepoAndBuild.md section 2.2.6).

#pragma once

#include "Basalt/Core/Base.h"

// miniaudio.h is a C header whose inline helpers use C-style casts; the
// diagnostic is scoped to the include, as in AudioProbe.cpp. MSVC has no such
// pragma and reports an unknown one as C4068, so the guard keeps it off there.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
#include <miniaudio.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace Basalt
{
	class VirtualFileSystem;

	struct EngineAudioVfs
	{
		// Must be first: miniaudio casts the ma_vfs* to ma_vfs_callbacks*.
		ma_vfs_callbacks Callbacks;

		// The virtual file system every read goes through. Non-owning; null until
		// Initialize and null again after Shutdown.
		VirtualFileSystem* Vfs = nullptr;

		// Stores the virtual file system and fills Callbacks with the static
		// trampolines of section 8.2.
		void Initialize(VirtualFileSystem& vfs);

		// Clears the virtual file system pointer. The callbacks stay filled; the
		// engine is gone by the time miniaudio could call them again.
		void Shutdown();
	};
} // namespace Basalt
