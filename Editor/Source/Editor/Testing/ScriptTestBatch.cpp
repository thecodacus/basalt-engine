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
	// One frame of the run, and the machinery around it.
	ScriptTestRun::ScriptTestRun(EditorLayer& layer) : m_Layer(layer)
	{
	}

	Result<void> ScriptTestRun::Begin(const TestBatchOptions& options)
	{
		m_Options = options;
		EditorContext& context = m_Layer.GetContext();
		const Project* project = context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");
		if (context.GetAssetManager() == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");

		// Section 13.6.1: counting is on before any VM is created, and every session the
		// run creates counts through the same registry.
		if (m_Options.Coverage) Scripting::GetGlobalApiRegistry().SetCoverageEnabled(true);

		m_Files = Scripting::ReadScriptTestFiles(project->GetDirectory());
		if (m_Files.empty()) return MakeError(ErrorCode::NotFound, "the project has no Tests directory with *.test.lua files");
		m_Files = SelectScriptTests(std::move(m_Files), m_Options.Filter);
		if (m_Files.empty()) return MakeError(ErrorCode::ValidationFailed, "no test matched '{}'", m_Options.Filter);

		for (const Scripting::ScriptTestFile& file : m_Files)
			m_SelectedCount += file.TestNames().size();
		m_ScreenshotDirectory = m_Options.ScreenshotDirectory.empty() ? project->GetDirectory() / ".basalt" / "test-results" / "screenshots"
																	  : m_Options.ScreenshotDirectory;
		return {};
	}

	bool ScriptTestRun::StartNextTest()
	{
		EditorContext& context = m_Layer.GetContext();
		const Project* project = context.GetActiveProject();
		EditorAssetManager* assets = context.GetAssetManager();

		// The tests that cannot run are answered without a frame: a file that broke a
		// rule of section 9.8.1, or a scene the project does not have.
		while (!m_Finished && m_FileIndex < m_Files.size())
		{
			const Scripting::ScriptTestFile& file = m_Files[m_FileIndex];
			const std::vector<std::string> names = file.TestNames();
			if (m_NameIndex >= names.size())
			{
				++m_FileIndex;
				m_NameIndex = 0;
				continue;
			}
			const std::string& name = names[m_NameIndex];

			m_Result = Scripting::ScriptTestResult{};
			m_Result.Name = name;
			m_Result.Path = file.Path;
			++m_NameIndex;

			if (!file.IsValid())
			{
				// Section 9.8.1: an invalid file is an error result with its reasons and
				// no session at all, and a `Tests` file whose cases are all invalid still
				// reports once per case it would have run.
				m_Result.Status = Scripting::ScriptTestResult::Outcome::Error;
				m_Result.Errors = file.Errors;
				m_Summary.Results.push_back(m_Result);
				++m_Done;
				continue;
			}

			// Section 9.8.2 step 1: the test's own scene, and 11-AgentControl.md
			// §11.4.19's promise that the editor state is unchanged afterwards -- so it is
			// loaded into a Scene of its own and handed to the session, never opened as the
			// edit scene. A test's scene therefore cannot leak into the next test, and the
			// project's edit scene survives the whole run.
			const Result<AssetHandle> sceneAsset = ResolveAssetRef(*assets, file.Scene, "Scene");
			if (sceneAsset.IsError())
			{
				m_Result.Message = sceneAsset.GetError().Message;
				m_Summary.Results.push_back(m_Result);
				++m_Done;
				continue;
			}
			const Result<Ref<Scene>> loaded = m_Layer.LoadScene(sceneAsset.GetValue());
			if (loaded.IsError())
			{
				m_Result.Message = loaded.GetError().Message;
				m_Summary.Results.push_back(m_Result);
				++m_Done;
				continue;
			}

			PlaySessionOptions playOptions;
			// Section 9.8.2 step 1: deterministic and seeded as the file declares it, with
			// `TestMode` on. The session starts Paused so the layer's own frame update
			// leaves the stepping to this run -- otherwise every simulated frame would be
			// simulated twice.
			playOptions.Deterministic = file.Deterministic;
			playOptions.TestMode = true;
			playOptions.StartPaused = true;
			const Result<void> started = m_Layer.StartPlayOnScene(playOptions, loaded.GetValue());
			if (started.IsError())
			{
				m_Result.Message = started.GetError().Message;
				m_Summary.Results.push_back(m_Result);
				++m_Done;
				continue;
			}

			Scripting::ScriptTestRunOptions runOptions;
			runOptions.TimeoutFrames = file.TimeoutFrames;
			runOptions.Name = name;
			runOptions.Path = file.Path;
			runOptions.CaptureScreenshot = [this, &context](const std::string& screenshotName)
			{
				// Section 9.8's screenshot: a picture of what the test was looking at. A
				// null-GPU run has no viewport, and a picture is an attachment whose
				// absence is never the test's business.
				ViewportPanel* viewport = m_Layer.GetViewportPanel();
				if (viewport == nullptr) return;
				ViewportCaptureSpecification capture;
				capture.Width = ScreenshotWidth;
				capture.Height = ScreenshotHeight;
				capture.Camera = CaptureCamera::Panel;
				const std::optional<std::vector<uint8_t>> pixels = viewport->Capture(context, capture);
				if (!pixels.has_value()) return;
				WritePng(m_ScreenshotDirectory / (screenshotName + ".png"), *pixels, ScreenshotWidth, ScreenshotHeight);
			};

			m_Runner = std::make_unique<Scripting::ScriptTestRunner>(context.GetSession()->GetScripts(), runOptions);
			const std::filesystem::path sourcePath = project->GetDirectory() / FileSystem::FromUtf8(file.Path);
			const Result<std::string> source = FileSystem::ReadText(sourcePath);
			const Result<void> begun = source.IsOk()
				? m_Runner->Begin(source.GetValue(), fmt::format("@{}", FileSystem::ToUtf8(file.Path)), CaseNameOf(name, file.Name))
				: Result<void>(source.GetError());
			if (!begun.IsOk())
			{
				// A file that was there a moment ago and is not now, or does not compile:
				// the session it started is stopped and the test is answered.
				m_Result = m_Runner->GetResult();
				m_Result.Message = begun.GetError().Message;
				// The runner first: it borrows registry references from the session's Lua
				// state, and stopping the session frees that state.
				m_Runner.reset();
				if (const Result<void> stopped = m_Layer.StopPlay(); stopped.IsError())
					BS_CORE_WARN_TAG("Tests", "the session of '{}' could not be stopped: {}", name, stopped.GetError().Message);
				m_Summary.Results.push_back(m_Result);
				++m_Done;
				continue;
			}

			m_CurrentTest = name;
			return true;
		}
		m_Finished = true;
		return false;
	}

	void ScriptTestRun::Step()
	{
		if (m_Finished) return;

		if (m_Runner != nullptr)
		{
			// Section 9.8.2 step 3's order, one frame at a time: the scene's stages, then
			// the test coroutine, then whatever it yielded. Injected input takes effect at
			// the next BeginFrame, and a test's frames are frames of their own rather than
			// the editor's.
			//
			// The frame's input snapshot is NOT taken here: Application::Update already
			// called Input::BeginFrame before the editor's layers ran, and this runs
			// inside one of those layers. A second snapshot in the same frame would clear
			// the per-frame edges the injection just set -- pressed, released, the mouse
			// delta and the scroll delta -- before the coroutine that injected them is
			// resumed to read them, so a test could never see an edge at all. One frame of
			// input is one snapshot, wherever the test runs.
			EditorContext& context = m_Layer.GetContext();
			context.GetSession()->Update(Timestep(TestFrameSeconds));
			m_Runner->Step(Timestep(TestFrameSeconds));
			if (!m_Runner->IsFinished()) return;

			m_Result = m_Runner->GetResult();
			const std::string name = m_CurrentTest;
			m_CurrentTest.clear();
			// The runner goes first, always: it holds registry references into the session's
			// Lua state, and stopping the session takes that state with it. Unreferencing
			// after the state is gone is a use-after-free.
			m_Runner.reset();
			// Section 9.8.2 step 6: the session stops and the edit scene comes back
			// exactly as it was. A session that will not stop is logged and the run goes
			// on: the next test opens its own scene before it starts its own session, and
			// one test that wedged the editor is not a reason to abandon the rest of the
			// selection.
			if (const Result<void> stopped = m_Layer.StopPlay(); stopped.IsError())
				BS_CORE_WARN_TAG("Tests", "the session of '{}' could not be stopped: {}", name, stopped.GetError().Message);
			m_Summary.Results.push_back(m_Result);
			++m_Done;

			// Section 11.4.19's `StopOnFailure`: the run ends here and the tests after it
			// are neither run nor reported.
			if (m_Options.StopOnFailure && m_Result.Status != Scripting::ScriptTestResult::Outcome::Passed)
			{
				m_Files.clear();
				m_Finished = true;
			}
		}
		StartNextTest();
	}

	void ScriptTestRun::Abort()
	{
		if (m_Runner != nullptr)
		{
			const std::string name = m_CurrentTest;
			m_CurrentTest.clear();
			// A cancelled test is a test suspended mid-wait, so its runner is the one case
			// where the destructor really does unreference: the runner has to go before the
			// session, whose Lua state it borrows.
			m_Runner.reset();
			if (const Result<void> stopped = m_Layer.StopPlay(); stopped.IsError())
				BS_CORE_WARN_TAG("Tests", "the session of '{}' could not be stopped: {}", name, stopped.GetError().Message);
		}
		m_Files.clear();
		m_Finished = true;
	}

	Result<void> ScriptTestRun::Finish()
	{
		if (!m_Options.ReportPath.empty())
		{
			if (const Result<void> written = WriteJUnitReport(m_Options.ReportPath, m_Summary); written.IsError())
				return MakeError(
					ErrorCode::IoError, "could not write {}: {}", FileSystem::ToUtf8(m_Options.ReportPath), written.GetError().Message);
		}
		m_Finished = true;
		return {};
	}

	Result<TestBatchSummary> RunScriptTests(EditorLayer& layer, const TestBatchOptions& options)
	{
		ScriptTestRun run(layer);
		const Result<void> begun = run.Begin(options);
		if (begun.IsError()) return begun.GetError();
		while (!run.IsFinished())
			run.Step();
		const Result<void> finished = run.Finish();
		if (finished.IsError()) return finished.GetError();
		return run.GetSummary();
	}
} // namespace Basalt::Editor
