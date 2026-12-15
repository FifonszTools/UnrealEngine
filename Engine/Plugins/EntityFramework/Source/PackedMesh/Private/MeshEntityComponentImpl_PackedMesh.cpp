// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshEntityComponentImpl_PackedMesh.h"

#include "Assets/AssetTypes.h"
#include "Components/ComponentInterfaces.h"
#include "Containers/Set.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "PackedMesh.h"
#include "PackedMeshBatchPhysicsState.h"
#include "PackedMeshBatchRenderState.h"
#include "PackedMeshBodyInstanceOwner.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "PackedMeshLog.h"
#include "PackedMeshRetiredRenderStates.h"
#include "MeshEntityComponent.h"
#include "Physics/VersePhysicsScene.h"
#include "PhysicsSceneComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "PSOPrecache.h"
#include "RenderingThread.h"
#include "Templates/Tuple.h"
#include "UObject/ObjectKey.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerseVM/VVMNames.h"

#if WITH_EDITOR
#include "StaticMeshCompiler.h"
#endif // WITH_EDITOR

namespace UE::SceneGraph::PackedMesh::Private
{
	struct FRetiredBatchRenderState
	{
		TUniquePtr<FPackedMeshBatchRenderState> RenderState;

		/** Taken at retirement: the state's own pointer to its component dangles once the component is destroyed. */
		TWeakObjectPtr<verse::mesh_component> Owner;

		bool CanBeDeleted() const
		{
			// Unreachable or destroyed, both for good, unlike a component that is only marked as garbage.
			const bool bOwnerDestroyed = !Owner.IsValid(/*bEvenIfPendingKill=*/true);
			return !RenderState->IsExposedToRenderingThread() && !RenderState->MayReceivePSOPrecacheCompletion(bOwnerDestroyed);
		}
	};

	/** Game thread only, like the component lifetime notifications that fill it. */
	struct FRetiredBatchRenderStates
	{
		TArray<FRetiredBatchRenderState> States;
		FTSTicker::FDelegateHandle TickerHandle;
		bool bTickerRegistered = false;

		/** Set by ShutdownRetiredBatchRenderStates: no per-frame release runs anymore, so DeleteOrRetire stops retiring. */
		bool bShutDown = false;
	};

	static FRetiredBatchRenderStates& GetRetiredBatchRenderStates()
	{
		static FRetiredBatchRenderStates Retired;
		return Retired;
	}

	static bool TickRetiredBatchRenderStates(float DeltaTime)
	{
		ReleaseRetiredBatchRenderStates();
		FRetiredBatchRenderStates& Retired = GetRetiredBatchRenderStates();
		if (!Retired.States.IsEmpty())
		{
			return true;
		}

		Retired.TickerHandle.Reset();
		Retired.bTickerRegistered = false;
		return false;
	}

	/**
	 * Deletes the state now when nothing outside its implementation can reach it anymore, else retires it. In the editor it is
	 * retired either way, see below. Once the module shut down, nothing would free a retired state, so it waits for the
	 * rendering thread and deletes the state instead, as ReleaseAllRetiredBatchRenderStates does with the states retired before.
	 */
	static void DeleteOrRetire(TUniquePtr<FPackedMeshBatchRenderState> RenderState)
	{
		check(IsInGameThread());
		FRetiredBatchRenderState Retiree;
		// A component being destroyed, whose destructor is the one freeing this implementation, can no longer be pointed at weakly,
		// and a null owner reads as destroyed, as it is.
		verse::mesh_component* Component = RenderState->GetMeshComponent();
		if (Component != nullptr && !Component->HasAnyFlags(RF_BeginDestroyed))
		{
			Retiree.Owner = Component;
		}
		Retiree.RenderState = MoveTemp(RenderState);
		FRetiredBatchRenderStates& Retired = GetRetiredBatchRenderStates();
#if WITH_EDITOR
		// During the end of frame update the editor object cache queues the notifications the state sent with its address, and
		// reads the state when it drains them. A queued notification cannot be withdrawn, so even a state nothing else reaches is
		// retired: the core ticker that frees it runs once the engine tick, and so every such update, has completed.
		const bool bCanDeleteNow = Retired.bShutDown && Retiree.CanBeDeleted();
#else
		const bool bCanDeleteNow = Retiree.CanBeDeleted();
#endif
		if (bCanDeleteNow)
		{
			return;
		}

		if (Retired.bShutDown)
		{
			if (Retiree.RenderState->IsExposedToRenderingThread())
			{
				FlushRenderingCommands();
			}
			// As in ReleaseAllRetiredBatchRenderStates, leaking the state beats freeing it under a PSO precache completion task.
			// It outlives its implementation that way, so it lets go of it first.
			if (Retiree.RenderState->MayReceivePSOPrecacheCompletion(!Retiree.Owner.IsValid(/*bEvenIfPendingKill=*/true)))
			{
				Retiree.RenderState->Retire();
				(void)Retiree.RenderState.Release();
			}
			return;
		}

		Retiree.RenderState->Retire();
		Retired.States.Add(MoveTemp(Retiree));
		if (!Retired.bTickerRegistered)
		{
			Retired.TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickRetiredBatchRenderStates));
			Retired.bTickerRegistered = true;
		}
	}

	struct FRetiredBodyInstanceOwners
	{
		/** Taken at retirement, like FRetiredBatchRenderState::Owner. */
		TWeakObjectPtr<verse::mesh_component> Component;
		TArray<TUniquePtr<FPackedMeshBodyInstanceOwner>> BodyInstanceOwners;
	};

	/** Game thread only, like the implementation teardown that fills it. */
	struct FRetiredBodyInstanceOwnerList
	{
		TArray<FRetiredBodyInstanceOwners> Entries;
		FDelegateHandle PostGarbageCollectHandle;

		/** Set by ShutdownRetiredBodyInstanceOwners: no garbage collection releases them anymore, so DeleteOrRetireBodyInstanceOwners stops retiring. */
		bool bShutDown = false;
	};

	static FRetiredBodyInstanceOwnerList& GetRetiredBodyInstanceOwners()
	{
		static FRetiredBodyInstanceOwnerList Retired;
		return Retired;
	}

	/** Frees the retired body owners whose component is unreachable or destroyed. A movement base holding one finds its component invalid first and never calls into it. */
	static void ReleaseRetiredBodyInstanceOwners()
	{
		check(IsInGameThread());
		FRetiredBodyInstanceOwnerList& Retired = GetRetiredBodyInstanceOwners();
		Retired.Entries.RemoveAllSwap([](const FRetiredBodyInstanceOwners& Entry) { return !Entry.Component.IsValid(/*bEvenIfPendingKill=*/true); });
		if (Retired.Entries.IsEmpty() && Retired.PostGarbageCollectHandle.IsValid())
		{
			FCoreUObjectDelegates::GetPostGarbageCollect().Remove(Retired.PostGarbageCollectHandle);
			Retired.PostGarbageCollectHandle.Reset();
		}
	}

	/**
	 * Engine code can keep a raw pointer to a body owner (a character's movement base) and only checks it through its source
	 * object, the component. Owners whose component is still alive therefore wait until the garbage collection that reclaims it;
	 * the others are freed with the array. Their physics states must be gone already, so a retired owner answers as bodiless.
	 */
	static void DeleteOrRetireBodyInstanceOwners(verse::mesh_component* Component, TArray<TUniquePtr<FPackedMeshBodyInstanceOwner>> BodyInstanceOwners)
	{
		check(IsInGameThread());
		FRetiredBodyInstanceOwnerList& Retired = GetRetiredBodyInstanceOwners();
		// A component being destroyed, whose destructor is the one freeing this implementation, already fails every weak check,
		// and can no longer be pointed at weakly itself.
		if (BodyInstanceOwners.IsEmpty() || Retired.bShutDown || Component == nullptr || Component->HasAnyFlags(RF_BeginDestroyed))
		{
			return;
		}

		FRetiredBodyInstanceOwners& Retiree = Retired.Entries.AddDefaulted_GetRef();
		Retiree.Component = Component;
		Retiree.BodyInstanceOwners = MoveTemp(BodyInstanceOwners);
		if (!Retired.PostGarbageCollectHandle.IsValid())
		{
			Retired.PostGarbageCollectHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddStatic(&ReleaseRetiredBodyInstanceOwners);
		}
	}

