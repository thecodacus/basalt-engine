// UndoStack tests, docs/design/13-Testing.md section 13.3: the semantics of
// 10-Editor.md section 10.4.1 -- the cursor, the trim, the merge window, the
// save point and the error paths. The concrete commands of section 10.4.2 are
// tested in EditorCommandTests.cpp; these tests drive the stack with commands
// of their own, so that the stack's own bookkeeping is what is under test.

#include "Editor/Commands/UndoStack.h"

#include "Basalt/Core/Base.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/EditorContext.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <memory>
#include <string>
#include <vector>

using Basalt::CreateRef;
using Basalt::CreateScope;
using Basalt::ErrorCode;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::Editor::CommandSource;
using Basalt::Editor::EditorContext;
using Basalt::Editor::UndoStack;

namespace
{
	// Records what the stack ran, so a test can assert that a command that failed
	// left the stack alone. Setting `Failure` makes every Execute and Undo fail.
	struct CallLog
	{
		std::vector<std::string> Calls;
		std::string Failure;
	};

	float ReadScale(Scene& scene)
	{
		const Basalt::Entity entity = scene.FindEntityByName("Target");
		return entity.GetComponent<Basalt::TransformComponent>().Scale.x;
	}

	void WriteScale(Scene& scene, float scale)
	{
		Basalt::Entity entity = scene.FindEntityByName("Target");
		Basalt::TransformComponent& transform = entity.GetComponent<Basalt::TransformComponent>();
		transform.Scale = glm::vec3(scale, scale, scale);
	}

	// Writes one value of one entity's scale: the shape of the commands of
	// section 10.4.2, and small enough to assert on without a serializer.
	class SetScaleCommand : public Basalt::Editor::EditorCommand
	{
	public:
		SetScaleCommand(float scale, CallLog& log, std::string description = "Set Scale")
			: m_Scale(scale),
			  m_Log(log),
			  m_Description(std::move(description))
		{
		}

		Result<void> Execute(EditorContext& context) override { return Run(context, true); }

		Result<void> Undo(EditorContext& context) override { return Run(context, false); }

		std::string GetDescription() const override { return m_Description; }

	private:
		// The value the last Execute wrote, so Undo restores exactly it.
		Result<void> Run(EditorContext& context, bool execute)
		{
			Scene* scene = context.GetEditScene();
			if (scene == nullptr)
			{
				return Basalt::MakeError(ErrorCode::InvalidState, "no scene is open");
			}
			if (!m_Log.Failure.empty())
			{
				return Basalt::MakeError(ErrorCode::ValidationFailed, "{}", m_Log.Failure);
			}
			if (execute)
			{
				m_Log.Calls.push_back("Execute");
				m_OldScale = ReadScale(*scene);
				WriteScale(*scene, m_Scale);
			}
			else
			{
				m_Log.Calls.push_back("Undo");
				WriteScale(*scene, m_OldScale);
			}
			return {};
		}

		float m_Scale = 1.0f;
		float m_OldScale = 1.0f;
		CallLog& m_Log;
		std::string m_Description;
	};

	// Absorbs the next command of its kind, the way SetComponentFieldsCommand does
	// for a continuous drag (10-Editor.md section 10.4.2).
	class MergingCommand : public SetScaleCommand
	{
	public:
		using SetScaleCommand::SetScaleCommand;

		bool MergeWith(const Basalt::Editor::EditorCommand& next) override { return dynamic_cast<const MergingCommand*>(&next) != nullptr; }
	};

