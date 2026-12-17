// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEngineData.h"

#include "AI/Navigation/NavCollisionBase.h"
#include "AI/NavigationSystemBase.h"
#include "Components/StaticMeshComponent.h"
#include "DistanceFieldAtlas.h"
#include "Engine/CollisionProfile.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/BoxElem.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "RenderAssetsLogs.h"
#include "RenderUtils.h"
#include "StaticMeshResources.h"
#include "UObject/DebugSerializationFlags.h"
#include "UObject/FrameworkObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

#if WITH_EDITOR
#include "StaticMeshBuild/StaticMeshBuildEvents.h"
#include "UObject/UnrealType.h"
#endif

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#include "EditorFramework/ThumbnailInfo.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEngineData)

void FStaticMeshEngineData::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	const UStaticMesh& Mesh = GetOwner();
	UBodySetup* MeshBodySetup = GetBodySetup();

	int32 NumCollisionPrims = 0;
	FName DefaultCollisionName = NAME_None;
	FString ComplexityString;
#if WITH_EDITORONLY_DATA
	uint64 PhysicsSize = 0;
#endif
	if (MeshBodySetup != nullptr)
	{
		NumCollisionPrims = MeshBodySetup->AggGeom.GetElementCount();
		DefaultCollisionName = MeshBodySetup->DefaultInstance.GetCollisionProfileName();
		ComplexityString = LexToString((ECollisionTraceFlag)MeshBodySetup->GetCollisionTraceFlag());

#if WITH_EDITORONLY_DATA
		FResourceSizeEx EstimatedSize(EResourceSizeMode::EstimatedTotal);
		MeshBodySetup->GetResourceSizeEx(EstimatedSize);
		PhysicsSize = EstimatedSize.GetTotalMemoryBytes();
#endif
	}

	int32 DistanceFieldSize = 0;
	const FStaticMeshRenderData* RenderData = Mesh.GetRenderData();
	if (RenderData && RenderData->LODResources.Num() > 0 && RenderData->LODResources[0].DistanceFieldData != nullptr)
	{
		const FDistanceFieldVolumeData& VolumeData = *RenderData->LODResources[0].DistanceFieldData;

		DistanceFieldSize += VolumeData.GetResourceSizeBytes();
		DistanceFieldSize += VolumeData.StreamableMips.GetBulkDataSize();
	}

	uint64 EstimatedCompressedSize = 0;
	uint64 EstimatedNaniteCompressedSize = 0;
#if WITH_EDITOR
	const FStaticMeshBuildEvents& BuildEvents = Mesh.GetPartial<FStaticMeshBuildEvents>();
	EstimatedCompressedSize = (int32)BuildEvents.GetEstimatedCompressedSize();
	EstimatedNaniteCompressedSize = (int32)BuildEvents.GetEstimatedNaniteCompressedSize();
#endif

	Context.AddTag(UObject::FAssetRegistryTag("CollisionPrims", FString::FromInt(NumCollisionPrims), UObject::FAssetRegistryTag::TT_Numerical));
	Context.AddTag(UObject::FAssetRegistryTag("DefaultCollision", DefaultCollisionName.ToString(), UObject::FAssetRegistryTag::TT_Alphabetical));
	Context.AddTag(UObject::FAssetRegistryTag("CollisionComplexity", ComplexityString, UObject::FAssetRegistryTag::TT_Alphabetical));
	Context.AddTag(UObject::FAssetRegistryTag("DistanceFieldSize", FString::FromInt(DistanceFieldSize), UObject::FAssetRegistryTag::TT_Numerical, UObject::FAssetRegistryTag::TD_Memory));
	Context.AddTag(UObject::FAssetRegistryTag("EstTotalCompressedSize", FString::Printf(TEXT("%llu"), EstimatedCompressedSize), UObject::FAssetRegistryTag::TT_Numerical, UObject::FAssetRegistryTag::TD_Memory));
	Context.AddTag(UObject::FAssetRegistryTag("EstNaniteCompressedSize", FString::Printf(TEXT("%llu"), EstimatedNaniteCompressedSize), UObject::FAssetRegistryTag::TT_Numerical, UObject::FAssetRegistryTag::TD_Memory));
#if WITH_EDITORONLY_DATA
	Context.AddTag(UObject::FAssetRegistryTag("PhysicsSize", FString::Printf(TEXT("%llu"), PhysicsSize), UObject::FAssetRegistryTag::TT_Numerical, UObject::FAssetRegistryTag::TD_Memory));
#endif
}

// The accessors of this partial's members. They wait for the async build to release the member, as they did when the members were
// UStaticMesh's.

int32 FStaticMeshEngineData::GetLightMapResolution() const
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapResolution);
	return LightMapResolution;
}

void FStaticMeshEngineData::SetLightMapResolution(int32 InLightMapResolution)
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapResolution);
	LightMapResolution = InLightMapResolution;
}

FName FStaticMeshEngineData::GetLightMapResolutionName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, LightMapResolution);
}

int32 FStaticMeshEngineData::GetLightMapCoordinateIndex() const
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapCoordinateIndex);
	return LightMapCoordinateIndex;
}

void FStaticMeshEngineData::SetLightMapCoordinateIndex(int32 InLightMapCoordinateIndex)
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapCoordinateIndex);
	LightMapCoordinateIndex = InLightMapCoordinateIndex;
}

FName FStaticMeshEngineData::GetLightMapCoordinateIndexName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, LightMapCoordinateIndex);
}

UBodySetup* FStaticMeshEngineData::GetBodySetup() const
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::BodySetup);
	return BodySetup;
}

void FStaticMeshEngineData::SetBodySetup(UBodySetup* InBodySetup)
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::BodySetup);
	BodySetup = InBodySetup;
}

FName FStaticMeshEngineData::GetBodySetupName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, BodySetup);
}

UNavCollisionBase* FStaticMeshEngineData::GetNavCollision() const
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::NavCollision);
	return NavCollision;
}

void FStaticMeshEngineData::SetNavCollision(UNavCollisionBase* InNavCollision)
{
	GetOwner().WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::NavCollision);
	NavCollision = InNavCollision;
}