#if WITH_AUTOMATION_WORKER
	/** Backs UE::SceneGraph::PackedMesh::SetPhysicsStateCreatedCallbackForTest. Game thread only. */
	static TFunction<void(int32)>& GetPhysicsStateCreatedCallbackForTest()
	{
		static TFunction<void(int32)> Callback;
		return Callback;
	}
#endif // WITH_AUTOMATION_WORKER
}

#if WITH_AUTOMATION_WORKER
int32 UE::SceneGraph::PackedMesh::GetNumRetiredBatchRenderStates()
{
	check(IsInGameThread());
	return Private::GetRetiredBatchRenderStates().States.Num();
}

int32 UE::SceneGraph::PackedMesh::GetNumRetiredBodyInstanceOwnersForTest()
{
	check(IsInGameThread());
	int32 NumOwners = 0;
	for (const Private::FRetiredBodyInstanceOwners& Entry : Private::GetRetiredBodyInstanceOwners().Entries)
	{
		NumOwners += Entry.BodyInstanceOwners.Num();
	}
	return NumOwners;
}

void UE::SceneGraph::PackedMesh::SetBatchPSOPrecacheDispatchPending(verse::mesh_component& Component, bool bPending)
{
	check(IsInGameThread());
	if (FMeshEntityComponentImpl_PackedMesh* PackedMeshImpl = Component.GetImplementationAs<FMeshEntityComponentImpl_PackedMesh>())
	{
		for (const TUniquePtr<FPackedMeshBatchRenderState>& RenderState : PackedMeshImpl->GetRenderStates())
		{
			RenderState->SetPSOPrecacheDispatchPending(bPending);
		}
	}

	for (Private::FRetiredBatchRenderState& Retiree : Private::GetRetiredBatchRenderStates().States)
	{
		if (Retiree.Owner.Get(/*bEvenIfPendingKill=*/true) == &Component)
		{
			Retiree.RenderState->SetPSOPrecacheDispatchPending(bPending);
		}
	}
}

int32 UE::SceneGraph::PackedMesh::RunDeferredPSOPrecacheOnRetiredBatchRenderStates(verse::mesh_component& Component)
{
	check(IsInGameThread());
	int32 NumRun = 0;
	for (Private::FRetiredBatchRenderState& Retiree : Private::GetRetiredBatchRenderStates().States)
	{
		if (Retiree.Owner.Get(/*bEvenIfPendingKill=*/true) == &Component)
		{
			// Same sequence as the commit FMeshEntityComponentImpl::PrecachePSOs defers.
			FPSOPrecacheParams PrecachePSOParams;
			Retiree.RenderState->SetupBatchPSOPrecacheParams(PrecachePSOParams);
			FMaterialInterfacePSOPrecacheParamsList PSOPrecacheDataArray;
			Retiree.RenderState->CollectBatchPSOPrecacheData(PrecachePSOParams, PSOPrecacheDataArray);
			++NumRun;
		}
	}
	return NumRun;
}

void UE::SceneGraph::PackedMesh::ResetRetiredBatchRenderStatesShutdownForTest()
{
	check(IsInGameThread());
	Private::GetRetiredBatchRenderStates().bShutDown = false;
}
#endif // WITH_AUTOMATION_WORKER

void UE::SceneGraph::PackedMesh::ReleaseRetiredBatchRenderStates()
{
	check(IsInGameThread());
	Private::GetRetiredBatchRenderStates().States.RemoveAllSwap([](const Private::FRetiredBatchRenderState& Retiree) { return Retiree.CanBeDeleted(); });
}

void UE::SceneGraph::PackedMesh::ReleaseAllRetiredBatchRenderStates()
{
	check(IsInGameThread());
	Private::FRetiredBatchRenderStates& Retired = Private::GetRetiredBatchRenderStates();
	if (Retired.bTickerRegistered)
	{
		FTSTicker::RemoveTicker(Retired.TickerHandle);
		Retired.TickerHandle.Reset();
		Retired.bTickerRegistered = false;
	}

	if (Retired.States.IsEmpty())
	{
		return;
	}

	FlushRenderingCommands();
	for (Private::FRetiredBatchRenderState& Retiree : Retired.States)
	{
		// The rendering thread has nothing left to run, but a PSO precache completion task still dereferences the state
		// while its component lives, and leaking the state beats freeing it under the task.
		if (Retiree.RenderState->MayReceivePSOPrecacheCompletion(!Retiree.Owner.IsValid(/*bEvenIfPendingKill=*/true)))
		{
			(void)Retiree.RenderState.Release();
		}
	}
	Retired.States.Empty();
}

void UE::SceneGraph::PackedMesh::ShutdownRetiredBatchRenderStates()
{
	check(IsInGameThread());
	ReleaseAllRetiredBatchRenderStates();
	Private::GetRetiredBatchRenderStates().bShutDown = true;
}

void UE::SceneGraph::PackedMesh::ShutdownRetiredBodyInstanceOwners()
{
	check(IsInGameThread());
	Private::FRetiredBodyInstanceOwnerList& Retired = Private::GetRetiredBodyInstanceOwners();
	if (Retired.PostGarbageCollectHandle.IsValid())
	{
		FCoreUObjectDelegates::GetPostGarbageCollect().Remove(Retired.PostGarbageCollectHandle);
		Retired.PostGarbageCollectHandle.Reset();
	}
	Retired.Entries.Empty();
	Retired.bShutDown = true;
}

FMeshEntityComponentImpl_PackedMesh::FMeshEntityComponentImpl_PackedMesh(verse::mesh_component& InOwner)
	: FMeshEntityComponentBaseImpl(InOwner)
{
}

