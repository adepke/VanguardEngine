// Copyright (c) 2019-2022 Andrew Depke

#include <Core/CrashHandler.h>
#include <Core/Logging.h>
#include <Core/Globals.h>
#include <Core/Windows/WindowsMinimal.h>
#include <Utility/StringTools.h>

#include <errhandlingapi.h>
#include <DbgHelp.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <typeinfo>

std::map<int, const char*> signalNames = {
	{ SIGINT, "Interrupt" },
	{ SIGILL, "Illegal instruction" },
	{ SIGFPE, "Floating point exception" },
	{ SIGSEGV, "Segment violation" },
	{ SIGTERM, "Software termination" },
	{ SIGBREAK, "Break sequence" },
	{ SIGABRT, "Abnormal termination via abort" },
	{ SIGABRT_COMPAT, "Abnormal termination via abort" }
};

// MSVC throws C++ exceptions as SEH exceptions with this code ("msc" in ASCII).
constexpr DWORD cppExceptionCode = 0xE06D7363;

const wchar_t* DescribeExceptionCode(DWORD code)
{
	switch (code)
	{
	case EXCEPTION_ACCESS_VIOLATION: return VGText("Access violation");
	case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return VGText("Array out of bounds");
	case EXCEPTION_BREAKPOINT: return VGText("Breakpoint hit");
	case EXCEPTION_DATATYPE_MISALIGNMENT: return VGText("Datatype misalignment");
	case EXCEPTION_FLT_DENORMAL_OPERAND: return VGText("Floating-point denormal operand");
	case EXCEPTION_FLT_DIVIDE_BY_ZERO: return VGText("Floating-point divide by zero");
	case EXCEPTION_FLT_INEXACT_RESULT: return VGText("Floating-point inexact result");
	case EXCEPTION_FLT_INVALID_OPERATION: return VGText("Floating-point invalid operation");
	case EXCEPTION_FLT_OVERFLOW: return VGText("Floating-point value overflow");
	case EXCEPTION_FLT_STACK_CHECK: return VGText("Floating-point stack overflow or underflow");
	case EXCEPTION_FLT_UNDERFLOW: return VGText("Floating-point value underflow");
	case EXCEPTION_ILLEGAL_INSTRUCTION: return VGText("Invalid instruction");
	case EXCEPTION_IN_PAGE_ERROR: return VGText("Attempted to access page not present");
	case EXCEPTION_INT_DIVIDE_BY_ZERO: return VGText("Integer divide by zero");
	case EXCEPTION_INT_OVERFLOW: return VGText("Integer value overflow");
	case EXCEPTION_INVALID_DISPOSITION: return VGText("Invalid disposition");
	case EXCEPTION_NONCONTINUABLE_EXCEPTION: return VGText("Thread attempted to continue after fatal error");
	case EXCEPTION_PRIV_INSTRUCTION: return VGText("Attempted to execute instruction not allowed");
	case EXCEPTION_SINGLE_STEP: return VGText("Single step");
	case EXCEPTION_STACK_OVERFLOW: return VGText("Stack overflow");
	case cppExceptionCode: return VGText("Unhandled C++ exception");
	default: return VGText("Unrecognized exception");
	}
}

// Extracts the type, and message if it derives from std::exception, of a thrown C++ exception.
// The layout is MSVC's x64 throw metadata, see _ThrowInfo in the CRT's ehdata.h. All of the
// offsets are relative to the base of the module that threw.
std::wstring DescribeCppException(const EXCEPTION_RECORD& record)
{
	struct ThrowInfo { uint32_t attributes; int32_t destructor; int32_t forwardCompat; int32_t catchableTypes; };
	struct CatchableTypeArray { int32_t count; int32_t types[1]; };
	struct CatchableType { uint32_t properties; int32_t type; int32_t thisOffset; int32_t vbtableOffset; int32_t vbaseOffset; };

	// A rethrow without an active exception has no metadata.
	if (record.NumberParameters < 4 || !record.ExceptionInformation[1] || !record.ExceptionInformation[2] || !record.ExceptionInformation[3])
		return {};

	const auto object = record.ExceptionInformation[1];
	const auto base = record.ExceptionInformation[3];
	const auto* info = reinterpret_cast<const ThrowInfo*>(record.ExceptionInformation[2]);
	const auto* catchables = reinterpret_cast<const CatchableTypeArray*>(base + info->catchableTypes);

	std::wstring description;

	// The first type is the one thrown, followed by everything else that could catch it.
	for (int32_t i = 0; i < catchables->count; ++i)
	{
		const auto* catchable = reinterpret_cast<const CatchableType*>(base + catchables->types[i]);
		const auto* type = reinterpret_cast<const std::type_info*>(base + catchable->type);

		if (i == 0)
		{
			description = Str2WideStr(type->name());
		}

		// Can't use dynamic_cast or typeid on the object, RTTI is disabled. Virtual bases need an extra
		// indirection to locate, so ignore those.
		if (std::strcmp(type->raw_name(), ".?AVexception@std@@") == 0 && catchable->vbtableOffset < 0)
		{
			const auto* exception = reinterpret_cast<const std::exception*>(object + catchable->thisOffset);
			description += VGText(": ") + Str2WideStr(exception->what());
			break;
		}
	}

	return description;
}

