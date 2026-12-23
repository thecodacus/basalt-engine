// CompositeCommand tests, docs/design/13-Testing.md section 13.3: the rollback
// of 10-Editor.md section 10.4.2 and the one-undo-entry rule that the batch RPC
// of 11-AgentControl.md section 11.7 relies on.

#include "Editor/Commands/CompositeCommand.h"

#include "Basalt/Core/Base.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Common/TestEnvironment.h"
#include "Editor/Commands/ComponentCommands.h"
#include "Editor/Commands/UndoStack.h"
#include "Editor/EditorContext.h"

#include <doctest.h>

#include <memory>
#include <string>
#include <vector>

using Basalt::CreateRef;
using Basalt::CreateScope;
using Basalt::Entity;
using Basalt::ErrorCode;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::Editor::CommandSource;
using Basalt::Editor::CompositeCommand;
using Basalt::Editor::EditorCommand;
using Basalt::Editor::EditorContext;
using Basalt::Editor::UndoStack;

namespace
{
	// A command that appends its name to a log when it runs and removes it when it
	// is undone, so the order of both directions is observable.
	class TrackedCommand : public EditorCommand
	{
	public:
		TrackedCommand(std::string name, std::vector<std::string>& log, std::vector<std::string>& trace)
			: m_Name(std::move(name)),
			  m_Log(log),
			  m_Trace(trace)
		{
		}

		Result<void> Execute(EditorContext& context) override
		{
			(void)context;
			m_Trace.push_back("Execute " + m_Name);
			if (m_Name == "Failing")
			{
				return Basalt::MakeError(ErrorCode::ValidationFailed, "the value is out of range");
			}
			m_Log.push_back(m_Name);
			return {};
		}

		Result<void> Undo(EditorContext& context) override
		{
			(void)context;
			m_Trace.push_back("Undo " + m_Name);
			for (auto it = m_Log.rbegin(); it != m_Log.rend(); ++it)
			{
				if (*it == m_Name)
				{
					m_Log.erase(std::next(it).base());
					break;
				}
			}
			return {};
		}

		std::string GetDescription() const override { return m_Name; }

	private:
		std::string m_Name;
		std::vector<std::string>& m_Log;
		std::vector<std::string>& m_Trace;
	};

