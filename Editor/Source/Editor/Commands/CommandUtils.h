// What the concrete EditorCommands of 10-Editor.md section 10.4.2 have in
// common: the edit scene they act on, the entity lookup every one of them starts
// with, the sibling position a command has to restore, and TransformData.
//
// This header is not in the spec's tables; it holds the pieces the commands
// would otherwise repeat ten times.

#pragma once

#include "../EditorContext.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "EditorCommand.h"
#include "UndoStack.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace Basalt::Editor
{
	// The local pose a transform command stores, so that undo writes back exactly
	// the numbers that were there (10-Editor.md section 10.4.2).
	struct TransformData
	{
		glm::vec3 Translation{ 0.0f, 0.0f, 0.0f };
		glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale{ 1.0f, 1.0f, 1.0f };
	};

	inline TransformData ReadTransform(const Entity& entity)
	{
		const TransformComponent& transform = entity.GetComponent<TransformComponent>();
		return TransformData{ transform.Translation, transform.Rotation, transform.Scale };
	}

	inline void WriteTransform(Scene& scene, const Entity& entity, const TransformData& data)
	{
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = data.Translation;
		transform.Rotation = data.Rotation;
		transform.Scale = data.Scale;
		// Section 5.3.5: every write from outside physics goes through here.
		scene.NotifyTransformChanged(entity);
	}

	// The part every entity command shares: the UUID it acts on, and the name it
	// captured when it first ran, so a description reads "Destroy 'Player'" and
	// still names the UUID once the entity is gone. Not in the spec's tables; it
	// keeps seven commands from repeating the same two fields.
	class EntityCommandBase : public EditorCommand
	{
	public:
		explicit EntityCommandBase(UUID entityID) : m_EntityID(entityID) {}

		UUID GetEntityID() const { return m_EntityID; }

	protected:
		// Reads the entity's name once, the first time the command runs.
		void CaptureName(const Scene& scene)
		{
			if (m_EntityName.empty())
			{
				const Entity entity = scene.FindEntityByUUID(m_EntityID);
				if (entity.IsValid())
				{
					m_EntityName = entity.GetName();
				}
			}
		}

		std::string EntityLabel() const
		{
			// The name once the command has run, and the UUID before it or after
			// the entity is gone, so a description always names one entity.
			return "'" + (m_EntityName.empty() ? m_EntityID.ToString() : m_EntityName) + "'";
		}

		UUID m_EntityID;
		std::string m_EntityName;
	};

	// Runs a command through the editor's undo stack (10-Editor.md section 10.4.1):
	// the command executes, and on success it becomes one entry, merging into the
	// one before it when it says it may. Panels and RPC handlers both push this way,
	// so nothing mutates the edit scene outside the stack.
	[[nodiscard]] inline Result<uint64_t> PushCommand(
		EditorContext& context, Scope<EditorCommand> command, CommandSource source = CommandSource::UI)
	{
		return context.GetUndoStack().Execute(std::move(command), source, context);
	}

	// The edit scene, or InvalidState when no project is open (10-Editor.md
	// section 10.1.2: the edit scene is non-null whenever a project is open).
	[[nodiscard]] inline Result<Scene*> EditScene(EditorContext& context)
	{
		Scene* scene = context.GetEditScene();
		if (scene == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "no edit scene is open");
		}
		return scene;
	}

	// `id` in the edit scene, or NotFound. Every command of section 10.4.2 names
	// its entity by UUID, because a handle is invalid once anything is added
	// anywhere (AGENTS.md, Scene/ECS).
	[[nodiscard]] inline Result<Entity> FindEntity(EditorContext& context, UUID id)
	{
		const Result<Scene*> scene = EditScene(context);
		if (scene.IsError())
		{
			return MakeError(scene.GetError().Code, "{}", scene.GetError().Message);
		}
		const Entity entity = scene.GetValue()->FindEntityByUUID(id);
		if (!entity.IsValid())
		{
			return MakeError(ErrorCode::NotFound, "entity {} is not in the edit scene", id.ToString());
		}
		return entity;
	}

	// The position of `entity` among its siblings: in its parent's children, or in
	// the roots when it has no parent. Scene::SetSiblingIndex takes the same index
	// back. Both parameters are non-const because Entity's accessors are: a handle
	// reaches into the registry.
	[[nodiscard]] inline int32_t GetSiblingIndex(Scene& scene, Entity& entity)
	{
		const UUID uuid = entity.GetUUID();
		Entity parent = entity.GetParent();
		if (parent.IsValid())
		{
			const std::vector<Entity> siblings = parent.GetChildren();
			for (size_t index = 0; index < siblings.size(); ++index)
			{
				if (siblings[index].GetUUID() == uuid)
				{
					return static_cast<int32_t>(index);
				}
			}
			return -1;
		}
		const std::vector<UUID>& roots = scene.GetRootEntities();
		for (size_t index = 0; index < roots.size(); ++index)
		{
			if (roots[index] == uuid)
			{
				return static_cast<int32_t>(index);
			}
		}
		return -1;
	}

	// Puts an entity at `index`, or at the end when the index is negative or past
	// the end (Scene::SetSiblingIndex).
	[[nodiscard]] inline Result<void> SetSiblingIndexSafe(Scene& scene, Entity& entity, int32_t index)
	{
		uint32_t target = 0;
		if (index < 0)
		{
			// -1 means last (10-Editor.md section 10.4.2), which is the length of
			// the list the entity is in; SetSiblingIndex clamps it.
			Entity parent = entity.GetParent();
			target = parent.IsValid() ? static_cast<uint32_t>(parent.GetChildren().size())
									  : static_cast<uint32_t>(scene.GetRootEntities().size());
		}
		else
		{
			target = static_cast<uint32_t>(index);
		}
		return scene.SetSiblingIndex(entity, target);
	}
} // namespace Basalt::Editor
