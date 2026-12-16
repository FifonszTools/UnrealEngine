// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ParticleSystem/ParticleSystemEntityComponentImpl.h"

#include "Entity.h"
#include "EntityComponentHitProxy.h"
#include "ExecutionManager.h"
#include "ParticleSystemEntityComponent.h"
#include "ParticleSystem/ParticleSystemEntitySceneComponentUtils.h"
#include "TransformEntityComponent.h"

#include "ContentStreaming.h"
#include "Async/ParallelFor.h"
#include "Containers/Map.h"
#include "CoreGlobals.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Tasks/Task.h"
#include "UObject/ObjectKey.h"
#include "Engine/TextureStreamingTypes.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "NiagaraComponentSettings.h"
#include "Misc/LargeWorldRenderPosition.h"
#include "NiagaraDataInterfaceArrayFloat.h"
#include "NiagaraDataInterfaceArrayFunctionLibrary.h"
#include "NiagaraEffectType.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraDataInterface.h"
#include "NiagaraSceneProxy.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "NiagaraSystemInstanceControllerAccess.h"
#include "NiagaraSystemRenderData.h"
#include "NiagaraWorldManager.h"
#include "ObjectCacheEventSink.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "Streaming/SimpleStreamableAssetManager.h"

namespace ParticleSystemEntityComponentPrivate
{
	/** How often bounds are shrunk back to what the simulation needs. Matches UNiagaraComponent's default. */
	static constexpr float MaxTimeBeforeForceUpdateTransform = 5.0f;

	/**
	 * A debugging switch for isolating scalability, not a shipping gate. Toggling it off does not unregister
	 * anything already registered; an effect leaves the manager on its next deactivate.
	 */
	static bool GDirectSimulationScalability = true;
	static FAutoConsoleVariableRef CVarDirectSimulationScalability(
		TEXT("SceneGraph.ParticleSystem.DirectSimulationScalability"),
		GDirectSimulationScalability,
		TEXT("Whether a directly hosted particle_system_component registers with the Niagara scalability manager."),
		ECVF_Default);

	/**
	 * Mirrors UNiagaraComponent's test, whose fx.Niagara.AllowAlwaysRender variable is private to NiagaraComponent.cpp. There
	 * is no distance cull to opt out of: that comes from a component's cached max draw distance, which is never set here.
	 */
	static bool ShouldAlwaysRender(const UNiagaraSystem* Asset)
	{
		if (Asset == nullptr || !Asset->bAlwaysRender)
		{
			return false;
		}
		static const IConsoleVariable* AllowAlwaysRender = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.Niagara.AllowAlwaysRender"));
		return AllowAlwaysRender == nullptr || AllowAlwaysRender->GetBool();
	}

	/** Mirrors UNiagaraComponent::IsWorldReadyToRun, which is not reachable from here. */
	static bool IsWorldReadyToRun(UWorld* World)
	{
		return World != nullptr
			&& FNiagaraGpuComputeDispatchInterface::Get(World) != nullptr
			&& FNiagaraWorldManager::Get(World) != nullptr;
	}

	static int32 GDeferRenderDynamicData = 2;
	static FAutoConsoleVariableRef CVarDeferRenderDynamicData(
		TEXT("SceneGraph.ParticleSystem.DeferRenderDynamicData"),
		GDeferRenderDynamicData,
		TEXT("When a directly hosted particle_system_component sends its per frame render data.\n")
		TEXT("  0: Inside Niagara's game thread finalize, one effect at a time.\n")
		TEXT("  1: Queued to the world's end of frame and sent on worker threads, as UNiagaraComponent does.\n")
		TEXT("  2: As 1, but sent from an async task the game thread does not wait for until the next world tick starts.\n")
		TEXT("     A flush made during the world tick still uses 1. (default)"),
		ECVF_Default);
}

/**
 * Per world list of direct hosts that send render dynamic data, flushed just before the world's own end of frame
 * component updates. A host that sent stays in it, so the next flush finalizes its instance before reading it (see
 * FinalizeQueuedInstances); one that had nothing to send leaves. Game thread only, apart from the parallel send inside Flush.
 */
struct FParticleSystemRenderDynamicDataQueue
{
	static void Enqueue(FParticleSystemEntityComponentImpl& Impl, UWorld& World)
	{
		check(IsInGameThread());

		if (!OnPreSendAllEndOfFrameUpdatesHandle.IsValid())
		{
			OnPreSendAllEndOfFrameUpdatesHandle = FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.AddStatic(&FParticleSystemRenderDynamicDataQueue::Flush);
			FWorldDelegates::OnWorldTickStart.AddStatic(&FParticleSystemRenderDynamicDataQueue::OnWorldTickStart);
			FWorldDelegates::OnWorldCleanup.AddStatic(&FParticleSystemRenderDynamicDataQueue::OnWorldCleanup);
		}

		PendingByWorld.FindOrAdd(TObjectKey<UWorld>(&World)).Add(&Impl);
	}

	/**
	 * Joins the async sends. They read the instance's simulation data and the scene proxy, so anything that ticks, resets,
	 * pauses or completes the simulation, destroys the proxy or releases the controller must come after this. The world
	 * tick start joins them, but the game thread can reach those between the end of frame flush and the next tick.
	 */
	static void WaitForInFlightSends()
	{
		check(IsInGameThread());

		if (!InFlightSends.IsEmpty())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends);
			UE::Tasks::Wait(InFlightSends);
			InFlightSends.Reset();
		}
	}

	/** Searches every world: by the time a host is torn down it may no longer be able to name the world it queued in. */
	static void Remove(FParticleSystemEntityComponentImpl& Impl)
	{
		check(IsInGameThread());

		for (TPair<TObjectKey<UWorld>, TArray<FParticleSystemEntityComponentImpl*>>& Pair : PendingByWorld)
		{
			if (Pair.Value.RemoveSingleSwap(&Impl, EAllowShrinking::No) > 0)
			{
				return;
			}
		}
	}

	static void Flush(UWorld* World)
	{
		const TObjectKey<UWorld> WorldKey(World);
		if (!PendingByWorld.Contains(WorldKey))
		{
			return;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(FParticleSystemRenderDynamicDataQueue::Flush);

		// Before the sends are picked, as finalizing is what marks a late instance dirty, and a completion while finalizing
		// takes its host out of the entry.
		FinalizeQueuedInstances(WorldKey);

		TArray<FParticleSystemEntityComponentImpl*>* Queued = PendingByWorld.Find(WorldKey);
		if (Queued == nullptr)
		{
			return;
		}

		// Sends only hosts that ticked since their last send, as UNiagaraComponent only sends when marked dirty. A host stays
		// queued while it keeps ticking, for the next flush to finalize. Only the end of frame flush lets one go, and only if
		// it did not tick this frame: a mid-tick flush (scene capture) can run before the host's tick, or send it early.
		// Flags are written before going wide so the workers only read them.
		const bool bReleaseIdleHosts = !World->bInTick;
		TArray<FParticleSystemEntityComponentImpl*> Pending;
		Pending.Reserve(Queued->Num());
		Queued->RemoveAllSwap([&Pending, bReleaseIdleHosts](FParticleSystemEntityComponentImpl* Impl)
			{
				if (Impl->bRenderDynamicDataDirty)
				{
					Impl->bRenderDynamicDataDirty = false;
					Pending.Add(Impl);
				}
				if (bReleaseIdleHosts && Impl->LastPostTickFrame != GFrameCounter)
				{
					Impl->bRenderDynamicDataQueued = false;
					return true;
				}
				return false;
			}, EAllowShrinking::No);

		if (Queued->IsEmpty())
		{
			PendingByWorld.Remove(WorldKey);
		}

		if (Pending.IsEmpty())
		{
			return;
		}

		// Only outside the world tick. A flush can also come from mid-tick SendAllEndOfFrameUpdates calls (scene capture,
		// reflection capture), and the rest of that tick would then simulate, reset or complete these instances while the
		// task still reads them; the next join is not until the following tick starts. Those flushes take the blocking path.
		if (ParticleSystemEntityComponentPrivate::GDeferRenderDynamicData >= 2 && !World->bInTick)
		{
			LaunchAsyncSends(Pending);
			return;
		}

		// Same shape as UWorld::SendAllEndOfFrameUpdatesInternal: each task records into its own command list, so the
		// ENQUEUE_RENDER_COMMAND inside the send is legal off the game thread.
		const EParallelForFlags ParallelForFlags = EParallelForFlags::Unbalanced;
		FRenderCommandList* RootRenderCommandList = FRenderCommandList::Create(ERenderCommandListFlags::CloseOnSubmit);
		FRenderCommandList::FRecordScope RecordScope(RootRenderCommandList, FRenderCommandList::EStopRecordingAction::Submit);
		FRenderCommandList::FParallelForContext ParallelForContext(RootRenderCommandList, Pending.Num(), 1, ParallelForFlags);

		ParallelForWithExistingTaskContext(TEXT("ParticleSystemSendRenderDynamicData"), ParallelForContext.GetCommandLists(), Pending.Num(), 1,
			[&Pending](FRenderCommandList* RenderCommandList, int32 Index)
			{
				FTaskTagScope TaskTagScope(ETaskTag::EParallelGameThread);
				FRenderCommandList::FRecordScope TaskRecordScope(RenderCommandList);
				Pending[Index]->SendRenderDynamicData();
			},
			ParallelForFlags);
	}

private:
	/**
	 * Finishes the concurrent tick of each queued instance, so this flush does not read one mid simulation and sends the
	 * frame it just simulated. That is what keeps a host whose finalize would otherwise land after this flush current:
	 * Niagara's end of frame wait under fx.Niagara.SystemSimulation.TickTaskAllowFrameOverlap runs after this handler on
	 * the same delegate, so it would only queue the host for the next flush. A host stays queued while it keeps sending,
	 * so this covers every frame after its first; only an instance that was not queued yet (it has just started, or
	 * stopped sending for a frame) misses that frame's send.
	 */
	static void FinalizeQueuedInstances(const TObjectKey<UWorld>& WorldKey)
	{
		// Copied because finalizing can complete an instance, which removes its host from the queue; the flag says whether
		// it is still in it.
		const TArray<FParticleSystemEntityComponentImpl*> Queued = PendingByWorld.FindChecked(WorldKey);
		for (FParticleSystemEntityComponentImpl* Impl : Queued)
		{
			if (Impl->bRenderDynamicDataQueued && Impl->SystemInstanceController.IsValid())
			{
				if (FNiagaraSystemInstance* SystemInstance = Impl->SystemInstanceController->GetSystemInstance_Unsafe())
				{
					SystemInstance->WaitForConcurrentTickAndFinalize();
				}
			}
		}
	}

	struct FSendTarget
	{
		FNiagaraSystemInstanceControllerPtr Controller;
		FNiagaraSceneProxy* SceneProxy = nullptr;
	};

	/**
	 * The game thread keeps running while these sends do, so they work from a snapshot taken here rather than reading
	 * the hosts, whose flags share bitfields the game thread may write. The task's command list is submitted now, so
	 * the render thread sees the sends at the point it would have for a blocking flush.
	 */
	static void LaunchAsyncSends(TConstArrayView<FParticleSystemEntityComponentImpl*> Pending)
	{
		TArray<FSendTarget> Targets;
		Targets.Reserve(Pending.Num());
		for (FParticleSystemEntityComponentImpl* Impl : Pending)
		{
			FNiagaraSceneProxy* NiagaraProxy = static_cast<FNiagaraSceneProxy*>(Impl->PrimitiveSceneData.SceneProxy);
			if (Impl->bRenderStateCreated && Impl->SystemInstanceController.IsValid() && NiagaraProxy != nullptr)
			{
				Targets.Add({ Impl->SystemInstanceController, NiagaraProxy });
			}
		}

		if (Targets.IsEmpty())
		{
			return;
		}

		FRenderCommandList* TaskRenderCommandList = FRenderCommandList::Create();

		InFlightSends.Emplace(UE::Tasks::Launch(UE_SOURCE_LOCATION,
			[Targets = MoveTemp(Targets), TaskRenderCommandList]
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(FParticleSystemRenderDynamicDataQueue::AsyncSends);

				const EParallelForFlags ParallelForFlags = EParallelForFlags::Unbalanced;
				FRenderCommandList::FRecordScope RecordScope(TaskRenderCommandList, FRenderCommandList::EStopRecordingAction::Close);
				FRenderCommandList::FParallelForContext ParallelForContext(TaskRenderCommandList, Targets.Num(), 1, ParallelForFlags);

				ParallelForWithExistingTaskContext(TEXT("ParticleSystemSendRenderDynamicDataAsync"), ParallelForContext.GetCommandLists(), Targets.Num(), 1,
					[&Targets](FRenderCommandList* RenderCommandList, int32 Index)
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(FParticleSystemEntityComponentImpl::SendRenderDynamicData);
						FTaskTagScope TaskTagScope(ETaskTag::EParallelGameThread);
						FRenderCommandList::FRecordScope TaskRecordScope(RenderCommandList);
						const FSendTarget& Target = Targets[Index];
						FNiagaraSystemInstanceControllerAccess::SendRenderDynamicData(*Target.Controller, *Target.SceneProxy);
					},
					ParallelForFlags);
			},
			UE::Tasks::ETaskPriority::High));

		FRenderCommandDispatcher::Submit(TaskRenderCommandList);
	}

	static void OnWorldTickStart(UWorld* World, ELevelTick TickType, float DeltaSeconds)
	{
		WaitForInFlightSends();
	}

	static void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
	{
		WaitForInFlightSends();

		TArray<FParticleSystemEntityComponentImpl*> Dropped;
		if (PendingByWorld.RemoveAndCopyValue(TObjectKey<UWorld>(World), Dropped))
		{
			// Otherwise they would never queue again.
			for (FParticleSystemEntityComponentImpl* Impl : Dropped)
			{
				Impl->bRenderDynamicDataQueued = false;
				Impl->bRenderDynamicDataDirty = false;
			}
		}
	}

	static inline TMap<TObjectKey<UWorld>, TArray<FParticleSystemEntityComponentImpl*>> PendingByWorld;
	static inline TArray<UE::Tasks::FTask> InFlightSends;
	static inline FDelegateHandle OnPreSendAllEndOfFrameUpdatesHandle;
};

