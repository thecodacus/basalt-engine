#include "EditorApplication.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "EditorContext.h"
#include "EditorLayer.h"
#include "ImGui/ImGuiLayer.h"
#include "Panels/ViewportPanel.h"
#include "Rpc/AgentCommandsDoc.h"
#include "Rpc/BatchFile.h"

namespace Basalt::Editor
{
	namespace
	{
		// The three RPC switches of 11-AgentControl.md section 11.2.2, read off the
		// already-parsed command line. An out-of-range port is left as "auto" with a
		// warning rather than a failure: a caller that typed --rpc-port 99999 wants an
		// editor, and the port it gets is in the info file either way.
		EditorLayer::RpcOptions RpcOptionsFromCommandLine(const ParsedCommandLine& commandLine)
		{
			EditorLayer::RpcOptions options;
			if (commandLine.Has("no-rpc")) options.Enabled = false;
			if (commandLine.Has("rpc-port"))
			{
				const int64_t port = commandLine.GetInteger("rpc-port");
				if (port >= 0 && port <= 65535)
				{
					// 0 means "pick one", which is what an absent option means too.
					if (port > 0) options.Port = static_cast<uint16_t>(port);
				}
				else
				{
					BS_CORE_WARN_TAG("Rpc", "--rpc-port {} is not a port; picking one instead", port);
				}
			}
			if (commandLine.Has("rpc-info-file")) options.InfoFile = commandLine.GetPath("rpc-info-file");
			return options;
		}
		// Section 10.1.4.2's `--run-batch`. BasaltEditor read the file before the
		// application existed -- a batch that does not parse is a usage error and exits
		// 2 before a window -- so this second read cannot fail on a malformed file,
		// and a failure here is logged rather than thrown at a caller that is already
		// inside a running editor.
		EditorLayer::BatchOptions BatchOptionsFromCommandLine(const ParsedCommandLine& commandLine)
		{
			EditorLayer::BatchOptions options;
			if (!commandLine.Has("run-batch")) return options;

			const std::filesystem::path source = commandLine.GetPath("run-batch");
			const Result<BatchSpecification> specification = LoadBatchFile(source);
			if (specification.IsError())
			{
				BS_CORE_ERROR_TAG("Batch", "could not read {}: {}", FileSystem::ToUtf8(source), specification.GetError().Message);
				return options;
			}

			options.Requested = true;
			options.SourcePath = source;
			options.Specification = specification.GetValue();
			if (commandLine.Has("batch-output")) options.OutputPath = commandLine.GetPath("batch-output");
			return options;
		}

		// 09-Scripting.md section 9.8 with 13-Testing.md section 13.4.4's `--run-tests`.
		// The run itself happens in the layer's first frame with a project open, so the
		// only thing to decide here is what it was asked for. The filter default is `*`:
		// a project that is asked to test itself tests all of it.
		EditorLayer::TestRunOptions TestRunOptionsFromCommandLine(const ParsedCommandLine& commandLine)
		{
			EditorLayer::TestRunOptions options;
			if (!commandLine.Has("run-tests")) return options;
			options.Requested = true;
			options.Batch.Filter = commandLine.Has("test-filter") ? commandLine.GetString("test-filter") : std::string{ "*" };
			options.Batch.Coverage = commandLine.Has("coverage");
			if (commandLine.Has("test-report")) options.Batch.ReportPath = commandLine.GetPath("test-report");
			if (commandLine.Has("coverage-report")) options.CoverageReportPath = commandLine.GetPath("coverage-report");
			return options;
		}

		// 13-Testing.md section 13.9's `--benchmark <frames>`. The frame count is
		// validated as a command line option (1..100000, exit 2 outside it), so all
		// that is left here is where the report goes: section 10.1.4's default is the
		// project's own `.basalt/perf.json`, and the run fills that in once a project
		// is open.
		BenchmarkOptions BenchmarkOptionsFromCommandLine(const ParsedCommandLine& commandLine)
		{
			BenchmarkOptions options;
			if (!commandLine.Has("benchmark")) return options;
			options.Requested = true;
			// The range is the option's own (1..100000, 10-Editor.md section 10.1.4),
			// so the parser has already refused anything outside it.
			options.Frames = static_cast<uint32_t>(commandLine.GetInteger("benchmark"));
			if (commandLine.Has("benchmark-report")) options.ReportPath = commandLine.GetPath("benchmark-report");
			return options;
		}

