// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Thin launcher for Fuel.exe. All behavior (Startup / Run / Shutdown + MCP + run modes)
// lives in the FuelRuntime plugin - statically linked here, and runtime-loaded by
// UnrealEditor.exe -fuel - reached through IFuelRuntimeModule. This file provides
// only the process entry point, the application-implementation boilerplate, and the crash handler.

#include "CoreMinimal.h"
#include "Async/TaskGraphInterfaces.h"
#include "HAL/PlatformStackWalk.h"
#include "Misc/CommandLine.h"
#include "Misc/OutputDeviceError.h"
#include "Modules/ModuleManager.h"
#include "IFuelRuntimeModule.h"

// IMPLEMENT_APPLICATION defines a global of this type. Fuel drives no real engine loop (the
// runtime plugin owns the lifecycle), so a trivial stand-in satisfies the macro.
struct FFuelEngineLoop {};
using FEngineLoop = FFuelEngineLoop;
#if IS_PROGRAM
IMPLEMENT_APPLICATION(Fuel, "Fuel");
#elif defined(UE_PROJECT_NAME)
FEngineLoop GEngineLoop;
#else
IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultModuleImpl, Fuel, "");
FEngineLoop GEngineLoop;
#endif

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
static LONG WINAPI FuelCrashHandler(EXCEPTION_POINTERS* ExceptionInfo)
{
	static ANSICHAR StackTrace[65536];
	StackTrace[0] = 0;
	void* ContextWrapper = FPlatformStackWalk::MakeThreadContextWrapper(
		ExceptionInfo->ContextRecord, GetCurrentThread());
	FPlatformStackWalk::StackWalkAndDump(StackTrace, sizeof(StackTrace), 0, ContextWrapper);
	FPlatformStackWalk::ReleaseThreadContextWrapper(ContextWrapper);
	fprintf(stderr, "\n=== Fuel Crash ===\nException: 0x%08lX at %p\n%s\n",
		ExceptionInfo->ExceptionRecord->ExceptionCode,
		ExceptionInfo->ExceptionRecord->ExceptionAddress,
		StackTrace);
	fflush(stderr);
	// As the engine's guarded main does: runs the system-error and shutdown-after-error hooks (a daemon's marker
	// file is removed through them) and flushes the log
	if (GError)
	{
		// HandleError logs GErrorHist as the critical error, and it is the engine's crash handler, not installed here,
		// that adds the exception and the callstack to it. A fatal error has already put its message there; any other
		// exception arrives with it empty.
		if (GErrorHist[0] == TEXT('\0'))
		{
			const EXCEPTION_RECORD* ExceptionRecord = ExceptionInfo->ExceptionRecord;
			if (ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ExceptionRecord->NumberParameters >= 2)
			{
				const ULONG_PTR AccessType = ExceptionRecord->ExceptionInformation[0];
				const TCHAR* Access = TEXT("accessing");
				if (AccessType == 0)
				{
					Access = TEXT("reading");
				}
				else if (AccessType == 1)
				{
					Access = TEXT("writing");
				}
				else if (AccessType == 8)
				{
					Access = TEXT("executing");
				}
				FCString::Snprintf(GErrorHist, UE_ARRAY_COUNT(GErrorHist),
					TEXT("Unhandled Exception: EXCEPTION_ACCESS_VIOLATION %s address 0x%016llx\r\n\r\n"), Access,
					(uint64)ExceptionRecord->ExceptionInformation[1]);
			}
			else
			{
				FCString::Snprintf(GErrorHist, UE_ARRAY_COUNT(GErrorHist), TEXT("Unhandled Exception: 0x%08x\r\n\r\n"),
					(uint32)ExceptionRecord->ExceptionCode);
			}
		}
		FCString::StrncatTruncateDest(GErrorHist, UE_ARRAY_COUNT(GErrorHist), ANSI_TO_TCHAR(StackTrace));
		GError->HandleError();
	}
	TerminateProcess(GetCurrentProcess(), 3);
	return EXCEPTION_CONTINUE_SEARCH;
}
#include "Windows/HideWindowsPlatformTypes.h"
#elif PLATFORM_UNIX
#include "Unix/UnixPlatformCrashContext.h"
static void FuelCrashHandler(FGenericCrashContext& GenericContext)
{
	static ANSICHAR StackTrace[65536];
	StackTrace[0] = 0;
	FPlatformStackWalk::StackWalkAndDump(StackTrace, sizeof(StackTrace), 0, &GenericContext);
	const FUnixCrashContext& Context = static_cast<const FUnixCrashContext&>(GenericContext);
	fprintf(stderr, "\n=== Fuel Crash ===\nSignal: %d\n%s\n", Context.Signal, StackTrace);
	fflush(stderr);
	_exit(3);
}
#elif PLATFORM_MAC
#include "Mac/MacPlatformCrashContext.h"
#include "unistd.h"
static void FuelCrashHandler(FGenericCrashContext& GenericContext)
{
	static ANSICHAR StackTrace[65536];
	StackTrace[0] = 0;
	FPlatformStackWalk::StackWalkAndDump(StackTrace, sizeof(StackTrace), 0, &GenericContext);
	const FMacCrashContext& Context = static_cast<const FMacCrashContext&>(GenericContext);
	fprintf(stderr, "\n=== Fuel Crash ===\nSignal: %d\n%s\n", Context.Signal, StackTrace);
	fflush(stderr);
	_exit(3);
}
#endif

INT32_MAIN_INT32_ARGC_TCHAR_ARGV()
{
#if PLATFORM_WINDOWS
	::SetUnhandledExceptionFilter(FuelCrashHandler);
#elif PLATFORM_UNIX || PLATFORM_MAC
	FPlatformCrashContext::SetHandler(FuelCrashHandler);
#endif

	FTaskTagScope Scope(ETaskTag::EGameThread);
	GGameThreadId = FPlatformTLS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;

	const FString CmdLine = FCommandLine::BuildFromArgV(TEXT(""), ArgC, ArgV, TEXT(""));

	// All the work lives in the runtime plugin. Standalone mode: Startup() does the full low-level
	// bring-up itself (nothing initialized yet), unlike the editor fast-boot which runs it before handoff.
	IFuelRuntimeModule& Runtime =
		FModuleManager::LoadModuleChecked<IFuelRuntimeModule>(TEXT("FuelRuntime"));

#if PLATFORM_WINDOWS
	// A failed check() raises an exception for the crash handler above only while the run is guarded; unguarded, it
	// logs the message and exits with no callstack
	GIsGuarded = 1;
#endif
	const int32 Result = Runtime.RunConsole(CmdLine, UE::Fuel::EFuelBootMode::Standalone);
#if PLATFORM_WINDOWS
	GIsGuarded = 0;
#endif
	return Result;
}