#if WITH_EDITORONLY_DATA
bool FStaticMeshEngineData::GetCustomizedCollision() const
{
	return bCustomizedCollision;
}

void FStaticMeshEngineData::SetCustomizedCollision(bool bInCustomizedCollision)
{
	bCustomizedCollision = bInCustomizedCollision;
}

UAssetImportData* FStaticMeshEngineData::GetAssetImportData() const
{
	return AssetImportData;
}

void FStaticMeshEngineData::SetAssetImportData(UAssetImportData* InAssetImportData)
{
	AssetImportData = InAssetImportData;
}

FName FStaticMeshEngineData::GetAssetImportDataMemberName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, AssetImportData);
}

UThumbnailInfo* FStaticMeshEngineData::GetThumbnailInfo() const
{
	return ThumbnailInfo;
}

void FStaticMeshEngineData::SetThumbnailInfo(UThumbnailInfo* InThumbnailInfo)
{
	ThumbnailInfo = InThumbnailInfo;
}

FName FStaticMeshEngineData::GetThumbnailInfoMemberName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, ThumbnailInfo);
}
#endif // WITH_EDITORONLY_DATA

// UStaticMesh's accessors of the members that are in this partial forward to the partial's.

int32 UStaticMesh::GetLightMapResolution() const
{
	return GetPartial<FStaticMeshEngineData>().GetLightMapResolution();
}

void UStaticMesh::SetLightMapResolution(int32 InLightMapResolution)
{
	GetPartial<FStaticMeshEngineData>().SetLightMapResolution(InLightMapResolution);
}

FName UStaticMesh::GetLightMapResolutionName()
{
	return FStaticMeshEngineData::GetLightMapResolutionName();
}

int32 UStaticMesh::GetLightMapCoordinateIndex() const
{
	return GetPartial<FStaticMeshEngineData>().GetLightMapCoordinateIndex();
}

void UStaticMesh::SetLightMapCoordinateIndex(int32 InLightMapCoordinateIndex)
{
	GetPartial<FStaticMeshEngineData>().SetLightMapCoordinateIndex(InLightMapCoordinateIndex);
}

FName UStaticMesh::GetLightMapCoordinateIndexName()
{
	return FStaticMeshEngineData::GetLightMapCoordinateIndexName();
}

UBodySetup* UStaticMesh::GetBodySetup() const
{
	return GetPartial<FStaticMeshEngineData>().GetBodySetup();
}

void UStaticMesh::SetBodySetup(UBodySetup* InBodySetup)
{
	GetPartial<FStaticMeshEngineData>().SetBodySetup(InBodySetup);
}

FName UStaticMesh::GetBodySetupName()
{
	return FStaticMeshEngineData::GetBodySetupName();
}

void UStaticMesh::SetNavCollision(UNavCollisionBase* InNavCollision)
{
	GetPartial<FStaticMeshEngineData>().SetNavCollision(InNavCollision);
}

UNavCollisionBase* UStaticMesh::GetNavCollision() const
{
	return GetPartial<FStaticMeshEngineData>().GetNavCollision();
}

#if WITH_EDITORONLY_DATA
bool UStaticMesh::GetCustomizedCollision()
{
	return GetPartial<FStaticMeshEngineData>().GetCustomizedCollision();
}

void UStaticMesh::SetCustomizedCollision(bool bInCustomizedCollision)
{
	GetPartial<FStaticMeshEngineData>().SetCustomizedCollision(bInCustomizedCollision);
}

UAssetImportData* UStaticMesh::GetAssetImportData() const
{
	return GetPartial<FStaticMeshEngineData>().GetAssetImportData();
}

void UStaticMesh::SetAssetImportData(UAssetImportData* InAssetImportData)
{
	GetPartial<FStaticMeshEngineData>().SetAssetImportData(InAssetImportData);
}

FName UStaticMesh::GetAssetImportDataMemberName()
{
	return FStaticMeshEngineData::GetAssetImportDataMemberName();
}

UThumbnailInfo* UStaticMesh::GetThumbnailInfo() const
{
	return GetPartial<FStaticMeshEngineData>().GetThumbnailInfo();
}

void UStaticMesh::SetThumbnailInfo(UThumbnailInfo* InThumbnailInfo)
{
	GetPartial<FStaticMeshEngineData>().SetThumbnailInfo(InThumbnailInfo);
}

FName UStaticMesh::GetThumbnailInfoMemberName()
{
	return FStaticMeshEngineData::GetThumbnailInfoMemberName();
}
#endif // WITH_EDITORONLY_DATA

// UStaticMesh's forwards to the collision data provider, for the callers that call it on the mesh.

bool UStaticMesh::GetPhysicsTriMeshData(struct FTriMeshCollisionData* CollisionData, bool bInUseAllTriData)
{
	return GetPartial<FStaticMeshEngineData>().GetPhysicsTriMeshData(CollisionData, bInUseAllTriData);
}

bool UStaticMesh::ContainsPhysicsTriMeshData(bool bInUseAllTriData) const
{
	return GetPartial<FStaticMeshEngineData>().ContainsPhysicsTriMeshData(bInUseAllTriData);
}

bool UStaticMesh::PollAsyncPhysicsTriMeshData(bool bInUseAllTriData) const
{
	return GetPartial<FStaticMeshEngineData>().PollAsyncPhysicsTriMeshData(bInUseAllTriData);
}

bool UStaticMesh::GetTriMeshSizeEstimates(struct FTriMeshCollisionDataEstimates& OutTriMeshEstimates, bool bInUseAllTriData) const
{
	return GetPartial<FStaticMeshEngineData>().GetTriMeshSizeEstimates(OutTriMeshEstimates, bInUseAllTriData);
}

void UStaticMesh::GetMeshId(FString& OutMeshId)
{
	GetPartial<FStaticMeshEngineData>().GetMeshId(OutMeshId);
}

// The collision data provider

