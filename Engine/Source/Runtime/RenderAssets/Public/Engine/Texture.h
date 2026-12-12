// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/IndirectArray.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "Misc/Guid.h"
#include "Templates/SubclassOf.h"
#include "Interfaces/Interface_AssetUserData.h"
#include "Interfaces/Interface_AsyncCompilation.h"
#include "RenderCommandFence.h"
#include "Serialization/EditorBulkData.h"
#include "Engine/TextureDefines.h"
#include "MaterialValueType.h"
#include "Engine/StreamableRenderAsset.h"
#include "UObject/PerPlatformProperties.h"
#include "ImageCore.h"
#if WITH_EDITORONLY_DATA
#include "Misc/TVariant.h"
#include "DerivedDataCacheKeyProxy.h"
#endif

#if WITH_EDITOR
#include "Templates/DontCopy.h"
#endif

#include "Engine/TexturePlatformData.h"

#include "Texture.generated.h"

#define UE_API RENDERASSETS_API

/**

Some important rules and guidelines when working with UTexture :

1. All changes to Texture properties must be wrapped in PreEditChange/PostEditChange , eg :

  Texture->PreEditChange(nullptr);
  Texture->SRGB = true;
  Texture->PostEditChange();

  The PostEditChange will automatically UpdateResource when needed, you should generally not call
  Modify or UpdateResource manually, Pre/PostEdit will do that for you.

  Changes to Texture->Source should be inside a PreEdit/PostEdit in the same way.

  If possible, do all your changes inside a single PreEdit/PostEdit scope.

2. Before doing anything that relies on a texture having its PlatformData async build finished, you should call

  Texture->BlockOnAnyAsyncChange();

  (use this instead of FinishCompilation or calling to the FTextureCompilingManager directly)

  In some cases you might need to also call WaitForPendingInitOrStreaming.

3. When creating or filling a texture with new data, call :

  SetModernSettingsForNewOrChangedTexture();

  Basically, do this any time the texture is fresh data and you don't need to try to keep the bits identical
  to old data because you are hoping to keep patches small.  The UTexture default constructor sets things up
  with legacy values that we don't recommend, they are just that way to avoid unnecessary patches.
  Whenever posible, use SetModernSettingsForNewOrChangedTexture.

  If a texture is freshly imported, use ApplyDefaultsForNewlyImportedTextures which calls SetModernSettingsForNewOrChangedTexture
  and also sets up other typical defaults for imported textures.

4. When possible use the more modern APIs for working with pixel data in UTexture, such as FMipLock and FImage
  rather than raw arrays of U8.  For pixel format conversions, resizes, etc. use FImageCore.

**/

namespace FOodleDataCompression {enum class ECompressor : uint8; enum class ECompressionLevel : int8; }
enum class EVTProducerPriority : uint8;

class FTextureReference;
class FTextureResource;
class ITargetPlatform;
class ITargetPlatformSettings;
class UAssetUserData;
class UTextureLODSettings;
struct FPropertyChangedEvent;
struct FTextureBuildSettings;
class FStripDataFlags;
struct FTextureFormatSettings;
struct FTextureSource;

#if WITH_EDITORONLY_DATA
namespace UE::DerivedData { struct FValueId; }
#endif

UCLASS(abstract, MinimalAPI, BlueprintType)
class UTexture : public UStreamableRenderAsset, public IInterface_AssetUserData, public IInterface_AsyncCompilation
{
	GENERATED_UCLASS_BODY()

private:
	/** Unique ID for this material, used for caching during distributed lighting */
	UPROPERTY()
	FGuid LightingGuid;

public:
	/*--------------------------------------------------------------------------
		Properties needed at runtime below.
	--------------------------------------------------------------------------*/

	/*
	 * Level scope index of this texture. It is used to reduce the amount of lookup to map a texture to its level index.
	 * Useful when building texture streaming data, as well as when filling the texture streamer with precomputed data.
     * It relates to FStreamingTextureBuildInfo::TextureLevelIndex and also the index in ULevel::StreamingTextureGuids. 
	 * Default value of -1, indicates that the texture has an unknown index (not yet processed). At level load time, 
	 * -2 is also used to indicate that the texture has been processed but no entry were found in the level table.
	 * After any of these processes, the LevelIndex is reset to INDEX_NONE. Making it ready for the next level task.
	 */
	UPROPERTY(transient, duplicatetransient, NonTransactional)
	int32 LevelIndex = INDEX_NONE;