void FParticleSystemEntityComponentImpl::CopyParametersFromAsset()
{
	if (Asset == nullptr)
	{
		return;
	}

	// Mirrors UNiagaraComponent::CopyParametersFromAsset, minus the override merge a fresh implementation has
	// nothing to preserve for. Without it the store starts empty: data interfaces are never created, so array
	// parameters have nothing to resolve against, and a scalar typed by its first write registers a position as a
	// vector3 and skips the LWC rebase.
	const FNiagaraUserRedirectionParameterStore& AssetExposedParameters = Asset->GetExposedParameters();
	OverrideParameters = AssetExposedParameters;
	OverrideParameters.SetOwner(Owner);

	// Data interfaces are unique per owner; sharing the asset's copy would have every instance of this system
	// writing over the same arrays.
	const EObjectFlags DataInterfaceObjectFlags = UNiagaraDataInterface::BuildObjectFlagsForOwner(Owner, RF_Transient);

	for (int32 i = 0; i < AssetExposedParameters.GetDataInterfaces().Num(); ++i)
	{
		UNiagaraDataInterface* AssetDataInterface = AssetExposedParameters.GetDataInterface(i);
		if (AssetDataInterface == nullptr)
		{
			const FNiagaraVariableBase* DIVariable = AssetExposedParameters.FindVariableFromDataInterfaceIndex(i);
			UE_LOGF(LogParticleSystemEntity, Error,
				"Null data interface found for Variable(%ls) System(%ls); it will not run.",
				DIVariable ? *DIVariable->GetName().ToString() : TEXT("Unknown"),
				*GetNameSafe(Asset));
			continue;
		}

		UNiagaraDataInterface* OverrideDataInterface = NewObject<UNiagaraDataInterface>(Owner, AssetDataInterface->GetClass(), NAME_None, DataInterfaceObjectFlags);
		AssetDataInterface->CopyTo(OverrideDataInterface);
		OverrideParameters.SetDataInterface(OverrideDataInterface, i);
	}
}

FParticleSystemEntityComponentImpl::~FParticleSystemEntityComponentImpl()
{
	CancelPendingRenderDynamicData();

	// Shutdown is meant to arrive through the owner's DestroyImplementationSafely, which keeps this memory alive until
	// the render thread is done with it. Reaching the destructor with state left is a bug in the owner's teardown, but
	// tearing down here anyway is still better than leaving the raw instance bindings pointing at freed memory. The
	// owner frees its implementation in FinishDestroy at the latest, so Owner is still whole here. Asset is in the test
	// because Shutdown is the only thing that clears it: an implementation that was never activated has no controller,
	// but in the editor it still has a raw binding on the asset's exposed parameters.
	if (!ensureMsgf(!SystemInstanceController.IsValid() && !bRenderStateCreated && Asset == nullptr,
		TEXT("particle_system_component implementation destroyed without Shutdown; the render thread may still be reading it.")))
	{
		const bool bHadRenderState = bRenderStateCreated;
		Shutdown();

		// There is no deferring the free from here, so drain the primitive removal Shutdown just enqueued.
		if (bHadRenderState)
		{
			FlushRenderingCommands();
		}
	}
}

void FParticleSystemEntityComponentImpl::Initialize()
{
	Asset = GetOwnerNiagaraSystem();

	// Has to run before anything writes a parameter, so the store knows each name's declared type.
	CopyParametersFromAsset();

#if WITH_EDITOR
	// As UNiagaraComponent does: the copy above is only good until the asset's user parameters are next edited. Raw is
	// safe: removed in Shutdown, which the destructor's fallback also comes through.
	if (Asset != nullptr)
	{
		AssetExposedParametersChangedHandle = Asset->GetExposedParameters().AddOnChangedHandler(
			FNiagaraParameterStore::FOnChanged::FDelegate::CreateRaw(this, &FParticleSystemEntityComponentImpl::OnAssetExposedParametersChanged));
	}
#endif

	if (TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform())
	{
		WorldTransform = *OwnerTransform;
	}

	// The store outlives any individual instance, so seeding it now means the values survive the first activation.
	verse::particle_system_component_private::SetParametersFromVerseProperties(*this, Owner);
}

void FParticleSystemEntityComponentImpl::RebuildAfterUpdateContextReset()
{
	// Reached for a live instance an update context gathered, or after a destroy request dropped one that was playing.
	// Only an effect nothing has stopped or restarted since comes back. The simulation it was built against is gone by
	// now, so the instance is thrown away rather than reset, and the effect restarted.
	const bool bShouldRestart = bActive || bRestartOnRebuildRequest;
	SetRestartOnRebuildRequest(false);
	if (!bShouldRestart)
	{
		return;
	}

	EndPendingActivation();
	DestroySystemInstance();
	ActivateInternal(/*bReset*/ true, /*bIsScalabilityCull*/ false);
}

