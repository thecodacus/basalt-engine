#include "HierarchyCommands.h"

#include "../EditorContext.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/SceneSerializer.h"

namespace Basalt::Editor
{
	// --- CreateEntityCommand ---

	CreateEntityCommand::CreateEntityCommand(Json::Document entityData, UUID parent, int32_t siblingIndex)
		: m_EntityData(std::move(entityData)),
		  m_Parent(parent),
		  m_SiblingIndex(siblingIndex)
	{
	}

	Result<void> CreateEntityCommand::Execute(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		Scene& scene = *editScene;

		const Json::Document* idField = Json::FindMember(m_EntityData, "ID");
		if (idField == nullptr || !idField->is_string())
		{
			return MakeError(ErrorCode::ValidationFailed, "the entity data has no ID");
		}
		// Section 10.4.1 rule 7: the ID is fixed by the data and every redo
		// recreates the entity under it.
		UUID created;
		BS_TRY_ASSIGN(created, Json::ToUUID(*idField, "/Entities/0/ID"));
		m_CreatedID = created;

		if (scene.FindEntityByUUID(m_CreatedID).IsValid())
		{
			return MakeError(ErrorCode::AlreadyExists, "entity {} is already in the edit scene", m_CreatedID.ToString());
		}
		if (m_Parent.IsValid() && !scene.FindEntityByUUID(m_Parent).IsValid())
		{
			return MakeError(ErrorCode::NotFound, "the parent {} is not in the edit scene", m_Parent.ToString());
		}

		// The document holds one entity in the `Entities` array shape, so the
		// serializer does the wiring: components, name, parent and children.
		Json::Document array = Json::Document::array();
		array.push_back(m_EntityData);
		std::vector<Entity> createdEntities;
		BS_TRY_ASSIGN(createdEntities, SceneSerializer::DeserializeEntities(array, scene));
		if (createdEntities.empty())
		{
			return MakeError(ErrorCode::ValidationFailed, "the entity data created no entity");
		}

		Entity entity = createdEntities.front();
		if (m_Parent.IsValid())
		{
			// The command's parent is not in the entity data, so the serializer did not
			// wire it: an entity created under a selection has to end up under it with
			// its own local transform, not the parent's world pose folded in.
			const Entity parent = scene.FindEntityByUUID(m_Parent);
			if (!parent.IsValid())
			{
				return MakeError(ErrorCode::NotFound, "the parent {} is not in the edit scene", m_Parent.ToString());
			}
			const Result<void> parented = scene.SetParent(entity, parent, false);
			if (parented.IsError()) return parented.GetError();
		}
		BS_RETURN_IF_ERROR(SetSiblingIndexSafe(scene, entity, m_SiblingIndex));
		return {};
	}

