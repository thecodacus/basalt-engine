#include "ScriptTestBatch.h"

#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/ViewportPanel.h"
#include "Editor/Project/Project.h"
#include "Editor/Rpc/Handlers/AssetRef.h"

#include <spdlog/fmt/fmt.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// The frame a test run steps at. A test is deterministic by default and every
		// wait it makes is counted in frames, so the wall-clock length of a frame is
		// none of the test's business; the fixed delta is also what a stepped play
		// session uses (EditorLayer::UpdateScene).
		constexpr float TestFrameSeconds = 1.0f / 60.0f;

		// The size of a `Test.Screenshot` picture. 1280x720 is what
		// 11-AgentControl.md section 11.4.12's `viewport.screenshot` captures at by
		// default, and a test's picture is read by a person or an agent, not compared.
		constexpr uint32_t ScreenshotWidth = 1280;
		constexpr uint32_t ScreenshotHeight = 720;

		// `*` matches any run of characters, `?` exactly one, and everything else is
		// itself. Iterative rather than recursive: a filter is data an agent sends, and
		// a pathological one should not be able to reach the stack limit.
		bool MatchGlob(std::string_view pattern, std::string_view text)
		{
			std::size_t patternIndex = 0;
			std::size_t textIndex = 0;
			std::size_t starPattern = std::string_view::npos;
			std::size_t starText = 0;
			while (textIndex < text.size())
			{
				if (patternIndex < pattern.size() && (pattern[patternIndex] == '?' || pattern[patternIndex] == text[textIndex]))
				{
					++patternIndex;
					++textIndex;
					continue;
				}
				if (patternIndex < pattern.size() && pattern[patternIndex] == '*')
				{
					starPattern = patternIndex++;
					starText = textIndex;
					continue;
				}
				// Backtracking: the star gives up one more character than it had. The
				// text index has to move with it, or the loop cannot make progress.
				if (starPattern != std::string_view::npos && starText < text.size())
				{
					patternIndex = starPattern + 1;
					textIndex = ++starText;
					continue;
				}
				return false;
			}
			while (patternIndex < pattern.size() && pattern[patternIndex] == '*')
				++patternIndex;
			return patternIndex == pattern.size();
		}

		bool HasTag(const Scripting::ScriptTestFile& file, std::string_view tag)
		{
			return std::find(file.Tags.begin(), file.Tags.end(), tag) != file.Tags.end();
		}

		// XML text: the five characters a text node cannot carry as itself.
		std::string XmlEscape(std::string_view text)
		{
			std::string escaped;
			escaped.reserve(text.size());
			for (const char character : text)
			{
				switch (character)
				{
					case '&':
						escaped += "&amp;";
						break;
					case '<':
						escaped += "&lt;";
						break;
					case '>':
						escaped += "&gt;";
						break;
					case '"':
						escaped += "&quot;";
						break;
					case '\'':
						escaped += "&apos;";
						break;
					default:
						escaped.push_back(character);
						break;
				}
			}
			return escaped;
		}

		// The case of a `<stem>/<case>` test name, empty for a file's own `Run`.
		std::string CaseNameOf(std::string_view name, std::string_view stem)
		{
			const std::string prefix = std::string(stem) + "/";
			return name.starts_with(prefix) ? std::string(name.substr(prefix.size())) : std::string{};
		}

		// Section 9.8.2 step 6's three statuses, spelled the way the section spells them.
		const char* OutcomeName(const Scripting::ScriptTestResult& result)
		{
			switch (result.Status)
			{
				case Scripting::ScriptTestResult::Outcome::Passed:
					return "Passed";
				case Scripting::ScriptTestResult::Outcome::Failed:
					return "Failed";
				case Scripting::ScriptTestResult::Outcome::Error:
					break;
			}
			return "Error";
		}

		// The file writes one picture and says where. Null when there is nothing to
		// render into -- a null-GPU run, or an editor whose viewport was never created
		// -- which is not a failure: the screenshot is an attachment, and the test's
		// verdict never depends on it.
		void WritePng(const std::filesystem::path& path, const std::vector<uint8_t>& pixels, const uint32_t width, const uint32_t height)
		{
			if (!stbi_write_png(FileSystem::ToUtf8(path).c_str(), static_cast<int>(width), static_cast<int>(height), 4, pixels.data(),
					static_cast<int>(width * 4)))
			{
				BS_CORE_WARN_TAG("Tests", "the screenshot could not be written to {}", FileSystem::ToUtf8(path));
			}
		}
	} // namespace

	std::vector<Scripting::ScriptTestFile> SelectScriptTests(std::vector<Scripting::ScriptTestFile> files, std::string_view filter)
	{
		const bool byTag = filter.starts_with("tag:");
		// Section 13.4.4's default is `*`; an empty filter means the same thing, because
		// a caller that passed nothing meant all of it.
		if (filter.empty() || filter == "*") return files;

		std::vector<Scripting::ScriptTestFile> selected;
		for (Scripting::ScriptTestFile& file : files)
		{
			if (byTag)
			{
				if (HasTag(file, filter.substr(4))) selected.push_back(std::move(file));
				continue;
			}
			// A file is kept when its own name matches or when any test it contributes
			// does, because `LineClear/*` is as natural a filter as `LineClear`.
			for (const std::string& name : file.TestNames())
			{
				if (MatchGlob(filter, name))
				{
					selected.push_back(std::move(file));
					break;
				}
			}
		}
		return selected;
	}

	std::string FormatTestLine(const Scripting::ScriptTestResult& result)
	{
		switch (result.Status)
		{
			case Scripting::ScriptTestResult::Outcome::Passed:
				return fmt::format("PASS {} ({} frames, {:.3f} s)", result.Name, result.Frames, result.DurationSeconds);
			case Scripting::ScriptTestResult::Outcome::Failed:
				return fmt::format("{} {}: {} ({} frames)", result.TimedOut ? "TIME" : "FAIL", result.Name, result.Message, result.Frames);
			case Scripting::ScriptTestResult::Outcome::Error:
				break;
		}
		// Section 9.8.1: a file that broke a rule says which one. The reasons are the
		// line, because a file with two is a file the author has to look at twice.
		std::string line = fmt::format("ERROR {}", result.Name);
		for (const ScriptError& error : result.Errors)
			line += fmt::format("\n  - {}:{}: {}", result.Path, error.Line, error.Message);
		if (result.Errors.empty() && !result.Message.empty()) line += fmt::format(": {}", result.Message);
		return line;
	}

	CoverageReport CollectCoverageReport()
	{
		const Scripting::ScriptApiRegistry& registry = Scripting::GetGlobalApiRegistry();
		CoverageReport report;
		report.Total = registry.GetEntries().size();
		for (const Scripting::ScriptApiEntry& entry : registry.GetEntries())
		{
			if (entry.CallCount != 0)
			{
				++report.Covered;
				continue;
			}
			// GetUncovered is the section's list and already leaves the callbacks out;
			// the report is built from the entries so the order is the registry's.
			report.Missing.push_back(fmt::format("{}.{} ({})", entry.Module, entry.Name, Scripting::ToString(entry.Kind)));
		}
		std::sort(report.Missing.begin(), report.Missing.end());
		return report;
	}

	std::string FormatCoverageGate(const CoverageReport& report)
	{
		// Nothing missing is nothing to say: the caller prints what this returns.
		if (report.Missing.empty()) return {};
		std::string message =
			fmt::format("Script API coverage gate FAILED: {} of {} entries never called:", report.Missing.size(), report.Total);
		for (const std::string& entry : report.Missing)
			message += fmt::format("\n  - {}", entry);
		return message;
	}

	// Section 9.8.2 step 6's default report sits two directories below the project, and
	// FileSystem::WriteText writes through a temporary beside the file rather than
	// creating the directory it is in.
	void CreateParentDirectories(const std::filesystem::path& path)
	{
		std::error_code code;
		std::filesystem::create_directories(path.parent_path(), code);
	}

	Result<void> WriteCoverageReport(const std::filesystem::path& path, const CoverageReport& report)
	{
		CreateParentDirectories(path);
		Json::Document document = Json::Document::object();
		document["Format"] = "ScriptApiCoverage";
		document["Version"] = 1;
		document["Total"] = static_cast<std::int64_t>(report.Total);
		document["Covered"] = static_cast<std::int64_t>(report.Covered);
		Json::Document missing = Json::Document::array();
		for (const std::string& entry : report.Missing)
			missing.push_back(entry);
		document["Missing"] = std::move(missing);
		return FileSystem::WriteText(path, document.dump(2));
	}

	Result<void> WriteJUnitReport(const std::filesystem::path& path, const TestBatchSummary& summary)
	{
		CreateParentDirectories(path);
		double duration = 0.0;
		for (const Scripting::ScriptTestResult& result : summary.Results)
			duration += result.DurationSeconds;

		std::string xml;
		xml += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
		xml += fmt::format("<testsuites name=\"Basalt\" tests=\"{}\" failures=\"{}\" errors=\"{}\" time=\"{:.3f}\">\n", summary.Total(),
			summary.Failed(), summary.Errored(), duration);
		xml += fmt::format("  <testsuite name=\"ScriptTests\" tests=\"{}\" failures=\"{}\" errors=\"{}\" time=\"{:.3f}\">\n",
			summary.Total(), summary.Failed(), summary.Errored(), duration);
		for (const Scripting::ScriptTestResult& result : summary.Results)
		{
			xml += fmt::format("    <testcase name=\"{}\" classname=\"{}\" time=\"{:.3f}\" frames=\"{}\">\n", XmlEscape(result.Name),
				XmlEscape(result.Path), result.DurationSeconds, result.Frames);
			if (result.Status != Scripting::ScriptTestResult::Outcome::Passed)
			{
				const std::string tag = result.Status == Scripting::ScriptTestResult::Outcome::Error ? "error" : "failure";
				// An error result that never got as far as running -- a file that does
				// not compile, a scene the project does not have -- carries its reasons
				// as script errors rather than as one message. A report with nothing in
				// its message attribute would say nothing at all, so the first of them
				// stands in and all of them go in the text.
				std::string message = result.Message;
				std::string sourceFile = result.File;
				std::uint32_t sourceLine = result.Line;
				if (message.empty() && !result.Errors.empty())
				{
					message = result.Errors.front().Message;
					sourceFile = result.Path;
					sourceLine = result.Errors.front().Line;
				}
				xml += fmt::format("      <{} message=\"{}\" type=\"{}\">", tag, XmlEscape(message), OutcomeName(result));
				if (!sourceFile.empty()) xml += fmt::format(" source=\"{}:{}\"", XmlEscape(sourceFile), sourceLine);
				xml += fmt::format("{}\n", XmlEscape(message));
				for (const ScriptError& error : result.Errors)
					xml += fmt::format("        {}\n", XmlEscape(fmt::format("{}: {}", error.Line, error.Message)));
				for (const std::string& entry : result.Log)
					xml += fmt::format("      {}\n", XmlEscape(entry));
				xml += fmt::format("      </{}>\n", tag);
			}
			if (!result.Screenshots.empty())
			{
				xml += "      <properties>\n";
				for (const std::string& shot : result.Screenshots)
					xml += fmt::format("        <property name=\"screenshot\" value=\"{}\"/>\n", XmlEscape(shot));
				xml += "      </properties>\n";
			}
			xml += "    </testcase>\n";
		}
		xml += "  </testsuite>\n</testsuites>\n";
		return FileSystem::WriteText(path, xml);
	}

	Result<TestBatchSummary> RunScriptTests(EditorLayer& layer, const TestBatchOptions& options)
	{
		EditorContext& context = layer.GetContext();
		const Project* project = context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");

		// Section 13.6.1: counting is on before any VM is created, and every session a
		// run creates counts through the same registry.
		if (options.Coverage) Scripting::GetGlobalApiRegistry().SetCoverageEnabled(true);

		const std::vector<Scripting::ScriptTestFile> files = Scripting::ReadScriptTestFiles(project->GetDirectory());
		if (files.empty()) return MakeError(ErrorCode::NotFound, "the project has no Tests directory with *.test.lua files");
		const std::vector<Scripting::ScriptTestFile> selected = SelectScriptTests(files, options.Filter);
		if (selected.empty()) return MakeError(ErrorCode::ValidationFailed, "no test matched '{}'", options.Filter);

		const std::filesystem::path shotDirectory = options.ScreenshotDirectory.empty()
			? project->GetDirectory() / ".basalt" / "test-results" / "screenshots"
			: options.ScreenshotDirectory;

		TestBatchSummary summary;
		for (const Scripting::ScriptTestFile& file : selected)
		{
			for (const std::string& name : file.TestNames())
			{
				// Section 9.8.1: an invalid file is an error result with its reasons and
				// no session at all, and a `Tests` file whose cases are all invalid still
				// reports once per case it would have run.
				if (!file.IsValid())
				{
					Scripting::ScriptTestResult result;
					result.Name = name;
					result.Path = file.Path;
					result.Status = Scripting::ScriptTestResult::Outcome::Error;
					result.Errors = file.Errors;
					summary.Results.push_back(std::move(result));
					continue;
				}

				Scripting::ScriptTestRunOptions runOptions;
				runOptions.TimeoutFrames = file.TimeoutFrames;
				runOptions.Name = name;
				runOptions.Path = file.Path;
				runOptions.CaptureScreenshot = [&layer, &context, shotDirectory](const std::string& screenshotName)
				{
					ViewportPanel* viewport = layer.GetViewportPanel();
					if (viewport == nullptr) return;
					ViewportCaptureSpecification capture;
					capture.Width = ScreenshotWidth;
					capture.Height = ScreenshotHeight;
					capture.Camera = CaptureCamera::Panel;
					std::optional<std::vector<uint8_t>> pixels = viewport->Capture(context, capture);
					if (!pixels.has_value()) return;
					WritePng(shotDirectory / (screenshotName + ".png"), *pixels, ScreenshotWidth, ScreenshotHeight);
				};

				Scripting::ScriptTestResult result;
				result.Name = name;
				result.Path = file.Path;

				// Section 9.8.2 step 1: the test's own scene, then a session with
				// `TestMode` on. The scene of one test never leaks into the next, because
				// the next test opens its own before it starts its own session.
				const Result<AssetHandle> scene = ResolveAssetRef(*assets, file.Scene, "Scene");
				if (scene.IsError())
				{
					result.Status = Scripting::ScriptTestResult::Outcome::Error;
					result.Message = scene.GetError().Message;
					summary.Results.push_back(std::move(result));
					continue;
				}
				const Result<void> opened = layer.OpenScene(scene.GetValue(), true);
				if (opened.IsError())
				{
					result.Status = Scripting::ScriptTestResult::Outcome::Error;
					result.Message = opened.GetError().Message;
					summary.Results.push_back(std::move(result));
					continue;
				}

				PlaySessionOptions playOptions;
				// Section 9.8.2 step 1: as the file declares it. The session starts Paused
				// so the layer's own frame update leaves the stepping to this run --
				// otherwise every simulated frame would be simulated twice.
				playOptions.Deterministic = file.Deterministic;
				playOptions.TestMode = true;
				playOptions.StartPaused = true;
				const Result<void> started = layer.StartPlay(playOptions);
				if (started.IsError())
				{
					result.Status = Scripting::ScriptTestResult::Outcome::Error;
					result.Message = started.GetError().Message;
					summary.Results.push_back(std::move(result));
					continue;
				}

				{
					// Section 9.8.2 step 3's order, one frame at a time: the scene's
					// stages, then the test coroutine, then whatever it yielded.
					Scripting::ScriptTestRunner runner(context.GetSession()->GetScripts(), runOptions);
					const Result<std::string> source = FileSystem::ReadText(project->GetDirectory() / FileSystem::FromUtf8(file.Path));
					Result<void> begun;
					if (source.IsOk())
						begun =
							runner.Begin(source.GetValue(), fmt::format("@{}", FileSystem::ToUtf8(file.Path)), CaseNameOf(name, file.Name));
					else
						begun = source.GetError();
					if (begun.IsOk())
					{
						while (!runner.IsFinished())
						{
							// Injected input takes effect at the next BeginFrame, and a
							// test's frames are frames of their own rather than the editor's.
							Input::BeginFrame();
							context.GetSession()->Update(Timestep(TestFrameSeconds));
							runner.Step(Timestep(TestFrameSeconds));
						}
					}
					result = runner.GetResult();
					if (!begun.IsOk())
					{
						result.Status = Scripting::ScriptTestResult::Outcome::Error;
						result.Message = begun.GetError().Message;
					}
				}

				// Section 9.8.2 step 6: the session stops and the edit scene comes back
				// exactly as it was. A session that will not stop is logged and the run
				// goes on: the next test opens its own scene before it starts its own
				// session, and one test that wedged the editor is not a reason to abandon
				// the rest of the selection.
				if (const Result<void> stopped = layer.StopPlay(); stopped.IsError())
					BS_CORE_WARN_TAG("Tests", "the session of '{}' could not be stopped: {}", name, stopped.GetError().Message);

				summary.Results.push_back(std::move(result));

				if (options.StopOnFailure && summary.Results.back().Status != Scripting::ScriptTestResult::Outcome::Passed) break;
			}
		}

		// Section 9.8.2 step 6's report, written by whoever asked for it: the command
		// line, the batch file and `test.run` all hand over a path, and a caller that
		// asked for none gets none. A report that will not write fails the run rather
		// than passing quietly with the numbers nowhere to read them.
		if (!options.ReportPath.empty())
		{
			if (const Result<void> written = WriteJUnitReport(options.ReportPath, summary); written.IsError())
				return MakeError(
					ErrorCode::IoError, "could not write {}: {}", FileSystem::ToUtf8(options.ReportPath), written.GetError().Message);
		}
		return summary;
	}
} // namespace Basalt::Editor
