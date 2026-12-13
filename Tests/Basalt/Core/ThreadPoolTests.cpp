// Thread pool tests, docs/design/13-Testing.md section 13.3.2 (Core table):
// 'Core: thread pool runs all tasks' and 'Core: thread pool captures task
// exceptions'.

#include "Basalt/Core/ThreadPool.h"

#include <doctest.h>

#include <atomic>
#include <cstdint>
#include <future>
#include <stdexcept>
#include <vector>

TEST_SUITE("Unit")
{
	TEST_CASE("Core: thread pool runs all tasks")
	{
		Basalt::ThreadPool pool(4);

		std::atomic<int> counter{ 0 };
		std::atomic<uint32_t> seenWorkerIndex{ 0 };

		std::vector<std::future<void>> futures;
		futures.reserve(10000);
		for (int i = 0; i < 10000; ++i)
		{
			futures.push_back(pool.Submit(
				[&counter, &seenWorkerIndex]
				{
					counter.fetch_add(1, std::memory_order_relaxed);
					seenWorkerIndex.store(Basalt::ThreadPool::GetWorkerIndex(), std::memory_order_relaxed);
				}));
		}

		for (std::future<void>& future : futures)
			future.wait();

		// Every task's future became ready and the counter is 10,000.
		CHECK(counter.load() == 10000);
		// The tasks ran on worker threads (index 1..N, 03 section 3.9.1).
		CHECK(seenWorkerIndex.load() >= 1);
	}

	TEST_CASE("Core: thread pool captures task exceptions")
	{
		Basalt::ThreadPool pool(2);

		std::atomic<int> counter{ 0 };

		auto throwing = pool.Submit(
			[&counter]() -> int
			{
				counter.fetch_add(1, std::memory_order_relaxed);
				throw std::runtime_error("task failed");
			});
		auto normal = pool.Submit([&counter] { counter.fetch_add(1, std::memory_order_relaxed); });

		// The first future rethrows when read.
		CHECK_THROWS_AS(throwing.get(), std::runtime_error);
		// The second task completes; the worker survived the exception.
		normal.wait();
		CHECK(counter.load() == 2);
	}
}
