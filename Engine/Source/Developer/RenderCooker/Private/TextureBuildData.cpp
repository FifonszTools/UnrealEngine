// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderCooker/TextureBuildData.h"

#include "Algo/Unique.h"
#include "Async/ParallelFor.h"
#include "ColorManagement/ColorSpace.h"
#include "Compression/OodleDataCompression.h"
#include "CoreGlobals.h"
#include "Engine/ITextureHost.h"
#include "Engine/TextureLODSettings.h"
#include "Engine/TextureLODSettingsForTexture.h"
#include "RenderAssetsLogs.h"
#include "ImageCoreUtils.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Interfaces/ITextureFormat.h"
#include "Interfaces/ITextureFormatModule.h"
#include "Math/ColorList.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FeedbackContext.h"
#include "RenderUtils.h"
#include "StripDataFlags.h"
#include "TargetPlatformQueries.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/ReleaseObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "VirtualTextureEnum.h"
#include "VT/VirtualTextureBuildSettings.h"

#if WITH_EDITOR
#include "Cooker/CookDeterminismHelper.h"
#include "Math/GuardedInt.h"
#include "Serialization/CompactBinaryWriter.h"
#include "TextureDerivedDataBuildUtils.h"
#include "TextureBuildUtilities.h"
#endif

#if WITH_EDITORONLY_DATA

static bool IsEnableLegacyAlphaCoverageThresholdScaling()
{
	static bool bConfigBool = GConfig->GetBoolOrDefault(TEXT("Texture"), TEXT("EnableLegacyAlphaCoverageThresholdScaling"), false, GEditorIni);
	return bConfigBool;
}

FTextureBuildData::FTextureBuildData()
{
	LoadedMainStreamObjectVersion = FUE5MainStreamObjectVersion::LatestVersion;
	SourceColorSettings = FTextureSourceColorSettings();
	AdjustBrightness = 1.0f;
	AdjustBrightnessCurve = 1.0f;
	AdjustVibrance = 0.0f;
	AdjustSaturation = 1.0f;
	AdjustRGBCurve = 1.0f;
	AdjustHue = 0.0f;
	AdjustMinAlpha = 0.0f;
	AdjustMaxAlpha = 1.0f;
	CompressionNoAlpha = 0;
	CompressionForceAlpha = 0;
	CompressionNone = 0;
	CompressFinal = 0;
	DeferCompression = 0;
	CompressionCacheId = FGuid(0, 0, 0, 0);
	LossyCompressionAmount = TLCA_Default;
	MaxTextureSize = 0; // means no limitation
	MipGenSettings = TMGS_FromTextureGroup;
	CompositeTextureMode = CTM_NormalRoughnessToAlpha;
	// this should have defaulted to CTM_Disabled
	//	but it's hard to change now because of UPROPERTY writing deltas to default
	CompositePower = 1.0f;
	bUseLegacyGamma = false;
	bNormalizeNormals = false;
	bIsImporting = false;
	bCustomPropertiesImported = false;
	bDoScaleMipsForAlphaCoverage = false;
	AlphaCoverageThresholds = FVector4(0, 0, 0, 0);
	bUseNewMipFilter = false;
	PaddingColor = FColor::Black;
	bPadWithBorderColor = false;
	ResizeDuringBuildX = 0;
	ResizeDuringBuildY = 0;
	bChromaKeyTexture = false;
	ChromaKeyColor = FColorList::Magenta;
	ChromaKeyThreshold = 1.0f / 255.0f;
#if WITH_EDITOR
	Source.SetOwner(&GetOwner());
#endif
}

void FTextureBuildData::OutdatedKnownCompositeTextureDetected() const
{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	ensureMsgf(
		KnownCompositeTexture == CompositeTexture,
		TEXT("CompositeTexture property overwritten for texture %s without a call to NotifyIfCompositeTextureChanged(). KnownCompositeTexture (%p) != CompositeTexture (%p - %s)"),
		*GetOwner().GetFullName(),
		KnownCompositeTexture,
		CompositeTexture.Get(),
		CompositeTexture ? *CompositeTexture->GetFullName() : TEXT("nullptr")
	);

	// This is a last resort, call the notification now
	FTextureBuildData* MutableThis = const_cast<FTextureBuildData*>(this);
	MutableThis->NotifyIfCompositeTextureChanged();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
}

void FTextureBuildData::NotifyIfCompositeTextureChanged()
{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	if (KnownCompositeTexture != CompositeTexture)
	{
		KnownCompositeTexture = CompositeTexture;
#if WITH_EDITOR
		UTexture::GetHost()->NotifyCompositeTextureChanged(GetOwner());
#endif
	}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
}

