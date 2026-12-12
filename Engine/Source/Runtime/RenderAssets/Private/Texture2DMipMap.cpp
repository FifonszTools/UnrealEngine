// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Texture2DMipMap.h"

#include "Engine/Texture.h"

#if WITH_EDITOR
#include "TextureHostPrivate.h"
#endif

#if UE_ENABLE_BULKDATA_PAYLOAD_TAGGING
/**
 * Returns the lowest texture quality level (0-Low -> 3-Epic) that the mip qualifies for given its
 * texture lod group and dimensions and the current cooking target.
 * If nothing matches, the texture lod group does not set qualities or Ar does not cook, then -1 will be returned.
 */
static int32 GetMipTextureQualityLevel(const FArchive& Ar, TextureGroup LodGroup, int32 MipSizeX, int32 MipSizeY)
{
#if WITH_EDITOR
	if (const ITargetPlatform* TargetPlatform = Ar.CookingTarget())
	{
		return GTextureBuildHost->GetMipQualityLevel(*TargetPlatform, LodGroup, MipSizeX, MipSizeY);
	}
#endif // WITH_EDITOR

	return INDEX_NONE;
}
#endif //UE_ENABLE_BULKDATA_PAYLOAD_TAGGING

#if !WITH_EDITORONLY_DATA
static_assert(sizeof(FTexture2DMipMap) <= 80, "FTexture2DMipMap was packed to reduce its memory footprint and fit into an 80 bytes bin of MallocBinned2/3");
#endif

void FTexture2DMipMap::Serialize(FArchive& Ar, UObject* Owner, int32 MipIdx, bool bSerializeMipData)
{
	if (bSerializeMipData)
	{
#if UE_ENABLE_BULKDATA_PAYLOAD_TAGGING
		FBulkDataMetaDataScope TaggedMetaData(Ar);
		if (TaggedMetaData.IsActive())
		{
			const UTexture* Texture = Cast<UTexture>(Owner);

			// Reduce the size of these values to keep within the inline allocator size for the lambda.
			const TEnumAsByte<TextureGroup> LodGroup = Texture ? Texture->LODGroup : TEnumAsByte<TextureGroup>(TEXTUREGROUP_World);
			const int8 QualityLevel = (int8)GetMipTextureQualityLevel(Ar, LodGroup.GetValue(), SizeX, SizeY);

			TaggedMetaData.SetCallback([this, MipIdx, LodGroup, QualityLevel](TArray<FBulkDataMetaDataScope::FMetaData>& MetaData)
				{
					MetaData.Reserve(MetaData.Num() + 6);
					MetaData.Emplace(TEXT("LODGroup"), StaticEnum<TextureGroup>()->GetNameStringByValue(LodGroup.GetValue()));
					MetaData.Emplace(TEXT("MipIdx"), LexToString(MipIdx));
					MetaData.Emplace(TEXT("Quality"), LexToString(QualityLevel));
					MetaData.Emplace(TEXT("Width"), LexToString(SizeX));
					MetaData.Emplace(TEXT("Height"), LexToString(SizeY));
					MetaData.Emplace(TEXT("Depth"), LexToString(SizeZ));
				});
		}
#endif //UE_ENABLE_BULKDATA_PAYLOAD_TAGGING

#if WITH_EDITORONLY_DATA
		BulkData.Serialize(Ar, Owner, MipIdx, false, FileRegionType);
#else
		BulkData.Serialize(Ar, Owner, MipIdx, false);
#endif
	}
	else if (Ar.IsLoading())
	{
		// in case we're deserializing into an existing object, clear out BulkData
		BulkData.RemoveBulkData();
	}

	int32 XSize = this->SizeX;
	int32 YSize = this->SizeY;
	int32 ZSize = this->SizeZ;
	Ar << XSize;
	Ar << YSize;
	Ar << ZSize;
	this->SizeX = XSize;
	this->SizeY = YSize;
	this->SizeZ = ZSize;

#if WITH_EDITORONLY_DATA
	if (!Ar.IsFilterEditorOnly())
	{
		Ar << FileRegionType;
		PRAGMA_DISABLE_DEPRECATION_WARNINGS;
		Ar << bPagedToDerivedData;
		PRAGMA_ENABLE_DEPRECATION_WARNINGS;
	}

	// Streaming mips are saved with a size of 0 because they are stored separately.
	// IsBulkDataLoaded() returns true for this empty bulk data. Remove the empty
	// bulk data to allow unloaded streaming mips to be detected.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS;
	const bool bLocalPagedToDerivedData = bPagedToDerivedData;
	PRAGMA_ENABLE_DEPRECATION_WARNINGS;
	if (BulkData.GetBulkDataSize() == 0 && bLocalPagedToDerivedData)
	{
		BulkData.RemoveBulkData();
	}
#endif // #if WITH_EDITORONLY_DATA
}
