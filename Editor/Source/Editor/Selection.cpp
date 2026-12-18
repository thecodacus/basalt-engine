#include "Selection.h"

#include "Basalt/Scene/Scene.h"

#include <algorithm>

namespace Basalt::Editor
{
	void Selection::Select(const UUID& id, const SelectionMode mode)
	{
		switch (mode)
		{
			case SelectionMode::Replace:
				m_IDs.assign(1, id);
				break;
			case SelectionMode::Add:
				if (!Contains(id))
				{
					m_IDs.push_back(id);
				}
				break;
			case SelectionMode::Toggle:
				if (const auto it = std::find(m_IDs.begin(), m_IDs.end(), id); it != m_IDs.end())
				{
					m_IDs.erase(it);
				}
				else
				{
					m_IDs.push_back(id);
				}
				break;
			case SelectionMode::Remove:
				std::erase(m_IDs, id);
				break;
		}
	}

	void Selection::Set(const std::vector<UUID>& ids)
	{
		m_IDs.clear();
		m_IDs.reserve(ids.size());
		for (const UUID& id : ids)
		{
			// The first occurrence wins, so the order of a drag-selection is the
			// order the panels report.
			if (std::find(m_IDs.begin(), m_IDs.end(), id) == m_IDs.end())
			{
				m_IDs.push_back(id);
			}
		}
	}

	bool Selection::Contains(const UUID& id) const
	{
		return std::find(m_IDs.begin(), m_IDs.end(), id) != m_IDs.end();
	}

	void Selection::Validate(Scene& scene)
	{
		std::erase_if(m_IDs, [&scene](const UUID& id) { return !scene.FindEntityByUUID(id).IsValid(); });
	}
} // namespace Basalt::Editor