static int32 GetCollisionVertIndexForMeshVertIndex(int32 MeshVertIndex, TMap<int32, int32>& MeshToCollisionVertMap, TArray<FVector3f>& OutPositions, TArray< TArray<FVector2D> >& OutUVs, FPositionVertexBuffer& InPosVertBuffer, FStaticMeshVertexBuffer& InVertBuffer)
{
	int32* CollisionIndexPtr = MeshToCollisionVertMap.Find(MeshVertIndex);
	if (CollisionIndexPtr != nullptr)
	{
		return *CollisionIndexPtr;
	}
	else
	{
		// Copy UVs for vert if desired
		for (int32 ChannelIdx = 0; ChannelIdx < OutUVs.Num(); ChannelIdx++)
		{
			check(OutPositions.Num() == OutUVs[ChannelIdx].Num());
			OutUVs[ChannelIdx].Add(FVector2D(InVertBuffer.GetVertexUV(MeshVertIndex, ChannelIdx)));
		}

		// Copy position
		int32 CollisionVertIndex = OutPositions.Add(InPosVertBuffer.VertexPosition(MeshVertIndex));

		// Add indices to map
		MeshToCollisionVertMap.Add(MeshVertIndex, CollisionVertIndex);

		return CollisionVertIndex;
	}
}

bool FStaticMeshEngineData::GetPhysicsTriMeshData(struct FTriMeshCollisionData* CollisionData, bool bInUseAllTriData)
{
	bool bInCheckComplexCollisionMesh = true;
	return GetPhysicsTriMeshDataCheckComplex(CollisionData, bInUseAllTriData, bInCheckComplexCollisionMesh);
}

bool FStaticMeshEngineData::GetPhysicsTriMeshDataCheckComplex(struct FTriMeshCollisionData* CollisionData, bool bInUseAllTriData, bool bInCheckComplexCollisionMesh)
{
	UStaticMesh& Mesh = GetOwner();
#if WITH_EDITORONLY_DATA
	if (Mesh.ComplexCollisionMesh && Mesh.ComplexCollisionMesh != &Mesh && bInCheckComplexCollisionMesh)
	{
		return Mesh.ComplexCollisionMesh->GetPartial<FStaticMeshEngineData>().GetPhysicsTriMeshDataCheckComplex(CollisionData, bInUseAllTriData, false); // Only one level of recursion
	}
#else // #if WITH_EDITORONLY_DATA
	// the static mesh needs to be tagged for CPUAccess in order to access TriMeshData in runtime mode
	// we must also check that the selected LOD has CPU data (see below)
	if (!Mesh.bAllowCPUAccess)
	{
		UE_LOGF(LogStaticMesh, Warning, "UStaticMesh::GetPhysicsTriMeshData: Triangle data from '%ls' cannot be accessed at runtime on a mesh that isn't flagged as Allow CPU Access. This asset needs to be flagged as such (in the Advanced section).", *Mesh.GetFullName());
		return false;
	}
#endif // #if !WITH_EDITORONLY_DATA

#if WITH_EDITORONLY_DATA
	// if we're a cooked cooker, just use the canned data. GetRenderData waits for an async build, which replaces it along with the render data.
	if (UNLIKELY(Mesh.GetRenderData() && CollisionDataForCookedCooker))
	{
		*CollisionData = *CollisionDataForCookedCooker;
	}
	else
	{
#endif // #if !WITH_EDITORONLY_DATA

	check(Mesh.HasValidRenderData(/*bCheckLODForVerts*/ false));

	// Get the LOD level to use for collision
	// Always use 0 if asking for 'all tri data'
	const int32 UseLODIndex = bInUseAllTriData ? 0 : FMath::Clamp(Mesh.LODForCollision, 0, Mesh.GetRenderData()->LODResources.Num()-1);

	// The LOD read below is the one that must hold vertices, the same LOD ContainsPhysicsTriMeshData checks before a
	// cook calls this. The mesh's min LOD (what HasValidRenderData() checks by default) can be empty while the collision
	// LOD is not, e.g. a Nanite mesh whose cached render data has an empty fallback LOD 0; asserting on it crashed the
	// editor's async post-load physics cook although the collision LOD was valid.
	if (UseLODIndex != FMath::Clamp<int32>(Mesh.GetMinLODIdx(), 0, Mesh.GetRenderData()->LODResources.Num() - 1) && !Mesh.HasValidRenderData())
	{
		UE_LOGF(LogStaticMesh, Warning, "UStaticMesh::GetPhysicsTriMeshData: the min LOD of '%ls' has no vertices; collision is read from LOD %d, which does. Its render data may need rebuilding.", *Mesh.GetPathName(), UseLODIndex);
	}
	check(Mesh.HasValidRenderData(/*bCheckLODForVerts*/ true, UseLODIndex));

	FStaticMeshLODResources& LOD = Mesh.GetRenderData()->LODResources[UseLODIndex];

	// Make sure the LOD we selected actually has CPU data
	if (!LOD.IndexBuffer.GetAllowCPUAccess())
	{
		UE_LOGF(LogStaticMesh, Warning, "UStaticMesh::GetPhysicsTriMeshData: CPU data not available on selected LOD (UseLODIndex=%d, LODForCollision=%d) on '%ls'.", UseLODIndex, Mesh.LODForCollision, *Mesh.GetFullName());
		return false;
	}

	FIndexArrayView Indices = LOD.IndexBuffer.GetArrayView();

	TMap<int32, int32> MeshToCollisionVertMap; // map of static mesh verts to collision verts

	bool bCopyUVs = Mesh.bSupportPhysicalMaterialMasks || UPhysicsSettings::Get()->bSupportUVFromHitResults; // See if we should copy UVs

	// If copying UVs, allocate array for storing them
	if (bCopyUVs)
	{
		CollisionData->UVs.AddZeroed(LOD.GetNumTexCoords());
	}

	for(int32 SectionIndex = 0; SectionIndex < LOD.Sections.Num(); ++SectionIndex)
	{
		const FStaticMeshSection& Section = LOD.Sections[SectionIndex];

		if (bInUseAllTriData || SectionHasCollisionEnabled(Section, UseLODIndex, SectionIndex))
		{
			const uint32 OnePastLastIndex  = Section.FirstIndex + Section.NumTriangles*3;

			for (uint32 TriIdx = Section.FirstIndex; TriIdx < OnePastLastIndex; TriIdx += 3)
			{
				if ((TriIdx + 2) >= static_cast<uint32>(Indices.Num()))
				{
					UE_LOGF(LogStaticMesh, Error, "UStaticMesh::GetPhysicsTriMeshData: Triangle data from '%ls' is unexpectedly missing.", *Mesh.GetFullName());
					return false;
				}
				FTriIndices TriIndex;
				TriIndex.v0 = GetCollisionVertIndexForMeshVertIndex(Indices[TriIdx +0], MeshToCollisionVertMap, CollisionData->Vertices, CollisionData->UVs, LOD.VertexBuffers.PositionVertexBuffer, LOD.VertexBuffers.StaticMeshVertexBuffer);
				TriIndex.v1 = GetCollisionVertIndexForMeshVertIndex(Indices[TriIdx +1], MeshToCollisionVertMap, CollisionData->Vertices, CollisionData->UVs, LOD.VertexBuffers.PositionVertexBuffer, LOD.VertexBuffers.StaticMeshVertexBuffer);
				TriIndex.v2 = GetCollisionVertIndexForMeshVertIndex(Indices[TriIdx +2], MeshToCollisionVertMap, CollisionData->Vertices, CollisionData->UVs, LOD.VertexBuffers.PositionVertexBuffer, LOD.VertexBuffers.StaticMeshVertexBuffer);

				CollisionData->Indices.Add(TriIndex);
				CollisionData->MaterialIndices.Add(Section.MaterialIndex);
			}
		}
	}
	CollisionData->bFlipNormals = true;

#if WITH_EDITORONLY_DATA
	}
#endif
	// We only have a valid TriMesh if the CollisionData has vertices AND indices. For meshes with disabled section collision, it
	// can happen that the indices will be empty, in which case we do not want to consider that as valid trimesh data
	return CollisionData->Vertices.Num() > 0 && CollisionData->Indices.Num() > 0;
}

