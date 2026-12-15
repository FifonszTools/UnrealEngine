// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEditorData.h"

#include "EditorFramework/AssetImportData.h"
#include "EditorFramework/ThumbnailInfo.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEditorData)

#if WITH_EDITORONLY_DATA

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
