// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	StaticMeshSceneProxy.cpp: Static mesh rendering code.
=============================================================================*/

#include "StaticMeshSceneProxy.h"
#include "ShowFlags/DebugShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "Materials/MaterialInterfaceEngineData.h"
#include "StaticMeshEngineData.h"
#include "Tasks/Task.h"
#include "BodySetupEnums.h"
#include "EngineStats.h"
#include "EngineLogs.h"
#include "PrimitiveViewRelevance.h"
#include "LightMap.h"
#include "MaterialDomain.h"
#include "RenderUtils.h"
#include "SceneInterface.h"
#include "ScenePrimitiveDataEngine.h"
#include "Engine/MapBuildDataRegistry.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInstance.h"
#include "MaterialShared.h"
#include "Engine/MaterialOverlayHelper.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshMinLODSettings.h"
#include "ComponentReregisterContext.h"
#include "EngineUtils.h"
#include "SceneView.h"
#include "StaticMeshComponentLODInfo.h"
#include "StaticMeshResources.h"
#include "PhysicalMaterials/PhysicalMaterialMask.h"

#include "DistanceFieldVolumeData.h"
#include "MeshCardRepresentation.h"
#include "Components/BrushComponent.h"
#include "ComponentRecreateRenderStateContext.h"
#include "PhysicsEngine/BodySetup.h"
#include "Engine/LODActor.h"
#include "WorldPartition/HLOD/HLODActor.h"
#include "UnrealEngine.h"
#include "PrimitiveSceneInfo.h"
#include "NaniteSceneProxy.h"
#include "Rendering/RayTracingWPO.h"
#include "RenderCore.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "EngineModule.h"
#include "MeshPaintVisualize.h"
#include "ShadowMap.h"
#include "VT/MeshPaintVirtualTexture.h"
#include "TextureResource.h"

#include "StaticMeshSceneProxyDesc.h"
#include "StaticMeshComponentHelper.h"
#include "MaterialCache/MaterialCache.h"
#include "MaterialCache/MaterialCacheVirtualTexture.h"
#include "Rendering/NaniteResourcesHelper.h"
#include "PSOPrecacheSettings.h"
#include "MeshComponentDebugRendering.h"
#include "MaterialCache/MaterialCacheMaterial.h"

#if WITH_EDITORONLY_DATA
#include "Materials/MaterialInterfaceBuildData.h"
#endif

#if WITH_EDITOR
#include "Rendering/StaticLightingSystemInterface.h"
#endif

/** If true, optimized depth-only index buffers are used for shadow rendering. */
static bool GUseShadowIndexBuffer = true;

/** If true, reversed index buffer are used for mesh with negative transform determinants. */
static bool GUseReversedIndexBuffer = true;

static void ToggleShadowIndexBuffers()
{
	FlushRenderingCommands();
	GUseShadowIndexBuffer = !GUseShadowIndexBuffer;
	UE_LOGF(LogStaticMesh,Log,"Optimized shadow index buffers %ls",GUseShadowIndexBuffer ? TEXT("ENABLED") : TEXT("DISABLED"));
	FGlobalComponentReregisterContext ReregisterContext;
}

static void ToggleReversedIndexBuffers()
{
	FlushRenderingCommands();
	GUseReversedIndexBuffer = !GUseReversedIndexBuffer;
	UE_LOGF(LogStaticMesh,Log,"Reversed index buffers %ls",GUseReversedIndexBuffer ? TEXT("ENABLED") : TEXT("DISABLED"));
	FGlobalComponentReregisterContext ReregisterContext;
}

static FAutoConsoleCommand GToggleShadowIndexBuffersCmd(
	TEXT("ToggleShadowIndexBuffers"),
	TEXT("Render static meshes with an optimized shadow index buffer that minimizes unique vertices."),
	FConsoleCommandDelegate::CreateStatic(ToggleShadowIndexBuffers)
	);

static bool GStaticMeshComponentBoostPSOPrecachePri = false;
static FAutoConsoleVariableRef CVarStaticMeshComponentBoostPSOPrecachePri(
	TEXT("r.PSOPrecache.StaticMeshComponentPSOPrecachePriority"),
	GStaticMeshComponentBoostPSOPrecachePri,
	TEXT("Static Mesh component PSO precache priority level.\n")
	TEXT(" 0. Static Mesh component's PSO precache requests are set to high priority (default)\n")
	TEXT(" 1. Static Mesh component's PSO precache requests are set to highest priority"),
	ECVF_Default
);

EPSOPrecachePriority GetStaticMeshComponentBoostPSOPrecachePriority()
{
	return GStaticMeshComponentBoostPSOPrecachePri ? EPSOPrecachePriority::Highest : EPSOPrecachePriority::High;
}

static FAutoConsoleCommand GToggleReversedIndexBuffersCmd(
	TEXT("ToggleReversedIndexBuffers"),
	TEXT("Render static meshes with negative transform determinants using a reversed index buffer."),
	FConsoleCommandDelegate::CreateStatic(ToggleReversedIndexBuffers)
	);

