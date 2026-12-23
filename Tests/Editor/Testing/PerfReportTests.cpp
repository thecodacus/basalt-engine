// The performance report of docs/design/13-Testing.md section 13.9, as
// 10-Editor.md section 10.1.4 defines its shape.
//
// The run that produces the samples needs a GPU and a play session, and what can
// be got wrong without one is everything here: the percentile rule (nearest rank,
// not interpolation), which figures are means and which are maxima, the pass list
// in pass order, and the file. A report is read by Tools/ci/compare_perf.py on
// another machine, so the shape is a contract, and a contract is worth pinning.

#include "Editor/PerfReport.h"

#include "Basalt/Core/Result.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/ChildProcess.h"

#include <doctest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace
{
	using Basalt::Editor::PerfReport;

	PerfReport MakeReport()
	{
		PerfReport report;
		report.EngineVersion = "0.1.0";
		report.Commit = "abcdef0";
		report.Gpu = "llvmpipe";
		report.Scene = "Scenes/AllFeatures.scene";
		report.Quality = "Medium";
		report.Width = 1920;
		report.Height = 1080;
		report.WarmupFrames = 120;
		report.Frames = 4;
		report.CpuFrameMs = { 1.0f, 2.0f, 3.0f, 4.0f };
		report.GpuFrameMs = { 0.5f, 1.5f };
		report.PassGpuMs = {
			{ "ForwardOpaque", 0.8f },
            { "Bloom",         0.2f }
		};
		report.DrawCalls = 12.0f;
		report.Instances = 30.0f;
		report.Triangles = 1500.0f;
		report.GpuMemoryBytes = 4096;
		report.LuaMemoryKB = 512;
		report.ScriptErrors = 0;
		return report;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Editor: Perf takes the percentile by nearest rank, not by interpolation")
	{
		// The rule 10-Editor.md section 10.1.4 names. On four samples the 95th is
		// rank ceil(0.95 * 4) = 4, the largest: an interpolated percentile would say
		// 3.95 and a report that said so would not match the next one's arithmetic.
		const std::vector<float> samples = { 1.0f, 2.0f, 3.0f, 4.0f };
		CHECK(Basalt::Editor::NearestRankPercentile(samples, 95.0f) == doctest::Approx(4.0f));
		CHECK(Basalt::Editor::NearestRankPercentile(samples, 99.0f) == doctest::Approx(4.0f));
		// Rank ceil(0.5 * 4) = 2 is the second smallest.
		CHECK(Basalt::Editor::NearestRankPercentile(samples, 50.0f) == doctest::Approx(2.0f));

		// Unsorted input gives the same answer: the report does not depend on the
		// order the frames happened to finish in.
		const std::vector<float> shuffled = { 3.0f, 1.0f, 4.0f, 2.0f };
		CHECK(Basalt::Editor::NearestRankPercentile(shuffled, 95.0f) == doctest::Approx(4.0f));
		CHECK(Basalt::Editor::NearestRankPercentile(shuffled, 50.0f) == doctest::Approx(2.0f));

		// The 0th percentile is the smallest sample, not an accident of unsigned
		// arithmetic one past the start of the span.
		CHECK(Basalt::Editor::NearestRankPercentile(samples, 0.0f) == doctest::Approx(1.0f));

		// A run that measured nothing answers 0 rather than reading past the end.
		const std::vector<float> none;
		CHECK(Basalt::Editor::NearestRankPercentile(none, 95.0f) == doctest::Approx(0.0f));
		CHECK(Basalt::Editor::Mean(none) == doctest::Approx(0.0f));

		CHECK(Basalt::Editor::Mean(samples) == doctest::Approx(2.5f));
	}

	TEST_CASE("Editor: a perf report carries every field of the table, spelled as the table spells it")
	{
		const Basalt::Json::Document document = Basalt::Editor::ToJson(MakeReport());

		const bool isPerfReport = document["Format"] == "PerfReport";
		CHECK_MESSAGE(isPerfReport, "the format name is what compare_perf.py keys on");
		CHECK(document["Version"] == 1);
		CHECK(document["EngineVersion"] == "0.1.0");
		CHECK(document["Commit"] == "abcdef0");
		CHECK(document["Gpu"] == "llvmpipe");
		CHECK(document["Scene"] == "Scenes/AllFeatures.scene");
		CHECK(document["Quality"] == "Medium");
		CHECK(document["WarmupFrames"] == 120);
		CHECK(document["Frames"] == 4);

		// The size is the two-element array of the table, in pixels.
		REQUIRE(document["Size"].is_array());
		CHECK(document["Size"].size() == 2);
		CHECK(document["Size"][0] == 1920);
		CHECK(document["Size"][1] == 1080);

		CHECK(document["CpuFrameMs"]["Mean"] == doctest::Approx(2.5));
		CHECK(document["CpuFrameMs"]["P95"] == doctest::Approx(4.0));
		CHECK(document["CpuFrameMs"]["P99"] == doctest::Approx(4.0));
		CHECK(document["GpuFrameMs"]["Mean"] == doctest::Approx(1.0));
		CHECK(document["GpuFrameMs"]["P95"] == doctest::Approx(1.5));
		// The GPU frame has no P99 in the table; a report that grew one would be
		// compared against a field the specification does not define.
		CHECK(!document["GpuFrameMs"].contains("P99"));

		REQUIRE(document["GpuPassMs"].is_array());
		REQUIRE(document["GpuPassMs"].size() == 2);
		// In pass order, each a name and a mean.
		CHECK(document["GpuPassMs"][0]["Name"] == "ForwardOpaque");
		CHECK(document["GpuPassMs"][0]["Mean"] == doctest::Approx(0.8));
		CHECK(document["GpuPassMs"][1]["Name"] == "Bloom");

		CHECK(document["DrawCalls"] == doctest::Approx(12.0));
		CHECK(document["Instances"] == doctest::Approx(30.0));
		CHECK(document["Triangles"] == doctest::Approx(1500.0));
		CHECK(document["GpuMemoryBytes"] == 4096);
		CHECK(document["LuaMemoryKB"] == 512);
		CHECK(document["ScriptErrors"] == 0);
	}

	TEST_CASE("Editor: a perf report round-trips through the file it is written to")
	{
		const std::filesystem::path path = std::filesystem::path(BS_TEST_RESULTS_DIR) / "perf" / "nested" / "perf.json";
		std::filesystem::remove_all(path.parent_path().parent_path());

		const Basalt::Editor::PerfReport report = MakeReport();
		const Basalt::Result<void> written = Basalt::Editor::WritePerfReport(path, report);
		CHECK_MESSAGE(written.IsOk(), "the report could not be written: " << written.GetError().Message);
		// The parent directories are the writer's business: a nightly that names a
		// folder per run should not fail because the folder is not there.
		CHECK(std::filesystem::exists(path));

		const Basalt::Result<Basalt::Json::Document> reparsed = Basalt::Json::ParseFile(path);
		REQUIRE_MESSAGE(reparsed.IsOk(), "the report is not readable json: " << reparsed.GetError().Message);
		CHECK(Basalt::Editor::ToJson(report) == reparsed.GetValue());

		std::filesystem::remove_all(path.parent_path().parent_path());
	}

	TEST_CASE("Editor: the benchmark command line refuses what it cannot measure")
	{
		// 10-Editor.md section 10.1.4. A benchmark without a project has no scene and
		// no play session to measure; --null-gpu has no frame to time; a report path
		// with no run behind it would be written by nothing. Each exits 2 with a line
		// saying which, rather than running and reporting a number that means nothing.
		//
		// Validation happens before a window, a device or a project is created, so
		// these run wherever the test suite runs.
		const std::string editor = BS_EDITOR_EXECUTABLE;
		const std::filesystem::path output = std::filesystem::path(BS_TEST_RESULTS_DIR) / "perf-usage.txt";

		struct Case
		{
			std::vector<std::string> arguments;
			const char* why;
		};
		const std::vector<Case> cases = {
			{ { "--benchmark", "10" },																			  "no project"      },
			{ { "--benchmark", "10", "--null-gpu" },																"no GPU"          },
			{ { "--benchmark-report", "perf.json" },																"no benchmark"    },
			// A flag, not one that takes a value: a two-valued option is refused by
			// the parser before any of the editor's own rules get to speak.
			{ { "--project", "Tests/Projects/FeatureTest/FeatureTest.bsproj", "--benchmark", "10", "--run-tests" }, "two batch modes" },
		};

		for (const Case& testCase : cases)
		{
			const std::string outputText = Basalt::FileSystem::ToUtf8(output);
			int status = 0;
			const bool ran = Basalt::Testing::RunChildProcess(editor, testCase.arguments, outputText, status);
			// "Could not be run" says nothing about *why*, and on the machine that
			// found it there is nobody to log into. The child's own output is the
			// answer and it is already on disk, so read it back into the message.
			std::string childOutput;
			if (std::filesystem::exists(output))
			{
				std::ifstream file(output);
				// Not istreambuf_iterator: gcc 13's -Wnull-dereference reaches
				// into <streambuf> for it.
				char buffer[512];
				while (file.read(buffer, sizeof(buffer)) || file.gcount() > 0)
					childOutput.append(buffer, static_cast<size_t>(file.gcount()));
			}
			CHECK_MESSAGE(ran, "the editor could not be run: " << testCase.why << "\n" << childOutput);
			CHECK_MESSAGE(status == 2, "exit code for " << testCase.why << " was " << status << ", not 2\n" << childOutput);
		}

		// A grandchild of the editor may still hold the file. Failing to remove it
		// is not a failure of the test.
		std::error_code ignored;
		std::filesystem::remove(output, ignored);
	}
}
