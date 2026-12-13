// ThreadPool implementation, docs/design/03-CoreSystems.md section 3.9.1.

#include "Basalt/Core/ThreadPool.h"

#include "Basalt/Platform/PlatformUtils.h"

#include <utility>

namespace Basalt
{
	namespace
	{
		// The worker index of the calling thread; 0 on any non-worker.
		// Function-local thread_local so each thread gets its own copy
		// (14 section 14.2: file-local state is static, and clang-tidy wants
		// the s_ prefix on static variables).
		uint32_t& WorkerIndexStorage()
		{
			static thread_local uint32_t s_WorkerIndex = 0;
			return s_WorkerIndex;
		}
	}

	ThreadPool::ThreadPool(uint32_t threadCount) : m_ThreadCount(threadCount)
	{
		BS_CORE_ASSERT(threadCount > 0, "ThreadPool requires at least one worker");
		m_Workers.reserve(threadCount);
		for (uint32_t index = 1; index <= threadCount; ++index)
			m_Workers.emplace_back([this, index] { WorkerLoop(index); });
	}

	ThreadPool::~ThreadPool()
	{
		Shutdown();
	}

	void ThreadPool::WorkerLoop(uint32_t workerIndex)
	{
		WorkerIndexStorage() = workerIndex;
		PlatformUtils::SetCurrentThreadName("Worker " + std::to_string(workerIndex));

		while (true)
		{
			std::function<void()> task;
			{
				std::unique_lock lock(m_Mutex);
				m_WorkCondition.wait(lock, [this] { return m_Shutdown || !m_Tasks.empty(); });
				// Shutdown drops queued tasks; their futures complete with
				// broken_promise when the tasks are destroyed (03 section
				// 3.9.1).
				if (m_Shutdown) return;
				task = std::move(m_Tasks.front());
				m_Tasks.pop_front();
				++m_RunningTaskCount;
			}

			task();

			{
				std::lock_guard lock(m_Mutex);
				--m_RunningTaskCount;
			}
			m_IdleCondition.notify_all();
		}
	}

	void ThreadPool::WaitIdle()
	{
		std::unique_lock lock(m_Mutex);
		m_IdleCondition.wait(lock, [this] { return m_Tasks.empty() && m_RunningTaskCount == 0; });
	}

	void ThreadPool::Shutdown()
	{
		{
			std::lock_guard lock(m_Mutex);
			m_Shutdown = true;
			// Drop the queued tasks; destroying their std::function wrappers
			// destroys the captured promises, which completes their futures
			// with broken_promise (03 section 3.9.1).
			m_Tasks.clear();
		}
		m_WorkCondition.notify_all();
		for (std::thread& worker : m_Workers)
			worker.join();
		// Cleared so a second Shutdown (or the destructor) joins nothing.
		m_Workers.clear();
	}

	uint32_t ThreadPool::GetWorkerIndex()
	{
		return WorkerIndexStorage();
	}
}
