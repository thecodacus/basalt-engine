#include "EntityClipboard.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "CommandUtils.h"
#include "CompositeCommand.h"
#include "HierarchyCommands.h"

#include <nlohmann/json.hpp>

#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Basalt::Editor::EntityClipboard
{
	namespace
	{
		UUID ReadId(const Json::Document& document)
		{
			const auto it = document.find("ID");
			if (it == document.end() || !it->is_string()) return UUID::Invalid();
			const Result<UUID> parsed = UUID::FromString(it->get<std::string>());
			return parsed.IsOk() ? parsed.GetValue() : UUID::Invalid();
		}

		UUID ReadParent(const Json::Document& document)
		{
			const auto parent = document.find("Parent");
			if (parent == document.end() || !parent->is_string()) return UUID::Invalid();
			const Result<UUID> parsed = UUID::FromString(parent->get<std::string>());
			return parsed.IsOk() ? parsed.GetValue() : UUID::Invalid();
		}
	} // namespace

	std::string BuildText(Scene& scene, const Selection& selection)
	{
		Json::Document entities = Json::Document::array();
		for (const UUID& id : selection.GetAll())
		{
			const Result<Entity> entity = scene.FindEntityByUUID(id);
			if (!entity.IsOk()) continue;
			const Json::Document subtree = SceneSerializer::SerializeEntities(scene, entity.GetValue());
			for (const Json::Document& item : subtree)
				entities.push_back(item);
		}

		Json::Document clipboard;
		clipboard["Format"] = Format;
		clipboard["Version"] = Version;
		clipboard["Entities"] = std::move(entities);
		return clipboard.dump();
	}

	Json::Document ReadText(std::string_view text)
	{
		if (text.empty()) return {};

		Json::Document parsed;
		try
		{
			parsed = Json::Document::parse(text);
		}
		catch (const nlohmann::json::exception&)
		{
			BS_CORE_WARN_TAG("Editor", "The clipboard does not hold JSON; nothing was pasted");
			return {};
		}

		const auto format = parsed.find("Format");
		const auto version = parsed.find("Version");
		const auto entitiesIt = parsed.find("Entities");
		if (!parsed.is_object() || format == parsed.end() || !format->is_string() || format->get<std::string>() != Format ||
			version == parsed.end() || !version->is_number_integer() || version->get<int>() != Version || entitiesIt == parsed.end() ||
			!entitiesIt->is_array() || entitiesIt->empty())
		{
			// Anything that is not a section 10.3.3 clipboard is ignored rather than
			// pasted as scene data.
			return {};
		}

		return *entitiesIt;
	}

	Result<uint64_t> Paste(EditorContext& context, const Json::Document& entities, const UUID& parent)
	{
		constexpr size_t NoParent = static_cast<size_t>(-1);

		// The copied IDs, so a root is an entity whose parent is not among them.
		std::unordered_set<UUID> copied;
		std::unordered_map<UUID, size_t> indexOf;
		for (size_t index = 0; index < entities.size(); ++index)
		{
			const UUID id = ReadId(entities[index]);
			copied.insert(id);
			indexOf.emplace(id, index);
		}

		// The tree of the clipboard, which is flat in the envelope: an entity names its
		// parent, and every entry is decided before the rewrite, because after it the
		// parent field names an ID that is in no copied set.
		std::vector<std::vector<size_t>> childrenOf(entities.size());
		std::vector<size_t> parentOf(entities.size(), NoParent);
		std::vector<size_t> roots;
		std::unordered_map<UUID, UUID> remap;
		for (size_t index = 0; index < entities.size(); ++index)
		{
			remap.emplace(ReadId(entities[index]), UUID());
			const UUID parentId = ReadParent(entities[index]);
			const auto found = copied.contains(parentId) ? indexOf.find(parentId) : indexOf.end();
			if (found != indexOf.end() && found->second != index)
			{
				childrenOf[found->second].push_back(index);
				parentOf[index] = found->second;
			}
			else
			{
				roots.push_back(index);
			}
		}

		// Every entity of the clipboard is created, not only its roots: the envelope
		// holds the subtree flat, and a command creates the one entity it is handed, so
		// a paste of a root and its child has to say about the child too. Parents come
		// first, which is what lets each one find the parent it names already in the
		// scene (05-ECS-Scene.md section 5.5.3 step 3 needs the whole array, and a
		// command has one entity).
		std::vector<size_t> order;
		order.reserve(entities.size());
		for (const size_t root : roots)
		{
			std::vector<size_t> pending{ root };
			while (!pending.empty())
			{
				const size_t index = pending.back();
				pending.pop_back();
				order.push_back(index);
				const std::vector<size_t>& children = childrenOf[index];
				for (auto it = children.rbegin(); it != children.rend(); ++it)
					pending.push_back(*it);
			}
		}

		// Fresh IDs everywhere, and the internal references rewritten the way a
		// duplicated subtree is (05-ECS-Scene.md section 5.4.2 step 4).
		Json::Document rewritten = entities;
		SceneSerializer::RemapEntityUuids(rewritten, remap);

		Scope<CompositeCommand> composite = CreateScope<CompositeCommand>("Paste entities");
		for (const size_t index : order)
		{
			// Where this entity lands: under the entity it was copied with, or under the
			// entity the paste was asked for when it is one of the roots.
			UUID landing = UUID::Invalid();
			if (parentOf[index] != NoParent)
			{
				const auto remapped = remap.find(ReadId(entities[parentOf[index]]));
				if (remapped != remap.end()) landing = remapped->second;
			}
			else if (parent.IsValid())
			{
				landing = parent;
			}

			Json::Document fields = rewritten[index];
			if (landing.IsValid()) fields["Parent"] = landing.ToString();
			composite->Add(CreateScope<CreateEntityCommand>(std::move(fields), landing, -1));
		}

		return PushCommand(context, std::move(composite), CommandSource::UI);
	}
} // namespace Basalt::Editor::EntityClipboard
