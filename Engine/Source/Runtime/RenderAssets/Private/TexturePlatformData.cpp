// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/TexturePlatformData.h"

#include "Algo/AllOf.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "RenderAssetsLogs.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/ITextureFormat.h"
#include "IO/IoChunkId.h"
#include "Serialization/DerivedData.h"
#include "Texture2DMipMap.h"
#include "TextureHostPrivate.h"
#include "VT/VirtualTextureBuiltData.h"

#if WITH_EDITOR
#include "DerivedDataCacheKey.h"
#include "DerivedDataValueId.h"
#endif

#if WITH_EDITOR
static TAutoConsoleVariable<int32> CVarTexturesCookToDerivedDataReferences(
	TEXT("r.TexturesCookToDerivedDataReferences"),
	0,
	TEXT("Whether cooked textures are serialized using Derived Data References."),
	ECVF_ReadOnly);
#endif

#if PLATFORM_SUPPORTS_TEXTURE_STREAMING
static bool IsTextureStreamingCVarSet()
{
	static const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TextureStreaming"));
	return CVar && CVar->GetInt() != 0;
}
#endif

FTexturePlatformData::FTexturePlatformData()
	: SizeX(0)
	, SizeY(0)
	, PackedData(0)
	, PixelFormat(PF_Unknown)
	, VTData(nullptr)
#if WITH_EDITORONLY_DATA
	, AsyncTask(nullptr)
#endif // #if WITH_EDITORONLY_DATA
{
}

FTexturePlatformData::FTexturePlatformData(const FTexturePlatformData&) = default;
FTexturePlatformData& FTexturePlatformData::operator=(const FTexturePlatformData&) = default;

FTexturePlatformData::~FTexturePlatformData()
{
#if WITH_EDITOR
	if (AsyncTask)
	{
		GTextureBuildHost->DestroyAsyncTask(*this);
	}
#endif
	if (VTData) 
	{
		delete VTData;
	}
	CPUCopy = nullptr;
}

bool FTexturePlatformData::IsReadyForAsyncPostLoad() const
{
#if WITH_EDITOR
	// Can't touch the Mips until async work is finished
	if (!GTextureBuildHost->IsAsyncWorkComplete(*this))
	{
		return false;
	}
#endif

	return true;
}

bool FTexturePlatformData::TryLoadMips(int32 FirstMipToLoad, void** OutMipData, FStringView DebugContext)
{
	// TryLoadMips fills mip pointers but not sizes
	//  dangerous, not robust, use TryLoadMipsWithSizes instead

	return TryLoadMipsWithSizes(FirstMipToLoad, OutMipData, nullptr, DebugContext);
}

bool FTexturePlatformData::TryLoadMipsWithSizes(int32 FirstMipToLoad, void** OutMipData, int64* OutMipSize, FStringView DebugContext)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FTexturePlatformData::TryLoadMips);

	int32 NumMipsCached = 0;
	const int32 LoadableMips = Mips.Num() - ((GetNumMipsInTail() > 0) ? (GetNumMipsInTail() - 1) : 0);
	check(LoadableMips >= 0);

#if WITH_EDITOR
	if (!GTextureBuildHost->LoadDerivedStreamingMips(*this, FirstMipToLoad, OutMipData, OutMipSize, DebugContext, NumMipsCached))
	{
		return false;
	}
