// The editor's jobs, docs/design/11-AgentControl.md section 11.6.
//
// A job is what a command that takes longer than one frame answers with: a UUID
// the agent polls with `job.status`, waits for with `job.wait` and can cancel
// with `job.cancel`. Imports, test runs and exports are jobs; so is anything
// later that would otherwise freeze the editor.
//
// Section 11.6's state machine, with the transitions the manager makes:
//
//            start            all steps done
//  Queued ------------> Running --------------> Succeeded
//    |                 |  |
//    | cancel          |  +-- error ---------> Failed
//    v                 v  |
//  Cancelled <---------+--+   cancel (checked between steps)
//
// The manager runs on the main thread, like the rest of the editor: `Tick`
// starts the queued jobs, runs the running ones' steps and retires the finished
// ones. A job's work may run on the thread pool -- the asset manager's import
// does -- and reports back through its step function, which `Tick` calls again
// on the next frame. Two calls are safe from a worker: `SetStepsDone` and
// `IsCancelRequested`, which touch atomics. `SetPhase` writes a string and is
// main-thread only.

#pragma once

#include "Basalt/Core/UUID.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/Rpc/RpcError.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// Section 11.4.21's `Kind`.
	enum class JobKind : uint8_t
	{
		Import = 0,
		Reimport,
		TestRun,
		Export,
	};

	// The wire spelling of a kind: "Import".
	const char* ToString(JobKind kind);

	// Section 11.6's states.
	enum class JobState : uint8_t
	{
		Queued = 0,
		Running,
		Succeeded,
		Failed,
		Cancelled,
	};

	// The wire spelling of a state: "Queued".
	const char* ToString(JobState state);

	// What a job's step answers. `Result` is only read when `Succeeded`, `Error`
	// only when it is not.
	struct JobOutcome
	{
		bool Succeeded = false;
		// Section 11.6: a step that found the cancel flag set between its own steps ends
		// the job `Cancelled`, which is neither a success nor a failure. A step that was
		// merely stopped by something else answers `Failed` with its error.
		bool Cancelled = false;
		Json::Document Result = Json::Document(nullptr);
		RpcErrorObject Error = MakeRpcError(RpcErrorCode::JobFailed, "the job failed");
	};

	// One job's per-frame step, called by `Tick` while the job is Running.
	// Returns nothing while the work is still under way, an outcome when it is
	// over. The step checks `IsCancelRequested` between its own steps and answers
	// a `Cancelled` outcome then, which is section 11.6's "a step already in
	// progress completes first".
	using JobStep = std::function<std::optional<JobOutcome>()>;

	// What `Submit` is told about a job.
	struct JobSpec
	{
		JobKind Kind = JobKind::Import;
		// Section 11.6: `Progress` is completedSteps / totalSteps. Zero steps mean
		// the step function decides when the job ends and `Progress` stays 0 until
		// it succeeds.
		int TotalSteps = 0;
		// Section 11.6's `Phase`, which starts empty and is written by the step.
		std::string Phase;
		JobStep Step;
	};

	// One job, as the registry and the wire see it. Owned by the manager.
	struct JobRecord
	{
		UUID Id = UUID::Invalid();
		JobKind Kind = JobKind::Import;
		JobState State = JobState::Queued;
		int TotalSteps = 0;
		// The wire's `Progress`: 0..1, and 1 once the job succeeded.
		float Progress = 0.0f;
		std::string Phase;
		Json::Document Result = Json::Document(nullptr);
		// Set when the job failed, and by `job.wait` when it timed out.
		RpcErrorObject Error;
		std::string StartTime;
		std::string EndTime;

		[[nodiscard]] bool IsFinished() const { return State != JobState::Queued && State != JobState::Running; }
	};

	class JobManager
	{
	public:
		// Section 11.6: at most four imports or reimports at once, and a test run
		// or an export alone.
		static constexpr int MaxConcurrentImports = 4;
		// Section 11.6: the finished jobs `job.list` can still answer for.
		static constexpr size_t RetainedFinishedJobs = 100;

		JobManager() = default;
		JobManager(const JobManager&) = delete;
		JobManager& operator=(const JobManager&) = delete;

		// Registers a job and answers with its id. The job starts when a slot for
		// its kind frees up, which `Tick` is what does.
		[[nodiscard]] UUID Submit(const JobSpec& spec);

		// Section 11.6's cancellation. Cancelling a queued job cancels it at once;
		// a running one gets its flag set and the step notices between its steps;
		// a finished one answers with its state unchanged. Returns false when no
		// job carries that id.
		bool Cancel(UUID id);

		// Section 11.6's slots: promotes queued jobs into Running while their kind
		// has room, runs every running job's step and retires the finished ones.
		// The editor layer calls it once per frame.
		void Tick();

		// Drops every job and cancels what is still running. Called when a project
		// closes: an import that outlives its asset manager would write into a
		// registry that is gone.
		void CancelAll();

		[[nodiscard]] const JobRecord* Find(UUID id) const;
		// The live jobs in submission order, then the retained finished ones newest
		// last. `includeFinished` false leaves out the finished ones, which is
		// `job.list { IncludeFinished: false }`.
		[[nodiscard]] std::vector<const JobRecord*> List(bool includeFinished) const;

		// Thread-safe. Sets how many of the job's steps are done, which `Tick`
		// turns into `Progress`.
		void SetStepsDone(UUID id, int done);
		// Main thread only: the step's current phase, one of section 11.6's per kind.
		void SetPhase(UUID id, std::string_view phase);
		[[nodiscard]] bool IsCancelRequested(UUID id) const;
		[[nodiscard]] size_t GetRunningCount(JobKind kind) const;
		[[nodiscard]] size_t GetQueuedCount() const;

		// Section 11.6: every finished job emits an event. `events.poll` of
		// section 11.4.17 is what reads it once there is an event bus; until then
		// this is the hook.
		void SetFinishedListener(std::function<void(const JobRecord&)> listener) { m_OnFinished = std::move(listener); }

	private:
		// A job the manager owns. The counters are atomic because a worker reports
		// into them while `Tick` reads them.
		struct Entry
		{
			// Not `Record`: -Wchanges-meaning reads a member named after a type in
			// its own namespace as a redeclaration.
			JobRecord Job;
			JobStep Step;
			std::atomic<int> StepsDone{ 0 };
			std::atomic<bool> CancelRequested{ false };
			uint64_t Sequence = 0;
		};

		// Moves a job into a finished state, stamps `EndTime`, retires it and
		// notifies the listener. Does nothing when no job carries that id.
		void Finish(UUID id, JobState state, Json::Document result, RpcErrorObject error);
		// Section 11.6's slot rule for one kind.
		[[nodiscard]] bool HasRoomFor(const Entry& entry) const;
		[[nodiscard]] size_t CountRunning(const JobKind kind) const;

		std::map<UUID, std::unique_ptr<Entry>> m_Jobs;
		// The finished jobs kept for `job.list`, oldest first.
		std::vector<std::unique_ptr<Entry>> m_Done;
		uint64_t m_NextSequence = 1;
		std::function<void(const JobRecord&)> m_OnFinished;
	};
} // namespace Basalt::Editor
