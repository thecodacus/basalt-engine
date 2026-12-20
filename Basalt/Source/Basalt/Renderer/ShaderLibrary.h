// ShaderLibrary, docs/design/06-Renderer.md section 6.3.4. Loads compiled
// SPIR-V permutations out of the ShaderMake blob file, caches blobs and
// shaders, and is the only place in the engine that touches the blob.
//
// Blob file layout (02-RepoAndBuild.md section 2.2.7): the engine reads
// engine://Shaders/<file>_<entry>.spirv through the VFS, so .pak packaging and
// the editor's hot reload need no special case. The "engine" root is mounted
// next to the executable (Application, 03-Renderer chapter); tests mount the
// build directory themselves.

#pragma once

#include "Basalt/Core/Base.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	class VirtualFileSystem;

	// One permutation define (06 section 6.3.4).
	struct ShaderDefine
	{
		std::string Name;
		int32_t Value = 0;
	};

	// Loads and caches shader permutations. Main-thread only (06 section
	// 6.1.6); the device and the VFS are non-owning and must outlive it.
	class ShaderLibrary
	{
	public:
		ShaderLibrary(const ShaderLibrary&) = delete;
		ShaderLibrary& operator=(const ShaderLibrary&) = delete;
		ShaderLibrary(ShaderLibrary&&) = delete;
		ShaderLibrary& operator=(ShaderLibrary&&) = delete;

		ShaderLibrary(nvrhi::IDevice* device, VirtualFileSystem* fileSystem);
		~ShaderLibrary();

		// Returns a non-null handle when the permutation exists. <file> is a
		// source path without extension ("Present", "Editor/Grid",
		// "IBL/BrdfLut"); the blob entry looked up is <file>_<entry>.spirv.
		// A missing entry logs once per (file, entry, defines) key and
		// returns a null handle (13-Testing.md section 13.4).
		nvrhi::ShaderHandle Get(
			std::string_view file, std::string_view entry, nvrhi::ShaderType type, std::span<const ShaderDefine> defines = {});

		// Discards cached blobs and shaders so the next Get reloads from disk
		// (editor hot reload, 06 section 6.3.4). Callers then clear their
		// PipelineCache and re-create materials.
		void Reload();

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