// TODO: Should move this outside of SM, since Nanite can be used for multiple primitive types
TAutoConsoleVariable<int32> CVarRenderNaniteMeshes(
	TEXT("r.Nanite"),
	1,
	TEXT("Render static meshes using Nanite."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
	{
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_Scalability | ECVF_RenderThreadSafe
);

// TODO: Should move this outside of SM, since Nanite can be used for multiple primitive types
namespace Nanite
{
	int32 GEnableNaniteMaterialOverrides = 1;
	FAutoConsoleVariableRef CVarEnableNaniteNaterialOverrides(
		TEXT("r.Nanite.MaterialOverrides"),
		GEnableNaniteMaterialOverrides,
		TEXT("Enable support for Nanite specific material overrides."),
		FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
		{
			FGlobalComponentRecreateRenderStateContext Context;
		}),
		ECVF_Scalability | ECVF_RenderThreadSafe
	);
}

bool GForceDefaultMaterial = false;

static void ToggleForceDefaultMaterial()
{
	FlushRenderingCommands();
	GForceDefaultMaterial = !GForceDefaultMaterial;
	UE_LOGF(LogStaticMesh,Log,"Force default material %ls",GForceDefaultMaterial ? TEXT("ENABLED") : TEXT("DISABLED"));
	FGlobalComponentReregisterContext ReregisterContext;
}

static FAutoConsoleCommand GToggleForceDefaultMaterialCmd(
	TEXT("ToggleForceDefaultMaterial"),
	TEXT("Render all meshes with the default material."),
	FConsoleCommandDelegate::CreateStatic(ToggleForceDefaultMaterial)
	);

static TAutoConsoleVariable<int32> CVarRayTracingStaticMeshes(
	TEXT("r.RayTracing.Geometry.StaticMeshes"),
	1,
	TEXT("Defines if static meshes are added to the ray tracing scene.\n")
	TEXT(" 0: raytracing cached MDCs for static mesh are not created.\n")
	TEXT(" 1: raytracing cached MDCs for static mesh are created and instances are added to the RayTracing scene (default).\n")
	TEXT(" 2: static meshes are runtime culled from the RayTracing scene, but keeps the cached state for fast toggling."));

static TAutoConsoleVariable<int32> CVarRayTracingStaticMeshesCacheInstances(
	TEXT("r.RayTracing.Geometry.StaticMeshes.CacheInstances"),
	1,
	TEXT("Whether to cache ray tracing instances of static meshes, so they don't need to be gathered every frame.\n")
	TEXT(" 0: don't cache instances.\n")
	TEXT(" 1: cache instances of static meshes whose ray tracing proxy doesn't use the rendering LODs, since they don't select the ray tracing LOD based on the view (default).\n")
	TEXT(" 2: also cache instances of static meshes ray traced with their rendering LODs. They don't select the LOD per view anymore and use the most detailed streamed-in LOD\n")
	TEXT("    (see r.RayTracing.Geometry.StaticMeshes.RenderingLODBias), like a single LOD ray tracing proxy."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
	{
		// ray tracing primitive flags are only queried when cached ray tracing state is updated
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarRayTracingStaticMeshesRenderingLODBias(
	TEXT("r.RayTracing.Geometry.StaticMeshes.RenderingLODBias"),
	0,
	TEXT("LOD bias for static meshes ray traced with their rendering LODs (no dedicated ray tracing proxy), relative to the most detailed streamed-in LOD (default = 0).\n")
	TEXT("Applies to cached instances (r.RayTracing.Geometry.StaticMeshes.CacheInstances=2) and dynamic geometry, not to the per view LOD selection of r.RayTracing.Geometry.StaticMeshes.CacheInstances=1."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
	{
		// recreate proxies to invalidate the cached ray tracing instances
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarRayTracingStaticMeshesWPOCulling(
	TEXT("r.RayTracing.Geometry.StaticMeshes.WPO.Culling"),
	1,
	TEXT("Enable culling for WPO evaluation for static meshes in ray tracing (default = 1 (Culling enabled))"));

static TAutoConsoleVariable<float> CVarRayTracingStaticMeshesWPOCullingRadius(
	TEXT("r.RayTracing.Geometry.StaticMeshes.WPO.CullingRadius"),
	12000.0f, // 120 m
	TEXT("Do not evaluate world position offset for static meshes outside of this radius in ray tracing effects (default = 12000 (120m))"));

namespace
{
	/** True when LODMaterials are substituted below a screen size threshold, rather than off or forced by a debug mode. */
	bool IsMaterialLODBelowScreenSize()
	{
		return UE::MaterialLOD::IsEnabled() && UE::MaterialLOD::GetDebugMode() == EMaterialLODDebugMode::None;
	}

	/**
	 * GPU instance culling packs batch screen sizes into 3.10 fixed point (FMeshDrawCommandCullingPayload). A threshold
	 * below this packs to 0, which reads as unbounded, and both sides of the split would draw.
	 */
	constexpr float MinMaterialLODScreenSize = 1.0f / 1024.0f;

	/** Applies r.MaterialLOD.DebugMode, which substitutes by LOD index rather than by screen size. */
	IMaterial* ResolveMaterialForMeshLOD(
		IMaterial* Material,
		int32 MeshLODIndex,
		int32 LODCount)
	{
#if !UE_BUILD_SHIPPING
		const EMaterialLODDebugMode DebugMode = UE::MaterialLOD::GetDebugMode();
		if (DebugMode == EMaterialLODDebugMode::None || !Material)
		{
			return Material;
		}

		const int32 FirstAffectedLOD = UE::MaterialLOD::GetDebugLODIndex();
		const bool bLODMatches = (FirstAffectedLOD < 0)
			? (MeshLODIndex == LODCount - 1)
			: (MeshLODIndex >= FirstAffectedLOD);
		if (!bLODMatches)
		{
			return Material;
		}

		if (DebugMode == EMaterialLODDebugMode::ForceDefaultMaterial)
		{
			return UMaterial::GetDefaultMaterial(MD_Surface);
		}

		if (UMaterialInterface* LODMaterial = UE::MaterialLOD::GetLODMaterial(Material->GetSourceAsset()))
		{
			return LODMaterial;
		}
#endif

		return Material;
	}
}

bool ShouldStaticMeshEvaluateWPOInRayTracing(FVector ViewCenter, const FBoxSphereBounds& Bounds)
{
	if (CVarRayTracingStaticMeshesWPOCulling.GetValueOnRenderThread() > 0)
	{
		const float CullingRadius = CVarRayTracingStaticMeshesWPOCullingRadius.GetValueOnRenderThread();

		if (FVector(ViewCenter - Bounds.Origin).Size() > (CullingRadius + Bounds.SphereRadius))
		{
			return false;
		}
	}

	return true;
}

/** Initialization constructor. */
FStaticMeshSceneProxy::FStaticMeshSceneProxy(UStaticMeshComponent* InComponent, bool bForceLODsShareStaticLighting)
	: FStaticMeshSceneProxy(FStaticMeshSceneProxyDesc(InComponent), bForceLODsShareStaticLighting)
{
}

/** Initialization constructor. */
FStaticMeshSceneProxy::FStaticMeshSceneProxy(const FStaticMeshSceneProxyDesc& InProxyDesc, bool bForceLODsShareStaticLighting)
	: FPrimitiveSceneProxy(InProxyDesc, InProxyDesc.GetStaticMesh()->GetFName())
	, RenderData(InProxyDesc.GetStaticMesh()->GetRenderData())
	, OverlayMaterial(InProxyDesc.GetOverlayMaterial())
	, OverlayMaterialMaxDrawDistance(InProxyDesc.GetOverlayMaterialMaxDrawDistance())
	, WPODisableDistance(InProxyDesc.WorldPositionOffsetDisableDistance)
	, ForcedLodModel(InProxyDesc.ForcedLodModel)
	, bCastShadow(InProxyDesc.CastShadow)
	, bReverseCulling(InProxyDesc.bReverseCulling)
	, MaterialRelevance(InProxyDesc.GetMaterialRelevance(GetScene().GetShaderPlatform()))
#if WITH_EDITORONLY_DATA
	, StreamingDistanceMultiplier(FMath::Max(0.0f, InProxyDesc.StreamingDistanceMultiplier))
	, StreamingTransformScale(InProxyDesc.TextureStreamingTransformScale)
	, MaterialStreamingRelativeBoxes(InProxyDesc.MaterialStreamingRelativeBoxes)
	, SectionIndexPreview(InProxyDesc.SectionIndexPreview)
	, MaterialIndexPreview(InProxyDesc.MaterialIndexPreview)
	, bPerSectionSelection(InProxyDesc.SelectedEditorSection != INDEX_NONE || InProxyDesc.SelectedEditorMaterial != INDEX_NONE)
#endif
	, StaticMesh(InProxyDesc.GetStaticMesh())
#if STATICMESH_ENABLE_DEBUG_RENDERING
	, Owner(InProxyDesc.GetOwner())
	, LightMapResolution(InProxyDesc.GetStaticLightMapResolution())
	, BodySetup(InProxyDesc.GetBodySetup())
	, CollisionTraceFlag(ECollisionTraceFlag::CTF_UseSimpleAndComplex)
	, CollisionResponse(InProxyDesc.GetCollisionResponseToChannels())
	, LODForCollision(InProxyDesc.GetStaticMesh()->LODForCollision)
	, bDrawMeshCollisionIfComplex(InProxyDesc.bDrawMeshCollisionIfComplex)
	, bDrawMeshCollisionIfSimple(InProxyDesc.bDrawMeshCollisionIfSimple)
#endif
{
	check(RenderData);
	checkf(RenderData->IsInitialized(), TEXT("Uninitialized Renderdata for Mesh: %s, Mesh NeedsLoad: %i, Mesh NeedsPostLoad: %i, Mesh Loaded: %i, Mesh NeedInit: %i, Mesh IsDefault: %i")
		, *StaticMesh->GetFName().ToString()
		, StaticMesh->HasAnyFlags(RF_NeedLoad)
		, StaticMesh->HasAnyFlags(RF_NeedPostLoad)
		, StaticMesh->HasAnyFlags(RF_LoadCompleted)
		, StaticMesh->HasAnyFlags(RF_NeedInitialization)
		, StaticMesh->HasAnyFlags(RF_ClassDefaultObject)
	);

	bIsStaticMesh = true;

	// Static meshes do not deform internally (save by material effects such as WPO and PDO, which is allowed).
	bHasDeformableMesh = false;

	// Static meshes can write to runtime virtual texture if they are set to do so.
	bSupportsRuntimeVirtualTexture = true;

	// True by constructors of proxy types whitch support gathering of UStreamableAssets
	bImplementsStreamableAssetGathering = true;

	bEvaluateWorldPositionOffset = InProxyDesc.bEvaluateWorldPositionOffset;

	const auto FeatureLevel = GetScene().GetFeatureLevel();
	const EShaderPlatform ShaderPlatform = GetScene().GetShaderPlatform();

	const int32 SMCurrentMinLOD = InProxyDesc.GetStaticMesh()->GetMinLODIdx();
	int32 EffectiveMinLOD = InProxyDesc.bOverrideMinLOD ? InProxyDesc.MinLOD : SMCurrentMinLOD;

	InProxyDesc.GetMaterialSlotsOverlayMaterial(MaterialSlotsOverlayMaterial);

#if WITH_EDITOR
	// If we plan to strip the min LOD during cooking, emulate that behavior in the editor
	static const auto* CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.StaticMesh.StripMinLodDataDuringCooking"));
	check(CVar);
	if (CVar->GetValueOnAnyThread())
	{
		EffectiveMinLOD = FMath::Max<int32>(EffectiveMinLOD, SMCurrentMinLOD);
	}
#endif

#if PLATFORM_DESKTOP
	if (GUseMobileLODBiasOnDesktopES31 != 0 && FeatureLevel == ERHIFeatureLevel::ES3_1)
	{
		// Keep forced LODs and component overrides within the Low-quality cap.
		if (InProxyDesc.GetStaticMesh()->IsMinLodQualityLevelEnable())
		{
			const int32 LowQualityMinLOD = InProxyDesc.GetStaticMesh()->GetQualityLevelMinLOD().GetValue(static_cast<int32>(EPerQualityLevels::Low));
			EffectiveMinLOD = FMath::Max(EffectiveMinLOD, LowQualityMinLOD);
		}
		EffectiveMinLOD += InProxyDesc.GetStaticMesh()->GetRenderData()->LODBiasModifier;
	}
#endif

	bool bUsePSOPrecacheFallbackMaterial = InProxyDesc.UsePSOPrecacheFallbackMaterial();

	// Find the first LOD with any vertices (ie that haven't been stripped)
	int FirstAvailableLOD = 0;
	for (; FirstAvailableLOD < RenderData->LODResources.Num()-1; FirstAvailableLOD++)
	{
		if (RenderData->LODResources[FirstAvailableLOD].GetNumVertices() > 0)
		{
			break;
		}
	}

	if (GForceDefaultMaterial)
	{
		MaterialRelevance |= UMaterial::GetDefaultMaterial(MD_Surface)->GetRelevance(ShaderPlatform);
	}
	else if (bUsePSOPrecacheFallbackMaterial)
	{
		MaterialRelevance |= UPSOPrecacheSettingsManager::GetFallbackMaterial() ? UPSOPrecacheSettingsManager::GetFallbackMaterial()->GetRelevance(ShaderPlatform) : FMaterialRelevance();
	}

	check(FirstAvailableLOD < RenderData->LODResources.Num())

	ClampedMinLOD = FMath::Clamp(EffectiveMinLOD, FirstAvailableLOD, RenderData->LODResources.Num() - 1);

	SetWireframeColor(InProxyDesc.GetWireframeColor());

	// Copy the pointer to the volume data, async building of the data may modify the one on FStaticMeshLODResources while we are rendering
	DistanceFieldData = RenderData->LODResources[0].DistanceFieldData;
	CardRepresentationData = RenderData->LODResources[0].CardRepresentationData;

	bSupportsDistanceFieldRepresentation = MaterialRelevance.bOpaque && !MaterialRelevance.bUsesSkyMaterial && !MaterialRelevance.bUsesSingleLayerWaterMaterial && DistanceFieldData && DistanceFieldData->IsValid();
	bCastsDynamicIndirectShadow = InProxyDesc.bCastDynamicShadow && InProxyDesc.CastShadow && InProxyDesc.bCastDistanceFieldIndirectShadow && InProxyDesc.Mobility != EComponentMobility::Static && !InProxyDesc.bIsFirstPerson;
	DynamicIndirectShadowMinVisibility = FMath::Clamp(InProxyDesc.DistanceFieldIndirectShadowMinVisibility, 0.0f, 1.0f);
	DistanceFieldSelfShadowBias = FMath::Max(InProxyDesc.bOverrideDistanceFieldSelfShadowBias ? InProxyDesc.DistanceFieldSelfShadowBias : InProxyDesc.GetStaticMesh()->DistanceFieldSelfShadowBias, 0.0f);

	// Build the proxy's LOD data.
	bool bAnySectionCastsShadows = false;
	LODs.Empty(RenderData->LODResources.Num());
	const bool bLODsShareStaticLighting = RenderData->bLODsShareStaticLighting || bForceLODsShareStaticLighting;

	for (int32 LODIndex = 0; LODIndex < RenderData->LODResources.Num(); LODIndex++)
	{
		FLODInfo* NewLODInfo = new (LODs) FLODInfo(InProxyDesc, UE::StaticMesh::GetLODVertexFactories(*RenderData), LODIndex, ClampedMinLOD, bLODsShareStaticLighting);

		// Under certain error conditions an LOD's material will be set to 
		// DefaultMaterial. Ensure our material view relevance is set properly.
		const int32 NumSections = NewLODInfo->Sections.Num();
		for (int32 SectionIndex = 0; SectionIndex < NumSections; ++SectionIndex)
		{
			const FLODInfo::FSectionInfo& SectionInfo = NewLODInfo->Sections[SectionIndex];
			bAnySectionCastsShadows |= RenderData->LODResources[LODIndex].Sections[SectionIndex].bCastShadow;
			if (SectionInfo.Material == UMaterial::GetDefaultMaterial(MD_Surface))
			{
				MaterialRelevance |= UMaterial::GetDefaultMaterial(MD_Surface)->GetRelevance(ShaderPlatform);
			}

			MaxWPOExtent = FMath::Max(MaxWPOExtent, SectionInfo.Material->GetSourceAsset()->GetMaxWorldPositionOffsetDisplacement());
		}
	}

	if (bUsePSOPrecacheFallbackMaterial)
	{
		OverlayMaterial = nullptr;

		//Null out the overlay material to avoid the extra drawing with the same result.
		FMaterialOverlayHelper::ForceMaterial(MaterialSlotsOverlayMaterial, nullptr);
	}

#if RHI_RAYTRACING
	bSupportRayTracing = IsRayTracingAllowed() && InProxyDesc.GetStaticMesh()->bSupportRayTracing;
	bHasRayTracingRepresentation = false;
	bDynamicRayTracingInstances = false;
	bDynamicRayTracingGeometry = false;
	bCreateDynamicRayTracingGeometries = true;

	if (bSupportRayTracing && !ensureMsgf(RenderData->RayTracingProxy, TEXT("StaticMesh [%s] missing RayTracingProxy."), StaticMesh ? *StaticMesh->GetName() : TEXT("None")))
	{
		bSupportRayTracing = false;
	}

	if (bSupportRayTracing)
	{
		FRayTracingWPOInputs WPOInputs;
		WPOInputs.bMaterialsUseWorldPositionOffset = MaterialRelevance.bUsesWorldPositionOffset;
		WPOInputs.bEvaluateWorldPositionOffset = bEvaluateWorldPositionOffset;
		WPOInputs.bEvaluateWorldPositionOffsetInRayTracing = InProxyDesc.bEvaluateWorldPositionOffsetInRayTracing;

		const FRayTracingWPOConfig WPOConfig = ResolveRayTracingWPOConfig(WPOInputs);

		bHasRayTracingRepresentation = WPOConfig.bHasRayTracingRepresentation;
		bDynamicRayTracingGeometry = WPOConfig.bDynamicRayTracingGeometry;

		// when ray tracing proxy uses rendering LODs we can use the FLODInfo for ray tracing
		// otherwise initialize RayTracingLODInfos to be used in GetRayTracingMeshElement(...)
		if (!RenderData->RayTracingProxy->bUsingRenderingLODs)
		{
			RayTracingLODInfos.Empty(RenderData->RayTracingProxy->LODs.Num());
			for (int32 LODIndex = 0; LODIndex < RenderData->RayTracingProxy->LODs.Num(); LODIndex++)
			{
				new (RayTracingLODInfos) FRayTracingLODInfo(InProxyDesc, LODIndex);
			}
		}
	}
#endif

	// WPO is typically used for ambient animations, so don't include in cached shadowmaps
	// Note mesh animation can also come from PDO or Tessellation but they are typically static uses so we ignore them for cached shadowmaps
	bGoodCandidateForCachedShadowmap = CacheShadowDepthsFromPrimitivesUsingWPO() || (!MaterialRelevance.bUsesWorldPositionOffset && !MaterialRelevance.bUsesDisplacement);

	// Disable shadow casting if no section has it enabled.
	bCastShadow = bCastShadow && bAnySectionCastsShadows;
	bCastDynamicShadow = bCastDynamicShadow && bCastShadow;

	bStaticElementsAlwaysUseProxyPrimitiveUniformBuffer = true;

	EnableGPUSceneSupportFlags();

#if STATICMESH_ENABLE_DEBUG_RENDERING
	// Setup Hierarchical LOD index
	enum HLODColors
	{
		HLODNone	= 0,	// Not part of a HLOD cluster (draw as white when visualizing)
		HLODChild	= 1,	// Part of a HLOD cluster but still a plain mesh
		HLOD0		= 2		// Colors for HLOD levels start at index 2
	};

	if (ALODActor* LODActorOwner = Cast<ALODActor>(Owner))
	{
		HierarchicalLODIndex = HLODColors::HLOD0 + LODActorOwner->LODLevel - 1; // ALODActor::LODLevel count from 1
	}
	else if (AWorldPartitionHLOD* WorldPartitionHLODOwner = Cast<AWorldPartitionHLOD>(Owner))
	{
		HierarchicalLODIndex = HLODColors::HLOD0 + WorldPartitionHLODOwner->GetLODLevel();
	}
	else if (InProxyDesc.GetLODParentPrimitive())
	{
		HierarchicalLODIndex = HLODColors::HLODChild;
	}
	else
	{
		HierarchicalLODIndex = HLODColors::HLODNone;
	}

	if (BodySetup)
	{
		CollisionTraceFlag = BodySetup->GetCollisionTraceFlag();
	}
#endif

	AddSpeedTreeWind();

	// Enable dynamic triangle reordering to remove/reduce sorting issue when rendered with a translucent material (i.e., order-independent-transparency)
	bSupportsSortedTriangles = InProxyDesc.bSortTriangles;

	if (IsAllowingApproximateOcclusionQueries())
	{
		bAllowApproximateOcclusion = true;
	}

	bOpaqueOrMasked = MaterialRelevance.bOpaque;
	bSupportsMaterialCache = MaterialRelevance.bSamplesMaterialCache;

	if (bSupportsMaterialCache)
	{
		bAutoBindsMaterialCacheField = DoesAnyMaterialAutoBindMaterialCacheField(InProxyDesc);
	}
	
	if (!MaterialRelevance.bUsesSingleLayerWaterMaterial)
	{
		UpdateVisibleInLumenScene();
	}

	MeshPaintTextureResource = InProxyDesc.GetMeshPaintTextureResource();
	MeshPaintTextureCoordinateIndex = InProxyDesc.MeshPaintTextureCoordinateIndex;

	if (InProxyDesc.ShouldCreateMaterialCacheProxy())
	{
		for (UMaterialCacheVirtualTexture* MaterialCacheTexture : InProxyDesc.MaterialCacheTextures)
		{
			if (FMaterialCacheVirtualTextureRenderProxy* RenderProxy = MaterialCacheTexture->CreateRenderProxy(
				InProxyDesc.MaterialCacheUVRegion,
				InProxyDesc.MaterialCacheTextureCoordinateIndex
			))
			{
				MaterialCacheRenderProxies.Emplace(RenderProxy);
			}
		}
		
		MaterialCacheDescriptor = PackMaterialCacheDescriptor(
			UINT16_MAX,
			InProxyDesc.MaterialCacheTextureCoordinateIndex
		);
	}
}

void FStaticMeshSceneProxy::SetEvaluateWorldPositionOffsetInRayTracing(FRHICommandListBase& RHICmdList, bool bEvaluate)
{
#if RHI_RAYTRACING
	if (!bSupportRayTracing)
	{
		return;
	}

	FRayTracingWPOInputs WPOInputs;
	WPOInputs.bMaterialsUseWorldPositionOffset = MaterialRelevance.bUsesWorldPositionOffset;
	WPOInputs.bEvaluateWorldPositionOffset = bEvaluateWorldPositionOffset;
	WPOInputs.bEvaluateWorldPositionOffsetInRayTracing = bEvaluate;

	ApplyRayTracingWPOConfig(RHICmdList, ResolveRayTracingWPOConfig(WPOInputs));
#endif
}

int32 FStaticMeshSceneProxy::GetLightMapCoordinateIndex() const
{
	const int32 LightMapCoordinateIndex = StaticMesh != nullptr ? StaticMesh->GetPartial<FStaticMeshEngineData>().GetLightMapCoordinateIndex() : INDEX_NONE;
	return LightMapCoordinateIndex;
}

bool FStaticMeshSceneProxy::GetInstanceWorldPositionOffsetDisableDistance(float& OutWPODisableDistance) const
{
	OutWPODisableDistance = WPODisableDistance;
	return WPODisableDistance > 0.0f;
}

void FStaticMeshSceneProxy::GetStreamableRenderAssetInfo(const FBoxSphereBounds& InPrimitiveBounds, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamableRenderAssets) const
{
	constexpr float ComponentScaling = 1.0f;
	const EMaterialQualityLevel::Type QualityLevel = GetCurrentMaterialQualityLevelChecked();
	for (const FLODInfo& LOD : LODs)
	{
		for (const FLODInfo::FSectionInfo Section : LOD.Sections)
		{
			if (const IMaterial* ShadingMaterial = Section.Material)
			{
				const static FMeshUVChannelInfo Fallback(1.0f);
				// If no material assigned to mesh it will return null - lets use fallback in those cases
				const FMeshUVChannelInfo* UVChannelData = StaticMesh->GetUVChannelData(Section.MaterialIndex);

				const FMeshUVChannelInfo* UsedUvChannelData = UVChannelData ? UVChannelData : &Fallback;

				if (TSharedPtr<const FMaterialCachedTexturesSamplingInfo> CachedSamplingInfo = ShadingMaterial->GetCachedTexturesSamplingInfo())
				{
					UE::MaterialEngine::GetStreamingRenderAssetPrimitiveInfo(*CachedSamplingInfo, InPrimitiveBounds, ComponentScaling, *UsedUvChannelData, QualityLevel, OutStreamableRenderAssets);
				}
				else
				{
					// Unexpected - Cache unavailable
					// Skip this material, the streamer won't see this material's textures.
					ensureMsgf(IsRunningCookCommandlet(), TEXT("No cached texture sampling info for material %s; skipping its textures in the streaming report."), *ShadingMaterial->GetUObject()->GetName());
				}
			}
		}

		if (const FLightMap* LightMap = LOD.GetLightMap())
		{
			if (const FLightMap2D* LightMap2D = LightMap->GetLightMap2D())
			{
				uint32 LightMapIndex = AllowHighQualityLightmaps(GetScene().GetFeatureLevel()) ? 0 : 1;
				const FVector2D& Scale = LightMap2D->GetCoordinateScale();
				if (LightMap2D->IsValid(LightMapIndex) && Scale.X > UE_SMALL_NUMBER && Scale.Y > UE_SMALL_NUMBER)
				{
					const float TexelFactor = StaticMesh->GetLightmapUVDensity() / FMath::Min(Scale.X, Scale.Y);
					OutStreamableRenderAssets.Add(FStreamingRenderAssetPrimitiveInfo{const_cast<UTexture2D*>(LightMap2D->GetTexture(LightMapIndex)), InPrimitiveBounds, TexelFactor, PackedRelativeBox_Identity});
					OutStreamableRenderAssets.Add(FStreamingRenderAssetPrimitiveInfo{LightMap2D->GetAOMaterialMaskTexture(), InPrimitiveBounds, TexelFactor, PackedRelativeBox_Identity});
					OutStreamableRenderAssets.Add(FStreamingRenderAssetPrimitiveInfo{LightMap2D->GetSkyOcclusionTexture(), InPrimitiveBounds, TexelFactor, PackedRelativeBox_Identity});
				}
			}
		}

		if (const FShadowMap* ShadowMap = LOD.GetShadowMap())
		{
			if (const FShadowMap2D* ShadowMap2D = ShadowMap->GetShadowMap2D())
			{
				const FVector2D& Scale = ShadowMap2D->GetCoordinateScale();
				const float TexelFactor = StaticMesh->GetLightmapUVDensity() / FMath::Min(Scale.X, Scale.Y);
				if (Scale.X > UE_SMALL_NUMBER && Scale.Y > UE_SMALL_NUMBER)
				{
					OutStreamableRenderAssets.Add(FStreamingRenderAssetPrimitiveInfo{const_cast<UTexture2D*>(ShadowMap2D->GetTexture()), InPrimitiveBounds, TexelFactor, PackedRelativeBox_Identity});
				}
			}
		}
	}
	
	if (StaticMesh->RenderResourceSupportsStreaming() && (StaticMesh->GetRenderAssetType() == EStreamableRenderAssetType::StaticMesh))
	{
		const float TexelFactor = ForcedLodModel > 0 ? - (StaticMesh->GetRenderData()->LODResources.Num() - ForcedLodModel + 1) : InPrimitiveBounds.SphereRadius * 2.0f;
		OutStreamableRenderAssets.Add(FStreamingRenderAssetPrimitiveInfo(const_cast<UStaticMesh*>(StaticMesh), InPrimitiveBounds, TexelFactor, PackedRelativeBox_Identity, true, false));
	}
}

FStaticMeshSceneProxy::~FStaticMeshSceneProxy()
{
}

void FStaticMeshSceneProxy::AddSpeedTreeWind()
{
	if (StaticMesh && RenderData && StaticMesh->SpeedTreeWind.IsValid())
	{
		for (FStaticMeshVertexFactories& VertexFactories : UE::StaticMesh::GetLODVertexFactories(*RenderData))
		{
			GetScene().AddSpeedTreeWind(&VertexFactories.VertexFactory, StaticMesh);
			GetScene().AddSpeedTreeWind(&VertexFactories.VertexFactoryOverrideColorVertexBuffer, StaticMesh);
		}
	}
}

void FStaticMeshSceneProxy::RemoveSpeedTreeWind()
{
	if (StaticMesh && RenderData && StaticMesh->SpeedTreeWind.IsValid())
	{
		for (FStaticMeshVertexFactories& VertexFactories : UE::StaticMesh::GetLODVertexFactories(*RenderData))
		{
			GetScene().RemoveSpeedTreeWind_RenderThread(&VertexFactories.VertexFactoryOverrideColorVertexBuffer, StaticMesh);
			GetScene().RemoveSpeedTreeWind_RenderThread(&VertexFactories.VertexFactory, StaticMesh);
		}
	}
}

bool UStaticMeshComponent::SetLODDataCount( const uint32 MinSize, const uint32 MaxSize )
{
	check(MaxSize <= MAX_STATIC_MESH_LODS);

	if (MaxSize < (uint32)LODData.Num())
	{
		// FStaticMeshComponentLODInfo can't be deleted directly as it has rendering resources
		for (int32 Index = MaxSize; Index < LODData.Num(); Index++)
		{
			LODData[Index].ReleaseOverrideVertexColorsAndBlock();
		}

		// call destructors
		LODData.RemoveAt(MaxSize, LODData.Num() - MaxSize);
		return true;
	}
	
	if(MinSize > (uint32)LODData.Num())
	{
		// call constructors
		LODData.Reserve(MinSize);

		// TArray doesn't have a function for constructing n items
		uint32 ItemCountToAdd = MinSize - LODData.Num();
		for(uint32 i = 0; i < ItemCountToAdd; ++i)
		{
			// call constructor
			new (LODData)FStaticMeshComponentLODInfo(this);
		}
		return true;
	}

	return false;
}

SIZE_T FStaticMeshSceneProxy::GetTypeHash() const
{
	static size_t UniquePointer;
	return reinterpret_cast<size_t>(&UniquePointer);
}

bool FStaticMeshSceneProxy::GetShadowMeshElement(int32 LODIndex, int32 BatchIndex, uint8 InDepthPriorityGroup, FMeshBatch& OutMeshBatch, bool bDitheredLODTransition) const
{
	const FStaticMeshLODResources& LOD = RenderData->LODResources[LODIndex];
	const FStaticMeshVertexFactories& VFs = UE::StaticMesh::GetLODVertexFactories(*RenderData)[LODIndex];
	const FLODInfo& ProxyLODInfo = LODs[LODIndex];

	const bool bUseReversedIndices = GUseReversedIndexBuffer &&
		ShouldRenderBackFaces() &&
		LOD.bHasReversedDepthOnlyIndices;
	const bool bNoIndexBufferAvailable = !bUseReversedIndices && !LOD.bHasDepthOnlyIndices;

	if (bNoIndexBufferAvailable)
	{
		return false;
	}

	FMeshBatchElement& OutMeshBatchElement = OutMeshBatch.Elements[0];

	if (ProxyLODInfo.OverrideColorVertexBuffer)
	{
		OutMeshBatch.VertexFactory = &VFs.VertexFactoryOverrideColorVertexBuffer;
		OutMeshBatchElement.VertexFactoryUserData = ProxyLODInfo.OverrideColorVFUniformBuffer.GetReference();
	}
	else
	{
		OutMeshBatch.VertexFactory = &VFs.VertexFactory;
		OutMeshBatchElement.VertexFactoryUserData = VFs.VertexFactory.GetUniformBuffer();
	}

	OutMeshBatchElement.IndexBuffer = LOD.AdditionalIndexBuffers && bUseReversedIndices ? &LOD.AdditionalIndexBuffers->ReversedDepthOnlyIndexBuffer : &LOD.DepthOnlyIndexBuffer;
	OutMeshBatchElement.FirstIndex = 0;
	OutMeshBatchElement.NumPrimitives = LOD.DepthOnlyNumTriangles;
	OutMeshBatchElement.MinVertexIndex = 0;
	OutMeshBatchElement.MaxVertexIndex = LOD.VertexBuffers.PositionVertexBuffer.GetNumVertices() - 1;

	OutMeshBatch.LODIndex = LODIndex;
#if STATICMESH_ENABLE_DEBUG_RENDERING
	OutMeshBatch.VisualizeLODIndex = LODIndex;
	OutMeshBatch.VisualizeHLODIndex = HierarchicalLODIndex;
#endif
	OutMeshBatch.ReverseCulling = IsReversedCullingNeeded(bUseReversedIndices);
	OutMeshBatch.Type = PT_TriangleList;
	OutMeshBatch.DepthPriorityGroup = InDepthPriorityGroup;
	OutMeshBatch.LCI = &ProxyLODInfo;
	OutMeshBatch.MaterialRenderProxy = UMaterial::GetDefaultMaterial(MD_Surface)->GetRenderProxy();

	// By default this will be a shadow only mesh.
	OutMeshBatch.bUseForMaterial = false;
	OutMeshBatch.bUseForDepthPass = false;
	OutMeshBatch.bUseAsOccluder = false;

	SetMeshElementScreenSize(LODIndex, bDitheredLODTransition, OutMeshBatch);

	return true;
}

/** Sets up a FMeshBatch for a specific LOD and element. */
bool FStaticMeshSceneProxy::GetMeshElement(
	int32 LODIndex, 
	int32 BatchIndex, 
	int32 SectionIndex, 
	uint8 InDepthPriorityGroup, 
	bool bUseSelectionOutline,
	bool bAllowPreCulledIndices, 
	FMeshBatch& OutMeshBatch) const
{
	const ERHIFeatureLevel::Type FeatureLevel = GetScene().GetFeatureLevel();
	const FStaticMeshLODResources& LOD = RenderData->LODResources[LODIndex];
	const FStaticMeshVertexFactories& VFs = UE::StaticMesh::GetLODVertexFactories(*RenderData)[LODIndex];
	const FStaticMeshSection& Section = LOD.Sections[SectionIndex];

	if (Section.NumTriangles == 0)
	{
		return false;
	}

	const FLODInfo& ProxyLODInfo = LODs[LODIndex];

	IMaterial* MaterialInterface = ProxyLODInfo.Sections[SectionIndex].Material;
	const FMaterialRenderProxy* MaterialRenderProxy = MaterialInterface->GetRenderProxy();
	const FMaterial& Material = MaterialRenderProxy->GetIncompleteMaterialWithFallback(FeatureLevel);

	const FVertexFactory* VertexFactory = nullptr;

	FMeshBatchElement& OutMeshBatchElement = OutMeshBatch.Elements[0];

#if WITH_EDITORONLY_DATA
	// If material is hidden, then skip the draw.
	if ((MaterialIndexPreview >= 0) && (MaterialIndexPreview != Section.MaterialIndex))
	{
		return false;
	}
	// If section is hidden, then skip the draw.
	if ((SectionIndexPreview >= 0) && (SectionIndexPreview != SectionIndex))
	{
		return false;
	}

	OutMeshBatch.bUseSelectionOutline = bPerSectionSelection ? bUseSelectionOutline : true;
#endif

	// Has the mesh component overridden the vertex color stream for this mesh LOD?
	if (ProxyLODInfo.OverrideColorVertexBuffer)
	{
		// Make sure the indices are accessing data within the vertex buffer's
		check(Section.MaxVertexIndex < ProxyLODInfo.OverrideColorVertexBuffer->GetNumVertices())

		// Use the instanced colors vertex factory.
		VertexFactory = &VFs.VertexFactoryOverrideColorVertexBuffer;

		OutMeshBatchElement.VertexFactoryUserData = ProxyLODInfo.OverrideColorVFUniformBuffer.GetReference();
		OutMeshBatchElement.UserData = ProxyLODInfo.OverrideColorVertexBuffer;
		OutMeshBatchElement.bUserDataIsColorVertexBuffer = true;
	}
	else
	{
		VertexFactory = &VFs.VertexFactory;

		OutMeshBatchElement.VertexFactoryUserData = VFs.VertexFactory.GetUniformBuffer();
	}

	const bool bWireframe = false;

	// Determine based on the primitive option to reverse culling and current scale if we want to use reversed indices.
	// Two sided material use bIsFrontFace which is wrong with Reversed Indices.
	const bool bUseReversedIndices = GUseReversedIndexBuffer &&
		ShouldRenderBackFaces() &&
		(LOD.bHasReversedIndices != 0) &&
		!Material.IsTwoSided();

	// No support for stateless dithered LOD transitions for movable meshes
	const bool bDitheredLODTransition = !IsMovable() && Material.IsDitheredLODTransition();

	const uint32 NumPrimitives = SetMeshElementGeometrySource(Section, LOD.IndexBuffer, LOD.AdditionalIndexBuffers, VertexFactory, bWireframe, bUseReversedIndices, OutMeshBatch);

	if (NumPrimitives > 0)
	{
		OutMeshBatch.SegmentIndex = SectionIndex;
		OutMeshBatch.MeshIdInPrimitive = SectionIndex;

		OutMeshBatch.LODIndex = LODIndex;
#if STATICMESH_ENABLE_DEBUG_RENDERING
		OutMeshBatch.VisualizeLODIndex = LODIndex;
		OutMeshBatch.VisualizeHLODIndex = HierarchicalLODIndex;
#endif
		OutMeshBatch.ReverseCulling = IsReversedCullingNeeded(bUseReversedIndices);
		OutMeshBatch.CastShadow = bCastShadow && Section.bCastShadow;
#if RHI_RAYTRACING
		OutMeshBatch.CastRayTracedShadow = OutMeshBatch.CastShadow && bCastDynamicShadow;
#endif
		OutMeshBatch.DepthPriorityGroup = (ESceneDepthPriorityGroup)InDepthPriorityGroup;
		OutMeshBatch.LCI = &ProxyLODInfo;
		OutMeshBatch.MaterialRenderProxy = MaterialRenderProxy;

		OutMeshBatchElement.MinVertexIndex = Section.MinVertexIndex;
		OutMeshBatchElement.MaxVertexIndex = Section.MaxVertexIndex;
#if STATICMESH_ENABLE_DEBUG_RENDERING
		OutMeshBatchElement.VisualizeElementIndex = SectionIndex;
#endif

		SetMeshElementScreenSize(LODIndex, bDitheredLODTransition, OutMeshBatch);

		return true;
	}
	else
	{
		return false;
	}
}

bool FStaticMeshSceneProxy::GetRayTracingMeshElement(int32 LODIndex, int32 BatchIndex, int32 SectionIndex, uint8 InDepthPriorityGroup, FMeshBatch& OutMeshBatch) const
{
	const ERHIFeatureLevel::Type FeatureLevel = GetScene().GetFeatureLevel();
	const FStaticMeshRayTracingProxyLOD& LOD = RenderData->RayTracingProxy->LODs[LODIndex];
	const FStaticMeshVertexFactories& VFs = UE::StaticMesh::GetRayTracingLODVertexFactories(*RenderData)[LODIndex];
	const FStaticMeshSection& Section = (*LOD.Sections)[SectionIndex];

	if (Section.NumTriangles == 0)
	{
		return false;
	}

	const FRayTracingLODInfo& LODInfo = RayTracingLODInfos[LODIndex];

	IMaterial* MaterialInterface = LODInfo.Sections[SectionIndex].Material;
	const FMaterialRenderProxy* MaterialRenderProxy = MaterialInterface->GetRenderProxy();
	const FMaterial& Material = MaterialRenderProxy->GetIncompleteMaterialWithFallback(FeatureLevel);

	const FVertexFactory* VertexFactory = &VFs.VertexFactory;

	FMeshBatchElement& OutMeshBatchElement = OutMeshBatch.Elements[0];
	OutMeshBatchElement.VertexFactoryUserData = VFs.VertexFactory.GetUniformBuffer();

	const bool bWireframe = false;
	const bool bUseReversedIndices = false;

	// No support for stateless dithered LOD transitions for movable meshes
	const bool bDitheredLODTransition = !IsMovable() && Material.IsDitheredLODTransition();

	const uint32 NumPrimitives = SetMeshElementGeometrySource(Section, *LOD.IndexBuffer, nullptr, VertexFactory, bWireframe, bUseReversedIndices, OutMeshBatch);

	if (NumPrimitives > 0)
	{
		OutMeshBatch.SegmentIndex = SectionIndex;
		OutMeshBatch.MeshIdInPrimitive = SectionIndex;

		OutMeshBatch.LODIndex = LODIndex;
		OutMeshBatch.ReverseCulling = IsReversedCullingNeeded(bUseReversedIndices);
		OutMeshBatch.CastShadow = bCastShadow && Section.bCastShadow;
#if RHI_RAYTRACING
		OutMeshBatch.CastRayTracedShadow = OutMeshBatch.CastShadow && bCastDynamicShadow;
#endif
		OutMeshBatch.DepthPriorityGroup = (ESceneDepthPriorityGroup)InDepthPriorityGroup;
		OutMeshBatch.LCI = nullptr;
		OutMeshBatch.MaterialRenderProxy = MaterialRenderProxy;

		OutMeshBatchElement.MinVertexIndex = Section.MinVertexIndex;
		OutMeshBatchElement.MaxVertexIndex = Section.MaxVertexIndex;

		SetMeshElementScreenSize(LODIndex, bDitheredLODTransition, OutMeshBatch);

		return true;
	}
	else
	{
		return false;
	}
}

#if RHI_RAYTRACING

void FStaticMeshSceneProxy::ApplyRayTracingWPOConfig(FRHICommandListBase& RHICmdList, const FRayTracingWPOConfig& WPOConfig)
{
	bHasRayTracingRepresentation = WPOConfig.bHasRayTracingRepresentation;

	if (!bDynamicRayTracingGeometry && WPOConfig.bDynamicRayTracingGeometry)
	{
		bDynamicRayTracingGeometry = true;
		CreateDynamicRayTracingGeometries(RHICmdList);
	}
	else if (bDynamicRayTracingGeometry && !WPOConfig.bDynamicRayTracingGeometry)
	{
		ReleaseDynamicRayTracingGeometries();
		bDynamicRayTracingGeometry = false;
	}

	GetScene().UpdateCachedRayTracingState(this);
}

bool FStaticMeshSceneProxy::ShouldEvaluateWPOInRayTracing(FVector ViewCenter) const
{
	return ShouldStaticMeshEvaluateWPOInRayTracing(ViewCenter, GetBounds());
}

void FStaticMeshSceneProxy::CreateDynamicRayTracingGeometries(FRHICommandListBase& RHICmdList)
{
	if (!bCreateDynamicRayTracingGeometries)
	{
		return;
	}

	check(bDynamicRayTracingGeometry);
	check(DynamicRayTracingGeometries.IsEmpty());

	FStaticMeshRayTracingProxyLODArray& RayTracingLODs = RenderData->RayTracingProxy->LODs;

	DynamicRayTracingGeometries.AddDefaulted(RayTracingLODs.Num());

	for (int32 LODIndex = 0; LODIndex < RayTracingLODs.Num(); LODIndex++)
	{
		FRayTracingGeometryInitializer Initializer = RayTracingLODs[LODIndex].RayTracingGeometry->GetInitializer();
		for (FRayTracingGeometrySegment& Segment : Initializer.Segments)
		{
			Segment.VertexBuffer = nullptr;
		}
		Initializer.bAllowUpdate = true;
		Initializer.bFastBuild = true;

		DynamicRayTracingGeometries[LODIndex].SetInitializer(MoveTemp(Initializer));
		DynamicRayTracingGeometries[LODIndex].InitResource(RHICmdList);
	}
}

void FStaticMeshSceneProxy::ReleaseDynamicRayTracingGeometries()
{
	if (!bCreateDynamicRayTracingGeometries)
	{
		return;
	}

	checkf(DynamicRayTracingGeometries.IsEmpty() || bDynamicRayTracingGeometry, TEXT("Proxy shouldn't have DynamicRayTracingGeometries since bDynamicRayTracingGeometry is false."));

	for (auto& Geometry : DynamicRayTracingGeometries)
	{
		Geometry.ReleaseResource();
	}

	DynamicRayTracingGeometries.Empty();
}

#endif // RHI_RAYTRACING

void FStaticMeshSceneProxy::CreateRenderThreadResources(FRHICommandListBase& RHICmdList)
{
#if RHI_RAYTRACING
	if(IsRayTracingEnabled() && bDynamicRayTracingGeometry)
	{
		CreateDynamicRayTracingGeometries(RHICmdList);
	}
	else
	{
		checkf(DynamicRayTracingGeometries.IsEmpty(), TEXT("Proxy shouldn't have entries in DynamicRayTracingGeometries."));
	}
#endif

	MeshPaintTextureDescriptor = MeshPaintVirtualTexture::GetTextureDescriptor(MeshPaintTextureResource, MeshPaintTextureCoordinateIndex);
}

void FStaticMeshSceneProxy::DestroyRenderThreadResources()
{
	FPrimitiveSceneProxy::DestroyRenderThreadResources();

#if RHI_RAYTRACING
	ReleaseDynamicRayTracingGeometries();
#endif

	// Call here because it uses RenderData from the StaticMesh which is not guaranteed to still be valid after this DestroyRenderThreadResources call
	RemoveSpeedTreeWind();
	StaticMesh = nullptr;
}

/** Sets up a wireframe FMeshBatch for a specific LOD. */
bool FStaticMeshSceneProxy::GetWireframeMeshElement(int32 LODIndex, int32 BatchIndex, const FMaterialRenderProxy* WireframeRenderProxy, uint8 InDepthPriorityGroup, bool bAllowPreCulledIndices, FMeshBatch& OutMeshBatch) const
{
	const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];
	const FStaticMeshVertexFactories& VFs = UE::StaticMesh::GetLODVertexFactories(*RenderData)[LODIndex];
	const FLODInfo& ProxyLODInfo = LODs[LODIndex];
	const FVertexFactory* VertexFactory = nullptr;

	FMeshBatchElement& OutBatchElement = OutMeshBatch.Elements[0];

	if (ProxyLODInfo.OverrideColorVertexBuffer)
	{
		VertexFactory = &VFs.VertexFactoryOverrideColorVertexBuffer;

		OutBatchElement.VertexFactoryUserData = ProxyLODInfo.OverrideColorVFUniformBuffer.GetReference();
	}
	else
	{
		VertexFactory = &VFs.VertexFactory;

		OutBatchElement.VertexFactoryUserData = VFs.VertexFactory.GetUniformBuffer();
	}

	const bool bWireframe = true;
	const bool bUseReversedIndices = false;
	const bool bDitheredLODTransition = false;

	OutMeshBatch.ReverseCulling = IsReversedCullingNeeded(bUseReversedIndices);
	OutMeshBatch.CastShadow = bCastShadow;
	OutMeshBatch.DepthPriorityGroup = (ESceneDepthPriorityGroup)InDepthPriorityGroup;
	OutMeshBatch.MaterialRenderProxy = WireframeRenderProxy;

	OutBatchElement.MinVertexIndex = 0;
	OutBatchElement.MaxVertexIndex = LODModel.GetNumVertices() - 1;

	const uint32_t NumPrimitives = SetMeshElementGeometrySource(LODModel.Sections[0], LODModel.IndexBuffer, LODModel.AdditionalIndexBuffers, VertexFactory, bWireframe, bUseReversedIndices, OutMeshBatch);
	SetMeshElementScreenSize(LODIndex, bDitheredLODTransition, OutMeshBatch);

	return NumPrimitives > 0;
}

bool FStaticMeshSceneProxy::GetCollisionMeshElement(
	int32 LODIndex,
	int32 BatchIndex,
	int32 SectionIndex,
	uint8 InDepthPriorityGroup,
	const FMaterialRenderProxy* RenderProxy,
	FMeshBatch& OutMeshBatch) const
{
#if STATICMESH_ENABLE_DEBUG_RENDERING
	const FLODInfo& ProxyLODInfo = LODs[LODIndex];

	UE::MeshComponentDebugRender::FCollisionMeshElementBuildContext Ctx;
	Ctx.LOD                          = &RenderData->LODResources[LODIndex];
	Ctx.VFs                          = &UE::StaticMesh::GetLODVertexFactories(*RenderData)[LODIndex];
	Ctx.OverrideColorVertexBuffer    = ProxyLODInfo.OverrideColorVertexBuffer;
	Ctx.OverrideColorVFUniformBuffer = ProxyLODInfo.OverrideColorVFUniformBuffer.GetReference();
	Ctx.LCI                          = &ProxyLODInfo;
	Ctx.LODIndex                     = LODIndex;
	Ctx.SectionIndex                 = SectionIndex;
	Ctx.DepthPriorityGroup           = InDepthPriorityGroup;
	Ctx.HierarchicalLODIndex         = HierarchicalLODIndex;
	Ctx.bReverseCulling              = IsReversedCullingNeeded(/*bUseReversedIndices=*/false);
	Ctx.MaterialRenderProxy          = RenderProxy;

	if (!UE::MeshComponentDebugRender::BuildCollisionMeshElement(Ctx, OutMeshBatch))
	{
		return false;
	}

	SetMeshElementScreenSize(LODIndex, /*bDitheredLODTransition=*/false, OutMeshBatch);
	return true;
#else
	return false;
#endif
}

#if WITH_EDITORONLY_DATA

bool FStaticMeshSceneProxy::GetPrimitiveDistance(int32 LODIndex, int32 SectionIndex, const FVector& ViewOrigin, float& PrimitiveDistance) const
{
	const bool bUseNewMetrics = CVarStreamingUseNewMetrics.GetValueOnRenderThread() != 0;
	const float OneOverDistanceMultiplier = 1.f / FMath::Max<float>(UE_SMALL_NUMBER, StreamingDistanceMultiplier);

	if (bUseNewMetrics && LODs.IsValidIndex(LODIndex) && LODs[LODIndex].Sections.IsValidIndex(SectionIndex))
	{
		// The LOD-section data is stored per material index as it is only used for texture streaming currently.
		const int32 MaterialIndex = LODs[LODIndex].Sections[SectionIndex].MaterialIndex;

		if (MaterialStreamingRelativeBoxes.IsValidIndex(MaterialIndex))
		{
			FBoxSphereBounds MaterialBounds;
			UnpackRelativeBox(GetBounds(), MaterialStreamingRelativeBoxes[MaterialIndex], MaterialBounds);

			FVector ViewToObject = (MaterialBounds.Origin - ViewOrigin).GetAbs();
			FVector BoxViewToObject = ViewToObject.ComponentMin(MaterialBounds.BoxExtent);
			float DistSq = FVector::DistSquared(BoxViewToObject, ViewToObject);

			PrimitiveDistance = FMath::Sqrt(FMath::Max<float>(1.f, DistSq)) * OneOverDistanceMultiplier;
			return true;
		}
	}

	if (FPrimitiveSceneProxy::GetPrimitiveDistance(LODIndex, SectionIndex, ViewOrigin, PrimitiveDistance))
	{
		PrimitiveDistance *= OneOverDistanceMultiplier;
		return true;
	}
	return false;
}

bool FStaticMeshSceneProxy::GetMeshUVDensities(int32 LODIndex, int32 SectionIndex, FVector4& WorldUVDensities) const
{
	if (LODs.IsValidIndex(LODIndex) && LODs[LODIndex].Sections.IsValidIndex(SectionIndex))
	{
		// The LOD-section data is stored per material index as it is only used for texture streaming currently.
		const int32 MaterialIndex = LODs[LODIndex].Sections[SectionIndex].MaterialIndex;

		 if (RenderData->UVChannelDataPerMaterial.IsValidIndex(MaterialIndex))
		 {
			const FMeshUVChannelInfo& UVChannelData = RenderData->UVChannelDataPerMaterial[MaterialIndex];

			WorldUVDensities.Set(
				UVChannelData.LocalUVDensities[0] * StreamingTransformScale,
				UVChannelData.LocalUVDensities[1] * StreamingTransformScale,
				UVChannelData.LocalUVDensities[2] * StreamingTransformScale,
				UVChannelData.LocalUVDensities[3] * StreamingTransformScale);

			return true;
		 }
	}
	return FPrimitiveSceneProxy::GetMeshUVDensities(LODIndex, SectionIndex, WorldUVDensities);
}

bool FStaticMeshSceneProxy::GetMaterialTextureScales(int32 LODIndex, int32 SectionIndex, const FMaterialRenderProxy* MaterialRenderProxy, FVector4f* OneOverScales, FIntVector4* UVChannelIndices) const
{
	if (LODs.IsValidIndex(LODIndex) && LODs[LODIndex].Sections.IsValidIndex(SectionIndex))
	{
		const IMaterial* SectionMaterial = LODs[LODIndex].Sections[SectionIndex].Material;
		const UMaterialInterface* Material = SectionMaterial ? SectionMaterial->GetSourceAsset() : nullptr;
		if (Material)
		{
			// This is thread safe because material texture data is only updated while the renderthread is idle.
			for (const FMaterialTextureInfo& TextureData : Material->GetTextureStreamingData())
			{
				const int32 TextureIndex = TextureData.TextureIndex;
				if (TextureData.IsValid(true))
				{
					OneOverScales[TextureIndex / 4][TextureIndex % 4] = 1.f / TextureData.SamplingScale;
					UVChannelIndices[TextureIndex / 4][TextureIndex % 4] = TextureData.UVChannelIndex;
				}
			}
			for (const FMaterialTextureInfo& TextureData : Material->GetPartial<FMaterialInterfaceBuildData>().TextureStreamingDataMissingEntries)
			{
				const int32 TextureIndex = TextureData.TextureIndex;
				if (TextureIndex >= 0 && TextureIndex < TEXSTREAM_MAX_NUM_TEXTURES_PER_MATERIAL)
				{
					OneOverScales[TextureIndex / 4][TextureIndex % 4] = 1.f;
					UVChannelIndices[TextureIndex / 4][TextureIndex % 4] = 0;
				}
			}
			return true;
		}
	}
	return false;
}
#endif

uint32 FStaticMeshSceneProxy::SetMeshElementGeometrySource(
	const FStaticMeshSection& Section,
	const FRawStaticIndexBuffer& IndexBuffer,
	const FAdditionalStaticMeshIndexBuffers* AdditionalIndexBuffers,
	const FVertexFactory* VertexFactory,
	bool bWireframe,
	bool bUseReversedIndices,
	FMeshBatch& OutMeshBatch) const
{
	if (Section.NumTriangles == 0)
	{
		return 0;
	}

	FMeshBatchElement& OutMeshBatchElement = OutMeshBatch.Elements[0];
	uint32 NumPrimitives = 0;

	if (bWireframe)
	{
		if (AdditionalIndexBuffers && AdditionalIndexBuffers->WireframeIndexBuffer.IsInitialized())
		{
			OutMeshBatch.Type = PT_LineList;
			OutMeshBatchElement.FirstIndex = 0;
			OutMeshBatchElement.IndexBuffer = &AdditionalIndexBuffers->WireframeIndexBuffer;
			NumPrimitives = AdditionalIndexBuffers->WireframeIndexBuffer.GetNumIndices() / 2;
		}
		else
		{
			OutMeshBatch.Type = PT_TriangleList;

			OutMeshBatchElement.FirstIndex = 0;
			OutMeshBatchElement.IndexBuffer = &IndexBuffer;
			NumPrimitives = IndexBuffer.GetNumIndices() / 3;

			OutMeshBatch.bWireframe = true;
			OutMeshBatch.bDisableBackfaceCulling = true;
		}
	}
	else
	{
		OutMeshBatch.Type = PT_TriangleList;

		OutMeshBatchElement.IndexBuffer = bUseReversedIndices ? &AdditionalIndexBuffers->ReversedIndexBuffer : &IndexBuffer;
		OutMeshBatchElement.FirstIndex = Section.FirstIndex;
		NumPrimitives = Section.NumTriangles;
	}

	OutMeshBatchElement.NumPrimitives = NumPrimitives;
	OutMeshBatch.VertexFactory = VertexFactory;

	return NumPrimitives;
}

uint32 FStaticMeshSceneProxy::SetMeshElementGeometrySource(
	int32 LODIndex,
	int32 SectionIndex,
	bool bWireframe,
	bool bUseReversedIndices,
	bool bAllowPreCulledIndices, // unused
	const FVertexFactory* VertexFactory,
	FMeshBatch& OutMeshBatch) const
{
	const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];

	const FStaticMeshSection& Section = LODModel.Sections[SectionIndex];

	return SetMeshElementGeometrySource(Section, LODModel.IndexBuffer, LODModel.AdditionalIndexBuffers, VertexFactory, bWireframe, bUseReversedIndices, OutMeshBatch);
}

void FStaticMeshSceneProxy::SetMeshElementScreenSize(int32 LODIndex, bool bDitheredLODTransition, FMeshBatch& OutMeshBatch) const
{
	FMeshBatchElement& OutBatchElement = OutMeshBatch.Elements[0];

	if (ForcedLodModel > 0)
	{
		OutMeshBatch.bDitheredLODTransition = false;

		OutBatchElement.MaxScreenSize = 0.0f;
		OutBatchElement.MinScreenSize = -1.0f;
	}
	else
	{
		OutMeshBatch.bDitheredLODTransition = bDitheredLODTransition;

		OutBatchElement.MaxScreenSize = GetScreenSize(LODIndex);
		OutBatchElement.MinScreenSize = 0.0f;
		if (LODIndex < MAX_STATIC_MESH_LODS - 1)
		{
			OutBatchElement.MinScreenSize = GetScreenSize(LODIndex + 1);
		}
	}
}

bool FStaticMeshSceneProxy::ShouldRenderBackFaces() const
{
	// Use != to ensure consistent face direction between negatively and positively scaled primitives
	return bReverseCulling != IsLocalToWorldDeterminantNegative();
}

bool FStaticMeshSceneProxy::IsReversedCullingNeeded(bool bUseReversedIndices) const
{
	return ShouldRenderBackFaces() && !bUseReversedIndices;
}

// FPrimitiveSceneProxy interface.
#if WITH_EDITOR

HHitProxy* UStaticMeshComponent::CreateMeshHitProxy( int32 SectionIndex, int32 MaterialIndex) const
{
	HActor* ActorHitProxy = nullptr; 

	if (GetOwner())
	{	
		ActorHitProxy = new HActor(GetOwner(), this, HitProxyPriority, SectionIndex, MaterialIndex);		
	}

	return ActorHitProxy;
}

HHitProxy* FStaticMeshSceneProxy::CreateHitProxies(UPrimitiveComponent* Component, TArray<TRefCountPtr<HHitProxy> >& OutHitProxies)
{
	// Dispatch to IPrimitiveComponent version
	return FStaticMeshSceneProxy::CreateHitProxies(Component->GetPrimitiveComponentInterface(), OutHitProxies);
}

HHitProxy* FStaticMeshSceneProxy::CreateHitProxies(IPrimitiveComponent* ComponentInterface, TArray<TRefCountPtr<HHitProxy> >& OutHitProxies)
{
	// In order to be able to click on static meshes when they're batched up, we need to have catch all default
	// hit proxy to return.
	HHitProxy* DefaultHitProxy = FPrimitiveSceneProxy::CreateHitProxies(ComponentInterface, OutHitProxies);

	// Sanity check for a case we'll not be handling anymore
	check (! (ComponentInterface->GetUObject<UBrushComponent>()));

	// Generate separate hit proxies for each sub mesh, so that we can perform hit tests against each section for applying materials
	// to each one.
	for ( int32 LODIndex = 0; LODIndex < RenderData->LODResources.Num(); LODIndex++ )
	{
		const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];

		check(LODs[LODIndex].Sections.Num() == LODModel.Sections.Num());

		for ( int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); SectionIndex++ )
		{
			HHitProxy* HitProxy;

			int32 MaterialIndex = LODModel.Sections[SectionIndex].MaterialIndex;
				
			HitProxy  = ComponentInterface->CreateMeshHitProxy(SectionIndex, MaterialIndex);

			if (HitProxy)
			{
				FLODInfo::FSectionInfo& Section = LODs[LODIndex].Sections[SectionIndex];

				// Set the hitproxy.
				check(Section.HitProxyId == FHitProxyId());
				Section.HitProxyId = HitProxy->Id;

				OutHitProxies.Add(HitProxy);
			}
		}
	}

	return DefaultHitProxy;
}
#endif // WITH_EDITOR

inline void SetupMeshBatchForRuntimeVirtualTexture(FMeshBatch& MeshBatch)
{
	MeshBatch.CastShadow = 0;
	MeshBatch.bUseAsOccluder = 0;
	MeshBatch.bUseForDepthPass = 0;
	MeshBatch.bUseForMaterial = 0;
	MeshBatch.bDitheredLODTransition = 0;
	MeshBatch.bRenderToVirtualTexture = 1;
}

void FStaticMeshSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI)
{
	checkSlow(IsInParallelRenderingThread());
	if (!HasViewDependentDPG())
	{
		// Determine the DPG the primitive should be drawn in.
		ESceneDepthPriorityGroup PrimitiveDPG = GetStaticDepthPriorityGroup();
		int32 NumLODs = RenderData->LODResources.Num();
		//Never use the dynamic path in this path, because only unselected elements will use DrawStaticElements
		bool bIsMeshElementSelected = false;
		const auto FeatureLevel = GetScene().GetFeatureLevel();
		const bool IsMobile = IsMobilePlatform(GetScene().GetShaderPlatform());
		const int32 NumRuntimeVirtualTextureTypes = RuntimeVirtualTextureMaterialTypes.Num();

		//check if a LOD is being forced
		if (ForcedLodModel > 0) 
		{
			int32 LODIndex = FMath::Clamp(ForcedLodModel, ClampedMinLOD + 1, NumLODs) - 1;

			const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];
			
			// Draw the static mesh elements.
			for(int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); SectionIndex++)
			{
				const FLODInfo::FSectionInfo& Section = LODs[LODIndex].Sections[SectionIndex];
			#if WITH_EDITOR
				if (GIsEditor)
				{
					bIsMeshElementSelected = Section.bSelected;
					PDI->SetHitProxy(Section.HitProxyId);
				}
			#endif

				IMaterial* SpecifiedOverlayMaterial = OverlayMaterial;
				if (IMaterial* SectionOverlayMaterial = Section.OverlayMaterial)
				{
					SpecifiedOverlayMaterial = SectionOverlayMaterial;
				}

				const int32 NumBatches = GetNumMeshBatches();
				PDI->ReserveMemoryForMeshes(NumBatches * (1 + NumRuntimeVirtualTextureTypes));

				for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
				{
					FMeshBatch BaseMeshBatch;

					if (GetMeshElement(LODIndex, BatchIndex, SectionIndex, PrimitiveDPG, bIsMeshElementSelected, true, BaseMeshBatch))
					{
						if (NumRuntimeVirtualTextureTypes > 0)
						{
							// Runtime virtual texture mesh elements.
							FMeshBatch MeshBatch(BaseMeshBatch);
							SetupMeshBatchForRuntimeVirtualTexture(MeshBatch);
							for (ERuntimeVirtualTextureMaterialType MaterialType : RuntimeVirtualTextureMaterialTypes)
							{
								MeshBatch.RuntimeVirtualTextureMaterialType = (uint32)MaterialType;
								PDI->DrawMesh(MeshBatch, FLT_MAX);
							}
						}

						{
							PDI->DrawMesh(BaseMeshBatch, FLT_MAX);
						}

						if (SpecifiedOverlayMaterial != nullptr)
						{
							FMeshBatch OverlayMeshBatch(BaseMeshBatch);
							OverlayMeshBatch.bOverlayMaterial = true;
							OverlayMeshBatch.CastShadow = false;
							OverlayMeshBatch.bSelectable = false;
							OverlayMeshBatch.MaterialRenderProxy = SpecifiedOverlayMaterial->GetRenderProxy();
							// make sure overlay is always rendered on top of base mesh
							OverlayMeshBatch.MeshIdInPrimitive += LODModel.Sections.Num();
							PDI->DrawMesh(OverlayMeshBatch, FLT_MAX);
						}
					}
				}
			}
		} 
		else //no LOD is being forced, submit them all with appropriate cull distances
		{
			const auto HasLODMaterial = [](const FLODInfo& LODInfo)
			{
				return LODInfo.Sections.ContainsByPredicate([](const FLODInfo::FSectionInfo& SectionInfo) { return SectionInfo.LODMaterial != nullptr; });
			};

			// Scaled like the LOD screen sizes it is compared with and emitted next to, because instanced static meshes
			// override that factor.
			float MaterialLODScreenSize = 0.0f;
			MaterialLODRadius = 0.0f;
			MaterialLODSplitLODIndex = INDEX_NONE;
			if (IsMaterialLODBelowScreenSize() && LODs.ContainsByPredicate(HasLODMaterial))
			{
				MaterialLODRadius = CalculateMaterialLODRadius();
				MaterialLODScreenSize = FMath::Max(UE::MaterialLOD::GetScreenSizeForRadius(MaterialLODRadius) * GetLodScreenSizeScale(), MinMaterialLODScreenSize);
			}

			for (int32 LODIndex = ClampedMinLOD; LODIndex < NumLODs; ++LODIndex)
			{
				const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];
				float ScreenSize = GetScreenSize(LODIndex);

				// A LOD entirely below the material LOD screen size renders with the LOD material. A LOD that straddles
				// it is submitted twice: the regular batches above the threshold, and LOD material batches as a virtual
				// LOD (index NumLODs + LODIndex) below it, so LOD selection swaps the material at the threshold. The
				// first renderable LOD also covers all screen sizes above its own (e.g. cooked MinLOD stripping).
				bool bLODMaterialOnly = false;
				float MaterialLODSplitScreenSize = 0.0f;
				if (MaterialLODScreenSize > 0.0f && HasLODMaterial(LODs[LODIndex]))
				{
					const float NextLODScreenSize = (LODIndex + 1 < NumLODs) ? GetScreenSize(LODIndex + 1) : 0.0f;
					if (MaterialLODScreenSize > NextLODScreenSize)
					{
						if (LODIndex != ClampedMinLOD && MaterialLODScreenSize >= ScreenSize)
						{
							bLODMaterialOnly = true;
						}
						else
						{
							MaterialLODSplitScreenSize = MaterialLODScreenSize;
							if (MaterialLODSplitLODIndex == INDEX_NONE)
							{
								MaterialLODSplitLODIndex = IntCastChecked<int8>(LODIndex);
							}
						}
					}
				}

				bool bUseUnifiedMeshForShadow = false;
				bool bUseUnifiedMeshForDepth = false;

				if (GUseShadowIndexBuffer && LODModel.bHasDepthOnlyIndices)
				{
					const FLODInfo& ProxyLODInfo = LODs[LODIndex];

					// The shadow-only mesh can be used only if all elements cast shadows and use opaque materials with no vertex modification.
					bool bSafeToUseUnifiedMesh = true;

					bool bAnySectionUsesDitheredLODTransition = false;
					bool bAllSectionsUseDitheredLODTransition = true;
					bool bIsMovable = IsMovable();
					bool bAllSectionsCastShadow = bCastShadow;

					for (int32 SectionIndex = 0; bSafeToUseUnifiedMesh && SectionIndex < LODModel.Sections.Num(); SectionIndex++)
					{
						const FLODInfo::FSectionInfo& SectionInfo = ProxyLODInfo.Sections[SectionIndex];
						IMaterial* SectionMaterial = (bLODMaterialOnly && SectionInfo.LODMaterial) ? SectionInfo.LODMaterial : SectionInfo.Material;
						const FMaterial& Material = SectionMaterial->GetRenderProxy()->GetIncompleteMaterialWithFallback(FeatureLevel);
						// no support for stateless dithered LOD transitions for movable meshes
						bAnySectionUsesDitheredLODTransition = bAnySectionUsesDitheredLODTransition || (!bIsMovable && Material.IsDitheredLODTransition());
						bAllSectionsUseDitheredLODTransition = bAllSectionsUseDitheredLODTransition && (!bIsMovable && Material.IsDitheredLODTransition());
						const FStaticMeshSection& Section = LODModel.Sections[SectionIndex];

						bSafeToUseUnifiedMesh =
							!(bAnySectionUsesDitheredLODTransition && !bAllSectionsUseDitheredLODTransition) // can't use a single section if they are not homogeneous
							&& Material.WritesEveryPixel()
							&& !Material.IsTwoSided()
							&& !Material.IsThinSurface()
							&& !IsTranslucentBlendMode(Material)
							&& !Material.MaterialModifiesMeshPosition_RenderThread()
							&& Material.GetMaterialDomain() == MD_Surface
							&& !Material.IsSky()
							&& !Material.GetShadingModels().HasShadingModel(MSM_SingleLayerWater);

						bAllSectionsCastShadow &= Section.bCastShadow;
					}

					if (bSafeToUseUnifiedMesh)
					{
						bUseUnifiedMeshForShadow = bAllSectionsCastShadow;

						// Depth pass is only used for deferred renderer. The other conditions are meant to match the logic in FDepthPassMeshProcessor::AddMeshBatch.
						bUseUnifiedMeshForDepth = ShouldUseAsOccluder() && GetScene().GetShadingPath() == EShadingPath::Deferred && !IsMovable();

						if (bUseUnifiedMeshForShadow || bUseUnifiedMeshForDepth)
						{
							const int32 NumBatches = GetNumMeshBatches();

							PDI->ReserveMemoryForMeshes(NumBatches);

							for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
							{
								FMeshBatch MeshBatch;

								if (GetShadowMeshElement(LODIndex, BatchIndex, PrimitiveDPG, MeshBatch, bAllSectionsUseDitheredLODTransition))
								{
									bUseUnifiedMeshForShadow = bAllSectionsCastShadow;

									MeshBatch.CastShadow = bUseUnifiedMeshForShadow;
									MeshBatch.bUseForDepthPass = bUseUnifiedMeshForDepth;
									MeshBatch.bUseAsOccluder = bUseUnifiedMeshForDepth;
									MeshBatch.bUseForMaterial = false;

									PDI->DrawMesh(MeshBatch, ScreenSize);
								}
							}
						}
					}
				}

				// Draw the static mesh elements.
				for(int32 SectionIndex = 0;SectionIndex < LODModel.Sections.Num();SectionIndex++)
				{
					const FLODInfo::FSectionInfo& Section = LODs[LODIndex].Sections[SectionIndex];
#if WITH_EDITOR
					if( GIsEditor )
					{
						bIsMeshElementSelected = Section.bSelected;
						PDI->SetHitProxy(Section.HitProxyId);
					}
#endif // WITH_EDITOR

					IMaterial* SpecifiedOverlayMaterial = OverlayMaterial;
					if (IMaterial* SectionOverlayMaterial = Section.OverlayMaterial)
					{
						SpecifiedOverlayMaterial = SectionOverlayMaterial;
					}

					const int32 NumBatches = GetNumMeshBatches();
					PDI->ReserveMemoryForMeshes(NumBatches * (1 + NumRuntimeVirtualTextureTypes));

					for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
					{
						FMeshBatch BaseMeshBatch;
						if (GetMeshElement(LODIndex, BatchIndex, SectionIndex, PrimitiveDPG, bIsMeshElementSelected, true, BaseMeshBatch))
						{
							if (NumRuntimeVirtualTextureTypes > 0)
							{
								// Runtime virtual texture mesh elements.
								FMeshBatch MeshBatch(BaseMeshBatch);
								SetupMeshBatchForRuntimeVirtualTexture(MeshBatch);

								for (ERuntimeVirtualTextureMaterialType MaterialType : RuntimeVirtualTextureMaterialTypes)
								{
									MeshBatch.RuntimeVirtualTextureMaterialType = (uint32)MaterialType;
									PDI->DrawMesh(MeshBatch, ScreenSize);
								}
							}

							{
								// Standard mesh elements.
								// If we have submitted an optimized shadow-only mesh, remaining mesh elements must not cast shadows.
								FMeshBatch MeshBatch(BaseMeshBatch);
								MeshBatch.CastShadow &= !bUseUnifiedMeshForShadow;
								MeshBatch.bUseAsOccluder &= !bUseUnifiedMeshForDepth;
								MeshBatch.bUseForDepthPass &= !bUseUnifiedMeshForDepth;
								if (bLODMaterialOnly && Section.LODMaterial)
								{
									MeshBatch.MaterialRenderProxy = Section.LODMaterial->GetRenderProxy();
								}
								else if (MaterialLODSplitScreenSize > 0.0f)
								{
									// The material LOD batch below takes over under the threshold (GPU per-instance LOD selection).
									MeshBatch.Elements[0].MinScreenSize = MaterialLODSplitScreenSize;
								}
								PDI->DrawMesh(MeshBatch, ScreenSize);
							}

							if (MaterialLODSplitScreenSize > 0.0f)
							{
								// Same geometry, cheaper material, submitted as a virtual LOD.
								FMeshBatch MaterialLODMeshBatch(BaseMeshBatch);
								if (Section.LODMaterial)
								{
									MaterialLODMeshBatch.MaterialRenderProxy = Section.LODMaterial->GetRenderProxy();
								}
								MaterialLODMeshBatch.LODIndex = (int8)(NumLODs + LODIndex);
								MaterialLODMeshBatch.Elements[0].MaxScreenSize = MaterialLODSplitScreenSize;
								MaterialLODMeshBatch.CastShadow &= !bUseUnifiedMeshForShadow;
								MaterialLODMeshBatch.bUseAsOccluder &= !bUseUnifiedMeshForDepth;
								MaterialLODMeshBatch.bUseForDepthPass &= !bUseUnifiedMeshForDepth;
								MaterialLODMeshBatch.MeshIdInPrimitive += LODModel.Sections.Num() * 2;

								PDI->DrawMesh(MaterialLODMeshBatch, MaterialLODSplitScreenSize);
							}

							// negative cull distance disables overlay rendering
							if (SpecifiedOverlayMaterial != nullptr && OverlayMaterialMaxDrawDistance >= 0.f)
							{
								FMeshBatch OverlayMeshBatch(BaseMeshBatch);
								OverlayMeshBatch.bOverlayMaterial = true;
								OverlayMeshBatch.CastShadow = false;
								OverlayMeshBatch.bSelectable = false;
								OverlayMeshBatch.MaterialRenderProxy = SpecifiedOverlayMaterial->GetRenderProxy();
								// make sure overlay is always rendered on top of base mesh
								OverlayMeshBatch.MeshIdInPrimitive += LODModel.Sections.Num();
								// Reuse mesh ScreenSize as cull distance for an overlay. Overlay does not need to compute LOD so we can avoid adding new members into MeshBatch or MeshRelevance
								float OverlayMeshScreenSize = OverlayMaterialMaxDrawDistance;
								PDI->DrawMesh(OverlayMeshBatch, OverlayMeshScreenSize);
							}
						}
					}
				}
			}
		}
	}
}

