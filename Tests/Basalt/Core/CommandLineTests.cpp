// Command-line tests for the rules of docs/design/03-CoreSystems.md
// section 3.13. The spec lists no named test for this component (M1.6 has
// manual checks only); these cover the parsing rules directly.

#include "Basalt/Core/CommandLine.h"

#include <doctest.h>

#include <string>
#include <vector>

// Builds one option. GCC's -Wmissing-field-initializers fires on a
// brace-init passed straight as a function argument, so the option is
// built as a named variable.
static Basalt::CommandLineOption MakeOption(std::string name, Basalt::OptionKind kind, std::string valueName, std::string help)
{
	Basalt::CommandLineOption option;
	option.Name = std::move(name);
	option.Kind = kind;
	option.ValueName = std::move(valueName);
	option.Help = std::move(help);
	return option;
}

// The option set the tests parse against (file-local, 14 section 14.2).
static Basalt::CommandLineParser MakeParser()
{
	Basalt::CommandLineParser parser("BasaltRuntime", "the exported game");
	parser.AddOption(MakeOption("size", Basalt::OptionKind::Size, "<WxH>", "window size"));
	parser.AddOption(MakeOption("headless", Basalt::OptionKind::Flag, "", "no window"));

	Basalt::CommandLineOption gpu = MakeOption("gpu", Basalt::OptionKind::Integer, "<index>", "physical device index");
	gpu.Min = 0;
	gpu.Max = 15;
	parser.AddOption(gpu);

	Basalt::CommandLineOption logLevel = MakeOption("log-level", Basalt::OptionKind::Choice, "<level>", "log level");
	logLevel.Choices = { "trace", "info", "warn", "error" };
	parser.AddOption(logLevel);

	parser.AddOption(MakeOption("project", Basalt::OptionKind::ExistingFile, "<file>", "the project file"));
	parser.AddOption(MakeOption("game-dir", Basalt::OptionKind::ExistingDirectory, "<dir>", "where game.json lives"));
	parser.AddOption(MakeOption("export", Basalt::OptionKind::NewPath, "<dir>", "export target"));
	return parser;
}

// Parses `args` as argv[1..] with the program name in argv[0].
static Basalt::Result<Basalt::ParsedCommandLine> ParseArgs(const Basalt::CommandLineParser& parser, std::vector<std::string> args)
{
	std::vector<char*> argv;
	argv.push_back(const_cast<char*>("BasaltRuntime"));
	for (std::string& arg : args)
		argv.push_back(arg.data());
	return parser.Parse(static_cast<int>(argv.size()), argv.data());
}