	// The context the stack runs against: a scene with one entity, and no project
	// (section 10.1.2 keeps the edit scene for as long as a project is open, and
	// these tests need the scene alone).
	struct CommandFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };
		CallLog Log;

		CommandFixture()
		{
			Ref<Scene> scene = CreateRef<Scene>("UndoScene");
			scene->CreateEntity("Target");
			Context.SetEditScene(scene);
		}

		Scene& GetScene() { return *Context.GetEditScene(); }
	};

	// The index a push returned, failing the test when the command did not run.
	uint64_t Pushed(UndoStack& undo, Result<uint64_t> result)
	{
		CHECK_MESSAGE(result.IsOk(), "the command did not run: " << (result.IsError() ? result.GetError().Message : "unknown"));
		return result.IsOk() ? result.GetValue() : 0;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: command executes then undoes then redoes")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		const uint64_t index =
			Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(2.0f, fixture.Log), CommandSource::UI, fixture.Context));
		CHECK(index == 1);
		CHECK(undo.GetCursor() == 1);
		CHECK(undo.GetCurrentIndex() == 1);
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(2.0f));

		const Result<uint64_t> undone = undo.Undo(fixture.Context);
		REQUIRE(undone.IsOk());
		CHECK(undone.GetValue() == index);
		CHECK(undo.GetCursor() == 0);
		CHECK_FALSE(undo.CanUndo());
		CHECK(undo.CanRedo());
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(1.0f));

		const Result<uint64_t> redone = undo.Redo(fixture.Context);
		REQUIRE(redone.IsOk());
		CHECK(redone.GetValue() == index);
		CHECK(undo.GetCursor() == 1);
		CHECK_FALSE(undo.CanRedo());
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(2.0f));
		CHECK(fixture.Log.Calls.size() == 3);
	}

	TEST_CASE("Editor: a command that fails is not pushed")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		fixture.Log.Failure = "the value is out of range";
		const Result<uint64_t> failed = undo.Execute(CreateScope<SetScaleCommand>(5.0f, fixture.Log), CommandSource::Rpc, fixture.Context);
		CHECK(failed.IsError());
		CHECK(failed.GetError().Code == ErrorCode::ValidationFailed);
		CHECK(failed.GetError().Message == "the value is out of range");
		CHECK(undo.GetCursor() == 0);
		CHECK(undo.GetEntries().empty());
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(1.0f));

		// The index of the failed command was not spent.
		fixture.Log.Failure.clear();
		CHECK(Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(3.0f, fixture.Log), CommandSource::Rpc, fixture.Context)) == 1);

		// An empty stack has nothing to undo or redo.
		UndoStack empty;
		CHECK(empty.Undo(fixture.Context).GetError().Code == ErrorCode::InvalidState);
		CHECK(empty.Redo(fixture.Context).GetError().Code == ErrorCode::InvalidState);
		CHECK(empty.GetCurrentIndex() == empty.GetBaseIndex());
		CHECK(empty.GetBaseIndex() == 0);
	}

	TEST_CASE("Editor: a new command drops the redoable entries")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		CHECK(Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(2.0f, fixture.Log), CommandSource::UI, fixture.Context)) == 1);
		CHECK(Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(3.0f, fixture.Log), CommandSource::UI, fixture.Context)) == 2);
		const Result<uint64_t> undone = undo.Undo(fixture.Context);
		REQUIRE(undone.IsOk());
		CHECK(undone.GetValue() == 2);
		CHECK(undo.CanRedo());

		// Indexes are never reused, so the entry that replaced the redoable one gets
		// an index of its own.
		CHECK(Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(4.0f, fixture.Log), CommandSource::UI, fixture.Context)) == 3);
		CHECK(undo.GetEntries().size() == 2);
		CHECK_FALSE(undo.CanRedo());
		CHECK(undo.GetCurrentIndex() == 3);
	}

	TEST_CASE("Editor: undo to an index")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		std::vector<uint64_t> indexes;
		for (float scale = 2.0f; scale <= 4.0f; scale += 1.0f)
		{
			indexes.push_back(
				Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(scale, fixture.Log), CommandSource::UI, fixture.Context)));
		}
		// 2, 3 and 4: three entries, three indexes.
		CHECK(indexes.size() == 3);
		CHECK(undo.GetCurrentIndex() == 3);

		// Undoing to index 2 undoes the third command only: the two applied entries
		// stay applied, so the scene holds the value the second one wrote.
		const Result<void> toSecond = undo.UndoTo(indexes[1], fixture.Context);
		REQUIRE(toSecond.IsOk());
		CHECK(undo.GetCurrentIndex() == indexes[1]);
		CHECK(undo.GetCursor() == 2);
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(3.0f));

		// Undoing to the current index does nothing.
		REQUIRE(undo.UndoTo(undo.GetCurrentIndex(), fixture.Context).IsOk());
		CHECK(undo.GetCursor() == 2);

		// Above the current index the entry was never applied.
		CHECK(undo.UndoTo(99, fixture.Context).GetError().Code == ErrorCode::NotFound);
	}

	TEST_CASE("Editor: the stack trims its oldest entries")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		undo.MarkSaved();
		CHECK_FALSE(undo.IsDirty());

		for (uint64_t entry = 0; entry < UndoStack::MaxEntries + 20; ++entry)
		{
			Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(1.0f, fixture.Log), CommandSource::Internal, fixture.Context));
		}

		CHECK(undo.GetEntries().size() == UndoStack::MaxEntries);
		// The base index is the one before the oldest retained entry, which is the
		// 21st: the 20 entries the stack dropped were indexes 1 to 20.
		CHECK(undo.GetBaseIndex() == 20);
		CHECK(undo.GetEntries().front().Index == 21);
		CHECK(undo.GetCurrentIndex() == UndoStack::MaxEntries + 20);
		// The save point was trimmed away, so the scene counts as dirty even though
		// nothing changed since it was saved.
		CHECK(undo.IsDirty());

		// Undoing to the base index empties the stack without going past it, and
		// the index before it was trimmed away for good.
		REQUIRE(undo.UndoTo(undo.GetBaseIndex(), fixture.Context).IsOk());
		CHECK(undo.GetCursor() == 0);
		CHECK(undo.GetCurrentIndex() == undo.GetBaseIndex());
		CHECK(undo.UndoTo(undo.GetBaseIndex() - 1, fixture.Context).GetError().Code == ErrorCode::NotFound);
	}

	TEST_CASE("Editor: a continuous command merges into the entry before it")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		const uint64_t first =
			Pushed(undo, undo.Execute(CreateScope<MergingCommand>(2.0f, fixture.Log), CommandSource::UI, fixture.Context));
		CHECK(first == 1);
		for (float scale = 3.0f; scale <= 60.0f; scale += 1.0f)
		{
			// The index does not move: the drag is one undo step.
			CHECK(Pushed(undo, undo.Execute(CreateScope<MergingCommand>(scale, fixture.Log), CommandSource::UI, fixture.Context)) == first);
		}
		CHECK(undo.GetEntries().size() == 1);
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(60.0f));

		// Undoing the merged entry restores the value from before the drag, and the
		// entry stays redoable.
		REQUIRE(undo.Undo(fixture.Context).IsOk());
		CHECK(ReadScale(fixture.GetScene()) == doctest::Approx(1.0f));
		CHECK(undo.CanRedo());
		CHECK(undo.GetEntries().size() == 1);
	}

	TEST_CASE("Editor: a command that does not merge pushes its own entry")
	{
		CommandFixture fixture;
		UndoStack& undo = fixture.Context.GetUndoStack();

		CHECK(Pushed(undo, undo.Execute(CreateScope<MergingCommand>(2.0f, fixture.Log), CommandSource::UI, fixture.Context)) == 1);
		// A different command type never merges, whatever the timing.
		CHECK(Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(3.0f, fixture.Log), CommandSource::UI, fixture.Context)) == 2);
		CHECK(undo.GetEntries().size() == 2);
		CHECK(undo.GetEntries()[1].Source == CommandSource::UI);

		// Clear is what opening a scene or a project does (section 10.4.1 rule 6):
		// the entries are gone, nothing is dirty and the indexes keep increasing, so
		// an agent's old indexes name nothing new.
		undo.Clear();
		CHECK(undo.GetEntries().empty());
		CHECK(undo.GetCursor() == 0);
		CHECK_FALSE(undo.IsDirty());
		CHECK(undo.GetBaseIndex() == 2);
		CHECK(Pushed(undo, undo.Execute(CreateScope<SetScaleCommand>(4.0f, fixture.Log), CommandSource::UI, fixture.Context)) == 3);
	}
}
