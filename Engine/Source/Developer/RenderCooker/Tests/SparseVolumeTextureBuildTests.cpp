// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Builds SparseVolumeTexture frames from dense voxels through the build host RenderCooker registers, in a process without Engine.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "HAL/PlatformProcess.h"
#include "RenderCooker/SparseVolumeTextureBuild.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::Cook::Tests
{

// A single-channel cube volume holding a solid sphere, so some tiles are full, some partly filled and the corners are empty.
static TArray64<uint8> MakeSphereVolume(int32 Size)
{
	TArray64<uint8> Voxels;
	Voxels.SetNumZeroed(int64(Size) * Size * Size);
	const float Center = Size * 0.5f;
	const float Radius = Size * 0.35f;
	for (int32 Z = 0; Z < Size; ++Z)
	{
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				const FVector3f Offset(X + 0.5f - Center, Y + 0.5f - Center, Z + 0.5f - Center);
				if (Offset.Size() < Radius)
				{
					Voxels[(int64(Z) * Size + Y) * Size + X] = 255;
				}
			}
		}
	}
	return Voxels;
}

TEST_CASE("RenderCooker::SparseVolumeTexture::A volume builds into streamed frames, caches for cooking and gets a default frame when empty", "[RenderCooker][Textures]")
{
	constexpr int32 Size = 64;
	TArray64<uint8> Voxels = MakeSphereVolume(Size);

	UE::SVT::FTextureDataCreateInfo CreateInfo;
	CreateInfo.VirtualVolumeAABBMin = FIntVector3(0, 0, 0);
	CreateInfo.VirtualVolumeAABBMax = FIntVector3(Size, Size, Size);
	CreateInfo.AttributesFormats[0] = PF_R8;

	UE::SVT::FTextureData TextureData;
	REQUIRE(UE::SVT::CreateTextureDataFromDense(TextureData, CreateInfo, TArrayView64<uint8>(Voxels), TArrayView64<uint8>()));
	REQUIRE(TextureData.MipMaps.Num() == 1);
	CHECK(TextureData.MipMaps[0].NumPhysicalTiles > 0);
	CHECK(TextureData.Header.AttributesFormats[0] == PF_R8);

	// Initializing stores the voxels as the frame's source data.
	UStaticSparseVolumeTexture* Texture = NewObject<UStaticSparseVolumeTexture>(GetTransientPackage(), NAME_None, RF_Transient);
	FTransform FrameTransform = FTransform::Identity;
	REQUIRE(Texture->Initialize(MakeArrayView(&TextureData, 1), MakeArrayView(&FrameTransform, 1)));
	REQUIRE(Texture->GetNumFrames() == 1);
	CHECK(Texture->GetNumMipLevels() > 1);

	// An edit rebuilds the frame from its source data: the mip chain, the compressed tiles, and the streamed mips cached in the DDC.
	Texture->PostEditChange();
	USparseVolumeTextureFrame* Frame = Texture->GetFrame(0);
	REQUIRE(Frame);
	UE::SVT::FResources& Resources = *Frame->GetResources();
	CHECK(Resources.NumMipLevels == Texture->GetNumMipLevels());
	CHECK(Resources.Header.AttributesFormats[0] == PF_R8);
	CHECK(Resources.Header.VirtualVolumeAABBMax == FIntVector3(Size, Size, Size));
	CHECK(Resources.Topology.MipInfo.Num() == Resources.NumMipLevels);
	CHECK(Resources.StreamingMetaData.GetNumTiles() > 0);
	CHECK(!Resources.RootData.IsEmpty());
	REQUIRE(Resources.HasStreamingData());
	CHECK(!Resources.DDCKeyHash.IsZero());
	// The streamed mips went into the DDC and were dropped from memory.
	REQUIRE((Resources.ResourceFlags & UE::SVT::EResourceFlag_StreamingDataInDDC) != 0);
	CHECK(Resources.StreamableMipLevels.GetBulkDataSize() == 0);

	// Cooking gets the streamed mips back from the DDC, and clearing the cooked data drops them again.
	bool bCookDataLoaded = false;
	for (int32 Attempt = 0; Attempt < 1000 && !bCookDataLoaded; ++Attempt)
	{
		bCookDataLoaded = Frame->IsCachedCookedPlatformDataLoaded(nullptr);
		if (!bCookDataLoaded)
		{
			FPlatformProcess::Sleep(0.01f);
		}
	}
	REQUIRE(bCookDataLoaded);
	// The streamed mips come back whole: every non-root tile, as the streaming metadata lays them out.
	const UE::SVT::FTileStreamingMetaData& StreamingMetaData = Resources.StreamingMetaData;
	CHECK(Resources.StreamableMipLevels.GetBulkDataSize() == int64(StreamingMetaData.TileDataOffsets.Last() - StreamingMetaData.GetRootTileSize()));
	Frame->ClearCachedCookedPlatformData(nullptr);
	CHECK(Resources.StreamableMipLevels.GetBulkDataSize() == 0);

	// A texture initialized without frames gets one default frame with a single mip.
	UStaticSparseVolumeTexture* EmptyTexture = NewObject<UStaticSparseVolumeTexture>(GetTransientPackage(), NAME_None, RF_Transient);
	REQUIRE(EmptyTexture->BeginInitialize(0));
	REQUIRE(EmptyTexture->EndInitialize());
	REQUIRE(EmptyTexture->GetNumFrames() == 1);
	CHECK(EmptyTexture->GetNumMipLevels() == 1);
	EmptyTexture->PostEditChange();
	USparseVolumeTextureFrame* DefaultFrame = EmptyTexture->GetFrame(0);
	REQUIRE(DefaultFrame);
	CHECK(DefaultFrame->GetResources()->NumMipLevels == 1);
	CHECK(!DefaultFrame->GetResources()->HasStreamingData());
}

}

#endif