void FTextureBuildData::SerializeBuildData(FArchive& Ar, const FStripDataFlags& StripFlags)
{
	UTexture& Texture = GetOwner();
	if (Ar.IsLoading())
	{
		LoadedMainStreamObjectVersion = Ar.CustomVer(FUE5MainStreamObjectVersion::GUID);
	}

	// When new mip filter is ready to be enabled:
	// * change "bUseNewMipFilter = false;" to true in UTexture constructor above
	// * change "bool bUseNewMipFilter = false;" member to true in "UTexture" class, in "Texture.h" file
	// * change "bool bUseNewMipFilter = false;" member to true in "UTextureFactory" class, in "TextureFactory.h" file
	// * change "bUseNewMipFilter(false) to true in "FTextureBuildSettings" constructor, in "TextureCompressorModule.h" file
	// * change "ExistingbUseNewMipFilter = false" to true in UTextureFactory::FactoryCreateBinary method, in "EditorFactories.cpp" file
	// * add "TextureUseNewMipFilter" value in "FUE5MainStreamObjectVersion" enum, in "UE5MainStreamObjectVersion.h" file
	// * uncomment if statement below

	//if (Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::TextureUseNewMipFilter)
	//{
	//	// Old textures should not use new mip filter for maintaining exacty the same output as before (to not increase patch size)
	//	bUseNewMipFilter = false;
	//}

	if (Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::TextureDoScaleMipsForAlphaCoverage)
	{
		// bDoScaleMipsForAlphaCoverage was not transmitted in old versions
		//	and AlphaCoverageThresholds was being incorrectly set to (0,0,0,1)
		check( bDoScaleMipsForAlphaCoverage == false );
	
		if ( AlphaCoverageThresholds != FVector4(0,0,0,0) && AlphaCoverageThresholds != FVector4(0,0,0,1) )
		{
			// AlphaCoverageThresholds is a non-default value, assume that means they wanted it on
			bDoScaleMipsForAlphaCoverage = true;
		}
		else if ( AlphaCoverageThresholds == FVector4(0,0,0,1) )
		{
			// if value is (0,0,0,1)
			//	that was previously incorrectly being set by default and enabling alpha coverage processing
			// we don't want that, but to optionally preserve old behavior you can set a config option
			bDoScaleMipsForAlphaCoverage = IsEnableLegacyAlphaCoverageThresholdScaling();
		}
	}

	if (!StripFlags.IsEditorDataStripped())
	{
#if WITH_EDITOR
		FScopeLock BulkDataExclusiveScope(&Source.BulkDataLock.Get());
#endif

		if (Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::VirtualizedBulkDataHaveUniqueGuids)
		{
			if (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::TextureSourceVirtualization)
			{
				FByteBulkData TempBulkData;
				TempBulkData.Serialize(Ar, &Texture);

#if WITH_EDITOR
				FGuid LegacyPersistentId = Source.GetId();
				Source.BulkData.CreateFromBulkData(TempBulkData, LegacyPersistentId, &Texture);
#endif
			}
			else
			{
				Source.BulkData.Serialize(Ar, &Texture, false /* bAllowRegister */);
				Source.BulkData.CreateLegacyUniqueIdentifier(&Texture);
			}

		}
		else
		{
			Source.BulkData.Serialize(Ar, &Texture);
		}
	}

	if (Ar.IsLoading())
	{
		// EnsureBlocksAreSorted here should do nothing, because it only sets them if they were not saved
		//	if they were saved, they are not changed
		// this mainly acts to create a BlockDataOffsets array for legacy non-UDIM textures that had none
#if WITH_EDITOR
		Source.EnsureBlocksAreSorted();
#endif

		if (Ar.UEVer() < VER_UE4_TEXTURE_LEGACY_GAMMA)
		{
			bUseLegacyGamma = true;
		}
	}

	if (Ar.IsLoading())
	{
		// bPNGCompressed is now deprecated and CompressionFormat should be used to detect PNG compression
		// update old assets that did not have CompressionFormat set
		// 
		// - In old versions, CompressionFormat did not exist (so it will load in as None), and bPNGCompressed is used
		//   as the source to set CompressionFormat
		// - In new versions, bPNGCompressed is deprecated, never written (so will load as false), and CompressionFormat
		//   is the authoritative source on whether something is a PNG or not.
		// - In between, for a while after CompressionFormat was introduced, a bug meant that textures that were flagged 
		//   as !bPNGCompressed, had their compression format set to PNG, but did not actually contain compressed data. Fix these up.
		//   this bug only existed up to version TextureSourceVirtualization, but it could be carried forward to later asset versions
		//   until this fixup was added
		//
		// Now, the separate bPNGCompressed is gone (to avoid further desyncs like this) and we make sure
		// that CompressionFormat always matches the contents.	

		if (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::VolumetricCloudReflectionSampleCountDefaultUpdate
			&& !Source.bPNGCompressed_DEPRECATED
			&& Source.CompressionFormat == TSCF_PNG)
		{
			UE_LOGF(LogTexture, Display, "Texture \"%ls\" has CompressionFormat=PNG but not bPNGCompressed, assuming texture is actually uncompressed.", *Texture.GetPathName());
			Source.CompressionFormat = TSCF_None;
		}

		if ( Source.bPNGCompressed_DEPRECATED )
		{
			if ( Source.CompressionFormat == TSCF_None )
			{
				// loaded with deprecated "bPNGCompressed" (but not the newer CompressionFormat)
				// change to CompressionFormat PNG
				// this is expected on assets older than the CompressionFormat field
				Source.CompressionFormat = TSCF_PNG;
			}
#if WITH_EDITOR
			else if ( Source.CompressionFormat != TSCF_PNG )
			{
				UE_LOGF(LogTexture, Warning, "Texture \"%ls\" has CompressionFormat=%d=%ls with bPNGCompressed, ignoring bPNGCompressed.", 
					*Texture.GetPathName(), (int)Source.CompressionFormat, *Source.GetSourceCompressionAsString() );
			}
#endif
		}
		
		// bPNGCompressed_DEPRECATED is not kept in sync with CompressionFormat any more, do not check it after this point
		Source.bPNGCompressed_DEPRECATED = false;

#if WITH_EDITOR
		if ( Source.GetFormat() == TSF_RGBA8_DEPRECATED
			|| Source.GetFormat() == TSF_RGBE8_DEPRECATED )
		{
			// ensure that later code doesn't ever see the _DEPRECATED formats

			// needs RB swap
			// force BulkData to become resident
			// do the swap on the bits
			// change format to swapped version
			// these formats are incredibly rare and old
			// just warn and change the enum but don't swap the bits
			// will appear RB swapped until reimported
			UE_LOGF(LogTexture, Warning, "TextureSource is a deprecated RB swapped format, needs reimport!: %ls", *Texture.GetPathName());
		
			for(int i=0;i<Source.LayerFormat.Num();i++)
			{
				if ( Source.LayerFormat[i] == TSF_RGBA8_DEPRECATED )
				{
					Source.LayerFormat[i] = TSF_BGRA8;
				}
				else if ( Source.LayerFormat[i] == TSF_RGBE8_DEPRECATED )
				{
					Source.LayerFormat[i] = TSF_BGRE8;
				}
			}
		}
#endif

		// CTM_MAX is mis-named, it's actually one higher than the maximum valid value
		if ( (uint32)CompositeTextureMode >= (uint32)CTM_MAX )
		{
			UE_LOGF(LogTexture, Warning, "CompositeTextureMode was invalid in uasset, disabled.  Fix content and re-save : %ls", *Texture.GetPathName());
			
			CompositeTextureMode = CTM_Disabled;
		}
	}

#if WITH_EDITOR
	NotifyIfCompositeTextureChanged();
#endif

	if (Ar.IsLoading() && Texture.GetTextureClass() == ETextureClass::Cube && Source.GetNumSlices() == 1 && MaxTextureSize == 0 && Ar.CustomVer(FReleaseObjectVersion::GUID) < FReleaseObjectVersion::LonglatTextureCubeDefaultMaxResolution)
	{
		// Previously default maximum resolution for cubemaps generated from long-lat sources was set to 512 pixels in the texture building code.
		// This value is now explicitly set for cubemaps loaded from earlier versions of the stream in order to avoid texture rebuild.
		MaxTextureSize = 512;
		UE_LOGF(LogTexture, Log, "Default maximum texture size for cubemaps generated from long-lat sources has been changed from 512 to unlimited. In order to preserve old behavior for '%ls', its maximum texture size has been explicitly set to 512.", *Texture.GetPathName());
	}
}

void FTextureBuildData::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	const UTexture& Texture = GetOwner();
#if WITH_EDITOR
	Context.AddTag(UObject::FAssetRegistryTag("SourceCompression", Source.GetSourceCompressionAsString(), UObject::FAssetRegistryTag::TT_Alphabetical));

	Context.AddTag(UObject::FAssetRegistryTag("SourceFormat", 
		StaticEnum<ETextureSourceFormat>()->GetDisplayNameTextByValue(Source.GetFormat()).ToString(),
		UObject::FAssetRegistryTag::TT_Alphabetical));
	
	Context.AddTag(UObject::FAssetRegistryTag("IsSourceValid", Source.IsValid() ? TEXT("True") : TEXT("False"), UObject::FAssetRegistryTag::TT_Alphabetical));

	if (Texture.GetTextureClass() == ETextureClass::Cube)
	{
		// Our source may be a LongLat cubemap which is a single texture
		const TCHAR* SourceFaceCount = Source.IsLongLatCubemap() ? TEXT("") : TEXT("x6");
		Context.AddTag(UObject::FAssetRegistryTag("Dimensions", FString::Printf(TEXT("%dx%d%s"), (int32)Source.GetSizeX(), (int32)Source.GetSizeY(), SourceFaceCount), UObject::FAssetRegistryTag::TT_Dimensional));
	}
#endif

	const FString PowerOfTwoModeStr = StaticEnum<ETexturePowerOfTwoSetting::Type>()->GetNameStringByValue(static_cast<int64>(PowerOfTwoMode));
	Context.AddTag(UObject::FAssetRegistryTag("PowerOfTwoMode", *PowerOfTwoModeStr, UObject::FAssetRegistryTag::TT_Alphabetical));
	const FString MipGenSettingsStr = StaticEnum<TextureMipGenSettings>()->GetNameStringByValue(static_cast<int64>(MipGenSettings));
	Context.AddTag(UObject::FAssetRegistryTag("MipGenSettings", *MipGenSettingsStr, UObject::FAssetRegistryTag::TT_Alphabetical));
	Context.AddTag(UObject::FAssetRegistryTag("MaxTextureSize", FString::FromInt(MaxTextureSize), UObject::FAssetRegistryTag::TT_Numerical));
}

bool FTextureBuildData::IsPossibleToStream() const
{
	const UTexture& Texture = GetOwner();
	if (!Texture.GetOutermost()->HasAnyPackageFlags(PKG_FilterEditorOnly))
	{
		// MipGenSettings is WITH_EDITORONLY_DATA, if we touch it here without checking we always get default values rather than
		// what users specified
		if ( MipGenSettings == TMGS_NoMipmaps ) 
		{
			return false;
		}
	}
#if WITH_EDITOR
	// VirtualTextureStreaming can be true here and we will still stream if VT is disabled
	
	if ( Source.IsValid() )
	{
		// turn off streaming for non-pow2 sources :

		// note: this replicates the legacy logic, but it is not actually correct
		//	for example it does not account for options like ResizeToSpecific
		// more correct would be to use GetBuiltTextureSize here.

		// AreAllBlocksPowerOfTwo only checks XY :
		bool bIsPowerOfTwo = Source.AreAllBlocksPowerOfTwo();
		if ( ! FMath::IsPowerOfTwo(Source.GetVolumeSizeZ()) )
		{
			bIsPowerOfTwo = false;
		}
		if ( PowerOfTwoMode != ETexturePowerOfTwoSetting::None )
		{
			bIsPowerOfTwo = true;
			// @@ not correct for ETexturePowerOfTwoSetting::ResizeToSpecificResolution
		}
		if ( Source.IsLongLatCubemap() )
		{
			// longlat cube always generates pow2 output
			bIsPowerOfTwo = true;
		}
		if ( ! bIsPowerOfTwo )
		{
			return false;
		}
	}
#endif

	return true;
}

