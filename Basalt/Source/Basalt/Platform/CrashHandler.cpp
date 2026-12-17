// CrashHandler implementation, docs/design/03-CoreSystems.md section 3.3.2.
//
// The platform #ifdefs live here per 14 section 14.5. The POSIX path uses
// sigaction with SA_ONSTACK on a 64 KB sigaltstack and writes the report
// with open/write plus backtrace/backtrace_symbols_fd; the Windows path
// uses SetUnhandledExceptionFilter, _set_purecall_handler and
// signal(SIGABRT), writes the report from a pre-allocated buffer with
// CaptureStackBackTrace plus DbgHelp symbolization, and adds a
// MiniDumpWriteDump minidump next to the text report.

#include "Basalt/Platform/CrashHandler.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"

#ifdef _WIN32
#include <crtdbg.h>
#include <windows.h>

// dbghelp.h declares functions that use HANDLE and the other Win32 types
// without including windows.h itself, so windows.h has to come first or
// MSVC reports C3646 on the first of them. .clang-format pins that order.
#include <dbghelp.h>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <csignal>
#include <cstdio>
#include <cstdlib> // MSVC declares _purecall_handler here.
#include <ctime>

namespace Basalt
{
	namespace
	{
		// The crash directory and the install flag; only Install and
		// Uninstall touch them, both on the main thread.
		std::filesystem::path s_CrashDirectory;
		bool s_Installed = false;

#ifndef _WIN32
		// The saved handlers and the 64 KB alternate stack the POSIX
		// handlers run on (03 section 3.3.2).
		struct sigaction s_OldActions[5];
		alignas(16) unsigned char s_AltStackMemory[65536];

		constexpr int Signals[5] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };

		// crash-<yyyyMMdd-HHmmss>.txt in the crash directory.
		std::filesystem::path CrashReportPath()
		{
			std::time_t now = std::time(nullptr);
			std::tm brokenDown;
			localtime_r(&now, &brokenDown);
			char name[64];
			const size_t length = std::strftime(name, sizeof(name), "crash-%Y%m%d-%H%M%S.txt", &brokenDown);
			if (length == 0) return {};
			return s_CrashDirectory / FileSystem::FromUtf8(name);
		}

