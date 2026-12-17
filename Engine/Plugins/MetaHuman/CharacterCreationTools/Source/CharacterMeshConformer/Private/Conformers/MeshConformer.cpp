// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Conformers/MeshConformer.h"

// Core
#include "ProfilingDebugging/CpuProfilerTrace.h"

// Engine
#include "Engine/SkeletalMesh.h"
#include "Rendering/SkeletalMeshModel.h"

// MeshDescription
#include "MeshDescription.h"
#include "SkeletalMeshAttributes.h"

// RigLogicModule
#include "SkelMeshDNAUtils.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MeshConformer)

bool UMeshConformer::GetMeshDescriptionVertices(TNotNull<USkeletalMesh*> InSkelMesh, TArray<FVector3f>& OutVertices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMeshConformer::GetMeshDescriptionVertices);

	const FMeshDescription* MeshDesc = InSkelMesh->GetMeshDescription(0);
	if (!MeshDesc)
	{
		return false;
	}

	FSkeletalMeshConstAttributes Attrs(*MeshDesc);
	TVertexAttributesConstRef<FVector3f> Positions = Attrs.GetVertexPositions();

	OutVertices.Reserve(MeshDesc->Vertices().Num());
	for (FVertexID VertexID : MeshDesc->Vertices().GetElementIDs())
	{
		OutVertices.Add(Positions[VertexID]);
	}

	return true;
}

bool UMeshConformer::GetMeshDescriptionTriangles(TNotNull<USkeletalMesh*> InSkelMesh, TArray<FIntVector3>& OutTriangles)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMeshConformer::GetMeshDescriptionTriangles);

	const FMeshDescription* MeshDesc = InSkelMesh->GetMeshDescription(0);
	if (!MeshDesc)
	{
		return false;
	}

	// Vertex IDs can have gaps, and GetMeshDescriptionVertices packs the positions in ID order: index the triangles the same way
	TArray<int32> VertexIndexByID;
	VertexIndexByID.Init(INDEX_NONE, MeshDesc->Vertices().GetArraySize());
	int32 VertexIndex = 0;
	for (FVertexID VertexID : MeshDesc->Vertices().GetElementIDs())
	{
		VertexIndexByID[VertexID.GetValue()] = VertexIndex++;
	}

	OutTriangles.Reserve(MeshDesc->Triangles().Num());
	for (FTriangleID TriangleID : MeshDesc->Triangles().GetElementIDs())
	{
		TConstArrayView<FVertexID> TriVerts = MeshDesc->GetTriangleVertices(TriangleID);
		OutTriangles.Add(FIntVector3(VertexIndexByID[TriVerts[0].GetValue()], VertexIndexByID[TriVerts[1].GetValue()], VertexIndexByID[TriVerts[2].GetValue()]));
	}

	return true;
}

bool UMeshConformer::GetImportModelVerticesInMeshDescOrder(TNotNull<USkeletalMesh*> InSkelMesh, TArray<FVector3f>& OutVertices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMeshConformer::GetImportModelVerticesInMeshDescOrder);

	const FSkeletalMeshModel* SkelMeshModel = InSkelMesh->GetImportedModel();
	if (!SkelMeshModel || SkelMeshModel->LODModels.IsEmpty())
	{

		return false;
	}

	const FSkeletalMeshLODModel& LODModel = SkelMeshModel->LODModels[0];

	TArray<FSoftSkinVertex> SoftVertices;
	LODModel.GetVertices(SoftVertices);

	const TArray<int32>& MeshToImportMap = LODModel.MeshToImportVertexMap;

	if (MeshToImportMap.IsEmpty())
	{
		return false;
	}

	int32 MaxMeshDescIndex = 0;
	for (int32 MeshDescIndex : MeshToImportMap)
	{
		MaxMeshDescIndex = FMath::Max(MaxMeshDescIndex, MeshDescIndex);
	}

	OutVertices.SetNumZeroed(MaxMeshDescIndex + 1);

	for (int32 SoftVertexIndex = 0; SoftVertexIndex < MeshToImportMap.Num(); ++SoftVertexIndex)
	{
		const int32 MeshDescIndex = MeshToImportMap[SoftVertexIndex];
		if (OutVertices.IsValidIndex(MeshDescIndex) && SoftVertices.IsValidIndex(SoftVertexIndex))
		{
			OutVertices[MeshDescIndex] = SoftVertices[SoftVertexIndex].Position;
		}
	}

	return true;
}

bool UMeshConformer::GetImportModelVerticesAtMeshDescIndices(TNotNull<USkeletalMesh*> InSkelMesh, const TSet<int32>& InMeshDescIndices, TMap<int32, FVector3f>& OutVertices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMeshConformer::GetImportModelVerticesAtMeshDescIndices);

	const FSkeletalMeshModel* SkelMeshModel = InSkelMesh->GetImportedModel();
	if (!SkelMeshModel || SkelMeshModel->LODModels.IsEmpty())
	{

		return false;
	}

	const FSkeletalMeshLODModel& LODModel = SkelMeshModel->LODModels[0];
	const TArray<int32>& MeshToImportMap = LODModel.MeshToImportVertexMap;

	TArray<FSoftSkinVertex> SoftVertices;
	LODModel.GetVertices(SoftVertices);

	OutVertices.Reserve(InMeshDescIndices.Num());

	for (int32 SoftVertexIndex = 0; SoftVertexIndex < MeshToImportMap.Num(); ++SoftVertexIndex)
	{
		const int32 MeshDescIndex = MeshToImportMap[SoftVertexIndex];
		if (InMeshDescIndices.Contains(MeshDescIndex) && SoftVertices.IsValidIndex(SoftVertexIndex))
		{
			OutVertices.Add(MeshDescIndex, SoftVertices[SoftVertexIndex].Position);
		}
	}

	return true;
}

bool UMeshConformer::WriteConformedVerticesToImportModel(TNotNull<USkeletalMesh*> InSkelMesh, TConstArrayView<FVector3f> InMeshDescOrderVertices, bool bInRebuildRenderData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMeshConformer::WriteConformedVerticesToImportModel);

	FSkeletalMeshModel* SkelMeshModel = InSkelMesh->GetImportedModel();
	if (!SkelMeshModel || SkelMeshModel->LODModels.IsEmpty())
	{

		return false;
	}

	FSkeletalMeshLODModel& LODModel = SkelMeshModel->LODModels[0];
	const TArray<int32>& MeshToImportMap = LODModel.MeshToImportVertexMap;

	int32 SectionOffset = 0;
	for (FSkelMeshSection& Section : LODModel.Sections)
	{
		for (int32 VertexID = 0; VertexID < Section.GetNumVertices(); ++VertexID)
		{
			const int32 SoftVertexIndex = SectionOffset + VertexID;
			if (MeshToImportMap.IsValidIndex(SoftVertexIndex))
			{
				const int32 MeshDescIndex = MeshToImportMap[SoftVertexIndex];
				if (InMeshDescOrderVertices.IsValidIndex(MeshDescIndex))
				{
					Section.SoftVertices[VertexID].Position = InMeshDescOrderVertices[MeshDescIndex];
				}
			}
		}
		SectionOffset += Section.NumVertices;
	}

	if (bInRebuildRenderData)
	{
		USkelMeshDNAUtils::RebuildRenderData(InSkelMesh);
	}
	else
	{
		constexpr bool bRebuildTangents = true;
		USkelMeshDNAUtils::RebuildRenderData_VertexPosition(InSkelMesh, bRebuildTangents);
	}

	return true;
}
