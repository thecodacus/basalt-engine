#include "Editor/Rpc/Handlers/EntityRef.h"

#include "Basalt/Serialization/JsonUtils.h"

namespace Basalt::Editor
{
	std::string EntityPathOf(const Entity entity)
	{
		if (!entity.IsValid()) return {};

		// Collected upwards and joined downwards: the walk is one call per ancestor
		// either way, and the string is built once at the end.
		std::vector<std::string> names;
		for (Entity current = entity; current.IsValid(); current = current.GetParent())
		{
			names.push_back(current.GetName());
			if (!current.GetParent().IsValid()) break;
		}

		// Built from the root down, and the walk above collected it upwards.
		const std::vector<std::string> fromRoot(names.rbegin(), names.rend());
		std::string path;
		for (const std::string& name : fromRoot)
		{
			if (!path.empty()) path += '/';
			path += name;
		}
		return path;
	}

	namespace
	{
		// Section 11.3.2: `data.Candidates` is `[{ID, Path}]` for every match, in
		// pre-order, because the point of the list is to let a caller pick one.
		Json::Document Candidates(std::span<const Entity> matches)
		{
			Json::Document candidates = Json::Document::array();
			for (const Entity match : matches)
			{
				candidates.push_back(Json::Document({
					{ "ID",   match.GetUUID().ToString() },
                    { "Path", EntityPathOf(match)        }
                }));
			}
			return candidates;
		}

		[[nodiscard]] EntityRefResult NotFound(std::string_view reference)
		{
			return EntityRefResult{ {}, RpcNotFound("entity", reference) };
		}

		[[nodiscard]] EntityRefResult Malformed(std::string message)
		{
			return EntityRefResult{ {}, MakeRpcError(RpcErrorCode::ValidationFailed, std::move(message)) };
		}

		[[nodiscard]] EntityRefResult Ambiguous(const std::string& reference, const std::vector<Entity>& matches)
		{
			RpcErrorObject error = MakeRpcError(
				RpcErrorCode::Ambiguous, fmt::format("'{}' matches {} entities; use an ID or a full path", reference, matches.size()));
			error.Data["Candidates"] = Candidates(matches);
			return EntityRefResult{ {}, std::move(error) };
		}

		[[nodiscard]] EntityRefResult FromUuid(Scene& scene, const UUID& id)
		{
			const Entity entity = scene.FindEntityByUUID(id);
			if (!entity.IsValid()) return NotFound(id.ToString());
			return EntityRefResult{ entity, {} };
		}
	} // namespace

	EntityRefResult ResolveEntityRef(Scene& scene, const Json::Document& ref)
	{
		// A bare string is a UUID: the common case, because an agent uses IDs once it
		// has created an entity, and an ID never goes stale by renaming.
		if (ref.is_string())
		{
			const Result<UUID> id = Json::ToUUID(ref, "entity");
			if (id.IsError()) return Malformed(id.GetError().Message);
			return FromUuid(scene, id.GetValue());
		}

		if (!ref.is_object()) return Malformed("an EntityRef is a UUID string, or an object with ID, Path or Name");

		// Exactly one of the three keys. A reference that named an entity twice in
		// different ways would have two readings, and guessing which the caller meant
		// would act on the wrong entity.
		const int forms =
			static_cast<int>(ref.contains("ID")) + static_cast<int>(ref.contains("Path")) + static_cast<int>(ref.contains("Name"));
		if (forms != 1) return Malformed("an EntityRef object has exactly one of ID, Path or Name");

		if (ref.contains("ID"))
		{
			const Result<UUID> id = Json::ToUUID(ref.at("ID"), "entity ID");
			if (id.IsError()) return Malformed(id.GetError().Message);
			return FromUuid(scene, id.GetValue());
		}

		if (ref.contains("Name"))
		{
			const Result<std::string> name = Json::ToString(ref.at("Name"), "entity Name");
			if (name.IsError()) return Malformed(name.GetError().Message);
			const std::vector<Entity> matches = scene.FindEntitiesByName(name.GetValue());
			if (matches.empty()) return NotFound(name.GetValue());
			if (matches.size() > 1) return Ambiguous(name.GetValue(), matches);
			return EntityRefResult{ matches.front(), {} };
		}

		// A path: one segment per level, and at each level the entities reached are
		// the parents' children named that (section 11.3.2). The first level starts at
		// the roots, which the first segment may name directly.
		const Result<std::string> pathValue = Json::ToString(ref.at("Path"), "entity Path");
		if (pathValue.IsError()) return Malformed(pathValue.GetError().Message);
		const std::string& path = pathValue.GetValue();

		std::vector<Entity> level;
		for (const UUID rootId : scene.GetRootEntities())
		{
			const Entity root = scene.FindEntityByUUID(rootId);
			if (root.IsValid()) level.push_back(root);
		}

		std::string_view remaining = path;
		bool firstSegment = true;
		while (!remaining.empty())
		{
			const std::size_t slash = remaining.find('/');
			const std::string segment{ remaining.substr(0, slash) };
			remaining = slash == std::string_view::npos ? std::string_view{} : remaining.substr(slash + 1);
			// A trailing or doubled slash is a typo, and an empty segment would match
			// nothing anywhere while looking like a real path.
			if (segment.empty()) return Malformed(fmt::format("'{}' has an empty path segment", path));

			std::vector<Entity> next;
			for (Entity parent : level)
			{
				if (firstSegment && parent.GetName() == segment) next.push_back(parent);
				// GetChildren is not const: Entity hands out handles, and a handle that
				// cannot be walked would make a path unresolvable from anywhere.
				for (Entity child : parent.GetChildren())
				{
					if (child.GetName() == segment) next.push_back(child);
				}
			}

			if (next.empty()) return NotFound(path);
			level = std::move(next);
			firstSegment = false;
		}

		if (level.size() == 1) return EntityRefResult{ level.front(), {} };
		return Ambiguous(path, level);
	}

	Json::Document ToUuidList(std::span<const Entity> entities)
	{
		Json::Document list = Json::Document::array();
		for (const Entity entity : entities)
			list.push_back(entity.GetUUID().ToString());
		return list;
	}
} // namespace Basalt::Editor
