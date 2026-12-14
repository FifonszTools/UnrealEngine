// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TextureCook.h"

#include "RenderCooker/TextureCookData.h"

#if WITH_EDITOR
#include "AssetRegistry/CookTagList.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataCacheKeyProxy.h"
#include "Engine/ITextureBuildHost.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureLODSettings.h"
#include "Engine/TextureLODSettingsForTexture.h"
#include "Engine/TexturePlatformData.h"
#include "Hash/xxhash.h"
#include "Interfaces/ITargetPlatform.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "PixelFormat.h"
#include "RenderAssetsLogs.h"
#include "RenderCooker/TextureBuildData.h"
#include "TargetPlatformQueries.h"
#include "UObject/ArchiveCookContext.h"
#include "VT/VirtualTextureBuiltData.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(TextureCookData)

#if WITH_EDITOR

namespace UE::TextureCook
{

TMap<FString, FTexturePlatformData*>* GetCookedPlatformData(UTexture& Texture)
{
	return Texture.GetRunningPlatformData() ? &Texture.GetPartial<FTextureCookData>().CookedPlatformData : nullptr;
}

const TMap<FString, FTexturePlatformData*>* GetCookedPlatformData(const UTexture& Texture)
{
	return GetCookedPlatformData(const_cast<UTexture&>(Texture));
}

static void AddCookTags(FCookTagList& CookTags, UTexture& Texture, const FTexturePlatformData& PlatformData, bool bIsVirtual, int32 FirstMipToSerialize)
{
	if (bIsVirtual)
	{
		const FVirtualTextureBuiltData* VTData = PlatformData.VTData;
		CookTags.Add(&Texture, "Size", FString::Printf(TEXT("%dx%d"), FMath::Max(VTData->Width >> FirstMipToSerialize, 1U), FMath::Max(VTData->Height >> FirstMipToSerialize, 1U)));
	}
	else if (PlatformData.Mips.Num() > 0) // PlatformData.Mips is empty if BuildTexture failed
	{
		FString DimensionsStr;
		const FTexture2DMipMap& TopMip = PlatformData.Mips[FirstMipToSerialize];
		if (TopMip.SizeZ != 1)
		{
			DimensionsStr = FString::Printf(TEXT("%dx%dx%d"), TopMip.SizeX, TopMip.SizeY, TopMip.SizeZ);
		}
		else
		{
			DimensionsStr = FString::Printf(TEXT("%dx%d"), TopMip.SizeX, TopMip.SizeY);
		}
		CookTags.Add(&Texture, "Size", MoveTemp(DimensionsStr));
	}

	CookTags.Add(&Texture, "Format", FString(GPixelFormats[PlatformData.PixelFormat].Name));

	// Diff keys for change detection and blame.

	// Did the source change?
	CookTags.Add(&Texture, "Diff_10_Tex2D_Source", Texture.GetPartial<FTextureBuildData>().Source.GetIdString());

	// Did the settings change?
	if (const UE::DerivedData::FCacheKeyProxy* CacheKey = PlatformData.DerivedDataKey.TryGet<UE::DerivedData::FCacheKeyProxy>())
	{
		CookTags.Add(&Texture, "Diff_20_Tex2D_CacheKey", *WriteToString<64>(*CacheKey->AsCacheKey()));
	}
	else if (const FString* DDK = PlatformData.DerivedDataKey.TryGet<FString>())
	{
		CookTags.Add(&Texture, "Diff_20_Tex2D_DDK", FString(*DDK));
	}

	// Did something in the image processing change? Textures not rebuilt since the hash was added don't have it.
	if (PlatformData.PreEncodeMipsHash != 0)
	{
		FXxHash64 XxHash;
		XxHash.Hash = PlatformData.PreEncodeMipsHash;
		TStringBuilder<33> HashStr;
		HashStr << XxHash;
		CookTags.Add(&Texture, "Diff_30_Tex2D_PreEncodeHash", *HashStr);
	}
}

bool LayOutCookedMips(UTexture& Texture, const FTexturePlatformData& PlatformData, FArchive& Ar, bool bStreamable, FTextureCookedMipLayout& OutLayout)
{
	const ITargetPlatform* TargetPlatform = Ar.CookingTarget();
	if (!TargetPlatform)
	{
		return false;
	}

	FTextureBuildData& BuildData = Texture.GetPartial<FTextureBuildData>();
	const UTextureLODSettings& LODSettings = UE::TargetPlatformQueries::GetLODSettings(*TargetPlatform);
	const bool bIsVirtual = PlatformData.VTData != nullptr;
	const int32 LODGroup = Texture.LODGroup;

	int32 NumMips = PlatformData.Mips.Num();
	const int32 LastMip = FMath::Max(NumMips - 1, 0);
	const int32 FirstMipTailMip = NumMips - (int32)PlatformData.GetNumMipsInTail();
	check(FirstMipTailMip >= 0);

	int32 FirstMipToSerialize = LODSettings.CalculateLODBias(PlatformData.SizeX, PlatformData.SizeY, Texture.GetMinTextureSize(), Texture.GetMaxTextureSize(), LODGroup, Texture.LODBias, 0, BuildData.MipGenSettings, bIsVirtual, Texture.IsStreamable());
	if (!bIsVirtual)
	{
		// NumMips becomes the number of mips starting from FirstMipToSerialize.
		FirstMipToSerialize = FMath::Clamp(FirstMipToSerialize, 0, PlatformData.GetNumMipsInTail() > 0 ? FirstMipTailMip : LastMip);
		NumMips = FMath::Max(0, NumMips - FirstMipToSerialize);
	}
	else
	{
		FirstMipToSerialize = FMath::Clamp(FirstMipToSerialize, 0, FMath::Max((int32)PlatformData.VTData->GetNumMips() - 1, 0));
	}

	// The mip tail of a non-pow2 texture can't reliably be stripped after tiling on all platforms, so the runtime ignores
	// OnlyFirstMip for it. Warn here to catch it earlier.
	if (UE::TextureLODSettings::GetMipLoadOptions(LODSettings, &Texture) == ETextureMipLoadOptions::OnlyFirstMip)
	{
		// This property only applies to physical 2d textures and there's no point in warning if there's only 1 mip.
		if (!bIsVirtual && Texture.GetTextureClass() == ETextureClass::TwoD && NumMips > 1)
		{
			if (!FMath::IsPowerOfTwo(PlatformData.Mips[FirstMipToSerialize].SizeX) ||
				!FMath::IsPowerOfTwo(PlatformData.Mips[FirstMipToSerialize].SizeY))
			{
				// If you are here because you're trying to LODBias a texture with no mips and using this as a workaround,
				// look at the Downscale setting.
				UE_LOGF(LogTexture, Warning, "MipLoadOption OnlyFirstMip can't be applied to non pow2 textures, see Downscale option if this is being used as a workaround for LODBias on NoMipMaps. Texture: %ls", *Texture.GetName());
			}
		}
	}

	int32 FirstInlineMip = 0;
	int32 OptionalMips = 0;
	bool bDuplicateNonOptionalMips = false;

	// The mips that don't stream are inline, and all are inline if the texture doesn't stream on the platform. This also
	// needs to check whether the project enables texture streaming, but nothing tells the project setting (the CVar)
	// apart from the command line setting (-NoTextureStreaming).
	if (!bIsVirtual && bStreamable && TargetPlatform->SupportsFeature(ETargetPlatformFeatures::TextureStreaming))
	{
		check(Texture.IsPossibleToStream());

		// NumMips has been reduced by FirstMipToSerialize (LODBias).
		const int32 NumNonStreamingMips = FMath::Min(PlatformData.GetNumNonStreamingMips(/*bIsStreamingPossible*/ true), NumMips);
		// NumNonStreamingMips is not serialized. The runtime will use NumNonStreamingMips = NumInlineMips.
		FirstInlineMip = NumMips - NumNonStreamingMips;

		static bool bDisableOptionalMips = FParse::Param(FCommandLine::Get(), TEXT("DisableOptionalMips"));
		if (!bDisableOptionalMips && NumMips > 0)
		{
			const int32 FirstMipWidth = PlatformData.Mips[FirstMipToSerialize].SizeX;
			const int32 FirstMipHeight = PlatformData.Mips[FirstMipToSerialize].SizeY;

			OptionalMips = LODSettings.CalculateNumOptionalMips(LODGroup, FirstMipWidth, FirstMipHeight, NumMips, FirstInlineMip, BuildData.MipGenSettings);
			bDuplicateNonOptionalMips = LODSettings.TextureLODGroups[LODGroup].DuplicateNonOptionalMips;

			// OptionalMips must be streaming mips.
			check(OptionalMips <= FirstInlineMip);
		}

		// TODO [chris.tchou] : we should probably query the All Mip Provider to see what streaming state is.
		// Otherwise we might disable streaming calculations, even though the AMP expects to stream.
		// (this feeds into the bHasNoStreamableTextures optimization that skips streaming calculations)
		if (NumNonStreamingMips < NumMips)
		{
			// FindChecked: BeginCacheForCookedPlatformData added the entry
			BuildData.DidSerializeStreamingMipsForPlatform.FindChecked(TargetPlatform->PlatformName()) = true;
		}
	}

	if (FArchiveCookContext* CookContext = Ar.GetCookContext())
	{
		if (FCookTagList* CookTags = CookContext->GetCookTagList())
		{
			AddCookTags(*CookTags, Texture, PlatformData, bIsVirtual, FirstMipToSerialize);
		}
	}

	OutLayout.FirstMipToSerialize = FirstMipToSerialize;
	OutLayout.NumMips = NumMips;
	OutLayout.FirstInlineMip = FirstInlineMip;
	OutLayout.OptionalMips = OptionalMips;
	OutLayout.bDuplicateNonOptionalMips = bDuplicateNonOptionalMips;
	return true;
}

void Texture2DOnCookEvent(UTexture2D& Texture, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && CookContext.IsCooking())
	{
		const ITargetPlatform* TargetPlatform = CookContext.GetTargetPlatform();
		check(TargetPlatform);
		CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::SettingsObject(
			&UE::TargetPlatformQueries::GetLODSettings(*TargetPlatform->GetTargetPlatformSettings())));
	}
}

