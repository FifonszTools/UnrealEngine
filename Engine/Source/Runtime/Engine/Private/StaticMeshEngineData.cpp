// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEngineData.h"

#include "AI/Navigation/NavCollisionBase.h"
#include "DistanceFieldAtlas.h"
#include "Engine/CollisionProfile.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "RenderAssetsLogs.h"
#include "Serialization/Archive.h"
#include "StaticMeshResources.h"
#include "StripDataFlags.h"
#include "UObject/DebugSerializationFlags.h"
#include "UObject/EditorObjectVersion.h"
#include "UObject/FrameworkObjectVersion.h"
#include "UObject/ObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/RenderingObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"

#if WITH_EDITOR
#include "StaticMeshBuild/StaticMeshBuildEvents.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEngineData)

void FStaticMeshEngineData::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	const UStaticMesh& Mesh = GetOwner();
	UBodySetup* MeshBodySetup = Mesh.GetBodySetup();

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

void FStaticMeshEngineData::Serialize(FArchive& Ar)
{
	UStaticMesh& Mesh = GetOwner();
#if WITH_EDITORONLY_DATA
	// The owner reads or writes its strip flags before it forwards here. Taking them tells the owner that this ran. Only UStaticMesh::Serialize
	// may call this: without the flags the editor-only part of the stream can't be read or written, and skipping it would corrupt the stream.
	check(Mesh.SerializeStripFlags);
	const FStripDataFlags& StripFlags = *Mesh.SerializeStripFlags;
	Mesh.SerializeStripFlags = nullptr;
#endif

	UBodySetup* LocalBodySetup = Mesh.GetBodySetup();
	Ar << LocalBodySetup;
	Mesh.SetBodySetup(LocalBodySetup);

	if (Ar.UEVer() >= VER_UE4_STATIC_MESH_STORE_NAV_COLLISION)
	{
		UNavCollisionBase* LocalNavCollision = Mesh.GetNavCollision();
		Ar << LocalNavCollision;
		Mesh.SetNavCollision(LocalNavCollision);

#if WITH_EDITOR
		if ((Mesh.GetBodySetup() != nullptr) &&
			Mesh.bHasNavigationData &&
			(Mesh.GetNavCollision() == nullptr))
		{
			if (Ar.IsPersistent() && Ar.IsLoading() && (Ar.GetDebugSerializationFlags() & DSF_EnableCookerWarnings))
			{
				UE_LOGF(LogStaticMesh, Warning, "Serialized NavCollision but it was null (%ls) NavCollision will be created dynamicaly at cook time.  Please resave package %ls.", *Mesh.GetName(), *Mesh.GetOutermost()->GetPathName());
			}
		}
#endif
	}
#if WITH_EDITOR
	else if (Mesh.bHasNavigationData && Mesh.GetBodySetup() && (Ar.GetDebugSerializationFlags() & DSF_EnableCookerWarnings))
	{
		UE_LOGF(LogStaticMesh, Warning, "This StaticMeshes (%ls) NavCollision will be created dynamicaly at cook time.  Please resave %ls.", *Mesh.GetName(), *Mesh.GetOutermost()->GetPathName())
	}
#endif

	if(Ar.IsLoading() && Ar.CustomVer(FFrameworkObjectVersion::GUID) < FFrameworkObjectVersion::UseBodySetupCollisionProfile && Mesh.GetBodySetup())
	{
		Mesh.GetBodySetup()->DefaultInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
	}

#if WITH_EDITORONLY_DATA
	if( !StripFlags.IsEditorDataStripped() && Ar.IsLoading() )
	{
		if ( Ar.UEVer() < VER_UE4_DEPRECATED_STATIC_MESH_THUMBNAIL_PROPERTIES_REMOVED )
		{
			FRotator DummyThumbnailAngle;
			float DummyThumbnailDistance;
			Ar << DummyThumbnailAngle;
			Ar << DummyThumbnailDistance;
		}

		if (Ar.CustomVer(FRenderingObjectVersion::GUID) < FRenderingObjectVersion::DeprecatedHighResSourceMesh)
		{
			FString Deprecated_HighResSourceMeshName;
			uint32 Deprecated_HighResSourceMeshCRC;

			Ar << Deprecated_HighResSourceMeshName;
			Ar << Deprecated_HighResSourceMeshCRC;
		}
	}
#endif // #if WITH_EDITORONLY_DATA

	if( Ar.IsCountingMemory() )
	{
		// Include collision as part of memory used
		if (Mesh.GetBodySetup())
		{
			Mesh.GetBodySetup()->Serialize( Ar );
		}

		if ( Mesh.GetNavCollision() )
		{
			Mesh.GetNavCollision()->Serialize( Ar );
		}

		//TODO: Count these members when calculating memory used
		//Ar << ReleaseResourcesFence;
	}

	FGuid LocalLightingGuid = Mesh.GetLightingGuid();
	Ar << LocalLightingGuid;
	Mesh.SetLightingGuid(LocalLightingGuid);
	Ar << Mesh.Sockets;

#if WITH_EDITOR
	if (!StripFlags.IsEditorDataStripped())
	{
		const bool bIsSavingPackage = Ar.GetSavePackageData() != nullptr && !Ar.IsCooking();
		for (int32 i = 0; i < Mesh.GetNumSourceModels(); ++i)
		{
			FStaticMeshSourceModel& SrcModel = Mesh.GetSourceModel(i);

			// A null or garbage bulk data object is not exported, so the mesh would be saved without its mesh description and fail to
			// build when it is next loaded. Catch it here, in the session that produced the bad state.
			ensureMsgf(!bIsSavingPackage || IsValid(SrcModel.StaticMeshDescriptionBulkData),
				TEXT("Saving %s with invalid mesh description bulk data for LOD %d"), *Mesh.GetPathName(), i);

			SrcModel.SerializeBulkData(Ar, &Mesh);

			// Automatically detect assets saved before CL 16135278 which changed F16 to RTNE
			//	set them to bUseBackwardsCompatibleF16TruncUVs
			if ( Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::DirLightsAreAtmosphereLightsByDefault)
			{
				SrcModel.BuildSettings.bUseBackwardsCompatibleF16TruncUVs = true;
			}
		}

		if (Ar.CustomVer(FEditorObjectVersion::GUID) < FEditorObjectVersion::UPropertryForMeshSection)
		{
			Mesh.GetSectionInfoMap().Serialize(Ar);
		}

		// Need to set a flag rather than do conversion in place as RenderData is not
		// created until postload and it is needed for bounding information
		Mesh.SetRequiresLODDistanceConversion(Ar.UEVer() < VER_UE4_STATIC_MESH_SCREEN_SIZE_LODS);
		Mesh.SetRequiresLODScreenSizeConversion(Ar.CustomVer(FFrameworkObjectVersion::GUID) < FFrameworkObjectVersion::LODsUseResolutionIndependentScreenSize);
	}
#endif // #if WITH_EDITOR
}

