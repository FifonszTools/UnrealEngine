// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshBatchRenderState.h"

#include "AutoRTFM.h"
#include "Components/PrimitiveComponent.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "Engine/EngineTypes.h"
#include "Engine/InstancedStaticMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureStreamingTypes.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "InstanceDataSceneProxy.h"
#include "InstancedStaticMesh/ISMInstanceDataSceneProxy.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "LocalVertexFactory.h"
#include "Materials/IMaterial.h"
#include "Materials/MaterialInterface.h"
#include "Math/UnrealMathUtility.h"
#include "PackedMesh.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "PackedMeshLog.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl_PackedMesh.h"
#include "NaniteSceneProxy.h"
#include "NaniteVertexFactory.h"
#include "ObjectCacheEventSink.h"
#include "PrimitiveComponentHelper.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "PSOPrecache.h"
#include "Rendering/NaniteResourcesHelper.h"
#include "RenderTransform.h"
#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"
#include "SceneInterface.h"
#include "StaticMeshComponentHelper.h"
#include "StaticMeshEngineData.h"
#include "StaticMeshResources.h"
#include "Templates/Tuple.h"
#include "Templates/TypeHash.h"
#include "UObject/ObjectKey.h"
#include "UObject/UObjectGlobals.h"

FPackedMeshBatchRenderState::FPackedMeshBatchRenderState(verse::mesh_component& InOwner, FMeshEntityComponentImpl_PackedMesh& InOwnerImpl, int32 InBatchIndex)
	: FMeshEntityComponentImpl(InOwner)
	, OwnerImpl(&InOwnerImpl)
	, BatchIndex(InBatchIndex)
{
	// Instance transforms are baked relative to the primitive transform (GPU scene asserts they match), so a
	// transform update has to rebuild the proxy rather than patch the primitive matrix.
	PrimitiveSceneDesc.bRecreateProxyOnUpdateTransform = true;
	SceneProxyDesc.bIsInstancedStaticMesh = true;
	SceneProxyDesc.Mobility = EComponentMobility::Static;
	RefreshEffectiveDescriptor();
	RefreshLiveBounds();
	RefreshTextureStreamingInstanceScale();

#if WITH_EDITOR
	// Registered here rather than left to CreateRenderState: a batch the component's net mode or detail mode keeps
	// out of the world forever never reaches CreateRenderState, but still owns a part whose rebuild or recompile the
	// editor needs to fan out to. The destructor unregisters unconditionally regardless of which path registered it.
	FObjectCacheEventSink::NotifyStaticMeshChanged_Concurrent(this);
	UpdateUnregisteredBuildListener();
#endif
}

FPackedMeshBatchRenderState::~FPackedMeshBatchRenderState()
{
#if WITH_EDITOR
	// Batch states are deleted whenever the owning implementation rebuilds them, long before the owning component is
	// destroyed, so the object cache entry keyed on this address has to go with them or the mesh rebuild fan-out
	// would call into freed memory. A retired state already left in Retire; removing the key again is harmless.
	FObjectCacheEventSink::NotifyStaticMeshComponentDestroyed_Concurrent(this);

	if (UStaticMesh* ListenedMesh = UnregisteredBuildMesh.Get(/*bEvenIfPendingKill=*/true))
	{
		ListenedMesh->OnPostMeshBuild().Remove(UnregisteredBuildListener);
	}
#endif
}

bool FPackedMeshBatchRenderState::MayReceivePSOPrecacheCompletion(bool bOwnerDestroyed) const
{
	// Ahead of the owner test: the deferred precache runs on this state at commit whether or not its component is still valid.
	if (bPSOPrecacheDispatchPending)
	{
		return true;
	}

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	if (bOwnerDestroyed)
	{
		return false;
	}

	// Every precache that dispatches a completion task counts a job set. The task keeps a raw pointer to this state and
	// calls back into it once the PSOs compiled, as long as the owning component is valid, but records its job set only
	// when it also finds the component in a world. Job sets can also complete out of order, so a recorded job set proves
	// the task done only when it was the one task dispatched; in any other case only the component going away does.
	// The completed job set is an atomic, which closed transactional code must not touch.
	return AutoRTFM::Open([this]() -> bool
	{
		return LatestPSOPrecacheJobSet > 1 || (LatestPSOPrecacheJobSet == 1 && LatestPSOPrecacheJobSetCompleted.load() != 1);
	});
#else
	return false;
#endif
}

void FPackedMeshBatchRenderState::Retire()
{
	OwnerImpl = nullptr;

#if WITH_EDITOR
	FObjectCacheEventSink::NotifyStaticMeshComponentDestroyed_Concurrent(this);

	if (UStaticMesh* ListenedMesh = UnregisteredBuildMesh.Get(/*bEvenIfPendingKill=*/true))
	{
		ListenedMesh->OnPostMeshBuild().Remove(UnregisteredBuildListener);
	}
	UnregisteredBuildListener.Reset();
	UnregisteredBuildMesh.Reset();
#endif
}

void FPackedMeshBatchRenderState::AddToWorld()
{
	Super::AddToWorld();
#if WITH_EDITOR
	UpdateUnregisteredBuildListener();
#endif
}

void FPackedMeshBatchRenderState::RemoveFromWorld()
{
	Super::RemoveFromWorld();
#if WITH_EDITOR
	UpdateUnregisteredBuildListener();
#endif
}

void FPackedMeshBatchRenderState::PrecachePSOs()
{
	// Inside a closed transaction the base defers its work to the commit and captures this state, so a component
	// initialized and uninitialized in the same transaction would drop the state before that work ran; until the commit,
	// the state counts as reachable and is retired rather than freed. On abort, the flag rolls back with the rest.
	bPSOPrecacheDispatchPending = true;
	Super::PrecachePSOs();
	AutoRTFM::OnCommit([this]()
	{
		bPSOPrecacheDispatchPending = false;
	});
}

