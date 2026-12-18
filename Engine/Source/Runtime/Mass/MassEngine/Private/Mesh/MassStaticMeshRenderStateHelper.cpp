// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassStaticMeshRenderStateHelper.h"

#include "Engine/StaticMesh.h"
#include "Engine/TextureStreamingTypes.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassEngineMeshUtils.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "Rendering/NaniteResourcesHelper.h"
#include "StaticMeshComponentHelper.h"
#include "StaticMeshComponentLODInfo.h"
#include "StaticMeshResources.h"
#include "StaticMeshSceneProxyDesc.h"
#include "StateStreamTypeId.h"

#if WITH_EDITOR
#include "ObjectCacheEventSink.h"
#include "WorldPartition/HLOD/HLODActor.h"
#endif

// ----------------------------------------------------------------------//
// FMassBaseStaticMeshRenderStateHelper
//----------------------------------------------------------------------//
FMassBaseStaticMeshRenderStateHelper::FMassBaseStaticMeshRenderStateHelper(const FMassEntityHandle InEntityHandle, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment)
{
}

const Nanite::FResources* FMassBaseStaticMeshRenderStateHelper::GetNaniteResources() const
{
	if (GetStaticMesh() && GetStaticMesh()->GetRenderData())
	{
		return GetStaticMesh()->GetRenderData()->GetNaniteResources();
	}
	return nullptr;
}

#if WITH_EDITOR
void FMassBaseStaticMeshRenderStateHelper::NotifyRenderStateChanged()
{
	Super::NotifyRenderStateChanged();

	if (bDestroyingRenderState)
	{
		// The teardown needs no change notify.
		// ReleaseRenderState follows up with NotifyStaticMeshComponentDestroyed_Concurrent, which clears the entry by key alone.
		return;
	}

	// Inside the end-of-frame update window the sink queues this notify and drains it later, on the game thread.
	// The drain reads GetUObject and GetStaticMesh, and it can land after this entity is gone.
	// A released helper reports no mesh, so the drain drops the entry then (see OnReleased).
	FObjectCacheEventSink::NotifyStaticMeshChanged_Concurrent(this);
}
#endif

int32 FMassBaseStaticMeshRenderStateHelper::GetNumMaterials() const
{
	return GetStaticMesh() ? GetStaticMesh()->GetStaticMaterials().Num() : 0;
}

UMaterialInterface* FMassBaseStaticMeshRenderStateHelper::GetMaterial(const int32 MaterialIndex) const
{
	return GetMaterial(MaterialIndex, false);
}

const FCollisionResponseContainer& FMassBaseStaticMeshRenderStateHelper::GetCollisionResponseToChannels() const
{
	if (const FMassPhysicsCollisionSettingsFragment* CollisionSettingsFragment = GetEntityManager().GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>(EntityHandle))
	{
		return CollisionSettingsFragment->CollisionResponse;
	}

	return FCollisionResponseContainer::GetDefaultResponseContainer();
}

UMaterialInterface* FMassBaseStaticMeshRenderStateHelper::GetNaniteAuditMaterial(const int32 MaterialIndex) const
{
	return GetMaterial(MaterialIndex, true);
}

bool FMassBaseStaticMeshRenderStateHelper::UseNaniteOverrideMaterials(const bool bDoingMaterialAudit) const
{
	return Nanite::FNaniteResourcesHelper::UseNaniteOverrideMaterials(*this, bDoingMaterialAudit);
}

bool FMassBaseStaticMeshRenderStateHelper::ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const
{
	return Nanite::FNaniteResourcesHelper::ShouldCreateNaniteProxy(GetStaticMeshSceneProxyDesc(), OutNaniteMaterials);
}

UMaterialInterface* FMassBaseStaticMeshRenderStateHelper::GetMaterial(const int32 MaterialIndex, const bool bDoingNaniteMaterialAudit) const
{
	// Hand out the source asset: materials sharing an asset are indistinguishable to a
	// UMaterialInterface-typed caller, and a UMaterialInterface is its own source asset.
	IMaterial* Material = FStaticMeshComponentHelper::GetMaterial(*this, MaterialIndex, bDoingNaniteMaterialAudit);
	return Material ? Material->GetSourceAsset() : nullptr;
}

