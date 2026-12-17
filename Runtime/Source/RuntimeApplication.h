// RuntimeApplication, docs/design/01-Architecture.md section 1.9.2: the
// `Application` BasaltRuntime runs on. It owns the window (through Application)
// and the graphics device, and pushes the layer the command line asked for.
//
// Today that is only the temporary `--demo-scene` layer of M5.7; the game boot
// of M15 (game.json, paks, the Lua script) replaces it.

#pragma once

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

namespace Basalt
{
	class GraphicsDevice;

	/// The runtime's Application: the window, the graphics device and the layers
	/// the command line selects.
	class RuntimeApplication : public Application
	{
	public:
		explicit RuntimeApplication(const ApplicationSpecification& specification);
		~RuntimeApplication() override;

		RuntimeApplication(const RuntimeApplication&) = delete;
		RuntimeApplication& operator=(const RuntimeApplication&) = delete;

	private:
		Scope<GraphicsDevice> m_Device;
		// The mount the shader library reads its SPIR-V blobs from (06-Renderer.md
		// section 6.3.4). Declared after the device so it outlives it, and the
		// library holds a pointer into it for the device's lifetime.
		VirtualFileSystem m_FileSystem;
		// Non-owning: the layer stack owns the layer, and ~Application pops it
		// before the device goes away.
		Layer* m_Layer = nullptr;
	};
} // namespace Basalt