FMeshEntityComponentImpl_PackedMesh::~FMeshEntityComponentImpl_PackedMesh()
{
	check(!bAddedToWorld);
	check(!bAddedToPhysicsScene);
#if WITH_EDITOR
	// DestroyImplSafely can free this implementation without ever calling OnUninitializing/DestroyRenderStates, so the
	// unsubscribe here is the last chance to stop the delegate calling back into memory that is about to go away.
	UnsubscribeFromPackedMeshRefresh();
#endif // WITH_EDITOR
	// For the same reason, the batches can still be here, and one the rendering thread or a PSO precache completion task
	// can still reach has to be retired rather than freed with the array.
	DestroyRenderStates();

	// A re-initialization that resolves another asset class, or none, frees this implementation while the component lives on,
	// and a movement base can still hold one of the body owners. The physics states detach from them first.
	DestroyPhysicsStates();
	UE::SceneGraph::PackedMesh::Private::DeleteOrRetireBodyInstanceOwners(GetMeshComponent(), MoveTemp(BodyInstanceOwners));
}

UPackedMesh* FMeshEntityComponentImpl_PackedMesh::GetPackedMesh() const
{
	const verse::mesh_component* MeshComponent = GetMeshComponent();
	UPackedMesh* PackedMesh = MeshComponent ? Cast<UPackedMesh>(MeshComponent->GetUEAsset()) : nullptr;
	if (PackedMesh != nullptr)
	{
		checkf(PackedMesh->GetOuter()->IsA<UPackage>(), TEXT("FMeshEntityComponentImpl_PackedMesh: packed mesh '%s' is inlined inside '%s'; packed meshes must be outered to a UPackage"), *PackedMesh->GetPathName(), *PackedMesh->GetOuter()->GetPathName());
	}
	return PackedMesh;
}

void FMeshEntityComponentImpl_PackedMesh::OnInitialized()
{
	CreateRenderStates();
}

void FMeshEntityComponentImpl_PackedMesh::OnUninitializing()
{
	check(!bAddedToWorld);
	check(!bAddedToPhysicsScene);
#if WITH_EDITOR
	// DestroyRenderStates below does not drop this subscription: a dedicated server destroys its render states but
	// still needs the subscription to survive that. It is dropped here instead, once the component is actually going
	// away.
	UnsubscribeFromPackedMeshRefresh();
#endif // WITH_EDITOR
	DestroyPhysicsStates();
	DestroyRenderStates();
}

void FMeshEntityComponentImpl_PackedMesh::CreateRenderStates()
{
	// The batches this replaces must be out of the scene already: DestroyRenderStates below only frees or retires them,
	// and a retired state the scene still holds would never become free.
	check(!bAddedToWorld);
#if WITH_EDITOR
	// Cleared here instead of by DestroyRenderStates below, so a dedicated server keeps its subscription across the
	// render states it destroys; SubscribeToPackedMeshRefresh re-establishes it below when the packed mesh resolves.
	UnsubscribeFromPackedMeshRefresh();
#endif // WITH_EDITOR
	DestroyRenderStates();

	UPackedMesh* PackedMesh = GetPackedMesh();
	if (PackedMesh == nullptr)
	{
		UE_LOGF(LogPackedMesh, Warning, "mesh_component '%ls' selected the PackedMesh implementation but its asset did not resolve to a UPackedMesh", *GetMeshComponentChecked()->GetPathName());
		return;
	}

#if WITH_EDITOR
	// Kept even on a dedicated server (no render states below): a producer can refresh the packed mesh from its parts
	// while a server has this component loaded, and its material cache should still rebuild by name when that happens.
	SubscribeToPackedMeshRefresh(*PackedMesh);
	StatesBuildId = PackedMesh->BuildId;
	StatesBatchMeshes.Reset(PackedMesh->Batches.Num());
	for (const FPackedMeshBatch& Batch : PackedMesh->Batches)
	{
		StatesBatchMeshes.Emplace(Batch.Mesh);
	}
#endif // WITH_EDITOR

	// A dedicated server never renders, so it does not even allocate the render side. The component initializes before
	// AddedToScene assigns its world, so fall back to its level's OwningWorld, not the outer: a streamed sublevel is
	// outered to its own package world, which has no net driver. AddToWorld re-evaluates this once the world is
	// guaranteed resolvable, in case neither of these can find it yet.
	const UWorld* World = GetMeshComponentChecked()->GetWorld();
	if (World == nullptr)
	{
		if (const ULevel* Level = GetMeshComponentChecked()->GetTypedOuter<ULevel>())
		{
			World = Level->OwningWorld ? Level->OwningWorld.Get() : Level->GetTypedOuter<UWorld>();
		}
	}
	if (World != nullptr && !UE::SceneGraph::PackedMesh::ShouldCreateRenderStates(World->GetNetMode()))
	{
		return;
	}

	// Resolved once here rather than once per batch: every batch's constructor below reads it back through
	// GetComponentDescriptorInputs when it resolves its own effective descriptor.
	RefreshComponentDescriptorInputs();

	RenderStates.Reserve(PackedMesh->Batches.Num());
	for (int32 BatchIndex = 0; BatchIndex < PackedMesh->Batches.Num(); ++BatchIndex)
	{
		TUniquePtr<FPackedMeshBatchRenderState>& RenderState = RenderStates.Add_GetRef(MakeUnique<FPackedMeshBatchRenderState>(*GetMeshComponentChecked(), *this, BatchIndex));
#if WITH_EDITOR
		// Every batch starts unselected and untinted; a re-initialization (a details edit, an undo, a rebuild in
		// place) otherwise loses whatever this component last set, since the batch itself only learns of it below.
		RenderState->SetRenderAsSelected(bRenderAsSelected);
		RenderState->SetLevelInstanceEditingState(bLevelInstanceEditingState);
#endif // WITH_EDITOR
#if MESH_DRAW_COMMAND_STATS
		RenderState->SetMeshDrawCommandStatsCategory(MeshDrawCommandStatsCategory);
#endif // MESH_DRAW_COMMAND_STATS
	}

	// The batches resolve their descriptor themselves, but not their materials, and PSO precaching runs on a
	// freshly initialized component before it is ever added to the world.
	RefreshBatchMaterials(false);
}

void FMeshEntityComponentImpl_PackedMesh::DestroyRenderStates()
{
	// The removal FScene::RemovePrimitive queues for a batch decrements the attachment counter inside the batch state
	// on the rendering thread, so a state that left the scene can only be deleted once that removal has run. Waiting for
	// it here would flush the rendering thread for every packed mesh component that uninitializes, which entity streaming
	// does for a whole cell in one frame, so such a state is retired instead and freed on a later frame.
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		UE::SceneGraph::PackedMesh::Private::DeleteOrRetire(MoveTemp(RenderState));
	}
	RenderStates.Empty();
}

#if WITH_EDITOR
void FMeshEntityComponentImpl_PackedMesh::SubscribeToPackedMeshRefresh(UPackedMesh& PackedMesh)
{
	UnsubscribeFromPackedMeshRefresh();
	PackedMeshRefreshedHandle = PackedMesh.GetOnRefreshedDelegate().AddRaw(this, &FMeshEntityComponentImpl_PackedMesh::OnPackedMeshRefreshed);
	SubscribedPackedMesh = &PackedMesh;
}

void FMeshEntityComponentImpl_PackedMesh::UnsubscribeFromPackedMeshRefresh()
{
	// A packed mesh marked as garbage still holds the binding, and can still broadcast if it is revived (an undone delete).
	if (UPackedMesh* PackedMesh = SubscribedPackedMesh.Get(/*bEvenIfPendingKill=*/true))
	{
		PackedMesh->GetOnRefreshedDelegate().Remove(PackedMeshRefreshedHandle);
	}
	PackedMeshRefreshedHandle.Reset();
	SubscribedPackedMesh.Reset();
}
#endif // WITH_EDITOR