bool FStaticMeshEngineData::PollAsyncPhysicsTriMeshDataCheckComplex(bool InUseAllTriData, bool bInCheckComplexCollisionMesh) const
{
	const UStaticMesh& Mesh = GetOwner();
#if WITH_EDITORONLY_DATA
	if(Mesh.ComplexCollisionMesh && Mesh.ComplexCollisionMesh != &Mesh && bInCheckComplexCollisionMesh)
	{
		// Match GetPhysicsTriMeshDataCheck recursion limits on complex mesh to avoid loops
		return Mesh.ComplexCollisionMesh->GetPartial<FStaticMeshEngineData>().PollAsyncPhysicsTriMeshDataCheckComplex(InUseAllTriData, false);
	}
#endif
	return !Mesh.IsCompiling();
}

bool FStaticMeshEngineData::ContainsPhysicsTriMeshData(bool bInUseAllTriData) const
{
	bool bInCheckComplexCollisionMesh = true;
	return ContainsPhysicsTriMeshDataCheckComplex(bInUseAllTriData, bInCheckComplexCollisionMesh);
}

bool FStaticMeshEngineData::GetTriMeshSizeEstimates(struct FTriMeshCollisionDataEstimates& OutTriMeshEstimates, bool bInUseAllTriData) const
{
	const UStaticMesh& Mesh = GetOwner();
#if WITH_EDITORONLY_DATA
	if (Mesh.ComplexCollisionMesh && Mesh.ComplexCollisionMesh != &Mesh)
	{
		Mesh.ComplexCollisionMesh->ConditionalPostLoad();
		return Mesh.ComplexCollisionMesh->GetPartial<FStaticMeshEngineData>().GetTriMeshSizeEstimates(OutTriMeshEstimates, bInUseAllTriData);
	}
#endif // #if WITH_EDITORONLY_DATA

	if (Mesh.GetRenderData() == nullptr || Mesh.GetRenderData()->LODResources.Num() == 0)
	{
		return false;
	}

	// Get the LOD level to use for collision
	// Always use 0 if asking for 'all tri data'
	const int32 UseLODIndex = bInUseAllTriData ? 0 : FMath::Clamp(Mesh.LODForCollision, 0, Mesh.GetRenderData()->LODResources.Num() - 1);

	const FStaticMeshLODResources& LOD = Mesh.GetRenderData()->LODResources[UseLODIndex];

	OutTriMeshEstimates.VerticeCount = 0;

	for (int32 SectionIndex = 0; SectionIndex < LOD.Sections.Num(); ++SectionIndex)
	{
		const FStaticMeshSection& Section = LOD.Sections[SectionIndex];

		if (bInUseAllTriData || SectionHasCollisionEnabled(Section, UseLODIndex, SectionIndex))
		{
			OutTriMeshEstimates.VerticeCount += Section.NumTriangles * 3;
		}
	}

	return true;
}

bool FStaticMeshEngineData::ContainsPhysicsTriMeshDataCheckComplex(bool bInUseAllTriData, bool bInCheckComplexCollisionMesh) const
{
	const UStaticMesh& Mesh = GetOwner();
#if WITH_EDITORONLY_DATA
	if (Mesh.ComplexCollisionMesh && Mesh.ComplexCollisionMesh != &Mesh && bInCheckComplexCollisionMesh)
	{
		Mesh.ComplexCollisionMesh->ConditionalPostLoad();
		return Mesh.ComplexCollisionMesh->GetPartial<FStaticMeshEngineData>().ContainsPhysicsTriMeshDataCheckComplex(bInUseAllTriData, false); // One level of recursion
	}
#endif // #if WITH_EDITORONLY_DATA

#if WITH_EDITORONLY_DATA
	// if we're a cooked cooker, just use the canned data. GetRenderData waits for an async build, which replaces it along with the render data.
	if (UNLIKELY(Mesh.GetRenderData() && CollisionDataForCookedCooker))
	{
		return !CollisionDataForCookedCooker->Vertices.IsEmpty();
	}
#endif // #if !WITH_EDITORONLY_DATA

	if(Mesh.GetRenderData() == nullptr || Mesh.GetRenderData()->LODResources.Num() == 0)
	{
		return false;
	}

	// Get the LOD level to use for collision
	// Always use 0 if asking for 'all tri data'
	const int32 UseLODIndex = bInUseAllTriData ? 0 : FMath::Clamp(Mesh.LODForCollision, 0, Mesh.GetRenderData()->LODResources.Num() - 1);

	const FStaticMeshLODResources& LOD = Mesh.GetRenderData()->LODResources[UseLODIndex];
	if (LOD.VertexBuffers.PositionVertexBuffer.GetNumVertices() > 0)
	{
		for (int32 SectionIndex = 0; SectionIndex < LOD.Sections.Num(); ++SectionIndex)
		{
			const FStaticMeshSection& Section = LOD.Sections[SectionIndex];
			if (Section.NumTriangles == 0)
			{
				continue;
			}

			if (bInUseAllTriData || SectionHasCollisionEnabled(Section, UseLODIndex, SectionIndex))
			{
				return true;
			}
		}
	}
	return false;
}