bool FStaticMeshSceneProxy::IsCollisionView(const FEngineShowFlags& EngineShowFlags, bool& bDrawSimpleCollision, bool& bDrawComplexCollision) const
{
#if STATICMESH_ENABLE_DEBUG_RENDERING
	return UE::MeshComponentDebugRender::IsCollisionView(*this, EngineShowFlags, CollisionTraceFlag, CollisionResponse, bDrawSimpleCollision, bDrawComplexCollision);
#else
	bDrawSimpleCollision = bDrawComplexCollision = false;
	return EngineShowFlags.As<FViewModeShowFlags>().CollisionVisibility || EngineShowFlags.As<FViewModeShowFlags>().CollisionPawn;
#endif
}

uint8 FStaticMeshSceneProxy::GetCurrentFirstLODIdx_Internal() const
{
	return RenderData->CurrentFirstLODIdx;
}

#if !UE_BUILD_SHIPPING
uint8 FStaticMeshSceneProxy::GetStreamingLODWantedDeficit() const
{
	if (StaticMesh)
	{
		const FStreamableRenderResourceState State = StaticMesh->GetStreamableResourceState();
		const uint8 WantedLODs = StaticMesh->GetCachedNumWantedLODs();
		if (WantedLODs > 0 && State.NumResidentLODs > 0)
		{
			return static_cast<uint8>(FMath::Max(0, (int32)WantedLODs - (int32)State.NumResidentLODs));
		}
	}
	return 0;
}
#endif