bool FMassBaseStaticMeshRenderStateHelper::HasValidNaniteData() const
{
	return Nanite::FNaniteResourcesHelper::HasValidNaniteData(*this);
}

void FMassBaseStaticMeshRenderStateHelper::ResetSceneProxyDescUnsupportedProperties()
{
	Super::ResetSceneProxyDescUnsupportedProperties();

	// Unsupported properties
	FStaticMeshSceneProxyDesc& SceneProxyDesc = GetStaticMeshSceneProxyDesc();
	SceneProxyDesc.LODData = TArrayView<struct FStaticMeshComponentLODInfo>();
	SceneProxyDesc.LODParentPrimitive = nullptr;
	SceneProxyDesc.MeshPaintTexture = nullptr;
	SceneProxyDesc.MeshPaintTextureCoordinateIndex = 0;
#if STATICMESH_ENABLE_DEBUG_RENDERING
	SceneProxyDesc.bDrawMeshCollisionIfComplex = false;
	SceneProxyDesc.bDrawMeshCollisionIfSimple = false;
#endif // STATICMESH_ENABLE_DEBUG_RENDERING
	SceneProxyDesc.bDisplayNaniteFallbackMesh = false;
#if WITH_EDITORONLY_DATA
	SceneProxyDesc.SectionIndexPreview = INDEX_NONE;
	SceneProxyDesc.MaterialIndexPreview = INDEX_NONE;
	SceneProxyDesc.SelectedEditorMaterial = INDEX_NONE;
	SceneProxyDesc.SelectedEditorSection = INDEX_NONE;
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITORONLY_DATA
	SceneProxyDesc.MaterialStreamingRelativeBoxes = TArrayView<uint32>();
#endif // WITH_EDITORONLY_DATA

	// Properties that will be initialized by InitializeSceneProxyDescDynamicProperties
	SceneProxyDesc.NaniteResources = nullptr;
	SceneProxyDesc.BodySetup = nullptr;
	SceneProxyDesc.MaterialRelevance = FMaterialRelevance();
	SceneProxyDesc.bUseProvidedMaterialRelevance = false;
}

void FMassBaseStaticMeshRenderStateHelper::InitializeSceneProxyDescDynamicProperties()
{
	Super::InitializeSceneProxyDescDynamicProperties();

	FStaticMeshSceneProxyDesc& SceneProxyDesc = GetStaticMeshSceneProxyDesc();
	SceneProxyDesc.SetOverrideMaterials(GetOverrideMaterials());
	SceneProxyDesc.NaniteResources = GetNaniteResources();
	SceneProxyDesc.SetMaterialRelevance(GetMaterialRelevance(GetScene()->GetShaderPlatform()));
	SceneProxyDesc.SetCollisionResponseToChannels(GetCollisionResponseToChannels());

	// Add LODData support
	// Add LODParentPrimitive support
	// Add MeshPaintTexture/MeshPaintTextureCoordinateIndex support
}

bool FMassBaseStaticMeshRenderStateHelper::ShouldCreateRenderState() const
{
	return GetStaticMesh() != nullptr && Super::ShouldCreateRenderState();
}