bool FPackedMeshBatchRenderState::RefreshEffectiveDescriptor()
{
	const FPackedMeshBatch* Batch = GetBatch();
	if (Batch == nullptr || GetMeshComponent() == nullptr || OwnerImpl == nullptr)
	{
		return false;
	}

	// The component-side inputs are resolved once per refresh sweep by the owning implementation, not per batch:
	// every batch of the same component would otherwise repeat the same reflection lookups for an identical answer.
	FSoftISMComponentDescriptor NewEffective;
	UE::SceneGraph::PackedMesh::ComputeEffectiveDescriptor(OwnerImpl->GetComponentDescriptorInputs(), Batch->Descriptor, NewEffective);
	if (NewEffective == EffectiveDescriptor)
	{
		return false;
	}

	EffectiveDescriptor = NewEffective;
	return true;
}

UPackedMesh* FPackedMeshBatchRenderState::GetPackedMesh() const
{
	const verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? Cast<UPackedMesh>(MeshComponent->GetUEAsset()) : nullptr;
}

const FPackedMeshBatch* FPackedMeshBatchRenderState::GetBatch() const
{
	const UPackedMesh* PackedMesh = GetPackedMesh();
	return PackedMesh && PackedMesh->Batches.IsValidIndex(BatchIndex) ? &PackedMesh->Batches[BatchIndex] : nullptr;
}

UStaticMesh* FPackedMeshBatchRenderState::GetStaticMesh() const
{
	const FPackedMeshBatch* Batch = GetBatch();
	return Batch ? Batch->Mesh.Get() : nullptr;
}

/**
 * Whether the slot-count mismatch of this batch of the packed mesh should be logged now. Every component drawing the
 * packed mesh shares its batches, so the warning is worth one line per batch of the asset, not one per component or per
 * material refresh. The cache entry is cleared once the mismatch is gone, so a mesh that drifts, gets fixed, and
 * drifts again is reported both times instead of only the first. Game thread only, like every material refresh.
 */
static bool ShouldReportSlotCountMismatch(const UPackedMesh& PackedMesh, int32 BatchIndex, bool bMismatched)
{
	static TSet<TPair<FObjectKey, int32>> ReportedBatches;
	const TPair<FObjectKey, int32> Key(FObjectKey(&PackedMesh), BatchIndex);
	if (!bMismatched)
	{
		ReportedBatches.Remove(Key);
		return false;
	}

	// A packed mesh that is unloaded or garbage-collected while mismatched never revisits this function to clear its own
	// entry, so a growing entry is pruned here instead, before adding a new one, rather than left to grow for the session.
	for (auto It = ReportedBatches.CreateIterator(); It; ++It)
	{
		if (It->Key.ResolveObjectPtr() == nullptr)
		{
			It.RemoveCurrent();
		}
	}

	bool bAlreadyReported = false;
	ReportedBatches.Add(Key, &bAlreadyReported);
	return !bAlreadyReported;
}

bool FPackedMeshBatchRenderState::RefreshMaterials(TConstArrayView<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials)
{
	const UStaticMesh* Mesh = GetStaticMesh();
	if (Mesh != nullptr && Mesh->IsCompiling())
	{
		// Reading the slots of a mesh whose build still holds them completes that build on the game thread, and the
		// completion fans out into this batch while its caller is still running. They are resolved once the build has
		// completed instead: by PostStaticMeshCompilation, or by AddToWorld for a batch not yet in the scene.
		return false;
	}

	TArray<TObjectPtr<UMaterialInterface>> NewMaterials;
	const UPackedMesh* PackedMesh = GetPackedMesh();
	const FPackedMeshBatch* Batch = GetBatch();
	if (PackedMesh != nullptr && Batch != nullptr && Mesh != nullptr)
	{
		const int32 NumSlots = Mesh->GetStaticMaterials().Num();
		if (ShouldReportSlotCountMismatch(*PackedMesh, BatchIndex, NumSlots != Batch->MaterialSlotToUniqueMaterial.Num()))
		{
			UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls' batch %d was baked against %d material slots of '%ls', which now has %d; overrides are matched by slot name, and an override whose slot no longer exists is dropped", *PackedMesh->GetPathName(), BatchIndex, Batch->MaterialSlotToUniqueMaterial.Num(), *Mesh->GetPathName(), NumSlots);
		}
		NewMaterials.Reserve(NumSlots);
		for (int32 SlotIndex = 0; SlotIndex < NumSlots; ++SlotIndex)
		{
			// An explicit bake-time override is found by slot name. A slot left on its mesh default renders that live
			// default (a null entry here), but a component override still reaches it through the unique material the
			// default maps to, which is what a Verse material field names.
			int32 UniqueIndex = Batch->ResolveUniqueMaterial(*Mesh, SlotIndex);
			const bool bExplicitOverride = UniqueIndex != INDEX_NONE;
			if (!bExplicitOverride)
			{
				UniqueIndex = PackedMesh->UniqueMaterials.IndexOfByKey(Mesh->GetMaterial(SlotIndex));
			}

			UMaterialInterface* Material = nullptr;
			if (UniqueIndex != INDEX_NONE && ComponentOverrideMaterials.IsValidIndex(UniqueIndex) && ComponentOverrideMaterials[UniqueIndex] != nullptr)
			{
				Material = ComponentOverrideMaterials[UniqueIndex].Get();
			}
			else if (bExplicitOverride && PackedMesh->UniqueMaterials.IsValidIndex(UniqueIndex))
			{
				Material = PackedMesh->UniqueMaterials[UniqueIndex].Get();
			}
			NewMaterials.Add(Material);
		}
	}

	if (NewMaterials == ResolvedMaterials)
	{
		return false;
	}

	if (IsRenderStateCreated())
	{
		for (const TObjectPtr<UMaterialInterface>& ReplacedMaterial : ResolvedMaterials)
		{
			if (ReplacedMaterial != nullptr)
			{
				ReplacedLiveMaterials.AddUnique(ReplacedMaterial);
			}
		}
	}
	ResolvedMaterials = MoveTemp(NewMaterials);

	// The description keeps its own copy of the materials, so it has to be refreshed after every reassignment.
	SceneProxyDesc.SetOverrideMaterials(ResolvedMaterials);
	return true;
}

