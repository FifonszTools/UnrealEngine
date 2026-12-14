// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "VirtualTextureEnum.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "Engine/TextureDefines.h"
#include "TextureLODSettings.generated.h"

#define UE_API RENDERASSETS_API

enum class EVTProducerPriority : uint8;
class UDeviceProfile;

/** LOD settings for a single texture group. */
USTRUCT()
struct FTextureLODGroup
{
	GENERATED_USTRUCT_BODY()

	FTextureLODGroup()
	{
		SetupGroup();
	}

	/** Group ID.																	*/
	UPROPERTY()
	TEnumAsByte<TextureGroup> Group = TEXTUREGROUP_World;
	
	/** Sampler filter state.														*/
	ETextureSamplerFilter Filter;

	/** Defines how the the mip-map generation works, e.g. sharpening				*/
	UPROPERTY()
	TEnumAsByte<TextureMipGenSettings> MipGenSettings = TextureMipGenSettings::TMGS_SimpleAverage;
	
	UPROPERTY()
	ETextureMipLoadOptions MipLoadOptions = ETextureMipLoadOptions::AllMips;

	/** Maximum LOD mip count. Bias will be adjusted so texture won't go above.		*/
	int32 MaxLODMipCount = 32;
	
	/** Group LOD bias.																*/
	UPROPERTY()
	int32 LODBias = 0;

	UPROPERTY()
	int32 LODBias_Smaller = -1;

	UPROPERTY()
	int32 LODBias_Smallest = -1;
	
	UPROPERTY()
	int32 LODBias_VT = 0;

	/** Number of mip-levels that can be streamed. -1 means all mips can stream.	*/
	UPROPERTY()
	int32 NumStreamedMips = -1;

	/** Prevent LODBias from making the textures smaller than this value. Note that this does _not_ affect the smallest mip level size. */
	UPROPERTY()
	int32 MinLODSize = 1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize = 4096;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used for platforms with the "Smaller" memory bucket. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_Smaller = -1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used for platforms with the "Smallest" memory bucket. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_Smallest = -1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used in combination with r.TextureGroup.QualityLevel, r.TextureGroup.MaxQualityLevel and TextureGroupOptionalQualityLevel. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_Low = -1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used in combination with r.TextureGroup.QualityLevel, r.TextureGroup.MaxQualityLevel and TextureGroupOptionalQualityLevel. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_Medium = -1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used in combination with r.TextureGroup.QualityLevel, r.TextureGroup.MaxQualityLevel and TextureGroupOptionalQualityLevel. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_High = -1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used in combination with r.TextureGroup.QualityLevel, r.TextureGroup.MaxQualityLevel and TextureGroupOptionalQualityLevel. Not used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_Epic = -1;

	/** Cap the number of mips such that the largest mip is this big. Has no effect for textures with no mip chain. Used for virtual textures. */
	UPROPERTY()
	int32 MaxLODSize_VT = 0;

	/** If this is greater than 0 will put that number of mips into an optional bulkdata package */
	UPROPERTY()
	int32 OptionalLODBias = 0;

	/** Put all the mips which have a width / height larger then OptionalLODSize into an optional bulkdata package */
	UPROPERTY()
	int32 OptionalMaxLODSize = 4096;

	UPROPERTY()
	FName MinMagFilter = NAME_Aniso;

	UPROPERTY()
	FName MipFilter = NAME_Point;

	/** Whether those assets should be loaded with higher load order and higher IO priority. Allows ProjectXX texture groups to behave as character textures. */
	UPROPERTY()
	uint8 HighPriorityLoad : 1 = false;

	UPROPERTY()
	uint8 DuplicateNonOptionalMips : 1 = false;
	
	/** If true textures with CookPlatformTilingSettings set to TCPTS_FromTextureGroup will not be tiled during cook. They will be tiled when uploaded to the GPU if necessary */
	UPROPERTY()
	uint8 CookPlatformTilingDisabled : 1 = false;

	/** If true, virtual textures sample as transparent black until their root tiles are streamed in. */
	UPROPERTY()
	uint8 bVirtualTextureTransparentFallback : 1 = false;

	UPROPERTY()
	ETextureDownscaleOptions DownscaleOptions = ETextureDownscaleOptions::Default;
	
	UPROPERTY()
	TEnumAsByte<ETextureLossyCompressionAmount> LossyCompressionAmount = TLCA_Default;
	
	UPROPERTY()
	float Downscale = 1.0;

	UPROPERTY()
	int32 VirtualTextureTileCountBias = 0;

	UPROPERTY()
	int32 VirtualTextureTileSizeBias = 0;

	UPROPERTY()
	EVTProducerPriority VirtualTextureStreamingPriority = EVTProducerPriority::Normal;

	/** Allows us to override max anisotropy. If unspecified, uses r.MaxAnisotropy */
	UPROPERTY()
	int32 MaxAniso = 0;

	UE_API void SetupGroup();

	UE_API bool operator==(const FTextureLODGroup& Other) const;

	UE_API void ComputeMaxSizesForQualityLevels(int32 OutMaxSizes[4]) const;
};

/**
 * Structure containing all information related to an LOD group and providing helper functions to calculate
 * the LOD bias of a given group.
 *
 * Each device profile has one, created by RenderAssets inside the profile (the profile is its outer) when the profile's
 * config is loaded. It reads the profile's [<Name> DeviceProfile] section of DeviceProfiles.ini, from the profile's
 * platform, and takes the groups the section leaves out from the parent profile's settings.
 */
