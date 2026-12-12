// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/Texture.h"
#include "Engine/TextureSourceColorSettings.h"
#include "RenderCooker/TextureSource.h"

#include "TextureBuildData.generated.h"

#define UE_API RENDERCOOKER_API

/**
 * Collection of values that contribute to pixel format chosen for texture
 */
USTRUCT()
struct FTextureFormatSettings
{
	GENERATED_USTRUCT_BODY()

	FTextureFormatSettings()
		: CompressionSettings(TC_Default)
		, CompressionNoAlpha(false)
		, CompressionForceAlpha(false)
		, CompressionNone(false)
		, CompressionYCoCg(false)
		, SRGB(false)
	{}

	bool operator==(const FTextureFormatSettings& other) const = default;

	UPROPERTY()
	TEnumAsByte<enum TextureCompressionSettings> CompressionSettings;

	UPROPERTY()
	uint8 CompressionNoAlpha : 1;

	UPROPERTY()
	uint8 CompressionForceAlpha : 1;

	UPROPERTY()
	uint8 CompressionNone : 1;

	UPROPERTY()
	uint8 CompressionYCoCg : 1;

	UPROPERTY()
	uint8 SRGB : 1;
};

#if WITH_EDITORONLY_DATA

/** Editor only properties used to build the runtime texture data. */
UPARTIAL(UTexture)
struct FTextureBuildData
{
	GENERATED_BODY()

	UE_API FTextureBuildData();

	friend class UTexture;

	/* Dynamic textures will have ! Source.IsValid() ;
	Also in UEFN , Textures from the cooked-only texture library.  Always check Source.IsValid before using Source. */
	UPROPERTY()
	FTextureSource Source;


	/** Static texture brightness adjustment (scales HSV value.)  (Non-destructive; Requires texture source art to be available.) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Brightness"))
	float AdjustBrightness;

	/** Static texture curve adjustment (raises HSV value to the specified power.)  (Non-destructive; Requires texture source art to be available.)  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Brightness Curve"))
	float AdjustBrightnessCurve;

	/** Static texture "vibrance" adjustment (0 - 1) (HSV saturation algorithm adjustment.)  (Non-destructive; Requires texture source art to be available.)  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Vibrance", ClampMin = "0.0", ClampMax = "1.0"))
	float AdjustVibrance;

	/** Static texture saturation adjustment (scales HSV saturation.)  (Non-destructive; Requires texture source art to be available.)  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Saturation"))
	float AdjustSaturation;

	/** Static texture RGB curve adjustment (raises linear-space RGB color to the specified power.)  (Non-destructive; Requires texture source art to be available.)  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "RGBCurve"))
	float AdjustRGBCurve;

	/** Static texture hue adjustment (0 - 360) (offsets HSV hue by value in degrees.)  (Non-destructive; Requires texture source art to be available.)  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Hue", ClampMin = "0.0", ClampMax = "360.0"))
	float AdjustHue;

	/** Remaps the alpha to the specified min/max range, defines the new value of 0 (Non-destructive; Requires texture source art to be available.) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Min Alpha"))
	float AdjustMinAlpha;

	/** Remaps the alpha to the specified min/max range, defines the new value of 1 (Non-destructive; Requires texture source art to be available.) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(DisplayName = "Max Alpha"))
	float AdjustMaxAlpha;

	/** If enabled, the texture's alpha channel will be forced to opaque for any compressed texture output format.  Does not apply if output format is uncompressed RGBA. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Compression, meta=(DisplayName="Compress Without Alpha"))
	uint32 CompressionNoAlpha:1;
	
	/** If true, force alpha channel in output format when possible, eg. for AutoDXT BC1/BC3 choice **/
	UPROPERTY()
	uint32 CompressionForceAlpha:1;

	/** If true, force the texture to be uncompressed no matter the format. */
	UPROPERTY()
	uint32 CompressionNone:1;
	