	/** A bias to the index of the top mip level to use.  That is, number of mip levels to drop when cooking. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=LevelOfDetail, meta=(DisplayName="LOD Bias"), AssetRegistrySearchable)
	int32 LODBias;

	/** Compression settings to use when building the texture. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Compression, AssetRegistrySearchable)
	TEnumAsByte<enum TextureCompressionSettings> CompressionSettings;

	/** The texture filtering mode to use when sampling this texture. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, AssetRegistrySearchable, AdvancedDisplay)
	TEnumAsByte<enum TextureFilter> Filter;

	/** The texture mip load options. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, AssetRegistrySearchable, AdvancedDisplay)
	ETextureMipLoadOptions MipLoadOptions;

	/** Priority to use when using virtual texture streaming for this texture. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, AdvancedDisplay, meta=(EditCondition = "bUseVirtualTextureStreamingPriority"))
	EVTProducerPriority VirtualTextureStreamingPriority;

	/** 
	 * The number of mips that a virtual texture can stream using the traditional CPU texture streaming system. 
	 * In most cases this should be 0 because the virtual texture GPU feedback is sufficient and will minimize memory usage.
	 * But CPU prefetching can be used in some cases to avoid late appearance of mips.
	 */
	UPROPERTY(EditAnywhere, Category = Texture, AdvancedDisplay, meta=(EditCondition = "VirtualTextureStreaming"))
	uint8 VirtualTexturePrefetchMips = 0;

	/** If the platform supports it, tile the texture when cooking, or keep it linear and tile it when it's actually submitted to the GPU. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Compression, AdvancedDisplay)
	TEnumAsByte<enum TextureCookPlatformTilingSettings> CookPlatformTilingSettings;

	/** If set to true, then Oodle encoder preserves 0 and 255 (0.0 and 1.0) values exactly in alpha channel for BC3/BC7 and in all channels for BC4/BC5. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Compression, meta = (DisplayName = "Preserve Extremes When Compressing With Oodle"), AdvancedDisplay)
	bool bOodlePreserveExtremes = false;

	/** Texture group this texture belongs to */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=LevelOfDetail, meta=(DisplayName="Texture Group"), AssetRegistrySearchable)
	TEnumAsByte<enum TextureGroup> LODGroup;

	/** This function is used to control access to the Downscale and DownscaleOptions properties from the Texture Editor UI
	 * in order to make it more clear to the user whether these properties will or will not be used when building the texture.
	 */
	UFUNCTION()
	virtual bool AreDownscalePropertiesEditable() const { return false; }

	/** Downscale source texture, applied only to 2d textures without mips 
	 * < 1.0 - use scale value from texture group
	 * 1.0 - do not scale texture
	 * > 1.0 - scale texure
	 */
	UPROPERTY(EditAnywhere, Category=LevelOfDetail, AdvancedDisplay, meta=(ClampMin="0.0", ClampMax="8.0", EditCondition=AreDownscalePropertiesEditable))
	FPerPlatformFloat Downscale;

	/** Texture downscaling options */
	UPROPERTY(EditAnywhere, Category=LevelOfDetail, AdvancedDisplay, meta=(EditCondition=AreDownscalePropertiesEditable))
	ETextureDownscaleOptions DownscaleOptions;

	/** 
	* Whether the texture will be encoded to a gpu format and uploaded to the graphics card, or kept on the CPU for access by gamecode / blueprint. 
	* For CPU availability, the texture will still upload a tiny black texture as a placeholder. Only applies to 2d textures.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta=(DisplayName="Availability"), AssetRegistrySearchable)
	ETextureAvailability Availability;
	
	/** Whether Texture and its source are in SRGB Gamma color space.  Can only be used with 8-bit and compressed formats.  This should be unchecked if using alpha channels individually as masks. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=Texture, meta=(DisplayName="sRGB"), AssetRegistrySearchable)
	uint8 SRGB:1;

	/** If true, the RHI texture will be created using TexCreate_NoTiling */
	UPROPERTY()
	uint8 bNoTiling:1;

	/** Is this texture streamed in using VT								*/
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Texture, AssetRegistrySearchable, AdvancedDisplay)
	uint8 VirtualTextureStreaming : 1;

	/** Override the virtual texture streaming priority set on this texture by the texture LOD group. */
	UPROPERTY(EditAnywhere, Category = LevelOfDetail, AdvancedDisplay, meta=(EditCondition = "VirtualTextureStreaming", InlineEditConditionToggle))
	uint32 bUseVirtualTextureStreamingPriority : 1;

#if WITH_EDITOR
	UFUNCTION(BlueprintCallable, Category = Texture)
	void SetVirtualTextureStreaming(bool bVirtualTextureStreaming);