		// Section 10.1.4's `--generate-docs <dir>` and 09-Scripting.md section 9.5.6's
		// `--generate-script-docs <dir>`. Unlike `--run-batch` there is nothing to read
		// first: the only thing that can fail is the write, and that happens in the
		// layer's first frame, once the registry exists.
		EditorLayer::DocsOptions DocsOptionsFromCommandLine(const ParsedCommandLine& commandLine)
		{
			EditorLayer::DocsOptions options;
			options.AgentRequested = commandLine.Has("generate-docs");
			options.ScriptRequested = commandLine.Has("generate-script-docs");
			if (options.AgentRequested)
				options.OutputDirectory = commandLine.GetPath("generate-docs");
			else if (options.ScriptRequested)
				options.OutputDirectory = commandLine.GetPath("generate-script-docs");
			options.Requested = options.AgentRequested || options.ScriptRequested;
			return options;
		}
	} // namespace

	EditorApplication::EditorApplication(const ApplicationSpecification& specification) : Application(specification)
	{
		// 10 section 10.1.1 step 1: the engine scheme is mounted at the executable
		// directory, so engine assets and the editor's own resources resolve the same
		// way from a build tree and from an installed one.
		const Result<void> mounted = m_FileSystem.MountDirectory("engine", PlatformUtils::GetExecutableDirectory(), false);
		BS_CORE_VERIFY(
			mounted.IsOk(), "Could not mount the engine scheme: {}", mounted.IsError() ? mounted.GetError().Message : "unknown error");

		GraphicsDeviceSpecification deviceSpecification;
		deviceSpecification.EnableValidation = GetSpecification().EnableVulkanValidation;

		if (GetSpecification().NullGpu)
		{
			BS_CORE_INFO_TAG("Editor", "Null GPU: the editor runs without a Vulkan device");
		}
		else
		{
			Result<Scope<GraphicsDevice>> device = GraphicsDevice::Create(GetWindow(), deviceSpecification);
			BS_CORE_VERIFY(
				device.IsOk(), "Could not create the graphics device: {}", device.IsError() ? device.GetError().Message : "unknown error");
			m_Device = std::move(device).GetValue();
		}

		// Section 6.1.7 step 2: the shader library, the pipeline cache and the
		// built-in textures. The viewport of section 10.3.1 renders through a
		// SceneRenderer, and that is what these are for. A null GPU has no device to
		// initialise them with, and a headless editor renders nothing at all.
		if (m_Device != nullptr)
		{
			const Result<void> renderer = Renderer::Initialize(*m_Device, m_FileSystem);
			BS_CORE_VERIFY(renderer.IsOk(), "Could not initialise the renderer: {}",
				renderer.IsError() ? renderer.GetError().Message : "unknown error");
		}

		// Section 10.1.2: the worker pool lives as long as the editor context
		// that hands tasks to it, and the context is owned by the layer.
		unsigned int hardware = std::max(1U, std::thread::hardware_concurrency());
		m_Pool = std::make_unique<ThreadPool>(std::max(1U, hardware - 1));

		// 10 section 10.1: there is no ImGui in --headless, and a null GPU has no
		// device to draw it with either.
		ImGuiLayer* imguiLayer = nullptr;
		if (!GetSpecification().Headless && m_Device != nullptr)
		{
			Scope<ImGuiLayer> imGui = CreateScope<ImGuiLayer>(*m_Device, GetWindow(), m_FileSystem);
			imguiLayer = imGui.get();
			// An overlay: the ImGui layer draws on top of everything, and nothing
			// updates it (EditorLayer drives its frame, section 10.1.1 step 9).
			PushOverlay(std::move(imGui));
			m_ImGuiLayer = imguiLayer;
		}

		Scope<EditorLayer> layer = CreateScope<EditorLayer>(*m_Pool, m_Device.get(), imguiLayer, &m_FileSystem);

		// 11-AgentControl.md section 11.2.2: the RPC options come off the command
		// line, and they have to be set before the layer is pushed, because pushing
		// it is what starts the server. The specification carries the parsed command
		// line already, so no second parse happens here.
		layer->SetRpcOptions(RpcOptionsFromCommandLine(GetSpecification().CommandLine));
		layer->SetBatchOptions(BatchOptionsFromCommandLine(GetSpecification().CommandLine));
		layer->SetDocsOptions(DocsOptionsFromCommandLine(GetSpecification().CommandLine));
		layer->SetTestRunOptions(TestRunOptionsFromCommandLine(GetSpecification().CommandLine));
		layer->SetBenchmarkOptions(BenchmarkOptionsFromCommandLine(GetSpecification().CommandLine));

		// The layer stack keeps the only owner afterwards; m_EditorLayer only
		// observes it so the destructor can pop the layer.
		m_EditorLayer = layer.get();
		PushLayer(std::move(layer));
	}