	/** If enabled, compress with Final quality during this Editor session. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Transient, SkipSerialization, Category=Compression, meta=(NoResetToDefault), meta=(DisplayName="Editor Show Final Encode"))
	uint32 CompressFinal:1;

	/** If enabled, defer compression of the texture until save or manually compressed in the texture editor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Transient, SkipSerialization, Category=Compression, meta=(NoResetToDefault), meta=(DisplayName="Editor Defer Compression"))
	uint32 DeferCompression:1;

	/** How aggressively should any relevant lossy compression be applied. For compressors that support EncodeSpeed (i.e. Oodle), this is only
	*	applied if enabled (see Project Settings -> Texture Encoding). Note that this is *in addition* to any
	*	unavoidable loss due to the target format - selecting "No Lossy Compression" will not result in zero distortion for BCn formats.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Compression, AdvancedDisplay)
	TEnumAsByte<ETextureLossyCompressionAmount> LossyCompressionAmount;
	
	/** Oodle Texture SDK Version to encode with.  Enter 'latest' to update; 'None' preserves legacy encoding to avoid patches. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Compression, AdvancedDisplay, meta=(NoResetToDefault))
	FName OodleTextureSdkVersion;

	/** The maximum resolution for generated textures. A value of 0 means the maximum size for the format on each platform. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Compression, meta=(DisplayName="Maximum Texture Size", ClampMin = "0.0"), AdvancedDisplay)
	int32 MaxTextureSize;

	/** The compression quality for generated ASTC textures (i.e. mobile platform textures). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Compression, meta = (DisplayName = "ASTC Compression Quality"), AdvancedDisplay)
	TEnumAsByte<enum ETextureCompressionQuality> CompressionQuality;

	/** Change this optional ID to force the texture to be recompressed by changing its cache key. */
	UPROPERTY(EditAnywhere, Category=Compression, meta=(NoResetToDefault), meta=(DisplayName = "Compression Cache ID"), AdvancedDisplay)
	FGuid CompressionCacheId;

	/** Removed. */
	UPROPERTY()
	uint32 bDitherMipMapAlpha_DEPRECATED:1;