bool FStaticMeshEngineData::SectionHasCollisionEnabled(const FStaticMeshSection& Section, int32 LODIndex, int32 SectionIndex) const
{
#if WITH_EDITORONLY_DATA
	// we can only use GetSectionInfoMap() in WITH_EDITORONLY_DATA mode
	return GetOwner().GetSectionInfoMap().Get(LODIndex, SectionIndex).bEnableCollision;
#else // #if WITH_EDITORONLY_DATA
	return Section.bEnableCollision;
#endif // #if !WITH_EDITORONLY_DATA
}

bool FStaticMeshEngineData::PollAsyncPhysicsTriMeshData(bool InUseAllTriData) const
{
	bool bInCheckComplexCollisionMesh = true;
	return PollAsyncPhysicsTriMeshDataCheckComplex(InUseAllTriData, bInCheckComplexCollisionMesh);
}

void FStaticMeshEngineData::GetMeshId(FString& OutMeshId)
{
#if WITH_EDITORONLY_DATA
	OutMeshId.Reset();
#if WITH_EDITOR
	UStaticMesh& Mesh = GetOwner();
	if (Mesh.ComplexCollisionMesh && Mesh.ComplexCollisionMesh->GetRenderData())
	{
		OutMeshId = Mesh.ComplexCollisionMesh->GetPartial<FStaticMeshBuildEvents>().GetRenderDataDerivedDataKey();
	}
	if (Mesh.GetRenderData())
	{
		OutMeshId.Append(Mesh.GetPartial<FStaticMeshBuildEvents>().GetRenderDataDerivedDataKey());
	}
#endif
#endif
}

void FStaticMeshEngineData::SerializeExtension(FArchive& Ar, EStaticMeshSerializePoint Point)
{
	switch (Point)
	{
	case EStaticMeshSerializePoint::Asset:
	{
		UBodySetup* LocalBodySetup = GetBodySetup();
		Ar << LocalBodySetup;
		SetBodySetup(LocalBodySetup);

		if (Ar.UEVer() >= VER_UE4_STATIC_MESH_STORE_NAV_COLLISION)
		{
			UNavCollisionBase* LocalNavCollision = GetNavCollision();
			Ar << LocalNavCollision;
			SetNavCollision(LocalNavCollision);

#if WITH_EDITOR
			if ((GetBodySetup() != nullptr) &&
				GetOwner().bHasNavigationData &&
				(GetNavCollision() == nullptr))
			{
				if (Ar.IsPersistent() && Ar.IsLoading() && (Ar.GetDebugSerializationFlags() & DSF_EnableCookerWarnings))
				{
					UE_LOGF(LogStaticMesh, Warning, "Serialized NavCollision but it was null (%ls) NavCollision will be created dynamicaly at cook time.  Please resave package %ls.", *GetOwner().GetName(), *GetOwner().GetOutermost()->GetPathName());
				}
			}
#endif
		}
#if WITH_EDITOR
		else if (GetOwner().bHasNavigationData && GetBodySetup() && (Ar.GetDebugSerializationFlags() & DSF_EnableCookerWarnings))
		{
			UE_LOGF(LogStaticMesh, Warning, "This StaticMeshes (%ls) NavCollision will be created dynamicaly at cook time.  Please resave %ls.", *GetOwner().GetName(), *GetOwner().GetOutermost()->GetPathName())
		}
#endif

		if (Ar.IsLoading() && Ar.CustomVer(FFrameworkObjectVersion::GUID) < FFrameworkObjectVersion::UseBodySetupCollisionProfile && GetBodySetup())
		{
			GetBodySetup()->DefaultInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		}

		if (Ar.IsCountingMemory())
		{
			// Include collision as part of memory used
			if (GetBodySetup())
			{
				GetBodySetup()->Serialize(Ar);
			}

			if (GetNavCollision())
			{
				GetNavCollision()->Serialize(Ar);
			}
		}
		break;
	}

	case EStaticMeshSerializePoint::CookedPlatformData:
	{
#if WITH_EDITORONLY_DATA
		if (Ar.IsSaving())
		{
			FTriMeshCollisionData CollisionData;
			if (ContainsPhysicsTriMeshData(true))
			{
				GetPhysicsTriMeshData(&CollisionData, true);
			}
			Ar << CollisionData;
		}
		else
		{
			TUniquePtr<FTriMeshCollisionData> CollisionData = MakeUnique<FTriMeshCollisionData>();
			Ar << *CollisionData;
			SetCollisionDataForCookedCooker(MoveTemp(CollisionData));
		}
#endif
		break;
	}
	}
}

void FStaticMeshEngineData::Serialize(FArchive& Ar)
{
#if WITH_EDITORONLY_DATA
	if (Ar.IsLoading() && !Ar.IsTransacting())
	{
		CollisionDataForCookedCooker.Reset();
	}
#endif
}

void FStaticMeshEngineData::PostLoad()
{
#if WITH_EDITOR
	// The editor build's post load created the objects before its async step, which owns them until it finishes: reading them here
	// would wait for it.
	if (GetOwner().IsCompiling())
	{
		return;
	}
#endif
	CreateCollisionObjects();
}

#if WITH_EDITOR
void FStaticMeshEngineData::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	if (PropertyChangedEvent.GetPropertyName() == UStaticMesh::GetStaticMaterialsName())
	{
		if (UBodySetup* MeshBodySetup = GetBodySetup())
		{
			MeshBodySetup->CreatePhysicsMeshes();
		}
	}
}
#endif

