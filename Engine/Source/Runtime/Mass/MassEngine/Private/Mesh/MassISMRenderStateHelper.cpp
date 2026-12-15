// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassISMRenderStateHelper.h"

#include "InstanceData/InstanceDataHelpers.h"
#include "InstanceData/InstanceDataManager.h"
#include "InstanceData/InstanceUpdateChangeSet.h"
#include "InstancedStaticMeshComponentHelper.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Math/RandomStream.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshUtils.h"
#include "NaniteSceneProxy.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "StaticMeshComponentLODInfo.h"

void FMassAsyncInstanceDataSceneProxy::InitializeSync()
{
	IncStatCounters();
	FInstanceDataHelpers::InitializeUpdateTaskHeader(UpdateTaskInfo, InstanceSceneDataBuffers.GetHeader());
}

namespace UE::MassEngine::Mesh
{
	FMassElementBitSet MakeISMGroupComposition(const EISMGroupArchetypeFlags Flags)
	{
		FMassElementBitSet Composition;
		if (EnumHasAnyFlags(Flags, EISMGroupArchetypeFlags::Transform))
		{
			Composition.Add<FTransformFragment>();
		}
		Composition.Add<FMassVisualizationMeshFragment>();
		Composition.Add<FMassPrimitiveRenderStateFragment>();
		Composition.Add<FMassRenderPrimitiveFragment>();
		Composition.Add<FMassRenderISMFragment>();
		if (EnumHasAnyFlags(Flags, EISMGroupArchetypeFlags::MaterialOverrides))
		{
			Composition.Add<FMassOverrideMaterialsFragment>();
		}
#if WITH_EDITOR
		if (EnumHasAnyFlags(Flags, EISMGroupArchetypeFlags::EditorMesh))
		{
			Composition.Add<FMassEditorVisualizationFragment>();
		}
#else
		ensureMsgf(!EnumHasAnyFlags(Flags, EISMGroupArchetypeFlags::EditorMesh)
			, TEXT("The editor visualization variant of the ISM group archetype exists in editor builds only"));
#endif // WITH_EDITOR
		return Composition;
	}

	FMassArchetypeHandle CreateISMGroupArchetype(FMassEntityManager& EntityManager, const EISMGroupArchetypeFlags Flags)
	{
		static const FName DebugNames[] =
			{
				"RenderISM",
				"RenderISMwMaterialOverrides",
				"RenderISMwEditorMesh",
				"RenderISMwMaterialOverridesAndEditorMesh",
				"RenderISMwTransform",
				"RenderISMwMaterialOverridesAndTransform",
				"RenderISMwEditorMeshAndTransform",
				"RenderISMwMaterialOverridesAndEditorMeshAndTransform",
			};
		const uint8 VariantIndex = static_cast<uint8>(Flags);
		check(VariantIndex < UE_ARRAY_COUNT(DebugNames));
		FMassArchetypeCreationParams CreationParams(DebugNames[VariantIndex]);
		CreationParams.ChunkMemorySize = ISMGroupArchetypeChunkMemorySize;
		return EntityManager.CreateArchetype(MakeISMGroupComposition(Flags), CreationParams);
	}
}

FMassISMRenderStateHelperBase::FMassISMRenderStateHelperBase(const FMassEntityHandle InEntityHandle
	, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment
	, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderISMFragment& RenderStaticMeshFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment)
{
}

void FMassISMRenderStateHelperBase::ResetSceneProxyDescUnsupportedProperties()
{
	Super::ResetSceneProxyDescUnsupportedProperties();

	// Mutable on purpose: the desc is written below; a const fragment binding would only mask the mutation (TSharedPtr does not propagate const).
	FMassRenderISMFragment& RenderISMFragment = GetMutableRenderISMFragment();

	checkf(RenderISMFragment.InstancedStaticMeshSceneProxyDesc, TEXT("Expecting a valid scene proxy desc"));
	RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy = nullptr;
#if WITH_EDITOR
	RenderISMFragment.InstancedStaticMeshSceneProxyDesc->bHasSelectedInstances = false;
#endif// WITH_EDITOR 
}

void FMassISMRenderStateHelperBase::ReleaseRenderState(FMassDestroyRenderStateContext* Context)
{
	Super::ReleaseRenderState(Context);

	// Drop the desc's ref to InstanceDataSceneProxy so unattached proxies (e.g., FInstanceDataManager) do not retain stale refcounts.
	if (FMassRenderISMFragment* RenderISMFragment = GetEntityManager().GetFragmentDataPtr<FMassRenderISMFragment>(EntityHandle))
	{
		if (RenderISMFragment->InstancedStaticMeshSceneProxyDesc.IsValid())
		{
			RenderISMFragment->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy = nullptr;
		}
	}
}

FPrimitiveSceneProxy* FMassISMRenderStateHelperBase::CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, const bool bCreateNanite)
{
	FMassRenderISMFragment& RenderISMFragment = GetMutableRenderISMFragment();

	check(GetWorld());
	check(RenderISMFragment.InstancedStaticMeshSceneProxyDesc);
	check(RenderISMFragment.InstancedStaticMeshSceneProxyDesc->Scene);

	RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy = PrepareInstanceDataSceneProxy();

	if (bCreateNanite)
	{
		PrimitiveSceneData.SceneProxy = ::new Nanite::FSceneProxy(NaniteMaterials, *RenderISMFragment.InstancedStaticMeshSceneProxyDesc);
	}
	else
	{
		PrimitiveSceneData.SceneProxy = ::new FInstancedStaticMeshSceneProxy(*RenderISMFragment.InstancedStaticMeshSceneProxyDesc
			, RenderISMFragment.InstancedStaticMeshSceneProxyDesc->FeatureLevel);
	}
	return PrimitiveSceneData.SceneProxy;
}

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
void FMassISMRenderStateHelperBase::CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams
	, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	// The engine template reads Component.LODData directly; keep it in the always-empty state LODData documents.
	LODData.Reset();
	FInstancedStaticMeshComponentHelper::CollectPSOPrecacheData(*this, BasePrecachePSOParams, OutParams);
}
#endif

const FMassRenderISMFragment& FMassISMRenderStateHelperBase::GetRenderISMFragment() const
{
	return GetEntityManager().GetFragmentDataChecked<FMassRenderISMFragment>(EntityHandle);
}

FMassRenderISMFragment& FMassISMRenderStateHelperBase::GetMutableRenderISMFragment()
{
	return GetEntityManager().GetFragmentDataChecked<FMassRenderISMFragment>(EntityHandle);
}

FMassPrimitiveRenderPose FMassISMRenderStateHelperBase::GetRenderPose(const FMassEntityView& EntityView) const
{
	// Authored SlotBacked groups carry FTransformFragment (and optional render-pose offsets/overrides).
	// Synthetic DynamicDense, DynamicManaged, and auto-ISM groups omit FTransformFragment so transform-only
	// Mass queries never visit batching entities; they read their fixed GroupTransform from FMassRenderISMFragment.
	if (EntityView.GetFragmentDataPtr<FTransformFragment>() != nullptr)
	{
		return Super::GetRenderPose(EntityView);
	}
	return FMassPrimitiveRenderPose
		{
			.Transform = EntityView.GetFragmentData<FMassRenderISMFragment>().GroupTransform,
			.bRenderOnly = false,
		};
}