FPrimitiveSceneProxy* FMassBaseStaticMeshRenderStateHelper::CreateSceneProxy(EMassSceneProxyCreationError* OutError)
{
	check(GetWorld());
	const FSceneInterface* Scene = GetScene();
	UStaticMesh* StaticMesh = GetStaticMesh();
	check(Scene);

	if (OutError)
	{
		*OutError = EMassSceneProxyCreationError::None;
	}

	if (!StaticMesh)
	{
		return nullptr;
	}

	// A mesh reimport recreates the render state of the mesh's users while its render data is cleared.
	// An async build leaves the mesh compiling.
	// Like UStaticMeshComponent, no proxy is created then, and the create pass retries until the mesh is ready.
	if (StaticMesh->IsCompiling() || StaticMesh->GetRenderData() == nullptr || !StaticMesh->GetRenderData()->IsInitialized())
	{
		if (OutError)
		{
			*OutError = EMassSceneProxyCreationError::InvalidMesh;
		}
		return nullptr;
	}

	InitializeSceneProxyDescDynamicProperties();

	const FStaticMeshSceneProxyDesc& SceneProxyDesc = GetStaticMeshSceneProxyDesc();
	check(SceneProxyDesc.Scene);
	check(SceneProxyDesc.Scene == Scene);
	check(SceneProxyDesc.World == Scene->GetWorld());
	check(SceneProxyDesc.FeatureLevel == Scene->GetFeatureLevel());
	check(SceneProxyDesc.ComponentId == GetPrimitiveSceneId());

	// Initialized: the engine template's never-render-proxies path returns null without writing the error,
	// and an indeterminate WaitingPSOs here would push a never-rendering entity through spurious Delayed cycles.
	FStaticMeshComponentHelper::ESceneProxyCreationError SceneProxyCreationError = FStaticMeshComponentHelper::ESceneProxyCreationError::None;
	FPrimitiveSceneProxy* SceneProxy = FStaticMeshComponentHelper::CreateSceneProxy<FMassBaseStaticMeshRenderStateHelper, /*bRenderDataReady=*/true>(*this, &SceneProxyCreationError);

	if (SceneProxy == nullptr && OutError)
	{
		switch (SceneProxyCreationError)
		{
		case FStaticMeshComponentHelper::ESceneProxyCreationError::WaitingPSOs:
			*OutError = EMassSceneProxyCreationError::WaitingPSOs;
			break;

		default:
			*OutError = EMassSceneProxyCreationError::InvalidMesh;
			break;
		}
	}

	return SceneProxy;
}


FPrimitiveSceneProxy* FMassBaseStaticMeshRenderStateHelper::CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, const bool bCreateNanite)
{
	check(GetWorld());
	const FStaticMeshSceneProxyDesc& SceneProxyDesc = GetStaticMeshSceneProxyDesc();
	check(SceneProxyDesc.Scene);

	if (bCreateNanite)
	{
		PrimitiveSceneData.SceneProxy = ::new Nanite::FSceneProxy(NaniteMaterials, SceneProxyDesc);
	}
	else
	{
		PrimitiveSceneData.SceneProxy = ::new FStaticMeshSceneProxy(SceneProxyDesc, false);
	}
	return PrimitiveSceneData.SceneProxy;
}

void FMassBaseStaticMeshRenderStateHelper::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, const bool bGetDebugMaterials) const
{
	FStaticMeshComponentHelper::GetUsedMaterials(*this, OutMaterials, bGetDebugMaterials);
}

void FMassBaseStaticMeshRenderStateHelper::GetDefaultMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& OutMaterialSlotOverlayMaterials) const
{
	OutMaterialSlotOverlayMaterials.Reset();
	if (GetStaticMesh())
	{
		const TArray<FStaticMaterial>& StaticMaterials = GetStaticMesh()->GetStaticMaterials();
		for (const FStaticMaterial& StaticMaterial : StaticMaterials)
		{
			OutMaterialSlotOverlayMaterials.Add(StaticMaterial.OverlayMaterialInterface);
		}
	}
}

const TArray<TObjectPtr<UMaterialInterface>>& FMassBaseStaticMeshRenderStateHelper::GetComponentMaterialSlotsOverlayMaterial() const
{
	return GetStaticMeshSceneProxyDesc().MaterialSlotsOverlayMaterial;
}

#if WITH_EDITOR
void FMassBaseStaticMeshRenderStateHelper::PostStaticMeshCompilation()
{
	MarkRenderStateDirty();
}

EMassRenderStatePreCreateResult FMassBaseStaticMeshRenderStateHelper::PreCreateRenderState()
{
	if (const FMassStaticMeshFragment* StaticMeshFragment = GetEntityManager().GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>(EntityHandle))
	{
		// Prefer the fragment weak pointer when present so an expired mesh cannot dangle in the desc.
		const UStaticMesh* AuthoredMesh = StaticMeshFragment->Mesh.Get();
		if (!AuthoredMesh)
		{
			GetStaticMeshSceneProxyDesc().StaticMesh = nullptr;
			return Super::PreCreateRenderState();
		}
		if (AuthoredMesh->IsCompiling())
		{
			return EMassRenderStatePreCreateResult::Pending;
		}
	}
	else if (const UStaticMesh* StaticMesh = GetStaticMesh(); StaticMesh && StaticMesh->IsCompiling())
	{
		return EMassRenderStatePreCreateResult::Pending;
	}
	return Super::PreCreateRenderState();
}
#endif // WITH_EDITOR

