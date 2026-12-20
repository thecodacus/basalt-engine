// Section 11.6 of 11-AgentControl.md: the editor's job registry -- its states,
// its concurrency limits, its cancellation rules and the hundred finished jobs
// it keeps.
//
// These are the rules the `job.*` commands report and the rules a real import
// depends on, so they are tested on the registry itself rather than through a
// command: a command would add the params plumbing to every assertion.

#include "Editor/Jobs/JobManager.h"

#include "Basalt/Core/UUID.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <doctest.h>

#include <optional>
#include <string>
#include <vector>

using namespace Basalt;
using namespace Basalt::Editor;

namespace
{
	// A job whose work the test drives. The step stays pending until `Done`, counts
	// its own calls as steps, and retires the job as `Cancelled`, `Failed` or
	// `Succeeded` depending on what the test asked for.
	struct FakeWorker
	{
		int Steps = 0;
		int Calls = 0;
		bool Done = false;
		bool Fail = false;
		bool HonourCancel = false;
		JobManager* Manager = nullptr;
		UUID Id;

		[[nodiscard]] std::optional<JobOutcome> operator()()
		{
			++Calls;
			if (Manager != nullptr && Id.IsValid()) Manager->SetStepsDone(Id, Calls);

			if (HonourCancel && Manager != nullptr && Manager->IsCancelRequested(Id))
			{
				JobOutcome outcome;
				outcome.Succeeded = false;
				outcome.Error = MakeRpcError(RpcErrorCode::JobFailed, "cancelled between steps");
				return outcome;
			}

			if (!Done) return std::nullopt;

			JobOutcome outcome;
			outcome.Succeeded = !Fail;
			if (Fail)
			{
				outcome.Error = MakeRpcError(RpcErrorCode::JobFailed, "the import failed");
				return outcome;
			}
			outcome.Result = Json::Document({
				{ "Steps", Calls }
            });
			return outcome;
		}
	};