	// The registry is initialized once per process (ComponentRegistry.h).
	void InitializeRegistry()
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;
	}

	// The patch a gizmo drag writes: one key, "Translation", with three numbers.
	Basalt::Json::Document TranslationPatch(float x, float y, float z)
	{
		Basalt::Json::Document document = Basalt::Json::Document::object();
		Basalt::Json::Document translation = Basalt::Json::Document::array();
		translation.push_back(x);
		translation.push_back(y);
		translation.push_back(z);
		document["Translation"] = std::move(translation);
		return document;
	}

	struct CompositeFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };
		Ref<Scene> EditScene = CreateRef<Scene>("CompositeScene");
		std::vector<std::string> Log;
		std::vector<std::string> Trace;

		CompositeFixture() { Context.SetEditScene(EditScene); }
	};
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: a composite command is one undo entry")
	{
		CompositeFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		auto composite = CreateScope<CompositeCommand>("Create 'Player'");
		composite->Add(CreateScope<TrackedCommand>("First", fixture.Log, fixture.Trace));
		composite->Add(CreateScope<TrackedCommand>("Second", fixture.Log, fixture.Trace));
		EditorCommand* inner = composite.get();
		const Result<uint64_t> pushed = undo.Execute(std::move(composite), CommandSource::Rpc, fixture.Context);
		REQUIRE(pushed.IsOk());
		CHECK(pushed.GetValue() == 1);
		CHECK(undo.GetEntries().size() == 1);
		CHECK(undo.GetEntries()[0].Source == CommandSource::Rpc);
		CHECK(fixture.Log.size() == 2);
		CHECK(fixture.Trace.size() == 2);

		// One undo entry runs both commands back, in reverse order.
		REQUIRE(undo.Undo(fixture.Context).IsOk());
		CHECK(fixture.Log.empty());
		REQUIRE_MESSAGE(fixture.Trace.size() == 4, "the composite ran " << fixture.Trace.size() << " times");
		CHECK(fixture.Trace[2] == "Undo Second");
		CHECK(fixture.Trace[3] == "Undo First");
		CHECK(inner != nullptr);
	}

	TEST_CASE("Editor: a failing command inside a composite rolls the others back")
	{
		CompositeFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		auto composite = CreateScope<CompositeCommand>("Edit two components");
		composite->Add(CreateScope<TrackedCommand>("First", fixture.Log, fixture.Trace));
		composite->Add(CreateScope<TrackedCommand>("Failing", fixture.Log, fixture.Trace));
		composite->Add(CreateScope<TrackedCommand>("Third", fixture.Log, fixture.Trace));

		const Result<uint64_t> result = undo.Execute(std::move(composite), CommandSource::Rpc, fixture.Context);
		CHECK(result.IsError());
		CHECK(result.GetError().Code == ErrorCode::ValidationFailed);
		// The index of the command that failed is in the message: Error carries a
		// code and a message and nothing else (03 section 3.1.3).
		CHECK(result.GetError().Message.find("FailedIndex = 1") != std::string::npos);
		CHECK(result.GetError().Message.find("Failing") != std::string::npos);

		// The command that ran is undone, and nothing was pushed.
		CHECK(fixture.Log.empty());
		CHECK(undo.GetEntries().empty());
		CHECK(undo.GetCursor() == 0);
		CHECK(fixture.Trace.size() == 3);
		CHECK(fixture.Trace[2] == "Undo First");
	}

	TEST_CASE("Editor: an empty composite changes nothing")
	{
		CompositeFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		auto composite = CreateScope<CompositeCommand>("Nothing");
		const Result<uint64_t> result = undo.Execute(std::move(composite), CommandSource::Internal, fixture.Context);
		REQUIRE(result.IsOk());
		CHECK(result.GetValue() == 1);
		CHECK(undo.GetEntries().size() == 1);
		CHECK(undo.Undo(fixture.Context).IsOk());
	}

	TEST_CASE("Editor: a drag over a selection is one undo entry")
	{
		CompositeFixture fixture;
		InitializeRegistry();
		Entity first = fixture.EditScene->CreateEntity("First");
		Entity second = fixture.EditScene->CreateEntity("Second");
		UndoStack& undo = fixture.Context.GetUndoStack();

		// One frame of the viewport's multi-selection drag: the whole selection as a
		// single composite of continuous field sets, one per entity.
		auto frame = CreateScope<CompositeCommand>("Drag selection");
		frame->Add(CreateScope<Basalt::Editor::SetComponentFieldsCommand>(
			first.GetUUID(), "Transform", TranslationPatch(1.0f, 0.0f, 0.0f), /*continuous=*/true));
		frame->Add(CreateScope<Basalt::Editor::SetComponentFieldsCommand>(
			second.GetUUID(), "Transform", TranslationPatch(2.0f, 0.0f, 0.0f), /*continuous=*/true));
		const Result<uint64_t> started = undo.Execute(std::move(frame), CommandSource::UI, fixture.Context);
		REQUIRE(started.IsOk());

		// The next frames fold into that entry rather than adding one each, however
		// long the drag is: section 10.4.2's rule, applied to a composite.
		for (int frameIndex = 0; frameIndex < 4; ++frameIndex)
		{
			const float x = static_cast<float>(frameIndex) + 2.0f;
			auto next = CreateScope<CompositeCommand>("Drag selection");
			next->Add(CreateScope<Basalt::Editor::SetComponentFieldsCommand>(
				first.GetUUID(), "Transform", TranslationPatch(x, 0.0f, 0.0f), /*continuous=*/true));
			next->Add(CreateScope<Basalt::Editor::SetComponentFieldsCommand>(
				second.GetUUID(), "Transform", TranslationPatch(x + 1.0f, 0.0f, 0.0f), /*continuous=*/true));
			const Result<uint64_t> pushed = undo.Execute(std::move(next), CommandSource::UI, fixture.Context);
			REQUIRE(pushed.IsOk());
			CHECK(undo.GetEntries().size() == 1);
		}

		CHECK(first.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(5.0f));
		CHECK(second.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(6.0f));

		// And one Ctrl+Z takes the whole drag back, both entities to where they were.
		REQUIRE(undo.Undo(fixture.Context).IsOk());
		CHECK_FALSE_MESSAGE(undo.CanUndo(), "one Ctrl+Z was not enough to take the drag back");
		CHECK(first.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(0.0f));
		CHECK(second.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(0.0f));
	}

	TEST_CASE("Editor: a composite of commands that do not merge stays its own entry")
	{
		CompositeFixture fixture;
		InitializeRegistry();
		Entity target = fixture.EditScene->CreateEntity("Target");
		UndoStack& undo = fixture.Context.GetUndoStack();

		// A composite whose command is not continuous -- an RPC patch, not a drag --
		// must not fold into the one before it however soon the next one arrives.
		for (int push = 0; push < 2; ++push)
		{
			auto composite = CreateScope<CompositeCommand>("Set Transform");
			composite->Add(CreateScope<Basalt::Editor::SetComponentFieldsCommand>(
				target.GetUUID(), "Transform", TranslationPatch(static_cast<float>(push), 0.0f, 0.0f), /*continuous=*/false));
			const Result<uint64_t> pushed = undo.Execute(std::move(composite), CommandSource::Rpc, fixture.Context);
			REQUIRE(pushed.IsOk());
			CHECK(undo.GetEntries().size() == static_cast<size_t>(push) + 1);
		}

		// Two undos, not one: the entry that merged would have undone both at once.
		REQUIRE(undo.Undo(fixture.Context).IsOk());
		REQUIRE(undo.Undo(fixture.Context).IsOk());
		CHECK_FALSE_MESSAGE(undo.CanUndo(), "the second undo had nothing left to take back");
		CHECK(target.GetComponent<Basalt::TransformComponent>().Translation.x == doctest::Approx(0.0f));
	}
}