void FStaticMeshSceneProxy::OnEvaluateWorldPositionOffsetChanged_RenderThread()
{
	if (ShouldOptimizedWPOAffectNonNaniteShaderSelection())
	{
		// Re-cache draw commands
		GetRendererModule().RequestStaticMeshUpdate(GetPrimitiveSceneInfo());
	}
}

void FStaticMeshSceneProxy::OnTransformChanged(FRHICommandListBase& RHICmdList)
{
	FPrimitiveSceneProxy::OnTransformChanged(RHICmdList);

	// A distance threshold scales with the radius, and transform updates do not rebuild static batches. A 1% tolerance
	// moves the swap by at most 1% and keeps a slowly scaling mesh from rebuilding every frame.
	if (MaterialLODRadius > 0.0f
		&& UE::MaterialLOD::GetDistance() > 0.0f
		&& !FMath::IsNearlyEqual(CalculateMaterialLODRadius(), MaterialLODRadius, MaterialLODRadius * 0.01f))
	{
		GetRendererModule().RequestStaticMeshUpdate(GetPrimitiveSceneInfo());
	}
}

float FStaticMeshSceneProxy::CalculateMaterialLODRadius() const
{
	const float GpuLodInstanceRadius = GetGpuLodInstanceRadius();
	return GpuLodInstanceRadius > 0.0f ? GpuLodInstanceRadius : static_cast<float>(GetBounds().SphereRadius);
}