UStaticMesh* FMassBaseStaticMeshRenderStateHelper::GetStaticMesh() const
{
	// The desc lives on the entity's fragment, which a released helper must not resolve.
	return bReleased ? nullptr : GetStaticMeshSceneProxyDesc().StaticMesh;
}

void FMassBaseStaticMeshRenderStateHelper::OnReleased()
{
	Super::OnReleased();
	bReleased = true;
}

void FMassBaseStaticMeshRenderStateHelper::ReleaseRenderState(FMassDestroyRenderStateContext* Context)
{
#if WITH_EDITOR
	// Suppresses the static-mesh change notify that Super's teardown raises through NotifyRenderStateChanged (see that override).
	TGuardValue<bool> DestroyingRenderStateGuard(bDestroyingRenderState, true);
#endif

	Super::ReleaseRenderState(Context);

#if WITH_EDITOR
	// Clear this helper's entry in the editor's mesh-to-component reverse-lookup cache.
	// The generic change notify clears an entry only on RF_BeginDestroyed of GetUObject (the shared owner here, not this helper) or on a null mesh.
	// A live helper reports its mesh, so the destroy path uses the explicit key-only unregistration.
	// A later recreation re-registers through the creation path's NotifyRenderStateChanged.
	FObjectCacheEventSink::NotifyStaticMeshComponentDestroyed_Concurrent(this);
#endif
}

IPrimitiveComponent* FMassBaseStaticMeshRenderStateHelper::GetPrimitiveComponentInterface()
{
	return this;
}

void FMassBaseStaticMeshRenderStateHelper::GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const
{
	// Reads the desc through the entity manager, so it must not run from the streamer's async tasks.
	// The bounds are the published copy.
	checkf(IsInGameThread() || IsInParallelGameThread(), TEXT("GetStreamingRenderAssetInfo reads Mass fragments and must run on the game thread or in a ParallelFor that blocks it."));
	UStaticMesh* StaticMesh = GetStaticMesh();
	if (!StaticMesh || StaticMesh->IsCompiling() || !(StaticMesh->HasValidRenderData() || StaticMesh->HasValidNaniteData()))
	{
		return;
	}

	// An ISM group with no live instance publishes empty bounds, which UInstancedStaticMeshComponent skips the same way.
	const FBoxSphereBounds& Bounds = GetBounds();
	if (Bounds.SphereRadius <= 0.f)
	{
		return;
	}

	const int32 NumMaterials = StaticMesh->GetStaticMaterials().Num();
	for (int32 MaterialIndex = 0; MaterialIndex < NumMaterials; ++MaterialIndex)
	{
		FPrimitiveMaterialInfo MaterialData;
		MaterialData.Material = GetMaterial(MaterialIndex, false);
		MaterialData.UVChannelData = StaticMesh->GetUVChannelData(MaterialIndex);
		MaterialData.PackedRelativeBox = PackedRelativeBox_Identity;

		if (MaterialData.IsValid())
		{
			LevelContext.ProcessMaterial(Bounds, MaterialData, 1.0f, OutStreamingRenderAssets, false);
		}
	}

	if (StaticMesh->RenderResourceSupportsStreaming() && StaticMesh->GetRenderAssetType() == EStreamableRenderAssetType::StaticMesh)
	{
		// A forced LOD requests exactly that LOD resident, encoded as a negative texel factor.
		const int32 ForcedLodModel = GetForcedLodModel();
		const float TexelFactor = ForcedLodModel > 0
			? -static_cast<float>(StaticMesh->GetRenderData()->LODResources.Num() - ForcedLodModel + 1)
			: static_cast<float>(Bounds.SphereRadius * 2.0);
		OutStreamingRenderAssets.Emplace(StaticMesh, Bounds, TexelFactor, PackedRelativeBox_Identity, true, false);
	}
}