void FParticleSystemEntityComponentImpl::DestroyInstanceOnRequest()
{
	// No reactivation, unlike RebuildAfterUpdateContextReset. The caller is about to change what this effect was built
	// from, so the effect stops here; it is rebuilt on the next genuine activation, which the revision compare in
	// ActivateInternal forces, or by a rebuild request that follows if it was playing. Still being registered with the
	// scalability manager counts as playing, as UNiagaraComponent::IsActiveForUpdateContext counts it, which covers an
	// effect the manager culled. A restart already pending counts too: OnSystemComplete arms one for an effect whose
	// system completed on its own while playing - with every emitter disabled, say. So does an activation still waiting
	// for the asset to finish compiling, which EndPendingActivation cancels. Read before DestroySystemInstance unregisters it.
	const bool bWasActive = bActive || bAwaitingActivation || bRestartOnRebuildRequest || IsRegisteredWithScalabilityManager();
	EndPendingActivation();
	DestroySystemInstance();
	SetRestartOnRebuildRequest(bWasActive);
}

void FParticleSystemEntityComponentImpl::Shutdown()
{
	SetRestartOnRebuildRequest(false);
	EndPendingActivation();
	DestroySystemInstance();
#if WITH_DEV_AUTOMATION_TESTS
	bDebugFinishing = false;
#endif

#if WITH_EDITOR
	if (Asset != nullptr && AssetExposedParametersChangedHandle.IsValid())
	{
		Asset->GetExposedParameters().RemoveOnChangedHandler(AssetExposedParametersChangedHandle);
	}
	AssetExposedParametersChangedHandle.Reset();
#endif

	Asset = nullptr;
}

bool FParticleSystemEntityComponentImpl::IsInitialized() const
{
	// The controller is not created until Activate, so it cannot be part of this answer.
	return Asset != nullptr;
}

TOptional<FTransform> FParticleSystemEntityComponentImpl::GetDebugWorldTransform() const
{
	// Kept whether or not an instance exists, which without a renderer it never does.
	return IsInitialized() ? TOptional<FTransform>(WorldTransform) : NullOpt;
}

EParticleSystemHostActivity FParticleSystemEntityComponentImpl::GetDebugActivity() const
{
	// Waiting on a compile still counts as playing: the effect starts once the asset is ready.
	if (bActive || bAwaitingActivation)
	{
		return EParticleSystemHostActivity::Playing;
	}

	bool bInstanceFinishing = SystemInstanceController.IsValid() && !SystemInstanceController->IsComplete();
#if WITH_DEV_AUTOMATION_TESTS
	bInstanceFinishing |= bDebugFinishing;
#endif
	return bInstanceFinishing ? EParticleSystemHostActivity::Finishing : EParticleSystemHostActivity::Stopped;
}

void FParticleSystemEntityComponentImpl::SetWorldTransform(const FTransform& InTransform)
{
	// The component calls this before physics and again in the EndFrame window. If nothing moved in between, the
	// instance and the scene already have this transform, or OnPostTick still has a dirty one to push.
	if (!bRenderTransformDirty && InTransform.Equals(WorldTransform, 0.0))
	{
		return;
	}

	// The EndFrame window can run after this frame's render data flush launched its async sends, and those read the
	// instance's owner transform (local space lights and decals). Before physics they were already joined at tick start.
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	WorldTransform = InTransform;
	bRenderTransformDirty = true;

	// Pushed now whenever OnPostTick won't get to it this frame: a paused instance does not tick, a culled effect left on
	// screen still has to follow its entity, and a transform written after the instance's post tick (physics driven, via
	// the EndFrame window) would otherwise render a frame behind the entity's meshes.
	if (bPausedByScalability || bIsCulledByScalability || LastPostTickFrame == GFrameCounter)
	{
		UpdatePrimitiveTransform();
	}

	if (SystemInstanceController.IsValid())
	{
		if (FNiagaraSystemInstance* SystemInstance = SystemInstanceController->GetSystemInstance_Unsafe())
		{
			// Absolute world space. The instance rebases this against its LWC tile every tick.
			SystemInstance->ApplyOverrideOwnerWorldTransform(WorldTransform);

			// No ApplyOverrideOwnerWorldVelocity: it is only read on the first tick. See CreateSystemInstance.
		}
	}
}

bool FParticleSystemEntityComponentImpl::WantsWorldTransform() const
{
#if WITH_DEV_AUTOMATION_TESTS
	if (bDebugFinishing)
	{
		return true;
	}
#endif

	// Registered covers an effect the scalability manager culled, which it wakes by where it is.
	return bActive || bAwaitingActivation || bRestartOnRebuildRequest || bFinishing || IsRegisteredWithScalabilityManager();
}

bool FParticleSystemEntityComponentImpl::CreateSystemInstance()
{
	if (SystemInstanceController.IsValid())
	{
		return false;
	}

	UWorld* World = Owner->GetWorld();
	if (World == nullptr || Asset == nullptr)
	{
		return false;
	}

	// A new instance means a new LWC tile, so any position user parameters have to resolve again.
	OverrideParameters.MarkParametersDirty();

	// PostReachabilityAnalysis only reaches stores it can find through a live instance, and this store outlives every
	// instance built from it, so a reference nulled while we were stopped is caught here.
	OverrideParameters.MarkUObjectsDirty();

	// UseComponentTickGroup is meaningless without a component and silently degrades to ticking first, so post
	// physics maps to the last group instead.
	const ENiagaraTickBehavior TickBehavior = GetOwnerTickPostPhysics()
		? ENiagaraTickBehavior::ForceTickLast
		: ENiagaraTickBehavior::UsePrereqs;

	SystemInstanceController = FNiagaraSystemInstanceControllerAccess::Create();
	const bool bInitialized = FNiagaraSystemInstanceControllerAccess::Initialize(
		*SystemInstanceController,
		*World,
		*Asset,
		OverrideParameters,
		WorldTransform,	// Absolute world space; the instance resolves its LWC tile and runs warmup from it.
		FVector::ZeroVector,	// See the TODO below.
		TickBehavior,
		[OwnerComponent = Owner]() -> INiagaraSceneComponentUtils* { return new verse::FNiagaraEntitySceneComponentUtils(OwnerComponent); });

	// Only refused for a controller that already holds an instance, and this one was just created.
	if (!ensure(bInitialized))
	{
		SystemInstanceController.Reset();
		return false;
	}

	// Solo instances are driven by their owner's tick and this implementation has none, so fail loudly rather
	// than sit at age zero forever.
	if (SystemInstanceController->IsSolo())
	{
		UE_LOGF(LogParticleSystemEntity, Error,
			"Niagara system %ls requires solo ticking, which a directly hosted particle_system_component cannot drive. No simulation will run.",
			*GetNameSafe(Asset));

		DestroySystemInstance();
		return false;
	}

	// Bound raw because this is not a UObject, so there is no weak-pointer net: DestroySystemInstance has to unbind
	// by hand before releasing the controller. See UnbindSystemInstanceDelegates.
	SystemInstanceController->SetOnComplete(
		FNiagaraSystemInstance::FOnComplete::CreateRaw(this, &FParticleSystemEntityComponentImpl::OnSystemComplete));

	// Drives everything the renderer needs. There is no component end of frame update to hang it off.
	SystemInstanceController->SetOnPostTick(
		FNiagaraSystemInstance::FOnPostTick::CreateRaw(this, &FParticleSystemEntityComponentImpl::OnPostTick));

	SystemInstanceController->SetOnMaterialsUpdated(
		FNiagaraSystemInstanceController::FOnMaterialsUpdated::CreateRaw(this, &FParticleSystemEntityComponentImpl::MarkRenderStateDirty));

	// Not raw, unlike the bindings above and OnRenderStateDirty below: the context copies this and fires it after
	// committing, and this object can be freed inside that window. Resolved from the owner at fire time, which can also have replaced it by then.
	SystemInstanceController->SetOnUpdateContextReset(
		FNiagaraOnUpdateContextReset::CreateWeakLambda(Owner,
			[OwnerComponent = Owner]()
			{
				if (FParticleSystemEntityComponentBaseImpl* CurrentImplementation = GetCurrentImplementation(*OwnerComponent))
				{
					CurrentImplementation->RebuildAfterUpdateContextReset();
				}
			}));

	SystemInstanceController->SetOnDestroyInstanceRequest(
		FNiagaraOnDestroyInstanceRequest::CreateWeakLambda(Owner,
			[OwnerComponent = Owner]()
			{
				if (FParticleSystemEntityComponentBaseImpl* CurrentImplementation = GetCurrentImplementation(*OwnerComponent))
				{
					CurrentImplementation->DestroyInstanceOnRequest();
				}
			}));

	if (FNiagaraSystemInstance* SystemInstance = SystemInstanceController->GetSystemInstance_Unsafe())
	{
		//-TODO: Pass the entity's velocity as Initialize's InitialOwnerWorldVelocity so a bInitialOwnerVelocityFromActor system
		// spawned on something already moving does not start at rest for a frame. Blocked on SceneGraph having no general entity velocity.

		// The instance normally reaches its attach component to invalidate render state after a reinit or a data
		// interface swap. With no component it has to tell us instead.
		SystemInstance->SetOnRenderStateDirty(
			FNiagaraSystemInstance::FOnRenderStateDirty::CreateRaw(this, &FParticleSystemEntityComponentImpl::MarkRenderStateDirty));
	}

	return true;
}

void FParticleSystemEntityComponentImpl::UnbindSystemInstanceDelegates()
{
	// The raw bindings that live on the instance, which outlives both the controller and this object in the world
	// manager's deferred deletion queue. Release (DeallocateSystemInstance) unbinds them too, and the instance's
	// destructor drops OnRenderStateDirty before it could fire; cleared here as well so nothing depends on that.
	// OnMaterialsUpdated is on the controller, which Release clears.
	//
	// OnUpdateContextReset and OnDestroyInstanceRequest are left bound; they are weak on the owner.
	if (FNiagaraSystemInstance* SystemInstance = SystemInstanceController->GetSystemInstance_Unsafe())
	{
		SystemInstance->SetOnComplete(FNiagaraSystemInstance::FOnComplete());
		SystemInstance->SetOnPostTick(FNiagaraSystemInstance::FOnPostTick());
		SystemInstance->SetOnRenderStateDirty(FNiagaraSystemInstance::FOnRenderStateDirty());
	}
}

