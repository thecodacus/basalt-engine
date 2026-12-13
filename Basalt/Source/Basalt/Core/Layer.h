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

		// Editor only (when an ImGuiLayer exists), bottom layer first.
		virtual void OnImGuiRender() {}

		// Called top (last overlay) first; propagation stops when
		// event.Handled is true.
		virtual void OnEvent(Event& event) {}

		const std::string& GetName() const { return m_DebugName; }

	private:
		std::string m_DebugName;
	};
}