#endif

	/** If true the texture stores YCoCg. Blue channel will be filled with a precision scale during compression. */
	UPROPERTY()
	uint8 CompressionYCoCg : 1;

	/** If true, the RHI texture will be created without TexCreate_OfflineProcessed.
	  * This controls what format the data will be uploaded to RHI.
	  * Offline processed textures may have platform specific tiling applied, and/or have their mip tails pre-combined into a single mip's data.
	  * If NotOffline, then it will expect data to be uploaded in standard per-mip layouts.
	  */
	UPROPERTY(transient)
	uint8 bNotOfflineProcessed : 1;

	/**
	 * Gets the memory size of the texture, in bytes.
	 * This is the size in GPU memory of the built platformdata, accounting for LODBias, etc.
	 * Returns zero for error.
	 */
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "GetMemorySize"), Category = "Rendering|Texture")
	int64 Blueprint_GetMemorySize() const;
	
	/**
	 * Gets the memory size of the texture source top mip, in bytes, and the size on disk of the asset, which may be compressed.
	 * Uses texture source, not available in runtime games.
	 * Does not cause texture source to be loaded, queries cached values.
	 * Returns zero for error.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure=false, meta = (DisplayName = "GetTextureSourceDiskAndMemorySize"), Category = "Rendering|Texture")
	void Blueprint_GetTextureSourceDiskAndMemorySize(int64 & OutDiskSize,int64 & OutMemorySize) const;

	/**
	 * Scan the texture source pixels to compute the min & max values of the RGBA channels.
	 * Uses texture source, not available in runtime games.
	 * Causes texture source data to be loaded, is computed by scanning pixels when called.
	 * Will set Min=Max=zero and return false on failure
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure=false, Category = "Rendering|Texture")
	bool ComputeTextureSourceChannelMinMax(FLinearColor & OutColorMin, FLinearColor & OutColorMax) const;

	/**
	 * Return the ID for the texture source.
	 * If the source isn't valid or editor data isn't available, returns false.
	 */
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "GetTextureSourceIdString"), Category = "Rendering|Texture")
	bool Blueprint_GetTextureSourceIdString(FString& OutTextureSourceId);

private:
	/** Whether the async resource release process has already been kicked off or not */
	UPROPERTY(transient)
	uint8 bAsyncResourceReleaseHasBeenStarted : 1;

protected:
	/** Array of user data stored with the asset */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Instanced, Category = Texture)
	TArray<TObjectPtr<UAssetUserData>> AssetUserData;

public:

private:
	/** The texture's resource, can be NULL */
	class FTextureResource*	PrivateResource;
	/** Value updated and returned by the render-thread to allow
	  * fenceless update from the game-thread without causing
	  * potential crash in the render thread.
	  */
	class FTextureResource* PrivateResourceRenderThread;

public:
	UE_API UTexture(FVTableHelper& Helper);
	UE_API virtual ~UTexture();
	
	/** Set texture's resource, can be NULL */
	UE_API void SetResource(FTextureResource* Resource);

	/** Get the texture's resource, can be NULL */
	UE_API FTextureResource* GetResource();

	/** Get the const texture's resource, can be NULL */
	UE_API const FTextureResource* GetResource() const;

	/** Stable RHI texture reference that refers to the current RHI texture. Note this is manually refcounted! */
	FTextureReference& TextureReference;

	/** Release fence to know when resources have been freed on the rendering thread. */
	FRenderCommandFence ReleaseFence;

	/** delegate type for texture save events ( Params: UTexture* TextureToSave ) */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnTextureSaved, class UTexture*);
	/** triggered before a texture is being saved */
	UE_API static FOnTextureSaved PreSaveEvent;

	UE_API virtual void ExportCustomProperties(FOutputDevice& Out, uint32 Indent) override;
	UE_API virtual void ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn) override;
	UE_API virtual void PostEditImport() override;

	/** Get Texture Class */
	virtual ETextureClass GetTextureClass() const PURE_VIRTUAL(UTexture::GetTextureClass, return ETextureClass::Invalid; );

	/**
	 * Resets the resource for the texture.
	 */
	UE_API void ReleaseResource();

	/**
	* Creates a new resource for the texture, and updates any cached references to the resource.
	* If you are deriving this function you should update your class to derive UpdateResourceWithParams as this
	* function is intended to be a convenience function to access the ::None version of UpdateResourceWithParams and 
	* only retains virtual to avoid breaking existing code.
	*/
	virtual void UpdateResource() { UpdateResourceWithParams(EUpdateResourceFlags::None); }

	enum class EUpdateResourceFlags : uint32
	{
		None			=0,
		
		/* Forces the derived data for the texture to completely rebuild. Only applies to editor builds */
		ForceRebuild	=0x1,
		/* Forces any derived data fetch/rebuild to run on the calling thread. */
		Synchronous		=0x2
	};

	/**
	* Creates a new resource for the texture, and updates any cached references to the resource. It is always
	* best practice to call BlockOnAnyAsyncBuild() before assuming the resource is ready if you need it immediately,
	* even if you use the Synchronous flag to ensure the texture compiler has finished with it.
	*/
	UE_API virtual void UpdateResourceWithParams(EUpdateResourceFlags InFlags);

	/**
	 * Implemented by subclasses to create a new resource for the texture.
	 */
	virtual class FTextureResource* CreateResource() PURE_VIRTUAL(UTexture::CreateResource,return NULL;);

	int32 GetCachedLODBias() const override
	{
		// this is the combined LOD Bias with cinematic bias
		return CalculateLODBias(true);
	}

	/**
	* Calculate the combined LOD bias based on texture LOD group and LOD bias.
	*   CalculateLODBias(true) >= CalculateLODBias(false)
	*   CalculateLODBias(true) == CalculateLODBias(false) + NumCinematicMipLevels , except when a clamp was applied
	* @return	LOD bias
	*/
	UE_API int32 CalculateLODBias(bool bWithCinematicMipBias) const;

	/**
	 * @return The material value type of this texture.
	 */
	virtual EMaterialValueType GetMaterialType() const PURE_VIRTUAL(UTexture::GetMaterialType,return MCT_Texture;);

	/**
	 * Returns if the texture is actually being rendered using virtual texturing right now.
	 * Unlike the 'VirtualTextureStreaming' property which reflects the user's desired state
	 * this reflects the actual current state on the renderer depending on the platform, VT
	 * data being built, project settings, ....
	 */
	virtual bool IsCurrentlyVirtualTextured() const
	{
		return false;
	}

	/**
	 * Returns true when the texture's SRGB state is determined at runtime rather than
	 * being authored on the asset (e.g. UMediaTexture, which adopts the currently playing
	 * sample's sRGB flag). When true, material sampler type validation should accept
	 * Color and LinearColor variants interchangeably, since the asset's serialized SRGB
	 * may not reflect what will be sampled at runtime.
	 */
	virtual bool HasRuntimeVariableSRGB() const
	{
		return false;
	}

	/** Returns the type of streaming the texture is currently using on the current platform. (None/Streamed/Virtual) **/	
	UFUNCTION(BlueprintCallable, Category = Texture)
	UE_API ETextureStreamingMethod GetTextureStreamingMethod() const;

	/** Returns the virtual texture build settings. */
	UE_API virtual void GetVirtualTextureBuildSettings(struct FVirtualTextureBuildSettings& OutSettings) const;

