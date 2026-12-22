#include "PhysicsSettingsJson.h"

#include "Basalt/Core/Log.h"

#include <cmath>
#include <span>
#include <string>

namespace Basalt
{
	namespace
	{
		// Section 7.9's layer name rule: [A-Za-z0-9_]{1,32}.
		bool IsValidLayerName(std::string_view name)
		{
			if (name.empty() || name.size() > 32) return false;
			for (const char c : name)
			{
				const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
				if (!ok) return false;
			}
			return true;
		}

		[[nodiscard]] const Json::Document* Find(const Json::Document& object, std::string_view key)
		{
			const auto found = object.find(std::string{ key });
			if (found == object.end()) return nullptr;
			return &found.value();
		}

		// One warning per unknown key (section 7.9), which is what makes a
		// project written by a newer build open here rather than fail.
		void WarnUnknownKeys(const Json::Document& object, std::span<const std::string_view> known)
		{
			for (const auto& [key, value] : object.items())
			{
				bool ok = false;
				for (const std::string_view name : known)
				{
					if (key == name) ok = true;
				}
				(void)value;
				if (!ok) BS_CORE_WARN_TAG("Physics", "unknown physics setting '{}'", key);
			}
		}

		int32_t LayerIndex(const std::vector<std::string>& layers, std::string_view name)
		{
			for (size_t i = 0; i < layers.size(); ++i)
			{
				if (layers[i] == name) return static_cast<int32_t>(i);
			}
			return -1;
		}

		// A uint32 read as its native integer type: `get<uint32_t>()` narrows
		// inside nlohmann and GCC reports a null dereference there at -O2.
		bool ReadUnsigned(const Json::Document& object, std::string_view key, uint32_t& out)
		{
			const Json::Document* value = Find(object, key);
			if (value == nullptr || !value->is_number_integer()) return false;
			const long long number = value->get<long long>();
			if (number < 0) return false;
			out = static_cast<uint32_t>(number);
			return true;
		}
	} // namespace

	std::array<uint16_t, 16> BuildCollisionMask(const Json::Document& collisions, const std::vector<std::string>& layers)
	{
		// A layer missing from the object collides with everything, so the matrix
		// starts full and each entry clears the bits it does not name.
		std::array<uint16_t, 16> mask = PhysicsSettings::MakeFullCollisionMask();
		if (!collisions.is_object()) return mask;

		for (const auto& [layerName, targets] : collisions.items())
		{
			const int32_t index = LayerIndex(layers, layerName);
			if (index < 0)
			{
				BS_CORE_ERROR_TAG("Physics", "'{}' is not a physics layer; the collision entry is ignored", layerName);
				continue;
			}
			if (!targets.is_array())
			{
				BS_CORE_ERROR_TAG("Physics", "the collision entry for '{}' is not a list; it is ignored", layerName);
				continue;
			}

			uint16_t row = 0;
			for (const Json::Document& target : targets)
			{
				if (!target.is_string()) continue;
				const int32_t other = LayerIndex(layers, target.get<std::string>());
				if (other < 0)
				{
					BS_CORE_ERROR_TAG("Physics", "'{}' is not a physics layer; the entry is ignored", target.get<std::string>());
					continue;
				}
				row |= static_cast<uint16_t>(1u << other);
			}
			mask[static_cast<size_t>(index)] = row;
		}

		// Symmetric on load: if `i` lists `j` or `j` lists `i`, both bits are
		// set (section 7.2.4).
		for (size_t i = 0; i < mask.size(); ++i)
		{
			for (size_t j = i + 1; j < mask.size(); ++j)
			{
				const bool forward = (mask[i] & (1u << j)) != 0;
				const bool backward = (mask[j] & (1u << i)) != 0;
				if (forward && !backward) mask[j] |= static_cast<uint16_t>(1u << i);
				if (backward && !forward) mask[i] |= static_cast<uint16_t>(1u << j);
			}
		}
		return mask;
	}

