// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEngineRenderResources.h"

#include "StaticMeshEngineRenderData.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEngineRenderResources)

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