#endif // #if WITH_EDITOR

	// Handle the case where we inlined more mips than we intend to keep resident
	// Discard unneeded mips
	for (int32 MipIndex = 0; MipIndex < FirstMipToLoad && MipIndex < LoadableMips; ++MipIndex)
	{
		FTexture2DMipMap& Mip = Mips[MipIndex];
		if (Mip.BulkData.IsBulkDataLoaded())
		{
			Mip.BulkData.Lock(LOCK_READ_ONLY);
			Mip.BulkData.Unlock();
		}
	}

	// Load remaining mips (if any) from bulk data.
	for (int32 MipIndex = FirstMipToLoad; MipIndex < LoadableMips; ++MipIndex)
	{
		FTexture2DMipMap& Mip = Mips[MipIndex];
		const int64 BulkDataSize = Mip.BulkData.GetBulkDataSize();
		if (BulkDataSize > 0)
		{
			if (OutMipData)
			{
#if PLATFORM_SUPPORTS_TEXTURE_STREAMING
				// We want to make sure that any non-streamed mips are coming from the texture asset file, and not from an external bulk file.
				// But because "r.TextureStreaming" is driven by the project setting as well as the command line option "-NoTextureStreaming", 
				// is it possible for streaming mips to be loaded in non streaming ways.
				// Also check if editor data is available, in which case we are probably loading cooked data in the editor.
				if (!FPlatformProperties::HasEditorOnlyData() && IsTextureStreamingCVarSet())
				{
					UE_CLOGF(Mip.BulkData.IsInSeparateFile(), LogTexture, Error, "Loading non-streamed mips from an external bulk file.  This is not desireable.  File %ls",
						*(Mip.BulkData.GetDebugName()) );
				}
#endif
				Mip.BulkData.GetCopy(&OutMipData[MipIndex - FirstMipToLoad], true);
			}
			if (OutMipSize)
			{
				OutMipSize[MipIndex - FirstMipToLoad] = BulkDataSize;
			}
			NumMipsCached++;
		}
	}

	if (NumMipsCached != (LoadableMips - FirstMipToLoad))
	{
		UE_LOGF(LogTexture, Verbose, "TryLoadMips failed for %.*ls, NumMipsCached: %d, LoadableMips: %d, FirstMipToLoad: %d",
			DebugContext.Len(), DebugContext.GetData(),
			NumMipsCached,
			LoadableMips,
			FirstMipToLoad);

		// Unable to cache all mips. Release memory for those that were cached.
		for (int32 MipIndex = FirstMipToLoad; MipIndex < LoadableMips; ++MipIndex)
		{
			FTexture2DMipMap& Mip = Mips[MipIndex];
			UE_LOGF(LogTexture, Verbose, "  Mip %d, BulkDataSize: %" INT64_FMT,
				MipIndex,
				Mip.BulkData.GetBulkDataSize());

			if (OutMipData && OutMipData[MipIndex - FirstMipToLoad])
			{
				FMemory::Free(OutMipData[MipIndex - FirstMipToLoad]);
				OutMipData[MipIndex - FirstMipToLoad] = NULL;
			}
		}
		return false;
	}

	return true;
}

int32 FTexturePlatformData::GetNumNonStreamingMips(bool bIsStreamingPossible) const
{
	if (CanUseCookedDataPath())
	{
		// We're on a cooked platform so we should only be streaming mips that were not inlined in the texture by thecooker.
		int32 NumNonStreamingMips = Mips.Num();

		for (const FTexture2DMipMap& Mip : Mips)
		{
			if (Mip.DerivedData || Mip.BulkData.IsInSeparateFile() || !Mip.BulkData.IsInlined())
			{
				--NumNonStreamingMips;
			}
			else
			{
				break;
			}
		}

		if (NumNonStreamingMips == 0 && Mips.Num())
		{
			return 1;
		}
		else
		{
			if ( ! bIsStreamingPossible )
			{
				check( NumNonStreamingMips == Mips.Num() );
			}

			return NumNonStreamingMips;
		}
	}
	else if (Mips.Num() <= 1 || !bIsStreamingPossible)
	{
		return Mips.Num();
	}
	else
	{
		// MipCount >= 2 and bIsStreamingPossible
		return GetNumNonStreamingMipsDirect(Mips.Num(), Mips[0].SizeX, Mips[0].SizeY, PixelFormat, GetNumMipsInTail(), UTexture::GetStaticMinTextureResidentMipCount());
	}
}