void FStaticMeshEngineData::CreateCollisionObjects()
{
	UStaticMesh& Mesh = GetOwner();

	// We want to always have a BodySetup, its used for per-poly collision as well
	if (GetBodySetup() == nullptr)
	{
		CreateBodySetup();
	}

	if (Mesh.bHasNavigationData && GetBodySetup() != nullptr)
	{
		if (GetNavCollision() == nullptr)
		{
			SetNavCollision(UNavCollisionBase::ConstructNew(Mesh));
		}
	}
}

void FStaticMeshEngineData::OnBuiltFromMeshDescriptions(const FStaticMeshBuildMeshDescriptionsParams& Params, bool bHadRenderResources)
{
	UStaticMesh& Mesh = GetOwner();

#if WITH_EDITOR
	if (Params.bFastBuild)
#endif
	{
		// Set up physics-related data
		CreateBodySetup();
		check(GetBodySetup());
		GetBodySetup()->InvalidatePhysicsData();

		if (Params.bBuildSimpleCollision)
		{
			FKBoxElem BoxElem;
			BoxElem.Center = Mesh.GetRenderData()->Bounds.Origin;
			BoxElem.X = Mesh.GetRenderData()->Bounds.BoxExtent.X * 2.0f;
			BoxElem.Y = Mesh.GetRenderData()->Bounds.BoxExtent.Y * 2.0f;
			BoxElem.Z = Mesh.GetRenderData()->Bounds.BoxExtent.Z * 2.0f;
			GetBodySetup()->AggGeom.BoxElems.Add(BoxElem);
			GetBodySetup()->CreatePhysicsMeshes();
		}
	}

	if (!bHadRenderResources)
	{
		return;
	}

	for (FThreadSafeObjectIterator Iter(UStaticMeshComponent::StaticClass()); Iter; ++Iter)
	{
		UStaticMeshComponent* StaticMeshComponent = Cast<UStaticMeshComponent>(*Iter);
		if (StaticMeshComponent->GetStaticMesh() == &Mesh)
		{
			// it needs to recreate IF it already has been created
			if (StaticMeshComponent->IsPhysicsStateCreated())
			{
				StaticMeshComponent->RecreatePhysicsState();
			}
		}
	}
}

#if WITH_EDITORONLY_DATA
void FStaticMeshEngineData::OnRenderDataReplaced()
{
	CollisionDataForCookedCooker.Reset();
}
#endif

// The physics and navigation members.

void FStaticMeshEngineData::CreateBodySetup()
{
	if (GetBodySetup() == nullptr)
	{
		UStaticMesh& Mesh = GetOwner();
		UBodySetup* NewBodySetup = nullptr;
		{
			FGCScopeGuard Scope;
			NewBodySetup = NewObject<UBodySetup>(&Mesh);
		}
		NewBodySetup->DefaultInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		NewBodySetup->bSupportUVsAndFaceRemap = Mesh.bSupportPhysicalMaterialMasks;
		SetBodySetup(NewBodySetup);
	}
}

void FStaticMeshEngineData::CreateNavCollision(const bool bIsUpdate)
{
	UStaticMesh& Mesh = GetOwner();
	if (Mesh.bHasNavigationData && GetBodySetup() != nullptr)
	{
		if (GetNavCollision() == nullptr)
		{
			UNavCollisionBase* NewNavCollisionBase = nullptr;
			{
				FGCScopeGuard Scope;
				NewNavCollisionBase = UNavCollisionBase::ConstructNew(Mesh);
			}
			SetNavCollision(NewNavCollisionBase);
		}

		if (GetNavCollision())
		{
#if WITH_EDITOR
			if (bIsUpdate)
			{
				GetNavCollision()->InvalidateCollision();
			}
#endif // WITH_EDITOR

			// Physics meshes need to be ready to gather the collision in Setup().
			GetBodySetup()->CreatePhysicsMeshes();
			GetNavCollision()->Setup(GetBodySetup());
		}
	}
	else
	{
		SetNavCollision(nullptr);
	}
}

void FStaticMeshEngineData::RecreateNavCollision()
{
	SetNavCollision(nullptr);
	CreateNavCollision();
}

FBox FStaticMeshEngineData::GetNavigationBounds(const FTransform& LocalToWorld) const
{
	FBox NavBounds = GetOwner().GetBounds().GetBox();
	if (const UNavCollisionBase* NavCol = GetNavCollision())
	{
		const FBox NavCollisionBounds = NavCol->GetBounds();
		if (NavCollisionBounds.IsValid)
		{
			NavBounds = NavCollisionBounds;
		}
	}
	return NavBounds.TransformBy(LocalToWorld);
}

bool FStaticMeshEngineData::IsNavigationRelevant() const
{
	return GetOwner().bHasNavigationData;
}

void FStaticMeshEngineData::MarkAsNotHavingNavigationData()
{
	GetOwner().bHasNavigationData = false;
	SetNavCollision(nullptr);
}

#if WITH_EDITOR
void FStaticMeshEngineData::BroadcastNavCollisionChange()
{
	if (FNavigationSystem::WantsComponentChangeNotifies())
	{
		const UStaticMesh& Mesh = GetOwner();
		for (FThreadSafeObjectIterator Iter(UStaticMeshComponent::StaticClass()); Iter; ++Iter)
		{
			UStaticMeshComponent* StaticMeshComponent = Cast<UStaticMeshComponent>(*Iter);
			if (StaticMeshComponent->GetStaticMesh() == &Mesh)
			{
				StaticMeshComponent->bNavigationRelevant = StaticMeshComponent->IsNavigationRelevant();
				FNavigationSystem::UpdateComponentData(*StaticMeshComponent);
			}
		}
	}
}
#endif