EMassRenderStateCreateResult FMassISMRenderStateHelperBase::CreatePrimitiveRenderState(FMassCreateRenderStateContext& Context)
{
	// This covers proxy creation only.
	// For SlotBacked groups, UpdateInstances is owned by UMassDirtyRenderISMInstanceProcessor's drain, which refreshes on the line before it,
	// and a group move refreshes in RefreshFromFragments before the base publishes the transform.
	// The world bounds sit where the group is rendered.
	const FTransform RenderTransform = GetTransform();
	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();
	FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetMutableRenderPrimitiveFragment();
	if (RenderISMFragment.bBoundsAuthored)
	{
		RenderPrimitiveFragment.WorldBounds = RenderPrimitiveFragment.LocalBounds.TransformBy(RenderTransform);
	}
	else
	{
		UE::MassEngine::Mesh::CalculateInstancedStaticMeshBounds(FTransformFragment(RenderTransform), RenderISMFragment
			, RenderPrimitiveFragment.LocalBounds, RenderPrimitiveFragment.WorldBounds);
	}

	return Super::CreatePrimitiveRenderState(Context);
}

UMaterialInterface* FMassISMRenderStateHelperBase::GetOverlayMaterial() const
{
	// Read from the fragment rather than the desc: PSO precaching queries it before a proxy build fills the desc.
	const FMassOverrideMaterialsFragment* OverrideMaterialsFragment = GetOverrideMaterialsFragment();
	return OverrideMaterialsFragment ? OverrideMaterialsFragment->OverlayMaterial.Get() : nullptr;
}

void FMassISMRenderStateHelperBase::InitializeSceneProxyDescDynamicProperties()
{
	FStaticMeshSceneProxyDesc& SceneProxyDesc = GetStaticMeshSceneProxyDesc();
	SceneProxyDesc.OverlayMaterial = GetOverlayMaterial();

	FMassBaseStaticMeshRenderStateHelper::InitializeSceneProxyDescDynamicProperties();

#if WITH_EDITOR
	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();
	SceneProxyDesc.bHasPerInstanceHitProxies = RenderISMFragment.PerInstanceHitProxy.Num() > 0;
#endif // WITH_EDITOR
}

FPrimitiveSceneProxyDesc& FMassISMRenderStateHelperBase::GetSceneProxyDesc()
{
	return GetStaticMeshSceneProxyDesc();
}

const FPrimitiveSceneProxyDesc& FMassISMRenderStateHelperBase::GetSceneProxyDesc() const
{
	return GetStaticMeshSceneProxyDesc();
}

FStaticMeshSceneProxyDesc& FMassISMRenderStateHelperBase::GetStaticMeshSceneProxyDesc()
{
	// Mutable getter: this overload hands out write access to the desc,
	// so resolve the fragment mutably rather than laundering through a const binding.
	FMassRenderISMFragment& RenderISMFragment = GetMutableRenderISMFragment();
	checkf(RenderISMFragment.InstancedStaticMeshSceneProxyDesc, TEXT("Expecting a valid scene proxy desc"));
	return *RenderISMFragment.InstancedStaticMeshSceneProxyDesc;
}

const FStaticMeshSceneProxyDesc& FMassISMRenderStateHelperBase::GetStaticMeshSceneProxyDesc() const
{
	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();
	checkf(RenderISMFragment.InstancedStaticMeshSceneProxyDesc, TEXT("Expecting a valid scene proxy desc"));
	return *RenderISMFragment.InstancedStaticMeshSceneProxyDesc;
}

int32 FMassISMRenderStateHelperBase::GetEntitySourceTypeId() const
{
	return UE::StateStream::GetSourceTypeId<FMassISMRenderStateHelper>();
}

//-----------------------------------------------------------------------------
// FMassISMRenderStateHelper
//-----------------------------------------------------------------------------
FMassISMRenderStateHelper::FMassISMRenderStateHelper(const FMassEntityHandle InEntityHandle
	, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment
	, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderISMFragment& RenderStaticMeshFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment, RenderStaticMeshFragment)
{
}

TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe>& FMassISMRenderStateHelper::BuildInstanceData()
{
	FInstanceSceneDataBuffers InstanceSceneDataBuffers{};
	const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(this));
	const auto View = InstanceSceneDataBuffers.BeginWriteAccess(AccessTag);

	// PrimitiveLocalToWorld
	InstanceSceneDataBuffers.SetPrimitiveLocalToWorld(GetRenderMatrix(), AccessTag);

	// InstanceLocalBounds
	const FPrimitiveMaterialPropertyDescriptor PrimitiveMaterialDesc = GetUsedMaterialPropertyDesc(GetScene()->GetShaderPlatform());
	const float LocalAbsMaxDisplacement = FMath::Max(-PrimitiveMaterialDesc.MinMaxMaterialDisplacement.X, PrimitiveMaterialDesc.MinMaxMaterialDisplacement.Y) + PrimitiveMaterialDesc.MaxWorldPositionOffsetDisplacement;
	const FVector3f PadExtent = FISMCInstanceDataSceneProxy::GetLocalBoundsPadExtent(View.PrimitiveToRelativeWorld, LocalAbsMaxDisplacement);
	FRenderBounds InstanceLocalBounds = GetStaticMesh()->GetBounds();
	InstanceLocalBounds.Min -= PadExtent;
	InstanceLocalBounds.Max += PadExtent;
	check(!View.Flags.bHasPerInstanceLocalBounds);
	View.InstanceLocalBounds.Add(InstanceLocalBounds);

	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();

	// LocalToPrimitiveRelativeWorld
	View.InstanceToPrimitiveRelative.Reserve(RenderISMFragment.PerInstanceSMData.Num());
	for (const auto& SM : RenderISMFragment.PerInstanceSMData)
	{
		FRenderTransform InstanceToPrimitive = SM.Transform;
		FRenderTransform LocalToPrimitiveRelativeWorld = InstanceToPrimitive * View.PrimitiveToRelativeWorld;
		LocalToPrimitiveRelativeWorld.Orthogonalize();
		View.InstanceToPrimitiveRelative.Add(LocalToPrimitiveRelativeWorld);
	}

	// InstanceCustomData
	View.InstanceCustomData = RenderISMFragment.PerInstanceSMCustomData;
	View.NumCustomDataFloats = RenderISMFragment.PerInstanceSMCustomData.Num() && RenderISMFragment.PerInstanceSMData.Num() ? RenderISMFragment.PerInstanceSMCustomData.Num() / RenderISMFragment.PerInstanceSMData.Num() : 0;
	View.Flags.bHasPerInstanceCustomData = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceCustomData && View.NumCustomDataFloats != 0;
	if (!View.Flags.bHasPerInstanceCustomData)
	{
		View.NumCustomDataFloats = 0;
		View.InstanceCustomData.Reset();
	}

	// InstanceRandomIDs
	View.Flags.bHasPerInstanceRandom = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceRandom && (RenderISMFragment.PerInstanceSMData.Num() > 0);
	if (View.Flags.bHasPerInstanceRandom)
	{
		UE::MassEngine::Mesh::BuildInstanceRandomIDs(RenderISMFragment, View.InstanceRandomIDs);
	}