std::wstring DescribeException(const EXCEPTION_RECORD& record)
{
	auto description = std::format(VGText("{} (0x{:08X}) at 0x{:016X}"), DescribeExceptionCode(record.ExceptionCode),
		static_cast<uint32_t>(record.ExceptionCode), reinterpret_cast<uintptr_t>(record.ExceptionAddress));

	if ((record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && record.NumberParameters >= 2)
	{
		const auto operation = record.ExceptionInformation[0];
		description += std::format(VGText(", {} address 0x{:016X}"),
			operation == 0 ? VGText("reading") : operation == 1 ? VGText("writing") : VGText("executing"), record.ExceptionInformation[1]);
	}

	else if (record.ExceptionCode == cppExceptionCode)
	{
		if (const auto cppDescription = DescribeCppException(record); !cppDescription.empty())
		{
			description += VGText("\n") + cppDescription;
		}
	}

	return description;
}

// Walks the stack of the current thread. If a context is provided, starts from there instead of from the caller.
std::wstring DescribeCallStack(const CONTEXT* startContext)
{
	// Tracy also uses DbgHelp, which only allows a single session per handle. Use a unique handle to
	// this process so ours doesn't conflict.
	HANDLE process = nullptr;
	if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &process, 0, false, DUPLICATE_SAME_ACCESS))
		return VGText("  <unavailable>");

	// Only search next to the executable, the default search path may include a remote symbol server.
	wchar_t path[1024] = {};
	GetModuleFileName(nullptr, path, static_cast<DWORD>(std::size(path)));
	const auto symbolPath = std::filesystem::path{ path }.parent_path().wstring();

	SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
	const auto hasSymbols = SymInitializeW(process, symbolPath.c_str(), true);

	// The walk modifies the context.
	CONTEXT context{};
	if (startContext)
		context = *startContext;
	else
		RtlCaptureContext(&context);

	STACKFRAME64 frame{};
	frame.AddrPC.Offset = context.Rip;
	frame.AddrPC.Mode = AddrModeFlat;
	frame.AddrFrame.Offset = context.Rbp;
	frame.AddrFrame.Mode = AddrModeFlat;
	frame.AddrStack.Offset = context.Rsp;
	frame.AddrStack.Mode = AddrModeFlat;

	constexpr size_t maxFrames = 64;
	constexpr size_t maxNameLength = 200;  // Template-heavy names can get very long.

	std::wstringstream stream;
	size_t frameIndex = 0;
	bool skipHandlerFrames = !startContext;

	while (frameIndex < maxFrames && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &context,
		nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
	{
		if (frame.AddrPC.Offset == 0)
			break;

		// Return addresses point after the call, which can be attributed to the wrong line.
		const auto address = frame.AddrPC.Offset - (frameIndex > 0 || !startContext ? 1 : 0);

		alignas(SYMBOL_INFOW) uint8_t symbolBuffer[sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)] = {};
		auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(symbolBuffer);
		symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
		symbol->MaxNameLen = 1024;
		DWORD64 symbolOffset = 0;
		std::wstring name;
		if (hasSymbols && SymFromAddrW(process, address, &symbolOffset, symbol))
		{
			name = symbol->Name;
		}

		// Hide the crash handling itself.
		if (skipHandlerFrames)
		{
			if (name.find(VGText("Crash")) != std::wstring::npos || name.find(VGText("DescribeCallStack")) != std::wstring::npos ||
				name.starts_with(VGText("std::")))
			{
				continue;
			}

			skipHandlerFrames = false;
		}

		if (name.size() > maxNameLength)
		{
			name = name.substr(0, maxNameLength) + VGText("...");
		}

		// The module offset can be resolved later on if there's no symbols available, like in release builds.
		const auto moduleBase = SymGetModuleBase64(process, address);
		wchar_t modulePath[1024] = {};
		if (moduleBase)
		{
			GetModuleFileName(reinterpret_cast<HMODULE>(moduleBase), modulePath, static_cast<DWORD>(std::size(modulePath)));
		}
		const auto moduleName = moduleBase ? std::filesystem::path{ modulePath }.filename().wstring() : std::wstring{ VGText("<unknown>") };

		stream << std::format(VGText("  #{:02} {}+0x{:X}"), frameIndex, moduleName, address - moduleBase);
		if (!name.empty())
		{
			stream << VGText(" ") << name;
		}

		IMAGEHLP_LINEW64 line{};
		line.SizeOfStruct = sizeof(line);
		DWORD lineOffset = 0;
		if (hasSymbols && SymGetLineFromAddrW64(process, address, &lineOffset, &line))
		{
			stream << VGText(" (") << line.FileName << VGText(":") << line.LineNumber << VGText(")");
		}

		stream << VGText("\n");
		++frameIndex;
	}

	return stream.str();
}