/** Returns whether the TargetPlatform loads TC_EncodedReflectionCapture textures. */
static bool AllowsEncodedReflectionCaptures(const ITargetPlatform& TargetPlatform)
{
	const static FName EncodedHDR("EncodedHDR");
	TArray<FName> Formats;

	TargetPlatform.GetReflectionCaptureFormats(Formats);

	return Formats.Contains(EncodedHDR);
}

bool TextureCubeOnCookEvent(UTextureCube& Texture, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	using namespace UE::Cook;
	if (CookEvent == ECookEvent::NeedsCook)
	{
		// TextureCubeNeedsLoadForTargetPlatform depends on CompressionSettings if the platform does not load encoded
		// reflection captures.
		if (CookContext.GetNeedsCook() == ENeedsCook::Unspecified
			&& !CookContext.GetTargetObject()
			&& !AllowsEncodedReflectionCaptures(*CookContext.GetTargetPlatform()))
		{
			CookContext.SetNeedsCook(ENeedsCook::NeedsInstanceData);
			return true;
		}
	}
	return false;
}

bool TextureCubeNeedsLoadForTargetPlatform(const UTextureCube& Texture, const ITargetPlatform& TargetPlatform)
{
	// TC_EncodedReflectionCapture is no longer used and could be deleted
	if (Texture.CompressionSettings == TC_EncodedReflectionCapture)
	{
		return AllowsEncodedReflectionCaptures(TargetPlatform);
	}
	return true;
}