	/** Whether mip RGBA should be scaled to preserve the number of pixels with Value >= AlphaCoverageThresholds.  AlphaCoverageThresholds are ignored if this is off. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, AdvancedDisplay)
	bool bDoScaleMipsForAlphaCoverage = false;
	
	/** Alpha values per channel to compare to when preserving alpha coverage. 0 means disable channel.  Typical good values in 0.5 - 0.9, not 1.0 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, meta=(ClampMin = "0", ClampMax = "1.0", EditCondition="bDoScaleMipsForAlphaCoverage"), AdvancedDisplay)
	FVector4 AlphaCoverageThresholds = FVector4(0,0,0,0);

	/** Use faster mip generation filter, usually the same result but occasionally causes color shift in high contrast areas.
	This is now used for things other than just the mip filter.  It's a bool to toggle the legacy texture processing pipe vs. the modern improved path.
	It is turned on automatically by SetModernSettingsForNewOrChangedTexture (eg. reimport, and all new textures). */
	// for GUI hover text : 
	/** Disable for legacy compatibility.  New and changed textures should set this to use modern improved image processing. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta=(DisplayName = "Use Improved Image Processing"), AdvancedDisplay)
	bool bUseNewMipFilter = false;

	/** When true the texture's border will be preserved during mipmap generation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=LevelOfDetail, AdvancedDisplay)
	uint32 bPreserveBorder:1;

	/** When true the texture's green channel will be inverted. This is useful for some normal maps. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, AdvancedDisplay)
	uint32 bFlipGreenChannel:1;

	/** How to pad the texture to a power of 2 size (if necessary) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta = (DisplayName = "Padding and Resizing"))
	TEnumAsByte<enum ETexturePowerOfTwoSetting::Type> PowerOfTwoMode;

	/** The color used to pad the texture out if it is padded due to PowerOfTwoMode */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta = (EditCondition = "(PowerOfTwoMode == ETexturePowerOfTwoSetting::PadToPowerOfTwo || PowerOfTwoMode == ETexturePowerOfTwoSetting::PadToSquarePowerOfTwo) && !bPadWithBorderColor", EditConditionHides))
	FColor PaddingColor;

	/** If set to true, texture padding will be performed using colors of the border pixels. This can be used to improve quality of the generated mipmaps for padded textures. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta = (EditCondition = "PowerOfTwoMode == ETexturePowerOfTwoSetting::PadToPowerOfTwo || PowerOfTwoMode == ETexturePowerOfTwoSetting::PadToSquarePowerOfTwo", EditConditionHides))
	bool bPadWithBorderColor;

	/** Width of the resized texture when using "Resize To Specific Resolution" padding and resizing option. If set to zero, original width will be used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, meta = (EditCondition = "PowerOfTwoMode == ETexturePowerOfTwoSetting::ResizeToSpecificResolution", EditConditionHides))
	int32 ResizeDuringBuildX;

	/** Width of the resized texture when using "Resize To Specific Resolution" padding and resizing option. If set to zero, original height will be used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, meta = (EditCondition = "PowerOfTwoMode == ETexturePowerOfTwoSetting::ResizeToSpecificResolution", EditConditionHides))
	int32 ResizeDuringBuildY;

	/** Whether to chroma key the image, replacing any pixels that match ChromaKeyColor with transparent black */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments)
	bool bChromaKeyTexture;

	/** The threshold that components have to match for the texel to be considered equal to the ChromaKeyColor when chroma keying (<=, set to 0 to require a perfect exact match) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(EditCondition="bChromaKeyTexture", ClampMin="0"))
	float ChromaKeyThreshold;

	/** The color that will be replaced with transparent black if chroma keying is enabled */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Adjustments, meta=(EditCondition="bChromaKeyTexture"))
	FColor ChromaKeyColor;

	/** Per asset specific setting to define the mip-map generation properties like sharpening and kernel size. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=LevelOfDetail)
	TEnumAsByte<enum TextureMipGenSettings> MipGenSettings;

	/**
	 * Can be defined to modify the roughness based on the normal map variation (mostly from mip maps).
	 * MaxAlpha comes in handy to define a base roughness if no source alpha was there.
	 * Make sure the normal map has at least as many mips as this texture.
	 */
	UE_DEPRECATED(5.3, "Use GetCompositeTexture() and SetCompositeTexture() instead.")
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Setter = SetCompositeTexture, Getter = GetCompositeTexture, Category=Compositing, meta = (AllowPrivateAccess, RequiredAssetDataTags = "IsSourceValid=True"))
	TObjectPtr<class UTexture> CompositeTexture;

private:
	/** Used to track down when CompositeTexture has been modified for notification purpose.
	*	NOTE: Do not make a TObjectPtr or UPROPERTY as it would defeat the purpose.
	*/
	class UTexture* KnownCompositeTexture = nullptr;

