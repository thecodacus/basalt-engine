// EventDispatcher, docs/design/03-CoreSystems.md section 3.5.3.

#pragma once

#include "Basalt/Core/Events/Event.h"

namespace Basalt
{
	// Dispatches one event to type-specific handlers. Constructed with the
	// event; Dispatch<T> returns false when the event is not a T, otherwise
	// it calls the handler with the event cast to T&, ORs the handler's
	// result into Handled and returns true (03 section 3.5.3).
	class EventDispatcher
	{
	public:
		explicit EventDispatcher(Event& event) : m_Event(event) {}

		template<typename T, typename F>
		bool Dispatch(const F& function)
		{
			if (m_Event.GetEventType() != T::GetStaticType()) return false;
			const bool result = function(static_cast<T&>(m_Event));
			m_Event.Handled = m_Event.Handled || result;
			return true;
		}

	private:
		Event& m_Event;
	};
}
