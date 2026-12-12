// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Engine/Texture.h"
#include "TextureCube.generated.h"

#define UE_API RENDERASSETS_API

class FTextureResource;

UCLASS(hidecategories=Object, MinimalAPI)
class UTextureCube : public UTexture
{
	GENERATED_UCLASS_BODY()

	/** The derived data for this texture on this platform. */
	FTexturePlatformData* PrivatePlatformData;

public:
	/** Set the derived data for this texture on this platform. */
	UE_API void SetPlatformData(FTexturePlatformData* PlatformData);
	/** Get the derived data for this texture on this platform. */
	UE_API FTexturePlatformData* GetPlatformData();
	/** Get the const derived data for this texture on this platform. */
	UE_API const FTexturePlatformData* GetPlatformData() const;

	/** Destructor */
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	virtual ~UTextureCube() = default;
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	//~ Begin UObject Interface.
	UE_API virtual void Serialize(FArchive& Ar) override;
	UE_API virtual void PostLoad() override;
	UE_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
#if WITH_EDITOR
	UE_API virtual void GetAssetRegistryTagMetadata(TMap<FName, FAssetRegistryTagMetadata>& OutMetadata) const override;
#endif // WITH_EDITOR
	UE_API virtual FString GetDesc() override;
	UE_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;
#if WITH_EDITOR
	UE_API virtual bool NeedsLoadForTargetPlatform(const ITargetPlatform* TargetPlatform) const override;
	UE_API virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;
#endif
	//~ End UObject Interface.

	UE_API int32 GetSizeX() const;
	UE_API int32 GetSizeY() const;
	UE_API int32 GetNumMips() const;
	UE_API EPixelFormat GetPixelFormat() const;

	/**
	 * Get mip data starting with the specified mip index.
	 * @param FirstMipToLoad - The first mip index to cache.
	 * @param OutMipData -	Must point to an array of pointers with at least
	 *						Mips.Num() - FirstMipToLoad + 1 entries. Upon
	 *						return those pointers will contain mip data.
	 */
	void GetMipData(int32 FirstMipToLoad, void** OutMipData);
	
	//~ Begin UTexture Interface
	virtual ETextureClass GetTextureClass() const override { return ETextureClass::Cube; }
	virtual float GetSurfaceWidth() const override { return (float)GetSizeX(); }
	virtual float GetSurfaceHeight() const override { return (float)GetSizeY(); }
	virtual float GetSurfaceDepth() const override { return 0; }
	virtual uint32 GetSurfaceArraySize() const override { return 6; }
	UE_API virtual FTextureResource* CreateResource() override;
	UE_API virtual void UpdateResourceWithParams(EUpdateResourceFlags InFlags) override;
	virtual EMaterialValueType GetMaterialType() const override { return MCT_TextureCube; }
	UE_API virtual FTexturePlatformData** GetRunningPlatformData() override;

#if WITH_EDITOR
	UE_API virtual bool IsDefaultTexture() const override;
#endif
	//~ End UTexture Interface

	/** Creates and initializes a new TextureCube with the requested settings */
	UE_API static class UTextureCube* CreateTransient(int32 InSizeX, int32 InSizeY, EPixelFormat InFormat = PF_B8G8R8A8, const FName InName = NAME_None);

	/** Creates a transient TextureCube whose faces show a 2x2 checkerboard of the two colors. CheckerSize is rounded up to a power of two, at most 4096. */
	UE_API static UTextureCube* CreateCheckerboard(FColor ColorOne, FColor ColorTwo, int32 CheckerSize);

	/**
	 * Calculates the size of this texture in bytes if it had MipCount miplevels streamed in.
	 *
	 * @param	MipCount	Number of mips to calculate size for, counting from the smallest 1x1 mip-level and up.
	 * @return	Size of MipCount mips in bytes
	 */
	uint32 CalcTextureMemorySize( int32 MipCount ) const;

	/**
	 * Calculates the size of this texture if it had MipCount miplevels streamed in.
	 *
	 * @param	Enum	Which mips to calculate size for.
	 * @return	Total size of all specified mips, in bytes
	 */
	UE_API virtual uint32 CalcTextureMemorySizeEnum( ETextureMipCount Enum ) const override;

#if WITH_EDITOR
	/**
	* Return maximum dimension for this texture type.
	*/
	UE_API virtual uint32 GetMaximumDimension() const override;
#endif
};

#undef UE_API
