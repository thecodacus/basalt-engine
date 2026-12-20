// ThreadPool, docs/design/03-CoreSystems.md section 3.9.1.
//
// Workers run submitted callables FIFO; an exception escaping a task is
// stored in its future, never rethrown on the worker. Tasks never block on
// other pool tasks (that would deadlock a full pool), never touch the ECS,
// Lua, ImGui or NVRHI, and may log, read the VFS and use FileSystem.

#pragma once

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Base.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

namespace Basalt
{
	class ThreadPool
	{
	public:
		// Starts threadCount workers named "Worker 1" .. "Worker N".
		// Application computes max(2, hardware_concurrency - 1) (03 section
		// 3.9.1).
		explicit ThreadPool(uint32_t threadCount);
		~ThreadPool();

		ThreadPool(const ThreadPool&) = delete;
		void operator=(const ThreadPool&) = delete;

		// Queues the callable; the future receives its result or exception.
		// Thread-safe. Submit after Shutdown asserts in Debug/Release and
		// returns a broken-promise future in Dist (03 section 3.9.1).
		template<typename F>
		auto Submit(F&& function) -> std::future<std::invoke_result_t<std::decay_t<F>>>
		{
			using ResultType = std::invoke_result_t<std::decay_t<F>>;

			auto promise = std::make_shared<std::promise<ResultType>>();
			std::future<ResultType> future = promise->get_future();
			std::shared_ptr<std::promise<ResultType>> capturedPromise = std::move(promise);

			std::function<void()> task = [capturedPromise, function = std::forward<F>(function)]() mutable
			{
				try
				{
					if constexpr (std::is_void_v<ResultType>)
					{
						function();
						capturedPromise->set_value();
					}
					else
					{
						capturedPromise->set_value(function());
					}
				}
				catch (...)
				{
					// The exception is stored in the future, never rethrown
					// on the worker (03 section 3.9.1).
					capturedPromise->set_exception(std::current_exception());
				}
			};

			{
				std::lock_guard lock(m_Mutex);
				const bool isShutdown = m_Shutdown;
				BS_CORE_ASSERT(!isShutdown, "ThreadPool::Submit after Shutdown");
				if (isShutdown)
				{
					// Dist: the assert compiles out, so hand back a future
					// that already holds broken_promise (03 section 3.9.1).
					std::promise<ResultType> brokenPromise;
					brokenPromise.set_exception(std::make_exception_ptr(std::future_error(std::future_errc::broken_promise)));
					return brokenPromise.get_future();
				}
				m_Tasks.push_back(std::move(task));
			}
			m_WorkCondition.notify_one();
			return future;
		}

		// Blocks until the queue is empty and no task is running. Main
		// thread only.
		void WaitIdle();

		// Stops accepting tasks, drops queued ones (their futures complete
		// with broken_promise) and joins running ones. Main thread only;
		// safe to call more than once.
		void Shutdown();

		uint32_t GetThreadCount() const { return m_ThreadCount; }

		// 1..N on a worker thread, 0 on any other thread (03 section 3.9.1).
		static uint32_t GetWorkerIndex();

	private:
		void WorkerLoop(uint32_t workerIndex);

		mutable std::mutex m_Mutex;
		std::condition_variable m_WorkCondition;
		std::condition_variable m_IdleCondition;
		std::deque<std::function<void()>> m_Tasks;
		uint32_t m_RunningTaskCount = 0;
		bool m_Shutdown = false;

		uint32_t m_ThreadCount = 0;
		std::vector<std::thread> m_Workers;
	};
}