UCLASS(config=DeviceProfiles, perObjectConfig, MinimalAPI)
class UTextureLODSettings : public UObject
{
	GENERATED_UCLASS_BODY()

public:
	/**
	 * The texture LOD settings of a device profile. While the profile previews another profile, the settings of the
	 * previewed one. Null if the profile's config hasn't been loaded. A map lookup: per texture, use GetActive.
	 */
	static UE_API UTextureLODSettings* GetForDeviceProfile(const UDeviceProfile& Profile);

#if WITH_EDITOR
	/**
	 * The texture LOD settings the device profile itself holds, ignoring a preview redirect: the ones to edit or save
	 * for the profile. Null if the profile holds none. Settings made for a copy of a profile are found if they are named
	 * after the copy, inside it.
	 */
	static UE_API UTextureLODSettings* FindInDeviceProfile(const UDeviceProfile& Profile);
#endif

	/**
	 * The texture LOD settings of the active device profile, as GetForDeviceProfile. A cached pointer. On the game thread
	 * it creates the device profile manager if there is none yet; on another thread it is null until the manager exists.
	 */
	static UE_API UTextureLODSettings* GetActive();

#if WITH_EDITOR
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnDeviceProfileSettingsLoaded, const UDeviceProfile&);

	/**
	 * Broadcast on the game thread after a device profile's texture LOD settings are loaded or validated, so
	 * GetForDeviceProfile finds them. Profiles loaded before RenderAssets followed the profiles are broadcast as
	 * RenderAssets catches up with them.
	 */
	static UE_API FOnDeviceProfileSettingsLoaded& OnDeviceProfileSettingsLoaded();
#endif

	/** The device profile whose section these settings read, or null for settings that belong to no profile */
	UE_API const UDeviceProfile* GetDeviceProfile() const;

	//~ Begin UObject Interface.
	UE_API virtual void OverridePerObjectConfigSection(FString& SectionName) override;
	UE_API virtual const TCHAR* GetConfigOverridePlatform() const override;
	//~ End UObject Interface.

	/**
	 * Sorts TextureLODGroups by group and adds the groups that are missing: the parent's, or the defaults when there is
	 * no parent. Takes TextureGroupOptionalQualityLevel from the parent when it is -1.
	 */
	UE_API void ValidateTextureLODGroups(const UTextureLODSettings* Parent);

	/**
	 * Calculates and returns the LOD bias based on the information provided.
	 * UE::TextureLODSettings::CalculateLODBias (Engine/TextureLODSettingsForTexture.h) takes these from a UTexture.
	 *
	 * @param	Width						Width of the texture
	 * @param	Height						Height of the texture
	 * @param	MinSize						Min size to clamp width or height of the texture
	 * @param	MaxSize						Max size to clamp width or height of the texture
	 * @param	LODGroup					Which LOD group the texture belongs to
	 * @param	LODBias						LOD bias to include in the calculation
	 * @param	NumCinematicMipLevels		The texture cinematic mip levels to include in the calculation
	 * @param	MipGenSetting				Mip generation setting
	 * @param	bVirtualTexture				If VT is enabled (in this case group's max LOD is ignored)
	* @param	bCurrentlyStreamableTexture	If texture is currently streamable (if it's not, then quality levels don't apply to it)
	 * @return	LOD bias
	 */
	UE_API int32 CalculateLODBias(int32 Width, int32 Height, int32 MinSize, int32 MaxSize, int32 LODGroup, int32 LODBias, int32 NumCinematicMipLevels, TextureMipGenSettings MipGenSetting, bool bVirtualTexture, bool bCurrentlyStreamableTexture = false) const;

	/**
	 * Calculate num optional mips
	 *
	 * @param	LODGroup					Which LOD group the texture belongs to
	 * @param	MipGenSetting				Mip generation setting
	 * @return	Num optional mips counted from higest mip
	 */
	UE_API int32 CalculateNumOptionalMips(int32 LODGroup, const int32 Width, const int32 Height, const int32 NumMips, const int32 MinMipToInline, TextureMipGenSettings InMipGenSetting) const;

	/**
	 * Returns the sampler filter of a LOD group.
	 * UE::TextureLODSettings::GetSamplerFilter (Engine/TextureLODSettingsForTexture.h) returns the filter of a UTexture.
	 */
	UE_API ETextureSamplerFilter GetSamplerFilter(int32 InLODGroup) const;

	/**
	 * Returns the LODGroup mip gen settings
	 *
	 * @param	InLODGroup		The LOD Group ID 
	 * @return	TextureMipGenSettings for lod group
	 */
	UE_API const TextureMipGenSettings GetTextureMipGenSettings( int32 InLODGroup ) const; 


	/**
	 * Returns the texture group names, sorted like enum.
	 *
	 * @return array of texture group names
	 */
	static UE_API TArray<FString> GetTextureGroupNames();

	/**
	 * TextureLODGroups access with bounds check
	 *
	 * @param   GroupIndex      usually from Texture.LODGroup
	 * @return                  A handle to the indexed LOD group. 
	 */
	UE_API FTextureLODGroup& GetTextureLODGroup(TextureGroup GroupIndex);

	/**
	* TextureLODGroups access with bounds check
	*
	* @param   GroupIndex      usually from Texture.LODGroup
	* @return                  A handle to the indexed LOD group.
	*/
	UE_API const FTextureLODGroup& GetTextureLODGroup(TextureGroup GroupIndex) const;

protected:
	UE_API void SetupLODGroup(int32 GroupId);

public:

	/** If set to a valid value, use MaxLODSize for the given quality instead of OptionalMaxLODSize during cook time. */
	UPROPERTY(EditAnywhere, config, Category="Texture LOD Settings")
	int32 TextureGroupOptionalQualityLevel = -1;

	/** Array of LOD settings with entries per group. */
	UPROPERTY(EditAnywhere, config, Category="Texture LOD Settings")
	TArray<FTextureLODGroup> TextureLODGroups;
};

extern UE_API int32 GUITextureLODBias;

#undef UE_API