#if WITH_EDITORONLY_DATA
	/** Returns true if this Texture cannot be built unless it has VT enabled.
	Does not check the VirtualTextureStreaming bool on the texture, this is telling you if that bool must be true. **/
	UE_API bool RequiresVirtualTexturing() const;
#endif

	/** Check the Project settings to see if VT is enabled.
	Optionally also checks the TargetPlatform. **/
	UE_API static bool IsVirtualTexturingEnabled( const ITargetPlatformSettings * TargetPlatform = nullptr );

	/**
	 * Textures that use the derived data cache must override this function and
	 * provide a pointer to the linked list of platform data.
	 */
	virtual FTexturePlatformData** GetRunningPlatformData() { return NULL; }

	void CleanupCachedRunningPlatformData();
	
	/**
	 * Get the dimensions of the largest mip of the texture when built for the target platform
	 *   accounting for LODBias and other constraints
	 */
	UE_API void GetBuiltTextureSize( const ITargetPlatform* TargetPlatform , int32 & OutSizeX, int32 & OutSizeY, int32 & OutSizeZ ) const;
	UE_API void GetBuiltTextureSize( const class ITargetPlatformSettings* TargetPlatformSettings, const class ITargetPlatformControls* TargetPlatformControls, int32 & OutSizeX, int32 & OutSizeY, int32 & OutSizeZ ) const;
	
	void GetBuiltTextureSize( const ITargetPlatform* TargetPlatform , int32 & OutSizeX, int32 & OutSizeY) const
	{
		int32 IgnoredSizeZ;
		GetBuiltTextureSize(TargetPlatform,OutSizeX,OutSizeY,IgnoredSizeZ);
	}
	void GetBuiltTextureSize( const class ITargetPlatformSettings* TargetPlatformSettings, const class ITargetPlatformControls* TargetPlatformControls, int32 & OutSizeX, int32 & OutSizeY) const
	{
		int32 IgnoredSizeZ;
		GetBuiltTextureSize(TargetPlatformSettings,TargetPlatformControls,OutSizeX,OutSizeY,IgnoredSizeZ);
	}
	
	/**
	 * Get the dimensions of the largest mip of the texture when built, accounting for LODBias and other constraints
	 *	 Returns the 3d size when built for the current platform.  Does not cause texture to get built.
	 */
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "GetBuiltTextureSize"), Category = "Rendering|Texture")
	FVector3f Blueprint_GetBuiltTextureSize();

	/**
	 * Serializes cooked platform data.
	 */
	UE_API void SerializeCookedPlatformData(class FArchive& Ar, const bool bSerializeMipData = true);

	//~ Begin IInterface_AssetUserData Interface
	UE_API virtual void AddAssetUserData(UAssetUserData* InUserData) override;
	UE_API virtual void RemoveUserDataOfClass(TSubclassOf<UAssetUserData> InUserDataClass) override;
	UE_API virtual UAssetUserData* GetAssetUserDataOfClass(TSubclassOf<UAssetUserData> InUserDataClass) override;
	UE_API virtual const TArray<UAssetUserData*>* GetAssetUserDataArray() const override;
	//~ End IInterface_AssetUserData Interface