		// The signal handler: writes the report with open/write only, flushes
		// the log best-effort, then restores the default handler and
		// re-raises so the process dies with the platform's crash status.
		void SignalHandler(int signalNumber, siginfo_t* info, void*)
		{
			const std::filesystem::path reportPath = CrashReportPath();
			if (!reportPath.empty())
			{
				const int fd = ::open(FileSystem::ToUtf8(reportPath).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
				if (fd >= 0)
				{
					char header[512];
					const int headerLength =
						std::snprintf(header, sizeof(header), "Basalt crash report\nsignal: %d\nfault address: %p\n\nstack trace:\n",
							signalNumber, info != nullptr ? info->si_addr : nullptr);
					if (headerLength > 0)
					{
						// Best-effort: a short or failed write is not worth reporting
						// from a signal handler, but glibc marks write()
						// warn_unused_result under _FORTIFY_SOURCE, so the count is
						// read and dropped rather than discarded.
						const ssize_t written = ::write(fd, header, static_cast<size_t>(headerLength));
						(void)written;
					}

					void* frames[64];
					const int depth = backtrace(frames, 64);
					if (depth > 0) backtrace_symbols_fd(frames, depth, fd);

					::close(fd);
				}
			}

			Log::Flush();
			std::signal(signalNumber, SIG_DFL);
			std::raise(signalNumber);
		}
#else
		// The saved Windows handlers and the pre-allocated report buffer the
		// handlers write into (03 section 3.3.2).
		LPTOP_LEVEL_EXCEPTION_FILTER s_OldFilter = nullptr;
		_purecall_handler s_OldPurecall = nullptr;
		void (*s_OldAbort)(int) = SIG_DFL;
		alignas(16) char s_ReportBuffer[65536];

		// crash-<yyyyMMdd-HHmmss> without the extension.
		std::string CrashReportStem()
		{
			SYSTEMTIME systemTime;
			GetLocalTime(&systemTime);
			char stem[64];
			const int length = std::snprintf(stem, sizeof(stem), "crash-%04u%02u%02u-%02u%02u%02u", systemTime.wYear, systemTime.wMonth,
				systemTime.wDay, systemTime.wHour, systemTime.wMinute, systemTime.wSecond);
			if (length <= 0) return {};
			return stem;
		}

		// Writes the text report from the pre-allocated buffer; the stack
		// comes from CaptureStackBackTrace and is symbolized with DbgHelp
		// (03 section 3.3.2). Also writes the minidump when exception
		// pointers are available.
		void WriteWindowsReport(
			const std::string& stem, unsigned long exceptionCode, const void* address, EXCEPTION_POINTERS* exceptionPointers)
		{
			const std::filesystem::path textPath = s_CrashDirectory / FileSystem::FromUtf8(stem + ".txt");
			const std::filesystem::path dumpPath = s_CrashDirectory / FileSystem::FromUtf8(stem + ".dmp");

			const HANDLE file = CreateFileW(textPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file != INVALID_HANDLE_VALUE)
			{
				char* cursor = s_ReportBuffer;
				const char* const end = s_ReportBuffer + sizeof(s_ReportBuffer) - 1;
				int written = std::snprintf(cursor, static_cast<size_t>(end - cursor),
					"Basalt crash report\nexception code: 0x%08lx\naddress: %p\n\nstack trace:\n", exceptionCode, address);
				if (written > 0) cursor += written;

				if (exceptionPointers != nullptr)
				{
					// The symbol buffer of one SYMBOL_INFO with room for a
					// 256-character name; a crash happens once, so the
					// static buffer needs no locking.
					static alignas(8) char symbolStorage[sizeof(SYMBOL_INFO) + 256 * sizeof(WCHAR)];
					auto* symbol = reinterpret_cast<SYMBOL_INFO*>(symbolStorage);
					symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
					symbol->MaxNameLen = 256;

					void* frames[64];
					const USHORT depth = CaptureStackBackTrace(0, 64, frames, nullptr);
					for (USHORT index = 0; index < depth && cursor < end; ++index)
					{
						DWORD64 displacement = 0;
						IMAGEHLP_LINE64 line;
						line.SizeOfStruct = sizeof(line);
						// SymGetLineFromAddr64 takes its displacement as a DWORD,
						// unlike SymFromAddr, which takes a DWORD64.
						DWORD lineDisplacement = 0;
						// BOOL, not BOOLEAN: both functions return BOOL, and
						// assigning it to an unsigned char is a narrowing conversion
						// MSVC reports (C4244) and the build treats as an error.
						const BOOL hasSymbol =
							SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[index]), &displacement, symbol);
						const BOOL hasLine =
							SymGetLineFromAddr64(GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[index]), &lineDisplacement, &line);

						written = std::snprintf(cursor, static_cast<size_t>(end - cursor), "  [%02u] %p", index, frames[index]);
						if (written > 0) cursor += written;
						if (hasSymbol)
						{
							written = std::snprintf(cursor, static_cast<size_t>(end - cursor), " %s+0x%llx", symbol->Name,
								static_cast<unsigned long long>(displacement));
							if (written > 0) cursor += written;
						}
						if (hasLine)
						{
							written =
								std::snprintf(cursor, static_cast<size_t>(end - cursor), "\n      %s:%u", line.FileName, line.LineNumber);
							if (written > 0) cursor += written;
						}
						written = std::snprintf(cursor, static_cast<size_t>(end - cursor), "\n");
						if (written > 0) cursor += written;
					}
				}

