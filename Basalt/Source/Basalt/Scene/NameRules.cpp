// The Name validation rules, docs/design/05-ECS-Scene.md section 5.2.2.

#include "Basalt/Scene/NameRules.h"

#include "Basalt/Core/Log.h"

#include <cstddef>

namespace Basalt
{
	namespace
	{
		// The ASCII whitespace the trimming of section 5.2.2 removes.
		bool IsSpace(char c)
		{
			return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
		}
	}

	std::string SanitizeName(std::string_view name)
	{
		constexpr size_t maxNameBytes = 256; // section 5.2.2 (local constants are camelCase, 14-CodeStyle.md)

		// 1. Trim leading and trailing whitespace.
		size_t begin = 0;
		size_t end = name.size();
		while (begin < end && IsSpace(name[begin]))
		{
			++begin;
		}
		while (end > begin && IsSpace(name[end - 1]))
		{
			--end;
		}
		std::string result{ name.substr(begin, end - begin) };

		// 2. Replace '/' with '_' because paths use '/', logged once.
		if (result.find('/') != std::string::npos)
		{
			for (char& c : result)
			{
				if (c == '/')
				{
					c = '_';
				}
			}
			BS_CORE_WARN_TAG("Scene", "Entity name contains '/'; replaced with '_' because paths use '/'");
		}

		// 3. Truncate to 256 bytes at a code-point boundary, logged once.
		if (result.size() > maxNameBytes)
		{
			// Step back over continuation bytes so the cut lands on a
			// code-point boundary; invalid input degrades to an empty name.
			size_t cut = maxNameBytes;
			while (cut > 0 && (static_cast<unsigned char>(result[cut]) & 0xC0) == 0x80)
			{
				--cut;
			}
			result.resize(cut);
			BS_CORE_WARN_TAG("Scene", "Entity name longer than 256 bytes; truncated at a code-point boundary");
		}

		// 4. Empty falls back to "Entity".
		if (result.empty())
		{
			result = "Entity";
		}
		return result;
	}
}