#if WITH_EDITOR
	/**
	 * Caches platform data for the texture.
	 * 
	 * @param bAsyncCache spawn a thread to cache the platform data 
	 * @param bAllowAsyncBuild allow building the DDC file in the thread if missing.
	 * @param bAllowAsyncLoading allow loading source data in the thread if missing (the data won't be reusable for later use though)
	 * @param Compressor optional compressor as the texture compressor can not be retrieved from an async thread.
	 * 
	 * This is called optionally from worker threads via the FAsyncEncode class (LightMaps, ShadowMaps)
	 */
	UE_API void CachePlatformData(bool bAsyncCache = false, bool bAllowAsyncBuild = false, bool bAllowAsyncLoading = false, class ITextureCompressorModule* Compressor = nullptr, bool bForceRebuild = false);

	/* Returns if it is possible to build this texture for a given TargetPlatform (or any).
	This supercedes checking Source.IsValid()
	When this returns false, CachePlatformData will not attempt to build or cache the PlatformData.
	*/
	UE_API bool CanBuildPlatformData(const ITargetPlatformSettings * TargetPlatform = nullptr) const;

	/**
	 * Begins caching platform data in the background for the platform requested
	 */
	UE_API virtual void BeginCacheForCookedPlatformData(  const ITargetPlatform* TargetPlatform ) override;

	/**
	 * Have we finished loading all the cooked platform data for the given platform.
	 * Note that this return true when there's no more work to be done, which includes failure
	 * due to errors. Never returning true will livelock the cook!
	 */
	UE_API virtual bool IsCachedCookedPlatformDataLoaded( const ITargetPlatform* TargetPlatform ) override;

	/**
	 * Clears cached cooked platform data for specific platform
	 * 
	 * @param	TargetPlatform	target platform to cache platform specific data for
	 */
	UE_API virtual void ClearCachedCookedPlatformData( const ITargetPlatform* TargetPlatform ) override;

	/**
	 * Clear all cached cooked platform data
	 * 
	 * @param	TargetPlatform	target platform to cache platform specific data for
	 */
	UE_API virtual void ClearAllCachedCookedPlatformData() override;

	/**
	 * Returns true if the current texture is a default placeholder because compilation is still ongoing.
	 */
	UE_API virtual bool IsDefaultTexture() const;

	/**
	 * Begins caching platform data in the background.
	 */
	UE_API void BeginCachePlatformData();

	/**
	 * Returns true if all async caching has completed.
	 */
	UE_API bool IsAsyncCacheComplete() const;

	/**
	 * Blocks on async cache tasks and prepares platform data for use. This should only be called by the texture compilation manager.
	 * If you call this manually when the texture has been registed in the texture compilation manager, it doesn't get cleared there
	 * and you can end up crashing in FTextureCompilationManager::AddTextures.
	 * 
	 * If you need the texture resource after you've made modifications, you should wrap your changes in PreEditChange/PostEditChange,
	 * then call BlockOnAnyAsyncBuild on your texture.
	 */
	UE_API void FinishCachePlatformData();

	/**
	 * Forces platform data to be rebuilt. This function is specifically meant for getting the platform data during resource
	 * creation when it's missing and has subtle caveats. You probably want to use UpdateResourceWithParams(EUpdateResourceFlags::ForceRebuild)!
	 */
	UE_API void ForceRebuildPlatformData();

	/**
	 * Marks platform data as transient. This optionally removes persistent or cached data associated with the platform.
	 */
	UE_API void MarkPlatformDataTransient();

	/**
	* Return maximum dimension for this texture type (2d/cube/vol) in the current RHI
	* use GetMaximumDimensionOfNonVT for platform-independent max dim
	*/
	UE_API virtual uint32 GetMaximumDimension() const;

	/**
	 * Gets settings used to choose format for the given layer
	 */
	UE_API void GetLayerFormatSettings(int32 LayerIndex, FTextureFormatSettings& OutSettings) const;
	UE_API void SetLayerFormatSettings(int32 LayerIndex, const FTextureFormatSettings& InSettings);

	UE_API void GetDefaultFormatSettings(FTextureFormatSettings& OutSettings) const;
	
	UE_API ETextureEncodeSpeed GetDesiredEncodeSpeed() const;

	/** Returns the minimum size that width/height/depth will be clamped to when generating this texture. */
	UE_API int32 GetMinTextureSize() const;
	/** Returns the maximum size that width/height/depth will be clamped to when generating this texture. */
	UE_API int32 GetMaxTextureSize() const;

	/** Ensure settings are valid after import or edit; this is called by PostEditChange. */
	UE_API virtual void ValidateSettingsAfterImportOrEdit(bool * pRequiresNotifyMaterials = nullptr);

	/* Change the Oodle Texture Sdk Version used to encode this texture to latest.
	*  You should do this any time the texture is modified, such as on reimport, since the bits are changing anyway.
	*/
	UE_API virtual void UpdateOodleTextureSdkVersionToLatest(bool bDoPrePostEditChangeIfChanging = false);
	
	/** Set new default settings that are desired for textures.
	These cannot be set in the constructor automatically to avoid changing old content.
	When new textures are made, or the texture content changes, call this to update settings.
	ApplyDefaultsForNewlyImportedTextures calls this, you don't need to call both.
	*/
	UE_API virtual void SetModernSettingsForNewOrChangedTexture();

	/** Get TextureFormatName with platform remaps and conditional prefix
	 *   this is the entry point API for getting the final texture format name
	 *  OutFormats will be resized to the number of sub-flavors of the platform (typically just 1)
	 *  OutFormats[i] gets an array of format names, one per layer
	 */
	UE_API void GetPlatformTextureFormatNamesWithPrefix(const class ITargetPlatform* TargetPlatform,TArray< TArray<FName> >& OutFormats) const;
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
	UE_API bool UsesLegacyGamma() const;
	UE_API TextureMipGenSettings GetMipGenSettings() const;
