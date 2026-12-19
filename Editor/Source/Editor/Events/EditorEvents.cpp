// The editor's event bus, Editor/Source/Editor/Events/EditorEvents.h.

#include "EditorEvents.h"

#include <algorithm>

namespace Basalt::Editor
{
	void EditorEvents::Publish(std::string_view type, const Json::Document& data)
	{
		EditorEvent event;
		event.Sequence = ++m_LatestSequence;
		event.Time = std::chrono::system_clock::now();
		event.Type = std::string(type);
		event.Data = data;

		m_Ring.push_back(std::move(event));
		// Section 11.4.17's ring: the oldest goes when a new one arrives past the
		// capacity, which is what `Dropped` reports on.
		while (m_Ring.size() > RingCapacity)
			m_Ring.pop_front();
	}

	EditorEventQueryResult EditorEvents::Query(uint64_t afterSequence, const std::vector<std::string>& types, size_t limit) const
	{
		EditorEventQueryResult result;
		for (const EditorEvent& event : m_Ring)
		{
			if (event.Sequence <= afterSequence) continue;
			if (!types.empty() && std::find(types.begin(), types.end(), event.Type) == types.end()) continue;
			result.Events.push_back(event);
		}

		// Anything the cursor asked for that is older than what is left in the ring has
		// been evicted, and the caller has to be told rather than left to conclude the
		// log is complete.
		if (!m_Ring.empty() && afterSequence > 0 && afterSequence < m_Ring.front().Sequence) result.Truncated = true;

		if (result.Events.size() > limit) result.Events.resize(limit);
		if (!result.Events.empty())
		{
			result.NextSequence = result.Events.back().Sequence;
		}
		else
		{
			result.NextSequence = std::max(afterSequence, m_LatestSequence);
		}
		return result;
	}

	uint64_t EditorEvents::GetOldestSequence() const
	{
		return m_Ring.empty() ? 0 : m_Ring.front().Sequence;
	}
} // namespace Basalt::Editor