ECollisionEnabled::Type FMeshEntityComponentImpl_PackedMesh::GetGatedCollisionEnabled(const FPackedMeshBatch& Batch) const
{
	return UE::SceneGraph::PackedMesh::ComputeGatedCollisionEnabled(*GetMeshComponentChecked(), UE::SceneGraph::PackedMesh::GetBatchDescriptorCollisionEnabled(Batch));
}

bool FMeshEntityComponentImpl_PackedMesh::ShouldDeferBatchBodies(const FPackedMeshBatch& Batch, int32 BatchIndex) const
{
	// A part's body setup (read by the gated collision mode and by body creation) stays locked until its build completes,
	// so reading it earlier completes the build on the game thread, and the completion fans out into the batch render
	// state. Only the render state is told when the compile lands (OnBatchMeshCompiled rebuilds the bodies from there),
	// so a batch without one (a dedicated server) reads the body setup right away: with no render state, the completion
	// has nothing of this component to re-enter. A render state the component's detail mode has kept out of the world
	// reads its body setup right away too: the deferred path depends on the render state currently standing in the
	// world, not merely existing and registered as a dependent of its part.
	//
	// A batch still deferred because its render state is in the world can still have its compile completed from here:
	// UpdateBatchBodyTransforms or OnCollisionSettingsChanged reading the gated collision mode of a different, non-deferred
	// batch that shares the same part can force that part's compile to finish, re-entering OnBatchMeshCompiled for the
	// deferred batch's index while the caller is midway through updating a different one. By then the caller has already
	// taken its own reference into PhysicsStates for this call, but OnBatchMeshCompiled neither resizes PhysicsStates nor
	// frees the state it destroys and recreates bodies on, so that reference stays valid; the caller's subsequent update
	// just repeats work OnBatchMeshCompiled already did for the deferred batch.
	return RenderStates.IsValidIndex(BatchIndex) && RenderStates[BatchIndex]->IsAddedToWorld() && Batch.Mesh != nullptr && Batch.Mesh->IsCompiling();
}

void FMeshEntityComponentImpl_PackedMesh::CreatePhysicsStates()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMeshEntityComponentImpl_PackedMesh::CreatePhysicsStates);
	DestroyPhysicsStates();

	const UPackedMesh* PackedMesh = GetPackedMesh();
	verse::mesh_component* MeshComponent = GetMeshComponentChecked();
	UWorld* World = MeshComponent->GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (PackedMesh == nullptr || PhysScene == nullptr)
	{
		return;
	}

	// The scene a rigid body of this component would be added to, as rigid_body finds it.
	TWeakPtr<verse::FVersePhysicsScene> VersePhysicsScene;
	if (verse::entity* Entity = MeshComponent->GetEntity())
	{
		verse::physics_scene_component* PhysicsSceneComponent = verse::physics_scene_component::GetForEntity(Entity);
		if (verse::FVersePhysicsScene* Scene = PhysicsSceneComponent ? PhysicsSceneComponent->GetPhysicsScene() : nullptr)
		{
			VersePhysicsScene = Scene->AsWeak();
		}
	}

	const FTransform ComponentTransform = MeshComponent->GetTransform();
	LastBodyComponentTransform = ComponentTransform;
	while (BodyInstanceOwners.Num() < PackedMesh->Batches.Num())
	{
		BodyInstanceOwners.Add(MakeUnique<FPackedMeshBodyInstanceOwner>(MeshComponent));
	}
	PhysicsStates.Reserve(PackedMesh->Batches.Num());
	for (int32 BatchIndex = 0; BatchIndex < PackedMesh->Batches.Num(); ++BatchIndex)
	{
		const FPackedMeshBatch& Batch = PackedMesh->Batches[BatchIndex];
		TUniquePtr<FPackedMeshBatchPhysicsState> PhysicsState = MakeUnique<FPackedMeshBatchPhysicsState>(*BodyInstanceOwners[BatchIndex], BatchIndex, VersePhysicsScene);
		// The state exists either way so the batch keeps its slot. A compiling part whose batch has a render state gets its
		// bodies later, when the compile lands; a dedicated-server batch has no render state to tell, so its bodies are
		// created synchronously here instead.
		if (!ShouldDeferBatchBodies(Batch, BatchIndex))
		{
			PhysicsState->CreateBodies(Batch, ComponentTransform, GetGatedCollisionEnabled(Batch), *PhysScene);
		}
		PhysicsStates.Add(MoveTemp(PhysicsState));
#if WITH_AUTOMATION_WORKER
		if (const TFunction<void(int32)>& Callback = UE::SceneGraph::PackedMesh::Private::GetPhysicsStateCreatedCallbackForTest())
		{
			Callback(BatchIndex);
		}
#endif // WITH_AUTOMATION_WORKER
	}
}

void FMeshEntityComponentImpl_PackedMesh::DestroyPhysicsStates()
{
	PhysicsStates.Empty();
}

#if WITH_EDITOR
void FMeshEntityComponentImpl_PackedMesh::OnBatchMeshCompiling(int32 BatchIndex)
{
	if (FPackedMeshBatchPhysicsState* PhysicsState = FindPhysicsState(BatchIndex))
	{
		PhysicsState->ResetNavigation();
	}
}

void FMeshEntityComponentImpl_PackedMesh::OnBatchMeshCompiled(int32 BatchIndex)
{
	const UPackedMesh* PackedMesh = GetPackedMesh();
	if (PackedMesh == nullptr || !PackedMesh->Batches.IsValidIndex(BatchIndex))
	{
		return;
	}

	// Materials are resolved even while the component is out of the world: every refresh made while the part compiled
	// was skipped, including the one AddToWorld makes, so a compile landing while the component is being added would
	// otherwise leave the batch on its previous materials.
	if (RenderStates.IsValidIndex(BatchIndex))
	{
		GetMaterialsFromComponent(ComponentOverrideMaterials);
		RenderStates[BatchIndex]->RefreshMaterials(ComponentOverrideMaterials);
	}

	// After an asynchronous compile the batch refreshed its live box before calling here; after a synchronous build the
	// box is refreshed by the CreateRenderState that follows, or by the build's completion broadcast for a batch the detail
	// mode keeps out of the scene, either of which updates the component bounds again.
	if (bAddedToWorld)
	{
		UpdateCachedBounds();
	}

	if (!bAddedToPhysicsScene || !PhysicsStates.IsValidIndex(BatchIndex))
	{
		return;
	}

	UWorld* World = GetMeshComponentChecked()->GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (PhysScene == nullptr)
	{
		return;
	}

	// LastBodyComponentTransform rather than the component's current transform: the transform updates made while the part
	// compiled skipped this batch but kept that transform current, and when the component moved since the last one, the
	// update it signaled moves these bodies along with the others. That update moves nothing when the component ends the
	// frame back at LastBodyComponentTransform, so bodies created at the current transform would stay where it only passed.
	const FPackedMeshBatch& Batch = PackedMesh->Batches[BatchIndex];
	FPackedMeshBatchPhysicsState& PhysicsState = *PhysicsStates[BatchIndex];
	PhysicsState.DestroyBodies();
	PhysicsState.CreateBodies(Batch, LastBodyComponentTransform, GetGatedCollisionEnabled(Batch), *PhysScene);
}

