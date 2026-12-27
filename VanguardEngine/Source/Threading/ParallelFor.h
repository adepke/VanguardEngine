// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

// Simple fork-join: calls function(index) for every index in [0, count) spread across all hardware threads, including the
// calling one. Returns once everything has finished. Threads are created per call, so only use this for heavy work.
template <typename Function>
void ParallelFor(size_t count, Function&& function)
{
	std::atomic<size_t> next = 0;

	const auto Work = [&]()
	{
		for (size_t i = next++; i < count; i = next++)
		{
			function(i);
		}
	};

	const size_t threadCount = std::min<size_t>(count, std::max(std::thread::hardware_concurrency(), 1u));

	std::vector<std::thread> threads;
	for (size_t i = 1; i < threadCount; ++i)
	{
		threads.emplace_back(Work);
	}

	Work();

	for (auto& thread : threads)
	{
		thread.join();
	}
}