				DWORD bytesWritten = 0;
				WriteFile(file, s_ReportBuffer, static_cast<DWORD>(cursor - s_ReportBuffer), &bytesWritten, nullptr);
				CloseHandle(file);
			}

			if (exceptionPointers != nullptr)
			{
				const HANDLE dumpFile =
					CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (dumpFile != INVALID_HANDLE_VALUE)
				{
					// The dump takes an exception *information* record: the thread
					// the exception happened on and the pointers to it. Passing the
					// EXCEPTION_POINTERS themselves is not a smaller version of the
					// same thing; MSVC rejects it and the dump would be wrong.
					MINIDUMP_EXCEPTION_INFORMATION exceptionInformation{};
					exceptionInformation.ThreadId = GetCurrentThreadId();
					exceptionInformation.ExceptionPointers = exceptionPointers;
					exceptionInformation.ClientPointers = FALSE;
					MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dumpFile,
						static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory), &exceptionInformation, nullptr, nullptr);
					CloseHandle(dumpFile);
				}
			}
		}

		LONG WINAPI UnhandledExceptionFilterWindows(EXCEPTION_POINTERS* exceptionPointers)
		{
			const std::string stem = CrashReportStem();
			WriteWindowsReport(stem, exceptionPointers->ExceptionRecord->ExceptionCode,
				exceptionPointers->ExceptionRecord->ExceptionAddress, exceptionPointers);
			Log::Flush();
			return EXCEPTION_EXECUTE_HANDLER;
		}

		void PurecallHandlerWindows()
		{
			const std::string stem = CrashReportStem();
			WriteWindowsReport(stem, 0xeefeeeebUL, nullptr, nullptr);
			Log::Flush();
			std::abort();
		}

		void AbortHandlerWindows(int)
		{
			const std::string stem = CrashReportStem();
			WriteWindowsReport(stem, 0, nullptr, nullptr);
			Log::Flush();
			std::signal(SIGABRT, SIG_DFL);
			std::raise(SIGABRT);
		}
#endif // _WIN32
	} // namespace

	void CrashHandler::Install(const std::filesystem::path& crashDirectory)
	{
		BS_CORE_ASSERT(!s_Installed, "CrashHandler::Install called twice");
		s_CrashDirectory = crashDirectory;

		// The report writer only opens and writes, so the directory is
		// created here, on the main thread.
		std::error_code error;
		std::filesystem::create_directories(crashDirectory, error);

#ifndef _WIN32
		stack_t altStack;
		altStack.ss_sp = s_AltStackMemory;
		altStack.ss_size = sizeof(s_AltStackMemory);
		altStack.ss_flags = 0;
		sigaltstack(&altStack, nullptr);

		struct sigaction action;
		action.sa_sigaction = SignalHandler;
		action.sa_flags = SA_SIGINFO | SA_ONSTACK;
		sigemptyset(&action.sa_mask);

		for (size_t index = 0; index < 5; ++index)
			sigaction(Signals[index], &action, &s_OldActions[index]);
		s_Installed = true;
#else
		SymInitialize(GetCurrentProcess(), nullptr, FALSE);
		s_OldFilter = SetUnhandledExceptionFilter(UnhandledExceptionFilterWindows);
		s_OldPurecall = _set_purecall_handler(PurecallHandlerWindows);
		s_OldAbort = std::signal(SIGABRT, AbortHandlerWindows);
		s_Installed = true;
#endif
	}

	void CrashHandler::Uninstall()
	{
		if (!s_Installed) return;

#ifndef _WIN32
		for (size_t index = 0; index < 5; ++index)
			sigaction(Signals[index], &s_OldActions[index], nullptr);
#else
		SetUnhandledExceptionFilter(s_OldFilter);
		_set_purecall_handler(s_OldPurecall);
		std::signal(SIGABRT, s_OldAbort);
		SymCleanup(GetCurrentProcess());
#endif
		s_Installed = false;
	}
}