int32 FTexturePlatformData::GetNumNonOptionalMips() const
{
	// TODO : Count from last mip to first.
	if (CanUseCookedDataPath())
	{
		int32 NumNonOptionalMips = Mips.Num();

		for (const FTexture2DMipMap& Mip : Mips)
		{
			if (IsOptionalIoChunkId(Mip.DerivedData.GetChunkId()) || Mip.BulkData.IsOptional())
			{
				--NumNonOptionalMips;
			}
			else
			{
				break;
			}
		}

		if (NumNonOptionalMips == 0 && Mips.Num())
		{
			return 1;
		}
		else
		{
			return NumNonOptionalMips;
		}
	}
	else // Otherwise, all mips are available.
	{
		return Mips.Num();
	}
}

bool FTexturePlatformData::CanBeLoaded() const
{
	for (const FTexture2DMipMap& Mip : Mips)
	{
		if (Mip.DerivedData)
		{
			return true;
		}
		if (Mip.BulkData.CanLoadFromDisk())
		{
			return true;
		}
	}
	return false;
}


int32 FTexturePlatformData::GetNumVTMips() const
{
	check(VTData);
	return VTData->GetNumMips();
}

EPixelFormat FTexturePlatformData::GetLayerPixelFormat(uint32 LayerIndex) const
{
	if (VTData)
	{
		check(LayerIndex < VTData->NumLayers);
		return VTData->LayerTypes[LayerIndex];
	}
	check(LayerIndex == 0u);
	return PixelFormat;
}

int64 FTexturePlatformData::GetPayloadSize(int32 MipBias) const
{
	int64 PayloadSize = 0;
	if (VTData)
	{
		int32 NumTiles = 0;
		for (uint32 MipIndex = MipBias; MipIndex < VTData->NumMips; MipIndex++)
		{
			NumTiles += VTData->TileOffsetData[MipIndex].Width * VTData->TileOffsetData[MipIndex].Height;
		}
		int32 TileSizeWithBorder = (int32)(VTData->TileSize + 2 * VTData->TileBorderSize);
		int32 TileBlockSizeX = FMath::DivideAndRoundUp(TileSizeWithBorder, GPixelFormats[PixelFormat].BlockSizeX);
		int32 TileBlockSizeY = FMath::DivideAndRoundUp(TileSizeWithBorder, GPixelFormats[PixelFormat].BlockSizeY);
		PayloadSize += (int64)GPixelFormats[PixelFormat].BlockBytes * TileBlockSizeX * TileBlockSizeY * VTData->NumLayers * NumTiles;
	}
	else
	{
		for (int32 MipIndex = MipBias; MipIndex < Mips.Num(); MipIndex++)
		{
			int32 BlockSizeX = FMath::DivideAndRoundUp((int32)Mips[MipIndex].SizeX, GPixelFormats[PixelFormat].BlockSizeX);
			int32 BlockSizeY = FMath::DivideAndRoundUp((int32)Mips[MipIndex].SizeY, GPixelFormats[PixelFormat].BlockSizeY);
			int32 BlockSizeZ = FMath::DivideAndRoundUp(FMath::Max(GetNumSlices(), 1), GPixelFormats[PixelFormat].BlockSizeZ);
			PayloadSize += (int64)GPixelFormats[PixelFormat].BlockBytes * BlockSizeX * BlockSizeY * BlockSizeZ;
		}
	}
	return PayloadSize;
}

bool FTexturePlatformData::CanUseCookedDataPath() const
{
#if WITH_IOSTORE_IN_EDITOR
	return Mips.Num() > 0 && (Mips[0].BulkData.IsUsingIODispatcher() || Mips[0].DerivedData.IsCooked());
#else	
	return FPlatformProperties::RequiresCookedData();
#endif //WITH_IOSTORE_IN_EDITOR
}

