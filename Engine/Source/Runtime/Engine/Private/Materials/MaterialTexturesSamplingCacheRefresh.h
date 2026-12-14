// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class UMaterialInterface;
class UTexture;
struct FMaterialCachedTexturesSamplingInfo;
struct FTextureSamplingInfo;

/**
 * Texture sampling scales of the material texture sampling cache (UMaterialInterface::ComputeCachedTexturesSamplingInfo).
 * Kept out of the public headers so the change has no ABI impact.
 */
namespace UE::MaterialInterface::Private
{
	/**
	 * Folds the sampling scales that the texture streaming data of Material records for TextureName into
	 * InOutTextureSamplingInfo, keeping the smallest scale per UV channel. Does not look at parent materials.
	 * Returns false when there is no usable entry for that texture.
	 */
	bool AccumulateTextureSamplingScales(const UMaterialInterface* Material, FName TextureName, FTextureSamplingInfo& InOutTextureSamplingInfo);

	/**
	 * Sampling info of Texture for the texture sampling cache of Material: Material->CalculateTexturesSamplingInfo, plus, for a
	 * dynamic material instance, the sampling scales built for the textures Texture replaced (RenamedTextures, the remapping
	 * UMaterialInstanceDynamic::GetTextureDensity does). Returns true when sampling scales were found. Defined in MaterialInstanceDynamic.cpp.
	 */
	bool CalculateTextureSamplingInfoWithRenames(const UMaterialInterface* Material, UTexture* Texture, FTextureSamplingInfo& OutTextureSamplingInfo);
}

/**
 * Refresh of stale material texture sampling caches (UMaterialInterface::CacheTexturesSamplingInfo).
 *
 * The cache used by FSimpleStreamableAssetManager is built once (PostLoad / UpdateCachedData). In the editor it can be
 * built while the material shader map or some of its textures are still compiling: GetUsedTextures then returns an empty
 * or partial list and compiling textures fail RenderResourceSupportsStreaming(), so those textures are never registered
 * with SSAM (they show as UnkownRef in InvestigateTexture). Nothing rebuilt the cache after compilation finished.
 *
 * In uncooked runs, ComputeCachedTexturesSamplingInfo records materials whose cache was built from incomplete inputs ("stale").
 * When s.StreamableAssets.SimpleStreamableAssetManager.RefreshStaleMaterialSamplingCache is enabled (default 1, uncooked runs only):
 * - Compilation callbacks rebuild the stale caches of the affected materials before their primitives are re-registered.
 * - GetCachedTexturesSamplingInfo lazily rebuilds a stale cache on the game thread if inputs changed since it was built.
 */
namespace UE::MaterialInterface::Private
{
	/** True when the stale cache refresh is enabled. */
	bool IsTexturesSamplingCacheRefreshEnabled();

	/** True when at least one material cache is currently tracked as stale. Cheap, any thread. */
	bool HasStaleTexturesSamplingCaches();

	/**
	 * Notify that inputs of the texture sampling caches changed (shader maps or textures finished compiling).
	 * Rebuilds, on the game thread, the cache of every material in InMaterials that is tracked as stale.
	 * Other stale caches are rebuilt lazily the next time they are requested on the game thread.
	 */
	void OnTexturesSamplingCacheInputsChanged(TArrayView<UMaterialInterface* const> InMaterials);

	/**
	 * Only bump the inputs generation, so stale caches are rebuilt lazily the next time they are requested on the game thread.
	 * Cheap, any thread. Used where a shader map becomes available outside the shader compiling manager (e.g. async DDC load).
	 */
	void BumpTexturesSamplingCacheInputsGeneration();

	/** Whether a published cache is tracked as stale, and the inputs generation it was built at. */
	struct FTexturesSamplingCacheStaleState
	{
		bool bStale = false;
		uint32 InputsGeneration = 0;
	};

	/**
	 * The published cache of Material together with its stale state, read consistently (the cache is not republished between
	 * the two). Used by dynamic material instances, which publish a copy of their parent's cache: a copy of a stale cache must
	 * be tracked as stale too, so it is rebuilt (by the instance's own computation) once the inputs change.
	 */
	TSharedPtr<const FMaterialCachedTexturesSamplingInfo> GetCachedTexturesSamplingInfoWithStaleState(const UMaterialInterface* Material, FTexturesSamplingCacheStaleState& OutStaleState);

	/** Records the stale state of a cache Destination published as a copy. Call with the cache write lock of Destination held. */
	void SetCopiedTexturesSamplingCacheStaleState(const UMaterialInterface* Destination, const FTexturesSamplingCacheStaleState& StaleState);
}