int32 GetMipQualityLevel(const ITargetPlatform& TargetPlatform, TextureGroup LODGroup, int32 MipSizeX, int32 MipSizeY)
{
	int32 MaxSizes[4];
	UE::TargetPlatformQueries::GetLODSettings(TargetPlatform).GetTextureLODGroup(LODGroup).ComputeMaxSizesForQualityLevels(MaxSizes);

	const int32 MipSize = FMath::Max(MipSizeX, MipSizeY);
	for (int32 QualityLevel = 0; QualityLevel < UE_ARRAY_COUNT(MaxSizes); ++QualityLevel)
	{
		if (MaxSizes[QualityLevel] >= MipSize)
		{
			return QualityLevel;
		}
	}
	return INDEX_NONE;
}

void GetMipGenSettings(const UTextureLODSettings& Settings, const UTexture& Texture, TextureMipGenSettings& OutMipGenSettings, float& OutSharpen, uint32& OutKernelSize, bool& bOutDownsampleWithAverage, bool& bOutSharpenWithoutColorShift, bool& bOutBorderColorBlack)
{
	TextureMipGenSettings Setting = Texture.GetPartial<FTextureBuildData>().MipGenSettings;

	bOutBorderColorBlack = false;

	// avoiding the color shift assumes we deal with colors which is not true for normalmaps and masks
	// or we blur where it's good to blur the color as well
	bOutSharpenWithoutColorShift = ( !Texture.IsNormalMap() && Texture.CompressionSettings != TC_Masks );

	bOutDownsampleWithAverage = true;

	// inherit from texture group
	if(Setting == TMGS_FromTextureGroup)
	{
		const FTextureLODGroup& LODGroup = Settings.TextureLODGroups[Texture.LODGroup];

		Setting = LODGroup.MipGenSettings;
	}

	// angular filtering only applies to cubemaps
	// note: currently intentionally NOT allowed on cubearrays
	if (Setting == TMGS_Angular && Texture.GetTextureClass() != ETextureClass::Cube )
	{
		Setting = TMGS_SimpleAverage;
	}

	OutMipGenSettings = Setting;

	// ------------

	// default to 2x2 SimpleAverage :
	// if you generate mips when TMGS was set to NoMipMaps or LeaveExisting, etc.
	//	it will use these defaults
	OutSharpen = 0;
	OutKernelSize = 2;

	if(Setting >= TMGS_Sharpen0 && Setting <= TMGS_Sharpen10)
	{
		// 0 .. 2.0f
		OutSharpen = ((int32)Setting - (int32)TMGS_Sharpen0) * 0.2f;
		OutKernelSize = 8;
	}
	else if(Setting >= TMGS_Blur1 && Setting <= TMGS_Blur5)
	{
		int32 BlurFactor = ((int32)Setting + 1 - (int32)TMGS_Blur1);
		check( BlurFactor > 0 );
		OutSharpen = -BlurFactor * 2;
		OutKernelSize = 2 + 2 * BlurFactor;
		bOutDownsampleWithAverage = false;
		bOutSharpenWithoutColorShift = false;
		bOutBorderColorBlack = true;
	}
}