void FPackedMeshBatchRenderState::InitializeSceneProxyDescDynamicProperties()
{
	Super::InitializeSceneProxyDescDynamicProperties();
	InitializeSceneProxyDescBatchProperties();
}

bool FPackedMeshBatchRenderState::InitializeSceneProxyDescBatchProperties()
{
	const FPackedMeshBatch* Batch = GetBatch();
	if (Batch == nullptr || Batch->Mesh == nullptr)
	{
		return false;
	}

	SceneProxyDesc.StaticMesh = Batch->Mesh;
	SceneProxyDesc.BodySetup = Batch->Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup();
	if (const FStaticMeshRenderData* RenderData = Batch->Mesh->GetRenderData())
	{
		SceneProxyDesc.NaniteResources = RenderData->GetNaniteResources();
	}
	if (const verse::mesh_component* MeshComponent = GetMeshComponent())
	{
		SceneProxyDesc.bCollisionEnabled = MeshComponent->IsCollidable();
	}
	SceneProxyDesc.SetOverrideMaterials(ResolvedMaterials);

	// The effective descriptor replaces the component-wide appearance the base copied in: runtime gates ANDed,
	// authored appearance from the batch unless the component property left its class default.
	RefreshEffectiveDescriptor();
	UE::SceneGraph::PackedMesh::ApplyEffectiveDescriptor(EffectiveDescriptor, *Batch, RuntimeVirtualTexturePointers, SceneProxyDesc);
	return true;
}

UMaterialInterface* FPackedMeshBatchRenderState::GetMaterial(int32 InIndex) const
{
	// The Nanite proxy shades with the materials of its audit, which swaps in each slot's Nanite override, so everything else
	// reading the slots (the per-instance data flags, the bounds padding, PSO precaching, texture streaming) has to see the
	// override too. The helper applies it the same way it does for a static mesh component.
	IMaterial* Material = FStaticMeshComponentHelper::GetMaterial(*this, InIndex);
	return Material ? Material->GetSourceAsset() : nullptr;
}

TConstArrayView<TObjectPtr<UMaterialInterface>> FPackedMeshBatchRenderState::GetOverrideMaterials() const
{
	return ResolvedMaterials;
}

// FStaticMeshComponentHelper reads an OverrideMaterials member whenever one is reachable, and calls GetOverrideMaterials only
// otherwise. The base's own array, which a batch never fills, is protected; were it reachable, the helper would read it and
// every slot would lose its override.
static_assert(!HasOverridesMaterialsMember<FPackedMeshBatchRenderState>, "FStaticMeshComponentHelper has to resolve a batch's slots through FPackedMeshBatchRenderState::GetOverrideMaterials");

bool FPackedMeshBatchRenderState::UseNaniteOverrideMaterials(bool bDoingMaterialAudit) const
{
	return Nanite::FNaniteResourcesHelper::UseNaniteOverrideMaterials(*this, bDoingMaterialAudit);
}

int32 FPackedMeshBatchRenderState::GetNumMaterials() const
{
	const UStaticMesh* Mesh = GetStaticMesh();
	return Mesh ? Mesh->GetStaticMaterials().Num() : 0;
}

bool FPackedMeshBatchRenderState::RefreshLiveBounds()
{
	if (!bLiveBoundsDirty)
	{
		// Neither the mesh bounds nor the baked instance transforms have changed since the last time this answered,
		// so a render state recreated for an unrelated reason (visibility, material, detail mode) reuses the box
		// instead of walking every instance again.
		return false;
	}

	const FPackedMeshBatch* Batch = GetBatch();
	if (Batch != nullptr && Batch->Mesh != nullptr && Batch->Mesh->IsCompiling())
	{
		// Reading the bounds of a mesh whose build still holds them completes that build on the game thread, and the
		// completion fans out into this batch while its caller is still running. The previous box stands, and stays
		// marked dirty, until the build has completed: PostStaticMeshCompilation, or the next CreateRenderState, tries
		// again. Nothing was recomputed here, so this reports no refresh.
		return false;
	}

	LiveLocalBounds = FBox(ForceInit);
	bLiveBoundsDirty = false;
	if (Batch == nullptr || Batch->Mesh == nullptr)
	{
		return true;
	}

	// A mesh that has never been built reports empty bounds; the baked box stays the answer until it has some.
	const FBoxSphereBounds MeshBounds = Batch->Mesh->GetBounds();
	if (MeshBounds.SphereRadius <= 0.0f)
	{
		return true;
	}

	const FBox MeshBox = MeshBounds.GetBox();
	const int32 NumInstances = Batch->GetNumInstances();
	for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
	{
		LiveLocalBounds += MeshBox.TransformBy(Batch->GetInstanceTransform(InstanceIndex));
	}
	return true;
}

