// Layer, docs/design/03-CoreSystems.md section 3.5.2.
//
// The base class of every layer. All hooks are virtual with empty default
// bodies; OnEvent runs top (last overlay) first and propagation stops when
// event.Handled is true.

#pragma once

#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/Time.h"

#include <string>
#include <utility>

namespace Basalt
{
	class Layer
	{
	public:
		explicit Layer(std::string debugName = "Layer") : m_DebugName(std::move(debugName)) {}

		virtual ~Layer() = default;

		// Called after insertion into the layer stack.
		virtual void OnAttach() {}

		// Called before removal; also during Application shutdown.
		virtual void OnDetach() {}

		// Called every frame, bottom layer first.
		virtual void OnUpdate(Timestep ts) {}

		// Editor only (when an ImGuiLayer exists), bottom layer first. The Dist
		// runtime has neither ImGui nor an editor, so the hook does not exist
		// there: the Dist symbol check reads the linker map (01 section 1.5),
		// and a vtable slot named OnImGuiRender would match it.
#if !BS_DIST
		virtual void OnImGuiRender() {}
#endif

		// Called top (last overlay) first; propagation stops when
		// event.Handled is true.
		virtual void OnEvent(Event& event) {}

		const std::string& GetName() const { return m_DebugName; }

	private:
		std::string m_DebugName;
	};
}