#if WITH_EDITOR
	// Hit proxies
	if (RenderISMFragment.PerInstanceHitProxy.Num())
	{
		const FMassEditorVisualizationFragment* EditorMeshFragment = GetEditorMeshFragment();
		const bool bSelected = EditorMeshFragment ? EditorMeshFragment->bShouldRenderSelected : false;

		View.Flags.bHasPerInstanceEditorData = true;
		View.InstanceEditorData.Reserve(RenderISMFragment.PerInstanceHitProxy.Num());
		for (const HHitProxy* HitProxy : RenderISMFragment.PerInstanceHitProxy)
		{
			// Tombstoned slots carry a nulled hit proxy but must still occupy their ordinal so the editor data stays aligned with the instance buffer.
			View.InstanceEditorData.Add(HitProxy ? FInstanceEditorData::Pack(HitProxy->Id.GetColor(), bSelected) : FInstanceEditorData::Pack(FColor(EForceInit::ForceInitToZero), false));
		}
	}
#endif // WITH_EDITOR
	InstanceSceneDataBuffers.EndWriteAccess(AccessTag);
	InstanceSceneDataBuffers.ValidateData();

	DataProxy = MakeShared<FMassMutableInstanceDataSceneProxy, ESPMode::ThreadSafe>(MoveTemp(InstanceSceneDataBuffers));
	return DataProxy;
}

void FMassISMRenderStateHelper::UpdateInstances()
{
	// Mutation must happen on the render thread: BeginWriteAccess from the game thread races FGPUScene::UploadGeneral,
	// whose GetInstanceDataHeader trips ValidateAccess while our writer tag is live (mirrors InstanceDataUpdateUtils).
	FSceneInterface* Scene = GetScene();
	checkf(Scene, TEXT("Expecting a scene if UpdateInstances is called"));

	if (GetSceneProxy() == nullptr || !DataProxy.IsValid())
	{
		return;
	}

	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();

	// Snapshot on the game thread so the render command cannot read fragments while they are being mutated.
	// Flattening the TSparseArray is safe only because tombstones stay in place, keeping sparse-iteration order equal to the slot index.
	TArray<FInstancedStaticMeshInstanceData> SnapshotInstanceData;
	SnapshotInstanceData.Reserve(RenderISMFragment.PerInstanceSMData.Num());
	for (const FInstancedStaticMeshInstanceData& SM : RenderISMFragment.PerInstanceSMData)
	{
		SnapshotInstanceData.Add(SM);
	}
	const FMatrix SnapshotRenderMatrix = GetRenderMatrix();

#if WITH_EDITOR
	// Editor data travels with the transforms, or a slot whose hit proxy was nulled by a tombstone stays pickable as the removed instance.
	// Packed here because hit proxies are game-thread objects; left empty when the group has none, which tells the render command to skip them.
	TArray<uint32> SnapshotInstanceEditorData;
	if (RenderISMFragment.PerInstanceHitProxy.Num() > 0)
	{
		const FMassEditorVisualizationFragment* EditorMeshFragment = GetEditorMeshFragment();
		const bool bSelected = EditorMeshFragment ? EditorMeshFragment->bShouldRenderSelected : false;

		SnapshotInstanceEditorData.Reserve(RenderISMFragment.PerInstanceHitProxy.Num());
		for (const HHitProxy* HitProxy : RenderISMFragment.PerInstanceHitProxy)
		{
			SnapshotInstanceEditorData.Add(HitProxy ? FInstanceEditorData::Pack(HitProxy->Id.GetColor(), bSelected) : FInstanceEditorData::Pack(FColor(EForceInit::ForceInitToZero), false));
		}
	}
#endif // WITH_EDITOR

	// Capture the proxy by TSharedPtr so it lives at least until the RT lambda runs even if the
	// helper or the underlying entity goes away in the meantime.
	TSharedPtr<FMassMutableInstanceDataSceneProxy, ESPMode::ThreadSafe> SnapshotDataProxy =
		StaticCastSharedPtr<FMassMutableInstanceDataSceneProxy>(DataProxy);

	ENQUEUE_RENDER_COMMAND(MassISMUpdateInstances)(
		[SnapshotDataProxy = MoveTemp(SnapshotDataProxy),
		 SnapshotInstanceData = MoveTemp(SnapshotInstanceData),
#if WITH_EDITOR
		 SnapshotInstanceEditorData = MoveTemp(SnapshotInstanceEditorData),
#endif // WITH_EDITOR
		 SnapshotRenderMatrix](FRHICommandList& /*RHICmdList*/) mutable
		{
			FInstanceSceneDataBuffers& Buffers = SnapshotDataProxy->GetMutableInstanceSceneDataBuffers();

			const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(SnapshotDataProxy.Get()));
			const FInstanceSceneDataBuffers::FWriteView View = Buffers.BeginWriteAccess(AccessTag);

			Buffers.SetPrimitiveLocalToWorld(SnapshotRenderMatrix, AccessTag);

			View.InstanceToPrimitiveRelative.Reset(SnapshotInstanceData.Num());
			for (const FInstancedStaticMeshInstanceData& SM : SnapshotInstanceData)
			{
				FRenderTransform InstanceToPrimitive = SM.Transform;
				FRenderTransform LocalToPrimitiveRelativeWorld = InstanceToPrimitive * View.PrimitiveToRelativeWorld;
				LocalToPrimitiveRelativeWorld.Orthogonalize();
				View.InstanceToPrimitiveRelative.Add(LocalToPrimitiveRelativeWorld);
			}

#if WITH_EDITOR
			if (SnapshotInstanceEditorData.Num() > 0)
			{
				View.InstanceEditorData = MoveTemp(SnapshotInstanceEditorData);
			}
#endif // WITH_EDITOR

			Buffers.EndWriteAccess(AccessTag);
			Buffers.ValidateData();
		});

	// Notify the renderer that instance data changed. UpdatePrimitiveInstances enqueues its work
	// after the mutation command above, so the GPU re-upload reads post-mutation buffers.
	FPrimitiveSceneDesc Desc = BuildSceneDesc();
	UE::StateStream::Primitive::UpdatePrimitiveInstances(*Scene, &Desc);
}

TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> FMassISMRenderStateHelper::PrepareInstanceDataSceneProxy()
{
	check(GetRenderISMFragment().PerInstanceSMData.Num() > 0);
	return BuildInstanceData();
}

