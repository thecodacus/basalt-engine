#include "ComponentCommands.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../EditorContext.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/PrefabSystem.h"
#include "Basalt/Scene/SceneSerializer.h"

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 5.6.4: editing a field of a prefab instance claims it, and setting it
		// back to the prefab's own value gives the claim up. RecordChanges compares, so
		// it is correct after both an edit and the undo of one. A scene with no project
		// open has no instances either, so there is nothing to record.
		void RecordInstanceOverride(EditorContext& context, Entity entity, std::span<const std::string> touched)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return;
			PrefabSystem::RecordChanges(*assets, entity, touched);
		}

		// The paths of one component's fields: `fields`' keys, each prefixed with the
		// component's name.
		std::vector<std::string> FieldPaths(const std::string& component, const Json::Document& fields)
		{
			std::vector<std::string> touched;
			touched.reserve(fields.size());
			for (const auto& [key, value] : fields.items())
			{
				touched.push_back(component + "." + key);
			}
			return touched;
		}

		// The descriptor of a component by its JSON name.
		Result<const ComponentDescriptor*> FindComponent(const std::string& name)
		{
			const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(name);
			if (descriptor == nullptr)
			{
				return MakeError(ErrorCode::NotFound, "component '{}' is not registered", name);
			}
			return descriptor;
		}

		// Rebuilds the error of a Result as the Result<void> a command returns
		// (03-CoreSystems.md section 3.1.3), the shape BS_RETURN_IF_ERROR uses.
		Result<void> AsVoid(const Error& error)
		{
			return MakeError(error.Code, "{}", error.Message);
		}

		std::string EntityLabelOf(const Entity& entity)
		{
			return "'" + entity.GetName() + "'";
		}

		// The component's storage on `entity`.
		Result<void*> GetStorage(const ComponentDescriptor& descriptor, const Entity& entity)
		{
			if (descriptor.Has != nullptr && !descriptor.Has(entity))
			{
				return MakeError(ErrorCode::NotFound, "{} has no {}", EntityLabelOf(entity), descriptor.Name);
			}
			void* storage = descriptor.TryGet != nullptr ? descriptor.TryGet(entity) : nullptr;
			if (storage == nullptr)
			{
				return MakeError(ErrorCode::NotFound, "{} has no {}", EntityLabelOf(entity), descriptor.Name);
			}
			return storage;
		}

		// Section 5.1.1: the components every entity has, and the ones only the
		// engine writes, cannot be added or removed through a command.
		bool IsNotRemovable(const ComponentDescriptor& descriptor)
		{
			return !IsComponentRemovable(descriptor);
		}

		// The values of the keys of `fields`, as the component holds them now and in
		// the encoding the serializer writes (03-CoreSystems.md section 3.10.3).
		Json::Document CaptureFields(const ComponentDescriptor& descriptor, void* storage, const Json::Document& fields)
		{
			const Json::Document all = ComponentRegistry::Serialize(descriptor, storage, false);
			Json::Document captured = Json::Document::object();
			for (auto it = fields.begin(); it != fields.end(); ++it)
			{
				const Json::Document* value = Json::FindMember(all, it.key());
				if (value != nullptr)
				{
					captured[it.key()] = *value;
				}
			}
			return captured;
		}

		// Every key of `fields` is a field of `descriptor`.
		Result<void> ValidateKeys(const ComponentDescriptor& descriptor, const Json::Document& fields)
		{
			if (!fields.is_object())
			{
				return MakeError(ErrorCode::ValidationFailed, "the fields of '{}' are not an object", descriptor.Name);
			}
			for (auto it = fields.begin(); it != fields.end(); ++it)
			{
				if (descriptor.FindField(it.key()) == nullptr)
				{
					return MakeError(ErrorCode::ValidationFailed, "'{}' has no field '{}'", descriptor.Name, it.key());
				}
			}
			return {};
		}

		// The sorted names of the keys of a patch, which is what two patches have to
		// agree on before they merge.
		std::vector<std::string> KeyNames(const Json::Document& fields)
		{
			std::vector<std::string> names;
			names.reserve(fields.size());
			for (auto it = fields.begin(); it != fields.end(); ++it)
			{
				names.emplace_back(it.key());
			}
			std::sort(names.begin(), names.end());
			return names;
		}
	} // namespace

	bool IsComponentRemovable(const ComponentDescriptor& descriptor)
	{
		return (descriptor.Flags & (ComponentFlags::Required | ComponentFlags::Internal)) == ComponentFlags::None;
	}

	// --- AddComponentCommand ---

	AddComponentCommand::AddComponentCommand(UUID entityID, std::string component, Json::Document fields)
		: EntityCommandBase(entityID),
		  m_Component(std::move(component)),
		  m_Fields(std::move(fields))
	{
	}

	Result<void> AddComponentCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		const ComponentDescriptor* descriptor = nullptr;
		BS_TRY_ASSIGN(descriptor, FindComponent(m_Component));
		BS_RETURN_IF_ERROR(ValidateKeys(*descriptor, m_Fields));

		if (descriptor->Has != nullptr && descriptor->Has(entity))
		{
			return MakeError(ErrorCode::AlreadyExists, "{} already has a {}", EntityLabel(), descriptor->Name);
		}
		if (descriptor->Add == nullptr || descriptor->Add(entity) == nullptr)
		{
			return MakeError(ErrorCode::Unknown, "could not add {} to {}", descriptor->Name, EntityLabel());
		}

		if (!m_Fields.empty())
		{
			// A component that could not take its values is taken away again: the
			// command either adds it whole or not at all.
			const Result<PatchResult> patched =
				ComponentRegistry::ApplyPatch(*descriptor, descriptor->TryGet(entity), m_Fields, PatchSource::Editor);
			if (patched.IsError())
			{
				descriptor->Remove(entity);
				return AsVoid(patched.GetError());
			}
			m_Clamped = patched.GetValue().ClampedFields;
		}

		// Section 5.6.4: a component the prefab does not have is an override of the
		// entity's component list, so the claim has to be recorded or applying the
		// overrides leaves the prefab without the component the instance gained.
		RecordInstanceOverride(context, entity, std::array{ std::string{ m_Component } });
		return {};
	}

	Result<void> AddComponentCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		const ComponentDescriptor* descriptor = nullptr;
		BS_TRY_ASSIGN(descriptor, FindComponent(m_Component));

		if (descriptor->Has != nullptr && descriptor->Has(entity))
		{
			descriptor->Remove(entity);
		}
		// RecordChanges compares, so undoing the add drops the claim again.
		RecordInstanceOverride(context, entity, std::array{ std::string{ m_Component } });
		return {};
	}

	std::string AddComponentCommand::GetDescription() const
	{
		return "Add " + m_Component + " to " + EntityLabel();
	}

	// --- RemoveComponentCommand ---

	RemoveComponentCommand::RemoveComponentCommand(UUID entityID, std::string component)
		: EntityCommandBase(entityID),
		  m_Component(std::move(component))
	{
	}

	Result<void> RemoveComponentCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		const ComponentDescriptor* descriptor = nullptr;
		BS_TRY_ASSIGN(descriptor, FindComponent(m_Component));
		if (IsNotRemovable(*descriptor))
		{
			return MakeError(ErrorCode::ValidationFailed, "{} is a component every entity has", descriptor->Name);
		}

		void* storage = nullptr;
		BS_TRY_ASSIGN(storage, GetStorage(*descriptor, entity));
		if (!m_Captured)
		{
			m_Serialized = ComponentRegistry::Serialize(*descriptor, storage, false);
			m_Captured = true;
		}

		descriptor->Remove(entity);

		// Section 5.6.4 again, in the other direction: taking off a component the prefab
		// has is a difference, and without the claim `prefab.applyOverrides` had nothing
		// to write and the prefab kept the component.
		RecordInstanceOverride(context, entity, std::array{ std::string{ m_Component } });
		return {};
	}

	Result<void> RemoveComponentCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		const ComponentDescriptor* descriptor = nullptr;
		BS_TRY_ASSIGN(descriptor, FindComponent(m_Component));

		// The component may already be back: undoing an apply of the instance's
		// overrides propagates the prefab again, and the prefab can put the component
		// there. Adding a second one is an assertion, so what is left to restore is
		// the values.
		void* storage = descriptor->TryGet(entity);
		if (storage == nullptr)
		{
			if (descriptor->Add == nullptr || descriptor->Add(entity) == nullptr)
			{
				return MakeError(ErrorCode::Unknown, "could not put {} back on {}", descriptor->Name, EntityLabel());
			}
			storage = descriptor->TryGet(entity);
		}
		const Result<PatchResult> patched = ComponentRegistry::ApplyPatch(*descriptor, storage, m_Serialized, PatchSource::Editor);
		if (patched.IsError())
		{
			descriptor->Remove(entity);
			return AsVoid(patched.GetError());
		}
		// The component is back, so the difference is gone and the claim goes with it.
		RecordInstanceOverride(context, entity, std::array{ std::string{ m_Component } });
		return {};
	}

	std::string RemoveComponentCommand::GetDescription() const
	{
		return "Remove " + m_Component + " from " + EntityLabel();
	}

	// --- SetComponentFieldsCommand ---

	SetComponentFieldsCommand::SetComponentFieldsCommand(UUID entityID, std::string component, Json::Document newFields, bool continuous)
		: EntityCommandBase(entityID),
		  m_Component(std::move(component)),
		  m_NewFields(std::move(newFields)),
		  m_Continuous(continuous)
	{
	}

	Result<void> SetComponentFieldsCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		const ComponentDescriptor* descriptor = nullptr;
		BS_TRY_ASSIGN(descriptor, FindComponent(m_Component));
		BS_RETURN_IF_ERROR(ValidateKeys(*descriptor, m_NewFields));

		void* storage = nullptr;
		BS_TRY_ASSIGN(storage, GetStorage(*descriptor, entity));

		if (!m_Captured)
		{
			// Section 10.4.2: the old values of exactly the keys being changed, so
			// Undo writes back what was there and nothing else.
			m_OldFields = CaptureFields(*descriptor, storage, m_NewFields);
			m_Captured = true;
		}

		// Section 10.4.2: the stored values are the ones after validation and
		// clamping, so a redo writes exactly what the first Execute wrote.
		const Result<PatchResult> patched = ComponentRegistry::ApplyPatch(*descriptor, storage, m_NewFields, PatchSource::Editor);
		if (patched.IsError())
		{
			return AsVoid(patched.GetError());
		}
		m_Clamped = patched.GetValue().ClampedFields;
		m_NewFields = CaptureFields(*descriptor, storage, m_NewFields);
		RecordInstanceOverride(context, entity, FieldPaths(m_Component, m_NewFields));
		return {};
	}

	Result<void> SetComponentFieldsCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		const ComponentDescriptor* descriptor = nullptr;
		BS_TRY_ASSIGN(descriptor, FindComponent(m_Component));

		void* storage = nullptr;
		BS_TRY_ASSIGN(storage, GetStorage(*descriptor, entity));
		const Result<PatchResult> patched = ComponentRegistry::ApplyPatch(*descriptor, storage, m_OldFields, PatchSource::Editor);
		if (patched.IsError())
		{
			return AsVoid(patched.GetError());
		}
		// Undoing an edit that moved a value away from the prefab gives the claim back;
		// undoing one that moved it back drops it. Comparing settles both.
		RecordInstanceOverride(context, entity, FieldPaths(m_Component, m_OldFields));
		return {};
	}

	bool SetComponentFieldsCommand::CanMergeWith(const EditorCommand& next) const
	{
		const auto* other = dynamic_cast<const SetComponentFieldsCommand*>(&next);
		if (other == nullptr)
		{
			return false;
		}
		// Section 10.4.2: the same entity and component, both continuous, and the
		// same set of keys. The merged entry keeps its own old values -- the ones
		// from before the drag started -- and takes the new ones.
		if (m_EntityID != other->m_EntityID || m_Component != other->m_Component || !m_Continuous || !other->m_Continuous)
		{
			return false;
		}
		return KeyNames(m_NewFields) == KeyNames(other->m_NewFields);
	}

	bool SetComponentFieldsCommand::MergeWith(const EditorCommand& next)
	{
		if (!CanMergeWith(next))
		{
			return false;
		}
		m_NewFields = static_cast<const SetComponentFieldsCommand&>(next).m_NewFields;
		return true;
	}

	std::string SetComponentFieldsCommand::GetDescription() const
	{
		return "Set " + m_Component + " on " + EntityLabel();
	}

	// --- SetTagCommand ---

	SetTagCommand::SetTagCommand(UUID entityID, std::string_view tag) : EntityCommandBase(entityID), m_NewTag(tag)
	{
	}

	Result<void> SetTagCommand::Execute(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		CaptureName(*editScene);

		// Section 5.2.2's table gives the tag "the same trimming as Name" and at most 64
		// bytes -- not the rest of the Name rules. SanitizeName also replaces '/' with
		// '_' and turns an empty string into "Entity", which would make clearing a tag
		// impossible: the entity would end up tagged "Entity" instead of untagged.
		const size_t first = m_NewTag.find_first_not_of(" \t\r\n");
		const size_t last = m_NewTag.find_last_not_of(" \t\r\n");
		m_NewTag = first == std::string::npos ? std::string{} : m_NewTag.substr(first, last - first + 1);
		if (m_NewTag.size() > 64)
		{
			return MakeError(ErrorCode::OutOfRange, "a tag holds at most 64 characters");
		}

		if (!m_Captured)
		{
			m_HadTag = entity.HasComponent<TagComponent>();
			m_OldTag = entity.GetTag();
			m_Captured = true;
		}

		entity.GetOrAddComponent<TagComponent>().Tag = m_NewTag;
		return {};
	}

	Result<void> SetTagCommand::Undo(EditorContext& context)
	{
		Entity entity;
		BS_TRY_ASSIGN(entity, FindEntity(context, m_EntityID));

		if (!m_HadTag)
		{
			// The entity had no TagComponent before, so undo takes the one the
			// command added away again.
			if (entity.HasComponent<TagComponent>())
			{
				entity.RemoveComponent<TagComponent>();
			}
			return {};
		}
		entity.GetOrAddComponent<TagComponent>().Tag = m_OldTag;
		return {};
	}

	std::string SetTagCommand::GetDescription() const
	{
		return "Set Tag on " + EntityLabel();
	}
} // namespace Basalt::Editor