void FMeshEntityComponentImpl_PackedMesh::OnBatchBoundsRefreshed()
{
	// While the component is being added, AddToWorld takes the bounds once every batch is in.
	if (bAddedToWorld)
	{
		UpdateCachedBounds();
	}
}

void FMeshEntityComponentImpl_PackedMesh::OnPackedMeshRefreshed(UPackedMesh& RefreshedPackedMesh, TConstArrayView<FName> OldUniqueMaterialSlotNames)
{
	if (RefreshedPackedMesh.BuildId != StatesBuildId)
	{
		RecreateStatesForRebuiltPackedMesh(OldUniqueMaterialSlotNames);
		return;
	}

	// The refresh may have re-sorted UniqueMaterials, so the component's position-indexed cache is stale until it is
	// re-derived by name; RefreshBatchMaterials below only copies whatever the cache currently holds.
	RemapOwnerMaterialCache(OldUniqueMaterialSlotNames);
	RefreshBatchMaterials(/*bMarkChangedBatchesDirty=*/true);
	if (bAddedToWorld)
	{
		UpdateCachedBounds();
	}
	RefreshBatchesWithReplacedPartMeshes(RefreshedPackedMesh);

	// After the batches whose part changed got new bodies: a redirect may also have repointed a baked material in place, and
	// the shapes of the bodies it left alone still carry the physical materials of the previous one.
	for (const TUniquePtr<FPackedMeshBatchPhysicsState>& PhysicsState : PhysicsStates)
	{
		PhysicsState->RefreshPhysicalMaterials();
	}
}

void FMeshEntityComponentImpl_PackedMesh::RefreshBatchesWithReplacedPartMeshes(const UPackedMesh& PackedMesh)
{
	for (int32 BatchIndex = 0; BatchIndex < PackedMesh.Batches.Num() && BatchIndex < StatesBatchMeshes.Num(); ++BatchIndex)
	{
		UStaticMesh* PartMesh = PackedMesh.Batches[BatchIndex].Mesh;
		const FObjectKey PartMeshKey(PartMesh);
		if (StatesBatchMeshes[BatchIndex] == PartMeshKey)
		{
			continue;
		}
		StatesBatchMeshes[BatchIndex] = PartMeshKey;
		if (RenderStates.IsValidIndex(BatchIndex))
		{
			RenderStates[BatchIndex]->UpdateUnregisteredBuildListener();
		}

		// The refresh reads the new part's bounds, slots and body setup, and skips the first two while it compiles. The object
		// cache still maps the batch to its previous part, so finishing the build does not reach back into this batch.
		if (PartMesh != nullptr && PartMesh->IsCompiling())
		{
			FStaticMeshCompilingManager::Get().FinishCompilation({ PartMesh });
		}
		if (RenderStates.IsValidIndex(BatchIndex))
		{
			RenderStates[BatchIndex]->PostStaticMeshCompilation();
		}
		else
		{
			OnBatchMeshCompiled(BatchIndex);
		}
	}
}

void FMeshEntityComponentImpl_PackedMesh::RecreateStatesForRebuiltPackedMesh(TConstArrayView<FName> OldUniqueMaterialSlotNames)
{
	// Every state is indexed by the previous batches, and the batch now at a given index may hold another mesh or another
	// instance count, so no state may read the new batches: the component leaves the world and the physics scene before
	// anything else, and the material cache is only remapped once the new render states exist, since a material change
	// refreshes every one.
	const bool bWasAddedToWorld = bAddedToWorld;
	const bool bWasAddedToPhysicsScene = bAddedToPhysicsScene;
	RemoveFromPhysicsScene();
	RemoveFromWorld();
	// Also re-subscribes to the packed mesh broadcasting this call, which the delegate supports: a binding added during a
	// broadcast is not called by that broadcast.
	CreateRenderStates();
	RemapOwnerMaterialCache(OldUniqueMaterialSlotNames);
	PrecachePSOs();
	if (bWasAddedToWorld)
	{
		AddToWorld();
	}
	// After AddToWorld, as when the component enters the scene: whether a batch defers its bodies depends on its render
	// state being in the world.
	if (bWasAddedToPhysicsScene)
	{
		AddToPhysicsScene();
	}
}
#endif // WITH_EDITOR

void FMeshEntityComponentImpl_PackedMesh::RefreshComponentDescriptorInputs()
{
	UE::SceneGraph::PackedMesh::ComputeEffectiveDescriptorComponentInputs(*GetMeshComponentChecked(), ComponentDescriptorInputs);
}

void FMeshEntityComponentImpl_PackedMesh::RefreshBatchMaterials(bool bMarkChangedBatchesDirty)
{
	GetMaterialsFromComponent(ComponentOverrideMaterials);
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		const bool bChanged = RenderState->RefreshMaterials(ComponentOverrideMaterials);
		if (bChanged && bMarkChangedBatchesDirty && RenderState->IsAddedToWorld())
		{
			RenderState->AsPrimitive().MarkRenderStateDirty();
		}
	}
}

FBox FMeshEntityComponentImpl_PackedMesh::ComputeLocalBox() const
{
	FBox LocalBox(ForceInit);
	for (const TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		LocalBox += RenderState->GetLocalBox();
	}

	if (!LocalBox.IsValid)
	{
		const UPackedMesh* PackedMesh = GetPackedMesh();
		if (PackedMesh != nullptr && PackedMesh->LocalBounds.IsValid)
		{
			LocalBox = PackedMesh->LocalBounds;
		}
	}
	return LocalBox;
}

void FMeshEntityComponentImpl_PackedMesh::UpdateCachedBounds()
{
	const FBox LocalBox = ComputeLocalBox();
	const FTransform ComponentTransform = GetMeshComponentChecked()->GetTransform();
	if (LocalBox.IsValid)
	{
		CachedBounds = FBoxSphereBounds(LocalBox).TransformBy(ComponentTransform);
	}
	else
	{
		CachedBounds = FBoxSphereBounds(ComponentTransform.GetLocation(), FVector::ZeroVector, 0.f);
	}
}

void FMeshEntityComponentImpl_PackedMesh::AddToWorld()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMeshEntityComponentImpl_PackedMesh::AddToWorld);
	check(!bAddedToWorld);

	if (GetPackedMesh() == nullptr)
	{
		return;
	}

	// The world is not always resolvable when the implementation is created, so the dedicated server gate is
	// re-evaluated here, where the net mode is known. Physics states are still created on a dedicated server, by
	// AddToPhysicsScene.
	const UWorld* World = GetMeshComponentChecked()->GetWorld();
	if (World != nullptr && !UE::SceneGraph::PackedMesh::ShouldCreateRenderStates(World->GetNetMode()))
	{
		DestroyRenderStates();
	}

	RefreshBatchMaterials(false);

	// The scene gates each batch on its effective detail mode before the proxy description re-derives it, and the
	// component's detail mode may have changed while the batch was out of the world, where nothing re-gates it.
	RefreshComponentDescriptorInputs();
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->RefreshEffectiveDescriptor();
		RenderState->AddToWorld();
	}

	bAddedToWorld = true;

	// Taken last, so the component bounds match the boxes the batches ended up with once they are in the world.
	UpdateCachedBounds();
}

