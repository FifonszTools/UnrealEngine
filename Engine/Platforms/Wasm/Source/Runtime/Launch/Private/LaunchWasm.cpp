// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Main() for Wasm. With -sPROXY_TO_PTHREAD, main() runs on a pthread, so the engine
// loop (GuardedMain) runs to its end there as on Linux (Launch/Private/Unix/LaunchUnix.cpp through CommonUnixMain); the browser
// main thread stays free for WebGPU, input and audio.

#include "CoreMinimal.h"
#include "LaunchEngineLoop.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "WasmIoWorker.h"
#include "WasmStartup.h"
#include <emscripten/emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>

extern int32 GuardedMain(const TCHAR* CmdLine);
extern int32 EnginePreInit(const TCHAR* CmdLine);
extern int32 EngineInit();
extern LAUNCH_API void EngineTick();
extern LAUNCH_API void EngineExit();

namespace UE::LaunchWasm
{
	void ExitInline(int32 ErrorLevel)
	{
		EngineExit();
		FTaskTagScope::SetTagStaticInit();
		FEngineLoop::AppExit();
		FWasmStartup::ExitProcess(ErrorLevel);
	}

	/** -WasmInline: GuardedMain's init without its tick loop, which becomes the animation frame callback because the browser
	 *  main thread must return to the event loop between frames. Drives FEngineLoop itself, as LaunchIOS does */
	void RunInline(const TCHAR* CmdLine)
	{
		// GuardedMain's game thread tag; swapped rather than scoped, since it must outlive this call into the frame callbacks
		FTaskTagScope::SwapTag(ETaskTag::EGameThread);
		FCoreDelegates::GetPreMainInitDelegate().Broadcast();

		int32 ErrorLevel = EnginePreInit(CmdLine);
		if (ErrorLevel == 0 && !IsEngineExitRequested())
		{
			ErrorLevel = EngineInit();
		}
		if (ErrorLevel != 0 || IsEngineExitRequested())
		{
			ExitInline(ErrorLevel);
			return;
		}

		emscripten_set_main_loop([]()
		{
			if (IsEngineExitRequested())
			{
				emscripten_cancel_main_loop();
				ExitInline(0);
				return;
			}
			if (UE::WasmIoWorker::IsInlineFrameBehind())
			{
				return;
			}
			EngineTick();
		}, 0, false);
	}
}

int main(int ArgC, char* ArgV[])
{
	// -WasmInline: a host without workers (the WeChat mini game, linked with -NoWasmProxyToPthread) runs main() on the browser
	// main thread. The proxy below would wait for work on this very thread (emscripten asserts against that), and the tick
	// loop runs on animation frames (RunInline), so main() returns while the engine goes on.
	bool bInline = false;
	for (int32 Index = 1; Index < ArgC; ++Index)
	{
		if (FCString::Stricmp(UTF8_TO_TCHAR(ArgV[Index]), TEXT("-WasmInline")) == 0)
		{
			bInline = true;
		}
	}

	// Static initialization ran on the browser main thread, which keeps the
	// EStaticInit task tag and is the static thread, so IsInGameThread() there said yes (IsRunningDuringStaticInit) while its
	// thread id said no. The game thread is this pthread: the browser main thread (the WebGPU executor) is no game thread.
	if (!bInline)
	{
		emscripten_proxy_sync(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
			[](void*) { FTaskTagScope::SetTagNone(); }, nullptr);
	}

	// The file systems are mounted before the command line exists, so the inline mode is told here rather than read from it
	UE::WasmIoWorker::SetInline(bInline);

	// The project this binary was built for; the engine's UnrealGame (a Blueprint-only project) takes it from -project=
	FWasmStartup::MountFileSystems(FWasmPlatformProcess::ResolveProjectName(ArgC, ArgV));

	// The command line from argv (the page passes ?args= as arguments), quoting arguments with spaces
	FString CommandLine;
	for (int32 Index = 1; Index < ArgC; ++Index)
	{
		FString Argument = UTF8_TO_TCHAR(ArgV[Index]);
		if (Argument.Contains(TEXT(" ")) && !Argument.Contains(TEXT("\"")))
		{
			int32 Equals = INDEX_NONE;
			Argument = Argument.FindChar(TEXT('='), Equals)
				? Argument.Left(Equals + 1) + TEXT("\"") + Argument.Mid(Equals + 1) + TEXT("\"")
				: TEXT("\"") + Argument + TEXT("\"");
		}
		CommandLine += (CommandLine.IsEmpty() ? TEXT("") : TEXT(" ")) + Argument;
	}

	if (bInline)
	{
		UE::LaunchWasm::RunInline(*CommandLine);
		return 0;
	}

	const int32 ErrorLevel = GuardedMain(*CommandLine);
	FEngineLoop::AppExit();
	FWasmStartup::ExitProcess(ErrorLevel);
}