void FPackedMeshBatchRenderState::RefreshTextureStreamingInstanceScale()
{
	const FPackedMeshBatch* Batch = GetBatch();
	const int32 NumInstances = Batch != nullptr ? Batch->GetNumInstances() : 0;
	if (NumInstances == 0)
	{
		CachedTextureStreamingInstanceScale = 1.0f;
		return;
	}

	// Same surface-coverage weighting as UInstancedStaticMeshComponent::GetTextureStreamingTransformScale: an instance
	// with a bigger footprint pulls the average toward its own scale instead of every instance counting equally.
	float WeightedAxisScaleSum = 0.0f;
	float WeightSum = 0.0f;
	for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
	{
		const float AxisScale = Batch->GetInstanceTransform(InstanceIndex).GetMaximumAxisScale();
		const float Weight = AxisScale;
		WeightedAxisScaleSum += AxisScale * Weight;
		WeightSum += Weight;
	}

	CachedTextureStreamingInstanceScale = WeightSum > UE_SMALL_NUMBER ? WeightedAxisScaleSum / WeightSum : 1.0f;
}

FBox FPackedMeshBatchRenderState::GetLocalBox() const
{
	if (LiveLocalBounds.IsValid)
	{
		return LiveLocalBounds;
	}

	const FPackedMeshBatch* Batch = GetBatch();
	return Batch != nullptr ? Batch->LocalBounds : FBox(ForceInit);
}

float FPackedMeshBatchRenderState::GetTextureStreamingTransformScale() const
{
	const FPackedMeshBatch* Batch = GetBatch();
	if (Batch == nullptr || Batch->GetNumInstances() == 0)
	{
		// With no instance to spread across the bounds, assume a scale of 1 rather than let the component's own
		// scale leak through unchallenged, matching UInstancedStaticMeshComponent's own zero-instance case.
		return 1.0f;
	}

	// The render transform's own scale is read live, since it changes on every move; the per-instance factor only
	// changes when the batch itself does, so it is cached instead of walked again on every streaming update.
	return GetRenderMatrix().GetMaximumAxisScale() * CachedTextureStreamingInstanceScale;
}

FBoxSphereBounds FPackedMeshBatchRenderState::ComputeBounds(const FTransform& LocalToWorld) const
{
	const FBox LocalBox = GetLocalBox();
	if (LocalBox.IsValid)
	{
		return FBoxSphereBounds(LocalBox).TransformBy(LocalToWorld);
	}

	return FBoxSphereBounds(LocalToWorld.GetLocation(), FVector::ZeroVector, 0.f);
}

// The editor enumerates the dependents of a static mesh through the object cache when the mesh is edited, rebuilt or
// finishes compiling. A batch has to register there like any other static mesh component, or none of those
// notifications reach it.
void FPackedMeshBatchRenderState::CreateRenderState(FRegisterComponentContext* Context)
{
#if WITH_EDITOR
	FObjectCacheEventSink::NotifyStaticMeshChanged_Concurrent(this);

	// A synchronous mesh build recreates the batch without calling PostStaticMeshCompilation, so the component bounds
	// follow the refreshed box from here; a recreate for an unrelated reason (visibility, material, detail mode)
	// leaves the box untouched and skips the component-wide recompute.
	if (RefreshLiveBounds() && OwnerImpl != nullptr)
	{
		OwnerImpl->OnBatchBoundsRefreshed();
	}
#else
	RefreshLiveBounds();
#endif
	Super::CreateRenderState(Context);
}

void FPackedMeshBatchRenderState::DestroyRenderState()
{
	// Unlike a static mesh component, this leaves the object cache alone: the batch keeps its mesh, so the registration the
	// constructor and CreateRenderState made still stands.
	Super::DestroyRenderState();

	// The proxy that drew them is out of the scene, and the next one is built from ResolvedMaterials.
	ReplacedLiveMaterials.Empty();
}

void FPackedMeshBatchRenderState::OnOwnerBeginDestroy()
{
	Super::OnOwnerBeginDestroy();

#if WITH_EDITOR
	// Key-only: a changed notification would drop the entry of a component being destroyed all the same, but dereferences this
	// state when it is drained.
	FObjectCacheEventSink::NotifyStaticMeshComponentDestroyed_Concurrent(this);
#endif
}

bool FPackedMeshBatchRenderState::ShouldCreateRenderState() const
{
	const FPackedMeshBatch* Batch = GetBatch();
	if (Batch == nullptr || Batch->Mesh == nullptr || Batch->GetNumInstances() == 0)
	{
		return false;
	}
	if (Batch->Mesh->IsCompiling())
	{
		// No render data yet; PostStaticMeshCompilation recreates the state when it lands.
		return false;
	}

	return IsAllowedByDetailMode();
}

bool FPackedMeshBatchRenderState::IsAllowedByDetailMode() const
{
	// Same gate as mesh_component::IsAllowedByDetailMode, applied per batch through the effective descriptor.
	static const IConsoleVariable* DetailModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode"));
	const int32 WorldDetailMode = DetailModeCVar ? DetailModeCVar->GetInt() : static_cast<int32>(DM_Epic);
	return static_cast<int32>(EffectiveDescriptor.DetailMode.GetValue()) <= WorldDetailMode;
}

void FPackedMeshBatchRenderState::RefreshDetailModeGate()
{
	// The component's detail mode feeds the effective one, and changing it does not go through OnVisualPropertyChanged.
	RefreshEffectiveDescriptor();
	if (!IsAddedToWorld())
	{
		return;
	}

	// Measured against the proxy the batch has rather than a remembered answer, since every refusal leaves it without one;
	// a rebuild that something other than the detail mode still refuses is simply dropped again. The rebuild waits for the
	// end-of-frame render update and only queues the scene removal, so re-gating every batch costs no render flush.
	const bool bHasProxy = GetSceneProxy() != nullptr;
	const bool bGatedOut = bHasProxy && !IsAllowedByDetailMode();
	const bool bGatedIn = !bHasProxy && ShouldCreateRenderState();
	if (bGatedOut || bGatedIn)
	{
		MarkRenderStateDirty();
	}
}

