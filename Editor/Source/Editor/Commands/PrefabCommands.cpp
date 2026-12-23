// The prefab EditorCommands, Editor/Source/Editor/Commands/PrefabCommands.h.

#include "PrefabCommands.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../EditorContext.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/PrefabSystem.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "CommandUtils.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// The asset manager of the open project, or InvalidState. Every prefab command
		// writes or reads an asset, so none of them runs without one.
		Result<EditorAssetManager*> Assets(EditorContext& context)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr)
			{
				return MakeError(ErrorCode::InvalidState, "no project is open");
			}
			return assets;
		}

		std::vector<UUID> SubtreeUUIDs(Entity root)
		{
			std::vector<Entity> members;
			PrefabSystem::CollectPrefabSubtree(root, members);
			std::vector<UUID> ids;
			ids.reserve(members.size());
			for (const Entity& entity : members)
				ids.push_back(entity.GetUUID());
			return ids;
		}

		// The document a prefab asset holds right now, for a command that has to put
		// it back on undo.
		Json::Document DocumentOf(EditorAssetManager& assets, AssetHandle handle)
		{
			Ref<Asset> asset = assets.GetAsset(handle);
			auto prefab = std::dynamic_pointer_cast<Prefab>(asset);
			return prefab != nullptr ? prefab->GetDocument() : Json::Document();
		}

		// Section 5.6.5 step 4's save. An asset write that failed is the caller's
		// problem, not a warning: the instance would no longer match its prefab.
		Result<void> WriteBack(EditorAssetManager& assets, AssetHandle handle, const Json::Document& document)
		{
			const Result<void> written = assets.SetAssetData(handle, document);
			if (written.IsError())
			{
				BS_CORE_ERROR_TAG("Editor", "Could not write the prefab back: {}", written.GetError().Message);
				return MakeError(written.GetError().Code, "{}", written.GetError().Message);
			}
			return {};
		}
	} // namespace

	// --- create ---

	CreatePrefabCommand::CreatePrefabCommand(UUID entityID, std::string path, bool overwrite)
		: EntityCommandBase(entityID),
		  m_Path(std::move(path)),
		  m_Overwrite(overwrite)
	{
	}

	Result<void> CreatePrefabCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);
		EditorAssetManager* assets = nullptr;
		BS_TRY_ASSIGN(assets, Assets(context));

		if (m_Prefab.IsValid())
		{
			// A redo: the file is already there, so only the instance link is made.
			PrefabSystem::CreatePrefabInstance(*editScene, entity, m_Prefab);
			return {};
		}

		const AssetHandle existing = assets->FindAssetByPath(m_Path);
		if (existing.IsValid())
		{
			// Section 11.4.8's `Overwrite`: an existing prefab is replaced rather than
			// appended to, and only when the caller asked for it.
			if (!m_Overwrite) return MakeError(ErrorCode::ValidationFailed, "'{}' already exists; pass Overwrite to replace it", m_Path);
			const Ref<Prefab> taken = assets->GetAsset<Prefab>(existing);
			if (taken == nullptr || taken->GetAssetType() != AssetType::Prefab)
				return MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab", m_Path);

			const Result<Json::Document> replaced = PrefabSystem::CreatePrefabDocument(*editScene, entity);
			if (replaced.IsError()) return MakeError(replaced.GetError().Code, "{}", replaced.GetError().Message);
			const Result<void> saved = assets->SetAssetData(existing, replaced.GetValue());
			if (saved.IsError()) return MakeError(saved.GetError().Code, "{}", saved.GetError().Message);
			m_Prefab = existing;
			PrefabSystem::CreatePrefabInstance(*editScene, entity, m_Prefab);
			return {};
		}

		m_Subtree = SubtreeUUIDs(entity);
		const Result<Json::Document> document = PrefabSystem::CreatePrefabDocument(*editScene, entity);
		if (document.IsError())
		{
			return MakeError(document.GetError().Code, "{}", document.GetError().Message);
		}

		const Result<AssetHandle> created = assets->CreateAsset(AssetType::Prefab, m_Path, document.GetValue());
		if (created.IsError())
		{
			// Section 5.6.2 step 1 already unpacked any nested instance, and that part
			// is not undone by a failed write, so say so rather than leaving the scene
			// silently different from what the caller asked for.
			BS_CORE_WARN_TAG("Editor", "Prefab '{}' was not written; nested instances in it stay unpacked", m_Path);
			return created.GetError();
		}

		m_Prefab = created.GetValue();
		PrefabSystem::CreatePrefabInstance(*editScene, entity, m_Prefab);
		m_Subtree = SubtreeUUIDs(entity);
		return {};
	}

	Result<void> CreatePrefabCommand::Undo(EditorContext& context)
	{
		// Section 11.4.8: undo removes the instance link and keeps the file.
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		PrefabSystem::Unpack(entity);
		return {};
	}

	std::string CreatePrefabCommand::GetDescription() const
	{
		return "Create prefab '" + m_Path + "' from " + EntityLabel();
	}

	// --- instantiate ---

	InstantiatePrefabCommand::InstantiatePrefabCommand(AssetHandle prefab, UUID parent, Scene::PrefabSpawnParams params)
		: m_Prefab(prefab),
		  m_Parent(parent),
		  m_Params(std::move(params))
	{
	}

	Result<void> InstantiatePrefabCommand::Execute(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		EditorAssetManager* assets = nullptr;
		BS_TRY_ASSIGN(assets, Assets(context));

		// The parent the caller named, which section 5.6.3 step 4 puts the instance's
		// root under. It travels in the spawn params, so a caller that filled them in
		// itself and one that named an entity both end up with the same answer.
		Scene::PrefabSpawnParams spawn = m_Params;
		if (m_Parent.IsValid())
		{
			const Entity parent = editScene->FindEntityByUUID(m_Parent);
			if (!parent.IsValid())
			{
				return MakeError(ErrorCode::NotFound, "entity {} is not in the edit scene", m_Parent.ToString());
			}
			spawn.Parent = parent;
		}

		// Section 5.6.3 step 2: the ids recorded on the first execution, so a redo
		// creates the same entities rather than new ones.
		const std::span<const UUID> forced(m_Created);
		Entity root = editScene->InstantiatePrefab(m_Prefab, spawn, forced);
		if (!root.IsValid())
		{
			return MakeError(ErrorCode::NotFound, "prefab {} could not be instantiated", m_Prefab.ToString());
		}

		if (m_Created.empty())
		{
			std::vector<Entity> members;
			PrefabSystem::CollectPrefabSubtree(root, members);
			m_Created.reserve(members.size());
			for (const Entity& entity : members)
				m_Created.push_back(entity.GetUUID());
		}
		m_Root = root.GetUUID();
		m_RootName = root.GetName();
		(void)assets;
		return {};
	}

	Result<void> InstantiatePrefabCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		for (const UUID& id : m_Created)
		{
			const Entity entity = editScene->FindEntityByUUID(id);
			if (entity.IsValid()) editScene->DestroyEntity(entity);
		}
		return {};
	}

	std::string InstantiatePrefabCommand::GetDescription() const
	{
		const std::string& name = m_RootName.empty() ? m_Root.ToString() : m_RootName;
		return "Instantiate prefab into '" + name + "'";
	}

	// --- apply overrides ---

	ApplyPrefabOverridesCommand::ApplyPrefabOverridesCommand(UUID entityID, std::vector<std::string> fields)
		: EntityCommandBase(entityID),
		  m_Fields(std::move(fields))
	{
	}

	Result<void> ApplyPrefabOverridesCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);
		EditorAssetManager* assets = nullptr;
		BS_TRY_ASSIGN(assets, Assets(context));

		const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		if (marker == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab instance", entity.GetName());
		}
		m_Prefab = marker->Prefab;

		if (m_PreviousDocument.is_null())
		{
			m_PreviousDocument = DocumentOf(*assets, m_Prefab);
			std::vector<Entity> members;
			PrefabSystem::CollectPrefabSubtree(entity, members);
			for (const Entity& member : members)
			{
				const PrefabComponent* on = member.TryGetComponent<PrefabComponent>();
				if (on != nullptr && !on->Overrides.empty()) m_PreviousOverrides.emplace_back(member.GetUUID(), on->Overrides);
			}
		}

		// Section 11.4.8's `Fields`: only the named paths are applied, so the claims
		// left out step aside for the duration and go back untouched afterwards.
		std::vector<std::pair<UUID, std::string>> deferred;
		if (!m_Fields.empty())
		{
			std::vector<Entity> members;
			PrefabSystem::CollectPrefabSubtree(entity, members);
			for (Entity member : members)
			{
				PrefabComponent* on = member.TryGetComponent<PrefabComponent>();
				if (on == nullptr) continue;
				std::vector<std::string> kept;
				for (const std::string& path : on->Overrides)
				{
					if (std::find(m_Fields.begin(), m_Fields.end(), path) != m_Fields.end())
						kept.push_back(path);
					else
						deferred.emplace_back(member.GetUUID(), path);
				}
				on->Overrides = kept;
			}
		}

		const Result<Json::Document> document = PrefabSystem::ApplyOverrides(*editScene, *assets, m_Prefab, entity);
		if (document.IsError())
		{
			return MakeError(document.GetError().Code, "{}", document.GetError().Message);
		}

		for (const auto& [id, path] : deferred)
		{
			PrefabComponent* on = editScene->FindEntityByUUID(id).TryGetComponent<PrefabComponent>();
			if (on == nullptr) continue;
			on->Overrides.push_back(path);
			std::sort(on->Overrides.begin(), on->Overrides.end());
			on->Overrides.erase(std::unique(on->Overrides.begin(), on->Overrides.end()), on->Overrides.end());
		}

		const Result<void> written = WriteBack(*assets, m_Prefab, document.GetValue());
		if (written.IsError()) return written.GetError();
		m_Propagated = PrefabSystem::Propagate(*editScene, *assets, m_Prefab);
		return {};
	}

	Result<void> ApplyPrefabOverridesCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		EditorAssetManager* assets = nullptr;
		BS_TRY_ASSIGN(assets, Assets(context));

		const Result<void> restored = WriteBack(*assets, m_Prefab, m_PreviousDocument);
		if (restored.IsError()) return restored.GetError();
		for (const auto& [id, overrides] : m_PreviousOverrides)
		{
			Entity entity = editScene->FindEntityByUUID(id);
			PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
			if (marker != nullptr) marker->Overrides = overrides;
		}
		PrefabSystem::Propagate(*editScene, *assets, m_Prefab);
		return {};
	}

	std::string ApplyPrefabOverridesCommand::GetDescription() const
	{
		return "Apply prefab overrides on " + EntityLabel();
	}

	// --- revert overrides ---

	RevertPrefabOverridesCommand::RevertPrefabOverridesCommand(UUID entityID, std::vector<std::string> paths)
		: EntityCommandBase(entityID),
		  m_Paths(std::move(paths))
	{
	}

	Result<void> RevertPrefabOverridesCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);
		EditorAssetManager* assets = nullptr;
		BS_TRY_ASSIGN(assets, Assets(context));

		const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		if (marker == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab instance", entity.GetName());
		}
		const AssetHandle prefab = marker->Prefab;
		m_Prefab = prefab;

		if (m_PreviousOverrides.empty() && m_Destroyed.empty())
		{
			std::vector<Entity> members;
			PrefabSystem::CollectPrefabSubtree(entity, members);
			for (const Entity& member : members)
			{
				PrefabComponent* on = member.TryGetComponent<PrefabComponent>();
				if (on == nullptr)
				{
					// Section 5.6.5 destroys these, so a capture of the document is the
					// only way back to them.
					m_Destroyed.push_back(SceneSerializer::SerializeEntities(*editScene, member));
					continue;
				}
				m_PreviousOverrides.emplace_back(member.GetUUID(), on->Overrides);
			}
		}

		PrefabSystem::RevertOverrides(*editScene, *assets, prefab, entity, m_Paths);
		return {};
	}

	Result<void> RevertPrefabOverridesCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		EditorAssetManager* assets = nullptr;
		BS_TRY_ASSIGN(assets, Assets(context));

		for (const Json::Document& entities : m_Destroyed)
		{
			// The documents carry the entities' own ids, so this recreates them in
			// place rather than as new entities.
			(void)SceneSerializer::DeserializeEntities(entities, *editScene);
		}
		for (const auto& [id, overrides] : m_PreviousOverrides)
		{
			const Entity entity = editScene->FindEntityByUUID(id);
			PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
			if (marker != nullptr) marker->Overrides = overrides;
		}
		// The claims are back, so propagating puts the values they claim on the
		// instance again: an undone revert is a revert that never happened.
		PrefabSystem::Propagate(*editScene, *assets, m_Prefab);
		return {};
	}

	std::string RevertPrefabOverridesCommand::GetDescription() const
	{
		return "Revert prefab overrides on " + EntityLabel();
	}

	// --- unpack ---

	UnpackPrefabCommand::UnpackPrefabCommand(UUID entityID) : EntityCommandBase(entityID)
	{
	}

	Result<void> UnpackPrefabCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		if (marker == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab instance", entity.GetName());
		}
		m_Prefab = marker->Prefab;
		m_Root = entity.GetUUID();

		if (m_Previous.empty())
		{
			std::vector<Entity> members;
			PrefabSystem::CollectPrefabSubtree(entity, members);
			for (const Entity& member : members)
			{
				const PrefabComponent* on = member.TryGetComponent<PrefabComponent>();
				if (on == nullptr) continue;
				m_Previous.emplace_back(member.GetUUID(), std::make_pair(on->SourceEntity, on->Overrides));
			}
			m_Unpacked = static_cast<int>(m_Previous.size());
		}

		PrefabSystem::Unpack(entity);
		return {};
	}

	Result<void> UnpackPrefabCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		for (const auto& [id, previous] : m_Previous)
		{
			Entity target = editScene->FindEntityByUUID(id);
			if (!target.IsValid()) continue;
			PrefabComponent& marker = target.AddComponent<PrefabComponent>();
			marker.Prefab = m_Prefab;
			marker.SourceEntity = previous.first;
			marker.Overrides = previous.second;
		}
		return {};
	}

	std::string UnpackPrefabCommand::GetDescription() const
	{
		return "Unpack prefab instance " + EntityLabel();
	}
} // namespace Basalt::Editor