#if WITH_EDITOR
bool FTexturePlatformData::IsAsyncWorkComplete() const
{
	return GTextureBuildHost->IsAsyncWorkComplete(*this);
}

void FTexturePlatformData::FinishCache()
{
	GTextureBuildHost->FinishCache(*this);
}

bool FTexturePlatformData::TryInlineMipData(int32 FirstMipToLoad, FStringView DebugContext)
{
	return GTextureBuildHost->TryInlineMipData(*this, FirstMipToLoad, DebugContext);
}

TFuture<TTuple<uint64, uint64>> FTexturePlatformData::LaunchEstimateOnDiskSizeTask(
	FOodleDataCompression::ECompressor InOodleCompressor,
	FOodleDataCompression::ECompressionLevel InOodleCompressionLevel,
	uint32 InCompressionBlockSize,
	FStringView InDebugContext
	)
{
	return GTextureBuildHost->LaunchEstimateOnDiskSizeTask(*this, InOodleCompressor, InOodleCompressionLevel, InCompressionBlockSize, InDebugContext);
}
#endif

// Transient flags used to control behavior of platform data serialization
enum class EPlatformDataSerializationFlags : uint8
{
	None = 0,
	Cooked = 1<<0,
	Streamable = 1<<1,
};
ENUM_CLASS_FLAGS(EPlatformDataSerializationFlags);

