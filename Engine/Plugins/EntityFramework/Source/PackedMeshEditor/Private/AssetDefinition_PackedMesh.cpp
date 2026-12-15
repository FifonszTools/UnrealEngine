// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetDefinition_PackedMesh.h"

#include "AssetRegistry/AssetData.h"
#include "Misc/CString.h"
#include "PackedMesh.h"
#include "UObject/SoftObjectPath.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetDefinition_PackedMesh)

#define LOCTEXT_NAMESPACE "AssetTypeActions"

FText UAssetDefinition_PackedMesh::GetAssetDisplayName() const
{
	return LOCTEXT("AssetTypeActions_PackedMesh", "Packed Mesh");
}

FText UAssetDefinition_PackedMesh::GetAssetDescription(const FAssetData& AssetData) const
{
	FString OwnerEntityPath;
	const bool bHasOwner = AssetData.GetTagValue(UPackedMesh::OwnerEntityTagName, OwnerEntityPath) && !OwnerEntityPath.IsEmpty();

	FString NumBatches;
	FString NumInstances;
	const bool bHasCounts = AssetData.GetTagValue(UPackedMesh::NumBatchesTagName, NumBatches) && AssetData.GetTagValue(UPackedMesh::NumInstancesTagName, NumInstances);

	if (bHasOwner)
	{
		const FSoftObjectPath OwnerSoftPath(OwnerEntityPath);
		FString OwnerName;
		const FString& SubPath = OwnerSoftPath.GetSubPathString();
		if (!SubPath.IsEmpty())
		{
			int32 LastDotIndex = INDEX_NONE;
			OwnerName = SubPath.FindLastChar(TEXT('.'), LastDotIndex) ? SubPath.Mid(LastDotIndex + 1) : SubPath;
		}
		if (OwnerName.IsEmpty())
		{
			OwnerName = OwnerSoftPath.GetAssetName().IsEmpty() ? OwnerEntityPath : OwnerSoftPath.GetAssetName();
		}
		if (bHasCounts)
		{
			const int32 BatchCount = FCString::Atoi(*NumBatches);
			const int32 InstanceCount = FCString::Atoi(*NumInstances);
			return FText::Format(LOCTEXT("OwnedPackedMeshDescription", "Owned by entity {0} — {1} {1}|plural(one=batch,other=batches), {2} {2}|plural(one=instance,other=instances)"), FText::FromString(OwnerName), FText::AsNumber(BatchCount), FText::AsNumber(InstanceCount));
		}
		return FText::Format(LOCTEXT("OwnedPackedMeshDescriptionNoCounts", "Owned by entity {0}"), FText::FromString(OwnerName));
	}

	if (bHasCounts)
	{
		const int32 BatchCount = FCString::Atoi(*NumBatches);
		const int32 InstanceCount = FCString::Atoi(*NumInstances);
		return FText::Format(LOCTEXT("PackedMeshDescription", "{0} {0}|plural(one=batch,other=batches), {1} {1}|plural(one=instance,other=instances)"), FText::AsNumber(BatchCount), FText::AsNumber(InstanceCount));
	}
	return FText::GetEmpty();
}

FLinearColor UAssetDefinition_PackedMesh::GetAssetColor() const
{
	return FLinearColor(FColor(124, 69, 198));
}

TSoftClassPtr<UObject> UAssetDefinition_PackedMesh::GetAssetClass() const
{
	return UPackedMesh::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_PackedMesh::GetAssetCategories() const
{
	return {};
}

#undef LOCTEXT_NAMESPACE
