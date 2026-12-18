// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEngineRenderResources.h"

#include "Engine/World.h"
#include "LocalVertexFactory.h"
#include "Materials/MaterialInterface.h"
#include "NaniteVertexFactory.h"
#include "PSOPrecache.h"
#include "PSOPrecacheEnabled.h"
#include "RenderUtils.h"
#include "StaticMeshEngineRenderData.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEngineRenderResources)

void FStaticMeshRenderResources::PostLoad()
{
	if (!IsResourcePSOPrecachingEnabled())
	{
		return;
	}

	UStaticMesh& Mesh = GetOwner();
#if WITH_EDITOR
	// The owner's async build scope ends before the partials run, including in an editor binary running -game.
	FStaticMeshAsyncBuildScope AsyncBuildScope(&Mesh);
#endif
	const FStaticMeshRenderData* RenderData = Mesh.GetRenderData();
	if (!RenderData)
	{
		return;
	}

	const ERHIFeatureLevel::Type FeatureLevel = Mesh.GetWorld() ? Mesh.GetWorld()->GetFeatureLevel() : GMaxRHIFeatureLevel;
	const bool bUseNanite = UseNanite(GetFeatureLevelShaderPlatform(FeatureLevel)) && Mesh.HasValidNaniteData();
	const FVertexFactoryType* VertexFactory = bUseNanite ? &FNaniteVertexFactory::StaticType : &FLocalVertexFactory::StaticType;

	bool bAnySectionCastsShadows = false;
	TArray<int16, TInlineAllocator<2>> UsedMaterialIndices;
	for (const FStaticMeshLODResources& LODRenderData : RenderData->LODResources)
	{
		for (const FStaticMeshSection& RenderSection : LODRenderData.Sections)
		{
			UsedMaterialIndices.AddUnique(RenderSection.MaterialIndex);
			bAnySectionCastsShadows |= RenderSection.bCastShadow;
		}
	}

	FPSOPrecacheParams PrecachePSOParams;
	PrecachePSOParams.bCastShadow = bAnySectionCastsShadows;
	PrecachePSOParams.SetMovable(IsMovableForPSOPrecache(EComponentMobility::Movable));
	for (uint16 MaterialIndex : UsedMaterialIndices)
	{
		UMaterialInterface* Material = Mesh.GetMaterial(MaterialIndex);
		if (Material && IsComponentPSOPrecachingEnabled())
		{
			Material->PrecachePSOs(VertexFactory, PrecachePSOParams);
		}
	}
}

FStaticMeshRenderResources::~FStaticMeshRenderResources()
{
	if (FStaticMeshRenderData* RenderData = GetOwner().GetRenderData())
	{
		UE::StaticMesh::FRenderDataEngine::FreeVertexFactories(*RenderData);
	}
}

void FStaticMeshRenderResources::SerializeRenderData(FStaticMeshRenderData& RenderData, FArchive& Ar, bool bCooked)
{
	UE::StaticMesh::FRenderDataEngine::Serialize(RenderData, Ar, &GetOwner(), bCooked);
}

void FStaticMeshRenderResources::InitRenderResources(FStaticMeshRenderData& RenderData, ERHIFeatureLevel::Type FeatureLevel)
{
	UE::StaticMesh::FRenderDataEngine::InitResources(RenderData, FeatureLevel, &GetOwner());
}

void FStaticMeshRenderResources::ReleaseRenderResources(FStaticMeshRenderData& RenderData)
{
	UE::StaticMesh::FRenderDataEngine::ReleaseResources(RenderData);
}

void FStaticMeshRenderResources::FreeVertexFactories(FStaticMeshRenderData& RenderData)
{
	UE::StaticMesh::FRenderDataEngine::FreeVertexFactories(RenderData);
}
