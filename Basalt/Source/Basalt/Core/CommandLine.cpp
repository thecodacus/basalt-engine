// Command-line parsing implementation, docs/design/03-CoreSystems.md
// section 3.13.

#include "Basalt/Core/CommandLine.h"

#include "Basalt/Core/Base.h"

#include <charconv>
#include <regex>
#include <system_error>

namespace Basalt
{
	// ---------------------------------------------------------------------
	// ParsedCommandLine

	bool ParsedCommandLine::Has(std::string_view name) const
	{
		for (const auto& [optionName, value] : m_Values)
			if (optionName == name) return true;
		return false;
	}

	const std::string& ParsedCommandLine::GetString(std::string_view name) const
	{
		BS_CORE_ASSERT(Has(name), "GetString on option '--{}' that was not given", name);
		for (const auto& [optionName, value] : m_Values)
			if (optionName == name) return value;
		// Unreachable: the assert above aborts. In Dist the assert compiles
		// out, so return a stable empty string instead of reading past the
		// end of anything.
		static const std::string Empty;
		return Empty;
	}

	int64_t ParsedCommandLine::GetInteger(std::string_view name) const
	{
		BS_CORE_ASSERT(Has(name), "GetInteger on option '--{}' that was not given", name);
		const std::string& raw = GetString(name);
		// Parse validated the form and the range; this only re-reads it.
		int64_t value = 0;
		std::from_chars(raw.data(), raw.data() + raw.size(), value);
		return value;
	}