	Result<void> CreateEntityCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		Entity entity = editScene->FindEntityByUUID(m_CreatedID);
		if (entity.IsValid())
		{
			// DestroyEntity is immediate in Edit (05-ECS-Scene.md section 5.7.2).
			editScene->DestroyEntity(entity);
		}
		return {};
	}

	std::string CreateEntityCommand::GetDescription() const
	{
		const Json::Document* name = Json::FindMember(m_EntityData, "Name");
		if (name != nullptr && name->is_string())
		{
			return "Create '" + name->get<std::string>() + "'";
		}
		return "Create entity";
	}

	// --- DestroyEntityCommand ---

	DestroyEntityCommand::DestroyEntityCommand(UUID entityID) : EntityCommandBase(entityID)
	{
	}

	Result<void> DestroyEntityCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		if (!m_Captured)
		{
			m_Subtree = SceneSerializer::SerializeEntities(*editScene, entity);
			Entity parent = entity.GetParent();
			m_Parent = parent.IsValid() ? parent.GetUUID() : UUID::Invalid();
			m_SiblingIndex = GetSiblingIndex(*editScene, entity);
			m_Captured = true;
		}

		editScene->DestroyEntity(entity);
		return {};
	}

	Result<void> DestroyEntityCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		if (editScene->FindEntityByUUID(m_EntityID).IsValid())
		{
			return MakeError(ErrorCode::AlreadyExists, "entity {} is back in the edit scene", m_EntityID.ToString());
		}

		if (m_Parent.IsValid() && !editScene->FindEntityByUUID(m_Parent).IsValid())
		{
			return MakeError(
				ErrorCode::NotFound, "the parent {} of {} is no longer in the edit scene", m_Parent.ToString(), m_EntityID.ToString());
		}

		std::vector<Entity> restored;
		BS_TRY_ASSIGN(restored, SceneSerializer::DeserializeEntities(m_Subtree, *editScene));
		if (restored.empty())
		{
			return MakeError(ErrorCode::CorruptAsset, "the stored subtree holds no entity");
		}
		// The serializer appends the root to its parent's children; put it back
		// where it was.
		Entity restoredEntity = restored.front();
		BS_RETURN_IF_ERROR(SetSiblingIndexSafe(*editScene, restoredEntity, m_SiblingIndex));
		return {};
	}

	std::string DestroyEntityCommand::GetDescription() const
	{
		return "Destroy " + EntityLabel();
	}

	// --- DuplicateEntityCommand ---

	DuplicateEntityCommand::DuplicateEntityCommand(UUID sourceID, uint32_t count, glm::vec3 offset)
		: EntityCommandBase(sourceID),
		  m_Count(count),
		  m_Offset(offset)
	{
	}

	Result<void> DuplicateEntityCommand::Execute(EditorContext& context)
	{
		Entity source;
		BS_TRY_ASSIGN(source, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		if (m_Count == 0)
		{
			return MakeError(ErrorCode::ValidationFailed, "duplicating an entity zero times");
		}

		// The IDs of every copy are generated once, in pre-order, so that a redo
		// makes the same entities (section 10.4.1 rule 7).
		if (m_CreatedIDs.empty())
		{
			std::vector<Entity> subtree;
			SceneSerializer::CollectSubtree(source, subtree);
			for (uint32_t copy = 0; copy < m_Count; ++copy)
			{
				std::vector<UUID> ids;
				ids.reserve(subtree.size());
				for (size_t index = 0; index < subtree.size(); ++index)
				{
					ids.emplace_back();
				}
				m_CreatedIDs.push_back(std::move(ids));
			}
		}

		for (uint32_t copy = 0; copy < m_Count; ++copy)
		{
			Entity duplicate = editScene->DuplicateEntity(source, m_CreatedIDs[copy]);
			if (!duplicate.IsValid())
			{
				return MakeError(ErrorCode::Unknown, "duplicating {} failed", EntityLabel());
			}
			// Section 10.4.2: copy i sits i x Offset away from the source.
			TransformComponent& transform = duplicate.GetComponent<TransformComponent>();
			transform.Translation += m_Offset * static_cast<float>(copy + 1);
			editScene->NotifyTransformChanged(duplicate);
		}
		return {};
	}

	Result<void> DuplicateEntityCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));

		// The copies are destroyed from the last one, so the pre-order UUIDs of the
		// earlier ones still resolve while this runs.
		for (size_t copy = m_CreatedIDs.size(); copy > 0; --copy)
		{
			for (const UUID& id : m_CreatedIDs[copy - 1])
			{
				Entity entity = editScene->FindEntityByUUID(id);
				if (entity.IsValid())
				{
					editScene->DestroyEntity(entity);
				}
			}
		}
		return {};
	}

	std::string DuplicateEntityCommand::GetDescription() const
	{
		return "Duplicate " + EntityLabel() + " x" + std::to_string(m_Count);
	}

	// --- SetParentCommand ---

	SetParentCommand::SetParentCommand(UUID entityID, UUID newParent, bool keepWorld, int32_t newSiblingIndex)
		: EntityCommandBase(entityID),
		  m_NewParent(newParent),
		  m_NewSiblingIndex(newSiblingIndex),
		  m_KeepWorld(keepWorld)
	{
	}

	Result<void> SetParentCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		if (m_NewParent.IsValid() && !editScene->FindEntityByUUID(m_NewParent).IsValid())
		{
			return MakeError(ErrorCode::NotFound, "the new parent {} is not in the edit scene", m_NewParent.ToString());
		}
		if (entity.GetUUID() == m_NewParent)
		{
			return MakeError(ErrorCode::ValidationFailed, "an entity cannot be its own parent");
		}
		Entity newParent = m_NewParent.IsValid() ? editScene->FindEntityByUUID(m_NewParent) : Entity{};

		if (!m_Captured)
		{
			Entity oldParent = entity.GetParent();
			m_OldParent = oldParent.IsValid() ? oldParent.GetUUID() : UUID::Invalid();
			m_OldSiblingIndex = GetSiblingIndex(*editScene, entity);
			m_OldLocal = ReadTransform(entity);
			m_Captured = true;
		}

		// Scene::SetParent rejects a cycle with ValidationFailed and leaves the
		// hierarchy alone (05-ECS-Scene.md section 5.3.2).
		BS_RETURN_IF_ERROR(editScene->SetParent(entity, newParent, m_KeepWorld));
		BS_RETURN_IF_ERROR(SetSiblingIndexSafe(*editScene, entity, m_NewSiblingIndex));

		// Section 10.4.2 stores both poses: the one the entity had before, and the
		// one the reparent left it with.
		m_NewLocal = ReadTransform(entity);
		return {};
	}

	Result<void> SetParentCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));

		Entity oldParent = m_OldParent.IsValid() ? editScene->FindEntityByUUID(m_OldParent) : Entity{};
		// keepWorldTransform is false: the command stores the local pose it has to
		// restore, and re-solving it against the old parent would compute a third
		// one.
		BS_RETURN_IF_ERROR(editScene->SetParent(entity, oldParent, false));
		BS_RETURN_IF_ERROR(SetSiblingIndexSafe(*editScene, entity, m_OldSiblingIndex));
		WriteTransform(*editScene, entity, m_OldLocal);
		return {};
	}

	std::string SetParentCommand::GetDescription() const
	{
		return "Reparent " + EntityLabel();
	}

	// --- RenameEntityCommand ---

	RenameEntityCommand::RenameEntityCommand(UUID entityID, std::string_view newName)
		: EntityCommandBase(entityID),
		  m_NewName(SanitizeName(newName))
	{
	}

	Result<void> RenameEntityCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		if (m_NewName.empty())
		{
			return MakeError(ErrorCode::ValidationFailed, "the new name is empty");
		}
		if (!m_Captured)
		{
			m_OldName = entity.GetName();
			m_Captured = true;
		}

		entity.SetName(m_NewName);
		return {};
	}

	Result<void> RenameEntityCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		entity.SetName(m_OldName);
		return {};
	}

	std::string RenameEntityCommand::GetDescription() const
	{
		return "Rename " + EntityLabel() + " to '" + m_NewName + "'";
	}

	// --- SetActiveCommand ---

	SetActiveCommand::SetActiveCommand(UUID entityID, bool active) : EntityCommandBase(entityID), m_New(active)
	{
	}

	Result<void> SetActiveCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		if (!m_Captured)
		{
			m_Old = entity.IsActiveSelf();
			m_Captured = true;
		}
		entity.SetActive(m_New);
		return {};
	}

	Result<void> SetActiveCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		entity.SetActive(m_Old);
		return {};
	}

	std::string SetActiveCommand::GetDescription() const
	{
		return std::string{ m_New ? "Activate " : "Deactivate " } + EntityLabel();
	}
} // namespace Basalt::Editor