void FParticleSystemEntityComponentImpl::DestroySystemInstance()
{
	bActive = false;
	bFinishing = false;
	bPausedByScalability = false;

	// The proxy holds a reference to the controller, so the primitive has to go first.
	DestroyRenderState();
	CurrLocalBounds.Init();

	if (!SystemInstanceController.IsValid())
	{
		return;
	}

	// Before Release: once the controller has handed the instance away there is no route back to it, and the manager
	// would keep a pointer to a deleted one.
	UnregisterWithScalabilityManager();

	// Release asserts unless the instance is complete.
	SystemInstanceController->Deactivate(true);

	if (SystemInstanceController.IsValid())
	{
		// After Deactivate so its OnComplete still reaches us, before Release hands the instance away.
		UnbindSystemInstanceDelegates();

		FNiagaraSystemInstanceControllerAccess::Release(*SystemInstanceController);
		SystemInstanceController.Reset();
	}
}

void FParticleSystemEntityComponentImpl::Activate(bool bReset)
{
	// Genuine activate from the owner. The manager's own activations come through ScalabilityActivate.
	ActivateInternal(bReset, /*bIsScalabilityCull*/ false);
}

void FParticleSystemEntityComponentImpl::ActivateInternal(bool bReset, bool bIsScalabilityCull)
{
	// Activation resets or completes an existing instance.
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	// The entity could have moved while the effect was idle. See WantsWorldTransform.
	if (TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform())
	{
		SetWorldTransform(*OwnerTransform);
	}

	// Any activation decides the effect's state; a rebuild request still pending from a destroy must not repeat it.
	SetRestartOnRebuildRequest(false);
#if WITH_DEV_AUTOMATION_TESTS
	bDebugFinishing = false;
#endif

	// None of these clear up by waiting, so a retry still pending would otherwise poll every update until Deactivate.
	UWorld* World = Owner->GetWorld();
	if (Asset == nullptr
		|| !FApp::CanEverRender() || World == nullptr || World->IsNetMode(NM_DedicatedServer) || World->bIsTearingDown
		|| !FNiagaraComponentSettings::IsSystemAllowedToRun(Asset))
	{
		EndPendingActivation();
		return;
	}

#if WITH_EDITOR
	// In the editor a freshly loaded system is routinely still compiling when its entity is added to the scene,
	// and nothing else drives the compiler forward on our behalf.
	if (Asset->HasOutstandingCompilationRequests(true))
	{
		if (GIsAutomationTesting)
		{
			Asset->WaitForCompilationComplete(true);
		}
		Asset->PollForCompilationComplete();
	}
#endif // WITH_EDITOR

	if (!Asset->IsReadyToRun() || !ParticleSystemEntityComponentPrivate::IsWorldReadyToRun(World))
	{
		// Unlike UNiagaraComponent there is no component tick to come back and try again.
		BeginPendingActivation(bReset);
		return;
	}

	EndPendingActivation();

#if WITH_EDITOR
	// An edit can give the asset requirements this host cannot meet, and from then on only a proxy actor can host it.
	// IsReadyToRun above means the requirements are the compiled ones. Checked with the owner's external requirements
	// folded in, the same set CreateImplementation chose this host against.
	if (!EnumHasAllFlags(OwnerCapabilities, GetOwnerHostRuntimeRequirements(*Asset)))
	{
		DestroySystemInstance();
		// Kept pending so the activation still happens if the requirements change back before the owner replaces this
		// host: a recreate that keeps the host in place does not activate it.
		BeginPendingActivation(bReset);
		RequestOwnerRecreateImplementation(/*bActivate*/ true);
		return;
	}
#endif // WITH_EDITOR

	// The asset can be swapped underneath us, and DestroySystemInstance unregisters, which is what a swap needs.
	//
	// The second condition is how this host survives its asset changing while stopped: FNiagaraSystemUpdateContext
	// rebuilds every UNiagaraComponent running the system, but has nothing here to find, so the staleness is noticed
	// on the way back in rather than pushed at us.
	if (SystemInstanceController.IsValid()
		&& (SystemInstanceController->GetSystem() != Asset || FNiagaraSystemInstanceControllerAccess::IsBuiltAgainstStaleSystem(*SystemInstanceController)))
	{
		DestroySystemInstance();
	}

	if (bReset)
	{
		// A reset starts the effect over, so it is re-evaluated rather than inheriting the previous verdict.
		UnregisterWithScalabilityManager();

		// Bounds grown by the previous run would otherwise be kept until the next forced update.
		CurrLocalBounds.Init();
		TimeSinceForceUpdateTransform = 0.0f;
	}

	// A genuine activate must not fight the manager. If we are still registered and culled then the manager is
	// holding this effect down deliberately, and waking it is its call, not the owner's.
	if (!bIsScalabilityCull && bIsCulledByScalability && IsRegisteredWithScalabilityManager())
	{
		return;
	}

	if (!Asset->IsAllowedByScalability())
	{
		// Completes, as UNiagaraComponent does here. A reset has just unregistered us, so an instance left running would
		// keep playing with nothing able to cull it.
		DeactivateImmediateInternal(/*bIsScalabilityCull*/ false);
		return;
	}

	bIsCulledByScalability = false;

	// Clears any pause the manager applied. There is no user facing pause on this host to restore instead.
	SetPausedInternal(false, false);

	// Before pre-culling, not after. The default of -1000 reads as "never rendered", so an effect that has not been
	// seen by the render thread yet would be visibility culled on the very frame it spawns.
	PrimitiveSceneData.SetLastRenderTime(static_cast<float>(World->GetTimeSeconds()));

	if (ShouldPreCull())
	{
		// Culled, not finished, so OnSystemComplete must not take it for a completion while playing.
		bActive = false;

		// A reset of a running effect gets here with its instance still live, which would keep simulating with no proxy.
		if (SystemInstanceController.IsValid() && !SystemInstanceController->IsComplete())
		{
			SystemInstanceController->Deactivate(true);
		}
		OnSystemComplete(true);
		return;
	}

	FNiagaraSystemInstance::EResetMode ResetMode = FNiagaraSystemInstance::EResetMode::ResetSystem;
	if (CreateSystemInstance())
	{
		ResetMode = FNiagaraSystemInstance::EResetMode::None;	// Creating the instance already reinitialized it.
	}

	if (!SystemInstanceController.IsValid())
	{
		return;
	}

	bActive = true;
	bFinishing = false;

	// Seeded now rather than at the first post tick, so a fresh effect does not read as "never rendered".
	PushHostStateToInstance();

	// After the instance exists: the manager tracks instances, so there is nothing to register before this point.
	RegisterWithScalabilityManager();

	CreateRenderStateInternal();

	// Completes straight away for a system with nothing to run (every emitter disabled, say).
	SystemInstanceController->Activate(ResetMode);

	if (SystemInstanceController.IsValid() && SystemInstanceController->IsComplete())
	{
		OnSystemComplete(true);
	}
}

void FParticleSystemEntityComponentImpl::BeginPendingActivation(bool bReset)
{
	bAwaitingActivation = true;
	bActivateShouldResetWhenReady = bReset;

	if (!PendingActivationConnector.IsConnected())
	{
		// Raw capture is safe because EndPendingActivation unregisters before teardown, and FUpdateConnector
		// ensures if it does not.
		PendingActivationConnector = FExecutionManager::Get().RegisterFunction(
			[this](float DeltaTime) { TickPendingActivation(DeltaTime); },
			FUpdateDependencies());
	}
}

void FParticleSystemEntityComponentImpl::EndPendingActivation()
{
	bAwaitingActivation = false;

	// The connector asserts on destruction if it is still connected, so this has to run before teardown.
	if (PendingActivationConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(PendingActivationConnector);
	}
}

void FParticleSystemEntityComponentImpl::SetRestartOnRebuildRequest(bool bInRestartOnRebuildRequest)
{
	bRestartOnRebuildRequest = bInRestartOnRebuildRequest;

#if WITH_EDITOR
	if (UNiagaraSystem* SubscribedSystem = OnAssetCompiledSystem.Get())
	{
		SubscribedSystem->OnSystemCompiled().Remove(OnAssetCompiledHandle);
	}
	OnAssetCompiledHandle.Reset();
	OnAssetCompiledSystem.Reset();

	// Raw is safe: cleared here before teardown, as Shutdown and the destructor's fallback both come through this.
	if (bRestartOnRebuildRequest && Asset != nullptr)
	{
		OnAssetCompiledSystem = Asset;
		OnAssetCompiledHandle = Asset->OnSystemCompiled().AddRaw(this, &FParticleSystemEntityComponentImpl::OnAssetCompiledWhileAwaitingRestart);
	}
#endif
}

#if WITH_EDITOR
void FParticleSystemEntityComponentImpl::OnAssetCompiledWhileAwaitingRestart(UNiagaraSystem* CompiledSystem)
{
	// Not restarted here: the compile broadcasts this before its update context commits, and that commit can destroy
	// the simulation a new instance would join. The pending activation runs on the next update, after the commit, and
	// its activation clears the flag. Anything that decides this effect's state first clears it and cancels the retry.
	if (bRestartOnRebuildRequest && CompiledSystem == Asset)
	{
		BeginPendingActivation(/*bReset*/ true);
	}
}

