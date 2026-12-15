// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEditorData.h"

#include "EditorFramework/AssetImportData.h"
#include "EditorFramework/ThumbnailInfo.h"
#include "Serialization/Archive.h"
#include "StripDataFlags.h"
#include "UObject/EditorObjectVersion.h"
#include "UObject/FrameworkObjectVersion.h"
#include "UObject/ObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEditorData)

#if WITH_EDITORONLY_DATA

void FStaticMeshEditorData::CreateDefaultSubobjects(const FObjectInitializer& ObjectInitializer)
{
	HiResSourceModel.StaticMeshDescriptionBulkData = ObjectInitializer.CreateDefaultSubobject<UStaticMeshDescriptionBulkData>(&GetOwner(), TEXT("HiResMeshDescription"));
	HiResSourceModel.StaticMeshDescriptionBulkData->SetFlags(RF_Transactional);
}

void FStaticMeshEditorData::DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
{
	OutConstructClasses.Add(FTopLevelAssetPath(UStaticMeshDescriptionBulkData::StaticClass()));
}

void FStaticMeshEditorData::Serialize(FArchive& Ar)
{
	UStaticMesh& Mesh = GetOwner();

	// The owner reads or writes its strip flags before it forwards here. Taking them tells the owner that this ran. Only UStaticMesh::Serialize
	// may call this: without the flags the editor-only part of the stream can't be read or written, and skipping it would corrupt the stream.
	check(Mesh.SerializeStripFlags);
#if WITH_EDITOR
	const FStripDataFlags& StripFlags = *Mesh.SerializeStripFlags;
#endif
	Mesh.SerializeStripFlags = nullptr;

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
#endif // WITH_EDITOR
}

// UStaticMesh's accessors of the import data and thumbnail info, which are in this partial. The source model accessors are in
// StaticMesh.cpp, next to the UStaticMesh code that edits the source models.

UAssetImportData* UStaticMesh::GetAssetImportData() const
{
	return GetPartial<FStaticMeshEditorData>().AssetImportData;
}

void UStaticMesh::SetAssetImportData(UAssetImportData* InAssetImportData)
{
	GetPartial<FStaticMeshEditorData>().AssetImportData = InAssetImportData;
}

FName UStaticMesh::GetAssetImportDataMemberName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEditorData, AssetImportData);
}

UThumbnailInfo* UStaticMesh::GetThumbnailInfo() const
{
	return GetPartial<FStaticMeshEditorData>().ThumbnailInfo;
}

void UStaticMesh::SetThumbnailInfo(UThumbnailInfo* InThumbnailInfo)
{
	GetPartial<FStaticMeshEditorData>().ThumbnailInfo = InThumbnailInfo;
}

FName UStaticMesh::GetThumbnailInfoMemberName()
{
	return GET_MEMBER_NAME_CHECKED(FStaticMeshEditorData, ThumbnailInfo);
}

#endif // WITH_EDITORONLY_DATA