#if WITH_EDITOR

static TArray<UTexture*> GetTexturesAffectedByTexture(UTexture& Texture)
{
	return UTexture::GetHost()->GetTexturesAffectedByTexture(Texture);
}

static FName CachedGetLatestOodleSdkVersion()
{
	static struct DoOnceGetLatestSdkVersion
	{
		FName Value;

		DoOnceGetLatestSdkVersion() : Value( GetLatestOodleTextureSdkVersion() )
		{
		}
	} Once;

	return Once.Value;
}

static FName ConditionalGetPrefixedFormat(FName TextureFormatName, const ITargetPlatformSettings* TargetPlatformSettings, bool bOodleTextureSdkVersionIsNone)
{
#if WITH_EDITOR

	// "TextureCompressionFormat" specifies the Oodle Texture plugin to use for textures with OodleTextureSdkVersion == None
	//		versioned textures always use TFO
	//		TextureCompressionFormat can specify a pre-TFO plugin if desired
	// 
	// if you want Oodle Texture encoding,
	// TextureCompressionFormat is required, TextureCompressionFormatWithVersion is optional

	FString TextureCompressionFormat;
	bool bHasFormat = TargetPlatformSettings->GetConfigSystem()->GetString(TEXT("AlternateTextureCompression"), TEXT("TextureCompressionFormat"), TextureCompressionFormat, GEngineIni);
	bHasFormat = bHasFormat && ! TextureCompressionFormat.IsEmpty();
	
	if ( bHasFormat )
	{
		if ( ! bOodleTextureSdkVersionIsNone )
		{
			//	new (optional) pref : TextureCompressionFormatWithVersion
			FString TextureCompressionFormatWithVersion;
			bool bHasFormatWithVersion = TargetPlatformSettings->GetConfigSystem()->GetString(TEXT("AlternateTextureCompression"), TEXT("TextureCompressionFormatWithVersion"), TextureCompressionFormatWithVersion, GEngineIni);
			bHasFormatWithVersion = bHasFormatWithVersion && ! TextureCompressionFormatWithVersion.IsEmpty();
			if ( bHasFormatWithVersion )
			{
				TextureCompressionFormat = TextureCompressionFormatWithVersion;
			}
			else
			{
				// if TextureCompressionFormatWithVersion is not set,
				// TextureCompressionFormatWithVersion is automatically set to "TextureFormatOodle"
				// new textures with version field will use TFO (if "TextureCompressionFormat" field exists)

				TextureCompressionFormat = TEXT("TextureFormatOodle");

				UE_CALL_ONCE( [&](){
					UE_LOGF(LogTexture, Verbose, "AlternateTextureCompression/TextureCompressionFormatWithVersion not specified, using %ls.", *TextureCompressionFormat);
				} );
			}
		}

		ITextureFormatModule * TextureFormatModule = FModuleManager::LoadModulePtr<ITextureFormatModule>(*TextureCompressionFormat);

		if ( TextureFormatModule )
		{
			ITextureFormat* TextureFormat = TextureFormatModule->GetTextureFormat();
					
			if ( TextureFormat )
			{
				FString FormatPrefix = TextureFormat->GetAlternateTextureFormatPrefix();
				check( ! FormatPrefix.IsEmpty() );
			
				FName NewFormatName(FormatPrefix + TextureFormatName.ToString());

				// check that prefixed name is one we support
				// only apply prefix if it is in list
				TArray<FName> SupportedFormats;
				TextureFormat->GetSupportedFormats(SupportedFormats);

				if (SupportedFormats.Contains(NewFormatName))
				{
					return NewFormatName;
				}
			}
			else
			{
				UE_CALL_ONCE( [&](){
						UE_LOGF(LogTexture, Warning, "AlternateTextureCompression specified, Module found, but no TextureFormat : %ls.", *TextureCompressionFormat);
				} );
			}
		}
		else
		{
			UE_CALL_ONCE( [&](){
				UE_LOGF(LogTexture, Warning, "AlternateTextureCompression specified but Module not found: %ls.", *TextureCompressionFormat);
			} );
		}
	}
#endif

	return TextureFormatName;
}
static FName ConditionalGetPrefixedFormat(FName TextureFormatName, const ITargetPlatform* TargetPlatform, bool bOodleTextureSdkVersionIsNone)
{
	return ConditionalGetPrefixedFormat(TextureFormatName, TargetPlatform->GetTargetPlatformSettings(), bOodleTextureSdkVersionIsNone);
}

void FTextureBuildData::SetModernSettingsForNewOrChangedTexture()
{
	UTexture& Texture = GetOwner();
	Texture.UpdateOodleTextureSdkVersionToLatest();

	// here we can change values that must have different defaults for backwards compatibility
	// we set them to the new desired value here, the Texture constructor sets the legacy value
	
	if ( GetCompositeTexture() == nullptr )
	{
		CompositeTextureMode = CTM_Disabled;
	}

	// set AlphaCoverageThresholds to a better default than zero :
	if ( bDoScaleMipsForAlphaCoverage == false && AlphaCoverageThresholds == FVector4(0,0,0,0) )
	{
		AlphaCoverageThresholds = FVector4(0, 0, 0, 0.75f);
	}

	// bNormalizeNormals is ignored if we're not a normal map
	bNormalizeNormals = true;
	
	bUseNewMipFilter = true;
}

void FTextureBuildData::ExportCustomProperties(FOutputDevice& Out, uint32 Indent)
{
	UTexture& Texture = GetOwner();
	if (Texture.HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}

	// Texture source data export : first, make sure it is ready for export :
	Texture.FinishCachePlatformData();

	Source.ExportCustomProperties(Out, Indent);

	Out.Logf(TEXT("\r\n"));
}

void FTextureBuildData::ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn)
{
	UTexture& Texture = GetOwner();
	Source.ImportCustomProperties(SourceText, Warn);

	Texture.BeginCachePlatformData();

	bCustomPropertiesImported = true;
}

void FTextureBuildData::PostEditImport()
{
	UTexture& Texture = GetOwner();
	bIsImporting = true;

	if (bCustomPropertiesImported)
	{
		Texture.FinishCachePlatformData();
	}
}

bool FTextureBuildData::CanEditChange(const FProperty* InProperty) const
{
	const UTexture& Texture = GetOwner();
	const FName PropertyName = InProperty->GetFName();

	// Only enable chromatic adapation method when the white points differ.
	if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FTextureSourceColorSettings, ChromaticAdaptationMethod))
	{
		if (SourceColorSettings.ColorSpace == ETextureColorSpace::TCS_None)
		{
			return false;
		}

		return !UTexture::GetHost()->GetWhiteChromaticityCoordinate().Equals(SourceColorSettings.WhiteChromaticityCoordinate);
	}
	return true;
}

void FTextureBuildData::UpdateOodleTextureSdkVersionToLatest(bool bDoPrePostEditChangeIfChanging)
{
	UTexture& Texture = GetOwner();
	FName LatestVersion = CachedGetLatestOodleSdkVersion();
	if ( OodleTextureSdkVersion == LatestVersion )
	{
		return;
	}

	if ( bDoPrePostEditChangeIfChanging )
	{
		Texture.PreEditChange(nullptr);
	}

	// OodleTextureSdkVersion = get latest sdk version
	//	this needs to get the actual version number so it will be IO'd frozen (not just "latest")
	OodleTextureSdkVersion = LatestVersion;
	
	if ( bDoPrePostEditChangeIfChanging )
	{
		Texture.PostEditChange();
	}
}