void FMeshEntityComponentImpl_PackedMesh::RemoveFromWorld()
{
	if (!bAddedToWorld)
	{
		return;
	}

	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->RemoveFromWorld();
	}
	bAddedToWorld = false;
}

void FMeshEntityComponentImpl_PackedMesh::AddToPhysicsScene()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMeshEntityComponentImpl_PackedMesh::AddToPhysicsScene);
	if (bAddedToPhysicsScene)
	{
		return;
	}

	// Set first: reading a later batch's body setup in CreatePhysicsStates can complete the build of a part that an earlier,
	// deferred batch shares, and OnBatchMeshCompiled only gives that batch its bodies once the component is in the physics scene.
	bAddedToPhysicsScene = true;
	CreatePhysicsStates();
}

void FMeshEntityComponentImpl_PackedMesh::RemoveFromPhysicsScene()
{
	if (!bAddedToPhysicsScene)
	{
		return;
	}

	DestroyPhysicsStates();
	bAddedToPhysicsScene = false;
}

void FMeshEntityComponentImpl_PackedMesh::UpdatePhysicsTransform()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMeshEntityComponentImpl_PackedMesh::UpdatePhysicsTransform);
	// The batches follow the transform through their own render proxy updates; the component-level bounds are refreshed
	// here, the one callback that runs on every transform change whether or not the batches are in the world.
	UpdateCachedBounds();
	UpdateBatchBodyTransforms();
}

void FMeshEntityComponentImpl_PackedMesh::UpdateBatchBodyTransforms()
{
	if (PhysicsStates.IsEmpty())
	{
		return;
	}

	// This runs whenever the transform-changed connector signals, and some signals leave the global transform unchanged
	// (e.g. a reparent that preserves it), so the bodies of an unmoved component must cost no more than the comparison below.
	// Bodies created since the last push stand at LastBodyComponentTransform too, so a component back at it has none to move.
	verse::mesh_component* MeshComponent = GetMeshComponentChecked();
	const FTransform ComponentTransform = MeshComponent->GetTransform();
	if (ComponentTransform.Equals(LastBodyComponentTransform, UE_KINDA_SMALL_NUMBER))
	{
		return;
	}

	const UPackedMesh* PackedMesh = GetPackedMesh();
	UWorld* World = MeshComponent->GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (PackedMesh == nullptr || PhysScene == nullptr)
	{
		return;
	}

	// The batches of an asset can change in place without the refresh broadcast reaching this component (it only exists
	// in the editor, and only the builder and undo raise it), so a different batch count rebuilds the states wholesale
	// rather than walking them with a stale index range.
	if (PhysicsStates.Num() != PackedMesh->Batches.Num())
	{
		CreatePhysicsStates();
		return;
	}

	// Recorded ahead of the batches: reading a batch's gated collision mode below can complete the compile of a part that a
	// deferred batch the loop already skipped shares, and OnBatchMeshCompiled then creates that batch's bodies at
	// LastBodyComponentTransform, which has to be the transform this push leaves every other batch at.
	LastBodyComponentTransform = ComponentTransform;
	for (int32 BatchIndex = 0; BatchIndex < PhysicsStates.Num(); ++BatchIndex)
	{
		const FPackedMeshBatch& Batch = PackedMesh->Batches[BatchIndex];
		// A deferred batch's bodies are left as they are until OnBatchMeshCompiled fires, which always destroys and
		// recreates them unconditionally, so a stale count here self-heals then and needs no check of its own.
		if (ShouldDeferBatchBodies(Batch, BatchIndex))
		{
			continue;
		}

		FPackedMeshBatchPhysicsState& PhysicsState = *PhysicsStates[BatchIndex];
		const ECollisionEnabled::Type GatedCollisionEnabled = GetGatedCollisionEnabled(Batch);
		// A batch can keep its slot and mesh identity while gaining or losing instances (a same-batch-count rebuild in
		// place), which leaves this state's body slots out of step with the batch's own instance-indexed transforms;
		// such a state is rebuilt rather than walked past its old instance count.
		if (PhysicsState.GetNumInstancesBuiltFor() != Batch.GetNumInstances())
		{
			PhysicsState.DestroyBodies();
			PhysicsState.CreateBodies(Batch, ComponentTransform, GatedCollisionEnabled, *PhysScene);
			continue;
		}
		PhysicsState.UpdateBodyTransforms(Batch, ComponentTransform, GatedCollisionEnabled, *PhysScene);
	}
}

/**
 * Whether this material property should be logged now as naming no unique material of the packed mesh. Every
 * component of a Verse class generated against an earlier bake carries the same stale property, so the warning is worth
 * one line per packed mesh and property, not one per component. The cache entry is cleared once the property resolves
 * again, so a bake that drops a slot, restores it, and drops it again is reported both times. Game thread only.
 */
static bool ShouldReportUnresolvedMaterialProperty(const UPackedMesh* PackedMesh, FName PropertyName, bool bUnresolved)
{
	static TSet<TPair<FObjectKey, FName>> ReportedProperties;
	const TPair<FObjectKey, FName> Key(FObjectKey(PackedMesh), PropertyName);
	if (!bUnresolved)
	{
		ReportedProperties.Remove(Key);
		return false;
	}

	// A packed mesh that is unloaded or garbage-collected while a property is unresolved never revisits this function to
	// clear its own entry, so stale entries are pruned here instead, before adding a new one, rather than left to pile up for the session.
	for (auto It = ReportedProperties.CreateIterator(); It; ++It)
	{
		if (It->Key.ResolveObjectPtr() == nullptr)
		{
			It.RemoveCurrent();
		}
	}

	bool bAlreadyReported = false;
	ReportedProperties.Add(Key, &bAlreadyReported);
	return !bAlreadyReported;
}

#if WITH_AUTOMATION_WORKER
bool UE::SceneGraph::PackedMesh::ShouldReportUnresolvedMaterialPropertyForTest(const UPackedMesh& PackedMesh, FName PropertyName, bool bUnresolved)
{
	check(IsInGameThread());
	return ShouldReportUnresolvedMaterialProperty(&PackedMesh, PropertyName, bUnresolved);
}

TSharedPtr<FNavigationElement> UE::SceneGraph::PackedMesh::MakeBatchNavigationElementForTest(verse::mesh_component& Component, int32 BatchIndex)
{
	check(IsInGameThread());
	const FMeshEntityComponentImpl_PackedMesh* PackedMeshImpl = Component.GetImplementationAs<FMeshEntityComponentImpl_PackedMesh>();
	const FPackedMeshBatchPhysicsState* PhysicsState = PackedMeshImpl != nullptr ? PackedMeshImpl->FindPhysicsState(BatchIndex) : nullptr;
	return PhysicsState != nullptr ? PhysicsState->GetNavigation().MakeElementForTest(Component, BatchIndex) : nullptr;
}