void FStaticMeshSceneProxy::GetMeshDescription(int32 LODIndex, TArray<FMeshBatch>& OutMeshElements) const
{
	const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];
	const FLODInfo& ProxyLODInfo = LODs[LODIndex];

	for (int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); SectionIndex++)
	{
		const int32 NumBatches = GetNumMeshBatches();

		for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
		{
			FMeshBatch MeshElement; 

			if (GetMeshElement(LODIndex, BatchIndex, SectionIndex, SDPG_World, false, false, MeshElement))
			{
				OutMeshElements.Add(MeshElement);
			}
		}
	}
}

void FStaticMeshSceneProxy::GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_StaticMeshSceneProxy_GetMeshElements);

	const bool bIsLightmapSettingError = HasStaticLighting() && !HasValidSettingsForStaticLighting();
	const bool bProxyIsSelected = IsSelected();
	const FEngineShowFlags& EngineShowFlags = ViewFamily.EngineShowFlags;

	bool bDrawSimpleCollision = false, bDrawComplexCollision = false;
	const bool bInCollisionView = IsCollisionView(EngineShowFlags, bDrawSimpleCollision, bDrawComplexCollision);
	
	// Skip drawing mesh normally if in a collision view, will rely on collision drawing code below
	const bool bDrawMesh = !bInCollisionView && 
	(	IsRichView(ViewFamily) || HasViewDependentDPG()
		|| EngineShowFlags.As<FDebugShowFlags>().Collision
#if STATICMESH_ENABLE_DEBUG_RENDERING
		|| bDrawMeshCollisionIfComplex
		|| bDrawMeshCollisionIfSimple
#endif
		|| EngineShowFlags.As<FDebugShowFlags>().Bounds
		|| EngineShowFlags.As<FVisualizeShowFlags>().VisualizeInstanceUpdates
		|| bProxyIsSelected 
		|| IsHovered()
		|| bIsLightmapSettingError);

	// Draw polygon mesh if we are either not in a collision view, or are drawing it as collision.
	if (EngineShowFlags.As<FPrimitiveShowFlags>().StaticMeshes && bDrawMesh)
	{
		// how we should draw the collision for this mesh.
		const bool bIsWireframeView = EngineShowFlags.As<FPrimitiveShowFlags>().Wireframe;
		const bool bActorColorationEnabled = EngineShowFlags.As<FEditorShowFlags>().ActorColoration;
		const ERHIFeatureLevel::Type FeatureLevel = ViewFamily.GetFeatureLevel();

		for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ViewIndex++)
		{
			const FSceneView* View = Views[ViewIndex];
			const bool bLODColoration = View->Family->EngineShowFlags.As<FViewModeShowFlags>().LODColoration;

			if (IsShown(View) && (VisibilityMap & (1 << ViewIndex)))
			{
				FLODMask LODMask = GetLODMask(View);

				for (int32 LODIndex = 0; LODIndex < RenderData->LODResources.Num(); LODIndex++)
				{
					if (LODMask.ContainsLOD(LODIndex) && LODIndex >= ClampedMinLOD)
					{
						const FStaticMeshLODResources& LODModel = RenderData->LODResources[LODIndex];
						const FLODInfo& ProxyLODInfo = LODs[LODIndex];

						if (AllowDebugViewmodes() && bIsWireframeView && !EngineShowFlags.As<FPrimitiveShowFlags>().Materials
							// If any of the materials are mesh-modifying, we can't use the single merged mesh element of GetWireframeMeshElement()
							&& !ProxyLODInfo.UsesMeshModifyingMaterials())
						{
							const FLinearColor ViewWireframeColor( bActorColorationEnabled ? GetPrimitiveColor() : GetWireframeColor() );

							auto WireframeMaterialInstance = new FColoredMaterialRenderProxy(
								GEngine->WireframeMaterial->GetRenderProxy(),
								GetSelectionColor(ViewWireframeColor,!(GIsEditor && EngineShowFlags.As<FEditorShowFlags>().Selection) || bProxyIsSelected, IsHovered(), false)
								);

							Collector.RegisterOneFrameMaterialProxy(WireframeMaterialInstance);

							const int32 NumBatches = GetNumMeshBatches();

							for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
							{
								// GetWireframeMeshElement will try SetIndexSource at section index 0
								// and GetMeshElement loops over sections, therefore does not have this issue
								if (LODModel.Sections.Num() > 0)
								{
									FMeshBatch& Mesh = Collector.AllocateMesh();

									if (GetWireframeMeshElement(LODIndex, BatchIndex, WireframeMaterialInstance, SDPG_World, true, Mesh))
									{
										// We implemented our own wireframe
										Mesh.bCanApplyViewModeOverrides = false;
										Collector.AddMesh(ViewIndex, Mesh);
										INC_DWORD_STAT_BY(STAT_StaticMeshTriangles, Mesh.GetNumPrimitives());
									}
								}
							}
						}
						else
						{
							const FLinearColor UtilColor( GetPrimitiveColor() );

							// Draw the static mesh sections.
							for (int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); SectionIndex++)
							{
								const int32 NumBatches = GetNumMeshBatches();

								for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
								{
									bool bSectionIsSelected = false;
									FMeshBatch& MeshElement = Collector.AllocateMesh();

	#if WITH_EDITOR
									if (GIsEditor)
									{
										if (EngineShowFlags.As<FViewModeShowFlags>().FrontBackFace)
										{
											MeshElement.bDisableBackfaceCulling = true;
										}

										const FLODInfo::FSectionInfo& Section = LODs[LODIndex].Sections[SectionIndex];

										bSectionIsSelected = Section.bSelected || (bIsWireframeView && bProxyIsSelected);
										MeshElement.BatchHitProxyId = Section.HitProxyId;
									}
								#endif
								
									if (GetMeshElement(LODIndex, BatchIndex, SectionIndex, SDPG_World, bSectionIsSelected, true, MeshElement))
									{
										bool bDebugMaterialRenderProxySet = false;
#if STATICMESH_ENABLE_DEBUG_RENDERING

	#if WITH_EDITOR								
										if (bProxyIsSelected && EngineShowFlags.As<FPrimitiveShowFlags>().PhysicalMaterialMasks && AllowDebugViewmodes())
										{
											// Override the mesh's material with our material that draws the physical material masks
											UMaterial* PhysMatMaskVisualizationMaterial = GEngine->PhysicalMaterialMaskMaterial;
											check(PhysMatMaskVisualizationMaterial);
											
											FMaterialRenderProxy* PhysMatMaskVisualizationMaterialInstance = nullptr;

											const FLODInfo::FSectionInfo& Section = LODs[LODIndex].Sections[SectionIndex];
											
											if (UMaterialInterface* SectionMaterial = Section.Material ? Section.Material->GetSourceAsset() : nullptr)
											{
												if (UPhysicalMaterialMask* PhysicalMaterialMask = SectionMaterial->GetPartial<FMaterialInterfaceEngineData>().GetPhysicalMaterialMask())
												{
													if (PhysicalMaterialMask->MaskTexture)
													{
														PhysMatMaskVisualizationMaterialInstance = new FColoredTexturedMaterialRenderProxy(
															PhysMatMaskVisualizationMaterial->GetRenderProxy(),
															FLinearColor::White, NAME_Color, PhysicalMaterialMask->MaskTexture, NAME_LinearColor);

														Collector.RegisterOneFrameMaterialProxy(PhysMatMaskVisualizationMaterialInstance);
														MeshElement.MaterialRenderProxy = PhysMatMaskVisualizationMaterialInstance;

														bDebugMaterialRenderProxySet = true;
													}
												}
											}
										}

										// Only draw the selection outline for selected items which only write to runtime virtual texture.
										if (bProxyIsSelected && DrawInRuntimeVirtualTextureOnly(ViewFamily.EngineShowFlags.As<FEditorShowFlags>().Editor))
										{
											if (FColoredMaterialRenderProxy* DebugMaterialProxy = new FColoredMaterialRenderProxy(GEngine->EmissiveMeshMaterial->GetRenderProxy(), FColor::Transparent))
											{
												Collector.RegisterOneFrameMaterialProxy(DebugMaterialProxy);
												MeshElement.MaterialRenderProxy = DebugMaterialProxy;
												bDebugMaterialRenderProxySet = true;
											}
										}
	#endif // WITH_EDITOR
										// Override the mesh's material with our material that draws vertex color
										if (!bDebugMaterialRenderProxySet && (bProxyIsSelected || MeshPaintVisualize::ShouldVisualizeUnselected()) && EngineShowFlags.As<FPrimitiveShowFlags>().VertexColors && AllowDebugViewmodes())
										{
											if (FMaterialRenderProxy* VertexColorVisualizationMaterialInstance = MeshPaintVisualize::GetMaterialRenderProxy(bSectionIsSelected, IsHovered()))
											{
												Collector.RegisterOneFrameMaterialProxy(VertexColorVisualizationMaterialInstance);
												MeshElement.MaterialRenderProxy = VertexColorVisualizationMaterialInstance;
												bDebugMaterialRenderProxySet = true;
											}
										}

	#endif // STATICMESH_ENABLE_DEBUG_RENDERING
	#if WITH_EDITOR
										if (!bDebugMaterialRenderProxySet && bSectionIsSelected)
										{
											// Override the mesh's material with our material that draws the collision color
											MeshElement.MaterialRenderProxy = new FOverrideSelectionColorMaterialRenderProxy(
												GEngine->ShadedLevelColorationUnlitMaterial->GetRenderProxy(),
												GetSelectionColor(GEngine->GetSelectedMaterialColor(), bSectionIsSelected, IsHovered())
											);
										}
	#endif
										if (MeshElement.bDitheredLODTransition && LODMask.IsDithered())
										{
#if UE_ENABLE_DEBUG_DRAWING
											if(bLODColoration)
											{ 
												if (LODIndex == LODMask.LODIndex0)
												{
													MeshElement.CachedLODDither = FMeshBatch::EDitherState::FadeOut;
												}
												else if (LODIndex == LODMask.LODIndex1)
												{
													MeshElement.CachedLODDither = FMeshBatch::EDitherState::FadeIn;
												}
											}
#endif										
										}
										else
										{
											MeshElement.bDitheredLODTransition = false;
										}
								
										MeshElement.bCanApplyViewModeOverrides = true;
										MeshElement.bUseWireframeSelectionColoring = bSectionIsSelected;

										Collector.AddMesh(ViewIndex, MeshElement);
										INC_DWORD_STAT_BY(STAT_StaticMeshTriangles,MeshElement.GetNumPrimitives());
									}
								}
							}
						}
					}
				}
			}
		}
	}
	
