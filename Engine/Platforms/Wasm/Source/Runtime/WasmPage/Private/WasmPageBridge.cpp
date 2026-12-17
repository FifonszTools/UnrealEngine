// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WasmPageBridge.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DelayedAutoRegister.h"
#include "Modules/ModuleManager.h"
#include "PipelineStateCache.h"
#include "UObject/UObjectGlobals.h"
#include "Wasm/WebRHIBrowserDevice.h"

#include <emscripten/em_asm.h>
#include <stdio.h>

IMPLEMENT_MODULE(FDefaultModuleImpl, WasmPage);

namespace UE::WasmPage
{
	static TAutoConsoleVariable<int32> CVarReadyRule(
		TEXT("web.ReadyRule"), 1,
		TEXT("When the engine tells the page the game is ready (the loading cover lifts).\n")
		TEXT(" 0: only when the game calls FWasmPageBridge::MarkReady()\n")
		TEXT(" 1: after web.ReadyFrames quiet frames once the startup level loaded (default)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarReadyFrames(
		TEXT("web.ReadyFrames"), 5,
		TEXT("Quiet frames in a row the default ready rule waits for, so the cover lifts on a settled picture."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarReadyWaitsForPipelines(
		TEXT("web.ReadyWaitsForPipelines"), 1,
		TEXT("1: a frame is quiet only when no pipeline precache is outstanding and no draw had to make its pipeline,\n")
		TEXT("so the first frame the player sees is complete (default). 0: pipelines do not delay the ready signal."),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarReadyMaxSeconds(
		TEXT("web.ReadyMaxSeconds"), 5.0f,
		TEXT("Seconds after the first frame with the startup level that the default ready rule waits for a quiet frame. Then the game is ready anyway,\n")
		TEXT("so a request the loader never retires (single-threaded loading can leave one) cannot keep the loading cover up.\n")
		TEXT("A hold from the game still waits. 0: no limit."),
		ECVF_Default);

	struct FState
	{
		bool bReady = false;
		// A standalone MainLoop has no world and never broadcasts PostLoadMapWithWorld.
		bool bLevelLoaded = !WITH_ENGINE;
		bool bFirstFrameSent = false;
		int32 QuietFrames = 0;
		double FirstFrameSeconds = 0.0;
		uint64 PipelinesMadeAtDraw = 0;
		int32 MostAsyncPackages = 0;
		double LastProgress = -1.0;
		TSet<FName> Holds;
	};

	static FState& State()
	{
		static FState Instance;
		return Instance;
	}

	/** Browser main thread, where the page listens. Name and Key must be string literals: the call runs later. */
	static void DispatchEvent(const char* Name, const char* Key = nullptr, double Value = 0.0)
	{
		MAIN_THREAD_ASYNC_EM_ASM({
			const Detail = $1 ? { [UTF8ToString($1)]: $2 } : null;
			window.dispatchEvent(new CustomEvent(UTF8ToString($0), { detail: Detail }));
		}, Name, Key, Value);
	}

	/** printf, not UE_LOG: Shipping strips UE_LOG, and the page and harness read these lines from the console. */
	static void PrintLine(const char* Line)
	{
		printf("%s\n", Line);
		fflush(stdout);
	}

	/** A frame counts toward the ready rule when nothing still loads and, by default, every pipeline it drew with was made ahead. */
	static bool IsQuietFrame(FState& S)
	{
		bool bPipelinesQuiet = true;
		if (CVarReadyWaitsForPipelines.GetValueOnGameThread() != 0)
		{
			const uint64 MadeAtDraw = UE::WebRHI::GetNumPipelinesMadeAtDrawTime();
			bPipelinesQuiet = PipelineStateCache::NumActivePrecacheRequests() == 0 && MadeAtDraw == S.PipelinesMadeAtDraw;
			S.PipelinesMadeAtDraw = MadeAtDraw;
		}
		return bPipelinesQuiet && S.Holds.IsEmpty() && ((!WITH_ENGINE && GetLoaderType() == ELoaderType::NotInitialized) || (GetNumAsyncPackages() == 0 && !IsAsyncLoading()));
	}

	static void UpdateProgress(FState& S)
	{
		const int32 Pending = !WITH_ENGINE && GetLoaderType() == ELoaderType::NotInitialized ? 0 : GetNumAsyncPackages();
		S.MostAsyncPackages = FMath::Max(S.MostAsyncPackages, Pending);
		if (S.MostAsyncPackages == 0)
		{
			return;
		}
		const double Fraction = S.bLevelLoaded && Pending == 0 ? 1.0 : 1.0 - double(Pending) / double(S.MostAsyncPackages);
		if (Fraction - S.LastProgress >= 0.01 || (Fraction >= 1.0 && S.LastProgress < 1.0))
		{
			S.LastProgress = Fraction;
			DispatchEvent("ue-progress", "fraction", Fraction);
		}
	}

	static void OnEndFrame()
	{
		FState& S = State();
		if (S.bReady)
		{
			return;
		}
#if !WITH_ENGINE
		// Early registration can see frames before successful init, or during teardown.
		if (!GIsRunning || IsEngineExitRequested())
		{
			return;
		}
#endif
		UpdateProgress(S);
		if (!S.bLevelLoaded)
		{
			return;
		}
		if (!S.bFirstFrameSent)
		{
			S.bFirstFrameSent = true;
			S.FirstFrameSeconds = FPlatformTime::Seconds();
			DispatchEvent("ue-first-frame");
		}
		S.QuietFrames = IsQuietFrame(S) ? S.QuietFrames + 1 : 0;
		if (CVarReadyRule.GetValueOnGameThread() != 1)
		{
			return;
		}
		if (S.QuietFrames >= FMath::Max(1, CVarReadyFrames.GetValueOnGameThread()))
		{
			FWasmPageBridge::MarkReady();
			return;
		}
		const double Waited = FPlatformTime::Seconds() - S.FirstFrameSeconds;
		const float MaxSeconds = CVarReadyMaxSeconds.GetValueOnGameThread();
		if (MaxSeconds > 0.0f && S.Holds.IsEmpty() && Waited >= MaxSeconds)
		{
			// PrintLine, not UE_LOG: the line must survive Shipping, where a stuck level is hardest to diagnose
			// Without the engine the loader may not exist (startup stopped early): then there is nothing to count
			const bool bLoader = WITH_ENGINE || GetLoaderType() != ELoaderType::NotInitialized;
			char Line[256];
			snprintf(Line, sizeof(Line), "UE_RUN READY_TIMEOUT after %.1f s without a quiet frame: async packages %d, async loading %d, precache requests %d, pipelines made at draw time %llu",
				Waited, bLoader ? GetNumAsyncPackages() : 0, bLoader && IsAsyncLoading() ? 1 : 0, PipelineStateCache::NumActivePrecacheRequests(), (unsigned long long)UE::WebRHI::GetNumPipelinesMadeAtDrawTime());
			UE::WasmPage::PrintLine(Line);
			FWasmPageBridge::MarkReady();
		}
	}

	// Standalone launches can omit the UObject registration step. Bind before the first frame in either path.
	static constexpr EDelayedRegisterRunPhase RegisterPhase = WITH_ENGINE ? EDelayedRegisterRunPhase::ObjectSystemReady : EDelayedRegisterRunPhase::IniSystemReady;
	static FDelayedAutoRegisterHelper GRegister(RegisterPhase, []()
	{
		FCoreUObjectDelegates::PostLoadMapWithWorld.AddLambda([](UWorld*)
		{
			State().bLevelLoaded = true;
		});
		FCoreDelegates::OnEndFrame.AddStatic(&OnEndFrame);
		// The page shows its end card; 3 is the contract's crash code
#if WITH_ENGINE
		FCoreDelegates::OnEnginePreExit.AddLambda([]()
		{
			DispatchEvent("ue-exit", "code", GIsCriticalError ? 3.0 : 0.0);
		});
#endif
	});
}

void FWasmPageBridge::MarkReady()
{
	UE::WasmPage::FState& S = UE::WasmPage::State();
	if (S.bReady)
	{
		return;
	}
	S.bReady = true;
	// The line first: a page that reads the log lifts its cover on it, after the frame's own output
	UE::WasmPage::PrintLine("UE_RUN READY");
	UE::WasmPage::DispatchEvent("ue-ready");
}

bool FWasmPageBridge::IsReady()
{
	return UE::WasmPage::State().bReady;
}

void FWasmPageBridge::HoldReady(FName Reason)
{
	UE::WasmPage::State().Holds.Add(Reason);
}

void FWasmPageBridge::ReleaseReady(FName Reason)
{
	UE::WasmPage::State().Holds.Remove(Reason);
}

void FWasmPageBridge::ExpectGameReady()
{
	MAIN_THREAD_ASYNC_EM_ASM({ if (window.ue && window.ue.expectGameReady) { window.ue.expectGameReady(); } });
}

void FWasmPageBridge::MarkGameReady()
{
	UE::WasmPage::PrintLine("UE_RUN GAME_READY");
	UE::WasmPage::DispatchEvent("ue-game-ready");
}
