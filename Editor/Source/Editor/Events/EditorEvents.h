// The editor's event bus, docs/design/11-AgentControl.md section 11.4.17:
// the ring `events.poll` reads.
//
// The engine has its own events (03-CoreSystems.md section 3.4), but those are
// per-frame input, window and entity events for layers to react to. This is the
// other direction: what has *happened* in the editor, kept long enough for an
// agent that was not connected at the time to ask about it afterwards. The two
// have their own sequence numbers, and neither feeds the other.
//
// A ring of 10,000 entries, exactly like the log's (03-CoreSystems.md section
// 3.2): an event that has been evicted is gone, and `events.poll` says so
// through its `Dropped` flag rather than pretending the list is complete.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <chrono>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// One published event. `Data` is whatever the type's table in section
	// 11.4.17 says it carries; the bus does not interpret it.
	struct EditorEvent
	{
		uint64_t Sequence = 0; // 1, 2, 3, ... per process; never reused
		std::chrono::system_clock::time_point Time{};
		std::string Type;
		Json::Document Data = Json::Document::object();
	};

	// The result of `EditorEvents::Query`, shaped like the log's own query result.
	struct EditorEventQueryResult
	{
		std::vector<EditorEvent> Events; // oldest first
		uint64_t NextSequence = 0;       // pass as `afterSequence` next time
		bool Truncated = false;          // true if events after the cursor were already evicted
	};

	class EditorEvents
	{
	public:
		// Section 11.4.17's ring.
		static constexpr size_t RingCapacity = 10000;

		// Publishes one event. `data` is stored as given. Main thread only, like
		// the rest of the editor's state.
		void Publish(std::string_view type, const Json::Document& data);

		// The events after `afterSequence`, oldest first, at most `limit` of them.
		// An empty `types` asks for every type.
		[[nodiscard]] EditorEventQueryResult Query(uint64_t afterSequence, const std::vector<std::string>& types, size_t limit) const;

		// The last sequence published, 0 for none.
		[[nodiscard]] uint64_t GetLatestSequence() const { return m_LatestSequence; }
		// The oldest sequence still in the ring, or 0 when it is empty.
		[[nodiscard]] uint64_t GetOldestSequence() const;

		[[nodiscard]] size_t Size() const { return m_Ring.size(); }

	private:
		std::deque<EditorEvent> m_Ring;
		uint64_t m_LatestSequence = 0;
	};
} // namespace Basalt::Editor