#if STATICMESH_ENABLE_DEBUG_RENDERING
	DrawDebugCollision(Views, ViewFamily, VisibilityMap, Collector,
		bInCollisionView, bDrawSimpleCollision, bDrawComplexCollision);

	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
	{
		if ((VisibilityMap & (1u << ViewIndex)) == 0)
		{
			continue;
		}

		if (EngineShowFlags.As<FDebugShowFlags>().MassProperties && DebugMassData.Num() > 0)
		{
			DebugMassData[0].DrawDebugMass(Collector.GetPDI(ViewIndex), FTransform(GetLocalToWorld()));
		}

		if (EngineShowFlags.As<FPrimitiveShowFlags>().StaticMeshes)
		{
			RenderBounds(Collector.GetPDI(ViewIndex), EngineShowFlags, GetBounds(), !Owner || IsSelected());
		}
	}
#endif // STATICMESH_ENABLE_DEBUG_RENDERING
}

#if STATICMESH_ENABLE_DEBUG_RENDERING
void FStaticMeshSceneProxy::DrawDebugCollision(
	const TArray<const FSceneView*>& Views,
	const FSceneViewFamily& ViewFamily,
	uint32 VisibilityMap,
	FMeshElementCollector& Collector,
	bool bInCollisionView,
	bool bDrawSimpleCollision,
	bool bDrawComplexCollision) const
{
	using namespace UE::MeshComponentDebugRender;

	FStaticMeshCollisionContext Ctx;
	Ctx.Proxy = this;
	Ctx.Views = &Views;
	Ctx.ViewFamily = &ViewFamily;
	Ctx.VisibilityMap = VisibilityMap;
	Ctx.Collector = &Collector;

	Ctx.StaticMesh = StaticMesh;
	Ctx.RenderData = RenderData;
	Ctx.BodySetup = BodySetup;
	Ctx.CollisionTraceFlag = CollisionTraceFlag;
	Ctx.LODForCollision = LODForCollision;
	Ctx.NumMeshBatchesForComplex = GetNumMeshBatches();

	Ctx.bInCollisionView = bInCollisionView;
	Ctx.bDrawSimpleCollision = bDrawSimpleCollision;
	Ctx.bDrawComplexCollision = bDrawComplexCollision;
	Ctx.bDrawMeshCollisionIfComplex = bDrawMeshCollisionIfComplex;
	Ctx.bDrawMeshCollisionIfSimple = bDrawMeshCollisionIfSimple;

	DrawStaticMeshCollision(
		Ctx,
		[this](int32 LODIndex, int32 SectionIndex, FMaterialRenderProxy* Material, FMeshBatch& OutMesh) -> bool
		{
			return GetCollisionMeshElement(LODIndex, /*BatchIndex=*/0, SectionIndex, SDPG_World, Material, OutMesh);
		});
}
#endif // STATICMESH_ENABLE_DEBUG_RENDERING


const FCardRepresentationData* FStaticMeshSceneProxy::GetMeshCardRepresentation() const
{
	return CardRepresentationData;
}


#if RHI_RAYTRACING
bool FStaticMeshSceneProxy::HasRayTracingRepresentation() const
{
	return bHasRayTracingRepresentation;
}

ERayTracingPrimitiveFlags FStaticMeshSceneProxy::GetRayTracingPrimitiveFlags()
{
	ERayTracingPrimitiveFlags ResultFlags = FPrimitiveSceneProxy::GetRayTracingPrimitiveFlags();

	if (EnumHasAnyFlags(ResultFlags, ERayTracingPrimitiveFlags::UnsupportedProxyType | ERayTracingPrimitiveFlags::Exclude))
	{
		return ResultFlags;
	}

	if (EnumHasAnyFlags(ResultFlags, ERayTracingPrimitiveFlags::Dynamic)
		|| RenderData == nullptr
		|| RenderData->RayTracingProxy == nullptr)
	{
		return ResultFlags;
	}

	if (CanCacheStaticRayTracingInstances())
	{
		if (GetFirstValidRayTracingLODIndex(GetRayTracingMinLODIndex(), /*bForDynamicUpdate*/ false) == INDEX_NONE)
		{
			// Use Skip rather than Exclude so the primitive drives reference based residency.
			// Cached state is updated once a LOD becomes valid (see FRayTracingGeometryManager::RequestUpdateCachedRenderState(...)).
			return ERayTracingPrimitiveFlags::Skip | (ResultFlags & ERayTracingPrimitiveFlags::FarField);
		}

		ResultFlags |= ERayTracingPrimitiveFlags::CacheInstances;
	}
	else if (RenderData->RayTracingProxy->bUsingRenderingLODs)
	{
		ResultFlags |= ERayTracingPrimitiveFlags::ComputeLOD;
	}

	return ResultFlags;
}

bool FStaticMeshSceneProxy::CanCacheStaticRayTracingInstances() const
{
	if (RenderData == nullptr || RenderData->RayTracingProxy == nullptr)
	{
		return false;
	}

	// Without rendering LODs (or when they don't select the LOD per view), the ray tracing LOD doesn't depend on the view
	// and only changes when geometries are built/evicted or streamed, which triggers an update of the cached ray tracing state.
	const int32 CacheInstances = CVarRayTracingStaticMeshesCacheInstances.GetValueOnRenderThread();
	return RenderData->RayTracingProxy->bUsingRenderingLODs ? CacheInstances >= 2 : CacheInstances != 0;
}

int32 FStaticMeshSceneProxy::GetRayTracingMinLODIndex(int32 InViewLODIndex) const
{
	if (!RenderData->RayTracingProxy->bUsingRenderingLODs)
	{
		return 0;
	}

	const int32 NumLODs = RenderData->RayTracingProxy->LODs.Num();

	// rendering LODs below the current first LOD are streamed out
	int32 MinLODIndex = RenderData->GetCurrentFirstLODIdx(ClampedMinLOD);
	if (InViewLODIndex != INDEX_NONE)
	{
		MinLODIndex = FMath::Max(MinLODIndex, InViewLODIndex);
	}

	// TODO: take LOD bias into account when managing BLAS residency
	const int32 LODBias = CVarRayTracingStaticMeshesRenderingLODBias.GetValueOnAnyThread();
	return FMath::Clamp(MinLODIndex + LODBias, MinLODIndex, NumLODs - 1);
}

int32 FStaticMeshSceneProxy::GetFirstValidRayTracingLODIndex(int32 InMinLODIndex, bool bForDynamicUpdate, bool bBoostPendingBuilds) const
{
	const FStaticMeshRayTracingProxyLODArray& RayTracingLODs = RenderData->RayTracingProxy->LODs;

	for (int32 LODIndex = FMath::Max(InMinLODIndex, 0); LODIndex < RayTracingLODs.Num(); ++LODIndex)
	{
		const FStaticMeshRayTracingProxyLOD& RayTracingLOD = RayTracingLODs[LODIndex];

		if (bForDynamicUpdate)
		{
			if (RayTracingLOD.bBuffersInlined || RayTracingLOD.AreBuffersStreamedIn())
			{
				return LODIndex;
			}

			continue;
		}

		FRayTracingGeometry* RayTracingGeometry = RayTracingLOD.RayTracingGeometry;
		if (RayTracingGeometry == nullptr)
		{
			continue;
		}

		if (RayTracingGeometry->HasPendingBuildRequest())
		{
			if (bBoostPendingBuilds)
			{
				RayTracingGeometry->BoostBuildPriority();
			}
		}
		else if (RayTracingGeometry->IsValid() && !RayTracingGeometry->IsEvicted() && !RayTracingGeometry->GetRequiresBuild())
		{
			return LODIndex;
		}
	}

	return INDEX_NONE;
}

void FStaticMeshSceneProxy::GetRayTracingMaterials(int32 LODIndex, ESceneDepthPriorityGroup DepthPriorityGroup, TArray<FMeshBatch>& OutMaterials) const
{
	const int32 NumBatches = GetNumMeshBatches();
	const int32 NumSections = RenderData->RayTracingProxy->LODs[LODIndex].Sections->Num();

	OutMaterials.Reserve(OutMaterials.Num() + NumBatches * NumSections);

	for (int32 BatchIndex = 0; BatchIndex < NumBatches; BatchIndex++)
	{
		for (int32 SectionIndex = 0; SectionIndex < NumSections; SectionIndex++)
		{
			FMeshBatch MeshBatch;

			bool bResult;
			if (RenderData->RayTracingProxy->bUsingRenderingLODs)
			{
				// when using rendering LODs we can reuse the main GetMeshElement(...)
				bResult = GetMeshElement(LODIndex, BatchIndex, SectionIndex, DepthPriorityGroup, false, false, MeshBatch);
			}
			else
			{
				// otherwise initialize MeshBatch using ray tracing proxy VB/IB/Section data
				bResult = GetRayTracingMeshElement(LODIndex, BatchIndex, SectionIndex, DepthPriorityGroup, MeshBatch);
			}

			if (bResult)
			{
				MeshBatch.ReverseCulling = bReverseCulling; // overwrite what came from GetMeshElement as DXR only needs the user driven flag, not the flipping implied by the transform
				MeshBatch.SegmentIndex = SectionIndex;
				MeshBatch.MeshIdInPrimitive = SectionIndex;

				OutMaterials.Add(MoveTemp(MeshBatch));
			}
		}
	}
}

TArray<FRayTracingGeometry*> FStaticMeshSceneProxy::GetStaticRayTracingGeometries() const
{
	if (bSupportRayTracing)
	{
		FStaticMeshRayTracingProxyLODArray& RayTracingLODs = RenderData->RayTracingProxy->LODs;

		TArray<FRayTracingGeometry*> RayTracingGeometries;
		RayTracingGeometries.AddDefaulted(RayTracingLODs.Num());
		for (int32 LODIndex = 0; LODIndex < RayTracingLODs.Num(); LODIndex++)
		{
			RayTracingGeometries[LODIndex] = RayTracingLODs[LODIndex].RayTracingGeometry;
		}

		return MoveTemp(RayTracingGeometries);
	}

	return {};
}

// Local helper to get NumInstanceSceneDataEntries
static int32 GetNumInstanceSceneDataEntries(const FSceneInterface& Scene, const FPrimitiveSceneInfo* PrimitiveSceneInfo)
{
	const FScenePrimitiveDataEngine& SceneData = Scene.GetPrimitiveData();
	SceneData::FPrimitiveId ScenePrimitiveId = PrimitiveSceneInfo->GetSceneDataId();
	const FInstanceDataAllocation& InstanceDataAllocation = SceneData.InstanceDataAllocations[ScenePrimitiveId];
	return InstanceDataAllocation.NumInstanceSceneDataEntries;
}

void FStaticMeshSceneProxy::GetStaticRayTracingInstances(FStaticRayTracingInstances& OutRayTracingInstances)
{
	const ESceneDepthPriorityGroup PrimitiveDPG = GetStaticDepthPriorityGroup();

	const FStaticMeshRayTracingProxyLODArray& RayTracingLODs = RenderData->RayTracingProxy->LODs;

	if (CanCacheStaticRayTracingInstances())
	{
		// Primitives with ERayTracingPrimitiveFlags::CacheInstances only cache a single LOD (see GatherRelevantStaticPrimitives(...))
		// so output the cached LOD in slot 0
		const int32 ValidLODIndex = GetFirstValidRayTracingLODIndex(GetRayTracingMinLODIndex(), /*bForDynamicUpdate*/ false);
		if (ValidLODIndex == INDEX_NONE)
		{
			return;
		}

		TArray<FMeshBatch> RayTracingMaterials;
		GetRayTracingMaterials(ValidLODIndex, PrimitiveDPG, RayTracingMaterials);

		if (RayTracingMaterials.IsEmpty())
		{
			return;
		}

		// CacheRayTracingPrimitives(...) expects the mesh batches LOD index to match the OutRayTracingInstances.LODs slot
		for (FMeshBatch& MeshBatch : RayTracingMaterials)
		{
			MeshBatch.LODIndex = 0;
		}

		FRayTracingInstance& OutRayTracingInstance = OutRayTracingInstances.LODs.AddDefaulted_GetRef().Instances.AddDefaulted_GetRef();
		OutRayTracingInstance.Geometry = RayTracingLODs[ValidLODIndex].RayTracingGeometry;
		OutRayTracingInstance.Materials = MoveTemp(RayTracingMaterials);
		OutRayTracingInstance.NumTransforms = GetNumInstanceSceneDataEntries(GetScene(), GetPrimitiveSceneInfo());
		return;
	}

	const int32 NumLODs = RayTracingLODs.Num();
	const int32 RayTracingMinLOD = RenderData->RayTracingProxy->bUsingRenderingLODs ? ClampedMinLOD : 0;

	OutRayTracingInstances.LODs.SetNum(NumLODs);

	for (int32 LODIndex = RayTracingMinLOD; LODIndex < NumLODs; ++LODIndex)
	{
		const FStaticMeshRayTracingProxyLOD& RayTracingLOD = RayTracingLODs[LODIndex];

		TArray<FMeshBatch> RayTracingMaterials;
		GetRayTracingMaterials(LODIndex, PrimitiveDPG, RayTracingMaterials);

		if (RayTracingMaterials.IsEmpty())
		{
			continue;
		}

		FRayTracingInstance& OutRayTracingInstance = OutRayTracingInstances.LODs[LODIndex].Instances.AddDefaulted_GetRef();
		OutRayTracingInstance.Geometry = RayTracingLOD.RayTracingGeometry;
		OutRayTracingInstance.Materials = MoveTemp(RayTracingMaterials);
	}
}

RayTracing::FGeometryGroupHandle FStaticMeshSceneProxy::GetRayTracingGeometryGroupHandle() const
{
	check(IsInRenderingThread() || IsInParallelRenderingThread());
	return RenderData->RayTracingGeometryGroupHandle;
}

