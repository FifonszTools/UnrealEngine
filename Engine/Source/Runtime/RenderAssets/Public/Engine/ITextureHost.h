// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/Texture.h"

class FAssetRegistryTagsContext;
class FTextureResource;
class FVirtualTexture2DResource;
class UTexture2D;
class UTextureLODSettings;
class UVolumeTexture;

/** What UTexture needs from the layers above RenderAssets. Registered with UTexture::SetHost. */
class ITextureHost
{
public:
	virtual const UTextureLODSettings* GetActiveLODSettings() = 0;
	virtual bool IsStreamingEnabled() = 0;
	virtual void ForceUpdateStreaming() = 0;
	virtual void OnLoaded(UTexture& Texture) = 0;
	virtual void OnDestroyed(UTexture& Texture) = 0;

	// The virtual texture resource still lives above RenderAssets.
	virtual FTextureResource* CreateVirtualTexture2DResource(const UTexture2D& Texture) = 0;
	virtual void GetVirtualTextureInfo(const FVirtualTexture2DResource& Resource, uint32& OutTileSize, uint32& OutNumMips) = 0;
	virtual void LockVirtualTextureTiles(FVirtualTexture2DResource& Resource, int32 NumMips) = 0;

#if WITH_EDITORONLY_DATA
	virtual void GetAssetRegistryTags(const UTexture& Texture, FAssetRegistryTagsContext Context) = 0;
#endif

#if WITH_EDITOR
	virtual bool IsAsyncCompilationAllowed(UTexture& Texture) = 0;
	virtual void AddToCompilation(UTexture& Texture) = 0;
	/** Waits for the textures that are compiling to finish. */
	virtual void FinishCompilation(TArrayView<UTexture* const> Textures) = 0;
	virtual void ForceDeferredRebuildAnyThread(const TWeakObjectPtr<UTexture>& Texture) = 0;
	virtual void SaveStallStack(uint64 Cycles) = 0;
	/** The placeholder shown while Texture compiles. */
	virtual UTexture2D* GetDefaultTexture2D(const UTexture2D& Texture) = 0;
	virtual UVolumeTexture* GetDefaultVolumeTexture(const UVolumeTexture& Texture) = 0;
	virtual void MarkCompilationAsCanceled(UTexture& Texture) = 0;
	virtual TArray<UTexture*> GetTexturesAffectedByTexture(UTexture& Texture) = 0;
	virtual void NotifyCompositeTextureChanged(UTexture& Texture) = 0;
	virtual void UpdateDependentMaterials(UTexture& Texture) = 0;
	virtual void NotifyMaterials(UTexture& Texture, bool bInvalidatesShaders) = 0;
	virtual FVector2D GetWhiteChromaticityCoordinate() = 0;
	virtual bool IsAutosaving() = 0;
#endif

protected:
	~ITextureHost() = default;
};