	EditorApplication::~EditorApplication()
	{
		// Section 10.1.1 steps 1-8: the layer runs the shutdown order from its
		// OnDetach, before the device and the pool it borrowed go away. The ImGui
		// layer goes first: it holds the shader library and the device handles.
		if (m_ImGuiLayer != nullptr)
		{
			Scope<Layer> popped = PopLayer(m_ImGuiLayer);
			BS_CORE_ASSERT(popped.get() == m_ImGuiLayer, "PopLayer refused to remove the ImGui layer");
			m_ImGuiLayer = nullptr;
		}
		if (m_EditorLayer != nullptr)
		{
			Scope<Layer> popped = PopLayer(m_EditorLayer);
			BS_CORE_ASSERT(popped.get() == m_EditorLayer, "PopLayer refused to remove the editor layer");
			m_EditorLayer = nullptr;
		}
		// The renderer goes before the device it borrowed (section 6.1.7).
		Renderer::Shutdown();
		m_Device.reset();
		m_Pool.reset();
	}

	EditorLayer& EditorApplication::GetEditorLayer()
	{
		BS_CORE_ASSERT(m_EditorLayer != nullptr, "The editor layer does not exist yet");
		return *m_EditorLayer;
	}

	bool EditorApplication::IsProjectOpen()
	{
		return m_EditorLayer != nullptr && m_EditorLayer->GetContext().IsProjectOpen();
	}

	void EditorApplication::ConfigureInputViewport(glm::vec2& origin, glm::vec2& size, bool& gameHasFocus)
	{
		gameHasFocus = false;
		EditorLayer* layer = m_EditorLayer;
		ViewportPanel* viewport = layer != nullptr ? layer->GetViewportPanel() : nullptr;
		if (viewport == nullptr) return;

		// The panel measures the image in ImGui's logical coordinates and the input
		// system works in framebuffer pixels, so a scaled desktop or a Retina display
		// converts here -- the same ratio GlfwWindow applies to a cursor position.
		const glm::vec4 image = viewport->GetImageRect();
		if (image.z <= 0.0f || image.w <= 0.0f) return;

		Window& window = GetWindow();
		const int windowWidth = static_cast<int>(window.GetWidth());
		const int windowHeight = static_cast<int>(window.GetHeight());
		if (windowWidth <= 0 || windowHeight <= 0) return;
		const float scale = static_cast<float>(window.GetFramebufferWidth()) / static_cast<float>(windowWidth);

		origin = glm::vec2(image.x, image.y) * scale;
		size = glm::vec2(image.z, image.w) * scale;

		// Focus follows the pointer over the game view, and only in play mode: the
		// panel measures it while it draws, so this reads the previous frame's answer,
		// which is the lag a pointer has anyway. Injected input is unaffected by this
		// flag (03-CoreSystems.md section 3.6.3), so an agent drives a game in a
		// headless editor either way.
		gameHasFocus = layer->GetContext().IsPlaying() && viewport->IsHovered();
	}
} // namespace Basalt::Editor