void FTextureBuildData::ValidateSettingsAfterImportOrEdit(bool* pRequiresNotifyMaterials)
{
	UTexture& Texture = GetOwner();
	bool bRequiresNotifyMaterialsDummy = false;
	bool & bRequiresNotifyMaterials = pRequiresNotifyMaterials ? *pRequiresNotifyMaterials : bRequiresNotifyMaterialsDummy;

	// calling ValidateSettingsAfterImportOrEdit if all settings are already valid should be a nop
	// if you call ValidateSettingsAfterImportOrEdit twice, the second should do nothing

	// this will be called by PostEditChange() with no arg
		
#if WITH_EDITORONLY_DATA

	// GetMaximumDimension is virtual, for the current texture type, on the current (host) RHI
	//	not really right to ever be using it, queries should be about the target platform
	// GetMaximumDimensionOfNonVT is just a constant 16384
	// beware GetMaximumDimension() can be over 16384 but we don't support that; it should always be clamepd
	const int32 RHIMaximumDimension = FMath::Min<int32>(Texture.GetMaximumDimension(),Texture.GetMaximumDimensionOfNonVT());
	check( RHIMaximumDimension > 0 );

	if (Source.IsValid()) // we can have an empty source if the last source in a texture2d array is removed via the editor.
	{
		if ( MipGenSettings == TMGS_LeaveExistingMips && PowerOfTwoMode != ETexturePowerOfTwoSetting::None )
		{
			// power of 2 padding or stretching is not allowed with LeaveExistingMips
			UE_LOGF(LogTexture, Display, "Texture padding or resizing cannot be used with LeaveExistingMips, disabled. (%ls)", *Texture.GetName());

			PowerOfTwoMode = ETexturePowerOfTwoSetting::None;
		}

		// PadToPow2 for CubeMaps will almost never do something useful, but go ahead and allow it
		// PowerOfTwo actions on LongLat CubeMaps act on the source *before* converting to a cube
		//	 which is pretty pointless (output cube will always be pow2 anyway)
		//	 but again, allow it if it's requested
		
		if ( PowerOfTwoMode == ETexturePowerOfTwoSetting::ResizeToSpecificResolution && Texture.GetTextureClass() != ETextureClass::TwoD )
		{
			// currently resizing is only supported for 2D textures, but can be implemented for other types of textures in the future
			UE_LOGF(LogTexture, Display, "Currently resizing is only supported for Texture2D, forcing PowerOfTwoMode to None. (%ls)", *Texture.GetName());

			PowerOfTwoMode = ETexturePowerOfTwoSetting::None;
		}

		ResizeDuringBuildX = FMath::Max(0, FMath::Min(RHIMaximumDimension, ResizeDuringBuildX));
		ResizeDuringBuildY = FMath::Max(0, FMath::Min(RHIMaximumDimension, ResizeDuringBuildY));

		// IsPowerOfTwo only checks XY
		bool bIsPowerOfTwo = Source.AreAllBlocksPowerOfTwo();
		if ( ! FMath::IsPowerOfTwo(Source.GetVolumeSizeZ()) )
		{
			bIsPowerOfTwo = false;
		}
		if ( PowerOfTwoMode != ETexturePowerOfTwoSetting::None )
		{
			bIsPowerOfTwo = true;
		}
		if ( Source.IsLongLatCubemap() )
		{
			// longlat cube always generates pow2 output
			bIsPowerOfTwo = true;
		}
		// ?? bug ?? bIsPowerOfTwo does not consider ResizeDuringBuildX

		// note: NeverStream used to be turned on here if !bIsPowerOfTwo
		//	now we leave it off to reflect artist intent, and rely on it being set at runtime by IsPossibleToStream
		
		const int32 LargerSourceDimension = FMath::Max( Source.GetSizeX() , Source.GetSizeY() );
		bool bLargeTextureMustBeVT = LargerSourceDimension > Texture.GetMaximumDimensionOfNonVT();

		// note : checking the VirtualTextureStreaming without checking the TargetPlatform is potentially buggy
		//	if the VT-enabled-ness of the platforms is not all the same as the Editor host platform

		if ( Texture.VirtualTextureStreaming && ! Texture.IsVirtualTexturingEnabled() )
		{
			// VT was turned on for this texture, but off for the project
			//	fix it now, turn off on the texture:
			UE_LOGF(LogTexture, Display, "Texture %ls was VT, but VT is off on the project, turning off on texture.", *Texture.GetName());
			Texture.VirtualTextureStreaming = false;
			bRequiresNotifyMaterials = true;
		}

		if ( bLargeTextureMustBeVT && ! Texture.VirtualTextureStreaming && ( MaxTextureSize == 0 || MaxTextureSize > RHIMaximumDimension ) )
		{
			if ( Texture.IsVirtualTexturingEnabled() )
			{
				if ( Texture.GetTextureClass() == ETextureClass::TwoD )
				{
					UE_LOGF(LogTexture, Display, "Large Texture %ls Dimension=%d changed to VT; to disable VT set MaxTextureSize first", *Texture.GetName(), LargerSourceDimension);
					Texture.VirtualTextureStreaming = true;
					bRequiresNotifyMaterials = true;
				}
				else
				{
					UE_LOGF(LogTexture, Warning, "Large Texture %ls Dimension=%d needs to be VT but is not 2d, changing MaxTextureSize", *Texture.GetName(), LargerSourceDimension);
				
					MaxTextureSize = RHIMaximumDimension;
				}
			}
			else
			{
				UE_LOGF(LogTexture, Warning, "Large Texture %ls Dimension=%d must be VT but VirtualTextures are disabled, changing MaxTextureSize", *Texture.GetName(), LargerSourceDimension);

				MaxTextureSize = RHIMaximumDimension;
			}
		}
	
		if (Texture.VirtualTextureStreaming)
		{
			// note: does not check CVAR VT enabled! may not actually be VT

			if (!bIsPowerOfTwo)
			{
				if ( bLargeTextureMustBeVT || Source.GetNumBlocks() > 1 )
				{
					UE_LOGF(LogTexture, Warning, "Large VT \"%ls\", must be padded to power-of-2 for VT support (%" INT64_FMT "x%" INT64_FMT ")", *Texture.GetName(), Source.GetSizeX(),Source.GetSizeY());
					// VT nonpow2 will fail to build
					// force it into a state that will succeed? or just let it fail?
					// you can either pad to pow2 or set MaxTextureSize and turn off VT
					PowerOfTwoMode = ETexturePowerOfTwoSetting::PadToPowerOfTwo;
				}
				else
				{
					UE_LOGF(LogTexture, Warning, "VirtualTextureStreaming not supported for \"%ls\", texture size is not a power-of-2", *Texture.GetName());
					Texture.VirtualTextureStreaming = false;
					bRequiresNotifyMaterials = true;
				}
			}

			if (Texture.LODGroup == TEXTUREGROUP_ColorLookupTable)
			{
				UE_LOGF(LogTexture, Warning, "VirtualTextureStreaming is not compatible with ColorLookupTable LODGroup as virtual textures require mips (%ls)", *Texture.GetName());
				Texture.VirtualTextureStreaming = false;
				bRequiresNotifyMaterials = true;
			}

			// VTs require mips as VT memory management assumes 1:1 texel/pixel mapping, which requires mips to enforce.
			if (MipGenSettings == TMGS_NoMipmaps)
			{
				UE_LOGF(LogTexture, Display, "Virtual textures require mips and MipGenSettings is NoMipmaps: Forcing to SimpleAverage (%ls)", *Texture.GetName());
				MipGenSettings = TMGS_SimpleAverage;
			}
		}

		// Make sure settings are correct for LUT textures.
		if (Texture.LODGroup == TEXTUREGROUP_ColorLookupTable)
		{
			if ( MipGenSettings != TMGS_NoMipmaps || Texture.SRGB != false )
			{
				MipGenSettings = TMGS_NoMipmaps;
				Texture.SRGB = false;
				bRequiresNotifyMaterials = true;
			}
		}
	} // end if valid source
#endif // #if WITH_EDITORONLY_DATA

	// check TC_ CompressionSettings that should have SRGB off
	const bool bPreventSRGB = Texture.CompressionSettings == TC_Alpha || Texture.CompressionSettings == TC_Normalmap || Texture.CompressionSettings == TC_Masks || 
		UE::TextureDefines::IsHDR(Texture.CompressionSettings);
	if (bPreventSRGB && Texture.SRGB == true)
	{
		Texture.SRGB = false;
		bRequiresNotifyMaterials = true;
	}

#if WITH_EDITORONLY_DATA
	if ( ! Texture.SRGB )
	{
		// bUseLegacyGamma will be ignored if SRGB is off
		// go ahead and switch it off
		bUseLegacyGamma = false;
	}

	if (MaxTextureSize <= 0)
	{
		MaxTextureSize = 0;
	}
	else
	{
		MaxTextureSize = FMath::Min<int32>(FMath::RoundUpToPowerOfTwo(MaxTextureSize), RHIMaximumDimension);
	}
#endif
	
	Texture.NumCinematicMipLevels = FMath::Max<int32>( Texture.NumCinematicMipLevels, 0 );
}