void FPackedMeshBatchRenderState::BuildInstanceData()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPackedMeshBatchRenderState::BuildInstanceData);

	const FPackedMeshBatch& Batch = *GetBatch();
	const int32 NumInstances = Batch.GetNumInstances();

	FInstanceSceneDataBuffers InstanceSceneDataBuffers{};
	const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(this));
	FInstanceSceneDataBuffers::FWriteView View = InstanceSceneDataBuffers.BeginWriteAccess(AccessTag);

	// Must be the exact matrix the primitive was registered with, or the GPU scene upload asserts.
	InstanceSceneDataBuffers.SetPrimitiveLocalToWorld(PrimitiveSceneDesc.RenderMatrix, AccessTag);

	const FPrimitiveMaterialPropertyDescriptor MaterialDesc = FPrimitiveComponentHelper::GetUsedMaterialPropertyDesc(*this, GetScene()->GetShaderPlatform());
	const float LocalAbsMaxDisplacement = FMath::Max(-MaterialDesc.MinMaxMaterialDisplacement.X, MaterialDesc.MinMaxMaterialDisplacement.Y) + MaterialDesc.MaxWorldPositionOffsetDisplacement;
	const FVector3f PadExtent = FISMCInstanceDataSceneProxy::GetLocalBoundsPadExtent(View.PrimitiveToRelativeWorld, LocalAbsMaxDisplacement);
	FRenderBounds InstanceLocalBounds = Batch.Mesh->GetBounds();
	InstanceLocalBounds.Min -= PadExtent;
	InstanceLocalBounds.Max += PadExtent;
	View.InstanceLocalBounds.Add(InstanceLocalBounds);

	View.InstanceToPrimitiveRelative.Reserve(NumInstances);
	for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
	{
		FRenderTransform LocalToPrimitiveRelative = FRenderTransform(Batch.GetInstanceTransform(InstanceIndex).ToMatrixWithScale()) * View.PrimitiveToRelativeWorld;
		LocalToPrimitiveRelative.Orthogonalize();
		View.InstanceToPrimitiveRelative.Add(LocalToPrimitiveRelative);
	}

	View.Flags.bHasPerInstanceCustomData = MaterialDesc.bAnyMaterialHasPerInstanceCustomData && Batch.NumCustomDataFloats > 0 && Batch.HasConsistentCustomData();
	if (View.Flags.bHasPerInstanceCustomData)
	{
		View.NumCustomDataFloats = Batch.NumCustomDataFloats;
		View.InstanceCustomData = Batch.PerInstanceCustomData;
	}

	View.Flags.bHasPerInstanceRandom = MaterialDesc.bAnyMaterialHasPerInstanceRandom && Batch.PerInstanceRandomIDs.Num() == NumInstances;
	if (View.Flags.bHasPerInstanceRandom)
	{
		View.InstanceRandomIDs = Batch.PerInstanceRandomIDs;
	}

	InstanceSceneDataBuffers.EndWriteAccess(AccessTag);
	InstanceSceneDataBuffers.ValidateData();

	InstanceBufferBytes = NumInstances * (sizeof(FRenderTransform) + sizeof(float) * (View.Flags.bHasPerInstanceCustomData ? Batch.NumCustomDataFloats : 0) + (View.Flags.bHasPerInstanceRandom ? sizeof(float) : 0));

	SceneProxyDesc.InstanceDataSceneProxy = MakeShared<FInstanceDataSceneProxy, ESPMode::ThreadSafe>(MoveTemp(InstanceSceneDataBuffers));
}

FPrimitiveSceneProxy* FPackedMeshBatchRenderState::CreateSceneProxy()
{
	if (!ShouldCreateRenderState())
	{
		return nullptr;
	}

	check(GetWorld());
	FSceneInterface* Scene = GetScene();
	check(Scene);

	InitializeSceneProxyDescDynamicProperties();
	check(SceneProxyDesc.Scene == Scene);
	check(SceneProxyDesc.ComponentId == PrimitiveSceneData.PrimitiveSceneId);

	// The helper owns the mesh, render data, LOD and Nanite fallback preconditions the proxy constructors rely on,
	// and the PSO precache creation strategy; it calls back into CreateStaticMeshSceneProxy once they all hold.
	FStaticMeshComponentHelper::ESceneProxyCreationError SceneProxyCreationError;
	return FStaticMeshComponentHelper::CreateSceneProxy<FPackedMeshBatchRenderState, /*bRenderDataReady=*/false>(*this, &SceneProxyCreationError);
}

FPrimitiveSceneProxy* FPackedMeshBatchRenderState::CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite)
{
	check(GetWorld());
	check(SceneProxyDesc.Scene);

	BuildInstanceData();

	if (bCreateNanite)
	{
		PrimitiveSceneData.SceneProxy = ::new Nanite::FSceneProxy(NaniteMaterials, SceneProxyDesc);
	}
	else
	{
		PrimitiveSceneData.SceneProxy = ::new FInstancedStaticMeshSceneProxy(SceneProxyDesc, SceneProxyDesc.FeatureLevel);
	}

	// Dropping the shared reference lets the render thread free the instance buffers without waiting for GC.
	SceneProxyDesc.InstanceDataSceneProxy.Reset();

	return PrimitiveSceneData.SceneProxy;
}

bool FPackedMeshBatchRenderState::ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const
{
	return SceneProxyDesc.ShouldCreateNaniteProxy(OutNaniteMaterials);
}

bool FPackedMeshBatchRenderState::HasValidNaniteData() const
{
	return SceneProxyDesc.HasValidNaniteData();
}

