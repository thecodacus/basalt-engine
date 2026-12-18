// Selection, docs/design/10-Editor.md section 10.1.2: the editor's selected
// entities, one ordered list of UUIDs whose last entry is the active entity.
//
// The selection stores UUIDs and never Entity handles, so it survives
// Scene::Copy into play mode, and a change to it is not undoable.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"

#include <vector>

namespace Basalt
{
	class Scene;
}

namespace Basalt::Editor
{
	// How Select combines with the current selection (section 10.1.2).
	enum class SelectionMode : uint8_t
	{
		Replace = 0,
		Add,
		Toggle,
		Remove,
	};

	class Selection
	{
	public:
		// Replace is only this entity; Add appends when it is not there; Toggle
		// removes it when it is and appends when it is not; Remove takes it out.
		void Select(const UUID& id, SelectionMode mode = SelectionMode::Replace);

		// Replaces the selection, keeps the order and drops duplicates, keeping the
		// first occurrence.
		void Set(const std::vector<UUID>& ids);

		void Clear() { m_IDs.clear(); }

		[[nodiscard]] bool Contains(const UUID& id) const;

		[[nodiscard]] bool IsEmpty() const { return m_IDs.empty(); }
		[[nodiscard]] size_t GetCount() const { return m_IDs.size(); }

		// In selection order; the last one is the active entity.
		[[nodiscard]] const std::vector<UUID>& GetAll() const { return m_IDs; }

		// The active entity, or the null UUID when nothing is selected.
		[[nodiscard]] UUID GetActive() const { return m_IDs.empty() ? UUID::Invalid() : m_IDs.back(); }

		// Drops the UUIDs the scene does not hold (section 10.1.2: it runs once per
		// frame, before the panels draw).
		void Validate(Scene& scene);

	private:
		std::vector<UUID> m_IDs;
	};
} // namespace Basalt::Editor