void FTextureBuildData::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	UTexture& Texture = GetOwner();
	TRACE_CPUPROFILER_EVENT_SCOPE(UTexture_PostEditChangeProperty);

	Texture.UStreamableRenderAsset::PostEditChangeProperty(PropertyChangedEvent);

	ON_SCOPE_EXIT
	{
		// PostEditChange is the last step in the import sequence (PreEditChange/PostEditImport/PostEditChange, called twice : see further details) so reset the import-related flags here:
		bIsImporting = false;
		bCustomPropertiesImported = false;
	};

	// When PostEditChange is called as part of the import process (PostEditImport has just been called), it may be called twice : once for the (sub-)object declaration, and once for the definition, the latter being 
	//  when ImportCustomProperties is called. Because texture bulk data is only being copied to in ImportCustomProperties, it's invalid to do anything the first time so we postpone it to the second call :
	if (bIsImporting && !bCustomPropertiesImported)
	{
		return;
	}

	// assume there was a change that needs a new lighting guid :
	Texture.SetLightingGuid();

	// Determine whether any property that requires recompression of the texture, or notification to Materials has changed.
	bool RequiresNotifyMaterials = false;
	bool DeferCompressionWasEnabled = false;
	bool bInvalidatesMaterialShaders = true;	// too conservative, but as to not change the current behavior

	FProperty* PropertyThatChanged = PropertyChangedEvent.Property;
	
	Texture.ValidateSettingsAfterImportOrEdit(&RequiresNotifyMaterials);

	if ( PropertyThatChanged == nullptr && RequiresNotifyMaterials )
	{
		// if RequiresNotifyMaterials was turned on by Validate
		// for a PostEditChange() with no Property
		// no need to Notify
		// @@ ?? what ? that doesn't seem right, if Validate changed VirtualStreaming you do need to notify
		RequiresNotifyMaterials = false;
	}

	if( PropertyThatChanged )
	{
		static const FName CompressionSettingsName = GET_MEMBER_NAME_CHECKED(UTexture, CompressionSettings);
		static const FName LODGroupName = GET_MEMBER_NAME_CHECKED(UTexture, LODGroup);
		static const FName DeferCompressionName = GET_MEMBER_NAME_CHECKED(FTextureBuildData, DeferCompression);
		static const FName SrgbName = GET_MEMBER_NAME_CHECKED(UTexture, SRGB);
		static const FName VirtualTextureStreamingName = GET_MEMBER_NAME_CHECKED(UTexture, VirtualTextureStreaming);
		static const FName FilterName = GET_MEMBER_NAME_CHECKED(UTexture, Filter);
#if WITH_EDITORONLY_DATA
		static const FName SourceColorSpaceName = GET_MEMBER_NAME_CHECKED(FTextureSourceColorSettings, ColorSpace);
		static const FName CompressionQualityName = GET_MEMBER_NAME_CHECKED(FTextureBuildData, CompressionQuality);
		static const FName OodleTextureSdkVersionName = GET_MEMBER_NAME_CHECKED(FTextureBuildData, OodleTextureSdkVersion);
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		static const FName CompositeTextureName = GET_MEMBER_NAME_CHECKED(FTextureBuildData, CompositeTexture);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif //WITH_EDITORONLY_DATA

		const FName PropertyName = PropertyThatChanged->GetFName();

		if ((PropertyName == CompressionSettingsName) ||
			(PropertyName == FilterName) ||
			(PropertyName == LODGroupName) ||
			(PropertyName == SrgbName))
		{
			RequiresNotifyMaterials = true;
			
			if (PropertyName == LODGroupName)
			{
				// should this be in Validate ? or only when switching to this LODGroup ? (allowing change after)
				if (Texture.LODGroup == TEXTUREGROUP_8BitData)
				{
					Texture.CompressionSettings = TC_VectorDisplacementmap;
					Texture.SRGB = false;
					Texture.Filter = TF_Default;
					MipGenSettings = TMGS_FromTextureGroup;
				}
				else if (Texture.LODGroup == TEXTUREGROUP_16BitData)
				{
					Texture.CompressionSettings = TC_HDR;
					Texture.SRGB = false;
					Texture.Filter = TF_Default;
					MipGenSettings = TMGS_FromTextureGroup;
				}
				else if ( (uint32)Texture.LODGroup >= (uint32)TEXTUREGROUP_MAX )
				{
					// "MAX" is actually the count and not a valid value
					// UE enum code is inconsistent about handling this, sometimes it treats TEXTUREGROUP_MAX as a settable value

					UE_LOGF(LogTexture, Warning, "LODGroup was invalid in uasset [%d vs num=%d], changled to 0.  Fix content and re-save : %ls", 
						(int)Texture.LODGroup,(int)TEXTUREGROUP_MAX,*Texture.GetPathName());
			
					Texture.LODGroup = (TextureGroup)0;
				}
			}
		}
		else if (PropertyName == DeferCompressionName)
		{
			DeferCompressionWasEnabled = DeferCompression;
		}
#if WITH_EDITORONLY_DATA
		else if (PropertyName == SourceColorSpaceName)
		{
			SourceColorSettings.UpdateColorSpaceChromaticities();
		}
		else if (PropertyName == CompressionQualityName)
		{
			RequiresNotifyMaterials = true;
			bInvalidatesMaterialShaders = false;
		}
		else if (PropertyName == VirtualTextureStreamingName)
		{
			RequiresNotifyMaterials = true;
		}
		else if (PropertyName == OodleTextureSdkVersionName)
		{
			// if you write "latest" in editor it becomes the number of the latest version
			static const FName NameLatest("latest");
			static const FName NameCurrent("current");
			if ( OodleTextureSdkVersion == NameLatest || OodleTextureSdkVersion == NameCurrent )
			{
				OodleTextureSdkVersion = CachedGetLatestOodleSdkVersion();
			}
		}
		else if ( PropertyName == CompositeTextureName )
		{
			PRAGMA_DISABLE_DEPRECATION_WARNINGS
			if (CompositeTexture && CompositeTexture->GetPartial<FTextureBuildData>().CompositeTexture == &Texture)
			{
				UE_LOGF(LogTexture, Warning, "Cycle detected: Requested composite texture has this texture as its composite texture!");
				CompositeTexture = nullptr;
			}
			PRAGMA_ENABLE_DEPRECATION_WARNINGS
			NotifyIfCompositeTextureChanged();
		}
#endif //WITH_EDITORONLY_DATA
	}

	// PostEditChange() with no property is called at load time , which goes in here
	if (!PropertyThatChanged)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UpdateDependentMaterials);

		// Update any material that uses this texture and must force a recompile of cache resource
		UTexture::GetHost()->UpdateDependentMaterials(Texture);
	}

	// If it's a render target, we always need to update the resource, to avoid an assert when rendering to it,
	// due to a mismatch between the render target and scene render.
	if ( (PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) == 0 || Texture.GetTextureClass() == ETextureClass::RenderTarget )
	{
		// Update the texture resource. This will recache derived data if necessary
		// which may involve recompressing the texture.

		// Note for RenderTarget :
		// if PIE is running, this will cause the RenderTarget to refresh
		// if PIE is not running, this will change the RenderTarget to black
		// in some cases you must always do this even if PIE is not running (eg. if changing size or format)
		// but in other cases you could skip this UpdateResource to leave the existing rendertarget contents valid
		// -> not attempting to do that for now

		Texture.UpdateResource();
	}

	// Notify any loaded material instances if changed our compression format
	if (RequiresNotifyMaterials)
	{
		Texture.NotifyMaterials(bInvalidatesMaterialShaders ? UTexture::ENotifyMaterialsEffectOnShaders::Default : UTexture::ENotifyMaterialsEffectOnShaders::DoesNotInvalidate);
	}
		
#if WITH_EDITORONLY_DATA
	// any texture that is referencing this texture as CompositeTexture needs to be informed
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UpdateDependentTextures);

		for (UTexture* Affected : GetTexturesAffectedByTexture(Texture))
		{
			Affected->PostEditChange();
		}
	}
