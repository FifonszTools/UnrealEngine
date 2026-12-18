// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshEntityComponentImpl_Static.h"

#include "ExecutionManager.h"
#include "EntityMassHelper.h"
#include "MeshEntityComponent.h"
#include "Mesh/MassEngineMeshFragments.h"
#if WITH_EDITOR
#include "Engine/World.h"
#include "Mass/EntityManager.h"
#include "MassEntitySubsystem.h"
#endif // WITH_EDITOR
#include "ObjectCacheEventSink.h"
#include "SceneInterface.h"
#include "StaticMeshEngineData.h"
#include "StaticMeshSceneProxyDesc.h"
#include "NaniteSceneProxy.h"
#include "StaticMeshComponentHelper.h"
#include "StaticMeshResources.h"
#include "Engine/StaticMeshSocket.h"
#include "Assets/AssetTypes.h"
#include "VerseVM/VVMNames.h"
#include "StaticMeshComponentLODInfo.h"
#include "ShadowMap.h"

void FMeshEntityComponentImpl_Static::OnOwnerBeginDestroy()
{
	Super::OnOwnerBeginDestroy();

#if WITH_EDITOR
	FObjectCacheEventSink::NotifyStaticMeshChanged_Concurrent(this);
#endif
}

void FMeshEntityComponentImpl_Static::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	FMeshEntityComponentImpl::GetResourceSizeEx(CumulativeResourceSize);

	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FMeshEntityComponentImpl_Static) - sizeof(FMeshEntityComponentImpl)); // TODO some better way to do this?
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(LODData.GetAllocatedSize() + 
		SceneProxyDesc.MaterialSlotsOverlayMaterial.GetAllocatedSize() + 
		SceneProxyDesc.MaterialCacheTextures.GetAllocatedSize());
}

void FMeshEntityComponentImpl_Static::InitializeMass(TNotNull<verse::entity*> Entity)
{
	UE::SceneGraphAPI::Mass::AddConstFragmentToShare(Entity, FInstancedStruct::Make(FMassStaticMeshFragment(GetStaticMesh())));
	UE::SceneGraphAPI::Mass::AddInitializationSignal(Entity, UE::Mass::Signals::MeshChanged);
}

void FMeshEntityComponentImpl_Static::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
	if (UStaticMesh* StaticMesh = GetStaticMesh())
	{
		StaticMesh->GetUsedMaterials(OutMaterials, [this, StaticMesh](int32 Index)
		{
			// The used-materials list feeds asset-keyed systems, so report the source asset.
			IMaterial* Material = GetMaterial(Index);
			UMaterialInterface* MaterialAsset = Material ? Material->GetSourceAsset() : nullptr;
			if (MaterialAsset == nullptr)
			{
				MaterialAsset = StaticMesh->GetMaterial(Index);
			}
			return MaterialAsset;
		});
	}
}

#if WITH_EDITOR
void FMeshEntityComponentImpl_Static::OnMeshAssetRedirected()
{
	verse::mesh_component* Component = GetMeshComponent();
	verse::entity* Entity = Component ? Component->GetEntity() : nullptr;
	if (!Entity)
	{
		return;
	}

	UStaticMesh* StaticMesh = GetStaticMesh();
	if (StaticMesh)
	{
		UE::SceneGraphAPI::Mass::SwapConstFragmentToShare(Entity, FInstancedStruct::Make(FMassStaticMeshFragment(StaticMesh))
			, UE::SceneGraphAPI::Mass::IgnoreChangedResult, EMassSharedFragmentSwapNotification::NotifyObservers
			, UE::Mass::Signals::MeshChanged);
	}
	else
	{
		UE::SceneGraphAPI::Mass::RemoveConstFragmentToShare<FMassStaticMeshFragment>(Entity);
	}

	if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(Entity->GetWorld()))
	{
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
		if (!EntityManager.IsProcessing())
		{
			EntityManager.FlushCommands();
		}
	}

	if (IsAddedToWorld())
	{
		if (StaticMesh && StaticMesh->IsCompiling())
		{
			// RecreateRenderState returns early while compiling; tear down the old mesh's proxy and clear stale bounds before GC
			// while PostStaticMeshCompilation handles rebuilding once the replacement finishes compiling.
			DestroyRenderState();
			SceneProxyDesc.StaticMesh = nullptr;
			PrimitiveSceneDesc.LocalBounds = FBoxSphereBounds(ForceInit);
		}
		else
		{
			RecreateRenderState();
			if (!StaticMesh)
			{
				SceneProxyDesc.StaticMesh = nullptr;
				PrimitiveSceneDesc.LocalBounds = ComputeLocalBounds();
			}
		}
	}
}

