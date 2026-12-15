// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// main() for Wasm. With -sPROXY_TO_PTHREAD main() runs on a pthread, which becomes the game thread; the browser's main
// thread stays free for WebGPU, input and audio. The page bridge (WasmPage) tells the page when the game is ready.

#include "CoreMinimal.h"
#include "LaunchEngineLoop.h"
#include "Misc/CommandLine.h"

THIRD_PARTY_INCLUDES_START
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
THIRD_PARTY_INCLUDES_END

#include <locale.h>

#if WITH_ENGINE
#include "EngineAnalytics.h"
#include "Interfaces/IAnalyticsProvider.h"
#else
#include "LaunchLoop.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogWasmLaunch, Log, All);

extern int32 EngineInit();
extern void EngineTick();
extern void EngineExit();

FEngineLoop GEngineLoop;
static TCHAR GCmdLine[FCommandLine::MaxCommandLineSize];

#if !WITH_ENGINE
// Standalone MainLoop owns the result. Notify the page only after native teardown.
static void FinishStandalone(int32 ExitCode)
{
	EngineExit();
	FEngineLoop::AppExit();
	if (GIsCriticalError && ExitCode == 0)
	{
		ExitCode = 3;
	}
	MAIN_THREAD_ASYNC_EM_ASM({
		window.dispatchEvent(new CustomEvent('ue-exit', { detail: { code: $0 } }));
	}, ExitCode);
}
#endif

static void WasmTick()
{
	FTaskTagScope Scope(ETaskTag::EGameThread);
#if WITH_ENGINE
	EngineTick();
#else
	if (!IsEngineExitRequested() && !GLaunchLoop.GetContext().IsExitRequested())
	{
		EngineTick();
	}
	if (IsEngineExitRequested() || GLaunchLoop.GetContext().IsExitRequested())
	{
		emscripten_cancel_main_loop();
		FinishStandalone(GLaunchLoop.GetContext().GetExitCode());
	}
#endif
}

static const char* OnBeforeUnload(int EventType, const void* Reserved, void* UserData)
{
#if WITH_ENGINE
	// A closing tab does not run the engine's exit, so the analytics session ends here
	if (FEngineAnalytics::IsAvailable())
	{
		FEngineAnalytics::GetProvider().EndSession();
	}
#endif
	return "";   // no confirmation dialog
}

static void WasmInit()
{
	FTaskTagScope::SetTagNone();
	FTaskTagScope Scope(ETaskTag::EGameThread);

	const double StartTime = FPlatformTime::Seconds();
	// The RHI's device comes up inside PreInit: WebRHI waits on this pthread for the browser's adapter and device
#if WITH_ENGINE
	GEngineLoop.PreInit(0, nullptr, GCmdLine);
	EngineInit();
#else
	int32 Result = GEngineLoop.PreInit(0, nullptr, GCmdLine);
	if (Result == 0 && !IsEngineExitRequested() && !GLaunchLoop.GetContext().IsExitRequested())
	{
		Result = EngineInit();
	}
	if (Result || !GIsRunning || IsEngineExitRequested() || GLaunchLoop.GetContext().IsExitRequested())
	{
		FinishStandalone(Result ? Result : GLaunchLoop.GetContext().GetExitCode());
		return;
	}
#endif
	emscripten_set_beforeunload_callback(nullptr, &OnBeforeUnload);
	UE_LOGF(LogWasmLaunch, Display, "Engine init took %.2f s", FPlatformTime::Seconds() - StartTime);

	// One engine frame per browser frame; the main loop keeps the runtime alive after main() returns
	emscripten_set_main_loop(&WasmTick, 0, false);
}

int main(int ArgC, char** ArgV)
{
	// UTF-8 aware wide printf: without it non-ASCII characters fail to print, and the log cannot cope with that failure
	setlocale(LC_ALL, "C.UTF-8");

	FString CommandLine;
	for (int32 Index = 1; Index < ArgC; ++Index)
	{
		CommandLine += TEXT(" ");
		// The page passes each argument as it was given, quotes taken off: one with a space is quoted again, as -Key="a b" or
		// "a b", the way the desktop launchers do, so -ExecCmds="r.X 1" or a path with a space stays one argument
		const FString Arg = UTF8_TO_TCHAR(ArgV[Index]);
		FString Quoted = Arg;
		int32 Equals = INDEX_NONE;
		if (Arg.Contains(TEXT(" ")) && !Arg.Contains(TEXT("\"")))
		{
			Quoted = Arg.StartsWith(TEXT("-")) && Arg.FindChar(TEXT('='), Equals)
				? Arg.Left(Equals + 1) + TEXT("\"") + Arg.Mid(Equals + 1) + TEXT("\"")
				: TEXT("\"") + Arg + TEXT("\"");
		}
		CommandLine += Quoted;
	}
#if ENABLE_WEBGPU_DEVTOOLS
	CommandLine += TEXT(" -nosound -onethread");
#endif
	FCString::Strncpy(GCmdLine, *CommandLine, UE_ARRAY_COUNT(GCmdLine));
	if (CommandLine.Len() >= int32(UE_ARRAY_COUNT(GCmdLine)))
	{
		UE_LOGF(LogWasmLaunch, Warning, "Command line is %d characters; only the first %d are used", CommandLine.Len(), int32(UE_ARRAY_COUNT(GCmdLine) - 1));
	}
	UE_LOGF(LogWasmLaunch, Display, "Command line:%ls", GCmdLine);

	WasmInit();
	return 0;
}