#endif

	for (UAssetUserData* Datum : Texture.AssetUserData)
	{
		if (Datum != nullptr)
		{
			Datum->PostEditChangeOwner(PropertyChangedEvent);
		}
	}
}

void FTextureBuildData::PostInitTextureProperties()
{
	UTexture& Texture = GetOwner();
	// this was set in the constructor :
	// but it can be stomped from the archetype in duplication
	// re-set it now :
	//check( Source.Owner == this );
	Source.SetOwner(&Texture);

	if (!Texture.HasAnyFlags(RF_ClassDefaultObject | RF_NeedLoad))
	{
		// this is for textures that are not being loaded
		// eg. created from code, eg. lightmaps
		// we want them to go ahead and use the latest oodle sdk, since their content is new anyway
		Texture.UpdateOodleTextureSdkVersionToLatest();
	}
}

class FTextureDeterminismHelper : public UE::Cook::IDeterminismHelper
{
public:
	FTextureDeterminismHelper(UTexture* InTexture)
		: Texture(InTexture)
	{
	}

	virtual void ConstructDiagnostics(UE::Cook::IDeterminismConstructDiagnosticsContext& Context) override
	{
		FCbWriter Writer;
		if (UE::TextureBuildUtilities::TryWriteCookDeterminismDiagnostics(Writer, Texture, Context.GetTargetPlatform()))
		{
			Context.AddDiagnostic("UTexture", Writer.Save());
		}
	}

private:
	UTexture* Texture;
};

void FTextureBuildData::PreSave(FObjectPreSaveContext ObjectSaveContext)
{
	UTexture& Texture = GetOwner();
	bool bIsAutosaving = UTexture::GetHost()->IsAutosaving();
	if (!bIsAutosaving && !ObjectSaveContext.IsProceduralSave())
	{
		GWarn->StatusUpdate(0, 0, FText::Format(NSLOCTEXT("UnrealEd", "SavingPackage_CompressingSourceArt", "Compressing source art for texture:  {0}"), FText::FromString(Texture.GetName())));
		Source.Compress();
	}
	
	if (DeferCompression)
	{
		GWarn->StatusUpdate( 0, 0, FText::Format( NSLOCTEXT("UnrealEd", "SavingPackage_CompressingTexture", "Compressing texture:  {0}"), FText::FromString(Texture.GetName()) ) );
		DeferCompression = false;
		Texture.UpdateResource();
	}

	if (ObjectSaveContext.IsDeterminismDebug())
	{
		ObjectSaveContext.RegisterDeterminismHelper(new FTextureDeterminismHelper(&Texture));
	}
}

bool FTextureBuildData::IsPossibleToStreamWhileSaving(const UPackage* SavingPackage) const
{
	const UTexture& Texture = GetOwner();
	// bIsCookedForEditor is the package's PKG_FilterEditorOnly at load time, which a save batch does not change.
	const UPackage* Package = Texture.GetOutermost();
	if (Package != SavingPackage && !Package->bIsCookedForEditor && MipGenSettings == TMGS_NoMipmaps)
	{
		return false;
	}
	return Texture.IsPossibleToStream();
}

void FTextureBuildData::GetDefaultFormatSettings(FTextureFormatSettings& OutSettings) const
{
	const UTexture& Texture = GetOwner();
	OutSettings.CompressionSettings = Texture.CompressionSettings;
	OutSettings.CompressionNone = CompressionNone;
	OutSettings.CompressionNoAlpha = CompressionNoAlpha;
	OutSettings.CompressionForceAlpha = CompressionForceAlpha;
	OutSettings.CompressionYCoCg = Texture.CompressionYCoCg;
	OutSettings.SRGB = Texture.SRGB;
}

void FTextureBuildData::GetLayerFormatSettings(int32 LayerIndex, FTextureFormatSettings& OutSettings) const
{
	const UTexture& Texture = GetOwner();
#if WITH_EDITORONLY_DATA
	check( Source.Owner == &Texture );
#endif

	check(LayerIndex >= 0);
	if (LayerIndex < LayerFormatSettings.Num())
	{
		OutSettings = LayerFormatSettings[LayerIndex];
	}
	else
	{
		Texture.GetDefaultFormatSettings(OutSettings);
	}
}

void FTextureBuildData::SetLayerFormatSettings(int32 LayerIndex, const FTextureFormatSettings& InSettings)
{
	UTexture& Texture = GetOwner();
	check(LayerIndex >= 0);
	if (LayerIndex == 0 && LayerFormatSettings.Num() == 0)
	{
		// Apply layer0 settings directly to texture properties
		Texture.CompressionSettings = InSettings.CompressionSettings;
		CompressionNone = InSettings.CompressionNone;
		CompressionNoAlpha = InSettings.CompressionNoAlpha;
		CompressionForceAlpha = InSettings.CompressionForceAlpha;
		Texture.CompressionYCoCg = InSettings.CompressionYCoCg;
		Texture.SRGB = InSettings.SRGB;
	}
	else
	{
		if (LayerIndex >= LayerFormatSettings.Num())
		{
			FTextureFormatSettings DefaultSettings;
			Texture.GetDefaultFormatSettings(DefaultSettings);
			LayerFormatSettings.Reserve(LayerIndex + 1);
			while (LayerIndex >= LayerFormatSettings.Num())
			{
				LayerFormatSettings.Add(DefaultSettings);
			}
		}
		LayerFormatSettings[LayerIndex] = InSettings;

		// @todo Oodle : inconsistency in SetLayerFormatSettings(0) and possible bug?
		// should SetLayerFormatSettings(0,Settings) always set the base Texture properties?
		// if you call this when you have a LayerFormatSettings[] array, it does not
		// if you query via GetLayerFormatSettings(0) then these settings are seen
		//	but you just get them directly from the texture they are not!
	}
}

void FTextureBuildData::GetBuiltTextureSize(const ITargetPlatformSettings* TargetPlatformSettings, int32& SizeX, int32& SizeY, int32& SizeZ) const
{
	const UTexture& Texture = GetOwner();
	// TargetPlatformControls not currently used
	if ( Source.IsValid() && TargetPlatformSettings )
	{
		FIntPoint SourceSize = Source.GetLogicalSize();
		SizeX = SourceSize.X;
		SizeY = SourceSize.Y;
	
		SizeZ = Source.GetNumSlices();
		if ( Source.IsLongLatCubemap() )
		{
			SizeZ *= 6;
		}
	
		// Volumes mip down Z, other types don't
		ETextureClass TextureClass = Texture.GetTextureClass();
		bool bIsVolume = ( TextureClass == ETextureClass::Volume );
	
		UE::TextureBuildUtilities::GetPowerOfTwoTargetTextureSize(
			SizeX, SizeY, SizeZ,
			bIsVolume, PowerOfTwoMode, ResizeDuringBuildX, ResizeDuringBuildY,
			SizeX, SizeY, SizeZ);

		if (Source.IsLongLatCubemap())
		{
			SizeX = SizeY = UE::TextureBuildUtilities::ComputeLongLatCubemapExtents(SizeX, MaxTextureSize);
		}

		//we need to really have the actual top mip size of output platformdata
		//	(hence the LODBias check below)
		// trying to reproduce here exactly what TextureCompressor + serialization will do = brittle

		if ( MaxTextureSize != 0 )
		{
			while( SizeX > MaxTextureSize || SizeY > MaxTextureSize )
			{
				SizeX = FMath::Max(SizeX>>1,1);
				SizeY = FMath::Max(SizeY>>1,1);
				if ( bIsVolume )
				{
					SizeZ = FMath::Max(SizeZ>>1,1);
				}
			}
		}
	
		const bool bVirtualTextureStreaming = Texture.VirtualTextureStreaming && Texture.IsVirtualTexturingEnabled(TargetPlatformSettings);

		const UTextureLODSettings& LODSettings = UE::TargetPlatformQueries::GetLODSettings(*TargetPlatformSettings);
		const uint32 LODBiasNoCinematics = FMath::Max<int32>(LODSettings.CalculateLODBias(SizeX, SizeY, Texture.GetMinTextureSize(), Texture.GetMaxTextureSize(), Texture.LODGroup, Texture.LODBias, 0, MipGenSettings, bVirtualTextureStreaming, Texture.IsStreamable()), 0);
		SizeX = FMath::Max<int32>(SizeX >> LODBiasNoCinematics, 1);
		SizeY = FMath::Max<int32>(SizeY >> LODBiasNoCinematics, 1);
		if ( bIsVolume )
		{
			SizeZ = FMath::Max<int32>(SizeZ >> LODBiasNoCinematics, 1);
		}
	}
}