EMassRenderStatePreCreateResult FMassISMRenderStateHelper::PreCreateRenderState()
{
	if (GetRenderISMFragment().NumLiveInstances == 0)
	{
		return EMassRenderStatePreCreateResult::NothingToPresent;
	}
	return Super::PreCreateRenderState();
}

void FMassISMRenderStateHelper::RefreshFromFragments(const EMassRenderStateChange Changes, const FMassEntityView& EntityView
	, const FTransform& RenderTransform, FMassRenderPrimitiveFragment& RenderPrimitiveFragment)
{
	if (!EnumHasAnyFlags(Changes, EMassRenderStateChange::Transform))
	{
		return;
	}

	const FMassRenderISMFragment& RenderISMFragment = EntityView.GetFragmentData<FMassRenderISMFragment>();
	if (RenderISMFragment.NumLiveInstances == 0)
	{
		// An emptied group has its destroy queued, so its bounds no longer matter.
		return;
	}

	// Refreshed before UpdateInstances and the base's UpdateTransform, which both publish the bounds from the primitive fragment.
	// A move leaves the group-local bounds alone, so the world bounds are the local ones carried over rather than a walk of every instance.
	RenderPrimitiveFragment.WorldBounds = RenderPrimitiveFragment.LocalBounds.TransformBy(RenderTransform);

	// Skipped without a live proxy, as in the base UpdateTransform.
	// The next create pass builds one from the fragments as they stand.
	if (IsRenderStateCreated())
	{
		UpdateInstances();
	}
}

//-----------------------------------------------------------------------------
// FMassDynamicISMRenderStateHelperBase
//-----------------------------------------------------------------------------
FMassDynamicISMRenderStateHelperBase::FMassDynamicISMRenderStateHelperBase(const FMassEntityHandle InEntityHandle
	, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment
	, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderISMFragment& RenderStaticMeshFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment, RenderStaticMeshFragment)
{
}

bool FMassDynamicISMRenderStateHelperBase::ShouldCreateRenderState() const
{
	if (GetRenderISMFragment().NumLiveInstances == 0)
	{
		return false;
	}
	return Super::ShouldCreateRenderState();
}

const FPrimitiveMaterialPropertyDescriptor& FMassDynamicISMRenderStateHelperBase::GetCachedMaterialPropertyDesc(
	const EShaderPlatform InShaderPlatform, const bool bForceRefresh)
{
	if (bForceRefresh || CachedMaterialShaderPlatform != InShaderPlatform)
	{
		CachedMaterialPropertyDesc = GetUsedMaterialPropertyDesc(InShaderPlatform);
		CachedMaterialShaderPlatform = InShaderPlatform;
	}
	return CachedMaterialPropertyDesc;
}

//-----------------------------------------------------------------------------
// FMassDynamicDenseISMRenderStateHelper
//-----------------------------------------------------------------------------
namespace UE::MassEngine::Mesh::Private
{
	static void WritePrimitiveRelativeTransforms(const TConstArrayView<FTransform> SourceTransforms
		, const FRenderTransform& PrimitiveToRelativeWorld, TArray<FRenderTransform>& OutTransforms)
	{
		OutTransforms.Reset(SourceTransforms.Num());
		for (const FTransform& Transform : SourceTransforms)
		{
			FRenderTransform LocalToPrimitiveRelativeWorld = FRenderTransform(Transform.ToMatrixWithScale()) * PrimitiveToRelativeWorld;
			LocalToPrimitiveRelativeWorld.Orthogonalize();
			OutTransforms.Add(LocalToPrimitiveRelativeWorld);
		}
	}
} // UE::MassEngine::Mesh::Private

FMassDynamicDenseISMRenderStateHelper::FMassDynamicDenseISMRenderStateHelper(const FMassEntityHandle InEntityHandle
	, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment
	, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderISMFragment& RenderStaticMeshFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment, RenderStaticMeshFragment)
{
}

void FMassDynamicDenseISMRenderStateHelper::BuildDenseInstanceRandomIDs(const int32 NumInstances, const int32 RandomSeed
	, const TArray<FInstancedStaticMeshRandomSeed>& AdditionalSeeds, const TConstArrayView<FMassEntityHandle> EntityHandles
	, const TConstArrayView<uint32> SubIndices, TArray<float>& OutRandomIDs)
{
	OutRandomIDs.SetNumUninitialized(NumInstances);
	if (EntityHandles.Num() == NumInstances)
	{
		const bool bHasSubIndices = SubIndices.Num() == NumInstances;
		for (int32 Index = 0; Index < NumInstances; ++Index)
		{
			uint32 SeedHash = HashCombine(static_cast<uint32>(RandomSeed), GetTypeHash(EntityHandles[Index]));
			if (bHasSubIndices && SubIndices[Index] != 0)
			{
				SeedHash = HashCombine(SeedHash, GetTypeHash(SubIndices[Index]));
			}
			FRandomStream Stream(static_cast<int32>(SeedHash));
			OutRandomIDs[Index] = Stream.GetFraction();
		}
	}
	else
	{
		FInstanceDataHelpers::GenerateInstanceRandomIDs(RandomSeed, AdditionalSeeds, OutRandomIDs);
	}
}

void FMassDynamicDenseISMRenderStateHelper::ResetPendingDenseBatch()
{
	bHasPendingDenseBatch = false;
	PendingDenseBatch.ResetArraysKeepCapacity();
	PendingDenseBatch.NumCustomDataFloats = 0;
}

TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> FMassDynamicDenseISMRenderStateHelper::BuildDenseInstanceData()
{
	FInstanceSceneDataBuffers InstanceSceneDataBuffers{};
	const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(this));
	const FInstanceSceneDataBuffers::FWriteView View = InstanceSceneDataBuffers.BeginWriteAccess(AccessTag);

	const FMatrix RenderMatrix = GetRenderMatrix();
	InstanceSceneDataBuffers.SetPrimitiveLocalToWorld(RenderMatrix, AccessTag);

	const FPrimitiveMaterialPropertyDescriptor& PrimitiveMaterialDesc = GetCachedMaterialPropertyDesc(GetScene()->GetShaderPlatform()
		, /*bForceRefresh=*/true);
	const float LocalAbsMaxDisplacement = FMath::Max(-PrimitiveMaterialDesc.MinMaxMaterialDisplacement.X
		, PrimitiveMaterialDesc.MinMaxMaterialDisplacement.Y)
		+ PrimitiveMaterialDesc.MaxWorldPositionOffsetDisplacement;
	const FVector3f PadExtent = FISMCInstanceDataSceneProxy::GetLocalBoundsPadExtent(View.PrimitiveToRelativeWorld, LocalAbsMaxDisplacement);
	FRenderBounds InstanceLocalBounds = GetStaticMesh()->GetBounds();
	InstanceLocalBounds.Min -= PadExtent;
	InstanceLocalBounds.Max += PadExtent;
	check(!View.Flags.bHasPerInstanceLocalBounds);
	View.InstanceLocalBounds.Add(InstanceLocalBounds);

	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();
	const int32 NumInstances = PendingDenseBatch.Transforms.Num();

	UE::MassEngine::Mesh::Private::WritePrimitiveRelativeTransforms(PendingDenseBatch.Transforms
		, View.PrimitiveToRelativeWorld, View.InstanceToPrimitiveRelative);

	const bool bHasPrevTransforms = NumInstances > 0 && PendingDenseBatch.PrevTransforms.Num() == NumInstances;
	View.Flags.bHasPerInstanceDynamicData = bHasPrevTransforms;
	if (bHasPrevTransforms)
	{
		UE::MassEngine::Mesh::Private::WritePrimitiveRelativeTransforms(PendingDenseBatch.PrevTransforms
			, View.PrimitiveToRelativeWorld, View.PrevInstanceToPrimitiveRelative);
	}

	const int32 NumCustomDataFloats = PendingDenseBatch.NumCustomDataFloats;
	const bool bHasCustomData = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceCustomData
		&& NumInstances > 0
		&& NumCustomDataFloats > 0
		&& PendingDenseBatch.CustomDataFloats.Num() == NumInstances * NumCustomDataFloats;
	View.Flags.bHasPerInstanceCustomData = bHasCustomData;
	if (bHasCustomData)
	{
		View.NumCustomDataFloats = NumCustomDataFloats;
		View.InstanceCustomData = MoveTemp(PendingDenseBatch.CustomDataFloats);
	}
	else
	{
		View.NumCustomDataFloats = 0;
		View.InstanceCustomData.Reset();
	}

	View.Flags.bHasPerInstanceRandom = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceRandom && NumInstances > 0;
	if (View.Flags.bHasPerInstanceRandom)
	{
		BuildDenseInstanceRandomIDs(NumInstances, RenderISMFragment.InstancingRandomSeed, RenderISMFragment.AdditionalRandomSeeds
			, PendingDenseBatch.InstanceEntityHandles, PendingDenseBatch.InstanceSubIndices, View.InstanceRandomIDs);
	}

	InstanceSceneDataBuffers.EndWriteAccess(AccessTag);
	InstanceSceneDataBuffers.ValidateData();

	ResetPendingDenseBatch();
	DispatchedState.Record(RenderMatrix, NumInstances, bHasPrevTransforms, bHasCustomData, NumCustomDataFloats);

	const TSharedRef<FMassAsyncInstanceDataSceneProxy, ESPMode::ThreadSafe> NewAsyncProxy =
		MakeShared<FMassAsyncInstanceDataSceneProxy, ESPMode::ThreadSafe>(MoveTemp(InstanceSceneDataBuffers));
	NewAsyncProxy->InitializeSync();
	AsyncDataProxy = NewAsyncProxy;
	return AsyncDataProxy;
}

void FMassDynamicDenseISMRenderStateHelper::RefreshDenseProxyHeader(const FPrimitiveMaterialPropertyDescriptor& PrimitiveMaterialDesc
	, const bool bRenderMatrixChanged)
{
	if (!AsyncDataProxy.IsValid())
	{
		return;
	}

	const int32 NumInstances = DispatchedState.NumInstances;
	const bool bKeepCustomData = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceCustomData
		&& DispatchedState.bHasCustomData
		&& NumInstances > 0
		&& DispatchedState.NumCustomDataFloats > 0;
	const bool bHasRandom = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceRandom && NumInstances > 0;

	FInstanceDataBufferHeader NewHeader;
	NewHeader.NumInstances = NumInstances;
	NewHeader.Flags.bHasPerInstanceDynamicData = DispatchedState.bHasPrevTransforms && NumInstances > 0;
	NewHeader.Flags.bHasPerInstanceCustomData = bKeepCustomData;
	NewHeader.Flags.bHasPerInstanceRandom = bHasRandom;
	NewHeader.PayloadDataStride = FInstanceSceneDataBuffers::CalcPayloadDataStride(NewHeader.Flags
		, bKeepCustomData ? DispatchedState.NumCustomDataFloats : 0, 0);

	const FMatrix SnapshotRenderMatrix = GetRenderMatrix();
	const FRenderBounds MeshBounds = GetStaticMesh()->GetBounds();
	const float LocalAbsMaxDisplacement = FMath::Max(-PrimitiveMaterialDesc.MinMaxMaterialDisplacement.X
		, PrimitiveMaterialDesc.MinMaxMaterialDisplacement.Y)
		+ PrimitiveMaterialDesc.MaxWorldPositionOffsetDisplacement;
	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();
	const int32 RandomSeed = RenderISMFragment.InstancingRandomSeed;
	TArray<FInstancedStaticMeshRandomSeed> AdditionalSeeds = bHasRandom
		? RenderISMFragment.AdditionalRandomSeeds
		: TArray<FInstancedStaticMeshRandomSeed>();

	DispatchedState.Record(SnapshotRenderMatrix, NumInstances, DispatchedState.bHasPrevTransforms
		, bKeepCustomData, DispatchedState.NumCustomDataFloats);

	const TSharedRef<FMassAsyncInstanceDataSceneProxy, ESPMode::ThreadSafe> ProxyRef = AsyncDataProxy.ToSharedRef();
	FInstanceDataHelpers::DispatchInstanceDataUpdateTask(/*bIsUnattached=*/false, ProxyRef, NewHeader
		, [ProxyRef
			, SnapshotRenderMatrix
			, MeshBounds
			, LocalAbsMaxDisplacement
			, HeaderFlags = NewHeader.Flags
			, bRenderMatrixChanged
			, RandomSeed
			, AdditionalSeeds = MoveTemp(AdditionalSeeds)]() mutable
		{
			ProxyRef->BeginUpdateCounters();

			FInstanceSceneDataBuffers& Buffers = ProxyRef->GetMutableInstanceSceneDataBuffers();
			const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(&ProxyRef.Get()));
			const FInstanceSceneDataBuffers::FWriteView View = Buffers.BeginWriteAccess(AccessTag);

			const FRenderTransform OldPrimitiveToRelativeWorld = View.PrimitiveToRelativeWorld;
			Buffers.SetPrimitiveLocalToWorld(SnapshotRenderMatrix, AccessTag);
			if (bRenderMatrixChanged)
			{
				const FRenderTransform OldToNew = OldPrimitiveToRelativeWorld.Inverse() * View.PrimitiveToRelativeWorld;
				for (FRenderTransform& InstanceTransform : View.InstanceToPrimitiveRelative)
				{
					InstanceTransform = InstanceTransform * OldToNew;
					InstanceTransform.Orthogonalize();
				}
				if (HeaderFlags.bHasPerInstanceDynamicData)
				{
					for (FRenderTransform& PrevInstanceTransform : View.PrevInstanceToPrimitiveRelative)
					{
						PrevInstanceTransform = PrevInstanceTransform * OldToNew;
						PrevInstanceTransform.Orthogonalize();
					}
				}
			}

			const FVector3f PadExtent = FISMCInstanceDataSceneProxy::GetLocalBoundsPadExtent(View.PrimitiveToRelativeWorld, LocalAbsMaxDisplacement);
			FRenderBounds InstanceLocalBounds = MeshBounds;
			InstanceLocalBounds.Min -= PadExtent;
			InstanceLocalBounds.Max += PadExtent;
			View.InstanceLocalBounds.Reset(1);
			View.InstanceLocalBounds.Add(InstanceLocalBounds);

			View.Flags = HeaderFlags;
			const int32 Count = View.InstanceToPrimitiveRelative.Num();

			if (!HeaderFlags.bHasPerInstanceCustomData)
			{
				View.NumCustomDataFloats = 0;
				View.InstanceCustomData.Reset();
			}

			if (HeaderFlags.bHasPerInstanceRandom)
			{
				if (View.InstanceRandomIDs.Num() != Count)
				{
					View.InstanceRandomIDs.SetNumUninitialized(Count);
					FInstanceDataHelpers::GenerateInstanceRandomIDs(RandomSeed, AdditionalSeeds, View.InstanceRandomIDs);
				}
			}
			else
			{
				View.InstanceRandomIDs.Reset();
			}

			Buffers.EndWriteAccess(AccessTag);
			Buffers.ValidateData();

			ProxyRef->EndUpdateCounters();
		});
}

TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> FMassDynamicDenseISMRenderStateHelper::PrepareInstanceDataSceneProxy()
{
	if (AsyncDataProxy.IsValid() && !bHasPendingDenseBatch)
	{
		const FPrimitiveMaterialPropertyDescriptor PrevMaterialDesc = CachedMaterialPropertyDesc;
		const bool bHadCachedMaterial = CachedMaterialShaderPlatform != SP_NumPlatforms;
		const FPrimitiveMaterialPropertyDescriptor& NewMaterialDesc = GetCachedMaterialPropertyDesc(GetScene()->GetShaderPlatform()
			, /*bForceRefresh=*/true);
		const bool bMaterialPropsChanged = !bHadCachedMaterial
			|| PrevMaterialDesc.MinMaxMaterialDisplacement != NewMaterialDesc.MinMaxMaterialDisplacement
			|| PrevMaterialDesc.MaxWorldPositionOffsetDisplacement != NewMaterialDesc.MaxWorldPositionOffsetDisplacement
			|| PrevMaterialDesc.bAnyMaterialHasPerInstanceRandom != NewMaterialDesc.bAnyMaterialHasPerInstanceRandom
			|| PrevMaterialDesc.bAnyMaterialHasPerInstanceCustomData != NewMaterialDesc.bAnyMaterialHasPerInstanceCustomData;
		const bool bRenderMatrixChanged = !GetRenderMatrix().Equals(DispatchedState.RenderMatrix);
		if (bMaterialPropsChanged || bRenderMatrixChanged)
		{
			RefreshDenseProxyHeader(NewMaterialDesc, bRenderMatrixChanged);
		}
		return AsyncDataProxy;
	}
	return BuildDenseInstanceData();
}

void FMassDynamicDenseISMRenderStateHelper::UpdateDenseInstances(UE::MassEngine::Mesh::FMassISMDenseBatchUpdate& InOutBatch)
{
	FMassRenderISMFragment& RenderISMFragment = GetMutableRenderISMFragment();
	check(RenderISMFragment.GroupMode == EMassISMGroupMode::DynamicDense);

	FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetMutableRenderPrimitiveFragment();
	const int32 NumInstances = InOutBatch.Transforms.Num();
	RenderISMFragment.NumLiveInstances = NumInstances;
	RenderPrimitiveFragment.LocalBounds = InOutBatch.LocalBounds;
	RenderPrimitiveFragment.WorldBounds = InOutBatch.WorldBounds;

	if (!IsRenderStateCreated())
	{
		if (NumInstances == 0)
		{
			ResetPendingDenseBatch();
			AsyncDataProxy.Reset();
			InOutBatch.ResetArraysKeepCapacity();
			return;
		}

		bHasPendingDenseBatch = true;
		Swap(PendingDenseBatch.Transforms, InOutBatch.Transforms);
		Swap(PendingDenseBatch.PrevTransforms, InOutBatch.PrevTransforms);
		Swap(PendingDenseBatch.CustomDataFloats, InOutBatch.CustomDataFloats);
		Swap(PendingDenseBatch.InstanceEntityHandles, InOutBatch.InstanceEntityHandles);
		Swap(PendingDenseBatch.InstanceSubIndices, InOutBatch.InstanceSubIndices);
		PendingDenseBatch.NumCustomDataFloats = InOutBatch.NumCustomDataFloats;

		InOutBatch.ResetArraysKeepCapacity();

		if (bCreateGatedOut && !IsRenderStateDelayed() && ShouldCreateRenderState())
		{
			ReleaseRenderStateForRecreate(nullptr);
		}
		return;
	}

	FSceneInterface* Scene = GetScene();
	if (Scene == nullptr || GetSceneProxy() == nullptr || !AsyncDataProxy.IsValid())
	{
		InOutBatch.ResetArraysKeepCapacity();
		return;
	}

	const FPrimitiveMaterialPropertyDescriptor& PrimitiveMaterialDesc = GetCachedMaterialPropertyDesc(Scene->GetShaderPlatform());
	const bool bHasPrevTransforms = NumInstances > 0 && InOutBatch.PrevTransforms.Num() == NumInstances;
	const bool bHasCustomData = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceCustomData
		&& NumInstances > 0
		&& InOutBatch.NumCustomDataFloats > 0
		&& InOutBatch.CustomDataFloats.Num() == NumInstances * InOutBatch.NumCustomDataFloats;
	const bool bHasRandom = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceRandom && NumInstances > 0;

	FInstanceDataBufferHeader Header;
	Header.NumInstances = NumInstances;
	Header.Flags.bHasPerInstanceDynamicData = bHasPrevTransforms;
	Header.Flags.bHasPerInstanceCustomData = bHasCustomData;
	Header.Flags.bHasPerInstanceRandom = bHasRandom;
	Header.PayloadDataStride = FInstanceSceneDataBuffers::CalcPayloadDataStride(Header.Flags, bHasCustomData ? InOutBatch.NumCustomDataFloats : 0, 0);

	const FMatrix SnapshotRenderMatrix = GetRenderMatrix();
	const int32 RandomSeed = RenderISMFragment.InstancingRandomSeed;
	TArray<FInstancedStaticMeshRandomSeed> AdditionalSeeds = bHasRandom
		? RenderISMFragment.AdditionalRandomSeeds
		: TArray<FInstancedStaticMeshRandomSeed>();

	DispatchedState.Record(SnapshotRenderMatrix, NumInstances, bHasPrevTransforms, bHasCustomData, InOutBatch.NumCustomDataFloats);

	// Move only arrays needed by the worker; arrays not needed stay on InOutBatch with their warm capacity intact.
	TArray<FTransform> WorkerTransforms = MoveTemp(InOutBatch.Transforms);
	TArray<FTransform> WorkerPrevTransforms = bHasPrevTransforms ? MoveTemp(InOutBatch.PrevTransforms) : TArray<FTransform>();
	TArray<float> WorkerCustomData = bHasCustomData ? MoveTemp(InOutBatch.CustomDataFloats) : TArray<float>();
	TArray<FMassEntityHandle> WorkerEntityHandles = bHasRandom ? MoveTemp(InOutBatch.InstanceEntityHandles) : TArray<FMassEntityHandle>();
	TArray<uint32> WorkerSubIndices = bHasRandom ? MoveTemp(InOutBatch.InstanceSubIndices) : TArray<uint32>();

	InOutBatch.ResetArraysKeepCapacity();

	const TSharedRef<FMassAsyncInstanceDataSceneProxy, ESPMode::ThreadSafe> ProxyRef = AsyncDataProxy.ToSharedRef();
	FInstanceDataHelpers::DispatchInstanceDataUpdateTask(/*bIsUnattached=*/false, ProxyRef, Header
		, [ProxyRef
			, Transforms = MoveTemp(WorkerTransforms)
			, PrevTransforms = MoveTemp(WorkerPrevTransforms)
			, CustomDataFloats = MoveTemp(WorkerCustomData)
			, EntityHandles = MoveTemp(WorkerEntityHandles)
			, SubIndices = MoveTemp(WorkerSubIndices)
			, AdditionalSeeds = MoveTemp(AdditionalSeeds)
			, SnapshotRenderMatrix
			, HeaderFlags = Header.Flags
			, NumCustomDataFloats = bHasCustomData ? InOutBatch.NumCustomDataFloats : 0
			, RandomSeed]() mutable
		{
			ProxyRef->BeginUpdateCounters();

			FInstanceSceneDataBuffers& Buffers = ProxyRef->GetMutableInstanceSceneDataBuffers();
			const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(&ProxyRef.Get()));
			const FInstanceSceneDataBuffers::FWriteView View = Buffers.BeginWriteAccess(AccessTag);

			Buffers.SetPrimitiveLocalToWorld(SnapshotRenderMatrix, AccessTag);
			View.Flags = HeaderFlags;

			const int32 Count = Transforms.Num();
			UE::MassEngine::Mesh::Private::WritePrimitiveRelativeTransforms(Transforms
				, View.PrimitiveToRelativeWorld, View.InstanceToPrimitiveRelative);

			if (HeaderFlags.bHasPerInstanceDynamicData)
			{
				UE::MassEngine::Mesh::Private::WritePrimitiveRelativeTransforms(PrevTransforms
					, View.PrimitiveToRelativeWorld, View.PrevInstanceToPrimitiveRelative);
			}
			else
			{
				View.PrevInstanceToPrimitiveRelative.Reset();
			}

			if (HeaderFlags.bHasPerInstanceCustomData)
			{
				View.NumCustomDataFloats = NumCustomDataFloats;
				View.InstanceCustomData = MoveTemp(CustomDataFloats);
			}
			else
			{
				View.NumCustomDataFloats = 0;
				View.InstanceCustomData.Reset();
			}

			if (HeaderFlags.bHasPerInstanceRandom)
			{
				BuildDenseInstanceRandomIDs(Count, RandomSeed, AdditionalSeeds, EntityHandles, SubIndices, View.InstanceRandomIDs);
			}
			else
			{
				View.InstanceRandomIDs.Reset();
			}

			Buffers.EndWriteAccess(AccessTag);
			Buffers.ValidateData();

			ProxyRef->EndUpdateCounters();
		});

	FPrimitiveSceneDesc Desc = BuildSceneDesc();
	UE::StateStream::Primitive::UpdatePrimitiveInstances(*Scene, &Desc);
}