bool FPackedMeshBatchRenderState::GetForceNaniteForMasked() const
{
	return SceneProxyDesc.bForceNaniteForMasked;
}

bool FPackedMeshBatchRenderState::GetOverrideMinLOD() const
{
	return SceneProxyDesc.bOverrideMinLOD;
}

int32 FPackedMeshBatchRenderState::GetMinLOD() const
{
	return SceneProxyDesc.MinLOD;
}

#if WITH_EDITORONLY_DATA
bool FPackedMeshBatchRenderState::IsDisplayNaniteFallbackMesh() const
{
	return SceneProxyDesc.IsDisplayNaniteFallbackMesh();
}
#endif

bool FPackedMeshBatchRenderState::IsDisallowNanite() const
{
	return SceneProxyDesc.IsDisallowNanite();
}

bool FPackedMeshBatchRenderState::IsForceDisableNanite() const
{
	return SceneProxyDesc.IsForceDisableNanite();
}

bool FPackedMeshBatchRenderState::IsForceNaniteForMasked() const
{
	return SceneProxyDesc.IsForceNaniteForMasked();
}

UMaterialInterface* FPackedMeshBatchRenderState::GetNaniteAuditMaterial(int32 MaterialIndex) const
{
	return SceneProxyDesc.GetNaniteAuditMaterial(MaterialIndex);
}

bool FPackedMeshBatchRenderState::IsReverseCulling() const
{
	return SceneProxyDesc.bReverseCulling;
}

int32 FPackedMeshBatchRenderState::GetForcedLodModel() const
{
	return SceneProxyDesc.GetForcedLodModel();
}

int32 FPackedMeshBatchRenderState::GetWorldPositionOffsetDisableDistance() const
{
	return SceneProxyDesc.GetWorldPositionOffsetDisableDistance();
}

float FPackedMeshBatchRenderState::GetNanitePixelProgrammableDistance() const
{
	return SceneProxyDesc.GetNanitePixelProgrammableDistance();
}

bool FPackedMeshBatchRenderState::EvaluateWorldPositionOffsetInRayTracing() const
{
	return SceneProxyDesc.EvaluateWorldPositionOffsetInRayTracing();
}

void FPackedMeshBatchRenderState::GetMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& OutMaterialSlotOverlayMaterials) const
{
	OutMaterialSlotOverlayMaterials.Reset();
	OutMaterialSlotOverlayMaterials.SetNum(GetNumMaterials());
}

UMaterialInterface* FPackedMeshBatchRenderState::GetOverlayMaterial() const
{
	const FPackedMeshBatch* Batch = GetBatch();
	return Batch != nullptr ? Batch->OverlayMaterial.Get() : nullptr;
}

void FPackedMeshBatchRenderState::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
	// The overlay and the Nanite override drive the per-instance data flags, the WPO bounds padding and the editor's material
	// lookup like any slot material. The helper reports them the way it does for a static mesh component: each slot through
	// GetMaterial, then the base materials ray tracing still shades with where the slots draw their Nanite override, then the
	// overlays with the same rule as PSO precaching: per-slot overlays first, then the global one if any slot has none.
	FStaticMeshComponentHelper::GetUsedMaterials(*this, OutMaterials, bGetDebugMaterials);
}

bool FPackedMeshBatchRenderState::PrepareSceneProxyDescForPSOPrecache()
{
	const UStaticMesh* Mesh = GetStaticMesh();
	if (Mesh == nullptr || Mesh->IsCompiling())
	{
		// Reading the render data of a mesh whose build still holds it completes that build on the game thread, and a mesh
		// that is still compiling has nothing to precache yet.
		return false;
	}

	return InitializeSceneProxyDescBatchProperties();
}

void FPackedMeshBatchRenderState::SetupBatchPSOPrecacheParams(FPSOPrecacheParams& OutParams)
{
	PrepareSceneProxyDescForPSOPrecache();

	OutParams.bRenderInMainPass = SceneProxyDesc.bRenderInMainPass;
	OutParams.bRenderInDepthPass = SceneProxyDesc.bRenderInDepthPass;
	OutParams.bRenderCustomDepth = SceneProxyDesc.bRenderCustomDepth;
	OutParams.bStaticLighting = SceneProxyDesc.bHasStaticLighting;
	OutParams.bUsesIndirectLightingCache = SceneProxyDesc.bHasStaticLighting && SceneProxyDesc.IndirectLightingCacheQuality != ILCQ_Off;
	OutParams.bCastShadow = SceneProxyDesc.CastShadow;
	OutParams.bCastShadowAsTwoSided = SceneProxyDesc.bCastShadowAsTwoSided;
	OutParams.bAffectDynamicIndirectLighting = SceneProxyDesc.bAffectDynamicIndirectLighting;
	OutParams.SetMovable(IsMovableForPSOPrecache(SceneProxyDesc.Mobility));
	OutParams.SetStencilWriteMask(FRendererStencilMaskEvaluation::ToStencilMask(SceneProxyDesc.CustomDepthStencilWriteMask));

	TArray<UMaterialInterface*> UsedMaterials;
	GetUsedMaterials(UsedMaterials);
	for (const UMaterialInterface* Material : UsedMaterials)
	{
		if (Material != nullptr && Material->IsUsingWorldPositionOffset_Concurrent(GMaxRHIShaderPlatform))
		{
			OutParams.bAnyMaterialHasWorldPositionOffset = true;
			break;
		}
	}
}