// UStaticMesh's accessors of the members that are in this partial. They wait for the async build to release the member, as they did when
// the members were UStaticMesh's.

int32 UStaticMesh::GetLightMapResolution() const
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapResolution);
	return GetPartial<FStaticMeshEngineData>().LightMapResolution;
}

void UStaticMesh::SetLightMapResolution(int32 InLightMapResolution)
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapResolution);
	GetPartial<FStaticMeshEngineData>().LightMapResolution = InLightMapResolution;
}

FName UStaticMesh::GetLightMapResolutionName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, LightMapResolution);
}

int32 UStaticMesh::GetLightMapCoordinateIndex() const
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapCoordinateIndex);
	return GetPartial<FStaticMeshEngineData>().LightMapCoordinateIndex;
}

void UStaticMesh::SetLightMapCoordinateIndex(int32 InLightMapCoordinateIndex)
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightMapCoordinateIndex);
	GetPartial<FStaticMeshEngineData>().LightMapCoordinateIndex = InLightMapCoordinateIndex;
}

FName UStaticMesh::GetLightMapCoordinateIndexName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, LightMapCoordinateIndex);
}

UBodySetup* UStaticMesh::GetBodySetup() const
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::BodySetup);
	return GetPartial<FStaticMeshEngineData>().BodySetup;
}

void UStaticMesh::SetBodySetup(UBodySetup* InBodySetup)
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::BodySetup);
	GetPartial<FStaticMeshEngineData>().BodySetup = InBodySetup;
}

FName UStaticMesh::GetBodySetupName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEngineData, BodySetup);
}

void UStaticMesh::SetNavCollision(UNavCollisionBase* InNavCollision)
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::NavCollision);
	GetPartial<FStaticMeshEngineData>().NavCollision = InNavCollision;
}

UNavCollisionBase* UStaticMesh::GetNavCollision() const
{
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::NavCollision);
	return GetPartial<FStaticMeshEngineData>().NavCollision;
}

const FGuid& UStaticMesh::GetLightingGuid() const
{
#if WITH_EDITORONLY_DATA
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightingGuid);
	return GetPartial<FStaticMeshEngineData>().LightingGuid;
#else
	static constexpr FGuid NullGuid( 0, 0, 0, 0 );
	return NullGuid;
#endif // WITH_EDITORONLY_DATA
}

void UStaticMesh::SetLightingGuid(const FGuid& InLightingGuid)
{
#if WITH_EDITORONLY_DATA
	WaitUntilAsyncPropertyReleased(EStaticMeshAsyncProperties::LightingGuid);
	GetPartial<FStaticMeshEngineData>().LightingGuid = InLightingGuid;
#endif // WITH_EDITORONLY_DATA
}

#if WITH_EDITORONLY_DATA
bool UStaticMesh::GetCustomizedCollision()
{
	return GetPartial<FStaticMeshEngineData>().bCustomizedCollision;
}

void UStaticMesh::SetCustomizedCollision(bool bInCustomizedCollision)
{
	GetPartial<FStaticMeshEngineData>().bCustomizedCollision = bInCustomizedCollision;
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