// Static: processes the specified static mesh for light map UV problems.
void FStaticMeshEngineData::CheckLightMapUVs(UStaticMesh* InStaticMesh, TArray<FString>& InOutAssetsWithMissingUVSets, TArray<FString>& InOutAssetsWithBadUVSets, TArray<FString>& InOutAssetsWithValidUVSets, bool bInVerbose)
{
	if (!IsStaticLightingAllowed())
	{
		// We do not need to check for lightmap UV problems when we do not allow static lighting
		return;
	}

	struct FLocal
	{
		/**
		 * Checks to see if a point overlaps a triangle
		 *
		 * @param	P	Point
		 * @param	A	First triangle vertex
		 * @param	B	Second triangle vertex
		 * @param	C	Third triangle vertex
		 *
		 * @return	true if the point overlaps the triangle
		 */
		bool IsPointInTriangle( const FVector& P, const FVector& A, const FVector& B, const FVector& C, const float Epsilon )
		{
			struct
			{
				bool SameSide( const FVector& P1, const FVector& P2, const FVector& InA, const FVector& InB, const float InEpsilon )
				{
					const FVector Cross1((InB - InA) ^ (P1 - InA));
					const FVector Cross2((InB - InA) ^ (P2 - InA));
					return (Cross1 | Cross2) >= -InEpsilon;
				}
			} Local;

			return ( Local.SameSide( P, A, B, C, Epsilon ) &&
					 Local.SameSide( P, B, A, C, Epsilon ) &&
					 Local.SameSide( P, C, A, B, Epsilon ) );
		}
		
		/**
		 * Checks to see if a point overlaps a triangle
		 *
		 * @param	P	Point
		 * @param	Triangle	triangle vertices
		 *
		 * @return	true if the point overlaps the triangle
		 */
		bool IsPointInTriangle(const FVector2D & P, const FVector2D (&Triangle)[3])
		{
			// Bias toward non-overlapping so sliver triangles won't overlap their adjoined neighbors
			const float TestEpsilon = -0.001f;
			// Test for overlap
			if( IsPointInTriangle(
				FVector( P, 0.0f ),
				FVector( Triangle[0], 0.0f ),
				FVector( Triangle[1], 0.0f ),
				FVector( Triangle[2], 0.0f ),
				TestEpsilon ) )
			{
				return true;
			}
			return false;
		}

		/**
		 * Checks for UVs outside of a 0.0 to 1.0 range.
		 *
		 * @param	TriangleUVs	a referenced array of 3 UV coordinates.
		 *
		 * @return	true if UVs are <0.0 or >1.0
		 */
		bool AreUVsOutOfRange(const FVector2D (&TriangleUVs)[3])
		{
			// Test for UVs outside of the 0.0 to 1.0 range (wrapped/clamped)
			for(int32 UVIndex = 0; UVIndex < 3; UVIndex++)
			{
				const FVector2D& CurVertUV = TriangleUVs[UVIndex];
				const float TestEpsilon = 0.001f;
				for( int32 CurDimIndex = 0; CurDimIndex < 2; ++CurDimIndex )
				{
					if( CurVertUV[ CurDimIndex ] < ( 0.0f - TestEpsilon ) || CurVertUV[ CurDimIndex ] > ( 1.0f + TestEpsilon ) )
					{
						return true;
					}
				}
			}
			return false;
		}

		/**
		 * Fills an array with 3 UV coordinates for a specified triangle from a FStaticMeshLODResources object.
		 *
		 * @param	MeshLOD	Source mesh.
		 * @param	TriangleIndex	triangle to get UV data from
		 * @param	UVChannel UV channel to extract
		 * @param	TriangleUVsOUT an array which is filled with the UV data
		 */
		void GetTriangleUVs( const FStaticMeshLODResources& MeshLOD, const int32 TriangleIndex, const int32 UVChannel, FVector2D (&TriangleUVsOUT)[3])
		{
			check( TriangleIndex < MeshLOD.GetNumTriangles());
			
			FIndexArrayView Indices = MeshLOD.IndexBuffer.GetArrayView();
			const int32 StartIndex = TriangleIndex*3;			
			const uint32 VertexIndices[] = {Indices[StartIndex + 0], Indices[StartIndex + 1], Indices[StartIndex + 2]};
			for(int i = 0; i<3;i++)
			{
				TriangleUVsOUT[i] = FVector2D(MeshLOD.VertexBuffers.StaticMeshVertexBuffer.GetVertexUV(VertexIndices[i], UVChannel));		
			}
		}

		enum UVCheckResult { UVCheck_Missing, UVCheck_Bad, UVCheck_OK, UVCheck_NoTriangles};
		/**
		 * Performs a UV check on a specific LOD from a UStaticMesh.
		 *
		 * @param	MeshLOD	a referenced array of 3 UV coordinates.
		 * @param	LightMapCoordinateIndex The UV channel containing the light map UVs.
		 * @param	OverlappingLightMapUVTriangleCountOUT Filled with the number of triangles that overlap one another.
		 * @param	OutOfBoundsTriangleCountOUT Filled with the number of triangles whose UVs are out of 0..1 range.
		 * @return	UVCheckResult UVCheck_Missing: light map UV channel does not exist in the data. UVCheck_Bad: one or more triangles break UV mapping rules. UVCheck_NoTriangle: The specified mesh has no triangles. UVCheck_OK: no problems were found.
		 */
		UVCheckResult CheckLODLightMapUVs( const FStaticMeshLODResources& MeshLOD, const int32 InLightMapCoordinateIndex, int32& OverlappingLightMapUVTriangleCountOUT, int32& OutOfBoundsTriangleCountOUT)
		{
			const int32 TriangleCount = MeshLOD.GetNumTriangles();
			if(TriangleCount==0)
			{
				return UVCheck_NoTriangles;
			}
			OverlappingLightMapUVTriangleCountOUT = 0;
			OutOfBoundsTriangleCountOUT = 0;

			TArray< int32 > TriangleOverlapCounts;
			TriangleOverlapCounts.AddZeroed( TriangleCount );

			if (InLightMapCoordinateIndex >= MeshLOD.GetNumTexCoords())
			{
				return UVCheck_Missing;
			}

			for(int32 CurTri = 0; CurTri<TriangleCount;CurTri++)
			{
				FVector2D CurTriangleUVs[3];
				GetTriangleUVs(MeshLOD, CurTri, InLightMapCoordinateIndex, CurTriangleUVs);
				FVector2D CurTriangleUVCentroid = ( CurTriangleUVs[0] + CurTriangleUVs[1] + CurTriangleUVs[2] ) / 3.0f;
		
				if( AreUVsOutOfRange(CurTriangleUVs) )
				{
					++OutOfBoundsTriangleCountOUT;
				}

				if(TriangleOverlapCounts[CurTri] != 0)
				{
					continue;
				}
				for(int32 OtherTri = CurTri+1; OtherTri<TriangleCount;OtherTri++)
				{
					if(TriangleOverlapCounts[OtherTri] != 0)
					{
						continue;
					}

					FVector2D OtherTriangleUVs[3];
					GetTriangleUVs(MeshLOD, OtherTri, InLightMapCoordinateIndex, OtherTriangleUVs);
					FVector2D OtherTriangleUVCentroid = ( OtherTriangleUVs[0] + OtherTriangleUVs[1] + OtherTriangleUVs[2] ) / 3.0f;

					bool result1 = IsPointInTriangle(CurTriangleUVCentroid, OtherTriangleUVs );
					bool result2 = IsPointInTriangle(OtherTriangleUVCentroid, CurTriangleUVs );

					if( result1 || result2)
					{
						++OverlappingLightMapUVTriangleCountOUT;
						++TriangleOverlapCounts[ CurTri ];
						++OverlappingLightMapUVTriangleCountOUT;
						++TriangleOverlapCounts[ OtherTri ];
					}
				}
			}

			return (OutOfBoundsTriangleCountOUT != 0 || OverlappingLightMapUVTriangleCountOUT !=0 ) ? UVCheck_Bad : UVCheck_OK;
		}
	} Local;

	check( InStaticMesh != NULL );
	const FStaticMeshEngineData& EngineData = InStaticMesh->GetPartial<FStaticMeshEngineData>();

	TArray< int32 > TriangleOverlapCounts;

	const int32 NumLods = InStaticMesh->GetNumLODs();
	for( int32 CurLODModelIndex = 0; CurLODModelIndex < NumLods; ++CurLODModelIndex )
	{
		const FStaticMeshLODResources& RenderData = InStaticMesh->GetRenderData()->LODResources[CurLODModelIndex];
		int32 LightMapTextureCoordinateIndex = EngineData.GetLightMapCoordinateIndex();

		// We expect the light map texture coordinate to be greater than zero, as the first UV set
		// should never really be used for light maps, unless this mesh was exported as a light mapped uv set.
		if( LightMapTextureCoordinateIndex <= 0 && RenderData.GetNumTexCoords() > 1 )
		{	
			LightMapTextureCoordinateIndex = 1;
		}

		int32 OverlappingLightMapUVTriangleCount = 0;
		int32 OutOfBoundsTriangleCount = 0;

		const FLocal::UVCheckResult result = Local.CheckLODLightMapUVs( RenderData, LightMapTextureCoordinateIndex, OverlappingLightMapUVTriangleCount, OutOfBoundsTriangleCount);
		switch(result)
		{
			case FLocal::UVCheck_OK:
				InOutAssetsWithValidUVSets.Add( InStaticMesh->GetFullName() );
			break;
			case FLocal::UVCheck_Bad:
				InOutAssetsWithBadUVSets.Add( InStaticMesh->GetFullName() );
			break;
			case FLocal::UVCheck_Missing:
				InOutAssetsWithMissingUVSets.Add( InStaticMesh->GetFullName() );
			break;
			default:
			break;
		}

		if(bInVerbose == true)
		{
			switch(result)
			{
				case FLocal::UVCheck_OK:
					UE_LOGF(LogStaticMesh, Log, "[%ls, LOD %i] light map UVs OK", *InStaticMesh->GetName(), CurLODModelIndex );
					break;
				case FLocal::UVCheck_Bad:
					if( OverlappingLightMapUVTriangleCount > 0 )
					{
						UE_LOGF(LogStaticMesh, Warning, "[%ls, LOD %i] %i triangles with overlapping UVs (of %i) (UV set %i)", *InStaticMesh->GetName(), CurLODModelIndex, OverlappingLightMapUVTriangleCount, RenderData.GetNumTriangles(), LightMapTextureCoordinateIndex );
					}
					if( OutOfBoundsTriangleCount > 0 )
					{
						UE_LOGF(LogStaticMesh, Warning, "[%ls, LOD %i] %i triangles with out-of-bound UVs (of %i) (UV set %i)", *InStaticMesh->GetName(), CurLODModelIndex, OutOfBoundsTriangleCount, RenderData.GetNumTriangles(), LightMapTextureCoordinateIndex );
					}
					break;
				case FLocal::UVCheck_Missing:
					UE_LOGF(LogStaticMesh, Warning, "[%ls, LOD %i] missing light map UVs (Res %i, CoordIndex %i)", *InStaticMesh->GetName(), CurLODModelIndex, EngineData.GetLightMapResolution(), EngineData.GetLightMapCoordinateIndex() );
					break;
				case FLocal::UVCheck_NoTriangles:
					UE_LOGF(LogStaticMesh, Warning, "[%ls, LOD %i] doesn't have any triangles", *InStaticMesh->GetName(), CurLODModelIndex );
					break;
				default:
					break;
			}
		}
	}
}

// UStaticMesh's physics and navigation members forward to the partial's.

void UStaticMesh::CreateBodySetup()
{
	GetPartial<FStaticMeshEngineData>().CreateBodySetup();
}

void UStaticMesh::CreateNavCollision(const bool bIsUpdate)
{
	GetPartial<FStaticMeshEngineData>().CreateNavCollision(bIsUpdate);
}

void UStaticMesh::RecreateNavCollision()
{
	GetPartial<FStaticMeshEngineData>().RecreateNavCollision();
}

FBox UStaticMesh::GetNavigationBounds(const FTransform& LocalToWorld) const
{
	return GetPartial<FStaticMeshEngineData>().GetNavigationBounds(LocalToWorld);
}

void UStaticMesh::MarkAsNotHavingNavigationData()
{
	GetPartial<FStaticMeshEngineData>().MarkAsNotHavingNavigationData();
}

#if WITH_EDITOR
void UStaticMesh::BroadcastNavCollisionChange()
{
	GetPartial<FStaticMeshEngineData>().BroadcastNavCollisionChange();
}
#endif