//-----------------------------------------------------------------------------
// FMassDynamicManagedISMRenderStateHelper
//-----------------------------------------------------------------------------
FMassDynamicManagedISMRenderStateHelper::FMassDynamicManagedISMRenderStateHelper(const FMassEntityHandle InEntityHandle
	, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment
	, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderISMFragment& RenderStaticMeshFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment, RenderStaticMeshFragment)
	, InstanceDataManager(MakeUnique<FInstanceDataManager>(nullptr))
{
}

FMassDynamicManagedISMRenderStateHelper::~FMassDynamicManagedISMRenderStateHelper() = default;

bool FMassDynamicManagedISMRenderStateHelper::FlushManagedInstancesInternal(const bool bForceInitialFlush)
{
	FSceneInterface* Scene = GetScene();
	const UStaticMesh* StaticMesh = GetStaticMesh();
	const FMassRenderISMFragment& RenderISMFragment = GetRenderISMFragment();
	if (Scene == nullptr || StaticMesh == nullptr || !InstanceDataManager.IsValid())
	{
		return false;
	}

	if (!bForceInitialFlush && !InstanceDataManager->HasAnyChanges())
	{
		return false;
	}

	const FPrimitiveMaterialPropertyDescriptor& PrimitiveMaterialDesc = GetCachedMaterialPropertyDesc(Scene->GetShaderPlatform(), bForceInitialFlush);
	const int32 NumInstances = ManagedTransforms.Num();
	const int32 NumCustomFloats = ManagedNumCustomDataFloats;
	const bool bHasCustomData = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceCustomData
		&& NumInstances > 0
		&& NumCustomFloats > 0
		&& ManagedCustomData.Num() == NumInstances * NumCustomFloats;
	const bool bHasRandom = PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceRandom && NumInstances > 0;

	FInstanceDataManagerSourceDataDesc SourceDesc;
	SourceDesc.PrimitiveLocalToWorld = GetRenderMatrix();
	SourceDesc.ComponentMobility = GetMobility();
	SourceDesc.MeshBounds = StaticMesh->GetBounds();
	SourceDesc.PrimitiveMaterialDesc = PrimitiveMaterialDesc;
	SourceDesc.NumInstances = NumInstances;
	SourceDesc.NumCustomDataFloats = bHasCustomData ? NumCustomFloats : 0;
	SourceDesc.Flags.bHasPerInstanceCustomData = bHasCustomData;
	SourceDesc.Flags.bHasPerInstanceRandom = bHasRandom;
	SourceDesc.BuildChangeSet = [this, &RenderISMFragment, NumInstances, NumCustomFloats](FInstanceUpdateChangeSet& ChangeSet)
	{
		const TArray<FTransform>& Transforms = ManagedTransforms;
		ChangeSet.GetTransformWriter().Gather([&Transforms](const int32 Index) -> FRenderTransform
		{
			return FRenderTransform(Transforms[Index].ToMatrixWithScale());
		});

		if (ChangeSet.Flags.bHasPerInstanceCustomData)
		{
			ChangeSet.GetCustomDataWriter().Gather(TArrayView<const float>(ManagedCustomData), NumCustomFloats);
		}

		if (ChangeSet.Flags.bHasPerInstanceRandom)
		{
			const int32 Seed = RenderISMFragment.InstancingRandomSeed;
			TArray<FInstancedStaticMeshRandomSeed> AdditionalSeeds = RenderISMFragment.AdditionalRandomSeeds;
			ChangeSet.GeneratePerInstanceRandomIds = [Seed, AdditionalSeeds = MoveTemp(AdditionalSeeds), NumInstances](TArray<float>& OutRandomIDs)
			{
				OutRandomIDs.SetNumUninitialized(NumInstances);
				FInstanceDataHelpers::GenerateInstanceRandomIDs(Seed, AdditionalSeeds, OutRandomIDs);
			};
		}
	};

	return InstanceDataManager->FlushChanges(MoveTemp(SourceDesc));
}

TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> FMassDynamicManagedISMRenderStateHelper::PrepareInstanceDataSceneProxy()
{
	check(InstanceDataManager.IsValid());
	FlushManagedInstancesInternal(/*bForceInitialFlush=*/true);
	// Do not hold a second strong ref to the manager's proxy so InstanceDataManager stays the sole GT owner (keeping bIsUnattached accurate).
	return InstanceDataManager->GetOrCreateProxy();
}

void FMassDynamicManagedISMRenderStateHelper::ApplyDelta(const FTransform& GroupTransform
	, const UE::MassEngine::Mesh::FMassISMDeltaBatchUpdate& Delta, TArray<FPrimitiveInstanceId>* OutAddedIds)
{
	check(InstanceDataManager.IsValid());

	FMassRenderISMFragment& RenderISMFragment = GetMutableRenderISMFragment();
	check(RenderISMFragment.GroupMode == EMassISMGroupMode::DynamicManaged);

	FInstanceDataManager& DataManager = *InstanceDataManager;
	TArray<FTransform>& Transforms = ManagedTransforms;
	TArray<float>& CustomData = ManagedCustomData;

	if (Delta.NumCustomDataFloatsPerInstance > 0 && ManagedNumCustomDataFloats == 0 && Transforms.IsEmpty())
	{
		ManagedNumCustomDataFloats = Delta.NumCustomDataFloatsPerInstance;
	}
	const int32 Stride = ManagedNumCustomDataFloats;

	for (const FPrimitiveInstanceId RemoveId : Delta.RemoveIds)
	{
		if (!DataManager.IsValidId(RemoveId))
		{
			continue;
		}

		const int32 InstanceIndex = DataManager.IdToIndex(RemoveId);
		if (!Transforms.IsValidIndex(InstanceIndex))
		{
			continue;
		}

		const int32 LastIndex = Transforms.Num() - 1;
		Transforms.RemoveAtSwap(InstanceIndex, EAllowShrinking::No);
		if (Stride > 0 && CustomData.Num() == (LastIndex + 1) * Stride)
		{
			if (InstanceIndex != LastIndex)
			{
				FMemory::Memcpy(&CustomData[InstanceIndex * Stride], &CustomData[LastIndex * Stride], Stride * sizeof(float));
			}
			CustomData.RemoveAt(LastIndex * Stride, Stride, EAllowShrinking::No);
		}
		DataManager.RemoveAtSwap(InstanceIndex);
	}

	const int32 AddCount = Delta.AddTransforms.Num();
	if (OutAddedIds != nullptr)
	{
		OutAddedIds->Reset(AddCount);
	}

	if (AddCount > 0)
	{
		if (Delta.NumCustomDataFloatsPerInstance > ManagedNumCustomDataFloats)
		{
			const int32 OldStride = ManagedNumCustomDataFloats;
			const int32 NewStride = Delta.NumCustomDataFloatsPerInstance;
			const int32 ExistingCount = Transforms.Num();
			TArray<float> ResizedCustomData;
			ResizedCustomData.SetNumZeroed(ExistingCount * NewStride);
			if (OldStride > 0 && CustomData.Num() == ExistingCount * OldStride)
			{
				for (int32 Index = 0; Index < ExistingCount; ++Index)
				{
					FMemory::Memcpy(&ResizedCustomData[Index * NewStride], &CustomData[Index * OldStride], OldStride * sizeof(float));
				}
			}
			CustomData = MoveTemp(ResizedCustomData);
			ManagedNumCustomDataFloats = NewStride;
			DataManager.NumCustomDataChanged();
		}

		const int32 ActiveStride = ManagedNumCustomDataFloats;
		const int32 IncomingStride = Delta.NumCustomDataFloatsPerInstance;
		const bool bHasAddCustomData = IncomingStride > 0 && Delta.AddCustomDataFloats.Num() == AddCount * IncomingStride;
		const int32 CopyFloats = bHasAddCustomData ? FMath::Min(IncomingStride, ActiveStride) : 0;
		Transforms.Reserve(Transforms.Num() + AddCount);
		if (ActiveStride > 0)
		{
			CustomData.Reserve((Transforms.Num() + AddCount) * ActiveStride);
		}

		for (int32 AddIndex = 0; AddIndex < AddCount; ++AddIndex)
		{
			const int32 NewIndex = Transforms.Add(Delta.AddTransforms[AddIndex]);
			if (ActiveStride > 0)
			{
				if (CopyFloats > 0)
				{
					CustomData.Append(&Delta.AddCustomDataFloats[AddIndex * IncomingStride], CopyFloats);
				}
				if (CopyFloats < ActiveStride)
				{
					CustomData.AddZeroed(ActiveStride - CopyFloats);
				}
			}

			const FPrimitiveInstanceId NewId = DataManager.Add(NewIndex);
			if (OutAddedIds != nullptr)
			{
				OutAddedIds->Add(NewId);
			}
		}
	}

	const FBoxSphereBounds LocalBounds = UE::MassEngine::Mesh::ComputeInstanceGroupBounds(RenderISMFragment.GetStaticMesh(), Transforms);
	const FBoxSphereBounds WorldBounds = Transforms.IsEmpty()
		? FBoxSphereBounds(ForceInitToZero)
		: LocalBounds.TransformBy(GroupTransform);

	FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetMutableRenderPrimitiveFragment();
	RenderISMFragment.NumLiveInstances = Transforms.Num();
	RenderPrimitiveFragment.LocalBounds = LocalBounds;
	RenderPrimitiveFragment.WorldBounds = WorldBounds;

	if (!IsRenderStateCreated())
	{
		if (bCreateGatedOut && !IsRenderStateDelayed() && ShouldCreateRenderState())
		{
			ReleaseRenderStateForRecreate(nullptr);
		}
		return;
	}

	FSceneInterface* Scene = GetScene();
	if (Scene == nullptr || GetSceneProxy() == nullptr)
	{
		return;
	}

	if (FlushManagedInstancesInternal(/*bForceInitialFlush=*/false))
	{
		FPrimitiveSceneDesc Desc = BuildSceneDesc();
		UE::StateStream::Primitive::UpdatePrimitiveInstances(*Scene, &Desc);
	}
}