static void SerializePlatformData(
	FArchive& Ar,
	FTexturePlatformData* PlatformData,
	UTexture* Texture,
	EPlatformDataSerializationFlags Flags,
	const bool bSerializeMipData)
{
	// note: if BuildTexture failed, we still get called here,
	//	just with a default-constructed PlatformData
	//	(no mips, sizes=0, PF=Unknown)

	DECLARE_SCOPE_CYCLE_COUNTER(TEXT("SerializePlatformData"), STAT_Texture_SerializePlatformData, STATGROUP_LoadTime);

	UEnum* PixelFormatEnum = UTexture::GetPixelFormatEnum();

	const bool bCooked = (Flags & EPlatformDataSerializationFlags::Cooked) == EPlatformDataSerializationFlags::Cooked;
	const bool bStreamable = (Flags & EPlatformDataSerializationFlags::Streamable) == EPlatformDataSerializationFlags::Streamable;

	bool bIsVirtual = Ar.IsSaving() && PlatformData->VTData;
	int32 NumMips = PlatformData->Mips.Num();
	int32 FirstMipToSerialize = 0;
	int32 FirstInlineMip = 0;
	// TODO: Do we need to consider platforms saving texture assets as cooked files?
	//       The info used to calculate optional mips is part of the editor only data.
	int32 OptionalMips = 0;
	bool bDuplicateNonOptionalMips = false;

	if (bCooked && bIsVirtual)
	{
		check(NumMips == 0);
	}

#if WITH_EDITORONLY_DATA
	// A cooked save with editor-only data is a cook: the cooking target decides which mips it writes.
	if (bCooked && Ar.IsSaving())
	{
		check(Texture);
		FTextureCookedMipLayout CookedMipLayout;
		const bool bCookedMipsLaidOut = GTextureBuildHost->LayOutCookedMips(*Texture, *PlatformData, Ar, bStreamable, CookedMipLayout);
		checkf(bCookedMipsLaidOut, TEXT("The cooked save of %s has no cooking target to lay out its mips for."), *Texture->GetPathName());
		FirstMipToSerialize = CookedMipLayout.FirstMipToSerialize;
		NumMips = CookedMipLayout.NumMips;
		FirstInlineMip = CookedMipLayout.FirstInlineMip;
		OptionalMips = CookedMipLayout.OptionalMips;
		bDuplicateNonOptionalMips = CookedMipLayout.bDuplicateNonOptionalMips;
	}
#else
	// A cooked save without editor-only data writes all mips. Those that don't stream are inline, and all are inline if
	// the texture doesn't stream.
	if (bCooked && Ar.IsSaving() && !bIsVirtual && bStreamable)
	{
		check(Texture && Texture->IsPossibleToStream());
		// NumNonStreamingMips is not serialized. The runtime will use NumNonStreamingMips = NumInlineMips.
		const int32 NumNonStreamingMips = FMath::Min(PlatformData->GetNumNonStreamingMips(/*bIsStreamingPossible*/ true), NumMips);
		FirstInlineMip = NumMips - NumNonStreamingMips;
	}
#endif

	// DO NOT SERIALIZE ANYTHING BEFORE THIS POINT IN THE FUNCTION!

	// The DerivedData and BulkData serialization paths are expected to be distinct.
	// Since 5.0, cooked textures using the BulkData serialization path have a 16-byte zero block
	// that acts as a placeholder for the DerivedData serialization path to be optionally enabled
	// without requiring unaffected textures to be patched.

	bool bUsingDerivedData = false;
	if (bCooked)
	{
		// Only 2D textures stream from derived data, and the mip size checks below do not handle volume textures.
		bUsingDerivedData = !bIsVirtual && Ar.IsSaving() && Ar.IsFilterEditorOnly() && !!Cast<UTexture2D>(Texture);
	#if WITH_EDITOR
		bUsingDerivedData &= CVarTexturesCookToDerivedDataReferences.GetValueOnAnyThread() != 0;
	#endif
		Ar.Serialize(&bUsingDerivedData, sizeof(bool));
		static_assert(sizeof(bool) == 1);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////////////////////
	// DERIVED DATA REFERENCE FORMAT BEGINS HERE

	if (bUsingDerivedData)
	{
		int32 MipSizeX = NumMips ? PlatformData->Mips[FirstMipToSerialize].SizeX : 0;
		int32 MipSizeY = NumMips ? PlatformData->Mips[FirstMipToSerialize].SizeY : 0;
		int32 MipSizeZ = NumMips ? PlatformData->Mips[FirstMipToSerialize].SizeZ : 0;

		Ar << bIsVirtual;

		// Serialize SizeX, SizeY
		if (bIsVirtual)
		{
			checkNoEntry();
		}
		else
		{
			Ar << MipSizeX;
			Ar << MipSizeY;
			Ar << MipSizeZ;

			if (Ar.IsLoading())
			{
				PlatformData->SizeX = MipSizeX;
				PlatformData->SizeY = MipSizeY;
			}
		}

		// Serialize PackedData, OptData
		Ar << PlatformData->PackedData;

		// The OptData describes the cooked mips; if !bSerializeMipData then clear it,
		// as it's describing data we aren't serializing.
		if (bSerializeMipData)
		{
			if (PlatformData->GetHasOptData())
			{
				Ar << PlatformData->OptData;
			}
		}
		else if (Ar.IsLoading()) // !bSerializeMipData and loading - make sure to clear opt data
		{
			PlatformData->SetOptData(FOptTexturePlatformData{});
		}

		// Serialize PixelFormat
		if (Ar.IsSaving())
		{
			FString PixelFormatString = PixelFormatEnum->GetNameByValue(PlatformData->PixelFormat).GetPlainNameString();
			Ar << PixelFormatString;
		}
		else
		{
			FString PixelFormatString;
			Ar << PixelFormatString;
			const int64 PixelFormatValue = PixelFormatEnum->GetValueByName(*PixelFormatString);
			if (PixelFormatValue != INDEX_NONE && PixelFormatValue < PF_MAX)
			{
				PlatformData->PixelFormat = (EPixelFormat)PixelFormatValue;
			}
			else
			{
				UE_LOGF(LogTexture, Warning, "Invalid pixel format '%ls' for texture '%ls'.", *PixelFormatString, Texture ? *Texture->GetPathName() : TEXT(""));
				PlatformData->PixelFormat = PF_Unknown;
			}
		}

		// Serialize DerivedData
		if (bIsVirtual)
		{
			checkNoEntry();
		}
		else
		{
			Ar << NumMips;
			check(NumMips >= (int32)PlatformData->GetNumMipsInTail());

			Ar << FirstInlineMip;
			check(FirstInlineMip >= 0 && FirstInlineMip <= NumMips);

			if (Ar.IsLoading())
			{
				PlatformData->Mips.Empty(NumMips);
				for (int32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
				{
					PlatformData->Mips.Add(new FTexture2DMipMap(0, 0));
					PlatformData->Mips.Last().BulkData.RemoveBulkData();
				}
			}

			for (int32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
			{
				FTexture2DMipMap& Mip = PlatformData->Mips[FirstMipToSerialize + MipIndex];
				if (Ar.IsSaving())
				{
					if (Mip.SizeZ > 1 || MipSizeZ > 1)
					{
						checkf(Mip.SizeX == MipSizeX && Mip.SizeY == MipSizeY && Mip.SizeZ == MipSizeZ,
							TEXT("Expected %dx%dx%d mip and had %dx%dx%d mip for '%s'"),
							Mip.SizeX, Mip.SizeY, Mip.SizeZ, MipSizeX, MipSizeY, MipSizeZ, *Texture->GetPathName());
					}
					else
					{
						checkf(Mip.SizeX == MipSizeX && Mip.SizeY == MipSizeY,
							TEXT("Expected %dx%d mip and had %dx%d mip for '%s'"),
							Mip.SizeX, Mip.SizeY, MipSizeX, MipSizeY, *Texture->GetPathName());
					}
				}
				else
				{
					Mip.SizeX = MipSizeX;
					Mip.SizeY = MipSizeY;
					Mip.SizeZ = MipSizeZ;
				}
				MipSizeX = FMath::Max(MipSizeX / 2, 1);
				MipSizeY = FMath::Max(MipSizeY / 2, 1);
			}

			for (int32 MipIndex = 0; MipIndex < FirstInlineMip; ++MipIndex)
			{
				FTexture2DMipMap& Mip = PlatformData->Mips[FirstMipToSerialize + MipIndex];
				Mip.DerivedData.Serialize(Ar, Texture);
				check(Mip.DerivedData);
			}

			// from the first inline mip onwards, we serialize to inline bulk data
			for (int32 MipIndex = FirstInlineMip; MipIndex < NumMips; ++MipIndex)
			{
				FTexture2DMipMap& Mip = PlatformData->Mips[FirstMipToSerialize + MipIndex];
				Mip.BulkData.SerializeWithFlags(Ar, Texture, BULKDATA_ForceInlinePayload | BULKDATA_SingleUse);
			}
		}

		return;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////////////////////
	// BULK DATA FORMAT BEGINS HERE

	if (bCooked)
	{
		constexpr int64 PlaceholderDerivedDataSize = 15;
		uint8 PlaceholderDerivedData[PlaceholderDerivedDataSize]{};
		Ar.Serialize(PlaceholderDerivedData, PlaceholderDerivedDataSize);
		check(Algo::AllOf(PlaceholderDerivedData, [](uint8 Value) { return Value == 0; }));
	}

	Ar << PlatformData->SizeX;
	Ar << PlatformData->SizeY;
	Ar << PlatformData->PackedData;
	if (Ar.IsLoading())
	{
		FString PixelFormatString;
		Ar << PixelFormatString;
		const int64 PixelFormatValue = PixelFormatEnum->GetValueByName(*PixelFormatString);
		if (PixelFormatValue != INDEX_NONE && PixelFormatValue < PF_MAX)
		{
			PlatformData->PixelFormat = (EPixelFormat)PixelFormatValue;
		}
		else
		{
			UE_LOGF(LogTexture, Warning, "Invalid pixel format '%ls' for texture '%ls'.", *PixelFormatString, Texture ? *Texture->GetPathName() : TEXT(""));
			PlatformData->PixelFormat = PF_Unknown;
		}
	}
	else if (Ar.IsSaving())
	{
		FString PixelFormatString = PixelFormatEnum->GetNameByValue(PlatformData->PixelFormat).GetPlainNameString();
		Ar << PixelFormatString;
	}

	// The OptData describes the cooked mips; if !bSerializeMipData then clear it,
	// as it's describing data we aren't serializing.
	if (bSerializeMipData)
	{
		if (PlatformData->GetHasOptData())
		{
			Ar << PlatformData->OptData;
		}
	}
	else if (Ar.IsLoading()) // !bSerializeMipData and loading - make sure to clear opt data
	{
		PlatformData->SetOptData(FOptTexturePlatformData{});
	}

	if (PlatformData->GetHasCpuCopy())
	{
		if (Ar.IsLoading())
		{
			PlatformData->CPUCopy = FSharedImageConstRef(new FSharedImage());
		}

		// we have to cast off the const since we load in to it here as well as save.
		FSharedImage* ImageToSerialize = (FSharedImage*)PlatformData->CPUCopy.GetReference();
		Ar << ImageToSerialize->SizeX;
		Ar << ImageToSerialize->SizeY;
		Ar << ImageToSerialize->NumSlices;
		Ar << (uint8&)ImageToSerialize->Format;
		Ar << ImageToSerialize->GammaSpace;
		Ar << ImageToSerialize->RawData;
	}

	if (bCooked)
	{
		Ar << FirstMipToSerialize;
		if (Ar.IsLoading())
		{
			check(Texture);
			FirstMipToSerialize = 0;
		}
	}

	TArray<uint32> BulkDataMipFlags;

	// Update BulkDataFlags for cooked textures before saving.
	if (bCooked && Ar.IsSaving())
	{
		if (bIsVirtual)
		{
			const int32 NumChunks = PlatformData->VTData->Chunks.Num();
			BulkDataMipFlags.Reserve(NumChunks);
			for (FVirtualTextureDataChunk& Chunk : PlatformData->VTData->Chunks)
			{
				BulkDataMipFlags.Add(Chunk.BulkData.GetBulkDataFlags());
				Chunk.BulkData.SetBulkDataFlags(BULKDATA_Force_NOT_InlinePayload);
			}
		}
		else
		{
			BulkDataMipFlags.Reserve(FirstMipToSerialize + NumMips);
			for (const FTexture2DMipMap& Mip : PlatformData->Mips)
			{
				BulkDataMipFlags.Add(Mip.BulkData.GetBulkDataFlags());
			}

			// Optional Mips (Streaming)
			// OptionalMips == 0 when we don't have WITH_EDITORONLY
			const uint32 OptionalBulkDataFlags = BULKDATA_Force_NOT_InlinePayload | BULKDATA_OptionalPayload;
			for (int32 MipIndex = 0; MipIndex < OptionalMips; ++MipIndex) //-V654 //-V621
			{
				PlatformData->Mips[MipIndex + FirstMipToSerialize].BulkData.SetBulkDataFlags(OptionalBulkDataFlags);
			}

			// Streamed Mips (Non-Optional)
			const uint32 StreamedBulkDataFlags = BULKDATA_Force_NOT_InlinePayload | (bDuplicateNonOptionalMips ? BULKDATA_DuplicateNonOptionalPayload : 0);
			for (int32 MipIndex = OptionalMips; MipIndex < FirstInlineMip; ++MipIndex)
			{
				PlatformData->Mips[MipIndex + FirstMipToSerialize].BulkData.SetBulkDataFlags(StreamedBulkDataFlags);
			}

			// Inline Mips (Non-Optional)
			const uint32 InlineBulkDataFlags = BULKDATA_ForceInlinePayload | BULKDATA_SingleUse;
			for (int32 MipIndex = FirstInlineMip; MipIndex < NumMips; ++MipIndex)
			{
				PlatformData->Mips[MipIndex + FirstMipToSerialize].BulkData.SetBulkDataFlags(InlineBulkDataFlags);
			}
		}
	}

	Ar << NumMips;
	check(NumMips >= (int32)PlatformData->GetNumMipsInTail());
	if (Ar.IsLoading())
	{
		check(FirstMipToSerialize == 0);
		PlatformData->Mips.Empty(NumMips);
		for (int32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
		{
			PlatformData->Mips.Add(new FTexture2DMipMap(0, 0));
		}
	}

	for (int32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
	{
		PlatformData->Mips[FirstMipToSerialize + MipIndex].Serialize(Ar, Texture, MipIndex, bSerializeMipData);
	}

	Ar << bIsVirtual;
	if (bIsVirtual)
	{
		if (Ar.IsLoading() && !PlatformData->VTData)
		{
			PlatformData->VTData = new FVirtualTextureBuiltData();
		}

		check(PlatformData->VTData);
		PlatformData->VTData->Serialize(Ar, Texture, FirstMipToSerialize);

		for (int32 ChunkIndex = 0; ChunkIndex < BulkDataMipFlags.Num(); ++ChunkIndex)
		{
			check(Ar.IsSaving() && bCooked);
			PlatformData->VTData->Chunks[ChunkIndex].BulkData.ResetBulkDataFlags(BulkDataMipFlags[ChunkIndex]);
		}
	}
	else
	{
		for (int32 MipIndex = 0; MipIndex < BulkDataMipFlags.Num(); ++MipIndex)
		{
			check(Ar.IsSaving());
			PlatformData->Mips[MipIndex].BulkData.ResetBulkDataFlags(BulkDataMipFlags[MipIndex]);
		}
	}
}

void FTexturePlatformData::Serialize(FArchive& Ar, UTexture* Owner)
{
	check(!Ar.IsCooking()); // this is not the path that handles serialization for cooking
	SerializePlatformData(Ar, this, Owner, EPlatformDataSerializationFlags::None, /* bSerializeMipData = */ true);
}

#if WITH_EDITOR

FString FTexturePlatformData::GetDerivedDataMipKeyString(int32 MipIndex, const FTexture2DMipMap& Mip) const
{
	const FString& KeyString = DerivedDataKey.Get<FString>();
	return FString::Printf(TEXT("%s_MIP%u_%dx%d"), *KeyString, MipIndex, Mip.SizeX, Mip.SizeY);
}

UE::DerivedData::FValueId FTexturePlatformData::MakeMipId(int32 MipIndex)
{
	return UE::DerivedData::FValueId::FromName(WriteToString<16>(TEXTVIEW("Mip"), MipIndex));
}

#endif // WITH_EDITOR

void FTexturePlatformData::SerializeCooked(FArchive& Ar, UTexture* Owner, bool bStreamable, const bool bSerializeMipData)
{
	EPlatformDataSerializationFlags Flags = EPlatformDataSerializationFlags::Cooked;
	if (bStreamable)
	{
		Flags |= EPlatformDataSerializationFlags::Streamable;
	}
	SerializePlatformData(Ar, this, Owner, Flags, bSerializeMipData);
	if (Ar.IsLoading())
	{
		// Patch up Size as due to mips being stripped out during cooking it could be wrong.
		if (Mips.Num() > 0)
		{
			SizeX = Mips[0].SizeX;
			SizeY = Mips[0].SizeY;
			
			// SizeZ is not the same as NumSlices for texture arrays and cubemaps.
			if (Owner && Owner->GetTextureClass() == ETextureClass::Volume)
			{
				SetNumSlices(Mips[0].SizeZ);
			}
		}
		else if (VTData)
		{
			SizeX = VTData->Width;
			SizeY = VTData->Height;
		}
	}
}