void FMeshEntityComponentImpl_Static::OnMeshRebuild(bool bRenderDataChanged)
{
	// Invalidate vertex color + static lighting here (if any)
}

void FMeshEntityComponentImpl_Static::PreStaticMeshCompilation()
{
}

void FMeshEntityComponentImpl_Static::PostStaticMeshCompilation()
{
	RecreateRenderState();
}
#endif

UStaticMesh* FMeshEntityComponentImpl_Static::GetStaticMesh() const
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? Cast<UStaticMesh>(MeshComponent->GetUEAsset()) : nullptr;
}

void FMeshEntityComponentImpl_Static::InitializeSceneProxyDescDynamicProperties()
{
	Super::InitializeSceneProxyDescDynamicProperties();

	if (UStaticMesh* StaticMesh = GetStaticMesh())
	{
		SceneProxyDesc.StaticMesh = StaticMesh;
		if (const verse::mesh_component* MeshComponent = GetMeshComponent())
		{
			SceneProxyDesc.bCollisionEnabled = MeshComponent->IsCollidable();
			SceneProxyDesc.bEvaluateWorldPositionOffset = MeshComponent->GetEvaluateWorldPositionOffset();
			SceneProxyDesc.WorldPositionOffsetDisableDistance = MeshComponent->GetWorldPositionOffsetDisableDistance();
		}
#if WITH_EDITOR
		SceneProxyDesc.TextureStreamingTransformScale = GetTransform().GetMaximumAxisScale();
#endif

		if (FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData())
		{
			SceneProxyDesc.NaniteResources = RenderData->GetNaniteResources();
		}

		GetMaterialsFromComponent(OverrideMaterials);
		EnsureOverrideMaterialsReady();
		SceneProxyDesc.SetOverrideMaterials(OverrideMaterials);
	}
}

FPrimitiveSceneProxy* FMeshEntityComponentImpl_Static::CreateSceneProxy()
{
	if (UStaticMesh* StaticMesh = GetStaticMesh())
	{
		check(GetWorld());
		FSceneInterface* Scene = GetScene();
		
		check(Scene);

		InitializeSceneProxyDescDynamicProperties();

		check(SceneProxyDesc.Scene);
		check(SceneProxyDesc.Scene == Scene);
		check(SceneProxyDesc.World == Scene->GetWorld());
		check(SceneProxyDesc.FeatureLevel == Scene->GetFeatureLevel());
		check(SceneProxyDesc.ComponentId == PrimitiveSceneData.PrimitiveSceneId);

		FStaticMeshComponentHelper::ESceneProxyCreationError SceneProxyCreationError;
		return FStaticMeshComponentHelper::CreateSceneProxy<FMeshEntityComponentImpl_Static, /*bRenderDataReady=*/false>(*this, &SceneProxyCreationError);
	}

	return nullptr;
}

