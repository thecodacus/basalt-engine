// LayerStack, docs/design/03-CoreSystems.md section 3.5.2.
//
// Owns the layers as an ordered list of Scope<Layer>, bottom to top: the
// normal layers, then the overlays above them. Changes requested while a
// frame is executing are queued by Application and applied at frame step 11
// (01 section 1.6.3), so iteration is never invalidated.

#pragma once

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Layer.h"

#include <algorithm>
#include <vector>

namespace Basalt
{
	class LayerStack
	{
	public:
		LayerStack() = default;
		~LayerStack()
		{
			// Application detaches every layer explicitly (03 section
			// 3.5.2), so the stack must be empty here.
			BS_CORE_ASSERT(m_Layers.empty(), "LayerStack destroyed with layers still attached");
		}

		LayerStack(const LayerStack&) = delete;
		void operator=(const LayerStack&) = delete;

		// Inserts above the other normal layers and below all overlays.
		void PushLayer(Scope<Layer> layer)
		{
			m_Layers.insert(m_Layers.begin() + static_cast<std::ptrdiff_t>(m_OverlayStart), std::move(layer));
			// A normal layer was added, so the overlay start moves up by one.
			++m_OverlayStart;
		}

		// Inserts on top.
		void PushOverlay(Scope<Layer> overlay) { m_Layers.push_back(std::move(overlay)); }

		// Removes and returns ownership; nullptr if not found among the
		// normal layers.
		Scope<Layer> PopLayer(Layer* layer)
		{
			const auto end = m_Layers.begin() + static_cast<std::ptrdiff_t>(m_OverlayStart);
			const auto it =
				std::find_if(m_Layers.begin(), end, [layer](const Scope<Layer>& candidate) { return candidate.get() == layer; });
			if (it == end) return nullptr;
			Scope<Layer> result = std::move(*it);
			m_Layers.erase(it);
			--m_OverlayStart;
			return result;
		}

		// Removes and returns ownership; nullptr if not found among the
		// overlays.
		Scope<Layer> PopOverlay(Layer* overlay)
		{
			const auto it = std::find_if(m_Layers.begin() + static_cast<std::ptrdiff_t>(m_OverlayStart), m_Layers.end(),
				[overlay](const Scope<Layer>& candidate) { return candidate.get() == overlay; });
			if (it == m_Layers.end()) return nullptr;
			// Removing an overlay leaves the normal count (and so
			// m_OverlayStart) untouched.
			Scope<Layer> result = std::move(*it);
			m_Layers.erase(it);
			return result;
		}

		// Bottom to top.
		auto begin() { return m_Layers.begin(); }
		auto end() { return m_Layers.end(); }
		auto begin() const { return m_Layers.begin(); }
		auto end() const { return m_Layers.end(); }

		// Top to bottom.
		auto rbegin() { return m_Layers.rbegin(); }
		auto rend() { return m_Layers.rend(); }
		auto rbegin() const { return m_Layers.rbegin(); }
		auto rend() const { return m_Layers.rend(); }

	private:
		std::vector<Scope<Layer>> m_Layers;
		// Index where the overlays start; equals the number of normal layers,
		// so everything below is a normal layer and everything at or above is
		// an overlay.
		size_t m_OverlayStart = 0;
	};
}
