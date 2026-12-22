// The string-literal scan of a Lua source, shared by the two halves of the exporter
// that read what an author wrote rather than what the asset system resolved:
//
//   * 12-Export.md section 12.2.1's W001--W003, which report a literal that names
//     nothing, and
//   * 04-AssetSystem.md section 4.6.1's rule 3, which packs every asset a literal
//     names.
//
// Both want the same question -- "which literals does this script pass to these
// calls" -- and both want the line, so the scan is a small hand-rolled scanner
// rather than a regular expression: 14-CodeStyle.md keeps `std::regex` out of the
// engine, and the rule is about what the author wrote, not about a general
// expression evaluator. A literal inside a long-bracket string or a comment is
// reported or packed as if it were real code; that is the same trade-off the
// section's own regular expression makes.

#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt
{
	// One `Name("literal")` call's argument and the line it is on.
	struct LiteralHit
	{
		std::string Value;
		std::size_t Line = 0;
	};

	// Reads a quoted string starting at `start`, which must be a `'` or a `"`.
	// Backslash escapes are resolved; false when the string does not end on the line.
	inline bool ReadLuaQuoted(std::string_view line, std::size_t start, std::string& out)
	{
		const char quote = line[start];
		std::size_t index = start + 1;
		std::string value;
		while (index < line.size())
		{
			if (line[index] == '\\' && index + 1 < line.size())
			{
				value.push_back(line[index + 1]);
				index += 2;
				continue;
			}
			if (line[index] == quote)
			{
				out = std::move(value);
				return true;
			}
			value.push_back(line[index]);
			++index;
		}
		return false;
	}

	// Every `Name("literal")` whose name is one of `names`, with its line number.
	inline void FindLuaCallLiterals(std::string_view source, std::span<const std::string_view> names, std::vector<LiteralHit>& out)
	{
		std::size_t line = 1;
		std::size_t index = 0;
		while (index < source.size())
		{
			if (source[index] == '\n')
			{
				++line;
				++index;
				continue;
			}
			bool named = false;
			for (const std::string_view name : names)
			{
				if (source.substr(index).starts_with(name))
				{
					named = true;
					index += name.size();
					break;
				}
			}
			if (!named)
			{
				++index;
				continue;
			}
			while (index < source.size() && (source[index] == ' ' || source[index] == '\t'))
				++index;
			if (index >= source.size() || source[index] != '(') continue;
			++index;
			while (index < source.size() && (source[index] == ' ' || source[index] == '\t'))
				++index;
			if (index >= source.size() || (source[index] != '"' && source[index] != '\'')) continue;

			std::string_view lineText = source.substr(index);
			const std::size_t end = lineText.find('\n');
			if (end != std::string_view::npos) lineText = lineText.substr(0, end);
			std::string value;
			if (!ReadLuaQuoted(lineText, 0, value)) continue;
			out.push_back(LiteralHit{ std::move(value), line });
		}
	}
} // namespace Basalt