FName FTextureBuildData::GetDefaultTextureFormatName(const ITargetPlatformSettings* TargetPlatformSettings, const ITargetPlatformControls* TargetPlatformControls, int32 LayerIndex, bool bSupportCompressedVolumeTexture, bool bSupportFilteredFloat32Textures) const
{
	const UTexture& Texture = GetOwner();
	FName TextureFormatName = NAME_None;

	// Supported texture format names.
	static FName NameDXT1("DXT1");
	static FName NameDXT5("DXT5");
	static FName NameDXT5n("DXT5n");
	static FName NameAutoDXT("AutoDXT");
	static FName NameBC4("BC4");
	static FName NameBC5("BC5");
	static FName NameBGRA8("BGRA8");
	static FName NameXGXR8("XGXR8");
	static FName NameG8("G8");
	static FName NameG16("G16");
	static FName NameVU8("VU8");
	static FName NameRGBA16F("RGBA16F");
	static FName NameRGBA32F("RGBA32F");
	static FName NameR16F("R16F");
	static FName NameR32F("R32F");
	static FName NameBC6H("BC6H");
	static FName NameBC7("BC7");
	static FName NameR5G6B5("R5G6B5");
	static FName NameA1RGB555("A1RGB555");
	

	check(TargetPlatformSettings);

	FTextureFormatSettings FormatSettings;
	Texture.GetLayerFormatSettings(LayerIndex, FormatSettings);

	const ETextureSourceFormat SourceFormat = Source.GetFormat(LayerIndex);

	// output format is primarily determined from the CompressionSettings (TC)

	// see if compression needs to be forced off even if requested :
	bool bNoCompression = FormatSettings.CompressionNone				// Code wants the texture uncompressed.
		|| (TargetPlatformControls->HasEditorOnlyData() && DeferCompression)	// The user wishes to defer compression, this is ok for the Editor only.
		|| (FormatSettings.CompressionSettings == TC_EditorIcon) // TC_EditorIcon is "UserInterface2D"
		|| (Texture.LODGroup == TEXTUREGROUP_ColorLookupTable)	// Textures in certain LOD groups should remain uncompressed.
		|| (Texture.LODGroup == TEXTUREGROUP_Bokeh)
		|| (Texture.LODGroup == TEXTUREGROUP_IESLightProfile)
		|| ((Texture.GetMaterialType() == MCT_VolumeTexture) && !bSupportCompressedVolumeTexture)
		|| FormatSettings.CompressionSettings == TC_EncodedReflectionCapture;

	if (!bNoCompression)
	{
		int32 SizeX,SizeY;
		Texture.GetBuiltTextureSize(TargetPlatformSettings,TargetPlatformControls,SizeX,SizeY);

	
		// Don't compress textures smaller than the DXT block size.
		// Also force uncompressed if size of top mip is not a multiple of 4
		// note that even if top mip is a multiple of 4, lower may not be
		// we can only choose compression if it's supported by all platforms/RHI's (else check TargetPlatform->SupportsFeature)
		// note: does not use the passed-in "BlockSize" parameter, hard coded to 4
		//	 that is correct because ASTC does not require block alignment, only DXTC does which is always a 4-size block
		if ( (SizeX < 4) || (SizeY < 4) || (SizeX % 4 != 0) || (SizeY % 4 != 0) )
		{
			bNoCompression = true;
		}
	}

	bool bUseDXT5NormalMap = false;

	FString UseDXT5NormalMapsString;

	if (TargetPlatformSettings->GetConfigSystem()->GetString(TEXT("SystemSettings"), TEXT("Compat.UseDXT5NormalMaps"), UseDXT5NormalMapsString, GEngineIni))
	{
		bUseDXT5NormalMap = FCString::ToBool(*UseDXT5NormalMapsString);
	}

	// Determine the pixel format of the (un/)compressed texture

	if (FormatSettings.CompressionSettings == TC_LQ)
	{
		bool bLQCompressionSupported = UE::TargetPlatformQueries::SupportsLQCompressionTextureFormat(*TargetPlatformControls);
		if(bLQCompressionSupported)
		{
			TextureFormatName = FormatSettings.CompressionNoAlpha ? NameR5G6B5 : NameA1RGB555;
		}
		else
		{
			TextureFormatName = FormatSettings.CompressionNoAlpha ? NameDXT1 : NameDXT5;
		}
	}
	else if (FormatSettings.CompressionSettings == TC_HDR)
	{
		TextureFormatName = NameRGBA16F;
	}
	else if (FormatSettings.CompressionSettings == TC_HDR_F32)
	{
		TextureFormatName = NameRGBA32F;
	}
	else if (FormatSettings.CompressionSettings == TC_Normalmap)
	{
		TextureFormatName = bUseDXT5NormalMap ? NameDXT5n : NameBC5;
	}
	else if (FormatSettings.CompressionSettings == TC_VectorDisplacementmap)
	{
		TextureFormatName = NameBGRA8;
	}
	else if (FormatSettings.CompressionSettings == TC_Grayscale || 
		FormatSettings.CompressionSettings == TC_Displacementmap)
	{
		// TC_Displacementmap and TC_Grayscale are almost identical
		//	EXCEPT Grayscale sets bReplicateRed (R -> RGB) and DisplacementMap sets bReplicateAlpha (A -> RGBA)
		//	Grayscale reads source R, Displacementmap reads source A
		
		// Grayscale is G8 output, unless source is specifically G16
		//	(eg. RGBA16 source still uses G8 output, not G16)
		if (SourceFormat == TSF_G16)
		{
			TextureFormatName = NameG16;
		}
		else
		{
			TextureFormatName = NameG8;
		}

		/*
		// @todo Oodle: consider alternatively, use G16 for all 16-bit and floating point sources
		if (SourceFormat == TSF_G8 || SourceFormat == TSF_BGRA8)
		{
			TextureFormatName = NameG8;
		}
		else
		{
			// 16 bit or float sources
			TextureFormatName = NameG16;
		}
		*/
	}
	else if ( FormatSettings.CompressionSettings == TC_Alpha)
	{
		TextureFormatName = NameBC4;
	}
	else if (FormatSettings.CompressionSettings == TC_DistanceFieldFont)
	{
		TextureFormatName = NameG8;
	}
	else if ( FormatSettings.CompressionSettings == TC_HDR_Compressed )
	{
		TextureFormatName = NameBC6H;
	}
	else if ( FormatSettings.CompressionSettings == TC_BC7 )
	{
		TextureFormatName = NameBC7;
	}
	else if (FormatSettings.CompressionSettings == TC_HalfFloat)
	{
		TextureFormatName = NameR16F;
	}
	else if (FormatSettings.CompressionSettings == TC_SingleFloat)
	{
		TextureFormatName = NameR32F;
	}
	else if ( FormatSettings.CompressionSettings == TC_Default ||
			FormatSettings.CompressionSettings == TC_Masks )
	{
		if (FormatSettings.CompressionNoAlpha)
		{
			// CompressionNoAlpha changes AutoDXT to DXT1 early
			//	this is unnecessary/redundant, I believe
			//  the later handling of AutoDXT would make this same mapping
			TextureFormatName = NameDXT1;
		}
		else
		{
			// CompressionForceAlpha is applied later, where the bHasAlpha/DetectAlpha check is done and AutoDXT is resolved
			// alternatively it could be mapped immediately to NameDXT5 here.

			TextureFormatName = NameAutoDXT;
		}
	}
	else
	{
		// un-handled CompressionSettings cases will have TextureFormatName == none and go into the bNoCompression branch below
		// alternatively, should TC_EditorIcon be an explicit branch rather than relying on bNoCompression?
		check( TextureFormatName == NAME_None );
	}

	bool bTextureFormatNameIsCompressed =
		(TextureFormatName == NameDXT1) ||
		(TextureFormatName == NameAutoDXT) ||
		(TextureFormatName == NameDXT5) ||
		(TextureFormatName == NameDXT5n) ||
		(TextureFormatName == NameBC4) ||
		(TextureFormatName == NameBC5) ||
		(TextureFormatName == NameBC6H) ||
		(TextureFormatName == NameBC7);
	
	// if !bTextureFormatNameIsCompressed , we already picked an uncompressed format from TC, leave it alone
	if ( (bNoCompression && bTextureFormatNameIsCompressed) || TextureFormatName == NAME_None )
	{
		// TC_EditorIcon & TC_EncodedReflectionCapture weren't handled in the CompressionSettings branches above
		//	so will have FormatName == None and come in here
		
		if (FormatSettings.CompressionSettings == TC_Normalmap && bUseDXT5NormalMap)
		{
			// move R to A like we do for DXT5 normal maps : (NameDXT5n)
			TextureFormatName = NameXGXR8;
		}
		else if (FormatSettings.CompressionSettings == TC_HDR_Compressed )
		{
			TextureFormatName = NameRGBA16F;
		}
		else if (Texture.HasHDRSource(LayerIndex))
		{
			// note that if user actually selected an HDR TC we do not come in here
			// @todo Oodle : consider removing HasHDRSource ; user did not pick an HDR TC output format
			TextureFormatName = NameRGBA16F;
		}
		else if (SourceFormat == TSF_G16 &&
			(FormatSettings.CompressionSettings == TC_Grayscale || FormatSettings.CompressionSettings == TC_Displacementmap) )
		{
			// we can only output one channel formats if TC tells the shader to replicate R to RGB
			//	see ShouldUseGreyScaleEditorVisualization and GetSamplerTypeForTexture
			TextureFormatName = NameG16;
		}
		else if (SourceFormat == TSF_G8 &&
			(FormatSettings.CompressionSettings == TC_Grayscale || FormatSettings.CompressionSettings == TC_Displacementmap) )
		{
			// we can only output one channel formats if TC tells the shader to replicate R to RGB
			//	see ShouldUseGreyScaleEditorVisualization and GetSamplerTypeForTexture
			TextureFormatName = NameG8;
		}
		else
		{
			// note CompressionNoAlpha no longer kills alpha if it's forced to uncompressed (eg. because size is not multiple of 4)
			TextureFormatName = NameBGRA8;
		}
	}

	// fix up stage :

	// Some PC GPUs don't support sRGB read from G8 textures (e.g. AMD DX10 cards on ShaderModel3.0)
	// This solution requires 4x more memory but a lot of PC HW emulate the format anyway
	// note: GrayscaleSRGB is off on all targetplatforms currently
	// someday: I think this could use G16 instead and be half the size
	//	 (that's doing the gamma->linear in the G8->G16 conversion)
	if ((TextureFormatName == NameG8) && FormatSettings.SRGB && !TargetPlatformSettings->SupportsFeature(ETargetPlatformFeatures::GrayscaleSRGB))
	{
		TextureFormatName = NameBGRA8;
	}
	
	// remap 32F to 16F if not supported :
	if ( !bSupportFilteredFloat32Textures &&
		( TextureFormatName == NameR32F || TextureFormatName == NameRGBA32F ) )
	{
		// Texture::Filter can be manually set to TF_Nearest , if it's Default it comes from LOD Group
		//   eg. Nearest for TEXTUREGROUP_ColorLookupTable and TEXTUREGROUP_Pixels2D
		const UTextureLODSettings& LODSettings = UE::TargetPlatformQueries::GetLODSettings(*TargetPlatformSettings);
		ETextureSamplerFilter SamplerFilter = UE::TextureLODSettings::GetSamplerFilter(LODSettings, &Texture);

		if ( SamplerFilter != ETextureSamplerFilter::Point )
		{
			// non-Point filters require remap

			UE_LOGF(LogTexture, Display, "32 bit float texture changed to 16F because Filter is not Nearest and !bSupportFilteredFloat32Textures : %ls", *Texture.GetPathName());

			if (TextureFormatName == NameR32F)
			{
				TextureFormatName = NameR16F;
			}
			else 
			{
				check(TextureFormatName == NameRGBA32F);

				TextureFormatName = NameRGBA16F;
			}			
		}
	}

	// if we are using a placeholder texture, just DXT it with no alpha.
	if (Texture.Availability == ETextureAvailability::CPU)
	{
		TextureFormatName = NameDXT1;
	}

	return TextureFormatName;
}