void WriteCrashLog(const std::wstring& report)
{
	std::ofstream log{ "CrashLog.txt", std::ios::out | std::ios::trunc };
	log << WideStr2Str(report);
}

void ReportCrash(const std::wstring& reason, bool printToLog, const CONTEXT* context)
{
	std::wstringstream stream;
	stream << "Crash reported on thread '" << std::this_thread::get_id() << "': " << reason;
	const auto summary = stream.str();
	auto report = summary + VGText("\n");

	// Walking the stack might fail if the process is in a bad enough state, so save what we know first.
	WriteCrashLog(report);
	report += VGText("\nCall stack:\n") + DescribeCallStack(context);
	WriteCrashLog(report);

	// Crashes from asserts will not output anything to the normal logger, so output it here.
	if (printToLog)
	{
		// The logger already outputs to the debugger, but we can crash before it exists.
		if (logCore)
		{
			VGLogError(logCore, "{}", report);
		}

		else
		{
			OutputDebugString(report.c_str());
		}
	}

	// There's nobody to dismiss a message box in headless mode, it would block forever.
	if (GCommandLineOptions.headless)
	{
		std::fputs(WideStr2Str(report).c_str(), stderr);
		std::fflush(stderr);
	}

	// If we have a debugger, break on the offending line instead of displaying a message box.
	else if (!HasDebuggerAttached())
	{
		std::error_code error;
		const auto logPath = std::filesystem::absolute("CrashLog.txt", error);
		const auto message = summary + VGText("\n\nThe call stack was saved to ") + logPath.wstring();
		MessageBox(nullptr, message.c_str(), VGText("Vanguard Crashed"), MB_OK | MB_ICONERROR);
	}
}

void HandleException(EXCEPTION_POINTERS* exceptionPointers)
{
	RequestCrash([exceptionPointers]()
	{
		if (exceptionPointers && exceptionPointers->ExceptionRecord)
		{
			const auto& record = *exceptionPointers->ExceptionRecord;

			// Describing C++ exceptions calls into the exception object, which could crash. Save the basics first.
			WriteCrashLog(std::format(VGText("Crash reported: {} (0x{:08X})\n"), DescribeExceptionCode(record.ExceptionCode),
				static_cast<uint32_t>(record.ExceptionCode)));

			ReportCrash(DescribeException(record), true, exceptionPointers->ContextRecord);
		}

		else
		{
			ReportCrash(VGText("Unknown SEH exception."), true, nullptr);
		}
	});
}

void RegisterCrashHandlers()
{
	auto singalHandler = +[](int signal)
	{
		// The CRT converts some SEH exceptions on the main thread into signals, prefer the original
		// exception since it's more descriptive.
		if (signal == SIGSEGV || signal == SIGILL || signal == SIGFPE)
		{
			if (auto* exceptionPointers = static_cast<EXCEPTION_POINTERS*>(_pxcptinfoptrs))
			{
				HandleException(exceptionPointers);
			}
		}

		std::wstringstream stream;
		stream << "Signal: " << signalNames[signal] << " (" << signal << ")";
		RequestCrashMessage(stream.str());
	};

	std::signal(SIGTERM, singalHandler);
	std::signal(SIGSEGV, singalHandler);
	std::signal(SIGINT, singalHandler);
	std::signal(SIGILL, singalHandler);
	std::signal(SIGABRT, singalHandler);
	std::signal(SIGFPE, singalHandler);

	// Aborting displays a message box in debug runtimes before raising the signal. We report it ourselves.
	_set_abort_behavior(0, _WRITE_ABORT_MSG);

	// Reserve enough stack space to report stack overflows. This is only for the calling (main) thread.
	ULONG stackGuarantee = 128 * 1024;
	SetThreadStackGuarantee(&stackGuarantee);

	// SEH handler.
	SetUnhandledExceptionFilter(+[](EXCEPTION_POINTERS* exceptionPointers) -> LONG
	{
		HandleException(exceptionPointers);

		return EXCEPTION_EXECUTE_HANDLER;
	});
};

std::vector<HANDLE> threadHandles;

void SuspendProcessThreads()
{
	const auto caller = std::this_thread::get_id();

	for (auto thread : GProcessThreads)
	{
		if (thread != caller)
		{
			const auto id = *(DWORD*)&thread;
			auto threadHandle = OpenThread(THREAD_SUSPEND_RESUME, false , id);
			if (threadHandle != 0)
			{
				SuspendThread(threadHandle);
			}
			
			else
			{
				VGLog(logCore, "Failed to suspend process thread {}: {}", id, GetLastError());
			}
		}
	}
}

void ResumeProcessThreads()
{
	for (auto handle : threadHandles)
	{
		ResumeThread(handle);
		CloseHandle(handle);
	}

	threadHandles.clear();
}

void ReportInternalCrashEvent(const std::wstring& reason, bool printToLog)
{
	ReportCrash(reason, printToLog, nullptr);
}

bool HasDebuggerAttached()
{
	return IsDebuggerPresent();
}