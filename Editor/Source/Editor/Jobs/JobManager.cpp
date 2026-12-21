#include "JobManager.h"

#include "Editor/Rpc/RpcProtocol.h"

#include <algorithm>
#include <chrono>

namespace Basalt::Editor
{
	const char* ToString(const JobKind kind)
	{
		switch (kind)
		{
			case JobKind::Import:
				return "Import";
			case JobKind::Reimport:
				return "Reimport";
			case JobKind::TestRun:
				return "TestRun";
			case JobKind::Export:
				return "Export";
		}
		return "Import";
	}

	const char* ToString(const JobState state)
	{
		switch (state)
		{
			case JobState::Queued:
				return "Queued";
			case JobState::Running:
				return "Running";
			case JobState::Succeeded:
				return "Succeeded";
			case JobState::Failed:
				return "Failed";
			case JobState::Cancelled:
				return "Cancelled";
		}
		return "Queued";
	}

	UUID JobManager::Submit(const JobSpec& spec)
	{
		auto entry = std::make_unique<Entry>();
		entry->Job.Id = UUID{};
		entry->Job.Kind = spec.Kind;
		entry->Job.State = JobState::Queued;
		entry->Job.TotalSteps = std::max(0, spec.TotalSteps);
		entry->Job.Phase = spec.Phase;
		entry->Job.StartTime = FormatUtcTime(std::chrono::system_clock::now(), true);
		entry->Step = spec.Step;
		entry->Sequence = m_NextSequence++;

		const UUID id = entry->Job.Id;
		m_Jobs.emplace(id, std::move(entry));
		return id;
	}

	bool JobManager::Cancel(const UUID id)
	{
		const auto it = m_Jobs.find(id);
		if (it == m_Jobs.end())
		{
			// Section 11.6: cancelling a finished job returns its state unchanged,
			// which is a success -- a finished job is still in the retained list.
			for (const auto& done : m_Done)
			{
				if (done->Job.Id == id) return true;
			}
			return false;
		}
		Entry& entry = *it->second;

		if (entry.Job.State == JobState::Queued)
		{
			// Section 11.6: a queued job never ran, so it is cancelled at once and
			// its step never sees the flag.
			Finish(id, JobState::Cancelled, Json::Document(nullptr),
				MakeRpcError(RpcErrorCode::JobFailed, "the job was cancelled before it started"));
			return true;
		}

		if (entry.Job.State == JobState::Running)
		{
			entry.CancelRequested.store(true, std::memory_order_release);
			return true;
		}

		// A finished job answers with its state unchanged.
		return true;
	}

	void JobManager::Tick()
	{
		// Every live job in submission order. The registry is keyed by UUID, which is
		// random: promoting in map order would let whichever exclusive job happened
		// to draw the smaller id jump the queue.
		std::vector<Entry*> ordered;
		ordered.reserve(m_Jobs.size());
		for (const auto& [id, entry] : m_Jobs)
			ordered.push_back(entry.get());
		std::sort(ordered.begin(), ordered.end(), [](const Entry* left, const Entry* right) { return left->Sequence < right->Sequence; });

		// Section 11.6's slots. A job whose kind has no room stays Queued.
		for (Entry* entry : ordered)
		{
			if (entry->Job.State == JobState::Queued && HasRoomFor(*entry)) entry->Job.State = JobState::Running;
		}

		for (Entry* entry : ordered)
		{
			// Only what the promotion pass started: a job that never got a slot, and
			// one cancelled between the two passes, has no business running work.
			if (entry->Job.State != JobState::Running || entry->Step == nullptr) continue;
			// The entry is taken by pointer for the whole call: the step's outcome
			// retires the job out of `m_Jobs` and the Entry lives on in the retained
			// list, so the pointer stays valid.
			// Not const: the outcome's document and error are moved into the record,
			// and a const optional would copy them instead.
			if (std::optional<JobOutcome> outcome = entry->Step())
			{
				const JobState state =
					outcome->Cancelled ? JobState::Cancelled : (outcome->Succeeded ? JobState::Succeeded : JobState::Failed);
				Finish(entry->Job.Id, state, std::move(outcome->Result), std::move(outcome->Error));
				continue;
			}

			// Section 11.6's Progress: the steps a worker has reported, over the total.
			if (entry->Job.TotalSteps > 0)
			{
				const int done = entry->StepsDone.load(std::memory_order_acquire);
				entry->Job.Progress = std::clamp(static_cast<float>(done) / static_cast<float>(entry->Job.TotalSteps), 0.0f, 1.0f);
			}
		}
	}