	glm::uvec2 ParsedCommandLine::GetSize(std::string_view name) const
	{
		BS_CORE_ASSERT(Has(name), "GetSize on option '--{}' that was not given", name);
		const std::string& raw = GetString(name);
		const size_t separator = raw.find('x');
		uint64_t width = 0;
		uint64_t height = 0;
		std::from_chars(raw.data(), raw.data() + separator, width);
		std::from_chars(raw.data() + separator + 1, raw.data() + raw.size(), height);
		return glm::uvec2(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
	}

	std::filesystem::path ParsedCommandLine::GetPath(std::string_view name) const
	{
		BS_CORE_ASSERT(Has(name), "GetPath on option '--{}' that was not given", name);
		// NOTE (M1.10): FileSystem::FromUtf8 is the reviewed replacement for
		// the path-from-string conversion below (14 section 14.3.2); until it
		// lands, argv is UTF-8 on every OS (03 section 3.13) and this is the
		// deferred conversion.
		const std::filesystem::path raw(GetString(name));
		return std::filesystem::absolute(raw).lexically_normal();
	}

	const std::vector<std::string>& ParsedCommandLine::GetRawArguments() const
	{
		return m_RawArguments;
	}

	ParsedCommandLine::ParsedCommandLine(std::vector<std::string> rawArguments, std::vector<std::pair<std::string, std::string>> values)
		: m_RawArguments(std::move(rawArguments)),
		  m_Values(std::move(values))
	{
	}

	// Validates one option value against its kind (03 section 3.13). Returns
	// an InvalidArgument error describing the problem, or success. The
	// std::filesystem calls use the std::error_code overloads: engine code
	// never throws (03 section 3.1.3).
	static Result<void> ValidateValue(OptionKind kind, std::string_view name, const std::string& value, const CommandLineOption& option)
	{
		switch (kind)
		{
			case OptionKind::Integer:
			{
				int64_t parsed = 0;
				const std::from_chars_result result = std::from_chars(value.data(), value.data() + value.size(), parsed);
				const bool complete = result.ec == std::errc() && result.ptr == value.data() + value.size();
				if (!complete || parsed < option.Min || parsed > option.Max)
					return MakeError(
						ErrorCode::InvalidArgument, "Option '--{}' expects an integer in [{}, {}]", name, option.Min, option.Max);
				return {};
			}
			case OptionKind::Size:
			{
				static const std::regex SizePattern(R"(^([1-9][0-9]{1,4})x([1-9][0-9]{1,4})$)");
				std::smatch match;
				if (!std::regex_match(value, match, SizePattern))
					return MakeError(ErrorCode::InvalidArgument, "Option '--{}' expects a size like 800x600", name);
				const std::string widthText = match[1].str();
				const std::string heightText = match[2].str();
				uint64_t width = 0;
				uint64_t height = 0;
				std::from_chars(widthText.data(), widthText.data() + widthText.size(), width);
				std::from_chars(heightText.data(), heightText.data() + heightText.size(), height);
				if (width < 64 || width > 16384 || height < 64 || height > 16384)
					return MakeError(ErrorCode::InvalidArgument, "Option '--{}' expects a size with each dimension in [64, 16384]", name);
				return {};
			}
			case OptionKind::ExistingFile:
			{
				// NOTE (M1.10): FileSystem::FromUtf8 is the reviewed replacement
				// for this path-from-string conversion (14 section 14.3.2); argv
				// is UTF-8 on every OS (03 section 3.13).
				const std::filesystem::path path(value);
				std::error_code error;
				const bool exists = std::filesystem::exists(path, error);
				if (error || !exists) return MakeError(ErrorCode::InvalidArgument, "Option '--{}': file not found '{}'", name, value);
				return {};
			}
			case OptionKind::ExistingDirectory:
			{
				// NOTE (M1.10): as above; the conversion is deferred to
				// FileSystem::FromUtf8.
				const std::filesystem::path path(value);
				std::error_code error;
				const bool exists = std::filesystem::exists(path, error);
				const bool isDirectory = exists && std::filesystem::is_directory(path, error);
				if (error || !isDirectory)
					return MakeError(ErrorCode::InvalidArgument, "Option '--{}': directory not found '{}'", name, value);
				return {};
			}
			case OptionKind::NewPath:
			{
				// NOTE (M1.10): as above; the conversion is deferred to
				// FileSystem::FromUtf8.
				const std::filesystem::path path(value);
				const std::filesystem::path parent = std::filesystem::absolute(path).parent_path();
				std::error_code error;
				const bool exists = std::filesystem::exists(parent, error);
				if (error || !exists)
				{
					// u8string() gives the UTF-8 bytes on every OS;
					// FileSystem::ToUtf8 (M1.10) is the reviewed replacement
					// (14 section 14.3.2).
					const std::u8string parentText = path.parent_path().u8string();
					const std::string parentString(reinterpret_cast<const char*>(parentText.data()), parentText.size());
					return MakeError(ErrorCode::InvalidArgument, "Option '--{}': parent directory '{}' does not exist", name, parentString);
				}
				return {};
			}
			case OptionKind::Choice:
			{
				bool found = false;
				for (const auto& choice : option.Choices)
					if (choice == value)
					{
						found = true;
						break;
					}
				if (!found)
				{
					std::string joined;
					for (size_t index = 0; index < option.Choices.size(); ++index)
					{
						if (index > 0) joined += ", ";
						joined += option.Choices[index];
					}
					return MakeError(ErrorCode::InvalidArgument, "Option '--{}' expects one of: {}", name, joined);
				}
				return {};
			}
			case OptionKind::Flag:
			case OptionKind::String:
				return {};
		}
		return {};
	}

	// ---------------------------------------------------------------------
	// CommandLineParser

	CommandLineParser::CommandLineParser(std::string programName, std::string description)
		: m_ProgramName(std::move(programName)),
		  m_Description(std::move(description))
	{
	}

	void CommandLineParser::AddOption(CommandLineOption option)
	{
		m_Options.push_back(std::move(option));
	}

	Result<ParsedCommandLine> CommandLineParser::Parse(int argc, char** argv) const
	{
		std::vector<std::string> rawArguments;
		std::vector<std::pair<std::string, std::string>> values;

		for (int i = 1; i < argc; ++i)
		{
			const std::string argument(argv[i]);

			// macOS Finder passes -psn_ arguments; ignore them
			// (03 section 3.13).
			if (argument.rfind("-psn_", 0) == 0) continue;

			rawArguments.push_back(argument);

			if (argument.rfind("--", 0) != 0) return MakeError(ErrorCode::InvalidArgument, "Unexpected positional argument '{}'", argument);

			// --name, --name=value or --name value.
			std::string name = argument.substr(2);
			std::string value;
			bool hasInlineValue = false;
			const size_t equals = name.find('=');
			if (equals != std::string::npos)
			{
				value = name.substr(equals + 1);
				name = name.substr(0, equals);
				hasInlineValue = true;
			}

			const CommandLineOption* option = nullptr;
			for (const auto& candidate : m_Options)
				if (candidate.Name == name)
				{
					option = &candidate;
					break;
				}
			if (option == nullptr) return MakeError(ErrorCode::InvalidArgument, "Unknown option '--{}'", name);

#if BS_DIST
			if (!option->AllConfigs) return MakeError(ErrorCode::InvalidArgument, "Option '--{}' is not available in Dist builds", name);
#endif

			for (const auto& [existingName, existingValue] : values)
				if (existingName == name) return MakeError(ErrorCode::InvalidArgument, "Option '--{}' given more than once", name);

			if (option->Kind == OptionKind::Flag)
			{
				if (hasInlineValue) return MakeError(ErrorCode::InvalidArgument, "Option '--{}' takes no value", name);
			}
			else
			{
				if (!hasInlineValue)
				{
					if (i + 1 >= argc) return MakeError(ErrorCode::InvalidArgument, "Option '--{}' expects a value", name);
					++i;
					value = argv[i];
					// The value token is part of argv[1..] too (03 section
					// 3.13, GetRawArguments).
					rawArguments.push_back(value);
				}

				const Result<void> valid = ValidateValue(option->Kind, name, value, *option);
				if (valid.IsError()) return valid.GetError();
			}

			values.emplace_back(name, std::move(value));
		}

		return ParsedCommandLine(std::move(rawArguments), std::move(values));
	}

	std::string CommandLineParser::GetUsage() const
	{
		std::string usage = m_ProgramName + " - " + m_Description + "\n\n";

		auto leftColumn = [](const CommandLineOption& option)
		{ return option.ValueName.empty() ? "--" + option.Name : "--" + option.Name + " " + option.ValueName; };

		size_t width = 0;
		for (const auto& option : m_Options)
			width = std::max(width, leftColumn(option).size());

		for (const auto& option : m_Options)
		{
			const std::string left = leftColumn(option);
			usage += "  " + left + std::string(width - left.size(), ' ') + "  " + option.Help + "\n";
		}
		return usage;
	}
}