	Result<void> ReadPhysicsSettings(const Json::Document& document, PhysicsSettings& out)
	{
		if (!document.is_object()) return MakeError(ErrorCode::ValidationFailed, "Settings.Physics is not an object");

		static constexpr std::array<std::string_view, 10> KnownKeys = { "Gravity", "FixedRate", "MaxFixedStepsPerFrame", "Layers",
			"Collisions", "MaxBodies", "MaxBodyPairs", "MaxContactConstraints", "TempAllocatorMB", "WorkerThreads" };
		WarnUnknownKeys(document, std::span<const std::string_view>(KnownKeys));

		if (const Json::Document* gravity = Find(document, "Gravity"); gravity != nullptr && gravity->is_array() && gravity->size() == 3)
		{
			const Json::Document& values = *gravity;
			out.Gravity.x = static_cast<float>(values[0].get<double>());
			out.Gravity.y = static_cast<float>(values[1].get<double>());
			out.Gravity.z = static_cast<float>(values[2].get<double>());
		}

		if (const Json::Document* fixedRate = Find(document, "FixedRate"); fixedRate != nullptr && fixedRate->is_number_integer())
			out.FixedRate = static_cast<uint32_t>(fixedRate->get<long long>());
		if (const Json::Document* steps = Find(document, "MaxFixedStepsPerFrame"); steps != nullptr && steps->is_number_integer())
			out.MaxFixedStepsPerFrame = static_cast<uint32_t>(steps->get<long long>());
		ReadUnsigned(document, "MaxBodies", out.MaxBodies);
		ReadUnsigned(document, "MaxBodyPairs", out.MaxBodyPairs);
		ReadUnsigned(document, "MaxContactConstraints", out.MaxContactConstraints);
		ReadUnsigned(document, "TempAllocatorMB", out.TempAllocatorMB);

		if (const Json::Document* workers = Find(document, "WorkerThreads"); workers != nullptr && workers->is_number_integer())
			out.WorkerThreads = static_cast<int32_t>(workers->get<long long>());

		// --- Layers ---
		if (const Json::Document* layers = Find(document, "Layers"); layers != nullptr && layers->is_array())
		{
			std::vector<std::string> names;
			for (const Json::Document& entry : *layers)
			{
				if (!entry.is_string())
				{
					BS_CORE_ERROR_TAG("Physics", "a physics layer name is not a string; the entry is ignored");
					continue;
				}
				const std::string name = entry.get<std::string>();
				if (!IsValidLayerName(name))
				{
					BS_CORE_ERROR_TAG("Physics", "physics layer '{}' is not a valid name; the entry is ignored", name);
					continue;
				}
				bool duplicate = false;
				for (const std::string& existing : names)
				{
					if (existing == name) duplicate = true;
				}
				if (duplicate)
				{
					BS_CORE_ERROR_TAG("Physics", "physics layer '{}' is declared twice; the entry is ignored", name);
					continue;
				}
				names.push_back(name);
			}

			if (names.size() < 2)
			{
				BS_CORE_ERROR_TAG("Physics", "{} physics layers were declared; the first two are fixed", names.size());
			}
			else if (names.size() > 16)
			{
				BS_CORE_ERROR_TAG("Physics", "{} physics layers were declared; only the first 16 are used", names.size());
				names.resize(16);
			}
			// The first two names are the engine's own, whatever the project says
			// (section 7.2.4), and a project that renames them is corrected here.
			if (names.size() >= 2 && (names[0] != "Default" || names[1] != "Static"))
				BS_CORE_WARN_TAG("Physics", "the first two physics layers are fixed; '{}' and '{}' are kept", names[0], names[1]);
			if (!names.empty()) names[0] = "Default";
			if (names.size() >= 2) names[1] = "Static";
			if (!names.empty()) out.Layers = std::move(names);
		}

		// --- Collisions ---
		// The shared builder (section 7.9): a matrix from the `Collisions` object
		// and the layer list just read.
		if (const Json::Document* collisions = Find(document, "Collisions"); collisions != nullptr)
			out.CollisionMask = BuildCollisionMask(*collisions, out.Layers);

		return {};
	}
} // namespace Basalt