FName FMassBaseStaticMeshRenderStateHelper::GetMeshDrawCommandStatsCategory() const
{
	const FMassVisualizationMeshFragment* VisualizationFragment = GetEntityManager().GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>(EntityHandle);
	return VisualizationFragment && !VisualizationFragment->MeshDrawCommandStatsCategory.IsNone()
		? VisualizationFragment->MeshDrawCommandStatsCategory
		: Super::GetMeshDrawCommandStatsCategory();
}

bool FMassBaseStaticMeshRenderStateHelper::HasStreamableRenderAssets() const
{
	return true;
}

UObject const* FMassBaseStaticMeshRenderStateHelper::AdditionalStatObject() const
{
	return GetStaticMesh();
}

UMaterialInterface* FMassBaseStaticMeshRenderStateHelper::GetOverlayMaterial() const
{
	return GetStaticMeshSceneProxyDesc().OverlayMaterial;
}

bool FMassBaseStaticMeshRenderStateHelper::IsReverseCulling() const
{
	return GetStaticMeshSceneProxyDesc().IsReverseCulling();
}

bool FMassBaseStaticMeshRenderStateHelper::IsDisallowNanite() const
{
	return GetStaticMeshSceneProxyDesc().IsDisallowNanite();
}

bool FMassBaseStaticMeshRenderStateHelper::IsForceDisableNanite() const
{
	return GetStaticMeshSceneProxyDesc().IsForceDisableNanite();
}

bool FMassBaseStaticMeshRenderStateHelper::IsForceNaniteForMasked() const
{
	return GetStaticMeshSceneProxyDesc().IsForceNaniteForMasked();
}

int32 FMassBaseStaticMeshRenderStateHelper::GetForcedLodModel() const
{
	return GetStaticMeshSceneProxyDesc().GetForcedLodModel();
}

bool FMassBaseStaticMeshRenderStateHelper::GetOverrideMinLOD() const
{
	return GetStaticMeshSceneProxyDesc().bOverrideMinLOD;
}

int32 FMassBaseStaticMeshRenderStateHelper::GetMinLOD() const
{
	return GetStaticMeshSceneProxyDesc().MinLOD;
}

bool FMassBaseStaticMeshRenderStateHelper::GetForceNaniteForMasked() const
{
	return GetStaticMeshSceneProxyDesc().bForceNaniteForMasked;
}

int32 FMassBaseStaticMeshRenderStateHelper::GetWorldPositionOffsetDisableDistance() const
{
	return GetStaticMeshSceneProxyDesc().GetWorldPositionOffsetDisableDistance();
}

float FMassBaseStaticMeshRenderStateHelper::GetNanitePixelProgrammableDistance() const
{
	return GetStaticMeshSceneProxyDesc().GetNanitePixelProgrammableDistance();
}

bool FMassBaseStaticMeshRenderStateHelper::EvaluateWorldPositionOffsetInRayTracing() const
{
	return GetStaticMeshSceneProxyDesc().EvaluateWorldPositionOffsetInRayTracing();
}

#if WITH_EDITORONLY_DATA
bool FMassBaseStaticMeshRenderStateHelper::IsDisplayNaniteFallbackMesh() const
{
	return GetStaticMeshSceneProxyDesc().IsDisplayNaniteFallbackMesh();
}
#endif


#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
void FMassBaseStaticMeshRenderStateHelper::CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	// The engine template reads Component.LODData directly; keep it in the always-empty state LODData documents.
	LODData.Reset();
	FStaticMeshComponentHelper::CollectPSOPrecacheData(*this, BasePrecachePSOParams, OutParams);
}
#endif

// ----------------------------------------------------------------------//
// FMassStaticMeshRenderStateHelper
//----------------------------------------------------------------------//
FMassStaticMeshRenderStateHelper::FMassStaticMeshRenderStateHelper(const FMassEntityHandle InEntityHandle, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderStaticMeshFragment& RenderStaticMeshFragment)
	: Super(InEntityHandle, InEntityManager, RenderPrimitiveFragment, OverrideMaterialsFragment)
{
}

const FMassRenderStaticMeshFragment& FMassStaticMeshRenderStateHelper::GetRenderStaticMeshFragment() const
{
	return GetEntityManager().GetFragmentDataChecked<FMassRenderStaticMeshFragment>(EntityHandle);
}

FMassRenderStaticMeshFragment& FMassStaticMeshRenderStateHelper::GetMutableRenderStaticMeshFragment()
{
	return GetEntityManager().GetFragmentDataChecked<FMassRenderStaticMeshFragment>(EntityHandle);
}