int32 UE::SceneGraph::PackedMesh::GetNumBatchNavigationInstancesForTest(verse::mesh_component& Component, int32 BatchIndex)
{
	check(IsInGameThread());
	const FMeshEntityComponentImpl_PackedMesh* PackedMeshImpl = Component.GetImplementationAs<FMeshEntityComponentImpl_PackedMesh>();
	const FPackedMeshBatchPhysicsState* PhysicsState = PackedMeshImpl != nullptr ? PackedMeshImpl->FindPhysicsState(BatchIndex) : nullptr;
	return PhysicsState != nullptr ? PhysicsState->GetNavigation().GetNumInstancesForTest() : 0;
}

void UE::SceneGraph::PackedMesh::SetPhysicsStateCreatedCallbackForTest(TFunction<void(int32 BatchIndex)> Callback)
{
	check(IsInGameThread());
	Private::GetPhysicsStateCreatedCallbackForTest() = MoveTemp(Callback);
}
#endif // WITH_AUTOMATION_WORKER

void FMeshEntityComponentImpl_PackedMesh::SetParameterFromProperty(const FProperty* InProperty)
{
	const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(InProperty);
	if (ObjectProperty == nullptr)
	{
		return;
	}

	verse::mesh_component* MeshComponent = GetMeshComponentChecked();
	verse::material* Material = Cast<verse::material>(ObjectProperty->GetObjectPropertyValue_InContainer(MeshComponent));
	if (Material == nullptr)
	{
		return;
	}

	const FName SlotName = Verse::Names::UEPropToVerseFName(ObjectProperty->GetFName());
	const int32 SlotIndex = GetMaterialSlotIndex(SlotName);
	if (SlotIndex != INDEX_NONE)
	{
		MeshComponent->SetMaterial(Material, SlotIndex);
	}
	if (ShouldReportUnresolvedMaterialProperty(GetPackedMesh(), SlotName, SlotIndex == INDEX_NONE))
	{
		// The property comes from a Verse class generated against an earlier bake of the packed mesh; the override has
		// nothing to land on, so it is dropped rather than applied to an arbitrary slot.
		UE_LOGF(LogPackedMesh, Warning, "mesh_component '%ls': material property '%ls' names no unique material of packed mesh '%ls'; the override is ignored", *MeshComponent->GetPathName(), *SlotName.ToString(), *GetPathNameSafe(GetPackedMesh()));
	}
}

void FMeshEntityComponentImpl_PackedMesh::OnVisualPropertyChanged()
{
	// Visibility, appearance and material overrides all funnel through here; only batches whose effective
	// descriptor or resolved materials changed pay for a proxy rebuild.
	GetMaterialsFromComponent(ComponentOverrideMaterials);
	RefreshComponentDescriptorInputs();
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		const bool bDescriptorChanged = RenderState->RefreshEffectiveDescriptor();
		const bool bMaterialsChanged = RenderState->RefreshMaterials(ComponentOverrideMaterials);
		if ((bDescriptorChanged || bMaterialsChanged) && RenderState->IsAddedToWorld())
		{
			RenderState->AsPrimitive().MarkRenderStateDirty();
		}
	}
}

FBoxSphereBounds FMeshEntityComponentImpl_PackedMesh::GetLocalBounds() const
{
	const FBox LocalBox = ComputeLocalBox();
	return LocalBox.IsValid ? FBoxSphereBounds(LocalBox) : FBoxSphereBounds(ForceInit);
}

void FMeshEntityComponentImpl_PackedMesh::PrecachePSOs()
{
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->AsBaseImpl().PrecachePSOs();
	}
}

void FMeshEntityComponentImpl_PackedMesh::FlushCustomPrimitiveDataToScene()
{
	// Every batch describes its proxy with the component's custom primitive data, so a batch without a proxy picks the
	// current values up once it gets one; the proxies already in the scene are updated here.
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->AsBaseImpl().FlushCustomPrimitiveDataToScene();
	}
}

int32 FMeshEntityComponentImpl_PackedMesh::GetNumMaterials() const
{
	const UPackedMesh* PackedMesh = GetPackedMesh();
	return PackedMesh ? PackedMesh->UniqueMaterials.Num() : 0;
}

int32 FMeshEntityComponentImpl_PackedMesh::GetMaterialSlotIndex(FName InMaterialSlotName) const
{
	const UPackedMesh* PackedMesh = GetPackedMesh();
	return PackedMesh ? PackedMesh->GetUniqueMaterialSlotIndex(InMaterialSlotName) : INDEX_NONE;
}

#if WITH_EDITOR
void FMeshEntityComponentImpl_PackedMesh::SetRenderAsSelected(bool bSelected)
{
	// Cached so CreateRenderStates can reapply it to batches it creates later, which start out unselected on their own.
	bRenderAsSelected = bSelected;
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->SetRenderAsSelected(bSelected);
	}
}

void FMeshEntityComponentImpl_PackedMesh::SetLevelInstanceEditingState(bool bInLevelInstanceEditingState)
{
	// Cached so CreateRenderStates can reapply it to batches it creates later, which start out untinted on their own.
	bLevelInstanceEditingState = bInLevelInstanceEditingState;
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->SetLevelInstanceEditingState(bInLevelInstanceEditingState);
	}
}

void FMeshEntityComponentImpl_PackedMesh::SetHiddenInEditor(bool bHidden)
{
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->SetHiddenInEditor(bHidden);
	}
}

bool FMeshEntityComponentImpl_PackedMesh::IsHiddenInEditor() const
{
	return RenderStates.Num() > 0 && RenderStates[0]->IsHiddenInEditor();
}
#endif // WITH_EDITOR

#if MESH_DRAW_COMMAND_STATS
void FMeshEntityComponentImpl_PackedMesh::SetMeshDrawCommandStatsCategory(FName InCategory)
{
	// Cached so CreateRenderStates can apply it to batches it creates later, which start out uncategorized on their own.
	MeshDrawCommandStatsCategory = InCategory;
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->SetMeshDrawCommandStatsCategory(InCategory);
	}
}
#endif // MESH_DRAW_COMMAND_STATS

void FMeshEntityComponentImpl_PackedMesh::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(ComponentOverrideMaterials);
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->AsBaseImpl().AddReferencedObjects(Collector);
	}
	for (TUniquePtr<FPackedMeshBatchPhysicsState>& PhysicsState : PhysicsStates)
	{
		PhysicsState->AddReferencedObjects(Collector, GetMeshComponent());
	}
}

void FMeshEntityComponentImpl_PackedMesh::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FMeshEntityComponentImpl_PackedMesh) + RenderStates.GetAllocatedSize() + PhysicsStates.GetAllocatedSize() + ComponentOverrideMaterials.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(BodyInstanceOwners.GetAllocatedSize() + BodyInstanceOwners.Num() * sizeof(FPackedMeshBodyInstanceOwner));
	for (const TUniquePtr<FPackedMeshBodyInstanceOwner>& BodyInstanceOwner : BodyInstanceOwners)
	{
		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(BodyInstanceOwner->GetLivePhysicsObjectsAllocatedSize());
	}
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->AsBaseImpl().GetResourceSizeEx(CumulativeResourceSize);
	}
	for (const TUniquePtr<FPackedMeshBatchPhysicsState>& PhysicsState : PhysicsStates)
	{
		PhysicsState->GetResourceSizeEx(CumulativeResourceSize);
	}
}