public:
	/** Called when the CompositeTexture property gets overwritten without us knowing about it */
	UE_API void OutdatedKnownCompositeTextureDetected() const;
	UE_API void NotifyIfCompositeTextureChanged();

	void SetCompositeTexture(UTexture* InCompositeTexture)
	{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		CompositeTexture = InCompositeTexture;
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		NotifyIfCompositeTextureChanged();
	}

	UTexture* GetCompositeTexture() const
	{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		// This should never happen and is a last resort, we should have caught the property overwrite well before we reach this code
		// but this can happen from legacy code that use reflection to set the property without using the new _InContainer functions
		// which will bypass the setter we put in place.
		if (KnownCompositeTexture != CompositeTexture)
		{
			OutdatedKnownCompositeTextureDetected();
		}
		return CompositeTexture;
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	}

	/* defines how the CompositeTexture is applied, e.g. CTM_RoughnessFromNormalAlpha */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Compositing, AdvancedDisplay)
	TEnumAsByte<enum ECompositeTextureMode> CompositeTextureMode;

	/**
	 * default 1, high values result in a stronger effect e.g 1, 2, 4, 8
	 * this is not a slider because the texture update would not be fast enough
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Compositing, AdvancedDisplay)
	float CompositePower;

	/**
	 * Array of settings used to control the format of given layer
	 * If this array doesn't include an entry for a given layer, values from UTexture will be used
	 */
	UPROPERTY()
	TArray<FTextureFormatSettings> LayerFormatSettings;

	/* Normalize colors in Normal Maps after mip generation for better and sharper quality; recommended on if not required to match legacy behavior. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta=(DisplayName="Normalize after making mips", EditCondition="CompressionSettings==1"), AdvancedDisplay)
	uint8 bNormalizeNormals:1;

	/** A flag for using the simplified legacy gamma space e.g pow(color,1/2.2) for converting from FColor to FLinearColor, if we're doing sRGB. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta=(DisplayName="sRGB Use Legacy Gamma", EditCondition="SRGB"), AdvancedDisplay)
	uint8 bUseLegacyGamma:1;

	/** Texture color management settings: source encoding and color space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, AdvancedDisplay)
	FTextureSourceColorSettings SourceColorSettings;

	/* Store the FUE5MainStreamObjectVersion of the Texture uasset loaded for debugging (== LatestVersion if not loaded) */
	int LoadedMainStreamObjectVersion;

	/** Indicates we're currently importing the object (set in PostEditImport, unset in the subsequent PostEditChange) */
	uint8 bIsImporting : 1;
	
	/** Indicates ImportCustomProperties has been called (set in ImportCustomProperties, unset in the subsequent PostEditChange) */
	uint8 bCustomPropertiesImported : 1;

	// When we are open in an asset editor, we have a pointer to a custom encoding
	// object which can optionally cause us to do something other than Fast/Final encode settings.
	TWeakPtr<class FTextureEditorCustomEncode> TextureEditorCustomEncoding;

	// Override the platform to cache for, instead of using "running plaform". NAME_None to use default editor platform.
	FName OverrideRunningPlatformName;

	void SerializeBuildData(FArchive& Ar, const FStripDataFlags& StripFlags);
	void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const;
	bool IsPossibleToStream() const;

#if WITH_EDITOR
	void SetModernSettingsForNewOrChangedTexture();
	void ExportCustomProperties(FOutputDevice& Out, uint32 Indent);
	void ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn);
	void PostEditImport();
	bool CanEditChange(const FProperty* InProperty) const;
	void UpdateOodleTextureSdkVersionToLatest(bool bDoPrePostEditChangeIfChanging);
	void ValidateSettingsAfterImportOrEdit(bool* pRequiresNotifyMaterials);
	void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent);
	// Not named PostInitProperties: that name would make the partial system call it a second time.
	void PostInitTextureProperties();
	void PreSave(FObjectPreSaveContext ObjectSaveContext);
	bool IsPossibleToStreamWhileSaving(const UPackage* SavingPackage) const;
	void GetDefaultFormatSettings(FTextureFormatSettings& OutSettings) const;
	void GetLayerFormatSettings(int32 LayerIndex, FTextureFormatSettings& OutSettings) const;
	void SetLayerFormatSettings(int32 LayerIndex, const FTextureFormatSettings& InSettings);
	void GetBuiltTextureSize(const ITargetPlatformSettings* TargetPlatformSettings, int32& SizeX, int32& SizeY, int32& SizeZ) const;
	UE_API FName GetDefaultTextureFormatName(const ITargetPlatformSettings* TargetPlatformSettings, const ITargetPlatformControls* TargetPlatformControls, int32 LayerIndex, bool bSupportCompressedVolumeTexture, bool bSupportFilteredFloat32Textures) const;
	void GetPlatformTextureFormatNamesWithPrefix(const ITargetPlatform* TargetPlatform, TArray<TArray<FName>>& OutFormats) const;
	UE_API bool ComputeTextureSourceChannelMinMax(FLinearColor& OutColorMin, FLinearColor& OutColorMax) const;

	/** Used to record texture streamable state when cooking.
	This a per-platform bool to record whether the PlatformData being cooked made streamable mips.
	Key is TargetPlatform->PlatformName */
	TMap<FString,bool> DidSerializeStreamingMipsForPlatform;
#endif
};

#endif // WITH_EDITORONLY_DATA

#undef UE_API