void FPackedMeshBatchRenderState::CollectBatchPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	if (!PrepareSceneProxyDescForPSOPrecache())
	{
		return;
	}

	const UStaticMesh* Mesh = GetStaticMesh();
	if (Mesh->GetRenderData() == nullptr)
	{
		return;
	}

	// The same choice UInstancedStaticMeshComponent makes: Nanite's vertex factory, else the instanced one on platforms
	// without full GPU scene support, else the local one fed from the GPU scene. A batch never overrides vertex colors,
	// so the mesh's own color buffer is used. The Nanite test is the one CreateSceneProxy runs on the description, run on
	// the batch instead: the description only gets its world, which the test reads, once the proxy is built. GetMaterial runs
	// the same test to hand out each slot's Nanite override, so the requests name the materials the Nanite proxy shades with.
	const bool bUseInstancedVertexFactory = DoesPlatformUseInstancedStaticMeshVertexFactory(GMaxRHIShaderPlatform);
	const FVertexFactoryType* VertexFactoryType = &FLocalVertexFactory::StaticType;
	if (Nanite::FNaniteResourcesHelper::ShouldCreateNaniteProxy(*this, nullptr))
	{
		VertexFactoryType = &FNaniteVertexFactory::StaticType;
	}
	else if (bUseInstancedVertexFactory)
	{
		VertexFactoryType = &FInstancedStaticMeshVertexFactory::StaticType;
	}

	const int32 LightMapCoordinateIndex = Mesh->GetPartial<FStaticMeshEngineData>().GetLightMapCoordinateIndex();
	auto GetVertexElements = [LightMapCoordinateIndex, bUseInstancedVertexFactory](const FStaticMeshLODResources& LODRenderData, int32 LODIndex, bool bSupportsManualVertexFetch, FVertexDeclarationElementList& Elements)
	{
		if (bUseInstancedVertexFactory)
		{
			const FColorVertexBuffer* ColorVertexBuffer = LODRenderData.bHasColorVertexData ? &LODRenderData.VertexBuffers.ColorVertexBuffer : nullptr;
			FInstancedStaticMeshVertexFactory::FDataType Data;
			FInstancedStaticMeshVertexFactory::InitInstancedStaticMeshVertexFactoryComponents(LODRenderData.VertexBuffers, ColorVertexBuffer, nullptr, LightMapCoordinateIndex, bSupportsManualVertexFetch, Data);
			FInstancedStaticMeshVertexFactory::GetVertexElements(GMaxRHIFeatureLevel, EVertexInputStreamType::Default, bSupportsManualVertexFetch, Data, Elements);
		}
		else
		{
			const int32 NumTexCoords = static_cast<int32>(LODRenderData.VertexBuffers.StaticMeshVertexBuffer.GetNumTexCoords());
			const int32 LODLightMapCoordinateIndex = LightMapCoordinateIndex < NumTexCoords ? LightMapCoordinateIndex : NumTexCoords - 1;
			FLocalVertexFactory::FDataType Data;
			LODRenderData.VertexBuffers.InitComponentVF(nullptr, LODLightMapCoordinateIndex, false, Data);
			FLocalVertexFactory::GetVertexElements(GMaxRHIFeatureLevel, EVertexInputStreamType::Default, bSupportsManualVertexFetch, Data, Elements);
		}
	};

	FStaticMeshComponentHelper::CollectPSOPrecacheDataImpl(*this, VertexFactoryType, BasePrecachePSOParams, GetVertexElements, OutParams);
}

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
void FPackedMeshBatchRenderState::SetupPrecachePSOParams(FPSOPrecacheParams& Params)
{
	SetupBatchPSOPrecacheParams(Params);
}

void FPackedMeshBatchRenderState::CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	CollectBatchPSOPrecacheData(BasePrecachePSOParams, OutParams);
}
#endif

UStreamableRenderAsset* FPackedMeshBatchRenderState::GetStreamableNaniteAsset() const
{
	UStaticMesh* Mesh = GetStaticMesh();
	if (Mesh == nullptr || !Mesh->HasValidNaniteData() || !Mesh->GetStreamableResourceState().bSupportsStreaming)
	{
		return nullptr;
	}

	return Mesh;
}

void FPackedMeshBatchRenderState::GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const
{
	UStaticMesh* Mesh = GetStaticMesh();
	if (Mesh == nullptr || Mesh->IsCompiling() || !(Mesh->HasValidRenderData() || Mesh->HasValidNaniteData()))
	{
		return;
	}

	const FBoxSphereBounds& Bounds = GetBounds();
	const int32 NumMaterials = Mesh->GetStaticMaterials().Num();
	for (int32 MaterialIndex = 0; MaterialIndex < NumMaterials; ++MaterialIndex)
	{
		FPrimitiveMaterialInfo MaterialData;
		MaterialData.Material = GetMaterial(MaterialIndex);
		MaterialData.UVChannelData = Mesh->GetUVChannelData(MaterialIndex);
		MaterialData.PackedRelativeBox = PackedRelativeBox_Identity;
		if (MaterialData.IsValid())
		{
			LevelContext.ProcessMaterial(Bounds, MaterialData, GetTextureStreamingTransformScale(), OutStreamingRenderAssets, false);
		}
	}

	if (Mesh->RenderResourceSupportsStreaming() && Mesh->GetRenderAssetType() == EStreamableRenderAssetType::StaticMesh)
	{
		const float TexelFactor = IsRegistered() ? Bounds.SphereRadius * 2.f : 0.f;
		OutStreamingRenderAssets.Emplace(Mesh, Bounds, TexelFactor, PackedRelativeBox_Identity, true, false);
	}
}

void FPackedMeshBatchRenderState::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);

	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FPackedMeshBatchRenderState) - sizeof(FMeshEntityComponentImpl));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(ResolvedMaterials.GetAllocatedSize() + ReplacedLiveMaterials.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedVideoMemoryBytes(InstanceBufferBytes);
}