#endif

	EGammaSpace GetGammaSpace() const
	{
		// note: does not validate that the Format respects gamma (TextureSource::GetGammaSpace does)
		
		#if WITH_EDITORONLY_DATA
		// Pow22 only affects texture *Source* encoding of import
		// PlatformData is always sRGB even if bUseLegacyGamma was on
		if ( SRGB && UsesLegacyGamma() )
		{
			return EGammaSpace::Pow22;
		}
		#endif

		return SRGB ? EGammaSpace::sRGB : EGammaSpace::Linear;
	}

	/** @return the width of the surface represented by the texture. */
	virtual float GetSurfaceWidth() const PURE_VIRTUAL(UTexture::GetSurfaceWidth,return 0;);

	/** @return the height of the surface represented by the texture. */
	virtual float GetSurfaceHeight() const PURE_VIRTUAL(UTexture::GetSurfaceHeight,return 0;);

	/** @return the depth of the surface represented by the texture. */
	virtual float GetSurfaceDepth() const PURE_VIRTUAL(UTexture::GetSurfaceDepth, return 0;);

	/** @return the array size of the surface represented by the texture. */
	virtual uint32 GetSurfaceArraySize() const PURE_VIRTUAL(UTexture::GetSurfaceArraySize, return 0;);

	virtual TextureAddress GetTextureAddressX() const { return TA_Wrap; }
	virtual TextureAddress GetTextureAddressY() const { return TA_Wrap; }
	virtual TextureAddress GetTextureAddressZ() const { return TA_Wrap; }

	/**
	 * Access the GUID which defines this texture's resources externally through FExternalTextureRegistry
	 */
	virtual FGuid GetExternalTextureGuid() const
	{
		return FGuid();
	}

#if WITH_EDITOR
	//~ Begin AsyncCompilation Interface
	virtual bool IsCompiling() const override { return IsDefaultTexture(); }
	//~ End AsyncCompilation Interface

	// if texture is currently in async build action or queue, block until it is done
	//	note: Modify() and PreEditChange() do this.  You should usually be using PreEdit/PostEdit and not calling this directly.
	UE_API virtual void BlockOnAnyAsyncBuild();

	//~ Begin UObject Interface.
	UE_API virtual bool Modify(bool bAlwaysMarkDirty = true) override;
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	UE_API virtual bool CanEditChange(const FProperty* InProperty) const override;
#endif // WITH_EDITOR
	UE_API virtual void Serialize(FArchive& Ar) override;
	UE_API virtual void PostInitProperties() override;
	UE_API virtual void PostLoad() override;
	UE_API virtual void PreSave(FObjectPreSaveContext ObjectSaveContext) override;
	UE_API virtual void BeginDestroy() override;
	UE_API virtual bool IsReadyForFinishDestroy() override;
	UE_API virtual void FinishDestroy() override;
	UE_API virtual void PostCDOContruct() override;
#if WITH_EDITORONLY_DATA
	UE_API static void AppendToClassSchema(FAppendToClassSchemaContext& Context);
	UE_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
#endif
#if WITH_EDITOR
	UE_API virtual void GetAssetRegistryTagMetadata(TMap<FName, FAssetRegistryTagMetadata>& OutMetadata) const override;