void FParticleSystemEntityComponentImpl::OnAssetExposedParametersChanged()
{
	// Mirrors UNiagaraComponent::AssetExposedParametersChanged. Without it a user parameter added since Initialize has no
	// entry here, a data interface added since has no per-owner copy, and every value carried over from the old layout -
	// defaults included - keeps overriding the asset's.
	//
	// The live instance is bound to the store about to be replaced, so it goes first. Playing is read as
	// DestroyInstanceOnRequest reads it, before DestroySystemInstance unregisters.
	const bool bWasActive = bActive || bAwaitingActivation || bRestartOnRebuildRequest || IsRegisteredWithScalabilityManager();
	EndPendingActivation();
	DestroySystemInstance();

	// The Verse properties are the only writers of this store, so pushing them again restores everything that was set.
	CopyParametersFromAsset();
	verse::particle_system_component_private::SetParametersFromVerseProperties(*this, Owner);

	if (bWasActive)
	{
		// Not restarted here: this can fire mid-compile, before the update context that follows commits. Armed both ways,
		// so whichever comes first restarts it: the rebuild request, if an update context follows, otherwise the retry on
		// the next update. A destroy request in between still reads this as playing.
		SetRestartOnRebuildRequest(true);
		BeginPendingActivation(/*bReset*/ true);
	}
}
#endif

void FParticleSystemEntityComponentImpl::TickPendingActivation(float DeltaTime)
{
	if (bAwaitingActivation)
	{
		Activate(bActivateShouldResetWhenReady);
	}
}

void FParticleSystemEntityComponentImpl::Deactivate()
{
	DeactivateInternal(/*bIsScalabilityCull*/ false);
}

void FParticleSystemEntityComponentImpl::DeactivateInternal(bool bIsScalabilityCull)
{
	// A deactivate completes an instance that has nothing left to run straight away.
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	// Otherwise a system that was stopped while still compiling would start itself once it finished. The same goes for
	// one stopped while a destroy request's rebuild was still pending.
	SetRestartOnRebuildRequest(false);
	EndPendingActivation();

	if (bIsScalabilityCull)
	{
		// Stay registered: the manager has to be able to find this effect again to wake it.
		bIsCulledByScalability = true;
	}
	else
	{
		// A genuine deactivate, so leave the manager. The manager reaches this too, for the Deactivate cull
		// reaction, which is how an effect culled that way gets unregistered.
		UnregisterWithScalabilityManager();
		SetPausedInternal(false, false);
	}

	// Before the controller: OnSystemComplete reads bActive to tell a natural completion from this one, and clears bFinishing.
	bFinishing |= bActive;
	bActive = false;

	if (SystemInstanceController.IsValid())
	{
		SystemInstanceController->Deactivate();
	}
}

void FParticleSystemEntityComponentImpl::DeactivateImmediate()
{
	DeactivateImmediateInternal(/*bIsScalabilityCull*/ false);
}

void FParticleSystemEntityComponentImpl::DeactivateImmediateInternal(bool bIsScalabilityCull)
{
	// Completing resets the emitters' particle buffers before OnSystemComplete's own join could run.
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	SetRestartOnRebuildRequest(false);
	EndPendingActivation();
#if WITH_DEV_AUTOMATION_TESTS
	bDebugFinishing = false;
#endif

	if (bIsScalabilityCull)
	{
		bIsCulledByScalability = true;
	}
	else
	{
		UnregisterWithScalabilityManager();
	}

	// Before the controller: OnSystemComplete reads bActive to tell a natural completion from this one.
	bActive = false;
	bFinishing = false;

	// Completes the instance. OnSystemComplete tears the render state down, except for a cull, which keeps it.
	if (SystemInstanceController.IsValid())
	{
		SystemInstanceController->Deactivate(true);
	}
}

void FParticleSystemEntityComponentImpl::SetPausedInternal(bool bInPaused, bool bIsScalabilityCull)
{
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	if (bIsScalabilityCull)
	{
		bIsCulledByScalability = bInPaused;
	}

	if (!SystemInstanceController.IsValid())
	{
		return;
	}

	// Scalability is the only thing that can pause this host, so there is no desired state to OR with.
	bool bShouldPauseFromScalability = false;
	if (Asset)
	{
		if (const UNiagaraEffectType* EffectType = Asset->GetEffectType())
		{
			bShouldPauseFromScalability = EffectType->CullReaction == ENiagaraCullReaction::PauseResume && bIsCulledByScalability;
		}
	}

	SystemInstanceController->SetPaused(bShouldPauseFromScalability);
	bPausedByScalability = bShouldPauseFromScalability;

	// The entity may have moved while paused, and OnPostTick is what normally pushes the transform.
	if (!bPausedByScalability && bRenderTransformDirty)
	{
		UpdatePrimitiveTransform();
	}
}

bool FParticleSystemEntityComponentImpl::IsRegisteredWithScalabilityManager() const
{
	const FNiagaraSystemInstance* SystemInstance = SystemInstanceController.IsValid() ? SystemInstanceController->GetSystemInstance_Unsafe() : nullptr;
	return SystemInstance != nullptr && SystemInstance->IsRegisteredWithScalabilityManager();
}

void FParticleSystemEntityComponentImpl::RegisterWithScalabilityManager()
{
	// An effect flagged to always render must not be culled by scalability.
	if (!ParticleSystemEntityComponentPrivate::GDirectSimulationScalability || IsRegisteredWithScalabilityManager()
		|| ParticleSystemEntityComponentPrivate::ShouldAlwaysRender(Asset))
	{
		return;
	}

	FNiagaraSystemInstance* SystemInstance = SystemInstanceController.IsValid() ? SystemInstanceController->GetSystemInstance_Unsafe() : nullptr;
	if (SystemInstance == nullptr || Asset == nullptr)
	{
		return;
	}

	// An asset with no effect type has no scalability settings to be culled against.
	UNiagaraEffectType* EffectType = Asset->GetEffectType();
	if (EffectType == nullptr)
	{
		return;
	}

	FNiagaraWorldManager* WorldManager = FNiagaraWorldManager::Get(GetWorld());
	if (WorldManager == nullptr)
	{
		return;
	}

	// Null host UObject deliberately: that argument is the manager's GC mirror, and handing it the component would
	// keep a Scene Graph entity alive for as long as its effect is registered. Lifetime is covered by unregistering
	// in DestroySystemInstance instead, with the ensure in ~FNiagaraSystemInstance as the backstop.
	WorldManager->RegisterWithScalabilityManager(*SystemInstance, *this, /*HostUObject*/ nullptr, EffectType);
}

void FParticleSystemEntityComponentImpl::UnregisterWithScalabilityManager()
{
	const bool bWasCulledAndStopped = bIsCulledByScalability && !bActive;

	if (FNiagaraSystemInstance* SystemInstance = SystemInstanceController.IsValid() ? SystemInstanceController->GetSystemInstance_Unsafe() : nullptr)
	{
		if (SystemInstance->IsRegisteredWithScalabilityManager())
		{
			if (FNiagaraWorldManager* WorldManager = FNiagaraWorldManager::Get(GetWorld()))
			{
				WorldManager->UnregisterWithScalabilityManager(*SystemInstance, SystemInstance->GetScalabilityEffectType());
			}

			// Unregister even if the manager had already gone, so nothing later believes it has an entry.
			SystemInstance->SetScalabilityManagerHandle(INDEX_NONE);
			SystemInstance->SetScalabilityEffectType(nullptr);
		}
	}

	// Unconditional: the manager calls this to shut down, and a host left culled has nothing to wake it.
	bIsCulledByScalability = false;

	// A culled effect kept its proxy for the manager to wake it by, which nothing will do now. A paused cull is still
	// active and keeps rendering, so it keeps its proxy. So does a DeactivateResume cull whose particles are still
	// finishing: OnSystemComplete destroys the proxy once they have, now that nothing reads it as culled.
	const bool bStillFinishing = SystemInstanceController.IsValid() && !SystemInstanceController->IsComplete();
	if (bWasCulledAndStopped && !bStillFinishing)
	{
		DestroyRenderState();
	}
}

bool FParticleSystemEntityComponentImpl::ShouldPreCull() const
{
	if (!ParticleSystemEntityComponentPrivate::GDirectSimulationScalability || Asset == nullptr
		|| ParticleSystemEntityComponentPrivate::ShouldAlwaysRender(Asset))
	{
		return false;
	}

	// Of bOwnerAllowsScalability, only bAlwaysRender applies. The rest is resolved from a component's owning actor and
	// local player, which a Scene Graph entity has no analogue for.
	const UNiagaraEffectType* EffectType = Asset->GetEffectType();
	if (EffectType == nullptr || EffectType->UpdateFrequency != ENiagaraScalabilityUpdateFrequency::SpawnOnly)
	{
		return false;
	}

	FNiagaraWorldManager* WorldManager = FNiagaraWorldManager::Get(GetWorld());
	if (WorldManager == nullptr)
	{
		return false;
	}

	// The location overload: there is no instance yet, which is the whole reason pre-culling exists.
	return WorldManager->ShouldPreCull(Asset, WorldTransform.GetLocation());
}

FBoxSphereBounds FParticleSystemEntityComponentImpl::GetScalabilityBounds() const
{
	// Computed rather than read from PrimitiveSceneDesc: the manager asks culled effects for bounds, and a culled
	// effect has no render state.
	return CalcLocalBounds().TransformBy(WorldTransform);
}

FString FParticleSystemEntityComponentImpl::GetScalabilityDebugName() const
{
	return Owner ? Owner->GetPathName() : FString();
}

