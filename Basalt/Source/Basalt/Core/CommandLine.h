// Command-line parsing, docs/design/03-CoreSystems.md section 3.13.
//
// Both executables use this: the option tables and the cross-option rules
// are in 01-Architecture.md section 1.9. Errors are InvalidArgument; the
// executable prints "error: <message>" plus the usage to stderr and exits
// with 2 (01 section 1.9.3).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// The option kinds (03 section 3.13).
	enum class OptionKind : uint8_t
	{
		Flag = 0,
		String,
		Integer,
		Size,
		ExistingFile,
		ExistingDirectory,
		NewPath,
		Choice,
	};

	// One declared option (03 section 3.13).
	struct CommandLineOption
	{
		// Without leading dashes, lowercase kebab-case: "rpc-port".
		std::string Name;
		OptionKind Kind = OptionKind::Flag;
		// Shown in the usage text: "<path>", "<WxH>".
		std::string ValueName;
		std::string Help;
		// Integer only, inclusive.
		int64_t Min = 0;
		int64_t Max = 0;
		// Choice only.
		std::vector<std::string> Choices;
		// false = rejected in Dist builds with "Option '--<name>' is not
		// available in Dist builds".
		bool AllConfigs = true;
	};

	// The read-only parse result (03 section 3.13).
	class ParsedCommandLine
	{
	public:
		ParsedCommandLine() = default;

		bool Has(std::string_view name) const;
		// The raw value; asserts Has.
		const std::string& GetString(std::string_view name) const;
		int64_t GetInteger(std::string_view name) const;
		// Width, height.
		glm::uvec2 GetSize(std::string_view name) const;
		// Absolute and normalized.
		std::filesystem::path GetPath(std::string_view name) const;
		// argv[1..] as UTF-8.
		const std::vector<std::string>& GetRawArguments() const;

	private:
		friend class CommandLineParser;

		ParsedCommandLine(std::vector<std::string> rawArguments, std::vector<std::pair<std::string, std::string>> values);

		std::vector<std::string> m_RawArguments;
		std::vector<std::pair<std::string, std::string>> m_Values;
	};

	// The parser (03 section 3.13). Parse is const; the option list is fixed
	// before parsing.
	class CommandLineParser
	{
	public:
		CommandLineParser(std::string programName, std::string description);

		void AddOption(CommandLineOption option);

		// argv is UTF-8 on every OS (03 section 3.13).
		Result<ParsedCommandLine> Parse(int argc, char** argv) const;

		// The program name and description, then one line per option in a
		// two-column layout.
		std::string GetUsage() const;

	private:
		std::string m_ProgramName;
		std::string m_Description;
		std::vector<CommandLineOption> m_Options;
	};
}