#endif
	UE_API virtual bool IsPostLoadThreadSafe() const override;
	//~ End UObject Interface.

	//~ Begin UStreamableRenderAsset Interface
	virtual int32 GetLODGroupForStreaming() const final override { return static_cast<int32>(LODGroup); }
	virtual EStreamableRenderAssetType GetRenderAssetType() const final override { return EStreamableRenderAssetType::Texture; }
	UE_API virtual FIoFilenameHash GetMipIoFilenameHash(const int32 MipIndex) const final override;
	UE_API virtual bool DoesMipDataExist(const int32 MipIndex) const final override;
	UE_API virtual bool HasPendingRenderResourceInitialization() const final override;
	UE_API virtual void InvalidateLastRenderTimeForStreaming() final override;
	UE_API virtual float GetLastRenderTimeForStreaming() const final override;
	UE_API virtual bool ShouldMipLevelsBeForcedResident() const final override;
	//~ End UStreamableRenderAsset Interface

	/**
	 * Cancels any pending texture streaming actions if possible.
	 * Returns when no more async loading requests are in flight.
	 */
	UE_API static void CancelPendingTextureStreaming();

	/**
	 *	Gets the average brightness of the texture (in linear space)
	 *
	 *	@param	bIgnoreTrueBlack		If true, then pixels w/ 0,0,0 rgb values do not contribute.
	 *	@param	bUseGrayscale			If true, use gray scale else use the max color component.
	 *
	 *	@return	float					The average brightness of the texture
	 */
	UE_API virtual float GetAverageBrightness(bool bIgnoreTrueBlack, bool bUseGrayscale);
	
	// @todo document
	UE_API static const TCHAR* GetTextureGroupString(TextureGroup InGroup);

	// @todo document
	UE_API static const TCHAR* GetMipGenSettingsString(TextureMipGenSettings InEnum);

	// @param	bTextureGroup	true=TexturGroup, false=Texture otherwise
	UE_API static TextureMipGenSettings GetMipGenSettingsFromString(const TCHAR* InStr, bool bTextureGroup);

	/**
	 * Forces textures to recompute LOD settings and stream as needed.
	 * @returns true if the settings were applied, false if they couldn't be applied immediately.
	 */
	UE_API static bool ForceUpdateTextureStreaming();

	/**
	 * Checks whether this texture has a high dynamic range (HDR) source.
	 *
	 * @return true if the texture has an HDR source, false otherwise.
	 */
	UE_API bool HasHDRSource(int32 LayerIndex = 0) const;

	/** Returns true if this texture's pixel format / compression is HDR/float (e.g. float render target or HDR compression settings). */
	virtual bool IsHDRFormat() const
	{
		return UE::TextureDefines::IsHDR(CompressionSettings);
	}

#if WITH_EDITOR
	/** Returns true if this texture has multiple source blocks (UDIM), which forces wrap addressing during material translation. */
	UE_API bool IsUDIM() const;
#endif


	/** @return true if the compression type is a normal map compression type */
	bool IsNormalMap() const
	{
		return (CompressionSettings == TC_Normalmap);
	}

	/** @return true if the texture has an uncompressed texture setting */
	bool IsUncompressed() const
	{
		return UE::TextureDefines::IsUncompressed(CompressionSettings);
	}

	/**
	 * Whether a cook leaves this texture untiled, so that it is tiled to the platform's format when uploaded to the GPU.
	 *
	 * @param  TextureLODSettings	The texture groups of the platform: of the cook's target when cooking, of the active device
	 *								profile at runtime. If null, only the texture's own setting can disable tiling.
	 */
	UE_API bool IsPlatformTilingDisabled(const UTextureLODSettings* TextureLODSettings) const;

	/**
	 * Calculates the size of this texture if it had MipCount miplevels streamed in.
	 * This is the size in GPU memory of the built platformdata, accounting for LODBias, etc.
	 *
	 * @param	Enum	Which mips to calculate size for.
	 * @return	Total size of all specified mips, in bytes.  Returns 0 for error.
	 */
	virtual uint32 CalcTextureMemorySizeEnum( ETextureMipCount Enum ) const
	{
		return 0;
	}

	/** Returns a unique identifier for this texture. Used by the lighting build and texture streamer. */
	const FGuid& GetLightingGuid() const
	{
		return LightingGuid;
	}

	/** 
	 * Assigns a new GUID to a texture. This will be called whenever a texture is created or changes. 
	 * In game, the GUIDs are only used by the texture streamer to link build data to actual textures,
	 * that means new textures don't actually need GUIDs (see FStreamingTextureLevelContext)
	 */
	void SetLightingGuid()
	{
#if WITH_EDITORONLY_DATA
		LightingGuid = BuildLightingGuid();
#else
		LightingGuid = FGuid(0, 0, 0, 0);
#endif // WITH_EDITORONLY_DATA
	}

	void SetLightingGuid(const FGuid& Guid)
	{
		LightingGuid = Guid;
	}

	/** Generates a deterministic GUID for the texture based on the full name of the object.
	  * Used to ensure that assets created during cook can be deterministic
	  */
	UE_API void SetDeterministicLightingGuid();

#if WITH_EDITORONLY_DATA
	/**
	 * Creates a Guid for the texture based on the current texture values. Default version returns a new unique Guid,
	 * except while cooking, where it derives the Guid from the object's full name so cooked output is repeatable.
	 * Some subclasses override this to calculate it from a hash.
	 */
	UE_API virtual FGuid BuildLightingGuid();
	/** Helper for subclasses that want to implement BuildLightingGuid from a deterministic hash of the texture. */
	UE_API FGuid BuildLightingGuidFromHash();
#endif

	/**
	 * Retrieves the pixel format enum for enum <-> string conversions.
	 */
	UE_API static class UEnum* GetPixelFormatEnum();

	/** Returns the minimum number of mips that must be resident in memory (cannot be streamed). */
	static inline int32 GetStaticMinTextureResidentMipCount()
	{
		return GMinTextureResidentMipCount;
	}

	/** Sets the minimum number of mips that must be resident in memory (cannot be streamed). */
	UE_API static void SetMinTextureResidentMipCount(int32 InMinTextureResidentMipCount);

	/** Do the Texture properties make it a possible candidate for streaming.  Can be called by editor or runtime.
	If true, does not mean it will actually be streamed, but if false will definitely not be streamed. */
	UE_API bool IsPossibleToStream() const;