FPrimitiveSceneProxy* FMeshEntityComponentImpl_Static::CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite)
{
	check(GetWorld());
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

FBoxSphereBounds FMeshEntityComponentImpl_Static::ComputeBounds(const FTransform& LocalToWorld) const
{
	if (UStaticMesh* StaticMesh = GetStaticMesh())
	{
		// Graphics bounds.
		FBoxSphereBounds NewBounds = StaticMesh->GetBounds().TransformBy(LocalToWorld);
		return NewBounds;
	}
	else
	{
		return FBoxSphereBounds(LocalToWorld.GetLocation(), FVector::ZeroVector, 0.f);
	}
}

void FMeshEntityComponentImpl_Static::CreateRenderState(FRegisterComponentContext* Context)
{
#if WITH_EDITOR
	FObjectCacheEventSink::NotifyStaticMeshChanged_Concurrent(this);
#endif

	Super::CreateRenderState(Context);
}

void FMeshEntityComponentImpl_Static::DestroyRenderState()
{
#if WITH_EDITOR
	FObjectCacheEventSink::NotifyStaticMeshChanged_Concurrent(this);
#endif

	Super::DestroyRenderState();
}

bool FMeshEntityComponentImpl_Static::ShouldCreateRenderState() const
{
	// It is especially important to avoid creating a render state for an invalid or compiling static mesh.
	// The shader compiler might try to replace materials on a component that has a render state but doesn't
	// even have a render proxy which would cause huge game-thread stalls in render state recreation code that
	// doesn't have to be run in the first place.
	if (GetStaticMesh() == nullptr)
	{
		UE_LOGF(LogStaticMesh, Verbose, "ShouldCreateRenderState returned false for %ls (StaticMesh is null)", *GetFullName());
		return false;
	}

	// The render state will be recreated after compilation finishes in case it is skipped here.
	if (GetStaticMesh()->IsCompiling())
	{
		UE_LOGF(LogStaticMesh, Verbose, "ShouldCreateRenderState returned false for %ls (StaticMesh is not ready)", *GetFullName());
		return false;
	}

	return true;
}

UStreamableRenderAsset* FMeshEntityComponentImpl_Static::GetStreamableNaniteAsset() const
{
	UStaticMesh* StaticMesh = GetStaticMesh();

	if (StaticMesh == nullptr || !StaticMesh->HasValidNaniteData() || !StaticMesh->GetStreamableResourceState().bSupportsStreaming)
	{
		return nullptr;
	}

	return StaticMesh;
}

void FMeshEntityComponentImpl_Static::GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const
{
	UStaticMesh* StaticMesh = GetStaticMesh();

	if (!StaticMesh || StaticMesh->IsCompiling() || !(StaticMesh->HasValidRenderData() || StaticMesh->HasValidNaniteData()))
	{
		return;
	}

	const FBoxSphereBounds& Bounds = GetBounds();

	const int32 NumMaterials = StaticMesh->GetStaticMaterials().Num();
	for (int32 MaterialIndex = 0; MaterialIndex < NumMaterials; ++MaterialIndex)
	{
		FPrimitiveMaterialInfo MaterialData;
		MaterialData.Material = FStaticMeshComponentHelper::GetMaterial(*this, MaterialIndex, false);
		MaterialData.UVChannelData = StaticMesh->GetUVChannelData(MaterialIndex);
		MaterialData.PackedRelativeBox = PackedRelativeBox_Identity;

		if (MaterialData.IsValid())
		{
			LevelContext.ProcessMaterial(Bounds, MaterialData, 1.0f, OutStreamingRenderAssets, false);
		}
	}

	if (StaticMesh->RenderResourceSupportsStreaming() && (StaticMesh->GetRenderAssetType() == EStreamableRenderAssetType::StaticMesh))
	{
		const float TexelFactor = IsRegistered() ? Bounds.SphereRadius * 2.f : 0.f;
		OutStreamingRenderAssets.Emplace(StaticMesh, Bounds, TexelFactor, PackedRelativeBox_Identity, true, false);
	}
}

int32 FMeshEntityComponentImpl_Static::GetMaterialSlotIndex(FName InMaterialSlotName) const
{
	if (UStaticMesh* StaticMesh = GetStaticMesh())
	{
		const TArray<FStaticMaterial>& MaterialsArray = StaticMesh->GetStaticMaterials();
		for (int32 MaterialIndex = 0; MaterialIndex < MaterialsArray.Num(); ++MaterialIndex)
		{
			if (InMaterialSlotName == MaterialsArray[MaterialIndex].MaterialSlotName)
			{
				return MaterialIndex;
			}
		}
	}

	return INDEX_NONE;
}

float FMeshEntityComponentImpl_Static::GetStreamingScale() const
{
	return GetTransform().GetMaximumAxisScale();
}

void FMeshEntityComponentImpl_Static::SetParameterFromProperty(const FProperty* InProperty)
{
	if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(InProperty))
	{
		verse::mesh_component* MeshComponent = GetMeshComponent();
		if (verse::material* Material = Cast<verse::material>(ObjectProperty->GetObjectPropertyValue_InContainer(MeshComponent)))
		{
			if (int32 SlotIndex = GetMaterialSlotIndex(Verse::Names::UEPropToVerseFName(ObjectProperty->GetFName())); SlotIndex != INDEX_NONE)
			{
				MeshComponent->SetMaterial(Material, SlotIndex);
			}
		}
	}
}

int32 FMeshEntityComponentImpl_Static::GetNumMaterials() const
{
	if (UStaticMesh* StaticMesh = GetStaticMesh())
	{
		return StaticMesh->GetStaticMaterials().Num();
	}
	return 0;
}

IMaterial* FMeshEntityComponentImpl_Static::GetMaterial(int32 MaterialIndex) const
{
	return GetMaterial(MaterialIndex, false);
}

UMaterialInterface* FMeshEntityComponentImpl_Static::GetNaniteAuditMaterial(int32 MaterialIndex) const
{
	// The audit inspects asset state (blend modes, usage flags, shading models).
	IMaterial* Material = GetMaterial(MaterialIndex, true);
	return Material ? Material->GetSourceAsset() : nullptr;
}

