// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialRenderProxyDependencies.h"

#include "Async/TransactionallySafeMutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "MainLoopContext.h"
#include "MainLoopStep.h"
#include "Materials/IMaterialHost.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialRenderProxyDeferredWork.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DelayedAutoRegister.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/WeakObjectPtrTemplates.h"

CSV_DECLARE_CATEGORY_MODULE_EXTERN(RENDERASSETS_API, MaterialInstance);

namespace UE::MaterialInstance
{

namespace
{

// Work that arrived where it could not run (off the game thread, or while marking render state dirty was illegal), drained at frame start.
struct FDeferredRenderProxyWork
{
	// Transactionally safe: the queues are filled on the game thread inside Verse transactions.
	UE::FTransactionallySafeMutex Mutex;
	TArray<TWeakObjectPtr<UMaterialInstance>> PendingInitResources;
	TArray<TWeakObjectPtr<UMaterialInstance>> PendingDependentFlushes;
	TArray<TWeakObjectPtr<UObject>> PendingDirtyDependents;
};
FDeferredRenderProxyWork GDeferredWork;

// Game thread only.
uint64 GDrainCount = 0;

// Hooks the drain to the frame start of whichever host runs the frame: the engine loop and MainLoop's BeginFrame step both broadcast
// OnBeginFrame. Commandlets never broadcast it but do pump the core ticker, so the ticker drains when no frame start did since its last
// tick; a frame of either kind drains once. Registering twice hooks nothing twice, so every way a host can start it may.
class FDrainRegistration
{
public:
	static void Register()
	{
		if (BeginFrameHandle.IsValid())
		{
			return;
		}
		BeginFrameHandle = FCoreDelegates::OnBeginFrame.AddStatic(&DrainAtFrameStart);
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&DrainWithoutFrameStart));
	}

private:
	static void DrainAtFrameStart()
	{
		DrainDeferredRenderProxyWork();
		bDrainedAtFrameStart = true;
	}

	static bool DrainWithoutFrameStart(float)
	{
		if (!bDrainedAtFrameStart)
		{
			DrainDeferredRenderProxyWork();
		}
		bDrainedAtFrameStart = false;
		return true;
	}

	static inline FDelegateHandle BeginFrameHandle;
	static inline bool bDrainedAtFrameStart = false;
};

// A host with MainLoop steps registers the drain with them. Nothing loads this module by name, so the step registers without one.
UE::MainLoop::FAutoStep GDrainRegistrationStep({
	.Id = "RenderAssets.DeferredRenderProxyWork",
	.Function = [](UE::MainLoop::FContext&) { FDrainRegistration::Register(); },
}, nullptr);

// A host that runs the delayed registrations without MainLoop steps (Fuel) registers it at the end of engine init.
FDelayedAutoRegisterHelper GDrainDelayedRegistration(EDelayedRegisterRunPhase::EndOfEngineInit, []
{
	FDrainRegistration::Register();
});

} // namespace

void QueueFallbackProxyDependentDirty(TConstArrayView<UObject*> Dependents)
{
	UE::TUniqueLock Lock(GDeferredWork.Mutex);
	for (UObject* Dependent : Dependents)
	{
		GDeferredWork.PendingDirtyDependents.Add(Dependent);
	}
}

uint64 GetDeferredRenderProxyDrainCount()
{
	return GDrainCount;
}

void DrainDeferredRenderProxyWork()
{
	++GDrainCount;

	TArray<TWeakObjectPtr<UMaterialInstance>> PendingInitResources;
	TArray<TWeakObjectPtr<UMaterialInstance>> PendingDependentFlushes;
	TArray<TWeakObjectPtr<UObject>> PendingDirtyDependents;
	{
		UE::TUniqueLock Lock(GDeferredWork.Mutex);
		if (GDeferredWork.PendingInitResources.IsEmpty() && GDeferredWork.PendingDependentFlushes.IsEmpty() && GDeferredWork.PendingDirtyDependents.IsEmpty())
		{
			return;
		}
		PendingInitResources = MoveTemp(GDeferredWork.PendingInitResources);
		PendingDependentFlushes = MoveTemp(GDeferredWork.PendingDependentFlushes);
		PendingDirtyDependents = MoveTemp(GDeferredWork.PendingDirtyDependents);
	}

	for (const TWeakObjectPtr<UMaterialInstance>& WeakInstance : PendingInitResources)
	{
		if (UMaterialInstance* Instance = WeakInstance.Get())
		{
			Instance->FinishDeferredRenderProxyInitialization();
		}
	}

	for (const TWeakObjectPtr<UMaterialInstance>& WeakInstance : PendingDependentFlushes)
	{
		if (UMaterialInstance* Instance = WeakInstance.Get())
		{
			Instance->FlushFallbackProxyDependents();
		}
	}

	// Frame start: the world's end-of-frame updates are not running, so marking is always legal.
	for (const TWeakObjectPtr<UObject>& WeakDependent : PendingDirtyDependents)
	{
		if (UObject* Dependent = WeakDependent.Get())
		{
			CSV_CUSTOM_STAT(MaterialInstance, DependentsDirtied, 1, ECsvCustomStatOp::Accumulate);
			UE::Materials::GetMaterialHost().MarkFallbackProxyDependentDirty(*Dependent);
		}
	}
}

namespace Private
{

void QueueDeferredRenderProxyInitialization(UMaterialInstance& Instance)
{
	UE::TUniqueLock Lock(GDeferredWork.Mutex);
	GDeferredWork.PendingInitResources.Add(&Instance);
}

void QueueDeferredFallbackDependentFlush(UMaterialInstance& Instance)
{
	UE::TUniqueLock Lock(GDeferredWork.Mutex);
	GDeferredWork.PendingDependentFlushes.Add(&Instance);
}

} // namespace Private

} // namespace UE::MaterialInstance