#if WITH_EDITOR
	/**
	 * IsPossibleToStream as seen from an object saving into SavingPackage, eg. a referencing material's cook PreSave.
	 * The cooker's async save sets PKG_FilterEditorOnly on every package of a save batch before their PreSaves run, so for
	 * a texture outside SavingPackage this uses its load-time editor-only state instead of that transient package flag.
	 */
	UE_API bool IsPossibleToStreamWhileSaving(const UPackage* SavingPackage) const;

	/** Called by ULevel::MarkNoStreamableTexturesPrimitiveComponents when cooking level.
	* Return false for VT. Pass SavingPackage when calling from another object's save, see IsPossibleToStreamWhileSaving. */
	UE_API bool IsCandidateForTextureStreamingOnPlatformDuringCook(const ITargetPlatform* InTargetPlatform, const UPackage* SavingPackage = nullptr) const;

	/*
	 * Downsize the 2D Image with the build settings for the texture until all dimensions are <= TargetSize.
	 * This downsizes using the mip generation system and so will only cut sizes in half. Return false
	 * if a parameter is invalid. Returns true if the output is <= TargetSize, whether or not downsizing occurred.
	 */
	UE_API bool DownsizeImageUsingTextureSettings(const ITargetPlatform* TargetPlatform, FImage& InOutImage, int32 TargetSize, int32 LayerIndex, bool & OutMadeChanges) const;

	/*
	*/
	UE_API void GetTargetPlatformBuildSettings(const ITargetPlatform* TargetPlatform, TArray<TArray<FTextureBuildSettings>>& OutSettingsPerFormatPerLayer) const;

#endif

	/** Get the largest allowed dimension of non-VT texture
	* this is not for the current RHI (which may have a lower limit), this is for a Texture in general
	*/
	UE_API static int32 GetMaximumDimensionOfNonVT();

	UE_API static void SetHost(class ITextureHost* Host);
	UE_API static class ITextureHost* GetHost();
#if WITH_EDITORONLY_DATA
	UE_API static void SetBuildHost(class ITextureBuildHost* Host);
	UE_API static class ITextureBuildHost* GetBuildHost();
#endif

	// Bodies of the texture build. They live in RenderCooker and are called through ITextureBuildHost.

protected:

	/** The minimum number of mips that must be resident in memory (cannot be streamed). */
	static UE_API int32 GMinTextureResidentMipCount;

#if WITH_EDITOR
	// The Texture compiler might use TryCancelCachePlatformData on shutdown
	friend class FTextureCompilingManager;
	// The build partial holds the editor bodies of this class.
	friend struct FTextureBuildData;

	enum class ENotifyMaterialsEffectOnShaders
	{
		Default,
		DoesNotInvalidate
	};
	/** Try to cancel any async tasks on PlatformData. 
	 *  Returns true if there is no more async tasks pending, false otherwise.
	 */
	UE_API bool TryCancelCachePlatformData();

	/** Notify any loaded material instances that the texture has changed. */
	UE_API void NotifyMaterials(const ENotifyMaterialsEffectOnShaders EffectOnShaders = ENotifyMaterialsEffectOnShaders::Default);

#endif //WITH_EDITOR

	void BeginFinalReleaseResource();

	/**
	 * Calculates the render resource initial state, expected to be used in InitResource() for derived classes implementing streaming.
	 *
	 * @param	PlatformData - the asset platform data.
	 * @param	bAllowStreaming - where streaming is allowed, might still be disabled based on asset settings.
	 * @param	MaxMipCount - optional limitation on the max mip count.
	 * @return  The state to be passed to FStreamableTextureResource.
	 */
	UE_API FStreamableRenderResourceState GetResourcePostInitState(const FTexturePlatformData* PlatformData, bool bAllowStreaming, int32 MinRequestMipCount = 0, int32 MaxMipCount = 0, bool bSkipCanBeLoaded = false) const;
};

#if STATS
/** The Stat_ FName corresponding to each TEXTUREGROUP */
extern UE_API FName GTextureGroupStatFNames[TEXTUREGROUP_MAX];
#endif

UE_API FName GetLatestOodleTextureSdkVersion();

#if WITH_EDITOR
/**
 * Gets an array of format names for each layer in the texture.
 * Only TargetPlatform GetTextureFormats implementations call this; everything else uses UTexture::GetPlatformTextureFormatNamesWithPrefix.
 */
UE_API void GetDefaultTextureFormatNamePerLayer(TArray<FName>& OutFormatNames, const class ITargetPlatformSettings* TargetPlatformSettings, const class ITargetPlatformControls* TargetPlatformControls, const class UTexture* Texture, bool bSupportCompressedVolumeTexture, int32 Unused_BlockSize, bool bSupportFilteredFloat32Textures);
#endif

#undef UE_API