	void JobManager::CancelAll()
	{
		// The ids are collected first: `Finish` retires a job out of `m_Jobs`, and
		// erasing the entry a range-for is standing on is undefined.
		std::vector<UUID> ids;
		ids.reserve(m_Jobs.size());
		for (const auto& [id, entry] : m_Jobs)
		{
			if (entry->Job.State == JobState::Running) entry->CancelRequested.store(true, std::memory_order_release);
			ids.push_back(id);
		}
		for (const UUID id : ids)
		{
			Finish(id, JobState::Cancelled, Json::Document(nullptr),
				MakeRpcError(RpcErrorCode::JobFailed, "the editor closed while the job was running"));
		}
		m_Jobs.clear();
		// The retained jobs go with them: they describe work this editor is no longer
		// doing, and a reopened project would otherwise answer `job.status` for an
		// import of the project that closed.
		m_Done.clear();
	}

	bool JobManager::HasRoomFor(const Entry& entry) const
	{
		const bool candidateExclusive = entry.Job.Kind == JobKind::TestRun || entry.Job.Kind == JobKind::Export;
		if (candidateExclusive)
		{
			// Section 11.6: a test run or an export waits until no other test run or
			// export is running. Imports do not hold it up.
			return CountRunning(JobKind::TestRun) == 0 && CountRunning(JobKind::Export) == 0;
		}
		return CountRunning(JobKind::Import) + CountRunning(JobKind::Reimport) < static_cast<size_t>(MaxConcurrentImports);
	}

	size_t JobManager::CountRunning(const JobKind kind) const
	{
		size_t count = 0;
		for (const auto& [id, entry] : m_Jobs)
		{
			if (entry->Job.State == JobState::Running && entry->Job.Kind == kind) ++count;
		}
		return count;
	}

	size_t JobManager::GetRunningCount(const JobKind kind) const
	{
		return CountRunning(kind);
	}

	size_t JobManager::GetQueuedCount() const
	{
		size_t count = 0;
		for (const auto& [id, entry] : m_Jobs)
		{
			if (entry->Job.State == JobState::Queued) ++count;
		}
		return count;
	}

	const JobRecord* JobManager::Find(const UUID id) const
	{
		const auto it = m_Jobs.find(id);
		if (it != m_Jobs.end()) return &it->second->Job;
		for (const auto& entry : m_Done)
		{
			if (entry->Job.Id == id) return &entry->Job;
		}
		return nullptr;
	}

	std::vector<const JobRecord*> JobManager::List(const bool includeFinished) const
	{
		// `m_Jobs` holds the live jobs only -- a finished one is retired as soon as
		// its step answers -- so this is the running and queued ones in submission
		// order, not in UUID order.
		std::vector<std::pair<uint64_t, const JobRecord*>> live;
		live.reserve(m_Jobs.size());
		for (const auto& [id, entry] : m_Jobs)
			live.emplace_back(entry->Sequence, &entry->Job);
		std::sort(live.begin(), live.end(), [](const auto& left, const auto& right) { return left.first < right.first; });

		std::vector<const JobRecord*> jobs;
		jobs.reserve(live.size() + m_Done.size());
		for (const auto& [sequence, record] : live)
			jobs.push_back(record);
		if (includeFinished)
		{
			for (const auto& entry : m_Done)
				jobs.push_back(&entry->Job);
		}
		return jobs;
	}

	void JobManager::SetStepsDone(const UUID id, const int done)
	{
		const auto it = m_Jobs.find(id);
		if (it == m_Jobs.end()) return;
		it->second->StepsDone.store(done, std::memory_order_release);
	}

	void JobManager::SetPhase(const UUID id, std::string_view phase)
	{
		const auto it = m_Jobs.find(id);
		if (it == m_Jobs.end()) return;
		it->second->Job.Phase = phase;
	}

	bool JobManager::IsCancelRequested(const UUID id) const
	{
		const auto it = m_Jobs.find(id);
		return it != m_Jobs.end() && it->second->CancelRequested.load(std::memory_order_acquire);
	}

	void JobManager::Finish(const UUID id, const JobState state, Json::Document result, RpcErrorObject error)
	{
		const auto it = m_Jobs.find(id);
		if (it == m_Jobs.end()) return;

		std::unique_ptr<Entry> entry = std::move(it->second);
		m_Jobs.erase(it);

		entry->Job.State = state;
		entry->Job.Result = std::move(result);
		entry->Job.Error = std::move(error);
		if (state == JobState::Succeeded) entry->Job.Progress = 1.0f;
		entry->Job.EndTime = FormatUtcTime(std::chrono::system_clock::now(), true);

		m_Done.push_back(std::move(entry));
		// Section 11.6 keeps the last hundred finished jobs.
		while (m_Done.size() > RetainedFinishedJobs)
			m_Done.erase(m_Done.begin());
		if (m_OnFinished) m_OnFinished(m_Done.back()->Job);
	}
} // namespace Basalt::Editor