void FParticleSystemEntityComponentImpl::OnSystemComplete(bool bExternalCompletion)
{
	// The previous run finishing in the finalize of an Activate that Niagara deferred. The reset that follows restarts it
	// into the render state and registration ActivateInternal already set up, so none of that is torn down. A world tearing
	// down completes for good, so that still goes through.
	if (const FNiagaraSystemInstance* SystemInstance = SystemInstanceController.IsValid() ? SystemInstanceController->GetSystemInstance_Unsafe() : nullptr)
	{
		const UWorld* World = GetWorld();
		if (SystemInstance->HasPendingDeferredReset() && World && !World->bIsTearingDown)
		{
			return;
		}
	}

	// Every deactivate and teardown clears bActive before it can complete the instance, so this is a system finishing
	// on its own while playing. A cull completes it too, but that has to stay registered for the manager to wake it.
	[[maybe_unused]] const bool bCompletedWhilePlaying = bActive && !bIsCulledByScalability;
	bActive = false;
	bFinishing = false;

	if (!bIsCulledByScalability)
	{
		// As UNiagaraComponent::OnSystemComplete does. Left registered, a finished effect would count against the
		// effect type's instance budget, and the manager could reactivate it on an uncull, replaying a one-shot.
		UnregisterWithScalabilityManager();
	}

#if WITH_EDITOR
	// No longer registered, so nothing that rebuilds this system can find this effect. Arms the restart it would
	// otherwise lose, for a system that completed because an edit left it nothing to run. This can't be told apart from
	// a one-shot that finished normally, so it is limited to where UNiagaraComponent comes back too: an update context
	// restarts an inactive component only when it auto activates, which for this effect is an editor world auto playing
	// it. Anywhere else the next compile or reinit would replay a finished burst.
	const UWorld* World = GetWorld();
	if (bCompletedWhilePlaying && World && !World->IsGameWorld() && GetOwnerShouldReplacementPlay())
	{
		SetRestartOnRebuildRequest(true);
	}
#endif

	if (bRenderStateCreated && SystemInstanceController.IsValid())
	{
		// A completion Niagara drives itself reaches here without passing any of this host's joins.
		FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

		if (FNiagaraSceneProxy* NiagaraProxy = static_cast<FNiagaraSceneProxy*>(PrimitiveSceneData.SceneProxy))
		{
			if (FNiagaraSystemRenderData* RenderData = NiagaraProxy->GetSystemRenderData())
			{
				FNiagaraSystemInstanceControllerAccess::NotifyRenderersComplete(*SystemInstanceController, *RenderData);
			}
		}

		// One last push so the final frame of particles does not stay on screen.
		SendRenderDynamicData();
	}

	// A cull keeps the now empty proxy, as UNiagaraComponent does to support MaxTimeWithoutRender.
	if (bIsCulledByScalability)
	{
		return;
	}

	// Otherwise the proxy leaks until the entity is destroyed.
	DestroyRenderState();
}