void FMeshEntityComponentImpl_PackedMesh::OnOwnerBeginDestroy()
{
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->AsBaseImpl().OnOwnerBeginDestroy();
	}
}

bool FMeshEntityComponentImpl_PackedMesh::IsReadyForOwnerFinishDestroy() const
{
	for (const TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		if (!RenderState->AsBaseImpl().IsReadyForOwnerFinishDestroy())
		{
			return false;
		}
	}
	return true;
}

void FMeshEntityComponentImpl_PackedMesh::OnOwnerFinishDestroy()
{
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->AsBaseImpl().OnOwnerFinishDestroy();
	}
}

IPhysicsBodyInstanceOwner* FMeshEntityComponentImpl_PackedMesh::ResolvePhysicsBodyInstanceOwner(Chaos::FConstPhysicsObjectHandle PhysicsObject)
{
	// A caller that only knows the component, such as a client resolving a replicated movement base, has no physics object
	// to look up. Every batch owner reports the component transform, so the first one with a live body answers for all.
	if (PhysicsObject == nullptr)
	{
		for (const TUniquePtr<FPackedMeshBodyInstanceOwner>& BodyInstanceOwner : BodyInstanceOwners)
		{
			if (BodyInstanceOwner->GetBodyInstance() != nullptr)
			{
				return BodyInstanceOwner.Get();
			}
		}
		return nullptr;
	}

	// The handle can outlive its body: a character standing still keeps its floor hit across frames and resolves it again on
	// every walking tick, and since the batch owners outlive their bodies, the base it resolved stays valid across a rebuild
	// that frees the physics object. The handle is therefore only compared by address with the physics objects of this
	// component's live bodies; one that names none of them resolves to nothing, so the caller drops that base and finds a new one.
	for (const TUniquePtr<FPackedMeshBodyInstanceOwner>& BodyInstanceOwner : BodyInstanceOwners)
	{
		if (BodyInstanceOwner->HasLivePhysicsObject(PhysicsObject))
		{
			return BodyInstanceOwner.Get();
		}
	}
	return nullptr;
}

void FMeshEntityComponentImpl_PackedMesh::OnCollisionSettingsChanged()
{
	if (!bAddedToPhysicsScene)
	{
		return;
	}

	const UPackedMesh* PackedMesh = GetPackedMesh();
	verse::mesh_component* MeshComponent = GetMeshComponentChecked();
	UWorld* World = MeshComponent->GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (PackedMesh == nullptr || PhysScene == nullptr)
	{
		return;
	}

	// See UpdateBatchBodyTransforms: the batches of an asset can change in place without the refresh broadcast
	// reaching this component (it only exists in the editor, and only the builder and undo raise it), so a mismatch
	// here rebuilds every state instead of leaving them alone.
	if (PhysicsStates.Num() != PackedMesh->Batches.Num())
	{
		CreatePhysicsStates();
		return;
	}

	// New bodies are created at LastBodyComponentTransform, where the other batches' bodies stand, rather than at the current
	// transform: when the component moved since the last push, the push it signaled moves them along with the others. That
	// push moves nothing when the component ends the frame back at LastBodyComponentTransform, so bodies created at the
	// current transform would stay where the component only passed.
	for (int32 BatchIndex = 0; BatchIndex < PhysicsStates.Num(); ++BatchIndex)
	{
		const FPackedMeshBatch& Batch = PackedMesh->Batches[BatchIndex];
		// A deferred batch's bodies are left as they are until OnBatchMeshCompiled fires, which always destroys and
		// recreates them unconditionally, so a stale count here self-heals then and needs no check of its own.
		if (ShouldDeferBatchBodies(Batch, BatchIndex))
		{
			continue;
		}
		FPackedMeshBatchPhysicsState& PhysicsState = *PhysicsStates[BatchIndex];
		const ECollisionEnabled::Type NewCollisionEnabled = GetGatedCollisionEnabled(Batch);

		// A batch can keep its slot and mesh identity while gaining or losing instances without the refresh broadcast
		// reaching this component (a same-batch-count change that bypasses it), which leaves this state's body slots
		// out of step with the batch's own instance-indexed transforms. CreateBodies already no-ops for a NoCollision
		// gated mode, so it is safe to call unconditionally here too.
		if (PhysicsState.GetNumInstancesBuiltFor() != Batch.GetNumInstances())
		{
			PhysicsState.DestroyBodies();
			PhysicsState.CreateBodies(Batch, LastBodyComponentTransform, NewCollisionEnabled, *PhysScene);
			continue;
		}

		if (NewCollisionEnabled == ECollisionEnabled::NoCollision)
		{
			PhysicsState.DestroyBodies();
		}
		else if (PhysicsState.HasBodies())
		{
			PhysicsState.SetCollisionEnabled(NewCollisionEnabled);
		}
		else
		{
			PhysicsState.CreateBodies(Batch, LastBodyComponentTransform, NewCollisionEnabled, *PhysScene);
		}
	}
}

void FMeshEntityComponentImpl_PackedMesh::OnNavigationSettingsChanged()
{
	if (!bAddedToPhysicsScene)
	{
		return;
	}

	const UPackedMesh* PackedMesh = GetPackedMesh();
	if (PackedMesh == nullptr)
	{
		return;
	}

	// See OnCollisionSettingsChanged: batches changed in place without the refresh broadcast rebuild every state, which
	// registers their navigation against the current settings.
	if (PhysicsStates.Num() != PackedMesh->Batches.Num())
	{
		CreatePhysicsStates();
		return;
	}

	for (int32 BatchIndex = 0; BatchIndex < PhysicsStates.Num(); ++BatchIndex)
	{
		// A deferred batch left navigation when its part started compiling (OnBatchMeshCompiling); OnBatchMeshCompiled
		// rebuilds its bodies and navigation from the current settings.
		if (!ShouldDeferBatchBodies(PackedMesh->Batches[BatchIndex], BatchIndex))
		{
			PhysicsStates[BatchIndex]->RefreshNavigation();
		}
	}
}

void FMeshEntityComponentImpl_PackedMesh::OnDetailModeChanged()
{
	// The component's own detail mode is one of the inputs RefreshDetailModeGate's RefreshEffectiveDescriptor reads below.
	RefreshComponentDescriptorInputs();
	for (TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		RenderState->RefreshDetailModeGate();
	}
}

FPackedMeshBatchRenderState* FMeshEntityComponentImpl_PackedMesh::FindRenderState(int32 BatchIndex) const
{
	for (const TUniquePtr<FPackedMeshBatchRenderState>& RenderState : RenderStates)
	{
		if (RenderState->GetBatchIndex() == BatchIndex)
		{
			return RenderState.Get();
		}
	}
	return nullptr;
}

FPackedMeshBatchPhysicsState* FMeshEntityComponentImpl_PackedMesh::FindPhysicsState(int32 BatchIndex) const
{
	return PhysicsStates.IsValidIndex(BatchIndex) ? PhysicsStates[BatchIndex].Get() : nullptr;
}