void FTextureBuildData::GetPlatformTextureFormatNamesWithPrefix(const ITargetPlatform* TargetPlatform, TArray<TArray<FName>>& OutFormats) const
{
	const UTexture& Texture = GetOwner();
	check( OutFormats.Num() == 0 );

	// does GetDefaultTextureFormatNamePerLayer then per-platform remaps , then (optionally) adds platform prefix
	//   (platform prefix implies tiling)
	UE::TargetPlatformQueries::GetTextureFormats(*TargetPlatform, &Texture, OutFormats);

	// almost always == 1, except for Android_Multi, which makes an array of layer formats per variant
	// also OutFormats.Num() == 0 for server-only platforms
	
	// note : FinalizeVirtualTextureLayerFormat can do another set of remaps later; consider moving that here

	// now do optional Oodle prefix after platform remaps :

	bool bOodleTextureSdkVersionIsNone = OodleTextureSdkVersion.IsNone();

	for( TArray<FName> & LayerFormats : OutFormats )
	{
		// conditional prefix only applies the prefix if the prefixed format is supported.
		//	eg. AutoDXT becomes OODLE_AutoDXT but ETC and RGBA8 do not change.
		// The Oodle prefixing & support test should always be last, and no more format remapping should be done after that point.

		for (int32 LayerIndex = 0; LayerIndex < LayerFormats.Num(); ++LayerIndex)
		{
			FName StartName = LayerFormats[LayerIndex];
	
			// can NOT just split name using underscore to get the Platform prefix and Format suffix
			//	because format names have underscores in them (ASTC_ and ETC2_)

			FName WithoutPlatformPrefixName = UE::TextureBuildUtilities::TextureFormatRemovePlatformPrefixFromName(StartName);
			FString WithoutPlatformPrefix = WithoutPlatformPrefixName.ToString();
			checkSlow( StartName.ToString().Find( WithoutPlatformPrefix ) != INDEX_NONE );

			FName ModifiedName = ConditionalGetPrefixedFormat(WithoutPlatformPrefixName, TargetPlatform, bOodleTextureSdkVersionIsNone);
			if ( WithoutPlatformPrefixName != ModifiedName )
			{
				// Got Oodle prefix, now put platform prefix back on :
			
				FString StartNameString = StartName.ToString();
				if ( WithoutPlatformPrefix.Len() < StartNameString.Len() )
				{
					FString PlatformPrefix = StartNameString.Left( StartNameString.Len() - WithoutPlatformPrefix.Len() );
					check( PlatformPrefix + WithoutPlatformPrefix == StartName );

					LayerFormats[LayerIndex] = FName( PlatformPrefix + ModifiedName.ToString() );
					// should now be like PLATFORM_PREFIX_FORMAT
				}
				else
				{
					LayerFormats[LayerIndex] = ModifiedName;
					// should now be like PREFIX_FORMAT
				}
			}
		}
	}

	// result should be :
	//	PLATFORM_PREFIX_FORMAT
	//  (platform and prefix both optional)
}

bool FTextureBuildData::ComputeTextureSourceChannelMinMax(FLinearColor& OutColorMin, FLinearColor& OutColorMax) const
{
	const UTexture& Texture = GetOwner();
	if (Source.HasLayerColorInfo())
	{
		TArray<FTextureSourceLayerColorInfo> LayerColorInfo;
		Source.GetLayerColorInfo(LayerColorInfo);

		// This function only operates on layer 1. 
		OutColorMin = LayerColorInfo[0].ColorMin;
		OutColorMax = LayerColorInfo[0].ColorMax;
		return true;
	}
	else if (Source.ComputeChannelLinearMinMax(0 /* layer index */, OutColorMin, OutColorMax))
	{
		return true;
	}

	UE_LOGF(LogTexture, Error, "ComputeTextureSourceChannelMinMax failed to GetMipImage. (%ls)", *Texture.GetName());
	return false;
}

#endif // WITH_EDITOR

#endif // WITH_EDITORONLY_DATA