FNDIArrayParameterOwner FParticleSystemEntityComponentImpl::MakeArrayParameterOwner() const
{
	// The tile origin is handed over explicitly; there is no component for the function library to walk through.
	FVector SystemWorldPos = FVector::ZeroVector;
	const FNiagaraSystemInstance* SystemInstance = SystemInstanceController.IsValid() ? SystemInstanceController->GetSystemInstance_Unsafe() : nullptr;
	if (SystemInstance)
	{
		SystemWorldPos = FVector(SystemInstance->GetLWCTile()) * FLargeWorldRenderScalar::GetTileSize();
	}
	else
	{
		// Initialize seeds the store before any instance exists, or the values would land relative to the origin.
		// From the entity rather than WorldTransform, which an idle host does not keep up. See WantsWorldTransform.
		const TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform();
		SystemWorldPos = verse::particle_system_component_private::GetLWCTileOriginForLocation(Asset, OwnerTransform.IsSet() ? OwnerTransform->GetLocation() : WorldTransform.GetLocation());
	}

	return FNDIArrayParameterOwner(OverrideParameters, Asset, SystemWorldPos);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayBool(FName InName, TConstArrayView<bool> InValues)
{
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayBool(MakeArrayParameterOwner(), InName, InValues);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayInt32(FName InName, TConstArrayView<int64> InValues)
{
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayInt32(MakeArrayParameterOwner(), InName, InValues);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayFloat(FName InName, TConstArrayView<double> InValues)
{
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayFloat(MakeArrayParameterOwner(), InName, InValues);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayVec2(FName InName, TConstArrayView<FVector2f> InValues)
{
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayVector2D(MakeArrayParameterOwner(), InName, InValues);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayVec3(FName InName, TConstArrayView<FVector3f> InValues)
{
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayVector(MakeArrayParameterOwner(), InName, InValues);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayPosition(FName InName, TConstArrayView<FVector> InValues)
{
	// Absolute world space in; the function library rebases against the tile origin the target carries.
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayPosition(MakeArrayParameterOwner(), InName, InValues);
}

void FParticleSystemEntityComponentImpl::SetVariableArrayColor(FName InName, TConstArrayView<FLinearColor> InValues)
{
	UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayColor(MakeArrayParameterOwner(), InName, InValues);
}

bool FParticleSystemEntityComponentImpl::HasPositionArrayParameter(FName InName) const
{
	return UNiagaraFunctionLibrary::GetDataInterface<UNiagaraDataInterfaceArrayPosition>(OverrideParameters, InName, Asset) != nullptr;
}

UWorld* FParticleSystemEntityComponentImpl::GetWorld() const
{
	return Owner ? Owner->GetWorld() : nullptr;
}

FSceneInterface* FParticleSystemEntityComponentImpl::GetScene() const
{
	UWorld* World = GetWorld();
	return World ? World->Scene : nullptr;
}

bool FParticleSystemEntityComponentImpl::IsUnreachable() const
{
	return !Owner || Owner->IsUnreachable();
}

FString FParticleSystemEntityComponentImpl::GetName() const
{
	return Owner ? Owner->GetName() : FString();
}

FString FParticleSystemEntityComponentImpl::GetFullName() const
{
	return Owner ? Owner->GetFullName() : FString();
}

UObject* FParticleSystemEntityComponentImpl::GetUObject()
{
	// The owning component: the renderer and streaming want a GC tracked object, and this is a plain struct.
	return Owner;
}

const UObject* FParticleSystemEntityComponentImpl::GetUObject() const
{
	return Owner;
}

UObject* FParticleSystemEntityComponentImpl::GetOwner() const
{
	return Owner ? Owner->GetEntity() : nullptr;
}

FString FParticleSystemEntityComponentImpl::GetOwnerName() const
{
	verse::entity* Entity = Owner ? Owner->GetEntity() : nullptr;
	return Entity ? Entity->GetName() : FString();
}

ULevel* FParticleSystemEntityComponentImpl::GetComponentLevel() const
{
	verse::entity* Entity = Owner ? Owner->GetEntity() : nullptr;
	return Entity ? Entity->GetLevel() : nullptr;
}

void FParticleSystemEntityComponentImpl::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
	if (SystemInstanceController.IsValid())
	{
		FNiagaraSystemInstanceControllerAccess::GetUsedMaterials(*SystemInstanceController, OutMaterials);
	}
}

void FParticleSystemEntityComponentImpl::CreateRenderState(FRegisterComponentContext* Context)
{
	CreateRenderStateInternal();
}

void FParticleSystemEntityComponentImpl::GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const
{
	// Without this the streaming manager never learns what the emitters use, and particle textures stay under streamed.
	if (!SystemInstanceController.IsValid())
	{
		return;
	}

	FNiagaraMaterialAndScaleArray MaterialAndScales;
	FNiagaraSystemInstanceControllerAccess::GetMaterialStreamingInfo(*SystemInstanceController, MaterialAndScales);

	LevelContext.BindBuildData(nullptr);

	FBoxSphereBounds StreamingBounds = PrimitiveSceneDesc.Bounds;
	if (Asset)
	{
		const FBox InitialStreamingBounds = Asset->GetInitialStreamingBounds();
		if (InitialStreamingBounds.IsValid)
		{
			StreamingBounds = StreamingBounds + InitialStreamingBounds.TransformBy(WorldTransform);
		}
	}

	if (MaterialAndScales.Num() > 0)
	{
		static const FMeshUVChannelInfo UVChannelData(1.f);

		FPrimitiveMaterialInfo MaterialData;
		MaterialData.PackedRelativeBox = PackedRelativeBox_Identity;
		MaterialData.UVChannelData = &UVChannelData;

		for (const FNiagaraMaterialAndScale& MaterialAndScale : MaterialAndScales)
		{
			check(MaterialAndScale.Material != nullptr);
			MaterialData.Material = MaterialAndScale.Material;
			LevelContext.ProcessMaterial(StreamingBounds, MaterialData, StreamingBounds.SphereRadius * MaterialAndScale.Scale, OutStreamingRenderAssets, false);
		}
	}

	FNiagaraSystemInstanceControllerAccess::GetStreamingMeshInfo(*SystemInstanceController, StreamingBounds, LevelContext, OutStreamingRenderAssets);
}

#if WITH_EDITOR
HHitProxy* FParticleSystemEntityComponentImpl::CreateMeshHitProxy(int32 SectionIndex, int32 MaterialIndex)
{
	return new HEntityComponentHitProxy(Owner, SectionIndex, MaterialIndex);
}
#endif // WITH_EDITOR

HHitProxy* FParticleSystemEntityComponentImpl::CreatePrimitiveHitProxies(TArray<TRefCountPtr<HHitProxy>>& OutHitProxies)
{
	HHitProxy* HitProxy = new HEntityComponentHitProxy(Owner);
	OutHitProxies.Add(HitProxy);
	return HitProxy;
}

FBoxSphereBounds FParticleSystemEntityComponentImpl::CalcLocalBounds() const
{
	if (CurrLocalBounds.IsValid)
	{
		return FBoxSphereBounds(CurrLocalBounds);
	}

	if (Asset && Asset->bFixedBounds)
	{
		return FBoxSphereBounds(Asset->GetFixedBounds());
	}

	// Non-degenerate so the primitive is not culled before the simulation reports real bounds.
	return FBoxSphereBounds(FVector::ZeroVector, FVector(1.0f), 1.0f);
}

void FParticleSystemEntityComponentImpl::CalcPrimitiveBounds(FBoxSphereBounds& OutLocalBounds, FBoxSphereBounds& OutBounds) const
{
	if (ParticleSystemEntityComponentPrivate::ShouldAlwaysRender(Asset))
	{
		// Centered on the effect, so it is never frustum culled at any world position (LWC safe), as in UNiagaraComponent::CalcBounds.
		const FVector Extent(UE_LARGE_HALF_WORLD_MAX);
		OutLocalBounds = FBoxSphereBounds(FBox::BuildAABB(FVector::ZeroVector, Extent));
		OutBounds = FBoxSphereBounds(FBox::BuildAABB(WorldTransform.GetLocation(), Extent));
		return;
	}

	OutLocalBounds = CalcLocalBounds();
	OutBounds = OutLocalBounds.TransformBy(WorldTransform);
}

void FParticleSystemEntityComponentImpl::CreateRenderStateInternal()
{
	if (bRenderStateCreated || !SystemInstanceController.IsValid() || Asset == nullptr)
	{
		return;
	}

	FSceneInterface* Scene = GetScene();
	if (Scene == nullptr)
	{
		return;
	}

	// Deliberately a local: holding it would keep a strong reference to the controller alive past its own Release.
	FNiagaraSceneProxyDesc SceneProxyDesc;
	SceneProxyDesc.SystemAsset = Asset;
	SceneProxyDesc.SystemInstanceController = SystemInstanceController;
	SceneProxyDesc.Scene = Scene;
	SceneProxyDesc.FeatureLevel = Scene->GetFeatureLevel();
	SceneProxyDesc.CustomPrimitiveData = &CustomPrimitiveData;
	SceneProxyDesc.ComponentId = PrimitiveSceneData.PrimitiveSceneId;
	SceneProxyDesc.bIsVisible = bVisible;
	SceneProxyDesc.PrimitiveComponentInterface = this;

	// The desc's defaults are not UNiagaraComponent's: a dynamic primitive has no precomputed visibility id, and Niagara
	// does not receive decals unless the asset asks to.
	SceneProxyDesc.VisibilityId = INDEX_NONE;
	SceneProxyDesc.bReceivesDecals = false;

	// The asset's rendering defaults, which UNiagaraComponent::SetAsset copies onto the component. Without them a
	// directly hosted effect ignores the asset's shadow, decal, custom depth and sort settings. Each stencil setting is
	// gated on its own flag.
	if (Asset->bOverrideCastShadow)
	{
		SceneProxyDesc.CastShadow = Asset->bCastShadow;
	}
	if (Asset->bOverrideReceivesDecals)
	{
		SceneProxyDesc.bReceivesDecals = Asset->bReceivesDecals;
	}
	if (Asset->bOverrideRenderCustomDepth)
	{
		SceneProxyDesc.bRenderCustomDepth = Asset->bRenderCustomDepth;
	}
	if (Asset->bOverrideCustomDepthStencilValue)
	{
		SceneProxyDesc.CustomDepthStencilValue = Asset->CustomDepthStencilValue;
	}
	if (Asset->bOverrideCustomDepthStencilWriteMask)
	{
		SceneProxyDesc.CustomDepthStencilWriteMask = Asset->CustomDepthStencilWriteMask;
	}
	if (Asset->bOverrideTranslucencySortPriority)
	{
		SceneProxyDesc.TranslucencySortPriority = Asset->TranslucencySortPriority;
	}
	if (Asset->bOverrideTranslucencySortDistanceOffset)
	{
		SceneProxyDesc.TranslucencySortDistanceOffset = Asset->TranslucencySortDistanceOffset;
	}

#if WITH_EDITOR
	// The proxy reads ShouldRenderSelected, so bShouldRenderSelected is the one that draws the outline. Both are set, as
	// InitializeFromPrimitiveComponent sets them.
	SceneProxyDesc.bSelected = bSelected;
	SceneProxyDesc.bShouldRenderSelected = bSelected;
	SceneProxyDesc.bIsVisibleEditor = bVisible;
	SceneProxyDesc.bIsHiddenEd = !bVisible;

	// Clears any material mapping still recorded against this host. See DestroyRenderState for why that matters.
	FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
#endif

	FBoxSphereBounds LocalBounds;
	FBoxSphereBounds Bounds;
	CalcPrimitiveBounds(LocalBounds, Bounds);

	// ProxyDesc stays null: that is for hosts that want the scene to build their proxy, and we build our own.
	PrimitiveSceneDesc.PrimitiveSceneData = &PrimitiveSceneData;
	PrimitiveSceneDesc.PrimitiveComponentInterface = this;
	PrimitiveSceneDesc.PrimitiveUObject = Owner;
	PrimitiveSceneDesc.RenderMatrix = WorldTransform.ToMatrixWithScale();
	PrimitiveSceneDesc.AttachmentRootPosition = WorldTransform.GetLocation();
	PrimitiveSceneDesc.LocalBounds = LocalBounds;
	PrimitiveSceneDesc.Bounds = Bounds;
	PrimitiveSceneDesc.SourceTypeId = UE::StateStream::GetSourceTypeId<FParticleSystemEntityComponentImpl>();

	// The simple streamable asset manager falls back to gathering from a UPrimitiveComponent, which this host is not, so the
	// proxy carries the gather. Taken after the bounds above, which size the texel factors.
	if (FSimpleStreamableAssetManager::IsEnabled())
	{
		FStreamingTextureLevelContext LevelContext(GetCurrentMaterialQualityLevelChecked());
		LevelContext.SetForceNoUseBuiltData(true);
		SceneProxyDesc.StreamableRenderAssets = LevelContext.GetStreamingRenderAssetInfoWithNULLRemoval(this);
	}

	// We build the proxy rather than letting the scene call CreateSceneProxy, so the entity is created first and the proxy
	// exists before the add. With no renderer scene or state stream producer (-nullrhi) nothing is built and the proxy
	// stays null; the render state still counts as created, and UpdatePrimitiveTransform and DestroyRenderState skip the scene.
	UE::StateStream::Primitive::CreateSceneProxy(Scene->GetWorld(), &PrimitiveSceneDesc, [this, &SceneProxyDesc](FPrimitiveSceneDesc*) -> FPrimitiveSceneProxy*
	{
		PrimitiveSceneData.SceneProxy = new FNiagaraSceneProxy(SceneProxyDesc);
		return PrimitiveSceneData.SceneProxy;
	});

	bRenderStateCreated = true;
	bRenderTransformDirty = false;

	// The emitters may not tick again before the next render, so publish what we already have.
	SendRenderDynamicData();

	// Nothing else puts this primitive in front of the streaming manager.
	ConditionalNotifyStreamingPrimitiveUpdated_Concurrent();
}

void FParticleSystemEntityComponentImpl::ConditionalNotifyStreamingPrimitiveUpdated_Concurrent() const
{
	if (!StreamingState.IsIgnoreStreamingManagerUpdate())
	{
		if (FStreamingManagerCollection* Collection = IStreamingManager::Get_Concurrent())
		{
			Collection->NotifyPrimitiveUpdated_Concurrent(this);
		}
	}
}

void FParticleSystemEntityComponentImpl::DestroyRenderState()
{
	// The queue holds a raw pointer and the send reads the proxy, so neither may outlive the render state.
	CancelPendingRenderDynamicData();

	if (!bRenderStateCreated)
	{
		return;
	}

	if (FNiagaraSceneProxy* NiagaraProxy = static_cast<FNiagaraSceneProxy*>(PrimitiveSceneData.SceneProxy))
	{
		NiagaraProxy->DestroyRenderState_Concurrent();
	}

	FSceneInterface* Scene = GetScene();
	if (Scene && PrimitiveSceneData.SceneProxy)
	{
		// The scene takes the proxy we built and deletes it, so do not delete it ourselves. ReleaseSceneProxy would leave the attachment
		// counter IsReadyForOwnerFinishDestroy waits on raised: only the remove through the desc lowers it.
		UE::StateStream::Primitive::ReleaseSceneProxy(&PrimitiveSceneDesc);
	}

	PrimitiveSceneData.SceneProxy = nullptr;

	if (StreamingState.IsAttachedToStreamingManager())
	{
		IStreamingManager::Get().NotifyPrimitiveDetached(this);
	}

#if WITH_EDITOR
	// Load bearing, and more so here than for a UPrimitiveComponent. GMaterialToPrimitiveLookupCache keys on a
	// raw IPrimitiveComponent*, populated from GetUsedMaterials while the scene proxy is constructed. It is only
	// pruned lazily, by FDefaultObjectSearchPredicate calling GetUObject() on each cached entry - which is safe
	// for a component, because the pointer stays alive until GC and the flags filter it out. This host is a plain
	// struct freed the moment its owner drops it, so without this the cache keeps a dangling pointer and the next
	// PropagateMaterialChangesToPrimitives calls a virtual on freed memory.
	FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
#endif

	bRenderStateCreated = false;
}

void FParticleSystemEntityComponentImpl::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Asset);

	// A USTRUCT holding data interfaces and UObject parameters, with no reflected owner to collect it for us.
	Collector.AddPropertyReferencesWithStructARO(FNiagaraUserRedirectionParameterStore::StaticStruct(), &OverrideParameters, Owner);
}

void FParticleSystemEntityComponentImpl::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FParticleSystemEntityComponentImpl));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(CustomPrimitiveData.Data.GetAllocatedSize());

	if (PrimitiveSceneData.SceneProxy)
	{
		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(PrimitiveSceneData.SceneProxy->GetMemoryFootprint());
	}

	// Usually the dominant cost of an effect, and leaving it out would make a directly hosted effect under report
	// by a different amount than a component backed one.
	if (SystemInstanceController.IsValid())
	{
		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FNiagaraSystemInstanceControllerAccess::GetTotalBytesUsed(*SystemInstanceController));
	}
}