FRaytracingVFAttributeData FStaticMeshSceneProxy::GetRaytracingVFAttributeData(const FSceneView* View)
{
	FRaytracingVFAttributeData Out;

	if (!bSupportRayTracing || !bHasRayTracingRepresentation || !IsRayTracingRelevant())
	{
		return Out;
	}

	if (!RenderData || !RenderData->RayTracingProxy)
	{
		return Out;
	}
	const TArrayView<const FStaticMeshVertexFactories> RayTracingVertexFactories = UE::StaticMesh::GetRayTracingLODVertexFactories(*RenderData);

	int32 LODIndex = 0;
	if (RenderData->RayTracingProxy->bUsingRenderingLODs)
	{
		if (bDynamicRayTracingGeometry)
		{
			// GetDynamicRayTracingInstances() selects the LOD for the gathered views (the most detailed one when there are several), so this only matches it for a single view.
			// Without a view, LOD 0 is used like before.
			if (View)
			{
				LODIndex = GetRayTracingMinLODIndex(GetLOD(View));
			}
		}
		else if (CanCacheStaticRayTracingInstances())
		{
			// must match the LOD of the cached instance
			LODIndex = FMath::Max(GetFirstValidRayTracingLODIndex(GetRayTracingMinLODIndex(), /*bForDynamicUpdate*/ false), 0);
		}
		else if (View)
		{
			// per view LOD selection of the ray tracing gather, which ignores r.RayTracing.Geometry.StaticMeshes.RenderingLODBias
			LODIndex = FMath::Max(GetLOD(View), (int32)GetCurrentFirstLODIdx_RenderThread());
		}
	}

	if (!RayTracingVertexFactories.IsValidIndex(LODIndex))
	{
		return Out;
	}

	const FStaticMeshVertexFactories& VertexFactories = RayTracingVertexFactories[LODIndex];
	FRaytracingVFSectionData& Section = Out.Sections.Emplace_GetRef();
	Section.UV.BufferSRV = VertexFactories.VertexFactory.GetTextureCoordinatesSRV();
	Section.UV.NumCoordinates = VertexFactories.VertexFactory.GetNumTexcoords();

	return Out;
}

void FStaticMeshSceneProxy::GetDynamicRayTracingInstances(FRayTracingInstanceCollector& Collector)
{
#if DO_CHECK
	// TODO: Once workaround below is removed we should check bDynamicRayTracingGeometry here 
	if (!ensureMsgf(IsRayTracingRelevant() && bSupportRayTracing && bHasRayTracingRepresentation,
		TEXT("FStaticMeshSceneProxy::GetDynamicRayTracingInstances(...) should only be called for proxies using dynamic raytracing geometry. ")
		TEXT("Ray tracing primitive gathering code may be wrong.")))
	{
		return;
	}
#endif

	// Workaround: SetEvaluateWorldPositionOffsetInRayTracing(...) calls UpdateCachedRayTracingState(...)
	// however the update only happens after gathering relevant ray tracing primitives
	// so ERayTracingPrimitiveFlags::Dynamic is set for one frame after the WPO evaluation is disabled.
	if (!bDynamicRayTracingGeometry)
	{
		return;
	}

	if (CVarRayTracingStaticMeshes.GetValueOnRenderThread() == 0)
	{
		// TODO: Exclude proxy during ray tracing primitive gather instead of doing this early out here.
		return;
	}

	checkf(!DynamicRayTracingGeometries.IsEmpty(), TEXT("Proxy should have entries in DynamicRayTracingGeometries when using the GetDynamicRayTracingInstances() code path."));

	TConstArrayView<const FSceneView*> Views = Collector.GetViews();
	const uint32 VisibilityMap = Collector.GetVisibilityMap();

	// RT geometry will be generated based on first active view and then reused for all other views
	// TODO: Expose a way for developers to control whether to reuse RT geometry or create one per-view
	const int32 FirstActiveViewIndex = FMath::CountTrailingZeros(VisibilityMap);
	checkf(Views.IsValidIndex(FirstActiveViewIndex), TEXT("There should be at least one active view when calling GetDynamicRayTracingInstances(...)."));

	const ESceneDepthPriorityGroup PrimitiveDPG = GetStaticDepthPriorityGroup();

	FStaticMeshRayTracingProxyLODArray& RayTracingLODs = RenderData->RayTracingProxy->LODs;
	const int32 NumLODs = RayTracingLODs.Num();

	bool bEvaluateWPO = false;

	int32 ViewLODIndex = INDEX_NONE;

	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ViewIndex++)
	{
		if ((VisibilityMap & (1 << ViewIndex)) == 0)
		{
			continue;
		}

		const FSceneView* View = Views[ViewIndex];

		const FVector ViewCenter = View->ViewMatrices.GetViewOrigin();
		bEvaluateWPO |= ShouldEvaluateWPOInRayTracing(ViewCenter);

		if (RenderData->RayTracingProxy->bUsingRenderingLODs)
		{
			// we use same LOD for all views
			const int32 LODForView = GetLOD(View);
			ViewLODIndex = ViewLODIndex == INDEX_NONE ? LODForView : FMath::Min(ViewLODIndex, LODForView);
		}
	}

	// when using rendering LODs this is also limited by the currently loaded LOD
	const int32 RayTracingMinLOD = GetRayTracingMinLODIndex(ViewLODIndex);

	int32 LODIndex = RayTracingMinLOD;

	if (bEvaluateWPO && !RenderData->RayTracingProxy->bUsingRenderingLODs)
	{
		// when using WPO, need to mark the geometry group as referenced since VB/IB need to be streamed-in 
		// TODO: Support streaming only buffers when using dynamic geometry
		Collector.AddReferencedGeometryGroupForDynamicUpdate(RenderData->RayTracingGeometryGroupHandle);

		LODIndex = GetFirstValidRayTracingLODIndex(RayTracingMinLOD, /*bForDynamicUpdate*/ true);

		if (LODIndex == INDEX_NONE)
		{
			// if none of the LODs have buffers ready for dynamic BLAS update, fallback to static BLAS
			bEvaluateWPO = false;
		}
	}

	if (!bEvaluateWPO)
	{
		// when not using WPO, need to mark the geometry group as referenced (for streaming/residency management)
		// since the static ray tracing geometry will be used

		Collector.AddReferencedGeometryGroup(RenderData->RayTracingGeometryGroupHandle);

		LODIndex = GetFirstValidRayTracingLODIndex(RayTracingMinLOD, /*bForDynamicUpdate*/ false, /*bBoostPendingBuilds*/ true);
	}

	if (LODIndex == INDEX_NONE || LODIndex >= NumLODs)
	{
		return;
	}

	const FStaticMeshRayTracingProxyLOD& RayTracingLOD = RayTracingLODs[LODIndex];

	if (RayTracingLOD.VertexBuffers->StaticMeshVertexBuffer.GetNumVertices() <= 0)
	{
		return;
	}

	// TODO: Need to validate that the DynamicRayTracingGeometries are still valid - they could contain streamed out IndexBuffers from the shared StaticMesh (UE-139474)
	FRayTracingGeometry& Geometry = bEvaluateWPO ? DynamicRayTracingGeometries[LODIndex] : *RayTracingLOD.RayTracingGeometry;

	if (bEvaluateWPO)
	{
		if (Geometry.HasPendingBuildRequest())
		{
			// This should only happen if geometry was recently made resident and build hasn't happened yet.
			// TODO: could cancel build request and let it go through the dynamic code path which will build it as necessary
			return;
		}
	}
	else
	{
		check(Geometry.IsValid() && !Geometry.IsEvicted() && !Geometry.HasPendingBuildRequest());
	}

	{
		FRayTracingInstance RayTracingInstance;
		RayTracingInstance.Geometry = &Geometry;
		RayTracingInstance.NumTransforms = 1;

		const int32 NumBatches = GetNumMeshBatches();
		const int32 NumRayTracingMaterialEntries = RayTracingLOD.Sections->Num() * NumBatches;

		if (NumRayTracingMaterialEntries != CachedRayTracingMaterials.Num() || CachedRayTracingMaterialsLODIndex != LODIndex)
		{
			CachedRayTracingMaterials.Reset();
			GetRayTracingMaterials(LODIndex, PrimitiveDPG, CachedRayTracingMaterials);

			// scene proxies live for the duration of Render(), so referencing it with an array view here is safe
			RayTracingInstance.MaterialsView = MakeArrayView(CachedRayTracingMaterials);
			CachedRayTracingMaterialsLODIndex = LODIndex;
		}
		else
		{
			// scene proxies live for the duration of Render(), so referencing it with an array view here is safe
			RayTracingInstance.MaterialsView = MakeArrayView(CachedRayTracingMaterials);
		}

		if (bEvaluateWPO && UE::StaticMesh::GetRayTracingLODVertexFactories(*RenderData)[LODIndex].VertexFactory.GetType()->SupportsRayTracingDynamicGeometry())
		{
			const uint32 NumVertices = RayTracingLOD.VertexBuffers->PositionVertexBuffer.GetNumVertices();

			FRayTracingDynamicGeometryUpdateParams UpdateParams;
			UpdateParams.MeshBatchesView = CachedRayTracingMaterials;
			UpdateParams.NumVertices = NumVertices;
			UpdateParams.VertexBufferSize = uint32((size_t)NumVertices * sizeof(FVector3f));
			UpdateParams.NumTriangles = Geometry.GetInitializer().TotalPrimitiveCount;
			UpdateParams.Geometry = &Geometry;
			UpdateParams.Buffer = nullptr; // Use the shared vertex buffer - needs to be updated every frame
			Collector.AddRayTracingGeometryUpdate(FirstActiveViewIndex, MoveTemp(UpdateParams));
		}

		check(CachedRayTracingMaterials.Num() == RayTracingInstance.GetMaterials().Num());
		checkf(RayTracingInstance.Geometry->GetInitializer().Segments.Num() >= CachedRayTracingMaterials.Num(), TEXT("Segments/Materials mismatch. Number of segments: %d. Number of Materials: %d. LOD Index: %d"),
			RayTracingInstance.Geometry->GetInitializer().Segments.Num(),
			CachedRayTracingMaterials.Num(), 
			LODIndex);

		for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ViewIndex++)
		{
			if ((VisibilityMap & (1 << ViewIndex)) == 0)
			{
				continue;
			}

			Collector.AddRayTracingInstance(ViewIndex, RayTracingInstance);
		}
	}
}
#endif

void FStaticMeshSceneProxy::GetLCIs(FLCIArray& LCIs)
{
	for (int32 LODIndex = 0; LODIndex < LODs.Num(); ++LODIndex)
	{
		FLightCacheInterface* LCI = &LODs[LODIndex];
		LCIs.Push(LCI);
	}
}

bool FStaticMeshSceneProxy::CanBeOccluded() const
{
	return !MaterialRelevance.bDisableDepthTest && !MaterialRelevance.bPostMotionBlurTranslucency && !ShouldRenderCustomDepth() && !IsRuntimeVirtualTextureOnly();
}

bool FStaticMeshSceneProxy::IsUsingDistanceCullFade() const
{
	return MaterialRelevance.bUsesDistanceCullFade;
}


FPrimitiveViewRelevance FStaticMeshSceneProxy::GetViewRelevance(const FSceneView* View) const
{   
	checkSlow(IsInParallelRenderingThread());

	FPrimitiveViewRelevance Result;
	Result.bDrawRelevance = IsShown(View) && View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().StaticMeshes;
	Result.bRenderCustomDepth = ShouldRenderCustomDepth();
	Result.bRenderInMainPass = ShouldRenderInMainPass();
	Result.bRenderInDepthPass = ShouldRenderInDepthPass();
	Result.bUsesLightingChannels = GetLightingChannelMask() != GetDefaultLightingChannelMask();
	Result.bTranslucentSelfShadow = bCastVolumetricTranslucentShadow;

#if STATICMESH_ENABLE_DEBUG_RENDERING
	bool bDrawSimpleCollision = false, bDrawComplexCollision = false;
	const bool bInCollisionView = IsCollisionView(View->Family->EngineShowFlags, bDrawSimpleCollision, bDrawComplexCollision);
#else
	bool bInCollisionView = false;
#endif
	const bool bAllowStaticLighting = IsStaticLightingAllowed();

	if(
#if !(UE_BUILD_SHIPPING) || WITH_EDITOR
		IsRichView(*View->Family) || 
		View->Family->EngineShowFlags.As<FDebugShowFlags>().Collision ||
		bInCollisionView ||
		View->Family->EngineShowFlags.As<FDebugShowFlags>().Bounds ||
		View->Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeInstanceUpdates ||
#endif
#if WITH_EDITOR
		(IsSelected() && View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().VertexColors) ||
		(IsSelected() && View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().PhysicalMaterialMasks) ||
		(IsSelected() && DrawInRuntimeVirtualTextureOnly(View->Family->EngineShowFlags.As<FEditorShowFlags>().Editor)) ||
#endif
#if STATICMESH_ENABLE_DEBUG_RENDERING
		bDrawMeshCollisionIfComplex ||
		bDrawMeshCollisionIfSimple ||
#endif
		// Force down dynamic rendering path if invalid lightmap settings, so we can apply an error material in DrawRichMesh
		(bAllowStaticLighting && HasStaticLighting() && !HasValidSettingsForStaticLighting()) ||
		HasViewDependentDPG()
		)
	{
		Result.bDynamicRelevance = true;

#if STATICMESH_ENABLE_DEBUG_RENDERING
		// If we want to draw collision, needs to make sure we are considered relevant even if hidden
		if(View->Family->EngineShowFlags.As<FDebugShowFlags>().Collision || bInCollisionView)
		{
			Result.bDrawRelevance = true;
		}
#endif
	}
	else
	{
		Result.bStaticRelevance = true;

#if WITH_EDITOR
		//only check these in the editor
		Result.bEditorVisualizeLevelInstanceRelevance = IsEditingLevelInstanceChild();
		Result.bEditorStaticSelectionRelevance = (WantsEditorEffects() || IsSelected() || IsHovered());
#endif
	}

	Result.bShadowRelevance = IsShadowCast(View);

	MaterialRelevance.SetPrimitiveViewRelevance(Result);

	if (!View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().Materials 
#if STATICMESH_ENABLE_DEBUG_RENDERING
		|| bInCollisionView
#endif
		)
	{
		Result.bOpaque = true;
	}

	Result.bVelocityRelevance = (VelocityIncludeStationaryPrimitives(View->GetShaderPlatform()) || DrawsVelocity()) && Result.bOpaque && Result.bRenderInMainPass;

	return Result;
}

void FStaticMeshSceneProxy::GetLightRelevance(const FLightSceneProxy* LightSceneProxy, bool& bDynamic, bool& bRelevant, bool& bLightMapped, bool& bShadowMapped) const
{
	// Attach the light to the primitive's static meshes.
	bDynamic = true;
	bRelevant = false;
	bLightMapped = true;
	bShadowMapped = true;

	if (LODs.Num() > 0)
	{
		// LODs below ClampedMinLOD never render.
		for (int32 LODIndex = FMath::Min(ClampedMinLOD, LODs.Num() - 1); LODIndex < LODs.Num(); LODIndex++)
		{
			const FLODInfo& LCI = LODs[LODIndex];

			ELightInteractionType InteractionType = LCI.GetInteraction(LightSceneProxy).GetType();

			if (InteractionType != LIT_CachedIrrelevant)
			{
				bRelevant = true;
			}

			if (InteractionType != LIT_CachedLightMap && InteractionType != LIT_CachedIrrelevant)
			{
				bLightMapped = false;
			}

			if (InteractionType != LIT_Dynamic)
			{
				bDynamic = false;
			}

			if (InteractionType != LIT_CachedSignedDistanceFieldShadowMap2D)
			{
				bShadowMapped = false;
			}
		}
	}
	else
	{
		bRelevant = true;
		bLightMapped = false;
		bShadowMapped = false;
	}
}

void FStaticMeshSceneProxy::GetDistanceFieldAtlasData(const FDistanceFieldVolumeData*& OutDistanceFieldData, float& SelfShadowBias) const
{
	OutDistanceFieldData = DistanceFieldData;
	SelfShadowBias = DistanceFieldSelfShadowBias;
}

bool FStaticMeshSceneProxy::HasDistanceFieldRepresentation() const
{
	return CastsDynamicShadow() && AffectsDistanceFieldLighting() && DistanceFieldData;
}

bool FStaticMeshSceneProxy::StaticMeshHasPendingStreaming() const
{
	return StaticMesh && StaticMesh->bHasStreamingUpdatePending;
}

bool FStaticMeshSceneProxy::HasDynamicIndirectShadowCasterRepresentation() const
{
	return bCastsDynamicIndirectShadow && FStaticMeshSceneProxy::HasDistanceFieldRepresentation();
}