#if WITH_EDITOR
bool FMassStaticMeshRenderStateHelper::ShouldCreateRenderState() const
{
	// Keep the gate open while a compiling replacement mesh is deferred in bRefreshBeforeCreate.
	return bRefreshBeforeCreate ? FMassPrimitiveRenderStateHelper::ShouldCreateRenderState() : Super::ShouldCreateRenderState();
}

bool FMassStaticMeshRenderStateHelper::IsAuthoredMeshCompiling() const
{
	const FMassStaticMeshFragment* StaticMeshFragment = GetEntityManager().GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>(EntityHandle);
	const UStaticMesh* StaticMesh = StaticMeshFragment ? StaticMeshFragment->Mesh.Get() : nullptr;
	return StaticMesh && StaticMesh->IsCompiling();
}

EMassRenderStatePreCreateResult FMassStaticMeshRenderStateHelper::PreCreateRenderState()
{
	if (bRefreshBeforeCreate)
	{
		if (IsAuthoredMeshCompiling())
		{
			return EMassRenderStatePreCreateResult::Pending;
		}
		// Refresh before Super and the gate: a deferred mesh swap leaves the desc stale for both.
		bRefreshBeforeCreate = false;
		const FMassEntityView EntityView(GetEntityManager(), EntityHandle);
		RefreshFromFragments(EMassRenderStateChange::RenderStateDirty, EntityView, GetRenderPose(EntityView).Transform, GetMutableRenderPrimitiveFragment(EntityView));
	}
	return Super::PreCreateRenderState();
}

EMassRenderStateApplyResult FMassStaticMeshRenderStateHelper::ApplyChangesInPlace(const EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context)
{
	if (!IsRenderStateCreated() && IsAuthoredMeshCompiling())
	{
		// RebuildProxy takes the created tag off an entity whose gate is open, so the create pass asks it again.
		bRefreshBeforeCreate = true;
		return EMassRenderStateApplyResult::RebuildProxy;
	}
	if (bRefreshBeforeCreate)
	{
		// The build ended and another change came before a create pass took the one left for later.
		bRefreshBeforeCreate = false;
		return Super::ApplyChangesInPlace(Changes | EMassRenderStateChange::RenderStateDirty, Context);
	}
	return Super::ApplyChangesInPlace(Changes, Context);
}
#endif // WITH_EDITOR