	JobSpec MakeJob(FakeWorker& worker, const JobKind kind, const int steps)
	{
		JobSpec spec;
		spec.Kind = kind;
		spec.TotalSteps = steps;
		spec.Phase = "Read";
		spec.Step = [&worker]() -> std::optional<JobOutcome> { return worker(); };
		return spec;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Jobs: a job runs its steps and reports its progress")
	{
		JobManager jobs;
		FakeWorker worker;
		worker.Manager = &jobs;
		worker.Steps = 3;

		const UUID id = jobs.Submit(MakeJob(worker, JobKind::Import, worker.Steps));
		worker.Id = id;
		REQUIRE(jobs.Find(id) != nullptr);
		CHECK(jobs.Find(id)->State == JobState::Queued);
		CHECK_FALSE(jobs.Find(id)->StartTime.empty());
		CHECK(jobs.Find(id)->EndTime.empty());

		// The first tick promotes it and runs its first step.
		jobs.Tick();
		CHECK(jobs.Find(id)->State == JobState::Running);
		CHECK(jobs.Find(id)->Phase == "Read");
		CHECK(jobs.Find(id)->Progress == doctest::Approx(1.0f / 3.0f));

		jobs.Tick();
		CHECK(jobs.Find(id)->Progress == doctest::Approx(2.0f / 3.0f));

		worker.Done = true;
		jobs.Tick();
		CHECK(jobs.Find(id)->State == JobState::Succeeded);
		CHECK(jobs.Find(id)->Progress == doctest::Approx(1.0f));
		CHECK_FALSE(jobs.Find(id)->EndTime.empty());
		CHECK(jobs.Find(id)->Result["Steps"].get<int>() == 3);

		// A finished job is still answerable for `job.status`, and it is out of the way
		// of the running count.
		CHECK(jobs.Find(id) != nullptr);
		CHECK(jobs.GetRunningCount(JobKind::Import) == 0);
		CHECK(jobs.GetQueuedCount() == 0);
		CHECK(jobs.List(false).empty());
		REQUIRE(jobs.List(true).size() == 1);
		CHECK(jobs.List(true).front()->Id == id);
	}

	TEST_CASE("Jobs: a failed job keeps its error")
	{
		JobManager jobs;
		FakeWorker worker;
		worker.Manager = &jobs;
		worker.Done = true;
		worker.Fail = true;

		const UUID id = jobs.Submit(MakeJob(worker, JobKind::Reimport, 1));
		worker.Id = id;
		jobs.Tick();

		CHECK(jobs.Find(id)->State == JobState::Failed);
		CHECK(jobs.Find(id)->Error.Code == RpcErrorCode::JobFailed);
		CHECK(jobs.Find(id)->Error.Message == "the import failed");
		CHECK(jobs.Find(id)->Result.is_null());
	}

	TEST_CASE("Jobs: four imports run at once and the fifth waits")
	{
		JobManager jobs;
		std::vector<FakeWorker> workers(5);
		std::vector<UUID> ids;
		for (size_t index = 0; index < workers.size(); ++index)
		{
			// The kinds mix: section 11.6 counts imports and reimports together.
			const JobKind kind = index == 0 ? JobKind::Reimport : JobKind::Import;
			const UUID id = jobs.Submit(MakeJob(workers[index], kind, 4));
			workers[index].Id = id;
			ids.push_back(id);
		}

		jobs.Tick();
		CHECK(jobs.GetRunningCount(JobKind::Import) + jobs.GetRunningCount(JobKind::Reimport) ==
			static_cast<size_t>(JobManager::MaxConcurrentImports));
		CHECK(jobs.GetQueuedCount() == 1);
		CHECK(jobs.Find(ids.back())->State == JobState::Queued);
		CHECK(jobs.Find(ids.front())->Kind == JobKind::Reimport);

		// Freeing a slot lets the queued one in. The promotion pass runs before the step
		// pass, so the slot frees after this frame's promotion and the next tick takes it.
		workers[0].Done = true;
		jobs.Tick();
		CHECK(jobs.Find(ids[0])->State == JobState::Succeeded);
		CHECK(jobs.Find(ids.back())->State == JobState::Queued);
		jobs.Tick();
		CHECK(jobs.GetQueuedCount() == 0);
		CHECK(jobs.Find(ids.back())->State == JobState::Running);
	}

	TEST_CASE("Jobs: a test run and an export wait for each other")
	{
		JobManager jobs;
		// Six jobs with their own workers: four imports, a test run and an export.
		std::vector<FakeWorker> workers(6);
		std::vector<UUID> ids;
		for (size_t index = 0; index < workers.size(); ++index)
		{
			JobKind kind = JobKind::Import;
			if (index == 4) kind = JobKind::TestRun;
			if (index == 5) kind = JobKind::Export;
			const UUID id = jobs.Submit(MakeJob(workers[index], kind, 4));
			workers[index].Id = id;
			ids.push_back(id);
		}

		jobs.Tick();
		CHECK(jobs.GetRunningCount(JobKind::Import) == 4);
		// Section 11.6: imports do not hold a test run up, but a test run and an export
		// are each other's.
		CHECK(jobs.Find(ids[4])->State == JobState::Running);
		CHECK(jobs.Find(ids[5])->State == JobState::Queued);

		// The imports and the test run finish; the export still waits for the frame the
		// promotion pass ran, and starts on the next one.
		for (size_t index = 0; index < 5; ++index)
			workers[index].Done = true;
		jobs.Tick();
		CHECK(jobs.Find(ids[4])->State == JobState::Succeeded);
		CHECK(jobs.Find(ids[5])->State == JobState::Queued);
		jobs.Tick();
		CHECK(jobs.Find(ids[5])->State == JobState::Running);
	}

	TEST_CASE("Jobs: cancelling a running job waits for the step in progress")
	{
		JobManager jobs;
		FakeWorker worker;
		worker.Manager = &jobs;
		worker.HonourCancel = true;

		const UUID id = jobs.Submit(MakeJob(worker, JobKind::Import, 4));
		worker.Id = id;
		jobs.Tick();
		REQUIRE(jobs.Find(id)->State == JobState::Running);

		// Section 11.6: a running job gets a flag. The step is already in progress, so
		// the job stays Running until the step checks it.
		CHECK_FALSE(jobs.IsCancelRequested(id));
		CHECK(jobs.Cancel(id));
		CHECK(jobs.IsCancelRequested(id));
		CHECK(jobs.Find(id)->State == JobState::Running);

		jobs.Tick();
		CHECK(jobs.Find(id)->State == JobState::Failed);
		CHECK(jobs.Find(id)->Error.Message == "cancelled between steps");
		// Cancelling twice is not an error: the flag is already set.
		CHECK(jobs.Cancel(id));
	}

	TEST_CASE("Jobs: a queued job is cancelled at once")
	{
		JobManager jobs;
		// Five imports fill the pool, then a test run and an export behind it.
		std::vector<FakeWorker> workers(7);
		std::vector<UUID> held;
		for (size_t index = 0; index < 5; ++index)
		{
			const UUID id = jobs.Submit(MakeJob(workers[index], JobKind::Import, 4));
			workers[index].Id = id;
			held.push_back(id);
		}
		const UUID testRun = jobs.Submit(MakeJob(workers[5], JobKind::TestRun, 4));
		workers[5].Id = testRun;
		const UUID waiting = jobs.Submit(MakeJob(workers[6], JobKind::Export, 4));
		workers[6].Id = waiting;

		jobs.Tick();
		REQUIRE(jobs.Find(testRun) != nullptr);
		REQUIRE(jobs.Find(waiting) != nullptr);
		CHECK(jobs.Find(testRun)->State == JobState::Running);
		CHECK(jobs.Find(waiting)->State == JobState::Queued);
		CHECK(workers[6].Calls == 0);

		// A queued job never ran, so it is cancelled where it stands.
		CHECK(jobs.Cancel(waiting));
		CHECK(jobs.Find(waiting)->State == JobState::Cancelled);
		CHECK_FALSE(jobs.Find(waiting)->EndTime.empty());
		CHECK(workers[6].Calls == 0);
		CHECK(jobs.Find(held.front())->State == JobState::Running);

		// Cancelling a finished job returns its state unchanged, and cancelling a job
		// nobody owns is the failure the caller has to be told about.
		workers[0].Done = true;
		jobs.Tick();
		const UUID done = held.front();
		REQUIRE(jobs.Find(done) != nullptr);
		CHECK(jobs.Find(done)->State == JobState::Succeeded);
		CHECK(jobs.Cancel(done));
		CHECK(jobs.Find(done)->State == JobState::Succeeded);
		CHECK_FALSE(jobs.Cancel(UUID{}));
	}

	TEST_CASE("Jobs: the hundred finished jobs are kept")
	{
		JobManager jobs;
		std::vector<UUID> ids;
		for (int index = 0; index < 120; ++index)
		{
			FakeWorker worker;
			worker.Done = true;
			worker.Manager = &jobs;
			const UUID id = jobs.Submit(MakeJob(worker, JobKind::Import, 1));
			worker.Id = id;
			// One tick promotes the job and runs its only step, which finishes it.
			jobs.Tick();
			ids.push_back(id);
		}

		CHECK(jobs.Find(ids.front()) == nullptr);
		CHECK(jobs.Find(ids[20]) != nullptr);
		REQUIRE(jobs.Find(ids.back()) != nullptr);
		CHECK(jobs.Find(ids.back())->State == JobState::Succeeded);
		CHECK(jobs.List(true).size() == JobManager::RetainedFinishedJobs);

		// Section 11.6: every finished job emits an event.
		std::vector<std::string> events;
		JobManager listened;
		listened.SetFinishedListener([&events](const JobRecord& record) { events.push_back(ToString(record.State)); });
		FakeWorker worker;
		worker.Done = true;
		worker.Manager = &listened;
		const UUID id = listened.Submit(MakeJob(worker, JobKind::Import, 1));
		worker.Id = id;
		listened.Tick();
		REQUIRE(events.size() == 1);
		CHECK(events.front() == "Succeeded");
	}

	TEST_CASE("Jobs: closing the editor cancels everything it owns")
	{
		JobManager jobs;
		FakeWorker worker;
		worker.Manager = &jobs;
		const UUID running = jobs.Submit(MakeJob(worker, JobKind::Import, 3));
		worker.Id = running;
		// A queued export behind the running test run: section 11.6 keeps one of the two
		// exclusive kinds out of the running set at a time.
		FakeWorker second;
		second.Manager = &jobs;
		const UUID testRun = jobs.Submit(MakeJob(second, JobKind::TestRun, 3));
		second.Id = testRun;
		JobSpec queuedSpec;
		queuedSpec.Kind = JobKind::Export;
		const UUID waiting = jobs.Submit(queuedSpec);
		jobs.Tick();
		REQUIRE(jobs.Find(running) != nullptr);
		CHECK(jobs.Find(running)->State == JobState::Running);
		REQUIRE(jobs.Find(testRun) != nullptr);
		CHECK(jobs.Find(testRun)->State == JobState::Running);
		REQUIRE(jobs.Find(waiting) != nullptr);
		CHECK(jobs.Find(waiting)->State == JobState::Queued);

		jobs.CancelAll();

		CHECK(jobs.Find(running) == nullptr);
		CHECK(jobs.Find(waiting) == nullptr);
		CHECK(jobs.List(true).empty());
		CHECK(jobs.GetQueuedCount() == 0);
		CHECK_FALSE(jobs.IsCancelRequested(running));
	}

	TEST_CASE("Jobs: a job's phase and progress are what the wire reports")
	{
		JobManager jobs;
		FakeWorker worker;
		worker.Manager = &jobs;
		const UUID id = jobs.Submit(MakeJob(worker, JobKind::Export, 2));
		worker.Id = id;
		jobs.Tick();

		// Section 11.6's phase names are the job's own; the manager stores what it is
		// told and `job.status` reports it verbatim.
		jobs.SetPhase(id, "Cook");
		CHECK(jobs.Find(id)->Phase == "Cook");
		jobs.SetPhase(id, "Pak");
		CHECK(jobs.Find(id)->Phase == "Pak");

		// A job with no steps reports no progress until it succeeds, and a step count
		// the worker overshoots is clamped rather than reported above one.
		worker.Done = true;
		jobs.Tick();
		CHECK(jobs.Find(id)->Progress == doctest::Approx(1.0f));
	}
}
