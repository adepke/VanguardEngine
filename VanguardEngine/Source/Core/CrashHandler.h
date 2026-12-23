// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Core/Misc.h>

#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <thread>

void RegisterCrashHandlers();
void SuspendProcessThreads();
void ResumeProcessThreads();
void ReportInternalCrashEvent(const std::wstring& reason, bool printToLog);
bool HasDebuggerAttached();

// Used to immediate crashing, such as a critical log or assert statement. This is the only entry point into
// crash handling, and never returns.
// Force inline so the debugger breaks on the offending line, not in here.
VGForceInline void RequestCrash(const std::function<void()>& handler = []() {})
{
	// Set to the first thread that hits a fatal error, used to give any crash handling a chance to complete instead of racing.
	// Deliberately not using a mutex, since statics are destroyed during exit while other threads could still be using it.
	static std::atomic<std::thread::id> crashedThread;

	const auto thisThread = std::this_thread::get_id();
	std::thread::id firstThread{};

	// Only execute crash handling for the first reported instance. Once a thread reports a fatal error,
	// it is almost certainly going to cascade to other threads which will attempt to request a crash on their own.
	if (crashedThread.compare_exchange_strong(firstThread, thisThread))
	{
		// Pause all other threads from running so we have a more accurate snapshot of the failure,
		// and to prevent them from writing (non-fatally) to the log during our crashing handling.
		SuspendProcessThreads();

		// We were the first thread to report a crash, execute our handler.
		handler();

		spdlog::shutdown();  // Flushes all sinks.

		if (HasDebuggerAttached())
		{
			VGBreak();
		}

		ResumeProcessThreads();

		// Use exit instead of std::terminate to avoid a message box.
		// #TODO: Consider proper thread shutdown instead of hard killing the process.
		exit(-1);
	}

	else if (firstThread == thisThread)
	{
		// The crash handling itself crashed. Waiting would deadlock, since we're the thread being waited on. Skip any
		// cleanup, we could already be in the middle of exiting.
		std::_Exit(-1);
	}

	else
	{
		// We weren't the first thread to crash. Exiting now would cut off the crashing thread's reporting, so
		// wait for it to finish and take down the process.
		while (true)
		{
			std::this_thread::sleep_for(std::chrono::seconds{ 1 });
		}
	}
}

VGForceInline void RequestCrashMessage(const std::wstring& reason)
{
	RequestCrash([&reason]()
	{
		ReportInternalCrashEvent(reason, true);
	});
}