void FParticleSystemEntityComponentImpl::OnOwnerBeginDestroy()
{
	// The owner removes us from the scene before GC, which shuts this down. If it did not, the primitive is still
	// registered and the attachment counter IsReadyForOwnerFinishDestroy waits on would never clear. Only the render
	// state goes here, as UActorComponent::BeginDestroy does; the instance is left to the destructor's fallback rather
	// than torn down in the middle of a purge. The fence below covers the removal.
	if (!ensureMsgf(!bRenderStateCreated, TEXT("particle_system_component destroyed while its primitive is still in the scene.")))
	{
		DestroyRenderState();
	}

	if (StreamingState.IsAttachedToStreamingManager())
	{
		IStreamingManager::Get().NotifyPrimitiveDetached(this);
	}

#if WITH_EDITOR
	// Belt and braces alongside the DestroyRenderState notify, matching FMeshEntityComponentImpl.
	FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
#endif

	// PrimitiveSceneData lives in this object, so the owner must outlive the scene detachment that reads it.
	RenderCommandFence.BeginFence();
}

bool FParticleSystemEntityComponentImpl::IsReadyForOwnerFinishDestroy() const
{
	return RenderCommandFence.IsFenceComplete() && PrimitiveSceneData.AttachmentCounter.GetValue() == 0;
}

void FParticleSystemEntityComponentImpl::OnOwnerFinishDestroy()
{
	check(PrimitiveSceneData.AttachmentCounter.GetValue() == 0);
}

void FParticleSystemEntityComponentImpl::BeginDeferredDelete()
{
	// Shutdown already removed the primitive. PrimitiveSceneData lives in this object, so it must outlive the render
	// thread's detachment, which IsReadyForOwnerFinishDestroy waits on.
	RenderCommandFence.BeginFence();
}

void FParticleSystemEntityComponentImpl::RecreateRenderState()
{
	// Only an existing proxy is rebuilt, as UActorComponent does. A stopped or culled effect has none, and teardown can
	// still post tick after DestroyRenderState; creating one there would re-add a primitive for an instance that is
	// about to be released.
	if (bRenderStateCreated)
	{
		DestroyRenderState();
		CreateRenderStateInternal();
	}
	bRenderStateDirty = false;
}

void FParticleSystemEntityComponentImpl::MarkRenderStateDirty()
{
	bRenderStateDirty = true;
}

void FParticleSystemEntityComponentImpl::PushHostStateToInstance()
{
	if (!SystemInstanceController.IsValid())
	{
		return;
	}

	if (FNiagaraSystemInstance* SystemInstance = SystemInstanceController->GetSystemInstance_Unsafe())
	{
		// Render thread fed, so this is a frame behind - the same caveat UNiagaraComponent notes where it does this.
		SystemInstance->SetLastRenderTime(PrimitiveSceneData.GetLastRenderTime());
		SystemInstance->SetOwnerVisible(bVisible);
	}
}

void FParticleSystemEntityComponentImpl::UpdatePrimitiveTransform()
{
	if (!bRenderStateCreated)
	{
		return;
	}

	FSceneInterface* Scene = GetScene();
	if (Scene == nullptr)
	{
		return;
	}

	FBoxSphereBounds LocalBounds;
	FBoxSphereBounds Bounds;
	CalcPrimitiveBounds(LocalBounds, Bounds);

	PrimitiveSceneDesc.RenderMatrix = WorldTransform.ToMatrixWithScale();
	PrimitiveSceneDesc.AttachmentRootPosition = WorldTransform.GetLocation();
	PrimitiveSceneDesc.LocalBounds = LocalBounds;
	PrimitiveSceneDesc.Bounds = Bounds;

	// Only while the proxy exists: the helper adds a proxy-less primitive from scratch, through this interface's CreateSceneProxy.
	if (PrimitiveSceneData.SceneProxy)
	{
		UE::StateStream::Primitive::UpdatePrimitiveTransform(*Scene, &PrimitiveSceneDesc);
	}

	bRenderTransformDirty = false;
}

void FParticleSystemEntityComponentImpl::SendRenderDynamicData()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FParticleSystemEntityComponentImpl::SendRenderDynamicData);

	if (!bRenderStateCreated || !SystemInstanceController.IsValid())
	{
		return;
	}

	if (FNiagaraSceneProxy* NiagaraProxy = static_cast<FNiagaraSceneProxy*>(PrimitiveSceneData.SceneProxy))
	{
		FNiagaraSystemInstanceControllerAccess::SendRenderDynamicData(*SystemInstanceController, *NiagaraProxy);
	}
}

void FParticleSystemEntityComponentImpl::MarkRenderDynamicDataDirty()
{
	if (!bRenderStateCreated)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (ParticleSystemEntityComponentPrivate::GDeferRenderDynamicData == 0 || World == nullptr)
	{
		SendRenderDynamicData();
		return;
	}

	// Normally joined at the tick start already. This covers an instance ticked outside the world tick, and is needed even
	// when this host is still queued from its last send.
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	bRenderDynamicDataDirty = true;
	if (!bRenderDynamicDataQueued)
	{
		bRenderDynamicDataQueued = true;
		FParticleSystemRenderDynamicDataQueue::Enqueue(*this, *World);
	}
}

void FParticleSystemEntityComponentImpl::CancelPendingRenderDynamicData()
{
	// An in-flight async send is no longer queued but still holds this host's proxy and controller.
	FParticleSystemRenderDynamicDataQueue::WaitForInFlightSends();

	bRenderDynamicDataDirty = false;
	if (bRenderDynamicDataQueued)
	{
		bRenderDynamicDataQueued = false;
		FParticleSystemRenderDynamicDataQueue::Remove(*this);
	}
}

void FParticleSystemEntityComponentImpl::OnPostTick()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FParticleSystemEntityComponentImpl::OnPostTick);

	if (!SystemInstanceController.IsValid())
	{
		return;
	}

	LastPostTickFrame = GFrameCounter;

	// Deferred from a Niagara callback, so this is the first safe point to act on it.
	if (bRenderStateDirty)
	{
		RecreateRenderState();
	}

	MarkRenderDynamicDataDirty();

	// Host state the instance mirrors rather than computes. Without it the instance's copies stay at whatever
	// Activate seeded, which reads as "never rendered" to anything asking it - the debug HUD included.
	PushHostStateToInstance();

	// Grow the primitive's bounds when the simulation escapes them; the timer lets shrinking effects give them back.
	const UWorld* World = GetWorld();
	const FBox NewLocalBounds = SystemInstanceController->GetLocalBounds();

	TimeSinceForceUpdateTransform += World ? World->GetDeltaSeconds() : 0.0f;

	const bool bBoundsEscaped = !CurrLocalBounds.IsValid
		|| !CurrLocalBounds.IsInsideOrOn(NewLocalBounds.Min)
		|| !CurrLocalBounds.IsInsideOrOn(NewLocalBounds.Max);

	if (bBoundsEscaped || TimeSinceForceUpdateTransform > ParticleSystemEntityComponentPrivate::MaxTimeBeforeForceUpdateTransform)
	{
		CurrLocalBounds = NewLocalBounds;
		TimeSinceForceUpdateTransform = 0.0f;
		bRenderTransformDirty = true;
	}

	if (bRenderTransformDirty)
	{
		UpdatePrimitiveTransform();
	}

	if (FNiagaraSceneProxy* NiagaraProxy = static_cast<FNiagaraSceneProxy*>(PrimitiveSceneData.SceneProxy))
	{
		if (FNiagaraSystemRenderData* RenderData = NiagaraProxy->GetSystemRenderData())
		{
			// Flushes pending override parameter ticks, emitter material updates and renderer recaches.
			FNiagaraSystemInstanceControllerAccess::PostTickRenderers(*SystemInstanceController, *RenderData);
		}
	}
}

#if WITH_EDITOR

void FParticleSystemEntityComponentImpl::SetHiddenInEditor(bool bInHidden)
{
	if (bVisible == !bInHidden)
	{
		return;
	}

	bVisible = !bInHidden;

	// Otherwise the instance's mirror of it stays stale until the next post tick.
	PushHostStateToInstance();

	// bIsVisible is baked into the proxy at construction, so this has to go through a full recreate. A stopped effect has
	// no proxy, and its next CreateRenderStateInternal picks the new visibility up.
	RecreateRenderState();
}

void FParticleSystemEntityComponentImpl::SetRenderAsSelected(bool bInSelected)
{
	// Kept for the next proxy, which CreateRenderStateInternal builds selected. A stopped effect has none to push to.
	bSelected = bInSelected;

	// No actor, so selection is pushed straight at the proxy rather than through IForwardsSelectionToTypedElement.
	if (FPrimitiveSceneProxy* SceneProxy = PrimitiveSceneData.SceneProxy)
	{
		SceneProxy->SetSelection_GameThread(bInSelected);
	}
}

void FParticleSystemEntityComponentImpl::ResetInLevel()
{
	// UNiagaraComponent::ReinitializeSystem, which the proxy actor implementation calls: always rebuilt and played.
	// Resetting the controller directly would restart the simulation behind bActive and the scalability registration.
	EndPendingActivation();
	DestroySystemInstance();
	ActivateInternal(/*bReset*/ true, /*bIsScalabilityCull*/ false);
}

#endif // WITH_EDITOR
