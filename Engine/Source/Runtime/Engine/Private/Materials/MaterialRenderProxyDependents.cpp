// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "Components/ComponentInterfaces.h"
#include "Components/PrimitiveComponent.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Engine/World.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialRenderProxyDependencies.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/LazySingleton.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "SceneInterface.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

CSV_DECLARE_CATEGORY_MODULE_EXTERN(RENDERASSETS_API, MaterialInstance);

namespace
{
// Components that baked a fallback proxy while a used instance was still proxy-less; consumed to dirty exactly them when that instance materializes.
struct FFallbackProxyDependents
{
	struct FDependentSet
	{
		TSet<TWeakObjectPtr<UPrimitiveComponent>> Components;
		int32 AddsSinceCompaction = 0;
	};

	/** Adds between compaction sweeps of a dependent set's stale weak pointers. */
	static constexpr int32 DependentCompactionInterval = 64;

	/** Transactionally safe: registration and the flush run on the game thread inside Verse transactions. The instance mutex nests inside this one. */
	UE::FTransactionallySafeMutex Mutex;
	TMap<TWeakObjectPtr<const UMaterialInstance>, FDependentSet> Map;
};

// Constructed in the open: the first use can be a closed transaction, and programs that stop before EndOfEngineInit skip the priming below.
static FFallbackProxyDependents& GetFallbackProxyDependents()
{
	FFallbackProxyDependents* Dependents = nullptr;
	UE_AUTORTFM_OPEN
	{
		Dependents = &TLazySingleton<FFallbackProxyDependents>::Get();
	};
	return *Dependents;
}

// The deferred work drain registers itself in RenderAssets.
static FDelayedAutoRegisterHelper GFallbackProxyDependentsPriming(EDelayedRegisterRunPhase::EndOfEngineInit, []
{
	// Constructed up front so no first use pays for it mid-frame.
	GetFallbackProxyDependents();
});
} // namespace

namespace UE::Materials::Private
{

// Registers the current baking context as a dependent of a proxy-less link handed out by a fallback fetch; the caller already raised the fallback flags under the instance mutex.
void RegisterFallbackProxyDependentImpl(const UE::MaterialInstance::FRenderProxyDependencyContext& Context, const UMaterialInstance& Instance)
{
	if (Context.ConstructingComponent)
	{
		// Registration needs the mutable component for the later MarkRenderStateDirty.
		UPrimitiveComponent* DependentComponent = const_cast<UPrimitiveComponent*>(Context.ConstructingComponent->GetUObject<UPrimitiveComponent>());
		if (!DependentComponent)
		{
			// Untrackable non-UObject primitive (FastGeo): materialize instead of handing out a fallback that could go stale.
			const_cast<UMaterialInstance&>(Instance).InitializeRenderProxy(UMaterialInstance::ERenderProxyInitMode::Immediate);
			return;
		}

		FFallbackProxyDependents& Dependents = GetFallbackProxyDependents();
		{
			UE::TUniqueLock Lock(Dependents.Mutex);
			// A destroyed instance never materializes, so an entry inserted after its purge would never be consumed.
			if (Instance.HasAnyFlags(RF_BeginDestroyed))
			{
				return;
			}
			// Materialization publishes under the instance mutex before the flush takes this lock, so a null re-read here (instance mutex nested inside)
			// guarantees the flush consumes this entry; a non-null one means it may already have run, so dirty the component through the drain instead.
			if (!Instance.GetInstanceRenderProxy())
			{
				FFallbackProxyDependents::FDependentSet& DependentSet = Dependents.Map.FindOrAdd(&Instance);
				// Amortized compaction so instances that never materialize do not accumulate dead component entries.
				if (++DependentSet.AddsSinceCompaction >= FFallbackProxyDependents::DependentCompactionInterval)
				{
					DependentSet.AddsSinceCompaction = 0;
					for (auto It = DependentSet.Components.CreateIterator(); It; ++It)
					{
						if (!It->IsValid())
						{
							It.RemoveCurrent();
						}
					}
				}
				DependentSet.Components.Add(DependentComponent);
				CSV_CUSTOM_STAT(MaterialInstance, FallbackRegistrations, 1, ECsvCustomStatOp::Accumulate);
				return;
			}
		}

		UObject* DirtyDependents[] = { DependentComponent };
		UE::MaterialInstance::QueueFallbackProxyDependentDirty(DirtyDependents);
	}
	else if (Context.BakingScene)
	{
		CSV_CUSTOM_STAT(MaterialInstance, FallbackRegistrations, 1, ECsvCustomStatOp::Accumulate);
		Context.BakingScene->AddMaterialFallbackProxyDependency(&Instance, Context.BakingPrimitive);
	}
}

void FlushComponentFallbackProxyDependentsImpl(UMaterialInstance& Instance)
{
	FFallbackProxyDependents& Dependents = GetFallbackProxyDependents();
	FFallbackProxyDependents::FDependentSet DependentSet;
	{
		UE::TUniqueLock Lock(Dependents.Mutex);
		Dependents.Map.RemoveAndCopyValue(&Instance, DependentSet);
	}

	TArray<UObject*, TInlineAllocator<8>> DeferredComponents;
	for (const TWeakObjectPtr<UPrimitiveComponent>& WeakComponent : DependentSet.Components)
	{
		if (UPrimitiveComponent* Component = WeakComponent.Get())
		{
			// Marking is illegal during the world's SendAllEndOfFrameUpdates and, with async render thread
			// updates, while the component's early update task is still in flight (bPostTickComponentUpdate
			// is already false then but marking would trip the race-condition Fatal); defer those to the
			// frame-start drain.
			UWorld* World = Component->GetWorld();
			if ((!World || !World->bPostTickComponentUpdate) && !Component->IsRenderStateUpdating())
			{
				CSV_CUSTOM_STAT(MaterialInstance, DependentsDirtied, 1, ECsvCustomStatOp::Accumulate);
				Component->MarkRenderStateDirty();
			}
			else
			{
				DeferredComponents.Add(Component);
			}
		}
	}
	if (DeferredComponents.Num() > 0)
	{
		UE::MaterialInstance::QueueFallbackProxyDependentDirty(DeferredComponents);
	}
}

void PurgeFallbackProxyDependentsImpl(const UMaterialInstance& Instance)
{
	FFallbackProxyDependents& Dependents = GetFallbackProxyDependents();
	UE::TUniqueLock Lock(Dependents.Mutex);
	Dependents.Map.Remove(&Instance);
}

// Frame start (the deferred work drain): SendAllEndOfFrameUpdates is not running, so marking is always legal.
void MarkFallbackProxyDependentDirtyImpl(UObject& Dependent)
{
	CastChecked<UPrimitiveComponent>(&Dependent)->MarkRenderStateDirty();
}

} // namespace UE::Materials::Private