void FPackedMeshBatchRenderState::AddReferencedObjects(FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(Collector);

	Collector.AddReferencedObjects(ResolvedMaterials);
	Collector.AddReferencedObjects(ReplacedLiveMaterials);
}

#if WITH_AUTOMATION_WORKER
void UE::SceneGraph::PackedMesh::CollectBatchPSOPrecacheData(verse::mesh_component& Component, int32 BatchIndex, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	check(IsInGameThread());
	FMeshEntityComponentImpl_PackedMesh* PackedMeshImpl = Component.GetImplementationAs<FMeshEntityComponentImpl_PackedMesh>();
	if (FPackedMeshBatchRenderState* RenderState = PackedMeshImpl ? PackedMeshImpl->FindRenderState(BatchIndex) : nullptr)
	{
		// Same sequence as FMeshEntityComponentImpl::PrecachePSOs.
		FPSOPrecacheParams BasePrecachePSOParams;
		RenderState->SetupBatchPSOPrecacheParams(BasePrecachePSOParams);
		RenderState->CollectBatchPSOPrecacheData(BasePrecachePSOParams, OutParams);
	}
}

float UE::SceneGraph::PackedMesh::GetBatchTextureStreamingTransformScale(verse::mesh_component& Component, int32 BatchIndex)
{
	check(IsInGameThread());
	FMeshEntityComponentImpl_PackedMesh* PackedMeshImpl = Component.GetImplementationAs<FMeshEntityComponentImpl_PackedMesh>();
	FPackedMeshBatchRenderState* RenderState = PackedMeshImpl ? PackedMeshImpl->FindRenderState(BatchIndex) : nullptr;
	return RenderState ? RenderState->GetTextureStreamingTransformScale() : 1.0f;
}
#endif // WITH_AUTOMATION_WORKER

#if WITH_EDITOR
void FPackedMeshBatchRenderState::OnMeshRebuild(bool bRenderDataChanged)
{
	// An asynchronous build still holds the mesh's properties here, so IsCompiling() tells the two paths apart and the
	// bodies are rebuilt once per build. The live box is not taken here: the build computes the mesh bounds after this
	// call, and the CreateRenderState a synchronous build issues next picks them up; it is marked dirty so that call
	// does not skip past the geometry this rebuild just changed.
	const UStaticMesh* Mesh = GetStaticMesh();
	if (Mesh == nullptr || Mesh->IsCompiling() || OwnerImpl == nullptr)
	{
		return;
	}

	bLiveBoundsDirty = true;
	OwnerImpl->OnBatchMeshCompiled(BatchIndex);

	// The build creates no render state for a batch the detail mode keeps out of the scene, so this one takes the finished
	// box from the build's completion broadcast, which comes once the mesh bounds are computed.
	if (!ShouldCreateRenderState())
	{
		ListenToPartBuilds(GetStaticMesh());
	}
}

void FPackedMeshBatchRenderState::UpdateUnregisteredBuildListener()
{
	// The object cache hands a build only the batches that are in the world, so one that is out of it has to listen itself.
	ListenToPartBuilds(IsAddedToWorld() ? nullptr : GetStaticMesh());
}

void FPackedMeshBatchRenderState::ListenToPartBuilds(UStaticMesh* WantedMesh)
{
	UStaticMesh* ListenedMesh = UnregisteredBuildMesh.Get(/*bEvenIfPendingKill=*/true);
	if (WantedMesh == ListenedMesh)
	{
		return;
	}

	if (ListenedMesh != nullptr)
	{
		ListenedMesh->OnPostMeshBuild().Remove(UnregisteredBuildListener);
	}
	UnregisteredBuildListener.Reset();
	UnregisteredBuildMesh.Reset();

	if (WantedMesh != nullptr)
	{
		UnregisteredBuildListener = WantedMesh->OnPostMeshBuild().AddRaw(this, &FPackedMeshBatchRenderState::OnUnregisteredPartBuilt);
		UnregisteredBuildMesh = WantedMesh;
	}
}

void FPackedMeshBatchRenderState::OnUnregisteredPartBuilt(UStaticMesh* BuiltMesh)
{
	if (OwnerImpl == nullptr)
	{
		return;
	}

	if (IsAddedToWorld())
	{
		// Listened to by OnMeshRebuild for the one synchronous build, which already refreshed the batch's materials and bodies.
		if (!BuiltMesh->IsCompiling() && RefreshLiveBounds())
		{
			OwnerImpl->OnBatchBoundsRefreshed();
		}
		UpdateUnregisteredBuildListener();
		return;
	}

	// An asynchronous build is still compiling here, and its completion is handled where it lands, as for a batch in the world.
	if (BuiltMesh->IsCompiling())
	{
		return;
	}

	bLiveBoundsDirty = true;
	RefreshLiveBounds();
	OwnerImpl->OnBatchMeshCompiled(BatchIndex);
}

void FPackedMeshBatchRenderState::PreStaticMeshCompilation()
{
	if (OwnerImpl != nullptr)
	{
		OwnerImpl->OnBatchMeshCompiling(BatchIndex);
	}
}

void FPackedMeshBatchRenderState::PostStaticMeshCompilation()
{
	// A retired state is out of the world for good, with nothing left to refresh.
	if (OwnerImpl == nullptr)
	{
		return;
	}

	// Bounds, materials and bodies are derived from the mesh, so all three are refreshed from the compiled mesh
	// before the proxy is rebuilt on top of them. Nothing marks the box dirty while an asynchronous build is still
	// running (OnMeshRebuild bails out for it), so it is marked here instead, right before the one refresh that acts on it.
	bLiveBoundsDirty = true;
	RefreshLiveBounds();
	OwnerImpl->OnBatchMeshCompiled(BatchIndex);
	RecreateRenderState();
}
#endif