TEST_SUITE("Unit")
{
	TEST_CASE("Core: command line parses accepted forms")
	{
		const Basalt::CommandLineParser parser = MakeParser();

		// --name value.
		auto sized = ParseArgs(parser, { "--size", "800x600" });
		REQUIRE(sized.IsOk());
		CHECK(sized.GetValue().Has("size"));
		CHECK(sized.GetValue().GetSize("size") == glm::uvec2(800, 600));
		CHECK(sized.GetValue().GetRawArguments() == std::vector<std::string>{ "--size", "800x600" });

		// --name=value.
		auto inlineValue = ParseArgs(parser, { "--size=1024x768" });
		REQUIRE(inlineValue.IsOk());
		CHECK(inlineValue.GetValue().GetSize("size") == glm::uvec2(1024, 768));

		// A flag takes no value.
		auto flagged = ParseArgs(parser, { "--headless" });
		REQUIRE(flagged.IsOk());
		CHECK(flagged.GetValue().Has("headless"));
		CHECK_FALSE(flagged.GetValue().Has("size"));

		// Integer and choice options.
		auto typed = ParseArgs(parser, { "--gpu", "3", "--log-level", "warn" });
		REQUIRE(typed.IsOk());
		CHECK(typed.GetValue().GetInteger("gpu") == 3);
		CHECK(typed.GetValue().GetString("log-level") == "warn");

		// The boundary sizes parse.
		auto boundaries = ParseArgs(parser, { "--size", "64x16384" });
		REQUIRE(boundaries.IsOk());
		CHECK(boundaries.GetValue().GetSize("size") == glm::uvec2(64, 16384));

		// -psn_ arguments are ignored (macOS Finder).
		auto finder = ParseArgs(parser, { "-psn_0_12345", "--headless" });
		REQUIRE(finder.IsOk());
		CHECK(finder.GetValue().Has("headless"));

		// ExistingFile and ExistingDirectory resolve; GetPath is absolute.
		auto paths =
			ParseArgs(parser, { "--project", std::string(BS_TEST_DATA_DIR) + "/glTF/Box/Box.glb", "--game-dir", BS_TEST_DATA_DIR });
		REQUIRE(paths.IsOk());
		CHECK(std::filesystem::is_regular_file(paths.GetValue().GetPath("project")));
		CHECK(paths.GetValue().GetPath("project").is_absolute());

		// NewPath accepts a path whose parent exists.
		auto newPath = ParseArgs(parser, { "--export", std::string(BS_TEST_DATA_DIR) + "/export-target" });
		REQUIRE(newPath.IsOk());

		// The usage text lists every option in the two-column layout.
		const std::string usage = parser.GetUsage();
		CHECK(usage.find("BasaltRuntime - the exported game") != std::string::npos);
		CHECK(usage.find("--size <WxH>") != std::string::npos);
		CHECK(usage.find("--headless") != std::string::npos);
	}

	TEST_CASE("Core: command line rejects bad input")
	{
		const Basalt::CommandLineParser parser = MakeParser();

		struct
		{
			std::vector<std::string> args;
			std::string expectedMessage;
		} cases[] = {
			{ { "--foo" },								   "Unknown option '--foo'"                                            },
			{ { "positional" },                              "Unexpected positional argument 'positional'"                       },
			{ { "--size", "800x600", "--size", "1024x768" }, "Option '--size' given more than once"                              },
			{ { "--size" },								  "Option '--size' expects a value"                                   },
			{ { "--headless=true" },                         "Option '--headless' takes no value"                                },
			{ { "--gpu", "16" },                             "Option '--gpu' expects an integer in [0, 15]"                      },
			{ { "--gpu", "abc" },                            "Option '--gpu' expects an integer in [0, 15]"                      },
			{ { "--size", "800x" },                          "Option '--size' expects a size like 800x600"                       },
			{ { "--size", "0800x600" },                      "Option '--size' expects a size like 800x600"                       },
			{ { "--size", "63x600" },                        "Option '--size' expects a size with each dimension in [64, 16384]" },
			{ { "--size", "800x16385" },                     "Option '--size' expects a size with each dimension in [64, 16384]" },
			{ { "--log-level", "loud" },                     "Option '--log-level' expects one of: trace, info, warn, error"     },
			{ { "--project", "does-not-exist.bsproj" },      "Option '--project': file not found 'does-not-exist.bsproj'"        },
			{ { "--game-dir", "does-not-exist" },            "Option '--game-dir': directory not found 'does-not-exist'"         },
			{ { "--export", "no/such/dir/out.bin" },         "Option '--export': parent directory 'no/such/dir' does not exist"  },
		};

		for (const auto& testCase : cases)
		{
			// The case's arguments go into every message: CAPTURE would
			// accumulate across the loop and attach to unrelated later failures.
			std::string argsText;
			for (const std::string& arg : testCase.args)
			{
				if (!argsText.empty())
				{
					argsText += " ";
				}
				argsText += arg;
			}
			const Basalt::Result<Basalt::ParsedCommandLine> result = ParseArgs(parser, testCase.args);
			CHECK_FALSE_MESSAGE(result.IsOk(), "case '" << argsText << "' must be rejected");
			CHECK_MESSAGE(
				result.GetError().Code == Basalt::ErrorCode::InvalidArgument, "case '" << argsText << "' must report InvalidArgument");
			CHECK_MESSAGE(
				result.GetError().Message == testCase.expectedMessage, "case '" << argsText << "' must report the expected message");
		}
	}
}