void FMassStaticMeshRenderStateHelper::RefreshFromFragments(const EMassRenderStateChange Changes, const FMassEntityView& EntityView, const FTransform& RenderTransform
	, FMassRenderPrimitiveFragment& RenderPrimitiveFragment)
{
	const bool bRefreshAll = EnumHasAnyFlags(Changes, EMassRenderStateChange::RenderStateDirty);
	const bool bTransformChanged = bRefreshAll || EnumHasAnyFlags(Changes, EMassRenderStateChange::Transform);
	const bool bVisualPropertyChanged = bRefreshAll || EnumHasAnyFlags(Changes, EMassRenderStateChange::MeshVisualProperty);
	const bool bMeshChanged = bRefreshAll || EnumHasAnyFlags(Changes, EMassRenderStateChange::Mesh);
#if WITH_EDITOR
	const bool bEditorStateChanged = bVisualPropertyChanged || EnumHasAnyFlags(Changes, EMassRenderStateChange::Selection | EMassRenderStateChange::LevelEditingState);
#else
	const bool bEditorStateChanged = false;
#endif // WITH_EDITOR
	const bool bDescChanged = bMeshChanged || bVisualPropertyChanged || bEditorStateChanged;

	if (bTransformChanged && !bDescChanged && IsRenderStateCreated())
	{
		// A move alone carries the stored local bounds over and leaves the desc as it is.
		// An editor change to the mesh asset invalidates a live render state.
		// The RenderStateDirty change that follows refreshes the local bounds.
		RenderPrimitiveFragment.WorldBounds = RenderPrimitiveFragment.LocalBounds.TransformBy(RenderTransform);
		return;
	}

	// A component-only removal strips the authored fragments at once and this render state through a deferred command,
	// so a signal raised before the removal can land in between.
	const FMassStaticMeshFragment* StaticMeshFragmentPtr = EntityView.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>();
	const FMassVisualizationMeshFragment* MeshFragmentPtr = EntityView.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>();
	if (!StaticMeshFragmentPtr || !MeshFragmentPtr)
	{
		return;
	}
	const FMassStaticMeshFragment& StaticMeshFragment = *StaticMeshFragmentPtr;
	const UStaticMesh* StaticMesh = StaticMeshFragment.Mesh.Get();
	if (!StaticMesh)
	{
		GetStaticMeshSceneProxyDesc().StaticMesh = nullptr;
		return;
	}

	// The local bounds come from the mesh asset, so a mesh swap refreshes them as a move does.
	// Visibility is set at setup and not rewritten here.
	if (bTransformChanged || bMeshChanged)
	{
		RenderPrimitiveFragment.LocalBounds = StaticMesh->GetBounds();
		RenderPrimitiveFragment.WorldBounds = RenderPrimitiveFragment.LocalBounds.TransformBy(RenderTransform);
	}

	if (!bDescChanged)
	{
		// A move while no render state exists leaves the desc as it is.
		return;
	}
	FStaticMeshSceneProxyDesc& Desc = GetStaticMeshSceneProxyDesc();

	// Not for a move alone: the live proxy takes the transform in place, and every rebuild trigger refreshes the desc here anyway.
	if (bMeshChanged || bVisualPropertyChanged)
	{
		const FTransformFragment RenderTransformFragment(RenderTransform);
		UE::MassEngine::Mesh::InitializeStaticMeshSceneProxyDescFromFragment(StaticMeshFragment, *MeshFragmentPtr, RenderTransformFragment, Desc);
	}

	// Refresh the copy the proxy reads at creation.
	// The rebuild that follows the same change consumes it.
	if (bVisualPropertyChanged)
	{
		if (const FMassCustomPrimitiveDataFragment* CustomPrimitiveDataFragment = EntityView.GetFragmentDataPtr<FMassCustomPrimitiveDataFragment>())
		{
			RenderPrimitiveFragment.CustomPrimitiveData = CustomPrimitiveDataFragment->Data;
		}
	}

#if WITH_EDITOR
	if (const FMassEditorVisualizationFragment* EditorFragment = bEditorStateChanged ? GetEditorMeshFragment() : nullptr)
	{
		UE::MassEngine::Mesh::InitializePrimitiveSceneProxyDescFromEditorFragment(*EditorFragment, Desc);
	}
#endif // WITH_EDITOR
}

FPrimitiveSceneProxyDesc& FMassStaticMeshRenderStateHelper::GetSceneProxyDesc()
{
	return GetStaticMeshSceneProxyDesc();
}

const FPrimitiveSceneProxyDesc& FMassStaticMeshRenderStateHelper::GetSceneProxyDesc() const
{
	return GetStaticMeshSceneProxyDesc();
}

FStaticMeshSceneProxyDesc& FMassStaticMeshRenderStateHelper::GetStaticMeshSceneProxyDesc()
{
	// Mutable getter: this overload hands out write access to the desc, so resolve the fragment mutably rather than laundering through a const binding.
	FMassRenderStaticMeshFragment& RenderStaticMeshFragment = GetMutableRenderStaticMeshFragment();
	checkf(RenderStaticMeshFragment.StaticMeshSceneProxyDesc, TEXT("Expecting a valid scene proxy desc"));
	return *RenderStaticMeshFragment.StaticMeshSceneProxyDesc;
}

const FStaticMeshSceneProxyDesc& FMassStaticMeshRenderStateHelper::GetStaticMeshSceneProxyDesc() const
{
	const FMassRenderStaticMeshFragment& RenderStaticMeshFragment = GetRenderStaticMeshFragment();
	checkf(RenderStaticMeshFragment.StaticMeshSceneProxyDesc, TEXT("Expecting a valid scene proxy desc"));
	return *RenderStaticMeshFragment.StaticMeshSceneProxyDesc;
}

int32 FMassStaticMeshRenderStateHelper::GetEntitySourceTypeId() const
{
	return UE::StateStream::GetSourceTypeId<FMassStaticMeshRenderStateHelper>();
}