/** Initialization constructor. */
FStaticMeshSceneProxy::FLODInfo::FLODInfo(const FStaticMeshSceneProxyDesc& InProxyDesc, TConstArrayView<FStaticMeshVertexFactories> InLODVertexFactories, int32 LODIndex, int32 InClampedMinLOD, bool bLODsShareStaticLighting)
	: FLightCacheInterface()
	, OverrideColorVertexBuffer(nullptr)
	, bUsesMeshModifyingMaterials(false)
{
	const auto FeatureLevel =  InProxyDesc.Scene->GetFeatureLevel();
	const EShaderPlatform ShaderPlatform = InProxyDesc.Scene->GetShaderPlatform();

	FStaticMeshRenderData* MeshRenderData = InProxyDesc.GetStaticMesh()->GetRenderData();
	FStaticMeshLODResources& LODModel = MeshRenderData->LODResources[LODIndex];
	const FStaticMeshVertexFactories& VFs = InLODVertexFactories[LODIndex];

	if (InProxyDesc.LightmapType == ELightmapType::ForceVolumetric)
	{
		SetGlobalVolumeLightmap(true);
	}

	bool bUsePSOPrecacheFallbackMaterial = InProxyDesc.UsePSOPrecacheFallbackMaterial();

	bool bMeshMapBuildDataOverriddenByLightmapPreview = false;

	const UStaticMeshComponent* Component = InProxyDesc.GetUStaticMeshComponent();

#if WITH_EDITOR	
	// The component may not have corresponding FStaticMeshComponentLODInfo in its LODData, and that's why we're overriding MeshMapBuildData here (instead of inside GetMeshMapBuildData).
	if (Component && FStaticLightingSystemInterface::GetPrimitiveMeshMapBuildData(Component, LODIndex))
	{
		const FMeshMapBuildData* MeshMapBuildData = FStaticLightingSystemInterface::GetPrimitiveMeshMapBuildData(Component, LODIndex);
		if (MeshMapBuildData)
		{
			bMeshMapBuildDataOverriddenByLightmapPreview = true;

			SetLightMap(MeshMapBuildData->LightMap);
			SetShadowMap(MeshMapBuildData->ShadowMap);
			SetResourceCluster(MeshMapBuildData->ResourceCluster);
			bCanUsePrecomputedLightingParametersFromGPUScene = true;
			IrrelevantLights = MeshMapBuildData->IrrelevantLights;
		}
	}
#endif

	if (LODIndex < InProxyDesc.LODData.Num() && LODIndex >= InClampedMinLOD)
	{
		const FStaticMeshComponentLODInfo& ComponentLODInfo = InProxyDesc.LODData[LODIndex];

		if (!bMeshMapBuildDataOverriddenByLightmapPreview)
		{
			if (InProxyDesc.LightmapType != ELightmapType::ForceVolumetric && Component)
			{
				const FMeshMapBuildData* MeshMapBuildData = Component->GetMeshMapBuildData(ComponentLODInfo);
				if (MeshMapBuildData)
				{
					SetLightMap(MeshMapBuildData->LightMap);
					SetShadowMap(MeshMapBuildData->ShadowMap);
					SetResourceCluster(MeshMapBuildData->ResourceCluster);
					bCanUsePrecomputedLightingParametersFromGPUScene = true;
					IrrelevantLights = MeshMapBuildData->IrrelevantLights;
				}
			}
		}
		
		// Initialize this LOD's overridden vertex colors, if it has any
		if( ComponentLODInfo.OverrideVertexColors )
		{
			bool bBroken = false;
			for (int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); SectionIndex++)
			{
				const FStaticMeshSection& Section = LODModel.Sections[SectionIndex];
				if (Section.MaxVertexIndex >= ComponentLODInfo.OverrideVertexColors->GetNumVertices())
				{
					bBroken = true;
					break;
				}
			}
			if (!bBroken)
			{
				// the instance should point to the loaded data to avoid copy and memory waste
				OverrideColorVertexBuffer = ComponentLODInfo.OverrideVertexColors;
				check(OverrideColorVertexBuffer->GetStride() == sizeof(FColor)); //assumed when we set up the stream
				{
					TUniformBufferRef<FLocalVertexFactoryUniformShaderParameters>* UniformBufferPtr = &OverrideColorVFUniformBuffer;
					const FLocalVertexFactory* LocalVF = &VFs.VertexFactoryOverrideColorVertexBuffer;
					FColorVertexBuffer* VertexBuffer = OverrideColorVertexBuffer;

					//temp measure to identify nullptr crashes deep in the renderer
					FString ComponentPathName = InProxyDesc.GetPathName();
					checkf(LODModel.VertexBuffers.PositionVertexBuffer.GetNumVertices() > 0, TEXT("LOD: %i of PathName: %s has an empty position stream."), LODIndex, *ComponentPathName);
					
					ENQUEUE_RENDER_COMMAND(FLocalVertexFactoryCopyData)(
						[UniformBufferPtr, LocalVF, LODIndex, VertexBuffer, ComponentPathName](FRHICommandListImmediate& RHICmdList)
					{
						if (RHISupportsManualVertexFetch(LocalVF->GetShaderPlatform()))
						{
							checkf(LocalVF->GetTangentsSRV(), TEXT("LOD: %i of PathName: %s has a null tangents srv."), LODIndex, *ComponentPathName);
							checkf(LocalVF->GetTextureCoordinatesSRV(), TEXT("LOD: %i of PathName: %s has a null texcoord srv."), LODIndex, *ComponentPathName);
						}
						*UniformBufferPtr = CreateLocalVFUniformBuffer(LocalVF, LODIndex, VertexBuffer, 0, 0);
					});
				}
			}
		}
	}
	
	if (!bMeshMapBuildDataOverriddenByLightmapPreview)
	{
		if (LODIndex > 0
			&& bLODsShareStaticLighting
			&& InProxyDesc.LODData.IsValidIndex(0)
			&& InProxyDesc.LightmapType != ELightmapType::ForceVolumetric
			&& LODIndex >= InClampedMinLOD)
		{
			const FStaticMeshComponentLODInfo& ComponentLODInfo = InProxyDesc.LODData[0];
			const FMeshMapBuildData* MeshMapBuildData = Component ? Component->GetMeshMapBuildData(ComponentLODInfo) : nullptr;

			if (MeshMapBuildData)
			{
				SetLightMap(MeshMapBuildData->LightMap);
				SetShadowMap(MeshMapBuildData->ShadowMap);
				SetResourceCluster(MeshMapBuildData->ResourceCluster);
				bCanUsePrecomputedLightingParametersFromGPUScene = true;
				IrrelevantLights = MeshMapBuildData->IrrelevantLights;
			}
		}
	}

	const bool bHasSurfaceStaticLighting = GetLightMap() != NULL || GetShadowMap() != NULL;

	// Gather the materials applied to the LOD.
	Sections.Empty(MeshRenderData->LODResources[LODIndex].Sections.Num());
	
	TArray<TObjectPtr<UMaterialInterface>> ProxyMaterialSlotsOverlayMaterial;
	InProxyDesc.GetMaterialSlotsOverlayMaterial(ProxyMaterialSlotsOverlayMaterial);

	for(int32 SectionIndex = 0;SectionIndex < LODModel.Sections.Num();SectionIndex++)
	{
		const FStaticMeshSection& Section = LODModel.Sections[SectionIndex];
		FSectionInfo SectionInfo;

		// Determine the material applied to this element of the LOD.
		SectionInfo.Material = ResolveMaterialForMeshLOD(InProxyDesc.GetMaterial(Section.MaterialIndex), LODIndex, MeshRenderData->LODResources.Num());
		SectionInfo.OverlayMaterial = FMaterialOverlayHelper::GetOverlayMaterial(ProxyMaterialSlotsOverlayMaterial, Section.MaterialIndex);
		SectionInfo.MaterialIndex = Section.MaterialIndex;

		// Blend mode and usage flags are decided by the asset.
		const UMaterialInterface* SectionAsset = SectionInfo.Material ? SectionInfo.Material->GetSourceAsset() : nullptr;

		bool bUseDefaultMaterial = (GForceDefaultMaterial && SectionAsset && !IsTranslucentBlendMode(*SectionAsset));
		if (bUsePSOPrecacheFallbackMaterial || bUseDefaultMaterial)
		{
			UMaterial* FallbackMaterial = (bUseDefaultMaterial || UPSOPrecacheSettingsManager::GetFallbackMaterial() == nullptr) ? UMaterial::GetDefaultMaterial(MD_Surface) : UPSOPrecacheSettingsManager::GetFallbackMaterial();
			SectionInfo.Material = FallbackMaterial;
			SectionAsset = FallbackMaterial;
			if (SectionInfo.OverlayMaterial)
			{
				SectionInfo.OverlayMaterial = FallbackMaterial;
			}
		}

		// If there isn't an applied material, or if the material doesn't have static mesh usage or if we need static lighting and the material doesn't support it, then fall back to the default material.
		if (!SectionAsset ||
			!SectionAsset->CheckMaterialUsage_Concurrent(MATUSAGE_StaticMesh) ||
			(bHasSurfaceStaticLighting && !SectionAsset->CheckMaterialUsage_Concurrent(MATUSAGE_StaticLighting)))
		{
			SectionInfo.Material = UMaterial::GetDefaultMaterial(MD_Surface);
			SectionAsset = UMaterial::GetDefaultMaterial(MD_Surface);
			if (SectionInfo.OverlayMaterial)
			{
				SectionInfo.OverlayMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
			}
		}

		// DrawStaticElements decides per LOD, from the current bounds, whether the stand-in replaces the material
		// entirely or only below the threshold, so that a transform change only needs the static batches rebuilt.
		if (IsMaterialLODBelowScreenSize())
		{
			UMaterialInterface* LODMaterial = UE::MaterialLOD::GetLODMaterial(SectionInfo.Material->GetSourceAsset());

			// The same checks the section material went through above, because the stand-in is swapped in after
			// they ran. Without this a stand-in whose base lacks static mesh usage - or static lighting usage on a
			// lightmapped mesh - is drawn with no matching vertex factory permutation and no fallback.
			if (LODMaterial
				&& (!LODMaterial->CheckMaterialUsage_Concurrent(MATUSAGE_StaticMesh)
					|| (bHasSurfaceStaticLighting && !LODMaterial->CheckMaterialUsage_Concurrent(MATUSAGE_StaticLighting))))
			{
				LODMaterial = nullptr;
			}

			SectionInfo.LODMaterial = LODMaterial;
		}

		// Per-section selection for the editor.
#if WITH_EDITORONLY_DATA
		if (GIsEditor)
		{
			if (InProxyDesc.SelectedEditorMaterial >= 0)
			{
				SectionInfo.bSelected = (InProxyDesc.SelectedEditorMaterial == Section.MaterialIndex);
			}
			else
			{
				SectionInfo.bSelected = (InProxyDesc.SelectedEditorSection == SectionIndex);
			}
		}
#endif

		// Store the element info.
		Sections.Add(SectionInfo);

		// Flag the entire LOD if any material modifies its mesh
		FMaterialResource const* MaterialResource = SectionAsset->GetMaterial_Concurrent()->GetMaterialResource(ShaderPlatform);
		if(MaterialResource)
		{
			if (IsInAnyRenderingThread())
			{
				if (MaterialResource->MaterialModifiesMeshPosition_RenderThread())
				{
					bUsesMeshModifyingMaterials = true;
				}
			}
			else
			{
				if (MaterialResource->MaterialModifiesMeshPosition_GameThread())
				{
					bUsesMeshModifyingMaterials = true;
				}
			}
		}
	}

}

// FLightCacheInterface.
FLightInteraction FStaticMeshSceneProxy::FLODInfo::GetInteraction(const FLightSceneProxy* LightSceneProxy) const
{
	// ask base class
	ELightInteractionType LightInteraction = GetStaticInteraction(LightSceneProxy, IrrelevantLights);

	if(LightInteraction != LIT_MAX)
	{
		return FLightInteraction(LightInteraction);
	}

	// Use dynamic lighting if the light doesn't have static lighting.
	return FLightInteraction::Dynamic();
}

FStaticMeshSceneProxy::FRayTracingLODInfo::FRayTracingLODInfo(const FStaticMeshSceneProxyDesc& InProxyDesc, int32 LODIndex)
{
	FStaticMeshRenderData* MeshRenderData = InProxyDesc.GetStaticMesh()->GetRenderData();
	FStaticMeshRayTracingProxyLOD& LOD = MeshRenderData->RayTracingProxy->LODs[LODIndex];

	bool bUsePSOPrecacheFallbackMaterial = InProxyDesc.UsePSOPrecacheFallbackMaterial();

	// Gather the materials applied to the LOD.
	Sections.Empty(LOD.Sections->Num());
	for(int32 SectionIndex = 0;SectionIndex < LOD.Sections->Num();SectionIndex++)
	{
		const FStaticMeshSection& Section = (*LOD.Sections)[SectionIndex];
		FSectionInfo SectionInfo;

		// Determine the material applied to this element of the LOD.
		SectionInfo.Material = InProxyDesc.GetMaterial(Section.MaterialIndex);

		// Blend mode is decided by the asset.
		const UMaterialInterface* SectionAsset = SectionInfo.Material ? SectionInfo.Material->GetSourceAsset() : nullptr;

		bool bUseDefaultMaterial = (GForceDefaultMaterial && SectionAsset && !IsTranslucentBlendMode(*SectionAsset));
		if (bUsePSOPrecacheFallbackMaterial || bUseDefaultMaterial)
		{
			SectionInfo.Material = (bUseDefaultMaterial || UPSOPrecacheSettingsManager::GetFallbackMaterial() == nullptr) ? UMaterial::GetDefaultMaterial(MD_Surface) : UPSOPrecacheSettingsManager::GetFallbackMaterial();
		}

		// Sections are built with a resolved asset; substitute otherwise.
		if (SectionInfo.Material == nullptr || SectionInfo.Material->GetSourceAsset() == nullptr)
		{
			SectionInfo.Material = UMaterial::GetDefaultMaterial(MD_Surface);
		}

		// Store the element info.
		Sections.Add(SectionInfo);
	}
}

float FStaticMeshSceneProxy::GetScreenSize( int32 LODIndex ) const
{
	return RenderData->ScreenSize[LODIndex].GetValue() * GetLodScreenSizeScale();
}

/**
 * Returns the LOD that the primitive will render at for this view. 
 *
 * @param Distance - distance from the current view to the component's bound origin
 */
int32 FStaticMeshSceneProxy::GetLOD(const FSceneView* View) const 
{
	if (ensureMsgf(RenderData, TEXT("StaticMesh [%s] missing RenderData."),
		(STATICMESH_ENABLE_DEBUG_RENDERING && StaticMesh) ? *StaticMesh->GetName() : TEXT("None")))
	{
		int32 CVarForcedLODLevel = GetCVarForceLOD_AnyThread();

		//If a LOD is being forced, use that one
		if (CVarForcedLODLevel >= 0)
		{
			return FMath::Clamp<int32>(CVarForcedLODLevel, 0, RenderData->LODResources.Num() - 1);
		}

		if (ForcedLodModel > 0)
		{
			return FMath::Clamp(ForcedLodModel, ClampedMinLOD + 1, RenderData->LODResources.Num()) - 1;
		}
	}

#if WITH_EDITOR
	if (View->Family && View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().LOD == 0)
	{
		return 0;
	}
#endif

	const FBoxSphereBounds& ProxyBounds = GetBounds();
	const float LODScale = GetCachedScalabilityCVars().StaticMeshLODDistanceScale * GetLodScreenSizeScale();
	return ComputeStaticMeshLOD(RenderData, ProxyBounds.Origin, ProxyBounds.SphereRadius, *View, ClampedMinLOD, LODScale);
}

FLODMask FStaticMeshSceneProxy::GetLODMask(const FSceneView* View) const
{
	FLODMask Result;

	if (!ensureMsgf(RenderData, TEXT("StaticMesh [%s] missing RenderData."),
		(STATICMESH_ENABLE_DEBUG_RENDERING && StaticMesh) ? *StaticMesh->GetName() : TEXT("None")))
	{
		Result.SetLOD(0);
	}
	else
	{
		int32 CVarForcedLODLevel = GetCVarForceLOD();

		//If a LOD is being forced, use that one
		if (CVarForcedLODLevel >= 0)
		{
			Result.SetLOD(FMath::Clamp<int32>(CVarForcedLODLevel, ClampedMinLOD, RenderData->LODResources.Num() - 1));
		}
		else if (View->DrawDynamicFlags & EDrawDynamicFlags::ForceLowestLOD)
		{
			Result.SetLOD(RenderData->LODResources.Num() - 1);
		}
		else if (ForcedLodModel > 0)
		{
			Result.SetLOD(FMath::Clamp(ForcedLodModel, ClampedMinLOD + 1, RenderData->LODResources.Num()) - 1);
		}
#if WITH_EDITOR
		else if (View->Family && View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().LOD == 0)
		{
			Result.SetLOD(0);
		}
#endif
		else
		{
			const FBoxSphereBounds& ProxyBounds = GetBounds();
			bool bUseDithered = false;
			if (LODs.Num())
			{
				checkSlow(RenderData);

				// only dither if at least one section in LOD0 is dithered. Mixed dithering on sections won't work very well, but it makes an attempt
				const ERHIFeatureLevel::Type FeatureLevel = GetScene().GetFeatureLevel();
				const FLODInfo& ProxyLODInfo = LODs[0];
				const FStaticMeshLODResources& LODModel = RenderData->LODResources[0];
				// Draw the static mesh elements.
				for(int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); SectionIndex++)
				{
					const FMaterial& Material = ProxyLODInfo.Sections[SectionIndex].Material->GetRenderProxy()->GetIncompleteMaterialWithFallback(FeatureLevel);
					if (Material.IsDitheredLODTransition())
					{
						bUseDithered = true;
						break;
					}
				}

			}

			FCachedSystemScalabilityCVars CachedSystemScalabilityCVars = GetCachedScalabilityCVars();
			const float LODScale = CachedSystemScalabilityCVars.StaticMeshLODDistanceScale * GetLodScreenSizeScale();

			if (bUseDithered)
			{
				for (int32 Sample = 0; Sample < 2; Sample++)
				{
					Result.SetLODSample(ComputeTemporalStaticMeshLOD(RenderData, ProxyBounds.Origin, ProxyBounds.SphereRadius, *View, ClampedMinLOD, LODScale, Sample), Sample);
				}
			}
			else
			{
				Result.SetLOD(ComputeStaticMeshLOD(RenderData, ProxyBounds.Origin, ProxyBounds.SphereRadius, *View, ClampedMinLOD, LODScale));
			}
		}
	}

	const int8 CurFirstLODIdx = GetCurrentFirstLODIdx_Internal();
	check(CurFirstLODIdx >= 0);
	Result.ClampToFirstLOD(CurFirstLODIdx);
	
	return Result;
}

bool UStaticMeshComponent::ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const
{
	return Nanite::FNaniteResourcesHelper::ShouldCreateNaniteProxy(*this, OutNaniteMaterials);
}

FPrimitiveSceneProxy* UStaticMeshComponent::CreateStaticMeshSceneProxy(Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite)
{
	// Default implementation: Nanite::FSceneProxy or FStaticMeshSceneProxy

	LLM_SCOPE(ELLMTag::StaticMesh);

	if (bCreateNanite)
	{
		return ::new Nanite::FSceneProxy(NaniteMaterials, this);
	}
	
	auto* Proxy = ::new FStaticMeshSceneProxy(this, false);
#if STATICMESH_ENABLE_DEBUG_RENDERING
	SendRenderDebugPhysics(Proxy);
#endif

	return Proxy;
}

FPrimitiveSceneProxy* UStaticMeshComponent::CreateSceneProxy()
{
	return FStaticMeshComponentHelper::CreateSceneProxy(*this);
}

bool UStaticMeshComponent::ShouldRecreateProxyOnUpdateTransform() const
{
	return (Mobility != EComponentMobility::Movable);
}