void GetDownscaleOptions(const UTextureLODSettings& Settings, const UTexture& Texture, FName IniPlatformName, float& OutDownscale, ETextureDownscaleOptions& OutDownscaleOptions)
{
	float GroupDownscale = FMath::Clamp(Settings.TextureLODGroups[Texture.LODGroup].Downscale, 1.0f, 8.0f);
	ETextureDownscaleOptions GroupDownscaleOptions = Settings.TextureLODGroups[Texture.LODGroup].DownscaleOptions;
	if (GroupDownscaleOptions == ETextureDownscaleOptions::Default)
	{
		if (Texture.GetPartial<FTextureBuildData>().bUseNewMipFilter)
		{
			// leave Default alone
		}
		else
		{
			// legacy behavior, change Default to SimpleAverage
			GroupDownscaleOptions = ETextureDownscaleOptions::SimpleAverage;
		}
	}

	OutDownscale = Texture.Downscale.GetValueForPlatform(IniPlatformName);
	if (OutDownscale < 1.f)
	{
		// value is not overriden for this texture
		OutDownscale = GroupDownscale;
	}

	OutDownscaleOptions = Texture.DownscaleOptions;
	if (OutDownscaleOptions == ETextureDownscaleOptions::Default)
	{
		OutDownscaleOptions = GroupDownscaleOptions;
	}
}

} // UE::TextureCook

#endif // WITH_EDITOR