bool FMeshEntityComponentImpl_Static::UseNaniteOverrideMaterials(bool bDoingMaterialAudit) const
{
	return Nanite::FNaniteResourcesHelper::UseNaniteOverrideMaterials(*this, bDoingMaterialAudit);
}

bool FMeshEntityComponentImpl_Static::ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const
{
	return Nanite::FNaniteResourcesHelper::ShouldCreateNaniteProxy(SceneProxyDesc, OutNaniteMaterials);
}

IMaterial* FMeshEntityComponentImpl_Static::GetMaterial(int32 MaterialIndex, bool bDoingNaniteMaterialAudit) const
{
	return FStaticMeshComponentHelper::GetMaterial(*this, MaterialIndex, bDoingNaniteMaterialAudit);
}

const Nanite::FResources* FMeshEntityComponentImpl_Static::GetNaniteResources() const
{
	if (GetStaticMesh() && GetStaticMesh()->GetRenderData())
	{
		return GetStaticMesh()->GetRenderData()->GetNaniteResources();
	}
	return nullptr;
}

UBodySetup* FMeshEntityComponentImpl_Static::GetBodySetup() const
{
	if (const UStaticMesh* StaticMesh = GetStaticMesh())
	{
		return StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup();
	}

	return nullptr;
}

bool FMeshEntityComponentImpl_Static::GetSocketTransform(FName InSocketName, FTransform& OutTransform, bool bWorldSpace) const
{
	const UStaticMesh* StaticMesh = GetStaticMesh();
	if (!StaticMesh)
	{
		return false;
	}

	const UStaticMeshSocket* Socket = StaticMesh->FindSocket(InSocketName);
	if (!Socket)
	{
		return false;
	}

	const FTransform SocketLocal(Socket->RelativeRotation, Socket->RelativeLocation, Socket->RelativeScale);
	OutTransform = bWorldSpace ? SocketLocal * GetTransform() : SocketLocal;
	return true;
}

bool FMeshEntityComponentImpl_Static::HasSocket(FName InSocketName) const
{
	const UStaticMesh* StaticMesh = GetStaticMesh();
	return StaticMesh != nullptr && StaticMesh->FindSocket(InSocketName) != nullptr;
}

bool FMeshEntityComponentImpl_Static::IsDisallowNanite() const
{
	return SceneProxyDesc.IsDisallowNanite();
}

bool FMeshEntityComponentImpl_Static::IsForceDisableNanite() const
{
	return SceneProxyDesc.IsForceDisableNanite();
}

bool FMeshEntityComponentImpl_Static::IsForceNaniteForMasked() const
{
	return SceneProxyDesc.IsForceNaniteForMasked();
}

int32 FMeshEntityComponentImpl_Static::GetForcedLodModel() const
{
	return SceneProxyDesc.GetForcedLodModel();
}

int32 FMeshEntityComponentImpl_Static::GetWorldPositionOffsetDisableDistance() const
{
	return SceneProxyDesc.GetWorldPositionOffsetDisableDistance();
}

bool FMeshEntityComponentImpl_Static::EvaluateWorldPositionOffsetInRayTracing() const
{
	return SceneProxyDesc.EvaluateWorldPositionOffsetInRayTracing();
}

float FMeshEntityComponentImpl_Static::GetNanitePixelProgrammableDistance() const
{
	return SceneProxyDesc.GetNanitePixelProgrammableDistance();
}

bool FMeshEntityComponentImpl_Static::GetOverrideMinLOD() const
{
	return SceneProxyDesc.bOverrideMinLOD;
}

int32 FMeshEntityComponentImpl_Static::GetMinLOD() const
{
	return SceneProxyDesc.MinLOD;
}

bool FMeshEntityComponentImpl_Static::GetForceNaniteForMasked() const
{
	return SceneProxyDesc.bForceNaniteForMasked;
}

#if WITH_EDITORONLY_DATA
bool FMeshEntityComponentImpl_Static::IsDisplayNaniteFallbackMesh() const
{
	return SceneProxyDesc.IsDisplayNaniteFallbackMesh();
}
#endif

bool FMeshEntityComponentImpl_Static::HasValidNaniteData() const
{
	return Nanite::FNaniteResourcesHelper::HasValidNaniteData(*this);
}

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
void FMeshEntityComponentImpl_Static::CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	FStaticMeshComponentHelper::CollectPSOPrecacheData(*this, BasePrecachePSOParams, OutParams);
}
#endif
